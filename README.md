# K-Core Fusion 64

K-Core Fusion 64 turns a real PAL Commodore 64 with a
[RAD](https://github.com/frntc/RAD) board and a Raspberry Pi 3B+ into a C64
with [VIC-II Kawari](https://github.com/randyrossi/vicii-kawari) graphics over
HDMI, turbo speeds, two internal disk drives, cartridges, extra SIDs and more.
The C64's own SID, CIAs, keyboard and ports stay in use.

**This repository is for bug reports and ideas for now.** There is no public
download yet. The source code will be published with the first public release.

## Report a problem

1. Search the [existing issues](../../issues?q=is%3Aissue) first.
2. Open a [new issue](../../issues/new/choose) and fill in the form.

**Keep your network key private.** The System Information screen (F4) shows a
line that starts with "Key:". Anyone on your network can control your C64 with
it. Issues are public: cover that line in photos and leave it out of text.

Please don't attach ROMs or commercial games. Their name and version is enough.

## Known limits

These are known, so they don't need a report:

- PAL only; NTSC machines are not supported yet.
- Tested on one C64G (board 250469, 8580 SID) with a Raspberry Pi 3B+. Reports
  from other PAL boards are very welcome, also when everything works.
- No tape images, no 1571, D71 or G71, and only some copy protection.
- Wired network only.

## No GitHub account, or something private?

Write to omnicron+kcore@gmail.com, for example about credits, rights or a
security problem.

## Thanks

K-Core Fusion 64 is an independent project. It is built on RAD by Frenetic,
VICE by the VICE team, VIC-II Kawari by Randy Rossi, reSID by Dag Lem, Circle by
Rene Stange and FatFs by ChaN. Please don't send K-Core problems to them.
