# Licensing

This project (`tankg-fx-base`) is free software licensed under the **GNU General Public License, version 3 only** (`GPL-3.0-only`, full text in [`LICENSE`](LICENSE)).

It is a derivative work of **GHR AMBIENT 0.11** ([daneguitarist/ghr-ambient-tank-g](https://github.com/daneguitarist/ghr-ambient-tank-g)), preserving the original license and credits. If you distribute firmware binaries built from this base, you must distribute the corresponding complete source code under `GPL-3.0-only`.

## Credits & Origins

| Component | Attribution |
| --- | --- |
| `firmware/crt0.S`, `firmware/app.ld`, `firmware/main.c` (platform/HAL/escape hatches), `installer/tankg_flash.cs`, `installer/tankg_flash.ps1`, `installer/*.bat`, `tools/fsim2.cs` | Derived from GHR AMBIENT 0.11 — Copyright (C) 2026 GerbilHamster Records (`GPL-3.0-only`). `crt0.S` and `app.ld` follow the entry and memory map of Felucca's FM-1 platform. |
| `firmware/tg_usb.c`, `firmware/tg_usb_hw.h` (USB-MIDI driver) | Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments — Felucca's `src/usb.c` and `fm1_usb.h` (via MOTES 0.5), adapted for Tank-G v2 by GerbilHamster Records (`GPL-3.0-only`). Full-duplex UAC 1.0 USB Audio (44.1 kHz 16-bit stereo) added by `tankg-fx-base` contributors (`GPL-3.0-only`). |
| `firmware/tg_types.h`, `firmware/tg_hw.h`, `firmware/fx_api.h`, `firmware/fx_dsp.h`, `firmware/fx_slots.c`, `firmware/banks.json`, `firmware/build.ps1`, `tools/run_fsim2.ps1`, `TANK-Gv2_098` layout fix in `tankg_flash.cs` | Clean modular bank-based FX engine, fixed-point DSP helpers, and Windows build tooling (`GPL-3.0-only`). |
| `firmware/slots/*`, `slots_py/*`, `tgfx.py`, `tools/tankgfx/*`, `abrir_interface.bat`, `docs/*` | Effect slots, Python-to-C transpiler, offline audio simulator, local HTML studio UI, icon generator, and documentation (`GPL-3.0-only`). |

## Third-Party Test Audio (`proto/audio_teste/`)

The reference audio files in `proto/audio_teste/` are licensed separately from the `GPL-3.0-only` source code (see [`proto/audio_teste/CREDITS.txt`](proto/audio_teste/CREDITS.txt) for full details):

| File(s) | Author / Source | License |
| --- | --- | --- |
| `di_guitarra_1.wav`, `di_guitarra_2.wav`, `di_guitarra_3.wav` | Mike Oliphant ([DryGuitarSamples](https://github.com/mikeoliphant/DryGuitarSamples)) | **CC-BY-4.0** (modified: 44.1 kHz mono 16-bit, trimmed leading silence) |
| `di_acordes_clean.wav` | João Felipe Santos ([jfsantos/guitar-fx](https://github.com/jfsantos/guitar-fx)) | **Public Domain** (modified: trimmed leading silence) |
| `di_riff_clean.wav` | aceinet (Freesound #417150, via `jfsantos/guitar-fx`) | **CC0 1.0** (modified: 9.0 s clip, 20 ms fade-out) |
| `arpejo_guitarra.wav`, `nota_unica_a3.wav`, `grave_e2.wav` | Synthesized locally by `tools/tankgfx/webui.py` | **GPL-3.0-only** |

## External Components Not Included

| What | Source |
| --- | --- |
| `wl82loader.bin` (JieLi USB RAM loader) | Downloaded at runtime by the installer from [kagaimiq/jl-uboot-tool](https://github.com/kagaimiq/jl-uboot-tool) (commit `adb3f18`), verified by SHA-256 `d41da6126760c9d66660bcc0cac8d27d221806c5e369a8036921efe68dca5376`. |
| M-VAVE factory firmware & settings | Never shipped or committed. Built locally from the user's own pedal backup (ignored by `.gitignore`). |
| JieLi toolchain / SDK | Only the compiler/linker (`C:\JL\pi32\bin\`) is used to build. Nothing from the SDK or libc is linked in (`-nostdlib`). |

JieLi's flash formats, SFC cipher, and USB loader protocol were documented by kagaimiq in [jielie](https://github.com/kagaimiq/jielie) and [jl-uboot-tool](https://github.com/kagaimiq/jl-uboot-tool) (MIT).

## USB ID

Uses `pid.codes` test VID **`0x1209`**, PID **`0x000B`** (bumped from GHR AMBIENT's `0x000A` after adding UAC 1.0 composite USB Audio so Windows re-enumerates properly).

## Trademarks

"M-VAVE" and "Tank-G" belong to their respective owners. "Felucca" and "Hügelton Instruments" belong to Hügelton Instruments. "JieLi" belongs to Zhuhai Jieli Technology. Any other third-party product names belong to their respective trademark holders; this project is an independent open-source implementation and is not affiliated with or endorsed by any of them.
