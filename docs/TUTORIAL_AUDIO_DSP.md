# Como criar um efeito (Tank-G v2)

Este guia cobre o básico para escrever efeitos em Python (`slots_py/*.py`), testar no **Tank-G FX Studio** e compilar para o firmware bare-metal da M-VAVE Tank-G v2. A ideia é manter o código em fixed-point desde o começo para que o mesmo arquivo rode no PC e na pedaleira sem surpresas.

---

## 1. Como o áudio chega no efeito

O firmware trabalha em `44100 Hz` (`FS`) e entrega blocos de `64` frames (`BLOCK`, cerca de `1,45 ms`, ou `689` blocos por segundo). Cada sample é um inteiro em **Q15** (`-32767..+32767`), onde `0` é silêncio.

A entrada da guitarra é mono, então `L` e `R` chegam com o mesmo sinal, mas a saída pode ser estéreo se você quiser usar delay, chorus ou pan diferentes em cada lado.

| Amplitude | dBFS | Referência prática |
|---|---|---|
| `32767` | `0,0` | Limite do formato (clip digital) |
| `24576` | `-2,5` | Onde o `soft_clip()` começa a arredondar |
| `16384` | `-6,0` | Pico típico de guitarra limpa |
| `8192` | `-12,0` | Um quarto da escala |
| `2048` | `-24,0` | Cauda baixa de reverb ou delay |

Sempre que somar dois sinais ou escrever de volta em um buffer `s16`, passe o resultado por `soft_clip()` ou `clamp_s(val, 32767)` para evitar estalo por overflow.

---

## 2. Estrutura de `slots_py/<nome>.py`

Um slot Python funciona tanto no simulador local quanto como entrada para o transpilador, que gera `firmware/slots/<nome>.h` e `.c` sem `float`, sem `libc` e sem `.data`.

```python
from tankgfx.fixed import *

USE_MASTER = True
PEDAL_COLOR = "#3b82f6"
KNOBS = ["GAIN", "TREBLE", "VOLUME"]
DEFAULT_KNOBS = {"GAIN": 600, "TREBLE": 650, "VOLUME": 550}

ECHO_BUF_LEN = 32768
ECHO_MASK = ECHO_BUF_LEN - 1

CURVA = [0, 256, 768, 1536, 2560, 4096]   # vira static const s32 na Flash

STATE = {
    "gain_x256": 4096 << 8,               # s32 por padrão
    "lfo_phase": ("u32", 0),              # força unsigned 32-bit
    "lp_left": 0,
}
```

### Funções de callback

| Função | Quando roda | O que colocar nela |
|---|---|---|
| `init(ctx)` | 1x ao ativar o slot | Aloca buffers com `zeros(N)`, zera/inicializa variáveis de estado e configura as cores RGB dos anéis. |
| `control(ctx)` | 689 Hz (1x por bloco) | Lê os knobs e calcula os valores-alvo (`target`). |
| `process(ctx, L, R, n)` | 44,1 kHz | Processa `L[i]` e `R[i]` no próprio array, fazendo só o que precisa rodar por sample. |
| `on_tap(ctx, button)` | Toque curto | Ações nos botões `0..3` (`A..D`), como ligar/desligar bypass ou boost. |
| `on_hold(ctx, button)` | Segurar (~0,6 s) | Funções secundárias nos mesmos botões. |

Uma regra prática que economiza bastante CPU na placa é deixar qualquer mapeamento de knob ou conta mais pesada em `control()`, deixando `process()` apenas com a suavização, filtros e leitura/escrita de buffer.

### Memória disponível por banco

| Área | Tamanho | Zerada ao iniciar? | Uso típico |
|---|---|---|---|
| `ctx.state` | 2 KiB | Sim | Variáveis de estado e filtros |
| `ctx.ram_a` | 160 KiB | Não | Delay curto, chorus, look-ahead (`s16`) |
| `ctx.ram_b` | 192 KiB | Não | Reverb e buffers mais longos (`s16`) |

Quando você escreve `st.buf = zeros(32768)` dentro de `init(ctx)`, o transpilador aloca `s16 buf[32768]` automaticamente em `ram_a`/`ram_b` e insere uma chamada a `fx_zero()` para limpar lixo da sessão anterior.

