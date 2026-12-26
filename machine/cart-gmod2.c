/* SPDX-License-Identifier: GPL-2.0-or-later
 * GMod2: 512 KB flash (AM29F040, 64 banks of 8 KB) and a 2 KB serial
 * EEPROM (M93C86, 1024 words) for saves. Included by cart.c. Follows VICE
 * (src/c64/cart/gmod2.c, src/core/m93c86.c, src/core/flash040core.c).
 *
 * $DE00-$DEFF: bits 0-5 bank (write), and to the EEPROM: bit 4 data in,
 *   bit 5 clock, bit 6 select (the ROM is off then), bit 7 with bit 6:
 *   writes to $E000-$FFFF go to the flash. Reading while the EEPROM is
 *   selected: bit 7 = its data output. */

/* ---- EEPROM ---- */

#define EE_BYTES 2048u
enum { EE_NONE, EE_00, EE_WRITE, EE_READ, EE_ERASE, EE_WEN, EE_WDS, EE_ERAL, EE_WRAL, EE_DUMMY, EE_DATA, EE_BUSY, EE_READY };
static struct {
    uint8_t cs, clk, di, dout, cmd, wen;
    uint32_t in, out;
    unsigned in_n, out_n, addr;
} ee;
static uint8_t ee_data[EE_BYTES];
static uint32_t ee_serial;                  /* +1 after every change; core 0 looks at it */

static void ee_put(unsigned word, unsigned v) { ee_data[word * 2] = (uint8_t)(v >> 8); ee_data[word * 2 + 1] = (uint8_t)v; }
static void ee_changed(void) { __atomic_store_n(&ee_serial, ee_serial + 1, __ATOMIC_RELEASE); }
static void ee_in_clear(void) { ee.in = 0; ee.in_n = 0; }

static uint8_t ee_read(void)
{
    if (!ee.cs) return 0;
    if (ee.cmd == EE_BUSY) { ee.cmd = EE_READY; return 0; }     /* busy for one look, like VICE */
    if (ee.cmd == EE_READY) { ee.cmd = EE_NONE; return 1; }
    return ee.dout;
}

static void ee_select(uint8_t v)
{
    if (!ee.cs && v) ee_in_clear();
    else if (ee.cs && !v) {
        /* A write starts when the chip is deselected; a read ends. */
        if (ee.cmd == EE_WRITE || ee.cmd == EE_WRAL || ee.cmd == EE_ERAL || ee.cmd == EE_ERASE) ee.cmd = EE_BUSY;
        else if (ee.cmd == EE_READ || ee.cmd == EE_DUMMY || ee.cmd == EE_DATA) ee.cmd = EE_NONE;
    }
    ee.cs = v;
}

/* All bits of a command are in: address in bits 0-9, data for writes. */
static void ee_command(void)
{
    const uint32_t in = ee.in;
    if (ee.in_n == 13) {
        switch (ee.cmd) {
        case EE_READ: ee.addr = in & 0x3ff; ee.cmd = EE_DUMMY; ee_in_clear(); break;
        case EE_WDS: case EE_WEN: ee.wen = ee.cmd == EE_WEN; ee.cmd = EE_NONE; ee_in_clear(); break;
        case EE_ERASE: case EE_ERAL:
            ee_in_clear();
            if (!ee.wen) { ee.cmd = EE_NONE; break; }
            if (ee.cmd == EE_ERASE) ee_put(in & 0x3ff, 0xffff); else memset(ee_data, 0xff, sizeof ee_data);
            ee_changed();
            break;
        }
    } else if (ee.in_n == 29 && (ee.cmd == EE_WRITE || ee.cmd == EE_WRAL)) {
        ee_in_clear();
        if (!ee.wen) { ee.cmd = EE_NONE; return; }
        if (ee.cmd == EE_WRITE) ee_put(in >> 16 & 0x3ff, in & 0xffff);
        else for (unsigned w = 0; w < EE_BYTES / 2; w++) ee_put(w, in & 0xffff);
        ee_changed();
    }
}

