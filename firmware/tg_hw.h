/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 GerbilHamster Records (after GHR AMBIENT 0.11 hardware map); tankg-fx-base contributors
 * tg_hw.h: M-VAVE Tank-G v2 (JieLi AC791N / WL82) MMIO addresses and fixed RAM layout.
 */
#ifndef TG_HW_H
#define TG_HW_H

#include "tg_types.h"

#define R32(a) (*(volatile u32 *)(a))
#define R16(a) (*(volatile u16 *)(a))
#define R8(a)  (*(volatile u8 *)(a))

/* GPIO */
#define PORT(p) (0x50000u + (p) * 0x40u)
#define PA 0u
#define PB 1u
#define PC 2u
#define PH 7u
#define P_OUT 0x00u
#define P_IN  0x04u
#define P_DIR 0x08u
#define P_DIE 0x0Cu
#define P_PU  0x10u
#define P_PD  0x14u
#define PR(p, r) R32(PORT(p) + (r))

/* ALNK0 (I2S / audio codec link) */
#define ALNK 0x12E00u
#define CON0 R16(ALNK + 0x00u)
#define CON1 R16(ALNK + 0x04u)
#define CON2 R8(ALNK + 0x08u)
#define CON3 R8(ALNK + 0x0Cu)
#define ADR0 R32(ALNK + 0x10u)
#define ADR1 R32(ALNK + 0x14u)
#define ALEN R16(ALNK + 0x20u)

#define CLK_CON2   R32(0x10014u)
#define IOMAP_CON1 R32(0x51020u)
#define IOMAP_CON5 R32(0x51030u)
#define ADC_CON    R32(0x13100u)
#define ADC_RES    R32(0x13104u)
#define WLA_CON0   R32(0x11900u)

/* SPI1 (12 serial RGB ring LEDs, GRB order) */
#define SPI1   0x11D00u
#define S_CON  R32(SPI1 + 0x00u)
#define S_BAUD R32(SPI1 + 0x04u)
#define S_ADR  R32(SPI1 + 0x0Cu)
#define S_CNT  R32(SPI1 + 0x10u)
#define S_PND  0x8000u
#define S_PCLR 0x4000u

/* P33 power-domain controller */
#define P33_CON     R32(0x13E08u)
#define P33_DAT     R32(0x13E0Cu)
#define P3_RST_SRC  0x12u
#define P3_VLD_KEEP 0x17u
#define P3_WDT_CON  0x80u
#define P3_PR_PWR   0xA0u

/* Boot mailbox (enter USB loader) */
#define BOOT_MAILBOX 0x01C7FD80u

/* Fixed RAM map:
 *   0x01C08000..0x01C2FFFF  FX_MEM_MAIN   (160 KiB) exclusive arena for active slot
 *   0x01C30000..0x01C307FF  TXB / RXB     (I2S ping-pong DMA buffers)
 *   0x01C38000..0x01C38FFF  ZBUF          (SPI1 timing zeros)
 *   0x01C3A000..0x01C3AFFF  RBUF          (RGB ring SPI1 frame buffer)
 *   0x01C3B000..0x01C3BFFF  STATE         (engine state + 2 KiB active slot_state)
 *   0x01C3F000..0x01C3F3FF  STAT          (telemetry block read by 4_READ_REPORT.bat)
 *   0x01C40000..            .bss          (kept small by app.ld)
 *   0x01C44000..0x01C73FFF  FX_MEM_AUX    (192 KiB) exclusive arena for active slot
 *   0x01C74100..0x01C7C000  stacks        (ustack top 0x01C7A000, sstack top 0x01C7C000)
 *   0x01C7FD50..            bootloader    (boot info, mailbox, vectors)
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

#define HALF 128u    /* words per half-buffer = 64 stereo frames */
#define ZLEN 4096u
#define ZREP 4u
#define NLED 12u
#define RLEN (36u + 24u * NLED)

#define FW_MAGIC   0x7A6B0001u
#define FW_VERSION 0x00010001u   /* >= 0x10000 identifies tankg-fx-base in PrintStatus */

#endif /* TG_HW_H */
