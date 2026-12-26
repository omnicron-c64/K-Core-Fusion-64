#!/usr/bin/env python3
"""Assemble machine/romcopy.asm into machine/romcopy.h. Only knows what that file uses."""
import re, pathlib
IMP = {'txs':0x9a,'dex':0xca,'inx':0xe8,'iny':0xc8,'pha':0x48,'pla':0x68,'rts':0x60}
IMM = {'ldx':0xa2,'ldy':0xa0,'lda':0xa9,'and':0x29,'cmp':0xc9,'cpx':0xe0,'eor':0x49}
ABS = {'jmp':0x4c,'jsr':0x20,'lda':0xad,'sta':0x8d,'ldx':0xae,'ldy':0xac,'stx':0x8e,'sty':0x8c,'inc':0xee}
ABX = {'lda':0xbd,'cmp':0xdd,'inc':0xfe,'dec':0xde}
ZP = {'lda':0xa5,'sta':0x85,'stx':0x86,'sty':0x84,'inc':0xe6}
IZY = {'lda':0xb1,'sta':0x91,'cmp':0xd1}
REL = {'bne':0xd0,'beq':0xf0,'bcc':0x90,'bcs':0xb0,'bpl':0x10}
here = pathlib.Path(__file__).resolve().parent.parent / 'machine'
labels, org = {}, 0
def val(s):
    if s[0] == '<': return val(s[1:]) & 255
    if s[0] == '>': return val(s[1:]) >> 8
    return int(s[1:], 16) if s[0] == '$' else int(s) if s.isdigit() else labels.get(s, 0x1000)
def items(s): return re.findall(r'"[^"]*"|[^,\s]+', s)
for final in (0, 1):
    out = bytearray()
    for raw in (here/'romcopy.asm').read_text().splitlines():
        t = raw.split(';')[0].rstrip()
        if not t: continue
        lab, op, arg = re.match(r'(\w+)?\s*(\S+)?\s*(.*)$', t).groups()
        if lab:
            assert (labels.get(lab) == org + len(out)) if final else lab not in labels, lab
            labels[lab] = org + len(out)
        if final and op in {**ABS, **ABX, **REL, **IMM} and arg:
            for name in re.findall(r'(?<![$\w])[a-z]\w+', arg): assert name in labels, name
        if not op: continue
        if op == '.org': org = val(arg)
        elif op == '.fill': out += bytes(val(arg))
        elif op in ('.byte', '.text'):
            for i in items(arg): out += i[1:-1].encode() if i[0] == '"' else bytes((val(i),))
        elif op in REL:
            d = val(arg) - (org + len(out)) - 2; assert not final or -128 <= d < 128, (lab, arg, d)
            out += bytes((REL[op], d & 255))
        elif not arg: out.append(IMP[op])
        elif arg[0] == '#': out += bytes((IMM[op], val(arg[1:]) & 255))
        elif arg[0] == '(': out += bytes((IZY[op], val(arg[1:arg.index(')')])))
        elif arg.endswith(',x'): out.append(ABX[op]); out += val(arg[:-2]).to_bytes(2, 'little')
        elif val(arg) < 256 and op in ZP: out += bytes((ZP[op], val(arg)))
        else: out.append(ABS[op]); out += val(arg).to_bytes(2, 'little')
assert org + len(out) < 0x2000
h = '/* Made by tools/mk_romcopy.py from romcopy.asm: do not edit. */\n#include <stdint.h>\nstatic const uint8_t rc_prg[%d] = {' % (len(out) + 2)
for i, b in enumerate(org.to_bytes(2, 'little') + out): h += ('\n    ' if i % 16 == 0 else ' ') + '0x%02x,' % b
h += '\n};\nenum {\n' + ''.join('    RC_%s = 0x%04x,\n' % (n.upper(), labels[n]) for n in ('magic','dev','request','answer','first','differ','key','text')) + '    RC_TEXT_MAX = 400, RC_DATA = 0x2000\n};\n'
(here/'romcopy.h').write_text(h, newline='\n'); print(len(out), 'bytes, ends at %04X' % (org + len(out)))
