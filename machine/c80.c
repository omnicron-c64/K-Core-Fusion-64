/* BASIC in the Kawari's 80 columns (part of c64.c; docs/80COLUMNS.md).

   The KERNAL's screen editor knows lines of 80 characters already (two rows
   of 40). In 80 columns it runs with a few other constants, so that such a
   line is one row, and its accesses to the screen come here: each LDA/STA
   (zp),Y becomes the two bytes $02 (JAM, stops a real 6510) and a number,
   and c80_trap() does the access. The text is in video memory; the left 40
   columns are in the normal screen and colour memory too, as the KERNAL
   would have left them. So a program for 40 columns can take over at any
   time: once a picture, c80_frame() looks for signs of one, and then only
   puts the original KERNAL bytes back. It changes nothing in RAM, which may
   be that program's by now.

   Back at BASIC's prompt the 80 columns return, with the text of the 40.
   CTRL+X, or PRINT CHR$(24), switches by hand.

   BASIC gets the command WIDTH 80 or WIDTH 40 the same way: two bytes at the
   start of LET, where all statements without a keyword arrive. It is there
   whatever the setting says; the KERNAL is the original one until then. */

enum { C80_LDC = 1, C80_STC, C80_LDA_COL, C80_STA_COL, C80_COPY, C80_CLEAR, C80_CMP, C80_WAIT, C80_PRINT, C80_LET };
typedef struct { uint16_t at; uint8_t was, was2, op, arg; } c80_site;  /* op 0: only a constant */
static const c80_site c80_sites[] = {
    /* 80 columns: constants */
    { 0xe506, 0x28, 0xa0, 0, 80 },   /* SCREEN */
    { 0xe580, 0x27, 0xe8, 0, 79 },   /* length of a line */
    { 0xe7b4, 0x28, 0xa8, 0, 80 }, { 0xe7c1, 0x28, 0x90, 0, 80 },    /* cursor down */
    { 0xe840, 0x28, 0x90, 0, 80 },   /* cursor up */
    { 0xe8ab, 0x28, 0xca, 0, 80 }, { 0xe8b6, 0x27, 0xc5, 0, 79 },    /* over the end of a row */
    /* 80 columns: accesses */
    { 0xe606, 0xb1, 0xd1, C80_LDC }, { 0xe63c, 0xb1, 0xd1, C80_LDC },
    { 0xe763, 0xb1, 0xd1, C80_LDC }, { 0xe766, 0x91, 0xd1, C80_STC },
    { 0xe769, 0xb1, 0xf3, C80_LDA_COL }, { 0xe76c, 0x91, 0xf3, C80_STA_COL },
    { 0xe775, 0x91, 0xd1, C80_STC }, { 0xe77a, 0x91, 0xf3, C80_STA_COL },
    { 0xe7f4, 0xb1, 0xd1, C80_LDC }, { 0xe80b, 0xb1, 0xd1, C80_LDC },
    { 0xe80e, 0x91, 0xd1, C80_STC }, { 0xe811, 0xb1, 0xf3, C80_LDA_COL },
    { 0xe814, 0x91, 0xf3, C80_STA_COL }, { 0xe81d, 0x91, 0xd1, C80_STC },
    { 0xe822, 0x91, 0xf3, C80_STA_COL }, { 0xe4dd, 0x91, 0xf3, C80_STA_COL },
    { 0xe9d4, 0xb1, 0xac, C80_COPY }, { 0xea0c, 0x91, 0xd1, C80_CLEAR },
    { 0xea1e, 0x91, 0xd1, C80_STC }, { 0xea21, 0x91, 0xf3, C80_STA_COL },
    { 0xea47, 0xb1, 0xd1, C80_LDC }, { 0xea52, 0xb1, 0xf3, C80_LDA_COL },
    /* also in 40 columns: CMP #$0E in the search for control characters, and
       LDA $C6 in the wait for a key */
    { 0xec44, 0xc9, 0x0e, C80_CMP }, { 0xe5cd, 0xa5, 0xc6, C80_WAIT },
    /* after a program took over: LDY $D3 at the start of printing */
    { 0xe721, 0xa4, 0xd3, C80_PRINT },
};
#define C80_SITES (sizeof c80_sites / sizeof c80_sites[0])
#define C80_KEY 0x18            /* CTRL+X */
/* Video memory: characters $6000, colours $6800, character sets $7000. */
#define C80_TEXT 0x6000
#define C80_COL 0x6800
#define C80_FONT 0x7000
#define C80_D037 (0x10 | C80_FONT >> 12)
#define C80_D038 (C80_TEXT >> 11 | C80_COL >> 11 << 4)
#define C80_SCR 0x0400          /* the 40-column screen */

