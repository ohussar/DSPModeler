# Referência Completa de Funções e Constantes

Esta documentação descreve **todas** as funções, tipos, structs e constantes disponíveis para programar efeitos na **M-VAVE Tank-G v2**:
- **Python (`from tankgfx.fixed import *`)**: usado tanto no simulador offline do PC (`Tank-G FX Studio` / `tgfx.py proto`) quanto nos slots `slots_py/*.py` transpilados para C.
- **C bare-metal (`tg_types.h`, `fx_api.h`, `fx_dsp.h`)**: executado diretamente no chip AC791N / WL82 (`pi32v2`, 360 MHz, sem FPU, sem `libc`).

Legenda de disponibilidade na coluna **Onde usar**:
- **`PY + C (transpila)`**: funciona no simulador Python **e** é convertido automaticamente para C em `slots_py/*.py`.
- **`Só PC / simulação`**: roda em Python (ex.: usa `float` ou `math` para calcular coeficientes/conversões); **não** chame dentro de `process()` em um slot que será transpilado.
- **`Só C (firmware)`**: função ou struct disponível diretamente em `firmware/fx_dsp.h` / `fx_api.h` / `tg_types.h`.

---

## 1. Constantes de áudio, knobs e botões

| Nome | Valor | Onde usar | Descrição |
|---|---|---|---|
| `FS` / `FX_SAMPLE_RATE` | `44100` | `PY` / `C` | Taxa de amostragem do codec I2S (Hz). |
| `BLOCK` / `FX_BLOCK_FRAMES` | `64` | `PY` / `C` | Quantidade de amostras (frames estéreo) por bloco (~`1,451 ms`). |
| `FX_STATE_SIZE` | `2048` | `C` | Tamanho máximo de `ctx->state` (2 KiB, zerado automaticamente antes de `init`). |
| `FX_RAM_A_SIZE` | `0x28000` (160 KiB) | `C` | Arena exclusiva de DSP `ctx->ram_a` (não zerada automaticamente). |
| `FX_RAM_B_SIZE` | `0x30000` (192 KiB) | `C` | Arena exclusiva de DSP `ctx->ram_b` (não zerada automaticamente). |
| `FX_BTN_A`, `FX_BTN_B`, `FX_BTN_C`, `FX_BTN_D` | `0, 1, 2, 3` | `PY + C (transpila)` | Índices dos footswitches `A, B, C, D` recebidos em `on_tap` / `on_hold`. |
| `KNOB_NAMES` | lista de 16 strings | `Só PC / simulação` | Nomes dos 16 canais dos dois multiplexadores 4051 na ordem física do ADC. |
| `KNOB_BIT(k)` | `(1u << (k))` | `Só C (firmware)` | Cria a máscara de bits para `FX_BANKS[i].knobs`. |
| `SEG_A`, `SEG_B`, `SEG_C`, `SEG_D`, `SEG_H`, `SEG_P`, `SEG_DASH`, `SEG_DOT` | máscaras `u8` | `PY + C (transpila)` | Padrões de 7 segmentos (bits `0..6` = `a..g`, bit `7` = ponto decimal). |

### Tabela de Knobs (constante, string e rótulo físico)

Use a coluna **Constante (`PY`/`C`)** dentro do código (`ctx.knob[KNOB_GAIN]`, `knob_val(ctx, KNOB_GAIN)`) e a coluna **String** nas configurações de topo (`KNOBS`, `KNOB_LABELS`, `KNOB_RANGES`, `KNOB_CHOICES`, `DEFAULT_KNOBS`).

