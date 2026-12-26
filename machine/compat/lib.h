#pragma once
#include <stdlib.h>
static inline unsigned int lib_unsigned_rand(unsigned int min, unsigned int max)
{ static unsigned s = 0x12345678u; s = s * 1103515245u + 12345u; return min + (s >> 8) % (max - min + 1); }

/* RAD Kawari: allocation helpers for the VICE CIA core and alarms. */
#include <string.h>
static inline void *lib_malloc(size_t n) { return malloc(n); }
static inline void *lib_calloc(size_t n, size_t m) { void *p = malloc(n * m); if (p) memset(p, 0, n * m); return p; }
static inline void lib_free(void *p) { free(p); }
static inline char *lib_strdup(const char *s) { size_t n = strlen(s) + 1; char *p = (char *)malloc(n); if (p) memcpy(p, s, n); return p; }
/* Only used for names: the format string itself is good enough. */
#define lib_msprintf(fmt, ...) lib_strdup(fmt)
