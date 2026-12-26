/* SPDX-License-Identifier: GPL-2.0-or-later
 * FatFs drives: 0 = SD card, 1 = RAM disk (TEMP), 2-5 = USB sticks.
 * Everything runs on core 0. A stick that stops answering is dropped, so
 * that a later bus scan (usbwatch.cpp) can find it, or another one, again. */
#include <fatfs/ff.h>
#include <fatfs/diskio.h>
#include <circle/device.h>
#include <circle/devicenameservice.h>
#include <circle/util.h>
#include <circle/timer.h>
#include <circle/string.h>
#include <circle/genericlock.h>
#include "volumes.h"

static const char *const names[FF_VOLUMES] = { "emmc1", nullptr, "umsd1", "umsd2", "umsd3", "umsd4" };
static CDevice *dev[FF_VOLUMES];
static u8 *ram;
unsigned vol_usb_errors;
/* Written since the last "store everything now"; how often it was refused. */
vol_retry_stats vol_retry;
static bool unsaved[FF_VOLUMES];
static u8 refused[FF_VOLUMES];
vol_store_stats vol_store;
static u8 bounce[32768] __attribute__((aligned(64)));
/* While a driver waits, other tasks run (NO_BUSY_WAIT). FatFs only locks each
   drive by itself, but the buffer above is shared, and so are a stick's
   position and its commands: one access at a time. */
struct one_access {
    static CGenericLock &lock() { static CGenericLock l; return l; }
    one_access() { lock().Acquire(); }
    ~one_access() { lock().Release(); }
};

static void removed(CDevice *, void *ctx) { *static_cast<CDevice **>(ctx) = nullptr; }
static CDevice *find(unsigned d)
{
    return names[d] ? CDeviceNameService::Get()->GetDevice(names[d], TRUE) : nullptr;
}
static void drop(unsigned d)
{
    vol_usb_errors++;
    CDevice *p = dev[d];
    dev[d] = nullptr;
    if (p) p->RemoveDevice();
}

static bool sector(CDevice *p, u32 n)
{
    p->Seek(u64(n) * 512);
    return p->Read(bounce, 512) == 512;
}

/* GPT sticks: FatFs only knows the old partition table, so it is shown the
   first FAT or exFAT partition as if that were the whole drive. base[] is its start.
   A normal data partition is preferred to a small EFI system partition. */
static u32 base[FF_VOLUMES];
static u32 le32(const u8 *p) { return u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24; }
static bool is_fat(const u8 *s)
{
    if (s[510] == 0x55 && s[511] == 0xaa && !memcmp(s + 3, "EXFAT   ", 8)) return true;
    return s[510] == 0x55 && s[511] == 0xaa && (s[0] == 0xeb || s[0] == 0xe9)
        && (!memcmp(s + 82, "FAT32   ", 8) || !memcmp(s + 54, "FAT1", 4));
}
/* Start sectors of the partitions, at most max. 0 = no GPT. */
static unsigned gpt_list(CDevice *p, u32 *start, bool *efi, unsigned max)
{
    static const u8 efi_type[16] = { 0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b };
    if (!sector(p, 0) || bounce[510] != 0x55 || bounce[511] != 0xaa || bounce[446 + 4] != 0xee) return 0;
    if (!sector(p, 1) || memcmp(bounce, "EFI PART", 8) || le32(bounce + 76)) return 0;
    const u32 table = le32(bounce + 72), size = le32(bounce + 84);
    u32 count = le32(bounce + 80);
    if (size != 128) return 0;
    if (count > 128) count = 128;
    unsigned n = 0;
    for (u32 i = 0; i < count && n < max; i++) {
        if (i % 4 == 0 && !sector(p, table + i / 4)) return n;
        const u8 *e = bounce + i % 4 * 128;
        bool used = false;
        for (int j = 0; j < 16; j++) used |= e[j] != 0;
        if (!used || le32(e + 36)) continue;            /* free, or beyond 2 TB */
        efi[n] = !memcmp(e, efi_type, 16);
        start[n++] = le32(e + 32);
    }
    return n;
}
static u32 find_base(CDevice *p)
{
    u32 start[16]; bool efi[16];
    const unsigned n = gpt_list(p, start, efi, 16);
    for (int pass = 0; pass < 2; pass++)
        for (unsigned i = 0; i < n; i++)
            if (efi[i] == (pass == 1) && sector(p, start[i]) && is_fat(bounce)) return start[i];
    return 0;
}

bool vol_ram_start(void)
{
    if (!ram) ram = new u8[VOL_RAM_BYTES];
    return ram != nullptr;
}
bool vol_present(unsigned d)
{
    return d == VOL_TEMP ? ram != nullptr : d < FF_VOLUMES && find(d) != nullptr;
}
bool vol_opened(unsigned d) { return d < FF_VOLUMES && dev[d] != nullptr; }
bool vol_test_read(unsigned d)
{
    static u32 pos;
    one_access only;
    CDevice *p = d < FF_VOLUMES ? find(d) : nullptr;
    if (!p) return false;
    p->Seek(pos);
    pos = (pos + sizeof bounce) & (VOL_RAM_BYTES - 1);
    if (p->Read(bounce, sizeof bounce) == int(sizeof bounce)) return true;
    if (d >= VOL_USB0) { if (!dev[d]) dev[d] = p; drop(d); }
    return false;
}