| Índice | Constante (`PY` / `C`) | String (para `KNOBS` / dicts) | Rótulo físico na pedaleira | Observação |
|---|---|---|---|---|
| `0` | `KNOB_MASTER` | `"MASTER"` | *MASTER* | Reservado ao motor quando `USE_MASTER = True` (ganho `0..2×`, unidade em `512` + `soft_clip`). |
| `1` | `KNOB_RVB_DECAY` | `"RVB_DECAY"` | *RVB DECAY* | Canal 1 do MUX1 (`0..1023`). |
| `2` | `KNOB_RVB_MIX` | `"RVB_MIX"` | *RVB MIX* | Canal 2 do MUX1 (`0..1023`). |
| `3` | `KNOB_MOD_SPEED` | `"MOD_SPEED"` | *MOD SPEED* | Canal 3 do MUX1 (`0..1023`). |
| `4` | `KNOB_IR_CAB` | `"IR_CAB"` | *IR CAB* | Canal 4 do MUX1 (`0..1023`). |
| `5` | `KNOB_DLY_MIX` | `"DLY_MIX"` | *DLY MIX* | Canal 5 do MUX1 (`0..1023`). |
| `6` | `KNOB_DLY_TIME` | `"DLY_TIME"` | *DLY TIME* | Canal 6 do MUX1 (`0..1023`). |
| `7` | `KNOB_MOD_FX` | `"MOD_FX"` | *MOD FX* | Canal 7 do MUX1 (`0..1023`). |
| `8` | `KNOB_VOLUME` | `"VOLUME"` | *VOLUME* | Canal 0 do MUX2 (`0..1023`). |
| `9` | `KNOB_GAIN` | `"GAIN"` | *GAIN* | Canal 1 do MUX2 (`0..1023`). |
| `10` | `KNOB_MIDDLE` | `"MIDDLE"` | *MIDDLE* | Canal 2 do MUX2 (`0..1023`). |
| `11` | `KNOB_NOISE_GATE` | `"NOISE_GATE"` | *NOISE GATE* | Canal 3 do MUX2 (`0..1023`). |
| `12` | `KNOB_BASS` | `"BASS"` | *BASS* | Canal 4 do MUX2 (`0..1023`). |
| `13` | `KNOB_TYPE` | `"TYPE"` | *TYPE* | Canal 5 do MUX2 (`0..1023`). |
| `14` | `KNOB_TREBLE` | `"TREBLE"` | *TREBLE* | Canal 6 do MUX2 (`0..1023`). |
| `15` | `KNOB_NC` | `"NC"` | *(não conectado)* | Canal livre/não ligado no hardware; **não usar**. |

> Dica: nas strings de configuração (`KNOBS`, `KNOB_LABELS`, etc.) você também pode escrever `"KNOB_GAIN"` ou em minúsculas (`"gain"`), mas o padrão recomendado é a string exata em maiúsculas da tabela acima (ex.: `"GAIN"`).

### Variáveis de configuração de knobs no topo do slot Python

| Variável | Tipo / Formato | Onde atua | Descrição |
|---|---|---|---|
| `USE_MASTER` | `bool` (padrão `True`) | `PY + C + UI` | Se `True`, o motor aplica `KNOB_MASTER` (`0..2×`) + `soft_clip()` na saída. |
| `KNOBS` | `list[str]` ou `dict[str, str]` | `PY + C + UI` | Declara quais knobs o efeito usa (ex.: `["GAIN", "TYPE"]` ou `{"GAIN": "Drive", "TYPE": "Modo"}` já com labels). |
| `KNOB_LABELS` | `dict[str, str]` | `UI` + comentário `.h` | Nome funcional exibido na interface web e no cabeçalho `.h` gerado (ex.: `{"GAIN": "Drive"}`). |
| `KNOB_RANGES` | `dict[str, tuple]` | `PY + C + UI` | Faixa e escala do knob: `(min, max)` (`"int"`), `(min, max, "snap")` (inteiro com histerese `±10` ADC) ou `(min, max, "q12"\|"q15"\|"q8"\|"q4")`. |
| `KNOB_CHOICES` | `dict[str, list[str]]` | `UI` (somente visual) | Lista de rótulos para exibir como dropdown sincronizado com o slider `snap` (ex.: `{"TYPE": ["Limpo", "Suave", "Duro"]}`). |
| `DEFAULT_KNOBS` | `dict[str, int\|float]` | `PY + UI` | Posição inicial dos knobs no simulador e na interface (na escala de `KNOB_RANGES`, ou `0..1023` se sem range). |
| `BUTTON_LABELS` | `dict[str, str]` | `UI` | Rótulos amigáveis exibidos no configurador de footswitches (**Press / Hold** de `A..D`) para ações extras de `on_tap` / `on_hold` (ex.: `{"tap_b": "Tap Tempo", "hold_c": "Congelar"}`). |

### Configurando Footswitches (`on_tap`, `on_hold` e `BUTTON_LABELS`)

Em cada cadeia, a interface **Tank-G FX Studio** permite remapear livremente o **Press (toque curto)** e o **Hold (~0,6 s)** de cada footswitch físico (**A, B, C, D**) para qualquer função de cada pedal — incluindo **Bypass**, **Focar Knobs** (em cadeia) ou **Nenhum** (caso não queira bypass em nenhum botão; o pedal fica sempre ativo).

