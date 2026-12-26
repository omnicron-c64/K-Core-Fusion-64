# Machine code monitor

F5, Tools, Machine Code Monitor, or C= O in the file browser. The C64 is
paused while the menu is open, so nothing changes under your hands. RUN/STOP
goes back to the menu, F8 closes the menu and the program goes on.

The screen is edited like the C64's own: move the cursor to any line, change
it, press RETURN.

- `:C000 A9 00 ...` memory: change the bytes. Only bytes that differ are written.
- `,C000 A9 00     LDA #$00` an instruction: change the bytes or the text.
- `;E5CD  00 00 0A F3 00100010` the registers: PC, A, X, Y, SP, flags.

With the cursor on the first or last line, cursor up and down scroll on.

| Command | |
|---|---|
| `M C000 [C0FF]` | Memory |
| `I C000 [C0FF]` | Memory as text, 32 characters a line |
| `D C000 [C0FF]` | Disassemble |
| `A C000 LDA #$01` | Assemble; the next address is offered, an empty line ends it |
| `R` | Registers, `$00/$01` and the raster position |
| `W` | The last 20 instructions before the pause (those at 1 MHz) |
| `G [C000]` | Close the menu and go on, there or where it was |
| `F C000 C0FF 00` | Fill with bytes or `"text"`, repeated |
| `T C000 C0FF D000` | Copy (overlapping is fine) |
| `C C000 C0FF D000` | Compare |
| `H C000 C0FF 20 ?? FF` | Find bytes; `??` is any byte |
| `H C000 C0FF "TEXT"` | Find text, small or capital letters |
| `> D020 06` | Write bytes even if they are the same (for chips) |
| `S "NAME" C000 C0FF` | Save as `NAME.prg`; `"NAME.BIN"` without the load address |
| `L "NAME" [C000]` | Load, to the file's address or this one |
| `N FF` | A number as hex, decimal, binary and character |
| `B [K]` | Choose the memory |
| `X` | Leave |

All ranges include their last byte. Numbers are hexadecimal, `+12` is decimal,
`%1010` binary. `M`, `D` and `I` without an address go on. Files are in the
folder the browser shows, up to 128 KB each.

Keys: F1/F7 page up and down, F2 choose the memory, F3 help, F4 registers,
F5 text as PETSCII or as screen codes, C= HOME clears the screen.

## Memories

A letter before an address chooses the memory, as in `M K:0000` or
`T K:0000 0FFF R:4000`. M, D, A and H stay there; the others use it once.

| | |
|---|---|
| `C:` | What the program sees now, by `$01` and the cartridge |
| `R:` | The 64 KB of RAM |
| `O:` | ROM: BASIC, characters at `$D000`, KERNAL. Read only |
| `I:` | The chips at `$D000-$DFFF`, also when `$01` hides them |
| `K:` | The Kawari's 64 KB of video memory |
| `P:` | The Kawari's 256 extra registers (colours and so on) |
| `X:` | The REU |
| `8:` `9:` | The internal drives' memory, by their number; `R` then shows the drive's processor |

- Reading changes nothing: no interrupt flag is cleared, no byte taken.
  `--` is an address that cannot be read that way, or where nothing is.
- `$D400-$D418` show what the program wrote last; a SID cannot be read.
- CIA ports show what the program puts out, not keys or joysticks.
- `$DE00-$DFFF` can be read for the REU and EasyFlash's RAM only.
- Writes to `C:` and `I:` work like the program's own, side effects included.
  Loading over `$D000-$DFFF` in `C:` writes to the chips; use `R:` for the RAM.
- The SID stays silent until the menu closes.
- A drive's RAM can be changed, its chips and ROM cannot.

Undocumented instructions have a `*` and VICE's names; ISC, ALR, AXS, XAA,
KIL and others are understood too.

Not there: breakpoints and single steps.

Code: `machine/pi/monitor.inc` (screen), `machine/asm6502.c`,
`machine/monmem.c`. PC tests: `machine/host/asm_test.c`, `menu_test.cpp`.
