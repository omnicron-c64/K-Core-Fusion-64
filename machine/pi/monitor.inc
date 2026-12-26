/* SPDX-License-Identifier: GPL-2.0-or-later
 * Machine code monitor, part of ucemenu.cpp. A screen of 40x22 characters
 * that is edited like the C64's own: move the cursor to any line, change it,
 * press RETURN. ":" lines are memory, "," lines instructions and ";" lines
 * the registers; the rest are commands (docs/MONITOR.md). */

enum { MROWS = UceMenu::H - 3, MW = UceMenu::W, MTOP = 2, MFILE = 0x20002 };
static char mscr[MROWS][MW + 1];
static int mcx, mcy;
static int mspace = MON_CPU;
static uint32_t maddr;                  /* where M, D and the cursor keys go on */
static char mkind = ':';                /* what was shown last: ':', ',' or '\'' */
static bool mcodes;                     /* text as screen codes, else PETSCII */
static int mlines;                      /* printed by this command */
static bool mstop;                      /* RUN/STOP at "more" */
static uint8_t mfile[MFILE];

static const char *const mspace_key[MON_SPACES] = { "C", "R", "O", "I", "K", "P", "X", "", "" };
static const char *const mspace_name[MON_SPACES] = { "C: CPU (as the program sees it)", "R: RAM", "O: ROM", "I: I/O chips",
                                                    "K: Kawari video memory", "P: Kawari extra registers", "X: REU", "", "" };
static const char *const mspace_short[MON_SPACES] = { "CPU", "RAM", "ROM", "I/O", "KAWARI VRAM", "KAWARI REGS", "REU", "DRIVE ", "DRIVE " };

static char *mhex(char *p, uint32_t v, int n) { while (n--) *p++ = "0123456789ABCDEF"[v >> (n * 4) & 15]; *p = 0; return p; }
static const char *mskip(const char *s) { while (*s == ' ') s++; return s; }

/* A byte as a character, and back. */
static char mchar(int v)
{
    if (v < 0) return ' ';
    if (mcodes) {
        v &= 0x7f;
        if (v == 0) return '@';
        if (v <= 26) return char('A' + v - 1);
        if (v == 0x1b) return '[';
        if (v == 0x1d) return ']';
        return v >= 0x20 && v < 0x40 ? char(v) : v > 0x40 && v <= 0x5a ? char(v) : '.';
    }
    if (v >= 0xc1 && v <= 0xda) v -= 0x80;
    return (v >= 0x20 && v <= 0x5d && v != 0x5c) || (v >= 0x61 && v <= 0x7a) ? char(v) : '.';
}
static uint8_t mbyte(char c)
{
    c = upper(c);
    if (mcodes) return c == '@' ? 0 : c >= 'A' && c <= ']' ? uint8_t(c - 0x40) : uint8_t(c);
    return uint8_t(c);
}
static bool msame(int v, char c)         /* for H "text": small or capital */
{
    c = upper(c);
    if (v == mbyte(c)) return true;
    if (c < 'A' || c > 'Z') return false;
    return mcodes ? v == c : v == c + 0x20 || v == c + 0x80;
}

/* ---- the screen ---- */
void UceMenu::mon_clear() { for (int y = 0; y < MROWS; y++) mscr[y][0] = 0; mcx = mcy = 0; }
static void mscroll(int d)
{
    if (d > 0) { memmove(mscr[0], mscr[1], sizeof mscr[0] * (MROWS - 1)); mscr[MROWS - 1][0] = 0; }
    else { memmove(mscr[1], mscr[0], sizeof mscr[0] * (MROWS - 1)); mscr[0][0] = 0; }
}
static void mnewline() { mcx = 0; if (mcy < MROWS - 1) mcy++; else mscroll(1); }

void UceMenu::mon_show(const char *status)
{
    char t[48], u[4];
    scpy(t, "MONITOR  ", sizeof t); scat(t, mspace_short[mspace], sizeof t);
    if (mspace >= MON_DRIVE1) { utoa(unsigned(drive_number(mspace - MON_DRIVE1)), u); scat(t, u, sizeof t); }
    frame(t);
    footer(status ? status : mcodes ? "SCREEN CODES" : "PETSCII", status ? "" : "F3=HELP  RUN/STOP=BACK");
    bg_sel = 0; rev = false;
    for (int y = 0; y < MROWS; y++) {
        const char *l = mscr[y];
        fg = l[0] == '?' ? c_sel : c_fg;
        const int n = int(slen(l));
        at(0, MTOP + y);
        for (int x = 0; x < MW; x++) {
            rev = !status && y == mcy && x == mcx;
            putc_raw(x < n ? uint8_t(l[x]) & 0x7f : ' ');
        }
    }
    rev = false;
    host.show();
}

