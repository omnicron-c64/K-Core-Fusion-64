# NTSC and the TV output (3.15)

## PAL and NTSC

At the start the clock of the C64 is measured. A PAL C64 gets a PAL picture
(6569), an NTSC C64 an NTSC one (6567R8, 263 lines of 65 cycles). F2, Video,
"Video Standard" chooses the other one, from the next start on.

| C64 | Picture | Pictures per second |
|---|---|---|
| PAL, 985248 Hz | PAL | 50.12 |
| PAL | NTSC | 57.6 |
| NTSC, 1022727 Hz | NTSC | 59.83 |
| NTSC | PAL | 52.0 |

The speed of the CPU, the SID, the drives and the serial bus always follows
the C64's own clock. Not supported: the first NTSC chip (6567R56A, 262 lines of
64 cycles) and PAL-N.

## Status line

The small line of technical text below the picture (address, temperature,
speed) is for testing. F2, Video, "Status Line" switches it off. It is
never shown on composite. F4 has the address too.

## TV Output

F2, Video, "TV Output" chooses what the Pi sends. The firmware decides
this when the power comes on, so switch the power off and on.

| Choice | Signal |
|---|---|
| As in config.txt | No change (the RAD's file has HDMI 1080p, 50 Hz) |
| HDMI 50 Hz, HDMI 60 Hz | 1080p. Use 60 Hz for an NTSC picture |
| Composite PAL, Composite NTSC | 3.5 mm jack |
| Composite PAL 60 Hz | PAL colour with 60 pictures a second (experiment) |

- The menu writes `kcore-tv.txt` on the SD card and adds one line,
  `include kcore-tv.txt`, to the end of `config.txt`.
- **No picture any more?** Put the card in a PC and empty `kcore-tv.txt`.
- NTSC colour at 50 Hz is not possible: the Pi's video encoder then makes 60 Hz
  sync by itself.
- Composite and HDMI do not work at the same time.
- Composite is not interlaced, like a C64: one TV line for each line of the
  picture. NTSC shows 240 lines, so a little of the border is cut off.
- Sound comes out of the same jack, in stereo.
- "HDMI Sync to C64" does nothing on composite: now and then a picture is
  shown twice or left out.

The cable must have the picture on the sleeve and ground on the ring next to
it (tip left, ring 1 right, ring 2 ground, sleeve picture). Camcorder cables
often have them the other way round. No S-Video or RGB.

## The C64's own video port

"C64 Video Port (Experimental)" (F2, Video, off by default; `c64_video` in the
settings file)
shows the picture on the C64's own VIC-II as well, together with HDMI or
composite. Everything the program writes to the VIC-II, the colour RAM and the
RAM goes to the real chips too, in the cycle in which the program wrote it.
Good enough for normal programs and games; demos that change registers all
the time are shown with faults (see below). HDMI and composite are not
affected by any of this.

- Pictures that only a Kawari can make (its high-resolution modes, 80 columns)
  are black there. The registers of a program go on being followed, so the
  normal picture is back at once.
- During transfers on the real serial port it is dark: the VIC-II would hold
  up the bus. This includes internal drives while "Join C64 IEC Bus to
  Internal" is on. With that setting off, loads from internal drives do not
  touch the picture.
- "HDMI Sync to C64" waits while it is on: here the emulation follows the
  VIC-II's beam.
- An NTSC picture on a PAL C64, or the other way round, is not shown.
- Above about 9000 writes a picture (turbo, 48 MHz and more) the picture falls
  behind; it is put right as soon as there is time.
- Some writes come a cycle late, when other work in the Pi holds up the pins:
  up to 1 in 300 or so in VICE's VIC-II tests, 1 in 50 in Codeboys & Endians
  (3.34), whose sprites and raster effects then look wrong. Rarely an address
  comes so late that some bytes of the C64's RAM are damaged; they are put
  right within about 20 seconds.
- Graphics in the RAM under $D000-$DFFF are not shown.
- Not yet tried: an NTSC C64, composite output and the Kawari's own video
  standards together with it.
