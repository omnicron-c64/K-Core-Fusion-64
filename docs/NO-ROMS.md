# The kernel without ROMs

`kernel8-share.img` holds no Commodore or JiffyDOS ROMs and no network key, so
it is the one that may be given to others. The normal `kernel8-machine.img`
contains the owner's ROMs and key: never pass it on.

New here? Start with [FIRST-START.md](FIRST-START.md).

## Where the ROMs come from

| ROM | First choice | Else, from the SD card |
|---|---|---|
| KERNAL, BASIC | the C64's own chips, read at every start | `roms/kernal.rom`, `roms/basic.rom` (8192 bytes each) |
| Characters | the C64's own chip, read at power-on until two copies agree | `flash/c64-characters.bin` (a copy the kernel makes), `roms/chargen.rom` (4096 bytes) |
| 1541 | | `roms/1541.rom` (16384 bytes), or the file names VICE uses |
| 1581, for D81 disks | | `roms/1581.rom` (32768 bytes), or the file names VICE and JiffyDOS use |
| 1581 with FAT12, for PC disks | | `roms/1581-fat12.rom` (32768 bytes), see `PC-DISKS.md` |
| 1581 for HD disks | | `roms/1581-hd.rom` (32768 bytes), see `HD-DISKS.md` |

- F5, Tools, "Copy ROM from Real Drive" makes `1541.rom` or `1581.rom` from
  a drive on the serial port (number 8 to 11), without a disk and without
  writing to the drive. It reads the ROM twice, checks it (the checksum the
  drive itself uses, or a known version) and never replaces another file. If the
  card has a ROM for that drive already, the copy is called `drive-` and its
  CRC-32, so that nothing changes without being asked. A
  JiffyDOS drive gives `1541-jiffydos.rom`; it is fast only with the JiffyDOS
  KERNAL. The internal drives are off meanwhile, and a
  cartridge must be removed first. A 1541 takes 80
  seconds.
- A choice made in F2, ROMs, or with RETURN on a ROM file, comes first.
  JiffyDOS works that way.
- Without a 1541 ROM, drives on the serial port work as usual; only the
  internal drive cannot be switched on.
- Without KERNAL or BASIC the C64 screen says which one is missing. The menu
  works all the same.

## Network key

LAN control (loading programs, new kernels) needs a key. Each machine makes
its own at the first start and keeps it in `network-key.txt` on the SD card;
F5, Network, "Show Network Key" shows it. Delete the file to get a new key.

## Building and checking

    make -C machine/pi SHARE=1
    python tools/check_share.py machine/pi/kernel8-share.img

The check compares the image with every ROM file in the owner's ROM folders
and looks for the network key and private names and paths. Share the image only
if it says `clean`. `SHARE=test` builds the same kernel with the developer's
key and a way to pretend a ROM is missing, for tests over the LAN: not for
sharing.

Other people's work in the kernel and the licences: [THIRD-PARTY.md](THIRD-PARTY.md).
