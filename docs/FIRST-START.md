# The first start, without any ROM files

K-Core comes without Commodore ROMs. You can start it anyway: a fresh SD card,
your C64, nothing else. This page says what works then, what does not, and how
to add the drive ROMs.

## Start it

1. Install K-Core on the SD card, with the picture output that fits your C64
   and display.
2. With everything switched off, put the card in the Pi.
3. Switch on the Pi, then the C64. The other order works too, but may take a
   few seconds longer.
4. After about 15 to 20 seconds the start screen of the C64 appears on the
   display of the Pi, with `READY.`

The C64's KERNAL and BASIC are read from its own chips at every start. Its
character set is read at power-on. A program has to run on the C64 for a moment
to do that, and it can fail; K-Core then restarts the C64 and tries again. A copy is
kept on the card in `flash/c64-characters.bin`. Each card also makes its own
network key at the first start, in `network-key.txt`.

## What works at once

| | Without any ROM files |
|---|---|
| BASIC and your own keyboard, joysticks and SID | Yes |
| Real drives on the serial port | Yes |
| Programs (`.prg`), cartridges (`.crt`), tapes (`.tap`) | Yes, from the SD card or a USB stick |
| Music: `.sid`, `.mod`, OctaMED | Yes |
| Faster CPU, memory expansion (REU) | Yes, after you switch them on: F2 |
| Web page | Yes. The REST API and the FTP server are off until you switch them on |
| **Disk images** (D64, G64, D81) | **Not yet: the internal drives need a drive ROM** |

F2, ROMs shows where each ROM comes from. On a fresh card KERNAL, BASIC and
characters say "From the C64"; the drives say "Missing".

## Add the drive ROMs

You need one file per kind of drive:

| For | File on the SD card | Size |
|---|---|---|
| D64 and G64 images | `roms/1541.rom` | 16384 bytes |
| D81 images | `roms/1581.rom` | 32768 bytes |

Choose one way:

- **With the installer:** put the card in the PC, open the "ROMs" tab, and choose
  your files or your VICE folder. Then install on the card.
- **By hand:** copy the files to the folder `roms` on the card, with the names above.
  Do this with the card in the PC, and start K-Core again.
- **In the menu:** press RETURN on a ROM file on the card or a USB stick, and choose
  "Use as 1541 ROM" or "Use as 1581 ROM".
- **From your own 1541:** connect it, then F5, Tools, "Copy ROM from Real Drive". It
  takes about 80 seconds, needs no disk, and writes nothing to the drive.

Then choose F2, Drives, "First Internal Drive" to switch it on. If a real
drive has the same number, change one of them first.

**Check it:** F2, ROMs no longer says "Missing" for that drive. Press RETURN on a disk
image and choose "Run Disk", or "Mount Disk" and type `LOAD"$",8` and `LIST`.

## If something is missing

| You see | Do this |
|---|---|
| A plain font without the C64's graphics characters | The character set could not be read. Switch both off, wait ten seconds, switch on the Pi, then the C64. Still there: put your own copy in `roms/chargen.rom` (4096 bytes) |
| A text that says the KERNAL or BASIC could not be read | The same. The C64 must reach its own `READY.` when K-Core takes over. Or use `roms/kernal.rom` and `roms/basic.rom` (8192 bytes each) |
| "There is no drive ROM" | Add it as above |
| No picture at all | See [VIDEO.md](VIDEO.md) |

All ROM files and names, JiffyDOS, PC and HD disks: [NO-ROMS.md](NO-ROMS.md).
