# SD card installer for Windows

One program, `K-Core Installer.exe`, with a K-Core release inside. It needs
Windows 10 or 11 and no administrator rights.

    python installer/build.py 3.29 path/to/kernel8-share-3.29.img
    build/installer/tests.exe build/installer/K-Core-Fusion-64-3.29.zip build/installer/work
    build/installer/window-tests.exe build/installer/ui

`build.py` takes only a share image that `tools/check_share.py` calls clean. It
uses the C# compiler of Windows itself and Python with Pillow for the icon.
`notes.txt` is the text shown for the version (three lines, or the Install
button is cut off); `config.txt` goes on new cards.

- `Card.cs`: everything that touches the card. Files are written under a
  temporary name, read back past the PC's cache, compared, then renamed;
  `config.txt`, which names the core, comes last.
- `Window.cs`: the window. `--folder DIR` offers a folder like a card, and
  `--backups DIR` puts the backups there: for tests.
- On the card: `kcore-VERSION.img` per version, `kcore/` with the settings
  last used with each, `config-before-kcore.txt` if there was another system.
- Backups on the PC: `Documents/K-Core Fusion 64/Backups`. They hold the
  network key and ROMs: never pass them on.
- It does not format cards.
