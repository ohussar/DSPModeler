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
#define SAVE_HALVES 1034u       /* ~1,5 s segurando A + C para salvar snapshot */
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
/* Reside no endereço fixo FX_STATE (0x01C3B000) e deve caber dentro de 16 KiB. */
struct engine_state {
    /* Contexto e memória exclusiva dos efeitos ativos (até FX_MAX_CHAIN em série) */
    struct fx_ctx ctx[FX_MAX_CHAIN];
    u8  slot_state[FX_MAX_CHAIN][FX_STATE_SIZE];

    /* Bloco persistível de cadeias em RAM (setor 0x0BC000 da Flash NOR) */
    struct chain_store store;
    struct fx_bank cur_bank;
    u32 save_hold;         /* contador para A + C (1,5 s) */
    u8  save_fired;        /* 1 se o salvamento manual já disparou neste combo */
    u8  store_dirty;       /* 1 se houve alteração desde o último salvamento */
    u32 flash_jedec;       /* ID JEDEC lido da Flash NOR */
    u32 flash_boot_rc;     /* 0=carregado, 1=vazia/inválida, >=2=erro de HW */
    u32 flash_save_rc;     /* último código de retorno de escrita */
    u32 flash_save_cnt;    /* quantidade de saves bem-sucedidos */

    /* Áudio / DSP */
    s32 master_g;                  /* ganho MASTER suavizado (Q12 << 8) */
    s32 wet_g[FX_MAX_CHAIN];       /* crossfade dry/wet suavizado por slot (Q12 << 8) */
    s32 peak_in;                   /* pico absoluto de entrada visto desde o boot */
    s32 peak_out;                  /* pico absoluto de saída visto desde o boot */
    u32 clips;                     /* contador de amostras acima de +/-32767 */
    u32 clip_hold;                 /* temporizador do ponto decimal de clip */

    /* Contagem de blocos I2S e saúde do link */
    u32 halves;            /* total de blocos processados */
    u32 rx_halves;         /* blocos que também trouxeram RX pronto */
    u32 wraps;             /* voltas do contador de 32 bits */
    u32 tx_only_streak;    /* blocos seguidos só com TX pronto */
    u32 rx_dead;           /* 1 se o lado RX parou de responder */

    /* Knobs e multiplexadores ADC (2x 4051) */
    s32 knob_filt[16];     /* filtro passa-baixa em Q4 (valor * 16) */
    u16 knob_val[16];      /* valor final 0..1023 (físico ou override MIDI) */
    u16 knob_phys[16];     /* última leitura ADC filtrada do potenciômetro físico */
    u16 midi_phys_anchor[16]; /* leitura física quando o PC assumiu o knob via MIDI */
    u16 midi_override_mask;/* bit k = 1 enquanto knob k está sob controle MIDI */
    u16 knob_shown[16];    /* último valor exibido no display */
    u16 knob_last_ctrl[FX_MAX_CHAIN][16]; /* último valor entregue via knob_changed por slot */
    u16 knob_fx[FX_MAX_CHAIN][16];        /* cópias independentes de knobs por slot */
    u16 fx_phys_anchor[FX_MAX_CHAIN][16]; /* âncora física p/ soft-takeover ao trocar foco */
    u16 fx_locked_mask[FX_MAX_CHAIN];     /* bit k = 1 trava knob k do FX até mover >=32 ADC */
    u8  knob_focus;        /* bitmask de foco de knobs (bits 0..FX_MAX_CHAIN-1) */
    u32 mux_ch;            /* canal atual 0..7 do par de 4051 */
    u32 adc_ok;            /* leituras válidas */
    u32 adc_timeout;       /* timeouts acumulados */
    u32 knob_seen_mask;    /* bitmask de knobs que já tiveram 1ª leitura */

    /* Footswitches, combos e escape hatches */
    u32 presses[4];        /* contagem de toques (telemetria) */
    u32 deb_cnt[4];        /* contador de debounce por botão */
    u32 on_halves[FX_MAX_BANKS]; /* blocos com cada banco ligado (telemetria) */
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
    u32 idle_cal_avg;
    u32 spins_min;
    u32 spins_sum;
    u32 spins_n;
    u32 win_spins_sum;
    u32 win_spins_n;
    u32 overruns;
    u32 ram_a_used;
    u32 ram_b_used;
    u32 sram_used;
    u8  ram_overflow_mask; /* bit s = 1 se slot s estourou RAM_A/RAM_B */
    u32 ram_ovf_rejects;   /* comandos SysEx rejeitados por falta de RAM */
    u8  cpu_cur_pct;
    u8  cpu_avg_pct;
    u8  cpu_peak_pct;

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

typedef char engine_state_fits[(sizeof(struct engine_state) < 16384u) ? 1 : -1];
typedef char chain_store_fits[(sizeof(struct chain_store) <= FLASH_STORE_SIZE) ? 1 : -1];
typedef char chain_max_fits[(FX_MAX_CHAIN >= 1u && FX_MAX_CHAIN <= 7u) ? 1 : -1];
typedef char ram_a_size_matches[(FX_RAM_A_SIZE == FX_MEM_MAIN_SIZE) ? 1 : -1];
typedef char ram_b_size_matches[(FX_RAM_B_SIZE == FX_MEM_AUX_SIZE) ? 1 : -1];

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
static const u8 SLOT_DEFAULT_RGB[5][3] = {
    { 16u, 36u, 64u },
    {  8u, 48u, 48u },
    { 48u,  8u, 48u },
    { 56u, 36u,  4u },
    { 16u, 52u, 16u }
};

static inline u8 bank_active_mask(const struct fx_bank *bk)
{
    u8 mask = 0u;
    u32 s;
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        if (bk->slots[s].process != 0) {
            mask |= (u8)(1u << s);
        }
    }
    return mask;
}

static inline u32 first_focused_slot(const struct engine_state *eng, const struct fx_bank *bk)
{
    u32 s;
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        if (bk->slots[s].process != 0 && (eng->knob_focus & (u8)(1u << s))) {
            return s;
        }
    }
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        if (bk->slots[s].process != 0) {
            return s;
        }
    }
    return 0u;
}

static u16 focused_ui_mask(const struct engine_state *eng, const struct fx_bank *bk)
{
    u8 active = bank_active_mask(bk);
    u8 eff_focus = (u8)(eng->knob_focus & active);
    u16 mask = 0u;
    u32 s;
    if (eff_focus == 0u) {
        eff_focus = active;
    }
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        if (eff_focus & (u8)(1u << s)) {
            mask |= bk->slots[s].knobs;
        }
    }
    if (bk->use_master) {
        mask |= (u16)KNOB_BIT(KNOB_MASTER);
    }
    return mask;
}

static u32 crc32_calc(const u8 *data, u32 len)
{
    u32 crc = 0xFFFFFFFFu;
    u32 i, j;
    for (i = 0; i < len; i++) {
        crc ^= (u32)data[i];
        for (j = 0; j < 8u; j++) {
            u32 mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static void chain_store_update_crc(struct chain_store *s)
{
    s->crc32 = crc32_calc((const u8 *)s, (u32)((const u8 *)&s->crc32 - (const u8 *)s));
}

static void copy_bytes(void *dst, const void *src, u32 n)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    u32 i;
    for (i = 0; i < n; i++) {
        d[i] = s[i];
    }
}

static void chain_store_load_defaults(struct chain_store *s)
{
    u32 i;
    mem_zero(s, sizeof(*s));
    s->magic       = CHAIN_STORE_MAGIC;
    s->version     = CHAIN_STORE_VERSION;
    s->count       = (u8)FX_NUM_BANKS;
    s->active_bank = 0u;
    for (i = 0; i < FX_NUM_BANKS && i < FX_MAX_BANKS; i++) {
        copy_bytes(&s->chains[i], &FX_DEFAULT_CHAINS[i], sizeof(struct chain_slot));
    }
    chain_store_update_crc(s);
}

static int chain_check_ram(const struct chain_slot *cs, u32 *ra_out, u32 *rb_out, u8 *ovf_mask_out)
{
    u32 ra_cur = 0u, rb_cur = 0u;
    u8 ovf = 0u;
    u32 s;

    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        u8 id = cs->fx_id[s];
        if (id < FX_CATALOG_COUNT) {
            const struct fx_desc *d = &FX_CATALOG[id];
            u32 ra_need = d->ram_a_bytes;
            u32 rb_need = d->ram_b_bytes;
            u32 ra_off = ra_need ? ((ra_cur + 15u) & ~15u) : 0u;
            u32 rb_off = rb_need ? ((rb_cur + 15u) & ~15u) : 0u;
            int ok_a = (ra_need == 0u) || (ra_off <= FX_RAM_A_SIZE && ra_need <= FX_RAM_A_SIZE - ra_off);
            int ok_b = (rb_need == 0u) || (rb_off <= FX_RAM_B_SIZE && rb_need <= FX_RAM_B_SIZE - rb_off);
            if (ok_a && ok_b) {
                if (ra_need) ra_cur = ra_off + ra_need;
                if (rb_need) rb_cur = rb_off + rb_need;
            } else {
                ovf |= (u8)(1u << s);
            }
        }
    }
    if (ra_out) *ra_out = ra_cur;
    if (rb_out) *rb_out = rb_cur;
    if (ovf_mask_out) *ovf_mask_out = ovf;
    return (ovf == 0u) ? 1 : 0;
}

static void chain_build_bank(const struct chain_slot *cs, struct fx_bank *out, u32 *ra_out, u32 *rb_out)
{
    u32 ra_cur = 0u, rb_cur = 0u;
    u32 s;

    mem_zero(out, sizeof(*out));
    out->seg        = cs->seg;
    out->rgb[0]     = cs->rgb[0];
    out->rgb[1]     = cs->rgb[1];
    out->rgb[2]     = cs->rgb[2];
    out->use_master = (cs->flags & CHAIN_FLAG_MASTER) ? 1u : 0u;

    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        u8 id = cs->fx_id[s];
        if (id < FX_CATALOG_COUNT) {
            const struct fx_desc *d = &FX_CATALOG[id];
            u32 ra_need = d->ram_a_bytes;
            u32 rb_need = d->ram_b_bytes;
            u32 ra_off = ra_need ? ((ra_cur + 15u) & ~15u) : 0u;
            u32 rb_off = rb_need ? ((rb_cur + 15u) & ~15u) : 0u;
            int ok_a = (ra_need == 0u) || (ra_off <= FX_RAM_A_SIZE && ra_need <= FX_RAM_A_SIZE - ra_off);
            int ok_b = (rb_need == 0u) || (rb_off <= FX_RAM_B_SIZE && rb_need <= FX_RAM_B_SIZE - rb_off);
            if (ok_a && ok_b) {
                struct fx_bank_slot *bs = &out->slots[s];
                bs->knobs        = d->knobs;
                bs->ram_a_off    = ra_off;
                bs->ram_b_off    = rb_off;
                bs->ram_a_bytes  = ra_need;
                bs->ram_b_bytes  = rb_need;
                bs->init         = d->init;
                bs->control      = d->control;
                bs->process      = d->process;
                bs->actions      = d->actions;
                bs->action_count = d->action_count;
                if (ra_need) ra_cur = ra_off + ra_need;
                if (rb_need) rb_cur = rb_off + rb_need;
                out->slot_count++;
            } else {
                out->ram_overflow_mask |= (u8)(1u << s);
            }
        }
    }
    if (ra_out) *ra_out = ra_cur;
    if (rb_out) *rb_out = rb_cur;
}