---

## 3. Fixed-point, shifts e divisão

O núcleo `pi32v2` da pedaleira não tem FPU nem `libc`. Dentro das funções transpiladas, todo número é inteiro e não dá para usar `float` nem divisão decimal.

| Formato | `1,0` | `0,5` | Onde costuma ser usado |
|---|---|---|---|
| Q15 | `32768` | `16384` | Amostras de áudio e coeficientes de filtro |
| Q12 | `4096` | `2048` | Ganhos, mix, feedback e saída de LFO |
| Q8 | `256` | `128` | Precisão extra na suavização de parâmetros |
| Q4 | `16` | `8` | Delay fracionário (passos de `1/16` de sample) |

### Multiplicação
Prefira `mq12(x, g)` e `mq15(x, c)` em vez de multiplicar e dar shift na mão. Essas duas funções fazem o produto intermediário em 64 bits antes de deslocar, evitando overflow silencioso em 32 bits.

### Shifts e divisão
- `<< 1` e `>> 1` multiplicam ou dividem por 2; para qualquer potência de 2, o shift é mais barato e previsível.
- Quando precisar dividir um número **negativo** por algo que não é potência de 2, use `cdiv(a, b)` — em Python `-5 // 2` dá `-3`, mas em C `-5 / 2` trunca para `-2`.
- Em `process()`, vale mais a pena multiplicar pelo inverso em Q12 do que usar divisão inteira:
  - `/ 3` → `(x * 1365) >> 12`
  - `/ 5` → `(x * 819) >> 12`
  - `/ 10` → `(x * 410) >> 12`
  - `/ 100` → `(x * 41) >> 12`
- Evite divisão de **64 bits**: o build não linka a `libgcc` e o linker vai acusar `__divdi3` indefinido.

### Suavização sem erro de truncamento
Uma armadilha comum em inteiro é escrever `cur += (target - cur) >> 7`. Quando `|target - cur|` cai abaixo de `128`, o shift zera e o valor estaciona antes de chegar no alvo. Guardando o estado em escala `×256` com `glide8`, isso não acontece:

```python
st.gain_x256 = glide8(st.gain_x256, target_q12, 7)
g = st.gain_x256 >> 8
```

---

## 4. Blocos comuns de DSP

### Suavização (glide)
`glide8(cur_x256, target, shift)` funciona bem para volume, ganho, mix e cutoff de filtro. Em 44,1 kHz, `shift=6` dá uma resposta rápida (~1,5 ms), `shift=7` é um meio-termo natural (~2,9 ms) e `shift=10` fica bem mais lento (~23 ms).

### Soft clip (`soft_clip`)
Passa o sinal intacto até `24576`, comprime suavemente com uma parábola entre `24576` e `40960` e trava em `±32767`. Serve tanto para overdrive quanto para proteger a saída contra picos ao somar efeitos.

### Filtro 1-pole (low-pass e high-pass)
```python
st.lp = lp_next(st.lp, x, coeff_q15)   # low-pass
hp = x - st.lp                         # high-pass
```
Como o ouvido percebe brilho de forma não linear, um knob de Tone costuma soar mais natural se você elevar o valor do knob ao quadrado antes de mapear para o coeficiente:
```python
k = ctx.knob[KNOB_TREBLE]
coeff = 1200 + ((((k * k) >> 10) * 28000) >> 10)
```

### LFO (`u32` + `sin_q12`)
Usar uma fase `u32` facilita porque ela dá a volta sozinha em `0xFFFFFFFF`. A senoide sai em `[-4096..+4096]`, então somar `4096` e dar `>> 1` transforma em uma onda unipolar `[0..4096]`:
```python
st.lfo_phase = (st.lfo_phase + st.lfo_step) & 0xFFFFFFFF   # step ≈ freq_hz * 97391
unipolar = (sin_q12(st.lfo_phase) + 4096) >> 1             # 0..4096
gain = 4096 - mq12(depth_q12, 4096 - unipolar)
L[i] = mq12(L[i], gain)
```

