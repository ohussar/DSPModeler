# Tutorial Completo: Como Criar um Efeito na M-VAVE Tank-G v2

Este guia explica **em profundidade** como o áudio e a matemática funcionam na pedaleira, por que usamos ponto fixo em vez de `float`, como **dividir e deslocar bits sem bugs**, como controlar footswitches/LEDs e como construir um efeito completo em **Python** (`slots_py/*.py`) — testando com guitarra DI real no **Tank-G FX Studio** antes de gravar na pedaleira.

---

## 1. Como o áudio digital funciona na Tank-G v2

O som é uma variação contínua da pressão do ar (ou da tensão elétrica no cabo da guitarra). O conversor A/D tira "fotos" desse sinal **44 100 vezes por segundo** (`FS = 44100`). Cada foto é um número inteiro com sinal chamado **amostra**.

Na nossa base bare-metal:
- O chip processa o áudio em **blocos de 64 amostras** (`BLOCK = 64`), o que equivale a `64 / 44100 ≈ 1,451 ms` por bloco (**689 blocos por segundo**).
- Cada amostra está na escala **Q15**: varia de **`-32767` a `+32767`**, onde `0` é silêncio.
- A entrada da guitarra é **mono**, mas o motor entrega dois vetores iguais (`L` e `R`) para que você possa criar efeitos estéreo (ping-pong, chorus estéreo, reverb, harmonizer).

| Amplitude inteira | Nível aproximado (dBFS) | O que representa na prática |
|---|---|---|
| `32767` | `0,0 dBFS` | Fundo de escala (limite antes de ceifar) |
| `24576` | `-2,5 dBFS` | Onde o `soft_clip()` começa a arredondar |
| `16384` | `-6,0 dBFS` | Metade da amplitude (ótimo pico para guitarra clean) |
| `8192` | `-12,0 dBFS` | Um quarto da amplitude |
| `2048` | `-24,0 dBFS` | Sinal baixo / cauda de eco ou reverb |
| `180` | `-45,2 dBFS` | Quase silêncio / piso de ruído |

> **Regra de ouro de headroom:** se você somar dois sinais que podem chegar a `24000` cada, a soma dá `48000` e passa do limite de `32767`. Antes de devolver o resultado em `L[i]`/`R[i]` (ou guardar em um buffer `s16`), atenue a mistura ou passe por `soft_clip()`.

---

## 2. Anatomia completa de um efeito em Python (`slots_py/*.py`)

Um único arquivo `.py` em `slots_py/` serve para **duas coisas ao mesmo tempo**:
1. Rodar diretamente no PC (via `tgfx.py proto` ou **Tank-G FX Studio**) para você ouvir o resultado em WAV.
2. Ser **transpilado** pelo `transpile.py` para C bare-metal (`firmware/slots/<nome>.h` + `.c`), sem `float`, sem `libc` e sem `.data`.

### 2.1 Metadados, constantes e memória

```python
from tankgfx.fixed import *

USE_MASTER = True                          # True = motor aplica KNOB_MASTER (0..2x) + soft_clip
KNOBS = ["GAIN", "TREBLE", "VOLUME"]       # knobs que acendem LED e entram na UI do banco
DEFAULT_KNOBS = {"GAIN": 600, "TREBLE": 650, "VOLUME": 550}  # só usado no simulador PC

# Constantes inteiras -> viram #define em C
ECHO_BUF_LEN = 32768
ECHO_MASK = ECHO_BUF_LEN - 1

# Listas inteiras -> viram static const s32 em .rodata (na flash, NÃO gastam RAM!)
CURVA = [0, 256, 768, 1536, 2560, 4096]

# Campos de estado persistentes (opcional — o transpilador também infere automaticamente!)
STATE = {
    "gain_x256": 4096 << 8,     # s32 por padrão
    "lfo_phase": ("u32", 0),    # u32 explícito (sem sinal, ideal para acumuladores de fase)
    "lp_left": 0,
}
```

### 2.2 Os 5 callbacks chamados pelo motor

