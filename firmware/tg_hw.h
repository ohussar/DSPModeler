/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 GerbilHamster Records (mapa de hardware após GHR AMBIENT 0.11);
 *                    tankg-fx-base contributors
 *
 * tg_hw.h: endereços MMIO, máscaras de pinos e mapa fixo de RAM da
 * M-VAVE Tank-G v2 (SoC JieLi AC791N / WL82).
 */
#ifndef TG_HW_H
#define TG_HW_H

#include "tg_types.h"

/* ------------------------------------------------------------------ acesso MMIO */
#define R32(a) (*(volatile u32 *)(a))
#define R16(a) (*(volatile u16 *)(a))
#define R8(a)  (*(volatile u8 *)(a))

/* ------------------------------------------------------------------ GPIO */
#define PORT(p) (0x50000u + (p) * 0x40u)

#define PA 0u
#define PB 1u
#define PC 2u
#define PD 3u
#define PH 7u

#define P_OUT 0x00u   /* nível de saída */
#define P_IN  0x04u   /* leitura de entrada */
#define P_DIR 0x08u   /* direção: 1 = entrada, 0 = saída */
#define P_DIE 0x0Cu   /* buffer de entrada digital habilitado */
#define P_PU  0x10u   /* resistor de pull-up interno */
#define P_PD  0x14u   /* resistor de pull-down interno */

#define PR(p, r) R32(PORT(p) + (r))

/* ------------------------------------------------------------------ painel 74HC595 e footswitches */
/* Pinos do shift-register 74HC595 na Porta A (display 7-seg + LEDs dos knobs). */
#define LED_BIT_RCLK   (1u << 0)   /* PA0: latch */
#define LED_BIT_OE_N   (1u << 1)   /* PA1: saída ativa em 0 */
#define LED_BIT_SRCLK  (1u << 2)   /* PA2: clock serial */
#define LED_BIT_SER    (1u << 3)   /* PA3: dado serial (0 = aceso) */

/* Bits de controle dentro da palavra de 29 bits enviada ao 74HC595. */
#define PANEL_LED_STATUS (1u << 25)  /* indicador de heartbeat / saída para loader */
#define PANEL_LED_BANK   (1u << 27)  /* modo exibição de banco */
#define PANEL_LED_KNOB   (1u << 28)  /* modo exibição de valor de knob */

/* Máscaras lógicas dos 4 footswitches (ativos em 0 no hardware, normalizados para 1 = pressionado). */
#define SW_A (1u << 0)   /* PA10 */
#define SW_B (1u << 1)   /* PH9  */
#define SW_C (1u << 2)   /* PH8  */
#define SW_D (1u << 3)   /* PH6  */

#define SW_COMBO_BANK_UP   (SW_A | SW_B)   /* sobe de banco */
#define SW_COMBO_BANK_DOWN (SW_C | SW_D)   /* desce de banco */
#define SW_COMBO_SAVE      (SW_A | SW_C)   /* salva snapshot das cadeias (segurar ~1,5 s) */
#define SW_COMBO_LOADER    (SW_A | SW_D)   /* escape hatch: entra no loader USB após 2 s */
#define SW_COMBO_HANG_TEST (SW_B | SW_C)   /* escape hatch: teste de travamento (watchdog) após 5 s */

/* ------------------------------------------------------------------ ALNK0 (barramento I2S do codec) */
#define ALNK 0x12E00u
#define CON0 R16(ALNK + 0x00u)
#define CON1 R16(ALNK + 0x04u)
#define CON2 R8(ALNK + 0x08u)
#define CON3 R8(ALNK + 0x0Cu)
#define ADR0 R32(ALNK + 0x10u)   /* DMA TX (saída de áudio) */
#define ADR1 R32(ALNK + 0x14u)   /* DMA RX (entrada de áudio) */
#define ALEN R16(ALNK + 0x20u)   /* palavras por meio-buffer DMA */

/* Bits de status e limpeza do registrador CON2 (ALNK0). */
#define ALNK_TX_CLR  0x01u
#define ALNK_RX_CLR  0x02u
#define ALNK_TX_PND  0x10u
#define ALNK_RX_PND  0x20u

/* Clocks, mapeamento de pinos e ADC dos 2 multiplexadores 4051. */
#define CLK_CON2       R32(0x10014u)
#define IOMAP_CON0     R32(0x5101Cu)
#define IOMAP_CON1     R32(0x51020u)
#define IOMAP_CON5     R32(0x51030u)
#define ADC_CON        R32(0x13100u)
#define ADC_RES        R32(0x13104u)
#define WLA_CON0       R32(0x11900u)

