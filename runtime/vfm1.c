/* SPDX-License-Identifier: GPL-3.0-only */
/* The virtual FM-1: an FM-1 firmware's C code runs natively on the SmplTrek's DSP; its hardware is modelled here.
 *
 * Every access the firmware makes to an FM-1 address comes through vfm1_io() (tools/rewrite.py). Registers live in
 * plain memory; before an access hands out a register, its model sets what a read should see (the clock, the key
 * rows, "done" bits), and at the next access it compares the register with what it handed out: a change is a write,
 * and the model acts on it (a shift-register edge, a byte for the screen, an interrupt acknowledged).
 *
 * The firmware's main code runs on its own stack, resumed from the app's update() and paused at an access once its
 * time slice is up. Its interrupts (TIMER5, the 10 kHz tick; ALNK0, the audio half buffer) run from Enaga's audio
 * callback, unless the main code has them off at that moment.
 *
 * Hardware facts (addresses, the key matrix, the screen's controller) come from Felucca's HAL (Hügelton
 * Instruments, GPL-3.0-only) and the firmwares built on it. */
#include "vfm1.h"
#include "vfm1_io.h"

#include <stddef.h>
#include <stdint.h>

/* ---- memory: the FM-1's address ranges that firmwares touch */
#define IO_BASE 0x00000000u            /* peripheral registers 0x10000..0x5FFFF */
#define IO_SIZE 0x60000u
#define SRAM_BASE 0x01C00000u          /* RAM at fixed addresses: the vector table, records kept over a reset */
#define SRAM_SIZE 0x100000u
#define CORE_BASE 0x01EE0000u          /* the CPU's own registers: interrupt configuration, debug */
#define CORE_SIZE 0x20000u
#define XIP_BASE 0x02000000u           /* the flash read in place: flash offset off at XIP_BASE + off - 0x4000 */
#define FLASH_SIZE 0x400000u

static uint32_t io_mem[IO_SIZE / 4];
static uint32_t sram_mem[SRAM_SIZE / 4];
static uint32_t core_mem[CORE_SIZE / 4];
static uint8_t flash_mem[FLASH_SIZE];

#define IO32(a) io_mem[((a) - IO_BASE) / 4u]
#define CORE32(a) core_mem[((a) - CORE_BASE) / 4u]
#define SRAM32(a) sram_mem[((a) - SRAM_BASE) / 4u]

/* registers the models use */
#define T4_CNT 0x10804u
#define T5_CON 0x10900u
#define SPI1_CON 0x11D00u
#define SPI1_BUF 0x11D08u
#define SPI1_ADR 0x11D0Cu
#define SPI1_CNT 0x11D10u
#define ALNK_CON0 0x12E00u
#define ALNK_CON2 0x12E08u
#define ALNK_ADR3 0x12E1Cu
#define ALNK_LEN 0x12E20u
#define ADC_CON 0x13100u
#define ADC_RES 0x13104u
#define PORT(p) (0x50000u + (p) * 0x40u)
#define P_OUT 0x00u
#define P_IN 0x04u
enum { PA = 0, PB = 1, PC = 2 };
#define VEC_BASE 0x01C7FE00u
#define ICFG_BASE 0x1EEF100u
enum { IRQ_ALNK0 = 11, IRQ_TIMER5 = 63 };
#define BUF_SENTINEL 0xA5A5A500u        /* an SPI BUF as handed out, a byte read in its low byte: a byte written to it
                                         * (a full word store) always changes it */
#define SPI0_CON 0x11C00u               /* the flash's SPI */
#define SPI0_BUF 0x11C08u
#define SFC_CON 0x40200u                /* the flash controller (read in place): bit 31 busy */
#define PORTD_OUT 0x500C0u              /* PD0: the flash's CS#, low = selected */
#define CACHE_CON 0x1EEE008u            /* bit 14: the cache idle */
#define USB_CON1 0x11804u               /* the USB controller's register port: bit 15 done, the byte read in 7..0.
                                         * It answers, and every register reads 0: a cable, no host talking */

/* ---- time: TIMER4, 24 ticks a microsecond, from the audio blocks (each exactly 64 / 48 kHz = 32,000 ticks) and the
 * cycle counter within a block */