/* A line of output; after a screenful it waits for a key. */
void UceMenu::mon_print(const char *s)
{
    if (mstop) return;
    if (++mlines > MROWS - 1) {
        mon_show("SPACE = more   RUN/STOP = end");
        const UceKey k = host.wait_key();
        if (k.code == UK_STOP || k.code == UK_MENU) { mstop = true; return; }
        mlines = 1;
    }
    scpy(mscr[mcy], s, MW + 1);
    mnewline();
}
void UceMenu::mon_error(const char *s) { char t[MW + 1]; scpy(t, "? ", sizeof t); scat(t, s, sizeof t); mon_print(t); }

/* ---- lines ---- */
static uint32_t msize_of(int space) { return c64_mon_size(space); }
static int mdigits(int space) { return msize_of(space) > 0x10000 ? 6 : 4; }

/* The last instruction that ends before a. */
static uint32_t mbefore(int space, uint32_t a)
{
    for (unsigned back = 12; back > 1; back--) {
        if (a < back) continue;
        uint32_t p = a - back, last = p;
        while (p < a) { last = p; const int v = c64_mon_read(space, p); p += v < 0 ? 1 : dis_length(uint8_t(v)); }
        if (p == a) return last;
    }
    return a ? a - 1 : 0;
}
static unsigned mstep(char kind, int space, uint32_t a)
{
    if (kind == ':') return 8;
    if (kind == '\'') return 32;
    const int v = c64_mon_read(space, a);
    return v < 0 ? 1 : dis_length(uint8_t(v));
}
static void mline(char kind, int space, uint32_t a, char *out)
{
    const uint32_t size = msize_of(space);
    char *p = out;
    *p++ = kind; p = mhex(p, a, mdigits(space)); *p++ = ' ';
    if (kind == ',') {
        uint8_t b[3] = { 0, 0, 0 }; const int v = c64_mon_read(space, a);
        const unsigned n = v < 0 ? 1 : dis_length(uint8_t(v));
        bool hole = v < 0;
        for (unsigned i = 0; i < 3; i++) {
            if (i < n) {
                const int w = a + i < size ? c64_mon_read(space, a + i) : -1;
                if (w < 0) { *p++ = '-'; *p++ = '-'; hole = true; } else { p = mhex(p, uint32_t(w), 2); b[i] = uint8_t(w); }
            } else { *p++ = ' '; *p++ = ' '; }
            *p++ = ' ';
        }
        *p++ = v >= 0 && dis_undocumented(b[0]) ? '*' : ' ';
        if (hole) scpy(p, "???", 4); else dis_text(uint16_t(a), b, p);
        return;
    }
    const unsigned n = kind == ':' ? 8 : 32;
    if (kind == ':')
        for (unsigned i = 0; i < n; i++) {
            const int v = a + i < size ? c64_mon_read(space, a + i) : -1;
            if (v < 0) { *p++ = '-'; *p++ = '-'; } else p = mhex(p, uint32_t(v), 2);
            *p++ = ' ';
        }
    for (unsigned i = 0; i < n; i++) *p++ = mchar(a + i < size ? c64_mon_read(space, a + i) : -1);
    *p = 0;
}
/* A screen line of a kind the cursor keys can go on from. */
static bool mparse(const char *l, char *kind, uint32_t *a)
{
    if (l[0] != ':' && l[0] != ',' && l[0] != '\'') return false;
    *kind = l[0]; l++;
    return asm_number(&l, a) != 0 && *a < msize_of(mspace);
}

bool UceMenu::mon_poke(int space, uint32_t a, uint8_t v)
{
    if (c64_mon_plain(space, a)) return c64_mon_write(space, a, v);
    return host.mon_write(space, a, v);
}

void UceMenu::mon_list(char kind, uint32_t a, uint32_t to, int lines)
{
    char t[MW + 8];
    const uint32_t size = msize_of(mspace);
    mkind = kind;
    while (!mstop && a < size && (lines > 0 || (lines < 0 && a <= to))) {
        mline(kind, mspace, a, t);
        mon_print(t);
        if (mstop) break;
        a += mstep(kind, mspace, a);
        if (lines > 0) lines--;
    }
    maddr = a < size ? a : 0;
}

void UceMenu::mon_registers()
{
    c64_mon_cpu r; c64_mon_get_cpu(mspace, &r);
    char t[MW + 1], *p = t;
    mon_print("  PC   AC XR YR SP NV-BDIZC");
    *p++ = ';'; p = mhex(p, r.pc, 4); *p++ = ' ';
    const uint8_t v[4] = { r.a, r.x, r.y, r.sp };
    for (int i = 0; i < 4; i++) { *p++ = ' '; p = mhex(p, v[i], 2); }
    *p++ = ' ';
    for (int b = 7; b >= 0; b--) *p++ = char('0' + (r.p >> b & 1));
    *p = 0;
    if (r.jammed) scat(t, "  JAMMED", sizeof t);
    mon_print(t);
    if (mspace < MON_DRIVE1) {
        unsigned l, c; c64_mon_raster(&l, &c);
        const int a = c64_mon_read(MON_CPU, 0), b = c64_mon_read(MON_CPU, 1);
        p = t; for (const char *s = "  $00/$01: "; *s; ) *p++ = *s++;
        p = mhex(p, uint32_t(a), 2); *p++ = ' '; p = mhex(p, uint32_t(b), 2);
        scat(t, "  LINE ", sizeof t); mhex(t + slen(t), l, 3);
        scat(t, "  CYCLE ", sizeof t); mhex(t + slen(t), c, 2);
        mon_print(t);
    }
}

