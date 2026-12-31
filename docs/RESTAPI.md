# The Ultimate's REST API

K-Core Fusion 64 answers the calls of the Ultimate's web interface for
programs, `/v1/...`. Tools and scripts made for an Ultimate 64, a C64 Ultimate
or an Ultimate II+ can send programs, disks and cartridges, read and write the
C64's memory, press keys and change settings here too.

## Switching it on

It is off at first. Menu: F2, Network:

- **Ultimate REST API**: Enabled.
- **API and FTP Password**: tools send it as `X-Password`, as with the Ultimate's
  network password. Without one, anyone in your network can use the API.

The menu saves both when it closes. The password is stored
as readable text in `rad-kawari.cfg` on the card, and it crosses the network
unencrypted, so take one that you use nowhere else.

Tools want an address: use the RAD's IP address or its name (`kcore64`).

    curl http://192.168.1.50/v1/info
    curl -X POST --data-binary @game.prg http://192.168.1.50/v1/runners:run_prg
    curl -X PUT "http://192.168.1.50/v1/drives/a:mount?image=/Usb0/games/disk.d64"
    curl -X PUT -H "X-Password: secret" http://192.168.1.50/v1/machine:reset

Web pages of other sites cannot use the API through your browser: requests
that name another site, or reach the RAD under a foreign domain name, get 403.

## Calls

| Call | Here |
|---|---|
| `GET version`, `info`, `help` | `product` is "K-Core Fusion 64"; there is no FPGA, so its versions are 0 |
| `GET drives`; `PUT drives/{a,b}:mount`, `reset`, `remove`, `on`, `off`, `unlink`; `POST drives/{a,b}:mount` | The two internal drives. Images: `.d64`, `.g64`, `.d81`, and also `.d8h`, `.img`, `.ima`, `.imd` |
| `PUT drives/{a,b}:set_mode` | Only what the drive is already: it becomes a 1541 or 1581 by itself, as the disk needs it |
| `PUT`, `POST runners:load_prg`, `run_prg`, `run_crt`, `sidplay`, `modplay` | An attached cartridge is removed first. `modplay` also takes OctaMED files |
| `PUT machine:reset`, `reboot`, `pause`, `resume`, `menu_button` | |
| `GET machine:readmem`, `PUT`, `POST machine:writemem` | Memory as the program sees it at that moment |
| `GET machine:menu_screen`, `heap`, `debugreg` | |
| `GET`, `POST machine:input` | Keys and both joysticks, also in the menu. `fire2` and `fire3` are the second and third button on the paddle inputs |
| `GET`, `PUT`, `POST configs`, `load_from_flash`, `save_to_flash`, `reset_to_default` | The settings both machines have (below) |
| `PUT streams/{video,audio,palette}:start`, `stop` | [STREAMS.md](STREAMS.md); `palette` is only here |
| `GET files/{path}:info`, `PUT files/{path}:create_d64`, `create_d81` | |

These answer 501 "not supported": `streams/debug`,
`machine:poweroff`, `measure`, `PUT debugreg`, `drives:load_rom`,
`create_d71`, `create_dnp`, and 1571 disks.

Paths are the Ultimate's: `/SD`, `/Flash`, `/Temp`, `/Usb0` to `/Usb3`. In the
top folder of the SD card only programs, disks, tunes and cartridges can be
read, never the RAD's own files, nor `Flash/config/ftp.json` with its passwords.

## Differences

- **Disks.** What a program writes to a disk that was mounted with
  `mode=readwrite` (as without a mode) goes to the image file when the drive's
  motor stops, and at the latest when the disk is removed. With `readonly` the
  disk is write-protected; with `unlinked` writes are accepted but dropped. A disk
  from the menu or the web page that has unsaved changes is not replaced: the
  answer is 403, save it in the menu first.
- Uploaded disks are kept in `/Temp/upload` until the power goes off.
- `create_d64` with more than 35 tracks makes a file of that size; the
  directory's block list covers 35 tracks.
- `sidplay`: a `.ssl` file with song lengths is accepted and not used. Lengths
  come from the High Voltage SID Collection's list if it is on a drive.
- `readmem` does not disturb the chips: registers that cannot be read show
  what was written last, or $FF.
- `save_to_flash` writes all settings, also when a category is given.

## Settings

Categories and names are those of the Ultimate, and values mean the same as in
`.cfg` files ([CFG-FILES.md](CFG-FILES.md)): Audio Mixer (UltiSID volumes and
positions, drive sound), UltiSID Configuration (filter curves: 6581 or 8580),
SID Addressing, U64 Specific Settings (Turbo Control, CPU Speed, Badline
Timing), C64 and Cartridge Settings (REU, Ultimate Audio, Command Interface),
Drive A and B Settings (Drive, Drive Bus ID).

Changes work at once and last until the power goes off, unless
`configs:save_to_flash` stores them.

## Tests

`machine/host/rest_test.py` with `rest_test.cpp` sends every call to the API
code on a PC. The answers were compared with a C64 Ultimate (firmware 1.2.1), and
the calls were run on a C64G with the RAD.
