/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: the emulated drive as a 1581. Included by drive.c,
 * which has the CPU, the bus and the timing between the cores.
 *
 * Wiring follows VICE (src/drive/iec/cia1581d.c, memiec.c):
 *   2 MHz 6502; $0000-$1FFF RAM (here to $3FFF, as with a RAMBOard), $4000-$5FFF CIA 8520 (used as a 6526),
 *   $6000-$7FFF WD1772, $8000-$FFFF ROM.
 *   CIA PA0 side, PA1 ready (0 = a disk is turning), PA2 motor (0 = on), PA3-4 device number (0 = 8), PA6 LED,
 *   PA7 disk change (0 = changed); PB0 DATA in, PB1 DATA out, PB2 CLK in,
 *   PB3 CLK out, PB4 ATN acknowledge, PB5 fast serial direction, PB6 write
 *   protect (1 = writable), PB7 ATN in; FLAG = ATN going low.
 *   DATA is also pulled low while ATN is low and PB4 is 1.
 * The fast serial line does not exist on a C64. */
#include "../cia/alarm.h"
#include "../cia/cia.h"
#include "interrupt.h"

static uint8_t ram81[16384], rom81[32768];
static uint8_t rompc[32768];                    /* a 1581 ROM that also reads PC disks */
static uint8_t romhd[32768];                    /* a 1581 ROM for HD disks (github.com/omnicron-c64/1581-hd-rom) */
static bool have_rom81, have_rompc, have_romhd, cia81_ready;
static uint16_t idle_hd;                        /* where its idle loop looks for a command */
/* Those ROMs start in their CBM (DD) mode after every reset. With a PC or HD
   disk in the drive they get the command for its mode as soon as the DOS is ready:
   in the command buffer, as if it had come over the bus. Until then the disk
   counts as not inserted, or the DOS tries for 5 seconds to read it as a
   CBM disk. */
static bool pc_command;
static inline bool d81_needs_command(void) { return pc_disk || hd_disk; }
static inline uint16_t d81_idle(void) { return hd_disk ? idle_hd : 0xb0f7; }
static void d81_pc_command(void)
{
    const char *cmd = hd_disk ? "U0>H" : "U0>M2";
    const uint8_t n = (uint8_t)strlen(cmd);
    pc_command = false;
    fdd81.disk = fdd81.change = true; fdd81.at = -1;
    memcpy(ram81 + 0x200, cmd, n + 1u);
    ram81[0xcd] = n; ram81[0xce] = 2;   /* pointer to its end */
    ram81[0x53] = 0x6f;                              /* command channel */
    ram81[0x7b] = 1;                                 /* a command is waiting */
}
/* Such a disk is in: core 3 watches for the idle loop, and for the DOS
   starting again by itself ("UJ"), which also ends the mode. */
static bool d81_watch;
static void d81_watched(uint16_t a)
{
    if (a == d81_idle()) { if (pc_command) d81_pc_command(); return; }
    const uint8_t *rom = hd_disk ? romhd : rompc;
    if (pc_command || !fdd81.disk || a != (rom[0x7ffc] | rom[0x7ffd] << 8)) return;
    fdd_flush(&fdd81);
    pc_command = true; fdd81.disk = false; fdd81.at = -1;
}
static wd1770_t wd81;
static alarm_context_t alarms81;
static cia_context_t cia81;
static CLOCK alarm81_next = CLOCK_MAX;
static bool irq81;
static uint8_t pa81 = 0xff, pb81 = 0xff;        /* port pins as driven (inputs read 1) */
static int rmw81;

static void c81_int_clk(cia_context_t *c, int v, CLOCK clk) { (void)c; (void)clk; irq81 = v != 0; }
static void c81_int(cia_context_t *c, int v) { (void)c; irq81 = v != 0; }
static void c81_undump(cia_context_t *c, CLOCK clk, uint8_t b) { (void)c; (void)clk; (void)b; }
static void c81_store_pa(cia_context_t *c, CLOCK clk, uint8_t b)
{
    (void)c; (void)clk;
    wd1770_execute(&wd81);                       /* up to now with the old side and motor */
    fdd81.head = b & 1 ? 0 : 1;
    if (fdd81.motor != !(b & 4)) sound_event(DQ_MOTOR, !(b & 4), 0);
    fdd81.motor = !(b & 4);
    pa81 = b;
}
static void c81_store_pb(cia_context_t *c, CLOCK clk, uint8_t b)
{
    (void)c; (void)clk;
    const uint8_t old = pb81;
    pb81 = b;
    if (b != old) pb_changed(old);
}
static uint8_t c81_read_pa(cia_context_t *c)
{
    const uint8_t in = (uint8_t)((fdd81.change ? 0 : 0x80) | dev_no << 3 | (fdd81.motor && fdd81.disk ? 0 : 2) | 0x65), ddr = c->c_cia[CIA_DDRA];
    return (uint8_t)((in & ~ddr) | (c->c_cia[CIA_PRA] & ddr));
}
static uint8_t c81_read_pb(cia_context_t *c)
{
    const uint8_t l = bus_low(), ddr = c->c_cia[CIA_DDRB];
    const uint8_t in = (uint8_t)(((l >> 2) & 1) | ((l << 1) & 4) | ((l & 1) << 7) | (fdd81.protect ? 0 : 0x40));
    return (uint8_t)((in & ~ddr) | (c->c_cia[CIA_PRB] & ddr));
}
static void c81_nothing(cia_context_t *c) { (void)c; }
static void c81_store_sdr(cia_context_t *c, uint8_t b) { (void)c; (void)b; }
static void c81_pulse(cia_context_t *c, CLOCK clk) { (void)c; (void)clk; }

