/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: memory and registers for the machine code monitor,
 * with the emulation paused. Reads change nothing, unlike the CPU's. */
#ifndef RK_MONMEM_H
#define RK_MONMEM_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {
    MON_CPU,        /* as the program sees it now, by $00/$01 and the cartridge */
    MON_RAM,        /* the 64 KB of RAM */
    MON_ROM,        /* BASIC $A000, characters $D000, KERNAL $E000 */
    MON_IO,         /* $D000-$DFFF, also while the program has switched it off */
    MON_VRAM,       /* the Kawari's 64 KB of video memory */
    MON_KREG,       /* the Kawari's 256 extra registers (colours ...) */
    MON_REU,
    MON_DRIVE1, MON_DRIVE2,     /* what the drive's processor sees */
    MON_SPACES
};
/* How many addresses there are; 0: not there now (no REU, drive off). */
uint32_t c64_mon_size(int space);
/* The byte, or -1: nothing there, or reading it would change something. */
int c64_mon_read(int space, uint32_t a);
/* false: cannot be written. A write to a chip works as the program's own
   does, so it must run on the core that emulates (c64_mon_plain: not needed). */
bool c64_mon_write(int space, uint32_t a, uint8_t v);
bool c64_mon_plain(int space, uint32_t a);
typedef struct { uint16_t pc; uint8_t a, x, y, sp, p; bool jammed; } c64_mon_cpu;
/* The C64's processor or, for a drive's memory, the drive's. */
void c64_mon_get_cpu(int space, c64_mon_cpu *r);
void c64_mon_set_cpu(int space, const c64_mon_cpu *r);
void c64_mon_raster(unsigned *line, unsigned *cycle);
#ifdef __cplusplus
}
#endif
#endif
