# Function and Constant Reference

This page lists the functions, constants, and structures used to write effects for the M-VAVE Tank-G v2, both in the Python workflow (`slots_py/*.py`) and directly in C in the bare-metal firmware.

- **Python (`from tankgfx.fixed import *`)**: runs in the local simulator and transpiles to C.
- **C (`tg_types.h`, `fx_api.h`, `fx_dsp.h`)**: runs on the AC791N / WL82 (`pi32v2`, 360 MHz, no FPU, no `libc`).

In the **Usage** column of the tables below:
- `PY + C`: works in the Python simulator and transpiles to C without changes.
- `PC`: exists only in Python (may use `float` or `math`), so do not use it inside transpiled `process()`.
- `C`: available only in the firmware C code (`firmware/fx_dsp.h`, `fx_api.h`, `tg_types.h`).

---

## 1. Constants

| Name | Value | Usage | Description |
|---|---|---|---|
| `FS` / `FX_SAMPLE_RATE` | `44100` | `PY` / `C` | Audio sample rate in Hz. |
| `BLOCK` / `FX_BLOCK_FRAMES` | `64` | `PY` / `C` | Number of frames per block (~1.45 ms of audio). |
| `FX_STATE_SIZE` | `2048` | `C` | Maximum size of `ctx->state`, zeroed before `init`. |
| `FX_RAM_A_SIZE` | `0x28000` (160 KiB) | `C` | Memory arena `ctx->ram_a` (not zeroed automatically). |
| `FX_RAM_B_SIZE` | `0x30000` (192 KiB) | `C` | Memory arena `ctx->ram_b` (not zeroed automatically). |
| `FX_MAX_ACTIONS` | `8` | `PY + C` | Maximum number of custom actions registered per effect (codes `3..10`). |
| `KNOB_NAMES` | list (16 strings) | `PC` | ADC channel names read through the two 4051 muxes. |
| `KNOB_BIT(k)` | `(1u << (k))` | `C` | Bitmask used to test knob changes. |
| `SEG_A`, `SEG_B`, `SEG_C`, `SEG_D`, `SEG_H`, `SEG_P`, `SEG_DASH`, `SEG_DOT` | `u8` | `PY + C` | 7-segment display bitmasks (`a..g`, with the decimal point on bit 7). |

### Knobs

Inside functions (`control`, `process`, etc.), use the numeric constant (`ctx.knob[KNOB_GAIN]`, `knob_val(ctx, KNOB_GAIN)`). In the top-level configuration variables (`KNOBS`, `KNOB_LABELS`, `KNOB_RANGES`, `KNOB_CHOICES`, `DEFAULT_KNOBS`), use the matching string.

| Index | Constant | String | Physical label |
|---|---|---|---|
| `0` | `KNOB_MASTER` | `"MASTER"` | MASTER *(reserved when `USE_MASTER = True`)* |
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
| `15` | `KNOB_NC` | `"NC"` | Not connected |

### Top-level variables in a Python slot

These variables live at module scope in the `.py` file and drive both the web UI and the metadata emitted into the C `.h` header.

| Variable | Format | Purpose |
|---|---|---|
| `USE_MASTER` | `bool` (default `True`) | When enabled, the firmware applies `KNOB_MASTER` (`0..2×`) followed by `soft_clip()` on the final output. |
| `PEDAL_COLOR` | `"#rrggbb"` | Color of the pedal icon in the web UI. New files are initialized with a random color. |
| `PEDAL_TAG` | `str` (default `"FX"`) | Sets the pedal tag/category (e.g., `"Delay"`, `"Drive"`, `"Ambient"`) for filtering in the UI pedal picker. Also editable in the **Code** tab (in C use `#define <NAME>_PEDAL_TAG "..."` or override in `firmware/pedal_tags.json`). |
| `KNOBS` | `list[str]` or `dict[str, str]` | Knobs used by the effect. In `dict` form (e.g., `{"GAIN": "Drive"}`), the value also sets the display label. |
| `KNOB_LABELS` | `dict[str, str]` | Label displayed in the web UI and emitted as metadata in the `.h` file. |
| `KNOB_RANGES` | `dict[str, tuple\|dict]` | Defines the knob scale: `(min, max)` for integers, `(min, max, "snap")` for discrete steps with `±10` ADC hysteresis, `(min, max, "q12"\|"q15"\|"q8"\|"q4"[, "unit"])`, `(q12(min), q12(max)[, "unit"])`, or `{"min": ..., "max": ..., "scale": ..., "unit": ...}`. |
| `KNOB_UNITS` | `dict[str, str]` | Sets or overrides the unit displayed next to the knob value in the UI (e.g., `"ms"`, `"dB"`, `"%"`, `"Hz"`). In C, use `#define <NAME>_KNOB_UNITS(X)` with `X(KNOB, "unit")` entries or a `[unit]` suffix at the end of `- KNOB_X : description [ms]` comments in the `.h` header. |
| `KNOB_CHOICES` | `dict[str, list[str]]` | Option names for `snap` knobs. When set, the UI shows a dropdown instead of a number. |
| `DEFAULT_KNOBS` | `dict[str, int\|float]` | Initial values used by the UI and simulator, in `KNOB_RANGES` units (or `0..1023` when no range is declared). |
| `@action(id, label)` | decorator | Registers a `def my_action(ctx):` function as an action mappable to footswitches (in C use `<NAME>_ACTIONS(X)`). |