static void text8(char *out, const u8 *in)
{
    for (int i = 0; i < 8; i++) out[i] = in[i] >= 0x20 && in[i] < 0x7f && in[i] != '"' && in[i] != '\\' ? char(in[i]) : '.';
    out[8] = 0;
}
/* Entry 0 with start 0 and no type: the stick has no partition table. */
bool vol_describe(unsigned d, vol_format *f)
{
    memset(f, 0, sizeof *f);
    one_access only;
    CDevice *p = d < FF_VOLUMES ? find(d) : nullptr;
    if (!p || !sector(p, 0)) return false;
    f->signature = bounce[510] == 0x55 && bounce[511] == 0xaa;
    text8(f->oem[0], bounce + 3); text8(f->fat32[0], bounce + 82);
    const bool plain = bounce[0] == 0xeb || bounce[0] == 0xe9;
    if (plain) return true;
    for (int i = 0; i < 4; i++) {
        const u8 *e = bounce + 446 + 16 * i;
        f->type[i] = e[4];
        f->start[i] = u32(e[8]) | u32(e[9]) << 8 | u32(e[10]) << 16 | u32(e[11]) << 24;
    }
    bool efi[4];
    u32 start[4];
    const unsigned n = gpt_list(p, start, efi, 4);
    f->gpt = u8(n);
    for (unsigned i = 0; i < n; i++) { f->type[i] = efi[i] ? 0xef : 0x07; f->start[i] = start[i]; }
    for (int i = 0; i < 4; i++)
        if (f->type[i] && sector(p, f->start[i])) { text8(f->oem[i], bounce + 3); text8(f->fat32[i], bounce + 82); }
    return true;
}

DSTATUS disk_status(BYTE d)
{
    if (d == VOL_TEMP) return ram ? 0 : STA_NOINIT;
    return d < FF_VOLUMES && dev[d] ? 0 : STA_NOINIT;
}
DSTATUS disk_initialize(BYTE d)
{
    if (d >= FF_VOLUMES) return STA_NOINIT;
    if (d == VOL_TEMP) return ram ? 0 : STA_NOINIT;
    one_access only;
    if (!dev[d]) {
        dev[d] = find(d);
        unsaved[d] = false; refused[d] = 0;
        if (dev[d]) dev[d]->RegisterRemovedHandler(removed, &dev[d]);
        base[d] = dev[d] && d >= VOL_USB0 ? find_base(dev[d]) : 0;
    }
    return dev[d] ? 0 : STA_NOINIT;
}

static DRESULT transfer(BYTE d, BYTE *buf, LBA_t sector, UINT count, bool write)
{
    if (d >= FF_VOLUMES) return RES_PARERR;
    if (d == VOL_TEMP) {
        if (!ram) return RES_NOTRDY;
        if (sector >= VOL_RAM_BYTES / 512 || count > VOL_RAM_BYTES / 512 - sector) return RES_PARERR;
        if (write) memcpy(ram + sector * 512, buf, count * 512); else memcpy(buf, ram + sector * 512, count * 512);
        return RES_OK;
    }
    one_access only;
    /* The drivers use DMA: whole, aligned buffers only. */
    const bool direct = (reinterpret_cast<uintptr>(buf) & 63) == 0;
    while (count) {
        if (!dev[d]) return RES_NOTRDY;
        const UINT n = direct ? count : count > sizeof bounce / 512 ? UINT(sizeof bounce / 512) : count;
        const int bytes = int(n * 512);
        u8 *p = direct ? buf : bounce;
        if (write && !direct) memcpy(p, buf, size_t(bytes));
        if (write) unsaved[d] = true;
        int r;
        /* The SD driver sets the card up again after an error, but does not
           repeat the access; the stick driver does that itself. */
        for (unsigned tries = 0; ; tries++) {
            dev[d]->Seek((u64(base[d]) + sector) * 512);
            r = write ? dev[d]->Write(p, size_t(bytes)) : dev[d]->Read(p, size_t(bytes));
            if (r == bytes) { if (tries) vol_retry.helped++; break; }
            if (d >= VOL_USB0) { drop(d); return RES_ERROR; }
            vol_retry.errors++; vol_retry.sector = u32(sector); vol_retry.count = n; vol_retry.write = write;
            if (tries == 5) { vol_retry.gave_up++; return RES_ERROR; }
            CTimer::SimpleMsDelay(tries * 20);
        }
        if (!write && !direct) memcpy(buf, p, size_t(bytes));
        buf += bytes; sector += n; count -= n;
    }
    return RES_OK;
}
DRESULT disk_read(BYTE d, BYTE *buf, LBA_t sector, UINT count) { return transfer(d, buf, sector, count, false); }
DRESULT disk_write(BYTE d, const BYTE *buf, LBA_t sector, UINT count) { return transfer(d, const_cast<BYTE *>(buf), sector, count, true); }
/* After every closed, renamed or deleted file. A stick that refuses this
   three times in a row is not asked again: its writes still worked. */
