# Emulated printer

F2, Modem and Printer. The printer listens on the serial bus as device 4 or 5
and draws its pages as files into the folder `printer` on the SD card (`/Temp`
without a card). `OPEN4,4:PRINT#4,"HELLO":CLOSE4` prints a line.

- **Printer Type**
  - *Commodore MPS-801*: for programs that expect a Commodore printer. Text in
    both character sets (secondary address 0 or 7), graphic characters, wide and
    reversed text, dot graphics with repeat and dot positions.
  - *Epson FX-80*: black and white, 9 pins. Text styles, pitches, line spacing,
    tabs, margins, form length, graphics from 60 to 240 dots per inch; also the
    colours of the JX-80 (`ESC r`). It takes every byte as it is; with secondary
    address 7 it swaps capital and small letters for text from BASIC.
  - *Okimate 20*: colour, 24 dots high, 120 x 144 dots per inch. The ribbon starts
    at yellow with `ESC 25`, each carriage return goes on to magenta and cyan, and
    a line feed ends the colours. The Commodore version's codes and `ESC % O` of
    the IBM version.
- **Pages as**: PNG pictures (240 dots per inch), plain text, or the bytes as they
  came, for a real printer.
- **Carriage Return (Epson)**, only with that printer: *Feeds a Line* suits BASIC and also programs that
  send CR and LF. *Only Goes Back* is for programs that print twice over a line.
- F5, Printer, **Eject Page** (while the printer is on) stores the page and starts a new one.

A full page or a form feed starts the next file. An unfinished page is stored
after five seconds without data, and again when more was printed. The files are
`print-001.png` and so on; existing ones are never written over by a new page.

## Looking at the pages

The RAD's web page has a section "Printed pages" as soon as there is one or the
printer is on: small pictures, the newest first. Click one to see the whole page,
click that to see it in full size. Newer, Older, Download and Delete are above it.
A new page appears by itself a few seconds after it was printed. "Eject page"
stores a page that is not full yet.

The order comes from the files' dates, so it needs Network Time (F2, Clock);
without it the numbers decide.

The speed is that of the serial bus: a few hundred bytes a second. A whole colour
picture of the Okimate's test disk takes about 15 minutes.

## Beside other devices

The printer works with the internal drives, with real ones, and with both. A real
printer with the same number must be off. The emulated one only answers when it
is spoken to, or when it is alone on the bus, so most fast loaders do not meet it;
switch it off if a demo or game fails.

Not there: the MPS-801's own letter shapes (the letters are the free font of the
ROM-free kernel), Epson's proportional text, downloaded characters and other
countries' characters, and the Okimate's draft quality.

## Code

`machine/printer-bus.c` (bus, on the CPU's core), `machine/printer.c` (printers,
page, PNG; on core 0), `set_printer()` in `machine/pi/kernel.cpp`. PC tests:
`machine/host/printer_test.c TYPE OUTPUT ADDRESS FILE...`, and `--printer
TYPE,OUTPUT,NUMBER` of the PC program. Tested on the C64 with the Okimate 20's
factory test disk and with WordTsar 64 (Epson and MPS).
