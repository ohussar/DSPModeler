/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments - Felucca's src/usb.c (via MOTES 0.5)
 * Tank-G changes (GerbilHamster Records, 2026): class-compliant USB-MIDI + SysEx commands:
 *   F0 22 24 35 7D F7             (the M-VAVE "soft key")       -> tg_usb.uboot_req: the main loop goes to the loader
 *   F0 00 32 45 00 00 00 40 7F F7 (the M-VAVE identity request) -> answer in the factory's format with our name.
 * tankg-fx-base changes (2026): added class-compliant UAC 1.0 full-duplex stereo USB Audio
 * (44.1 kHz, 16-bit PCM: Speaker OUT on EP3 OUT + Recording/Mic IN on EP3 IN) alongside USB-MIDI on EP4.
 * Included into main.c (one translation unit). Needs: delay_fed(), mq12(), clamp_s(), and STAT[]. */
#include "tg_usb_hw.h"

#define RING_PUBLISH() __asm__ volatile("" ::: "memory")

enum { S_FADDR = 0, S_POWER = 1, S_INTRTX1 = 2, S_INTRTX2 = 3, S_INTRRX1 = 4, S_INTRRX2 = 5, S_INTRUSB = 6,
       S_INTRTX1E = 7, S_INTRTX2E = 8, S_INTRRX1E = 9, S_INTRRX2E = 10, S_INTRUSBE = 11, S_FRAME1 = 12,
       S_FRAME2 = 13, S_INDEX = 14,
       S_TXMAXP = 16, S_CSR0 = 17, S_TXCSR1 = 17, S_TXCSR2 = 18, S_RXMAXP = 19, S_RXCSR1 = 20, S_RXCSR2 = 21,
       S_COUNT0 = 22, S_RXCOUNT1 = 22, S_RXCOUNT2 = 23 };

#define UAC_EP  3u
#define MIDI_EP 4u

/* whole 32-byte cache lines each, so flushinv never writes another variable's stale line over DMA data */
static uint8_t ep0buf[96]  __attribute__((aligned(32)));
static uint8_t ep3tx[256]  __attribute__((aligned(32)));
static uint8_t ep3rx[256]  __attribute__((aligned(32)));
static uint8_t ep4tx[64]   __attribute__((aligned(32)));
static uint8_t ep4rx[96]   __attribute__((aligned(32)));

/* USB Audio ring buffers (power-of-two stereo s16 frame counts, zero-initialized in .bss) */
#define USB_SPK_FRAMES 1024u
#define USB_SPK_MASK   (USB_SPK_FRAMES - 1u)
#define USB_MIC_FRAMES 512u
#define USB_MIC_MASK   (USB_MIC_FRAMES - 1u)

static int16_t usb_spk_buf[USB_SPK_FRAMES * 2u];
static int16_t usb_mic_buf[USB_MIC_FRAMES * 2u];
static volatile uint32_t usb_spk_w, usb_spk_r;
static volatile uint32_t usb_mic_w, usb_mic_r;
static uint8_t usb_spk_primed;

/* dB attenuation (0..60 dB) to Q12 gain (4096 = 0 dB) in .rodata */
static const uint16_t UAC_DB_Q12[61] = {
    4096, 3651, 3254, 2900, 2584, 2303, 2053, 1830, 1631, 1453,
    1295, 1154, 1029,  917,  817,  728,  649,  579,  516,  460,
     410,  365,  325,  290,  258,  230,  205,  183,  163,  145,
     130,  115,  103,   92,   82,   73,   65,   58,   52,   46,
      41,   37,   33,   29,   26,   23,   21,   18,   16,   15,
      13,   12,   10,    9,    8,    7,    6,    6,    5,    5,
       4
};

static struct {
    uint8_t up, config, pend_addr, has_pend_addr, e0_tx, e0_zlp;
    uint8_t e0_rx, e0_rx_unit, e0_rx_cs, e0_rx_ch, e0_rx_len;
    const uint8_t *e0_src;
    uint16_t e0_left;
    uint8_t e0_reply[4];
    uint32_t resets, setups, rx_pkts, tx_pkts, timeouts, retries, idents, tx_done;
    uint8_t uac_spk_alt, uac_mic_alt, uac_mic_frac, uac_rx_pend;
    uint32_t uac_rx_pkts, uac_tx_pkts;
    uint8_t spk_mute, mic_mute;
    int16_t spk_vol_l, spk_vol_r, mic_vol_l, mic_vol_r;
    uint16_t spk_gain_l, spk_gain_r, mic_gain_l, mic_gain_r;
    uint8_t sysex[16];
    uint8_t sx_len, sx_on;
    volatile uint8_t uboot_req;
    uint8_t rx_pend;
} tg_usb;

static uint16_t uac_vol_to_q12(int16_t vol_q8, uint8_t mute)
{
    int32_t db;
    if (mute || vol_q8 <= -15360)
        return 0u;
    if (vol_q8 >= 0)
        return 4096u;
    db = (-(int32_t)vol_q8) >> 8;
    if (db > 60)
        db = 60;
    return UAC_DB_Q12[db];
}

static void uac_recalc_gains(void)
{
    tg_usb.spk_gain_l = uac_vol_to_q12(tg_usb.spk_vol_l, tg_usb.spk_mute);
    tg_usb.spk_gain_r = uac_vol_to_q12(tg_usb.spk_vol_r, tg_usb.spk_mute);
    tg_usb.mic_gain_l = uac_vol_to_q12(tg_usb.mic_vol_l, tg_usb.mic_mute);
    tg_usb.mic_gain_r = uac_vol_to_q12(tg_usb.mic_vol_r, tg_usb.mic_mute);
}

