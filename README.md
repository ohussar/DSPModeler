# TANK-G FX BASE (M-VAVE Tank-G v2)

Base bare-metal modular com **sistema de bancos** e **workflow completo em Python** (licença `GPL-3.0-only`, derivada de **GHR AMBIENT 0.11**) para programar quaisquer efeitos na **M-VAVE Tank-G v2** (SoC JieLi AC791N / WL82, `pi32v2`). Testada em hardware real `TANK-Gv2_098`.

**Boot 100% silencioso** (sem beep ao ligar nem ao sair para o loader).

## Áudio USB Full-Duplex + USB-MIDI

O firmware agora expõe um dispositivo composto class-compliant (**UAC 1.0 + USB-MIDI**, sem necessidade de driver extra no Windows):
- **Reprodução do PC (Speaker OUT, 44,1 kHz, 16-bit estéreo, EP3 OUT)**: o áudio do PC (backing tracks, metrônomo, DAW) é misturado na saída da pedaleira com controle de volume/mudo pelo Windows.
- **Gravação no PC (Mic/Line IN, 44,1 kHz, 16-bit estéreo, EP3 IN)**: envia o sinal estéreo da guitarra processada para a DAW/gravador **sem** realimentar o playback do PC.
- **USB-MIDI (EP4)**: mantido com o nome `"Tank-G FX"` e resposta de identidade `TGFX-BASE-0.2` + *soft key* SysEx para o instalador.

> O PID USB foi atualizado de `0x000A` para `0x000B` para que o Windows reconheça automaticamente as novas interfaces de áudio ao plugar a pedaleira.

## Interface Visual Local (HTML)

Para gerenciar bancos, editar/criar slots em Python e **testar o código com áudio fixo de guitarra sem gravar na pedaleira**:
- Use o atalho **Tank-G FX Studio** na Área de Trabalho (recrie com `python tgfx.py shortcut`), dê dois cliques em [`abrir_interface.bat`](abrir_interface.bat), ou rode:
```powershell
python tgfx.py ui
```
A interface abre em `http://127.0.0.1:8765/` (instância única, sem janela preta de console, com botão **Encerrar** no topo) e mostra:
- Em qual **banco** cada efeito está (display 7-seg, cor do anel RGB, `MASTER` e botões `+ Banco` / `- Banco`).
- Editor de slots Python com salvamento e transpilação imediata (efeitos C manuais como `posthaze.c` e `harmonist.c` ficam somente leitura).
- Testador offline com **5 gravações reais de guitarra elétrica DI clean** (44,1 kHz, créditos em [`proto/audio_teste/CREDITS.txt`](proto/audio_teste/CREDITS.txt)) + **3 áudios sintéticos** + botão **Carregar WAV** (suporta PCM inteiro e IEEE float 32-bit), sliders dos knobs, forma de onda antes/depois, player A/B e contagem de clips.
- Botões para **Compilar + fsim2**, **Backup**, **Instalar na Pedaleira** e **Ler Relatório**.

## Programando em Python (`tgfx.py`)

O firmware na pedaleira continua em código de máquina bare-metal (sem VM Python no chip, para garantir latência zero), mas **todo o fluxo de criação de efeitos e build roda em Python**:

- **Referência completa de funções:** [`docs/REFERENCIA_FUNCOES.md`](docs/REFERENCIA_FUNCOES.md)
- **Tutorial do básico de áudio (DSP):** [`docs/TUTORIAL_AUDIO_DSP.md`](docs/TUTORIAL_AUDIO_DSP.md)
- **Exemplo pronto em Python:** [`slots_py/overdrive_exemplo.py`](slots_py/overdrive_exemplo.py)

```powershell
# Ver bancos, efeitos e uso da flash
python tgfx.py status

# Criar um novo slot em Python (blank, gain, lowpass, tremolo ou echo) e colocar no banco 3
python tgfx.py new meu_eco --template echo --bank 3 --seg E --rgb 20,60,60

# Simular e ouvir no computador (gera WAV sem encostar na pedaleira)
python tgfx.py proto slots_py/overdrive_exemplo.py --tone 220 --out od.wav

# Transpilar slots_py/*.py -> C, gerar fx_slots.c, rodar lint, compilar e simular flash (fsim2)
python tgfx.py build --fsim

# Gravar na pedaleira e inspecionar telemetria (CPU, níveis, áudio USB)
python tgfx.py install
python tgfx.py report
```

Outros comandos úteis: `python tgfx.py assign <banco> <efeito|none>`, `python tgfx.py set-banks <N>`, `python tgfx.py transpile`, `python tgfx.py lint`, `python tgfx.py backup`, `python tgfx.py restore`.

## Arquitetura: Bancos de Efeitos

- **`A + B`**: sobe de banco (`P → H → C → d → P`).
- **`C + D`**: desce de banco (`P → d → C → H → P`).
- Dentro do banco ativo, **todos os 4 footswitches (`A, B, C, D`, tap e hold)** e os **4 anéis RGB** pertencem ao efeito, junto com posse exclusiva da arena de **352 KiB** (`ram_a` 160 KiB + `ram_b` 192 KiB) e `state` de **2 KiB** (zerado automaticamente antes de `init()`).
- Os bancos são definidos em [`firmware/banks.json`](firmware/banks.json), que gera [`firmware/fx_slots.c`](firmware/fx_slots.c) automaticamente.
- Com `"use_master": true`, o motor adiciona `KNOB_MASTER` à UI e aplica ganho `0..2×` (unidade em 12h) + `soft_clip()`.