#define CPU_HZ 372000000u
#define TICKS_PER_BLOCK 32000u
static volatile uint32_t block_count, block_tscl;

static inline uint32_t tscl(void)
{
    uint32_t t;
    __asm__ volatile("mvc .s2 TSCL, %0" : "=b"(t));
    return t;
}

static uint32_t now_ticks(void)
{
    uint32_t n, t0, d;
    do {
        n = block_count;
        t0 = block_tscl;
        d = tscl() - t0;
    } while (n != block_count);
    if (d > 2u * (CPU_HZ / 750u)) d = 2u * (CPU_HZ / 750u);   /* (no more than two blocks: no overflow below) */
    d = (d * 4228u) >> 16;                     /* * 24 / 372: 24 ticks a microsecond, 372 cycles a microsecond */
    if (d >= TICKS_PER_BLOCK) d = TICKS_PER_BLOCK - 1u;
    return n * TICKS_PER_BLOCK + d;
}

/* ---- the firmware's main code on its own stack */
typedef struct { uint32_t a[6], b[4], b14, b15, b3; } ctx_t;   /* A10-A15, B10-B13, B14, B15, B3: as vfm1_switch */
void vfm1_switch(ctx_t *from, const ctx_t *to);
__asm__(
    "\t.text\n"
    "\t.global vfm1_switch\n"
    "vfm1_switch:\n"
    "\tstw .d1t1 A10, *+A4(0)\n"
    "\tstw .d1t1 A11, *+A4(4)\n"
    "\tstw .d1t1 A12, *+A4(8)\n"
    "\tstw .d1t1 A13, *+A4(12)\n"
    "\tstw .d1t1 A14, *+A4(16)\n"
    "\tstw .d1t1 A15, *+A4(20)\n"
    "\tstw .d1t2 B10, *+A4(24)\n"
    "\tstw .d1t2 B11, *+A4(28)\n"
    "\tstw .d1t2 B12, *+A4(32)\n"
    "\tstw .d1t2 B13, *+A4(36)\n"
    "\tstw .d1t2 B14, *+A4(40)\n"
    "\tstw .d1t2 B15, *+A4(44)\n"
    "\tstw .d1t2 B3, *+A4(48)\n"
    "\tldw .d2t1 *+B4(0), A10\n"
    "\tldw .d2t1 *+B4(4), A11\n"
    "\tldw .d2t1 *+B4(8), A12\n"
    "\tldw .d2t1 *+B4(12), A13\n"
    "\tldw .d2t1 *+B4(16), A14\n"
    "\tldw .d2t1 *+B4(20), A15\n"
    "\tldw .d2t2 *+B4(24), B10\n"
    "\tldw .d2t2 *+B4(28), B11\n"
    "\tldw .d2t2 *+B4(32), B12\n"
    "\tldw .d2t2 *+B4(36), B13\n"
    "\tldw .d2t2 *+B4(40), B14\n"
    "\tldw .d2t2 *+B4(48), B3\n"
    "\tldw .d2t2 *+B4(44), B15\n"
    "\tnop 4\n"
    "\tb .s2 B3\n"
    "\tnop 5\n");

#define FW_STACK_WORDS (192u * 1024u / 4u)    /* with Enaga's 16 KiB interrupt gap below the deepest frame */
static uint32_t fw_stack[FW_STACK_WORDS] __attribute__((aligned(8)));
static ctx_t app_ctx, fw_ctx;
static void (*fw_entry)(void);
static uint8_t fw_running, fw_done;
static uint32_t slice_end;                     /* TSCL */
static uint32_t yields;

static void fw_trampoline(void)
{
    fw_entry();
    fw_done = 1;
    for (;;) vfm1_switch(&fw_ctx, &app_ctx);
}

static void yield(void)
{
    yields++;
    vfm1_switch(&fw_ctx, &app_ctx);
}

/* ---- interrupts: ICFG's bit 9 (the main code's cli / sti) and bit 8 (the global enable), each source's enable in
 * ICFG(n); both bits set = interrupts on (as the SDK's cpu_irq_disabled reads them) */
