# Referência de Funções e Constantes

Esta página reúne as funções, constantes e estruturas usadas para escrever efeitos na M-VAVE Tank-G v2, tanto no fluxo em Python (`slots_py/*.py`) quanto diretamente em C no firmware bare-metal.

- **Python (`from tankgfx.fixed import *`)**: usado no simulador local e transpilado para C.
- **C (`tg_types.h`, `fx_api.h`, `fx_dsp.h`)**: roda no AC791N / WL82 (`pi32v2`, 360 MHz, sem FPU e sem `libc`).

Na coluna **Uso** das tabelas abaixo:
- `PY + C`: funciona no simulador Python e também transpila para C sem alterações.
- `PC`: existe apenas no Python (pode usar `float` ou `math`), então não deve entrar em `process()` transpilado.
- `C`: disponível somente no código C do firmware (`firmware/fx_dsp.h`, `fx_api.h`, `tg_types.h`).

---

## 1. Constantes

| Nome | Valor | Uso | Descrição |
|---|---|---|---|
| `FS` / `FX_SAMPLE_RATE` | `44100` | `PY` / `C` | Sample rate do áudio em Hz. |
| `BLOCK` / `FX_BLOCK_FRAMES` | `64` | `PY` / `C` | Número de frames por bloco (~1,45 ms de áudio). |
| `FX_STATE_SIZE` | `2048` | `C` | Tamanho máximo de `ctx->state`, zerado antes de `init`. |
| `FX_RAM_A_SIZE` | `0x28000` (160 KiB) | `C` | Arena de memória `ctx->ram_a` (não é zerada automaticamente). |
| `FX_RAM_B_SIZE` | `0x30000` (192 KiB) | `C` | Arena de memória `ctx->ram_b` (não é zerada automaticamente). |
| `FX_MAX_ACTIONS` | `8` | `PY + C` | Limite de ações customizadas registradas por efeito (códigos `3..10`). |
| `KNOB_NAMES` | lista (16 strings) | `PC` | Nomes dos canais ADC lidos pelos dois MUX 4051. |
| `KNOB_BIT(k)` | `(1u << (k))` | `C` | Máscara de bits usada para testar alterações de knobs. |
| `SEG_A`, `SEG_B`, `SEG_C`, `SEG_D`, `SEG_H`, `SEG_P`, `SEG_DASH`, `SEG_DOT` | `u8` | `PY + C` | Máscaras do display de 7 segmentos (`a..g`, com o ponto decimal no bit 7). |

### Knobs

Dentro das funções (`control`, `process`, etc.), use a constante numérica (`ctx.knob[KNOB_GAIN]`, `knob_val(ctx, KNOB_GAIN)`). Nas variáveis de configuração do topo do arquivo (`KNOBS`, `KNOB_LABELS`, `KNOB_RANGES`, `KNOB_CHOICES`, `DEFAULT_KNOBS`), use a string correspondente.

| Índice | Constante | String | Rótulo físico |
|---|---|---|---|
| `0` | `KNOB_MASTER` | `"MASTER"` | MASTER *(reservado quando `USE_MASTER = True`)* |
| `1` | `KNOB_RVB_DECAY` | `"RVB_DECAY"` | RVB DECAY |
| `2` | `KNOB_RVB_MIX` | `"RVB_MIX"` | RVB MIX |
| `3` | `KNOB_MOD_SPEED` | `"MOD_SPEED"` | MOD SPEED |
| `4` | `KNOB_IR_CAB` | `"IR_CAB"` | IR CAB |
| `5` | `KNOB_DLY_MIX` | `"DLY_MIX"` | DLY MIX |
| `6` | `KNOB_DLY_TIME` | `"DLY_TIME"` | DLY TIME |
| `7` | `KNOB_MOD_FX` | `"MOD_FX"` | MOD FX |
| `8` | `KNOB_VOLUME` | `"VOLUME"` | VOLUME |
| `9` | `KNOB_GAIN` | `"GAIN"` | GAIN |
| `10` | `KNOB_MIDDLE` | `"MIDDLE"` | MIDDLE |
| `11` | `KNOB_NOISE_GATE` | `"NOISE_GATE"` | NOISE GATE |
| `12` | `KNOB_BASS` | `"BASS"` | BASS |
| `13` | `KNOB_TYPE` | `"TYPE"` | TYPE |
| `14` | `KNOB_TREBLE` | `"TREBLE"` | TREBLE |
| `15` | `KNOB_NC` | `"NC"` | Não conectado |

