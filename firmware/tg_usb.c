/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments - Felucca src/usb.c (via MOTES 0.5)
 *
 * Modificações Tank-G (GerbilHamster Records, 2026): USB-MIDI class-compliant + SysEx:
 *   F0 22 24 35 7D F7             ("soft key")  -> tg_usb.uboot_req: main.c vai para o loader USB
 *   F0 00 32 45 00 00 00 40 7F F7 (identidade)  -> responde no formato de fábrica com nosso nome
 *
 * Modificações tankg-fx-base (2026): adicionado USB Audio UAC 1.0 full-duplex estéreo
 * (44,1 kHz, PCM 16-bit: Speaker OUT em EP3 OUT + Gravação/Mic IN em EP3 IN) ao lado do
 * USB-MIDI em EP4.
 *
 * Incluído diretamente em main.c (unidade de tradução única).
 * Requer: delay_fed(), mq12(), clamp_s() e STAT[].
 */
#include "tg_usb_hw.h"

#define RING_PUBLISH() __asm__ volatile("" ::: "memory")

/* ------------------------------------------------------------------ registradores e bits do SIE (MUSB) */
enum {
    S_FADDR    = 0,  S_POWER    = 1,
    S_INTRTX1  = 2,  S_INTRTX2  = 3,
    S_INTRRX1  = 4,  S_INTRRX2  = 5,
    S_INTRUSB  = 6,
    S_INTRTX1E = 7,  S_INTRTX2E = 8,
    S_INTRRX1E = 9,  S_INTRRX2E = 10,
    S_INTRUSBE = 11,
    S_FRAME1   = 12, S_FRAME2   = 13,
    S_INDEX    = 14,
    S_TXMAXP   = 16,
    S_CSR0     = 17, S_TXCSR1   = 17, S_TXCSR2 = 18,
    S_RXMAXP   = 19, S_RXCSR1   = 20, S_RXCSR2 = 21,
    S_COUNT0   = 22, S_RXCOUNT1 = 22, S_RXCOUNT2 = 23
};

/* Bits de controle do EP0 (CSR0). */
#define CSR0_RXPKTRDY      0x01u
#define CSR0_TXPKTRDY      0x02u
#define CSR0_SENTSTALL     0x04u
#define CSR0_DATAEND       0x08u
#define CSR0_SETUPEND      0x10u
#define CSR0_SENDSTALL     0x20u
#define CSR0_CLR_RXPKTRDY  0x40u
#define CSR0_CLR_SETUPEND  0x80u

/* Bits de controle dos endpoints TX/RX (EP3 áudio e EP4 MIDI). */
#define TXCSR1_TXPKTRDY    0x01u
#define TXCSR1_UNDERRUN    0x04u
#define TXCSR1_CLR_TOGGLE  0x40u
#define TXCSR1_INCOMP_TX   0x80u
#define TXCSR2_ISO         0x40u

#define RXCSR1_RXPKTRDY    0x01u
#define RXCSR1_FLUSH_FIFO  0x10u
#define RXCSR1_CLR_TOGGLE  0x80u
#define RXCSR2_ISO         0x40u

/* Máscara para limpar bits de erro/status mantendo os demais ao liberar pacote RX. */
#define RXCSR_CLR_MASK     0x164u
#define INTRUSB_RESET      0x04u

/* Requisições USB padrão ((bmRequestType << 8) | bRequest). */
#define USB_REQ_SET_ADDRESS       0x0005u
#define USB_REQ_GET_DESCRIPTOR    0x8006u
#define USB_REQ_GET_CONFIGURATION 0x8008u
#define USB_REQ_SET_CONFIGURATION 0x0009u
#define USB_REQ_GET_STATUS_DEV    0x8000u
#define USB_REQ_GET_STATUS_IF     0x8100u
#define USB_REQ_GET_STATUS_EP     0x8200u
#define USB_REQ_GET_INTERFACE     0x810Au
#define USB_REQ_SET_INTERFACE     0x010Bu
#define USB_REQ_CLEAR_FEATURE_EP  0x0201u

/* Constantes UAC 1.0 (unidades de controle, seletores e códigos de requisição). */
#define UAC_UNIT_SPK    2u
#define UAC_UNIT_MIC    5u
#define UAC_CS_MUTE     1u
#define UAC_CS_VOLUME   2u
#define UAC_SET_CUR     0x01u
#define UAC_GET_CUR     0x81u
#define UAC_GET_MIN     0x82u
#define UAC_GET_MAX     0x83u
#define UAC_GET_RES     0x84u

/* Resultado interno dos handlers de requisições EP0 (elimina gotos). */
enum ep0_result {
    EP0_HANDLED = 0,
    EP0_ACK     = 1,
    EP0_STALL   = 2
};

#define UAC_EP  3u
#define MIDI_EP 4u

/* ------------------------------------------------------------------ buffers DMA alinhados em 32 bytes */
/* Cada buffer ocupa linhas inteiras de cache (32 B) para que tg_dc_flushinv() nunca
 * sobrescreva dados de outra variável vizinha. */
static uint8_t ep0buf[96]  __attribute__((aligned(32)));
static uint8_t ep3tx[256]  __attribute__((aligned(32)));
static uint8_t ep3rx[256]  __attribute__((aligned(32)));
static uint8_t ep4tx[64]   __attribute__((aligned(32)));
static uint8_t ep4rx[96]   __attribute__((aligned(32)));

/* ------------------------------------------------------------------ ring buffers de áudio USB */
/* Contagem em quadros estéreo (L, R) de 16 bits, potência de 2, zerados em .bss. */
#define USB_SPK_FRAMES 1024u
#define USB_SPK_MASK   (USB_SPK_FRAMES - 1u)
#define USB_MIC_FRAMES 512u
#define USB_MIC_MASK   (USB_MIC_FRAMES - 1u)