static void chain_snapshot_current(struct engine_state *eng)
{
    struct chain_slot *cs;
    u32 s, i;
    if (eng->store.count == 0u || eng->ctx[0].bank >= eng->store.count) {
        return;
    }
    cs = &eng->store.chains[eng->ctx[0].bank];
    cs->bypass_mask = 0u;
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        for (i = 0u; i < 16u; i++) {
            cs->knobs[s][i] = eng->knob_fx[s][i];
        }
        if (eng->ctx[s].bypassed) {
            cs->bypass_mask |= (u8)(1u << s);
        }
        cs->has_knobs_mask |= (u8)(1u << s);
    }
    cs->knob_focus = eng->knob_focus;
    eng->store.active_bank = eng->ctx[0].bank;
    chain_store_update_crc(&eng->store);
    eng->store_dirty = 0u;
}

#define FLASH_OP_READ  1u
#define FLASH_OP_WRITE 2u

static inline __attribute__((always_inline)) void ram_short_delay(u32 n)
{
    volatile u32 i;
    for (i = 0; i < n; i++) { }
}

static inline __attribute__((always_inline)) u8 ram_spi_xfer(u8 out_b)
{
    u32 i;
    u8 in_b = 0u;
    u32 base = PR(PD, P_OUT) & ~0x3Fu;
    /* WP#=1 (bit 2), HOLD#=1 (bit 3), CS#=0 (bit 0), CLK=0 (bit 4) */
    base |= 0x0Cu;
    for (i = 0; i < 8u; i++) {
        u32 mosi = (out_b & 0x80u) ? (1u << 5) : 0u;
        PR(PD, P_OUT) = base | mosi;
        ram_short_delay(2u);
        PR(PD, P_OUT) = base | mosi | (1u << 4);
        ram_short_delay(2u);
        in_b = (u8)((in_b << 1) | ((PR(PD, P_IN) >> 1) & 1u));
        out_b <<= 1;
    }
    PR(PD, P_OUT) = base;
    return in_b;
}

static inline __attribute__((always_inline)) void ram_spi_cs_hi(void)
{
    u32 v = PR(PD, P_OUT) & ~0x3Fu;
    PR(PD, P_OUT) = v | 0x2Du; /* CS#=1, WP#=1, HOLD#=1, MOSI=1, CLK=0 */
    ram_short_delay(4u);
}

static inline __attribute__((always_inline)) void ram_spi_cs_lo(void)
{
    u32 v = PR(PD, P_OUT) & ~0x3Fu;
    PR(PD, P_OUT) = v | 0x2Cu; /* CS#=0, WP#=1, HOLD#=1, MOSI=1, CLK=0 */
    ram_short_delay(4u);
}

/* Rotina 100% autocontida em RAM interna (.ramtext): nunca chama código em XIP
 * nem lê .rodata enquanto o SFC está pausado. */
static int __attribute__((section(".ramtext"), noinline))
flash_nor_op_ram(u32 op, u32 addr, u8 *buf, u32 len, u32 *jedec_out)
{
    u32 saved_sfc, saved_spi0;
    u32 saved_out, saved_dir, saved_die, saved_pu, saved_pd;
    u32 timeout, jedec, i, off;
    int rc = 1;

    __asm__ volatile("cli");

    timeout = 1000000u;
    while ((SFC_CON_REG & (1u << 31)) && --timeout) { }

    saved_sfc  = SFC_CON_REG;
    saved_spi0 = SPI0_CON_REG;
    saved_out  = PR(PD, P_OUT);
    saved_dir  = PR(PD, P_DIR);
    saved_die  = PR(PD, P_DIE);
    saved_pu   = PR(PD, P_PU);
    saved_pd   = PR(PD, P_PD);

    SFC_CON_REG  = saved_sfc & ~1u;
    SPI0_CON_REG = saved_spi0 & ~1u;
    ram_short_delay(64u);

    /* PD0=CS#(out), PD1=MISO(in), PD2=WP#(out), PD3=HOLD#(out), PD4=CLK(out), PD5=MOSI(out) */
    PR(PD, P_OUT) = (saved_out & ~0x3Fu) | 0x2Du;
    PR(PD, P_DIR) = (saved_dir & ~0x3Fu) | 0x02u;
    PR(PD, P_DIE) = saved_die | 0x02u;
    PR(PD, P_PU)  = saved_pu | 0x02u;
    PR(PD, P_PD)  = saved_pd & ~0x02u;
    ram_short_delay(16u);

    /* Sai de Continuous Read Mode (CRM) se estiver ativo. */
    for (i = 0; i < 2u; i++) {
        ram_spi_cs_lo();
        (void)ram_spi_xfer(0xFFu);
        (void)ram_spi_xfer(0xFFu);
        ram_spi_cs_hi();
    }

    /* Lê JEDEC ID (0x9F). */
    ram_spi_cs_lo();
    (void)ram_spi_xfer(0x9Fu);
    jedec  = (u32)ram_spi_xfer(0x00u) << 16;
    jedec |= (u32)ram_spi_xfer(0x00u) << 8;
    jedec |= (u32)ram_spi_xfer(0x00u);
    ram_spi_cs_hi();

    if (jedec_out) {
        *jedec_out = jedec;
    }
    if (jedec == 0u || jedec == 0xFFFFFFu) {
        rc = 2;
        goto restore_sfc;
    }

    if (op == FLASH_OP_READ) {
        ram_spi_cs_lo();
        (void)ram_spi_xfer(0x03u);
        (void)ram_spi_xfer((u8)((addr >> 16) & 0xFFu));
        (void)ram_spi_xfer((u8)((addr >> 8) & 0xFFu));
        (void)ram_spi_xfer((u8)(addr & 0xFFu));
        for (i = 0; i < len; i++) {
            buf[i] = ram_spi_xfer(0x00u);
        }
        ram_spi_cs_hi();
        rc = 0;
    } else if (op == FLASH_OP_WRITE) {
        /* Trava rígida: só permite gravar exatamente o setor reservado de presets. */
        if (addr != FLASH_STORE_ADDR || len == 0u || len > FLASH_STORE_SIZE) {
            rc = 3;
            goto restore_sfc;
        }

        /* WREN + Sector Erase 4 KiB (0x20) */
        ram_spi_cs_lo();
        (void)ram_spi_xfer(0x06u);
        ram_spi_cs_hi();

        ram_spi_cs_lo();
        (void)ram_spi_xfer(0x20u);
        (void)ram_spi_xfer((u8)((addr >> 16) & 0xFFu));
        (void)ram_spi_xfer((u8)((addr >> 8) & 0xFFu));
        (void)ram_spi_xfer((u8)(addr & 0xFFu));
        ram_spi_cs_hi();

        timeout = 4000000u;
        for (;;) {
            u8 sr;
            ram_spi_cs_lo();
            (void)ram_spi_xfer(0x05u);
            sr = ram_spi_xfer(0x00u);
            ram_spi_cs_hi();
            if ((sr & 1u) == 0u) break;
            if (--timeout == 0u) {
                rc = 4;
                goto restore_sfc;
            }
        }

        /* Gravação por páginas de até 256 bytes (0x02) */
        for (off = 0; off < len; off += 256u) {
            u32 chunk = (len - off > 256u) ? 256u : (len - off);
            u32 paddr = addr + off;

            ram_spi_cs_lo();
            (void)ram_spi_xfer(0x06u);
            ram_spi_cs_hi();

            ram_spi_cs_lo();
            (void)ram_spi_xfer(0x02u);
            (void)ram_spi_xfer((u8)((paddr >> 16) & 0xFFu));
            (void)ram_spi_xfer((u8)((paddr >> 8) & 0xFFu));
            (void)ram_spi_xfer((u8)(paddr & 0xFFu));
            for (i = 0; i < chunk; i++) {
                (void)ram_spi_xfer(buf[off + i]);
            }
            ram_spi_cs_hi();

            timeout = 1000000u;
            for (;;) {
                u8 sr;
                ram_spi_cs_lo();
                (void)ram_spi_xfer(0x05u);
                sr = ram_spi_xfer(0x00u);
                ram_spi_cs_hi();
                if ((sr & 1u) == 0u) break;
                if (--timeout == 0u) {
                    rc = 5;
                    goto restore_sfc;
                }
            }
        }

        /* Verificação read-back byte a byte */
        ram_spi_cs_lo();
        (void)ram_spi_xfer(0x03u);
        (void)ram_spi_xfer((u8)((addr >> 16) & 0xFFu));
        (void)ram_spi_xfer((u8)((addr >> 8) & 0xFFu));
        (void)ram_spi_xfer((u8)(addr & 0xFFu));
        rc = 0;
        for (i = 0; i < len; i++) {
            if (ram_spi_xfer(0x00u) != buf[i]) {
                rc = 6;
                break;
            }
        }
        ram_spi_cs_hi();
    }

restore_sfc:
    ram_spi_cs_hi();
    PR(PD, P_OUT) = saved_out;
    PR(PD, P_DIR) = saved_dir;
    PR(PD, P_DIE) = saved_die;
    PR(PD, P_PU)  = saved_pu;
    PR(PD, P_PD)  = saved_pd;
    SPI0_CON_REG  = saved_spi0;
    SFC_CON_REG   = saved_sfc;

    timeout = 1000000u;
    while ((SFC_CON_REG & (1u << 31)) && --timeout) { }
    ram_short_delay(128u);
    return rc;
}