Em um slot Python, você pode nomear as ações extras declarando `BUTTON_LABELS`:

```python
BUTTON_LABELS = {
    "tap_b": "Tap Tempo",
    "hold_c": "Congelar Cauda",
}

def on_tap(ctx, button):
    if button == FX_BTN_B:
        ...

def on_hold(ctx, button):
    if button == FX_BTN_C:
        ...
```

> As chaves válidas em `BUTTON_LABELS` são `tap_a`..`tap_d` e `hold_a`..`hold_d`. O mapeamento escolhido na interface é salvo em `banks.json`, enviado ao vivo via USB-MIDI SysEx (`0x06` / `0x01`) e persistido na Flash NOR da pedaleira.

---

## 2. O contexto `ctx` (`struct fx_ctx`)

Passado pelo motor para todos os callbacks (`init`, `control`, `process`, `on_tap`, `on_hold`):

| Campo | Tipo | Descrição |
|---|---|---|
| `ctx.state` | `void*` / `SimpleNamespace` | Memória persistente do efeito (2 KiB em C, zerada ao trocar de banco). Costumamos criar o apelido `st = ctx.state`. |
| `ctx.ram_a` | `void*` | Buffer de DSP de 160 KiB (`s16[81920]`). Não é zerado automaticamente; use `zeros(N)` ou `fx_zero()`. |
| `ctx.ram_b` | `void*` | Buffer de DSP de 192 KiB (`s16[98304]`). Não é zerado automaticamente. |
| `ctx.knob[k]` | `u16` (`0..1023`) | Valor filtrado do knob `k` (indexe com `KNOB_*`). |
| `ctx.knob_changed` | `u16` | Máscara de bits dos knobs que se moveram desde o último `control()`. |
| `ctx.bank` | `u8` | Índice do banco ativo (`0..FX_NUM_BANKS-1`). |
| `ctx.bypassed` | `u8` | `1` = pedal em bypass (áudio seco unitário), `0` = efeito ativo. |
| `ctx.rgb[4][3]` | `u8` (`0..255`) | Cor `{R, G, B}` dos 4 anéis RGB (`0=A, 1=B, 2=C, 3=D`). Recomenda-se usar `0..64`. |
| `ctx.popup_t` | `u16` | Quando `> 0`, mostra `ctx.popup_seg` no display de 7 segmentos por esse número de blocos (`~689` = 1 s). |
| `ctx.popup_seg` | `u8` | Máscara de 7 segmentos exibida durante `popup_t`. |
| `ctx.dbg[4]` | `u32` | 4 valores livres exportados para `STAT[48..51]` e lidos em `python tgfx.py report`. |

---

## 3. Multiplicação, divisão e ponto fixo

### `mq12(a, b)`
- **Onde usar:** `PY + C (transpila)`
- **Equivalente C:** `mq12(s32 a, s32 b)` em `tg_types.h`
- **O que faz:** Calcula `(a * b) >> 12` usando produto interno de **64 bits** antes do shift (evita estouro intermediário de 32 bits). Em Q12, **`4096` = `1,0×`**.
- **Quando usar:** Aplicar ganhos, mix *wet/dry*, feedback, janelas e senoides.
```python
metade = mq12(x, 2048)       # x * 0,5
normal = mq12(x, 4096)       # x * 1,0
mais50 = mq12(x, 6144)       # x * 1,5
```

### `mq15(a, b)`
- **Onde usar:** `PY + C (transpila)`
- **Equivalente C:** `mq15(s32 a, s32 b)` em `tg_types.h`
- **O que faz:** Calcula `(a * b) >> 15` usando produto interno de **64 bits** antes do shift. Em Q15, **`32768` = `1,0×`** (ou **`16384` = `0,5×`**).
- **Quando usar:** Coeficientes de filtro (`lp_next`, passa-baixa/passa-alta) e fatores precisos entre `0` e `1`.
```python
metade = mq15(x, 16384)      # x / 2
```

### `cdiv(a, b)`
- **Onde usar:** `PY + C (transpila)` (em C vira `((a) / (b))`)
- **O que faz:** Divisão inteira com **truncamento em direção a zero**, idêntica ao operador `/` do C.
- **Por que existe:** Em Python, `-5 // 2` dá `-3` (arredonda para `-∞`), mas em C `-5 / 2` dá **`-2`**. Use `cdiv(a, b)` quando `a` puder ser negativo e o divisor não for potência de 2.
```python
cdiv(-5, 2)   # -2 (igual ao C!)
cdiv(5, 2)    #  2
```

