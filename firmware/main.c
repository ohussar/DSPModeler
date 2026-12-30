/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 GerbilHamster Records (plataforma, HAL e escape hatches após GHR AMBIENT 0.11);
 *                    tankg-fx-base contributors (motor de bancos)
 *
 * TANK-G FX BASE 0.2: motor bare-metal de efeitos por banco com boot silencioso
 * para a M-VAVE Tank-G v2.
 *
 *   - A + B: sobe de banco | C + D: desce de banco.
 *     Cada banco assume os 4 footswitches individuais (A..D), os 4 anéis RGB,
 *     352 KiB de RAM DSP exclusiva (ram_a + ram_b) e 2 KiB de state zerado.
 *
 *   - Escape hatches (executados antes de tudo, preservados do GHR AMBIENT 0.11):
 *       * footswitch A segurado ao ligar -> loader USB (motivo 1)
 *       * reset causado pelo watchdog    -> loader USB (motivo 2)
 *       * A + D segurados por 2 s        -> loader USB silencioso (motivo 4)
 *       * B + C segurados por 5 s        -> teste de travamento p/ provar watchdog
 *       * SysEx "soft key" via USB-MIDI  -> loader USB silencioso (motivo 6)
 *       * timeout de I2S (idle excessivo)-> loader USB (motivo 3)
 */
#include "tg_types.h"
#include "tg_hw.h"
#include "fx_api.h"

#define STAT FX_STAT

/* ------------------------------------------------------------------ snapshot de diagnóstico */
/* Endereços de registradores de clock, IO, USB e cache salvos em STAT[] no boot. */
static const u32 SNAP_REGS[24] = {
    0x16A00u, 0x16A04u, 0x16A08u, 0x16A0Cu,
    0x10000u, 0x10004u, 0x10008u, 0x1000Cu,
    0x10010u, 0x10014u, 0x119A0u, 0x40404u,
    0x4040Cu, 0x5101Cu, 0x51000u, 0x11800u,
    0x11804u, 0x1EEE008u, 0x1EEE00Cu, 0x10018u,
    0x1001Cu, 0x16A10u, 0x16A14u, 0x13E04u
};

static void snap_regs(u32 stat_offset)
{
    u32 i;
    for (i = 0; i < 24u; i++) {
        STAT[stat_offset + i] = R32(SNAP_REGS[i]);
    }
    STAT[stat_offset + 24u] = 0x5A5A0000u | stat_offset;
}

/* ------------------------------------------------------------------ temporizações (em blocos I2S) */
/* Cada meio-buffer ("half") tem 64 quadros estéreo a 44,1 kHz (~1,45 ms -> ~689 blocos/s). */
#define CAL_HALVES  40u         /* ~58 ms iniciais de calibração/silêncio */
#define HOLD_HALVES 413u        /* ~0,6 s para disparar on_hold() */
#define SHOW_HALVES 1034u       /* ~1,5 s exibindo valor de knob no display */
#define EXIT_HALVES 1378u       /* ~2,0 s segurando A + D para ir ao loader */
#define HANG_HALVES 3445u       /* ~5,0 s segurando B + C para testar watchdog */
#define COMBO_WAIT  24u         /* ~35 ms de confirmação para A+B ou C+D */
#define IDLE_MAX    20000000u   /* limite de espera sem interrupção/flag I2S */

/* Dígitos 0..9 no display de 7 segmentos. */
static const u8 DIG[10] = {
    0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
};

/* Mapeamento da posição lógica do knob (0..15) para o bit do LED no 74HC595. */
static const u8 SLOT_LIGHT[16] = {
    0, 3, 2, 6, 1, 5, 4, 7, 8, 12, 10, 14, 9, 13, 11, 15
};

/* ------------------------------------------------------------------ estado global do motor */
/* Reside no endereço fixo FX_STATE (0x01C3B000) e deve caber dentro de 4 KiB. */
struct engine_state {
    /* Contexto e memória exclusiva do efeito ativo */
    struct fx_ctx ctx;
    u8  slot_state[FX_STATE_SIZE];

    /* Áudio / DSP */
    s32 master_g;          /* ganho MASTER suavizado (Q12 << 8) */
    s32 wet_g;             /* crossfade dry/wet suavizado (Q12 << 8) */
    s32 peak_in;           /* pico absoluto de entrada visto desde o boot */
    s32 peak_out;          /* pico absoluto de saída visto desde o boot */
    u32 clips;             /* contador de amostras acima de +/-32767 */
    u32 clip_hold;         /* temporizador do ponto decimal de clip */

    /* Contagem de blocos I2S e saúde do link */
    u32 halves;            /* total de blocos processados */
    u32 rx_halves;         /* blocos que também trouxeram RX pronto */
    u32 wraps;             /* voltas do contador de 32 bits */
    u32 tx_only_streak;    /* blocos seguidos só com TX pronto */
    u32 rx_dead;           /* 1 se o lado RX parou de responder */

    /* Knobs e multiplexadores ADC (2x 4051) */
    s32 knob_filt[16];     /* filtro passa-baixa em Q4 (valor * 16) */
    u16 knob_val[16];      /* valor final 0..1023 */
    u16 knob_shown[16];    /* último valor exibido no display */
    u16 knob_last_ctrl[16];/* último valor entregue via knob_changed */
    u32 mux_ch;            /* canal atual 0..7 do par de 4051 */
    u32 adc_ok;            /* leituras válidas */
    u32 adc_timeout;       /* timeouts acumulados */
    u32 knob_seen_mask;    /* bitmask de knobs que já tiveram 1ª leitura */