static void flash_store_load(struct engine_state *eng)
{
    struct chain_store *tmp = (struct chain_store *)FX_ZBUF;
    u32 jedec = 0u;
    int rc;

    wdt_feed();
    rc = flash_nor_op_ram(FLASH_OP_READ, FLASH_STORE_ADDR, (u8 *)tmp, sizeof(struct chain_store), &jedec);
    wdt_feed();
    eng->flash_jedec = jedec;

    if (rc == 0
        && tmp->magic == CHAIN_STORE_MAGIC
        && tmp->version == CHAIN_STORE_VERSION
        && tmp->count >= 1u
        && tmp->count <= FX_MAX_BANKS) {
        u32 expect_crc = crc32_calc((const u8 *)tmp, (u32)((const u8 *)&tmp->crc32 - (const u8 *)tmp));
        if (expect_crc == tmp->crc32) {
            copy_bytes(&eng->store, tmp, sizeof(struct chain_store));
            if (eng->store.active_bank >= eng->store.count) {
                eng->store.active_bank = 0u;
            }
            eng->flash_boot_rc = 0u;
            return;
        }
    }
    chain_store_load_defaults(&eng->store);
    eng->flash_boot_rc = (rc == 0) ? 1u : (u32)rc;
}

static void flash_store_save(struct engine_state *eng)
{
    u32 jedec = 0u;
    u32 i;
    int rc;

    chain_snapshot_current(eng);
    for (i = 0; i < 2u * HALF; i++) {
        FX_TXB[i] = 0;
    }
    copy_bytes((void *)FX_ZBUF, &eng->store, sizeof(struct chain_store));
    wdt_feed();
    rc = flash_nor_op_ram(FLASH_OP_WRITE, FLASH_STORE_ADDR, (u8 *)FX_ZBUF, sizeof(struct chain_store), &jedec);
    wdt_feed();

    eng->flash_jedec   = jedec;
    eng->flash_save_rc = (u32)rc;
    eng->show_has_knob = 0u;
    for (i = 0u; i < FX_MAX_CHAIN; i++) {
        eng->ctx[i].popup_t = 0u;
    }
    if (rc == 0) {
        eng->flash_save_cnt++;
        eng->ctx[0].popup_seg = SEG_S | SEG_DOT;
    } else {
        eng->ctx[0].popup_seg = SEG_E | SEG_DOT;
    }
    eng->ctx[0].popup_t = 900u;
}

static u8 slot_has_bypass(const u8 map[4])
{
    u32 b;
    for (b = 0; b < 4u; b++) {
        if (FX_BTN_TAP(map[b]) == FX_ACT_BYPASS || FX_BTN_HOLD(map[b]) == FX_ACT_BYPASS) {
            return 1u;
        }
    }
    return 0u;
}

static void chain_fill_default_btns(struct chain_slot *cs)
{
    u32 active_slots[FX_MAX_CHAIN];
    u32 n_act = 0u;
    u32 s, b;

    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        for (b = 0u; b < 4u; b++) {
            cs->btn_map[s][b] = 0u;
        }
        if (cs->fx_id[s] < FX_CATALOG_COUNT) {
            active_slots[n_act++] = s;
        }
    }

    if (n_act == 1u) {
        u32 s0 = active_slots[0];
        u8 n0 = FX_CATALOG[cs->fx_id[s0]].action_count;
        if (n0 > FX_MAX_ACTIONS) n0 = FX_MAX_ACTIONS;
        cs->btn_map[s0][0] = FX_BTN_PACK(FX_ACT_BYPASS, (n0 > 3u) ? FX_ACT_CUSTOM(3u) : FX_ACT_NONE);
        cs->btn_map[s0][1] = FX_BTN_PACK((n0 > 0u) ? FX_ACT_CUSTOM(0u) : FX_ACT_NONE,
                                         (n0 > 4u) ? FX_ACT_CUSTOM(4u) : FX_ACT_NONE);
        cs->btn_map[s0][2] = FX_BTN_PACK((n0 > 1u) ? FX_ACT_CUSTOM(1u) : FX_ACT_NONE,
                                         (n0 > 5u) ? FX_ACT_CUSTOM(5u) : FX_ACT_NONE);
        cs->btn_map[s0][3] = FX_BTN_PACK((n0 > 2u) ? FX_ACT_CUSTOM(2u) : FX_ACT_NONE,
                                         (n0 > 6u) ? FX_ACT_CUSTOM(6u) : FX_ACT_NONE);
    } else if (n_act == 2u) {
        u32 s0 = active_slots[0], s1 = active_slots[1];
        u8 n0 = FX_CATALOG[cs->fx_id[s0]].action_count;
        u8 n1 = FX_CATALOG[cs->fx_id[s1]].action_count;
        if (n0 > FX_MAX_ACTIONS) n0 = FX_MAX_ACTIONS;
        if (n1 > FX_MAX_ACTIONS) n1 = FX_MAX_ACTIONS;
        cs->btn_map[s0][0] = FX_BTN_PACK(FX_ACT_BYPASS, FX_ACT_FOCUS);
        cs->btn_map[s0][2] = FX_BTN_PACK((n0 > 0u) ? FX_ACT_CUSTOM(0u) : FX_ACT_NONE,
                                         (n0 > 1u) ? FX_ACT_CUSTOM(1u) : FX_ACT_NONE);
        cs->btn_map[s1][1] = FX_BTN_PACK(FX_ACT_BYPASS, FX_ACT_FOCUS);
        cs->btn_map[s1][3] = FX_BTN_PACK((n1 > 0u) ? FX_ACT_CUSTOM(0u) : FX_ACT_NONE,
                                         (n1 > 1u) ? FX_ACT_CUSTOM(1u) : FX_ACT_NONE);
    } else if (n_act >= 3u) {
        for (b = 0u; b < n_act && b < 4u; b++) {
            cs->btn_map[active_slots[b]][b] = FX_BTN_PACK(FX_ACT_BYPASS, FX_ACT_FOCUS);
        }
    }
    cs->flags |= (u8)CHAIN_FLAG_HAS_BTNS;
}

static void bank_activate_ex(struct engine_state *eng, u32 new_bank, u32 engage, u32 save_prev)
{
    struct chain_slot *cs;
    const struct fx_bank *bk;
    u8 active_mask, focus;
    u8 byp[FX_MAX_CHAIN];
    u32 s, i, c, disp_slot;
    int all_byp = 1;

    if (eng->store.count == 0u) {
        chain_store_load_defaults(&eng->store);
    }
    if (save_prev && eng->halves > CAL_HALVES + 1u && eng->ctx[0].bank < eng->store.count) {
        chain_snapshot_current(eng);
    }
    if (new_bank >= eng->store.count) {
        new_bank = 0u;
    }
    cs = &eng->store.chains[new_bank];
    if (!(cs->flags & CHAIN_FLAG_HAS_BTNS)) {
        chain_fill_default_btns(cs);
    }
    chain_build_bank(cs, &eng->cur_bank, &eng->ram_a_used, &eng->ram_b_used);
    bk = &eng->cur_bank;
    eng->ram_overflow_mask = bk->ram_overflow_mask;

    active_mask = bank_active_mask(bk);
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        if (bk->slots[s].process == 0) {
            byp[s] = 1u;
        } else if (engage) {
            if (cs->has_knobs_mask & (u8)(1u << s)) {
                byp[s] = (cs->bypass_mask & (u8)(1u << s)) ? 1u : 0u;
            } else {
                byp[s] = 0u;
            }
            if (!byp[s]) {
                all_byp = 0;
            }
        } else {
            byp[s] = 1u;
        }
    }
    if (engage == 2u && active_mask != 0u && all_byp) {
        for (s = 0u; s < FX_MAX_CHAIN; s++) {
            if (bk->slots[s].process != 0) {
                byp[s] = 0u;
            }
        }
    }
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        if (bk->slots[s].process != 0 && !slot_has_bypass(cs->btn_map[s])) {
            byp[s] = 0u;
        }
    }

    /* Zera apenas o state pequeno (FX_STATE_SIZE por slot); ram_a/ram_b ficam a cargo do init(). */
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        struct fx_ctx *cctx = &eng->ctx[s];
        const struct fx_bank_slot *bs = &bk->slots[s];
        mem_zero(eng->slot_state[s], FX_STATE_SIZE);
        cctx->state        = eng->slot_state[s];
        cctx->ram_a        = (void *)(FX_MEM_MAIN_ADDR + bs->ram_a_off);
        cctx->ram_b        = (void *)(FX_MEM_AUX_ADDR  + bs->ram_b_off);
        cctx->knob         = eng->knob_fx[s];
        cctx->knob_changed = bs->knobs;
        cctx->bank         = (u8)new_bank;
        cctx->bypassed     = byp[s];

        for (i = 0u; i < FX_MAX_ACTIONS; i++) {
            for (c = 0u; c < 3u; c++) {
                cctx->act_rgb[i][c] = 0u;
            }
        }
        if (s == 0u) {
            cctx->rgb[0] = bk->rgb[0];
            cctx->rgb[1] = bk->rgb[1];
            cctx->rgb[2] = bk->rgb[2];
        } else {
            const u8 *def = SLOT_DEFAULT_RGB[s % 5u];
            cctx->rgb[0] = def[0];
            cctx->rgb[1] = def[1];
            cctx->rgb[2] = def[2];
        }
        cctx->popup_t   = 0u;
        cctx->popup_seg = 0u;
        for (i = 0u; i < 4u; i++) {
            cctx->dbg[i] = 0u;
        }

        eng->wet_g[s] = (bs->process != 0 && !byp[s]) ? (4096 << 8) : 0;

        if (cs->has_knobs_mask & (u8)(1u << s)) {
            for (i = 0u; i < 16u; i++) {
                eng->knob_fx[s][i]        = (cs->knobs[s][i] <= 1023u) ? cs->knobs[s][i] : 512u;
                eng->fx_phys_anchor[s][i] = eng->knob_phys[i];
                eng->knob_last_ctrl[s][i] = eng->knob_fx[s][i];
            }
            eng->fx_locked_mask[s] = 0x7FFFu;
        } else {
            for (i = 0u; i < 16u; i++) {
                eng->knob_fx[s][i]        = eng->knob_phys[i];
                eng->fx_phys_anchor[s][i] = eng->knob_phys[i];
                eng->knob_last_ctrl[s][i] = eng->knob_phys[i];
            }
            eng->fx_locked_mask[s] = 0u;
        }
    }

    focus = (u8)(cs->knob_focus & active_mask);
    eng->knob_focus         = focus ? focus : (active_mask ? active_mask : FX_FOCUS_ALL);
    eng->midi_override_mask = 0u;
    disp_slot = first_focused_slot(eng, bk);
    for (i = 0u; i < 16u; i++) {
        eng->knob_shown[i] = eng->knob_fx[disp_slot][i];
    }
    eng->store.active_bank = (u8)new_bank;
    eng->show_timer        = 0u;
    eng->show_has_knob     = 0u;

    wdt_feed();
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        const struct fx_bank_slot *bs = &bk->slots[s];
        if (bs->init
            && bs->ram_a_off <= FX_MEM_MAIN_SIZE
            && bs->ram_a_bytes <= FX_MEM_MAIN_SIZE - bs->ram_a_off
            && bs->ram_b_off <= FX_MEM_AUX_SIZE
            && bs->ram_b_bytes <= FX_MEM_AUX_SIZE - bs->ram_b_off) {
            bs->init(&eng->ctx[s]);
            wdt_feed();
        }
    }

    if (bk->ram_overflow_mask != 0u) {
        eng->ctx[0].popup_seg = SEG_E | SEG_DOT;
        eng->ctx[0].popup_t   = 900u;
    }
}

