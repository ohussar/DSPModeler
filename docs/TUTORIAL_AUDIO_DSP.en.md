# How to Create an Effect (Tank-G v2)

This guide covers the basics of writing effects in Python (`slots_py/*.py`), testing them in **Tank-G FX Studio**, and compiling them for the bare-metal firmware on the M-VAVE Tank-G v2. The goal is to write fixed-point code from the start so the same file runs on the PC and on the pedal without surprises.

---

## 1. How audio reaches the effect

The firmware runs at `44100 Hz` (`FS`) and delivers blocks of `64` frames (`BLOCK`, roughly `1.45 ms`, or `~689` blocks per second). Each sample is a **Q15** integer (`-32767..+32767`), where `0` is silence.

The guitar input is mono, so `L` and `R` arrive with the same signal, while the output can be stereo if you want different delay, chorus, or panning on each side.

| Amplitude | dBFS | Practical reference |
|---|---|---|
| `32767` | `0.0` | Format limit (digital clip) |
| `24576` | `-2.5` | Where `soft_clip()` begins rounding |
| `16384` | `-6.0` | Typical clean guitar peak |
| `8192` | `-12.0` | Quarter scale |
| `2048` | `-24.0` | Quiet reverb or delay tail |

Whenever you sum two signals or write back into an `s16` buffer, run the result through `soft_clip()` or `clamp_s(val, 32767)` to avoid pops caused by overflow.

---

## 2. Structure of `slots_py/<name>.py`

A Python slot runs both in the local simulator and as input to the transpiler, which emits `firmware/slots/<name>.h` and `.c` with no `float`, no `libc`, and no `.data`.

```python
from tankgfx.fixed import *

USE_MASTER = True
PEDAL_COLOR = "#3b82f6"
KNOBS = ["GAIN", "TREBLE", "VOLUME"]
DEFAULT_KNOBS = {"GAIN": 600, "TREBLE": 650, "VOLUME": 550}

ECHO_BUF_LEN = 32768
ECHO_MASK = ECHO_BUF_LEN - 1

CURVE = [0, 256, 768, 1536, 2560, 4096]   # becomes static const s32 in Flash

STATE = {
    "gain_x256": 4096 << 8,               # s32 by default
    "lfo_phase": ("u32", 0),              # explicit unsigned 32-bit
    "lp_left": 0,
}
```

### Callback functions

| Function | When it runs | What goes inside |
|---|---|---|
| `init(ctx)` | 1× when activating the slot | Allocates buffers with `zeros(N)`, initializes state variables, and sets RGB ring colors. |
| `control(ctx)` | ~689 Hz (1× per block) | Reads knobs and computes target values (`target`). |
| `process(ctx, L, R, n)` | 44.1 kHz | Processes `L[i]` and `R[i]` in place, doing only per-sample work. |
| `on_tap(ctx, button)` | Short press | Actions on buttons `0..3` (`A..D`), such as toggling bypass or boost. |
| `on_hold(ctx, button)` | Hold (~0.6 s) | Secondary functions on the same buttons. |

A practical rule that saves a lot of CPU on the hardware is to keep knob mapping and heavier math inside `control()`, leaving `process()` for smoothing, filters, and buffer reads/writes.

### Available memory per bank

| Region | Size | Zeroed on start? | Typical use |
|---|---|---|---|
| `ctx.state` | 2 KiB | Yes | State variables and filter memory |
| `ctx.ram_a` | 160 KiB | No | Short delay, chorus, look-ahead (`s16`) |
| `ctx.ram_b` | 192 KiB | No | Reverb and longer buffers (`s16`) |

When you write `st.buf = zeros(32768)` inside `init(ctx)`, the transpiler automatically allocates `s16 buf[32768]` in `ram_a`/`ram_b` and emits a call to `fx_zero()` to clear leftover data from the previous session.

---

## 3. Fixed-point, shifts, and division

The pedal's `pi32v2` core has no FPU and no `libc`. Inside transpiled functions, every number is an integer, so `float` and floating-point `/` division cannot be used.

| Format | `1.0` | `0.5` | Common use |
|---|---|---|---|
| Q15 | `32768` | `16384` | Audio samples and filter coefficients |
| Q12 | `4096` | `2048` | Gains, mix, feedback, and LFO output |
| Q8 | `256` | `128` | Extra precision for parameter smoothing |
| Q4 | `16` | `8` | Fractional delay (`1/16`-sample steps) |