static uint8_t c80_plain[8192];  /* the KERNAL as it was given */
static uint8_t c80_basic[8192];
static bool c80_boot;           /* the setting: 80 columns after a reset */
static bool c80_enabled, c80_fits, c80_on, c80_want;
static bool c80_stale;          /* 40 columns, but the editor may still be in a line of 80 */
static bool c80_hook;           /* there are places for c80_trap() */
static uint8_t c80_ch[2000], c80_co[2000];

static bool c80_ours(void)
{
    return vicii.hires_enabled && !vicii.hires_mode && vicii.hires_char_pixel_base == (C80_D037 & 7)
        && vicii.hires_matrix_base == (C80_D038 & 15) && vicii.hires_color_base == C80_D038 >> 4;
}
/* The registers directly, whether a program has unlocked them or not. */
static void c80_show(bool on)
{
    const int was = extra_regs_activated;
    extra_regs_activated = 1;
    vicii_store(0x37, on ? C80_D037 : 0);
    if (on) vicii_store(0x38, C80_D038);
    extra_regs_activated = was;
}
/* The KERNAL for the present state. */
static void c80_patch(void)
{
    memcpy(rom_kernal, c80_plain, sizeof rom_kernal);
    c80_hook = c80_fits && (c80_enabled || c80_stale);
    if (!c80_hook) return;
    for (unsigned i = 0; i < C80_SITES; i++) {
        const c80_site *const s = &c80_sites[i];
        if (!(s->op == C80_CMP ? c80_enabled : s->op == C80_PRINT ? c80_stale
              : s->op == C80_WAIT ? c80_stale || (c80_enabled && !c80_on && c80_want) : c80_on)) continue;
        uint8_t *const p = rom_kernal + (s->at - 0xe000);
        if (s->op) { p[0] = 0x02; p[1] = s->op; } else p[0] = s->arg;
    }
}
#define C80_LET_AT 0xa9a5
static void c80_basic_rom(void)
{
    static const uint8_t let[] = { 0x20, 0x8b, 0xb0 };      /* JSR $B08B: find the variable */
    uint8_t *const p = rom_basic + (C80_LET_AT - 0xa000);
    memcpy(rom_basic, c80_basic, sizeof rom_basic);
    if (!memcmp(p, let, sizeof let)) { p[0] = 0x02; p[1] = C80_LET; }
}
static void c80_rom(void)
{
    c80_fits = true;
    for (unsigned i = 0; i < C80_SITES; i++) {
        const uint8_t *const p = c80_plain + (c80_sites[i].at - 0xe000);
        if (p[0] != c80_sites[i].was || p[1] != c80_sites[i].was2) c80_fits = false;
    }
    c80_patch();
}

static inline void c80_put(unsigned i, uint8_t c) { c80_ch[i] = c; extraMem[C80_TEXT + i] = c; if (i % 80 < 40) mem_ram[C80_SCR + i / 80 * 40 + i % 80] = c; }
static inline void c80_putcol(unsigned i, uint8_t c) { c &= 15; c80_co[i] = c; extraMem[C80_COL + i] = c; if (i % 80 < 40) mem_color_ram_vicii[i / 80 * 40 + i % 80] = c; }

/* The screen as a normal 40-column text screen: a program that wants
   something else needs the 40 columns. */
static bool c80_plain_screen(void)
{
    return (vicii.regs[0x11] & 0x7f) == 0x1b && (vicii.regs[0x16] & 0x1f) == 0x08 && (vicii.regs[0x18] & 0xfc) == 0x14
        && !vicii.regs[0x15] && !vicii.vbank_phi2 && mem_ram[0x288] == C80_SCR >> 8;
}