static int16_t usb_spk_buf[USB_SPK_FRAMES * 2u];
static int16_t usb_mic_buf[USB_MIC_FRAMES * 2u];
static volatile uint32_t usb_spk_w, usb_spk_r;
static volatile uint32_t usb_mic_w, usb_mic_r;
static uint8_t usb_spk_primed;

/* Tabela de atenuação em dB (0..60 dB) para ganho Q12 (4096 = 0 dB), guardada em .rodata. */
static const uint16_t UAC_DB_Q12[61] = {
    4096, 3651, 3254, 2900, 2584, 2303, 2053, 1830, 1631, 1453,
    1295, 1154, 1029,  917,  817,  728,  649,  579,  516,  460,
     410,  365,  325,  290,  258,  230,  205,  183,  163,  145,
     130,  115,  103,   92,   82,   73,   65,   58,   52,   46,
      41,   37,   33,   29,   26,   23,   21,   18,   16,   15,
      13,   12,   10,    9,    8,    7,    6,    6,    5,    5,
       4
};

/* ------------------------------------------------------------------ estado do driver USB */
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

#define SXQ    8u
#define SX_MAX 64u

    uint8_t sysex[128];
    uint8_t sx_len, sx_on;
    uint8_t app_sx_q[SXQ][SX_MAX];
    uint8_t app_sx_len[SXQ];
    volatile uint32_t app_sx_r, app_sx_w;
    volatile uint8_t uboot_req;
    uint8_t rx_pend;
} tg_usb;

static uint16_t uac_vol_to_q12(int16_t vol_q8, uint8_t mute)
{
    int32_t db;
    if (mute || vol_q8 <= -15360) return 0u;      /* -60 dB ou mudo */
    if (vol_q8 >= 0)              return 4096u;   /* 0 dB (ganho unitário) */
    db = (-(int32_t)vol_q8) >> 8;
    if (db > 60) db = 60;
    return UAC_DB_Q12[db];
}

static void uac_recalc_gains(void)
{
    tg_usb.spk_gain_l = uac_vol_to_q12(tg_usb.spk_vol_l, tg_usb.spk_mute);
    tg_usb.spk_gain_r = uac_vol_to_q12(tg_usb.spk_vol_r, tg_usb.spk_mute);
    tg_usb.mic_gain_l = uac_vol_to_q12(tg_usb.mic_vol_l, tg_usb.mic_mute);
    tg_usb.mic_gain_r = uac_vol_to_q12(tg_usb.mic_vol_r, tg_usb.mic_mute);
}

/* ------------------------------------------------------------------ filas de eventos USB-MIDI */
/* Pacotes USB-MIDI de 4 bytes (entrada guardada para uso futuro; saída para respostas SysEx). */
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

/* Empacota uma mensagem SysEx (F0..F7) em pacotes USB-MIDI:
 * CIN 4 = 3 bytes que continuam; CIN 5/6/7 = últimos 1/2/3 bytes. */
static void midi_out_sysex(const uint8_t *m, uint32_t n)
{
    uint32_t i = 0;
    while (i < n) {
        uint32_t left = n - i;
        uint32_t k    = left > 3u ? 3u : left;
        uint32_t b0   = m[i];
        uint32_t b1   = k > 1u ? m[i + 1u] : 0u;
        uint32_t b2   = k > 2u ? m[i + 2u] : 0u;
        uint32_t cin  = left > 3u ? 4u : (k == 1u ? 5u : (k == 2u ? 6u : 7u));
        midi_out_event(cin | (b0 << 8) | (b1 << 16) | (b2 << 24));
        i += k;
    }
}

/* ------------------------------------------------------------------ descritores USB */
#define TG_USB_PID 0x000Bu     /* atualizado de 0x000A para o Windows re-enumerar Áudio + MIDI */
#define CFG_LEN    269

static const uint8_t DEV_DESC[18] = {
    18, 1, 0x10, 0x01, 0, 0, 0, 64,
    0x09, 0x12, TG_USB_PID & 0xFF, TG_USB_PID >> 8,
    0x03, 0x00, 1, 2, 0, 1
};

