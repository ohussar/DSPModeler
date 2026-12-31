# DSP Modeler para M-VAVE Tank-G v2

[English](README.md) | **Português (BR)**

*Observação:* este projeto é desenvolvido com auxílio de modelos de IA generativos, como um hobby para estudo. Pull requests são bem-vindos, mas não há garantia de que serão aceitos. Os pedais que não foram desenvolvidos com IA foram programados por mim e estão sujeitos a mudanças a qualquer momento.

Um firmware **bare-metal modular** com **cadeias / bancos de efeitos** e um **workflow simples em Python** para desenvolver e testar efeitos. Derivado do [**GHR AMBIENT 0.11**](https://github.com/daneguitarist/ghr-ambient-tank-g) e testado em hardware real (`TANK-Gv2_098`).

> O PID USB foi alterado de `0x000A` para `0x000B` para que o Windows reconheça as novas interfaces de áudio e MIDI automaticamente ao conectar a pedaleira.

## Interface HTML local

A interface permite montar cadeias de sinal, editar ou criar novos slots e testar código de **pedal em Python** diretamente no PC antes de gravar na memória da Tank-G.

- Rode `python tgfx.py shortcut` na pasta raiz para criar um atalho na Área de Trabalho, dê dois cliques em [`abrir_interface.bat`](abrir_interface.bat) ou rode `python tgfx.py ui` para abrir a interface diretamente.

Ela roda em `http://127.0.0.1:8765/` e permite personalizar vários recursos, incluindo **knobs do pedal**, **ações dos footswitches**, um **editor Python** simples e **prévia de áudio** com um conjunto de entradas DI em `.wav`, além de **telemetria em tempo real** da pedaleira, compilação do código Python, **backup** do firmware nativo, **instalação** do firmware e um **relatório** simples.

## Programação em Python e C

A programação em Python apenas traduz o código para C, então não é um wrapper. Ainda é mais simples que C, mas não tanto assim. **Não use nenhuma biblioteca externa**, pois não há suporte.

A documentação está incluída, junto com um tutorial simples:
- **Referência de funções e constantes:** [`docs/REFERENCIA_FUNCOES.md`](docs/REFERENCIA_FUNCOES.md)
- **Guia de áudio e DSP em fixed-point:** [`docs/TUTORIAL_AUDIO_DSP.md`](docs/TUTORIAL_AUDIO_DSP.md)

*Sempre tenha cuidado ao editar o código do firmware, já que isso pode danificar sua pedaleira permanentemente.* O objetivo principal do projeto é a programação de efeitos.

## Bancos e cadeias de sinal

`A + B` avança para o próximo banco e `C + D` volta para o banco anterior. Dentro do banco ativo, os quatro footswitches permitem controlar as ações e o foco dos knobs quando eles são compartilhados entre efeitos. Atualmente *apenas dois pedais* são permitidos na mesma cadeia.

Cada banco tem acesso a **352 KiB** de RAM (160 KiB de `ram_a` e 192 KiB de `ram_b`) e a um buffer de estado (**2 KiB**) para guardar variáveis úteis que persistem entre blocos, como índices de buffer e outros dados.

Os bancos são salvos em [`firmware/banks.json`](firmware/banks.json), que gera [`firmware/fx_slots.c`](firmware/fx_slots.c) ao compilar.

## Atalhos de emergência e recuperação

Se um efeito travar ou você precisar entrar no modo de gravação (USB loader) rapidamente:

- **Segurar `A` ao ligar**: inicia direto no USB loader antes de carregar qualquer efeito, útil se um firmware novo travar no boot.
- **Segurar `A + D` por 2 segundos (com a pedaleira ligada)**: sai de forma segura para o USB loader, permitindo regravar o firmware ou ler o relatório de status.
- **Segurar `B + C` por 5 segundos**: força um travamento intencional para testar o watchdog (depois que o watchdog reinicia o chip, a pedaleira entra automaticamente no USB loader).
- **Recuperação automática**: se o watchdog disparar por um travamento real ou ocorrer timeout de I2S, o firmware também reinicia direto no USB loader.
- **Comando USB-MIDI**: a interface web e os scripts CLI (`python tgfx.py install` / `report`) também podem enviar uma mensagem SysEx para colocar a pedaleira no USB loader sem precisar apertar os footswitches.

## Avisos de risco e dependências

- **Use por sua conta e risco**: sempre faça backup da memória original antes de testar o firmware e guarde em um lugar seguro.
- **Requisitos no Windows**: Python 3.11+ e JieLi `pi32v2` instalados em `C:\JL\pi32\bin\` + headers em `C:\JL\pi32\pi32v2-include`.
- **Atenção ao volume e às operações**: sempre revise todas as operações feitas no código. Um único valor errado pode gerar um som extremamente alto. Fique atento a *integer overflow*, *limites de buffer* e escalas antes de instalar seus efeitos na pedaleira.

## Licença e créditos

`GPL-3.0-only` - consulte [`LICENSING.md`](LICENSING.md) e [`LICENSE`](LICENSE). Créditos: **GerbilHamster Records** ([GHR AMBIENT 0.11](https://github.com/daneguitarist/ghr-ambient-tank-g)), **Leo Kuroshita / Hügelton Instruments** (Felucca USB-MIDI) e **kagaimiq** (`jielie` / `jl-uboot-tool`).

Os áudios DI de teste em `proto/audio_teste/` têm licenças próprias (CC-BY-4.0, CC0 e Domínio Público - veja [`proto/audio_teste/CREDITS.txt`](proto/audio_teste/CREDITS.txt)).