static void c80_leave(void)     /* no change in RAM */
{
    if (!c80_on) return;
    c80_on = false; c80_stale = true;
    if (c80_ours()) c80_show(false);
    c80_patch();
}

/* The freeze button: now, not at the end of the picture, or the freezer's
   menu is printed into the text; and the prompt must not switch back before
   the freezer has the processor. */
static CLOCK c80_hold;
static void c80_freeze(void) { c80_leave(); c80_hold = maincpu_clk + 40000; }

/* The editor runs again after that: its line has 40 characters now. With 80
   it would go on into the next row and, from the last one, into the program.
   Looked at until the 80 columns are back: a freezer's menu prints too, and
   then puts the old values back. */
static void c80_line40(void)
{
    const unsigned r = mem_ram[0xd6];
    if (mem_ram[0xd5] == 79 && r < 25 && (mem_ram[0xd9 + r] & 0x80) && (r == 24 || (mem_ram[0xda + r] & 0x80))) {
        mem_ram[0xd5] = 39;
        if (mem_ram[0xd3] > 39) mem_ram[0xd3] = 39;
    }
}

/* A blinking cursor off, as the KERNAL does before it prints. */
static void c80_cursor_off(void)
{
    if (!mem_ram[0xcf]) return;
    const unsigned y = mem_ram[0xd3], p = (mem_ram[0xd1] | mem_ram[0xd2] << 8) + y;
    mem_ram[0xcf] = 0;
    if (c80_on) {
        const unsigned i = mem_ram[0xd6] * 80 + y;
        if (i < 2000 && y < 80) { c80_put(i, mem_ram[0xce]); c80_putcol(i, mem_ram[0x287]); }
    } else if (p >= C80_SCR && p < C80_SCR + 1000) { mem_ram[p] = mem_ram[0xce]; mem_color_ram_vicii[p - C80_SCR] = mem_ram[0x287] & 15; }
}
/* The editor's pointers for the line that starts in this row. */
static void c80_pointers(unsigned start, unsigned row, unsigned last)
{
    const unsigned p = C80_SCR + start * 40;
    mem_ram[0xd6] = (uint8_t)row; mem_ram[0xd5] = (uint8_t)last;
    mem_ram[0xd1] = mem_ram[0xf3] = (uint8_t)p;
    mem_ram[0xd2] = (uint8_t)(p >> 8); mem_ram[0xf4] = (uint8_t)((p >> 8) - (C80_SCR >> 8) + 0xd8);
}

/* The right halves from before, for rows whose left half is still there
   (they may have moved up since). */
static bool c80_same(const uint8_t *a, const uint8_t *b)    /* not for empty ones */
{
    unsigned same = 0, text = 0;
    for (unsigned x = 0; x < 40; x++) { same += a[x] == b[x]; text += a[x] != 0x20; }
    return text && same >= 36;
}
static void c80_right(uint8_t *ch, uint8_t *co, unsigned n)
{
    unsigned best = 0, up = 0;
    for (unsigned s = 0; s < 25; s++) {
        unsigned k = 0;
        for (unsigned r = 0; r + s < 25 && r < n; r++) k += c80_same(ch + r * 80, c80_ch + (r + s) * 80);
        if (k > best) { best = k; up = s; }
    }
    uint32_t keep = 0;          /* bit 1 + row */
    for (unsigned r = 0; best && r + up < 25 && r < n; r++)
        if (c80_same(ch + r * 80, c80_ch + (r + up) * 80)) keep |= 2u << r;
    /* a row with nothing on the left belongs to the rows around it */
    for (unsigned r = 1; best && r + up < 25 && r < n; r++) {
        const uint8_t *const a = ch + r * 80, *const b = c80_ch + (r + up) * 80;
        bool none = true;
        for (unsigned x = 0; x < 40; x++) if (a[x] != 0x20 || b[x] != 0x20) none = false;
        if (none && (keep >> r & 1)) keep |= 2u << r;
    }
    for (unsigned r = 0; best && r + up < 25 && r < n; r++) {
        const uint8_t *const old = c80_ch + (r + up) * 80;
        bool empty = true;
        for (unsigned x = 40; x < 80; x++) if (ch[r * 80 + x] != 0x20) empty = false;
        if (empty && (keep >> r & 2)) { memcpy(ch + r * 80 + 40, old + 40, 40); memcpy(co + r * 80 + 40, c80_co + (r + up) * 80 + 40, 40); }
    }
}