| Callback | Quando roda | Para que usar |
|---|---|---|
| `init(ctx)` | **1 vez** ao entrar no banco | Zerar buffers (`st.buf = zeros(N)`), inicializar estado e cores iniciais dos anéis RGB |
| `control(ctx)` | **1 vez por bloco** (689 Hz) | Ler knobs (`ctx.knob[KNOB_X]`, de `0..1023`), calcular metas (*targets*), atualizar display/debug |
| `process(ctx, L, R, n)` | **1 vez por bloco** (44 100 amostras/s) | Modificar `L[i]` e `R[i]` no lugar (`i` de `0` até `n - 1`) — mantenha leve! |
| `on_tap(ctx, button)` | Toque curto no footswitch | Alternar bypass (`A=0`) ou funções internas nos botões `B=1`, `C=2`, `D=3` |
| `on_hold(ctx, button)` | Segurar ~0,6 s no footswitch | Funções secundárias (ex.: freeze, tap-tempo, wet-only) |

> **Dica de performance:** contas de knob (curvas, multiplicações para achar `target_q12`, `coeff_q15` ou `delay_target_q4`) pertencem a **`control()`** (689 vezes/s). Em **`process()`** (44 100 vezes/s), faça apenas suavização, leitura/escrita de buffer e filtros.

### 2.3 Tudo que você pode controlar no `ctx`

- `ctx.knob[KNOB_X]`: valor filtrado do knob (`0..1023`).
- `ctx.knob_changed`: máscara de bits dos knobs que se moveram desde o último bloco.
- `ctx.bypassed`: `1` = bypass (som seco unitário), `0` = efeito ligado.
- `ctx.bank`: índice do banco ativo (`0..FX_NUM_BANKS-1`).
- `ctx.rgb[btn][canal]`: cor dos 4 anéis RGB (`btn = 0..3` para A..D, `canal = 0..2` para R, G, B). Use valores entre **`0` e `64`** para brilho confortável (valores muito altos ficam fortes demais e gastam mais corrente).
- `ctx.popup_seg` e `ctx.popup_t`: mostra temporariamente um símbolo no display de 7 segmentos (`popup_t = 689` ≈ 1 segundo).
- `ctx.dbg[0..3]`: quatro inteiros de 32 bits exportados para o relatório de telemetria (`python tgfx.py report`).

### 2.4 Orçamento exclusivo de memória de cada banco

| Região | Tamanho | Zerada automaticamente? | Uso |
|---|---|---|---|
| `ctx.state` | **2 KiB** (`2048 B`) | **Sim**, antes de `init()` | Variáveis de estado (filtros, índices, fases, flags) |
| `ctx.ram_a` | **160 KiB** (`~81 920` `s16`) | **Não** (use `zeros(N)`) | Delays, chorus, look-ahead (`~1,85 s` a 44,1 kHz) |
| `ctx.ram_b` | **192 KiB** (`~98 304` `s16`) | **Não** (use `zeros(N)`) | Reverb, drone, buffers longos (`~2,22 s` a 44,1 kHz) |

Quando você escreve `st.buf = zeros(32768)` dentro de `init(ctx)`, o transpilador aloca automaticamente `s16 buf[32768]` (64 KiB) em `ram_a` (ou em `ram_b` se `ram_a` não couber) e gera a chamada segura `fx_zero()` sem depender da `libc`.

---

## 3. Ponto fixo (`Qn`), Multiplicação e Divisão — Explicado em Detalhe

O processador da Tank-G v2 (`pi32v2`) **não tem FPU** (unidade de ponto flutuante) e nosso firmware compila com `-nostdlib` (sem biblioteca matemática). Por isso:
- Literais como `0.5` ou `1.5` **são proibidos**.
- A divisão decimal `/` em Python **é bloqueada pelo transpilador**.

Em vez de guardar `0.5`, guardamos `0.5 * 2^n` em um número inteiro. Isso se chama **ponto fixo `Qn`**, onde `2^n` representa **`1,0`**:

| Formato | Quanto vale `1,0` | Valor de `0,5` | Valor de `1,5` | Onde usamos |
|---|---|---|---|---|
| **Q15** | `32768` (`2^15`) | `16384` | `49152` | Amostras de áudio (`-32767..+32767`) e coeficientes de filtro |
| **Q12** | `4096` (`2^12`) | `2048` | `6144` | Ganhos, mix, feedback, senoides, janelas |
| **Q8** | `256` (`2^8`) | `128` | `384` | Precisão extra em suavizadores (`cur_x256`) |
| **Q4** | `16` (`2^4`) | `8` | `24` | Atraso fracionário em passos de `1/16` de amostra |

### 3.1 Multiplicando em ponto fixo (`mq12` e `mq15`)

