"""Compare VICE's VIC-II 'screenshot' tests with their reference pictures.

usage: run_vice_pics.py pc <host exe> <outdir> [--jobs n] [--only text]
       run_vice_pics.py frames <dir from frame_ab.py capture>

Reads Dev/vice-testprogs/x64sc-testlist.txt (PAL tests only). References are
384x272 pictures: <dir>/references/<prg>.png, or <prg>-8565.png for tests
marked vicii-new. Colours are compared as palette numbers 0-15.
Uses KERNAL 901227-03 (kernal.rom), as the references do: -02 clears the colour
RAM to the background colour, which hides text that a test only pokes.
"""
import concurrent.futures, os, subprocess, sys
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_vice_tests import ROOT, TP, ROMS

PEPTO = ['000000', 'ffffff', '68372b', '70a4b2', '6f3d86', '588d43', '352879', 'b8c76f',
         '6f4f25', '433900', '9a6759', '444444', '6c6c6c', '9ad284', '6c5eb5', '959595']
REF = {tuple(bytes.fromhex(c)): i for i, c in enumerate(PEPTO)}

def tests():
    seen = set()
    for line in open(os.path.join(TP, 'x64sc-testlist.txt')):
        f = line.strip().split(',')
        if len(f) < 4 or not f[0].startswith('../VICII') or f[2] != 'screenshot':
            continue
        opts = f[4:]
        if any(o.startswith(('vicii-ntsc', 'mount')) for o in opts):
            continue
        yield f[0][3:].strip('/'), f[1], int(f[3]), opts

def reference(d, prg, opts):
    """All reference pictures for this chip type: name -> 272 rows of palette numbers."""
    out = {}
    for suffix in (['-8565', ''] if 'vicii-new' in opts else ['', '-8565']):
        p = os.path.join(TP, *d.split('/'), 'references', prg + suffix + '.png')
        if os.path.exists(p):
            im = Image.open(p).convert('RGB')
            if im.size != (384, 272):
                continue
            px = list(im.getdata())
            if all(c in REF for c in set(px)):
                out[suffix or 'plain'] = [REF[c] for c in px]
    return out

def differ(a, b):
    n = sum(x != y for x, y in zip(a, b))
    if not n:
        return '0'
    bad = [i for i, (x, y) in enumerate(zip(a, b)) if x != y]
    xs, ys = [i % 384 for i in bad], [i // 384 for i in bad]
    return '%d px, x %d-%d, y %d-%d' % (n, min(xs), max(xs), min(ys), max(ys))

def judge(px, d, prg, opts):
    refs = reference(d, prg, opts)
    if not refs:
        return 'NOREF', ''
    res = {k: differ(px, v) for k, v in refs.items()}
    want = next(iter(refs))
    st = 'PASS' if res[want] == '0' else 'OTHER' if '0' in res.values() else 'FAIL'
    return st, '; '.join('%s: %s' % kv for kv in res.items())

def pc(t):
    d, prg, cycles, opts = t
    name = (d + '/' + prg).replace('/', '_') + ('.new' if 'vicii-new' in opts else '')
    ppm = os.path.join(OUTDIR, name + '.ppm')
    subprocess.run([EXE, ROMS, str(cycles // 19656 + 150), ppm, '--prg', os.path.join(TP, *d.split('/'), prg), '--type', 'RUN|', '--keep-going', '--kernal', os.path.join(ROMS, 'kernal.rom')],
                   capture_output=True, timeout=600)
    im = Image.open(ppm).resize((768, 272), Image.NEAREST).resize((384, 272), Image.NEAREST)
    px = list(im.getdata())
    odd = set(px) - set(PAL)
    if odd:
        return 'ERROR', d + '/' + prg, 'unknown colours %s' % odd
    return (*judge([PAL[c] for c in px], d, prg, opts)[:1], d + '/' + prg + ' [' + ' '.join(opts) + ']', judge([PAL[c] for c in px], d, prg, opts)[1])

def host_palette():
    """The PC version's 16 colours, from a program that shows them as raster bars."""
    code = bytes([0x78, 0xa9, 0x0b, 0x8d, 0x11, 0xd0,              # SEI, screen off
                  0xad, 0x12, 0xd0, 0x4a, 0x4a, 0x4a, 0x4a, 0x8d, 0x20, 0xd0,   # border = line / 16
                  0x4c, 0x13, 0x08])
    prg = bytes([1, 8, 0x0b, 8, 10, 0, 0x9e]) + b'2061' + bytes([0, 0, 0]) + code
    f = os.path.join(OUTDIR, 'pal.prg'); open(f, 'wb').write(prg)
    ppm = os.path.join(OUTDIR, 'pal.ppm')
    subprocess.run([EXE, ROMS, '260', ppm, '--prg', f, '--type', 'RUN|'], capture_output=True, timeout=60)
    im = Image.open(ppm)
    seq = []
    for y in range(0, 544, 2):
        c = im.getpixel((8, y))
        if not seq or seq[-1][0] != c:
            seq.append([c, 0])
        seq[-1][1] += 1
    return seq

if __name__ == '__main__':
    from collections import Counter
    if sys.argv[1] == 'pc':
        EXE, OUTDIR = os.path.abspath(sys.argv[2]), os.path.abspath(sys.argv[3])
        os.makedirs(OUTDIR, exist_ok=True)
        seq = host_palette()
        # the picture starts at raster line 16: bars 1..15, 0 (lines 256 on), 1
        bars = [c for c, n in seq]
        if len(bars) != 17 or bars[0] != bars[16]:
            sys.exit('cannot read the palette: %s' % seq)
        PAL = {bars[i]: (i + 1) & 15 for i in range(16)}
        todo = list(tests())
        if '--only' in sys.argv:
            todo = [t for t in todo if sys.argv[sys.argv.index('--only') + 1] in t[0] + '/' + t[1]]
        jobs = int(sys.argv[sys.argv.index('--jobs') + 1]) if '--jobs' in sys.argv else 6
        with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
            res = list(ex.map(pc, todo))
    else:
        from frame_tools import from_packed
        res = []
        for d, prg, cycles, opts in tests():
            base = os.path.join(sys.argv[2], (d + '/' + prg).replace('/', '_'))
            for e in ('.frame', '.unsteady'):
                if os.path.exists(base + e):
                    rows = from_packed(open(base + e, 'rb').read())
                    px = [v for r in rows for v in (r[::2] if len(r) == 768 else r)]
                    st, note = judge(px, d, prg, opts)
                    res.append((st, d + '/' + prg + ' [' + ' '.join(opts) + ']', note + (' (unsteady)' if e != '.frame' else '')))
                    break
    for r in res:
        print('%-6s %s  %s' % r)
    print(Counter(r[0] for r in res))
