/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RK_H
#define RK_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum { RK_OK, RK_WAIT, RK_FAULT, RK_STALL } rk_result;
typedef enum { RK_LOCAL, RK_SID, RK_CIA1, RK_CIA2 } rk_target;
typedef struct {
    uint16_t address;
    uint8_t data;
    rk_target target;
    bool write, dummy, sync;
} rk_cycle;
typedef struct {
    uint8_t data;
    bool irq, nmi, reset; /* asserted = true */
} rk_reply;
/* One complete PAL PHI2 period, including local cycles. WAIT means a read
 * was held BEFORE executing it; no SID/CIA read side effect may occur.
 * STALL is an explicit bus-grant/setup cycle BEFORE either a read or a write:
 * no peripheral transaction has executed. It is not NMOS write-RDY behavior. */
typedef rk_result (*rk_transport)(void *, const rk_cycle *, rk_reply *);
typedef struct {
    uint8_t (*read)(void *, uint16_t);
    void (*write)(void *, uint16_t, uint8_t);
    void *context;
} rk_video;
typedef struct {
    uint8_t ram[65536], basic[8192], kernal[8192], chargen[4096], color[1024];
    bool has_basic, has_kernal, has_chargen;
    uint8_t ddr, port, port_inputs, open_bus;
    rk_transport transport;
    void *transport_context;
    rk_video video; /* Kawari stays local; never forwarded to physical VIC-II */
} rk_machine;
typedef struct {
    rk_machine *machine;
    uint16_t pc;
    uint8_t a, x, y, sp, p, n, z;
    uint64_t cycles, irq_age, nmi_age;
    unsigned last_opcode, last_address;
    bool irq, nmi_line, nmi_pending, reset_line, reset_pending, jammed, fault;
    bool ba_stalled; /* set by the bus when a read waited for the VIC-II (BA low) */
    bool irq_acked;  /* set when the CPU starts an IRQ sequence (VICE interrupt_ack_irq) */
    void (*nmi_taken)(void);    /* optional: called when an NMI is answered, before its vector is read */
} rk_cpu;

void rk_machine_init(rk_machine *, rk_transport, void *);
bool rk_machine_load_rom(rk_machine *, uint16_t, const uint8_t *, size_t);
void rk_cpu_init(rk_cpu *, rk_machine *);
void rk_cpu_request_reset(rk_cpu *);
uint64_t rk_cpu_step(rk_cpu *); /* instruction or reset/interrupt entry */
uint8_t rk_cpu_status(const rk_cpu *);
void rk_cpu_set_status(rk_cpu *, uint8_t);
uint8_t rk_cpu_read(rk_cpu *, uint16_t, bool dummy, bool sync);
void rk_cpu_write(rk_cpu *, uint16_t, uint8_t, bool dummy);
#ifdef __cplusplus
}
#endif
#endif