Example of `@action`:

```python
@action("tap_tempo", "Tap Tempo")
def do_tap_tempo(ctx):
    set_action_led(ctx, 64, 24, 0)

@action("freeze", "Freeze")
def toggle_freeze(ctx):
    ctx.state.frozen ^= 1
    set_action_led(ctx, 20, 56, 64) if ctx.state.frozen else set_action_led(ctx, 0, 0, 0)
```

In C, register actions in the `.h` header with `#define <NAME>_ACTIONS(X)` (each entry `X(id, "Label", c_fn)`) and implement `void c_fn(struct fx_ctx *ctx)` using `fx_set_rgb(ctx, r, g, b)` and `fx_set_act_rgb(ctx, idx, r, g, b)`.

The Press and Hold mapping for `A..D` configured in the UI is saved in `banks.json`, sent to the pedal over USB-MIDI SysEx (`0x06` / `0x01` legacy 2-slot, or `0x08` per slot up to `FX_MAX_CHAIN = 5` alongside `0x07` for the chain), and persisted in Flash (`CHAIN_STORE_VERSION = 4`).

Each bank supports up to `FX_MAX_CHAIN = 5` simultaneous effects sharing the `ram_a` (160 KiB) and `ram_b` (192 KiB) arenas. The firmware validates 16-byte-aligned usage in `chain_check_ram()` / `chain_build_bank()` and rejects chains that would overflow RAM (showing `E.` on the display and reporting `ram_overflow_mask` in telemetry `0x15`).

In the web UI, each chain accepts an optional name (`name` in `banks.json`, up to 32 characters) and displays small colored circles below the name matching the color and order of its pedals. Clicking the mini-pedal body (or `+ Pedal`) opens the searchable picker modal with tag sidebar filters; the metallic footswitch toggles `bypass` only, and both the footswitch section and pedal cards are collapsible with drag-and-drop reordering.

---

## 2. Context `ctx` (`struct fx_ctx`)

The `ctx` pointer is passed to every effect callback and provides access to memory, knobs, bypass state, and LEDs.

| Field | Type | Description |
|---|---|---|
| `ctx.state` | `void*` | Effect state (2 KiB, zeroed when switching or activating the slot). |
| `ctx.ram_a` | `void*` | 160 KiB DSP arena for audio buffers. |
| `ctx.ram_b` | `void*` | 192 KiB DSP arena for larger buffers. |
| `ctx.knob[k]` | `u16` (`0..1023`) | Filtered value of knob `k`. |
| `ctx.knob_changed` | `u16` | Bitmask indicating which knobs moved since the last `control()` call. |
| `ctx.bank` | `u8` | Index of the active chain. |
| `ctx.bypassed` | `u8` | `1` when bypassed, `0` when active. |
| `ctx.rgb[3]` | `u8` | Main pedal RGB color (used by `BYPASS` and `FOCUS`, typical range `0..64`). |
| `ctx.act_rgb[8][3]` | `u8` | Individual RGB color for each registered action (`0..7`, via `set_action_led` / `fx_set_act_rgb`). |
| `ctx.popup_t` | `u16` | Remaining popup duration on the 7-segment display (`~689` ≈ 1 s). |
| `ctx.popup_seg` | `u8` | Segment mask displayed while `popup_t > 0`. |
| `ctx.dbg[4]` | `u32` | Four free integers read by `tgfx.py report` for on-device debugging. |

