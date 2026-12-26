/* SPDX-License-Identifier: GPL-2.0-or-later
 * Notices USB sticks being plugged in and pulled out.
 *
 * Circle's own plug-and-play keeps a request open on every hub all the time.
 * Here core 0 asks one port at a time for its status, only when no serial
 * transfer is running: one short control message each time. */
#include <circle/usb/usbhcidevice.h>
#include <circle/usb/usbstandardhub.h>
#include <circle/usb/usbhub.h>
#include <circle/devicenameservice.h>
#include <circle/util.h>
#include <circle/timer.h>
#include "usbwatch.h"

usbwatch_stats usbwatch;
/* Removals with a transfer still under way; those stopped by hand (circle-usb-cancel.h). */
volatile unsigned usb_cancel_busy, usb_cancel_forced;
static const unsigned HUBS = 4;                  /* the Pi 3B+ has two built in */
static struct { CUSBStandardHub *hub; u8 ports; u16 fixed; } hubs[HUBS + 1];
static u16 seen[HUBS + 1][USB_HUB_MAX_PORTS][2];  /* last status; every change bit so far */
static unsigned hub_no = 1, port_no;             /* next port to ask */
static u8 buf[64] __attribute__((aligned(64)));

static int msg(CUSBStandardHub *h, u8 type, u8 request, u16 value, u16 index, unsigned len)
{
    return h->GetHost()->ControlMessage(h->GetEndpoint0(), type, request, value, index, len ? buf : nullptr, len);
}
static bool port_status(CUSBStandardHub *h, unsigned port, u16 *status, u16 *change)
{
    if (msg(h, REQUEST_IN | REQUEST_CLASS | REQUEST_TO_OTHER, GET_STATUS, 0, u16(port + 1), 4) != 4) { usbwatch.errors++; return false; }
    *status = u16(buf[0] | buf[1] << 8);
    *change = u16(buf[2] | buf[3] << 8);
    return true;
}
static void clear(CUSBStandardHub *h, unsigned port, u16 feature)
{
    if (msg(h, REQUEST_OUT | REQUEST_CLASS | REQUEST_TO_OTHER, CLEAR_FEATURE, feature, u16(port + 1), 0) < 0) usbwatch.errors++;
}

/* A hub seen for the first time: its devices were just set up, so the
   changes it still reports are old. */
static void learn(unsigned n, CUSBStandardHub *h)
{
    hubs[n].hub = h; hubs[n].ports = 0; hubs[n].fixed = 0;
    if (!h) return;
    const int r = msg(h, REQUEST_IN | REQUEST_CLASS, GET_DESCRIPTOR, DESCRIPTOR_HUB << 8, 0, 8);
    if (r < 8) { usbwatch.errors++; return; }
    hubs[n].ports = buf[2] < USB_HUB_MAX_PORTS ? buf[2] : u8(USB_HUB_MAX_PORTS);
    hubs[n].fixed = buf[7];
    for (unsigned p = 0; p < hubs[n].ports; p++) {
        u16 st, chg;
        if (!port_status(h, p, &st, &chg)) continue;
        seen[n][p][0] = st; seen[n][p][1] = 0;
        if ((chg & C_PORT_CONNECTION__MASK)) clear(h, p, C_PORT_CONNECTION);
    }
}

usbwatch_event usb_watch_step(void)
{
    if (hub_no > HUBS) { hub_no = 1; port_no = 0; usbwatch.rounds++; }
    CUSBStandardHub *h = static_cast<CUSBStandardHub *>(CDeviceNameService::Get()->GetDevice("uhub", hub_no, FALSE));
    if (h != hubs[hub_no].hub) learn(hub_no, h);
    if (!h || port_no >= hubs[hub_no].ports) { hub_no++; port_no = 0; return USBWATCH_NEXT; }
    const unsigned p = port_no++;
    if (hubs[hub_no].fixed >> (p + 1) & 1) return USBWATCH_NEXT;   /* soldered on: network, second hub */
    u16 st, chg;
    if (!port_status(h, p, &st, &chg)) return USBWATCH_NONE;
    seen[hub_no][p][0] = st; seen[hub_no][p][1] |= chg;
    if (!(chg & C_PORT_CONNECTION__MASK)) return USBWATCH_NONE;
    clear(h, p, C_PORT_CONNECTION);
    if (chg & C_PORT_ENABLE__MASK) clear(h, p, C_PORT_ENABLE);
    usbwatch.changes++;
    /* Whatever was in this port is gone, even if something is there now. */
    if (!h->RemoveDevice(p)) usbwatch.errors++;
    return st & PORT_CONNECTION__MASK ? USBWATCH_ADDED : USBWATCH_REMOVED;
}

