# FTP server

*Since 3.23.* Other computers can use the RAD's drives with any FTP program:
FileZilla, WinSCP, Windows Explorer, curl.

(The other direction, servers in the RAD's menu: [FTP.md](FTP.md).)

## Switching it on

It is off at first. Menu: **F2, Network**:

- **FTP Server**: Enabled.
- **API and FTP Password**: the REST API uses the same one. The user name does
  not matter. Without a password anyone in your network can change your files.

Then open `ftp://kcore64/` or `ftp://` and the RAD's IP address, port 21, plain
FTP without encryption. The drives are the folders `/SD`, `/Flash`, `/Temp` and
`/USB0` to `/USB3`.

    curl -u c64:password -T game.d64 ftp://192.168.1.50/Temp/
    curl -u c64:password ftp://192.168.1.50/SD/games/

The password is readable text in `rad-kawari.cfg` on the card, and FTP sends it
unprotected. Take one that you use nowhere else, and do not open the port to the
internet.

## What it does

- Up and down, also going on with a broken transfer; new folders, rename, move
  on the same drive, delete.
- An upload is `NAME.part` until it is complete. When the connection breaks, the
  half file goes away and an older file with that name stays. (Not when a
  program continues an older file: that goes into the file itself.)
- Up to six connections at once, passive (data ports 50000 to 50999) or active.
- Names in UTF-8; the drives take the letters of the DOS character set 850.
- The C64 goes on running at full speed, and the menu can be open.
- Measured on a Pi 3B+: 3 to 4 MB/s, about 30 small files a second up and 13
  down.

## Limits

- While the C64 loads from a **real** drive, the RAD's network is silent.
  Transfers wait and go on afterwards.
- In the top folder of the SD card only folders, programs, disks, tunes and
  cartridges are shown and can be changed, never the RAD's own files. Nobody
  can read `Flash/config/ftp.json`, which has your passwords of other servers.
- A file is never replaced by renaming another one: delete it first.
- A disk that is mounted is not changed by a new image file: mount it again.
- No encryption (FTPS, SFTP).

## Tests

`machine/host/ftpd_test.cpp` is the same server on a PC, and
`machine/host/ftpd_test.py` tests it, or a RAD in `/Temp/ftpdtest`. Tested on
the RAD with Python's ftplib, curl and the `ftp` program of Windows (active
mode).

Two faults of Circle came up, both repaired by `tools/build_machine.sh`: a
waiting connection did not store its protocol, and a single byte that was sent
stayed in the queue, so that the connection never closed. `GET /tcp` shows how
many connections there are in each state.