/* Another memory: lines of the old one on the screen would now mean this one. */
bool UceMenu::mon_space(int space)
{
    if (!msize_of(space)) { mon_error(space == MON_REU ? "There is no REU (F5, Memory & REU)." : "This drive is off."); return false; }
    if (space != mspace) { mspace = space; maddr = space == MON_IO ? 0xd000 : space == MON_ROM ? 0xe000 : 0; mon_clear(); }
    return true;
}

/* An address with, if wanted, the memory before it: "D000", "K:0000", "8:0300". */
bool UceMenu::mon_addr(const char *&s, int &space, uint32_t &a)
{
    s = mskip(s);
    char pre[4]; unsigned n = 0;
    while (s[n] && s[n] != ':' && s[n] != ' ' && n < 3) { pre[n] = upper(s[n]); n++; }
    pre[n] = 0;
    if (n && s[n] == ':') {
        int hit = -1; char u[4];
        for (int i = 0; i < MON_SPACES; i++) {
            const char *k = mspace_key[i];
            if (i >= MON_DRIVE1) { utoa(unsigned(drive_number(i - MON_DRIVE1)), u); k = u; }
            if (!strcmp(k, pre)) { hit = i; break; }
        }
        if (hit < 0) { mon_error("No such memory. B lists them."); return false; }
        if (!msize_of(hit)) { mon_error(hit == MON_REU ? "There is no REU." : "This drive is off."); return false; }
        space = hit; s += n + 1;
    }
    if (!asm_number(&s, &a) || (*s && *s != ' ')) { mon_error("The address is wrong."); return false; }
    if (a >= msize_of(space)) { mon_error("There is no such address here."); return false; }
    s = mskip(s);
    return true;
}
bool UceMenu::mon_range(const char *&s, int &space, uint32_t &from, uint32_t &to)
{
    if (!*mskip(s)) { mon_error("From where to where?"); return false; }
    if (!mon_addr(s, space, from)) return false;
    if (!*s) { mon_error("Up to where?"); return false; }
    int sp = space;
    if (!mon_addr(s, sp, to)) return false;
    if (to < from || sp != space) { mon_error("The end is before the start."); return false; }
    return true;
}

/* Bytes and "text"; ?? stands for any byte. mask: 1 exact, 0 any, 2 letter. Their number, 0: wrong. */
static unsigned mbytes(const char *s, uint8_t *b, uint8_t *mask, unsigned max)
{
    unsigned n = 0;
    for (s = mskip(s); *s; s = mskip(s)) {
        if (*s == '"') {
            for (s++; *s && *s != '"'; s++) { if (n == max) return 0; b[n] = uint8_t(*s); mask[n++] = 2; }
            if (*s) s++;
            continue;
        }
        if (n == max) return 0;
        if (*s == '?') { while (*s == '?') s++; b[n] = 0; mask[n++] = 0; continue; }
        uint32_t v;
        if (!asm_number(&s, &v) || v > 0xff || (*s && *s != ' ')) return 0;
        b[n] = uint8_t(v); mask[n++] = 1;
    }
    return n;
}

void UceMenu::mon_count(unsigned n, const char *what)
{
    char t[MW + 1]; scpy(t, what, sizeof t); scat(t, ": ", sizeof t); utoa(n, t + slen(t)); mon_print(t);
}

/* ---- commands that change memory ---- */
void UceMenu::mon_fill(const char *s)
{
    int sp = mspace; uint32_t a, b; uint8_t v[MW], m[MW];
    if (!mon_range(s, sp, a, b)) return;
    const unsigned n = mbytes(s, v, m, MW);
    bool any = false;
    for (unsigned i = 0; i < n; i++) { if (!m[i]) any = true; if (m[i] == 2) v[i] = mbyte(char(v[i])); }
    if (!n || any) { mon_error("Fill with which bytes? F FROM TO BYTES"); return; }
    unsigned bad = 0;
    for (uint32_t i = 0; i <= b - a; i++) if (!mon_poke(sp, a + i, v[i % n])) bad++;
    if (bad) mon_count(bad, "? Bytes that cannot be changed"); else mon_count(b - a + 1, "Bytes filled");
}