Se um número está em **Q15** (áudio `x`) e o outro está em **Q12** (ganho `g = 2048` = `0,5×`), o produto puro `x * g` fica em escala `Q(15+12) = Q27` — ou seja, `4096` vezes grande demais! Para voltar a Q15, deslocamos **12 bits para a direita** (`>> 12`), que equivale a dividir por `4096`:

```python
y = mq12(x, g)   # internamente em C: (s32)(((long long)x * (long long)g) >> 12)
```

Exemplo real com `x = 16000` e `g = 2048` (`0,5×`):
- `16000 * 2048 = 32.768.000`
- `32.768.000 >> 12 = 32.768.000 / 4096 = 8000` (exatamente a metade!)

E por que `mq12` e `mq15` são melhores que escrever `(x * g) >> 12` na mão?
Porque `x * g` em 32 bits pode estourar quando `x` e `g` são grandes (ex.: `x = 32767` e `g = 70000` → `2.293.690.000 > 2.147.483.647`, vira número negativo e dá um estouro absurdo no áudio!). Já `mq12` e `mq15` multiplicam usando **64 bits** antes de fazer `>> 12` ou `>> 15`.

### 3.2 Divisão e Bit Shifts (`<<`, `>>`, `//`, `cdiv`) — O Guia Definitivo

Em áudio embarcado, **divisão inteira é a fonte número 1 de confusão e bugs sutis**. Entenda os 5 pontos abaixo:

#### Ponto 1: `>>` e `<<` são multiplicações/divisões por potências de 2 em 1 ciclo de CPU
- `x << 1` = `x * 2` · `x << 4` = `x * 16` · `x << 8` = `x * 256`
- `x >> 1` = `x / 2` · `x >> 4` = `x / 16` · `x >> 12` = `x / 4096`

| Expressão | Equivalente decimal | Exemplo com `x = 1000` |
|---|---|---|
| `x >> 1` | `x * 0,5` | `500` |
| `x >> 2` | `x * 0,25` | `250` |
| `x >> 3` | `x * 0,125` | `125` |
| `x + (x >> 1)` | `x * 1,5` | `1500` |
| `(x * 3) >> 2` | `x * 0,75` | `750` |

#### Ponto 2: A armadilha dos números negativos (`>>` vs `//` vs `/` em C)
Quando `x` é **positivo**, `x >> 1`, `x // 2` e `cdiv(x, 2)` dão o mesmo resultado.
Quando `x` é **negativo**, eles **divergem**:

| Operação | Resultado para `-5` e `2` | Regra de arredondamento |
|---|---|---|
| `-5 >> 1` (Python e C) | **`-3`** | Sempre arredonda para `-∞` (mais negativo) |
| `-5 // 2` (Python) | **`-3`** | Arredonda para `-∞` |
| `-5 / 2` (C — `//` transpilado!) | **`-2`** | **Trunca em direção a zero** |
| `cdiv(-5, 2)` (Python) | **`-2`** | Igual ao `/` do C (trunca em direção a zero) |

**O que fazer na prática?**
- Para dividir por **potência de 2** (`2, 4, 8, 16, ..., 4096`): use **`>>`** (mesmo resultado em Python e C, e é instantâneo na CPU).
- Se precisar dividir um número que **pode ser negativo** por um inteiro que **não é potência de 2** (ex.: `3` ou `10`): use **`cdiv(a, b)`** para que o simulador Python dê exatamente o mesmo valor que o firmware em C.
- Se `a` é garantidamente `>= 0` (como leitura de knob `0..1023`), `//` e `cdiv` coincidem.

#### Ponto 3: Como dividir por um número que NÃO é potência de 2 (sem usar `/`)
A CPU não gosta de dividir por `3`, `10`, `100` ou `1023` dentro de `process()` (uma divisão inteira custa bem mais ciclos que uma multiplicação + shift). O truque é **multiplicar pelo inverso em Q12 (`4096 / divisor`) e fazer `>> 12`**:

| Quer dividir por | Cálculo sem divisão | Erro |
|---|---|---|
| `3` | `(x * 1365) >> 12` | `1365/4096 = 0,33325` (`-0,02%`) |
| `5` | `(x * 819) >> 12` | `819/4096 = 0,19995` (`-0,02%`) |
| `10` | `(x * 410) >> 12` | `410/4096 = 0,10010` (`+0,10%`) |
| `100` | `(x * 41) >> 12` | `41/4096 = 0,01001` (`+0,10%`) |
| `1023` → `4095` (knob → Q12) | `(v << 2) + (v >> 8)` | É exatamente o que `knob_q12(ctx, k)` faz! |