/* 40 to 80 columns: each line of one or two rows becomes a row. */
static void c80_enter(void)
{
    static uint8_t ch[2000], co[2000];
    uint8_t map[25];
    unsigned n = 0;
    c80_cursor_off();
    memset(ch, 0x20, sizeof ch); memset(co, mem_ram[0x286] & 15, sizeof co);
    for (unsigned r = 0; r < 25; r++) {
        const unsigned second = r && !(mem_ram[0xd9 + r] & 0x80) && n && map[r - 1] == n - 1 && (mem_ram[0xd9 + r - 1] & 0x80);
        if (!second) n++;
        map[r] = (uint8_t)(n - 1);
        for (unsigned x = 0; x < 40; x++) {
            ch[(n - 1) * 80 + second * 40 + x] = mem_ram[C80_SCR + r * 40 + x];
            co[(n - 1) * 80 + second * 40 + x] = mem_color_ram_vicii[r * 40 + x] & 15;
        }
    }
    c80_right(ch, co, n);
    memcpy(extraMem + C80_FONT, rom_chargen, sizeof rom_chargen);
    for (unsigned i = 0; i < 2000; i++) { c80_put(i, ch[i]); c80_putcol(i, co[i]); }
    for (unsigned r = 0; r < 25; r++) mem_ram[0xd9 + r] = (uint8_t)(0x80 | (C80_SCR + r * 40) >> 8);
    const unsigned row = mem_ram[0xd6] < 25 ? map[mem_ram[0xd6]] : 24;
    if (mem_ram[0xc9] < 25) mem_ram[0xc9] = map[mem_ram[0xc9]];     /* where the input started */
    if (mem_ram[0xd3] > 79) mem_ram[0xd3] = 0;
    c80_pointers(row, row, 79);
    c80_on = true; c80_stale = false;
    c80_show(true);
    c80_patch();
}

/* 80 to 40 by hand: a row with more than 40 characters takes two, and
   what does not fit goes off at the top. */
static void c80_exit(void)
{
    uint8_t rows[25], at[25];
    unsigned total = 0, last = 0;
    c80_cursor_off();
    const unsigned crow = mem_ram[0xd6] < 25 ? mem_ram[0xd6] : 24;
    for (unsigned r = 0; r < 25; r++) {
        unsigned end = 80;
        while (end && (c80_ch[r * 80 + end - 1] == 0x20)) end--;
        rows[r] = end > 40 || (r == crow && mem_ram[0xd3] >= 40) ? 2 : 1;
        if (end || r == crow) last = r;
    }
    for (unsigned r = 0; r <= last; r++) total += rows[r];
    unsigned first = 0;
    while (total > 25 && first < crow) total -= rows[first++];
    uint8_t *const scr = mem_ram + C80_SCR;
    const uint8_t col = mem_ram[0x286] & 15;
    memset(scr, 0x20, 1000); memset(mem_color_ram_vicii, col, 1000);
    for (unsigned r = 0; r < 25; r++) mem_ram[0xd9 + r] = (uint8_t)(0x80 | (C80_SCR + r * 40) >> 8);
    unsigned to = 0;
    memset(at, 0, sizeof at);
    for (unsigned r = first; r < 25 && to + rows[r] <= 25; r++) {
        at[r] = (uint8_t)to;
        for (unsigned x = 0; x < rows[r] * 40u; x++) { scr[to * 40 + x] = c80_ch[r * 80 + x]; mem_color_ram_vicii[to * 40 + x] = c80_co[r * 80 + x]; }
        if (rows[r] == 2) mem_ram[0xd9 + to + 1] &= 0x7f;
        to += rows[r];
    }
    if (mem_ram[0xc9] < 25) mem_ram[0xc9] = at[mem_ram[0xc9]];
    c80_pointers(at[crow], at[crow] + (mem_ram[0xd3] >= 40), rows[crow] * 40 - 1);
    c80_leave(); c80_stale = false; c80_patch();
    memset(c80_ch, 0x20, sizeof c80_ch);    /* its right halves are on the screen */
}

/* At BASIC's prompt: its line input ($A560) called for the key, and it is
   not an INPUT of a running program. */