void UceMenu::mon_copy(const char *s, bool compare)
{
    int sp = mspace; uint32_t a, b, d;
    if (!mon_range(s, sp, a, b)) return;
    if (!*s) { mon_error("The third address is missing."); return; }
    int dp = mspace;
    if (!mon_addr(s, dp, d)) return;
    const uint32_t n = b - a + 1;
    if (n > msize_of(dp) - d) { mon_error("This goes past the end of the memory."); return; }
    unsigned bad = 0;
    if (compare) {
        char row[MW + 1] = ""; unsigned in = 0;
        for (uint32_t i = 0; i < n && !mstop; i++) {
            if (c64_mon_read(sp, a + i) == c64_mon_read(dp, d + i)) continue;
            bad++;
            const int w = mdigits(sp);
            mhex(row + slen(row), a + i, w); scat(row, " ", sizeof row);
            if (++in == unsigned(MW / (w + 1))) { mon_print(row); row[0] = 0; in = 0; }
        }
        if (in) mon_print(row);
        if (!mstop) { if (bad) mon_count(bad, "Bytes that differ"); else mon_print("No difference."); }
        return;
    }
    const bool down = dp == sp && d > a;           /* overlapping: from the end */
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t i = down ? n - 1 - k : k;
        const int v = c64_mon_read(sp, a + i);
        if (v < 0 || !mon_poke(dp, d + i, uint8_t(v))) bad++;
    }
    if (bad) mon_count(bad, "? Bytes that cannot be copied"); else mon_count(n, "Bytes copied");
}

void UceMenu::mon_hunt(const char *s)
{
    int sp = mspace; uint32_t a, b; uint8_t v[MW], m[MW];
    if (!mon_range(s, sp, a, b)) return;
    const unsigned n = mbytes(s, v, m, MW);
    if (!n) { mon_error("Look for what? H FROM TO BYTES"); return; }
    if (!mon_space(sp)) return;
    mon_show("Searching...");
    char row[MW + 1] = ""; unsigned in = 0, hits = 0;
    const int w = mdigits(sp);
    for (uint32_t i = a; i <= b && !mstop && n <= msize_of(sp) - i; i++) {
        unsigned k = 0;
        for (; k < n; k++) {
            if (!m[k]) continue;
            const int x = c64_mon_read(sp, i + k);
            if (m[k] == 2 ? !msame(x, char(v[k])) : x != v[k]) break;
        }
        if (k < n) continue;
        hits++;
        mhex(row + slen(row), i, w); scat(row, " ", sizeof row);
        if (++in == unsigned(MW / (w + 1))) { mon_print(row); row[0] = 0; in = 0; }
    }
    if (in) mon_print(row);
    if (!mstop) { if (hits) mon_count(hits, "Found"); else mon_print("Not found."); }
}

/* ---- files ---- */
static bool mbad_name(const char *s) { for (; *s; s++) for (const char *b = "/\\:*?<>|"; *b; b++) if (*s == *b) return true; return false; }
/* The "name" in s as a path in the browser's folder; raw: a .bin, without
   the load address. */
bool UceMenu::mon_name(const char *&s, char *full, unsigned max, bool *raw)
{
    char nm[64]; unsigned n = 0;
    s = mskip(s);
    if (*s != '"') { mon_error("The file name in quotes is missing."); return false; }
    for (s++; *s && *s != '"' && n < sizeof nm - 5; s++) nm[n++] = *s;
    nm[n] = 0;
    if (*s == '"') s++;
    s = mskip(s);
    if (!n || mbad_name(nm)) { mon_error("The file name is wrong."); return false; }
    if (!*path || is_ftp(path)) { mon_error("Open a folder in the browser first."); return false; }
    *raw = is_ext(nm, "bin");
    if (!*ext_of(nm)) scat(nm, ".prg", sizeof nm);
    scpy(full, path, max); scat(full, nm, max);
    return true;
}

void UceMenu::mon_save(const char *s)
{
    char full[240], err[100] = ""; bool raw; int sp = mspace; uint32_t a, b; uint8_t one;
    if (!mon_name(s, full, sizeof full, &raw) || !mon_range(s, sp, a, b)) return;
    const unsigned n = b - a + 1;
    if (n > 0x20000) { mon_error("Up to 128 KB fit into one file."); return; }
    if (!raw && a > 0xffff) { mon_error("Use a .bin file above $FFFF."); return; }
    if (!host.may_change(full, false)) { mon_error("This file belongs to the RAD itself."); return; }
    if (host.read_start(full, &one, 1) >= 0 && !confirm("There is a file with this name. Replace it?")) { mon_print("Not saved."); return; }
    unsigned o = 0, bad = 0;
    if (!raw) { mfile[o++] = uint8_t(a); mfile[o++] = uint8_t(a >> 8); }
    for (unsigned i = 0; i < n; i++) { int v = c64_mon_read(sp, a + i); if (v < 0) { v = 0; bad++; } mfile[o++] = uint8_t(v); }
    mon_show("Saving...");
    if (host.write_file(full, mfile, o, err, sizeof err)) { mon_error(err[0] ? err : "The file cannot be written."); return; }
    mon_count(n, "Bytes saved");
    if (bad) mon_count(bad, "? Not readable, saved as 00");
}

