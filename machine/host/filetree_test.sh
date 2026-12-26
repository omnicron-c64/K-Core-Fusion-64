#!/bin/sh
# Builds build/machine/filetree_test.exe with the FatFs the kernel uses
# (run "make -C machine/pi" once before, which prepares build/fatfs).
set -e
cd "$(dirname "$0")/../.."
PATH="/c/msys64/ucrt64/bin:$PATH"; export PATH
O=build/machine/filetree; mkdir -p $O/fatfs
cp build/fatfs/fatfs/ff.c build/fatfs/fatfs/ff.h build/fatfs/fatfs/diskio.h build/fatfs/fatfs/ffunicode.c $O/fatfs/
sed 's/^\(#define FF_FS_REENTRANT[[:space:]]*\)[0-9]*/\10/' build/fatfs/fatfs/ffconf.h > $O/fatfs/ffconf.h
printf '#include <stdlib.h>\n#include "ff.h"\nvoid *ff_memalloc(UINT n) { return malloc(n); }\nvoid ff_memfree(void *p) { free(p); }\n' > $O/fatfs/mem.c
for f in ff ffunicode mem; do gcc -O2 -w -c -o $O/$f.o $O/fatfs/$f.c & done; wait
g++ -std=c++17 -O2 -Wall -Wextra -DUCE_HOST -I $O -static -o build/machine/filetree_test.exe machine/host/filetree_test.cpp machine/pi/filetree.cpp $O/ff.o $O/ffunicode.o $O/mem.o
