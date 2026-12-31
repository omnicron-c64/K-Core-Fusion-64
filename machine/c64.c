/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: memory map and CPU/VIC-II cycle coupling.
 *
 * The 6510 core (src/cpu.c, VICE opcode engine) calls rk_cpu_read/write
 * once per bus cycle. Each cycle advances the Kawari VIC-II by one cycle,
 * exactly as VICE x64sc does: the access happens, then the VIC runs the
 * rest of the cycle and reports BA for the next one. A read while BA is
 * low stalls until the VIC releases the bus; writes are never stalled
 * (NMOS 6510 RDY behaviour).
 *
 * SID and CIAs are external and reached through c64_io. */
#include <string.h>
#include "c64.h"
#include "tape.h"
#include "cia/rk-cia.h"
#include "../vendor/vice/6510core.h"   /* OPINFO_* opcode-info bits */
#include "rk.h"
#include "kawari/vicii.h"
#include "kawari/viciitypes.h"
#include "kawari/vicii-cycle.h"
#include "kawari/vicii-mem.h"
#include "drive/drive.h"
#include "usbinput.h"
#include "xsid.h"

/* ---- state shared with the VIC-II sources (see compat/) ---- */
CLOCK maincpu_clk;
int kawari_glue_vic_irq;
CLOCK kawari_glue_vic_irq_clk;
uint8_t mem_ram[65536];
uint8_t *mem_chargen_rom_ptr;
uint8_t mem_color_ram_vicii[1024];
int rk_nv_on;
void (*rk_nv_push)(uint16_t a, uint8_t v);
extern int kawari_glue_frame_done;
void kawari_vicii_init(void);
void kawari_vicii_video(void);

void (*c64_frame_hook)(void *ctx);
void *c64_frame_hook_ctx;

static uint8_t rom_basic[8192], rom_kernal[8192], rom_chargen[4096];
static uint8_t port_ddr, port_data;
/* Processor-port read-back, as VICE models the 6510: an input bit reads
   the last value driven on it (the pins hold charge), bit 5 reads 0 (the
   motor transistor pulls it down), and bits 6-7 fade to 0 about 350000
   cycles after they stop being driven high. */
#define PORT_FALL_OFF_CYCLES 350000
static uint8_t port_out;                /* last value driven, per bit */
static bool port_set6, port_set7, port_fade6, port_fade7;
static uint64_t port_fade6_clk, port_fade7_clk;
static uint8_t cia2_pra = 0x3f, cia2_ddra = 0x3f;
static c64_io io;
static rk_cpu cpu;
/* The program counter as the VIC-II sees it: its first three c-accesses of a
   late bad line take their colour from the byte at this address. A pointer,
   not a copy: a copy was one access behind (wrong FLI-bug colours to 2.48). */
const uint16_t *const kawari_glue_cpu_pc = &cpu.pc;
static rk_machine dummy_machine; /* rk_cpu wants one; unused here */
static int ba_low;
static bool phys_irq, phys_nmi;
static c64_stats stats;
bool c64_cia_real;
void (*c64_trace_hook)(char kind, uint8_t value, uint64_t clk);

/* Debug profile (ARM cycle counter): where core 0's time goes per emulated
   cycle. Off unless c64_prof.on is set. */
c64_profile c64_prof;
extern int rk_vprof_on;
extern unsigned long long rk_vprof[8];
#ifdef __aarch64__
static inline uint64_t pcc(void) { uint64_t c; __asm__ volatile("mrs %0, pmccntr_el0" : "=r"(c)); return c; }
#else
static inline uint64_t pcc(void) { return 0; }
#endif
#ifdef __aarch64__
void c64_prof_events_init(void)
{
    static const unsigned ev[5] = { 0x08, 0x03, 0x17, 0x01, 0x10 };
    for (unsigned i = 0; i < 5; i++) {
        __asm__ volatile("msr pmselr_el0, %0; isb; msr pmxevtyper_el0, %1" :: "r"((uint64_t)i), "r"((uint64_t)ev[i]));
    }
    uint64_t r; __asm__ volatile("mrs %0, pmcr_el0" : "=r"(r));
    __asm__ volatile("msr pmcr_el0, %0; msr pmcntenset_el0, %1; isb" :: "r"(r | 1), "r"((uint64_t)0x8000001f));
}
static inline void ev_read(uint64_t *v)
{
    for (unsigned i = 0; i < 5; i++) {
        uint64_t x; __asm__ volatile("msr pmselr_el0, %1; isb; mrs %0, pmxevcntr_el0" : "=r"(x) : "r"((uint64_t)i)); v[i] = (uint32_t)x;
    }
}
#else
void c64_prof_events_init(void) {}
static inline void ev_read(uint64_t *v) { for (int i = 0; i < 5; i++) v[i] = 0; }
#endif
#define PROF(field, expr) do { if (c64_prof.on && (!c64_prof.lite || &c64_prof.field == &c64_prof.ext)) { const uint64_t _t = pcc(); expr; c64_prof.field += pcc() - _t; } else { expr; } } while (0)
/* VIC-II cycle with a duration histogram (ARM cycles: <280, <700, <1400,
   <2800, <7000, more = 0.2, 0.5, 1, 2, 5 us). */
static inline bool vic_cycle_prof(void)
{
    rk_vprof_on = c64_prof.on && !c64_prof.lite;
    if (!c64_prof.on || c64_prof.lite) return vicii_cycle();
    const uint64_t t = pcc();
    const bool r = vicii_cycle();
    const uint64_t d = pcc() - t;
    c64_prof.vic += d;
    c64_prof.vic_hist[d < 280 ? 0 : d < 700 ? 1 : d < 1400 ? 2 : d < 2800 ? 3 : d < 7000 ? 4 : 5]++;
    return r;
}   /* true: CIA timers/interrupts from the real chips (pre-1.27) */

uint8_t kawari_glue_cia2_pra(void) { return (uint8_t)(cia2_pra | ~cia2_ddra); }

static void update_vbank(void)
{
    vicii_set_vbank((~(cia2_pra | ~cia2_ddra)) & 3);
}

/* Processor port as seen by the PLA and on reads. Inputs: bits 0-2 and 4
   are pulled up; 6510 has no bits 6-7. */
static inline uint8_t port_lines(void)
{
    return (uint8_t)((port_data & port_ddr) | (0x17 & ~port_ddr));
}

/* The datasette (tape.c). Bit 5 of the port switches the motor on with 0, bit
   4 reads 0 while PLAY is down. With tape_auto PLAY goes down when the KERNAL
   waits for it ($F82E), as a user would do it. */
static bool tape_auto;
static inline CLOCK tape_clock(void) { return tape_next == TAPE_NEVER ? CLOCK_MAX : (CLOCK)tape_next; }
static void tape_lines(void)
{
    tape_motor(!(port_ddr & port_data & 0x20), maincpu_clk);
    rk_cia_tape(tape_clock());
}
int c64_tape_insert(const uint8_t *d, unsigned n, char *err, unsigned en)
{
    c64_tape_remove();
    if (tape_insert(d, n, c64_hz, err, en)) return -1;
    tape_lines();
    return 0;
}
void c64_tape_remove(void) { tape_auto = false; tape_remove(); rk_cia_tape(CLOCK_MAX); }
void c64_tape_play(bool down) { tape_auto = false; tape_play(down, maincpu_clk); rk_cia_tape(tape_clock()); }
void c64_tape_seek(unsigned ms) { tape_seek(ms, maincpu_clk); rk_cia_tape(tape_clock()); }
void c64_tape_auto(void) { tape_play(false, maincpu_clk); tape_auto = tape_in; rk_cia_tape(tape_clock()); }
/* LDA #$10, BIT $01, BNE at $F82E: JiffyDOS and others have no tape routines. */
bool c64_tape_kernal(void) { static const uint8_t code[5] = { 0xa9, 0x10, 0x24, 0x01, 0xd0 }; return !memcmp(rom_kernal + 0x182e, code, sizeof code); }

static void port_write(uint16_t a, uint8_t v)
{
    if (a == 0) {
        /* A high output that becomes an input starts to fade. */
        if ((port_ddr & 0x40) && !(v & 0x40)) {
            port_fade6 = true; port_set6 = port_data & 0x40;
            port_fade6_clk = maincpu_clk + PORT_FALL_OFF_CYCLES;
        }
        if ((port_ddr & 0x80) && !(v & 0x80)) {
            port_fade7 = true; port_set7 = port_data & 0x80;
            port_fade7_clk = maincpu_clk + PORT_FALL_OFF_CYCLES;
        }
        port_ddr = v;
    } else {
        port_data = v;
    }
    /* Driven bits read back what is driven. */
    if (port_ddr & 0x40) { port_set6 = port_data & 0x40; port_fade6 = false; }
    if (port_ddr & 0x80) { port_set7 = port_data & 0x80; port_fade7 = false; }
    port_out = (uint8_t)((port_out & ~port_ddr) | (port_data & port_ddr));
    if (__builtin_expect(tape_in, 0)) tape_lines();
}

static uint8_t port_read(void)
{
    if (port_fade6 && port_fade6_clk < maincpu_clk) { port_fade6 = false; port_set6 = false; }
    if (port_fade7 && port_fade7_clk < maincpu_clk) { port_fade7 = false; port_set7 = false; }
    uint8_t v = (uint8_t)((port_data | ~port_ddr) & (port_out | 0x17));
    if (!port_set6) v &= 0xbf;
    if (!port_set7) v &= 0x7f;
    if (!(port_ddr & 0x20)) v &= 0xdf;
    if (__builtin_expect(tape_in, 0)) {
        if (tape_auto && cpu.pc >= 0xf82e && cpu.pc <= 0xf835 && (port_lines() & 2)) c64_tape_play(true);
        if (tape_pressed && !(port_ddr & 0x10)) v &= 0xef;
    }
    return v;
}