### Variáveis de topo no slot Python

Essas variáveis ficam no escopo global do arquivo `.py` e controlam tanto a interface web quanto os metadados gerados no `.h` em C.

| Variável | Formato | O que faz |
|---|---|---|
| `USE_MASTER` | `bool` (padrão `True`) | Quando ligado, o firmware aplica o `KNOB_MASTER` (`0..2×`) seguido de `soft_clip()` na saída final. |
| `PEDAL_COLOR` | `"#rrggbb"` | Define a cor do ícone do pedal na interface web. Novos arquivos já nascem com uma cor aleatória. |
| `PEDAL_TAG` | `str` (padrão `"FX"`) | Define a tag/categoria do pedal (ex.: `"Delay"`, `"Drive"`, `"Ambient"`) para filtro no seletor visual da UI. Editável também pela aba **Código** (em C usa `#define <NAME>_PEDAL_TAG "..."` ou override em `firmware/pedal_tags.json`). |
| `KNOBS` | `list[str]` ou `dict[str, str]` | Lista os knobs usados pelo efeito. No formato `dict` (ex.: `{"GAIN": "Drive"}`), a chave já define o rótulo. |
| `KNOB_LABELS` | `dict[str, str]` | Rótulo exibido na interface web e gravado como metadado no `.h`. |
| `KNOB_RANGES` | `dict[str, tuple\|dict]` | Define a escala do knob: `(min, max)` para inteiro, `(min, max, "snap")` para passos discretos com histerese de `±10` ADC, `(min, max, "q12"\|"q15"\|"q8"\|"q4"[, "unidade"])`, `(q12(min), q12(max)[, "unidade"])` ou `{"min": ..., "max": ..., "scale": ..., "unit": ...}`. |
| `KNOB_UNITS` | `dict[str, str]` | Define ou sobrescreve a unidade exibida ao lado do valor do knob na UI (ex.: `"ms"`, `"dB"`, `"%"`, `"Hz"`). Em C, use `#define <NAME>_KNOB_UNITS(X)` com entradas `X(KNOB, "unit")` ou o sufixo `[unit]` no fim do comentário `- KNOB_X : descrição [ms]` no `.h`. |
| `KNOB_CHOICES` | `dict[str, list[str]]` | Nomes das posições para knobs `snap`. Quando presente, a UI mostra um dropdown em vez de número. |
| `DEFAULT_KNOBS` | `dict[str, int\|float]` | Valores iniciais usados na UI e no simulador, já na escala de `KNOB_RANGES` (ou em `0..1023` se não houver range). |
| `@action(id, label)` | decorador | Registra uma função `def minha_acao(ctx):` como ação mapeável nos footswitches (em C usa `<NAME>_ACTIONS(X)`). |

Exemplo de `@action`:

```python
@action("tap_tempo", "Tap Tempo")
def do_tap_tempo(ctx):
    set_action_led(ctx, 64, 24, 0)

@action("freeze", "Freeze")
def toggle_freeze(ctx):
    ctx.state.frozen ^= 1
    set_action_led(ctx, 20, 56, 64) if ctx.state.frozen else set_action_led(ctx, 0, 0, 0)
```

Em C, registre as ações no `.h` com `#define <NAME>_ACTIONS(X)` (cada entrada `X(id, "Label", fn_c)`) e implemente `void fn_c(struct fx_ctx *ctx)` usando `fx_set_rgb(ctx, r, g, b)` e `fx_set_act_rgb(ctx, idx, r, g, b)`.

O mapeamento de Press e Hold de `A..D` configurado na UI fica salvo em `banks.json`, é enviado para a placa via USB-MIDI SysEx (`0x06` / `0x01` legado de 2 slots, ou `0x08` por slot até `FX_MAX_CHAIN = 5` junto com `0x07` para a cadeia) e persistido na Flash (`CHAIN_STORE_VERSION = 4`).

Cada banco suporta até `FX_MAX_CHAIN = 5` efeitos simultâneos dividindo as arenas `ram_a` (160 KiB) e `ram_b` (192 KiB). O firmware valida o uso alinhado a 16 bytes em `chain_check_ram()` / `chain_build_bank()` e recusa cadeias que causariam overflow de RAM (mostrando `E.` no display e reportando `ram_overflow_mask` na telemetria `0x15`).

