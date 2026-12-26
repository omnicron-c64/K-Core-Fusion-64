# Network settings

F2, Network. Changes work after the next power-on.

- **IP Address from**: *The router (DHCP)* is the normal choice; F4 shows
  the address it gave. *These settings* uses a fixed address: four more lines
  appear, which start with the values that work now; take an address the router gives
  to no other device.
- **IP Address, Subnet Mask, Gateway, DNS Server**: for the fixed address.
  Without a gateway only the own network can be reached; without a DNS server
  no internet names are found (search, modem).
- **Name**: 1 to 15 letters, digits and hyphens, `kcore64` at first. The router
  gets it with DHCP. Windows computers in the same network find the RAD by it:
  `http://kcore64/`. Others only if the router knows the name. Two RADs need
  two names.

If a fixed address cannot work (wrong mask, gateway outside the network ...),
the menu says so, and the RAD takes the router's address until it is right.
The settings are on the SD card (`rad-kawari.cfg`, `net_...`). The addresses in
an Ultimate's `.cfg` file are not taken over: two devices would have the same.

Only the Pi's Ethernet port is used, not Wi-Fi.

Code: `machine/netaddr.c`, `net_settings()` and `name_step()` in
`machine/pi/kernel.cpp`. PC test: `machine/host/netaddr_test.c`.
