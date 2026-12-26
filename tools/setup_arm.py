"""Install the pinned portable Windows ARM compiler and Circle locally to .deps.

Requires Python, git and MSYS2 (for the later build). No global PATH changes.
"""
from pathlib import Path
import hashlib
import json
import shutil
import subprocess
import tarfile
import urllib.request

ROOT=Path(__file__).resolve().parents[1]
DEPS=ROOT/'.deps'
VERSION='gcc-arm-10.3-2021.07-mingw-w64-i686-aarch64-none-elf'
ARCHIVE=VERSION+'.tar.xz'
URL='https://developer.arm.com/-/media/Files/downloads/gnu-a/10.3-2021.07/binrel/'+ARCHIVE
SHA256='5a2b3f5b7e48158581d62937569ed408bbbb15321c0dd39da4ab68a0222bbb47'
CIRCLE_COMMIT='75bc0890490f4c38f8cdf0eee83a2bad40942566'

def main():
    downloads=DEPS/'downloads'; downloads.mkdir(parents=True,exist_ok=True)
    archive=downloads/ARCHIVE
    if not archive.exists():
        print('Downloading official Arm GNU toolchain...',flush=True)
        urllib.request.urlretrieve(URL,archive)
    actual=hashlib.sha256(archive.read_bytes()).hexdigest()
    if actual!=SHA256: raise RuntimeError('ARM toolchain SHA-256 mismatch')
    compiler=DEPS/VERSION/'bin/aarch64-none-elf-gcc.exe'
    if not compiler.exists():
        with tarfile.open(archive) as tar:
            for member in tar.getmembers():
                if not (DEPS/member.name).resolve().is_relative_to(DEPS.resolve()):
                    raise RuntimeError('Archive path escapes .deps')
                if member.issym() or (member.islnk() and not
                    (DEPS/member.linkname).resolve().is_relative_to(DEPS.resolve())):
                    raise RuntimeError('Unsafe archive link')
            tar.extractall(DEPS)
    circle=DEPS/'circle'
    if not circle.exists():
        subprocess.run(['git','clone','--branch','Step44.3','--depth','1',
            'https://github.com/rsta2/circle.git',str(circle)],check=True)
    commit=subprocess.check_output(['git','-C',str(circle),'rev-parse','HEAD'],text=True).strip()
    if commit!=CIRCLE_COMMIT: raise RuntimeError('Unexpected Circle revision')
    (circle/'Config.mk').write_text('RASPPI = 3\nAARCH = 64\nPREFIX64 = aarch64-none-elf-\nSTDLIB_SUPPORT = 1\n')
    manifest={'toolchain':{'name':VERSION,'url':URL,'sha256':SHA256,
        'arm_published_md5':'6e3d4d4a6d687ee5f552065b83e65896'},
        'circle':{'url':'https://github.com/rsta2/circle','tag':'Step44.3','commit':commit}}
    (DEPS/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
    print('Local ARM toolchain and Circle are ready:',DEPS)

if __name__=='__main__': main()