#define IRQS_ON(v) (((v) & 0x300u) == 0x300u)
/* who is running: the main code (0), the audio interrupt, run from the app's main context ahead of the sound (1), or
 * TIMER5, from Enaga's audio callback (2), which can come in on top of either */
enum { LV_MAIN, LV_ALNK, LV_TIMER };
static volatile uint8_t level;
static volatile uint32_t icfg;
static uint32_t isr_calls[2], isr_skipped;

static void dispatch(uint32_t n)
{
    uint32_t cfg = CORE32(ICFG_BASE + 4u * (n >> 3)) >> ((n & 7u) * 4u);
    uint32_t h = SRAM32(VEC_BASE + 4u * n);
    if (!(cfg & 1u) || !h) return;
    ((void (*)(void))(uintptr_t)h)();
}

/* ---- the access hook: what is handed out, per level (main code, interrupt) */
typedef struct { uint32_t addr, old; } pending_t;
static pending_t pend[3];
static void on_write(uint32_t addr, uint32_t old, uint32_t v);

static void commit(pending_t *p)
{
    if (p->addr) {
        uint32_t v = IO32(p->addr);
        uint32_t a = p->addr;
        p->addr = 0;
        if (v != p->old) on_write(a, p->old, v);
    }
}

/* ---- the panel: a 74HC595 chain selects a column (PA4 data, PA3 shift, PA1 latch); rows read low when closed */
#define NCOL 11
static const int8_t KEYMAP[6][NCOL] = {
    {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1},
    { 5, 11,  4, 10,  3,  9,  2,  8, -1, -1, -1},
    {34, 35, 36, 37, 38, 40, 39, 13,  7,  6, 12},
    {23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33},
    { 0,  1, 15, 14, 17, 16, 19, 18, 20, 21, 22},
    {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1},
};
static const uint8_t ENCPOS[VFM1_NENC][4] = {   /* A at (col, row), B at (col, row) */
    {0, 0, 1, 0}, {2, 0, 3, 0}, {8, 1, 9, 1}, {8, 0, 9, 0}, {6, 0, 7, 0}, {4, 0, 5, 0}, {0, 5, 1, 5},
};
static uint32_t sr_shift, sr_latch = 0xFFFFu;
static volatile uint8_t ids_down[VFM1_NIDS];   /* the velocity each key is held at (1..127), 0 = up */
static volatile int32_t enc_queue[VFM1_NENC];  /* detents still to turn (main context adds, interrupts take) */
static uint8_t enc_phase[VFM1_NENC];           /* 0..3: the quadrature cycle, 0 = at rest */
static uint32_t enc_hold;

static uint32_t closed_rows(uint32_t col)
{
    static const uint8_t GRAY[4] = {0, 1, 3, 2};   /* bit0 A, bit1 B closed */
    uint32_t rows = 0, r, e;
    for (r = 0; r < 6u; r++) {
        int id = KEYMAP[r][col];
        if (id >= 0 && ids_down[id]) rows |= 1u << r;
    }
    for (e = 0; e < VFM1_NENC; e++) {
        uint32_t g = GRAY[enc_phase[e]];
        if ((g & 1u) && ENCPOS[e][0] == col) rows |= 1u << ENCPOS[e][1];
        if ((g & 2u) && ENCPOS[e][2] == col) rows |= 1u << ENCPOS[e][3];
    }
    return rows;
}

static void rows_to_ports(void)
{
    uint32_t col, rows = 0;
    for (col = 0; col < NCOL; col++)
        if (!(sr_latch & (1u << col))) rows |= closed_rows(col);
    /* rows: bit0 PA0, bits1-4 PA5-PA8, bit5 PB7; closed reads low, open high (pull-ups) */
    IO32(PORT(PA) + P_IN) = ~((rows & 1u) | ((rows & 0x1Eu) << 4));
    IO32(PORT(PB) + P_IN) = ~((rows & 0x20u) << 2);
}

