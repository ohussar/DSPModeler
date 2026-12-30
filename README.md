# TANK-G FX BASE (M-VAVE Tank-G v2)

Observação: Este projeto foi desenvolvido com auxílio de modelos de IA generativos. Os dois efeitos em C já incluídos (`firmware/slots/posthaze.*` e `firmware/slots/harmonist.*`) foram gerados por IA.

Base bare-metal modular com **sistema de bancos** e **workflow completo em Python** (licença `GPL-3.0-only`, derivada de **GHR AMBIENT 0.11**) para programar quaisquer efeitos na **M-VAVE Tank-G v2** (SoC JieLi AC791N / WL82, `pi32v2`). Testada em hardware real `TANK-Gv2_098`.

> O PID USB foi atualizado de `0x000A` para `0x000B` para que o Windows reconheça automaticamente as novas interfaces de áudio ao plugar a pedaleira.

## Interface Visual Local (HTML)

Para gerenciar bancos, editar/criar slots em Python e **testar o código com áudio fixo de guitarra sem gravar na pedaleira**:
- Use o atalho **Tank-G FX Studio** na Área de Trabalho (recrie com `python tgfx.py shortcut`), dê dois cliques em [`abrir_interface.bat`](abrir_interface.bat), ou rode:
```powershell
python tgfx.py ui
```
A interface abre em `http://127.0.0.1:8765/` e mostra:
- Em qual **banco** cada efeito está (display 7-seg, cor do anel RGB, `MASTER` e botões `+ Banco` / `- Banco`).
- Editor de slots Python com salvamento e transpilação imediata (efeitos C manuais como `posthaze.c` e `harmonist.c` ficam somente leitura).
- Testador offline com **5 gravações reais de guitarra elétrica DI clean** (44,1 kHz, créditos em [`proto/audio_teste/CREDITS.txt`](proto/audio_teste/CREDITS.txt)) + **3 áudios sintéticos** + botão **Carregar WAV** (suporta PCM inteiro e IEEE float 32-bit), sliders dos knobs, forma de onda antes/depois, player A/B e contagem de clips.
- Preview em **tempo real e WAV A/B também para efeitos em C** (`firmware/slots/*.c`, incluindo `posthaze` e `harmonist`): compilados localmente para o PC com TinyCC (baixado automaticamente na 1ª vez, ~1,5 MB) e rodados em subprocesso isolado.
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

<<<<<<< HEAD
## Aviso de risco e requisitos
- **Use por sua conta e risco:** sempre execute `1_BACKUP.bat` (ou `python tgfx.py backup`) e guarde seu backup original em local seguro antes de gravar qualquer firmware. Os backups, dumps e logs em `installer/` são bloqueados pelo `.gitignore` e nunca devem ser enviados para o Git.
- **Requisitos no Windows:** Python 3.11+ e a toolchain JieLi `pi32v2` instalada em `C:\JL\pi32\bin\` (headers em `C:\JL\pi32\pi32v2-include`).
- **Sempre utilize com cuidado**: Mesmo quando programando o efeito em Python, certifique-se de que tudo está correto (números, operações, etc.), pois apenas um número errado pode não só distorcer o áudio mas também produzir um volume extremamente alto, então fique atento com overflows, *bit flips* e outros casos.

=======

## Aviso de risco e requisitos
- **Use por sua conta e risco:** sempre execute `1_BACKUP.bat` (ou `python tgfx.py backup`) e guarde seu backup original em local seguro antes de gravar qualquer firmware. Os backups, dumps e logs em `installer/` são bloqueados pelo `.gitignore` e nunca devem ser enviados para o Git.
- **Requisitos no Windows:** Python 3.11+ e a toolchain JieLi `pi32v2` instalada em `C:\JL\pi32\bin\` (headers em `C:\JL\pi32\pi32v2-include`).
- **Sempre utilize com cuidado**: Mesmo quando programando o efeito em python, certifique-se que tudo está correto (números, operações, etc.), pois apenas um número errado pode não só distorcer o áudio mas também produzir um volume extremamente alto, então fique atento com bit - flips e outros casos.
>>>>>>> 5b8e190ce8d41a9948d7be01843c28c6e0f5e3c0
## Licença e créditos
`GPL-3.0-only` — veja [`LICENSING.md`](LICENSING.md) e [`LICENSE`](LICENSE). Créditos: **GerbilHamster Records** (GHR AMBIENT 0.11), **Leo Kuroshita / Hügelton Instruments** (Felucca USB-MIDI) e **kagaimiq** (`jielie` / `jl-uboot-tool`). Áudios de teste DI em `proto/audio_teste/` têm licenças próprias (CC-BY-4.0, CC0 e Domínio Público — veja [`proto/audio_teste/CREDITS.txt`](proto/audio_teste/CREDITS.txt)).
