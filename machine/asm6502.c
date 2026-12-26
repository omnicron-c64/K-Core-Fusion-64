/* SPDX-License-Identifier: GPL-2.0-or-later
 * 6502 disassembler and line assembler, see asm6502.h. */
#include "asm6502.h"

/* Four characters an opcode: the name and the addressing mode:
   _ none, A accumulator, # value, z zero page, x zp,X, y zp,Y, ( (zp,X),
   ) (zp),Y, a absolute, X abs,X, Y abs,Y, i (abs), r branch. */
static const char ops[16 * 64 + 1] =
    "BRK_ORA(JAM_SLO(NOPzORAzASLzSLOzPHP_ORA#ASLAANC#NOPaORAaASLaSLOa"
    "BPLrORA)JAM_SLO)NOPxORAxASLxSLOxCLC_ORAYNOP_SLOYNOPXORAXASLXSLOX"
    "JSRaAND(JAM_RLA(BITzANDzROLzRLAzPLP_AND#ROLAANC#BITaANDaROLaRLAa"
    "BMIrAND)JAM_RLA)NOPxANDxROLxRLAxSEC_ANDYNOP_RLAYNOPXANDXROLXRLAX"
    "RTI_EOR(JAM_SRE(NOPzEORzLSRzSREzPHA_EOR#LSRAASR#JMPaEORaLSRaSREa"
    "BVCrEOR)JAM_SRE)NOPxEORxLSRxSRExCLI_EORYNOP_SREYNOPXEORXLSRXSREX"
    "RTS_ADC(JAM_RRA(NOPzADCzRORzRRAzPLA_ADC#RORAARR#JMPiADCaRORaRRAa"
    "BVSrADC)JAM_RRA)NOPxADCxRORxRRAxSEI_ADCYNOP_RRAYNOPXADCXRORXRRAX"
    "NOP#STA(NOP#SAX(STYzSTAzSTXzSAXzDEY_NOP#TXA_ANE#STYaSTAaSTXaSAXa"
    "BCCrSTA)JAM_SHA)STYxSTAxSTXySAXyTYA_STAYTXS_SHSYSHYXSTAXSHXYSHAY"
    "LDY#LDA(LDX#LAX(LDYzLDAzLDXzLAXzTAY_LDA#TAX_LXA#LDYaLDAaLDXaLAXa"
    "BCSrLDA)JAM_LAX)LDYxLDAxLDXyLAXyCLV_LDAYTSX_LASYLDYXLDAXLDXYLAXY"
    "CPY#CMP(NOP#DCP(CPYzCMPzDECzDCPzINY_CMP#DEX_SBX#CPYaCMPaDECaDCPa"
    "BNErCMP)JAM_DCP)NOPxCMPxDECxDCPxCLD_CMPYNOP_DCPYNOPXCMPXDECXDCPX"
    "CPX#SBC(NOP#ISB(CPXzSBCzINCzISBzINX_SBC#NOP_SBC#CPXaSBCaINCaISBa"
    "BEQrSBC)JAM_ISB)NOPxSBCxINCxISBxSED_SBCYNOP_ISBYNOPXSBCXINCXISBX";

static const char *op_at(unsigned op) { return ops + op * 4; }

unsigned dis_length(uint8_t op)
{
    switch (op_at(op)[3]) {
    case '_': case 'A': return 1;
    case 'a': case 'X': case 'Y': case 'i': return 3;
    default: return 2;
    }
}

bool dis_undocumented(uint8_t op)
{
    const char *o = op_at(op);
    if ((op & 3) == 3 || op == 0x9c || op == 0x9e) return true;
    if (o[0] == 'J' && o[1] == 'A') return true;
    return o[0] == 'N' && op != 0xea;
}

