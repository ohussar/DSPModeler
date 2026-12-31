# TANK-G FX BASE (M-VAVE Tank-G v2)

Observação: este projeto foi desenvolvido com auxílio de modelos de IA generativos, como um hobby. Pull requests são bem-vindos, mas não há garantia que serão aceitos. Os pedais que não foram gerados por IA foram programados por mim e estão sujeitos a mudanças a qualquer momento, sem aviso prévio.

Base bare-metal modular com **cadeias/bancos de efeitos** e **workflow em Python** para desenvolver e testar efeitos na **M-VAVE Tank-G v2** (SoC JieLi AC791N / WL82, `pi32v2`). A licença é `GPL-3.0-only`, derivada do [**GHR AMBIENT 0.11**](https://github.com/daneguitarist/ghr-ambient-tank-g), e o firmware foi testado em hardware real `TANK-Gv2_098`.

> O PID USB foi alterado de `0x000A` para `0x000B` para que o Windows reconheça as novas interfaces de áudio e MIDI automaticamente ao conectar a pedaleira.

## Interface Visual Local (HTML)

A interface local permite montar cadeias de efeitos, editar e criar slots em Python e testar o áudio no PC antes de gravar qualquer coisa na pedaleira. Para abrir:
- Use o atalho **Tank-G FX Studio** na Área de Trabalho (recrie com `python tgfx.py shortcut`);
- Dê dois cliques em [`abrir_interface.bat`](abrir_interface.bat);
- Ou rode `python tgfx.py ui`.

Ela sobe em `http://127.0.0.1:8765/` e oferece:
- Montagem visual da cadeia (com um ou dois efeitos em série, mini-pedais coloridos, LED de bypass e dropdown de seleção logo abaixo de cada pedal).
- Controles com knobs rotativos reais (arraste vertical, teclado e valor editável dentro do range), além de suporte a `snap` e listas de opções (`KNOB_CHOICES`).
- Controle remoto dos knobs e telemetria de CPU/RAM via Web MIDI, além de configuração das ações de `tap` e `hold` dos footswitches `A..D`.
- Editor de código para slots Python com escolha da cor do pedal (`PEDAL_COLOR`), salvamento e transpilação imediata (efeitos em C ficam em modo somente leitura).
- Teste em tempo real para efeitos em Python e em C (`firmware/slots/*.c`). Os slots em C são compilados localmente com TinyCC (baixado automaticamente na primeira execução, ~1,5 MB) e rodam em um subprocesso isolado.
- Botões para **Compilar**, **Backup**, **Instalar na Pedaleira** e **Ler Relatório**.

## Programando em Python (`tgfx.py`)

Na pedaleira, o código roda em bare-metal (sem VM Python no chip, para manter a latência baixa e previsível). Ainda assim, todo o ciclo de desenvolvimento — criar o efeito, testar o áudio, transpilar para C, compilar e gravar — pode ser feito via `tgfx.py`:

- **Referência de funções e constantes:** [`docs/REFERENCIA_FUNCOES.md`](docs/REFERENCIA_FUNCOES.md)
- **Guia de áudio e DSP em fixed-point:** [`docs/TUTORIAL_AUDIO_DSP.md`](docs/TUTORIAL_AUDIO_DSP.md)
- **Exemplo pronto em Python:** [`slots_py/overdrive_exemplo.py`](slots_py/overdrive_exemplo.py)

```powershell
# Mostra bancos/cadeias, efeitos disponíveis e uso da Flash
python tgfx.py status

# Cria um novo slot em Python (blank, gain, lowpass, tremolo ou echo) no banco 3
python tgfx.py new meu_eco --template echo --bank 3 --seg E --rgb 20,60,60

# Simula um slot .py ou .c no computador e gera um WAV, sem encostar na pedaleira
python tgfx.py proto slots_py/overdrive_exemplo.py --tone 220 --out od.wav

# Transpila slots_py/*.py para C, gera fx_slots.c, roda lint, compila e simula a Flash (fsim2)
python tgfx.py build --fsim

# Grava na pedaleira e lê o relatório (CPU, níveis, overruns, USB)
python tgfx.py install
python tgfx.py report
```

Outros comandos úteis: `python tgfx.py assign <banco> <efeito|none>`, `python tgfx.py set-banks <N>`, `python tgfx.py transpile`, `python tgfx.py lint`, `python tgfx.py hostcc`, `python tgfx.py backup` e `python tgfx.py restore`.

## Arquitetura: Bancos e Cadeias

- **`A + B`**: avança para o próximo banco (cíclico).
- **`C + D`**: volta para o banco anterior (cíclico).
- Dentro do banco ativo, os 4 footswitches (`A, B, C, D`, com `tap` e `hold`) e os 4 anéis RGB ficam disponíveis para o efeito ou para o mapeamento configurado na interface.
- Cada banco tem acesso à arena de **352 KiB** (`ram_a` de 160 KiB + `ram_b` de 192 KiB) e a um `state` de **2 KiB** zerado automaticamente antes de `init()`.
- A configuração de bancos/cadeias fica em [`firmware/banks.json`](firmware/banks.json), que gera [`firmware/fx_slots.c`](firmware/fx_slots.c) automaticamente.
- Quando `USE_MASTER = True`, o motor habilita `KNOB_MASTER` e aplica ganho de `0..2×` (unidade ao meio-dia) seguido de `soft_clip()` na saída.

## Aviso de risco e requisitos

- **Use por sua conta e risco:** sempre faça backup primeiro com [`installer/1_BACKUP.bat`](installer/1_BACKUP.bat) (ou `python tgfx.py backup`) e guarde o arquivo original em um lugar seguro antes de gravar qualquer firmware.
- **Requisitos no Windows:** Python 3.11+ e a toolchain JieLi `pi32v2` instalada em `C:\JL\pi32\bin\` (com headers em `C:\JL\pi32\pi32v2-include`).
- **Atenção ao volume e à aritmética:** mesmo escrevendo em Python, revise bem as contas e escalas. Um único valor errado pode distorcer o sinal ou gerar um pico de volume muito alto — fique atento a `overflow`, conversões de sinal e limites de buffer antes de ligar a pedaleira no amplificador ou fones.

## Licença e créditos

`GPL-3.0-only` — consulte [`LICENSING.md`](LICENSING.md) e [`LICENSE`](LICENSE). Créditos: **GerbilHamster Records** ([GHR AMBIENT 0.11](https://github.com/daneguitarist/ghr-ambient-tank-g)), **Leo Kuroshita / Hügelton Instruments** (Felucca USB-MIDI) e **kagaimiq** (`jielie` / `jl-uboot-tool`). Os áudios DI de teste em `proto/audio_teste/` têm licenças próprias (CC-BY-4.0, CC0 e Domínio Público — veja [`proto/audio_teste/CREDITS.txt`](proto/audio_teste/CREDITS.txt)).