/* Diagnóstico e acesso à Flash NOR (SFC / SPI0). */
#define SFC_CON_REG      R32(0x40200u)
#define SFCENC_CON_REG   R32(0x40300u)
#define SFCENC_KEY_REG   R32(0x40304u)
#define SPI0_CON_REG     R32(0x11C00u)

/* Setor reservado (4 KiB) na área VM para salvar o chain_store. */
#define FLASH_STORE_ADDR 0x0BC000u
#define FLASH_STORE_SIZE 0x1000u

/* ------------------------------------------------------------------ SPI1 (12 LEDs RGB em ordem GRB) */
#define SPI1   0x11D00u
#define S_CON  R32(SPI1 + 0x00u)
#define S_BAUD R32(SPI1 + 0x04u)
#define S_ADR  R32(SPI1 + 0x0Cu)
#define S_CNT  R32(SPI1 + 0x10u)
#define S_PND  0x8000u   /* transferência concluída */
#define S_PCLR 0x4000u   /* limpa flag de pendência */

/* ------------------------------------------------------------------ P33 (energia, reset e watchdog) */
#define P33_CON     R32(0x13E08u)
#define P33_DAT     R32(0x13E0Cu)

#define P33_OP_WRITE 0u
#define P33_OP_SET   1u
#define P33_OP_CLR   2u

#define P3_RST_SRC  0x12u   /* causa do último reset (bit 2 = watchdog) */
#define P3_VLD_KEEP 0x17u
#define P3_WDT_CON  0x80u   /* controle do watchdog */
#define P3_PR_PWR   0xA0u   /* energia / reset de software */

/* ------------------------------------------------------------------ mailbox do bootloader */
/* Recebe "usb_update_mode" antes do reset para o bootloader entrar no modo USB loader. */
#define BOOT_MAILBOX 0x01C7FD80u

/* ------------------------------------------------------------------ mapa fixo da RAM interna
 *   0x01C08000..0x01C2FFFF  FX_MEM_MAIN   (160 KiB) arena exclusiva do slot ativo (ram_a)
 *   0x01C30000..0x01C307FF  TXB / RXB     buffers ping-pong de DMA I2S
 *   0x01C38000..0x01C38FFF  ZBUF          buffer de zeros para calibrar baud do SPI1
 *   0x01C3A000..0x01C3AFFF  RBUF          quadro SPI1 dos anéis RGB
 *   0x01C3B000..0x01C3EFFF  STATE         estado do motor + 2x 2 KiB de state (FX1/FX2)
 *   0x01C3F000..0x01C3F3FF  STAT          bloco de telemetria lido por 4_READ_REPORT.bat
 *   0x01C40000..0x01C43FFF  .bss          variáveis globais zeradas (limite checado no build)
 *   0x01C44000..0x01C73FFF  FX_MEM_AUX    (192 KiB) arena exclusiva do slot ativo (ram_b)
 *   0x01C74100..0x01C7C000  stacks        ustack topo 0x01C7A000, sstack topo 0x01C7C000
 *   0x01C7FD50..            bootloader    boot info, mailbox e vetores de interrupção
 */
#define FX_MEM_MAIN_ADDR 0x01C08000u
#define FX_MEM_MAIN_SIZE 0x00028000u   /* 160 KiB */
#define FX_MEM_AUX_ADDR  0x01C44000u
#define FX_MEM_AUX_SIZE  0x00030000u   /* 192 KiB */

#define FX_TXB   ((volatile s32 *)0x01C30000u)
#define FX_RXB   ((volatile s32 *)0x01C30400u)
#define FX_ZBUF  ((volatile u8 *)0x01C38000u)
#define FX_RBUF  ((volatile u8 *)0x01C3A000u)
#define FX_STATE 0x01C3B000u
#define FX_STAT  ((volatile u32 *)0x01C3F000u)

/* Dimensões de buffers e constantes de identificação do firmware */
#define HALF 128u              /* palavras de 32 bits por meio-buffer I2S = 64 quadros estéreo */
#define ZLEN 4096u             /* bytes por envio na calibração do SPI1 */
#define ZREP 4u                /* repetições de ZLEN na calibração do SPI1 */
#define NLED 12u               /* 4 anéis x 3 LEDs RGB seriais */
#define RLEN (36u + 24u * NLED)

#define FW_MAGIC   0x7A6B0001u
#define FW_VERSION 0x00010001u /* >= 0x10000 identifica tankg-fx-base no leitor de relatório */

#endif /* TG_HW_H */
