# Modem: SwiftLink and Turbo232 (3.07)

Terminal programs see a SwiftLink cartridge with a Hayes modem. The telephone
line is the network, so `ATDT` takes an address.

- F2, Modem and Printer, "Modem": Off (as delivered), SwiftLink (up to 38400
  baud) or Turbo232 (up to 230400). "Modem Address": `$DE00` or `$DF00`, with NMI
  or IRQ; most programs want `$DE00` and NMI. The web page switches it too, and
  shows who the call is with. In the settings file: `modem` and `modem_at`.
- In the terminal program choose SwiftLink (or Turbo232) and the same address.

| Command | |
|---|---|
| `ATDT host:port` | Dial; without a port it is telnet, port 23 |
| `ATDT raw:host:port` | Every byte unchanged, telnet is never recognised |
| `+++` between two pauses of 1 s, `ATO`, `ATH` | Command mode, back to the call, hang up |
| `A/` | Repeat the last command |
| `ATI` | The machine's network address |
| `ATE V Q X S &C &D &F Z` | As usual; others are accepted without effect |

Commands may be typed in ASCII or PETSCII. Answers: `CONNECT 38400`, `NO CARRIER`
(also: no such host), `BUSY` (refused), `NO ANSWER` (after 20 s), `NO DIALTONE` (no
network). A key stops the dialling. When the program drops DTR, or the C64 is reset,
the modem hangs up.

## How it works

- `machine/acia-regs.c`: the 6551, after VICE's `aciacore.c`, with the emulation.
  `machine/modem.c`: the modem, on core 0. Two 4 KB rings join them.
- A byte the program has not fetched is never lost: the next one waits, and the
  network connection waits with it. A real SwiftLink would lose it.
- Telnet is recognised by a command in the first 512 bytes of a call. Later such
  bytes are data, as in any downloaded file.
- A cartridge that uses the same addresses wins. Retro Replay and Action Replay
  give them back when they are switched off. At `$DF00` the REU gives way to the modem.
- While the serial port is busy with a real drive, the network waits, and so does
  the call; nothing is lost.

## Tests

- `machine/host/modem_test.c`: the commands, telnet, hanging up.
- A 6502 program receives 8 KB by interrupt while it sends 8 KB. Exact on the PC
  (NMI, IRQ, `$DE00`, `$DF00`, 4800 to 230400 baud, telnet and plain, eight SIDs, REU)
  and on the C64 (38400, telnet, 57600, and 230400 with the CPU at 48 MHz).
- On the C64, calls to five boards: connected, and their welcome text arrived.
- At 1 MHz a 6502 cannot take 230400 baud (a byte every 43 cycles).

- CCGMS Future 0.2 (modem type "Swift / Turbo DE", 38400 baud) on the C64: two boards,
  and a 5 KB XMODEM download from a PC onto the internal drive, 42 blocks without a
  repeat, exact. On the PC also XMODEM-CRC and XMODEM-1K.

- Novaterm 9.6c with Randy Rossi's Kawari 80-column driver, 38400 baud, hardware flow
  control: on the C64 an 80-column ANSI board from the phone book, in full color.
  On the PC also a Commodore board.

Novaterm's 1997 SwiftLink driver sends with `STA (zp),Y`. The 6502 then reads the data
register a cycle earlier, and a 6551 loses the byte waiting there. Here such a dummy
read leaves the byte alone (`rk_cpu_read` in `c64.c`), so the old driver works too.

Switching the modem off and on resets the 6551, so a running terminal program loses
its line: hang up with `+++` and `ATH` instead.

Not there yet: incoming calls (`ATA`), a phone book, SSH. Not tested: uploads and
Punter with a terminal program, saving to a real drive during a call.
