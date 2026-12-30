/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
 *
 * (Tank-G: reaproveitado do Felucca/MOTES — mesmo controlador USB0 do AC791N.)
 * Camada de registradores do controlador USB0 Full-Speed.
 * O protocolo (descritores, EP0, UAC 1.0, MIDI / SysEx) fica em tg_usb.c;
 * este header concentra todos os acessos diretos a hardware USB:
 *
 *   fm1_usb_reset()        CON0 = CON1 = 0, pinos desconectados (aguarde >= 20 ms)
 *   fm1_usb_attach(ep0)    clock PLL48M, buffers DMA padrão, PHY ligado e pull-up em D+
 *   fm1_usb_off()          desliga controlador e solta os pinos
 *   SIE (mapa de bytes):   fm1_usb_sie_on, _wr_start / _rd_start, _done, _data
 *   DMA de endpoints:      fm1_usb_ep0_buf, fm1_usb_ep_txbuf / _rxbuf,
 *                          fm1_usb_ep0_send / fm1_usb_ep_send (csync antes),
 *                          fm1_usb_rx_sync (ssync antes de ler buffer RX)
 *   EP4 (registradores próprios): fm1_usb_ep4_txbuf, fm1_usb_ep4_send
 *   fm1_usb_ep_enable(m)   habilita máscara de endpoints em CON0
 *   fm1_usb_sof_take()     consome flag de SOF pendente (1 ms)
 *
 * Sem interrupção: tudo é feito por polling (usb_poll()).
 */
#pragma once
#include <stdint.h>

#ifndef FM1_INLINE
#define FM1_INLINE static inline __attribute__((always_inline))
#endif

/* ------------------------------------------------------------------ registradores USB0 */
#define FM1_USB_CON0       (*(volatile uint32_t *)0x11800u)
#define FM1_USB_CON1       (*(volatile uint32_t *)0x11804u)
#define FM1_USB_EP_CNT(n)  (*(volatile uint32_t *)(0x11808u + 4u * (n)))          /* EP0..3 */
#define FM1_USB_EP0_ADR    (*(volatile uint32_t *)0x11818u)
#define FM1_USB_EP_TADR(n) (*(volatile uint32_t *)(0x1181Cu + 8u * ((n) - 1u)))   /* EP1..3 */
#define FM1_USB_EP_RADR(n) (*(volatile uint32_t *)(0x11820u + 8u * ((n) - 1u)))   /* EP1..3 */
#define FM1_USB_EP4_CNT    (*(volatile uint32_t *)0x11834u)
#define FM1_USB_EP4_TADR   (*(volatile uint32_t *)0x11838u)
#define FM1_USB_EP4_RADR   (*(volatile uint32_t *)0x1183Cu)
#define FM1_USB_IO_CON0    (*(volatile uint32_t *)0x51000u)
#define FM1_CLK_CON1       (*(volatile uint32_t *)0x10010u)

/* ------------------------------------------------------------------ coerência de cache para DMA */
/* O bootloader deixa o cache de dados ligado (CACHE_CON 0x1EEE008 |= 0x300) e o DMA USB
 * não enxerga esse cache. Por isso executamos flush+invalidate em cada linha de 32 bytes:
 *   - depois que a CPU escreve num buffer TX;
 *   - antes de a CPU ler um buffer RX.
 * Se o cache estiver desligado (ex.: ROM loader), a função retorna imediatamente. */
#define TG_CACHE_CON (*(volatile uint32_t *)0x1EEE008u)

FM1_INLINE void tg_dc_flushinv(const void *p, uint32_t n)
{
    uint32_t a = (uint32_t)(uintptr_t)p & ~31u;
    uint32_t e = (uint32_t)(uintptr_t)p + n;
    uint32_t k;

    if (!(TG_CACHE_CON & 0x300u)) {
        return;
    }
    for (k = 4000u; k && !(TG_CACHE_CON & 0x4000u); k--) { }
    for (; a < e; a += 32u) {
        __asm__ volatile("csync\n\tflushinv [%0]\n\tcsync" :: "r"(a) : "memory");
        for (k = 4000u; k && !(TG_CACHE_CON & 0x4000u); k--) { }
    }
}

/* ------------------------------------------------------------------ reset, attach e detach */
FM1_INLINE void fm1_usb_reset(void)
{
    FM1_USB_CON0    = 0;
    FM1_USB_CON1    = 0;
    FM1_USB_IO_CON0 = 0x0Cu;
}