    /* Footswitches, combos e escape hatches */
    u32 presses[4];        /* contagem de toques (telemetria) */
    u32 deb_cnt[4];        /* contador de debounce por botão */
    u32 on_halves[4];      /* blocos com cada banco ligado (telemetria) */
    u32 sw_mask;           /* estado estável dos 4 botões (bits 0..3) */
    u32 bank_switches;     /* total de trocas de banco */
    u32 exit_hold;         /* contador para A + D (2 s) */
    u32 hang_hold;         /* contador para B + C (5 s) */
    u32 ending;            /* 0 = rodando, 1 = A+D, 3 = SysEx soft key */
    u16 hold_cnt;          /* tempo segurando um único botão */
    u16 combo_cnt;         /* tempo segurando A+B ou C+D */
    u8  combo_latched;     /* 1 se já houve 2+ botões neste pressionamento */
    u8  combo_fired;       /* 1 se o combo atual já trocou de banco */
    u8  single_btn;        /* índice do botão único pressionado (0..3) */
    u8  hold_fired;        /* 1 se on_hold() já disparou neste toque */

    /* Telemetria de CPU (folga de iterações entre blocos I2S) */
    u32 idle_cal_sum;
    u32 spins_min;
    u32 spins_sum;
    u32 spins_n;
    u32 overruns;

    /* Painel 74HC595 (display 7-seg + LEDs dos knobs) */
    u32 show_timer;        /* >0 exibe dígito do knob mexido */
    u32 show_slot;         /* qual knob está sendo exibido */
    u8  show_has_knob;     /* mantém o LED do knob aceso durante popup */
    u32 shown_word;        /* última palavra de 29 bits gravada */
    u32 last_panel_half;   /* bloco da última escrita no 74HC595 */
    u32 chain_writes;      /* total de atualizações enviadas */
    u32 led_delay;         /* atraso calibrado do bit-bang do 74HC595 */

    /* Anéis RGB via SPI1 */
    u8  rgb_frame[NLED * 3];
    u32 spi_ok;            /* 1 se a calibração do SPI1 teve sucesso */
    u32 spi_busy;          /* 0 = livre, >0 = aguardando fim do DMA */
    u32 spi_sends;
    u32 spi_done;
    u32 spi_waits;         /* vezes que precisou forçar fim por timeout */
};

typedef char engine_state_fits[(sizeof(struct engine_state) < 4096u) ? 1 : -1];

/* ------------------------------------------------------------------ utilitários de baixo nível */
static void delay(u32 n)
{
    volatile u32 i;
    for (i = 0; i < n; i++) { }
}

static u8 p33_xfer(u8 byte)
{
    u32 timeout = 100000u;
    P33_DAT = byte;
    P33_CON |= 1u << 4;
    (void)P33_CON;
    while ((P33_CON & (1u << 1)) && --timeout) { }
    return (u8)P33_DAT;
}

static u8 p33_read(u32 addr)
{
    u8 val;
    P33_CON &= ~(1u << 8);
    P33_CON |= 1u;
    p33_xfer((u8)(0x80u | ((addr >> 8) & 3u)));
    p33_xfer((u8)addr);
    val = p33_xfer(0x5E);
    P33_CON &= ~((1u << 0) | (1u << 8));
    return val;
}

static void p33_op(u32 op, u32 addr, u8 data)
{
    P33_CON &= ~(1u << 8);
    P33_CON |= 1u;
    p33_xfer((u8)((op << 5) | ((addr >> 8) & 3u)));
    p33_xfer((u8)addr);
    p33_xfer(data);
    P33_CON &= ~((1u << 0) | (1u << 8));
}

static void wdt_feed(void)
{
    p33_op(P33_OP_SET, P3_WDT_CON, 0x40u);
}

static void wdt_arm(u8 timeout_code)
{
    p33_op(P33_OP_WRITE, P3_WDT_CON, 0u);
    p33_op(P33_OP_CLR,   P3_VLD_KEEP, (u8)~0x40u);
    p33_op(P33_OP_WRITE, P3_WDT_CON, (u8)((timeout_code & 0x0Fu) | 0x40u));
    p33_op(P33_OP_SET,   P3_WDT_CON, 0x10u);
}

static void delay_fed(u32 n)
{
    while (n > 20000u) {
        delay(20000u);
        wdt_feed();
        n -= 20000u;
    }
    delay(n);
    wdt_feed();
}

/* Grava a chave mágica na mailbox do bootloader e força reset para o USB loader. */
static void enter_loader(u32 why)
{
    static const char key[16] = "usb_update_mode";
    volatile u8 *mb = (volatile u8 *)BOOT_MAILBOX;
    u32 i;

    __asm__ volatile("cli");
    STAT[1] = why;
    STAT[63] = 0x600DF00Du;
    if (!(R32(0x1EEE240u) & 1u)) {
        R32(0x1EEE240u) = 0xE7u;
    }
    R32(0x1EEE348u) = 0;
    for (i = 0; i < 16u; i++) {
        mb[i] = (u8)key[i];
    }
    p33_op(P33_OP_SET, P3_PR_PWR, 0x10u);
    for (;;) { }
}

/* Driver USB Audio (UAC 1.0) + USB-MIDI incluído na mesma unidade de tradução.
 * Depende de delay_fed(), mq12(), clamp_s() e STAT[] já definidos acima. */
#include "tg_usb.c"

/* ------------------------------------------------------------------ GPIO, 74HC595, ADC e SPI1 */
static void pin_out(u32 port, u32 bit, u32 level)
{
    u32 mask = 1u << bit;
    if (level) PR(port, P_OUT) |= mask;
    else       PR(port, P_OUT) &= ~mask;
    PR(port, P_DIR) &= ~mask;
}

static void pin_in(u32 port, u32 bit, u32 pull_up, u32 digital_en)
{
    u32 mask = 1u << bit;
    PR(port, P_DIR) |= mask;
    PR(port, P_PD)  &= ~mask;
    if (pull_up)    PR(port, P_PU)  |= mask;
    else            PR(port, P_PU)  &= ~mask;
    if (digital_en) PR(port, P_DIE) |= mask;
    else            PR(port, P_DIE) &= ~mask;
}

/* Envia uma palavra de 29 bits (MSB primeiro) por bit-bang ao 74HC595.
 * Na placa, SER é ativo em 0 (nível baixo acende o LED/segmento). */
