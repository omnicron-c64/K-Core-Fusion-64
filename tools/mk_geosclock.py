#!/usr/bin/env python3
"""The GEOS clock program (geos/clock.s).

  mk_geosclock.py build CA65 LD65      clock.s -> geos/clock.bin
  mk_geosclock.py disk OUT.d64         a new GEOS disk with only this program
  mk_geosclock.py add IN OUT           a copy of a GEOS disk (.d64, .d81) with it
"""
import sys, subprocess, tempfile, pathlib
HERE = pathlib.Path(__file__).resolve().parent.parent / 'geos'
NAME, DATE = b'K-CORE CLOCK', (26, 12, 24, 12, 0)
ICON = """
########################
#......................#
#.......########.......#
#.....##........##.....#
#....#.....##.....#....#
#...#......##......#...#
#..#.......##.......#..#
#..#.......##.......#..#
#.#........##........#.#
#.#........##........#.#
#.#........########..#.#
#.#........########..#.#
#.#..................#.#
#..#................#..#
#..#................#..#
#...#..............#...#
#....#............#....#
#.....##........##.....#
#.......########.......#
#......................#
########################""".split()

def build(ca65, ld65):
    with tempfile.TemporaryDirectory() as t:
        t = pathlib.Path(t)
        (t/'c.cfg').write_text('MEMORY { M: start=$0400, size=$0400, file=%O; } SEGMENTS { CODE: load=M, type=rw; }')
        subprocess.run([ca65, str(HERE/'clock.s'), '-o', str(t/'c.o')], check=True)
        subprocess.run([ld65, '-C', str(t/'c.cfg'), str(t/'c.o'), '-o', str(HERE/'clock.bin')], check=True)
    print((HERE/'clock.bin').stat().st_size, 'bytes')

class Disk:
    def __init__(self, data):
        self.d = bytearray(data)
        if len(data) not in (174848, 819200): sys.exit('not a .d64 or .d81 image')
        self.big = len(data) == 819200
        self.dir = 40 if self.big else 18
        self.tracks = 80 if self.big else 35
    def spt(self, t): return 40 if self.big else 21 if t < 18 else 19 if t < 25 else 18 if t < 31 else 17
    def off(self, t, s): return (sum(self.spt(x) for x in range(1, t)) + s) * 256
    def get(self, t, s): return self.d[self.off(t, s):self.off(t, s) + 256]
    def put(self, t, s, b): self.d[self.off(t, s):self.off(t, s) + 256] = bytes(b).ljust(256, b'\0')
    def bam(self, t):                       # where the free count of a track is
        if self.big: return self.off(40, 1 if t <= 40 else 2) + 16 + ((t - 1) % 40) * 6
        return self.off(18, 0) + 4 * t
    def is_free(self, t, s): return self.d[self.bam(t) + 1 + s // 8] >> (s % 8) & 1
    def take(self, t, s):
        assert self.is_free(t, s); a = self.bam(t); self.d[a] -= 1; self.d[a + 1 + s // 8] &= ~(1 << s % 8)
    def alloc(self, tracks=None):
        near = sorted((t for t in range(1, self.tracks + 1) if t != self.dir), key=lambda t: abs(t - self.dir))
        for t in tracks or near:
            for s in range(self.spt(t)):
                if self.is_free(t, s): self.take(t, s); return t, s
        sys.exit('the disk is full')
    def slot(self):
        t, s = (40, 3) if self.big else (18, 1)
        found = None
        while t:
            a = self.off(t, s)
            for i in range(8):
                e = a + 32 * i + 2
                if self.d[e] and bytes(self.d[e + 3:e + 19]).rstrip(b'\xa0') == NAME: sys.exit('the program is on this disk already')
                if not self.d[e] and found is None: found = e
            last = a; t, s = self.d[a], self.d[a + 1]
        if found is None:
            n = self.alloc([self.dir]); self.put(*n, b'\0\xff'); self.d[last:last + 2] = bytes(n); found = self.off(*n) + 2
        return found
    def add(self):
        if self.d[self.off(self.dir, 0) + 0xad:][:11] != b'GEOS format': sys.exit('not a GEOS disk')
        code = (HERE/'clock.bin').read_bytes(); e = self.slot(); parts = [code[i:i + 254] for i in range(0, len(code), 254)]
        where = [self.alloc() for _ in parts]; info = self.alloc()
        for i, p in enumerate(parts):
            link = bytes(where[i + 1]) if i + 1 < len(parts) else bytes((0, len(p) + 1))
            self.put(*where[i], link + p)
        assert len(ICON) == 21 and all(len(r) == 24 for r in ICON)
        h = bytearray(256); h[0:5] = b'\0\xff\3\x15\xbf'
        for y, r in enumerate(ICON): h[5 + 3 * y:8 + 3 * y] = int(r.replace('#', '1').replace('.', '0'), 2).to_bytes(3, 'big')
        h[68:71] = bytes((0x83, 14, 0)); end = 0x0400 + len(code)
        h[71:77] = b'\0\4' + end.to_bytes(2, 'little') + b'\0\4'
        h[77:97] = b'KCoreClock  V1.0'.ljust(20, b'\0'); h[97:117] = b'K-Core Fusion 64'.ljust(20, b'\0')
        h[160:256] = b'Sets the GEOS clock from the network time when GEOS starts.'.ljust(96, b'\0')
        self.put(*info, h)
        self.d[e:e + 30] = bytes((0x83,)) + bytes(where[0]) + NAME.ljust(16, b'\xa0') + bytes(info) + bytes((0, 14)) + bytes(DATE) + (len(parts) + 1).to_bytes(2, 'little')

def blank():
    k = Disk(bytes(174848)); a = k.off(18, 0); k.d[a:a + 4] = b'\x12\x01A\0'
    for t in range(1, 36): k.d[k.bam(t):k.bam(t) + 4] = bytes((k.spt(t),)) + ((1 << k.spt(t)) - 1).to_bytes(3, 'little')
    k.d[a + 0x90:a + 0xab] = b'K-CORE CLOCK'.ljust(16, b'\xa0') + b'\xa0\xa0KC\xa02A' + b'\xa0' * 4
    k.take(18, 0); k.take(18, 1); k.put(18, 1, b'\0\xff')
    k.take(19, 0); k.put(19, 0, b'\0\xff')          # the border
    k.d[a + 0xab:a + 0xbd] = b'\x13\0GEOS format V1.0'
    return k

if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == 'build': build(*a[1:])
    elif len(a) == 2 and a[0] == 'disk': k = blank(); k.add(); pathlib.Path(a[1]).write_bytes(k.d)
    elif len(a) == 3 and a[0] == 'add':
        if pathlib.Path(a[1]).resolve() == pathlib.Path(a[2]).resolve(): sys.exit('OUT must be another file')
        k = Disk(pathlib.Path(a[1]).read_bytes()); k.add(); pathlib.Path(a[2]).write_bytes(k.d)
    else: sys.exit(__doc__)