### Multiplication
Prefer `mq12(x, g)` and `mq15(x, c)` over multiplying and shifting manually. Both helpers compute the intermediate product in 64 bits before shifting, preventing silent 32-bit overflow.

### Shifts and division
- `<< 1` and `>> 1` multiply or divide by 2; for any power of 2, bit shifts are cheaper and predictable.
- When dividing a **negative** number by something that is not a power of 2, use `cdiv(a, b)` — in Python `-5 // 2` gives `-3`, whereas in C `-5 / 2` truncates to `-2`.
- Inside `process()`, multiplying by a Q12 reciprocal is faster than integer division:
  - `/ 3` → `(x * 1365) >> 12`
  - `/ 5` → `(x * 819) >> 12`
  - `/ 10` → `(x * 410) >> 12`
  - `/ 100` → `(x * 41) >> 12`
- Avoid **64-bit division**: the build does not link `libgcc`, so the linker will report undefined `__divdi3`.

### Smoothing without truncation stalls
A common integer trap is writing `cur += (target - cur) >> 7`. Once `|target - cur|` drops below `128`, the shift evaluates to `0` and the value stops short of the target. Keeping the state scaled by `×256` with `glide8` fixes this:

```python
st.gain_x256 = glide8(st.gain_x256, target_q12, 7)
g = st.gain_x256 >> 8
```

---

## 4. Common DSP building blocks

### Smoothing (glide)
`glide8(cur_x256, target, shift)` works well for volume, gain, mix, and filter cutoff. At 44.1 kHz, `shift=6` gives a fast response (~1.5 ms), `shift=7` is a natural middle ground (~2.9 ms), and `shift=10` is much slower (~23 ms).

### Soft clip (`soft_clip`)
Passes the signal untouched up to `24576`, rounds it smoothly with a parabola between `24576` and `40960`, and clamps at `±32767`. Useful both for overdrive and for protecting the output from peaks when summing effects.

### 1-pole filter (low-pass and high-pass)
```python
st.lp = lp_next(st.lp, x, coeff_q15)   # low-pass
hp = x - st.lp                         # high-pass
```
Because human hearing perceives brightness nonlinearly, a Tone knob usually feels more natural when you square the knob value before mapping it to the filter coefficient:
```python
k = ctx.knob[KNOB_TREBLE]
coeff = 1200 + ((((k * k) >> 10) * 28000) >> 10)
```

### LFO (`u32` + `sin_q12`)
Using a `u32` phase makes wrapping effortless because it rolls over automatically at `0xFFFFFFFF`. The sine wave spans `[-4096..+4096]`, so adding `4096` and shifting `>> 1` turns it into a unipolar `[0..4096]` signal:
```python
st.lfo_phase = (st.lfo_phase + st.lfo_step) & 0xFFFFFFFF   # step ≈ freq_hz * 97391
unipolar = (sin_q12(st.lfo_phase) + 4096) >> 1             # 0..4096
gain = 4096 - mq12(depth_q12, 4096 - unipolar)
L[i] = mq12(L[i], gain)
```

### Ring buffer and delay (`read_delay_q4`)
Always pick a power-of-2 length (`32768` samples ≈ `0.74 s` at 44.1 kHz) so you can wrap the index with `& (LEN - 1)` instead of `%`. For a quick stereo spread without spending memory on a second buffer, read a second tap at `3/4` of the current delay time: `(delay_cur_q4 * 3) >> 2`.

---

## 5. Complete example (Drive + Echo)

This example combines `soft_clip` saturation, a 1-pole low-pass tone control, a stereo delay sharing a single buffer, and two toggles on footswitches `B` and `C`.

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

## 6. Checklist before flashing

1. Make sure no `float`, floating-point `/`, or imports outside `tankgfx.fixed` remain inside the slot.
2. Test in the simulator or web UI and verify the output level is healthy, with `clips = 0`.
3. Run `python tgfx.py build --fsim` and confirm `warnings=0`, `undef=0`, `.data=00000000`, `(.ramtext + .bss) <= 0x4000`, and `ALL PASSED`.
4. After flashing the pedal, play for a while and check `overruns = 0` and peak CPU via `python tgfx.py report` (or USB-MIDI telemetry in the UI).