static bool c80_prompt(void)
{
    const uint8_t *const st = mem_ram + 0x100;
    return (mem_ram[0x9d] & 0x80) && st[(uint8_t)(cpu.sp + 5)] == 0x64 && st[(uint8_t)(cpu.sp + 6)] == 0xa5;
}

static void c80_by_hand(bool on)
{
    if (!on) {
        c80_want = false;
        if (c80_on) c80_exit();
        c80_patch();
        return;
    }
    c80_enabled = c80_want = true;
    if (!c80_on && !vicii.hires_enabled && c80_plain_screen()) c80_enter(); else c80_patch();    /* or at the next prompt */
}

/* WIDTH 80 or WIDTH 40 at BASIC's text pointer? The whole statement, as
   WIDTH=80 is a variable. 0: no. */
static unsigned c80_width(void)
{
    static const uint8_t word[] = { 'W', 'I', 'D', 'T', 'H' };
    uint16_t p = (uint16_t)(mem_ram[0x7a] | mem_ram[0x7b] << 8);
    for (unsigned i = 0; i < sizeof word; i++) if (mem_ram[p++] != word[i]) return 0;
    while (mem_ram[p] == ' ') p++;
    const uint8_t ten = mem_ram[p++];
    if ((ten != '4' && ten != '8') || mem_ram[p++] != '0') return 0;
    while (mem_ram[p] == ' ') p++;
    if (mem_ram[p] && mem_ram[p] != ':') return 0;
    mem_ram[0x7a] = (uint8_t)p; mem_ram[0x7b] = (uint8_t)(p >> 8);
    return (ten - '0') * 10u;
}

static inline void c80_nz(uint8_t v) { cpu.n = cpu.z = v; }
/* The instruction at cpu.pc, if it is one of the places above (also in a
   copy of the KERNAL in RAM). false: a real JAM. */