### Ring buffer e delay (`read_delay_q4`)
Use sempre tamanho potência de 2 (`32768` samples ≈ `0,74 s` a 44,1 kHz) para poder dar wrap no índice com `& (LEN - 1)` em vez de usar `%`. Se quiser um estéreo simples sem gastar memória com um segundo buffer, basta ler um segundo tap em `3/4` do tempo atual: `(delay_cur_q4 * 3) >> 2`.

---

## 5. Exemplo completo (Drive + Eco)

Este exemplo junta saturação com `soft_clip`, tone low-pass de 1 polo, delay estéreo em um único buffer e dois toggles nos footswitches `B` e `C`.

```python
from tankgfx.fixed import *

USE_MASTER = True
PEDAL_COLOR = "#2563eb"
KNOBS = ["GAIN", "TREBLE", "VOLUME", "DLY_TIME", "DLY_MIX", "MIDDLE"]
DEFAULT_KNOBS = {
    "GAIN": 550, "TREBLE": 650, "VOLUME": 550,
    "DLY_TIME": 350, "DLY_MIX": 400, "MIDDLE": 450,
}

ECHO_BUF_LEN = 32768
ECHO_MASK = ECHO_BUF_LEN - 1
ECHO_MIN_SAMPLES = 2205       # 50 ms
ECHO_SPAN_SAMPLES = 26800     # +~600 ms
ECHO_DAMP_Q15 = 16000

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
    st.buf = zeros(ECHO_BUF_LEN)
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
    drive = 4096 + (knob_q12(ctx, KNOB_GAIN) << 2)
    if st.boost_on:
        drive = drive + (drive >> 1)
    st.drive_target_q12 = drive

    tone_k = ctx.knob[KNOB_TREBLE]
    curved = (tone_k * tone_k) >> 10
    st.tone_target_q15 = 1200 + ((curved * 28000) >> 10)
    st.level_target_q12 = (knob_q12(ctx, KNOB_VOLUME) * 6144) >> 12

    samples = ECHO_MIN_SAMPLES + ((ctx.knob[KNOB_DLY_TIME] * ECHO_SPAN_SAMPLES) >> 10)
    st.delay_target_q4 = samples << 4
    st.mix_target_q12 = knob_q12(ctx, KNOB_DLY_MIX) if st.echo_on else 0
    st.fb_target_q12 = (knob_q12(ctx, KNOB_MIDDLE) * 3400) >> 12


def process(ctx, L, R, n):
    st = ctx.state
    buf = st.buf
    for i in range(n):
        st.drive_x256 = glide8(st.drive_x256, st.drive_target_q12, 7)
        st.tone_x256 = glide8(st.tone_x256, st.tone_target_q15, 7)
        st.level_x256 = glide8(st.level_x256, st.level_target_q12, 7)
        st.delay_cur_q4 = st.delay_cur_q4 + ((st.delay_target_q4 - st.delay_cur_q4) >> 10)
        st.mix_x256 = glide8(st.mix_x256, st.mix_target_q12, 7)
        st.fb_x256 = glide8(st.fb_x256, st.fb_target_q12, 7)

        sat = soft_clip(mq12(L[i], st.drive_x256 >> 8))
        st.lp_drive = lp_next(st.lp_drive, sat, st.tone_x256 >> 8)
        dry = mq12(st.lp_drive, st.level_x256 >> 8)

        tap_l = read_delay_q4(buf, ECHO_MASK, st.write_idx, st.delay_cur_q4)
        tap_r = read_delay_q4(buf, ECHO_MASK, st.write_idx, (st.delay_cur_q4 * 3) >> 2)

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

## 6. Checklist antes de gravar

1. Confira se não ficou nenhum `float`, `/` decimal ou import fora de `tankgfx.fixed` dentro do slot.
2. Teste no simulador ou na interface web e veja se o nível de saída está saudável, com `clips = 0`.
3. Rode `python tgfx.py build --fsim` e confirme `warnings=0`, `undef=0`, `.data=00000000`, `(.ramtext + .bss) <= 0x4000` e `ALL PASSED`.
4. Depois de gravar na pedaleira, toque por um tempo e confira `overruns = 0` e a CPU de pico em `python tgfx.py report` (ou pela telemetria USB-MIDI no site).
