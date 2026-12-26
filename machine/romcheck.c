/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Which drive ROM is this, and is the copy right? Only checksums here, no ROMs. */
#include "romcheck.h"
#include <string.h>

static const struct { uint32_t crc; const char *what; } known[] = {
    { 0x718d42b1, "1540 (325303-01)" },     { 0x57224cde, "1541 (901229-05)" },
    { 0x899fa3c5, "1541-II (251968-03)" },  { 0x5a0c7937, "1570 (315090-01)" },
    { 0x5755bae3, "1571 (310654-05)" },     { 0xf24efcc4, "1571CR (318047-01)" },
    { 0xa9011b84, "1581 (318045-02)" },
};
static uint32_t crc32_of(const uint8_t *d, unsigned n)
{
    uint32_t c = ~0u;
    while (n--) { c ^= *d++; for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0); }
    return ~c;
}
/* The drive's own test at power-on: all bytes added, with the carry. */
static unsigned sum_of(const uint8_t *d, unsigned n)
{
    unsigned s = 0;
    while (n--) { s += *d++; if (s > 255) s -= 255; }
    return s;
}
/* The last letter of a name can have bit 7 set. */
static int has(const uint8_t *d, unsigned n, const char *t)
{
    const unsigned l = (unsigned)strlen(t);
    for (unsigned i = 0; i + l <= n; i++) {
        unsigned k = 0;
        while (k < l && (d[i + k] & 0x7f) == (uint8_t)t[k]) k++;
        if (k == l) return 1;
    }
    return 0;
}
/* drive-XXXXXXXX.rom */
void romcheck_other_name(romcheck *r)
{
    strcpy(r->file, "drive-00000000.rom");
    for (int i = 0; i < 8; i++) r->file[6 + i] = "0123456789ABCDEF"[r->crc >> (28 - 4 * i) & 15];
}
int romcheck_look(const uint8_t *d, unsigned first, unsigned lo, unsigned hi, romcheck *r, const char **why)
{
    memset(r, 0, sizeof *r);
    r->rom = d; r->bytes = first == 0x80 ? 32768 : 16384;
    /* A 1541 with something else at $8000, such as more RAM. */
    if (r->bytes == 32768 && !has(d, 32768, "157") && !has(d, 32768, "158") && sum_of(d + 0x4000, 8192) == 0xc0 && sum_of(d + 0x6000, 8192) == 0xe0) {
        r->rom = d + 0x4000; r->bytes = 16384; lo = 0;
    }
    if (lo || hi) { *why = "THE TWO READS ARE NOT THE SAME.\rNOTHING WAS SAVED. PLEASE TRY AGAIN."; return -1; }
    const uint8_t *v = r->rom + r->bytes - 4;       /* RESET must point into the ROM */
    const unsigned reset = v[0] | v[1] << 8;
    if (reset < 0x10000 - r->bytes || reset >= 0xfffa) { *why = "THIS DRIVE DOES NOT SHOW ITS ROM.\rNOTHING WAS SAVED."; return -1; }
    r->crc = crc32_of(r->rom, r->bytes);
    const int jiffy = has(r->rom, r->bytes, "JIFFY");
    if (r->bytes == 16384) {
        r->proven = sum_of(r->rom, 8192) == 0xc0 && sum_of(r->rom + 8192, 8192) == 0xe0;
        if (r->proven || has(r->rom, r->bytes, "1541")) r->drive = 1541;
    } else r->drive = has(r->rom, r->bytes, "1581") ? 1581 : has(r->rom, r->bytes, "1571") || has(r->rom, r->bytes, "1570") ? 1571 : 0;
    r->what = r->drive == 1541 ? "1541" : r->drive == 1571 ? "1571" : r->drive == 1581 ? "1581" : "UNKNOWN DRIVE";
    if (jiffy) r->what = r->drive == 1541 ? "1541 JIFFYDOS" : r->drive == 1571 ? "1571 JIFFYDOS" : r->drive == 1581 ? "1581 JIFFYDOS" : "JIFFYDOS";
    for (unsigned i = 0; i < sizeof known / sizeof *known; i++) if (known[i].crc == r->crc) { r->what = known[i].what; r->proven = 1; }
    /* Only a proven, normal ROM gets the name that is used without asking. */
    if (r->drive && (jiffy || r->proven)) {
        strcpy(r->file, r->drive == 1541 ? "1541" : r->drive == 1571 ? "1571" : "1581");
        strcat(r->file, jiffy ? "-jiffydos.rom" : ".rom");
    } else romcheck_other_name(r);
    return 0;
}
