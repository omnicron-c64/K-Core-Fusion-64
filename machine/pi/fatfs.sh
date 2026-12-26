#!/bin/sh
# fatfs.sh CIRCLE OUT: copy of Circle's FatFs, set up for our drives (diskio.cpp).
set -e
[ -f "$2/fatfs/ffconf.h" ] && [ "$2/fatfs/ffconf.h" -nt "$0" ] && exit 0
mkdir -p "$2/fatfs"
for f in ff.h diskio.h ffsystem.cpp ffunicode.c; do cp "$1/addon/fatfs/$f" "$2/fatfs/$f"; done
# Internal errors are noted (diskio.cpp), with the place and the cluster.
sed -e 's/FR_INT_ERR/(ff_note(__LINE__, 0, 0, 0, 0, 0, 0, 0, 0), FR_INT_ERR)/g' \
    -e 's/== (ff_note([^)]*), FR_INT_ERR)/== FR_INT_ERR/g' \
    -e 's/^#include "diskio.h".*/&\nint ff_note (int line, FATFS *fs, DWORD clst, DWORD sclust, QWORD size, DWORD stat, DWORD cont, DWORD frag, DWORD val);\nint ff_xnote (int line, FATFS *fs, DWORD ofs, LBA_t sect, const BYTE *ent);/' \
    -e '/^static FRESULT load_xdir/,/^}/s/ff_note([^)]*)/ff_xnote(__LINE__, dp->obj.fs, dp->dptr, dp->sect, dirb)/' \
    -e 's/^\(\t*\)val = 1;.*Internal error.*/\1val = 1; ff_note(__LINE__, fs, clst, obj->sclust, obj->objsize, obj->stat, obj->n_cont, obj->n_frag, 0);/' \
    -e 's/^\treturn val;$/\tif (val < 2 \&\& clst >= 2 \&\& val == 1) ff_note(__LINE__, fs, clst, obj->sclust, obj->objsize, obj->stat, obj->n_cont, obj->n_frag, val);\n&/' \
    "$1/addon/fatfs/ff.c" > "$2/fatfs/ff.c"
sed -e 's/^\(#define FF_VOLUMES[[:space:]]*\)[0-9]*/\16/' \
    -e 's/^\(#define FF_VOLUME_STRS[[:space:]]*\).*/\1"SD","TEMP","USB0","USB1","USB2","USB3"/' \
    -e 's/^\(#define FF_FS_EXFAT[[:space:]]*\)[0-9]*/\11/' \
    -e 's/^\(#define FF_USE_MKFS[[:space:]]*\)[0-9]*/\11/' "$1/addon/fatfs/ffconf.h" > "$2/fatfs/ffconf.h"