/* ---- Interrupt inputs, as VICE x64sc models them ----
   Sources: the VIC-II, the emulated CIA1 (/IRQ) and CIA2 (/NMI), and the
   real lines (RESTORE on /NMI; the real CIAs are kept masked). Each source
   reports the clock of its last change. The CPU takes an IRQ once
   irq_delay (cpu.irq_age) >= 2: it counts normal cycles from irq_clk on;
   cycles stolen by the VIC-II count at most once. An IRQ removed within
   3 cycles of an instruction boundary can still be taken there (IRQPEND).
   NMI is edge triggered and counted the same way in cpu.nmi_age. */
static bool irq_line, irqpend, nmi_level;
static CLOCK irq_clk, irq_pending_clk = CLOCK_MAX, nmi_clk;
static CLOCK phys_irq_clk, phys_nmi_clk;

/* Freezer cartridge button (cart.c): its /NMI and the moment it switches
   to Ultimax. */
static uint8_t cart_nmi;
static CLOCK cart_nmi_clk;
static bool cart_freezing;             /* pressed, the CPU has not answered yet */
static void cart_freeze_now(void);

/* REU (reu.c): its /IRQ, and a transfer waiting for the CPU's next read. */
static uint8_t reu_irq, reu_pending;
static CLOCK reu_irq_clk;

/* Ultimate Audio sampler at $DF20-$DFFF (sampler.h) and the sound event
   queue for the audio renderer (audio_q.h). */
#include "audio_q.h"
#include "sampler.h"
aq_ev aq_buf[AQ_SIZE];
volatile uint32_t aq_head, aq_tail;
volatile int aq_enabled;
uint32_t aq_dropped;
static bool smp_on;                    /* sampler registers mapped */
static smp_voice smp_v[SMP_VOICES];
static uint8_t smp_irq, smp_playing;   /* IRQ flags; voices playing */
static CLOCK smp_irq_clk;
#include "uci.h"
#include "uci-regs.c"
static uint8_t acia_nmi, acia_irq, acia_irq_type;     /* the modem (acia-regs.c) */
static CLOCK acia_int_clk;
static void reu_dma_run(void);

/* Turbo CPU. With turbo_set = N > 1 the 6510 makes N bus accesses per
   machine cycle while it reads and writes RAM, ROM or cartridge ROM; the
   VIC-II, the CIA timers and the real bus keep the normal 1 MHz clock.
   I/O as measured on an Ultimate 64 (2026-12-23): the VIC-II's registers and
   the colour RAM ($D000-$D3FF, $D800-$DBFF) take part in this; any other
   I/O access lasts until the end of the machine cycle, so there is one per
   microsecond, and so do Kawari's extra registers. BA is ignored, as the emulated VIC-II does not need the
   CPU's bus, unless turbo_badline is on (the Ultimate's Badline Timing).
   Serial-bus traffic (ATN/CLK/DATA changing, and reads of $DD00 up to two
   seconds after that) drops the CPU to 1 MHz for TURBO_HOLD cycles, so
   loaders keep their timing. Other reads of $DD00 only want the VIC-II's
   bank, e.g. to switch between two pictures. */
#define TURBO_HOLD 50000u
#define TURBO_READS 2000000u
static unsigned turbo_set = 1, turbo_want = 1, turbo_n = 1, turbo_frac;   /* menu, wanted now, running now */
static CLOCK turbo_hold_until;
static bool turbo_badline_set, turbo_badline;
/* The highest speed the host manages at the moment, see turbo_pace(). */
#define TURBO_MAX 64
static unsigned turbo_cap = TURBO_MAX, turbo_sum, turbo_cnt, turbo_x10 = 10;
static inline unsigned turbo_now(void)
{
    return maincpu_clk < turbo_hold_until ? 1 : turbo_want < turbo_cap ? turbo_want : turbo_cap;
}

/* Who decides about the speed, as on the Ultimate 64 (Turbo Control):
   the menu, or programs through $D031 (bits 0-3 speed, bit 7 = no badline
   timing) and, with RK_TURBO_BIT, also $D030 bit 0 (menu speed or 1 MHz, like a
   C128). The last write counts; a reset goes back to 1 MHz. While Kawari's
   extra registers are on, these addresses are its multiplier instead. They
   stay on through a reset, as on the real Kawari; then the addresses are the
   turbo's until a program writes to $D03F, as every Kawari program does. */
static const uint8_t turbo_lists[2][16] = {
    { 1, 2, 3, 4, 5, 6, 8, 10, 12, 14, 16, 20, 24, 32, 40, 48 },      /* Ultimate 64 */
    { 1, 2, 3, 4, 6, 8, 10, 12, 14, 16, 20, 24, 32, 40, 48, 64 },     /* C64 Ultimate, Ultimate 64 Elite II */
};
/* What the Ultimate 64 really does per machine cycle (timed with a CIA,
   2026-12-23): 48 and 40 MHz are 47 and 39 accesses, and there each read of a
   VIC-II register or of the colour RAM takes one more. */
static inline unsigned turbo_real(unsigned mhz) { return mhz >= 64 ? 63 : mhz >= 48 ? 47 : mhz == 40 ? 39 : mhz; }
#define TURBO_VIC_WAIT (turbo_n >= 39)
static int turbo_mode = RK_TURBO_MANUAL;
static uint8_t turbo_reg;
extern int extra_regs_activated;
static bool kawari_touched;             /* $D03F written since the reset */
static void turbo_update(void)
{
    if (turbo_mode >= RK_TURBO_REGS) { turbo_want = turbo_real(turbo_lists[turbo_mode == RK_TURBO_C64U][turbo_reg & 15]); turbo_badline = !(turbo_reg & 0x80); }
    else { turbo_want = turbo_mode == RK_TURBO_OFF ? 1 : turbo_real(turbo_set); turbo_badline = turbo_badline_set; }
}
static inline bool turbo_reg_at(uint16_t a) { return __builtin_expect((a & 0xfffe) == 0xd030 && turbo_mode >= RK_TURBO_REGS, 0) && !(extra_regs_activated && kawari_touched); }
static uint8_t turbo_reg_read(uint16_t a)
{
    return (a & 1) ? turbo_reg : (uint8_t)(0xfe | (turbo_mode != RK_TURBO_BIT || turbo_reg));
}
static void turbo_reg_write(uint16_t a, uint8_t v)
{
    if (a & 1) turbo_reg = v;
    else if (turbo_mode != RK_TURBO_BIT) return;
    else {
        turbo_reg = 0;
        if (v & 1) {
            while (turbo_reg < 15 && turbo_lists[0][turbo_reg + 1] <= turbo_set) turbo_reg++;
            if (!turbo_badline_set) turbo_reg |= 0x80;
        }
    }
    turbo_update();
}
static CLOCK turbo_line_clk;            /* when ATN, CLK or DATA changed last */
static inline void turbo_serial(void) { if (turbo_hold_until < maincpu_clk + TURBO_HOLD) turbo_hold_until = maincpu_clk + TURBO_HOLD; }
bool rk_cia_tape_due(CLOCK at, CLOCK *next)
{
    const bool fell = tape_event(at);
    *next = tape_clock();
    turbo_serial();                        /* loaders count cycles: 1 MHz while the tape moves */
    return fell;
}

static inline CLOCK clk_min(CLOCK a, CLOCK b) { return a < b ? a : b; }
static inline CLOCK clk_max(CLOCK a, CLOCK b) { return a > b ? a : b; }

static inline void update_int_lines(void)
{
    const bool vic = kawari_glue_vic_irq != 0, cia = rk_cia_int[0] && !c64_cia_real, phys = phys_irq;
    const bool line = vic || cia || phys || reu_irq || smp_irq || uci_irq || acia_irq;
    /* An ICR read at the moment a timer runs out (new CIA types) changes the
       line twice in one access. As in VICE, the CPU still sees it: an IRQ
       for 3 more cycles, an NMI until it is taken. */
    const bool others = vic || phys || reu_irq || smp_irq || uci_irq || acia_irq;
    const bool cia_pulse = rk_cia_rise[0] && !c64_cia_real && !others;
    rk_cia_rise[0] = false;
    if (cia_pulse) {
        irq_clk = rk_cia_rise_clk[0];
        cpu.irq_age = 0;
        irqpend = true;
        irq_pending_clk = cia ? CLOCK_MAX : rk_cia_int_clk[0] + 3;
    } else if (line && !irq_line) {
        CLOCK c = CLOCK_MAX;
        if (vic) c = clk_min(c, kawari_glue_vic_irq_clk);
        if (cia) c = clk_min(c, rk_cia_int_clk[0]);
        if (phys) c = clk_min(c, phys_irq_clk);
        if (reu_irq) c = clk_min(c, reu_irq_clk);
        if (smp_irq) c = clk_min(c, smp_irq_clk);
        if (uci_irq) c = clk_min(c, uci_irq_clk);
        if (acia_irq) c = clk_min(c, acia_int_clk);
        irq_clk = c;
        cpu.irq_age = 0;
        irqpend = true;
        irq_pending_clk = CLOCK_MAX;
    } else if (!line && irq_line) {
        /* The last source to drop has the latest change clock. */
        irq_pending_clk = clk_max(clk_max(clk_max(clk_max(clk_max(clk_max(kawari_glue_vic_irq_clk, rk_cia_int_clk[0]), phys_irq_clk), reu_irq_clk), smp_irq_clk), uci_irq_clk), acia_irq_type ? acia_int_clk : 0) + 3;
    }
    irq_line = line;

    const bool nmi = (rk_cia_int[1] && !c64_cia_real) || phys_nmi || cart_nmi || acia_nmi;
    const bool nmi_pulse = rk_cia_rise[1] && !c64_cia_real && !phys_nmi && !cart_nmi && !acia_nmi;
    rk_cia_rise[1] = false;
    if (nmi_pulse && !cpu.nmi_pending) {
        cpu.nmi_pending = true;
        cpu.nmi_age = 0;
        nmi_clk = rk_cia_rise_clk[1];
    } else if (nmi && !nmi_level && !cpu.nmi_pending) {
        cpu.nmi_pending = true;
        cpu.nmi_age = 0;
        CLOCK c = rk_cia_int[1] ? (phys_nmi ? clk_min(rk_cia_int_clk[1], phys_nmi_clk) : rk_cia_int_clk[1])
                                : phys_nmi ? phys_nmi_clk : cart_nmi ? cart_nmi_clk : CLOCK_MAX;
        if (acia_nmi) c = clk_min(c, acia_int_clk);
        nmi_clk = c;
    }
    nmi_level = nmi;
    cpu.nmi_line = nmi;
}