static const uint8_t CFG_DESC[] = {
    /* Configuração padrão (9 B): 4 interfaces */
    9, 2, CFG_LEN & 0xFF, CFG_LEN >> 8, 4, 1, 0, 0x80, 50,

    /* Interface 0: AudioControl (9 + 73 = 82 B) */
    9, 4, 0, 0, 0, 1, 1, 0, 0,
    /* Cabeçalho AC (11 B): UAC 1.00, wTotalLength = 73, interfaces {1, 2, 3} */
    11, 0x24, 1, 0x00, 0x01, 73, 0, 3, 1, 2, 3,
    /* Speaker: Input Terminal 1 (USB Streaming, 2 canais L+R) */
    12, 0x24, 2, 1, 0x01, 0x01, 0, 2, 0x03, 0x00, 0, 0,
    /* Speaker: Feature Unit 2 (master=mute, L/R=volume) */
    10, 0x24, 6, 2, 1, 1, 0x01, 0x02, 0x02, 0,
    /* Speaker: Output Terminal 3 */
    9, 0x24, 3, 3, 0x01, 0x03, 0, 2, 0,
    /* Mic/Gravação: Input Terminal 4 (Microphone, 2 canais L+R) */
    12, 0x24, 2, 4, 0x01, 0x02, 0, 2, 0x03, 0x00, 0, 0,
    /* Mic/Gravação: Feature Unit 5 (master=mute, L/R=volume) */
    10, 0x24, 6, 5, 4, 1, 0x01, 0x02, 0x02, 0,
    /* Mic/Gravação: Output Terminal 6 (USB Streaming) */
    9, 0x24, 3, 6, 0x01, 0x01, 0, 5, 0,

    /* Interface 1: AudioStreaming OUT / Speaker (52 B, EP3 OUT isócrono) */
    9, 4, 1, 0, 0, 1, 2, 0, 0,
    9, 4, 1, 1, 1, 1, 2, 0, 0,
    7, 0x24, 1, 1, 1, 0x01, 0x00,
    11, 0x24, 2, 1, 2, 2, 16, 1, 0x44, 0xAC, 0x00,
    9, 5, 0x03, 0x09, 0xC0, 0x00, 1, 0, 0,
    7, 0x25, 1, 0x00, 0x00, 0x00, 0x00,

    /* Interface 2: AudioStreaming IN / Gravação (52 B, EP3 IN isócrono) */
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

static const uint8_t STR0[4] = { 4, 3, 0x09, 0x04 };
static const uint8_t STR1[]  = {
    44, 3, 'G', 0, 'e', 0, 'r', 0, 'b', 0, 'i', 0, 'l', 0, 'H', 0, 'a', 0, 'm', 0, 's', 0, 't', 0,
           'e', 0, 'r', 0, ' ', 0, 'R', 0, 'e', 0, 'c', 0, 'o', 0, 'r', 0, 'd', 0, 's', 0
};
static const uint8_t STR2[]  = {
    20, 3, 'T', 0, 'a', 0, 'n', 0, 'k', 0, '-', 0, 'G', 0, ' ', 0, 'F', 0, 'X', 0
};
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

/* ------------------------------------------------------------------ acesso aos registradores SIE */
static void sie_wr(uint32_t r, uint32_t v)
{
    uint32_t n = 20000u;
    if (!fm1_usb_sie_on()) return;
    fm1_usb_sie_wr_start(r, v);
    while (!fm1_usb_sie_done() && --n) { }
    if (n) {
        tg_usb.timeouts = 0;
    } else if (++tg_usb.timeouts > 50u) {
        tg_usb.up = 0;
    }
}

static uint32_t sie_rd(uint32_t r)
{
    uint32_t n = 20000u;
    if (!fm1_usb_sie_on()) return 0;
    fm1_usb_sie_rd_start(r);
    while (!fm1_usb_sie_done()) {
        if (!--n) {
            if (++tg_usb.timeouts > 50u) tg_usb.up = 0;
            return 0;
        }
    }
    tg_usb.timeouts = 0;
    return fm1_usb_sie_data();
}

/* ------------------------------------------------------------------ configuração de endpoints */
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
    sie_wr(S_RXCSR2, RXCSR2_ISO);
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
    sie_wr(S_TXCSR2, TXCSR2_ISO);
    sie_wr(S_INTRTX1E, sie_rd(S_INTRTX1E) | (1u << UAC_EP));
    fm1_usb_ep_enable(1u << UAC_EP);
    tg_usb.uac_mic_alt = 1;
    ep_uac_tx();                                        /* envia primeiro pacote de silêncio (176 B) */
}

static void ep_mic_stop(void)
{
    tg_usb.uac_mic_alt = 0;
    usb_mic_w = 0;
    usb_mic_r = 0;
    sie_wr(S_INTRTX1E, sie_rd(S_INTRTX1E) & ~(1u << UAC_EP));
}

/* ------------------------------------------------------------------ endpoint 0 (controle) */
static void e0_chunk(void)
{
    uint32_t n = tg_usb.e0_left > 64u ? 64u : tg_usb.e0_left;
    uint32_t i;
    int last;

    for (i = 0; i < n; i++) ep0buf[i] = tg_usb.e0_src[i];
    tg_dc_flushinv(ep0buf, 64);
    fm1_usb_ep0_send(ep0buf, n);

    tg_usb.e0_src += n;
    tg_usb.e0_left = (uint16_t)(tg_usb.e0_left - n);
    last = (tg_usb.e0_left == 0) && !(n == 64u && tg_usb.e0_zlp);
    if (tg_usb.e0_left == 0 && n == 64u) tg_usb.e0_zlp = 0;

    sie_wr(S_INDEX, 0);
    sie_wr(S_CSR0, last ? (CSR0_TXPKTRDY | CSR0_DATAEND) : CSR0_TXPKTRDY);
    if (last) tg_usb.e0_tx = 0;
}

static void e0_send(const uint8_t *p, uint16_t len, uint16_t wlen)
{
    if (len > wlen) len = wlen;
    tg_usb.e0_src  = p;
    tg_usb.e0_left = len;
    tg_usb.e0_zlp  = (len < wlen) && (len % 64u == 0);
    tg_usb.e0_tx   = 1;
    sie_wr(S_INDEX, 0);
    sie_wr(S_CSR0, CSR0_CLR_RXPKTRDY);
    e0_chunk();
}