Veja como `knob_q12` é esperto para `v = 0..1023`:
- Se `v = 0`: `(0 << 2) + (0 >> 8) = 0`.
- Se `v = 512`: `2048 + 2 = 2050` (quase metade de `4095`).
- Se `v = 1023`: `4092 + 3 = 4095` (fundo de escala exato, **zero divisões**!).

#### Ponto 4: Por que divisão de 64 bits não existe no chip
No `pi32v2` sem `libgcc`, escrever `(long long)a / b` faz o compilador tentar chamar `__divdi3` ou `__udivdi3`, que **não existem** — o build falha com símbolo indefinido.
- **Multiplicar em 64 bits e fazer `>>`**: sempre permitido (é o que `mq12`/`mq15` fazem).
- **Dividir em 64 bits**: proibido. Reduza os valores para caber em 32 bits (`s32`/`u32`) ou troque por multiplicação pelo inverso + shift.

#### Ponto 5: Truncamento e "travamento" em filtros e suavizadores
Imagine que você quer suavizar um ganho `cur` até `target = 4096`, usando a fórmula ingênua:
```python
cur = cur + ((target - cur) >> 7)    # PROBLEMA!
```
Quando `cur` chega em `3970`, a diferença é `4096 - 3970 = 126`.
Quanto vale `126 >> 7` (`126 / 128`) em inteiros? **`0`!**
Resultado: `cur` **trava para sempre em `3970`** e nunca chega em `4096`!

A solução (usada em `glide8`) é guardar o estado multiplicado por **`256` (`<< 8`)**:
```python
st.gain_x256 = glide8(st.gain_x256, target_q12, 7)
# internamente: cur_x256 + (((target << 8) - cur_x256) >> 7)
g = st.gain_x256 >> 8
```
Agora `1` passo de `target` vale `256` internamente: o suavizador só para a menos de `0,5` unidade do alvo (imperceptível!).

### 3.3 Estouro de 32 bits (Overflow) e `s16` no buffer
- Um inteiro `s32` cabe entre **`-2.147.483.648` e `+2.147.483.647`**.
- Se você fizer `100000 * 100000`, o resultado (`10.000.000.000`) não cabe em `s32`: em C ele "dá a volta" para um número aleatório e gera estouro/ruído alto.
- O simulador Python do **Tank-G FX Studio** levanta `Overflow32` automaticamente se `mq12`, `mq15` ou `mul32` estourarem `s32` — **antes** de você gravar na pedaleira!
- Buffers de delay usam `s16` (`-32768..+32767`). Antes de escrever `buf[idx] = ...`, **sempre** passe o valor por `soft_clip()` ou `clamp_s(val, 32767)`.

---

## 4. Blocos de construção de DSP (com a matemática explicada)

### 4.1 Suavização de parâmetros (`glide8`)
Girar um knob de `0` para `1000` instantaneamente gera degraus no áudio (*zipper noise*, aquele chiado/estalinho). `glide8(cur_x256, target, shift)` cria uma rampa exponencial:
- `shift = 6` → constante de tempo ≈ `64 / 44100 ≈ 1,45 ms` (bem rápido)
- `shift = 7` → ≈ `128 / 44100 ≈ 2,9 ms` (padrão para volume, drive e tone)
- `shift = 10` → ≈ `1024 / 44100 ≈ 23 ms` (ótimo para tempo de delay estilo fita)

### 4.2 Overdrive / Distorção (`soft_clip`)
`soft_clip(x)` funciona assim:
- Se `|x| <= 24576`: devolve `x` sem mexer (**totalmente limpo**).
- Se `|x| >= 40960`: devolve `±32767` (teto suave).
- Entre `24576` e `40960`: calcula `d = |x| - 24576` e devolve `24576 + d - ((d * d) >> 15)` — uma curva parabólica que arredonda os picos sem os estalos ásperos de um corte seco.

Receita típica de Overdrive:
1. Pré-ganho: `drive = 4096 + (knob_q12(ctx, KNOB_GAIN) << 2)` (`1×` até `~5×`).
2. Saturação: `sat = soft_clip(mq12(x, drive))`.
3. Filtro passa-baixa pós-saturação para domar o "abelhudinho" dos harmônicos altos.
4. Volume de saída: `mq12(sat, level_q12)`.