void UceMenu::mon_load(const char *s)
{
    char full[240]; bool raw; int sp = mspace; uint32_t a = 0; bool at_given = false;
    if (!mon_name(s, full, sizeof full, &raw)) return;
    if (*s) { if (!mon_addr(s, sp, a)) return; at_given = true; }
    const int got = host.read_start(full, mfile, sizeof mfile);
    if (got < 0) { mon_error("There is no such file here."); return; }
    int skip = 0;
    if (!raw) {
        if (got < 3) { mon_error("The file is too short."); return; }
        skip = 2; if (!at_given) a = mfile[0] | mfile[1] << 8;
    } else if (!at_given) { mon_error("A .bin file needs an address."); return; }
    const unsigned n = unsigned(got - skip);
    if (!n) { mon_error("The file is empty."); return; }
    if (a >= msize_of(sp) || n > msize_of(sp) - a) { mon_error("The file is too long for this address."); return; }
    unsigned bad = 0;
    for (unsigned i = 0; i < n; i++) if (!mon_poke(sp, a + i, mfile[skip + int(i)])) bad++;
    char t[MW + 1]; scpy(t, "Loaded from ", sizeof t); mhex(t + slen(t), a, mdigits(sp)); scat(t, " to ", sizeof t); mhex(t + slen(t), a + n - 1, mdigits(sp));
    mon_print(t);
    if (bad) mon_count(bad, "? Bytes that cannot be changed");
    if (got == int(sizeof mfile)) mon_error("The file may be longer than 128 KB.");
}

/* ---- one line ---- */
void UceMenu::mon_memory_line(const char *s)
{
    const char *const line = mscr[mcy]; const char *q = s; uint32_t a;
    if (!asm_number(&q, &a) || a >= msize_of(mspace)) { mnewline(); mon_error("The address is wrong."); return; }
    unsigned bad = 0, k = 0;
    uint8_t v[8]; bool set[8] = {};
    for (; k < 8; k++) {
        q = mskip(q);
        if (q - line >= (mdigits(mspace) + 2) + 24) break;     /* the text column */
        if (!*q) break;
        if (q[0] == '-' && q[1] == '-') { q += 2; continue; }
        const char *e = q; uint32_t x;
        if (asm_number(&e, &x) != 2 || e - q != 2) { mnewline(); mon_error("Bytes have two digits."); return; }
        v[k] = uint8_t(x); set[k] = true; q = e;
    }
    /* Only what was changed: a chip sees no other write. */
    for (unsigned i = 0; i < k; i++)
        if (set[i] && a + i < msize_of(mspace) && c64_mon_read(mspace, a + i) != v[i] && !mon_poke(mspace, a + i, v[i])) bad++;
    char t[MW + 8]; mline(':', mspace, a, t); scpy(mscr[mcy], t, MW + 1);
    mkind = ':'; maddr = a + 8 < msize_of(mspace) ? a + 8 : 0;
    mnewline();
    if (bad) mon_count(bad, "? Bytes that cannot be changed");
}

bool UceMenu::mon_put(uint32_t a, const uint8_t *b, unsigned n)
{
    unsigned bad = 0;
    if (a + n > msize_of(mspace)) return false;
    for (unsigned i = 0; i < n; i++) if (!mon_poke(mspace, a + i, b[i])) bad++;
    return !bad;
}

void UceMenu::mon_code_line(const char *s)
{
    const char *q = s; uint32_t a; char was[MW + 8]; uint8_t b[3]; const char *why = "";
    if (!asm_number(&q, &a) || a >= msize_of(mspace)) { mnewline(); mon_error("The address is wrong."); return; }
    mline(',', mspace, a, was);
    /* What was changed: the bytes, or the text behind them? */
    char *l = mscr[mcy]; const unsigned bytes_at = unsigned(mdigits(mspace)) + 2, text_at = bytes_at + 9;
    for (unsigned e = slen(l); e && l[e - 1] == ' '; ) l[--e] = 0;
    unsigned n = 0; bool ok = true;
    if (slen(l) > bytes_at && strcmp(l, was)) {
        bool same = slen(l) >= text_at;
        for (unsigned i = bytes_at; same && i < text_at; i++) if (l[i] != was[i]) same = false;
        if (!same) {
            char h[10]; scpy(h, slen(l) > bytes_at ? l + bytes_at : "", sizeof h);
            uint8_t m[3]; uint8_t v[3];
            n = mbytes(h, v, m, 3);
            for (unsigned i = 0; i < n; i++) { if (m[i] != 1) n = 0; b[i] = v[i]; }
            if (!n) { mnewline(); mon_error("Bytes have two digits."); return; }
        } else {
            n = asm_line(uint16_t(a), l + text_at, b, &why);
            if (!n) { mnewline(); mon_error(why); return; }
        }
        ok = mon_put(a, b, n);
    }
    char t[MW + 8]; mline(',', mspace, a, t); scpy(l, t, MW + 1);
    a += mstep(',', mspace, a); mkind = ','; maddr = a < msize_of(mspace) ? a : 0;
    mnewline();
    if (!ok) mon_error("This memory cannot be changed.");
}