/* MIDI rings: 4-byte USB-MIDI event packets (in: kept for later use; out: our replies) */
#define MQ 64u
static uint32_t midi_in_q[MQ], midi_out_q[MQ];
static volatile uint32_t mi_w, mi_r, mo_w, mo_r;
static void midi_out_event(uint32_t pkt)
{
    if (tg_usb.config && mo_w - mo_r < MQ) {
        midi_out_q[mo_w % MQ] = pkt;
        RING_PUBLISH();
        mo_w++;
    }
}
/* a whole SysEx message (F0 .. F7) as USB-MIDI packets: CIN 4 = 3 bytes that go on, CIN 5/6/7 = the last 1/2/3 */
static void midi_out_sysex(const uint8_t *m, uint32_t n)
{
    uint32_t i = 0;
    while (i < n) {
        uint32_t left = n - i, k = left > 3u ? 3u : left, cin;
        uint32_t b0 = m[i], b1 = k > 1u ? m[i + 1] : 0, b2 = k > 2u ? m[i + 2] : 0;
        cin = left > 3u ? 4u : (k == 1u ? 5u : k == 2u ? 6u : 7u);
        midi_out_event(cin | b0 << 8 | b1 << 16 | b2 << 24);
        i += k;
    }
}

/* ------------------------------------------------------- descriptors --- */
#define TG_USB_PID 0x000Bu     /* bumped from 0x000A so Windows re-enumerates Audio + MIDI */
#define CFG_LEN 269
static const uint8_t DEV_DESC[18] = {
    18, 1, 0x10, 0x01, 0, 0, 0, 64,
    0x09, 0x12, TG_USB_PID & 0xFF, TG_USB_PID >> 8,
    0x03, 0x00, 1, 2, 0, 1
};
static const uint8_t CFG_DESC[] = {
    /* Standard Configuration Descriptor (9 B): 4 interfaces */
    9, 2, CFG_LEN & 0xFF, CFG_LEN >> 8, 4, 1, 0, 0x80, 50,

    /* Interface 0: AudioControl (9 + 73 = 82 B) */
    9, 4, 0, 0, 0, 1, 1, 0, 0,
    /* CS AC Header (11 B): bcdADC 1.00, wTotalLength = 73, bInCollection = 3 {1, 2, 3} */
    11, 0x24, 1, 0x00, 0x01, 73, 0, 3, 1, 2, 3,
    /* Speaker Input Terminal ID 1 (12 B): USB Streaming, 2ch L+R */
    12, 0x24, 2, 1, 0x01, 0x01, 0, 2, 0x03, 0x00, 0, 0,
    /* Speaker Feature Unit ID 2 (10 B): src=1, controls: master=mute, L/R=vol */
    10, 0x24, 6, 2, 1, 1, 0x01, 0x02, 0x02, 0,
    /* Speaker Output Terminal ID 3 (9 B): Speaker, src=2 */
    9, 0x24, 3, 3, 0x01, 0x03, 0, 2, 0,
    /* Mic/Rec Input Terminal ID 4 (12 B): Microphone, 2ch L+R */
    12, 0x24, 2, 4, 0x01, 0x02, 0, 2, 0x03, 0x00, 0, 0,
    /* Mic/Rec Feature Unit ID 5 (10 B): src=4, controls: master=mute, L/R=vol */
    10, 0x24, 6, 5, 4, 1, 0x01, 0x02, 0x02, 0,
    /* Mic/Rec Output Terminal ID 6 (9 B): USB Streaming, src=5 */
    9, 0x24, 3, 6, 0x01, 0x01, 0, 5, 0,

    /* Interface 1: AudioStreaming OUT / Speaker (52 B) */
    9, 4, 1, 0, 0, 1, 2, 0, 0,
    9, 4, 1, 1, 1, 1, 2, 0, 0,
    7, 0x24, 1, 1, 1, 0x01, 0x00,
    11, 0x24, 2, 1, 2, 2, 16, 1, 0x44, 0xAC, 0x00,
    9, 5, 0x03, 0x09, 0xC0, 0x00, 1, 0, 0,
    7, 0x25, 1, 0x00, 0x00, 0x00, 0x00,

    /* Interface 2: AudioStreaming IN / Recording (52 B) */
    9, 4, 2, 0, 0, 1, 2, 0, 0,
    9, 4, 2, 1, 1, 1, 2, 0, 0,
    7, 0x24, 1, 6, 1, 0x01, 0x00,
    11, 0x24, 2, 1, 2, 2, 16, 1, 0x44, 0xAC, 0x00,
    9, 5, 0x83, 0x05, 0xC0, 0x00, 1, 0, 0,
    7, 0x25, 1, 0x00, 0x00, 0x00, 0x00,

    /* Interface 3: MIDIStreaming (74 B, EP4 OUT + EP4 IN) */
    9, 4, 3, 0, 2, 1, 3, 0, 0,
    7, 0x24, 1, 0x00, 0x01, 0x41, 0x00,
    6, 0x24, 2, 1, 1, 0,
    6, 0x24, 2, 2, 2, 0,
    9, 0x24, 3, 1, 3, 1, 2, 1, 0,
    9, 0x24, 3, 2, 4, 1, 1, 1, 0,
    9, 5, 0x04, 2, 64, 0, 0, 0, 0,
    5, 0x25, 1, 1, 1,
    9, 5, 0x84, 2, 64, 0, 0, 0, 0,
    5, 0x25, 1, 1, 3,
};
typedef char cfg_len_ok[sizeof CFG_DESC == CFG_LEN ? 1 : -1];
static const uint8_t STR0[4] = {4, 3, 0x09, 0x04};
static const uint8_t STR1[] = {44, 3, 'G', 0, 'e', 0, 'r', 0, 'b', 0, 'i', 0, 'l', 0, 'H', 0, 'a', 0, 'm', 0, 's', 0, 't', 0,
                               'e', 0, 'r', 0, ' ', 0, 'R', 0, 'e', 0, 'c', 0, 'o', 0, 'r', 0, 'd', 0, 's', 0};
