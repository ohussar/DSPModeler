# DSP Modeler for M-VAVE Tank-G v2

**English** | [Português (BR)](README.pt-BR.md)

*Note:* this project is developed with the help of generative AI models as a hobby for study. Pull requests are welcome, but there is no guarantee they will be merged. The pedals that were not developed with AI were built by me and are subject to change at any time.

A **modular bare-metal** firmware with **effect chains / banks** and a simple **Python workflow** to develop and test effects. Derived from [**GHR AMBIENT 0.11**](https://github.com/daneguitarist/ghr-ambient-tank-g) and tested on real hardware (`TANK-Gv2_098`).

> The USB PID was changed from `0x000A` to `0x000B` so Windows recognizes the new audio and MIDI interfaces automatically when connecting the pedal.

## Local HTML interface

The interface lets you build signal chains, edit or create new slots, and test **Python pedal** code directly on your PC before flashing to the Tank-G's memory.

- Run `python tgfx.py shortcut` in the root folder to create a Desktop shortcut, double-click [`abrir_interface.bat`](abrir_interface.bat), or run `python tgfx.py ui` to open the interface directly.

It runs at `http://127.0.0.1:8765/` and allows you to customize a range of features, including **pedal knobs**, **footswitch actions**, a simple **Python editor**, and **preview sound** with a set of `.wav` DI inputs, plus **real-time telemetry** from the pedal, compiling Python code, **backing up** the pedal's native firmware, **installing** the firmware, and generating a simple **report**.

## Python and C coding

Python coding only translates the code into C, so it is not a wrapper. It is still simpler than C, though not that much simpler. **Don't use any external libraries**, as they are not supported.

Documentation is included, along with a simple tutorial:
- **Function and constant reference:** [`docs/REFERENCIA_FUNCOES.en.md`](docs/REFERENCIA_FUNCOES.en.md)
- **Fixed-point audio and DSP guide:** [`docs/TUTORIAL_AUDIO_DSP.en.md`](docs/TUTORIAL_AUDIO_DSP.en.md)

*Always be careful when editing the bare-metal code, as it can damage your pedal permanently.* The main goal is programming effects.

## Banks and Signal Chains

`A + B` jumps to the next bank and `C + D` goes back to the previous bank. Inside the active bank, the four footswitches let you control actions and knob focus when knobs are shared between effects. Currently *only two pedals* are allowed in the same chain.

Each bank has access to **352 KiB** of RAM (160 KiB of `ram_a` and 192 KiB of `ram_b`) and a state buffer (**2 KiB**) for storing useful variables that carry over between blocks, like buffer indices and more.

Banks are saved to [`firmware/banks.json`](firmware/banks.json), which generates [`firmware/fx_slots.c`](firmware/fx_slots.c) when compiled.

## Emergency shortcuts and recovery

If an effect freezes or you need to enter flashing mode (USB loader) quickly:

- **Hold `A` while powering on**: boots straight into the USB loader before loading any effect, useful if a new firmware freezes during startup.
- **Hold `A + D` for 2 seconds (while running)**: safely exits to the USB loader so you can reflash the firmware or read the status report.
- **Hold `B + C` for 5 seconds**: triggers an intentional hang to test the watchdog (after the watchdog resets the chip, the pedal automatically enters the USB loader).
- **Automatic recovery**: if the watchdog triggers due to a real freeze or an I2S timeout occurs, the firmware also reboots directly into the USB loader.
- **USB-MIDI command**: the web interface and CLI scripts (`python tgfx.py install` / `report`) can also send a SysEx message to put the pedal into the USB loader without pressing any footswitches.

## Risk warnings and Dependencies

- **Use at your own risk**: always back up the original memory before trying the firmware and store it in a safe place.
- **Windows requirements**: Python 3.11+ and JieLi `pi32v2` installed in `C:\JL\pi32\bin\` + `C:\JL\pi32\pi32v2-include` headers.
- **Attention to volume and operations**: always double-check all operations in your code. A single wrong value can produce an extremely loud sound. Pay attention to *integer overflow*, *buffer limits*, and scaling before installing your effects on the pedal.

## License and credits

`GPL-3.0-only` - consult [`LICENSING.md`](LICENSING.md) and [`LICENSE`](LICENSE). Credits: **GerbilHamster Records** ([GHR AMBIENT 0.11](https://github.com/daneguitarist/ghr-ambient-tank-g)), **Leo Kuroshita / Hügelton Instruments** (Felucca USB-MIDI), and **kagaimiq** (`jielie` / `jl-uboot-tool`).

DI guitar sample audios in `proto/audio_teste/` have their own licenses (CC-BY-4.0, CC0, and Public Domain - see [`proto/audio_teste/CREDITS.txt`](proto/audio_teste/CREDITS.txt)).