static void bank_activate(struct engine_state *eng, u32 new_bank, u32 engage)
{
    bank_activate_ex(eng, new_bank, engage, 1u);
}

static void switch_bank_step(struct engine_state *eng, u32 delta)
{
    u32 count = eng->store.count ? (u32)eng->store.count : 1u;
    u32 next  = (eng->ctx[0].bank + delta) % count;
    bank_activate(eng, next, 1u);
    eng->bank_switches++;
    eng->combo_fired      = 1u;
    eng->ctx[0].popup_seg = eng->cur_bank.seg;
    eng->ctx[0].popup_t   = 900u;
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
    const struct fx_bank *bk = &eng->cur_bank;
    s32 dryL[FX_BLOCK_FRAMES], dryR[FX_BLOCK_FRAMES];
    s32 bufL[FX_BLOCK_FRAMES], bufR[FX_BLOCK_FRAMES];
    s32 master_tgt;
    u32 i;

    /* 1. Converte entrada I2S (24 bits) para Q15 (16 bits) e mede pico de entrada. */
    for (i = 0; i < FX_BLOCK_FRAMES; i++) {
        s32 in_s = have_rx ? (s24((u32)rx[2u * i]) >> 8) : 0;
        s32 ax = in_s < 0 ? -in_s : in_s;
        if (ax > eng->peak_in) eng->peak_in = ax;
        dryL[i] = bufL[i] = in_s;
        dryR[i] = bufR[i] = in_s;
    }

    master_tgt = bk->use_master ? ((s32)eng->knob_fx[0][KNOB_MASTER] * 8) : 4096;

    if (bk->slot_count <= 1u) {
        /* 2. Banco de efeito único (ou vazio). */
        u32 s0 = 0u;
        u32 s;
        struct fx_ctx *ctx;
        const struct fx_bank_slot *bs;
        s32 wet_tgt;

        for (s = 0u; s < FX_MAX_CHAIN; s++) {
            if (bk->slots[s].process != 0) {
                s0 = s;
                break;
            }
        }
        ctx = &eng->ctx[s0];
        bs  = &bk->slots[s0];

        if (!ctx->bypassed) {
            u16 changed = 0;
            for (i = 0; i < 15u; i++) {
                s32 diff = (s32)eng->knob_fx[s0][i] - (s32)eng->knob_last_ctrl[s0][i];
                if (diff >= 8 || diff <= -8) {
                    changed |= (u16)(1u << i);
                    eng->knob_last_ctrl[s0][i] = eng->knob_fx[s0][i];
                }
            }
            ctx->knob_changed |= changed;
            if (bs->control) bs->control(ctx);
            ctx->knob_changed = 0;
            if (bs->process) bs->process(ctx, bufL, bufR, FX_BLOCK_FRAMES);
        } else if (eng->wet_g[s0] > 256 && bs->process) {
            bs->process(ctx, bufL, bufR, FX_BLOCK_FRAMES);
        }

        /* 3. Aplica MASTER opcional + soft-clip + crossfade dry/wet; 4. integra USB Audio. */
        wet_tgt = ctx->bypassed ? 0 : 4096;

        for (i = 0; i < FX_BLOCK_FRAMES; i++) {
            s32 wetL = bufL[i];
            s32 wetR = bufR[i];
            s32 outL, outR, pk;

            eng->master_g   += ((master_tgt << 8) - eng->master_g)   >> 7;
            eng->wet_g[s0]  += ((wet_tgt << 8)    - eng->wet_g[s0])  >> 7;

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
                s32 wg = eng->wet_g[s0] >> 8;
                outL = dryL[i] + mq12(wetL - dryL[i], wg);
                outR = dryR[i] + mq12(wetR - dryR[i], wg);
            }
            if (ctx->bypassed) {
                pk = stereo_peak(outL, outR);
                if (pk > eng->peak_out) eng->peak_out = pk;
            }

            usb_audio_push_mic(outL, outR);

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
    } else {
        /* 2. Banco em cadeia (até FX_MAX_CHAIN slots em série com bypass independente). */
        s32 tmpL[FX_BLOCK_FRAMES], tmpR[FX_BLOCK_FRAMES];
        int any_active = 0;
        int any_wet = 0;
        u32 s;

        for (s = 0u; s < FX_MAX_CHAIN; s++) {
            const struct fx_bank_slot *bs = &bk->slots[s];
            struct fx_ctx *cctx = &eng->ctx[s];
            s32 wet_tgt = cctx->bypassed ? 0 : 4096;

            if (bs->process == 0) {
                eng->wet_g[s] = 0;
                continue;
            }

            if (!cctx->bypassed) {
                u16 changed = 0;
                any_active = 1;
                for (i = 0; i < 15u; i++) {
                    s32 diff = (s32)eng->knob_fx[s][i] - (s32)eng->knob_last_ctrl[s][i];
                    if (diff >= 8 || diff <= -8) {
                        changed |= (u16)(1u << i);
                        eng->knob_last_ctrl[s][i] = eng->knob_fx[s][i];
                    }
                }
                cctx->knob_changed |= changed;
                if (bs->control) bs->control(cctx);
                cctx->knob_changed = 0;
            }

            if (!cctx->bypassed || eng->wet_g[s] > 256) {
                any_wet = 1;
                for (i = 0; i < FX_BLOCK_FRAMES; i++) {
                    tmpL[i] = bufL[i];
                    tmpR[i] = bufR[i];
                }
                bs->process(cctx, tmpL, tmpR, FX_BLOCK_FRAMES);
                for (i = 0; i < FX_BLOCK_FRAMES; i++) {
                    s32 wg;
                    eng->wet_g[s] += ((wet_tgt << 8) - eng->wet_g[s]) >> 7;
                    wg = eng->wet_g[s] >> 8;
                    bufL[i] = bufL[i] + mq12(tmpL[i] - bufL[i], wg);
                    bufR[i] = bufR[i] + mq12(tmpR[i] - bufR[i], wg);
                }
            } else {
                for (i = 0; i < FX_BLOCK_FRAMES; i++) {
                    eng->wet_g[s] += ((wet_tgt << 8) - eng->wet_g[s]) >> 7;
                }
            }
        }

        /* 3. MASTER opcional + soft-clip + pico/clips; 4. integra USB Audio. */
        for (i = 0; i < FX_BLOCK_FRAMES; i++) {
            s32 outL = bufL[i];
            s32 outR = bufR[i];
            s32 pk;

            eng->master_g += ((master_tgt << 8) - eng->master_g) >> 7;
            if (bk->use_master && (any_active || any_wet)) {
                s32 mg = eng->master_g >> 8;
                outL = mq12(outL, mg);
                outR = mq12(outR, mg);
                pk = stereo_peak(outL, outR);
                if (pk > eng->peak_out) eng->peak_out = pk;
                if (pk > 32767) { eng->clips++; eng->clip_hold = 300u; }
                outL = soft_clip(outL);
                outR = soft_clip(outR);
            } else {
                pk = stereo_peak(outL, outR);
                if (pk > eng->peak_out) eng->peak_out = pk;
                if (any_active && pk > 32767) { eng->clips++; eng->clip_hold = 300u; }
            }

            usb_audio_push_mic(outL, outR);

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
    ui_mask  = focused_ui_mask(eng, &eng->cur_bank);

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
            const struct fx_bank *bk = &eng->cur_bank;
            u16 disp_val;
            if (q10 > 1023u) q10 = 1023u;
            eng->knob_phys[slot] = (u16)q10;
            if (eng->midi_override_mask & (u16)(1u << slot)) {
                s32 move = (s32)q10 - (s32)eng->midi_phys_anchor[slot];
                if (move >= 32 || move <= -32) {
                    eng->midi_override_mask &= (u16)~(1u << slot);
                    eng->knob_val[slot] = (u16)q10;
                }
            } else {
                eng->knob_val[slot] = (u16)q10;
            }

            /* Atualiza knob_fx[s] respeitando foco (bitmask) e soft-takeover. */
            if (!(eng->midi_override_mask & (u16)(1u << slot))) {
                u32 e;
                if (slot == KNOB_MASTER) {
                    for (e = 0u; e < FX_MAX_CHAIN; e++) {
                        eng->knob_fx[e][slot] = (u16)q10;
                        eng->fx_locked_mask[e] &= (u16)~(1u << slot);
                    }
                } else {
                    for (e = 0u; e < FX_MAX_CHAIN; e++) {
                        if (bk->slots[e].process == 0) continue;
                        if (bk->slot_count > 1u && !(eng->knob_focus & (u8)(1u << e))) continue;
                        if (eng->fx_locked_mask[e] & (u16)(1u << slot)) {
                            s32 mv = (s32)q10 - (s32)eng->fx_phys_anchor[e][slot];
                            if (mv >= 32 || mv <= -32) {
                                eng->fx_locked_mask[e] &= (u16)~(1u << slot);
                                eng->knob_fx[e][slot] = (u16)q10;
                            }
                        } else {
                            eng->knob_fx[e][slot] = (u16)q10;
                        }
                    }
                }
            }

            /* Mostra o valor no display quando um knob ativo gira de forma perceptível. */
            disp_val = eng->knob_fx[first_focused_slot(eng, bk)][slot];
            if (eng->halves > CAL_HALVES + 1u && slot != KNOB_NC && (ui_mask & (u16)(1u << slot))) {
                s32 diff = (s32)disp_val - (s32)eng->knob_shown[slot];
                if (diff > 24 || diff < -24) {
                    eng->knob_shown[slot] = disp_val;
                    eng->show_timer       = SHOW_HALVES;
                    eng->show_slot        = slot;
                    eng->show_has_knob    = 1u;
                }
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
    raw[0] = !((ia >> 10) & 1u);
    raw[1] = !((ih >> 9)  & 1u);
    raw[2] = !((ih >> 8)  & 1u);
    raw[3] = !((ih >> 6)  & 1u);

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

/* Alterna o foco dos knobs físicos em bancos em cadeia (bitmask por slot).
 * Ao devolver foco a um efeito, trava seus knobs na posição atual (soft-takeover)
 * até que o potenciômetro físico se mova >= 32 contagens ADC. */
static void set_knob_focus_ex(struct engine_state *eng, u8 new_focus, int show_popup)
{
    const struct fx_bank *bk = &eng->cur_bank;
    u32 e, k, disp_slot;
    u8 active = bank_active_mask(bk);

    new_focus &= FX_FOCUS_ALL;
    if (active != 0u) {
        new_focus &= active;
        if (new_focus == 0u) {
            new_focus = active;
        }
    } else if (new_focus == 0u) {
        new_focus = FX_FOCUS_ALL;
    }

    for (e = 0u; e < FX_MAX_CHAIN; e++) {
        u8 bit = (u8)(1u << e);
        if ((new_focus & bit) && !(eng->knob_focus & bit)) {
            for (k = 0u; k < 15u; k++) {
                eng->fx_phys_anchor[e][k] = eng->knob_phys[k];
            }
            eng->fx_locked_mask[e] = 0x7FFFu;
        }
    }
    eng->knob_focus = new_focus;
    disp_slot = first_focused_slot(eng, bk);
    for (k = 0u; k < 15u; k++) {
        eng->knob_shown[k] = ((new_focus & (u8)(new_focus - 1u)) == 0u)
                             ? eng->knob_fx[disp_slot][k]
                             : eng->knob_val[k];
    }
    if (show_popup) {
        eng->show_has_knob = 0u;
        for (e = 1u; e < FX_MAX_CHAIN; e++) {
            eng->ctx[e].popup_t = 0u;
        }
        if ((new_focus & (u8)(new_focus - 1u)) == 0u) {
            u32 s = 0u;
            while (s < FX_MAX_CHAIN && !(new_focus & (u8)(1u << s))) s++;
            eng->ctx[0].popup_seg = (s + 1u < 10u) ? DIG[s + 1u] : eng->cur_bank.seg;
        } else {
            eng->ctx[0].popup_seg = eng->cur_bank.seg;
        }
        eng->ctx[0].popup_t = 550u;
    }
}

static void set_knob_focus(struct engine_state *eng, u8 new_focus)
{
    set_knob_focus_ex(eng, new_focus, 1);
}

static void execute_slot_action(struct engine_state *eng, u32 slot, u8 act)
{
    const struct fx_bank *bk = &eng->cur_bank;
    struct fx_ctx *c;
    const struct fx_bank_slot *bs;

    if (slot >= FX_MAX_CHAIN) return;
    c  = &eng->ctx[slot];
    bs = &bk->slots[slot];

    if (act == FX_ACT_NONE) {
        return;
    } else if (act == FX_ACT_BYPASS) {
        c->bypassed ^= 1u;
        eng->store_dirty = 1u;
    } else if (act == FX_ACT_FOCUS) {
        if (bk->slot_count > 1u) {
            u8 bit = (u8)(1u << slot);
            u8 active = bank_active_mask(bk);
            set_knob_focus(eng, (eng->knob_focus == bit) ? active : bit);
        }
    } else if (act >= FX_ACT_CUSTOM_BASE) {
        u32 idx = (u32)(act - FX_ACT_CUSTOM_BASE);
        if (!c->bypassed && bs->actions && idx < (u32)bs->action_count && bs->actions[idx]) {
            bs->actions[idx](c);
        }
    }
}

static void dispatch_footswitch_tap(struct engine_state *eng, u32 btn)
{
    const struct fx_bank *bk = &eng->cur_bank;
    const struct chain_slot *cs;
    u32 s;
    if (btn >= 4u || eng->ctx[0].bank >= eng->store.count) return;
    cs = &eng->store.chains[eng->ctx[0].bank];
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        if (bk->slots[s].process != 0) {
            execute_slot_action(eng, s, FX_BTN_TAP(cs->btn_map[s][btn]));
        }
    }
}

static int dispatch_footswitch_hold(struct engine_state *eng, u32 btn)
{
    const struct fx_bank *bk = &eng->cur_bank;
    const struct chain_slot *cs;
    u32 s;
    int any = 0;
    if (btn >= 4u || eng->ctx[0].bank >= eng->store.count) return 0;
    cs = &eng->store.chains[eng->ctx[0].bank];
    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        if (bk->slots[s].process != 0) {
            u8 act = FX_BTN_HOLD(cs->btn_map[s][btn]);
            if (act != FX_ACT_NONE) {
                execute_slot_action(eng, s, act);
                any = 1;
            }
        }
    }
    return any;
}

static u8 calc_cpu_pct(u32 spins, u32 idle0)
{
    u32 idle_pct;
    if (idle0 == 0u) return 0u;
    if (spins >= idle0) return 0u;
    if (spins <= 42949672u) {
        idle_pct = (spins * 100u) / idle0;
    } else {
        u32 d = idle0 / 100u;
        idle_pct = d ? (spins / d) : 0u;
    }
    if (idle_pct > 100u) idle_pct = 100u;
    return (u8)(100u - idle_pct);
}

static void send_save_ack(const struct engine_state *eng)
{
    u8 m[12];
    m[0]  = 0xF0u;
    m[1]  = 0x7Du;
    m[2]  = 0x54u;
    m[3]  = 0x47u;
    m[4]  = 0x13u;
    m[5]  = (u8)(eng->flash_save_rc & 0x7Fu);
    m[6]  = (u8)(eng->store.count & 0x7Fu);
    m[7]  = (u8)(eng->ctx[0].bank & 0x7Fu);
    m[8]  = (u8)(eng->flash_save_cnt & 0x7Fu);
    m[9]  = (u8)(eng->store_dirty & 0x7Fu);
    m[10] = (u8)(FX_CATALOG_COUNT & 0x7Fu);
    m[11] = 0xF7u;
    midi_out_sysex(m, (u32)sizeof(m));
}

static void send_telemetry(const struct engine_state *eng)
{
    u8 m[29];
    u32 ra_kb = (eng->ram_a_used + 1023u) >> 10;
    u32 rb_kb = (eng->ram_b_used + 1023u) >> 10;
    u32 sram  = eng->sram_used;
    u32 ovr   = eng->overruns > 127u ? 127u : eng->overruns;
    u32 clp   = eng->clips > 127u ? 127u : eng->clips;
    u32 p_in  = ((u32)eng->peak_in * 100u) >> 15;
    u32 p_out = ((u32)eng->peak_out * 100u) >> 15;
    u8 flags = 0u;

    if (p_in > 100u)  p_in  = 100u;
    if (p_out > 100u) p_out = 100u;
    if (eng->ctx[0].bypassed) flags |= 1u;
#if FX_MAX_CHAIN > 1u
    if (eng->ctx[1].bypassed) flags |= 2u;
#endif
    if (eng->store_dirty) flags |= 4u;
    if (eng->cur_bank.use_master) flags |= 8u;
    flags |= (u8)((eng->knob_focus & 3u) << 4);

    m[0]  = 0xF0u;
    m[1]  = 0x7Du;
    m[2]  = 0x54u;
    m[3]  = 0x47u;
    m[4]  = 0x15u;
    m[5]  = (u8)(eng->cpu_cur_pct & 0x7Fu);
    m[6]  = (u8)(eng->cpu_avg_pct & 0x7Fu);
    m[7]  = (u8)(eng->cpu_peak_pct & 0x7Fu);
    m[8]  = (u8)ovr;
    m[9]  = (u8)clp;
    m[10] = (u8)(ra_kb & 0x7Fu);
    m[11] = (u8)((ra_kb >> 7) & 0x7Fu);
    m[12] = (u8)(rb_kb & 0x7Fu);
    m[13] = (u8)((rb_kb >> 7) & 0x7Fu);
    m[14] = (u8)(sram & 0x7Fu);
    m[15] = (u8)((sram >> 7) & 0x7Fu);
    m[16] = (u8)(eng->store.count & 0x7Fu);
    m[17] = (u8)(eng->ctx[0].bank & 0x7Fu);
    m[18] = (u8)(flags & 0x7Fu);
    m[19] = (u8)(eng->flash_save_cnt & 0x7Fu);
    m[20] = (u8)(eng->flash_boot_rc & 0x7Fu);
    m[21] = (u8)(eng->flash_save_rc & 0x7Fu);
    m[22] = (u8)(FX_CATALOG_COUNT & 0x7Fu);
    m[23] = (u8)(p_in & 0x7Fu);
    m[24] = (u8)(p_out & 0x7Fu);
    m[25] = (u8)(FX_NUM_BANKS & 0x7Fu);
    m[26] = (u8)(eng->ram_overflow_mask & 0x7Fu);
    m[27] = (u8)(FX_MAX_CHAIN & 0x7Fu);
    m[28] = 0xF7u;
    midi_out_sysex(m, (u32)sizeof(m));
}

/* Consome mensagens MIDI CC e SysEx (F0 7D 54 47 <cmd> ... F7) enviadas pelo PC via USB-MIDI.
 *   CC 20..34  : knob 0..14 (MSB 7 bits -> 0..1023)
 *   CC 52..66  : knob 0..14 (refinamento LSB 3 bits)
 *   CC 102     : selecionar banco (0..store.count-1)
 *   CC 103     : bypass (2*s / 2*s+1 = slot s on/off, 63=todos on, >=64=todos off)
 *   CC 104     : tap virtual A..D (0..3)
 *   CC 105     : hold virtual A..D (0..3)
 *   CC 106     : devolver controle ao físico (0..14 ou 127 = todos)
 *   CC 107     : foco absoluto de knobs em cadeia (bitmask 1..FX_FOCUS_ALL)
 *   SysEx 0x01 : SET_CHAIN legado 2 slots
 *   SysEx 0x02 : SET_CHAIN_KNOBS (idx, slot, 15 pares msb7/lsb3)
 *   SysEx 0x03 : SAVE_STORE (snapshot manual + popup S. + ACK 0x13)
 *   SysEx 0x04 : LOAD_DEFAULTS (carrega FX_DEFAULT_CHAINS + salva + ACK 0x13)
 *   SysEx 0x05 : GET_TELEMETRY (responde 0x15 com CPU, RAM_A, RAM_B, SRAM, cadeias)
 *   SysEx 0x06 : SET_CHAIN_BTNS legado 2 slots
 *   SysEx 0x07 : SET_CHAIN_SLOTS (idx, count, seg_lo, seg_hi, r>>1, g>>1, b>>1, flags, bypass_mask, focus, n_slots, fx_id[...])
 *   SysEx 0x08 : SET_SLOT_BTNS (idx, slot, 8 bytes tap/hold de A..D) */
static void process_app_sysex(struct engine_state *eng)
{
    u8 sx[SX_MAX];
    u32 len;

    while (app_sx_pop(sx, &len)) {
        if (len >= 6u && sx[0] == 0xF0u && sx[1] == 0x7Du && sx[2] == 0x54u && sx[3] == 0x47u) {
            u8 cmd = sx[4];
            if (cmd == 0x01u && len >= 17u) {
                u8 idx   = sx[5];
                u8 count = sx[6];
                if (count >= 1u && count <= FX_MAX_BANKS && idx < count) {
                    struct chain_slot *cs = &eng->store.chains[idx];
                    struct chain_slot cand;
                    u8 prev_count = eng->store.count;
                    u8 ovf = 0u;
                    u8 had_btns = (idx < prev_count && (cs->flags & CHAIN_FLAG_HAS_BTNS)) ? 1u : 0u;
                    u32 s;

                    if (idx < prev_count) {
                        copy_bytes(&cand, cs, sizeof(cand));
                    } else {
                        mem_zero(&cand, sizeof(cand));
                        for (s = 0u; s < FX_MAX_CHAIN; s++) {
                            cand.fx_id[s] = FX_ID_NONE;
                        }
                    }

                    cand.fx_id[0] = (sx[7] == 0x7Fu) ? FX_ID_NONE : sx[7];
                    if (FX_MAX_CHAIN > 1u) {
                        cand.fx_id[1] = (sx[8] == 0x7Fu) ? FX_ID_NONE : sx[8];
                    }
                    for (s = 2u; s < FX_MAX_CHAIN; s++) {
                        cand.fx_id[s] = FX_ID_NONE;
                    }
                    cand.seg    = (u8)((sx[9] & 0x0Fu) | ((sx[10] & 0x0Fu) << 4));
                    cand.rgb[0] = (u8)((sx[11] & 0x7Fu) << 1);
                    cand.rgb[1] = (u8)((sx[12] & 0x7Fu) << 1);
                    cand.rgb[2] = (u8)((sx[13] & 0x7Fu) << 1);
                    cand.flags  = (u8)(sx[14] & CHAIN_FLAG_MASTER);
                    cand.bypass_mask = 0u;
                    if (sx[14] & (1u << 1)) cand.bypass_mask |= 1u;
                    if (FX_MAX_CHAIN > 1u && (sx[14] & (1u << 2))) cand.bypass_mask |= 2u;
                    cand.knob_focus = (sx[15] >= 1u && sx[15] <= FX_FOCUS_ALL) ? sx[15] : FX_FOCUS_ALL;

                    if (!chain_check_ram(&cand, 0, 0, &ovf)) {
                        eng->ram_overflow_mask = ovf;
                        eng->ram_ovf_rejects++;
                        eng->ctx[0].popup_seg = SEG_E | SEG_DOT;
                        eng->ctx[0].popup_t   = 900u;
                        send_telemetry(eng);
                        continue;
                    }

                    for (s = 0u; s < FX_MAX_CHAIN; s++) {
                        if (idx >= prev_count || cs->fx_id[s] != cand.fx_id[s]) {
                            cand.has_knobs_mask &= (u8)~(1u << s);
                            if (idx >= prev_count) {
                                mem_zero(cand.knobs[s], sizeof(cand.knobs[s]));
                            }
                        }
                    }

                    if (len >= 33u) {
                        u32 b;
                        for (s = 0u; s < 2u && s < FX_MAX_CHAIN; s++) {
                            for (b = 0u; b < 4u; b++) {
                                u8 t = sx[16u + s * 8u + b * 2u];
                                u8 h = sx[16u + s * 8u + b * 2u + 1u];
                                if (t >= FX_ACT_COUNT) t = FX_ACT_NONE;
                                if (h >= FX_ACT_COUNT) h = FX_ACT_NONE;
                                cand.btn_map[s][b] = FX_BTN_PACK(t, h);
                            }
                        }
                        cand.flags |= (u8)CHAIN_FLAG_HAS_BTNS;
                    } else if (had_btns) {
                        cand.flags |= (u8)CHAIN_FLAG_HAS_BTNS;
                    } else {
                        chain_fill_default_btns(&cand);
                    }

                    copy_bytes(cs, &cand, sizeof(cand));
                    eng->store.count = count;
                    chain_store_update_crc(&eng->store);
                    eng->store_dirty = 1u;
                    if (idx == eng->ctx[0].bank || eng->ctx[0].bank >= eng->store.count) {
                        u32 target = (eng->ctx[0].bank >= eng->store.count) ? 0u : (u32)eng->ctx[0].bank;
                        u32 engage = eng->ctx[0].bypassed ? 0u : 1u;
                        bank_activate_ex(eng, target, engage, 0u);
                    }
                }
            } else if (cmd == 0x07u && len >= 17u) {
                u8 idx     = sx[5];
                u8 count   = sx[6];
                u8 n_slots = sx[15];
                if (count >= 1u && count <= FX_MAX_BANKS && idx < count
                    && n_slots <= FX_MAX_CHAIN && len >= (u32)(17u + n_slots)) {
                    struct chain_slot *cs = &eng->store.chains[idx];
                    struct chain_slot cand;
                    u8 prev_count = eng->store.count;
                    u8 ovf = 0u;
                    u32 s;

                    if (idx < prev_count) {
                        copy_bytes(&cand, cs, sizeof(cand));
                    } else {
                        mem_zero(&cand, sizeof(cand));
                    }
                    for (s = 0u; s < FX_MAX_CHAIN; s++) {
                        if (s < (u32)n_slots) {
                            u8 raw_id = sx[16u + s];
                            cand.fx_id[s] = (raw_id == 0x7Fu) ? FX_ID_NONE : raw_id;
                        } else {
                            cand.fx_id[s] = FX_ID_NONE;
                        }
                    }
                    cand.seg         = (u8)((sx[7] & 0x0Fu) | ((sx[8] & 0x0Fu) << 4));
                    cand.rgb[0]      = (u8)((sx[9] & 0x7Fu) << 1);
                    cand.rgb[1]      = (u8)((sx[10] & 0x7Fu) << 1);
                    cand.rgb[2]      = (u8)((sx[11] & 0x7Fu) << 1);
                    cand.flags       = (u8)(sx[12] & CHAIN_FLAG_MASTER);
                    cand.bypass_mask = (u8)(sx[13] & FX_FOCUS_ALL);
                    cand.knob_focus  = (sx[14] >= 1u && sx[14] <= FX_FOCUS_ALL) ? sx[14] : FX_FOCUS_ALL;

                    if (!chain_check_ram(&cand, 0, 0, &ovf)) {
                        eng->ram_overflow_mask = ovf;
                        eng->ram_ovf_rejects++;
                        eng->ctx[0].popup_seg = SEG_E | SEG_DOT;
                        eng->ctx[0].popup_t   = 900u;
                        send_telemetry(eng);
                        continue;
                    }

                    for (s = 0u; s < FX_MAX_CHAIN; s++) {
                        if (idx >= prev_count || cs->fx_id[s] != cand.fx_id[s]) {
                            cand.has_knobs_mask &= (u8)~(1u << s);
                            if (idx >= prev_count) {
                                mem_zero(cand.knobs[s], sizeof(cand.knobs[s]));
                            }
                        }
                    }
                    if (!(idx < prev_count && (cs->flags & CHAIN_FLAG_HAS_BTNS))) {
                        chain_fill_default_btns(&cand);
                    } else {
                        cand.flags |= (u8)CHAIN_FLAG_HAS_BTNS;
                    }

                    copy_bytes(cs, &cand, sizeof(cand));
                    eng->store.count = count;
                    chain_store_update_crc(&eng->store);
                    eng->store_dirty = 1u;
                    if (idx == eng->ctx[0].bank || eng->ctx[0].bank >= eng->store.count) {
                        u32 target = (eng->ctx[0].bank >= eng->store.count) ? 0u : (u32)eng->ctx[0].bank;
                        bank_activate_ex(eng, target, 1u, 0u);
                    }
                }
            } else if (cmd == 0x06u && len >= 23u) {
                u8 idx = sx[5];
                if (idx < eng->store.count) {
                    struct chain_slot *cs = &eng->store.chains[idx];
                    u32 s, b;
                    for (s = 0u; s < 2u && s < FX_MAX_CHAIN; s++) {
                        for (b = 0u; b < 4u; b++) {
                            u8 t = sx[6u + s * 8u + b * 2u];
                            u8 h = sx[6u + s * 8u + b * 2u + 1u];
                            if (t >= FX_ACT_COUNT) t = FX_ACT_NONE;
                            if (h >= FX_ACT_COUNT) h = FX_ACT_NONE;
                            cs->btn_map[s][b] = FX_BTN_PACK(t, h);
                        }
                    }
                    cs->flags |= (u8)CHAIN_FLAG_HAS_BTNS;
                    chain_store_update_crc(&eng->store);
                    eng->store_dirty = 1u;
                    if (idx == eng->ctx[0].bank) {
                        for (s = 0u; s < FX_MAX_CHAIN; s++) {
                            if (eng->cur_bank.slots[s].process != 0 && !slot_has_bypass(cs->btn_map[s])) {
                                eng->ctx[s].bypassed = 0u;
                            }
                        }
                    }
                }
            } else if (cmd == 0x08u && len >= 16u) {
                u8 idx  = sx[5];
                u8 slot = sx[6];
                if (idx < eng->store.count && slot < FX_MAX_CHAIN) {
                    struct chain_slot *cs = &eng->store.chains[idx];
                    u32 b;
                    for (b = 0u; b < 4u; b++) {
                        u8 t = sx[7u + b * 2u];
                        u8 h = sx[7u + b * 2u + 1u];
                        if (t >= FX_ACT_COUNT) t = FX_ACT_NONE;
                        if (h >= FX_ACT_COUNT) h = FX_ACT_NONE;
                        cs->btn_map[slot][b] = FX_BTN_PACK(t, h);
                    }
                    cs->flags |= (u8)CHAIN_FLAG_HAS_BTNS;
                    chain_store_update_crc(&eng->store);
                    eng->store_dirty = 1u;
                    if (idx == eng->ctx[0].bank && eng->cur_bank.slots[slot].process != 0
                        && !slot_has_bypass(cs->btn_map[slot])) {
                        eng->ctx[slot].bypassed = 0u;
                    }
                }
            } else if (cmd == 0x02u && len >= 38u) {
                u8 idx  = sx[5];
                u8 slot = sx[6];
                if (idx < eng->store.count && slot < FX_MAX_CHAIN) {
                    struct chain_slot *cs = &eng->store.chains[idx];
                    u16 *dst = cs->knobs[slot];
                    u32 k;
                    for (k = 0u; k < 15u; k++) {
                        u16 msb = sx[7u + k * 2u] & 0x7Fu;
                        u16 lsb = sx[8u + k * 2u] & 0x07u;
                        u16 val = (u16)((msb << 3) | lsb);
                        dst[k] = val;
                        if (idx == eng->ctx[0].bank) {
                            eng->knob_fx[slot][k] = val;
                            eng->fx_locked_mask[slot] &= (u16)~(1u << k);
                        }
                    }
                    cs->has_knobs_mask |= (u8)(1u << slot);
                    chain_store_update_crc(&eng->store);
                    eng->store_dirty = 1u;
                }
            } else if (cmd == 0x03u) {
                flash_store_save(eng);
                send_save_ack(eng);
            } else if (cmd == 0x04u) {
                chain_store_load_defaults(&eng->store);
                bank_activate_ex(eng, 0u, 1u, 0u);
                flash_store_save(eng);
                send_save_ack(eng);
            } else if (cmd == 0x05u) {
                send_telemetry(eng);
            }
        }
    }
}

static void process_midi_in(struct engine_state *eng)
{
    uint32_t pkt;
    process_app_sysex(eng);
    while (midi_in_pop(&pkt)) {
        uint32_t cin = pkt & 0x0Fu;
        uint32_t st  = (pkt >> 8) & 0xFFu;
        uint32_t cc, val;

        if (cin != 0x0Bu || (st & 0xF0u) != 0xB0u) {
            continue;
        }
        cc  = (pkt >> 16) & 0x7Fu;
        val = (pkt >> 24) & 0x7Fu;

        if (cc >= 20u && cc <= 34u) {
            u32 slot = cc - 20u;
            u16 ui_mask = focused_ui_mask(eng, &eng->cur_bank);
            u16 new_val;
            u32 s;
            if (!(eng->midi_override_mask & (u16)(1u << slot))) {
                eng->midi_phys_anchor[slot] = eng->knob_phys[slot];
            }
            eng->midi_override_mask |= (u16)(1u << slot);
            new_val = (u16)((val << 3) | (val >> 4));
            eng->knob_val[slot] = new_val;
            for (s = 0u; s < FX_MAX_CHAIN; s++) {
                if (slot == KNOB_MASTER || (eng->knob_focus & (u8)(1u << s))) {
                    eng->knob_fx[s][slot] = new_val;
                    eng->fx_locked_mask[s] &= (u16)~(1u << slot);
                }
            }
            if (eng->halves > CAL_HALVES + 1u && (ui_mask & (u16)(1u << slot))) {
                eng->knob_shown[slot] = new_val;
                eng->show_timer       = SHOW_HALVES;
                eng->show_slot        = slot;
                eng->show_has_knob    = 1u;
            }
        } else if (cc >= 52u && cc <= 66u) {
            u32 slot = cc - 52u;
            u16 new_val;
            u32 s;
            if (!(eng->midi_override_mask & (u16)(1u << slot))) {
                eng->midi_phys_anchor[slot] = eng->knob_phys[slot];
            }
            eng->midi_override_mask |= (u16)(1u << slot);
            new_val = (u16)((eng->knob_val[slot] & ~7u) | (val & 7u));
            eng->knob_val[slot] = new_val;
            for (s = 0u; s < FX_MAX_CHAIN; s++) {
                if (slot == KNOB_MASTER || (eng->knob_focus & (u8)(1u << s))) {
                    eng->knob_fx[s][slot] = new_val;
                    eng->fx_locked_mask[s] &= (u16)~(1u << slot);
                }
            }
        } else if (cc == 102u) {
            if (val < eng->store.count) {
                bank_activate(eng, val, 1u);
                eng->bank_switches++;
                eng->ctx[0].popup_seg = eng->cur_bank.seg;
                eng->ctx[0].popup_t   = 900u;
            }
        } else if (cc == 103u) {
            u32 s;
            if (val < FX_MAX_CHAIN * 2u) {
                s = val >> 1;
                if (eng->cur_bank.slots[s].process != 0) {
                    eng->ctx[s].bypassed = (u8)(val & 1u);
                }
            } else if (val == 63u) {
                for (s = 0u; s < FX_MAX_CHAIN; s++) {
                    if (eng->cur_bank.slots[s].process != 0) {
                        eng->ctx[s].bypassed = 0u;
                    }
                }
            } else if (val >= 64u) {
                for (s = 0u; s < FX_MAX_CHAIN; s++) {
                    eng->ctx[s].bypassed = 1u;
                }
            }
        } else if (cc == 104u) {
            if (val < 4u) dispatch_footswitch_tap(eng, val);
        } else if (cc == 105u) {
            if (val < 4u) (void)dispatch_footswitch_hold(eng, val);
        } else if (cc == 106u) {
            if (val == 127u) {
                eng->midi_override_mask = 0u;
            } else if (val < 15u) {
                eng->midi_override_mask &= (u16)~(1u << val);
            }
        } else if (cc == 107u) {
            if (val >= 1u && val <= FX_FOCUS_ALL) {
                set_knob_focus_ex(eng, (u8)val, 0);
            }
        }
    }
}

static void handle_footswitch_actions(struct engine_state *eng)
{
    if (eng->sw_mask == 0u) {
        /* Ao soltar um único botão sem combo/hold: dispara on_tap(). */
        if (!eng->combo_latched && !eng->hold_fired && eng->hold_cnt > 0u) {
            dispatch_footswitch_tap(eng, eng->single_btn);
        }
        eng->combo_latched = 0u;
        eng->combo_fired   = 0u;
        eng->combo_cnt     = 0u;
        eng->hold_cnt      = 0u;
        eng->hold_fired    = 0u;
        eng->save_hold     = 0u;
        eng->save_fired    = 0u;
    } else if ((eng->sw_mask & (eng->sw_mask - 1u)) == 0u) {
        /* Exatamente 1 botão pressionado: conta tempo para on_hold(). */
        eng->save_hold     = 0u;
        eng->save_fired    = 0u;
        if (!eng->combo_latched) {
            if (eng->hold_cnt == 0u && !eng->hold_fired) {
                u32 btn = 0u;
                while (((eng->sw_mask >> btn) & 1u) == 0u) btn++;
                eng->single_btn = (u8)btn;
                eng->hold_cnt   = 1u;
            } else if (!eng->hold_fired) {
                if (eng->hold_cnt < HOLD_HALVES) {
                    eng->hold_cnt++;
                }
                if (eng->hold_cnt == HOLD_HALVES) {
                    if (dispatch_footswitch_hold(eng, eng->single_btn)) {
                        eng->hold_fired = 1u;
                    } else {
                        eng->hold_cnt = HOLD_HALVES + 1u; /* sem Hold mapeado: soltar ainda dispara Press */
                    }
                }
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
                u32 count = eng->store.count ? (u32)eng->store.count : 1u;
                switch_bank_step(eng, count - 1u);
            }
        } else {
            eng->combo_cnt = 0u;
        }
        if (eng->sw_mask == SW_COMBO_SAVE && !eng->save_fired) {
            if (++eng->save_hold >= SAVE_HALVES) {
                flash_store_save(eng);
                eng->save_fired = 1u;
            }
        } else if (eng->sw_mask != SW_COMBO_SAVE) {
            eng->save_hold  = 0u;
            eng->save_fired = 0u;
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
    u32 s;
    int any_on = 0;

    debounce_footswitches(eng);

    for (s = 0u; s < FX_MAX_CHAIN; s++) {
        if (eng->cur_bank.slots[s].process != 0 && !eng->ctx[s].bypassed) {
            any_on = 1;
            break;
        }
    }
    if (any_on && eng->ctx[0].bank < FX_MAX_BANKS) {
        eng->on_halves[eng->ctx[0].bank]++;
    }
    if (eng->halves > CAL_HALVES && !eng->ending) {
        handle_footswitch_actions(eng);
    }
    check_escape_combos(eng);
}

static int action_ring_color(const struct engine_state *eng, u32 slot, u8 act,
                             u32 *r_out, u32 *g_out, u32 *b_out)
{
    const struct fx_bank *bk = &eng->cur_bank;
    const struct fx_ctx *c;
    u32 r = 0u, g = 0u, b = 0u;

    if (act == FX_ACT_NONE || slot >= FX_MAX_CHAIN) {
        return 0;
    }
    c = &eng->ctx[slot];
    r = c->rgb[0]; g = c->rgb[1]; b = c->rgb[2];
    if ((r | g | b) == 0u) {
        if (slot == 0u) {
            r = bk->rgb[0]; g = bk->rgb[1]; b = bk->rgb[2];
        } else {
            const u8 *def = SLOT_DEFAULT_RGB[slot % 5u];
            r = def[0]; g = def[1]; b = def[2];
        }
    }

    if (act == FX_ACT_BYPASS) {
        if (c->bypassed) {
            r = r ? (r >> 3 ? r >> 3 : 4u) : 0u;
            g = g ? (g >> 3 ? g >> 3 : 4u) : 0u;
            b = b ? (b >> 3 ? b >> 3 : 4u) : 0u;
        }
        if (bk->slot_count > 1u && eng->knob_focus == (u8)(1u << slot) && ((eng->halves >> 7) & 1u)) {
            r >>= 3; g >>= 3; b >>= 3;
        }
        *r_out = r; *g_out = g; *b_out = b;
        return 1;
    }
    if (act == FX_ACT_FOCUS) {
        if (bk->slot_count > 1u && eng->knob_focus == (u8)(1u << slot)) {
            if ((eng->halves >> 7) & 1u) {
                r >>= 3; g >>= 3; b >>= 3;
            }
            *r_out = r; *g_out = g; *b_out = b;
            return 1;
        }
        return 0;
    }
    if (act >= FX_ACT_CUSTOM_BASE) {
        u32 idx = (u32)(act - FX_ACT_CUSTOM_BASE);
        if (!c->bypassed && idx < FX_MAX_ACTIONS) {
            r = c->act_rgb[idx][0]; g = c->act_rgb[idx][1]; b = c->act_rgb[idx][2];
            if ((r | g | b) != 0u) {
                *r_out = r; *g_out = g; *b_out = b;
                return 1;
            }
        }
    }
    return 0;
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
    if (!eng->ending && eng->ctx[0].bank < eng->store.count) {
        const struct fx_bank *bk = &eng->cur_bank;
        const struct chain_slot *cs = &eng->store.chains[eng->ctx[0].bank];
        int all_none = 1;
        u32 btn;
        for (btn = 0u; btn < 4u; btn++) {
            u32 r = 0u, g = 0u, b = 0u, s;
            int got = 0;
            int blink_focus = 0;

            for (s = 0u; s < FX_MAX_CHAIN; s++) {
                u8 t, h;
                if (bk->slots[s].process == 0) continue;
                t = FX_BTN_TAP(cs->btn_map[s][btn]);
                h = FX_BTN_HOLD(cs->btn_map[s][btn]);
                if (t || h) all_none = 0;
                if (!got && action_ring_color(eng, s, t, &r, &g, &b)) got = 1;
                if (h == FX_ACT_FOCUS && eng->knob_focus == (u8)(1u << s)) blink_focus = 1;
            }
            if (!got) {
                for (s = 0u; s < FX_MAX_CHAIN; s++) {
                    u8 h;
                    if (bk->slots[s].process == 0) continue;
                    h = FX_BTN_HOLD(cs->btn_map[s][btn]);
                    if (!got && action_ring_color(eng, s, h, &r, &g, &b)) got = 1;
                }
            }
            if (got && ((eng->halves >> 7) & 1u) && bk->slot_count > 1u && blink_focus) {
                r >>= 3; g >>= 3; b >>= 3;
            }
            if (got) {
                set_ring(eng->rgb_frame, btn, r, g, b);
            }
        }
        if (all_none && bk->slots[0].process != 0 && !eng->ctx[0].bypassed) {
            set_ring(eng->rgb_frame, 0u, bk->rgb[0], bk->rgb[1], bk->rgb[2]);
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
    const struct fx_bank *bk = &eng->cur_bank;
    u32 word, seg, i, s;

    if (eng->halves <= CAL_HALVES) {
        word = 0;
    } else if (eng->ending) {
        word = PANEL_LED_STATUS;
    } else {
        int any_popup = 0;
        u32 pop_slot = 0u;
        for (s = 0u; s < FX_MAX_CHAIN; s++) {
            if (eng->ctx[s].popup_t) {
                if (!any_popup || (eng->knob_focus & (u8)(1u << s))) {
                    pop_slot = s;
                }
                any_popup = 1;
            }
        }
        if (any_popup) {
            seg = eng->ctx[pop_slot].popup_seg;
            any_popup = 0;
            for (s = 0u; s < FX_MAX_CHAIN; s++) {
                if (eng->ctx[s].popup_t) eng->ctx[s].popup_t--;
                if (eng->ctx[s].popup_t) any_popup = 1;
            }
            eng->show_timer = 0;
            if (eng->show_has_knob) {
                word = (1u << SLOT_LIGHT[eng->show_slot]) | PANEL_LED_KNOB | (seg << 16);
            } else {
                u16 mask = focused_ui_mask(eng, bk);
                word = PANEL_LED_BANK | (seg << 16);
                for (i = 0; i < 15u; i++) {
                    if (mask & (u16)(1u << i)) word |= 1u << SLOT_LIGHT[i];
                }
            }
            if (!any_popup) eng->show_has_knob = 0u;
        } else if (eng->show_timer) {
            u32 ds = first_focused_slot(eng, bk);
            u16 val = (bk->slot_count > 1u && (eng->knob_focus & (u8)(eng->knob_focus - 1u)) == 0u)
                      ? eng->knob_fx[ds][eng->show_slot]
                      : eng->knob_val[eng->show_slot];
            eng->show_timer--;
            seg  = DIG[(u32)val * 10u / 1024u];
            word = (1u << SLOT_LIGHT[eng->show_slot]) | PANEL_LED_KNOB | (seg << 16);
            if (eng->show_timer == 0u) eng->show_has_knob = 0u;
        } else {
            int all_byp = 1;
            for (s = 0u; s < FX_MAX_CHAIN; s++) {
                if (bk->slots[s].process != 0 && !eng->ctx[s].bypassed) {
                    all_byp = 0;
                    break;
                }
            }
            seg = all_byp ? SEG_DASH : bk->seg;
            if (eng->clip_hold) {
                eng->clip_hold--;
                seg |= SEG_DOT;
            }
            word = PANEL_LED_BANK | (seg << 16);
            if (!all_byp) {
                u16 mask = focused_ui_mask(eng, bk);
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
    {
        u32 s, any_on = 0u, byp_mask = 0u;
        for (s = 0u; s < FX_MAX_CHAIN; s++) {
            if (eng->cur_bank.slots[s].process != 0 && !eng->ctx[s].bypassed) any_on = 1u;
            if (eng->ctx[s].bypassed) byp_mask |= (1u << s);
        }
        o[29] = (u32)eng->peak_in;
        o[30] = (u32)eng->peak_out;
        o[31] = eng->clips;
        o[32] = any_on ? (1u << eng->ctx[0].bank) : 0u;
        o[46] = (u32)eng->ctx[0].bank | (byp_mask << 4);
    }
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
    o[47] = eng->bank_switches;
    for (i = 0; i < 4u; i++) {
        o[48u + i] = eng->ctx[0].dbg[i];
    }

    /* Valores filtrados atuais dos 16 knobs */
    for (i = 0; i < 16u; i++) {
        o[64u + i] = eng->knob_val[i];
    }

    /* Diagnóstico read-only da Flash NOR (SFC / SPI0) e estado do chain_store */
    o[80] = SFC_CON_REG;
    o[81] = SFCENC_CON_REG;
    o[82] = SFCENC_KEY_REG;
    o[83] = SPI0_CON_REG;
    o[84] = IOMAP_CON0;
    o[85] = IOMAP_CON1;
    o[86] = (u32)eng->store.count
          | ((u32)eng->store.active_bank << 8)
          | ((u32)eng->store_dirty << 16)
          | ((u32)FX_CATALOG_COUNT << 24);
    o[87] = eng->store.crc32;
    o[88] = eng->flash_jedec;
    o[89] = eng->flash_boot_rc;
    o[90] = eng->flash_save_rc;
    o[91] = eng->flash_save_cnt;
    o[92] = (u32)eng->ram_overflow_mask
          | ((u32)FX_MAX_CHAIN << 8)
          | ((eng->ram_ovf_rejects & 0xFFFFu) << 16);
}

void tg_cstart(void)
{
    extern u32 _ramtext_start[], _ramtext_end[], _ramtext_load[];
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

    /* Copia .ramtext (rotinas da Flash NOR), .data (deve estar vazio) e zera .bss. */
    for (src = _ramtext_load, dst = _ramtext_start; dst < _ramtext_end; src++, dst++) *dst = *src;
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
    for (i = 0; i < 16u; i++) {
        eng->knob_val[i]  = 512u;
        eng->knob_phys[i] = 512u;
    }
    {
        extern u32 _ramtext_start[], _bss_end[];
        eng->sram_used = (u32)((u8 *)_bss_end - (u8 *)_ramtext_start);
    }
    eng->spins_min  = 0xFFFFFFFFu;
    eng->shown_word = 0xFFFFFFFFu;
    eng->led_delay  = 200u;

    hw_init();
    flash_store_load(eng);
    bank_activate_ex(eng, eng->store.active_bank, 2u, 0u);   /* inicia na cadeia salva já ativada */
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
            const struct chain_slot *cs0 = &eng->store.chains[eng->ctx[0].bank];
            u32 s, ds = first_focused_slot(eng, &eng->cur_bank);
            for (s = 0u; s < FX_MAX_CHAIN; s++) {
                if (!(cs0->has_knobs_mask & (u8)(1u << s))) {
                    for (i = 0u; i < 16u; i++) {
                        eng->knob_fx[s][i]        = eng->knob_val[i];
                        eng->knob_last_ctrl[s][i] = eng->knob_val[i];
                    }
                }
                eng->ctx[s].knob_changed = eng->cur_bank.slots[s].knobs;
            }
            for (i = 0u; i < 16u; i++) {
                eng->knob_shown[i] = eng->knob_fx[ds][i];
            }
            eng->master_g = ((s32)eng->knob_fx[0][KNOB_MASTER] * 8) << 8;
            eng->idle_cal_avg = eng->idle_cal_sum / (CAL_HALVES - 9u);
            STAT[15] = eng->idle_cal_avg;
        } else {
            if (spins < eng->spins_min) eng->spins_min = spins;
            eng->spins_sum += spins;
            eng->spins_n++;
            eng->win_spins_sum += spins;
            eng->win_spins_n++;
            if (spins == 0u) eng->overruns++;
        }

        process_midi_in(eng);
        audio_process_block(eng, rx, tx, have_rx);
        usb_poll();
        if (eng->ending) break;

        scan_knobs(eng);
        scan_footswitches(eng);
        update_rings(eng);
        update_panel(eng);

        if ((eng->halves & 63u) == 0u) {
            if (eng->idle_cal_avg > 0u && eng->win_spins_n > 0u) {
                eng->cpu_cur_pct  = calc_cpu_pct(eng->win_spins_sum / eng->win_spins_n, eng->idle_cal_avg);
                eng->cpu_avg_pct  = eng->spins_n ? calc_cpu_pct(eng->spins_sum / eng->spins_n, eng->idle_cal_avg) : 0u;
                eng->cpu_peak_pct = calc_cpu_pct(eng->spins_min, eng->idle_cal_avg);
                eng->win_spins_sum = 0u;
                eng->win_spins_n   = 0u;
            }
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
