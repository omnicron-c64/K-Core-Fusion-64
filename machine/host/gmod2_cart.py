#!/usr/bin/env python3
"""Makes a GMod2 test cartridge: python gmod2_cart.py OUT.crt
It tests bank switching, the EEPROM (and counts its starts there) and the
flash commands, and prints OK or BAD for each."""
import struct, sys

class Asm:
    ops = dict(zip('lda# ldx# ldy# ora# and# cmp# cpx# cpy# lda ldx ldy sta stx sty inc dec asl rol cmp jmp jsr'.split(),
                   (0xa9,0xa2,0xa0,0x09,0x29,0xc9,0xe0,0xc0,0xad,0xae,0xac,0x8d,0x8e,0x8c,0xee,0xce,0x0e,0x2e,0xcd,0x4c,0x20)))
    one = dict(sei=0x78, cli=0x58, cld=0xd8, txs=0x9a, tax=0xaa, tay=0xa8, txa=0x8a, tya=0x98, inx=0xe8, iny=0xc8, dex=0xca,
               dey=0x88, rts=0x60, pha=0x48, pla=0x68, asl=0x0a, clc=0x18, sec=0x38, nop=0xea)
    rel = dict(bne=0xd0, beq=0xf0, bcc=0x90, bcs=0xb0, bpl=0x10, bmi=0x30)
    def __init__(s, org): s.org, s.b, s.lab, s.fix = org, bytearray(), {}, []
    def __call__(s, *lines):
        for l in lines:
            if l.endswith(':'): s.lab[l[:-1]] = s.org + len(s.b); continue
            p = l.split(None, 1)
            if len(p) == 1: s.b.append(s.one[p[0]]); continue
            m, a = p
            if m in s.rel: s.b.append(s.rel[m]); s.fix.append((len(s.b), 'r', a)); s.b.append(0); continue
            if m == '.t': s.b += a.replace('|', '\r').encode() + b'\0'; continue
            if m == '.b': s.b += bytes(int(x, 16) for x in a.split()); continue
            if a[0] == '#':
                s.b.append(s.ops[m + '#']); a = a[1:]
                if a[0] in '<>': s.fix.append((len(s.b), a[0], a[1:])); s.b.append(0)
                else: s.b.append(int(a[1:], 16))
                continue
            x = a.endswith(',x'); a = a[:-2] if x else a
            s.b.append({'lda': 0xbd, 'sta': 0x9d}[m] if x else s.ops[m])
            s.fix.append((len(s.b), 'w', a)); s.b += b'\0\0'
    def done(s):
        for at, k, a in s.fix:
            v = int(a[1:], 16) if a[0] == '$' else s.lab[a]
            if k == 'w': s.b[at:at + 2] = struct.pack('<H', v)
            elif k == 'r':
                d = v - (s.org + at + 1); assert -128 <= d < 128, a; s.b[at] = d & 255
            else: s.b[at] = v & 255 if k == '<' else v >> 8
        return bytes(s.b)

