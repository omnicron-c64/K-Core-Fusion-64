#!/bin/sh
# usbmass.sh CIRCLE OUT: copy of Circle's USB stick driver that does not wait
# for a stick that is not ready. Circle asks for up to 10 seconds, which stops
# the menu and the network. Here Configure() asks a few times, notes the stick
# in umsd_waiting[] and returns; usbwatch.cpp calls Configure() again later.
# Write() with no data asks the stick to store its cache (umsd_store.inc).
set -e
[ -f "$2/usbmassdevice.cpp" ] && [ "$2/usbmassdevice.cpp" -nt "$0" ] && [ "$2/usbmassdevice.cpp" -nt umsd_store.inc ] && exit 0
mkdir -p "$2"
sed -e 's/^#include <circle\/usb\/usbmassdevice.h>/&\n#include "umsdwait.h"/' \
    -e 's/unsigned nTries = 100;/umsd_forget (this); unsigned nTries = umsd_tries;/' \
    -e '1,/"Unit is not ready"/s/CTimer::Get ()->MsDelay (100);/CTimer::Get ()->MsDelay (umsd_delay);/' \
    -e 's/^\([[:space:]]*\)TSCSIInquiryResponse SCSIInquiryResponse;/\1TSCSIInquiryResponse \&SCSIInquiryResponse = *(TSCSIInquiryResponse *) umsd_inquiry;/' \
    -e 's/^\([[:space:]]*\)TSCSIRequestSenseResponse7x SCSIRequestSenseResponse7x;/\1TSCSIRequestSenseResponse7x \&SCSIRequestSenseResponse7x = *(TSCSIRequestSenseResponse7x *) umsd_sense;/' \
    -e '/"Unit is not ready"/{n;n;s/return FALSE;/return umsd_wait (this);/;}' \
    -e '/^CUSBBulkOnlyMassStorageDevice::~CUSBBulkOnlyMassStorageDevice/{n;s/{/{\n\tumsd_forget (this);/;}' \
    -e '/^int CUSBBulkOnlyMassStorageDevice::Write (/{n;s/{/{\n#include "umsd_store.inc"/;}' \
    "$1/lib/usb/usbmassdevice.cpp" > "$2/usbmassdevice.tmp"
[ "$(grep -c 'umsd_' "$2/usbmassdevice.tmp")" = 7 ] || { echo "usbmass.sh: Circle's usbmassdevice.cpp has changed" >&2; exit 1; }
mv "$2/usbmassdevice.tmp" "$2/usbmassdevice.cpp"
