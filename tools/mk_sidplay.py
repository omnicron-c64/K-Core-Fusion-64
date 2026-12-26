#!/usr/bin/env python3
"""Assemble machine/sidplay.asm into machine/sidplay.h (code for page 0 and the
places that need the page added). Only knows what that file uses."""
import re, sys, pathlib
OPS = {  # implied/accumulator, #, absolute, absolute,x, relative
 'cld':(0xd8,), 'cli':(0x58,), 'sei':(0x78,), 'txs':(0x9a,), 'dex':(0xca,), 'dey':(0x88,), 'inx':(0xe8,), 'tax':(0xaa,), 'tay':(0xa8,), 'txa':(0x8a,), 'rts':(0x60,), 'lsr':(0x4a,)}
IMM = {'ldx':0xa2,'ldy':0xa0,'lda':0xa9,'and':0x29,'cpx':0xe0}
ABS = {'jmp':0x4c,'jsr':0x20,'lda':0xad,'sta':0x8d,'ldx':0xae,'stx':0x8e,'ora':0x0d,'cpx':0xec}
ABX = {'sta':0x9d}
ZP = {'lda':0xa5,'sta':0x85}
REL = {'bne':0xd0,'beq':0xf0,'bcc':0x90,'bcs':0xb0,'bpl':0x10}
here = pathlib.Path(__file__).resolve().parent.parent / 'machine'
lines = []
for raw in (here/'sidplay.asm').read_text().splitlines():
    t = raw.split(';')[0].rstrip()
    if not t: continue
    m = re.match(r'(\w+)?\s*(\S+)?\s*(.*)$', t)
    lines.append((m[1], m[2], m[3].strip()))
labels, out, rel = {}, bytearray(), []
def val(s):
    m = re.match(r'(\$[0-9a-f]+|\w+)(\+\d+)?$', s); a = m[1]
    if a[0] == '$': v, r = int(a[1:], 16), False
    elif a.isdigit(): v, r = int(a), False
    else: v, r = labels.get(a, 0), True
    return v + int(m[2] or 0), r
for final in (0, 1):
    out.clear(); rel.clear()
    for lab, op, arg in lines:
        if lab:
            assert final == 0 or labels[lab] == len(out), lab
            labels[lab] = len(out)
        if not op: continue
        if op == '.byte': out.append(val(arg)[0])
        elif op == '.word': out += val(arg)[0].to_bytes(2, 'little')
        elif op in REL:
            d = val(arg)[0] - len(out) - 2; assert not final or -128 <= d < 128, arg
            out += bytes((REL[op], d & 255))
        elif arg in ('', 'a'): out.append(OPS[op][0])
        elif arg[0] == '#': out += bytes((IMM[op], val(arg[1:])[0]))
        else:
            x = arg.endswith(',x'); v, r = val(arg[:-2] if x else arg)
            if not r and v < 256 and not x: out += bytes((ZP[op], v)); continue
            out.append((ABX if x else ABS)[op]); out += v.to_bytes(2, 'little')
            if r: rel.append(len(out) - 1)
names = ('song','songs','request','flags','binit','bplay','vd018','vdd00','vd011','timer','held','sid2','sid3','cint','init','play')
h = '/* Made by tools/mk_sidplay.py from sidplay.asm: do not edit. */\n#include <stdint.h>\nstatic const uint8_t sp_code[%d] = {' % len(out)
for i, b in enumerate(out): h += ('\n    ' if i % 16 == 0 else ' ') + '0x%02x,' % b
h += '\n};\nstatic const uint16_t sp_reloc[%d] = {' % len(rel)
for i, b in enumerate(rel): h += ('\n    ' if i % 16 == 0 else ' ') + '%d,' % b
h += '\n};\nenum {\n' + ''.join('    SP_%s = %d,\n' % (n.upper(), labels[n]) for n in names) + '};\n'
(here/'sidplay.h').write_text(h, newline='\n'); print(len(out), 'bytes,', len(rel), 'relocations')