### 4.3 Filtros de 1 polo (Passa-Baixa e Passa-Alta)
O passa-baixa de 1 polo é uma média móvel exponencial:
```python
st.lp = lp_next(st.lp, x, coeff_q15)
# Equivale a: st.lp = st.lp + mq15(x - st.lp, coeff_q15)
```
Intuição: a cada amostra, o filtro anda uma fração (`coeff_q15 / 32768`) em direção à entrada `x`.
- Se `coeff_q15` é pequeno (`600` ≈ `1,8%`), o filtro é lento e só deixa graves passarem.
- Se `coeff_q15` é grande (`32000` ≈ `98%`), o filtro segue quase tudo e deixa o som brilhante.

| `coeff_q15` | Frequência de corte (`fc`) | Efeito audível |
|---|---|---|
| `600` | `~130 Hz` | Muito escuro / sub-grave |
| `2200` | `~480 Hz` | Bem abafado / quente |
| `4500` | `~1,0 kHz` | Médio fechado |
| `9600` | `~2,4 kHz` | Corte suave de brilho (bom p/ overdrive) |
| `18000` | `~5,6 kHz` | Repetição de eco analógico |
| `28000` | `~13,6 kHz` | Quase aberto |

Para dar mais controle musical no knob de Tone (o ouvido percebe oitavas, não Hz linear), aplicamos uma **curva quadrática** sem `float`:
```python
k = ctx.knob[KNOB_TREBLE]          # 0..1023
curved = (k * k) >> 10             # 0..1023, mas metade do curso dá ~256 (mais resolução nos graves!)
coeff = 1200 + ((curved * 28000) >> 10)
```

E para fazer um **passa-alta (High-Pass)** que tira graves embolados ou DC:
```python
st.hp_lp = lp_next(st.hp_lp, x, 900)   # isola os graves (< ~200 Hz)
sem_graves = x - st.hp_lp              # subtrai os graves -> sobram médios e agudos!
```

### 4.4 LFO e Modulação (`u32` + `sin_q12`)
Um LFO é um acumulador de fase de 32 bits sem sinal (`0 .. 4.294.967.295` = `1` ciclo completo):
- A cada amostra, fazemos `st.lfo_phase = (st.lfo_phase + st.lfo_step) & 0xFFFFFFFF`.
- Quando passa de `2^32 - 1`, volta sozinho para `0` (um novo ciclo, sem `if`!).
- Em C, como `lfo_phase` é `u32`, esse wrap-around já é nativo do hardware.
- **Cálculo do passo:** `lfo_step = int(freq_hz * 2^32 / 44100) ≈ freq_hz * 97391`.
  - `1 Hz` → `97391`
  - `4 Hz` → `389564`
  - `8 Hz` → `779128`
- `sin_q12(fase)` devolve uma senoide parabólica de **`-4096` a `+4096`**.

Exemplo de **Trêmolo**:
```python
unipolar = (sin_q12(st.lfo_phase) + 4096) >> 1     # mapeia [-4096..+4096] -> [0..4096]
gain = 4096 - mq12(depth_q12, 4096 - unipolar)     # depth=4096 varia 0..1x; depth=0 fica 1x
L[i] = mq12(L[i], gain)
```
E se quiser **Auto-Pan estéreo**, use a fase invertida no canal direito: `sin_q12((st.lfo_phase + 0x80000000) & 0xFFFFFFFF)`!

### 4.5 Buffer circular e interpolação fracionária (`read_delay_q4`)
Um eco de `0,5 s` precisa guardar `0,5 * 44100 = 22050` amostras. Arredondamos para a próxima potência de 2: **`32768`** (`64 KiB` de `s16`, ≈ `0,74 s`).
Com `MASK = 32767`:
- `(write_idx + 1) & MASK` dá a volta ao chegar no final **sem `if` e sem `%`**.
- Para variar o tempo de eco suavemente sem estalos, guardamos o atraso em **Q4** (`1/16` de amostra). Os bits de cima (`delay_q4 >> 4`) dão a amostra inteira e os 4 bits de baixo (`delay_q4 & 15`) dão a fração `frac` de `0..15`:
  ```python
  s0 = buf[idx0]
  s1 = buf[idx1]
  tap = s0 + (((s1 - s0) * frac) >> 4)   # é exatamente o que read_delay_q4() faz!
  ```
