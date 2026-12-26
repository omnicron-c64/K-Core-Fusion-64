# Online search

Press F6 in the menu. Fill in a name, group, handle or event, choose from the
lists the server offers (type, category, ...), and start the search. RETURN on
a result shows its files. RETURN on a file downloads it to `Temp/search/` and
opens the usual actions: run, mount, or keep it with "Copy to...". Temp is
empty after a restart.

## Servers

"K-Core Community" is the project's own server: the programs and disks of the
community files on [kcore64.com](https://kcore64.com/files.html), also those
inside ZIP files. It is the first server of a new list. In a list you already
have, RETURN on "Server" offers "Add K-Core Community".

The search works with any server that has the interface of Assembly64's public
API over plain HTTP, for example a home server such as
[Spiffy's Home Assembly 64](https://github.com/spiffycrew/Spiffy_Home_Assembly_64),
a Python script that offers a folder of C64 files. Encrypted connections
(https) are not supported.

RETURN on "Server" chooses, adds, changes or removes one. The list is in
`Flash/config/server.json` (on the SD card: `flash/config/server.json`), laid
out as in the Ultimate Community Edition:

```json
{
  "assembly64": [
    { "name": "K-Core Community", "host": "kcore64.com", "port": 80, "client-id": "K-Core" },
    { "name": "Home", "host": "my-pc", "port": 8000 },
    { "name": "Assembly64", "host": "hackerswithstyle.se", "port": 80, "client-id": "..." }
  ]
}
```

`host` is a name or an IP number. These may be left out:

| Key | Without it |
|---|---|
| `name` | the host |
| `port` | 80 |
| `client-id` | none is sent |
| `url-search` | `/leet/search/aql/0/100?query=` |
| `url-patterns` | `/leet/search/aql/presets` |
| `url-entries` | `/leet/search/entries` |
| `url-download` | `/leet/search/bin` |

`/0/100` in the search address means "from result 0, 100 at a time"; the menu
then offers more results page by page, up to 500.

Assembly64 answers only client IDs it knows. Ask its makers for one, and do
not use another program's. The server costs them money; they take donations.
