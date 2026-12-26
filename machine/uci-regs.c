/* SPDX-License-Identifier: GPL-2.0-or-later
 * UCI registers (see uci.h). Included by c64.c.
 *   $DF1B      R  bus ID (0)
 *   $DF1C      R  status: 7 response byte ready, 6 status byte ready,
 *                 5-4 state (0 idle, 1 busy, 2 last data, 3 more data),
 *                 3 error, 2 abort pending, 1 data accepted, 0 new command
 *              W  7/6 halt the CPU until done, 5 IRQ when done, 3 clear
 *                 error, 2 abort, 1 data accepted, 0 run the command
 *   $DF1D      R  $C9 ($49 while its IRQ is active)   W  command byte
 *   $DF1E      R  next response byte
 *   $DF1F      R  next status byte */
static bool uci_on;
static uint8_t uci_buf[UCI_CMD_MAX];
static unsigned uci_wp, uci_rp, uci_sp;
static uint8_t uci_error, uci_irq_en, uci_irq, uci_frozen;
static CLOCK uci_irq_clk;

static inline uint32_t uci_state(void) { return __atomic_load_n(&uci.state, __ATOMIC_ACQUIRE); }

extern int vicii_color_update_palette(struct video_canvas_s *canvas);
extern void vicii_kawari_restore_colors(void);
/* Colours set by a command (uci_colours). */
static void uci_set_colours(void)
{
    const uint32_t todo = __atomic_exchange_n(&uci.pal_todo, 0, __ATOMIC_ACQUIRE);
    if (todo >> 16) vicii_kawari_restore_colors();
    for (int i = 0; i < 16; i++)
        if (todo >> i & 1) c64_palette_override(i, __atomic_load_n(&uci.pal_rgb[i], __ATOMIC_RELAXED));
    vicii_color_update_palette(NULL);
}

static void uci_poll(void)
{
    if (__builtin_expect(uci.pal_todo, 0)) uci_set_colours();
    const uint8_t on = uci_irq_en && (uci_state() & 2);
    if (on != uci_irq) { uci_irq = on; uci_irq_clk = maincpu_clk; }
}

static void uci_request(uint32_t req)
{
    uci.req = req;
    uci_rp = uci_sp = 0;
    __atomic_store_n(&uci.state, UCI_BUSY, __ATOMIC_RELEASE);
#ifdef __aarch64__
    asm volatile("dsb ish; sev" ::: "memory");      /* wake core 0 */
#endif
}

static uint8_t uci_read(uint16_t a)
{
    const uint32_t st = uci_state();
    if (__builtin_expect(uci.pal_todo, 0)) uci_set_colours();      /* before the program sees the answer */
    const bool data = st & 2;
    uint8_t v = 0xff;
    switch (a & 7) {
    case 3: v = 0x00; break;
    case 4:
        v = (uint8_t)(st << 4 | uci_error << 3);
        if (data && uci_rp < uci.resp_len) v |= 0x80;
        if (data && uci_sp < uci.stat_len) v |= 0x40;
        if (uci.abort) v |= 0x04;
        if (st == UCI_BUSY) v |= uci.req == UCI_REQ_NEXT ? 0x02 : 0x01;
        break;
    case 5: uci_poll(); v = uci_irq ? 0x49 : 0xc9; break;
    case 6:
        v = data && uci_rp < uci.resp_len ? uci.resp[uci_rp] : 0;
        if (data && uci_rp < UCI_RESP_MAX - 1) uci_rp++;
        uci_irq_en = 0;
        break;
    case 7:
        v = data && uci_sp < uci.stat_len ? uci.stat[uci_sp] : 0;
        if (data && uci_sp < UCI_STAT_MAX - 1) uci_sp++;
        uci_irq_en = 0;
        break;
    }
    uci_poll();
    return v;
}

static void uci_store(uint16_t a, uint8_t v)
{
    if ((a & 7) == 5) {
        uci_buf[uci_wp] = v;
        if (uci_wp < UCI_CMD_MAX - 1) uci_wp++;
        return;
    }
    if ((a & 7) != 4) return;
    const uint32_t st = uci_state();
    if (v & 0x08) uci_error = 0;
    if (v & 0x01) {
        if (st == UCI_IDLE) {
            memcpy(uci.cmd, uci_buf, uci_wp);
            uci.cmd_len = uci_wp;
            uci_wp = 0;
            uci_frozen = (v & 0xc0) != 0;
            uci_request(UCI_REQ_COMMAND);
        } else {
            uci_error = 1;
        }
        uci_irq_en = (v & 0x20) != 0;
    }
    if ((v & 0x02) && (st & 2)) {                     /* data accepted */
        uci_irq_en = 0;
        if (st == UCI_DATA_MORE) uci_request(UCI_REQ_NEXT);
        else __atomic_store_n(&uci.state, UCI_IDLE, __ATOMIC_RELEASE);
    }
    if (v & 0x04) {
        uci_wp = 0; uci_irq_en = 0;
        if (!uci.abort_tgt) uci.abort_tgt = 1;
        if (uci_state() == UCI_BUSY) uci.abort = 1;   /* core 0 ends it */
        else __atomic_store_n(&uci.state, UCI_IDLE, __ATOMIC_RELEASE);
    }
    uci_poll();
}

static void uci_reset(void)
{
    uci_wp = uci_rp = uci_sp = 0;
    uci_error = uci_irq_en = uci_irq = uci_frozen = 0;
    uci.abort_tgt = 2;
    if (uci_state() == UCI_BUSY) uci.abort = 1;
    else __atomic_store_n(&uci.state, UCI_IDLE, __ATOMIC_RELEASE);
}
void c64_set_uci(bool on) { if (on != uci_on) { uci_on = on; uci_reset(); } }
bool c64_uci(void) { return uci_on; }
