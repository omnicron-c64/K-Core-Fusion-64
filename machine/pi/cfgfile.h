/* SPDX-License-Identifier: GPL-2.0-or-later
 * Settings files (.cfg) of the Ultimate 64 and the C64 Ultimate: sections
 * "[SID Addressing]", lines "UltiSID 2 Address=$D420". Reads and writes the
 * settings both machines have. */
#ifndef RK_CFGFILE_H
#define RK_CFGFILE_H
#include "ucemenu.h"

struct CfgReport {
    unsigned used, skipped, bad;   /* settings: taken over, not here, value not known */
    char text[1600];               /* the skipped and bad ones, for the viewer */
};
/* The SIDs' volume settings, as on the Ultimate. */
enum { SID_VOLS = 31, SID_VOL_0DB = 24 };
extern const char *const sid_vol_names[SID_VOLS];
extern const char *const sid_pan_names[11];
extern const char *const sid_split_names[8];

/* Changes only what the file names. false: this is not such a file. */
bool cfg_load(const char *text, unsigned len, UceSettings *s, CfgReport *r);
unsigned cfg_save(const UceSettings *s, char *out, unsigned max);
#endif