static const uint8_t STR2[] = {20, 3, 'T', 0, 'a', 0, 'n', 0, 'k', 0, '-', 0, 'G', 0, ' ', 0, 'F', 0, 'X', 0};
typedef char str1_ok[sizeof STR1 == 44 ? 1 : -1];
typedef char str2_ok[sizeof STR2 == 20 ? 1 : -1];

static int get_desc(uint32_t wvalue, const uint8_t **d, uint16_t *l)
{
    switch (wvalue >> 8) {
    case 1: *d = DEV_DESC; *l = sizeof DEV_DESC; return 1;
    case 2: *d = CFG_DESC; *l = sizeof CFG_DESC; return 1;
    case 3:
        switch (wvalue & 0xFFu) {
        case 0: *d = STR0; *l = sizeof STR0; return 1;
        case 1: *d = STR1; *l = sizeof STR1; return 1;
        case 2: *d = STR2; *l = sizeof STR2; return 1;
        default: return 0;
        }
    default:
        return 0;
    }
}

/* ---------------------------------------------------------- the SIE --- */
static void sie_wr(uint32_t r, uint32_t v)
{
    uint32_t n = 20000;
    if (!fm1_usb_sie_on())
        return;
    fm1_usb_sie_wr_start(r, v);
    while (!fm1_usb_sie_done() && --n)
        ;
    if (n)
        tg_usb.timeouts = 0;
    else if (++tg_usb.timeouts > 50u)
        tg_usb.up = 0;
}

static uint32_t sie_rd(uint32_t r)
{
    uint32_t n = 20000;
    if (!fm1_usb_sie_on())
        return 0;
    fm1_usb_sie_rd_start(r);
    while (!fm1_usb_sie_done())
        if (!--n) {
            if (++tg_usb.timeouts > 50u)
                tg_usb.up = 0;
            return 0;
        }
    tg_usb.timeouts = 0;
    return fm1_usb_sie_data();
}

/* ----------------------------------------------------- endpoints --- */
static void ep_uac_tx(void);

static void ep_midi_config(void)
{
    fm1_usb_ep4_txbuf(ep4tx);
    FM1_USB_EP4_RADR = (uint32_t)(uintptr_t)ep4rx;
    sie_wr(S_INDEX, MIDI_EP);
    sie_wr(S_TXMAXP, 0xFF);
    sie_wr(S_TXCSR1, 0x48);
    sie_wr(S_TXCSR2, 0);
    sie_wr(S_RXMAXP, 0xFF);
    sie_wr(S_RXCSR1, 0x90);
    sie_wr(S_RXCSR2, 0);
    sie_wr(S_INTRTX1E, 0x01u | (1u << MIDI_EP));
    sie_wr(S_INTRRX1E, 1u << MIDI_EP);
    fm1_usb_ep_enable(1u << MIDI_EP);
}

static void ep_spk_start(void)
{
    usb_spk_w = 0;
    usb_spk_r = 0;
    usb_spk_primed = 0;
    tg_usb.uac_rx_pend = 0;
    fm1_usb_ep_rxbuf(UAC_EP, ep3rx);
    sie_wr(S_INDEX, UAC_EP);
    sie_wr(S_RXMAXP, 0xFF);
    sie_wr(S_RXCSR1, 0x90);
    sie_wr(S_RXCSR2, 0x00);
    sie_wr(S_RXCSR1, 0x00);
    sie_wr(S_RXCSR2, 0x40);                             /* RXCSRP_ISOCHRONOUS = BIT(14) */
    sie_wr(S_INTRRX1E, sie_rd(S_INTRRX1E) | (1u << UAC_EP));
    fm1_usb_ep_enable(1u << UAC_EP);
    tg_usb.uac_spk_alt = 1;
}

static void ep_spk_stop(void)
{
    tg_usb.uac_spk_alt = 0;
    tg_usb.uac_rx_pend = 0;
    usb_spk_w = 0;
    usb_spk_r = 0;
    usb_spk_primed = 0;
    sie_wr(S_INTRRX1E, sie_rd(S_INTRRX1E) & ~(1u << UAC_EP));
}

static void ep_mic_start(void)
{
    usb_mic_w = 0;
    usb_mic_r = 0;
    tg_usb.uac_mic_frac = 0;
    fm1_usb_ep_txbuf(UAC_EP, ep3tx);
    sie_wr(S_INDEX, UAC_EP);
    sie_wr(S_TXMAXP, 0xFF);
    sie_wr(S_TXCSR1, 0x48);
    sie_wr(S_TXCSR2, 0x00);
    sie_wr(S_TXCSR1, 0x00);
    sie_wr(S_TXCSR2, 0x40);                             /* TXCSRP_ISOCHRONOUS = BIT(14) */
    sie_wr(S_INTRTX1E, sie_rd(S_INTRTX1E) | (1u << UAC_EP));
    fm1_usb_ep_enable(1u << UAC_EP);
    tg_usb.uac_mic_alt = 1;
    ep_uac_tx();                                        /* prime first 176 B silence packet */
}