/* Called before each instruction: what the CPU's interrupt check sees. */
static inline void int_pre_step(void)
{
    if (cpu.irq_acked) { irqpend = false; irq_pending_clk = CLOCK_MAX; cpu.irq_acked = false; }
    update_int_lines();
    if (!irq_line && irqpend && irq_pending_clk <= maincpu_clk) { irqpend = false; irq_pending_clk = CLOCK_MAX; }
    cpu.irq = irq_line || irqpend;
    if (!irq_line) irqpend = false;    /* VICE clears it after the check */
}

/* Serial bus: a $DD00 read by the instruction after a port write comes only
   4 cycles later (JiffyDOS: the first two bits of each byte). Emulating
   those cycles takes most of that time, so the host may do the real read
   before the emulation gets there. 0 = none expected. ahead_more: cycles
   from that read to the following ones (JiffyDOS: all four pairs of a byte
   are read on time, the emulation catches up after them). */
static CLOCK ahead_clk;
static const uint8_t *ahead_more;
static CLOCK ahead_job_end;            /* the host does a whole JiffyDOS byte, up to this cycle */
static inline void ahead_next(void)
{
    if (ahead_more && *ahead_more) ahead_clk += *ahead_more++;
    else { ahead_clk = 0; ahead_more = NULL; }
}
static void ahead_note(void);

/* One emulated cycle has completed its bus access (VICE's CLK_INC):
   run due CIA alarms, count interrupt delay, then advance the clock and
   let the VIC-II do its half of the next cycle. */
static inline void clk_inc(void)
{
    if (maincpu_clk >= rk_cia_next_alarm) PROF(cia, rk_cia_dispatch(maincpu_clk));
    update_int_lines();
    if (irq_clk <= maincpu_clk && cpu.irq_age < 255) cpu.irq_age++;
    if (cpu.nmi_pending && nmi_clk <= maincpu_clk && cpu.nmi_age < 255) cpu.nmi_age++;
    maincpu_clk++;
    cpu.cycles++;
    ba_low = vic_cycle_prof();
    if (__builtin_expect(ahead_clk != 0, 0)
        && (maincpu_clk >= ahead_clk || io.read_ahead(io.ctx, ahead_clk))) ahead_next();
}

/* The VIC-II (BA low) or an REU transfer holds the CPU: VICE's
   maincpu_steal_cycles(). Stolen cycles do not count interrupt delay,
   except that a pending interrupt gets at most one. */
static void steal_cycles(void)
{
    while (ba_low && !(turbo_n > 1 && !turbo_badline)) {
        maincpu_clk++;
        cpu.cycles++;
        ba_low = vic_cycle_prof();
    }
    if (reu_pending) reu_dma_run();
    PROF(cia, rk_cia_dispatch(maincpu_clk));
    update_int_lines();
    const unsigned op = cpu.last_opcode & 0xff;
    if (op == 0x8b || op == 0xab || op == 0x58)   /* ANE, LXA: RDY magic; CLI: no delay */
        OPINFO_SET_ENABLES_IRQ(cpu.last_opcode, 1);
    if (op != 0x78 && cpu.irq_age == 0 && irq_clk < maincpu_clk) cpu.irq_age++;   /* not after SEI */
    if (cpu.nmi_pending && cpu.nmi_age == 0 && nmi_clk < maincpu_clk) cpu.nmi_age++;
}

static inline uint8_t open_bus(void) { return vicii.last_read_phi1; }

#include "cart.c"   /* cartridge images: memory map, $DE00/$DF00 registers */
static inline uint8_t mem_read(uint16_t a);
static inline void mem_write(uint16_t a, uint8_t v);
#include "reu.c"    /* RAM Expansion Unit at $DF00 */
#include "acia-regs.c"   /* SwiftLink modem at $DE00 or $DF00 */

uint8_t *c64_reu_ram(void) { return reu_ram; }

/* Sampler: play the voice models up to now; finished voices raise IRQ. */
static void smp_poll(void)
{
    const uint64_t t = smp_tick(maincpu_clk);
    uint8_t playing = 0;
    for (unsigned i = 0; i < SMP_VOICES; i++) {
        smp_voice *v = &smp_v[i];
        if (v->state != SMP_PLAYING) continue;
        if (smp_advance(v, t, NULL) && !(smp_irq & (1u << i))) {
            if (!smp_irq) smp_irq_clk = maincpu_clk;
            smp_irq |= (uint8_t)(1u << i);
        }
        if (v->state == SMP_PLAYING) playing |= (uint8_t)(1u << i);
    }
    smp_playing = playing;
}
static uint8_t smp_read(uint16_t a)
{
    smp_poll();
    return (a & 1) ? 0x10 : smp_irq;
}
static void smp_store(uint16_t a, uint8_t d)
{
    smp_poll();
    const unsigned voice = smp_voice_of(a), reg = a & 0x1f;
    if (reg == 0x1f) {
        if (d == 0xff) smp_irq = 0;
        else if (d & 1) smp_irq &= (uint8_t)~(1u << voice);
    } else {
        smp_voice *v = &smp_v[voice];
        smp_write(v, reg, d, smp_tick(maincpu_clk), NULL);
        if (v->state == SMP_PLAYING) smp_playing |= (uint8_t)(1u << voice);
    }
    if (aq_enabled) aq_push(AQ_SAMPLER, 0, (uint8_t)a, d, maincpu_clk);
}
static void smp_reset(void)
{
    for (unsigned i = 0; i < SMP_VOICES; i++) smp_init(&smp_v[i]);
    smp_irq = 0; smp_playing = 0;
    xsid_reset();
    if (aq_enabled) aq_push(AQ_RESET, 0, 0, 0, maincpu_clk);
}
void c64_set_sampler(bool on) { smp_on = on; if (!on) smp_irq = 0; }
bool c64_sampler(void) { return smp_on; }

/* Cartridges with their own memory or ROM all over $DF00-$DFFF: the
   sampler and UCI registers give way. */
static bool cart_owns_io2(void)
{
    return cart_kind == CRT_EASYFLASH
        || ((cart_kind == CRT_ACTION_REPLAY || cart_kind == CRT_RETRO_REPLAY) && cart_active);
}

/* The REU gives way too: EasyFlash has RAM there, an Action Replay its ROM
   (it hangs at the start without) until its menu switches it off. A Retro
   Replay knows the REU and leaves $DF00 to it. */
static inline bool reu_at(uint16_t a)
{
    return reu_kb && (a & 0x0f00) == 0x0f00 && cart_kind != CRT_EASYFLASH && !(cart_kind == CRT_ACTION_REPLAY && cart_active);
}

/* CIA 1's outputs, for the keyboard matrix: a USB keyboard and mouse are
   added to what the real chip reads. */
static uint8_t cia1_reg[4];
static uint8_t usb_port(int reg, uint8_t v)
{
    return usbin_cia1(reg, v, (uint8_t)(cia1_reg[0] | ~cia1_reg[2]), (uint8_t)(cia1_reg[1] | ~cia1_reg[3]), maincpu_clk);
}

static inline uint8_t cia2_pins(void) { return (uint8_t)(cia2_pra | ~cia2_ddra); }
#include "printer-bus.c"

/* Internal drives and real devices on one serial bus (bus_shared). While the
   C64 pulls ATN, all of them hear it and the C64 sees all their answers.
   Without ATN only one side is connected, the one that has the device
   addressed last: loaders and JiffyDOS then have no strangers on the bus. A
   number that is internal always means the internal drive. The bytes sent
   under ATN are followed on the lines: CLK is released once for "ready" and
   then for each of the eight bits, lowest first.
   Under ATN the devices must see each other too: a drive that is ready waits
   for the slowest one to release DATA, and takes a longer pause after that
   for the end of the data. The C64 polls DATA all that time, so each poll
   passes it on: bus_in = a real device pulls it, for the internal drives;
   bus_out = an internal one does, for the real port. */
static bool bus_shared, bus_atn, bus_clk, bus_real, bus_in, bus_out;   /* bus_real: the device is on the real port */
static uint8_t bus_bits; static int bus_nbits;
static inline bool real_port_on(void) { return !drive_enabled || (bus_shared && (bus_atn || bus_real)); }
static inline uint8_t real_pra(void) { return real_port_on() ? (uint8_t)(cia2_pra | (bus_out ? 0x20 : 0)) : (uint8_t)(cia2_pra & ~0x38); }
/* The same for the direction register: loaders also drive the lines through it,
   and an input bit would pull the real line low (the CIA's pull-ups). */
static uint8_t real_ddra_sent, real_pra_sent;
/* While a program talks to an internal drive it is told the time more often:
   else it is far behind at every read of the port, and the C64 waits for it. */
unsigned c64_serial_step = 4;
#define SERIAL_NEAR 2000u
static uint64_t serial_near_clk;
static uint64_t real_sent_clk[2];                /* when, $DD00 and $DD02; 0: not known */
static inline uint8_t real_ddra(void) { return real_port_on() ? cia2_ddra : (uint8_t)(cia2_ddra | 0x38); }
static inline uint8_t internal_pins(void) { return bus_shared && bus_real && !bus_atn ? (uint8_t)(cia2_pins() & ~0x30) : (uint8_t)(cia2_pins() | (bus_in ? 0x20 : 0)); }
static void bus_follow(void)
{
    const uint8_t pins = cia2_pins();
    const bool atn = pins & 0x08, clk = pins & 0x10;
    if (atn && !bus_atn) bus_nbits = -1;
    else if (atn && bus_clk && !clk) {
        if (bus_nbits >= 0) bus_in = false;       /* a bit: nobody else pulls DATA now */
        if (bus_nbits >= 0) bus_bits = (uint8_t)(bus_bits >> 1 | (pins & 0x20 ? 0 : 0x80));
        if (++bus_nbits == 8) {
            const uint8_t cmd = bus_bits & 0x60, no = bus_bits & 0x1f;
            if (!(bus_bits & 0x80) && (cmd == 0x20 || cmd == 0x40) && no != 31) bus_real = !drives_have(no) && !(pb.on && no == pb.number);
            bus_nbits = -1;
        }
    }
    bus_atn = atn; bus_clk = clk;
    if (!atn) bus_in = bus_out = false;
}
/* The C64 reads its port under ATN. */
static uint8_t bus_poll(void)
{
    const uint8_t in = drives_port_read(maincpu_clk);
    stats.io_reads++;
    uint8_t v; PROF(ext, v = io.read(io.ctx, 0xdd00, maincpu_clk));
    const bool out = !(in & 0x20), real = !(v & 0x80) && !(cia2_pins() & 0x20);
    if (!bus_out && real != bus_in) { bus_in = real; drives_port_write(maincpu_clk, internal_pins()); }
    if (out != bus_out) { bus_out = out; stats.io_writes++; io.write(io.ctx, 0xdd00, real_pra(), maincpu_clk + 1); }
    return in & v;
}