static void e0_apply_uac_set(void)
{
    uint8_t unit = tg_usb.e0_rx_unit;
    uint8_t cs   = tg_usb.e0_rx_cs;
    uint8_t ch   = tg_usb.e0_rx_ch;

    if (unit != UAC_UNIT_SPK && unit != UAC_UNIT_MIC) return;

    if (cs == UAC_CS_MUTE && tg_usb.e0_rx_len >= 1u) {
        uint8_t muted = ep0buf[0] ? 1u : 0u;
        if (unit == UAC_UNIT_SPK) tg_usb.spk_mute = muted;
        else                      tg_usb.mic_mute = muted;
    } else if (cs == UAC_CS_VOLUME && tg_usb.e0_rx_len >= 2u) {
        int16_t vol = (int16_t)((uint16_t)ep0buf[0] | ((uint16_t)ep0buf[1] << 8));
        if (unit == UAC_UNIT_SPK) {
            if (ch == 0u || ch == 1u || ch == 0xFFu) tg_usb.spk_vol_l = vol;
            if (ch == 0u || ch == 2u || ch == 0xFFu) tg_usb.spk_vol_r = vol;
        } else {
            if (ch == 0u || ch == 1u || ch == 0xFFu) tg_usb.mic_vol_l = vol;
            if (ch == 0u || ch == 2u || ch == 0xFFu) tg_usb.mic_vol_r = vol;
        }
    }
    uac_recalc_gains();
}

/* Trata requisições UAC 1.0 na interface 0 (AudioControl: mute e volume). */
static enum ep0_result ep0_handle_uac_if(const uint8_t s[8],
                                         uint16_t wvalue,
                                         uint16_t windex,
                                         uint16_t wlength)
{
    uint8_t unit = (uint8_t)(windex >> 8);
    uint8_t cs   = (uint8_t)(wvalue >> 8);
    uint8_t ch   = (uint8_t)(wvalue & 0xFFu);

    if ((unit != UAC_UNIT_SPK && unit != UAC_UNIT_MIC) ||
        (cs != UAC_CS_MUTE && cs != UAC_CS_VOLUME)) {
        return EP0_STALL;
    }

    if (s[0] == 0x21u) {                                /* SET_CUR */
        if (s[1] != UAC_SET_CUR || wlength > 4u) return EP0_STALL;
        if (!wlength) return EP0_ACK;
        tg_usb.e0_rx      = 1u;
        tg_usb.e0_rx_unit = unit;
        tg_usb.e0_rx_cs   = cs;
        tg_usb.e0_rx_ch   = ch;
        tg_usb.e0_rx_len  = (uint8_t)wlength;
        sie_wr(S_INDEX, 0);
        sie_wr(S_CSR0, CSR0_CLR_RXPKTRDY);
        return EP0_HANDLED;
    }

    /* GET_CUR / GET_MIN / GET_MAX / GET_RES */
    if (cs == UAC_CS_MUTE) {
        if (s[1] != UAC_GET_CUR) return EP0_STALL;
        tg_usb.e0_reply[0] = (unit == UAC_UNIT_SPK) ? tg_usb.spk_mute : tg_usb.mic_mute;
        e0_send(tg_usb.e0_reply, 1u, wlength);
        return EP0_HANDLED;
    }

    {
        int16_t v;
        switch (s[1]) {
        case UAC_GET_CUR:
            if (unit == UAC_UNIT_SPK) v = (ch == 2u) ? tg_usb.spk_vol_r : tg_usb.spk_vol_l;
            else                      v = (ch == 2u) ? tg_usb.mic_vol_r : tg_usb.mic_vol_l;
            break;
        case UAC_GET_MIN: v = -15360; break;            /* -60 dB em 1/256 dB */
        case UAC_GET_MAX: v = 0;      break;            /* 0 dB */
        case UAC_GET_RES: v = 256;    break;            /* passo de 1 dB */
        default: return EP0_STALL;
        }
        tg_usb.e0_reply[0] = (uint8_t)((uint16_t)v & 0xFFu);
        tg_usb.e0_reply[1] = (uint8_t)((uint16_t)v >> 8);
        e0_send(tg_usb.e0_reply, 2u, wlength);
        return EP0_HANDLED;
    }
}

/* Trata requisições UAC 1.0 de endpoint (frequência fixa em 44100 Hz). */
static enum ep0_result ep0_handle_uac_ep(const uint8_t s[8], uint16_t wlength)
{
    if (s[0] == 0xA2u && s[1] == UAC_GET_CUR) {
        tg_usb.e0_reply[0] = 0x44u;                     /* 44100 = 0x00AC44 em little-endian */
        tg_usb.e0_reply[1] = 0xACu;
        tg_usb.e0_reply[2] = 0x00u;
        e0_send(tg_usb.e0_reply, 3u, wlength);
        return EP0_HANDLED;
    }
    if (s[0] == 0x22u && s[1] == UAC_SET_CUR) {         /* aceita e ignora (taxa fixa) */
        if (!wlength) return EP0_ACK;
        tg_usb.e0_rx      = 1u;
        tg_usb.e0_rx_unit = 0xFFu;
        tg_usb.e0_rx_cs   = 0u;
        tg_usb.e0_rx_ch   = 0u;
        tg_usb.e0_rx_len  = (uint8_t)(wlength > 4u ? 4u : wlength);
        sie_wr(S_INDEX, 0);
        sie_wr(S_CSR0, CSR0_CLR_RXPKTRDY);
        return EP0_HANDLED;
    }
    return EP0_STALL;
}