static void ep_mic_stop(void)
{
    tg_usb.uac_mic_alt = 0;
    usb_mic_w = 0;
    usb_mic_r = 0;
    sie_wr(S_INTRTX1E, sie_rd(S_INTRTX1E) & ~(1u << UAC_EP));
}

/* ----------------------------------------------------- EP0 control --- */
static void e0_chunk(void)
{
    uint32_t n = tg_usb.e0_left > 64u ? 64u : tg_usb.e0_left, i;
    int last;
    for (i = 0; i < n; i++)
        ep0buf[i] = tg_usb.e0_src[i];
    tg_dc_flushinv(ep0buf, 64);
    fm1_usb_ep0_send(ep0buf, n);
    tg_usb.e0_src += n;
    tg_usb.e0_left = (uint16_t)(tg_usb.e0_left - n);
    last = tg_usb.e0_left == 0 && !(n == 64u && tg_usb.e0_zlp);
    if (tg_usb.e0_left == 0 && n == 64u)
        tg_usb.e0_zlp = 0;
    sie_wr(S_INDEX, 0);
    sie_wr(S_CSR0, last ? 0x0A : 0x02);
    if (last)
        tg_usb.e0_tx = 0;
}

static void e0_send(const uint8_t *p, uint16_t len, uint16_t wlen)
{
    if (len > wlen)
        len = wlen;
    tg_usb.e0_src = p;
    tg_usb.e0_left = len;
    tg_usb.e0_zlp = (len < wlen) && (len % 64u == 0);
    tg_usb.e0_tx = 1;
    sie_wr(S_INDEX, 0);
    sie_wr(S_CSR0, 0x40);
    e0_chunk();
}

static void e0_apply_uac_set(void)
{
    uint8_t unit = tg_usb.e0_rx_unit;
    uint8_t cs = tg_usb.e0_rx_cs;
    uint8_t ch = tg_usb.e0_rx_ch;
    if (unit == 2u) {
        if (cs == 1u && tg_usb.e0_rx_len >= 1u) {
            tg_usb.spk_mute = ep0buf[0] ? 1u : 0u;
        } else if (cs == 2u && tg_usb.e0_rx_len >= 2u) {
            int16_t v = (int16_t)((uint16_t)ep0buf[0] | ((uint16_t)ep0buf[1] << 8));
            if (ch == 0u || ch == 1u || ch == 0xFFu) tg_usb.spk_vol_l = v;
            if (ch == 0u || ch == 2u || ch == 0xFFu) tg_usb.spk_vol_r = v;
        }
        uac_recalc_gains();
    } else if (unit == 5u) {
        if (cs == 1u && tg_usb.e0_rx_len >= 1u) {
            tg_usb.mic_mute = ep0buf[0] ? 1u : 0u;
        } else if (cs == 2u && tg_usb.e0_rx_len >= 2u) {
            int16_t v = (int16_t)((uint16_t)ep0buf[0] | ((uint16_t)ep0buf[1] << 8));
            if (ch == 0u || ch == 1u || ch == 0xFFu) tg_usb.mic_vol_l = v;
            if (ch == 0u || ch == 2u || ch == 0xFFu) tg_usb.mic_vol_r = v;
        }
        uac_recalc_gains();
    }
}