/* The parallel cable to the internal drive (DolphinDOS): port B and FLAG2 of
   CIA 2. It counts cycles, so turbo pauses as for the serial bus. */
static uint32_t cable_flags;
static inline bool cable_on(void) { return drive_enabled && drive_cable(); }
static void cable_sync(void)            /* after a reset or a change */
{
    if (!cable_on()) return;
    drive_par_write(maincpu_clk, 1, rk_cia_peek(1, 1));
    cable_flags = drives_par_flags(maincpu_clk);
}
bool rk_cia2_flag(void)
{
    if (!cable_on()) return false;
    turbo_serial();
    const uint32_t n = drives_par_flags(maincpu_clk), was = cable_flags;
    cable_flags = n;
    return n != was;
}

/* Real port A/B of CIA n, for the emulated CIA's port reads. */
uint8_t rk_cia_port_read(int n, int reg)
{
    if (n == 1 && reg == 0 && turbo_line_clk && maincpu_clk - turbo_line_clk < TURBO_READS) turbo_serial();
    if (__builtin_expect(pb.on, 0) && n == 1 && reg == 0) {
        /* While it takes data the real port rests, so the RAD's core 0 (which
           stands still during real transfers) can print. */
        const uint8_t with = prn_bus_pulls() ? 0x7f : 0xff;
        if (prn_listens()) return (uint8_t)(cia2_pins() & (0xff & with));
        pb.on = false; const uint8_t v = rk_cia_port_read(n, reg); pb.on = true;
        return v & with;
    }
    if (drive_enabled && n == 1 && reg == 0) {
        /* Emulated drive: the serial bus is internal, the real port is not read. */
        uint8_t v;
        serial_near_clk = maincpu_clk + SERIAL_NEAR;
        if (!real_port_on()) v = drives_port_read(maincpu_clk);
        else if (bus_atn) v = bus_poll();
        else { stats.io_reads++; PROF(ext, v = io.read(io.ctx, 0xdd00, maincpu_clk)); }
        return (uint8_t)(cia2_pins() & (v | 0x3f));
    }
    if (n == 1 && cable_on()) {
        turbo_serial();
        const uint8_t v = (uint8_t)(drives_par_read(maincpu_clk) & rk_cia_peek(1, 1));
        drive_par_write(maincpu_clk, 2, 0);
        return v;
    }
    stats.io_reads++;
    uint8_t v; PROF(ext, v = io.read(io.ctx, (uint16_t)((n ? 0xdd00 : 0xdc00) | reg), maincpu_clk));
    if (__builtin_expect(usbin_active, 0) && !n) v = usb_port(reg, v);
    return v;
}

/* A second real SID inside the C64, at its own address. Without one, all of
   $D400-$D7FF is SID 1. $DE00 only counts without a cartridge image. */
static uint16_t sid2_base;
void c64_set_sid2(uint16_t base)
{
    static const uint16_t ok[] = C64_SID2_BASES;
    sid2_base = 0;
    for (unsigned i = 0; i < sizeof ok / sizeof ok[0]; i++) if (ok[i] == base) sid2_base = base;
}
uint16_t c64_sid2(void) { return sid2_base; }
static inline bool sid2_at(uint16_t a)
{
    return sid2_base && (a & 0xffe0) == sid2_base && (sid2_base < 0xd800 || cart_kind < 0);
}
static uint8_t sid2_read(uint16_t a)
{
    uint8_t v;
    stats.io_reads++;
    PROF(ext, v = io.read(io.ctx, a, maincpu_clk));
    return v;
}

/* One of the emulated SIDs 1-7 at this address, or 0 (see xsid.h). At $DE00-$DFFF
   cartridges, the REU, UCI and the sampler come first. */
static inline unsigned xsid_at(uint16_t a)
{
    if (__builtin_expect(!xsid_any, 1)) return 0;
    const unsigned n = xsid_block[xsid_block_of(a)];
    if (n < 2) return 0;
    if (a >= 0xde00 && (cart_kind >= 0 || (a >= 0xdf00 && (reu_kb || (a < 0xdf20 ? uci_on : smp_on))))) return 0;
    return n - 1;
}
static void xsid_store(unsigned n, uint16_t a, uint8_t v)
{
    xsid_write(n, a & 0x1f, v, maincpu_clk);
    if (aq_enabled) aq_push(AQ_SID, (uint8_t)n, (uint8_t)(a & 0x1f), v, maincpu_clk);
}

/* The real SID's register, with a USB mouse on the paddle inputs. */
static uint8_t sid_real_read(uint16_t a)
{
    stats.io_reads++;
    uint8_t v; PROF(ext, v = io.read(io.ctx, (uint16_t)(0xd400 | (a & 0x1f)), maincpu_clk));
    if (__builtin_expect(usbin_active, 0) && ((a & 0x1f) == 0x19 || (a & 0x1f) == 0x1a))
        v = usbin_pot((a & 0x1f) == 0x1a, v, (uint8_t)(cia1_reg[0] | ~cia1_reg[2]), maincpu_clk);
    return v;
}
/* An emulated SID answers itself; only the paddles come from the real one,
   as with the Ultimate's Paddle Override. */
static uint8_t xsid_load(unsigned n, uint16_t a)
{
    const unsigned reg = a & 0x1f;
    return reg == 0x19 || reg == 0x1a ? sid_real_read(a) : xsid_read(n, reg, maincpu_clk);
}

static uint8_t io_read(uint16_t a)
{
    unsigned xs;
    switch ((a >> 8) & 0x0f) {
    case 0x0: case 0x1: case 0x2: case 0x3:
        if (turbo_reg_at(a)) return turbo_reg_read(a);
        return vicii_read(a);
    case 0x4: case 0x5: case 0x6: case 0x7:
        if (sid2_at(a)) return sid2_read(a);
        if ((xs = xsid_at(a))) return xsid_load(xs, a);
        return sid_real_read(a);
    case 0x8: case 0x9: case 0xa: case 0xb:
        return (uint8_t)((open_bus() & 0xf0) | (mem_color_ram_vicii[a & 0x3ff] & 0x0f));
    case 0xc: case 0xd:
        if (c64_cia_real) {          /* A/B switch: everything on the real chips */
            stats.io_reads++;
            uint8_t v; PROF(ext, v = io.read(io.ctx, (uint16_t)(0xdc00 | (a & 0x010f)), maincpu_clk));
            if (__builtin_expect(usbin_active, 0) && (a & 0x010e) == 0) v = usb_port(a & 1, v);
            return v;
        }
        {
            const uint8_t v = rk_cia_read((a >> 8) & 1, a);   /* ports via rk_cia_port_read */
            if (c64_trace_hook && (a & 0x01ff) == 0x000d) c64_trace_hook('I', v, maincpu_clk);
            return v;
        }
    default:                 /* $DE00-$DFFF: cartridge I/O */
        if (sid2_at(a)) return sid2_read(a);
        if ((xs = xsid_at(a))) return xsid_load(xs, a);
        if (smp_on && (a & 0x0fe0) >= 0x0f20 && !cart_owns_io2()) return smp_read(a);
        if (uci_on && (a & 0x0ff8) == 0x0f18 && !cart_owns_io2()) return uci_read(a);
        if (__builtin_expect(acia.on, 0) && acia_at(a)) return acia_read(a);
        if (reu_at(a)) return reu_io_read(a);
        return cart_kind >= 0 ? cart_io_read(a) : open_bus();
    }
}

/* Who answers a read: the same order as in io_read above. */
enum { IOU_NONE, IOU_SID2, IOU_XSID, IOU_SMP, IOU_UCI, IOU_REU, IOU_CART, IOU_ACIA };
static int io_user_at(uint16_t a)
{
    if (sid2_at(a)) return IOU_SID2;
    if (xsid_at(a)) return IOU_XSID;
    if (a < 0xde00) return IOU_NONE;
    if (smp_on && (a & 0x0fe0) >= 0x0f20 && !cart_owns_io2()) return IOU_SMP;
    if (uci_on && (a & 0x0ff8) == 0x0f18 && !cart_owns_io2()) return IOU_UCI;
    if (acia_at(a)) return IOU_ACIA;
    if (reu_at(a)) return IOU_REU;
    return cart_kind >= 0 ? IOU_CART : IOU_NONE;
}
int c64_io_map(c64_io_user *u, int max)
{
    static const char *const names[] = { "", "Second real SID", "Emulated SID", "Ultimate Audio", "Command Interface", "REU", "Cartridge", "Modem" };
    int n = 0;
#define IOU_ADD(who, f, t) do { if (n < max) { \
        c64_io_user *const e = &u[n++]; unsigned lost = 0; \
        strcpy(e->name, names[who]); e->from = (uint16_t)(f); e->to = (uint16_t)(t); e->by = ""; \
        for (unsigned a = (f); a <= (unsigned)(t); a++) { const int o = io_user_at((uint16_t)a); if (o != (who)) { lost++; if (!e->by[0]) e->by = names[o]; } } \
        e->lost = !lost ? 0 : lost > (unsigned)(t) - (f) ? 2 : 1; } } while (0)
    if (cart_kind >= 0) {
        if (cart_io_uses() & 1) IOU_ADD(IOU_CART, 0xde00, 0xdeff);
        if (cart_io_uses() & 2) IOU_ADD(IOU_CART, 0xdf00, 0xdfff);
    }
    if (reu_kb) IOU_ADD(IOU_REU, 0xdf00, 0xdf0a);            /* its registers; the rest are copies of them */
    if (uci_on) IOU_ADD(IOU_UCI, 0xdf18, 0xdf1f);
    if (smp_on) IOU_ADD(IOU_SMP, 0xdf20, 0xdfff);
    if (acia.on) IOU_ADD(IOU_ACIA, acia.base, acia.base + (acia.on == 2 ? 7 : 3));
    if (sid2_base) IOU_ADD(IOU_SID2, sid2_base, sid2_base + 0x1f);
    if (xsid_any)
        for (unsigned k = 2; k <= 8; k++)                    /* each SID where it is first; copies are not listed */
            for (unsigned b = 0xd420; b < 0xe000; b += 0x20) {
                if ((b >= 0xd800 && b < 0xde00) || xsid_block[xsid_block_of((uint16_t)b)] != k || (uint16_t)b == sid2_base) continue;
                if (n >= max) break;
                IOU_ADD(IOU_XSID, b, b + 0x1f);
                char *c = u[n - 1].name; while (*c) c++;
                *c++ = ' '; *c++ = (char)('0' + k); *c = 0;
                break;
            }
