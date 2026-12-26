#!/usr/bin/env python3
"""Types every character on the emulated USB keyboard into BASIC and lets the
C64's own KERNAL decode it. usbkeys_test.py HOST_EXE ROM_DIR"""
import os, subprocess, sys, tempfile
base = 'abcdefghijklmnopqrstuvwxyz1234567890'
us = {c: (0, 4 + i) for i, c in enumerate(base)}
us.update({'!': (2, 0x1e), '@': (2, 0x1f), '#': (2, 0x20), '$': (2, 0x21), '%': (2, 0x22), '^': (2, 0x23), '&': (2, 0x24),
           '*': (2, 0x25), '(': (2, 0x26), ')': (2, 0x27), '-': (0, 0x2d), '=': (0, 0x2e), '+': (2, 0x2e), '[': (0, 0x2f), ']': (0, 0x30),
           '\\': (0, 0x31), ';': (0, 0x33), ':': (2, 0x33), "'": (0, 0x34), '"': (2, 0x34), '`': (0, 0x35), ',': (0, 0x36), '<': (2, 0x36),
           '.': (0, 0x37), '>': (2, 0x37), '/': (0, 0x38), '?': (2, 0x38), ' ': (0, 0x2c), '\n': (0, 0x28), '~': (2, 0x35), '_': (2, 0x2d)})
pet = {'^': 94, '\\': 92, '`': 95, '~': 222, '_': 164}
want = [c for c in us if c != '\n'] + ['PAD' + c for c in '0123456789./*-+'] + ['UP', 'DOWN', 'LEFT', 'RIGHT', 'HOME', 'CLR', 'DEL', 'BS', 'INS'] + ['F%d' % i for i in range(1, 9)]
special = {'UP': (0x52, 145), 'DOWN': (0x51, 17), 'LEFT': (0x50, 157), 'RIGHT': (0x4f, 29), 'HOME': (0x4a, 19), 'CLR': (0x4d, 147), 'DEL': (0x4c, 20), 'BS': (0x2a, 20), 'INS': (0x49, 148)}
special.update({'F%d' % i: (0x39 + i, (133 + (i - 1) // 2) if i & 1 else (137 + (i - 2) // 2)) for i in range(1, 9)})
pad = dict(zip('/*-+', range(0x54, 0x58))); pad.update({c: 0x59 + i for i, c in enumerate('1234567890.')})
def code(k):
    if k.startswith('PAD'): return (0, pad[k[3:]], ord(k[3:]))
    if k in special: return (0,) + (special[k][0], special[k][1])
    m, u = us[k]; return (m, u, pet.get(k, ord(k.upper())))
def main():
    exe, roms = map(os.path.abspath, sys.argv[1:3])
    lines, f = [], 150
    def rep(m, k, n): nonlocal f; lines.append('%d k %02x%02x0000000000' % (f, m, k)); f += n
    def tap(m, u, early):
        if m: rep(m, 0, 3)
        rep(m, u, 3)
        if m and early: rep(0, u, 3)       # SHIFT up before the key
        rep(0, 0, 4)
    # Stores what GET returns at $C000 on.
    for c in '1a=49152\n2getb$:ifb$=""then2\n3pokea,asc(b$):a=a+1:goto2\nrun\n': tap(*us[c], False)
    f += 30
    seq = want + [k for k in want if code(k)[0]]
    for i, k in enumerate(seq): m, u, _ = code(k); tap(m, u, i >= len(want)); f += 6
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, 'k'); open(p, 'w').write('\n'.join(lines) + '\n')
        out = subprocess.run([exe, roms, str(f + 60), os.path.join(d, 'o.ppm'), '--usb', p, '--dump', 'C000', '%x' % (len(seq) + 4)], capture_output=True, text=True).stdout
    got = [int(x, 16) for l in out.splitlines() if l[:3] == 'C00' or l[:2] == 'C0' and l[4:5] == ':' for x in l[5:].split()]
    bad = [(k, code(k)[2], g) for k, g in zip(seq, got) if code(k)[2] != g]
    print('%d keys, %d WRONG' % (len(seq), len(bad)), bad[:12])
    if len(got) < len(seq): print('too little output:', out[-400:])
    return bool(bad) or len(got) < len(seq)
sys.exit(main())
