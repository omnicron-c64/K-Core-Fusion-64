"""Build the release zip and the Windows installer around it.

    python installer/build.py VERSION KERNEL_IMAGE [OUT_FOLDER]

The image must be a share build: tools/check_share.py has to call it clean."""
import hashlib, subprocess, sys, zipfile
from pathlib import Path
HERE = Path(__file__).resolve().parent; ROOT = HERE.parent
CSC = r'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe'
BOOT = ROOT / 'build/machine/sd'

def icon(path):
    from PIL import Image, ImageDraw
    im = Image.new('RGBA', (256, 256)); d = ImageDraw.Draw(im)
    d.rounded_rectangle((20, 20, 236, 236), 40, fill=(28, 33, 48))
    for i in range(4):
        for x, y, w, h in ((52 + i * 44, 4, 20, 22), (52 + i * 44, 230, 20, 22), (4, 52 + i * 44, 22, 20), (230, 52 + i * 44, 22, 20)):
            d.rectangle((x, y, x + w, y + h), fill=(150, 156, 180))
    d.rectangle((80, 66, 108, 190), fill=(255, 255, 255))
    d.polygon([(108, 122), (150, 66), (186, 66), (134, 130), (188, 190), (152, 190), (108, 142)], fill=(140, 126, 255))
    im.save(path, sizes=[(s, s) for s in (16, 24, 32, 48, 64, 128, 256)])

def release(version, image, out):
    r = subprocess.run([sys.executable, str(ROOT / 'tools/check_share.py'), str(image)], capture_output=True, text=True, cwd=ROOT)
    print(r.stdout.strip()[-300:])
    if r.returncode or 'clean' not in r.stdout: raise SystemExit('This image may not be shared.')
    if ('K-Core Fusion 64 %s ' % version).encode() not in image.read_bytes(): raise SystemExit('The image is not version ' + version)
    core = 'kcore-%s.img' % version
    files = {n: (BOOT / n).read_bytes() for n in ('bootcode.bin', 'start.elf', 'fixup.dat', 'start_cd.elf', 'fixup_cd.dat', 'rad-prefetch.bin')}
    files['config.txt'] = (HERE / 'config.txt').read_bytes(); files[core] = image.read_bytes()
    text = 'K-Core Fusion 64 release\nversion=%s\ncore=%s\n' % (version, core)
    text += ''.join('sha256=%s %s\n' % (hashlib.sha256(d).hexdigest(), n) for n, d in files.items())
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('kcore-release.txt', text); z.write(HERE / 'notes.txt', 'notes.txt')
        for n, d in files.items(): z.writestr('card/' + n, d)
        z.write(ROOT / '.deps/downloads/firmware/LICENCE.broadcom', 'licences/Raspberry Pi start files.txt')
        z.write(ROOT / 'COPYING', 'licences/GPL.txt'); z.write(ROOT / 'docs/THIRD-PARTY.md', 'licences/THIRD-PARTY.md')

def compile(out, kind, sources, extra=()):
    r = subprocess.run([CSC, '/nologo', '/codepage:65001', '/warn:4', '/target:' + kind, '/out:' + str(out), '/r:System.IO.Compression.dll',
                        '/r:System.IO.Compression.FileSystem.dll', *extra, *[str(HERE / s) for s in sources]], capture_output=True, text=True)
    print(r.stdout.strip())
    if r.returncode: raise SystemExit('The compiler reports an error.')

if __name__ == '__main__':
    version, image = sys.argv[1], Path(sys.argv[2]).resolve(); out = Path(sys.argv[3] if len(sys.argv) > 3 else ROOT / 'build/installer').resolve()
    out.mkdir(parents=True, exist_ok=True)
    z = out / ('K-Core-Fusion-64-%s.zip' % version)
    release(version, image, z); icon(out / 'kcore.ico')
    exe = out / 'K-Core Installer.exe'
    compile(exe, 'winexe', ['Card.cs', 'Window.cs', 'About.cs'], ['/resource:%s,release.zip' % z, '/win32icon:%s' % (out / 'kcore.ico'), '/win32manifest:%s' % (HERE / 'app.manifest')])
    compile(out / 'tests.exe', 'exe', ['Card.cs', 'Tests.cs'])
    compile(out / 'window-tests.exe', 'exe', ['Card.cs', 'Window.cs', 'WindowTests.cs'], ['/main:WindowTests', '/resource:%s,release.zip' % z, '/win32manifest:%s' % (HERE / 'app.manifest')])
    for f in (z, exe): print('%s  %.1f MB' % (f.name, f.stat().st_size / 1e6))