void UceMenu::mon_assemble(const char *s)
{
    int sp = mspace; uint32_t a; uint8_t b[3]; const char *why = "";
    if (!*mskip(s)) { mon_error("Where? A ADDRESS INSTRUCTION"); return; }
    if (!mon_addr(s, sp, a) || !mon_space(sp)) return;
    if (!*s) return;                                /* an empty line ends the input */
    const unsigned n = asm_line(uint16_t(a), s, b, &why);
    if (!n) { mon_error(why); return; }
    const bool ok = mon_put(a, b, n);
    char t[MW + 8]; mline(',', mspace, a, t);
    if (mcy) scpy(mscr[mcy - 1], t, MW + 1);         /* the typed line becomes what it made */
    if (!ok) { mon_error("This memory cannot be changed."); return; }
    a += n; mkind = ','; maddr = a < msize_of(mspace) ? a : 0;
    if (a >= msize_of(mspace)) return;
    scpy(mscr[mcy], "A ", MW + 1); mhex(mscr[mcy] + 2, a, mdigits(mspace)); scat(mscr[mcy], " ", MW + 1);
    mcx = int(slen(mscr[mcy]));
}

void UceMenu::mon_set_registers(const char *s)
{
    c64_mon_cpu r; c64_mon_get_cpu(mspace, &r);
    s = mskip(s);
    uint32_t v; bool ok = asm_number(&s, &v) && v <= 0xffff;
    r.pc = uint16_t(v);
    uint8_t *const to[4] = { &r.a, &r.x, &r.y, &r.sp };
    for (int i = 0; ok && i < 4; i++) { s = mskip(s); ok = asm_number(&s, &v) && v <= 0xff; if (ok) *to[i] = uint8_t(v); }
    s = mskip(s);
    if (ok) { unsigned p = 0; int i = 0; for (; i < 8 && (s[i] == '0' || s[i] == '1'); i++) p = p * 2 + unsigned(s[i] - '0'); ok = i == 8; r.p = uint8_t(p); }
    mnewline();
    if (!ok) { mon_error("Registers: PC, 4 bytes and 8 flags."); return; }
    c64_mon_set_cpu(mspace, &r);
}

/* Where the program came from: the last instructions, with what is there now. */
void UceMenu::mon_history()
{
    uint16_t h[64]; char t[MW + 8];
    c64_pc_history(h);
    if (!mon_space(MON_CPU)) return;
    if (c64_turbo_active()) mon_print("(Only those at 1 MHz, not in turbo.)");
    for (int i = 64 - (MROWS - 2); i < 64; i++) { mline(',', MON_CPU, h[i], t); mon_print(t); }
}

void UceMenu::mon_number(const char *s)
{
    uint32_t v; char t[MW + 1], *p = t;
    s = mskip(s);
    if (!asm_number(&s, &v)) { mon_error("Number: 1F, +31 or %11111"); return; }
    *p++ = '$'; p = mhex(p, v, v > 0xffff ? 8 : v > 0xff ? 4 : 2);
    *p++ = ' '; *p++ = ' '; *p++ = '+'; utoa(v, p); p = t + slen(t);
    if (v <= 0xffff) { *p++ = ' '; *p++ = ' '; *p++ = '%'; for (int b = v > 0xff ? 15 : 7; b >= 0; b--) *p++ = char('0' + (v >> b & 1)); }
    if (v <= 0xff) { *p++ = ' '; *p++ = ' '; *p++ = '"'; *p++ = mchar(int(v)); *p++ = '"'; }
    *p = 0;
    mon_print(t);
}

bool UceMenu::mon_choose(const char *s)
{
    int hit = -1;
    static char dn[2][24]; const char *it[MON_SPACES]; int id[MON_SPACES], n = 0, now = 0;
    char key[4]; scpy(key, mskip(s), sizeof key);
    for (unsigned i = 0; key[i]; i++) { key[i] = upper(key[i]); if (key[i] == ':' || key[i] == ' ') { key[i] = 0; break; } }
    for (int i = 0; i < MON_SPACES; i++) {
        const char *k = mspace_key[i]; char u[4];
        it[n] = mspace_name[i];
        if (i >= MON_DRIVE1) {
            utoa(unsigned(drive_number(i - MON_DRIVE1)), u); k = u;
            char *d = dn[i - MON_DRIVE1]; scpy(d, u, 24); scat(d, ": Drive ", 24); scat(d, u, 24); it[n] = d;
        }
        if (*key && !strcmp(k, key)) hit = i;
        if (!msize_of(i)) continue;
        if (i == mspace) now = n;
        id[n++] = i;
    }
    if (!*key) { const int c = pick("Memory", it, n, now); if (c < 0) return false; hit = id[c]; }
    if (hit < 0) { mon_error("No such memory. B lists them."); return false; }
    return mon_space(hit);
}