static void ep0_service(void)
{
    static const uint8_t zero2[2];
    uint32_t csr, i;
    uint16_t wvalue, windex, wlength;
    uint8_t s[8];
    if (tg_usb.has_pend_addr) {
        sie_wr(S_FADDR, tg_usb.pend_addr);
        tg_usb.has_pend_addr = 0;
    }
    sie_wr(S_INDEX, 0);
    csr = sie_rd(S_CSR0);
    if (csr & 0x04u) {                                  /* SentStall */
        sie_wr(S_CSR0, 0);
        tg_usb.e0_tx = 0;
        tg_usb.e0_rx = 0;
        return;
    }
    if (csr & 0x10u) {                                  /* SetupEnd: host abandoned transfer */
        sie_wr(S_CSR0, 0x80);
        tg_usb.e0_tx = 0;
        tg_usb.e0_rx = 0;
    }
    if (tg_usb.e0_tx) {
        if (!(csr & 0x02u))
            e0_chunk();
        return;
    }
    if (tg_usb.e0_rx) {
        if (!(csr & 0x01u))
            return;
        fm1_usb_rx_sync();
        tg_dc_flushinv(ep0buf, 64);
        e0_apply_uac_set();
        tg_usb.e0_rx = 0;
        sie_wr(S_INDEX, 0);
        sie_wr(S_CSR0, 0x48);                           /* ClrRxPktRdy | DataEnd */
        return;
    }
    if (!(csr & 0x01u))
        return;
    fm1_usb_rx_sync();
    tg_dc_flushinv(ep0buf, 64);
    for (i = 0; i < 8u; i++)
        s[i] = ep0buf[i];
    tg_usb.setups++;
    wvalue = (uint16_t)(s[2] | s[3] << 8);
    windex = (uint16_t)(s[4] | s[5] << 8);
    wlength = (uint16_t)(s[6] | s[7] << 8);

    /* UAC 1.0 Class Interface requests (bmRequestType 0xA1 / 0x21, IF 0 AudioControl) */
    if ((s[0] == 0xA1u || s[0] == 0x21u) && (windex & 0xFFu) == 0u) {
        uint8_t unit = (uint8_t)(windex >> 8);
        uint8_t cs = (uint8_t)(wvalue >> 8);
        uint8_t ch = (uint8_t)(wvalue & 0xFFu);
        if ((unit != 2u && unit != 5u) || (cs != 1u && cs != 2u))
            goto stall;
        if (s[0] == 0x21u) {
            if (s[1] != 0x01u || wlength > 4u)          /* SET_CUR */
                goto stall;
            if (!wlength)
                goto ack;
            tg_usb.e0_rx = 1u;
            tg_usb.e0_rx_unit = unit;
            tg_usb.e0_rx_cs = cs;
            tg_usb.e0_rx_ch = ch;
            tg_usb.e0_rx_len = (uint8_t)wlength;
            sie_wr(S_INDEX, 0);
            sie_wr(S_CSR0, 0x40);                       /* ClrRxPktRdy, wait for OUT data */
            return;
        }
        /* GET_CUR / GET_MIN / GET_MAX / GET_RES */
        if (cs == 1u) {                                 /* MUTE (1 byte) */
            if (s[1] != 0x81u)
                goto stall;
            tg_usb.e0_reply[0] = (unit == 2u) ? tg_usb.spk_mute : tg_usb.mic_mute;
            e0_send(tg_usb.e0_reply, 1u, wlength);
            return;
        } else {                                        /* VOLUME (2 bytes LE, 1/256 dB) */
            int16_t v;
            switch (s[1]) {
            case 0x81u:                                 /* GET_CUR */
                if (unit == 2u) v = (ch == 2u) ? tg_usb.spk_vol_r : tg_usb.spk_vol_l;
                else            v = (ch == 2u) ? tg_usb.mic_vol_r : tg_usb.mic_vol_l;
                break;
            case 0x82u: v = -15360; break;              /* GET_MIN: -60 dB (0xC400) */
            case 0x83u: v = 0;      break;              /* GET_MAX: 0 dB */
            case 0x84u: v = 256;    break;              /* GET_RES: 1 dB */
            default: goto stall;
            }
            tg_usb.e0_reply[0] = (uint8_t)((uint16_t)v & 0xFFu);
            tg_usb.e0_reply[1] = (uint8_t)((uint16_t)v >> 8);
            e0_send(tg_usb.e0_reply, 2u, wlength);
            return;
        }
    }

    /* UAC 1.0 Class Endpoint requests (Sampling Frequency Control: 44100 Hz) */
    if ((s[0] == 0xA2u || s[0] == 0x22u) && (wvalue >> 8) == 1u) {
        if (s[0] == 0xA2u && s[1] == 0x81u) {           /* GET_CUR */
            tg_usb.e0_reply[0] = 0x44u;
            tg_usb.e0_reply[1] = 0xACu;
            tg_usb.e0_reply[2] = 0x00u;
            e0_send(tg_usb.e0_reply, 3u, wlength);
            return;
        }
        if (s[0] == 0x22u && s[1] == 0x01u) {           /* SET_CUR (accept & ignore, fixed 44.1 kHz) */
            if (!wlength)
                goto ack;
            tg_usb.e0_rx = 1u;
            tg_usb.e0_rx_unit = 0xFFu;
            tg_usb.e0_rx_cs = 0u;
            tg_usb.e0_rx_ch = 0u;
            tg_usb.e0_rx_len = (uint8_t)(wlength > 4u ? 4u : wlength);
            sie_wr(S_INDEX, 0);
            sie_wr(S_CSR0, 0x40);
            return;
        }
        goto stall;
    }

    switch ((uint32_t)s[0] << 8 | s[1]) {
    case 0x0005:                                        /* SET_ADDRESS */
        tg_usb.pend_addr = s[2] & 0x7Fu;
        tg_usb.has_pend_addr = 1;
        goto ack;
    case 0x8006: {                                      /* GET_DESCRIPTOR */
        const uint8_t *d;
        uint16_t l;
        if (get_desc(wvalue, &d, &l)) {
            if (!wlength)
                goto ack;
            e0_send(d, l, wlength);
            return;
        }
        goto stall;
    }
    case 0x0009:                                        /* SET_CONFIGURATION: 0 or 1 only */
        if (s[2] > 1u)
            goto stall;
        tg_usb.config = s[2];
        if (tg_usb.config == 1u) {
            ep_midi_config();
        } else {
            ep_spk_stop();
            ep_mic_stop();
            sie_wr(S_INTRRX1E, 0);
            sie_wr(S_INTRTX1E, 0x01);
        }
        goto ack;
    case 0x8008:
        e0_send(&tg_usb.config, 1, wlength);
        return;
    case 0x8000:
    case 0x8100:
    case 0x8200:
        e0_send(zero2, 2, wlength);
        return;
    case 0x010B:                                        /* SET_INTERFACE */
        if (windex == 0u || windex == 3u) {
            if (wvalue == 0u) goto ack;
            goto stall;
        }
        if (windex == 1u) {                             /* Speaker OUT */
            if (wvalue == 0u) { ep_spk_stop(); goto ack; }
            if (wvalue == 1u) { ep_spk_start(); goto ack; }
            goto stall;
        }
        if (windex == 2u) {                             /* Mic/Rec IN */
            if (wvalue == 0u) { ep_mic_stop(); goto ack; }
            if (wvalue == 1u) { ep_mic_start(); goto ack; }
            goto stall;
        }
        goto stall;
    case 0x810A:                                        /* GET_INTERFACE */
        if (windex == 1u) { e0_send(&tg_usb.uac_spk_alt, 1, wlength); return; }
        if (windex == 2u) { e0_send(&tg_usb.uac_mic_alt, 1, wlength); return; }
        if (windex == 0u || windex == 3u) { e0_send(zero2, 1, wlength); return; }
        goto stall;
    case 0x0201: {                                      /* CLEAR_FEATURE(ENDPOINT_HALT) */
        uint32_t ep = s[4] & 0x0Fu;
        if (wvalue != 0 || (ep != 0u && ep != MIDI_EP && ep != UAC_EP))
            goto stall;
        if (ep) {
            sie_wr(S_INDEX, ep);
            if (s[4] & 0x80u)
                sie_wr(S_TXCSR1, 0x40);
            else
                sie_wr(S_RXCSR1, 0x80);
        }
        goto ack;
    }
    default:
        goto stall;
    }
ack:
    sie_wr(S_INDEX, 0);
    sie_wr(S_CSR0, 0x48);
    return;
stall:
    sie_wr(S_INDEX, 0);
    sie_wr(S_CSR0, 0x60);
}