/* Trata requisições USB padrão (enumeração, interfaces e CLEAR_FEATURE). */
static enum ep0_result ep0_handle_std(const uint8_t s[8],
                                      uint16_t wvalue,
                                      uint16_t windex,
                                      uint16_t wlength)
{
    static const uint8_t zero2[2];
    uint32_t req = ((uint32_t)s[0] << 8) | s[1];

    switch (req) {
    case USB_REQ_SET_ADDRESS:
        tg_usb.pend_addr     = s[2] & 0x7Fu;
        tg_usb.has_pend_addr = 1;
        return EP0_ACK;

    case USB_REQ_GET_DESCRIPTOR: {
        const uint8_t *d;
        uint16_t l;
        if (!get_desc(wvalue, &d, &l)) return EP0_STALL;
        if (!wlength) return EP0_ACK;
        e0_send(d, l, wlength);
        return EP0_HANDLED;
    }

    case USB_REQ_SET_CONFIGURATION:
        if (s[2] > 1u) return EP0_STALL;
        tg_usb.config = s[2];
        if (tg_usb.config == 1u) {
            ep_midi_config();
        } else {
            ep_spk_stop();
            ep_mic_stop();
            sie_wr(S_INTRRX1E, 0);
            sie_wr(S_INTRTX1E, 0x01);
        }
        return EP0_ACK;

    case USB_REQ_GET_CONFIGURATION:
        e0_send(&tg_usb.config, 1, wlength);
        return EP0_HANDLED;

    case USB_REQ_GET_STATUS_DEV:
    case USB_REQ_GET_STATUS_IF:
    case USB_REQ_GET_STATUS_EP:
        e0_send(zero2, 2, wlength);
        return EP0_HANDLED;

    case USB_REQ_SET_INTERFACE:
        if (windex == 0u || windex == 3u) {
            return (wvalue == 0u) ? EP0_ACK : EP0_STALL;
        }
        if (windex == 1u) {                             /* Speaker OUT */
            if (wvalue == 0u) { ep_spk_stop();  return EP0_ACK; }
            if (wvalue == 1u) { ep_spk_start(); return EP0_ACK; }
            return EP0_STALL;
        }
        if (windex == 2u) {                             /* Mic/Gravação IN */
            if (wvalue == 0u) { ep_mic_stop();  return EP0_ACK; }
            if (wvalue == 1u) { ep_mic_start(); return EP0_ACK; }
            return EP0_STALL;
        }
        return EP0_STALL;

    case USB_REQ_GET_INTERFACE:
        if (windex == 1u) { e0_send(&tg_usb.uac_spk_alt, 1, wlength); return EP0_HANDLED; }
        if (windex == 2u) { e0_send(&tg_usb.uac_mic_alt, 1, wlength); return EP0_HANDLED; }
        if (windex == 0u || windex == 3u) { e0_send(zero2, 1, wlength); return EP0_HANDLED; }
        return EP0_STALL;

    case USB_REQ_CLEAR_FEATURE_EP: {
        uint32_t ep = s[4] & 0x0Fu;
        if (wvalue != 0 || (ep != 0u && ep != MIDI_EP && ep != UAC_EP)) {
            return EP0_STALL;
        }
        if (ep) {
            sie_wr(S_INDEX, ep);
            if (s[4] & 0x80u) sie_wr(S_TXCSR1, TXCSR1_CLR_TOGGLE);
            else              sie_wr(S_RXCSR1, RXCSR1_CLR_TOGGLE);
        }
        return EP0_ACK;
    }

    default:
        return EP0_STALL;
    }
}

static void ep0_service(void)
{
    uint32_t csr, i;
    uint16_t wvalue, windex, wlength;
    uint8_t s[8];
    enum ep0_result res;

    if (tg_usb.has_pend_addr) {
        sie_wr(S_FADDR, tg_usb.pend_addr);
        tg_usb.has_pend_addr = 0;
    }

    sie_wr(S_INDEX, 0);
    csr = sie_rd(S_CSR0);

    if (csr & CSR0_SENTSTALL) {
        sie_wr(S_CSR0, 0);
        tg_usb.e0_tx = 0;
        tg_usb.e0_rx = 0;
        return;
    }
    if (csr & CSR0_SETUPEND) {                          /* host abortou a transferência */
        sie_wr(S_CSR0, CSR0_CLR_SETUPEND);
        tg_usb.e0_tx = 0;
        tg_usb.e0_rx = 0;
    }
    if (tg_usb.e0_tx) {
        if (!(csr & CSR0_TXPKTRDY)) e0_chunk();
        return;
    }
    if (tg_usb.e0_rx) {
        if (!(csr & CSR0_RXPKTRDY)) return;
        fm1_usb_rx_sync();
        tg_dc_flushinv(ep0buf, 64);
        e0_apply_uac_set();
        tg_usb.e0_rx = 0;
        sie_wr(S_INDEX, 0);
        sie_wr(S_CSR0, CSR0_CLR_RXPKTRDY | CSR0_DATAEND);
        return;
    }
    if (!(csr & CSR0_RXPKTRDY)) return;

    fm1_usb_rx_sync();
    tg_dc_flushinv(ep0buf, 64);
    for (i = 0; i < 8u; i++) s[i] = ep0buf[i];

    tg_usb.setups++;
    wvalue  = (uint16_t)(s[2] | (s[3] << 8));
    windex  = (uint16_t)(s[4] | (s[5] << 8));
    wlength = (uint16_t)(s[6] | (s[7] << 8));

    if ((s[0] == 0xA1u || s[0] == 0x21u) && (windex & 0xFFu) == 0u) {
        res = ep0_handle_uac_if(s, wvalue, windex, wlength);
    } else if ((s[0] == 0xA2u || s[0] == 0x22u) && (wvalue >> 8) == 1u) {
        res = ep0_handle_uac_ep(s, wlength);
    } else {
        res = ep0_handle_std(s, wvalue, windex, wlength);
    }

    if (res == EP0_ACK) {
        sie_wr(S_INDEX, 0);
        sie_wr(S_CSR0, CSR0_CLR_RXPKTRDY | CSR0_DATAEND);
    } else if (res == EP0_STALL) {
        sie_wr(S_INDEX, 0);
        sie_wr(S_CSR0, CSR0_CLR_RXPKTRDY | CSR0_SENDSTALL);
    }
}