static void led_write(u32 word, u32 dl)
{
    int bit;
    PR(PA, P_OUT) &= ~LED_BIT_RCLK;
    delay(dl);
    for (bit = 28; bit >= 0; bit--) {
        PR(PA, P_OUT) &= ~LED_BIT_SRCLK;
        delay(dl);
        if (word & (1u << bit)) PR(PA, P_OUT) &= ~LED_BIT_SER;
        else                    PR(PA, P_OUT) |=  LED_BIT_SER;
        delay(dl);
        PR(PA, P_OUT) |= LED_BIT_SRCLK;
        delay(dl);
    }
    delay(dl);
    PR(PA, P_OUT) |= LED_BIT_RCLK;
}

/* Lê uma amostra de 10 bits (0..1023) do canal ADC indicado; devolve -1 em timeout. */
static s32 adc_read(u32 ch)
{
    u32 t, val;
    ADC_CON = 0;
    if (WLA_CON0 & (1u << 14)) {
        WLA_CON0 &= ~(1u << 14);
    }
    ADC_CON = 0xF04Eu | ((ch & 0xFu) << 8);
    ADC_CON |= 0x10u;
    ADC_CON |= 0x40u;
    for (t = 0; t < 200000u; t++) {
        if (ADC_CON & 0x80u) break;
    }
    val = ADC_RES & 0x3FFu;
    ADC_CON = 0x40u;
    ADC_CON = 0;
    return (t == 200000u) ? -1 : (s32)val;
}

/* Codifica 12 LEDs RGB (ordem GRB exigida pela fita) no buffer SPI1 em FX_RBUF.
 * Os primeiros 36 bytes em zero garantem o pulso de reset do protocolo WS2812. */
static void ring_encode(const u8 *rgb)
{
    u32 i, c, b;
    for (i = 0; i < 36u; i++) {
        FX_RBUF[i] = 0;
    }
    for (i = 0; i < NLED; i++) {
        u32 grb[3];
        grb[0] = rgb[i * 3u + 1u];   /* G */
        grb[1] = rgb[i * 3u + 0u];   /* R */
        grb[2] = rgb[i * 3u + 2u];   /* B */
        for (c = 0; c < 3u; c++) {
            for (b = 0; b < 8u; b++) {
                u8 sym = (grb[c] & (0x80u >> b)) ? 0x7Eu : 0x60u;
                FX_RBUF[36u + i * 24u + c * 8u + b] = sym;
            }
        }
    }
}

static void set_ring(u8 *rgb, u32 ring, u32 r, u32 g, u32 b)
{
    u32 i;
    for (i = ring * 3u; i < ring * 3u + 3u; i++) {
        rgb[i * 3u + 0u] = (u8)r;
        rgb[i * 3u + 1u] = (u8)g;
        rgb[i * 3u + 2u] = (u8)b;
    }
}

static void ring_send_wait(const u8 *rgb)
{
    u32 spin = 0;
    ring_encode(rgb);
    S_CON |= S_PCLR;
    S_ADR = (u32)FX_RBUF;
    S_CNT = RLEN;
    while (!(S_CON & S_PND) && ++spin < 20000000u) { }
}

/* Consome flags pendentes do I2S; retorna 1 se TX concluiu um meio-buffer. */
static u32 i2s_poll(void)
{
    u8 p = CON2;
    u32 tx_done = 0;
    if (p & ALNK_TX_PND) { CON2 |= ALNK_TX_CLR; tx_done = 1; }
    if (p & ALNK_RX_PND) { CON2 |= ALNK_RX_CLR; }
    return tx_done;
}

/* Mede quantos blocos I2S cabem em ZREP envios de zeros via SPI1 com divisor baud. */
static u32 spi_time(u32 baud)
{
    u32 k, halves = 0, spin = 0;
    S_BAUD = baud;
    for (k = 0; k < ZREP; k++) {
        S_CON |= S_PCLR;
        S_ADR = (u32)FX_ZBUF;
        S_CNT = ZLEN;
        while (!(S_CON & S_PND)) {
            halves += i2s_poll();
            if ((++spin & 0xFFFFu) == 0u) wdt_feed();
            if (halves > 3000u || spin > 400000000u) return 0;
        }
    }
    return halves ? halves : 1u;
}

/* ------------------------------------------------------------------ inicialização e calibração */
static void hw_init(void)
{
    u32 i;

    /* 74HC595: limpa todos os LEDs e display antes de habilitar saída (OE_N = 0). */
    pin_out(PA, 0, 1);   /* RCLK  */
    pin_out(PA, 1, 1);   /* OE_N (1 = desligado) */
    pin_out(PA, 2, 1);   /* SRCLK */
    pin_out(PA, 3, 1);   /* SER   */
    led_write(0, 200u);
    PR(PA, P_OUT) &= ~LED_BIT_OE_N;

    /* Seletores dos 2 multiplexadores 4051 (S0..S2 = PC6..PC8) e entradas ADC (PB1, PC9). */
    pin_out(PC, 6, 0);
    pin_out(PC, 7, 0);
    pin_out(PC, 8, 0);
    pin_in(PB, 1, 0, 0);
    pin_in(PC, 9, 0, 0);

    /* Footswitches A (PA10), D (PH6), C (PH8) e B (PH9) com pull-up interno. */
    pin_in(PA, 10, 1, 1);
    pin_in(PH, 6, 1, 1);
    pin_in(PH, 8, 1, 1);
    pin_in(PH, 9, 1, 1);

    /* Mantém codec e anéis RGB desligados durante a subida do I2S. */
    pin_out(PC, 0, 0);
    pin_out(PC, 10, 0);
    pin_out(PA, 9, 0);
    delay_fed(100000u);

    /* Configura ALNK0 (I2S estéreo 44,1 kHz, 24 bits) e DMA ping-pong TX/RX. */
    CON0 = 0;
    CON1 = 0;
    CON2 = 0;
    CON3 = 0;
    IOMAP_CON5 = (IOMAP_CON5 & ~0xC0u) | 0x40u;
    CON3 |= 3u;
    pin_out(PA, 4, 1);                  /* MCLK */
    CON0 |= 0x100u;
    pin_out(PA, 6, 1);                  /* LRCK */
    pin_out(PA, 5, 1);                  /* SCLK */
    CON0 |= 0x80u;
    CON0 &= ~0x40u;
    ALEN = HALF;
    CON0 &= ~0x400u;
    CON0 &= ~0x200u;
    CLK_CON2 &= 0xFFFFF0FFu;
    CON3 &= ~0x1Cu;
    CON3 = (u8)((CON3 & 0x1Fu) | 0x80u);

    for (i = 0; i < 2u * HALF; i++) {
        FX_TXB[i] = 0;
        FX_RXB[i] = 0;
    }

    /* Canal 0 = TX (PA7 SDOUT), canal 1 = RX (PA8 SDIN com pull-up). */
    CON1 |= 1u << 0;
    CON1 |= 1u << 2;
    ADR0 = (u32)FX_TXB;
    pin_out(PA, 7, 1);
    CON1 &= ~(1u << 3);
    CON1 |= 1u << 4;
    CON1 |= 1u << 6;
    ADR1 = (u32)FX_RXB;
    PR(PA, P_DIR) |= 1u << 8;
    PR(PA, P_PD)  &= ~(1u << 8);
    PR(PA, P_PU)  |= 1u << 8;
    PR(PA, P_DIE) |= 1u << 8;
    CON1 |= 1u << 7;
    CON0 |= 0x800u;                     /* habilita ALNK0 */

    delay_fed(100000u);
    pin_out(PA, 9, 1);                  /* habilita estágio de áudio */
    pin_out(PC, 0, 1);
}