### `mul32(a, b)`
- **Onde usar:** `Só PC / simulação`
- **O que faz:** Multiplica `a * b` verificando se o resultado cabe em `s32` (`±2.147.483.647`). Se não couber (com `STRICT` ativo), levanta `Overflow32` — exatamente onde o C sofreria *wrap-around* silencioso.

### `chk32(value, what="valor")` e `set_strict(flag)` e `Overflow32`
- **Onde usar:** `Só PC / simulação`
- **O que fazem:** Ferramentas de segurança do simulador Python.
  - `chk32(value, what)` verifica se `value` cabe em `s32` e levanta `Overflow32` caso contrário.
  - `set_strict(False)` desliga a verificação estrita (não recomendado durante desenvolvimento).
  - `Overflow32` é a exceção levantada quando um cálculo estouraria `s32` no firmware C.

### `fx_abs(x)` (ou `abs(x)`)
- **Onde usar:** `PY + C (transpila)`
- **Equivalente C:** `fx_abs(s32 x)` em `fx_dsp.h`
- **O que faz:** Devolve o valor absoluto de `x` (`-x` se `x < 0`, senão `x`). Nunca use `abs()` da `libc` em C diretamente — o transpilador já mapeia ambos para `fx_abs()`.

### `clamp_s(x, lim)`
- **Onde usar:** `PY + C (transpila)`
- **Equivalente C:** `clamp_s(s32 x, s32 lim)` em `tg_types.h`
- **O que faz:** Limita `x` ao intervalo simétrico **`[-lim, +lim]`** (*hard clip* se `lim` for menor que o sinal).
```python
y = clamp_s(x, 32767)    # garante que cabe em s16 sem estourar
y = clamp_s(x, 24576)    # corte seco (hard clip) em -2,5 dBFS
```

### `soft_clip(x)`
- **Onde usar:** `PY + C (transpila)`
- **Equivalente C:** `soft_clip(s32 x)` em `tg_types.h`
- **O que faz:** Saturação suave (parabólica):
  - `|x| <= 24576` (`~ -2,5 dBFS`): **linear**, não altera o som.
  - `24576 < |x| < 40960`: arredonda suavemente usando `24576 + d - ((d * d) >> 15)`.
  - `|x| >= 40960`: limita em **`±32767`**.
- **Quando usar:** Overdrive, proteção contra clipping na saída e antes de gravar em buffers `s16`.

### `s24(x)`
- **Onde usar:** `PY + C (transpila)`
- **Equivalente C:** `s24(u32 x)` em `tg_types.h`
- **O que faz:** Estende o sinal de um inteiro de 24 bits para 32 bits (formato bruto vindo do barramento I2S `ALNK0`).

---

## 4. Casts de tipo (largura inteira do C)

| Função | Faixa | Onde usar | Equivalente C | Uso típico |
|---|---|---|---|---|
| `i32(value)` | `-2^31 .. 2^31-1` | `PY + C (transpila)` | `(s32)(value)` | Emula o *wrap-around* de 32 bits com sinal do C. |
| `s32(value)` | `-2^31 .. 2^31-1` | `PY + C (transpila)` | `(s32)(value)` | Cast explícito para inteiro 32 bits com sinal. |
| `u32(value)` | `0 .. 2^32-1` | `PY + C (transpila)` | `(u32)(value)` | Acumuladores de fase de LFO, máscaras e contadores sem sinal. |
| `s16(value)` | `-32768 .. 32767` | `PY + C (transpila)` | `(s16)(value)` | Amostras armazenadas em buffers circulares de delay/reverb. |
| `u16(value)` | `0 .. 65535` | `PY + C (transpila)` | `(u16)(value)` | Fases de 16 bits, valores de knob, `popup_t`. |
| `u8(value)` | `0 .. 255` | `PY + C (transpila)` | `(u8)(value)` | Flags, índices pequenos, cores RGB, `popup_seg`. |

---

## 5. Suavização, knobs e memória

### `knob_q12(ctx, k[, lo, hi])` e `knob_q15(ctx, k[, lo, hi])`
- **Onde usar:** `PY + C (transpila)`
- **Equivalente C:** `fx_knob_q12(const struct fx_ctx *ctx, u32 k)` e `fx_knob_map(...)` em `fx_api.h`
- **O que fazem:**
  - `knob_q12(ctx, k)` converte o knob `k` (`0..1023`) para **Q12 (`0..4095`)** sem divisão: `(v << 2) + (v >> 8)`.
  - `knob_q15(ctx, k)` converte o knob `k` (`0..1023`) para **Q15 (`0..32767`)**.
  - Com 4 argumentos (`lo, hi`, podendo ser `int` ou `float` constantes), mapeia o knob diretamente para `[q12(lo) .. q12(hi)]` ou `[q15(lo) .. q15(hi)]` — dobrado para inteiros na transpilação para C.