static DRESULT store(BYTE d)
{
    if (d < VOL_USB0 || d >= FF_VOLUMES || !unsaved[d]) return RES_OK;
    if (!dev[d]) return RES_NOTRDY;
    if (refused[d] < 3) {
        const unsigned t = CTimer::GetClockTicks();
        one_access only;
        if (!dev[d]) return RES_NOTRDY;
        const int r = dev[d]->Write(bounce, 0);
        const unsigned us = CTimer::GetClockTicks() - t;
        if (us > vol_store.max_us) vol_store.max_us = us;
        if (r < 0) { vol_store.failed++; drop(d); return RES_ERROR; }
        if (r) { vol_store.refused++; refused[d]++; } else { vol_store.done++; refused[d] = 0; }
    }
    unsaved[d] = false;
    return RES_OK;
}
/* FatFs met an internal error (see fatfs.sh): keep the last places, and for
   a wrong cluster compare FatFs's copy of that sector with the drive. */
char ff_notes[1600];
extern "C" int ff_xnote(int line, FATFS *fs, DWORD ofs, LBA_t sect, const BYTE *ent)
{
    static u8 again[512] __attribute__((aligned(64)));
    static unsigned n;
    CString t, h;
    unsigned diff = 0, first = 0, last = 0;
    if (disk_read(fs->pdrv, again, sect, 1) != RES_OK) diff = 9999;
    else for (unsigned i = 0; i < 512; i++) if (again[i] != fs->win[i]) { if (!diff++) first = i; last = i; }
    t.Format("x%u: line %d drive %u ofs %u sector %u window %u dirty %u differs %u (%u-%u)\n", ++n, line, fs->pdrv, ofs, unsigned(sect), unsigned(fs->winsect), fs->wflag, diff, first, last);
    const unsigned o = ofs % 512 & ~31u, d = diff && diff < 9999 ? first & ~31u : o;
    const u8 *p[5] = { ent, fs->win + o, again + o, fs->win + d, again + d };
    for (unsigned k = 0; k < 5; k++) { for (unsigned i = 0; i < 32; i++) { h.Format("%02X", p[k][i]); t.Append(h); } t.Append("\n"); }
    if (strlen(ff_notes) + t.GetLength() < sizeof ff_notes) strcat(ff_notes, t);
    return 0;
}
extern "C" int ff_note(int line, FATFS *fs, DWORD clst, DWORD sclust, QWORD size, DWORD stat, DWORD cont, DWORD frag, DWORD val)
{
    static unsigned n;
    CString t;
    if (fs) {
        static u8 again[512] __attribute__((aligned(64)));
        unsigned diff = 0, first = 0;
        const bool dirty = fs->wflag;
        if (disk_read(fs->pdrv, again, fs->winsect, 1) != RES_OK) diff = 9999;
        else for (unsigned i = 0; i < 512; i++) if (again[i] != fs->win[i]) { if (!diff++) first = i; }
        const unsigned o = clst * 4 % 512;
        t.Format("%u: line %d drive %u type %u cluster %u of %u, start %u size %u stat %u cont %u frag %u val %u; window %u (fat %u) dirty %u, differs %u from %u, %02X%02X%02X%02X/%02X%02X%02X%02X\n",
                 ++n, line, fs->pdrv, fs->fs_type, clst, fs->n_fatent, sclust, unsigned(size), stat, cont, frag, val, unsigned(fs->winsect), unsigned(fs->fatbase), dirty, diff, first,
                 fs->win[o + 3], fs->win[o + 2], fs->win[o + 1], fs->win[o], again[o + 3], again[o + 2], again[o + 1], again[o]);
        if (strlen(ff_notes) + t.GetLength() < sizeof ff_notes) strcat(ff_notes, t);
    } else if (line != 0) { static int last; if (line != last && strlen(ff_notes) < sizeof ff_notes - 40) { last = line; t.Format("%u: line %d\n", ++n, line); strcat(ff_notes, t); } }
    return 0;
}
DRESULT disk_ioctl(BYTE d, BYTE cmd, void *buf)
{
    switch (cmd) {
    case CTRL_SYNC: return store(d);
    case GET_SECTOR_SIZE: *static_cast<WORD *>(buf) = 512; return RES_OK;
    case GET_BLOCK_SIZE: *static_cast<DWORD *>(buf) = 1; return RES_OK;
    case GET_SECTOR_COUNT:                                 /* only for formatting the RAM disk */
        if (d != VOL_TEMP) return RES_PARERR;
        *static_cast<LBA_t *>(buf) = VOL_RAM_BYTES / 512;
        return RES_OK;
    }
    return RES_PARERR;
}
