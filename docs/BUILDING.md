# Building K-Core Fusion 64

These steps are tested on Windows 10 with MSYS2. On other systems you need your
own `aarch64-none-elf` compiler, version 10.3, on the `PATH`; that is untested.

## What you need

- [MSYS2](https://www.msys2.org/) with `make`: `pacman -S make`
- Python 3.10 or newer, and git, both on the `PATH`
- About 1 GB of free space

## The kernel

In a terminal where `bash`, `make`, `python` and `git` work, in the folder of the
source:

    python tools/setup_arm.py
    bash tools/build_machine.sh SHARE=1
    python tools/check_share.py machine/pi/kernel8-share.img

1. The first command downloads the Arm compiler (GCC 10.3) and
   [Circle](https://github.com/rsta2/circle) (Step 44.3) into `.deps`. Nothing is
   installed elsewhere.
2. The second one makes K-Core's own copy of Circle in `.deps/circle8`, changes
   what K-Core needs there, and builds everything. All changes to Circle are in
   `tools/build_machine.sh` and the scripts in `machine/pi`.
3. The third one looks for ROMs and private data; name the folder with your ROM
   files after the image, so that it can compare. Pass on an image only if it says
   `clean`, and offer the source code with it.

Without `SHARE=1` the build puts your own ROM files into `kernel8-machine.img`.
Never pass that one on. See [NO-ROMS.md](NO-ROMS.md).

## Trying it

Copy the image to an SD card that already starts K-Core, under a name of your own,
and name it in the `kernel=` line of `config.txt`. Keep the old image and line, so
you can go back.

The start stub `rad-prefetch.bin` is made by `machine/pi/stub/Makefile`.

## Tests on the PC

`machine/host` holds a build for the PC and tests for most parts, for example
drives, cartridges, FTP and tapes. Each test names its command in its first lines.
`tools/run_vice_tests.py` and `tools/run_vice_pics.py` run VICE's test programs,
which you need to get from the VICE project.
