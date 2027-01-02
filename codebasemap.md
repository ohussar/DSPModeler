# Codebase Map

> **Regra de uso:** Antes de ler arquivos grandes (>= 1000 linhas), confira se a seção relevante do prompt está listada abaixo e leia apenas a faixa de linhas indicada (`StartLine`/`EndLine`). Se a seção não estiver no mapa, faça uma busca pontual com Python one-liner.

## tools/tankgfx/web/index.html (5277 lines)
- **CSS / Layout:** L8-L1381
- **HTML Tab Chains (Telemetry, Strip, Active Chain, Audio/MIDI bar, Pedal Picker modal):** L1382-L1509
- **HTML Tab Code (Effects bar, Color/Tag editor, New form, Editor, Console):** L1510-L1567
- **HTML Tab Docs (Subtabs, TOC, Body):** L1568-L1648
- **i18n (`I18N`, `t`, `applyStaticI18n`, `setSiteLang`):** L1649-L2397
- **Header & Telemetry (`renderHeader`, `renderTelemetry`):** L2398-L2557
- **Chain strip & Active chain (`renderChainStrip`, `renderActiveChain`):** L2558-L2956
- **Knob math & Rotary knob cards (`knobAngleFromRaw`, `buildKnobCard`):** L2957-L3293
- **Mini-pedals & Pedal Picker (`buildMiniPedalVisual`, `renderMiniPedal`, `openPedalPicker`):** L3294-L3875
- **Pedal cards (`buildPedalBox`, `renderPedals`):** L3876-L4048
- **Clips & Templates (`renderClipsAndTemplates`):** L4049-L4087
- **Live audio streaming (`stopLive`, `pumpLive`, `startLive`):** L4088-L4254
- **Web MIDI & SysEx (`sendMidiCC`, `onMidiMessage`, `syncChainsToPedal`, `refreshMidiPorts`):** L4255-L4599
- **Code Editor Tab (`renderEffectsBar`, `selectEffect`, `saveCurrentCode`):** L4600-L4739
- **Docs Tab (`renderMarkdown`, `loadDocs`, `showDocSection`, `showTab`):** L4740-L5236
- **Auto-reload (`watchTick`) & Boot:** L5237-L5277

## firmware/main.c (2689 lines)
- **Diag register snapshot (`snap_regs`):** L26-L45
- **Timings & `engine_state` struct:** L46-L174
- **Low-level utils, Watchdog & `enter_loader`:** L175-L262
- **GPIO, 74HC595 LEDs, ADC, RGB rings, `i2s_poll`:** L263-L392
- **Hardware init (`hw_init`):** L393-L524
- **Chain store defaults, RAM guard & builder:** L525-L936
- **Flash persistence (`flash_store_load`, `flash_store_save`):** L937-L1007
- **Bank activation & switching (`chain_fill_default_btns`, `bank_activate_ex`, `switch_bank_step`):** L1008-L1215
- **Audio block loop (`audio_process_block`):** L1216-L1411
- **Knob scan, debounce & focus (`scan_knobs`, `debounce_footswitches`, `set_knob_focus_ex`):** L1412-L1616
- **Footswitch tap/hold dispatch:** L1617-L1665
- **USB-MIDI telemetry & SysEx (`send_telemetry`, `process_app_sysex`, `process_midi_in`):** L1666-L2089
- **Emergency shortcuts & footswitch scan (`handle_footswitch_actions`, `scan_footswitches`):** L2090-L2409
- **Status report & entrypoint (`publish_status`, `tg_main`):** L2410-L2689

## tools/tankgfx/webui.py (2286 lines)
- **Fixed audio clips (Karplus-Strong):** L66-L202
- **Effect inspection, units, colors & tags:** L203-L796
- **State builder (`build_state`):** L797-L994
- **Effect detail (`load_effect_detail`):** L995-L1013
- **Bank/Effect handlers (`save_banks`, `create_effect`, `set_effect_color`, `set_effect_tag`, `save_effect`, `delete_effect`):** L1014-L1275
- **Offline test (`test_effect_offline`):** L1276-L1621
- **Live streaming (`live_start`, `live_step_chunk`):** L1622-L2000
- **Auto-reload (`watch_versions`):** L2001-L2013
- **Build / Report / Flash (`run_build`, `read_report`, `launch_flash`):** L2014-L2075
- **HTTP server & routes (`_Handler`, `serve`):** L2076-L2286

## tools/tankgfx/transpile.py (1365 lines)
- **Const evaluation & schema parsing (`_const_eval_num`, `_parse_schema_dict`):** L75-L275
- **Slot transpiler (`_SlotTranspiler`):** L276-L1329
- **Entrypoints (`transpile_file`, `transpile_all`):** L1330-L1365

## Effects
- **`slots_py/`:** `bingus.py`, `distortion.py`, `doubler.py`, `overdrive_exemplo.py`, `rotary.py`
- **`firmware/slots/`:** `bingus.c`, `distortion.c`, `doubler.c`, `harmonist.c`, `overdrive_exemplo.c`, `posthaze.c`, `rotary.c`