```python
mix_q12 = knob_q12(ctx, KNOB_DLY_MIX)           # 0 .. 4095
drive = knob_q12(ctx, KNOB_GAIN, 1.0, 5.0)      # Q12: 4096 .. 20480
coeff = knob_q15(ctx, KNOB_TREBLE, 0.05, 0.9)   # Q15: 1638 .. 29491
```

### `knob_range(ctx, k, lo, hi)` / `fx_knob_map(ctx, k, lo, hi)`
- **Onde usar:** `PY + C (transpila)`
- **Equivalente C:** `fx_knob_map(const struct fx_ctx *ctx, u32 k, s32 lo, s32 hi)` em `fx_api.h`
- **O que faz:** Mapeia o knob (`0..1023`) linearmente para a faixa inteira **`[lo .. hi]`** com pontas exatas (`0 -> lo`, `1023 -> hi`), usando apenas multiplicação inteira `1023 * 1049601 = 2^30 - 1` e shift `>> 30` (sem `float` e sem divisão). Aceita também faixas negativas ou invertidas (`hi < lo`).
```python
modo = knob_range(ctx, KNOB_TYPE, 0, 8)         # 0 .. 8
freq_hz = knob_range(ctx, KNOB_MIDDLE, 400, 1200)
```

### `knob_snap(ctx, k, lo, hi)` / `fx_knob_snap(ctx, k, lo, hi, &mem)`
- **Onde usar:** `PY + C (transpila)` + **Tank-G FX Studio**
- **Equivalente C:** `fx_knob_snap(const struct fx_ctx *ctx, u32 k, s32 lo, s32 hi, u8 *mem)` em `fx_api.h`
- **O que faz:** Converte o knob (`0..1023`) em um passo inteiro **`[lo .. hi]`** com **histerese automática de `±10` passos ADC** para evitar oscilação quando o potenciômetro fica parado na borda entre duas opções (ideal para seletores de `TYPE`, modo, escala, oitava, etc.).
  - Na transpilação para C, o campo `u8 _snap_<knob>` é criado automaticamente em `state` (iniciado em `0` = não inicializado; o primeiro giro/leitura já assume o passo exato sem travar).
  - Na interface web, o slider trava apenas em números inteiros (`step=1`) e posiciona o ADC no **centro** do degrau.
  - Limite: até `254` passos (`hi - lo + 1 <= 254`).
```python
def control(ctx):
    modo = knob_snap(ctx, KNOB_TYPE, 0, 3)   # 0, 1, 2 ou 3 com histerese +-10 ADC
```

### `KNOB_LABELS`, `KNOB_RANGES`, `KNOB_CHOICES` e `knob_val(ctx, k)`
- **Onde usar:** `PY + C (transpila)` + **Tank-G FX Studio**
- **O que fazem:** Permitem dar nomes funcionais aos knobs na interface web (mantendo o badge com o knob físico da pedaleira), declarar a faixa/snap de cada knob uma única vez no topo do arquivo Python e exibir opções nomeadas (dropdown) para seletores discretos:
  - `KNOB_LABELS = {"GAIN": "Drive", "TYPE": "Modo"}` *(ou use `KNOBS = {"GAIN": "Drive"}` diretamente)*
  - `KNOB_RANGES = {"TYPE": (0, 3, "snap"), "GAIN": (1.0, 5.0, "q12")}`
    - `(min, max)` com inteiros: escala `"int"` (retorna `min .. max` diretamente).
    - `(min, max, "snap")`: igual a `"int"`, porém com **histerese automática (`±10` ADC)** no firmware/simulador e slider travado em inteiros (`SNAP`) na interface web.
    - `(min, max, "q12" | "q15" | "q8" | "q4")`: converte os limites para ponto fixo na transpilação e exibe/permite digitar valores decimais humanos na interface web.
    - Com `KNOB_RANGES` definido para um knob, `DEFAULT_KNOBS` pode ser escrito **na própria escala do range** (ex.: `DEFAULT_KNOBS = {"GAIN": 2.5, "TYPE": 1}`).
  - `KNOB_CHOICES = {"TYPE": ["Limpo", "Overdrive", "Distortion", "Fuzz"]}` *(apenas metadado visual na UI; ignorado pelo transpilador C)*: cria um **dropdown** sincronizado com o slider snap na interface web (mesmo esquema usado no **Harmonist** para tonalidades, escalas e intervalos).
  - `knob_val(ctx, KNOB_X)`: lê o knob já convertido pelo range declarado em `KNOB_RANGES` (`fx_knob_map` para contínuos, `fx_knob_snap` para `"snap"`), ou o valor bruto `0..1023` se não houver range declarado.