## Banco 1 (`P`): Posthaze Infinite Ensemble

| Footswitch | Tap | Hold (~0,6 s) | Cor do anel |
|---|---|---|---|
| **A** | Bypass / Ativo | Wet-Only (corta seco) | Azul nebuloso (magenta em Wet-Only) |
| **B** | Drone infinito ON/OFF | Drone infinito ON/OFF | Rosa quente quando ativo |
| **C** | Eco analógico ON/OFF | Repetição infinita do eco | Azul (ciano forte em hold) |
| **D** | Cordas / Ensemble ON/OFF | Cordas / Ensemble ON/OFF | Violeta quando ativo |

| Knob | Função |
|---|---|
| `MASTER` | Volume geral (`0..2×`, unidade em 12h) |
| `GAIN` | Nível do sinal seco (mín. = 100% *wet*, 12h+ = unidade) |
| `VOLUME` | Nível das cordas / ensemble |
| `BASS` | Nível do Drone congelado |
| `TYPE` | Voicing das cordas (`16'+8'` → `8'` → `16'+8'+4'`) |
| `NOISE GATE` | Crescendo (*auto-swell*, mín. = sem atraso) |
| `MOD SPEED` / `MOD FX` | Velocidade / Profundidade do chorus ensemble |
| `DLY TIME` / `DLY MIX` / `MIDDLE` | Tempo / Nível / Feedback do eco analógico |
| `RVB DECAY` / `RVB MIX` | Duração / Nível do reverb estéreo |
| `TREBLE` | Tone (escuro/enevoado até aberto/brilhante) |

## Banco 2 (`H`): Harmonist (estilo Boss PS-6)

| Footswitch | Tap | Cor do anel |
|---|---|---|
| **A** | Bypass / Ativo | Verde esmeralda |
| **B** | Voz 1 ON/OFF | Verde-água (se intervalo ≠ Off) |
| **C** | Voz 2 ON/OFF | Azul (se intervalo ≠ Off) |
| **D** | S-Bend (+1 oitava) ON/OFF | Vermelho-laranja quando ativo |

| Knob | Função | Display |
|---|---|---|
| `MASTER` | Volume geral (`0..2×`, unidade em 12h) | `0..9` |
| `GAIN` | Nível da guitarra seca (mín. = 100% *wet*, 12h+ = unidade) | `0..9` |
| `TYPE` | Tonalidade (12 tons) | `C, C., d, d., E, F, F., G, G., A, A., b` *(ponto = `#`)* |
| `MOD FX` | Escala (13 escalas) | `1` Maior · `2` Menor Nat. · `3` Menor Harm. · `4` Menor Melód. · `5` Dórico · `6` Mixolídio · `7` Frígio · `8` Lídio · `9` Fríg. Dom. · `A` Penta Maior · `b` Penta Menor · `u` Blues Menor · `c` Cromático |
| `DLY TIME` | Intervalo Voz 1 | `-` Off · `8.` -Oct · `6.` -6ª · `5.` -5ª · `4.` -4ª · `3.` -3ª · `0` Detune · `3` +3ª · `4` +4ª · `5` +5ª · `6` +6ª · `8` +Oct |
| `DLY MIX` | Nível Voz 1 | `0..9` |
| `RVB DECAY` | Intervalo Voz 2 | Mesmo mapa da Voz 1 |
| `RVB MIX` | Nível Voz 2 | `0..9` |
| `TREBLE` | Tone das vozes harmonizadas | `0..9` |
| `MOD SPEED` | Abertura estéreo L/R | `0..9` |
| `NOISE GATE` | Velocidade da rampa do S-Bend | `0..9` |

## Bancos 3 (`C`) e 4 (`d`)
Vazios (pass-through limpo), prontos para novos efeitos via `python tgfx.py new ...` ou `python tgfx.py assign ...`.

## Escape hatches (recuperação)
- Segurar **A** ao plugar o USB (2 s) → USB loader
- Reset por watchdog → USB loader
- Segurar **A + D** por 2 s → USB loader (silencioso)
- Segurar **B + C** por 5 s → teste deliberado de travamento
- USB-MIDI SysEx `F0 22 24 35 7D F7` → USB loader

## Aviso de risco e requisitos
- **Use por sua conta e risco:** sempre execute `1_BACKUP.bat` (ou `python tgfx.py backup`) e guarde seu backup original em local seguro antes de gravar qualquer firmware. Os backups, dumps e logs em `installer/` são bloqueados pelo `.gitignore` e nunca devem ser enviados para o Git.
- **Requisitos no Windows:** Python 3.11+ e a toolchain JieLi `pi32v2` instalada em `C:\JL\pi32\bin\` (headers em `C:\JL\pi32\pi32v2-include`).

## Licença e créditos
`GPL-3.0-only` — veja [`LICENSING.md`](LICENSING.md) e [`LICENSE`](LICENSE). Créditos: **GerbilHamster Records** (GHR AMBIENT 0.11), **Leo Kuroshita / Hügelton Instruments** (Felucca USB-MIDI) e **kagaimiq** (`jielie` / `jl-uboot-tool`). Áudios de teste DI em `proto/audio_teste/` têm licenças próprias (CC-BY-4.0, CC0 e Domínio Público — veja [`proto/audio_teste/CREDITS.txt`](proto/audio_teste/CREDITS.txt)).
