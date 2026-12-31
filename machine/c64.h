/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: 6510 + 64K RAM + ROMs + Kawari VIC-II on the Pi.
 * SID ($D400-$D7FF), CIA1 ($DC00) and CIA2 ($DD00) are external: every
 * access goes through c64_io, which is the real C64 on hardware and a
 * stub on the PC host build. */
#ifndef RK_C64_H
#define RK_C64_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Two separate things: the clock of the C64 it runs in (c64_hz: the real SID,
   the serial bus and all pacing follow it) and the picture of the emulated
   VIC-II (c64_ntsc). Normally both fit; a PAL C64 can also show NTSC, then
   with 57.6 pictures a second. Both start as PAL. */
#define C64_PAL_HZ 985248u
#define C64_NTSC_HZ 1022727u
extern uint32_t c64_hz;
extern bool c64_ntsc;
extern unsigned c64_frame_cycles;       /* 63 x 312 or 65 x 263 */
/* Emulation paused or not started. The VIC-II begins a new picture. */
void c64_set_video(uint32_t hz, bool ntsc);
/* pictures a second, rounded */
static inline unsigned c64_fps(void) { return (c64_hz + c64_frame_cycles / 2) / c64_frame_cycles; }

/* Visible picture. Kawari doubles horizontal resolution (80 col modes), so
   one low-res pixel is two frame buffer pixels. 32 low-res pixels of border
   on each side, PAL lines 16..287. NTSC shows lines 28..262 and then 0..11:
   247 rows, the text at the same place as on PAL, black above and below. */
#define C64_FB_WIDTH 768
#define C64_FB_HEIGHT 272
#define C64_FB_FIRST_LINE 16
#define C64_NTSC_FIRST 28
#define C64_NTSC_LAST 11
/* Row of a raster line, or -1 if it is not shown. */
static inline int c64_fb_row(unsigned line, bool ntsc)
{
    if (ntsc) return line >= C64_NTSC_FIRST ? (int)line - C64_FB_FIRST_LINE : line <= C64_NTSC_LAST ? (int)line + 263 - C64_FB_FIRST_LINE : -1;
    return line >= C64_FB_FIRST_LINE && line < C64_FB_FIRST_LINE + C64_FB_HEIGHT ? (int)line - C64_FB_FIRST_LINE : -1;
}

typedef struct {
    /* addr is canonical: $D400-$D41F, $DC00-$DC0F or $DD00-$DD0F.
       clk is the emulated cycle of the access, for pacing. */
    uint8_t (*read)(void *ctx, uint16_t addr, uint64_t clk);
    void (*write)(void *ctx, uint16_t addr, uint8_t value, uint64_t clk);
    /* Physical /IRQ and /NMI, true = asserted (low). Polled once per
       instruction. */
    void (*lines)(void *ctx, bool *irq, bool *nmi);
    void *ctx;
    /* Optional: the program will read $DD00 at cycle clk (just ahead). Called
       once per emulated cycle until it returns true: the host then has done
       that read already (it must not come late) and hands it out in read(). */
    bool (*read_ahead)(void *ctx, uint64_t clk);
    /* Optional: JiffyDOS in the KERNAL ROM reads a byte's four bit pairs now,
       the last at cycle end. first: timed from the write before this one.
       True: reads done ahead (read_ahead) are wanted. */
    bool (*jiffy_byte)(void *ctx, bool first, uint64_t end);
    /* Optional: JiffyDOS LOAD starts a byte with the write at clk: BIT $DD00
       at clk + 4, unless bit 6 is 0 then write a at clk + 12 and read at
       clk + 16, 26, 37 and 48. True: the host does all that on time by
       itself (called through read_ahead with clk = ~0) and hands it out. */
    bool (*jiffy_load)(void *ctx, uint8_t a, uint64_t clk);
    /* Optional: microseconds by which cycle clk comes too late (0 or less: in
       time). Turbo slows down while the host cannot keep up. */
    int (*lag)(void *ctx, uint64_t clk);
} c64_io;

typedef struct {
    uint64_t frames, instructions, io_reads, io_writes, ba_stalls;
    bool jammed;
    uint16_t pc;
    uint16_t jam_pc;              /* address of the first JAM opcode hit */
    uint64_t jam_clk;
    uint16_t jam_history[64];     /* instruction addresses before the JAM, oldest first */
    bool exit_written;            /* VICE debug register $D7FF written */
    uint8_t exit_code;
} c64_stats;