static char *put(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *hex(char *p, unsigned v, int digits)
{
    *p++ = '$';
    while (digits--) *p++ = "0123456789ABCDEF"[v >> (digits * 4) & 15];
    return p;
}

unsigned dis_text(uint16_t pc, const uint8_t b[3], char out[16])
{
    const char *o = op_at(b[0]);
    char *p = out;
    for (int i = 0; i < 3; i++) *p++ = o[i];
    const unsigned w = b[1] | b[2] << 8;
    if (o[3] != '_') *p++ = ' ';
    switch (o[3]) {
    case 'A': *p++ = 'A'; break;
    case '#': *p++ = '#'; p = hex(p, b[1], 2); break;
    case 'z': p = hex(p, b[1], 2); break;
    case 'x': p = put(hex(p, b[1], 2), ",X"); break;
    case 'y': p = put(hex(p, b[1], 2), ",Y"); break;
    case '(': *p++ = '('; p = put(hex(p, b[1], 2), ",X)"); break;
    case ')': *p++ = '('; p = put(hex(p, b[1], 2), "),Y"); break;
    case 'a': p = hex(p, w, 4); break;
    case 'X': p = put(hex(p, w, 4), ",X"); break;
    case 'Y': p = put(hex(p, w, 4), ",Y"); break;
    case 'i': *p++ = '('; p = put(hex(p, w, 4), ")"); break;
    case 'r': p = hex(p, (uint16_t)(pc + 2 + (int8_t)b[1]), 4); break;
    }
    *p = 0;
    return (unsigned)(p - out);
}

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static int digit(char c)
{
    c = up(c);
    if (c >= '0' && c <= '9') return c - '0';
    return c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99;
}

unsigned asm_number(const char **p, uint32_t *v)
{
    const char *s = *p;
    int base = 16;
    if (*s == '$') s++; else if (*s == '%') { base = 2; s++; } else if (*s == '+') { base = 10; s++; }
    unsigned n = 0; uint32_t x = 0;
    for (; digit(*s) < base; s++, n++) {
        if (x > (0xffffffffu - (unsigned)digit(*s)) / (unsigned)base) return 0;
        x = x * (unsigned)base + (unsigned)digit(*s);
    }
    if (!n) return 0;
    *p = s; *v = x;
    if (base != 16) n = x > 0xff ? 4 : 2;
    return n;
}

unsigned asm_line(uint16_t pc, const char *s, uint8_t b[3], const char **why)
{
    static const char alias[][7] = { "ISCISB", "INSISB", "ALRASR", "AXSSBX", "XAAANE", "KILJAM", "HLTJAM", "TASSHS",
                                     "AHXSHA", "LARLAS", "DCMDCP", "LSESRE", "ASOSLO" };
    char name[3], form[8];
    unsigned n = 0, digits = 0;
    uint32_t v = 0;
    while (*s == ' ' || *s == '*') s++;            /* * marks the undocumented ones */
    for (int i = 0; i < 3; i++) {
        name[i] = up(*s);
        if (name[i] < 'A' || name[i] > 'Z') { *why = "This is not an instruction."; return 0; }
        s++;
    }
    if (*s && *s != ' ' && *s != '#' && *s != '$' && *s != '(' && *s != '%' && *s != '+') { *why = "This is not an instruction."; return 0; }
    for (unsigned i = 0; i < sizeof alias / sizeof alias[0]; i++)
        if (alias[i][0] == name[0] && alias[i][1] == name[1] && alias[i][2] == name[2])
            { name[0] = alias[i][3]; name[1] = alias[i][4]; name[2] = alias[i][5]; break; }
    /* The operand with its number taken out: "", "A", "#n", "n", "n,X", "(n,X)" ... */
    while (*s) {
        if (*s == ' ') { s++; continue; }
        if (n + 1 >= sizeof form) { *why = "The address is wrong."; return 0; }
        const char c = up(*s);
        if (!digits && (digit(c) < 16 || c == '$' || c == '%' || c == '+')) {
            const char *q = s + 1;
            while (*q == ' ') q++;
            if (c == 'A' && !*q && !n) { form[n++] = 'A'; s++; continue; }
            digits = asm_number(&s, &v);
            if (!digits || v > 0xffff) { *why = "The number is wrong."; return 0; }
            form[n++] = 'n';
            continue;
        }
        form[n++] = c; s++;
    }
    form[n] = 0;
    static const struct { char form[7]; char zp, abs; } forms[] = {
        { "", '_', 0 }, { "A", 'A', 0 }, { "#n", '#', 0 }, { "n", 'z', 'a' }, { "n,X", 'x', 'X' }, { "n,Y", 'y', 'Y' },
        { "(n,X)", '(', 0 }, { "(n),Y", ')', 0 }, { "(n)", 0, 'i' },
    };
    int f = -1;
    for (unsigned i = 0; i < sizeof forms / sizeof forms[0] && f < 0; i++) {
        unsigned k = 0; while (form[k] && form[k] == forms[i].form[k]) k++;
        if (form[k] == forms[i].form[k]) f = (int)i;
    }
    if (f < 0) { *why = "The address is wrong."; return 0; }
    /* Which of its opcodes: the short form for one or two digits. */
    int hit[3] = { -1, -1, -1 };                   /* zero page or only form, absolute, branch */
    bool known = false;
    for (int pass = 0; pass < 2; pass++)
        for (unsigned op = 0; op < 256; op++) {
            const char *o = op_at(op);
            if (o[0] != name[0] || o[1] != name[1] || o[2] != name[2]) continue;
            known = true;
            if (dis_undocumented((uint8_t)op) != (pass == 1)) continue;
            const char m = o[3];
            const int k = forms[f].zp && m == forms[f].zp ? 0 : forms[f].abs && m == forms[f].abs ? 1 : m == 'r' && forms[f].zp == 'z' ? 2
                        : m == 'A' && f == 0 ? 0 : -1;       /* ASL alone is ASL A */
            if (k >= 0 && hit[k] < 0) hit[k] = (int)op;
        }
    if (!known) { *why = "This is not an instruction."; return 0; }
    if (hit[2] >= 0) {
        const int d = (int16_t)(uint16_t)(v - pc - 2);
        if (d < -128 || d > 127) { *why = "The branch is too far."; return 0; }
        b[0] = (uint8_t)hit[2]; b[1] = (uint8_t)d; b[2] = 0;
        return 2;
    }
    const bool is_short = v < 0x100;
    int op = -1;
    if (hit[0] >= 0 && is_short && (digits <= 2 || hit[1] < 0)) op = hit[0];
    else if (hit[1] >= 0) op = hit[1];
    if (op < 0) { *why = hit[0] >= 0 ? "The number is too large." : "This instruction has no such address."; return 0; }
    b[0] = (uint8_t)op; b[1] = (uint8_t)v; b[2] = (uint8_t)(v >> 8);
    const unsigned len = dis_length((uint8_t)op);
    for (unsigned i = len; i < 3; i++) b[i] = 0;
    return len;
}