/* ------------------------------------------------------------------ transferência de áudio USB */
/* Recebe áudio vindo do PC (Speaker OUT) e empilha no ring buffer usb_spk_buf. */
static void ep_uac_rx(void)
{
    uint32_t csr, n, frames, i;
    if (!tg_usb.uac_spk_alt) return;

    sie_wr(S_INDEX, UAC_EP);
    csr = sie_rd(S_RXCSR1) | (sie_rd(S_RXCSR2) << 8);
    if (!(csr & RXCSR1_RXPKTRDY)) {
        tg_usb.uac_rx_pend = 0;
        return;
    }

    n = sie_rd(S_RXCOUNT1) | (sie_rd(S_RXCOUNT2) << 8);
    if (n > 192u) n = 192u;
    fm1_usb_rx_sync();
    tg_dc_flushinv(ep3rx, 256);

    frames = n >> 2;
    for (i = 0; i < frames; i++) {
        uint32_t w = usb_spk_w;
        uint32_t o = i * 4u;
        int16_t l = (int16_t)((uint16_t)ep3rx[o]      | ((uint16_t)ep3rx[o + 1u] << 8));
        int16_t r = (int16_t)((uint16_t)ep3rx[o + 2u] | ((uint16_t)ep3rx[o + 3u] << 8));
        if (w - usb_spk_r >= USB_SPK_FRAMES) {
            usb_spk_r++;                                /* descarta amostra mais antiga p/ limitar latência */
        }
        {
            uint32_t idx = (w & USB_SPK_MASK) * 2u;
            usb_spk_buf[idx]      = l;
            usb_spk_buf[idx + 1u] = r;
        }
        RING_PUBLISH();
        usb_spk_w = w + 1u;
    }

    tg_usb.uac_rx_pend = 0;
    tg_usb.uac_rx_pkts++;
    csr = (csr & ~RXCSR_CLR_MASK) | RXCSR1_FLUSH_FIFO;
    sie_wr(S_RXCSR1, csr & 0xFFu);
    sie_wr(S_RXCSR2, (csr >> 8) | RXCSR2_ISO);          /* mantém bit isócrono ligado */
}

/* Envia áudio da pedaleira para o PC (Mic/Gravação IN) a ~44,1 quadros por ms. */
static void ep_uac_tx(void)
{
    uint32_t csr, nf, fill, i;
    if (!tg_usb.uac_mic_alt) return;

    sie_wr(S_INDEX, UAC_EP);
    csr = sie_rd(S_TXCSR1);
    if (csr & (TXCSR1_INCOMP_TX | TXCSR1_UNDERRUN)) {
        sie_wr(S_TXCSR2, TXCSR2_ISO);
        sie_wr(S_TXCSR1, csr & ~(TXCSR1_INCOMP_TX | TXCSR1_UNDERRUN));
        csr = sie_rd(S_TXCSR1);
    }
    if (csr & TXCSR1_TXPKTRDY) return;                  /* pacote anterior ainda pendente */

    /* Cadência nominal 44,1 quadros/ms: nove pacotes de 44 + um de 45. */
    if (++tg_usb.uac_mic_frac >= 10u) {
        tg_usb.uac_mic_frac = 0;
        nf = 45u;
    } else {
        nf = 44u;
    }

    /* Compensação leve de desvio de clock entre o PC e o cristal da pedaleira. */
    fill = usb_mic_w - usb_mic_r;
    if (fill > 320u && nf < 45u) {
        nf = 45u;
    } else if (fill < 128u && fill > 0u && nf > 43u) {
        nf = 43u;
    }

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
    sie_wr(S_TXCSR2, TXCSR2_ISO);
    sie_wr(S_TXCSR1, TXCSR1_TXPKTRDY);
    tg_usb.uac_tx_pkts++;
}

static void usb_audio_push_mic(s32 outL, s32 outR)
{
    uint32_t w, idx;
    s32 l, r;
    if (!tg_usb.uac_mic_alt) return;

    l = mq12(outL, (s32)tg_usb.mic_gain_l);
    r = mq12(outR, (s32)tg_usb.mic_gain_r);
    w = usb_mic_w;
    if (w - usb_mic_r >= USB_MIC_FRAMES) usb_mic_r++;
    idx = (w & USB_MIC_MASK) * 2u;
    usb_mic_buf[idx]      = (int16_t)clamp_s(l, 32767);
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

    /* Aguarda pré-carregamento (256 quadros, ~5,8 ms) antes de começar a tocar. */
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

    r   = usb_spk_r;
    idx = (r & USB_SPK_MASK) * 2u;
    l   = usb_spk_buf[idx];
    ri  = usb_spk_buf[idx + 1u];
    r++;

    /* Se o buffer encher demais (> 640 quadros), faz média de 2 amostras p/ recuperar atraso. */
    if (fill > 640u) {
        uint32_t idx2 = (r & USB_SPK_MASK) * 2u;
        l  = (l + usb_spk_buf[idx2]) >> 1;
        ri = (ri + usb_spk_buf[idx2 + 1u]) >> 1;
        r++;
    }
    usb_spk_r = r;
    *pcL = mq12(l,  (s32)tg_usb.spk_gain_l);
    *pcR = mq12(ri, (s32)tg_usb.spk_gain_r);
}

/* ------------------------------------------------------------------ USB-MIDI e comandos SysEx */
/* Resposta ao pedido de identidade no formato de fábrica:
 * 34 bytes (cabeçalho 00 59 11 1B 00 00 + nome de 27 bytes + ~soma) empacotados em 7 bits. */
static const char TG_ID_NAME[] = "TGFX-BASE-0.2 R";     /* seguido da causa do reset em hex */