static void hw_calibrate(struct engine_state *eng)
{
    u32 i, mh, baud = 6u, mh2 = 0;

    /* 1. Calibra o baud rate do SPI1 usando o ritmo real do I2S como referência. */
    for (i = 0; i < ZLEN; i++) {
        FX_ZBUF[i] = 0;
    }
    IOMAP_CON1 |= 0x10u;
    S_CON = 0x4021u;
    mh = spi_time(99u);
    eng->spi_ok = (mh != 0u);
    if (eng->spi_ok) {
        u32 bp1 = (2u * 1355u + mh) / (2u * mh);
        if (bp1 < 1u)   bp1 = 1u;
        if (bp1 > 256u) bp1 = 256u;
        baud = bp1 - 1u;
        mh2 = spi_time(baud);
    }
    S_BAUD = baud;
    STAT[8]  = mh;
    STAT[9]  = eng->spi_ok;
    STAT[10] = baud;
    STAT[11] = mh2;

    /* 2. Calibra o atraso do bit-bang do 74HC595 em função da velocidade efetiva da CPU. */
    {
        u32 h = 0, n = 0, spin = 0;
        while (!i2s_poll() && ++spin < 50000000u) { }
        while (h < 16u && n < 10000000u) {
            delay(64u);
            n++;
            h += i2s_poll();
            if ((n & 1023u) == 0u) wdt_feed();
        }
        STAT[14] = n;
        eng->led_delay = (n * 96u + 23219u) / 23220u;
        if (eng->led_delay < 2u)   eng->led_delay = 2u;
        if (eng->led_delay > 400u) eng->led_delay = 400u;
        STAT[33] = eng->led_delay;
    }

    /* 3. Animação silenciosa inicial: varre os 4 anéis RGB em branco suave. */
    if (eng->spi_ok) {
        u32 r;
        for (r = 0; r < 5u; r++) {
            for (i = 0; i < NLED * 3u; i++) eng->rgb_frame[i] = 0;
            if (r < 4u) set_ring(eng->rgb_frame, r, 40u, 40u, 40u);
            ring_send_wait(eng->rgb_frame);
            delay_fed(400000u);
        }
    }
}

/* ------------------------------------------------------------------ motor de bancos */
static u16 active_ui_mask(const struct fx_bank *bk)
{
    u16 mask = bk->knobs;
    if (bk->use_master) {
        mask |= (u16)KNOB_BIT(KNOB_MASTER);
    }
    return mask;
}

static void bank_activate(struct engine_state *eng, u32 new_bank, u32 engage)
{
    struct fx_ctx *ctx = &eng->ctx;
    const struct fx_bank *bk = &FX_BANKS[new_bank];
    u32 i, c;

    /* Zera apenas o state pequeno (2 KiB); ram_a/ram_b ficam a cargo do init() do efeito. */
    mem_zero(eng->slot_state, FX_STATE_SIZE);
    ctx->state        = eng->slot_state;
    ctx->ram_a        = (void *)FX_MEM_MAIN_ADDR;
    ctx->ram_b        = (void *)FX_MEM_AUX_ADDR;
    ctx->knob         = eng->knob_val;
    ctx->knob_changed = bk->knobs;
    ctx->bank         = (u8)new_bank;
    ctx->bypassed     = engage ? 0u : 1u;

    for (i = 0; i < 4u; i++) {
        for (c = 0; c < 3u; c++) {
            ctx->rgb[i][c] = 0u;
        }
    }
    ctx->rgb[0][0] = bk->rgb[0];
    ctx->rgb[0][1] = bk->rgb[1];
    ctx->rgb[0][2] = bk->rgb[2];
    ctx->popup_t   = 0;
    ctx->popup_seg = 0;

    for (i = 0; i < 4u; i++) {
        ctx->dbg[i] = 0;
    }
    for (i = 0; i < 16u; i++) {
        eng->knob_last_ctrl[i] = eng->knob_val[i];
        eng->knob_shown[i]     = eng->knob_val[i];
    }
    eng->show_timer    = 0;
    eng->show_has_knob = 0u;

    wdt_feed();
    if (bk->init) {
        bk->init(ctx);
    }
    wdt_feed();
}

static void switch_bank_step(struct engine_state *eng, u32 delta)
{
    u32 next = (eng->ctx.bank + delta) % FX_NUM_BANKS;
    bank_activate(eng, next, 1u);
    eng->bank_switches++;
    eng->combo_fired   = 1u;
    eng->ctx.popup_seg = FX_BANKS[next].seg;
    eng->ctx.popup_t   = 900u;
}

static inline s32 stereo_peak(s32 l, s32 r)
{
    s32 al = l < 0 ? -l : l;
    s32 ar = r < 0 ? -r : r;
    return al > ar ? al : ar;
}

