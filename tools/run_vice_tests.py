"""Run VICE test-bench 'exitcode' tests on the PC build (build/machine/host_vice.exe).

Reads Dev/vice-testprogs/x64sc-testlist.txt. Each line: dir,prg,type,cycles[,options].
Skips tests needing hardware this machine doesn't emulate. Writes build/vice-host.txt.
"""
import concurrent.futures, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TP = os.path.join(os.path.dirname(ROOT), 'vice-testprogs')
EXE = os.path.join(ROOT, 'build', 'machine', os.environ.get('RK_HOST_VICE','host_vice.exe'))
ROMS = os.path.join(os.path.dirname(os.path.dirname(ROOT)), 'C64 ROMs')
SKIP_OPTS = ('vicii-ntscold', 'vicii-ntsc', 'ntsc', 'mountcrt', 'mountd64', 'mountg64', 'mountd81', 'mounttap', 'reu', 'geo',
             'plus60k', 'plus256k', 'ramcart', 'dqbb', 'isepic', 'expert', 'c64dtv', 'rmk2')
# Checked 2026-12-26: x64sc of the Kawari VICE fails these three in the same way.
KNOWN = {'VICII/lp-trigger/test2new.prg': 'for the 8565, this is a 6569 (test2.prg passes)',
         'VICII/spritevssprite/spritevssprite.prg': 'collisions 4 pixels off, as in VICE',
         'VICII/vsp-tester/vsp-tester.prg': 'idle address during VSP, not in VICE either',
         'C64/autostart/defaults/test.prg': 'must be loaded from a disk'}
AREAS = sys.argv[1].split(',') if __name__ == '__main__' and len(sys.argv) > 1 else ['CPU', 'CIA', 'interrupts', 'C64', 'VICII', 'general']

def tests():
    AREAS = None if __name__ != '__main__' else globals()['AREAS']
    for line in open(os.path.join(TP, 'x64sc-testlist.txt')):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        f = line.split(',')
        if len(f) < 4 or f[2] != 'exitcode' or not f[1]:
            continue
        d = f[0].replace('../', '').strip('./')
        if d == 'selftest':
            d = 'testbench/selftest'
        if AREAS and d.split('/')[0] not in AREAS and d != 'testbench/selftest':
            continue
        opts = f[4:]
        skip = [o for o in opts if o.startswith(SKIP_OPTS)]
        yield d, f[1], int(f[3]), opts, skip

def run(t):
    d, prg, cycles, opts, skip = t
    path = os.path.join(TP, *d.split('/'), prg)
    name = d + '/' + prg + ((' [' + ' '.join(opts) + ']') if opts else '')
    if skip:
        return 'SKIP', name, 'needs ' + ','.join(skip)
    if not os.path.exists(path):
        return 'MISSING', name, ''
    frames = cycles // 19656 + 200
    try:
        extra = ['--cia-new'] if 'cia-new' in opts else []
        out = subprocess.run([EXE, ROMS, str(frames), os.devnull, '--prg', path, '--type', 'RUN|'] + extra,
                             capture_output=True, text=True, timeout=600).stdout
    except subprocess.TimeoutExpired:
        return 'TIMEOUT', name, 'host run > 10 min'
    m = re.search(r'exitcode=(\d+)', out)
    expect_error = 'expect:error' in opts
    if m:
        code = int(m.group(1))
        ok = (code == 0) != expect_error
        if not ok and d + '/' + prg in KNOWN:
            return 'KNOWN', name, KNOWN[d + '/' + prg]
        return ('PASS' if ok else 'FAIL'), name, 'exit %d' % code
    if 'expect:timeout' in opts:
        return 'PASS', name, 'no exit code, as expected' + (' (CPU jammed)' if 'jammed=1' in out else '')
    if 'jammed=1' in out:
        return 'JAM', name, ''
    return 'NORESULT', name, 'no exit code within %d cycles' % cycles

if __name__ == '__main__':
    todo = list(tests())
    with concurrent.futures.ThreadPoolExecutor(8) as ex:
        res = list(ex.map(run, todo))
    res.sort(key=lambda r: (r[1]))
    with open(os.path.join(ROOT, 'build', 'vice-host.txt'), 'w') as f:
        for r in res:
            f.write('%-8s %s  %s\n' % r)
    from collections import Counter
    print(Counter(r[0] for r in res))
