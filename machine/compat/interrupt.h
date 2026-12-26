#pragma once
#include "types.h"
/* RAD Kawari: the VIC-II has the only local IRQ source. */
extern int kawari_glue_vic_irq;
extern CLOCK kawari_glue_vic_irq_clk;
#define maincpu_int_status 0
#define interrupt_cpu_status_int_new(s, n) ((void)(s), (void)(n), 0u)
/* For the CIA core: interrupt kinds and an opaque status type. */
#define IK_NONE 0
#define IK_NMI  1
#define IK_IRQ  2
typedef struct interrupt_cpu_status_s interrupt_cpu_status_t;
extern CLOCK maincpu_clk;
/* The machine needs the clock of each change of the VIC-II's IRQ output. */
static inline void maincpu_set_irq_clk(unsigned n, int v, CLOCK c)
{ (void)n; if ((v != 0) != (kawari_glue_vic_irq != 0)) kawari_glue_vic_irq_clk = c; kawari_glue_vic_irq = v; }
static inline void maincpu_set_irq(unsigned n, int v) { maincpu_set_irq_clk(n, v, maincpu_clk); }