/* ----------------------------------------------------- USB Audio --- */
static void ep_uac_rx(void)
{
    uint32_t csr, n, frames, i;
    if (!tg_usb.uac_spk_alt)
        return;
    sie_wr(S_INDEX, UAC_EP);
    csr = sie_rd(S_RXCSR1) | (sie_rd(S_RXCSR2) << 8);
    if (!(csr & 1u)) {
        tg_usb.uac_rx_pend = 0;
        return;
    }
    n = sie_rd(S_RXCOUNT1) | (sie_rd(S_RXCOUNT2) << 8);
    if (n > 192u)
        n = 192u;
    fm1_usb_rx_sync();
    tg_dc_flushinv(ep3rx, 256);
    frames = n >> 2;
    for (i = 0; i < frames; i++) {
        uint32_t w = usb_spk_w;
        uint32_t o = i * 4u;
        int16_t l = (int16_t)((uint16_t)ep3rx[o] | ((uint16_t)ep3rx[o + 1u] << 8));
        int16_t r = (int16_t)((uint16_t)ep3rx[o + 2u] | ((uint16_t)ep3rx[o + 3u] << 8));
        if (w - usb_spk_r >= USB_SPK_FRAMES)
            usb_spk_r++;                                /* drop oldest to bound latency */
        {
            uint32_t idx = (w & USB_SPK_MASK) * 2u;
            usb_spk_buf[idx] = l;
            usb_spk_buf[idx + 1u] = r;
        }
        RING_PUBLISH();
        usb_spk_w = w + 1u;
    }
    tg_usb.uac_rx_pend = 0;
    tg_usb.uac_rx_pkts++;
    csr = (csr & ~0x164u) | 0x10u;
    sie_wr(S_RXCSR1, csr & 0xFFu);
    sie_wr(S_RXCSR2, (csr >> 8) | 0x40u);               /* keep ISO bit set */
}

static void ep_uac_tx(void)
{
    uint32_t csr, nf, fill, i;
    if (!tg_usb.uac_mic_alt)
        return;
    sie_wr(S_INDEX, UAC_EP);
    csr = sie_rd(S_TXCSR1);
    if (csr & 0x84u) {                                  /* IncompTx or UnderRun */
        sie_wr(S_TXCSR2, 0x40u);
        sie_wr(S_TXCSR1, csr & ~0x84u);
        csr = sie_rd(S_TXCSR1);
    }
    if (csr & 0x01u)
        return;                                         /* previous packet still queued */

    /* Nominal 44.1 frames/ms (nine 44-frame packets + one 45-frame packet) */
    if (++tg_usb.uac_mic_frac >= 10u) {
        tg_usb.uac_mic_frac = 0;
        nf = 45u;
    } else {
        nf = 44u;
    }
    fill = usb_mic_w - usb_mic_r;
    if (fill > 320u && nf < 45u)
        nf = 45u;
    else if (fill < 128u && fill > 0u && nf > 43u)
        nf = 43u;

    for (i = 0; i < nf; i++) {
        uint32_t o = i * 4u;
        int16_t l = 0, r = 0;
        if (usb_mic_r != usb_mic_w) {
            uint32_t idx = (usb_mic_r & USB_MIC_MASK) * 2u;
            l = usb_mic_buf[idx];
            r = usb_mic_buf[idx + 1u];
            usb_mic_r++;
        }
        ep3tx[o]      = (uint8_t)((uint16_t)l & 0xFFu);
        ep3tx[o + 1u] = (uint8_t)((uint16_t)l >> 8);
        ep3tx[o + 2u] = (uint8_t)((uint16_t)r & 0xFFu);
        ep3tx[o + 3u] = (uint8_t)((uint16_t)r >> 8);
    }
    tg_dc_flushinv(ep3tx, 256);
    fm1_usb_ep_send(UAC_EP, ep3tx, nf * 4u);
    sie_wr(S_INDEX, UAC_EP);
    sie_wr(S_TXCSR2, 0x40u);
    sie_wr(S_TXCSR1, 0x01u);
    tg_usb.uac_tx_pkts++;
}

static void usb_audio_push_mic(s32 outL, s32 outR)
{
    uint32_t w, idx;
    s32 l, r;
    if (!tg_usb.uac_mic_alt)
        return;
    l = mq12(outL, (s32)tg_usb.mic_gain_l);
    r = mq12(outR, (s32)tg_usb.mic_gain_r);
    w = usb_mic_w;
    if (w - usb_mic_r >= USB_MIC_FRAMES)
        usb_mic_r++;
    idx = (w & USB_MIC_MASK) * 2u;
    usb_mic_buf[idx] = (int16_t)clamp_s(l, 32767);
    usb_mic_buf[idx + 1u] = (int16_t)clamp_s(r, 32767);
    RING_PUBLISH();
    usb_mic_w = w + 1u;
}