Na interface web, cada cadeia aceita um nome opcional (`name` em `banks.json`, até 32 caracteres) e exibe pequenos círculos coloridos embaixo do nome com a cor e ordem dos pedais. Clicar no corpo do mini-pedal (ou em `+ Pedal`) abre a janela de seleção com pesquisa e filtro lateral por tags; o footswitch metálico alterna apenas o `bypass`, e os cards de footswitches e pedais são colapsáveis com reordenação por arrastar e soltar.

---

## 2. Contexto `ctx` (`struct fx_ctx`)

O ponteiro `ctx` é passado para todos os callbacks do efeito e concentra o acesso à memória, aos knobs, ao bypass e aos LEDs.

| Campo | Tipo | Descrição |
|---|---|---|
| `ctx.state` | `void*` | Estado do efeito (2 KiB, zerado ao trocar ou ativar o slot). |
| `ctx.ram_a` | `void*` | Arena DSP de 160 KiB para buffers de áudio. |
| `ctx.ram_b` | `void*` | Arena DSP de 192 KiB para buffers maiores. |
| `ctx.knob[k]` | `u16` (`0..1023`) | Valor já filtrado do knob `k`. |
| `ctx.knob_changed` | `u16` | Máscara de bits indicando quais knobs mudaram desde o último `control()`. |
| `ctx.bank` | `u8` | Índice da cadeia ativa. |
| `ctx.bypassed` | `u8` | `1` quando em bypass, `0` quando o efeito está ativo. |
| `ctx.rgb[3]` | `u8` | Cor RGB principal do pedal (usada por `BYPASS` e `FOCUS`, faixa usual `0..64`). |
| `ctx.act_rgb[8][3]` | `u8` | Cor RGB individual de cada ação registrada (`0..7`, via `set_action_led` / `fx_set_act_rgb`). |
| `ctx.popup_t` | `u16` | Tempo restante do popup no display de 7 segmentos (`~689` equivale a 1 s). |
| `ctx.popup_seg` | `u8` | Máscara de segmentos exibida enquanto `popup_t > 0`. |
| `ctx.dbg[4]` | `u32` | Quatro inteiros livres lidos pelo `tgfx.py report` para depuração na placa. |

---

## 3. Aritmética e fixed-point

Como o processador não tem FPU, toda a matemática que roda na pedaleira usa inteiros. As funções abaixo evitam diferenças de comportamento entre Python e C.

| Função | Uso | Descrição |
|---|---|---|
| `mq12(a, b)` | `PY + C` | Multiplica `a * b` com intermediário de 64 bits e faz `>> 12` (`4096 = 1,0`). |
| `mq15(a, b)` | `PY + C` | Mesmo princípio em Q15: `(a * b) >> 15` (`32768 = 1,0`). |
| `cdiv(a, b)` | `PY + C` | Divisão inteira truncada em direção a zero, igual ao `/` do C (`cdiv(-5, 2) == -2`). |
| `fx_abs(x)` / `abs(x)` | `PY + C` | Valor absoluto inteiro. |
| `clamp_s(x, lim)` | `PY + C` | Limita `x` ao intervalo `[-lim, +lim]` (hard clip). |
| `soft_clip(x)` | `PY + C` | Passa linear até `|x| <= 24576`, aplica curva parabólica até `40960` e trava em `±32767`. |
| `s24(x)` | `PY + C` | Extensão de sinal de 24 para 32 bits. |
| `mul32(a, b)` | `PC` | Multiplica no simulador e lança `Overflow32` se o resultado passar de `s32`. |
| `chk32(v, what)` | `PC` | Checa se um valor ainda cabe em `s32` durante a simulação. |
| `set_strict(flag)` | `PC` | Ativa ou desativa a verificação automática de `Overflow32`. |

Casts inteiros disponíveis em `PY + C`: `i32(v)`, `s32(v)`, `u32(v)`, `s16(v)`, `u16(v)`, `u8(v)`.

---

## 4. Knobs, suavização e memória

### `knob_q12(ctx, k[, lo, hi])` e `knob_q15(ctx, k[, lo, hi])` (`PY + C`)
Converte `ctx.knob[k]` (`0..1023`) para Q12 (`0..4095`) ou Q15 (`0..32767`) sem usar divisão. Quando `lo` e `hi` são constantes, a leitura já sai mapeada diretamente para `[q12(lo)..q12(hi)]` ou `[q15(lo)..q15(hi)]`.

