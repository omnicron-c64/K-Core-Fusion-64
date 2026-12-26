"""Check that a kernel image may be given to others: no data from any ROM file
in the given folders, no network key, no names or paths of this PC.

    python tools/check_share.py machine/pi/kernel8-share.img [ROM folder ...]

Any 12 bytes in a row (with more than 5 different values) that also occur in a
ROM are reported, except plain text (messages like FILE NOT FOUND). Exit code 1: do not share the image."""
import getpass, re, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
N = 12
# Facts, not program code: the GCR table every 1541 tool needs.
ALLOWED = [bytes.fromhex('0a0b12130e0f161709191a1b0d1d1e15')]

def main():
    img = Path(sys.argv[1]).read_bytes()
    dirs = [Path(p) for p in sys.argv[2:]] or [ROOT.parents[1] / 'C64 ROMs', ROOT.parents[1] / 'C128 ROMs', ROOT.parent / 'JiffyDOS']
    have = {}
    for i in range(len(img) - N + 1):
        w = img[i:i + N]
        if len(set(w)) > 5 and not all(c == 0 or 32 <= c < 127 for c in w): have.setdefault(w, i)
    bad = roms = 0
    for d in dirs:
        for p in sorted(d.rglob('*')):
            if not p.is_file() or not 2048 <= p.stat().st_size <= 65536 or p.suffix.lower() in ('.txt', '.pdf', '.md', '.zip', '.prg', '.d64'): continue
            data = p.read_bytes(); roms += 1
            hits = [(have[data[i:i + N]], i) for i in range(len(data) - N + 1) if data[i:i + N] in have and not any(data[i:i + N] in t for t in ALLOWED)]
            if hits:
                bad += 1
                print(f'ROM data: {p.name}: {len(hits)} matches, first at image {hits[0][0]:#x}, ROM {hits[0][1]:#x}: {img[hits[0][0]:hits[0][0] + N].hex()}')
    if not roms: print('no ROM files to compare with'); bad += 1
    key = ROOT / 'baremetal/net_key.h'
    if key.exists():
        m = re.search(r'"(.+)"', key.read_text())
        if m and m[1].encode() in img: print('the network key is in the image'); bad += 1
    user = getpass.getuser().encode()
    for s in set(re.findall(rb'[ -~]{4,}', img)):
        if user.lower() in s.lower() or re.search(rb'/Users/|(?<![A-Za-z])[A-Z]:[\\/][A-Za-z]|/home/|/root/|192\.168\.', s):
            print('private text:', s[:100].decode()); bad += 1
    print(f'{Path(sys.argv[1]).name}: {len(img)} bytes, compared with {roms} ROM files:', 'DO NOT SHARE' if bad else 'clean')
    return 1 if bad else 0
if __name__ == '__main__': sys.exit(main())
