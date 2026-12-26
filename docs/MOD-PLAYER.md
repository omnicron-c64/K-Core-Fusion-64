# Playing MOD and OctaMED files

*`.mod` since 3.25, OctaMED since 3.26.* Choose a `.mod`, `.med` or `.mmd0` to `.mmd3`
file (or one with the Amiga's name order, `mod.name`) in the menu and "Play". The web page has "Play" next to such files too, and
the REST API has `runners:modplay`.

The Pi reads the file and mixes the music into the RAD's own sound, 48000 Hz
stereo. The C64 only shows the screen and reads the keys, so nothing depends on
its speed, the REU or the sampler. **The music comes out of HDMI** (or the
composite output's sound jack, or the network stream), not out of the C64's audio
output: the real SID is not involved. "HDMI Sound" has to be on, and no
cartridge attached.

| Key | |
|---|---|
| SPACE | from the start |
| RUN/STOP | pause, and on again |
| `+` `-` | next, previous position |
| CRSR up, down | the other sample names |
| RUN/STOP RESTORE | back to BASIC |

The music also pauses while the RAD's menu is open.

## MOD files

- 1 to 32 channels: `M.K.`, `M!K!`, `M&K!`, `N.T.`, `FLT4`, `FLT8`, `CD81`, `OKTA`,
  `OCTA`, `6CHN`, `8CHN`, `10CH` and the like, and Soundtracker files with 15
  samples. Up to 4 MB, 1.6 MB through the web page.
- All ProTracker commands except E0 (the Amiga's sound filter) and EF (invert
  loop). 8 and E8 (panning) apply to files with more or fewer than 4 channels.
- The channels are left, right, right, left, as on the Amiga, but each is also
  heard softly on the other side.
- S3M, XM and IT files are other formats and are not played.

## OctaMED files

- MMD0, MMD1, MMD2 and MMD3, 1 to 64 tracks. Songs with 5 to 8 tracks play all of
  them at full quality: the Amiga had to mix two into each of its four channels.
- Samples with 8 and 16 bits, stereo, 2 to 7 octaves, loops there and back; synth
  sounds and hybrids with their volume and waveform tables.
- Sections, several commands per note, panning, track and master volume, both kinds
  of tempo (with and without beats per minute), hold and decay.
- Player commands 00-09, 0A-0F, 11, 12, 14-16, 18-1B, 1D-1F, 20-22 and 2E.
- Not played: MIDI instruments (silent), echo, the sound filter, and songs of the
  first MED versions, which have another format. Of a file with several songs the
  first one is played.

The format is after Teijo Kinnunen's description, the commands are after the manuals.
Ten songs made in MED and OctaMED, of all four formats, play through; what the notes
and samples of one artist's MMD2 and MMD3 songs show agrees with the pitch used for
MMD3. **Not yet compared with a real Amiga:** the tempo in 8 track mode, the pitch of
samples with extra low octaves, the depth
of synth vibrato, the fixed rate slides 21 and 22, and long loops of 16 bit samples.

## Tests

`machine/host/mod_test.py` compares `modplay.c` on a PC with libmodplug: two whole
tunes, and pitch and volume of small files with one command each. Where libmodplug
does less than ProTracker (vibrato on a row's first tick, the depth of tremolo,
the direction of the ramp waveform), ProTracker's way is used. 1200 damaged files
did not crash it. On the C64 the sound taken from the network stream was the same
as on the PC, value for value, at full C64 speed.

`machine/host/med_test.py` builds small OctaMED songs and checks pitch, volume, time
and order against values worked out by hand. 3600 damaged files did not crash it. On
the C64 songs with 8 and with 64 tracks sounded the same as on the PC, value for
value; 64 tracks with 16 bit samples needed at most 2.2 of each 8 ms.