```python
mix = knob_q12(ctx, KNOB_DLY_MIX)
drive = knob_q12(ctx, KNOB_GAIN, 1.0, 5.0)
coeff = knob_q15(ctx, KNOB_TREBLE, 0.05, 0.9)
```

### `knob_range(ctx, k, lo, hi)` / `fx_knob_map(ctx, k, lo, hi)` (`PY + C`)
Faz um mapeamento linear inteiro de `0..1023` para `[lo..hi]` (`0` vira `lo`, `1023` vira `hi`), sem `float` e sem divisão. Funciona também com valores negativos ou faixa invertida (`lo > hi`).

### `knob_snap(ctx, k, lo, hi)` / `fx_knob_snap(ctx, k, lo, hi, &mem)` (`PY + C`)
Retorna um passo inteiro em `[lo..hi]` com histerese de `±10` unidades de ADC para evitar que o knob fique oscilando na fronteira entre duas opções (aceita até 254 passos). No C gerado, o transpilador cria automaticamente um `u8 _snap_<knob>` dentro de `state`. Na UI, o knob também trava em valores inteiros.

### `knob_val(ctx, k)` (`PY + C`)
Lê o knob respeitando exatamente o que foi declarado em `KNOB_RANGES` (chamando `fx_knob_map` ou `fx_knob_snap` por baixo). Se o knob não estiver em `KNOB_RANGES`, devolve o valor bruto `0..1023`.

```python
KNOBS = ["TYPE", "GAIN", "VOLUME"]
KNOB_LABELS = {"TYPE": "Modo", "GAIN": "Drive", "VOLUME": "Saída"}
KNOB_RANGES = {
    "TYPE": (0, 3, "snap"),
    "GAIN": (1.0, 5.0, "q12"),
    "VOLUME": (0.0, 1.5, "q12"),
}
KNOB_CHOICES = {"TYPE": ["Limpo", "Suave", "Duro", "Oitava"]}
DEFAULT_KNOBS = {"TYPE": 1, "GAIN": 2.5, "VOLUME": 1.0}

def control(ctx):
    st = ctx.state
    st.modo = knob_val(ctx, KNOB_TYPE)
    st.drive = knob_val(ctx, KNOB_GAIN)
    st.vol = knob_val(ctx, KNOB_VOLUME)
```

### `glide8(cur_x256, target, shift)` / `fx_glide8` (`PY + C`)
Suavização exponencial de primeira ordem mantida em escala `×256` para não perder precisão antes de chegar ao alvo: `cur_x256 + (((target << 8) - cur_x256) >> shift)`.
Em 44,1 kHz, os shifts mais comuns ficam em torno de `shift=6` (~1,5 ms), `shift=7` (~2,9 ms) e `shift=10` (~23 ms).

### `zeros(n)` / `fx_zero(dst, bytes)` (`PY + C`)
Chamado dentro de `init()`, `zeros(n)` reserva um array `s16[n]` nas arenas `ram_a`/`ram_b` e gera uma chamada a `fx_zero()`, que zera a região usando um loop `volatile` sem depender de `memset` da `libc`.

### `knob_index(name)` (`PC`)
Utilitário de Python para converter `"GAIN"`, `"KNOB_GAIN"`, `"gain"` ou `"9"` no índice numérico `9`.

---

## 5. Filtros e EQ

### `lp_next(state, x, coeff_q15)` / `fx_lp1(&state, x, coeff_q15)` (`PY + C`)
Filtro low-pass de 1 polo: `state + mq15(x - state, coeff_q15)`. Para obter um high-pass complementar, basta subtrair o resultado do sinal de entrada (`x - st.lp`).

Valores de referência para o cutoff em 44,1 kHz:
- `600` ≈ 130 Hz
- `2200` ≈ 480 Hz
- `4500` ≈ 1 kHz
- `16700` ≈ 5 kHz
- `32768` = filtro totalmente aberto

### `eq_dip_lr(st, left, right, freq_hz, gain_db, q=2.0, fs=44100)` (`PY + C`)
Filtro peaking/dip estéreo para cortar ou reforçar uma faixa específica. Em Python ele calcula os coeficientes RBJ em `float`; na transpilação vira `fx_biquad_peaking` + `fx_biquad_process_lr` com coeficientes Q12 em cache dentro de `st`.

