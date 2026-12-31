# Copy-protected disks

The internal 1541 reads `.g64` images with their original copy protection. Such an
image holds every track as the drive sees it: wrong densities, tracks of nothing
but sync marks, places without any signal. 3.37 reads them the way the circuit of
the 1541 does, after VICE's model, and there is no code for single games.

## Starting one

- **One drive on the bus.** Most of these loaders expect just one device and a
  standard KERNAL and drive ROM. Turn off the second internal drive, "Join C64 IEC
  Bus to Internal", JiffyDOS and DolphinDOS.
- **Run Write-Protected** (menu, on a disk image) is for games that check the
  write-protect notch, such as Bounty Bob Strikes Back. "Run Disk" leaves the disk
  writable. F5, Drive 8, "Write-Protect Disk" and "Allow Writing" change it while
  the disk is in. A file marked read-only on the card is always protected.
- **Many American disks need NTSC** (F2, Video), above all those with
  RapidLok (Heat Wave, Power Drift, The Train) and V-MAX!.
- **Fortress and other V-MAX! disks may take half a minute** on "LOADING". Their
  first track has no sync marks; the loader waits for the turn where it happens to
  fall on a byte boundary.
- "Run Disk" and the web page's "insert and start" clear the C64's memory first.
  After a plain reset some games find remains of themselves: Pirates! then shows a
  garbled pointer. "Reboot C64" clears the memory as well.

## Tested

80 images, each compared with VICE 3.10 on the PC: every one that starts there
starts here. Rambo III and Fortress start more reliably than in VICE. On the C64: Pirates!, Bounty Bob Strikes Back, Rambo III, Fortress, Lazer Tag, The
Fidelity Chessmaster 2100.

An image that starts in neither may be a bad copy. Two signs we found: a sector cut
off where the track's end meets its start, and a piece of a track stored twice.
