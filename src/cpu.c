/* SPDX-License-Identifier: GPL-3.0-or-later
 * CPU opcode implementation is derived from VICE, GPL-2.0-or-later.
 * All memory cycles go through rk_cpu_read/write; no fast RAM fetch bypass. */
#include "rk.h"
#include "../vendor/vice/6510core.h"
#include <string.h>

enum { P_CARRY=1, P_ZERO=2, P_INTERRUPT=4, P_DECIMAL=8,
       P_BREAK=16, P_UNUSED=32, P_OVERFLOW=64, P_SIGN=128 };

uint8_t rk_cpu_status(const rk_cpu *c)
{
    return (c->p & ~(P_ZERO | P_SIGN | P_BREAK)) | (c->n & P_SIGN)
        | (!c->z ? P_ZERO : 0) | P_UNUSED;
}
void rk_cpu_set_status(rk_cpu *c, uint8_t p)
{
    c->p = p & ~(P_ZERO | P_SIGN | P_BREAK);
    c->n = p; c->z = !(p & P_ZERO);
}
void rk_cpu_init(rk_cpu *c, rk_machine *m)
{
    memset(c, 0, sizeof(*c)); c->machine = m;
    c->sp = 0; rk_cpu_set_status(c, P_INTERRUPT);
    c->reset_pending = true;
}
void rk_cpu_request_reset(rk_cpu *c) { c->reset_pending = true; }

static void push(rk_cpu *c, uint8_t v)
{
    rk_cpu_write(c, 0x100 | c->sp, v, false); --c->sp;
}
static void rk_cpu_vector(rk_cpu *c, uint8_t p, bool allow_nmi)
{
    uint16_t vector = 0xfffe;
    push(c, c->pc >> 8); push(c, c->pc); push(c, p);
    if (allow_nmi && c->nmi_pending && c->nmi_age >= 2) {
        vector = 0xfffa; c->nmi_pending = false;
        if (c->nmi_taken) c->nmi_taken();
    }
    c->p |= P_INTERRUPT;
    uint16_t lo = rk_cpu_read(c, vector, false, false);
    c->pc = lo | ((uint16_t)rk_cpu_read(c, vector + 1, false, false) << 8);
}
static void reset(rk_cpu *c)
{
    c->reset_pending = false; c->jammed = false;
    c->nmi_pending = false; c->irq_age = c->nmi_age = 0;
    rk_cpu_read(c, c->pc, true, false); rk_cpu_read(c, c->pc, true, false);
    for (int i=0; i<3; ++i) { rk_cpu_read(c, 0x100 | c->sp, true, false); --c->sp; }
    c->p |= P_INTERRUPT;
    uint16_t lo = rk_cpu_read(c, 0xfffc, false, false);
    c->pc = lo | ((uint16_t)rk_cpu_read(c, 0xfffd, false, false) << 8);
    c->last_opcode = 0;
}

/* VICE's cycle based opcode engine, with its orchestration replaced by ours.
 * LOAD/STORE each perform a complete cycle. CLK_INC therefore does no work. */
#define reg_a cpu->a
#define reg_x cpu->x
#define reg_y cpu->y
#define reg_sp cpu->sp
#define reg_pc cpu->pc
#define reg_p cpu->p
#define flag_n cpu->n
#define flag_z cpu->z
#define LAST_OPCODE_INFO cpu->last_opcode
#define LAST_OPCODE_ADDR cpu->last_address
#define OPCODE_UPDATE_IN_FETCH
#define SKIP_CYCLE 0
#define CLK_INC() ((void)0)
#define LOAD(a) rk_cpu_read(cpu, (uint16_t)(a), false, false)
#define LOAD_DUMMY(a) rk_cpu_read(cpu, (uint16_t)(a), true, false)
#define LOAD_ZERO(a) LOAD((uint8_t)(a))
#define LOAD_ZERO_DUMMY(a) LOAD_DUMMY((uint8_t)(a))
/* SHA/SHX/SHY/SHS: if the VIC-II takes the bus during this read, the
   "& (H+1)" drops off the stored value. VICE signals that with the
   ENABLES_IRQ opcode-info bit, which SET_ABS_SH_I tests and clears. */
