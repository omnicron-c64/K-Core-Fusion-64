#pragma once
#include "types.h"
extern CLOCK maincpu_clk;
extern const uint16_t *const kawari_glue_cpu_pc;
#define reg_pc (*kawari_glue_cpu_pc)