static void ee_clock(uint8_t v)
{
    const bool rise = v && !ee.clk;
    ee.clk = v;
    if (!ee.cs || !rise) return;
    if (ee.cmd == EE_DUMMY || ee.cmd == EE_DATA) {
        if (ee.cmd == EE_DUMMY) { ee.cmd = EE_DATA; ee.out = ee_data[ee.addr * 2]; ee.out_n = 0; }
        ee.dout = ee.out >> 7 & 1;
        ee.out <<= 1;
        if (++ee.out_n == 8) ee.out = ee_data[ee.addr * 2 + 1];
        else if (ee.out_n == 16) { ee.addr = (ee.addr + 1) & (EE_BYTES / 2 - 1); ee.out = ee_data[ee.addr * 2]; ee.out_n = 0; }
        return;
    }
    ee.in = ee.in << 1 | ee.di;
    ee.in_n++;
    switch (ee.in_n) {
    case 1: if (!ee.di) ee_in_clear(); break;                   /* start bit */
    case 3: { static const uint8_t c[4] = { EE_00, EE_WRITE, EE_READ, EE_ERASE }; ee.cmd = c[ee.in & 3]; break; }
    case 5: if (ee.cmd == EE_00) { static const uint8_t c[4] = { EE_WDS, EE_WRAL, EE_ERAL, EE_WEN }; ee.cmd = c[ee.in & 3]; } break;
    default: ee_command(); break;
    }
}

/* ---- flash: also the two chips of an EasyFlash ---- */

#define FL_BYTES 0x80000u
enum { FL_READ, FL_MAGIC1, FL_MAGIC2, FL_ID, FL_PROGRAM, FL_PROGRAM_ERROR, FL_ERASE1, FL_ERASE2, FL_ERASE_SELECT,
       FL_CHIP, FL_SECTOR, FL_SECTOR_WAIT, FL_SUSPEND };
typedef struct {
    uint8_t st, base, byte, sectors;
    CLOCK until;
    uint8_t *rom;
    unsigned magic1, magic2, mask;          /* addresses of the command writes */
    unsigned wait_cycles, sector_cycles, chip_cycles;      /* how long erasing takes */
} flash_chip;
static flash_chip fl_lo, fl_hi;             /* ROML; ROMH (EasyFlash) */
static uint32_t fl_serial;                  /* +1 after every change; core 0 looks at it */

static void fl_changed(void) { __atomic_store_n(&fl_serial, fl_serial + 1, __ATOMIC_RELEASE); }
/* Reads must go through fl_read() while a chip does not simply show its contents. */
static void fl_special(void) { cart_special = fl_lo.st != FL_READ || fl_hi.st != FL_READ; }
/* type_b: an AM29F040B, which looks at 11 address bits of the commands, not 15. */
static void fl_init(flash_chip *fl, uint8_t *rom, bool type_b)
{
    memset(fl, 0, sizeof *fl);
    fl->st = fl->base = FL_READ; fl->until = CLOCK_MAX; fl->rom = rom;
    fl->magic1 = type_b ? 0x555 : 0x5555; fl->magic2 = type_b ? 0x2aa : 0x2aaa; fl->mask = type_b ? 0x7ff : 0x7fff;
    fl->wait_cycles = type_b ? 50 : 80; fl->sector_cycles = type_b ? 1000000 : 2000000; fl->chip_cycles = type_b ? 8000000 : 14000000;
}

/* An erase that has finished by now. */
static void fl_time(flash_chip *fl)
{
    while (maincpu_clk >= fl->until) {
        if (fl->st == FL_SECTOR_WAIT) { fl->st = FL_SECTOR; fl->until += fl->sector_cycles; continue; }
        if (fl->st == FL_CHIP) { memset(fl->rom, 0xff, FL_BYTES); fl->sectors = 0; }
        else if (fl->sectors) {
            const unsigned s = (unsigned)__builtin_ctz(fl->sectors);
            memset(fl->rom + s * 0x10000, 0xff, 0x10000);
            fl->sectors &= (uint8_t)(fl->sectors - 1);
        }
        fl_changed();
        if (fl->sectors) fl->until += fl->sector_cycles; else { fl->until = CLOCK_MAX; fl->st = fl->base; }
    }
}

static uint8_t fl_read(flash_chip *fl, unsigned a)
{
    fl_time(fl);
    uint8_t v = fl->rom[a];
    switch (fl->st) {
    case FL_ID:
        if ((a & 0xff) == 0) v = 0x01; else if ((a & 0xff) == 1) v = 0xa4; else if ((a & 0xff) == 2) v = 0;
        break;
    case FL_PROGRAM_ERROR: v = (uint8_t)(((fl->byte ^ 0x80) & 0x80) | (maincpu_clk & 2) << 5 | 0x20); break;
    case FL_CHIP: case FL_SECTOR: case FL_SECTOR_WAIT: case FL_SUSPEND:
        v = fl->byte;
        fl->byte ^= 0x40;
        if (fl->st != FL_SECTOR_WAIT) v |= 0x08;
        break;
    }
    fl_special();
    return v;
}

