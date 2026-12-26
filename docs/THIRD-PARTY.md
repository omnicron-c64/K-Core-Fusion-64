# Other people's work in the kernel

The kernel as a whole is under the GNU GPL version 3 (see `COPYING`).
Whoever gets a kernel image is entitled to the source code it was built from.

| Part | From | Licence |
|---|---|---|
| Bare-metal environment (network, USB, SD, HDMI) | Circle, Rene Stange | GPL 3 or later |
| C64 bus access | RAD, Carsten Dachsbacher | GPL 3 or later |
| 6510, CIA, VIC-II, 1541 and 1581 (with WD1772) and drive sounds; REU, cartridges, modem chip and printers follow it | VICE, the VICE team | GPL 2 or later |
| Kawari graphics | VIC-II Kawari, Randy Rossi, by way of our VICE tree | GPL 2 or later |
| Start stub on the SD card (`rad-prefetch.bin`, source in `machine/pi/stub`) | Raspberry Pi (Trading) Ltd., Stephen Warren; changed for RAD by Carsten Dachsbacher | BSD style, in the file |
| Emulated SID | reSID, Dag Lem | GPL 2 or later |
| File system | FatFs, ChaN | BSD style |
| Font used until the C64's own is read and in printed pages (`machine/plainfont.h`) | `glcdfont` of the Adafruit GFX library | BSD, below |

Files without a license line of their own are part of K-Core Fusion 64: GPL 2 or
later in `machine/compat`, `machine/kawari` and `machine/host`, GPL 3 or later
elsewhere.

Not in the source, but on an SD card made by the installer: the Raspberry Pi's
start files (`bootcode.bin`, `start*.elf`, `fixup*.dat`), Copyright (c) Broadcom
and Raspberry Pi, under their own license, which comes with the installer.
They may be passed on for use with a Raspberry Pi only.

Font: Copyright (c) 2012 Adafruit Industries. All rights reserved.
Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:
redistributions of source code must retain the above copyright notice, this
list of conditions and the following disclaimer; redistributions in binary
form must reproduce the above copyright notice, this list of conditions and
the following disclaimer in the documentation and/or other materials provided
with the distribution. THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND
CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR
CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER
IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.
