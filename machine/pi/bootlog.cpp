/* SPDX-License-Identifier: GPL-2.0-or-later
 * See bootlog.h. */
#include <circle/bcm2835.h>
#include <circle/memio.h>
#include <circle/synchronize.h>
#include <circle/dmacommon.h>
#include <circle/timer.h>
#include "bootlog.h"

/* 768 MB: far above the heap this kernel uses, below the GPU's memory. */
struct BootLog { u32 magic, count; struct { u32 step, us; } e[64]; };
static BootLog *const log = (BootLog *)0x30000000ul;
static const u32 MAGIC = 0x524b424c;
static bool dog;

static void feed()
{
    write32(ARM_PM_WDOG, ARM_PM_PASSWD | (15u << 16));
    write32(ARM_PM_RSTC, ARM_PM_PASSWD | (read32(ARM_PM_RSTC) & ARM_PM_RSTC_CLEAR) | ARM_PM_RSTC_REBOOT);
}
void boot_watchdog(bool on)
{
    dog = on;
    if (on) feed();
    else write32(ARM_PM_RSTC, ARM_PM_PASSWD | ARM_PM_RSTC_RESET);
}
void boot_mark(unsigned step)
{
    if (log->magic != MAGIC) { log->magic = MAGIC; log->count = 0; }
    const u32 n = log->count++;
    log->e[n & 63].step = step;
    log->e[n & 63].us = read32(ARM_SYSTIMER_CLO);
    CleanAndInvalidateDataCacheRange((u64)log, sizeof *log);
    if (dog) feed();
}
void boot_stop_sound_dma()
{
    const u32 to_hdmi = 0x7E808020;                 /* HDMI sound data register, bus address */
    for (unsigned ch = 0; ch < 15; ch++) {
        if (!(read32(ARM_DMACHAN_CS(ch)) & 1) || read32(ARM_DMACHAN_DEST_AD(ch)) != to_hdmi) continue;
        write32(ARM_DMACHAN_CS(ch), 1u << 31);      /* reset the channel */
        for (unsigned i = 0; i < 1000 && (read32(ARM_DMACHAN_CS(ch)) & (1u << 31)); i++) CTimer::SimpleusDelay(1);
        boot_mark(100 + ch);
    }
}
void boot_log(CString *out)
{
    CString t;
    const u32 n = log->magic == MAGIC ? log->count : 0;
    for (u32 i = n > 64 ? n - 64 : 0; i < n; i++) {
        t.Format("%u: step %u at %u ms\n", i, log->e[i & 63].step, log->e[i & 63].us / 1000);
        out->Append(t);
    }
}
