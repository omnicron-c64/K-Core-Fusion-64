/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: cartridge images (.crt) in the emulated memory map.
 * The 6510, RAM and VIC-II are emulated, so a cartridge is pure software:
 * the real C64's /GAME and /EXROM lines are never touched. */
#ifndef RK_CART_H
#define RK_CART_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Largest .crt accepted: EasyFlash, 1 MB of ROM plus chip headers. */
#define CART_MAX_FILE (1024u * 1024u + 128u * 16u + 64u)

/* Parse and attach a .crt image (copied). Returns 0, or -1 with a short
   reason in err. The C64 must be reset afterwards (c64_reset). */
int cart_attach_crt(const uint8_t *crt, unsigned bytes, char *err, unsigned err_len);
/* Remove the cartridge (takes effect at once; reset afterwards). */
void cart_detach(void);
/* CRT hardware type of the attached cartridge, or -1 for none. */
int cart_type(void);
/* Name from the .crt header ("" for none). */
const char *cart_name(void);
/* Short description of the type ("EasyFlash", ...). */
const char *cart_type_name(void);
/* Freezer cartridges (Action Replay, Retro Replay, Super Snapshot 5). */
int cart_is_freezer(void);
/* Press the freeze button (any core; acted on within 32 cycles). -1 if the
   cartridge has none. */
int cart_press_freeze(void);
/* GMod2's EEPROM, where games save. Size 0: this cartridge has none. The
   serial number changes with every write; copy the contents when it stands
   still. load: right after cart_attach_crt, before the C64 runs. rom_crc:
   CRC-32 of the ROM as it was in the file, to tell games apart. */
unsigned cart_eeprom_size(void);
uint32_t cart_eeprom_serial(void);
void cart_eeprom_get(uint8_t *to);
void cart_eeprom_load(const uint8_t *from);
uint32_t cart_rom_crc(void);
/* Cartridges with flash memory (EasyFlash, GMod2). keeps: EasyFlash games
   save there, so what changes has to be kept. The serial number changes with
   every write. export: the cartridge as it is now, as a .crt; out has room
   for CART_MAX_FILE bytes. 0: no flash. */
int cart_has_flash(void);
int cart_keeps_flash(void);
/* Which I/O area the cartridge uses: 1 = $DE00, 2 = $DF00, also when it is switched off just now. */
unsigned cart_io_uses(void);
/* What games saved, EEPROM or flash: 0 = nothing to keep; and its serial number. */
unsigned cart_save_size(void);
uint32_t cart_save_serial(void);
uint32_t cart_flash_serial(void);
unsigned cart_export_crt(uint8_t *out);
/* Current /GAME and /EXROM (1 = asserted) and ROML/ROMH banks, for /status. */
void cart_state(int *game, int *exrom, unsigned *roml_bank, unsigned *romh_bank);

#ifdef __cplusplus
}
#endif
#endif
