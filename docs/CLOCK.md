# Network time

F2, Clock. Off at first.

- **Network Time**: the RAD asks a time server when it starts and then every
  hour. Switched on without a time zone, the menu asks for one.
- **Time Zone**, **Summer Time**: *Automatic* knows the rules of Europe, North
  America, Australia, New Zealand and Chile. For a place with other rules take
  the zone with the same hours and switch summer time on or off by hand.
- **Set TI$ in BASIC**: see below.
- **Server**: any NTP server, also one in the own network. At first
  `time.cloudflare.com`. The request holds nothing about the RAD or its user.
- **Set Clock Now**: shows the time, or why there is none. RETURN asks the server
  again. Only there while Network Time is on.

## What gets the time

- **The C64's own clock** (TOD in CIA 1, `$DC08`-`$DC0B`), all the time, also
  after the menu had stopped the C64. As soon as a program sets this clock, it
  belongs to the program until the next reset. It works with the emulated CIAs,
  the normal case.
- **TI$**, once after a reset, at the first READY. From then on the KERNAL
  counts it, so it stands still during the menu and while files load.
- **Dates of files** on the card and on USB drives.
- **UCI programs** that ask for the time (DOS command `$26`). There and in file
  dates it can be a second or two behind.

Reading the clock in BASIC; the hours come first, the tenths last:

    10 H=PEEK(56331):M=PEEK(56330):S=PEEK(56329):T=PEEK(56328)
    20 P$="AM":IF H>127 THEN P$="PM":H=H-128
    30 X=H:GOSUB 90:PRINT X;:X=M:GOSUB 90:PRINT X;:X=S:GOSUB 90:PRINT X;P$
    40 END
    90 X=X-6*INT(X/16):RETURN

## GEOS

GEOS sets its clock to 1 PM and an old date when it starts. The program
**K-CORE CLOCK** corrects both. It is an auto-exec file: on the boot disk GEOS
runs it at every start, before the deskTop. It can also be opened by hand.

Two ways to get it onto a boot disk (use a copy of the disk):

- In GEOS: put `geos/K-Core Clock.d64` into a second drive and copy the
  program to the boot disk.
- On a PC: `python tools/mk_geosclock.py add BOOT.D81 NEW.D81` (.d64 or .d81).

It needs "Command Interface" and "Network Time" switched on, and the time must
be there when GEOS starts, about 15 seconds after switching on. Otherwise it
changes nothing. It asks with the Ultimate's DOS command `$26`, so it should
run on an Ultimate too (not tried). Seconds can be one or two behind.

Tested with GEOS 2.0 from a 1541 and a 1581 disk on the C64, and on the PC with
noon, midnight, leap day, New Year, 48 MHz, no time and no interface.
Wheels and the C128's GEOS were not tried.

Code: `geos/clock.s`, `machine/nettime.c` (client and zones), `rk_cia_tod()` in
`machine/cia/rk-cia.c`, `c64_time()`, `time_step()` in `machine/pi/kernel.cpp`.
PC tests: `machine/host/nettime_test.c`, `machine/host/tod_test.c`,
`tools/tzcheck.py` (all zones against the tz database).
