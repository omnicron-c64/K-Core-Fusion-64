#pragma once
#include "types.h"
extern uint8_t mem_ram[65536];
extern uint8_t *mem_chargen_rom_ptr;
extern uint8_t mem_color_ram_vicii[1024];
/* Kawari DMA asks for CIA2 port A (VIC bank). The physical CIA2 is not
   read from inside a VIC cycle: the glue returns its shadow of PRA/DDRA. */
uint8_t kawari_glue_cia2_pra(void);
#define mem_bank_read(bank, addr, ctx) kawari_glue_cia2_pra()
