# Tape images (.tap)

*Since 3.27.* An emulated datasette plays `.tap` files into the C64, at the speed of
a real tape, with the KERNAL's own routines or a game's loader.

**Run Tape** (menu, or "Run" on the web page) resets the C64, types `LOAD` and `RUN`,
and presses PLAY when the KERNAL asks for it. A tape can take several minutes.

**Insert Tape** only puts the tape in. Type `LOAD` on the C64, then in the menu F5,
Tape, "Press Play". The same group has "Stop", "Rewind", "Forward 1 Minute" and "Remove Tape",
and shows the position. The web page has these buttons too. For games that load
more later, leave the tape in; the C64 switches the motor on and off itself. Such a
program may ask for PLAY again when the tape has reached its end.

- TAP versions 0, 1 and 2, for the C64. Tapes for the VIC-20, C16 and Plus/4 are refused.
  Up to 4 MB, 1.6 MB through the web page.
- The KERNAL needs tape routines. JiffyDOS and DolphinDOS have none, and "Run Tape" says so:
  choose the original one in F2, ROMs. A cartridge has to be removed first.
- While the tape moves, the C64 runs at 1 MHz, whatever the turbo setting.
- A tape recorded on a PAL C64 plays with the same timing on an NTSC C64, and the other way
  round. Fast loaders may still depend on the C64 they were made for.
- The tape and the MOD player share memory: playing a `.mod` removes the tape.
- Not there: `SAVE` to a tape image, the sound of the tape, a faster way to load, a REST call.
  A real datasette does not work while the RAD runs the C64.

`machine/tape.c` is the datasette; CIA 1's FLAG input and bits 4 and 5 of the CPU port
connect it. `machine/host/tape_make.py` makes a `.tap` from a `.prg`, `host_kawari --tap FILE`
loads one on the PC, and `machine/host/tape_test.c` tries damaged files.