static void audio_process_block(struct engine_state *eng,
                                volatile s32 *rx,
                                volatile s32 *tx,
                                int have_rx)
{
    struct fx_ctx *ctx = &eng->ctx;
    const struct fx_bank *bk = &FX_BANKS[ctx->bank];
    s32 dryL[FX_BLOCK_FRAMES], dryR[FX_BLOCK_FRAMES];
    s32 bufL[FX_BLOCK_FRAMES], bufR[FX_BLOCK_FRAMES];
    s32 master_tgt, wet_tgt;
    u32 i;

    /* 1. Converte entrada I2S (24 bits) para Q15 (16 bits) e mede pico de entrada. */
    for (i = 0; i < FX_BLOCK_FRAMES; i++) {
        s32 in_s = have_rx ? (s24((u32)rx[2u * i]) >> 8) : 0;
        s32 ax = in_s < 0 ? -in_s : in_s;
        if (ax > eng->peak_in) eng->peak_in = ax;
        dryL[i] = bufL[i] = in_s;
        dryR[i] = bufR[i] = in_s;
    }

    /* 2. Atualiza parâmetros e processa o efeito (mantém vivo durante o fade-out de bypass). */
    if (!ctx->bypassed) {
        u16 changed = 0;
        for (i = 0; i < 15u; i++) {
            s32 diff = (s32)eng->knob_val[i] - (s32)eng->knob_last_ctrl[i];
            if (diff >= 8 || diff <= -8) {
                changed |= (u16)(1u << i);
                eng->knob_last_ctrl[i] = eng->knob_val[i];
            }
        }
        ctx->knob_changed |= changed;
        if (bk->control) bk->control(ctx);
        ctx->knob_changed = 0;
        if (bk->process) bk->process(ctx, bufL, bufR, FX_BLOCK_FRAMES);
    } else if (eng->wet_g > 256 && bk->process) {
        bk->process(ctx, bufL, bufR, FX_BLOCK_FRAMES);
    }

    /* 3. Aplica MASTER opcional + soft-clip + crossfade dry/wet; 4. integra USB Audio. */
    master_tgt = bk->use_master ? ((s32)eng->knob_val[KNOB_MASTER] * 8) : 4096;
    wet_tgt    = ctx->bypassed ? 0 : 4096;

    for (i = 0; i < FX_BLOCK_FRAMES; i++) {
        s32 wetL = bufL[i];
        s32 wetR = bufR[i];
        s32 outL, outR, pk;

        eng->master_g += ((master_tgt << 8) - eng->master_g) >> 7;
        eng->wet_g    += ((wet_tgt << 8)    - eng->wet_g)    >> 7;

        if (bk->use_master) {
            s32 mg = eng->master_g >> 8;
            wetL = mq12(wetL, mg);
            wetR = mq12(wetR, mg);
            if (!ctx->bypassed) {
                pk = stereo_peak(wetL, wetR);
                if (pk > eng->peak_out) eng->peak_out = pk;
                if (pk > 32767) { eng->clips++; eng->clip_hold = 300u; }
            }
            wetL = soft_clip(wetL);
            wetR = soft_clip(wetR);
        } else if (!ctx->bypassed) {
            pk = stereo_peak(wetL, wetR);
            if (pk > eng->peak_out) eng->peak_out = pk;
            if (pk > 32767) { eng->clips++; eng->clip_hold = 300u; }
        }

        {
            s32 wg = eng->wet_g >> 8;
            outL = dryL[i] + mq12(wetL - dryL[i], wg);
            outR = dryR[i] + mq12(wetR - dryR[i], wg);
        }
        if (ctx->bypassed) {
            pk = stereo_peak(outL, outR);
            if (pk > eng->peak_out) eng->peak_out = pk;
        }

        /* Envia a saída do pedal para a gravação USB (Mic IN). */
        usb_audio_push_mic(outL, outR);

        /* Se o PC estiver reproduzindo áudio (Speaker OUT), soma na saída analógica com proteção. */
        if (tg_usb.uac_spk_alt) {
            s32 pcL, pcR;
            usb_audio_pop_spk(&pcL, &pcR);
            tx[2u * i]      = clamp_s(soft_clip(outL + pcL), 32767) * 256;
            tx[2u * i + 1u] = clamp_s(soft_clip(outR + pcR), 32767) * 256;
        } else {
            tx[2u * i]      = clamp_s(outL, 32767) * 256;
            tx[2u * i + 1u] = clamp_s(outR, 32767) * 256;
        }
    }
}

/* ------------------------------------------------------------------ varredura de controles e painel */
static void scan_knobs(struct engine_state *eng)
{
    s32 adc_mux1, adc_mux2;
    u32 k;
    u16 ui_mask;

    /* Lê um par de knobs por vez a cada 2 blocos I2S para manter baixa carga de CPU. */
    if ((eng->halves & 1u) != 0u || eng->adc_timeout > 64u) {
        return;
    }

    adc_mux1 = adc_read(3);   /* PB1: MUX1 (knobs 0..7)  */
    adc_mux2 = adc_read(8);   /* PC9: MUX2 (knobs 8..15) */
    ui_mask  = active_ui_mask(&FX_BANKS[eng->ctx.bank]);

    for (k = 0; k < 2u; k++) {
        s32 raw  = k ? adc_mux2 : adc_mux1;
        u32 slot = eng->mux_ch + k * 8u;
        if (raw < 0) {
            eng->adc_timeout++;
            continue;
        }
        eng->adc_ok++;

        if (!(eng->knob_seen_mask & (1u << slot))) {
            eng->knob_filt[slot] = raw * 16;
            eng->knob_seen_mask |= 1u << slot;
        } else {
            eng->knob_filt[slot] += (raw * 16 - eng->knob_filt[slot]) >> 2;
        }
        {
            u32 q10 = (u32)(eng->knob_filt[slot] + 8) >> 4;
            if (q10 > 1023u) q10 = 1023u;
            eng->knob_val[slot] = (u16)q10;
        }

        /* Mostra o valor no display quando um knob usado pelo banco gira de forma perceptível. */
        if (eng->halves > CAL_HALVES + 1u && slot != KNOB_NC && (ui_mask & (u16)(1u << slot))) {
            s32 diff = (s32)eng->knob_val[slot] - (s32)eng->knob_shown[slot];
            if (diff > 24 || diff < -24) {
                eng->knob_shown[slot] = eng->knob_val[slot];
                eng->show_timer       = SHOW_HALVES;
                eng->show_slot        = slot;
                eng->show_has_knob    = 1u;
            }
        }
    }

    /* Avança o endereço S0..S2 (PC6..PC8) dos dois 4051 para a próxima leitura. */
    eng->mux_ch = (eng->mux_ch + 1u) & 7u;
    PR(PC, P_OUT) = (PR(PC, P_OUT) & ~(7u << 6)) | (eng->mux_ch << 6);
}