#undef IOU_ADD
    return n;
}

static uint8_t mon_sid[0x400];      /* last writes to $D400-$D7FF, for the monitor */

/* Light pen line: programs trigger the latch ($D013/$D014) by pulling PB4 of
   CIA 1 low, e.g. for a stable raster. Only the port's own output counts;
   a key or joystick on that line does not reach the VIC-II here. */
static uint8_t cia1_prb, cia1_ddrb;
static int cia1_lp;
void vicii_set_light_pen(CLOCK mclk, int state);

static void io_write(uint16_t a, uint8_t v)
{
    unsigned xs;
    switch ((a >> 8) & 0x0f) {
    case 0x0: case 0x1: case 0x2: case 0x3:
        if (turbo_reg_at(a)) { turbo_reg_write(a, v); return; }
        if ((a & 0x3f) == 0x3f) kawari_touched = true;
        vicii_store(a, v);
        if (__builtin_expect(rk_nv_on, 0) && a < 0xd02f) rk_nv_push(a, v);
        return;
    case 0x4: case 0x5: case 0x6: case 0x7:
        if ((a & 0x0fff) == 0x07ff) {
            /* VICE test-bench debug register $D7FF: 0 = pass, else fail.
               Not passed to the real SID. */
            stats.exit_code = v;
            stats.exit_written = true;
            return;
        }
        mon_sid[a & 0x3ff] = v;
        if ((xs = xsid_at(a))) xsid_store(xs, a, v);     /* also the HDMI copy of a second real SID */
        if (sid2_at(a)) { stats.io_writes++; PROF(ext, io.write(io.ctx, a, v, maincpu_clk)); return; }   /* not in SID 1's copy on HDMI */
        if (xs) return;
        mon_sid[a & 0x1f] = v;
        stats.io_writes++;
        if (aq_enabled) aq_push(AQ_SID, 0, (uint8_t)(a & 0x1f), v, maincpu_clk);
        PROF(ext, io.write(io.ctx, (uint16_t)(0xd400 | (a & 0x1f)), v, maincpu_clk));
        return;
    case 0x8: case 0x9: case 0xa: case 0xb:
        if (__builtin_expect(rk_nv_on, 0) && mem_color_ram_vicii[a & 0x3ff] != (v & 0x0f)) rk_nv_push(a, v & 0x0f);
        mem_color_ram_vicii[a & 0x3ff] = v & 0x0f;
        return;
    case 0xc:
        if (c64_trace_hook && (a & 0x0f) >= 6 && (a & 0x0f) != 0xd && (a & 0x0f) != 0xe)
            c64_trace_hook((a & 0x0f) == 0xf ? 'B' : 'L', v, maincpu_clk);
        rk_cia_store(0, a, v);
        if ((a & 0x0f) < 4) cia1_reg[a & 3] = v;
        if ((a & 0x0d) == 0x01) {   /* PRB, DDRB: PB4 is the VIC-II's light pen input */
            if (a & 0x02) cia1_ddrb = v; else cia1_prb = v;
            const int low = (cia1_ddrb & ~cia1_prb & 0x10) != 0;
            if (low || cia1_lp) { cia1_lp = low; vicii_set_light_pen(maincpu_clk, low); }
        }
        if ((a & 0x0f) < 4 || c64_cia_real) {   /* ports and DDRs: also the real chip */
            stats.io_writes++;
            PROF(ext, io.write(io.ctx, (uint16_t)(0xdc00 | (a & 0x0f)), v, maincpu_clk));
        }
        return;
    case 0xd:
        if ((a & 0x0f) == 0x0) { if ((v ^ cia2_pra) & cia2_ddra & 0x38) { turbo_serial(); turbo_line_clk = maincpu_clk; } cia2_pra = v; update_vbank(); }
        else if ((a & 0x0f) == 0x2) { if ((v ^ cia2_ddra) & 0x38) { turbo_serial(); turbo_line_clk = maincpu_clk; } cia2_ddra = v; update_vbank(); }
        rk_cia_store(1, a, v);
        if (((a & 0x0f) == 0x1 || (a & 0x0f) == 0x3) && cable_on()) {
            turbo_serial();
            drive_par_write(maincpu_clk, (a & 0x0f) == 0x1 ? 3 : 1, rk_cia_peek(1, 1));
        }
        if (__builtin_expect(pb.on, 0) && ((a & 0x0f) == 0x0 || (a & 0x0f) == 0x2)) {
            const bool was = prn_listens();
            prn_bus_write(cia2_pins());
            if (!drive_enabled && (was || prn_listens())) {
                /* the real port: lines released while the printer takes data */
                const uint8_t pra = prn_listens() ? (uint8_t)(cia2_pra & ~0x38) : cia2_pra;
                if ((a & 0x0f) == 0x0) v = pra;
                else { stats.io_writes++; io.write(io.ctx, 0xdd00, pra, maincpu_clk); }
            }
        }
        if (drive_enabled && ((a & 0x0f) == 0x0 || (a & 0x0f) == 0x2)) {
            /* Emulated drive: ATN/CLK/DATA go to it; the real port keeps them
               released (PA3-5 low), so a real drive on the bus sees it idle,
               unless the bus is shared. */
            const uint8_t before = real_pra();
            if (bus_shared) { if (bus_atn) bus_out = !(drives_port_read(maincpu_clk) & 0x20); bus_follow(); }
            drives_port_write(maincpu_clk, internal_pins());
            if ((a & 0x0f) == 0x0) {
                v = real_pra();
                if (real_ddra() != real_ddra_sent) { real_ddra_sent = real_ddra(); stats.io_writes++; io.write(io.ctx, 0xdd02, real_ddra_sent, maincpu_clk); }
            } else {
                if (real_pra() != before) { stats.io_writes++; io.write(io.ctx, 0xdd00, real_pra(), maincpu_clk); }
                v = real_ddra();
            }
            /* Only for the internal drives: the real chip mostly holds this
               value already, and every write costs real time. Now and then all
               the same, should one have got lost. */
            uint8_t *const sent = (a & 0x0f) == 0x0 ? &real_pra_sent : &real_ddra_sent;
            uint64_t *const when = &real_sent_clk[(a & 0x0f) >> 1];
            if (!real_port_on() && !c64_cia_real && v == *sent && *when && maincpu_clk - *when < 20000) return;
            *when = maincpu_clk;
            /* Picture on the native VIC-II: its bank too in step with the rest. */
            if (rk_nv_on && !bus_shared && !c64_cia_real) { *sent = v; rk_nv_push((uint16_t)(0xdd00 | (a & 0x0f)), v); return; }
        }
        if ((a & 0x0f) == 0x2) real_ddra_sent = v;
        else if ((a & 0x0f) == 0x0) real_pra_sent = v;
        if ((a & 0x0f) < 4 || c64_cia_real) {
            stats.io_writes++;
            PROF(ext, io.write(io.ctx, (uint16_t)(0xdd00 | (a & 0x0f)), v, maincpu_clk));
            if ((a & 0x0f) == 0 && !prn_listens()) ahead_note();
        }
        return;
    default:
        if ((xs = xsid_at(a))) xsid_store(xs, a, v);
        if (sid2_at(a)) { stats.io_writes++; PROF(ext, io.write(io.ctx, a, v, maincpu_clk)); return; }
        if (xs) return;
        if (uci_on && (a & 0x0ff8) == 0x0f18 && !cart_owns_io2()) { uci_store(a, v); if (cart_kind >= 0) cart_io_write(a, v); return; }
        if (smp_on && (a & 0x0fe0) >= 0x0f20 && !cart_owns_io2()) { smp_store(a, v); if (cart_kind >= 0) cart_io_write(a, v); return; }
        if (__builtin_expect(acia.on, 0) && acia_at(a)) { acia_store(a, v); return; }
        if (reu_at(a)) reu_io_write(a, v);
        if (cart_kind >= 0) cart_io_write(a, v);
        return;
    }
}

