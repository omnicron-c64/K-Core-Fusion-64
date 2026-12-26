/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC test for the monitor's assembler and disassembler: every opcode through
 * both, and its length against the emulated processor. */
#include <stdio.h>
#include <string.h>
#include "../asm6502.h"
#include "rk.h"
static uint8_t mem[65536];
uint8_t rk_cpu_read(rk_cpu *c, uint16_t a, bool d, bool s) { (void)c; (void)d; (void)s; return mem[a]; }
void rk_cpu_write(rk_cpu *c, uint16_t a, uint8_t v, bool d) { (void)c; (void)a; (void)v; (void)d; }
int main(void)
{
    int bad = 0, same = 0, names = 0;
    for (int op = 0; op < 256; op++) {
        uint8_t b[3] = { (uint8_t)op, 0x12, 0x34 }, o[3]; char t[16], u[16]; const char *why = "";
        const unsigned n = dis_length((uint8_t)op);
        dis_text(0x1000, b, t);
        const unsigned k = asm_line(0x1000, t, o, &why);
        uint8_t o3[3] = { o[0], o[1], o[2] };
        dis_text(0x1000, o3, u);
        if (k != n || strcmp(t, u)) { printf("%02X %s -> %u %s %s\n", op, t, k, u, why); bad++; }
        if (o[0] == op) same++; else if (!dis_undocumented((uint8_t)op) || dis_undocumented(o[0]) > dis_undocumented((uint8_t)op)) { printf("%02X became %02X\n", op, o[0]); bad++; }
        if (!dis_undocumented((uint8_t)op)) names++;
        /* length: the processor's next address (not for jumps) */
        if (op == 0 || op == 0x20 || op == 0x40 || op == 0x60 || op == 0x4c || op == 0x6c || !strncmp(t, "JAM", 3) || (op & 0x1f) == 0x10) continue;
        rk_cpu c; rk_machine m; memset(&m, 0, sizeof m);
        rk_cpu_init(&c, &m); c.reset_pending = false; c.pc = 0x1000; c.sp = 0xff;
        memcpy(mem + 0x1000, b, 3);
        rk_cpu_step(&c);
        if (c.pc != 0x1000 + n) { printf("%02X %s: length %u, processor %d\n", op, t, n, c.pc - 0x1000); bad++; }
    }
    static const struct { const char *t; int n; uint8_t b[3]; } q[] = {
        { "lda #1", 2, { 0xa9, 1 } }, { "LDA $0012", 3, { 0xad, 0x12, 0 } }, { "LDA 12", 2, { 0xa5, 0x12 } }, { "LDA D020", 3, { 0xad, 0x20, 0xd0 } },
        { "STX $0010,Y", 2, { 0x96, 0x10 } }, { "LDA $10,Y", 3, { 0xb9, 0x10, 0 } }, { "ASL", 1, { 0x0a } }, { "ASL A", 1, { 0x0a } }, { "ADC (AB),Y", 2, { 0x71, 0xab } },
        { "JMP (FFFC)", 3, { 0x6c, 0xfc, 0xff } }, { "BNE $1000", 2, { 0xd0, 0xfe } }, { "BNE 1081", 2, { 0xd0, 0x7f } }, { "BNE 1082", 0, { 0 } }, { "BNE F82", 2, { 0xd0, 0x80 } },
        { "LDA #%101", 2, { 0xa9, 5 } }, { "LDA #+255", 2, { 0xa9, 255 } }, { "LDA #+256", 0, { 0 } }, { "LDA #100", 0, { 0 } }, { "LDA", 0, { 0 } }, { "FOO 12", 0, { 0 } },
        { "ISC $1234", 3, { 0xef, 0x34, 0x12 } }, { "*LAX $10", 2, { 0xa7, 0x10 } }, { "NOP", 1, { 0xea } }, { "STA #1", 0, { 0 } }, { "LDA ($1234),Y", 0, { 0 } }, { "LDA 12345", 0, { 0 } },
        { "JSR 12", 3, { 0x20, 0x12, 0 } }, { "LDX #A", 2, { 0xa2, 0x0a } }, { "LDA (12", 0, { 0 } }, { "LDA $", 0, { 0 } }, { "LD", 0, { 0 } }, { "STY 1234,X", 0, { 0 } }, { "INX 5", 0, { 0 } },
    };
    for (unsigned i = 0; i < sizeof q / sizeof q[0]; i++) {
        uint8_t o[3] = { 0, 0, 0 }; const char *why = "";
        const int n = (int)asm_line(0x1000, q[i].t, o, &why);
        if (n != q[i].n || (n && memcmp(o, q[i].b, 3))) { printf("'%s': %d %02X %02X %02X %s\n", q[i].t, n, o[0], o[1], o[2], why); bad++; }
    }
    printf("opcodes 256, documented %d, same opcode again %d, wrong %d\n", names, same, bad);
    return bad != 0;
}