static void d81_setup(void)
{
    alarm_context_init(&alarms81, "1581");
    memset(&cia81, 0, sizeof cia81);
    cia81.rmw_flag = &rmw81;
    cia81.clk_ptr = (CLOCK *)&dclk;
    /* TOD does not count: jumper J1 is open with a WD1772. */
    cia81.power_freq = 0; cia81.ticks_per_sec = 2000000; cia81.todticks = 100000;
    ciacore_setup_context(&cia81);
    cia81.write_offset = 0;
    cia81.model = CIA_MODEL_6526A;
    cia81.irq_line = IK_IRQ;
    cia81.myname = (char *)"CIA1581";
    cia81.undump_ciapa = cia81.undump_ciapb = c81_undump;
    cia81.store_ciapa = c81_store_pa; cia81.store_ciapb = c81_store_pb; cia81.store_sdr = c81_store_sdr;
    cia81.read_ciapa = c81_read_pa; cia81.read_ciapb = c81_read_pb;
    cia81.read_ciaicr = cia81.read_sdr = cia81.do_reset_cia = c81_nothing;
    cia81.cia_set_int_clk = c81_int_clk; cia81.cia_restore_int = c81_int;
    cia81.pulse_ciapc = c81_pulse;
    ciacore_init(&cia81, &alarms81, NULL);
    wd81.fdd = &fdd81; wd81.cpu_clk_ptr = (CLOCK *)&dclk; wd81.is1772 = 1; wd81.clock_frequency = 2;
    cia81_ready = true;
}
static void d81_reset(void)
{
    memset(ram81, 0, sizeof ram81);
    irq81 = false;
    pc_command = d81_needs_command() && (fdd81.disk || pc_command);
    if (pc_command) { fdd_flush(&fdd81); fdd81.disk = false; fdd81.at = -1; }
    pa81 = pb81 = 0xff;
    if (fdd81.motor) sound_event(DQ_MOTOR, 0, 0);
    fdd81.motor = false; fdd81.head = 0;
    wd1770_reset(&wd81);
    ciacore_reset(&cia81);
    alarm81_next = alarm_context_next_pending_clk(&alarms81);
}
static void d81_dispatch(void)
{
    while (dclk >= alarm_context_next_pending_clk(&alarms81)) alarm_context_dispatch(&alarms81, dclk);
    alarm81_next = alarm_context_next_pending_clk(&alarms81);
}
static uint8_t d81_rd(uint16_t a)
{
    switch (a >> 13) {
    case 0: case 1: return ram81[a];
    case 2: { const uint8_t v = ciacore_read(&cia81, a & 15); alarm81_next = alarm_context_next_pending_clk(&alarms81); return v; }
    case 3: return wd1770_read(&wd81, a & 3);
    }
    return (hd_disk ? romhd : pc_disk ? rompc : rom81)[a & 0x7fff];
}
static void d81_wr(uint16_t a, uint8_t v)
{
    switch (a >> 13) {
    case 0: case 1: ram81[a] = v; break;
    case 2: ciacore_store(&cia81, a & 15, v); alarm81_next = alarm_context_next_pending_clk(&alarms81); break;
    case 3:
#ifdef WDLOG
        fprintf(stderr, "%llu wd%d=%02x pc %04x trk %d head %d motor %d st %02x\n", (unsigned long long)dclk, a & 3, v, dcpu.pc, fdd81.track, fdd81.head, fdd81.motor, wd81.status);
#endif
        wd1770_store(&wd81, a & 3, v); break;
    }
}
static void d81_atn_low(void) { ciacore_set_flag(&cia81); alarm81_next = alarm_context_next_pending_clk(&alarms81); }

/* The disk: 80 tracks (up to 83) of 40 sectors, with or without error bytes
   (one a sector). Returns the tracks, 0: not a .d81. */
static int d81_tracks_of(unsigned bytes)
{
    for (unsigned t = 80; t <= D81_TRACKS; t++)
        if (bytes == t * D81_TRACK || bytes == t * (D81_TRACK + 40u)) return (int)t;
    return 0;
}
static bool is_d81(unsigned bytes) { return d81_tracks_of(bytes) != 0; }
static unsigned d81_data_bytes(void) { return hd_disk ? HD_BYTES : pc_disk ? PC_BYTES : (unsigned)d81_tracks * D81_TRACK; }
static void d81_insert(const uint8_t *img, unsigned bytes)
{
    fdd81.dirty = false;
    fdd81.len = hd_disk ? FD_RAW * 2 : FD_RAW;
    fdd81.pos %= fdd81.len;
    d81_tracks = d81_needs_command() ? 80 : d81_tracks_of(bytes);
    memcpy(d81, img, d81_data_bytes());
    fdd81.at = -1; fdd81.disk = fdd81.change = true;
}
static void d81_eject(void) { fdd_flush(&fdd81); fdd81.disk = pc_command = false; fdd81.at = -1; fdd81.change = true; }