bool usb_watch_kick(unsigned hub, unsigned port, unsigned wait_us)
{
    if (hub >= HUBS || !hubs[hub + 1].hub || port >= hubs[hub + 1].ports || (hubs[hub + 1].fixed >> (port + 1) & 1)) return false;
    /* Like a real removal: the device stops answering some time before its driver goes. */
    clear(hubs[hub + 1].hub, port, PORT_ENABLE);
    CTimer::SimpleusDelay(wait_us);
    return hubs[hub + 1].hub->RemoveDevice(port);
}

unsigned usb_watch_port(unsigned hub, unsigned port, u16 *fixed, u16 *status, u16 *change)
{
    if (hub >= HUBS || !hubs[hub + 1].hub) return 0;
    *fixed = hubs[hub + 1].fixed;
    if (port < hubs[hub + 1].ports) { *status = seen[hub + 1][port][0]; *change = seen[hub + 1][port][1]; }
    return hubs[hub + 1].ports;
}

/* ---- sticks that are not ready yet ---- */
#include <circle/usb/usbmassdevice.h>
#include "umsdwait.h"
unsigned umsd_tries = 4, umsd_delay = 100;
u8 umsd_inquiry[36], umsd_sense[18];
umsd_stats umsd_stat;
static struct { CUSBBulkOnlyMassStorageDevice *d; unsigned asked; } waiting[4];
static unsigned asked_now;

boolean umsd_wait(CUSBBulkOnlyMassStorageDevice *d)
{
    for (auto &w : waiting) if (!w.d) { w.d = d; w.asked = asked_now; umsd_stat.waiting++; return TRUE; }
    return FALSE;
}
void umsd_forget(CUSBBulkOnlyMassStorageDevice *d)
{
    for (auto &w : waiting) if (w.d == d) { w.d = nullptr; umsd_stat.waiting--; }
}
bool umsd_again()
{
    static unsigned next;
    for (unsigned i = 0; i < 4; i++) {
        auto &w = waiting[next++ & 3];
        if (!w.d) continue;
        if (w.asked >= 120) { umsd_stat.gave_up++; umsd_forget(w.d); return false; }
        asked_now = ++w.asked; umsd_stat.asked++;
        umsd_tries = 2; umsd_delay = 1;
        const u32 before = umsd_stat.waiting;
        const boolean ok = w.d->Configure();
        umsd_tries = 4; umsd_delay = 100; asked_now = 0;
        if (ok && umsd_stat.waiting < before) { umsd_stat.ready++; return true; }
        return false;
    }
    return false;
}

/* ---- keyboard and mouse polls that fail ---- */
#include <circle/usb/usbhiddevice.h>
#include <circle/synchronize.h>
#include "usbpoll.h"
volatile bool usb_poll_calm = true;
volatile unsigned usb_poll_errors, usb_poll_stops;
static struct { CUSBHIDDevice *d; u8 fails; bool stopped; } polls[8];

bool usb_poll_go(CUSBHIDDevice *d, bool good)
{
    if (!good) usb_poll_errors = usb_poll_errors + 1;
    decltype(&polls[0]) mine = nullptr, unused = nullptr;
    for (auto &p : polls) { if (p.d == d) mine = &p; else if (!p.d) unused = &p; }
    if (good) { if (mine) mine->fails = 0; return true; }
    if (!mine) { if (!unused) return true; mine = unused; mine->d = d; mine->fails = 0; mine->stopped = false; }
    if (mine->fails < 4) mine->fails++;
    if (mine->fails < 4 || !usb_poll_calm) return true;
    mine->stopped = true; usb_poll_stops = usb_poll_stops + 1;
    return false;
}
void usb_poll_forget(CUSBHIDDevice *d)
{
    EnterCritical();
    for (auto &p : polls) if (p.d == d) p.d = nullptr;
    LeaveCritical();
}
void usb_poll_again()
{
    for (auto &p : polls) {
        if (!p.d || !p.stopped) continue;        /* stopped: no interrupt touches it */
        p.stopped = false; p.fails = 3;
        if (!p.d->PollAgain()) p.stopped = true;
    }
}
