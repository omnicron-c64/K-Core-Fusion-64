#pragma once
/* RAD Kawari: VICE logging compiled out. */
#define LOG_DEFAULT (-1)
#define LOG_ERR (-1)
static inline int log_open(const char *n) { (void)n; return 0; }
#define log_message(...) ((void)0)
#define log_verbose(...) ((void)0)
#define log_error(...) ((void)0)
#define log_warning(...) ((void)0)
#define log_debug(...) ((void)0)