static __attribute__((noinline)) bool c80_trap(void)
{
    if (cpu.pc == C80_LET_AT) {
        if (mem_read(C80_LET_AT + 1) != C80_LET) return false;
        const unsigned w = c80_width();
        uint8_t *const st = mem_ram + 0x100;
        if (w == 80 && !c80_fits) cpu.pc = 0xb248;      /* ?ILLEGAL QUANTITY */
        else if (w) {
            c80_by_hand(w == 80);
            cpu.pc = (uint16_t)((st[(uint8_t)(cpu.sp + 1)] | st[(uint8_t)(cpu.sp + 2)] << 8) + 1); cpu.sp = (uint8_t)(cpu.sp + 2);
        } else {                                        /* the JSR */
            st[cpu.sp] = (C80_LET_AT + 2) >> 8; st[(uint8_t)(cpu.sp - 1)] = (C80_LET_AT + 2) & 0xff;
            cpu.sp = (uint8_t)(cpu.sp - 2); cpu.pc = 0xb08b;
        }
        cpu.last_opcode = 0xea;
        for (unsigned i = 0; i < 6; i++) { if (turbo_n > 1) turbo_tick(); else clk_inc(); }
        return true;
    }
    unsigned k = 0;
    while (k < C80_SITES && !(c80_sites[k].at == cpu.pc && c80_sites[k].op)) k++;
    if (k == C80_SITES || mem_read(cpu.pc) != 0x02 || mem_read((uint16_t)(cpu.pc + 1)) != c80_sites[k].op) return false;
    const c80_site *const s = &c80_sites[k];
    unsigned cycles = 6;
    uint16_t next = (uint16_t)(cpu.pc + 2);
    if (s->op == C80_WAIT) {
        if (c80_enabled && c80_fits && c80_want && !c80_on && maincpu_clk >= c80_hold && !vicii.hires_enabled && c80_plain_screen() && c80_prompt()) c80_enter();
        else if (c80_stale) c80_line40();
        cpu.a = mem_ram[0xc6]; c80_nz(cpu.a); cycles = 3;
    } else if (s->op == C80_PRINT) {
        if (c80_stale) c80_line40();
        cpu.y = mem_ram[0xd3]; c80_nz(cpu.y); cycles = 3;
    } else if (s->op == C80_CMP) {
        const uint8_t t = (uint8_t)(cpu.a - 0x0e);
        cpu.p = (uint8_t)((cpu.p & ~1) | (cpu.a >= 0x0e)); c80_nz(t); cycles = 2;
        if (cpu.a == C80_KEY && c80_enabled && c80_fits) c80_by_hand(!c80_on);
    } else {
        const uint8_t zp = s->was2;
        const unsigned ptr = mem_ram[zp] | mem_ram[zp + 1] << 8;
        const unsigned o = ptr - (zp == 0xf3 ? 0xd800 : C80_SCR), row = o / 40;
        const bool cell = c80_on && o < 1000 && o % 40 == 0 && cpu.y < 80;
        const unsigned i = row * 80 + cpu.y;
        const uint16_t ea = (uint16_t)(ptr + cpu.y);
        switch (s->op) {
        case C80_LDC: cpu.a = cell ? c80_ch[i] : mem_read(ea); c80_nz(cpu.a); break;
        case C80_LDA_COL: cpu.a = cell ? c80_co[i] : mem_read(ea); c80_nz(cpu.a); break;
        case C80_STC: if (cell) c80_put(i, cpu.a); else mem_write(ea, cpu.a); break;
        case C80_STA_COL: if (cell) c80_putcol(i, cpu.a); else mem_write(ea, cpu.a); break;
        case C80_CLEAR:     /* the first store of the loop does the row; its colour was just set */
            if (!cell) { mem_write(ea, cpu.a); break; }
            { const uint8_t c = c80_co[i]; for (unsigned x = 0; x < 80; x++) { c80_put(row * 80 + x, cpu.a); c80_putcol(row * 80 + x, c); } }
            cpu.y = 0; cycles = 80;
            break;
        default: {          /* C80_COPY: the loop that copies a row up or down */
            const unsigned d = (mem_ram[0xd1] | mem_ram[0xd2] << 8) - C80_SCR;
            if (!cell || d >= 1000 || d % 40) { cpu.a = mem_read(ea); c80_nz(cpu.a); break; }
            for (unsigned x = 0; x < 80; x++) { c80_put(d * 2 + x, c80_ch[row * 80 + x]); c80_putcol(d * 2 + x, c80_co[row * 80 + x]); }
            cpu.y = 0xff; c80_nz(0xff); next = 0xe9df; cycles = 160;
        } }
    }
    cpu.pc = next; cpu.last_opcode = 0xea;
    while (cycles--) { if (turbo_n > 1) turbo_tick(); else clk_inc(); }
    return true;
}

/* Once a picture: has a 40-column program taken over? */
static void c80_frame(void)
{
    if (!c80_enabled) return;
    if (!c80_on) { if (c80_ours()) c80_show(false); return; }   /* a program put our registers back */
    bool other = !c80_ours() || !c80_plain_screen();
    for (unsigned r = 0; r < 25 && !other; r++) {
        uint8_t d = 0;
        if (memcmp(mem_ram + C80_SCR + r * 40, c80_ch + r * 80, 40)) other = true;
        for (unsigned x = 0; x < 40; x++) d |= mem_color_ram_vicii[r * 40 + x] ^ c80_co[r * 80 + x];
        if (d & 15) other = true;
    }
    if (other) c80_leave();
}

static void c80_reset(void) { c80_leave(); memset(c80_ch, 0x20, sizeof c80_ch); if (c80_enabled && c80_ours()) c80_show(false); c80_enabled = c80_boot; c80_want = true; c80_stale = false; c80_patch(); }

/* Emulation paused. The 80 columns come with BASIC's next prompt. */
void c64_set_80(bool on)
{
    if (on == c80_boot && on == c80_enabled) return;
    if (!on && c80_on) { if (cpu.pc >= 0xe5cd && cpu.pc <= 0xe5d4) c80_exit(); else c80_leave(); }
    c80_boot = c80_enabled = on; c80_want = true;
    c80_patch();
}
/* -1: this KERNAL cannot do it, 0: off, 1: in use, 40 columns now, 2: 80 columns now */
int c64_get_80(void) { return !c80_fits ? -1 : !c80_enabled ? 0 : 1 + c80_on; }
const uint8_t *c64_text80(void) { return c80_on ? c80_ch : NULL; }