static void debounce_footswitches(struct engine_state *eng)
{
    u32 ia = PR(PA, P_IN);
    u32 ih = PR(PH, P_IN);
    u32 raw[4];
    u32 k;

    /* Ativos em 0 no hardware -> invertidos para 1 = pressionado. */
    raw[FX_BTN_A] = !((ia >> 10) & 1u);
    raw[FX_BTN_B] = !((ih >> 9)  & 1u);
    raw[FX_BTN_C] = !((ih >> 8)  & 1u);
    raw[FX_BTN_D] = !((ih >> 6)  & 1u);

    for (k = 0; k < 4u; k++) {
        u32 cur = (eng->sw_mask >> k) & 1u;
        if (raw[k] != cur) {
            if (++eng->deb_cnt[k] >= 8u) {
                eng->deb_cnt[k] = 0;
                eng->sw_mask ^= 1u << k;
                if (raw[k] && eng->halves > CAL_HALVES && !eng->ending) {
                    eng->presses[k]++;
                }
            }
        } else {
            eng->deb_cnt[k] = 0;
        }
    }
}

static void handle_footswitch_actions(struct engine_state *eng)
{
    const struct fx_bank *bk = &FX_BANKS[eng->ctx.bank];

    if (eng->sw_mask == 0u) {
        /* Ao soltar um único botão sem combo/hold: dispara on_tap(). */
        if (!eng->combo_latched && !eng->hold_fired && eng->hold_cnt > 0u) {
            if (bk->on_tap) bk->on_tap(&eng->ctx, eng->single_btn);
            else if (eng->single_btn == FX_BTN_A) eng->ctx.bypassed ^= 1u;
        }
        eng->combo_latched = 0u;
        eng->combo_fired   = 0u;
        eng->combo_cnt     = 0u;
        eng->hold_cnt      = 0u;
        eng->hold_fired    = 0u;
    } else if ((eng->sw_mask & (eng->sw_mask - 1u)) == 0u) {
        /* Exatamente 1 botão pressionado: conta tempo para on_hold(). */
        if (!eng->combo_latched) {
            if (eng->hold_cnt == 0u && !eng->hold_fired) {
                u32 btn = 0u;
                while (((eng->sw_mask >> btn) & 1u) == 0u) btn++;
                eng->single_btn = (u8)btn;
                eng->hold_cnt   = 1u;
            } else if (!eng->hold_fired && ++eng->hold_cnt >= HOLD_HALVES) {
                if (!eng->ctx.bypassed && bk->on_hold) {
                    bk->on_hold(&eng->ctx, eng->single_btn);
                }
                eng->hold_fired = 1u;
            }
        }
    } else {
        /* 2 ou mais botões pressionados: trata combos de troca de banco. */
        eng->combo_latched = 1u;
        eng->hold_cnt      = 0u;
        if (eng->sw_mask == SW_COMBO_BANK_UP && !eng->combo_fired) {
            if (++eng->combo_cnt >= COMBO_WAIT) {
                switch_bank_step(eng, 1u);
            }
        } else if (eng->sw_mask == SW_COMBO_BANK_DOWN && !eng->combo_fired) {
            if (++eng->combo_cnt >= COMBO_WAIT) {
                switch_bank_step(eng, FX_NUM_BANKS - 1u);
            }
        } else {
            eng->combo_cnt = 0u;
        }
    }
}

static void check_escape_combos(struct engine_state *eng)
{
    u32 i;

    /* Escape hatch 3: A + D segurados por 2 s -> sai silenciosamente para o USB loader. */
    if ((eng->sw_mask & SW_COMBO_LOADER) == SW_COMBO_LOADER && !eng->ending) {
        if (++eng->exit_hold >= EXIT_HALVES) {
            eng->ending = 1u;
        }
    } else {
        eng->exit_hold = 0;
    }

    /* Escape hatch 4: B + C segurados por 5 s -> travamento intencional (testa watchdog). */
    if ((eng->sw_mask & SW_COMBO_HANG_TEST) == SW_COMBO_HANG_TEST && !eng->ending) {
        if (++eng->hang_hold >= HANG_HALVES) {
            STAT[1] = 5u;
            STAT[6] = eng->halves;
            for (i = 0; i < 2u * HALF; i++) FX_TXB[i] = 0;
            __asm__ volatile("cli");
            for (;;) { }
        }
    } else {
        eng->hang_hold = 0;
    }
}

static void scan_footswitches(struct engine_state *eng)
{
    debounce_footswitches(eng);

    if (!eng->ctx.bypassed) {
        eng->on_halves[eng->ctx.bank]++;
    }
    if (eng->halves > CAL_HALVES && !eng->ending) {
        handle_footswitch_actions(eng);
    }
    check_escape_combos(eng);
}

