# 720 KB PC disks

The internal drive takes images of 3.5 inch PC disks (DD, 720 KB, FAT12):

- `.img` and `.ima`: raw images of 737,280 bytes
- `.imd`: ImageDisk files. Changes are saved as an `.img` next to it.

## The ROM

A normal 1581 cannot read these disks. The
[1581-RAMBOard project](https://github.com/ytmytm/1581-RAMBOard/releases) has
1581 ROMs that can. Download `1581-318045-02-16K-CBM-FAT12.bin` (the drive
here has the 16 KB RAM it uses) and put it on the SD card as
`roms/1581-fat12.rom`, or under its own name. The drive uses it only while a
PC disk is in; D81 disks keep the 1581 ROM you chose. A JiffyDOS version loads
several times faster. It is not offered for download, but the project explains
how to build it from your own JiffyDOS 1581 ROM.

## Using a disk

"Run Disk" shows the directory, "Mount Disk" only inserts the disk. The drive
switches to its PC mode by itself, also after a reset, so `U0>M2` is not
needed. Then:

```basic
load"$",8
load"demo.prg",8
save"new.prg",8
open15,8,15,"cd:games":close15
```

The project's manual lists all commands (folders, rename, delete, format).
The project calls writing experimental: keep a copy of disks that matter.

F5, Drive 8, "New Blank Disk" also makes an empty PC
disk. Only DOS's usual 720 KB layout works (1 KB clusters, 112 root
entries). Others are listed by "Directory" but cannot be mounted.