/* Reads while a cartridge asserts /GAME or /EXROM (see cart.c). */
static uint8_t mem_read_cart(uint16_t a)
{
    const unsigned port = port_lines() & 7;
    if (cart_game && !cart_exrom) {          /* Ultimax */
        switch (a >> 12) {
        case 0x0:
            if (a == 0) return port_ddr;
            if (a == 1) return port_read();
            return mem_ram[a];
        case 0x8: case 0x9: return cart_roml_read(a);
        case 0xd: return io_read(a);
        case 0xe: case 0xf: return cart_romh_read(a);
        default: return open_bus();
        }
    }
    switch (a >> 12) {
    case 0x0:
        if (a == 0) return port_ddr;
        if (a == 1) return port_read();
        break;
    case 0x8: case 0x9:
        if ((port & 3) == 3) return cart_roml_read(a);
        break;
    case 0xa: case 0xb:
        if (cart_game) { if (port & 2) return cart_romh_read(a); }      /* 16K */
        else if ((port & 3) == 3) return rom_basic[a & 0x1fff];         /* 8K */
        break;
    case 0xd:
        if (port & 4) { if (port & 3) return io_read(a); }
        else if (cart_game ? (port & 2) : (port & 3)) return rom_chargen[a & 0x0fff];
        break;
    case 0xe: case 0xf:
        if (port & 2) return rom_kernal[a & 0x1fff];
        break;
    }
    return mem_ram[a];
}

static inline uint8_t mem_read(uint16_t a)
{
    uint8_t p;
    if (__builtin_expect(cart_mapped, 0)) return mem_read_cart(a);
    switch (a >> 12) {
    case 0x0:
        if (a == 0) return port_ddr;
        if (a == 1) return port_read();
        break;
    case 0xa: case 0xb:
        if ((port_lines() & 3) == 3) return rom_basic[a & 0x1fff];
        break;
    case 0xd:
        p = port_lines();
        if (p & 3) return (p & 4) ? io_read(a) : rom_chargen[a & 0x0fff];
        break;
    case 0xe: case 0xf:
        if (port_lines() & 2) return rom_kernal[a & 0x1fff];
        break;
    }
    return mem_ram[a];
}

/* Recent instruction addresses (also used by the write log below). */
static uint16_t pc_hist[64];
static char typed_keys[11];        /* c64_type_keys */
static CLOCK typed_until;
static unsigned pc_hist_pos;

/* Debug write log (2.06): writes to the CPU port ($00/$01), the KERNAL
   vectors $0314-$0319 and the hardware vectors $FFFA-$FFFF, plus a marker
   (addr $FF48/$FE43) each time an interrupt enters the KERNAL ROM. A
   repeat of the same write from the same place only counts up. */
c64_wlog_ent c64_wlog[C64_WLOG];
uint32_t c64_wlog_head;
static void wlog(uint16_t a, uint8_t v, uint16_t pc)
{
    if (c64_wlog_head) {
        c64_wlog_ent *l = &c64_wlog[(c64_wlog_head - 1) & (C64_WLOG - 1)];
        if (l->addr == a && l->val == v && l->pc == pc) {
            if (l->count < 65535) l->count++;
            l->clk = maincpu_clk;
            return;
        }
    }
    c64_wlog_ent *e = &c64_wlog[c64_wlog_head & (C64_WLOG - 1)];
    e->clk = maincpu_clk; e->pc = pc; e->addr = a; e->val = v; e->port = port_lines(); e->count = 1;
    c64_wlog_head++;
}
static inline int wlog_addr(uint16_t a) { return a < 2 || (a >= 0x0314 && a <= 0x0319) || a >= 0xfffa; }
void c64_pc_history(uint16_t out[64])
{
    const unsigned p = pc_hist_pos;
    for (unsigned i = 0; i < 64; i++) out[i] = pc_hist[(p + i) & 63];
}

static inline void mem_write(uint16_t a, uint8_t v)
{
    if (__builtin_expect(wlog_addr(a), 0)) wlog(a, v, pc_hist[(pc_hist_pos - 1) & 63]);
    if (a < 2) {
        /* The port registers are internal, but the write cycle still puts
           the value on the bus: the RAM underneath receives it too. */
        port_write(a, v);
        mem_ram[a] = vicii.last_read_phi1;
        return;
    }
    if (__builtin_expect(cart_game && !cart_exrom, 0)) {
        /* Ultimax: only $0000-$0FFF RAM and I/O; ROM and unmapped areas
           take no writes, but for the flash of an EasyFlash. */
        if (a < 0x1000) mem_ram[a] = v;
        else if ((a >> 12) == 0xd) io_write(a, v);
        else if ((a >> 13) == 4 && cart_ram_on) cart_roml_store(a, v, 1);   /* freezer RAM */
        else if (cart_kind == CRT_EASYFLASH) ef_flash_store(a, v);
        return;
    }
    if (__builtin_expect(cart_flash_wr, 0) && a >= 0x8000) {
        /* GMod2 flash mode: Ultimax for writes from $8000 up, so none of them
           reaches the RAM and the I/O area is always there. */
        if (a >= 0xe000) cart_flash_store(a, v);
        else if (a >= 0xd000) io_write(a, v);
        return;
    }
    if (__builtin_expect(cart_ram_on, 0) && (a >> 13) == 4 && cart_exrom && (port_lines() & 3) == 3)
        cart_roml_store(a, v, 0);           /* AR: RAM at $8000 takes the write too */
    if ((a >> 12) == 0xd) {
        uint8_t p = port_lines();
        if ((p & 3) && (p & 4)) { io_write(a, v); return; }
    }
    /* Not the RAM under $D000-$DFFF: on the real bus these addresses are the chips. */
    if (__builtin_expect(rk_nv_on, 0) && a >= 0x200 && (a >> 12) != 0xd && mem_ram[a] != v) rk_nv_push(a, v);
    mem_ram[a] = v; /* writes under ROM land in RAM */
}

/* The KERNAL ROM wrote $DD00: does its next instruction read $DD00 (absolute
   addressing), or does JiffyDOS receive a byte now? Only for code in the
   KERNAL ROM, and for JiffyDOS's receive code in a cartridge at $8000
   (SnappyROM): other loaders keep the plain timing they were tested with. */
/* JiffyDOS's receive code, known by its checksum (FNV-1a), so that this
   program holds none of it: in LOAD (12 bytes, KERNAL $FB5D) and for single
   bytes (16 bytes). The first byte sorts out most other code. */
static inline bool same_code(const uint8_t *p, unsigned n, uint8_t first, uint32_t sum)
{
    if (p[0] != first) return false;
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h == sum;
}
static inline bool jiffy_load_code(const uint8_t *p) { return same_code(p, 12, 0x0d, 0xe2be00c8u); }
static inline bool jiffy_byte_code(const uint8_t *p) { return same_code(p, 16, 0x85, 0x235ec47fu); }

static void ahead_note(void)
{
    static const uint8_t gaps[] = { 10, 11, 11, 0 };
    /* between the two writes: BIT $DD00, BVC, NOP, STA $DD00, ORA $DD00 */
    static const uint8_t wait1[] = { 0x2c, 0x00, 0xdd, 0x50 }, wait2[] = { 0xea, 0x8d, 0x00, 0xdd, 0x0d, 0x00, 0xdd };
    const uint16_t pc = cpu.pc;
    if (!io.read_ahead || turbo_n > 1 || !real_port_on() || maincpu_clk <= ahead_job_end) return;
    const uint8_t *p;
    if (pc >= 0xe000 && pc <= 0xffe0 && (port_lines() & 2) && !(cart_game && !cart_exrom)) p = rom_kernal + (pc - 0xe000);
    else if (pc >= 0x8000 && pc <= 0x9fe0 && cart_kind >= 0 && cart_exrom && (port_lines() & 3) == 3) {
        p = cart_roml_ptr + (pc - 0x8000);
        if (!jiffy_byte_code(p) && !jiffy_load_code(p)
            && (memcmp(p, wait1, sizeof wait1) || memcmp(p + 5, wait2, sizeof wait2))) return;
    } else return;
    if (jiffy_byte_code(p)) {
        if (io.jiffy_byte(io.ctx, false, maincpu_clk + 48)) { ahead_clk = maincpu_clk + 16; ahead_more = gaps; }
        return;
    }
    if (p[1] != 0x00 || p[2] != 0xdd) return;
    if (!memcmp(p, wait1, sizeof wait1) && !memcmp(p + 5, wait2, sizeof wait2) && jiffy_load_code(p + 9)
        && io.jiffy_load(io.ctx, cpu.a, maincpu_clk)) {
        ahead_job_end = maincpu_clk + 48;
        ahead_clk = CLOCK_MAX; ahead_more = NULL;
        return;
    }
    ahead_more = jiffy_load_code(p) && io.jiffy_byte(io.ctx, true, maincpu_clk + 36) ? gaps : NULL;
    switch (p[0]) {
    case 0x0d: case 0x2c: case 0x2d: case 0x4d: case 0x6d: case 0xac:
    case 0xad: case 0xae: case 0xcc: case 0xcd: case 0xec: case 0xed:
        ahead_clk = maincpu_clk + 4;
        if (io.read_ahead(io.ctx, ahead_clk)) ahead_next();
    }
}

/* A turbo access: one N-th of a machine cycle. */
static inline void turbo_tick(void)
{
    if (++turbo_frac >= turbo_n) { turbo_frac = 0; clk_inc(); }
}
/* Before an I/O access, or when turbo stops: finish the machine cycle. */
static inline void turbo_sync(void)
{
    if (turbo_frac) { turbo_frac = 0; clk_inc(); }
}

/* Kawari's own registers: one access per machine cycle, and the instruction
   takes a cycle longer: after a read the memory port's pointer moves at the
   end of the next cycle, which must be over before the next instruction. */
static bool kawari_used;
static inline bool turbo_io_on(void)     /* I/O is at $D000 */
{
    const unsigned port = port_lines();
    return (cart_game && !cart_exrom) || ((port & 3) && (port & 4));
}
static inline bool kawari_reg(uint16_t a) { return extra_regs_activated && !(a & 0x0800) && (a & 0x3f) >= 0x2f; }
/* A write to the VIC-II as access number `at` of this machine cycle. */
static inline void turbo_vic_write(uint16_t a, uint8_t v, unsigned at)
{
    rk_cev_pos = at * 8 / turbo_n;
    io_write(a, v);
    rk_cev_pos = 0xff;
}
static inline bool turbo_vic(uint16_t a) { return (a & 0xf400) == 0xd000; }
/* I/O that keeps the 1 MHz clock. */
static inline bool turbo_io(uint16_t a)
{
    if ((a & 0xf000) != 0xd000 || (!(a & 0x0400) && !kawari_reg(a))) return false;
    return turbo_io_on();
}