FM1_INLINE void fm1_usb_attach(void *ep0)
{
    uint32_t n;
    FM1_CLK_CON1 &= ~3u;                                /* clock USB = PLL48M */
    FM1_USB_EP0_ADR = (uint32_t)(uintptr_t)ep0;
    for (n = 1; n <= 3u; n++) {
        FM1_USB_EP_RADR(n) = (uint32_t)(uintptr_t)ep0;
    }
    FM1_USB_EP4_RADR = (uint32_t)(uintptr_t)ep0;

    FM1_USB_IO_CON0 |= (1u << 10) | (1u << 9);
    FM1_USB_IO_CON0 &= ~(1u << 11);
    FM1_USB_IO_CON0 |= 1u << 12;
    FM1_USB_CON0    &= ~0x4035u;
    FM1_USB_CON1     = 0;
    FM1_USB_CON0    |= 1u;
    FM1_USB_IO_CON0 &= ~0xF0u;
    FM1_USB_IO_CON0 |= 0x40u;                           /* pull-up em D+: anuncia dispositivo ao PC */
    FM1_USB_CON0    |= 0x3Cu;
}

FM1_INLINE void fm1_usb_off(void)
{
    FM1_USB_CON0    = 0;
    FM1_USB_IO_CON0 = 0x0Cu;
}

/* ------------------------------------------------------------------ acesso ao SIE via CON1 */
/* Só é válido enquanto CON0 bit 2 (USB_NRST) estiver em 1. */
FM1_INLINE uint32_t fm1_usb_sie_on(void) { return FM1_USB_CON0 & 4u; }

FM1_INLINE void fm1_usb_sie_wr_start(uint32_t r, uint32_t v)
{
    FM1_USB_CON1 = ((r << 8) & 0xFFFF00u) | (v & 0xFFu);
    __asm__ volatile("csync" ::: "memory");
}

FM1_INLINE void fm1_usb_sie_rd_start(uint32_t r)
{
    FM1_USB_CON1 = ((r << 8) & 0xFFBF00u) | 0x4000u;
    __asm__ volatile("csync" ::: "memory");
}

FM1_INLINE uint32_t fm1_usb_sie_done(void) { return FM1_USB_CON1 & 0x8000u; }
FM1_INLINE uint32_t fm1_usb_sie_data(void) { return FM1_USB_CON1 & 0xFFu; }

/* ------------------------------------------------------------------ DMA dos endpoints */
FM1_INLINE void fm1_usb_ep0_buf(void *p)               { FM1_USB_EP0_ADR = (uint32_t)(uintptr_t)p; }
FM1_INLINE void fm1_usb_ep_txbuf(uint32_t ep, void *p) { FM1_USB_EP_TADR(ep) = (uint32_t)(uintptr_t)p; }
FM1_INLINE void fm1_usb_ep_rxbuf(uint32_t ep, void *p) { FM1_USB_EP_RADR(ep) = (uint32_t)(uintptr_t)p; }

FM1_INLINE void fm1_usb_ep0_send(void *p, uint32_t n)
{
    __asm__ volatile("csync" ::: "memory");             /* garante buffer gravado antes do DMA */
    FM1_USB_EP0_ADR   = (uint32_t)(uintptr_t)p;
    FM1_USB_EP_CNT(0) = n;
}

FM1_INLINE void fm1_usb_ep_send(uint32_t ep, void *p, uint32_t n)
{
    __asm__ volatile("csync" ::: "memory");
    FM1_USB_EP_TADR(ep) = (uint32_t)(uintptr_t)p;
    FM1_USB_EP_CNT(ep)  = n;
    __asm__ volatile("csync" ::: "memory");
}

/* EP4 possui registradores próprios de endereço e contagem. */
FM1_INLINE void fm1_usb_ep4_txbuf(void *p) { FM1_USB_EP4_TADR = (uint32_t)(uintptr_t)p; }

FM1_INLINE void fm1_usb_ep4_send(void *p, uint32_t n)
{
    __asm__ volatile("csync" ::: "memory");
    FM1_USB_EP4_TADR = (uint32_t)(uintptr_t)p;
    FM1_USB_EP4_CNT  = n;
    __asm__ volatile("csync" ::: "memory");
}

FM1_INLINE void fm1_usb_rx_sync(void) { __asm__ volatile("ssync" ::: "memory"); }

FM1_INLINE void fm1_usb_ep_enable(uint32_t eps) { FM1_USB_CON0 &= ~(eps << 19); }

/* ------------------------------------------------------------------ SOF (1 ms) */
FM1_INLINE uint32_t fm1_usb_sof_take(void)
{
    if (!(FM1_USB_CON0 & (1u << 13))) {
        return 0;
    }
    FM1_USB_CON0 |= 1u << 12;
    return 1;
}