static void enc_step(void)                     /* from the TIMER5 dispatch: one quadrature transition each 3 frames */
{
    uint32_t e;
    if (++enc_hold < 33u) return;
    enc_hold = 0;
    for (e = 0; e < VFM1_NENC; e++) {
        int32_t q = enc_queue[e];
        if (!q && !enc_phase[e]) continue;
        if (q > 0) enc_phase[e] = (uint8_t)((enc_phase[e] + 1u) & 3u);
        else if (q < 0) enc_phase[e] = (uint8_t)((enc_phase[e] + 3u) & 3u);
        else enc_phase[e] = (uint8_t)((enc_phase[e] + 1u) & 3u);   /* (never left mid-cycle) */
        if (!enc_phase[e] && q) enc_queue[e] = q > 0 ? q - 1 : q + 1;
    }
}

/* ---- the screen: an ST7789-class controller on SPI1; D/C on PC8 */
static uint16_t lcd[VFM1_LCD_W * VFM1_LCD_H];
static uint32_t lcd_writes;
static struct {
    uint8_t cmd, n, hi, phase, madctl;
    uint8_t arg[4];
    uint16_t xs, xe, ys, ye, x, y;
} st;

static void lcd_pixel(uint16_t px)
{
    uint32_t x = st.x, y = st.y;
    if (st.madctl & 0x20u) { uint32_t t = x; x = y; y = t; }
    if (st.madctl & 0x40u) x = VFM1_LCD_W - 1u - x;
    if (st.madctl & 0x80u) y = VFM1_LCD_H - 1u - y;
    if (x < VFM1_LCD_W && y < VFM1_LCD_H) {
        lcd[y * VFM1_LCD_W + x] = px;
        lcd_writes++;
    }
    if (++st.x > st.xe) {
        st.x = st.xs;
        if (++st.y > st.ye) st.y = st.ys;
    }
}

static void lcd_byte(uint32_t b, int data)
{
    if (!data) {
        st.cmd = (uint8_t)b;
        st.n = 0;
        if (b == 0x2Cu) { st.x = st.xs; st.y = st.ys; st.phase = 0; }
        if (b == 0x3Cu) st.phase = 0;
        return;
    }
    switch (st.cmd) {
    case 0x2A:
    case 0x2B:
        if (st.n < 4u) st.arg[st.n++] = (uint8_t)b;
        if (st.n == 4u) {
            uint16_t s = (uint16_t)(st.arg[0] << 8 | st.arg[1]), e = (uint16_t)(st.arg[2] << 8 | st.arg[3]);
            if (st.cmd == 0x2Au) { st.xs = s; st.xe = e; st.x = s; }
            else { st.ys = s; st.ye = e; st.y = s; }
        }
        break;
    case 0x36:
        st.madctl = (uint8_t)b;
        break;
    case 0x2C:
    case 0x3C:
        if (!st.phase) { st.hi = (uint8_t)b; st.phase = 1; }
        else { lcd_pixel((uint16_t)(st.hi << 8 | b)); st.phase = 0; }
        break;
    default:
        break;
    }
}

static void lcd_bytes(uint32_t adr, uint32_t n, int data)
{
    const uint8_t *p = (const uint8_t *)vfm1_io(adr);
    while (n--) lcd_byte(*p++, data);
}

/* ---- sound: ALNK0 plays two halves of LEN words (L, R int32, 24-bit) from ADR3; a FIFO at 44.1 kHz, then 48 kHz */
#define FIFO_FRAMES 4096u
static int32_t fifo[FIFO_FRAMES * 2];
static volatile uint32_t fifo_w, fifo_r;
static uint32_t phase_q16;                     /* the resampler's position between fifo_r and the next frame */
static uint32_t underruns, halves;

static uint32_t fifo_count(void) { return fifo_w - fifo_r; }

