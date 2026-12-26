# Picture and sound over the network

*Since 3.24.* The RAD sends the C64's picture and sound to a computer, in the
format of the [Ultimate 64's data streams](https://1541u-documentation.readthedocs.io/en/latest/data_streams.html).
Viewers for the Ultimate can show it. A third stream, which only the RAD has,
sends the colours, so that a changed Kawari palette arrives correctly.

## Starting

Switch on **F2, Network, Ultimate REST API**. The viewer then starts the streams:

    PUT /v1/streams/video:start?ip=192.168.1.20
    PUT /v1/streams/audio:start?ip=192.168.1.20
    PUT /v1/streams/palette:start?ip=192.168.1.20
    PUT /v1/streams/video:stop

With `ip=address:port` another port than the usual one: 11000 video, 11001
sound, 11003 palette (11002 is the Ultimate's debug stream). Each stream has one
receiver; starting it again changes the receiver. After a power-on none is sent.

[UCI Capture](https://github.com/omnicron-c64/U64_Streamer) starts all three by
itself, in a version that knows the palette stream.

## Video and sound

UDP, little endian. Video: 780 bytes, 12 of them header (packet, picture, line
with bit 15 for the last packet of a picture, 384 pixels, 4 lines, 4 bits, 0),
then 4 lines of colour numbers, the left pixel in the low half of a byte. PAL has
272 lines, NTSC 240. Sound: a packet number and 192 stereo samples, 16 bits,
at 48000 Hz. It is what HDMI plays: with HDMI sound off there is none.

## Palette

The colours of the picture, sent just before its video packets, whenever they
change and once a second:

| Byte | |
|---|---|
| 0 | `K`, `P`, 1 (version) |
| 3 | number of this packet, from 0 |
| 4 | packets for this picture |
| 5 | entries in this packet, 1 to 28 |
| 6 | picture, 16 bits, as in the video packets |
| 8 | packet counter, 16 bits |
| 10 | entries for this picture, 16 bits |
| 12 | the entries, 50 bytes each: line (16 bits), then red, green, blue of colours 0 to 15 |

An entry applies from its line to the line of the next entry; the first one is
for line 0. A program that changes the palette while the picture is drawn gives
several entries. They keep applying until others come.

## Limits

- 22.4 Mbit/s, all pictures: use a cable, not Wi-Fi.
- 384 pixels a line: of Kawari's 640 pixel and 80-column modes only every second
  pixel is sent.
- A change of colours within a line counts for the whole line.
- While the C64 loads from a **real** drive the network is silent and the picture
  stands still.
- The menu is not in the picture; the last picture stays while it is open.

Measured on a Pi 3B+ with a program at 64 MHz: 50 pictures a second, none lost,
7.7 ms of core 0's time for each. `GET /stream` shows the counters.
