# 1581 HD disks (.d8h)

The internal drive takes images of HD disks for a 1581 with the
[1581 HD ROM](https://github.com/omnicron-c64/1581-hd-rom) and an HD
mechanism: `.d8h`, 1,638,400 bytes, 6,320 blocks free. That project describes
the format and has a Python tool that makes and fills images.

Put its 32 KB ROM on the SD card as `roms/1581-hd.rom`. The drive uses it only
while an HD disk is in. Use v0.1.0-alpha.3 or later:
earlier versions show no directory, need over 25 minutes for a format and load
more slowly. The release also has a patch that adds the HD support to
your own JiffyDOS 1581 ROM; the result works with any KERNAL.

The drive turns at half speed for these disks, as a real HD mechanism does,
and gives the ROM its `U0>H` by itself, also after a reset. Everything else is
as with a D81: "Run Disk", "Mount Disk", "Directory", "New Disk", saving.