static int produce_half(void)
{
    uint32_t con0 = IO32(ALNK_CON0), len, half, i;
    const int32_t *buf;
    if (!(con0 & 0x800u)) return 0;            /* the DMA is off */
    len = IO32(ALNK_LEN) & 0xFFFFu;
    if (!len || len > 4096u) return 0;
    IO32(ALNK_CON0) = con0 ^ 0x8000u;          /* the DMA moves on to the other half */
    IO32(ALNK_CON2) |= 0x80u;                  /* a half is free */
    dispatch(IRQ_ALNK0);
    half = ((IO32(ALNK_CON0) >> 15) & 1u) ^ 1u;
    buf = (const int32_t *)vfm1_io(IO32(ALNK_ADR3)) + half * len;
    for (i = 0; i + 1u < len && fifo_count() < FIFO_FRAMES; i += 2u) {
        uint32_t w = fifo_w % FIFO_FRAMES;
        fifo[2u * w] = buf[i];
        fifo[2u * w + 1u] = buf[i + 1u];
        fifo_w++;
    }
    halves++;
    return 1;
}

/* ---- the flash: a SPI NOR chip on SPI0 (CS# on PD0), as the firmwares' flash drivers talk to it: JEDEC id,
 * status, write enable, erase (4, 32, 64 KiB), page program, read. Its contents are flash_mem, which the firmware
 * also reads in place through the XIP window. */
#define JEDEC_ID 0x856014u
static struct {
    uint8_t selected, wel, cmd, buf_rx;
    uint32_t n, addr;
} fl;
static uint32_t flash_writes;

static void flash_end(void)                    /* CS# up: an erase happens now */
{
    uint32_t size = fl.cmd == 0x20u ? 0x1000u : fl.cmd == 0x52u ? 0x8000u : fl.cmd == 0xD8u ? 0x10000u : 0u;
    if (size && fl.n >= 4u && fl.wel) {
        uint32_t a = (fl.addr & (FLASH_SIZE - 1u)) & ~(size - 1u), i;
        for (i = 0; i < size; i++) flash_mem[a + i] = 0xFFu;
        flash_writes++;
    }
    if ((size || fl.cmd == 0x02u) && fl.n >= 4u) fl.wel = 0;
    fl.n = 0;
}

static uint8_t flash_byte(uint8_t b)           /* one byte each way */
{
    uint8_t r = 0xFFu;
    uint32_t i = fl.n++;
    if (!fl.selected) return r;
    if (i == 0) {
        fl.cmd = b;
        if (b == 0x06u) fl.wel = 1;
        else if (b == 0x04u) fl.wel = 0;
        return r;
    }
    switch (fl.cmd) {
    case 0x9F: r = (uint8_t)(JEDEC_ID >> (8u * (3u - (i > 3u ? 3u : i)))); break;
    case 0x05: r = (uint8_t)(fl.wel << 1); break;
    case 0x35: case 0x15: r = 0; break;
    case 0x20: case 0x52: case 0xD8: case 0x02: case 0x03: case 0x0B:
        if (i <= 3u) { fl.addr = (fl.addr << 8) | b; break; }
        if (fl.cmd == 0x02u) {
            if (fl.wel) {
                uint32_t a = ((fl.addr & ~0xFFu) | ((fl.addr + i - 4u) & 0xFFu)) & (FLASH_SIZE - 1u);
                flash_mem[a] &= b;
                flash_writes++;
            }
        } else if (fl.cmd == 0x03u) {
            r = flash_mem[(fl.addr + i - 4u) & (FLASH_SIZE - 1u)];
        } else if (fl.cmd == 0x0Bu && i >= 5u) {
            r = flash_mem[(fl.addr + i - 5u) & (FLASH_SIZE - 1u)];
        }
        break;
    default: break;
    }
    return r;
}

/* ---- the ADC: the two analog key rows (PA7, PA8: felucca-bsp's velocity sensing) read for the column the panel
 * scan has selected, each key as its carbon pill would (lib/sense.c's numbers, measured on an FM-1): 1023 open,
 * seated 190 (the hardest) to 262 (the lightest) with the row pulled up, 450 to 1000 with it driven high. The top
 * row (PA6) through PA10, its LED line: a pressed key lifts it 27 (the lightest) to 44 (the hardest). The pot and
 * the battery read full. */
static uint32_t adc_value = 1023u;

static int selected_col(void)
{
    uint32_t col;
    for (col = 0; col < NCOL; col++)
        if (!(sr_latch & (1u << col))) return (sr_latch | (1u << col)) == 0xFFFFu ? (int)col : -1;
    return -1;
}

