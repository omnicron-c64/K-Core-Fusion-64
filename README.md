# K-Core Fusion 64

**K-Core Fusion 64 gives a real Commodore 64 new graphics, more speed and modern
connections.** It is software for a Raspberry Pi 3B+ on a
[RAD](https://github.com/frntc/RAD) expansion board, plugged into the C64's
expansion port.

The Raspberry Pi takes over the processor, the memory and the video chip, and shows
the picture over HDMI or composite video. The C64's own SID, CIAs, keyboard,
joysticks and serial port stay in use. The C64 is not modified.

[Website](https://kcore64.com) ·
[Download](https://kcore64.com/release.html) ·
[Install](#install) ·
[Documentation](#documentation) ·
[Report a problem](#report-a-problem)

## Contents

- [What it does](#what-it-does)
- [What you need](#what-you-need)
- [ROMs](#roms)
- [Install](#install)
- [First steps](#first-steps)
- [Network and security](#network-and-security)
- [Known limits](#known-limits)
- [Documentation](#documentation)
- [Report a problem](#report-a-problem)
- [Build it yourself](#build-it-yourself)
- [License](#license)
- [Credits](#credits)

## What it does

| | |
|---|---|
| **Graphics** | The features of [VIC-II Kawari](https://github.com/randyrossi/vicii-kawari): more colors, higher resolutions, 80 columns, its own video memory. PAL and NTSC. HDMI or composite video |
| **Speed** | The normal 1 MHz, or up to 64 MHz, set in the menu or switched by programs that know the turbo registers of the Ultimate 64 or C64 Ultimate |
| **Ultimate software** | Runs a number of programs made for the Ultimate 64 and C64 Ultimate, such as UltimateDemo2026, Ultiverzum, Mandelbrot Upic and Doom C64U. [Pictures and details](https://kcore64.com/ultimate.html) |
| **Memory** | REU up to 16 MB, with images on the SD card |
| **Drives** | Two internal drives, 1541 or 1581, for D64, G64, D81, 720 KB PC disks and 1.6 MB HD disks. JiffyDOS and DolphinDOS 2 with your own ROMs. Real drives work too |
| **Cartridges** | `.crt` files, also EasyFlash and GMod2 with saving, and freezers such as Retro Replay, Action Replay and Super Snapshot 5 |
| **Tapes** | `.tap` images |
| **Sound** | The real SID, plus up to eight emulated SIDs over HDMI. Plays `.sid`, `.mod` and OctaMED files |
| **80-column BASIC** | `WIDTH 80` and `WIDTH 40`, or CTRL+X |
| **Input** | USB keyboard, and a USB mouse as a 1351, next to the C64's own keyboard and ports |
| **Printers** | MPS-801, Epson FX-80 and Okimate 20 in color, saved as pictures |
| **Network** | Web page for your browser, FTP client and server, SwiftLink and Turbo232 modem, network time, online search, picture and sound streams, a REST API and the Ultimate's Command Interface |
| **Tools** | Machine code monitor, address and conflict overview, log |

## What you need

| Part | |
|---|---|
| Commodore 64 | PAL or NTSC, working |
| RAD expansion board | The full-size board for the Raspberry Pi 3A+/3B+. [Board files and sources](https://github.com/frntc/RAD) |
| Raspberry Pi | 3 Model B+. Other models are untested |
| Power for the Pi | A good 5.1 V, 2.5 A micro-USB supply |
| Cooling | A low heatsink on the Pi, and air around it |
| microSD card | Formatted as FAT32 |
| Display | HDMI with 50 Hz for PAL or 60 Hz for NTSC, or composite video from the Pi's 3.5 mm jack |
| Optional | Network cable, USB keyboard, USB mouse, USB stick (FAT32 or exFAT) |

> [!WARNING]
> **Power the Pi from one source only.** Never use the C64 and an external
> supply for it at the same time: leave RAD's power jumper open when the Pi has its
> own supply. Plug in or remove the board only with everything switched off. Read
> [RAD's instructions](https://github.com/frntc/RAD) before you connect anything.

> [!WARNING]
> **K-Core runs the Raspberry Pi faster than normal, with raised voltage**, as the RAD
> software it is based on does (`force_turbo` and `over_voltage` in `config.txt`). The Pi records this
> for good in its warranty bit, which may end the warranty on the Pi. It also makes the heatsink
> necessary.

You use this hardware and software at your own risk.

## ROMs

**K-Core comes without any Commodore, JiffyDOS or DolphinDOS ROMs.**

| ROM | Where it comes from |
|---|---|
| KERNAL, BASIC, characters | Read from your C64's own chips |
| 1541, for D64 and G64 images | Your file: `roms/1541.rom` on the SD card, 16 KB |
| 1581, for D81 images | Your file: `roms/1581.rom` on the SD card, 32 KB |

If you own a real 1541, K-Core can copy the ROM from it: F5, Tools, "Copy ROM from Real
Drive". Without drive ROMs, real drives still work; only the internal ones stay
off. Everything else about ROMs is in [NO-ROMS.md](docs/NO-ROMS.md).

## Install

**With Windows 10 or 11**

1. Download `K-Core-Installer.exe` from [Releases](../../releases). It is not signed, so
   Windows may warn that it does not know it. `SHA256SUMS.txt` there has its checksum.
2. Put the microSD card in the PC and start `K-Core-Installer.exe`.
3. Choose the card and the picture output that fits your C64 and display: 50 Hz
   for PAL, 60 Hz for NTSC.
4. Add your drive ROMs on the "ROMs" tab if you have them, then click Install.
5. Choose "Eject card", and put the card in the Pi with everything switched off.
6. Switch on the Pi first, then the C64.

The installer makes a backup, does not format the card, and can go back to an earlier
version.

**No picture?** Put the card back in the PC, empty the file `kcore-tv.txt`, and
switch the power off and on. Then see [VIDEO.md](docs/VIDEO.md).

## First steps

The menu button on the RAD opens the menu. Cursor keys move, RETURN chooses.

| Key | |
|---|---|
| F2 | Settings |
| F3 | Help |
| F4 | System information: version, temperature, power, network address |
| F5 | Actions: reset, drives, tape, cartridge, memory, tools |
| F6 | Online search |
| F8 | Close the menu |

- **Start a program:** copy it to the SD card or a USB stick, press RETURN on it in
  the menu, and choose "Run".
- **Use a disk image:** press RETURN on it, then "Run Disk" or "Mount Disk".
- **Go faster:** F2, C64, "CPU Speed" sets it. If a game or demo misbehaves, try 1 MHz
  first, with the second internal drive off.

## Network and security

Connect a network cable. System information (F4) shows the address: open it
in a browser on your PC, phone or tablet. F5, Network, "Connect a Web Browser" shows the code
it asks for.

- **Use K-Core in your home network only,** and never make it reachable from the internet.
  Nothing it sends is encrypted, passwords included.
- **Keep your network key private.** Whoever has it can control your C64. It is under
  F5, Network, "Show Network Key", and in the file `network-key.txt` on the SD card. Delete
  that file to get a new key.
- The REST API and the FTP server are off until you switch them on. Set the "API and
  FTP Password" when you do: without one, anyone in your network can use them.

## Known limits

- **Little hardware tested so far:** one PAL C64G (board 250469, 8580 SID) and
  one NTSC C64, each with a Raspberry Pi 3B+. Please
  [tell us](../../issues/new/choose) how it runs on yours, also when all is well.
- The first NTSC video chip (6567R56A) and PAL-N are not supported, and neither is the
  C128's own mode.
- The picture comes from the Pi. "C64 Video Port" (F2, Video, off by default) shows it on the C64's
  own video output too; this is experimental, and demanding demos look wrong there.
  Not yet tried on an NTSC C64.
- The real SID is heard from the C64 only. HDMI plays an emulated copy of it.
- Many copy-protected disks work as G64 images, but not all:
  see [PROTECTED-DISKS.md](docs/PROTECTED-DISKS.md). No 1571, D71 or G71.
- Tape images load at the speed of a real tape and cannot be saved to. They need a
  KERNAL with tape routines, which JiffyDOS and DolphinDOS do not have. A real
  datasette does not work.
- The expansion port is taken by the RAD: cartridges run from `.crt` files.
- Wired network only, no Wi-Fi. No HTTPS, and no encrypted FTP.
- USB keyboards use the US layout.

## Documentation

| | |
|---|---|
| Picture | [PAL, NTSC and TV output](docs/VIDEO.md) · [80-column BASIC](docs/80COLUMNS.md) |
| Drives | [Two drives and real devices](docs/TWO-DRIVES.md) · [PC disks](docs/PC-DISKS.md) · [HD disks](docs/HD-DISKS.md) · [Copy-protected disks](docs/PROTECTED-DISKS.md) · [DolphinDOS 2](docs/DOLPHINDOS.md) · [Tapes](docs/TAPE.md) |
| Sound | [SIDs and `.sid` files](docs/SIDS.md) · [MOD and OctaMED](docs/MOD-PLAYER.md) |
| Network | [Settings](docs/NETWORK.md) · [FTP client](docs/FTP.md) · [FTP server](docs/FTP-SERVER.md) · [Modem](docs/MODEM.md) · [Online search](docs/SEARCH.md) · [Streams](docs/STREAMS.md) · [REST API](docs/RESTAPI.md) |
| More | [The first start](docs/FIRST-START.md) · [ROMs](docs/NO-ROMS.md) · [Printers](docs/PRINTER.md) · [Clock and time zones](docs/CLOCK.md) · [Code monitor](docs/MONITOR.md) · [`.cfg` files](docs/CFG-FILES.md) |

## Report a problem

1. Look at the [known limits](#known-limits) and search the
   [existing issues](../../issues?q=is%3Aissue).
2. Open a [new issue](../../issues/new/choose) and fill in the form. There are
   forms for problems, ideas, and reports that all is well.

Issues are public: **leave your network key and passwords out of photos and text.**
Please don't attach ROMs or commercial games; their name and version is enough.

No GitHub account, or something private, such as rights, credits or a security
problem? Write to omnicron+kcore@gmail.com.

## Build it yourself

[BUILDING.md](docs/BUILDING.md) lists the tools and the steps. A build contains no ROMs
unless you add your own. Please check an image with `tools/check_share.py` before
you give it to anyone.

## License

K-Core Fusion 64 is free software under the
[GNU General Public License, version 3](COPYING). It comes without any warranty.
Parts of it have their own compatible licenses, listed in
[THIRD-PARTY.md](docs/THIRD-PARTY.md). If you pass on a K-Core image, you must offer its source code
as well.

## Credits

K-Core Fusion 64 is an independent project by omnicron, and stands on the work of others:

- **Ultimate 64 and C64 Ultimate**, the model for the turbo registers, Command Interface and REST API: Gideon Zweijtzer
- **RAD**, the expansion board and its C64 bus access: Carsten Dachsbacher (Frenetic)
- **VICE**, for the 6510, CIA, VIC-II and drive emulation: the VICE team
- **VIC-II Kawari**, the graphics: Randy Rossi
- **reSID**, the emulated SID: Dag Lem
- **Circle**, the environment it runs in on the Pi: Rene Stange
- **FatFs**, the file system: ChaN
- **Adafruit GFX**, a font: Adafruit Industries

Please send K-Core problems here, not to them.

Commodore 64 and other names belong to their owners. K-Core Fusion 64 is not connected
with or endorsed by Commodore, Raspberry Pi Ltd, or the makers of the hardware and
software named here.