/* ROMs: basic 8K, kernal 8K, chargen 4K. Copied. */
void c64_set_kernal(const uint8_t *kernal);
void c64_set_basic(const uint8_t *basic);
void c64_set_chargen(const uint8_t *chargen);
const uint8_t *c64_rom(int slot);   /* in use: 0 KERNAL, 1 BASIC, 2 characters */
/* RAM to its power-on pattern (for a cold start; reset afterwards). */
/* BASIC in the Kawari's 80 columns (emulation paused); see c80.c. */
/* The time of day, tenths of a second since midnight, before each picture:
   for CIA 1's clock until a program sets it, and with ti also for BASIC's
   TI$, once after a reset, at the first prompt. */
void c64_time(unsigned tenths, bool ti);
void c64_set_80(bool on);
int c64_get_80(void);               /* -1: not with this KERNAL, 0: off, 1: on, 40 columns now, 2: 80 columns now */
const uint8_t *c64_text80(void);    /* 80 x 25 screen codes, or NULL in 40 columns */
void c64_clear_ram(void);
/* Turbo CPU: 1 = normal, up to 48 = bus accesses per machine cycle. The speed
   from the menu; c64_turbo_x10() is what was reached lately, in 0.1 MHz. */
unsigned c64_turbo_x10(void);
typedef struct { uint64_t clk; int late_us; uint16_t pc; uint8_t cap; } c64_turbo_event;
extern c64_turbo_event c64_turbo_log[16];
extern unsigned c64_turbo_events;
bool c64_get_badline(void);
void c64_set_turbo(unsigned n);
void c64_set_fastcpu(bool on);
enum { RK_TURBO_OFF, RK_TURBO_MANUAL, RK_TURBO_REGS, RK_TURBO_BIT, RK_TURBO_C64U };   /* C64U: $D031 with the C64 Ultimate's speeds (up to 64 MHz) */
void c64_set_turbo_mode(int mode);
int c64_get_turbo_mode(void);
void c64_set_badline(bool on);      /* turbo: the VIC-II stops the CPU as at 1 MHz */
unsigned c64_get_turbo(void);
bool c64_turbo_active(void);
/* Ultimate Audio sampler registers at $DF20-$DFFF (REU keeps $DF00-$DF1F). */
void c64_set_sampler(bool on);
/* Second real SID inside the C64: its address, or 0 for none. */
#define C64_SID2_BASES { 0xd420, 0xd500, 0xde00 }
void c64_set_sid2(uint16_t base);
uint16_t c64_sid2(void);
bool c64_sampler(void);
/* Ultimate Command Interface at $DF1B-$DF1F (uci.h). */
void c64_set_uci(bool on);
bool c64_uci(void);
uint8_t *c64_reu_ram(void);
/* REU size in KB: 0 (none), 128, 256, 512, 1024 ... 16384. Fills the REU
   with its power-up pattern and resets its registers; -1 for a bad size. */
int reu_set_size(unsigned kb);
unsigned reu_get_size(void);
void c64_init(const uint8_t *basic, const uint8_t *kernal, const uint8_t *chargen,
              const c64_io *io);
void c64_reset(void);
/* Run until the VIC-II completes a frame (or max_cycles pass). Returns
   cycles executed. */
uint64_t c64_run_frame(uint64_t max_cycles);
/* Debug profile, ARM cycles: total in c64_run_frame; vic = VIC-II cycles,
   cia = CIA alarms, lines = IRQ/NMI line reads, ext = real bus I/O (with
   pacing waits). Set on = 1 to collect. */
typedef struct { int on, lite; uint64_t total, vic, cia, lines, ext, cycles, instr, vic_hist[6], ev[5]; } c64_profile;
/* ev: ARM event counters over the loop: instructions, L1D refills, L2 refills,
   L1I refills, branch mispredicts (c64_prof_events_init programs them). */