- **Eco estéreo:** leia um segundo *tap* em `3/4` do tempo (`(delay_cur_q4 * 3) >> 2`) para o canal direito — zero memória extra e sensação imediata de amplitude!
- **Chorus/Vibrato:** é o mesmo buffer circular, mas com atraso curto (`5` a `25 ms` = `220` a `1100` amostras) variado por um LFO lento (`0,3` a `2 Hz`).

---

## 5. Exemplo completo passo a passo (Drive + Eco com Footswitches B e C)

Você pode criar um efeito novo no **Tank-G FX Studio** (`+ Novo Efeito`), colar o código abaixo, salvar e clicar em **▶ Testar Código no Áudio Fixo** escolhendo uma das **guitarras DI reais**:

```python
# SPDX-License-Identifier: GPL-3.0-only
# Drive suave + Eco estéreo em um único slot Python.
#   Footswitch A: Bypass / Ativo
#   Footswitch B: Boost de ganho ON/OFF (anel B âmbar)
#   Footswitch C: Eco ON/OFF (anel C azul)
from tankgfx.fixed import *

USE_MASTER = True
KNOBS = ["GAIN", "TREBLE", "VOLUME", "DLY_TIME", "DLY_MIX", "MIDDLE"]
DEFAULT_KNOBS = {
    "GAIN": 550, "TREBLE": 650, "VOLUME": 550,
    "DLY_TIME": 350, "DLY_MIX": 400, "MIDDLE": 450,
}

ECHO_BUF_LEN = 32768
ECHO_MASK = ECHO_BUF_LEN - 1
ECHO_MIN_SAMPLES = 2205       # 50 ms
ECHO_SPAN_SAMPLES = 26800     # soma até ~0,6 s (total ~0,65 s)
ECHO_DAMP_Q15 = 16000         # cada repetição perde agudos (~4,7 kHz)

STATE = {
    "drive_target_q12": 4096,
    "drive_x256": 4096 << 8,
    "tone_target_q15": 18000,
    "tone_x256": 18000 << 8,
    "level_target_q12": 3072,
    "level_x256": 3072 << 8,
    "lp_drive": 0,
    "write_idx": 0,
    "delay_target_q4": (ECHO_MIN_SAMPLES + 8000) << 4,
    "delay_cur_q4": (ECHO_MIN_SAMPLES + 8000) << 4,
    "mix_target_q12": 1600,
    "mix_x256": 0,
    "fb_target_q12": 1800,
    "fb_x256": 0,
    "damp_lp": 0,
    "boost_on": 0,
    "echo_on": 1,
}


def init(ctx):
    st = ctx.state
    st.buf = zeros(ECHO_BUF_LEN)    # aloca 64 KiB em ram_a automaticamente
    st.drive_target_q12 = 6144
    st.drive_x256 = 6144 << 8
    st.tone_target_q15 = 18000
    st.tone_x256 = 18000 << 8
    st.level_target_q12 = 3072
    st.level_x256 = 3072 << 8
    st.lp_drive = 0
    st.write_idx = 0
    st.delay_target_q4 = (ECHO_MIN_SAMPLES + 8000) << 4
    st.delay_cur_q4 = st.delay_target_q4
    st.mix_target_q12 = 1600
    st.mix_x256 = 1600 << 8
    st.fb_target_q12 = 1800
    st.fb_x256 = 1800 << 8
    st.damp_lp = 0
    st.boost_on = 0
    st.echo_on = 1
    ctx.rgb[0][0] = 64
    ctx.rgb[0][1] = 24
    ctx.rgb[0][2] = 0
    ctx.rgb[2][0] = 0
    ctx.rgb[2][1] = 24
    ctx.rgb[2][2] = 64


def control(ctx):
    st = ctx.state
    # 1. Drive: 1.0x .. ~5.0x (+50% quando Boost B está ligado)
    drive = 4096 + (knob_q12(ctx, KNOB_GAIN) << 2)
    if st.boost_on:
        drive = drive + (drive >> 1)
    st.drive_target_q12 = drive

    # 2. Tone: curva quadrática para mais controle nos graves
    tone_k = ctx.knob[KNOB_TREBLE]
    curved = (tone_k * tone_k) >> 10
    st.tone_target_q15 = 1200 + ((curved * 28000) >> 10)

    # 3. Volume: 0 .. 1.5x
    st.level_target_q12 = (knob_q12(ctx, KNOB_VOLUME) * 6144) >> 12

    # 4. Eco: tempo, mix e feedback (limitado a ~83% para sempre decair)
    samples = ECHO_MIN_SAMPLES + ((ctx.knob[KNOB_DLY_TIME] * ECHO_SPAN_SAMPLES) >> 10)
    st.delay_target_q4 = samples << 4
    st.mix_target_q12 = knob_q12(ctx, KNOB_DLY_MIX) if st.echo_on else 0
    st.fb_target_q12 = (knob_q12(ctx, KNOB_MIDDLE) * 3400) >> 12


def process(ctx, L, R, n):
    st = ctx.state
    buf = st.buf
    for i in range(n):
        # Suavização dos parâmetros (evita estalos ao girar knobs)
        st.drive_x256 = glide8(st.drive_x256, st.drive_target_q12, 7)
        st.tone_x256 = glide8(st.tone_x256, st.tone_target_q15, 7)
        st.level_x256 = glide8(st.level_x256, st.level_target_q12, 7)
        st.delay_cur_q4 = st.delay_cur_q4 + ((st.delay_target_q4 - st.delay_cur_q4) >> 10)
        st.mix_x256 = glide8(st.mix_x256, st.mix_target_q12, 7)
        st.fb_x256 = glide8(st.fb_x256, st.fb_target_q12, 7)

        # Cadeia de drive (entrada é mono: processa L[i] e depois abre estéreo no eco)
        sat = soft_clip(mq12(L[i], st.drive_x256 >> 8))
        st.lp_drive = lp_next(st.lp_drive, sat, st.tone_x256 >> 8)
        dry = mq12(st.lp_drive, st.level_x256 >> 8)

        # Leituras do eco: principal no canal L, 3/4 do tempo no canal R
        tap_l = read_delay_q4(buf, ECHO_MASK, st.write_idx, st.delay_cur_q4)
        tap_r = read_delay_q4(buf, ECHO_MASK, st.write_idx, (st.delay_cur_q4 * 3) >> 2)

        # Escrita do feedback filtrado (limpa/amortece agudos a cada repetição)
        fb_in = dry + mq12(tap_l, st.fb_x256 >> 8)
        st.damp_lp = lp_next(st.damp_lp, fb_in, ECHO_DAMP_Q15)
        buf[st.write_idx] = soft_clip(st.damp_lp)
        st.write_idx = (st.write_idx + 1) & ECHO_MASK

        mix = st.mix_x256 >> 8
        L[i] = soft_clip(dry + mq12(tap_l, mix))
        R[i] = soft_clip(dry + mq12(tap_r, mix))


def on_tap(ctx, button):
    st = ctx.state
    if button == FX_BTN_A:
        ctx.bypassed = ctx.bypassed ^ 1
    elif button == FX_BTN_B:
        st.boost_on = st.boost_on ^ 1
        ctx.rgb[1][0] = 64 if st.boost_on else 0
        ctx.rgb[1][1] = 44 if st.boost_on else 0
        ctx.rgb[1][2] = 0
    elif button == FX_BTN_C:
        st.echo_on = st.echo_on ^ 1
        ctx.rgb[2][0] = 0
        ctx.rgb[2][1] = 24 if st.echo_on else 0
        ctx.rgb[2][2] = 64 if st.echo_on else 0
```

---

## 6. Checklist antes de gravar na pedaleira

1. **Zero `float` e zero `/` decimal:** sempre use inteiros, `>>`, `//` (positivos) ou `cdiv(a, b)` (pode ser negativo).
2. **Nada de bibliotecas externas:** apenas `from tankgfx.fixed import *`.
3. **Teste no Tank-G FX Studio com guitarra DI real:** confira se `Clips = 0` e se o nível de saída fica saudável (entre `-12 dBFS` e `-1 dBFS`).
4. **Rode `Compilar + fsim2`:** precisa passar com `0 warnings`, `undef=0`, `.data=00000000`, `.bss <= 0x4000` e `ALL PASSED`.
5. **Depois de gravar**, clique em **Ler Relatório** (ou rode `python tgfx.py report`): confira se `overruns de áudio = 0` e se a CPU de pico está bem abaixo de `85%`.
6. Os efeitos escritos manualmente em C (`posthaze.c` e `harmonist.c`) **nunca** são sobrescritos pelo transpilador Python.
