/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: 6502 disassembler and line assembler for the machine
 * code monitor, with the undocumented opcodes (names as in VICE). */
#ifndef RK_ASM6502_H
#define RK_ASM6502_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Bytes of the instruction, 1-3. */
unsigned dis_length(uint8_t op);
bool dis_undocumented(uint8_t op);
/* One instruction at pc as text ("LDA ($10),Y"), up to 11 characters. */
unsigned dis_text(uint16_t pc, const uint8_t b[3], char out[16]);
/* The other way: 1-3 bytes, or 0 and why. Numbers are hexadecimal, with or
   without $; % binary, + decimal. Three or four digits ($0012) ask for the
   absolute form. Documented opcodes come first. */
unsigned asm_line(uint16_t pc, const char *text, uint8_t b[3], const char **why);
/* A number as above; p moves behind it. The digits it had, or 0. */
unsigned asm_number(const char **p, uint32_t *v);
#ifdef __cplusplus
}
#endif
#endif
