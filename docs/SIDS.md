# More SIDs

The C64's real SID keeps playing through the C64's own audio output. Up to
eight emulated SIDs play over HDMI, or with composite video over the Pi's 3.5 mm
jack: SID 1, the copy of the real chip, and more
at other addresses. A program writes to them as to real chips.

Menu: F2, Sound, "SID Setup". The settings work as the Ultimate's
two UltiSIDs, so instructions made for an Ultimate can be followed:

| Setting | Meaning |
|---|---|
| SID Setup | Ready-made: one, two (`$D420` or `$D500`), three or four, or eight SIDs. Sets address, split and panning |
| SID 2 Address | Unmapped, `$D420`-`$D7E0`, `$DE00`-`$DFE0` |
| Range Split | Makes 2 or 4 SIDs each of SID 1 and SID 2, told apart by the address lines in brackets |
| Auto Address Mirroring | The unused addresses in `$D400`-`$D7FF` answer too, as on a board that does not look at all address lines |
| SID 2 Model | 6581 or 8580. SID 1 Copy Model is in F2, Sound |
| Vol, Pan | Of each group on HDMI |
| Show SID Addresses | A map: which SID answers where |

"The Tuneful Eight" needs "Eight SIDs": `$D400`, `$D480`, `$D500`, `$D580` on
the left and `$D420`, `$D4A0`, `$D520`, `$D5A0` on the right.

- The real SID gets everything in `$D400`-`$D7FF` that no other SID takes. The
  other SIDs' notes do not reach it.
- Reads: the real SID answers for SID 1. The others answer themselves
  (`$D41B`, `$D41C`), and their paddle registers show the real SID's paddles.
- At `$DE00`-`$DFFF` a cartridge comes first, at `$DF00` also the REU, UCI
  (`$DF00` block) and Ultimate Audio (`$DF20`-`$DFFF`).
- A second real SID can be used at the same address: then the chip and its
  copy on HDMI both play.

# Playing .sid files

Choose a `.sid` file in the menu and "Play", or "Play Song..." for another
song of the file. The web page has a Play button and takes dropped files. A
cartridge has to be removed first.

The tune plays on the C64's emulated 6510: the Pi puts it into memory with a
small player (`machine/sidplay.asm`, 377 bytes) and starts that with SYS.

| Key | |
|---|---|
| `+`, `-` | Next, previous song |
| SPACE | From the start |

Tunes that never return to the player do not listen to the keys; use "Play
Song..." there.

- PSID and RSID versions 1 to 4, with BASIC tunes. Not: tunes for Compute's
  Sidplayer (HVSC has none).
- The second and third SID get the addresses in the file. Two SIDs play left
  and right, a third one in the centre. The models on HDMI are the file's, or
  the menu's where it names none. The real SID plays SID 1 as it is.
- A reset or another program brings the menu's SID settings back.
- NTSC tunes play at their 60 Hz on a PAL C64, a little lower in pitch; PAL
  tunes at their 50 Hz on an NTSC C64, a little higher.
- The time is shown where the tune surely leaves the screen's memory alone.
- A tune that plays when the menu changes the SID setup keeps its own; the new
  setup comes with the next reset.
- Tunes run with the turbo that is set. Set 1 MHz for those that play samples.

Checked on the PC with HVSC 83: every file is accepted; of more than 700
played, one stays silent, `Bullet_in_the_Head.sid`, which stops at the same
address in VICE. Test tunes of each kind: steady tones, own and HVSC's.

After changing `sidplay.asm` run `tools/mk_sidplay.py`.

### Song lengths

With HVSC's list `Songlengths.md5` a tune with several songs goes to the next
one at the end of each, and from the last to the first. The screen shows
"0:15 of 1:17". The list is looked for in the folder of the tune and those
above it, there also in `DOCUMENTS`, as in HVSC itself; then in the same way on
the SD card and USB sticks, in the root and in `C64Music`. For tunes from
the web page only these last places count.

A tune with one song, one that is not in the list, and BASIC tunes play on as
without the list. RUN/STOP and RESTORE end the player.

Checked with `songlen.c` on the PC: the lengths of 703 files against another
MD5, and 38 HVSC tunes changing songs at the right times.

## Sound quality on HDMI

With up to three SIDs two values are averaged for each sample at 48 kHz,
which takes 3 to 7 dB off the noise that high sounds leave. With more SIDs it
is one value, to save the Pi's time: eight take 23% of core 0.