static void update_rings(struct engine_state *eng)
{
    u32 i;

    if (eng->spi_busy) {
        if (S_CON & S_PND) {
            eng->spi_busy = 0;
            eng->spi_done++;
        } else if (++eng->spi_busy > 64u) {
            eng->spi_busy = 0;
            eng->spi_waits++;
        }
    }
    if (!eng->spi_ok || eng->spi_busy || (eng->halves & 3u) != 0u) {
        return;
    }

    for (i = 0; i < NLED * 3u; i++) {
        eng->rgb_frame[i] = 0;
    }
    if (!eng->ending) {
        if (eng->ctx.bypassed) {
            /* Em bypass: apenas o anel A acende bem fraco na cor do banco. */
            const struct fx_bank *bk = &FX_BANKS[eng->ctx.bank];
            u32 r = bk->rgb[0], g = bk->rgb[1], b = bk->rgb[2];
            r = r ? (r >> 3 ? r >> 3 : 4u) : 0u;
            g = g ? (g >> 3 ? g >> 3 : 4u) : 0u;
            b = b ? (b >> 3 ? b >> 3 : 4u) : 0u;
            set_ring(eng->rgb_frame, 0u, r, g, b);
        } else {
            for (i = 0; i < 4u; i++) {
                set_ring(eng->rgb_frame, i,
                         eng->ctx.rgb[i][0],
                         eng->ctx.rgb[i][1],
                         eng->ctx.rgb[i][2]);
            }
        }
    }

    ring_encode(eng->rgb_frame);
    S_CON |= S_PCLR;
    S_ADR = (u32)FX_RBUF;
    S_CNT = RLEN;
    eng->spi_busy = 1u;
    eng->spi_sends++;
}

static void update_panel(struct engine_state *eng)
{
    const struct fx_bank *bk = &FX_BANKS[eng->ctx.bank];
    u32 word, seg, i;

    if (eng->halves <= CAL_HALVES) {
        word = 0;
    } else if (eng->ending) {
        word = PANEL_LED_STATUS;
    } else {
        if (eng->ctx.popup_t) {
            eng->ctx.popup_t--;
            eng->show_timer = 0;
            seg = eng->ctx.popup_seg;
            if (eng->show_has_knob) {
                word = (1u << SLOT_LIGHT[eng->show_slot]) | PANEL_LED_KNOB | (seg << 16);
            } else {
                u16 mask = active_ui_mask(bk);
                word = PANEL_LED_BANK | (seg << 16);
                for (i = 0; i < 15u; i++) {
                    if (mask & (u16)(1u << i)) word |= 1u << SLOT_LIGHT[i];
                }
            }
            if (eng->ctx.popup_t == 0u) eng->show_has_knob = 0u;
        } else if (eng->show_timer) {
            eng->show_timer--;
            seg  = DIG[(u32)eng->knob_val[eng->show_slot] * 10u / 1024u];
            word = (1u << SLOT_LIGHT[eng->show_slot]) | PANEL_LED_KNOB | (seg << 16);
            if (eng->show_timer == 0u) eng->show_has_knob = 0u;
        } else {
            seg = eng->ctx.bypassed ? SEG_DASH : bk->seg;
            if (eng->clip_hold) {
                eng->clip_hold--;
                seg |= SEG_DOT;
            }
            word = PANEL_LED_BANK | (seg << 16);
            if (!eng->ctx.bypassed) {
                u16 mask = active_ui_mask(bk);
                for (i = 0; i < 15u; i++) {
                    if (mask & (u16)(1u << i)) word |= 1u << SLOT_LIGHT[i];
                }
            }
        }

        /* Pisca rápido enquanto segura A+D; caso contrário, pulso discreto de heartbeat (~1 Hz). */
        if (eng->exit_hold ? ((eng->halves >> 6) & 1u) : ((eng->halves % 689u) < 48u)) {
            word |= PANEL_LED_STATUS;
        }
    }

    if (word != eng->shown_word && eng->halves - eng->last_panel_half >= 8u) {
        led_write(word, eng->led_delay);
        eng->shown_word      = word;
        eng->last_panel_half = eng->halves;
        eng->chain_writes++;
    }
}

/* ------------------------------------------------------------------ telemetria e entrada */
static u32 boot_rst, boot_footA;

/* Publica métricas em STAT[0..95] (lido pelo script 4_READ_REPORT.bat via USB loader). */
static void publish_status(struct engine_state *eng)
{
    volatile u32 *o = STAT;
    u32 i;

    /* Contagem de blocos I2S e CPU */
    o[6]  = eng->halves;
    o[7]  = eng->wraps;
    o[16] = eng->spins_min;
    o[17] = eng->overruns;
    o[18] = eng->spins_n ? (eng->spins_sum / eng->spins_n) : 0u;

    /* ADC / knobs e footswitches */
    o[19] = eng->adc_ok;
    o[20] = eng->adc_timeout;
    for (i = 0; i < 4u; i++) {
        o[21u + i] = eng->presses[i];
        o[80u + i] = eng->on_halves[i];
    }

    /* Anéis RGB (SPI1) e painel (74HC595) */
    o[25] = eng->spi_sends;
    o[26] = eng->spi_done;
    o[27] = eng->spi_waits;
    o[28] = eng->chain_writes;

    /* Níveis de áudio, clips e estado de boot */
    o[29] = (u32)eng->peak_in;
    o[30] = (u32)eng->peak_out;
    o[31] = eng->clips;
    o[32] = eng->ctx.bypassed ? 0u : (1u << eng->ctx.bank);
    o[34] = eng->rx_halves;
    o[35] = eng->rx_dead;
    o[36] = boot_rst;
    o[37] = boot_footA;

    /* USB (MIDI + UAC 1.0) */
    o[38] = tg_usb.up
          | ((u32)tg_usb.config      << 8)
          | ((u32)tg_usb.uac_spk_alt << 16)
          | ((u32)tg_usb.uac_mic_alt << 24);
    o[39] = tg_usb.setups;
    o[40] = tg_usb.idents;
    o[41] = tg_usb.rx_pkts;
    o[42] = tg_usb.tx_pkts;
    o[43] = tg_usb.resets;
    o[44] = tg_usb.retries;
    o[45] = tg_usb.tx_done;
    o[52] = tg_usb.uac_rx_pkts;
    o[53] = tg_usb.uac_tx_pkts;

    /* Banco ativo e variáveis de debug expostas pelo efeito */
    o[46] = (u32)eng->ctx.bank | ((u32)eng->ctx.bypassed << 4);
    o[47] = eng->bank_switches;
    for (i = 0; i < 4u; i++) {
        o[48u + i] = eng->ctx.dbg[i];
    }

    /* Valores filtrados atuais dos 16 knobs */
    for (i = 0; i < 16u; i++) {
        o[64u + i] = eng->knob_val[i];
    }
}