static uint32_t adc_read(uint32_t ch)
{
    int col = selected_col();
    uint32_t row = ch == 0u ? 3u : ch == 1u ? 4u : 2u, vel, pin = row == 3u ? 7u : 8u;
    int id;
    if (ch > 2u || col < 0) return 1023u;
    id = KEYMAP[row][col];
    vel = id >= 0 ? ids_down[id] : 0u;
    if (ch == 2u) return vel ? 100u + 27u + vel * 17u / 127u : 100u;
    if (!vel) return 1023u;
    if (!(IO32(PORT(PA) + 0x08u) & (1u << pin)))   /* DIR clear: the row driven */
        return 450u + (127u - vel) * 550u / 126u;
    return 190u + (127u - vel) * 72u / 126u;
}

/* ---- the models: reads prepared before an access, writes acted on after */
static void before_access(uint32_t a)
{
    if (a == T4_CNT) IO32(T4_CNT) = now_ticks();
    else if (a == T5_CON) IO32(T5_CON) &= ~0x4000u;
    else if (a == PORT(PA) + P_IN || a == PORT(PB) + P_IN) rows_to_ports();
    else if (a == SPI1_CON) IO32(SPI1_CON) = (IO32(SPI1_CON) | 0x8000u) & ~0x4000u;
    else if (a == SPI1_BUF) IO32(SPI1_BUF) = BUF_SENTINEL;
    else if (a == SPI1_CNT) IO32(SPI1_CNT) = 0;
    else if (a == ADC_CON) IO32(ADC_CON) |= 0x80u;
    else if (a == ADC_RES) IO32(ADC_RES) = adc_value;
    else if (a == SPI0_CON) IO32(SPI0_CON) = (IO32(SPI0_CON) | 0x8000u) & ~0x4000u;
    else if (a == SPI0_BUF) IO32(SPI0_BUF) = BUF_SENTINEL | fl.buf_rx;
    else if (a == SFC_CON) IO32(SFC_CON) &= ~0x80000000u;
    else if (a == USB_CON1) IO32(USB_CON1) = (IO32(USB_CON1) & ~0xFFu) | 0x8000u;
}

static void on_write(uint32_t a, uint32_t old, uint32_t v)
{
    if (a == ADC_CON && (v & 0x10u) && !(old & 0x10u)) adc_value = adc_read((v >> 8) & 0xFu);
    if (a == PORT(PA) + P_OUT) {
        if ((v & 8u) && !(old & 8u)) sr_shift = ((sr_shift << 1) | ((v >> 4) & 1u)) & 0xFFFFu;
        if ((v & 2u) && !(old & 2u)) sr_latch = sr_shift;
    } else if (a == SPI1_BUF) {
        lcd_byte(v & 0xFFu, (IO32(PORT(PC) + P_OUT) >> 8) & 1u);
        IO32(SPI1_BUF) = BUF_SENTINEL;
    } else if (a == SPI1_CNT) {
        if (v) lcd_bytes(IO32(SPI1_ADR), v, (IO32(PORT(PC) + P_OUT) >> 8) & 1u);
        IO32(SPI1_CNT) = 0;
    } else if (a == ALNK_CON2) {
        uint32_t c = v;
        if (c & 0x08u) c &= ~0x80u;
        if (c & 0x01u) c &= ~0x10u;
        if (c & 0x02u) c &= ~0x20u;
        if (c & 0x04u) c &= ~0x40u;
        IO32(ALNK_CON2) = c & ~0x0Fu;
    } else if (a == T5_CON) {
        IO32(T5_CON) = v & ~0x4000u;
    } else if (a == SPI0_BUF) {
        fl.buf_rx = flash_byte((uint8_t)v);
        IO32(SPI0_BUF) = BUF_SENTINEL | fl.buf_rx;
    } else if (a == PORTD_OUT) {
        uint8_t sel = !(v & 1u);
        if (sel && !fl.selected) fl.n = 0;
        if (!sel && fl.selected) flash_end();
        fl.selected = sel;
    } else if (a == SPI0_CON) {
        IO32(SPI0_CON) = v & ~0x4000u;
    }
}