```python
from tankgfx.fixed import *

KNOBS = ["TYPE", "GAIN", "VOLUME"]
KNOB_LABELS = {
    "TYPE": "Modo",
    "GAIN": "Drive",
    "VOLUME": "Saída",
}
KNOB_RANGES = {
    "TYPE": (0, 3, "snap"),          # inteiro 0..3 com histerese +-10 ADC
    "GAIN": (1.0, 5.0, "q12"),       # decimal na UI -> 4096..20480 no firmware
    "VOLUME": (0.0, 1.5, "q12"),     # decimal na UI -> 0..6144 no firmware
}
KNOB_CHOICES = {
    "TYPE": ["Limpo", "Suave", "Duro", "Oitava"],  # dropdown na UI
}
DEFAULT_KNOBS = {"TYPE": 1, "GAIN": 2.5, "VOLUME": 1.0}

def control(ctx):
    st = ctx.state
    st.modo = knob_val(ctx, KNOB_TYPE)     # chama fx_knob_snap(..., &st->_snap_type)
    st.drive = knob_val(ctx, KNOB_GAIN)    # chama fx_knob_map(..., 4096, 20480)
    st.vol = knob_val(ctx, KNOB_VOLUME)    # chama fx_knob_map(..., 0, 6144)

def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        x = mq12(L[i], st.drive)
        if st.modo == 1:
            x = soft_clip(x)
        elif st.modo == 2:
            x = clamp_s(x, 12000)
        elif st.modo == 3:
            x = abs(x)
        y = clamp_s(mq12(x, st.vol), 32767)
        L[i] = y
        R[i] = y
```

### `glide8(cur_x256, target, shift)`
- **Onde usar:** `PY + C (transpila)`
- **Equivalente C:** `fx_glide8(s32 cur_x256, s32 target, u32 shift)` em `fx_dsp.h`
- **O que faz:** Suaviza um parâmetro em direção a `target`, guardando o valor atual multiplicado por `256` (`cur_x256`) para **não travar** por truncamento inteiro.
- **Conta:** `cur_x256 + (((target << 8) - cur_x256) >> shift)`.
- **Tempos típicos (a 44,1 kHz):** `shift=6` ≈ `1,5 ms` · `shift=7` ≈ `2,9 ms` · `shift=10` ≈ `23 ms`.
```python
st.gain_x256 = glide8(st.gain_x256, st.target_q12, 7)
g = st.gain_x256 >> 8
```

### `zeros(n)` / `fx_zero(dst, bytes)` / `mem_zero(dst, bytes)`
- **Onde usar:**
  - `zeros(n)` em Python (`init(ctx)`): no simulador cria `[0] * n`; no transpilador aloca `s16 <campo>[n]` automaticamente em `ram_a` (ou `ram_b`) e gera `fx_zero(...)`.
  - `fx_zero(dst, bytes)` / `mem_zero(dst, bytes)` em C: zera memória com loop `volatile` seguro (impede o `clang -fno-builtin` de gerar chamada indefinida a `memset()`).

### `knob_index(name)`
- **Onde usar:** `Só PC / simulação`
- **O que faz:** Aceita `'GAIN'`, `'KNOB_GAIN'`, `'gain'` ou `'0'..'15'` e devolve o índice inteiro `0..15` (usado pelo `tgfx.py proto` e pela interface web).

---

## 6. Filtros e Equalização

### `lp_next(state, x, coeff_q15)` / `fx_lp1(&state, input, coeff_q15)`
- **Onde usar:** `PY + C (transpila)`
- **O que faz:** Um passo do **filtro passa-baixa de 1 polo**: `state + mq15(x - state, coeff_q15)`.
  - `coeff_q15` controla o corte: `~600` (`130 Hz`), `~2200` (`480 Hz`), `~4500` (`1 kHz`), `~16700` (`5 kHz`), `32768` (aberto).
  - **Passa-baixa:** use o próprio valor retornado (`L[i] = st.lp`).
  - **Passa-alta:** subtraia da entrada (`L[i] = x - st.lp`).