void tg_cstart(void)
{
    extern u32 _data_start[], _data_end[], _data_load[], _bss_start[], _bss_end[];
    u32 *src, *dst, i, low = 0;
    u8 p3 = p33_read(P3_RST_SRC);

    /* Escape hatch 1: footswitch A (PA10) segurado ao ligar -> loader USB. */
    pin_in(PA, 10, 1, 1);
    for (i = 0; i < 16u; i++) {
        delay(20000u);
        if (!((PR(PA, P_IN) >> 10) & 1u)) low++;
    }
    STAT[0] = FW_MAGIC;
    STAT[2] = FW_VERSION;
    STAT[3] = p3;
    STAT[4] = low;
    if (low >= 14u) enter_loader(1);

    /* Escape hatch 2: último reset foi disparado pelo nosso watchdog -> loader USB. */
    if (p3 & 4u) enter_loader(2);

    wdt_arm(0x0Cu);
    snap_regs(128u);

    /* Copia .data (deve estar vazio) e zera .bss antes de chamar tg_main(). */
    for (src = _data_load, dst = _data_start; dst < _data_end; src++, dst++) *dst = *src;
    for (dst = _bss_start; dst < _bss_end; dst++) *dst = 0;
    boot_rst   = p3;
    boot_footA = low;

    {
        extern void tg_main(void);
        tg_main();
    }
    enter_loader(9);
}

void tg_main(void)
{
    struct engine_state *eng = (struct engine_state *)FX_STATE;
    u32 i, idle = 0;

    for (i = 5; i < 128u; i++)   STAT[i] = 0;
    for (i = 160; i < 256u; i++) STAT[i] = 0;
    STAT[1] = 0;

    mem_zero(eng, sizeof(struct engine_state));
    for (i = 0; i < 16u; i++) eng->knob_val[i] = 512u;
    eng->spins_min  = 0xFFFFFFFFu;
    eng->shown_word = 0xFFFFFFFFu;
    eng->led_delay  = 200u;

    hw_init();
    bank_activate(eng, 0u, 0u);   /* boot silencioso no Banco 0, em bypass */
    usb_start();
    snap_regs(160u);
    STAT[190] = tg_usb.up;
    STAT[191] = tg_usb.timeouts;
    hw_calibrate(eng);

    for (;;) {
        u8 pending = CON2;
        u32 spins, half_idx;
        volatile s32 *tx, *rx;
        int have_rx;

        if (pending & ALNK_TX_PND) {
            CON2 |= ALNK_TX_CLR;
            if (!(pending & ALNK_RX_PND) && !eng->rx_dead && ++eng->tx_only_streak > 64u) {
                eng->rx_dead = 1u;
            }
        }
        if (!(eng->rx_dead ? (pending & ALNK_TX_PND) : (pending & ALNK_RX_PND))) {
            if ((++idle & 1023u) == 0u)   usb_poll();
            if ((idle & 0xFFFFu) == 0u)   wdt_feed();
            if (idle > IDLE_MAX) { STAT[5] = 1u; enter_loader(3); }
            continue;
        }
        if (pending & ALNK_RX_PND) {
            CON2 |= ALNK_RX_CLR;
            eng->tx_only_streak = 0;
        }

        spins = idle;
        idle  = 0;
        half_idx = ((CON0 >> (eng->rx_dead ? 12 : 13)) & 1u) ^ 1u;
        tx = FX_TXB + half_idx * HALF;
        rx = FX_RXB + half_idx * HALF;
        have_rx = (pending & ALNK_RX_PND) != 0;

        if (have_rx) eng->rx_halves++;
        if (++eng->halves == 0u) eng->wraps++;

        usb_poll();
        if (tg_usb.uboot_req && !eng->ending) {
            eng->ending = 3u;
            break;
        }
        if (!tg_usb.up && (eng->halves % 689u) == 0u) {
            tg_usb.retries++;
            usb_start();
        }

        /* Durante os primeiros CAL_HALVES blocos, emite silêncio e mede folga ociosa. */
        if (eng->halves <= CAL_HALVES) {
            if (eng->halves > 9u) eng->idle_cal_sum += spins;
            for (i = 0; i < HALF; i++) tx[i] = 0;
            continue;
        }

        if (eng->halves == CAL_HALVES + 1u) {
            for (i = 0; i < 16u; i++) {
                eng->knob_shown[i]     = eng->knob_val[i];
                eng->knob_last_ctrl[i] = eng->knob_val[i];
            }
            eng->master_g = ((s32)eng->knob_val[KNOB_MASTER] * 8) << 8;
            eng->ctx.knob_changed = FX_BANKS[eng->ctx.bank].knobs;
            STAT[15] = eng->idle_cal_sum / (CAL_HALVES - 9u);
        } else {
            if (spins < eng->spins_min) eng->spins_min = spins;
            eng->spins_sum += spins;
            eng->spins_n++;
            if (spins == 0u) eng->overruns++;
        }

        audio_process_block(eng, rx, tx, have_rx);
        usb_poll();
        if (eng->ending) break;

        scan_knobs(eng);
        scan_footswitches(eng);
        update_rings(eng);
        update_panel(eng);

        if ((eng->halves & 63u) == 0u) {
            wdt_feed();
            if ((eng->halves & 511u) == 0u) {
                publish_status(eng);
            }
        }
    }

    /* Desligamento silencioso antes de entrar no USB loader. */
    publish_status(eng);
    if (eng->spi_ok) {
        for (i = 0; i < NLED * 3u; i++) eng->rgb_frame[i] = 0;
        ring_send_wait(eng->rgb_frame);
    }
    led_write(0, eng->led_delay);
    PR(PA, P_OUT) |= LED_BIT_OE_N;
    for (i = 0; i < 2u * HALF; i++) FX_TXB[i] = 0;
    usb_detach();
    delay_fed(600000u);
    enter_loader(eng->ending == 3u ? 6u : 4u);
}