### `biquad_peaking_q12(freq_hz, gain_db, q=2.0, fs=44100)` (`PC`)
Calcula e devolve a tupla `(b0, b1, b2, a1, a2)` já convertida para Q12, útil para inspeção ou pré-cálculo de tabelas.

### `fx_biquad_peaking(&bq, freq_hz, gain_db, q_x10)` e `fx_biquad_process_lr(&bq, &L, &R)` (`C`)
Versão puramente inteira em C para peaking/dip estéreo. Aceita `50..16000 Hz`, `-18..+18 dB` e fator `q_x10` entre `5` e `100` (ou seja, `Q = 0.5` até `10.0`).

---

## 6. LFO, janelas e delay

### `sin_q12(phase)` / `fx_sin_q12(phase)` (`PY + C`)
Aproximação parabólica de senoide no intervalo `[-4096..+4096]` a partir de uma fase `u32` (`0..2^32`). A fase `0` retorna `-4096`, `0x40000000` passa por `0` e `0x80000000` chega ao pico `+4096`. Para cosseno, some um quarto de ciclo: `sin_q12(phase + 0x40000000)`.

### `hann_q12(phase_16)` / `fx_hann_q12(phase_16)` (`PY + C`)
Janela em curva smoothstep no intervalo `[0..4096]` para fase de 16 bits (`0..65535`). Útil para crossfade de pitch shifter ou granulação, porque duas janelas defasadas em meio ciclo somam aproximadamente 1: `hann_q12(p) + hann_q12(p + 32768) ≈ 4096`.

### `read_delay_q4(buf, mask, write_idx, delay_q4)` / `fx_read_delay_s16_q4` (`PY + C`)
Lê um ring buffer de `s16` com interpolação linear de `1/16` de sample, onde `delay_q4 = samples << 4`. Isso permite variar o tempo de delay em movimento (como em chorus, flanger ou vibrato) sem estalos tão fortes quanto um delay inteiro. O tamanho do buffer precisa ser potência de 2, com `mask = len - 1`.

---

## 7. Conversores

Quando chamados com valores constantes, o transpilador calcula o resultado em tempo de compilação e escreve apenas o número inteiro no C gerado.

| Função | Uso | Exemplo |
|---|---|---|
| `q12(x)` | `PY + C` | `q12(0.5)` → `2048` |
| `q15(x)` | `PY + C` | `q15(0.5)` → `16384` |
| `q8(x)` | `PY + C` | `q8(1.5)` → `384` |
| `q4(x)` | `PY + C` | `q4(2.5)` → `40` |
| `q(x, bits=12)` | `PY + C` | `q(0.5, 10)` → `512` |
| `dbfs(peak)` | `PC` | `dbfs(16384)` → `-6.0` |
| `lowpass_coeff_q15(fc_hz, fs=44100)` | `PY + C` (const) | `lowpass_coeff_q15(1000)` → `4345` |
| `lowpass_fc(coeff_q15, fs=44100)` | `PC` | `lowpass_fc(18000)` → `~5590 Hz` |
| `db_to_q12(db)` | `PY + C` (const) | `db_to_q12(-6)` → `2053` |
| `ms_to_samples(ms, fs=44100)` | `PY + C` (const) | `ms_to_samples(250)` → `11025` |
| `hz_to_lfo_step(hz, fs=44100)` | `PY + C` (const) | `hz_to_lfo_step(2.0)` → `194783` |

---

## 8. Simulação de efeitos C no PC

Para testar um efeito escrito diretamente em C antes de gravar na pedaleira, o projeto usa o TinyCC localmente para compilar e rodar o slot sobre um arquivo WAV:

```powershell
# Baixa TinyCC 0.9.27 win64 em tools/hostcc/ (ignorado pelo git)
python tgfx.py hostcc

# Processa um WAV usando o slot C
python tgfx.py proto firmware/slots/meu_efeito.c --in proto/audio_teste/di_guitarra_1.wav --out out.wav
```

Cada execução compila o efeito para `firmware/build/hostsim/<nome>_<hash>.exe` usando `tools/tankgfx/host/tg_host.c` e roda em um subprocesso separado. Vale lembrar que isso valida o som e a lógica, mas não o consumo de CPU real da placa — para isso, use `python tgfx.py report` ou a telemetria USB-MIDI.
