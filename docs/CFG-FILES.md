# Settings files of the Ultimate (`.cfg`)

The Ultimate 64 and the C64 Ultimate can save their settings to a text file.
Many demos and tools come with one, for example to set up eight SIDs or 48 MHz.

- **Load:** RETURN on the file, "Load Settings". Only what the file names
  changes, at once. Then the menu asks whether to keep it after a restart.
  Settings that this machine does not have are passed over. If a value is not
  understood, a list shows which.
- **Save:** open the folder, F2, Save and Reset, "Save to .cfg File". The file
  holds the settings below and loads on an Ultimate as well.

| Section | Settings used here |
|---|---|
| `SID Addressing` | `UltiSID 1/2 Address`, `UltiSID Range Split`, `Auto Address Mirroring` |
| `Audio Mixer` | `Vol UltiSid 1/2`, `Pan UltiSID 1/2`, `Vol Drive 1`; `Vol Master` is added to the SIDs' volumes |
| `UltiSID Configuration` | `UltiSID 1/2 Filter Curve`: 8580 or 6581, for the whole SID |
| `U64 Specific Settings` | `Turbo Control`, `CPU Speed`, `Badline Timing` |
| `C64 and Cartridge Settings` | `RAM Expansion Unit`, `REU Size`, `Map Ultimate Audio $DF20-DFFF`, `Command Interface` |

Differences:

- SID 1 stays at `$D400`: it is the copy of the real chip. A file with
  UltiSID 2 at `$D400` and UltiSID 1 elsewhere is used the other way round.
- Drive sounds have three volumes here; the nearest one is taken.
- The Turbo Control setting "C64U Turbo Registers" is saved as "U64 Turbo
  Registers". A C64 Ultimate has no 5 MHz, an Ultimate 64 no 64 MHz.
- `rad-kawari.cfg` on the SD card is this machine's own file in another format.

Code: `machine/pi/cfgfile.cpp`.
