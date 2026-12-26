# BASIC in 80 columns

BASIC can use the Kawari's 80 columns: the prompt, listings, directories and
programs that print text. 25 rows of 80 characters, 16 colours, both character
sets, reverse characters.

- Type `WIDTH 80` or `WIDTH 40`. It works in programs too: `10 WIDTH 80`.
- CTRL+X switches while you type, once 80 columns are in use (on a USB keyboard,
  Tab is the C64's CTRL). In a program: `PRINT CHR$(24)`.
- F2, Video, BASIC Columns: `80 (Kawari)` starts BASIC in 80 columns
  after every reset. The normal setting is 40.

It costs no memory: BASIC still has 38911 bytes free. Text is on the HDMI
picture.

## Programs for 40 columns

They get their 40-column screen by themselves, one picture (20 ms) after the first
sign of one: writes to the screen or colour memory, sprites, bitmaps, another
character set, other VIC-II settings, or Kawari modes of their own (WordTsar). Back
at BASIC's prompt the 80 columns return with the text. `WIDTH 40` stays until
`WIDTH 80`, CTRL+X or a reset.

- A program that only prints runs in 80 columns. If its layout needs 40, type
  `WIDTH 40` first.
- What a program printed right of column 40 is not on the 40-column screen, but
  comes back with the 80 columns if the row is still there.
- Freezers (Retro Replay, Action Replay 5 and 6, Super Snapshot 5) show their
  normal menus. After a restart from the menu the 80 columns come back at the
  prompt. A program that was running goes on in 40 columns until then.
  Action Replay 5 and 6 need the REU off (REU Size, None), as on any C64: both use
  `$DF00`. Retro Replay works with the REU on.
- JiffyDOS and DolphinDOS 2 work. A KERNAL with another screen editor stays at 40
  columns; the menu says so.
- `WIDTH=80` is a variable, as before.

## How it works

`machine/c80.c`. The KERNAL's screen editor knows lines of 80 characters already
(two rows of 40). With a few constants changed, such a line is one row. Its
accesses to the screen become two bytes, `$02` and a number, that the emulation
carries out in video memory (`$6000` text, `$6800` colours, `$7000` characters).
The left 40 columns are in the normal screen memory too, so a program can take over
at any time. The patches are made in the KERNAL the user supplies, when it runs;
none of its code is in this project. In 40 columns, with the menu setting on 40,
the KERNAL is the original; BASIC has two changed bytes at `$A9A5` for `WIDTH`. A
program that checks the BASIC ROM sees them.

PC program: `--80`. `DUMP80=file` writes the video memory for tests. The editor was
compared with an independent model: 18 random streams of 5000 to 9000 characters
and control codes, three KERNALs, 1, 4 and 48 MHz, all equal.
