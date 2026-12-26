/* The per-cycle hot path compiled as one unit, so the compiler can inline
   across files: the 6510 core's bus calls (cpu.c -> c64.c), the VIC-II
   cycle, its fetches and the two-core drawing record. Statics with the same
   name in two files are renamed here. */
#include "../c64.c"
#include "../kawari/vicii-cycle.c"
#define check_sprite_dma fetch_check_sprite_dma
#include "../kawari/vicii-fetch.c"
#undef check_sprite_dma
#include "../kawari/vicii-coproc.c"
#include "../kawari/vicii-mem.c"
#ifdef RK_MC
#include "../kawari/rk-draw-mc.c"
#endif
/* last: its opcode macros (p0, p1, ...) would clash with the files above */
#include "../../src/cpu.c"
