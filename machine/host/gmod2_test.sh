#!/bin/sh
# cart-gmod2.c against VICE's chips: sh machine/host/gmod2_test.sh VICE/src
# Then run build/machine/gmod2_test.exe SEED ROUNDS.
set -e
V="$1"; O=build/machine/gmod2; mkdir -p $O
cp "$V/flash040.h" "$V/core/m93c86.h" $O/
for h in vice lib log maincpu snapshot types resources util; do echo '#include "alarm.h"' > $O/$h.h; done
cat > $O/alarm.h <<'H'
#ifndef STUB_ALARM_H
#define STUB_ALARM_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t CLOCK;
#define CLOCK_MAX UINT64_MAX
typedef struct alarm_context_s alarm_context_t;
typedef struct alarm_s alarm_t;
typedef struct snapshot_s snapshot_t;
typedef void (*alarm_callback_t)(CLOCK offset, void *data);
alarm_t *alarm_new(alarm_context_t *, const char *, alarm_callback_t, void *);
void alarm_destroy(alarm_t *);
void alarm_set(alarm_t *, CLOCK);
void alarm_unset(alarm_t *);
extern CLOCK maincpu_clk;
extern int maincpu_rmw_flag;
#define LOG_DEFAULT 0
#define log_debug(...) ((void)0)
#define log_error(...) ((void)0)
#endif
H
sed '/snapshot support functions/,$d' "$V/core/m93c86.c" | sed '$!b;/^\/\*/d' > $O/ee.c
awk '/^int flash040core_snapshot_write/{exit} {print}' "$V/core/flash040core.c" > $O/fl.c
gcc -O2 -w -std=gnu11 -I $O -o build/machine/gmod2_test.exe machine/host/gmod2_test.c $O/ee.c $O/fl.c