```python
st.lp = lp_next(st.lp, L[i], 9600)
L[i] = st.lp              # LP (~2,4 kHz)
```

### `eq_dip_lr(st, left, right, freq_hz, gain_db, q=2.0, fs=44100)`
- **Onde usar:** `PY + C (transpila)` *(em Python usa RBJ float; ao transpilar para C, vira automaticamente `fx_biquad_peaking` + `fx_biquad_process_lr` 100% inteiros em Q12, com cache de coeficientes em `st`)*
- **O que faz:** Aplica um filtro **peaking / dip** estéreo em uma frequência específica (`freq_hz`) com ganho em dB (`gain_db < 0` corta/faz *dip*, `> 0` reforça) e largura `q`. Guarda automaticamente a memória do filtro em `st` e devolve **`(novo_L, novo_R)`**.
```python
L[i], R[i] = eq_dip_lr(st, L[i], R[i], 1000, -6, q=2.0)
```

### `biquad_peaking_q12(freq_hz, gain_db, q=2.0, fs=44100)`
- **Onde usar:** `Só PC / simulação` (para calcular coeficientes e colar no slot!)
- **O que faz:** Devolve a tupla de 5 coeficientes inteiros **`(b0, b1, b2, a1, a2)`** em Q12 (`4096 = 1,0`) pela fórmula RBJ *Audio EQ Cookbook*.

### `fx_biquad_peaking(&bq, freq_hz, gain_db, q_x10)` e `fx_biquad_process_lr(&bq, &L, &R)`
- **Onde usar:** `Só C (firmware)` (`firmware/fx_dsp.h`)
- **O que fazem:** Versão **100% inteira (Q12)** do filtro peaking/dip estéreo — sem `float`, sem `libc` e sem divisão de 64 bits.
  - `freq_hz`: `50 .. 16000 Hz`
  - `gain_db`: `-18 .. +18 dB` (negativo = corte/dip, positivo = boost)
  - `q_x10`: `5 .. 100` (`Q × 10`; ex.: `15` = `Q 1,5`, `20` = `Q 2,0`, `40` = corte estreito)
  - Pode chamar `fx_biquad_peaking()` dentro de `control()` para varrer frequência ou ganho ao vivo com os knobs!
```c
struct fx_biquad eq;              /* dentro de struct meu_efeito_state */

/* em control(): */
fx_biquad_peaking(&st->eq, freq_hz, gain_db, 20u);

/* em process(): */
fx_biquad_process_lr(&st->eq, &left_buf[i], &right_buf[i]);
```

---

## 7. LFO, janelas e linhas de atraso (Delay / Chorus)

### `sin_q12(phase)` / `fx_sin_q12(phase)`
- **Onde usar:** `PY + C (transpila)`
- **O que faz:** Aproximação parabólica de senoide bipolar **`[-4096 .. +4096]`** a partir de uma fase `u32` (`0 .. 2^32` = 1 ciclo completo). Sem tabela e sem `float`.
  - Fase `0` = mínimo (`-4096`)
  - Fase `0x40000000` = `0`
  - Fase `0x80000000` = máximo (`+4096`)
  - Dica: `cos(w0)` ≈ `-sin_q12(phase)` e `sin(w0)` ≈ `sin_q12(phase + 0x40000000)`.
```python
st.lfo_phase = (st.lfo_phase + st.lfo_step) & 0xFFFFFFFF
unipolar = (sin_q12(st.lfo_phase) + 4096) >> 1    # 0 .. 4096
```

### `hann_q12(phase_16)` / `fx_hann_q12(phase_16)`
- **Onde usar:** `PY + C (transpila)`
- **O que faz:** Janela suave (*smoothstep*) **`[0 .. 4096]`** para fase de 16 bits (`0..65535`). Propriedade útil: `hann_q12(p) + hann_q12(p + 32768) ≈ 4096`, ideal para *crossfade* sem buracos em pitch-shifters e efeitos granulares.

### `read_delay_q4(buf, mask, write_idx, delay_q4)` / `fx_read_delay_s16_q4(...)`
- **Onde usar:** `PY + C (transpila)`
- **O que faz:** Lê um buffer circular de `s16` com **interpolação linear fracionária** em passos de `1/16` de amostra (`Q4`).
  - `buf`: vetor de tamanho potência de 2 (ex.: `32768`).
  - `mask`: `tamanho - 1` (ex.: `32767`).
  - `write_idx`: próxima posição onde a nova amostra será escrita.
  - `delay_q4`: atraso desejado vezes `16` (mínimo útil: `16` = 1 amostra; máximo: `(tamanho - 2) * 16`).