void UceMenu::mon_help()
{
    viewer("Monitor Help",
        " Move the cursor to a line, change it\n"
        " and press RETURN. Numbers are hex; +12\n"
        " is decimal, %1010 binary. All ranges\n"
        " are with their last byte.\n"
        "\n"
        " M C000 [C0FF]   Memory\n"
        " I C000 [C0FF]   Memory as text\n"
        " D C000 [C0FF]   Disassemble\n"
        " A C000 LDA #$01 Assemble\n"
        " R               Registers\n"
        " W               Last instructions\n"
        " G [C000]        Go on [at an address]\n"
        " F C000 C0FF 00  Fill with bytes/\"text\"\n"
        " T C000 C0FF D000    Copy\n"
        " C C000 C0FF D000    Compare\n"
        " H C000 C0FF 20 ?? FF  Find bytes\n"
        " H C000 C0FF \"TEXT\"    Find text\n"
        " > D020 06       Write bytes at once\n"
        " S \"NAME\" C000 C0FF  Save as .prg;\n"
        "      \"NAME.BIN\" without the address\n"
        " L \"NAME\" [C000]     Load\n"
        " N FF            Number in all forms\n"
        " B [K]           Choose the memory\n"
        " X               Leave the monitor\n"
        "\n"
        " M, D, I without an address go on.\n"
        "\n"
        " F1/F7  Page up and down\n"
        " CRSR at the edge: scroll on\n"
        " F2     Choose the memory\n"
        " F4     Registers\n"
        " F5     PETSCII or screen codes\n"
        " C= HOME  Clear the screen\n"
        " F8     Close the menu, C64 goes on\n"
        "\n"
        " Memories, also before an address, as\n"
        " in M K:0000 or T C:C000 C0FF 8:0300\n"
        " C  what the program sees now\n"
        " R  RAM         O  ROM\n"
        " I  I/O chips   X  REU\n"
        " K  Kawari video memory\n"
        " P  Kawari extra registers (colours)\n"
        " 8, 9 ...  internal drive's memory\n"
        "\n"
        " --  cannot be read without changing\n"
        "     something, or nothing is there.\n"
        " SID registers show the last writes.\n"
        " *   undocumented instruction\n");
}

/* RETURN on the cursor's line. false: leave the monitor. */
bool UceMenu::mon_line()
{
    char line[MW + 1]; scpy(line, mscr[mcy], sizeof line);
    const char *s = mskip(line);
    if (*s == '.') s = mskip(s + 1);
    mlines = 0; mstop = false;
    const char c = upper(*s);
    if (!c || c == '?') { mnewline(); return true; }
    s++;
    if (c == ':') { mon_memory_line(mscr[mcy] + (s - line)); return true; }
    if (c == ',') { mon_code_line(mscr[mcy] + (s - line)); return true; }
    if (c == ';') { mon_set_registers(s); return true; }
    mnewline();
    if (c == '\'') return true;
    if (c != '>' && *s && *s != ' ' && *s != '"') { mon_error("F3 shows the commands."); return true; }
    int sp = mspace; uint32_t a = maddr, b = 0;
    switch (c) {
    case 'M': case 'D': case 'I': {
        const char kind = c == 'M' ? ':' : c == 'D' ? ',' : '\'';
        int lines = c == 'I' ? 16 : MROWS - 2;
        if (*mskip(s)) {
            if (!mon_addr(s, sp, a)) break;
            if (*s) { if (!mon_addr(s, sp, b)) break; if (b < a) { mon_error("The end is before the start."); break; } lines = -1; }
        }
        if (mon_space(sp)) mon_list(kind, a, b, lines);
        break;
    }
    case 'A': mon_assemble(s); break;
    case 'R': mon_registers(); break;
    case 'W': mon_history(); break;
    case 'F': mon_fill(s); break;
    case 'T': mon_copy(s, false); break;
    case 'C': mon_copy(s, true); break;
    case 'H': mon_hunt(s); break;
    case 'S': mon_save(s); break;
    case 'L': mon_load(s); break;
    case 'N': mon_number(s); break;
    case 'B': mon_choose(s); break;
    case 'X': return false;
    case '>': {
        uint8_t v[MW], m[MW];
        if (!mon_addr(s, sp, a)) break;
        const unsigned n = mbytes(s, v, m, MW);
        unsigned bad = n ? 0 : 1;
        for (unsigned i = 0; i < n; i++) if (!m[i]) bad = 1;
        if (bad) { mon_error("Which bytes? > ADDRESS BYTES"); break; }
        for (unsigned i = 0; i < n; i++) if (a + i >= msize_of(sp) || !mon_poke(sp, a + i, m[i] == 2 ? mbyte(char(v[i])) : v[i])) bad++;
        if (bad) mon_count(bad, "? Bytes that cannot be changed");
        break;
    }
    case 'G': {
        if (mspace >= MON_DRIVE1) { mon_error("G is for the C64 only. First: B C"); break; }
        if (*mskip(s)) {
            sp = MON_CPU;
            if (!mon_addr(s, sp, a)) break;
            if (sp != MON_CPU && sp != MON_RAM) { mon_error("The C64 cannot run this memory."); break; }
            if (a > 0xffff) { mon_error("There is no such address here."); break; }
            c64_jump(uint16_t(a));
        }
        closing = true;
        return false;
    }
    default: mon_error("F3 shows the commands."); break;
    }
    return true;
}