uint8_t rk_cpu_read(rk_cpu *c, uint16_t a, bool dummy, bool sync)
{
    (void)sync;
    if (turbo_n > 1) {
        if (!reu_pending && !(turbo_badline && ba_low)) {
            const bool slow = turbo_io(a);
            if (slow && kawari_reg(a)) kawari_used = true;
            const uint8_t v = __builtin_expect(dummy && acia.on, 0) && acia_spare(a) ? 0 : mem_read(a);
            if (slow) { turbo_frac = 0; clk_inc(); }
            else { turbo_tick(); if (TURBO_VIC_WAIT && turbo_vic(a) && turbo_io_on()) turbo_tick(); }
            return v;
        }
        turbo_sync();
    }
    if (ba_low || reu_pending) {
        if (ba_low) { stats.ba_stalls++; c->ba_stalled = true; }
        steal_cycles();
    }
    uint8_t v = __builtin_expect(dummy && acia.on, 0) && acia_spare(a) ? 0 : mem_read(a);
    clk_inc();
    return v;
}

void rk_cpu_write(rk_cpu *c, uint16_t a, uint8_t v, bool dummy)
{
    (void)c;
    if (__builtin_expect(a == 0xff00 && reu_kb, 0)) {
        /* REU $FF00 trigger. A read-modify-write's dummy write triggers it,
           and then the real write is lost (VICE STORE/STORE_DUMMY). */
        if (dummy) { mem_write(a, v); reu_skip_store = (uint8_t)reu_ff00(); }
        else { if (!reu_skip_store) { mem_write(a, v); reu_ff00(); } reu_skip_store = 0; }
    } else {
        if (turbo_n > 1) {
            const bool slow = turbo_io(a);
            if (slow && kawari_reg(a)) kawari_used = true;
            rk_cev_pos = turbo_frac * 8 / turbo_n;
            mem_write(a, v); vicii.last_bus_phi2 = v;
            rk_cev_pos = 0xff;
            if (slow) { turbo_frac = 0; clk_inc(); } else turbo_tick();
            return;
        }
        mem_write(a, v);
    }
    vicii.last_bus_phi2 = v;
    clk_inc();
}

static CLOCK lines_next_clk;
#include "fastcpu.c"
extern int extra_regs_activated;
#include "c80.c"    /* BASIC in 80 columns */
static bool turbo_fast = true;
void c64_set_fastcpu(bool on) { turbo_fast = on; }   /* test: false = the exact engine in turbo too */

void c64_set_badline(bool on) { turbo_badline_set = on; turbo_update(); }
void c64_set_turbo_mode(int m) { turbo_mode = m < 0 || m > RK_TURBO_C64U ? RK_TURBO_MANUAL : m; turbo_reg = 0; turbo_update(); }
int c64_get_turbo_mode(void) { return turbo_mode; }
bool c64_get_badline(void) { return turbo_badline_set; }
void c64_set_turbo(unsigned n) { turbo_set = n < 1 ? 1 : n > TURBO_MAX ? TURBO_MAX : n; turbo_update(); }
unsigned c64_get_turbo(void) { return turbo_set; }
bool c64_turbo_active(void) { return turbo_n > 1; }

/* RAM and colour RAM to their power-on contents (a cold start). */
void c64_clear_ram(void)
{
    for (unsigned i = 0; i < sizeof mem_ram; i++)
        mem_ram[i] = (uint8_t)((((i + 2) / 4) & 1 ? 0xff : 0x00) ^ ((i / 16384) & 1 ? 0xff : 0x00));
    memset(mem_color_ram_vicii, 0, sizeof mem_color_ram_vicii);
}

uint32_t c64_hz = C64_PAL_HZ;
bool c64_ntsc;
unsigned c64_frame_cycles = 63 * 312;

void c64_set_video(uint32_t hz, bool ntsc)
{
    c64_hz = hz;
    c64_ntsc = ntsc;
    c64_frame_cycles = ntsc ? 65 * 263 : 63 * 312;
    rk_cia_clock();
    kawari_vicii_video();
    memset(c64_framebuffer, 0, sizeof c64_framebuffer);
}

void c64_init(const uint8_t *basic, const uint8_t *kernal, const uint8_t *chargen,
              const c64_io *external)
{
    memcpy(c80_basic, basic, sizeof c80_basic); c80_basic_rom();
    memcpy(c80_plain, kernal, sizeof c80_plain);
    memcpy(rom_chargen, chargen, sizeof rom_chargen);
    io = *external;
    mem_chargen_rom_ptr = rom_chargen;
    /* Power-on RAM pattern: current VICE x64sc defaults for the C64
       (RAMInitValueOffset 2, ValueInvert 4, PatternInvert 16384 with $FF),
       without VICE's 0.1% random bit flips so runs repeat exactly. Some
       loaders and demos depend on it; see VICE testprogs/C64/raminitpattern. */
    c64_clear_ram();
    kawari_vicii_init();
    vicii_set_chargen_addr_options(0x7000, 0x1000);
    rk_cia_init();
    c80_rom();
    c64_reset();
}

/* Replace the KERNAL ROM (e.g. JiffyDOS); reset the C64 afterwards. */
void c64_set_kernal(const uint8_t *kernal) { c80_leave(); memcpy(c80_plain, kernal, sizeof c80_plain); c80_rom(); }
void c64_set_basic(const uint8_t *basic) { memcpy(c80_basic, basic, sizeof c80_basic); c80_basic_rom(); }
void c64_set_chargen(const uint8_t *chargen) { memcpy(rom_chargen, chargen, sizeof rom_chargen); }
const uint8_t *c64_rom(int slot) { return slot == 0 ? c80_plain : slot == 1 ? c80_basic : rom_chargen; }

static bool ti_wait;                    /* TI$ has not been set since the reset */
void c64_time(unsigned tenths, bool ti)
{
    if (!c64_cia_real) rk_cia_tod(tenths);
    /* The KERNAL waits for a key ($E5CD-$E5D4) in direct mode. */
    if (__builtin_expect(ti_wait, 0) && ti && mem_ram[0x9d] == 0x80 && cpu.pc >= 0xe5cd && cpu.pc <= 0xe5d4 && !cart_game && (port_lines() & 2)) {
        const unsigned j = tenths * 6;      /* 1/60 s */
        mem_ram[0xa0] = (uint8_t)(j >> 16); mem_ram[0xa1] = (uint8_t)(j >> 8); mem_ram[0xa2] = (uint8_t)j;
        ti_wait = false;
    }
}

void c64_reset(void)
{
    typed_keys[0] = 0;
    ti_wait = true;
    ahead_clk = 0; ahead_more = NULL; ahead_job_end = 0;
    smp_reset();
    uci_reset();
    acia_reset();
    turbo_reg = 0; turbo_update(); kawari_touched = false;
    stats.exit_written = false;
    stats.exit_code = 0;
    memset(mon_sid, 0, sizeof mon_sid);
    stats.jammed = false;               /* its history stays, for /cpu */
    port_ddr = 0; port_data = 0x3f; port_out = 0x3f;
    port_set6 = port_set7 = port_fade6 = port_fade7 = false;
    cia2_pra = 0x3f; cia2_ddra = 0x00;
    update_vbank();
    c80_reset();
    vicii_reset();
    vicii_reset_registers();
    ba_low = 0;
    rk_cia_reset();
    cart_reset();
    reu_reset();
    prn_bus_reset();
    if (drive_enabled) {
        /* Unlike a real short board, the emulated drive resets with the C64. */
        bus_real = bus_in = bus_out = false; bus_nbits = -1;
        if (bus_shared) bus_follow();
        real_sent_clk[0] = real_sent_clk[1] = 0;
        drives_reset(maincpu_clk, internal_pins());
        cable_sync();
    }
    irq_line = irqpend = nmi_level = false;
    irq_clk = nmi_clk = 0;
    irq_pending_clk = CLOCK_MAX;
    /* Keep the real CIAs' interrupt outputs off and acknowledged: the
       emulated CIAs generate /IRQ and /NMI. */
    if (!c64_cia_real) {
        io.write(io.ctx, 0xdc0d, 0x7f, maincpu_clk);
        io.write(io.ctx, 0xdd0d, 0x7f, maincpu_clk);
        (void)io.read(io.ctx, 0xdc0d, maincpu_clk);
        (void)io.read(io.ctx, 0xdd0d, maincpu_clk);
    }
    if (tape_in) { tape_motor(false, maincpu_clk); rk_cia_tape(tape_clock()); }
    cia1_prb = cia1_ddrb = 0; cia1_lp = 0;
    memset(cia1_reg, 0, sizeof cia1_reg);
    usbin_reset();
    rk_cpu_init(&cpu, &dummy_machine);
    cpu.nmi_taken = cart_nmi_taken;
}


#ifdef C64_PCTRACE
void (*c64_pctrace_cb)(uint16_t pc, uint64_t clk);
#endif

/* Every 32 cycles: slow down while the emulation comes too late, so picture,
   sound and the real chips keep their time; then speed up again. */
#define TURBO_LATE 5000     /* us */
#define TURBO_LATE_MAX 9000
/* Diagnosis: the last moments when the emulation fell behind by another ms,
   or had to slow down (/turbo on the network). */
c64_turbo_event c64_turbo_log[16];
unsigned c64_turbo_events;
static inline void turbo_note(int late)
{
    static int noted;
    const int ms = late > TURBO_LATE ? 100 : late / 1000;
    if (ms <= noted) { if (late < 200) noted = 0; return; }
    noted = ms;
    c64_turbo_log[c64_turbo_events++ & 15] = (c64_turbo_event){ maincpu_clk, late, cpu.pc, (uint8_t)turbo_cap };
}
static inline void turbo_pace(void)
{
    turbo_sum += turbo_n;
    if (++turbo_cnt >= 1u << 15) { turbo_x10 = turbo_sum * 10 / turbo_cnt; turbo_sum = turbo_cnt = 0; }   /* about once a second */
    if (turbo_want <= 1 || !io.lag) return;
    const int late = io.lag(io.ctx, maincpu_clk);
    /* Programs that draw with the CPU need the exact speed all the time, but
       are busier in some lines than in others: a few ms of lateness are fine,
       the serial bus (1 MHz then) has its own clock (kernel: iec_active). */
    turbo_note(late);
    /* Full speed up to TURBO_LATE, then the later the slower: this settles at
       the speed that can be kept, without swinging. */
    const int over = late - TURBO_LATE;
    turbo_cap = over <= 0 ? TURBO_MAX : over >= TURBO_LATE_MAX - TURBO_LATE ? 1 : (unsigned)(TURBO_MAX - (TURBO_MAX - 1) * over / (TURBO_LATE_MAX - TURBO_LATE));
}
unsigned c64_turbo_x10(void) { return turbo_x10; }