def program():
    p = Asm(0xc000)
    def say(l): p('lda #<' + l, 'ldy #>' + l, 'jsr $ab1e')
    def result(): p('jsr result')
    def flash(n, bank, a, v): p('lda #$%02x' % (0xc0 | bank), 'sta $de00', 'lda #$%02x' % v, 'sta $%04x' % a)
    def command(v): flash(0, 2, 0xf555, 0xaa); flash(0, 1, 0xeaaa, 0x55); flash(0, 2, 0xf555, v)
    def off(): p('lda #$00', 'sta $de00')
    p('sei'); say('t_title')
    # banks: the last byte of each is its number
    say('t_banks')
    p('lda #$00', 'sta bad', 'ldx #$01', 'bk:', 'stx $de00', 'cpx $9fff' if False else 'txa', 'cmp $9fff', 'beq bk1', 'inc bad', 'bk1:', 'inx', 'cpx #$40', 'bne bk')
    off(); result()
    # EEPROM: starts so far in word 0 (empty: FFFF)
    p('ldx #$00', 'jsr ee_get', 'inc lo', 'bne n1', 'inc hi', 'n1:', 'lda lo', 'sta runs', 'lda hi', 'sta runs2', 'jsr ee_on', 'ldx #$00', 'jsr ee_put')
    say('t_ee')
    p('lda #$00', 'sta bad', 'ldx #$10', 'w1:', 'stx hi', 'txa', 'asl', 'sta lo', 'jsr ee_put', 'inx', 'cpx #$30', 'bne w1',
      'ldx #$10', 'r1:', 'jsr ee_get', 'txa', 'cmp hi', 'bne rb', 'asl', 'cmp lo', 'beq r2', 'rb:', 'inc bad', 'r2:', 'inx', 'cpx #$30', 'bne r1',
      'ldx #$00', 'jsr ee_get', 'lda lo', 'cmp runs', 'beq r3', 'inc bad', 'r3:'); result()
    say('t_lock')            # writes locked: nothing may change
    p('lda #$00', 'sta bad', 'jsr ee_off', 'lda #$12', 'sta hi', 'sta lo', 'ldx #$20', 'jsr ee_put0', 'jsr ee_get', 'lda hi', 'cmp #$20', 'beq l1', 'inc bad', 'l1:'); result()
    say('t_id'); p('lda #$00', 'sta bad'); command(0x90)
    p('lda #$00', 'sta $de00', 'lda $8000', 'cmp #$01', 'beq i1', 'inc bad', 'i1:', 'lda $8001', 'cmp #$a4', 'beq i2', 'inc bad', 'i2:'); flash(0, 0, 0xe000, 0xf0); off()
    p('lda $8004', 'cmp #$c3', 'beq i3', 'inc bad', 'i3:'); result()
    say('t_prog'); p('lda #$00', 'sta bad'); command(0xa0); flash(0, 62, 0xe010, 0x5a)
    p('lda #$3e', 'sta $de00', 'lda $8010', 'cmp #$5a', 'beq p1', 'inc bad', 'p1:'); off(); result()
    say('t_erase'); p('lda #$00', 'sta bad'); command(0x80); flash(0, 2, 0xf555, 0xaa); flash(0, 1, 0xeaaa, 0x55); flash(0, 62, 0xe000, 0x30)
    p('lda #$3e', 'sta $de00', 'e1:', 'lda $8010', 'sta tmp', 'lda $8010', 'cmp tmp', 'bne e1', 'cmp #$ff', 'beq e2', 'inc bad', 'e2:',
      'lda $9fff', 'cmp #$ff', 'beq e3', 'inc bad', 'e3:', 'lda #$37', 'sta $de00', 'lda $9fff', 'cmp #$37', 'beq e4', 'inc bad', 'e4:')
    p('ldx #$38', 'g1:'); command(0xa0)                # put the bank numbers back
    p('txa', 'ora #$c0', 'sta $de00', 'stx $ffff', 'inx', 'cpx #$40', 'bne g1'); off(); result()
    say('t_ram')             # flash mode: writes from $8000 up do not reach the RAM
    p('lda #$00', 'sta bad', 'lda #$11', 'sta $9000', 'sta $a000', 'sta $cf00', 'lda #$c0', 'sta $de00', 'lda #$22', 'sta $9000', 'sta $a000', 'sta $cf00',
      'lda #$40', 'sta $de00', 'lda #$11', 'cmp $9000', 'beq m1', 'inc bad', 'm1:', 'cmp $cf00', 'beq m2', 'inc bad', 'm2:',
      '.b a2 36 86 01', 'cmp $a000', 'beq m3', 'inc bad', 'm3:', '.b a2 37 86 01'); off(); result()
    say('t_runs'); p('lda runs2', 'jsr hex', 'lda runs', 'jsr hex')
    say('t_done'); p('cli', 'end:', 'jmp end')
    p('result:', 'lda bad', 'bne res1', 'lda #<t_ok', 'ldy #>t_ok', 'jmp $ab1e', 'res1:', 'lda #<t_bad', 'ldy #>t_bad', 'jmp $ab1e')
    p('hex:', 'pha', '.b 4a 4a 4a 4a', 'jsr nib', 'pla', 'and #$0f', 'nib:', 'ora #$30', 'cmp #$3a', 'bcc nib1', '.b 69 06', 'nib1:', 'jmp $ffd2')
    # EEPROM: word X in hi/lo
    p('bit:', 'lda #$40', 'bcc bit1', 'ora #$10', 'bit1:', 'sta $de00', 'ora #$20', 'sta $de00', 'and #$df', 'sta $de00', 'rts')
    p('bits:', 'sta tmp', 'bits1:', 'asl tmp', 'jsr bit', 'dey', 'bne bits1', 'rts')
    p('sel:', 'lda #$00', 'sta $de00', 'lda #$40', 'sta $de00', 'rts')
    p('ee_on:', 'jsr sel', 'lda #$98', 'ldy #$08', 'jsr bits', 'lda #$00', 'ldy #$05', 'jsr bits', 'jmp ee_end')
    p('ee_off:', 'jsr sel', 'lda #$80', 'ldy #$08', 'jsr bits', 'lda #$00', 'ldy #$05', 'jsr bits', 'ee_end:', 'lda #$00', 'sta $de00', 'rts')
    p('ee_get:', 'jsr sel', 'lda #$c0', 'ldy #$05', 'jsr bits', 'txa', 'ldy #$08', 'jsr bits', 'ldy #$10',
      'get1:', 'lda #$60', 'sta $de00', 'lda $de00', 'asl', 'rol lo', 'rol hi', 'lda #$40', 'sta $de00', 'dey', 'bne get1', 'jmp ee_end')
    p('ee_send:', 'jsr sel', 'lda #$a0', 'ldy #$05', 'jsr bits', 'txa', 'ldy #$08', 'jsr bits', 'lda hi', 'ldy #$08', 'jsr bits', 'lda lo', 'ldy #$08', 'jsr bits', 'jmp ee_end')
    p('ee_put:', 'jsr ee_send', 'jsr sel', 'put1:', 'lda $de00', 'bpl put1', 'jmp ee_end', 'ee_put0:', 'jsr ee_send', 'jmp ee_end')
    p('t_title:', '.t |GMOD2 TEST||', 't_banks:', '.t BANKS         ', 't_ee:', '.t EEPROM        ', 't_lock:', '.t EEPROM LOCK   ',
      't_id:', '.t FLASH ID      ', 't_prog:', '.t FLASH PROGRAM ', 't_erase:', '.t FLASH ERASE   ', 't_ram:', '.t RAM UNTOUCHED ', 't_runs:', '.t |STARTS SAVED: ', 't_done:', '.t ||DONE|',
      't_ok:', '.t OK|', 't_bad:', '.t BAD|')
    p('bad:', '.b 0', 'tmp:', '.b 0', 'hi:', '.b 0', 'lo:', '.b 0', 'runs:', '.b 0', 'runs2:', '.b 0')
    return p.done()