static void usb_audio_pop_spk(s32 *pcL, s32 *pcR)
{
    uint32_t fill, r, idx;
    s32 l, ri;
    if (!tg_usb.uac_spk_alt) {
        *pcL = 0;
        *pcR = 0;
        return;
    }
    fill = usb_spk_w - usb_spk_r;
    if (!usb_spk_primed) {
        if (fill < 256u) {
            *pcL = 0;
            *pcR = 0;
            return;
        }
        usb_spk_primed = 1u;
    }
    if (fill == 0u) {
        usb_spk_primed = 0u;
        *pcL = 0;
        *pcR = 0;
        return;
    }
    r = usb_spk_r;
    idx = (r & USB_SPK_MASK) * 2u;
    l = usb_spk_buf[idx];
    ri = usb_spk_buf[idx + 1u];
    r++;
    if (fill > 640u) {
        uint32_t idx2 = (r & USB_SPK_MASK) * 2u;
        l = (l + usb_spk_buf[idx2]) >> 1;
        ri = (ri + usb_spk_buf[idx2 + 1u]) >> 1;
        r++;
    }
    usb_spk_r = r;
    *pcL = mq12(l, (s32)tg_usb.spk_gain_l);
    *pcR = mq12(ri, (s32)tg_usb.spk_gain_r);
}

/* ----------------------------------------------------- USB-MIDI --- */
/* our answer to the M-VAVE identity request, in the factory's format: 34 bytes (00 59 11 1B 00 00, the name in 27
   bytes, ~sum of those 27) packed 7 bits at a time, low bits first, between F0 and F7 */
static const char TG_ID_NAME[] = "TGFX-BASE-0.2 R";      /* + the reset source in hex: R01 = power-up */
static void ident_reply(void)
{
    uint8_t d[34], m[41];
    uint32_t i, acc = 0, nb = 0, k = 1, sum = 0;
    d[0] = 0x00; d[1] = 0x59; d[2] = 0x11; d[3] = 0x1B; d[4] = 0; d[5] = 0;
    for (i = 0; i < 27u; i++) d[6 + i] = i < sizeof TG_ID_NAME - 1u ? (uint8_t)TG_ID_NAME[i] : 0;
    {
        static const char HX[] = "0123456789ABCDEF";
        uint32_t rs = STAT[3] & 0xFFu, at = sizeof TG_ID_NAME - 1u;
        d[6 + at] = (uint8_t)HX[rs >> 4];
        d[7 + at] = (uint8_t)HX[rs & 15u];
    }
    for (i = 0; i < 27u; i++) sum += d[6 + i];
    d[33] = (uint8_t)~sum;
    m[0] = 0xF0;
    for (i = 0; i < 34u; i++) {
        acc |= (uint32_t)d[i] << nb;
        nb += 8u;
        while (nb >= 7u) { m[k++] = (uint8_t)(acc & 0x7Fu); acc >>= 7; nb -= 7u; }
    }
    if (nb) m[k++] = (uint8_t)(acc & 0x7Fu);
    m[k++] = 0xF7;
    midi_out_sysex(m, k);
    tg_usb.idents++;
}

static void sysex_byte(uint8_t b)
{
    static const uint8_t UBOOT_KEY[6] = {0xF0, 0x22, 0x24, 0x35, 0x7D, 0xF7};
    static const uint8_t IDENT_Q[10] = {0xF0, 0x00, 0x32, 0x45, 0x00, 0x00, 0x00, 0x40, 0x7F, 0xF7};
    if (b >= 0xF8u)
        return;
    if ((b & 0x80u) && b != 0xF0u && b != 0xF7u) {
        tg_usb.sx_on = 0;
        return;
    }
    if (b == 0xF0) {
        tg_usb.sx_on = 1;
        tg_usb.sx_len = 0;
    }
    if (!tg_usb.sx_on)
        return;
    if (tg_usb.sx_len < sizeof tg_usb.sysex)
        tg_usb.sysex[tg_usb.sx_len++] = b;
    if (b == 0xF7) {
        uint32_t i, ok = tg_usb.sx_len == 6u, id = tg_usb.sx_len == 10u;
        for (i = 0; ok && i < 6u; i++)
            ok = tg_usb.sysex[i] == UBOOT_KEY[i];
        for (i = 0; id && i < 10u; i++)
            id = tg_usb.sysex[i] == IDENT_Q[i];
        if (ok)
            tg_usb.uboot_req = 1;
        else if (id)
            ident_reply();
        tg_usb.sx_on = 0;
    }
}

static void midi_in_event(uint32_t pkt)
{
    uint32_t cin = pkt & 15u, st = (pkt >> 8) & 0xFFu;
    if (cin >= 4u && cin <= 7u) {
        uint32_t k, nb = cin == 4u || cin == 7u ? 3u : cin == 6u ? 2u : 1u;
        for (k = 0; k < nb; k++)
            sysex_byte((uint8_t)(pkt >> (8u * (k + 1u))));
        return;
    }
    if (st >= 0x80u && st < 0xF8u)
        tg_usb.sx_on = 0;
    if (cin >= 8u && cin <= 0xEu && (st >> 4) == cin && mi_w - mi_r < MQ) {
        midi_in_q[mi_w % MQ] = pkt;       /* notes / CCs: kept for a later version */
        RING_PUBLISH();
        mi_w++;
    }
}