uint64_t c64_run_frame(uint64_t max_cycles)
{
    uint64_t start = maincpu_clk;
    kawari_glue_frame_done = 0;
    uint64_t ev0[5];
    if (c64_prof.on) ev_read(ev0);
    const uint64_t prof_t0 = c64_prof.on ? pcc() : 0;
    while (!kawari_glue_frame_done && maincpu_clk - start < max_cycles) {
        /* Real IRQ/NMI inputs. With the CIAs emulated, the chips' own
           interrupt outputs are masked off, so these carry only RESTORE and
           cartridge interrupts: a GPIO read (~50 ns) every 32 cycles is
           enough. With the real CIAs in use, every instruction. */
        if (c64_cia_real || maincpu_clk >= lines_next_clk) {
            bool pi, pn;
            lines_next_clk = maincpu_clk + (maincpu_clk < serial_near_clk ? c64_serial_step : 32);
            turbo_pace();
            if (__builtin_expect(cart_freeze_req, 0)) { cart_freeze_req = 0; turbo_hold_until = maincpu_clk + 20 * TURBO_HOLD; c80_freeze(); cart_freeze_start(); }   /* 1 s: freezers count on 1 MHz */
            if (drive_enabled) drives_time(maincpu_clk);
            if (smp_playing) smp_poll();
            if (uci_irq_en) uci_poll();
            if (__builtin_expect(acia.on, 0)) acia_poll();
            PROF(lines, io.lines(io.ctx, &pi, &pn));
            if (__builtin_expect(usbin_active, 0) && usbin_restore(maincpu_clk)) pn = true;
            if (pi != phys_irq) phys_irq_clk = maincpu_clk;
            if (pn != phys_nmi) phys_nmi_clk = maincpu_clk;
            phys_irq = pi; phys_nmi = pn;
        }
        {
            const unsigned n = turbo_now();
            if (n != turbo_n) { turbo_n = 1; turbo_sync(); turbo_n = n; }
        }
        if (__builtin_expect(uci_frozen, 0)) {      /* CPU halted until the command is done */
            if (uci_state() == UCI_BUSY) { clk_inc(); continue; }
            uci_frozen = 0;
        }
        int_pre_step();
        if (turbo_n > 1 && turbo_fast && fast_ok()) {
            if (fast_run(0)) continue;
            int_pre_step();                     /* cycles may have passed */
        }
        pc_hist[pc_hist_pos++ & 63] = cpu.pc;
#ifdef C64_PCTRACE
        if (c64_pctrace_cb) c64_pctrace_cb(cpu.pc, maincpu_clk);
#endif
        if (__builtin_expect(cpu.pc >= 0xe000 ? c80_hook : cpu.pc == C80_LET_AT, 0) && mem_read(cpu.pc) == 0x02 && c80_trap()) { stats.instructions++; continue; }
        rk_cpu_step(&cpu);
        stats.instructions++;
        if (__builtin_expect(kawari_used, 0)) { kawari_used = false; turbo_frac = 0; clk_inc(); }
        if (__builtin_expect((cpu.pc & 0xfff6) == 0xee30, 0) && cart_kind == CRT_RETRO_REPLAY && (cpu.pc == 0xee30 || cpu.pc == 0xee39))   /* the freezer was entered: by what? */
            wlog(cpu.pc, (uint8_t)((phys_irq ? 1 : 0) | (rk_cia_int[0] ? 2 : 0) | (irq_line ? 4 : 0) | (cart_frozen ? 8 : 0) | (cart_nmi ? 16 : 0) | (phys_nmi ? 32 : 0) | (rr_cmode << 6)), pc_hist[(pc_hist_pos - 2) & 63]);
        if (__builtin_expect(cpu.pc == 0xff48 || cpu.pc == 0xfe43, 0) && (port_lines() & 2)) {
            wlog(cpu.pc, 0, pc_hist[(pc_hist_pos - 1) & 63]);   /* interrupt entered the KERNAL */
            if (typed_keys[0] && cpu.pc == 0xff48) { c64_jam_inject_keys(typed_keys); typed_keys[0] = 0; }
        }
        if (cpu.jammed) {
            if (!stats.jammed) {
                stats.jam_pc = pc_hist[(pc_hist_pos - 1) & 63];
                stats.jam_clk = maincpu_clk;
                for (unsigned i = 0; i < 64; i++) stats.jam_history[i] = pc_hist[(pc_hist_pos + i) & 63];
            }
            stats.jammed = true;
            /* A jammed 6510 keeps the clock running: let the VIC continue. */
            while (!kawari_glue_frame_done && maincpu_clk - start < max_cycles) clk_inc();
            break;
        }
    }
    if (drive_enabled) drives_time(maincpu_clk);   /* keep the drive turning */
    if (kawari_glue_frame_done) {
        stats.frames++;
        c80_frame();
        if (__builtin_expect(uci.pal_todo, 0)) uci_set_colours();
        if (c64_frame_hook) c64_frame_hook(c64_frame_hook_ctx);
    }
    if (c64_prof.on && prof_t0) { uint64_t ev1[5]; ev_read(ev1); for (int i = 0; i < 5; i++) c64_prof.ev[i] += (uint32_t)(ev1[i] - ev0[i]); c64_prof.total += pcc() - prof_t0; c64_prof.cycles += maincpu_clk - start; c64_prof.instr += 0; }
    stats.pc = cpu.pc;
    return maincpu_clk - start;
}

uint64_t c64_clock(void) { return maincpu_clk; }

/* Emulated 1541 on/off (emulation paused). Returns the value the real
   CIA 2 port A should now hold: serial lines released while the drive is
   emulated, the program's own value when the real bus is back. */
uint8_t c64_set_drive(bool on)
{
    if (!on) drives_enable(1, false, 0, 0);           /* the second only runs beside the first */
    drives_enable(0, on, maincpu_clk, internal_pins());
    real_sent_clk[0] = real_sent_clk[1] = 0;
    cable_sync();
    return real_pra();
}
/* The second emulated drive, only beside the first (emulation paused). */
void c64_set_drive2(bool on) { drives_enable(1, on && drive_enabled, maincpu_clk, internal_pins()); }
/* Real devices beside the internal drives (emulation paused). Returns the
   value for the real port, as above. */
uint8_t c64_share_bus(bool on)
{
    bus_shared = on; bus_real = bus_in = bus_out = false; bus_nbits = -1;
    real_sent_clk[0] = real_sent_clk[1] = 0;
    bus_atn = (cia2_pins() & 0x08) != 0; bus_clk = (cia2_pins() & 0x10) != 0;
    return real_pra();
}
bool c64_bus_shared(void) { return bus_shared; }
/* To be written to the real $DD02 together with the values of the two above. */
uint8_t c64_real_pra(void) { return real_pra_sent = real_pra(); }
uint8_t c64_real_ddra(void) { return real_ddra_sent = real_ddra(); }
bool c64_bus_real(void) { return real_port_on() && !bus_atn; }
const c64_stats *c64_get_stats(void) { return &stats; }
unsigned c64_vic_bank(void) { return vicii.vbank_phi2; }
/* The last line keeps its number for the first cycle of the next picture
   (vicii.start_of_frame), and just there c64_run_frame() can end. */
unsigned c64_raster_pos(void) { return (vicii.start_of_frame ? 0 : vicii.raster_line * (c64_ntsc ? 65 : 63)) + vicii.raster_cycle; }
bool c64_ba_low(void) { return ba_low != 0; }
/* The picture is one that only a Kawari can make. */
bool c64_kawari_picture(void) { return vicii.hires_enabled || vicii_enhanced_mc_char(); }
uint8_t c64_vic_reg(unsigned r) { return vicii.regs[r & 0x3f]; }
uint8_t *c64_ram(void) { return mem_ram; }
uint8_t c64_screen_page(void)
{
    return (uint8_t)((vicii.vbank_phi2 + ((vicii.regs[0x18] & 0xf0) << 6)) >> 8);
}

void c64_jump(uint16_t pc) { cpu.pc = pc; cpu.jammed = 0; stats.jammed = false; stats.pc = pc; }
void c64_jam_inject_keys(const char *s)
{
    /* KERNAL keyboard buffer at $0277, count at $C6 (max 10). */
    unsigned n = mem_ram[0xc6];
    while (*s && n < 10) mem_ram[0x277 + n++] = (uint8_t)*s++;
    mem_ram[0xc6] = (uint8_t)n;
}

/* Typed keys (network, menu) arrive with the keyboard interrupt, as real ones
   do. At any other moment a program can go on with a key right before the
   next interrupt: Retro Replay's F7 then leaves interrupts on with its ROM at
   $E000, and one that comes in there opens the freezer. Without a KERNAL
   interrupt for three frames they go in anyway. */
void c64_type_keys(const char *s)
{
    unsigned n = 0;
    while (s[n] && n < sizeof typed_keys - 1) { typed_keys[n] = s[n]; n++; }
    typed_keys[n] = 0;
    typed_until = maincpu_clk + 60000;
}
int c64_keys_waiting(void)
{
    if (!typed_keys[0]) return 0;
    if (maincpu_clk > typed_until) { c64_jam_inject_keys(typed_keys); typed_keys[0] = 0; }
    return 1;
}

#include "monmem.c"

/* The instruction now running is BIT $nnnn: how loaders wait for the drive. */
int c64_in_bit(void) { return mem_read(cpu.pc) == 0x2c; }
