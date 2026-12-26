# DolphinDOS 2

F2, Drives, DolphinDOS. The C64 gets the DolphinDOS KERNAL, and
the first internal drive its ROM, more RAM and a parallel cable to the C64's user
port. A 30 KB file loads in 3 seconds instead of 63. F3 shows the directory, F1
loads and starts a program.

It needs two files in the folder `roms` (or `flash`) of the SD card:

| File | Size |
| --- | --- |
| `dd2_kernal.rom` | 8192 bytes |
| `dd2_1541.rom` | 32768 bytes |

[donnchawp/DolphinDOS2](https://github.com/donnchawp/DolphinDOS2) has both, with
their source. They are not part of this project.

- Fast with D64 and G64 disks in the first drive. A D81, the second drive and real
  drives work at the usual speed.
- The setting comes before the KERNAL and 1541 ROM of F2, ROMs; Off brings
  those back. Changing it resets the C64.
- While it is on and the drive is a 1541, the user port's data lines go to the
  internal drive: a device on the real user port is not read.
- Turbo pauses during transfers, as with the serial bus.
- A demo or game with its own fast loader may not like the other drive ROM: switch
  it off then.
- With the modem receiving all the time, disks work up to 57600 baud. At 115200 some
  accesses fail, as interrupts take most of the C64's time (the normal KERNAL
  loader already fails at 38400): let the terminal program stop the modem while it uses the disk.
- DolphinDOS 3 is not there yet. It needs other hardware (a 6821 port chip).

## Code

`machine/drive/drive.c` (board and cable), `rk_cia2_flag()` and `cable_on()` in
`machine/c64.c`, `set_dolphin()` in `machine/pi/kernel.cpp`. User port PB0-7 is on
VIA 1's port A, PC2 on CB1, CA2 on FLAG2; the C64's side travels in the same queue
as the serial bus, with the exact cycle. PC program: `--kernal dd2_kernal.rom
--dolphin dd2_1541.rom`.