static void ident_reply(void)
{
    uint8_t d[34], m[41];
    uint32_t i, acc = 0, nb = 0, k = 1, sum = 0;

    d[0] = 0x00; d[1] = 0x59; d[2] = 0x11; d[3] = 0x1B; d[4] = 0; d[5] = 0;
    for (i = 0; i < 27u; i++) {
        d[6u + i] = (i < sizeof TG_ID_NAME - 1u) ? (uint8_t)TG_ID_NAME[i] : 0;
    }
    {
        static const char HX[] = "0123456789ABCDEF";
        uint32_t rs = STAT[3] & 0xFFu;
        uint32_t at = sizeof TG_ID_NAME - 1u;
        d[6u + at] = (uint8_t)HX[rs >> 4];
        d[7u + at] = (uint8_t)HX[rs & 15u];
    }
    for (i = 0; i < 27u; i++) sum += d[6u + i];
    d[33] = (uint8_t)~sum;

    m[0] = 0xF0;
    for (i = 0; i < 34u; i++) {
        acc |= (uint32_t)d[i] << nb;
        nb += 8u;
        while (nb >= 7u) {
            m[k++] = (uint8_t)(acc & 0x7Fu);
            acc >>= 7;
            nb -= 7u;
        }
    }
    if (nb) m[k++] = (uint8_t)(acc & 0x7Fu);
    m[k++] = 0xF7;

    midi_out_sysex(m, k);
    tg_usb.idents++;
}

static void sysex_byte(uint8_t b)
{
    static const uint8_t UBOOT_KEY[6] = { 0xF0, 0x22, 0x24, 0x35, 0x7D, 0xF7 };
    static const uint8_t IDENT_Q[10]  = { 0xF0, 0x00, 0x32, 0x45, 0x00, 0x00, 0x00, 0x40, 0x7F, 0xF7 };

    if (b >= 0xF8u) return;                             /* ignora mensagens de tempo real */
    if ((b & 0x80u) && b != 0xF0u && b != 0xF7u) {
        tg_usb.sx_on = 0;
        return;
    }
    if (b == 0xF0u) {
        tg_usb.sx_on  = 1;
        tg_usb.sx_len = 0;
    }
    if (!tg_usb.sx_on) return;

    if (tg_usb.sx_len < sizeof tg_usb.sysex) {
        tg_usb.sysex[tg_usb.sx_len++] = b;
    }
    if (b == 0xF7u) {
        uint32_t i;
        uint32_t is_uboot = (tg_usb.sx_len == 6u);
        uint32_t is_ident = (tg_usb.sx_len == 10u);
        for (i = 0; is_uboot && i < 6u;  i++) is_uboot = (tg_usb.sysex[i] == UBOOT_KEY[i]);
        for (i = 0; is_ident && i < 10u; i++) is_ident = (tg_usb.sysex[i] == IDENT_Q[i]);
        if (is_uboot)      tg_usb.uboot_req = 1;
        else if (is_ident) ident_reply();
        else if (tg_usb.sx_len >= 6u
                 && tg_usb.sx_len <= SX_MAX
                 && tg_usb.sysex[0] == 0xF0u
                 && tg_usb.sysex[1] == 0x7Du
                 && tg_usb.sysex[2] == 0x54u
                 && tg_usb.sysex[3] == 0x47u
                 && (tg_usb.app_sx_w - tg_usb.app_sx_r) < SXQ) {
            uint32_t slot = tg_usb.app_sx_w % SXQ;
            for (i = 0; i < tg_usb.sx_len; i++) {
                tg_usb.app_sx_q[slot][i] = tg_usb.sysex[i];
            }
            tg_usb.app_sx_len[slot] = tg_usb.sx_len;
            RING_PUBLISH();
            tg_usb.app_sx_w++;
        }
        tg_usb.sx_on = 0;
    }
}

static int app_sx_pop(uint8_t *dst, uint32_t *len_out)
{
    uint32_t i, slot, n;
    if (tg_usb.app_sx_r == tg_usb.app_sx_w) {
        return 0;
    }
    slot = tg_usb.app_sx_r % SXQ;
    n = tg_usb.app_sx_len[slot];
    if (n > SX_MAX) n = SX_MAX;
    for (i = 0; i < n; i++) {
        dst[i] = tg_usb.app_sx_q[slot][i];
    }
    *len_out = n;
    RING_PUBLISH();
    tg_usb.app_sx_r++;
    return 1;
}

static void midi_in_event(uint32_t pkt)
{
    uint32_t cin = pkt & 15u;
    uint32_t st  = (pkt >> 8) & 0xFFu;

    if (cin >= 4u && cin <= 7u) {
        uint32_t k;
        uint32_t nb = (cin == 4u || cin == 7u) ? 3u : (cin == 6u ? 2u : 1u);
        for (k = 0; k < nb; k++) {
            sysex_byte((uint8_t)(pkt >> (8u * (k + 1u))));
        }
        return;
    }
    if (st >= 0x80u && st < 0xF8u) tg_usb.sx_on = 0;
    if (cin >= 8u && cin <= 0xEu && (st >> 4) == cin && mi_w - mi_r < MQ) {
        midi_in_q[mi_w % MQ] = pkt;                     /* notas / CCs guardados para uso futuro */
        RING_PUBLISH();
        mi_w++;
    }
}

static int midi_in_pop(uint32_t *pkt)
{
    if (mi_r == mi_w) return 0;
    *pkt = midi_in_q[mi_r % MQ];
    RING_PUBLISH();
    mi_r++;
    return 1;
}