void c64_prof_events_init(void);
extern c64_profile c64_prof;
uint64_t c64_clock(void);
/* Emulated 1541 on/off (see c64.c); returns the value for real $DD00. */
uint8_t c64_set_drive(bool on);
void c64_set_drive2(bool on);
uint8_t c64_share_bus(bool on);       /* real devices beside the internal drives */
bool c64_bus_shared(void);
extern unsigned c64_serial_step;
bool c64_kawari_picture(void);
bool c64_ba_low(void);                  /* the VIC-II wants the bus: the CPU may only write, for three cycles */
uint8_t c64_real_pra(void);
uint8_t c64_real_ddra(void);          /* for the real $DD02, with the value of c64_set_drive() or c64_share_bus() */
/* The emulated printer (printer.h) on the serial bus. */
void c64_set_printer(bool on, int number);
bool c64_printer(void);
/* SwiftLink modem (modem.h): 0 off, 1 SwiftLink, 2 Turbo232; at $DE00 or $DF00. */
void c64_set_modem(int mode, uint16_t base, bool irq);
int c64_modem(void);
bool c64_bus_real(void);              /* the device in use is on the real port */
/* Debug write log (see c64.c): newest entry at c64_wlog_head - 1. */
#define C64_WLOG 65536u
typedef struct { uint64_t clk; uint16_t pc, addr; uint8_t val, port; uint16_t count; } c64_wlog_ent;
extern c64_wlog_ent c64_wlog[C64_WLOG];
extern uint32_t c64_wlog_head;
/* Last 64 instruction addresses, oldest first (live, not only at a JAM). */
void c64_pc_history(uint16_t out[64]);
const c64_stats *c64_get_stats(void);
void c64_jump(uint16_t pc);         /* between two c64_run calls: go on there, also after a jam */

/* Frame buffer of colour indices (0-15) and the current Kawari palette.
   palette_rgb is 0x00RRGGBB. palette_serial changes when it changes. */
/* true: CIA timers and interrupts come from the real chips (as before 1.27). */
extern bool c64_cia_real;
/* Debug: CIA1 ICR reads ('I'), timer B control ('B') and latch/TOD writes ('L'). */
extern void (*c64_trace_hook)(char kind, uint8_t value, uint64_t clk);
extern uint8_t c64_framebuffer[C64_FB_HEIGHT][C64_FB_WIDTH];
extern uint32_t c64_palette_rgb[16];
extern volatile uint32_t c64_palette_serial;
/* A colour set from outside the Kawari (8 bits per channel, 0xRRGGBB), kept
   until the Kawari's own register for it is written. Then update. */
void c64_palette_override(int index, uint32_t rgb);
void vicii_kawari_restore_colors(void);
/* Called at the end of each completed frame, may be NULL. */
extern void (*c64_frame_hook)(void *ctx);
extern void *c64_frame_hook_ctx;

/* Direct RAM access for loaders/monitors (no side effects). */
uint8_t c64_vic_reg(unsigned r);
/* The C64's own VIC-II shows the picture too: changes go to rk_nv_push. */
extern int rk_nv_on;
extern void (*rk_nv_push)(uint16_t a, uint8_t v);
unsigned c64_vic_bank(void);
unsigned c64_raster_pos(void);         /* cycles since raster line 0 began */
extern uint8_t mem_color_ram_vicii[1024];
uint8_t *c64_ram(void);

/* Everything that wants addresses in $D420-$DFFF, and who gets them. */
typedef struct {
    char name[26];
    uint16_t from, to;
    uint8_t lost;                   /* 0 = works, 1 = loses some addresses, 2 = all */
    const char *by;                 /* to whom */
} c64_io_user;
int c64_io_map(c64_io_user *u, int max);
/* The datasette (tape.h), with the emulation paused. The file stays in the
   caller's memory. auto: PLAY goes down when the KERNAL asks for it. */
int c64_tape_insert(const uint8_t *d, unsigned n, char *err, unsigned en);
void c64_tape_remove(void);
void c64_tape_play(bool down);
void c64_tape_seek(unsigned ms);
void c64_tape_auto(void);
bool c64_tape_kernal(void);           /* the KERNAL in use can load from tape */
/* High byte of the VIC-II text screen address (bank + $D018). */
uint8_t c64_screen_page(void);
/* Set to 0 to stop pixel drawing (timing unaffected); the picture freezes. */
extern int kawari_draw_enabled;
void c64_jam_inject_keys(const char *petscii); /* KERNAL keyboard buffer */
void c64_type_keys(const char *petscii);       /* the same, with the next keyboard interrupt; at most 10 */
int c64_keys_waiting(void);                    /* 1: they are not there yet */

#ifdef __cplusplus
}
#endif
#endif