static void fl_write(flash_chip *fl, unsigned a, uint8_t v)
{
    const bool m1 = (a & fl->mask) == fl->magic1, m2 = (a & fl->mask) == fl->magic2;
    fl_time(fl);
    switch (fl->st) {
    case FL_READ: if (m1 && v == 0xaa) fl->st = FL_MAGIC1; break;
    case FL_MAGIC1: fl->st = m2 && v == 0x55 ? FL_MAGIC2 : fl->base; break;
    case FL_MAGIC2:
        fl->st = fl->base;
        if (!m1) break;
        if (v == 0x90) fl->st = fl->base = FL_ID;
        else if (v == 0xf0) fl->st = fl->base = FL_READ;
        else if (v == 0xa0) fl->st = FL_PROGRAM;
        else if (v == 0x80) fl->st = FL_ERASE1;
        break;
    case FL_PROGRAM:
        fl->byte = v;
        fl->rom[a] &= v;                    /* programming only clears bits */
        fl->st = fl->rom[a] == v ? fl->base : FL_PROGRAM_ERROR;
        fl_changed();
        break;
    case FL_ERASE1: fl->st = m1 && v == 0xaa ? FL_ERASE2 : fl->base; break;
    case FL_ERASE2: fl->st = m2 && v == 0x55 ? FL_ERASE_SELECT : fl->base; break;
    case FL_ERASE_SELECT:
        if (m1 && v == 0x10) { fl->st = FL_CHIP; fl->byte = 0; fl->until = maincpu_clk + fl->chip_cycles; }
        else if (v == 0x30) { fl->sectors |= (uint8_t)(1u << (a >> 16)); fl->st = FL_SECTOR_WAIT; fl->byte = 0; fl->until = maincpu_clk + fl->wait_cycles; }
        else fl->st = fl->base;
        break;
    case FL_SECTOR_WAIT:
        if (v == 0x30) fl->sectors |= (uint8_t)(1u << (a >> 16));
        else { fl->st = fl->base; fl->sectors = 0; fl->until = CLOCK_MAX; }
        break;
    case FL_SECTOR: if (v == 0xb0) { fl->st = FL_SUSPEND; fl->until = CLOCK_MAX; } break;
    case FL_SUSPEND: if (v == 0x30) { fl->st = FL_SECTOR; fl->until = maincpu_clk + fl->sector_cycles; } break;
    case FL_PROGRAM_ERROR: case FL_ID:
        if (m1 && v == 0xaa) fl->st = FL_MAGIC1;
        if (v == 0xf0) fl->st = fl->base = FL_READ;
        break;
    }
    fl_special();
}

/* ---- the cartridge ---- */

static void gmod2_store(uint8_t v)
{
    cart_reg = v;
    cart_set_banks(v & 0x3f, 0);
    cart_set_mode((v & 0x40) ? CMODE_OFF : CMODE_8K);
    cart_flash_wr = (v & 0xc0) == 0xc0;
    ee_select(v >> 6 & 1);
    if (ee.cs) ee.di = v >> 4 & 1;
    ee_clock(v >> 5 & 1);
}
static uint8_t gmod2_io_read(void)
{
    return ee.cs ? (uint8_t)(ee_read() << 7 | (open_bus() & 0x7f)) : open_bus();
}
/* $E000-$FFFF written in flash mode. */
static void cart_flash_store(uint16_t a, uint8_t v) { fl_write(&fl_lo, (a & 0x1fff) + (cart_lo_bank << 13), v); }
static void gmod2_reset(void) { gmod2_store(0); ee.cmd = EE_NONE; ee_in_clear(); fl_lo.st = fl_lo.base = FL_READ; fl_lo.sectors = 0; fl_lo.until = CLOCK_MAX; fl_special(); }
/* A new cartridge: an empty EEPROM until cart_eeprom_load(). */
static void gmod2_init(void) { memset(&ee, 0, sizeof ee); memset(ee_data, 0xff, sizeof ee_data); fl_init(&fl_lo, cart_lo, false); memset(&fl_hi, 0, sizeof fl_hi); fl_special(); }

/* ---- for the kernel (core 0) ---- */

unsigned cart_eeprom_size(void) { return cart_kind == CRT_GMOD2 ? EE_BYTES : 0; }
uint32_t cart_eeprom_serial(void) { return __atomic_load_n(&ee_serial, __ATOMIC_ACQUIRE); }
void cart_eeprom_get(uint8_t *to) { memcpy(to, ee_data, EE_BYTES); }
void cart_eeprom_load(const uint8_t *from) { memcpy(ee_data, from, EE_BYTES); }