/* F1/F7: the page before or after what is on the screen. */
void UceMenu::mon_page(int dir)
{
    char k; uint32_t a = 0; bool any = false;
    for (int i = 0; i < MROWS && !any; i++) any = mparse(mscr[dir > 0 ? MROWS - 1 - i : i], &k, &a);
    if (!any) { k = mkind; a = maddr; }
    else if (dir > 0) a += mstep(k, mspace, a);
    if (dir > 0 && a >= msize_of(mspace)) return;
    if (dir < 0) for (int i = 0; i < MROWS; i++) { const uint32_t st = mstep(k, mspace, a); a = k == ',' ? mbefore(mspace, a) : a > st ? a - st : 0; }
    mon_clear();
    for (int i = 0; i < MROWS && a < msize_of(mspace); i++) { char t[MW + 8]; mline(k, mspace, a, t); scpy(mscr[i], t, MW + 1); a += mstep(k, mspace, a); }
    mkind = k; maddr = a < msize_of(mspace) ? a : 0;
}

void UceMenu::monitor()
{
    static bool begun;
    if (!msize_of(mspace)) mspace = MON_CPU;
    mlines = 0; mstop = false;
    if (!begun) { begun = true; maddr = 0; }
    mon_clear();
    mon_registers();
    for (;;) {
        if (jump) { reload(); return; }  /* an F key in one of its lists or in the help */
        mon_show(nullptr);
        const UceKey k = host.wait_key();
        char *l = mscr[mcy]; unsigned n = slen(l); char kind; uint32_t a;
        mlines = 0; mstop = false;
        switch (k.code) {
        case UK_STOP: reload(); return;
        case UK_MENU: case UK_F8: closing = true; return;
        case UK_LEFT: if (mcx) mcx--; else if (mcy) { mcy--; mcx = MW - 1; } break;
        case UK_RIGHT: if (mcx < MW - 1) mcx++; else if (mcy < MROWS - 1) { mcx = 0; mcy++; } break;
        case UK_UP:
            if (mcy) { mcy--; break; }
            if (mparse(l, &kind, &a) && a) {
                const uint32_t st = mstep(kind, mspace, a);
                a = kind == ',' ? mbefore(mspace, a) : a > st ? a - st : 0;
                char t[MW + 8]; mline(kind, mspace, a, t);
                mscroll(-1); scpy(mscr[0], t, MW + 1);
            }
            break;
        case UK_DOWN:
            if (mcy < MROWS - 1) { mcy++; break; }
            if (mparse(l, &kind, &a)) {
                a += mstep(kind, mspace, a);
                if (a >= msize_of(mspace)) break;
                char t[MW + 8]; mline(kind, mspace, a, t);
                mscroll(1); scpy(mscr[MROWS - 1], t, MW + 1);
                mkind = kind; maddr = a + mstep(kind, mspace, a); if (maddr >= msize_of(mspace)) maddr = 0;
            } else mscroll(1);
            break;
        case UK_F1: case UK_PGUP: mon_page(-1); break;
        case UK_F7: case UK_PGDN: mon_page(1); break;
        case UK_F2: mon_choose(""); break;
        case UK_F3: mon_help(); break;
        case UK_F4: mcx = 0; while (mcy < MROWS - 1 && mscr[mcy][0]) mcy++; if (mscr[mcy][0]) mscroll(1); mon_registers(); break;
        case UK_F5:
            mcodes = !mcodes;
            for (int y = 0; y < MROWS; y++) if (mscr[y][0] != ',' && mparse(mscr[y], &kind, &a)) { char t[MW + 8]; mline(kind, mspace, a, t); scpy(mscr[y], t, MW + 1); }
            break;
        case UK_HOME: if (k.cbm) mon_clear(); else mcx = mcy = 0; break;
        case UK_DEL:
            if (!mcx) break;
            mcx--;
            if (unsigned(mcx) < n) for (unsigned i = unsigned(mcx); i < n; i++) l[i] = l[i + 1];
            break;
        case UK_INS:
            if (unsigned(mcx) < n && n < MW) { for (unsigned i = n + 1; i > unsigned(mcx); i--) l[i] = l[i - 1]; l[mcx] = ' '; }
            break;
        case UK_RETURN:
            if (!mon_line()) { if (!closing) reload(); return; }
            break;
        case UK_SPACE: case UK_CHAR: {
            if (k.cbm) break;
            const char c = k.code == UK_SPACE ? ' ' : k.ch;
            if (c < ' ' || c > '~') break;
            /* A new command over an old line of output: the rest of that goes. */
            if (!mcx && c != ' ' && c != ':' && c != ',' && c != ';' && c != '\'' && !(*l >= 'A' && *l <= 'Z') && *l != '>') l[n = 0] = 0;
            if (*l == ',' && mcx == mdigits(mspace) + 12 && c != ' ' && unsigned(mcx) < n) l[n = unsigned(mcx)] = 0;    /* a new instruction */
            while (n < unsigned(mcx)) l[n++] = ' ';
            if (n == unsigned(mcx)) l[n + 1] = 0;
            l[mcx] = upper(c);
            if (mcx < MW - 1) mcx++;
            break;
        }
        default: break;
        }
    }
}