static void ep_midi_rx(void)
{
    uint32_t csr, n, i;
    sie_wr(S_INDEX, MIDI_EP);
    csr = sie_rd(S_RXCSR1) | (sie_rd(S_RXCSR2) << 8);
    if (!(csr & 1u)) {
        tg_usb.rx_pend = 0;
        return;
    }
    n = sie_rd(S_RXCOUNT1) | (sie_rd(S_RXCOUNT2) << 8);
    if (n > 64u)
        n = 64u;
    fm1_usb_rx_sync();
    tg_dc_flushinv(ep4rx, 64);
    for (i = 0; i + 3u < n; i += 4u)
        midi_in_event((uint32_t)ep4rx[i] | (uint32_t)ep4rx[i + 1] << 8 | (uint32_t)ep4rx[i + 2] << 16 |
                      (uint32_t)ep4rx[i + 3] << 24);
    mi_r = mi_w;                          /* nothing reads them yet */
    tg_usb.rx_pend = 0;
    tg_usb.rx_pkts++;
    csr = (csr & ~0x164u) | 0x10u;
    sie_wr(S_RXCSR1, csr & 0xFFu);
    sie_wr(S_RXCSR2, csr >> 8);
}

static void ep_midi_tx(void)
{
    uint32_t csr, n = 0;
    if (mo_w == mo_r)
        return;
    sie_wr(S_INDEX, MIDI_EP);
    csr = sie_rd(S_TXCSR1);
    if (csr & 0x01u)
        return;                                         /* previous packet still pending */
    if (csr & 0x80u)
        sie_wr(S_TXCSR1, csr & ~0x80u);
    while (mo_r != mo_w && n < 64u) {
        uint32_t pkt = midi_out_q[mo_r % MQ];
        ep4tx[n] = (uint8_t)pkt;
        ep4tx[n + 1] = (uint8_t)(pkt >> 8);
        ep4tx[n + 2] = (uint8_t)(pkt >> 16);
        ep4tx[n + 3] = (uint8_t)(pkt >> 24);
        n += 4u;
        mo_r++;
    }
    tg_dc_flushinv(ep4tx, 64);
    fm1_usb_ep4_send(ep4tx, n);
    sie_wr(S_TXCSR1, sie_rd(S_TXCSR1) | 0x01u);
    tg_usb.tx_pkts++;
}

static void usb_poll(void)
{
    uint32_t sof, iu, it, ir;
    if (!tg_usb.up)
        return;
    sof = fm1_usb_sof_take();
    iu = sie_rd(S_INTRUSB);
    it = sie_rd(S_INTRTX1);
    ir = sie_rd(S_INTRRX1);
    if (iu & 0x04u) {                                   /* bus reset */
        tg_usb.resets++;
        sie_wr(S_FADDR, 0);
        tg_usb.config = 0;
        mo_r = mo_w;
        tg_usb.sx_on = 0;
        tg_usb.e0_tx = 0;
        tg_usb.e0_rx = 0;
        tg_usb.has_pend_addr = 0;
        tg_usb.rx_pend = 0;
        ep_spk_stop();
        ep_mic_stop();
        fm1_usb_ep0_buf(ep0buf);
        sie_wr(S_INTRUSBE, 0x07);
        sie_wr(S_INTRTX1E, 0x01);
        sie_wr(S_INTRRX1E, 0);
    }
    if (it & (1u << MIDI_EP))
        tg_usb.tx_done++;                               /* host took a MIDI IN packet */
    if (it & 0x01u)
        ep0_service();
    if (ir & (1u << MIDI_EP))
        tg_usb.rx_pend = 1;
    if (tg_usb.rx_pend)
        ep_midi_rx();
    if (tg_usb.config) {
        ep_midi_tx();
        if (tg_usb.uac_spk_alt && ((ir & (1u << UAC_EP)) || sof || tg_usb.uac_rx_pend))
            ep_uac_rx();
        if (tg_usb.uac_mic_alt && ((it & (1u << UAC_EP)) || sof))
            ep_uac_tx();
    }
}

static void usb_start(void)
{
    tg_usb.timeouts = 0;
    tg_usb.spk_mute = 0;
    tg_usb.mic_mute = 0;
    tg_usb.spk_vol_l = 0;
    tg_usb.spk_vol_r = 0;
    tg_usb.mic_vol_l = 0;
    tg_usb.mic_vol_r = 0;
    tg_usb.spk_gain_l = 4096u;
    tg_usb.spk_gain_r = 4096u;
    tg_usb.mic_gain_l = 4096u;
    tg_usb.mic_gain_r = 4096u;
    tg_usb.uac_spk_alt = 0;
    tg_usb.uac_mic_alt = 0;
    tg_usb.uac_rx_pend = 0;
    tg_usb.e0_rx = 0;
    usb_spk_w = 0; usb_spk_r = 0; usb_spk_primed = 0;
    usb_mic_w = 0; usb_mic_r = 0;

    fm1_usb_reset();                                    /* whatever the ROM / bootloader left */
    delay_fed(600000u);                                 /* >= 25 ms at any clock we run at */
    fm1_usb_attach(ep0buf);
    sie_wr(S_POWER, 0x60);
    sie_wr(S_INTRUSBE, 0x07);
    sie_wr(S_INTRTX1E, 0x01);
    sie_wr(S_INTRTX2E, 0);
    sie_wr(S_INTRRX1E, 0);
    sie_wr(S_INTRRX2E, 0);
    fm1_usb_ep_enable(0x1Fu);
    tg_usb.up = tg_usb.timeouts < 3u;
}

static void usb_detach(void)
{
    tg_usb.up = 0;
    tg_usb.uac_spk_alt = 0;
    tg_usb.uac_mic_alt = 0;
    fm1_usb_off();
}
