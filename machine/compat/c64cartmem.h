#ifndef RK_C64CARTMEM_H
#define RK_C64CARTMEM_H
#include <stdint.h>
/* RAD Kawari: cartridge state for the VIC-II fetches (machine/cart.c).
   In Ultimax mode the VIC-II sees the upper 4K of ROMH at $x3000-$x3FFF
   of each VIC bank; the fetch code passes $1000-$1FFF. */
typedef struct { int ultimax_phi1, ultimax_phi2; } rk_export_t;
extern rk_export_t export;
extern uint8_t *rk_cart_romh_ptr;
static inline int ultimax_romh_phi1_read(uint16_t a, uint8_t *v) { *v = rk_cart_romh_ptr[a & 0x1fff]; return 1; }
static inline int ultimax_romh_phi2_read(uint16_t a, uint8_t *v) { *v = rk_cart_romh_ptr[a & 0x1fff]; return 1; }
#endif