/* which registers have a model: a byte per word of the peripheral range (vfm1_init fills it) */
static uint8_t modelled[IO_SIZE / 4];
static const uint32_t MODELLED[] = {T4_CNT, T5_CON, SPI1_CON, SPI1_BUF, SPI1_ADR, SPI1_CNT, ALNK_CON2, ADC_CON,
                                    ADC_RES, PORT(PA) + P_OUT, PORT(PA) + P_IN, PORT(PB) + P_IN, SPI0_CON, SPI0_BUF,
                                    SFC_CON, PORTD_OUT, USB_CON1};

unsigned int vfm1_io(unsigned int addr)
{
    pending_t *p = &pend[level];
    if (p->addr) commit(p);
    if (addr < IO_BASE + IO_SIZE) {
        const uint32_t a = addr & ~3u;
        if (level == LV_MAIN && fw_running && (int32_t)(tscl() - slice_end) > 0)
            yield();                               /* (before this access is handed out: its write comes after) */
        if (modelled[a / 4u]) {
            before_access(a);
            p->addr = a;
            p->old = IO32(a);
        }
        return (uintptr_t)io_mem + addr;
    }
    if (addr >= SRAM_BASE && addr < SRAM_BASE + SRAM_SIZE) return (uintptr_t)sram_mem + (addr - SRAM_BASE);
    if (addr >= CORE_BASE && addr < CORE_BASE + CORE_SIZE) {
        if (level == LV_MAIN && fw_running && (int32_t)(tscl() - slice_end) > 0) yield();
        if ((addr & ~3u) == CACHE_CON) CORE32(CACHE_CON) |= 0x4000u;
        return (uintptr_t)core_mem + (addr - CORE_BASE);
    }
    if (addr >= XIP_BASE && addr < XIP_BASE + FLASH_SIZE - 0x4000u) return (uintptr_t)flash_mem + (addr - XIP_BASE + 0x4000u);
    return addr;
}

void vfm1_barrier(void) {}

unsigned int vfm1_sp(void)
{
    uint32_t sp;
    __asm__ volatile("mv .s2 B15, %0" : "=b"(sp));
    return sp;
}
void vfm1_cli(void) { if (level == LV_MAIN) icfg &= ~0x200u; }
void vfm1_sti(void) { if (level == LV_MAIN) icfg |= 0x200u; }
unsigned int vfm1_icfg_get(void) { return icfg; }
void vfm1_icfg_set(unsigned int v) { icfg = v; }

static const char *unsupported_what;
void vfm1_unsupported(const char *what) { unsupported_what = what; }

void vfm1_idle(void)
{
    if (level == LV_MAIN && fw_running) yield();
}

/* ---- the app's side */
void vfm1_init(void (*entry)(void))
{
    uint32_t i;
    for (i = 0; i < FLASH_SIZE; i++) flash_mem[i] = 0xFFu;
    for (i = 0; i < sizeof MODELLED / sizeof MODELLED[0]; i++) modelled[MODELLED[i] / 4u] = 1;
    IO32(PORT(PA) + P_IN) = 0xFFFFFFFFu;
    IO32(PORT(PB) + P_IN) = 0xFFFFFFFFu;
    block_tscl = tscl();
    fw_entry = entry;
    fw_ctx.b15 = (uint32_t)(uintptr_t)&fw_stack[FW_STACK_WORDS - 4u];
    fw_ctx.b3 = (uint32_t)(uintptr_t)fw_trampoline;
    __asm__ volatile("mv .s2 B14, %0" : "=b"(fw_ctx.b14));
    icfg = 0;
    IO32(0x119A0u) = 0x45400203u;              /* the audio clock as the FM-1's loader leaves it (felucca-bsp checks) */
    IO32(0x119A4u) = 0x3F503026u;
}

/* The audio interrupt, from the main context: the halves rendered ahead until the FIFO holds AHEAD frames. The main
 * code is paused at an access, as an interrupt would find it; with its interrupts off, nothing is rendered. */
#define AHEAD 1024u
static void pump_audio(void)
{
    if (!IRQS_ON(icfg)) return;
    level = LV_ALNK;
    while (fifo_count() < AHEAD) {
        if (!produce_half()) break;
        commit(&pend[LV_ALNK]);
        isr_calls[1]++;
    }
    level = LV_MAIN;
}