static void ep_midi_rx(void)
{
    uint32_t csr, n, i;
    sie_wr(S_INDEX, MIDI_EP);
    csr = sie_rd(S_RXCSR1) | (sie_rd(S_RXCSR2) << 8);
    if (!(csr & RXCSR1_RXPKTRDY)) {
        tg_usb.rx_pend = 0;
        return;
    }
    n = sie_rd(S_RXCOUNT1) | (sie_rd(S_RXCOUNT2) << 8);
    if (n > 64u) n = 64u;
    fm1_usb_rx_sync();
    tg_dc_flushinv(ep4rx, 64);

    for (i = 0; i + 3u < n; i += 4u) {
        uint32_t pkt = (uint32_t)ep4rx[i]
                     | ((uint32_t)ep4rx[i + 1u] << 8)
                     | ((uint32_t)ep4rx[i + 2u] << 16)
                     | ((uint32_t)ep4rx[i + 3u] << 24);
        midi_in_event(pkt);
    }
    tg_usb.rx_pend = 0;
    tg_usb.rx_pkts++;
    csr = (csr & ~RXCSR_CLR_MASK) | RXCSR1_FLUSH_FIFO;
    sie_wr(S_RXCSR1, csr & 0xFFu);
    sie_wr(S_RXCSR2, csr >> 8);
}

static void ep_midi_tx(void)
{
    uint32_t csr, n = 0;
    if (mo_w == mo_r) return;

    sie_wr(S_INDEX, MIDI_EP);
    csr = sie_rd(S_TXCSR1);
    if (csr & TXCSR1_TXPKTRDY) return;                  /* pacote anterior ainda pendente */
    if (csr & TXCSR1_INCOMP_TX) sie_wr(S_TXCSR1, csr & ~TXCSR1_INCOMP_TX);

    while (mo_r != mo_w && n < 64u) {
        uint32_t pkt = midi_out_q[mo_r % MQ];
        ep4tx[n]      = (uint8_t)pkt;
        ep4tx[n + 1u] = (uint8_t)(pkt >> 8);
        ep4tx[n + 2u] = (uint8_t)(pkt >> 16);
        ep4tx[n + 3u] = (uint8_t)(pkt >> 24);
        n += 4u;
        mo_r++;
    }
    tg_dc_flushinv(ep4tx, 64);
    fm1_usb_ep4_send(ep4tx, n);
    sie_wr(S_TXCSR1, sie_rd(S_TXCSR1) | TXCSR1_TXPKTRDY);
    tg_usb.tx_pkts++;
}

/* ------------------------------------------------------------------ loop principal e ciclo de vida */
static void usb_poll(void)
{
    uint32_t sof, iu, it, ir;
    if (!tg_usb.up) return;

    sof = fm1_usb_sof_take();
    iu  = sie_rd(S_INTRUSB);
    it  = sie_rd(S_INTRTX1);
    ir  = sie_rd(S_INTRRX1);

    if (iu & INTRUSB_RESET) {                           /* reset do barramento USB */
        tg_usb.resets++;
        sie_wr(S_FADDR, 0);
        tg_usb.config        = 0;
        mi_r                 = 0;
        mi_w                 = 0;
        mo_r                 = mo_w;
        tg_usb.sx_on         = 0;
        tg_usb.e0_tx         = 0;
        tg_usb.e0_rx         = 0;
        tg_usb.has_pend_addr = 0;
        tg_usb.rx_pend       = 0;
        ep_spk_stop();
        ep_mic_stop();
        fm1_usb_ep0_buf(ep0buf);
        sie_wr(S_INTRUSBE, 0x07);
        sie_wr(S_INTRTX1E, 0x01);
        sie_wr(S_INTRRX1E, 0);
    }

    if (it & (1u << MIDI_EP)) tg_usb.tx_done++;
    if (it & 0x01u)           ep0_service();
    if (ir & (1u << MIDI_EP)) tg_usb.rx_pend = 1;
    if (tg_usb.rx_pend)       ep_midi_rx();

    if (tg_usb.config) {
        ep_midi_tx();
        if (tg_usb.uac_spk_alt && ((ir & (1u << UAC_EP)) || sof || tg_usb.uac_rx_pend)) {
            ep_uac_rx();
        }
        if (tg_usb.uac_mic_alt && ((it & (1u << UAC_EP)) || sof)) {
            ep_uac_tx();
        }
    }
}

static void usb_start(void)
{
    tg_usb.timeouts    = 0;
    tg_usb.spk_mute    = 0;
    tg_usb.mic_mute    = 0;
    tg_usb.spk_vol_l   = 0;
    tg_usb.spk_vol_r   = 0;
    tg_usb.mic_vol_l   = 0;
    tg_usb.mic_vol_r   = 0;
    tg_usb.spk_gain_l  = 4096u;
    tg_usb.spk_gain_r  = 4096u;
    tg_usb.mic_gain_l  = 4096u;
    tg_usb.mic_gain_r  = 4096u;
    tg_usb.uac_spk_alt = 0;
    tg_usb.uac_mic_alt = 0;
    tg_usb.uac_rx_pend = 0;
    tg_usb.e0_rx       = 0;
    usb_spk_w = 0; usb_spk_r = 0; usb_spk_primed = 0;
    usb_mic_w = 0; usb_mic_r = 0;
    mi_r = 0; mi_w = 0;

    fm1_usb_reset();                                    /* limpa estado deixado pela ROM / bootloader */
    delay_fed(600000u);                                 /* >= 25 ms em qualquer clock */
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
    tg_usb.up          = 0;
    tg_usb.uac_spk_alt = 0;
    tg_usb.uac_mic_alt = 0;
    fm1_usb_off();
}
