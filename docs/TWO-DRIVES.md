# Two internal drives

Since 3.05 the RAD can emulate a second disk drive beside the first, for
example drives 8 and 9. Each is a 1541 or a 1581, chosen by the disk that is
in it, and each uses the ROM files that the first drive uses.

## Use

- **Mount:** RETURN on a disk image, then "Mount on Drive 9". This also
  switches the second drive on. On the web page: "Insert in 9".
- **Switch on or off, reset, unmount, blank disk, save the disk:** F5,
  Drive 9 (it has the number of the second drive). On and off is also in F2, Drives.
- **Numbers:** F2, Drives. 8 to 11 for each drive. If you give both the same number,
  they change places.
- The second drive only runs while the first internal drive is on. Switching
  it on switches the first one on too.
- Real devices on the serial port can be used at the same time: see below.

## Fast loaders

Many fast loaders work with one drive only, on a real C64 too. Bitfire, for
example, stops while it installs itself when a second 1541 is switched on; VICE
does the same. If a game or demo does not load, switch the second drive off.
A real drive counts too: switch "Join C64 IEC Bus to Internal" off (F2, Drives),
or switch the real drive off.

## Command interface (UCI)

The second drive is drive B: commands $32, $33 and $35 of the control target,
the second entry in the drive information ($29), and mounting by drive number
in the DOS target.

## How it works

`machine/drive/drive.c` is compiled twice, the second time with other names
(`drive-b.c`), so that each drive has its own state and runs as fast as a
single one. Core 3 runs both in turns: a drive that has caught up with the C64,
or is more than 16 microseconds ahead of the other one, hands the core over.
The C64 always sees both drives at its exact time. A drive that reads the lines
waits until the other one has reached the same moment, so they see each other
exactly too. Some copiers need that: the 1581 Toolkit's dual copier sends from
drive to drive while the C64 only waits. With it a whole 1581 disk was copied
from 8 to 9 on the C64 in about 110 seconds, and all 3200 sectors were right.

A test program of our own does the same with 1541s: one drive sends 4096 bytes
straight to the other, two bits every eight microseconds. On the C64 it has no
errors from 8 to 9 and from 9 to 8 with two 1541s, and from a 1541 to a 1581.
Before the drives waited for each other, the 1541s stopped halfway and the 1581
got almost every byte wrong. Double Hack'em, a dual 1541 copier from 1985, copied a
full disk from 8 to 9 on the C64 in under 50 seconds, and all 683 sectors were
right. On the PC this needs `--drive-thread`; without it
the drives take turns by whole instructions and a few bytes can be wrong.

Measured on the C64: how far the drives were behind it at most, in drive cycles.

| Drives | Idle | Load, save, copy |
|---|---|---|
| 1541 and 1541 | 34 | 56 |
| 1541 and 1581 | 73 | 89 |
| 1581 and 1581 | 151 | 160 |

## Real devices beside the internal drives (3.06)

F2, Drives, "Join C64 IEC Bus to Internal" (off by default; also on the web
page and as `bus_share` in the settings file). Give each device its own number:
an internal drive hides a real one with the same number.

While the C64 pulls ATN, internal and real devices all hear it, and the C64 sees
their answers together. The kernel follows the bytes sent under ATN. After ATN
only the side with the device addressed last stays connected; the other side sees
free lines. So a fast loader or JiffyDOS on one side does not disturb the other.
Under ATN the DATA line is also passed between both sides at every poll: a 1541
waits until the slowest device has released it before it starts its timer.

Tested on the C64 with a Pi1541 as 8 and the internal 1541 as 10:

| Test | Real 8 | Internal 10 |
|---|---|---|
| Directory, stock KERNAL | right | right |
| 38 KB with Retro Replay | exact | exact |
| 38 KB with JiffyDOS 6.01 | exact (3 times) | exact |
| 38 KB with Super Snapshot 5 | does not load, see below | exact |
| Load from 8, save to 10 | works | works |
| 2742 bytes read one by one, ATN for each | sum right | - |

With a real 1541 (stock ROM, CBM DOS V2.6) as 8 and the internal 1541 as 10:

| Test | Result |
|---|---|
| Format a disk in the real 1541 | no error |
| Load 10 KB from 10, save to 8, load it back: KERNAL, Super Snapshot 5, Retro Replay | exact |
| The same program from 10 with both cartridges | exact |
| 700 bytes 10 to 8 to 10, byte by byte, files open on both drives | exact |
| 10 KB from 8, saved to 10 | exact |

- Super Snapshot 5 cannot fast-load from a drive with a JiffyDOS ROM (the Pi1541
  has one). It fails the same way with the internal drive off, and on the PC.
- The Pi1541 without a disk image (its file browser) stops answering when a file
  is read byte by byte, after about 1050 bytes, also with the internal drive off.
- While the serial port is busy the network does not answer, as with real drives
  alone. With this setting that includes byte-by-byte access to internal drives.
- For demos and copy protected games leave it off. Copiers that send from drive to
  drive work between two internal or two real drives, not between both kinds.
- Not tested: a real 1571 or 1581, printers.

On the PC a build with `-DDRIVE_OUTSIDE` and `--share --real2` puts the second
emulated drive on the real port.
