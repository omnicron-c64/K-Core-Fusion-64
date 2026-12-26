# FTP client

(The RAD's drives for other computers: [FTP-SERVER.md](FTP-SERVER.md).)

*Since 3.22.* **FTP** in the menu's list of drives (next to Temp, SD and USB)
shows your servers as folders. Open one and use it like a drive.

## Adding a server

Open **FTP**, press RETURN on **Add a Server** and fill in:

| | |
|-|-|
| Name | What the list calls it. Empty: its address |
| Address | A name or an IP number. `ftp://host:port/folder` works too |
| Port | 21, unless the server uses another one |
| User, Password | Leave the user empty to log in as anonymous |
| Folder | Where to start. Empty: where the server puts you |

RETURN on a server: Open, Edit, Remove. Up to 16 servers.

They are in `Flash/config/ftp.json` on the SD card:

```json
{ "ftp": [ { "name": "My PC", "host": "192.168.1.20", "port": 21,
             "user": "me", "password": "secret", "path": "/c64" } ] }
```

**The password is readable text there**, and FTP sends it unprotected through the
network. Do not use one that you also use elsewhere.

## What it does

- **Copy to...** both ways, files and whole folders, with a percentage. Files
  that are already there: Keep, Replace or Stop.
- **Run, Load, Mount, View** and the rest: the menu gets the file into
  `Temp/ftp` first and uses it there. Changes to a mounted disk stay in Temp:
  copy the disk back to keep them.
- **Rename** and **Delete**, also whole folders, after a question.
- **RUN/STOP** cancels. An upload goes to `NAME.part` and gets its name when it
  is complete, so a broken transfer leaves the old file as it was. The half
  file is deleted. (A server that cannot rename gets the file directly; there a
  broken transfer can cost the old one.)

## Limits

- Plain FTP, passive mode. No FTPS, no SFTP.
- From server to server only by way of Temp or a card.
- The list shows 512 files of a folder, with names up to 63 characters. Copying
  the whole folder takes all of them.
- Letters with accents are shown without them, and copies here are named like
  that. What the RAD's drives do not allow in names becomes `_`.
- Links to folders can be opened, but are left out when a folder is copied.
- New disks, saved memory and pictures go to the RAD's own drives.

## Tests

`machine/host/ftp_test.c` checks the server's answers and lists.
`machine/host/ftp_menu_test.py` runs the real menu against
`machine/host/ftp_server.py`, a small server with the faults of real ones:
old list formats, no renaming, wrong addresses, full disks, broken transfers.