---

## 3. Arithmetic and fixed-point

Because the processor has no FPU, all math running on the pedal uses integers. The helpers below keep Python and C behavior identical.

| Function | Usage | Description |
|---|---|---|
| `mq12(a, b)` | `PY + C` | Multiplies `a * b` using a 64-bit intermediate and shifts `>> 12` (`4096 = 1.0`). |
| `mq15(a, b)` | `PY + C` | Same idea in Q15: `(a * b) >> 15` (`32768 = 1.0`). |
| `cdiv(a, b)` | `PY + C` | Integer division truncated toward zero, matching C's `/` (`cdiv(-5, 2) == -2`). |
| `fx_abs(x)` / `abs(x)` | `PY + C` | Integer absolute value. |
| `clamp_s(x, lim)` | `PY + C` | Clamps `x` to `[-lim, +lim]` (hard clip). |
| `soft_clip(x)` | `PY + C` | Linear up to `|x| <= 24576`, parabolic curve up to `40960`, clamped at `±32767`. |
| `s24(x)` | `PY + C` | Sign extension from 24 to 32 bits. |
| `mul32(a, b)` | `PC` | Multiplies in the simulator and raises `Overflow32` if the result exceeds `s32`. |
| `chk32(v, what)` | `PC` | Checks whether a value still fits in `s32` during simulation. |
| `set_strict(flag)` | `PC` | Enables or disables automatic `Overflow32` checking. |

Integer casts available in `PY + C`: `i32(v)`, `s32(v)`, `u32(v)`, `s16(v)`, `u16(v)`, `u8(v)`.

---

## 4. Knobs, smoothing, and memory

### `knob_q12(ctx, k[, lo, hi])` and `knob_q15(ctx, k[, lo, hi])` (`PY + C`)
Converts `ctx.knob[k]` (`0..1023`) to Q12 (`0..4095`) or Q15 (`0..32767`) without division. When `lo` and `hi` are constants, the reading is mapped directly to `[q12(lo)..q12(hi)]` or `[q15(lo)..q15(hi)]`.

```python
mix = knob_q12(ctx, KNOB_DLY_MIX)
drive = knob_q12(ctx, KNOB_GAIN, 1.0, 5.0)
coeff = knob_q15(ctx, KNOB_TREBLE, 0.05, 0.9)
```

### `knob_range(ctx, k, lo, hi)` / `fx_knob_map(ctx, k, lo, hi)` (`PY + C`)
Performs linear integer mapping from `0..1023` to `[lo..hi]` (`0` becomes `lo`, `1023` becomes `hi`), without `float` or division. Also works with negative values or inverted ranges (`lo > hi`).

### `knob_snap(ctx, k, lo, hi)` / `fx_knob_snap(ctx, k, lo, hi, &mem)` (`PY + C`)
Returns an integer step in `[lo..hi]` with `±10` ADC hysteresis to keep the knob from flickering on step boundaries (supports up to 254 steps). In generated C, the transpiler automatically creates a `u8 _snap_<knob>` field in `state`. In the UI, the knob also locks to integer steps.

### `knob_val(ctx, k)` (`PY + C`)
Reads the knob using the range declared in `KNOB_RANGES` (calling `fx_knob_map` or `fx_knob_snap` under the hood). If the knob has no entry in `KNOB_RANGES`, it returns the raw `0..1023` value.

```python
KNOBS = ["TYPE", "GAIN", "VOLUME"]
KNOB_LABELS = {"TYPE": "Mode", "GAIN": "Drive", "VOLUME": "Output"}
KNOB_RANGES = {
    "TYPE": (0, 3, "snap"),
    "GAIN": (1.0, 5.0, "q12"),
    "VOLUME": (0.0, 1.5, "q12"),
}
KNOB_CHOICES = {"TYPE": ["Clean", "Soft", "Hard", "Octave"]}
DEFAULT_KNOBS = {"TYPE": 1, "GAIN": 2.5, "VOLUME": 1.0}

def control(ctx):
    st = ctx.state
    st.mode = knob_val(ctx, KNOB_TYPE)
    st.drive = knob_val(ctx, KNOB_GAIN)
    st.vol = knob_val(ctx, KNOB_VOLUME)
```

