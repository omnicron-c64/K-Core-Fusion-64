#!/usr/bin/env bash
# Build the RAD Kawari machine kernel (machine/pi) with the project-local
# AArch64 toolchain and Circle. SHARE=1 makes the public kernel;
# without it, your ROMs are embedded from build/machine/roms.h.
set -euo pipefail
cd "$(dirname "$0")/.."
root="$PWD"
export PATH="$root/.deps/gcc-arm-10.3-2021.07-mingw-w64-i686-aarch64-none-elf/bin:/usr/bin:$PATH"
# SHARE=1 has no ROMs in it: nothing to embed.
mkdir -p build/machine
[[ " $* " == *" SHARE=1 "* || -f build/machine/roms.h ]] || python tools/gen_roms.py
# The machine kernel uses its own copy of Circle built for an 8-bit
# (palette) screen: one byte per pixel halves the frame-buffer writes, which
# share the memory bus with core 2's RAD accesses. The other kernels keep
# .deps/circle (16-bit).
circle="$root/.deps/circle8"
if [[ ! -f "$circle/.rk-depth8" ]]; then
    rm -rf "$circle"
    cp -a "$root/.deps/circle" "$circle"
    find "$circle" \( -name '*.o' -o -name '*.a' -o -name '*.d' \) -delete
    printf '\nDEFINE += -DDEPTH=8\n' >> "$circle/Config.mk"
    touch "$circle/.rk-depth8"
fi
# RAD's settings: memory for a large kernel, no waiting in the SD and USB
# drivers, no high-speed SD mode.
conf="$circle/include/circle/sysconfig.h"
if ! grep -q '^#define NO_SD_HIGH_SPEED' "$conf"; then
    sed -i -e 's,^#define KERNEL_MAX_SIZE.*,#define KERNEL_MAX_SIZE\t\t(64 * MEGABYTE),' \
        -e 's,^//#define REALTIME,#define REALTIME,' -e 's,^//#define NO_BUSY_WAIT,#define NO_BUSY_WAIT,' \
        -e 's,^#ifndef NO_SD_HIGH_SPEED,#define NO_SD_HIGH_SPEED\n\n&,' "$conf"
fi
for want in '(64 \* MEGABYTE)' '^#define REALTIME' '^#define NO_BUSY_WAIT' '^#define NO_SD_HIGH_SPEED'; do grep -q "$want" "$conf"; done
# The web page needs to know the kind of request.
http="$circle/include/circle/net/httpdaemon.h"
grep -q GetRequestMethod "$http" ||
    sed -i '0,/^protected:/s,^protected:,&\n\tTHTTPRequestMethod GetRequestMethod (void) const { return m_RequestMethod; },' "$http"
grep -q GetRequestMethod "$http"
# The HDMI sound interrupt uses the vector registers, and so does compiled
# code (16-byte copies): they must be saved, or data is damaged now and then.
if ! grep -q SAVE_VFP_REGS_ON_IRQ "$circle/Config.mk"; then
    printf '\nDEFINE += -DSAVE_VFP_REGS_ON_IRQ\nDEFINE += -DSAVE_VFP_REGS_ON_FIQ\n' >> "$circle/Config.mk"
    rm -f "$circle/lib/exceptionstub64.o"
fi
# USB keyboards and mice are low- or full-speed devices: Circle refuses them
# in a REALTIME build without this interrupt.
if grep -q '^#define NO_USB_SOF_INTR' "$circle/include/circle/sysconfig.h"; then
    sed -i 's,^#define NO_USB_SOF_INTR,//&,' "$circle/include/circle/sysconfig.h"
    find "$circle/lib" "$circle/addon" machine/pi \( -name '*.o' -o -name '*.a' \) -delete
fi
# Pulling out a USB keyboard or mouse: see machine/pi/circle-usb-cancel.h.
if ! grep -q circle-usb-cancel "$circle/lib/usb/dwhcidevice.cpp"; then
    sed -i 's,^\tm_TransactionQueue.FlushDevice (pUSBDevice);,#include "../../../../machine/pi/circle-usb-cancel.h",' "$circle/lib/usb/dwhcidevice.cpp"
fi
# Keyboard and mouse polls that fail: see machine/pi/usbpoll.h.
if ! grep -q usbpoll "$circle/lib/usb/usbhiddevice.cpp"; then
    sed -i -e 's,^static const char FromUSBHID,#include "../../../../machine/pi/usbpoll.h"\n&,' \
        -e '/^CUSBHIDDevice::~CUSBHIDDevice/,/^}/s,^{,{\n\tusb_poll_forget (this);,' \
        -e 's,^\tboolean bRestart = TRUE;,&\n\tconst bool bGood = pURB->GetStatus () != 0;,' \
        -e 's,^\tif (   bRestart,&\n\t    \&\& usb_poll_go (this\, bGood),' "$circle/lib/usb/usbhiddevice.cpp"
    sed -i 's,^\tboolean Configure (unsigned nMaxReportSize = 0);,&\n\tboolean PollAgain (void) { return StartRequest (); },' "$circle/include/circle/usb/usbhiddevice.h"
    grep -q "usb_poll_go (this, bGood)" "$circle/lib/usb/usbhiddevice.cpp"
    grep -q PollAgain "$circle/include/circle/usb/usbhiddevice.h"
fi
# A connection that waits for others never stored its protocol, so
# GetProtocol() was wrong for all of them (machine/pi/ucinet.cpp asks).
if ! grep -q "RAD: protocol" "$circle/lib/net/netconnection.cpp"; then
    sed -i 's|^\tm_Checksum (\*pNetConfig->GetIPAddress (), nProtocol)|\tm_nProtocol (nProtocol),\t// RAD: protocol\n&|' "$circle/lib/net/netconnection.cpp"
    grep -q "RAD: protocol" "$circle/lib/net/netconnection.cpp"
    rm -f "$circle/lib/net/netconnection.o"
fi
# The first ACK of a connection others opened also counts our SYN. Circle took
# every ACK of one byte for that: a single byte stayed in the queue, and the
# connection never closed.
if ! grep -q "RAD: SYN" "$circle/lib/net/tcpconnection.cpp"; then
    sed -i 's|^\t\t\t\t    && nBytesAck == 1)|\t\t\t\t    \&\& nSEG_ACK-nBytesAck == m_nISS)\t// RAD: SYN|' "$circle/lib/net/tcpconnection.cpp"
    grep -q "RAD: SYN" "$circle/lib/net/tcpconnection.cpp"
    rm -f "$circle/lib/net/tcpconnection.o"
fi
make -j4 -C "$circle/lib"
for part in input fs sched net usb; do make -j4 -C "$circle/lib/$part"; done
for addon in SDCard fatfs; do make -j4 -C "$circle/addon/$addon"; done
make -j4 -C machine/pi CIRCLEHOME=../../.deps/circle8 "$@"