```python
tap_l = read_delay_q4(buf, ECHO_MASK, st.write_idx, st.delay_cur_q4)
tap_r = read_delay_q4(buf, ECHO_MASK, st.write_idx, (st.delay_cur_q4 * 3) >> 2)
```

---

## 8. Conversores de ponto fixo e unidades musicais

Helpers para converter números decimais e unidades musicais para inteiros em ponto fixo **sem fazer conta na mão**.
Quando recebem valores constantes (como `q12(0.1954)` ou `lowpass_coeff_q15(800)`), o transpilador já substitui a chamada pelo número inteiro exato no código C — sem nenhum `float` no firmware.

| Função | Onde usar | Entrada → Saída | Exemplo |
|---|---|---|---|
| `q12(x)` | `PY + C (transpila)` | Número → inteiro Q12 (`1.0` = `4096`) | `q12(0.1954)` → `800` |
| `q15(x)` | `PY + C (transpila)` | Número → inteiro Q15 (`1.0` = `32768`) | `q15(0.5)` → `16384` |
| `q8(x)` | `PY + C (transpila)` | Número → inteiro Q8 (`1.0` = `256`) | `q8(1.5)` → `384` |
| `q4(x)` | `PY + C (transpila)` | Número → inteiro Q4 (`1.0` = `16`) | `q4(2.5)` → `40` |
| `q(x, bits=12)` | `PY + C (transpila)` | Número → inteiro `Q<bits>` (`0..30`) | `q(0.5, 10)` → `512` |
| `dbfs(peak)` | `Só PC / simulação` | Pico Q15 (`0..32767`) → dBFS | `dbfs(16384)` → `-6.0` |
| `lowpass_coeff_q15(fc_hz, fs=44100)` | `PY + C (constante transpila)` | Frequência de corte (Hz) → `coeff_q15` | `lowpass_coeff_q15(1000)` → `4345` |
| `lowpass_fc(coeff_q15, fs=44100)` | `Só PC / simulação` | `coeff_q15` → frequência de corte (Hz) | `lowpass_fc(18000)` → `~5590 Hz` |
| `db_to_q12(db)` | `PY + C (constante transpila)` | Ganho em dB → fator Q12 (`4096 = 0 dB`) | `db_to_q12(-6)` → `2053` |
| `ms_to_samples(ms, fs=44100)` | `PY + C (constante transpila)` | Milissegundos → número de amostras | `ms_to_samples(250)` → `11025` |
| `hz_to_lfo_step(hz, fs=44100)` | `PY + C (constante transpila)` | Frequência do LFO (Hz) → passo `u32` | `hz_to_lfo_step(2.0)` → `194783` |

> Se `q12(x)`, `q15(x)`, `q8(x)`, `q4(x)` ou `q(x, bits)` receberem uma **variável** (não constante) em tempo de execução, o transpilador emite `((x) * 4096)` (ou a escala correspondente) em inteiro puro.

---

## Preview de efeitos C

Efeitos escritos diretamente em C (`firmware/slots/*.c`, como `posthaze.c` e `harmonist.c`) também podem ser testados no PC sem gravar na pedaleira, tanto no **Tank-G FX Studio** (Renderizar WAV A/B e Tempo Real com knobs/footswitches) quanto pela CLI:

```powershell
# Baixar e conferir o compilador TinyCC 0.9.27 win64 (tools/hostcc/, ~1,5 MB, ignorado pelo git)
python tgfx.py hostcc

# Simular um efeito C sobre um WAV ou tom sintético (suporta --knob e --event; --sweep não é suportado)
python tgfx.py proto firmware/slots/posthaze.c --in proto/audio_teste/di_guitarra_1.wav --out out.wav
```

Cada efeito é compilado para `firmware/build/hostsim/<nome>_<hash>.exe` com o harness `tools/tankgfx/host/tg_host.c` (que reproduz `bank_activate` e `audio_process_block` de `firmware/main.c`) e executado em um subprocesso isolado por pipe binário. Se o código C travar ou acessar memória inválida, apenas o subprocesso é encerrado. O código em `firmware/` não é alterado e o uso real de CPU nos 360 MHz continua sendo verificado via `python tgfx.py report`.