### `glide8(cur_x256, target, shift)` / `fx_glide8` (`PY + C`)
First-order exponential smoothing kept at `×256` scale so it does not stall before reaching the target: `cur_x256 + (((target << 8) - cur_x256) >> shift)`.
At 44.1 kHz, common values are `shift=6` (~1.5 ms), `shift=7` (~2.9 ms), and `shift=10` (~23 ms).

### `zeros(n)` / `fx_zero(dst, bytes)` (`PY + C`)
Called inside `init()`, `zeros(n)` reserves an `s16[n]` array in `ram_a`/`ram_b` and emits a call to `fx_zero()`, which clears the region using a `volatile` loop without relying on `libc`'s `memset`.

### `knob_index(name)` (`PC`)
Python helper that converts `"GAIN"`, `"KNOB_GAIN"`, `"gain"`, or `"9"` into the numeric index `9`.

---

## 5. Filters and EQ

### `lp_next(state, x, coeff_q15)` / `fx_lp1(&state, x, coeff_q15)` (`PY + C`)
One-pole low-pass filter: `state + mq15(x - state, coeff_q15)`. To get the complementary high-pass, subtract the filtered output from the input signal (`x - st.lp`).

Cutoff reference values at 44.1 kHz:
- `600` ≈ 130 Hz
- `2200` ≈ 480 Hz
- `4500` ≈ 1 kHz
- `16700` ≈ 5 kHz
- `32768` = fully open

### `eq_dip_lr(st, left, right, freq_hz, gain_db, q=2.0, fs=44100)` (`PY + C`)
Stereo peaking/dip filter for cutting or boosting a frequency band. In Python it computes RBJ coefficients in `float`; when transpiled it becomes `fx_biquad_peaking` + `fx_biquad_process_lr` with cached Q12 coefficients in `st`.

### `biquad_peaking_q12(freq_hz, gain_db, q=2.0, fs=44100)` (`PC`)
Computes and returns `(b0, b1, b2, a1, a2)` already converted to Q12, useful for inspection or precomputed tables.

### `fx_biquad_peaking(&bq, freq_hz, gain_db, q_x10)` and `fx_biquad_process_lr(&bq, &L, &R)` (`C`)
Integer-only C version for stereo peaking/dip EQ. Accepts `50..16000 Hz`, `-18..+18 dB`, and `q_x10` from `5` to `100` (`Q = 0.5` to `10.0`).

---

## 6. LFO, windows, and delay

### `sin_q12(phase)` / `fx_sin_q12(phase)` (`PY + C`)
Parabolic sine approximation in `[-4096..+4096]` from a `u32` phase (`0..2^32`). Phase `0` returns `-4096`, `0x40000000` crosses `0`, and `0x80000000` peaks at `+4096`. For cosine, add a quarter cycle: `sin_q12(phase + 0x40000000)`.

### `hann_q12(phase_16)` / `fx_hann_q12(phase_16)` (`PY + C`)
Smoothstep window in `[0..4096]` for a 16-bit phase (`0..65535`). Useful for pitch-shifter or granular crossfades, since two windows offset by half a cycle sum to roughly 1: `hann_q12(p) + hann_q12(p + 32768) ≈ 4096`.

### `read_delay_q4(buf, mask, write_idx, delay_q4)` / `fx_read_delay_s16_q4` (`PY + C`)
Reads an `s16` ring buffer with `1/16`-sample linear interpolation, where `delay_q4 = samples << 4`. This lets delay times sweep (for chorus, flanger, or vibrato) much more smoothly than integer-sample reads. Buffer length must be a power of 2, with `mask = len - 1`.

---

## 7. Converters

When called with constant arguments, the transpiler folds the expression at compile time and writes only the resulting integer into the generated C.

| Function | Usage | Example |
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

## 8. Simulating C effects on the PC

To test an effect written directly in C before flashing the pedal, the project uses TinyCC locally to compile and run the slot on a WAV file:

```powershell
# Downloads TinyCC 0.9.27 win64 into tools/hostcc/ (gitignored)
python tgfx.py hostcc

# Processes a WAV file through a C slot
python tgfx.py proto firmware/slots/my_effect.c --in proto/audio_teste/di_guitarra_1.wav --out out.wav
```

Each run compiles the effect to `firmware/build/hostsim/<name>_<hash>.exe` using `tools/tankgfx/host/tg_host.c` and executes it in a separate subprocess. This validates the sound and logic, not real CPU load on the hardware — for that, check `python tgfx.py report` or USB-MIDI telemetry.