def main():
    code = program(); assert len(code) < 0x800, len(code)
    b = Asm(0x8000)
    b('.b 09 80 09 80 c3 c2 cd 38 30', 'sei', 'cld', 'ldx #$ff', 'txs', 'jsr $fda3', 'jsr $fd50', 'jsr $fd15', 'jsr $ff5b', 'jsr $e453', 'jsr $e3bf', 'ldx #$00', 'c:')
    for i in range(8): b('lda $%04x,x' % (0x8100 + i * 256), 'sta $%04x,x' % (0xc000 + i * 256))
    b('inx', 'bne c', 'jmp $c000')
    first = b.done(); assert len(first) <= 0x100
    banks = [bytearray(b'\xff' * 8192) for _ in range(64)]
    banks[0][:len(first)] = first; banks[0][0x100:0x100 + len(code)] = code
    for i in range(64): banks[i][0x1fff] = i
    out = b'C64 CARTRIDGE   ' + struct.pack('>IHHBB6x', 0x40, 0x0100, 60, 0, 1) + b'GMOD2 TEST'.ljust(32, b'\0')
    for i, d in enumerate(banks): out += b'CHIP' + struct.pack('>IHHHH', 0x2010, 2, i, 0x8000, 0x2000) + d
    open(sys.argv[1], 'wb').write(out)
main()