static inline uint8_t load_check_ba_low(rk_cpu *cpu, uint16_t a, bool dummy)
{
    cpu->ba_stalled = false;
    uint8_t v = rk_cpu_read(cpu, a, dummy, false);
    if (cpu->ba_stalled) OPINFO_SET_ENABLES_IRQ(cpu->last_opcode, 1);
    return v;
}
#define LOAD_CHECK_BA_LOW(a) load_check_ba_low(cpu, (uint16_t)(a), false)
#define LOAD_CHECK_BA_LOW_DUMMY(a) load_check_ba_low(cpu, (uint16_t)(a), true)
#define STORE(a,v) rk_cpu_write(cpu, (uint16_t)(a), (uint8_t)(v), false)
#define STORE_DUMMY(a,v) rk_cpu_write(cpu, (uint16_t)(a), (uint8_t)(v), true)
#define STORE_ZERO(a,v) STORE((uint8_t)(a),v)
#define STORE_ZERO_DUMMY(a,v) STORE_DUMMY((uint8_t)(a),v)
#define PUSH(v) push(cpu, (uint8_t)(v))
#define PULL() LOAD(0x100 | ++reg_sp)
#define STACK_PEEK() LOAD_DUMMY(0x100 | reg_sp)
#define JUMP(a) (reg_pc = (uint16_t)(a))
#define cpu_is_jammed cpu->jammed
#define JAM() ((void)0)
#define REWIND_FETCH_OPCODE(c) ((void)0)
#define LOG_DEFAULT 0
static void rk_log_sink(int channel, const char *fmt, ...)
{ (void)channel; (void)fmt; }
#define log_warning(...) rk_log_sink(__VA_ARGS__)
#define TRAP_OPCODE 0x02
#define STATIC_ASSERT(x) do { _Static_assert(x, #x); } while (0)
#define opcode_t uint32_t
#define p0 (opcode & 255)
#define p1 ((opcode >> 8) & 255)
#define p2 (opcode >> 8)
#define SET_OPCODE(o) (opcode = (o))
#define FETCH_OPCODE(o) do { \
    (o) = rk_cpu_read(cpu, reg_pc, false, true); \
    SET_LAST_OPCODE(p0); \
    (o) |= (uint32_t)LOAD(reg_pc + 1) << 8; \
    if (fetch_tab[p0]) (o) |= (uint32_t)LOAD(reg_pc + 2) << 16; \
} while (0)

uint64_t rk_cpu_step(rk_cpu *cpu)
{
    uint64_t start = cpu->cycles;
    if (cpu->fault) return 0;
    if (cpu->reset_line) {
        LOAD_DUMMY(reg_pc); /* keep real-time pacing while reset stays low */
        return cpu->cycles - start;
    }
    if (cpu->reset_pending) { reset(cpu); return cpu->cycles - start; }
    if (cpu->jammed) { LOAD_DUMMY(reg_pc); return cpu->cycles - start; }
    unsigned delay = 2 + !!OPINFO_DELAYS_INTERRUPT(cpu->last_opcode);
    bool nmi = cpu->nmi_pending && cpu->nmi_age >= delay
        && (cpu->last_opcode & 255) != 0;
    bool irq = cpu->irq && cpu->irq_age >= delay
        && (!(cpu->p & P_INTERRUPT) || OPINFO_DISABLES_IRQ(cpu->last_opcode))
        && !OPINFO_ENABLES_IRQ(cpu->last_opcode);
    if (nmi || irq) {
        if (!nmi) cpu->irq_acked = true;
        LOAD_DUMMY(reg_pc); LOAD_DUMMY(reg_pc);
        rk_cpu_vector(cpu, rk_cpu_status(cpu), true);
        cpu->last_opcode = 0;
        return cpu->cycles - start;
    }
#include "vice_opcodes.inc"
    return cpu->cycles - start;
}