void vfm1_run_main(uint32_t slice_us)
{
    pump_audio();
    if (fw_done) return;
    slice_end = tscl() + slice_us * (CPU_HZ / 1000000u);
    fw_running = 1;
    vfm1_switch(&app_ctx, &fw_ctx);
    fw_running = 0;
}

void vfm1_audio(float *out, uint32_t frames)
{
    uint32_t i, t5;
    static uint32_t t5_due;
    const uint8_t below = level;               /* what this came in on top of */
    block_count++;
    block_tscl = tscl();
    level = LV_TIMER;
    commit(&pend[below]);                      /* a write it finished just before this */
    if (IRQS_ON(icfg)) {
        /* TIMER5: 10 kHz, 13.33 a block */
        t5_due += 40u;
        for (t5 = 0; t5_due >= 3u; t5_due -= 3u, t5++) {
            enc_step();
            dispatch(IRQ_TIMER5);
            commit(&pend[LV_TIMER]);
        }
        isr_calls[0] += t5;
    } else {
        isr_skipped++;
    }
    if (pend[below].addr) pend[below].old = IO32(pend[below].addr);   /* its next write: against what is there now */
    level = below;
    /* 44.1 kHz -> 48 kHz, linear */
    for (i = 0; i < frames; i++) {
        if (fifo_count() < 2u) {
            out[2u * i] = out[2u * i + 1u] = 0.0f;
            underruns++;
            continue;
        }
        {
            uint32_t r0 = fifo_r % FIFO_FRAMES, r1 = (fifo_r + 1u) % FIFO_FRAMES;
            float f = (float)phase_q16 * (1.0f / 65536.0f);
            const float scale = 1.0f / 8388608.0f;
            out[2u * i] = ((float)fifo[2u * r0] + ((float)fifo[2u * r1] - (float)fifo[2u * r0]) * f) * scale;
            out[2u * i + 1u] = ((float)fifo[2u * r0 + 1u] + ((float)fifo[2u * r1 + 1u] - (float)fifo[2u * r0 + 1u]) * f) * scale;
        }
        phase_q16 += (44100u << 16) / 48000u;
        while (phase_q16 >= 65536u) { phase_q16 -= 65536u; fifo_r++; }
    }
}

void vfm1_press(int id, int velocity)
{
    if (id >= 0 && id < VFM1_NIDS) ids_down[id] = (uint8_t)(velocity < 0 ? 0 : velocity > 127 ? 127 : velocity);
}

void vfm1_turn(int encoder, int detents)
{
    if (encoder >= 0 && encoder < VFM1_NENC) enc_queue[encoder] += detents;
}

const uint16_t *vfm1_screen(uint32_t *writes)
{
    if (writes) *writes = lcd_writes;
    return lcd;
}

static char *put(char *p, char *end, const char *s)
{
    while (*s && p < end) *p++ = *s++;
    return p;
}

static char *put_u(char *p, char *end, uint32_t v)
{
    char b[11];
    int n = 0;
    do { b[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n && p < end) *p++ = b[--n];
    return p;
}

uint32_t vfm1_status(char *text, uint32_t size, int part)
{
    char *p = text, *end = text + size - 1;
    if (part == 0) {
        p = put(p, end, "t5 "); p = put_u(p, end, isr_calls[0]);
        p = put(p, end, " au "); p = put_u(p, end, isr_calls[1]);
        p = put(p, end, " sk "); p = put_u(p, end, isr_skipped);
        p = put(p, end, " un "); p = put_u(p, end, underruns);
    } else {
        p = put(p, end, "px "); p = put_u(p, end, lcd_writes);
        p = put(p, end, " y "); p = put_u(p, end, yields);
        p = put(p, end, " fl "); p = put_u(p, end, flash_writes);
        p = put(p, end, fw_done ? " DONE" : "");
        if (unsupported_what) { p = put(p, end, " ?"); p = put(p, end, unsupported_what); }
    }
    *p = 0;
    return (uint32_t)(p - text);
}
