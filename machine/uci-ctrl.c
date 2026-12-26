/* SPDX-License-Identifier: GPL-2.0-or-later
 * UCI target 4 ("control"): machine, drive, REU image, palette, settings
 * file and GCR track commands. Included by uci.c; runs on core 0. */

#define ST_PARAMS    "81,INVALID PARAMS"
#define ST_TRACKERR  "82,ERRORS ON TRACK"
#define ST_NOTDATA   "83,NOT IN DATA MODE"
#define ST_NOREU     "84,REU NOT ENABLED"
#define ST_REUFILE   "85,REU FILE CANNOT BE OPENED"
#define ST_REUOFFS   "86,REU OFFSET > SIZE. NOT SAVED"
#define ST_NOCONFIG  "88,CANNOT OPEN CONFIG FILE"
#define ST_BADCONFIG "89,CONFIG FILE HAD ERRORS"

extern unsigned reu_get_size(void);     /* KB */
extern uint8_t *c64_ram(void);

/* Machine actions wait until the answer has been handed over. */
enum { ACT_NONE, ACT_MENU, ACT_REBOOT };
static int ctrl_action;

static bool abs_path(const char *name, char *out)       /* from the root */
{
    char t[PATH_MAX_ + 4];
    return path_join("/", name, t) && host_path(t, out);
}
static char *put_num(char *o, uint32_t v)
{
    char d[10]; int n = 0;
    do d[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) *o++ = d[--n];
    return o;
}

/* ---- GCR track in REU memory -> sectors in REU memory ---- */
static const uint8_t gcr_to_nyb[32] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 8, 0, 1, 0, 12, 4, 5, 0, 0, 2, 3, 0, 15, 6, 7, 0, 9, 10, 11, 0, 13, 14, 0 };
typedef struct { const uint8_t *trk; uint32_t len, pos; unsigned shift; } gcr_reader;
static void gcr_get4(gcr_reader *r, uint8_t out[4])     /* 40 bits -> 4 bytes */
{
    uint64_t bits = 0;
    for (unsigned i = 0; i < 6; i++) bits = bits << 8 | r->trk[(r->pos + i) % r->len];
    bits >>= 8 - r->shift;
    for (int i = 3; i >= 0; i--, bits >>= 10)
        out[i] = (uint8_t)(gcr_to_nyb[(bits >> 5) & 31] << 4 | gcr_to_nyb[bits & 31]);
    r->pos = (r->pos + 5) % r->len;
}
/* First byte after a sync mark (two or more $FF bytes), searching from
   pos to the end and then once round. */
static bool gcr_sync(const uint8_t *trk, uint32_t len, uint32_t pos, uint32_t *at)
{
    unsigned ff = 0;
    for (uint32_t left = len - pos + len; left; left--) {
        if (trk[pos] == 0xff) ff++;
        else { if (ff >= 2) { *at = pos; return true; } ff = 0; }
        if (++pos == len) pos = 0;
    }
    return false;
}
/* Answer: number of data blocks, then a sector number and an error code for
   each header: 0 good, $E1 other track, $E2 sector out of range, $E3
   checksum, $E4 no data block. */
static void ctrl_decode_track(const uint8_t *c, unsigned len)
{
    if (len != 14) { stat_s(ST_PARAMS); return; }
    const unsigned track = c[2], max = c[3];
    const uint32_t from = le32(c + 4) & 0xffffff, to = le32(c + 8) & 0xffffff, n = c[12] | (uint32_t)c[13] << 8;
    if (n < 16 || from + n > 0x1000000 || to + max * 256u > 0x1000000) { stat_s(ST_PARAMS); return; }
    const uint8_t *trk = c64_reu_ram() + from;
    uint8_t *bin = c64_reu_ram() + to, *st = uci.resp + 1;
    const unsigned st_max = 2 * max;
    unsigned blocks = 0, ns = 0, sector = 0;
    uint32_t pos = 0, at;
    bool want_data = false, wrapped = false, bad = false;
    while (blocks < max && gcr_sync(trk, n, pos, &at)) {
        if (at <= pos) { if (wrapped) break; wrapped = true; }
        pos = at;
        gcr_reader r = { trk, n, at, 0 };
        while (r.shift < 7 && (trk[at] << r.shift & 0x80)) r.shift++;    /* rest of the sync */
        uint8_t h[8], b[256];
        gcr_get4(&r, h);
        if (h[0] == 0x08) {
            gcr_get4(&r, h + 4);
            if (want_data) { if (ns < st_max) st[ns++] = 0xe4; bad = true; }
            sector = h[2];
            if (ns < st_max) st[ns++] = (uint8_t)sector;
            want_data = h[3] == track && sector < max;
            if (want_data) pos = r.pos;
            else { if (ns < st_max) st[ns++] = h[3] != track ? 0xe1 : 0xe2; bad = true; }
        } else if (h[0] == 0x07 && want_data) {
            want_data = false; blocks++;
            memcpy(b, h + 1, 3);
            for (unsigned i = 3; i < 255; i += 4) gcr_get4(&r, b + i);
            gcr_get4(&r, h);
            b[255] = h[0];
            uint8_t sum = 0;
            for (unsigned i = 0; i < 256; i++) sum ^= b[i];
            memcpy(bin + sector * 256u, b, 256);
            if (sum != h[1]) bad = true; else pos = r.pos;
            if (ns < st_max) st[ns++] = sum != h[1] ? 0xe3 : 0;
        }
    }
    uci.resp[0] = (uint8_t)blocks;
    memset(st + ns, 0, st_max - ns);
    uci.resp_len = 1 + 2 * blocks;
    stat_s(blocks == max && !bad ? ST_OK : ST_TRACKERR);
}

/* ---- the REU image named in the settings ---- */
static void ctrl_reu_image(bool save)
{
    const char *name; uint32_t offset = 0, done = 0;
    char p[PATH_MAX_ + 8], b[PATH_MAX_ + 16];
    char *const text = (char *)uci.resp + 4, *o = text;
    int32_t result;
    const char *st = ST_OK;
    H->reu_image(&name, &offset);
    const uint32_t size = reu_get_size() * 1024u;
    if (!size) { result = -2; st = ST_NOREU; goto end; }
    o = put_str(o, save ? "REU SAVE: " : "REU LOAD: ");
    if (offset >= size) {
        o = put_num(put_str(o, "OFFSET "), offset);
        o = put_str(put_num(put_str(o, " >= REU SIZE "), size), ", SKIPPING");
        result = save ? -3 : 0;
        if (save) st = ST_REUOFFS;
        goto end;
    }
    int r = R_NOPATH;
    if (abs_path(name, p)) {
        if (save) {                                     /* keep the old file as .bu */
            strcpy(b, p);
            const char *e = ext_of(b);
            strcpy(*e ? b + (e - b) - 1 : b + strlen(b), ".bu");
            uci_finfo fi;
            if (ncmp(b, p) && H->stat(p, &fi) == R_OK) { H->remove(b); H->rename(p, b); }
        }
        r = H->open(2, p, save ? 0x0a : 0x01);
    }
    if (r != R_OK) {
        o = put_str(put_str(put_str(put_str(o, "FAILED TO OPEN "), name), ": "), res_name(r));
        result = -1; st = ST_REUFILE;
        goto end;
    }
    uint8_t *mem = c64_reu_ram() + offset;
    while (done < size - offset && !uci.abort) {
        uint32_t part = size - offset - done, got = 0;
        if (part > 32768) part = 32768;
        r = save ? H->write(2, mem + done, part, &got) : H->read(2, mem + done, part, &got);
        done += got;
        if (r != R_OK || got != part) break;
        if (H->yield) H->yield();
    }
    H->close(2);
    result = (int32_t)done;
    o = put_num(put_str(o, save ? "SAVED " : "LOADED "), done);
    o = put_str(o, save ? " BYTES FROM $" : " BYTES TO $");
    {   /* six places, blanks in front */
        char h[8]; put_hex6(h, offset);
        int i = 0; while (i < 5 && h[i] == '0') h[i++] = ' ';
        h[6] = 0; o = put_str(o, h);
    }
    o = put_str(put_str(o, save ? " TO " : " FROM "), name);
end:
    for (char *q = text; q < o; q++) if (*q >= 'a' && *q <= 'z') *q -= 32;
    for (int i = 0; i < 4; i++) uci.resp[i] = (uint8_t)((uint32_t)result >> (8 * i));
    uci.resp_len = 4 + (uint32_t)(o - text);
    stat_s(st);
}

static void ctrl_save_memory(const uint8_t *c, unsigned len)
{
    char p[PATH_MAX_ + 8], s[64];
    uint32_t put = 0;
    int r = R_NOPATH;
    if (abs_path(len > 2 ? (const char *)c + 2 : "/Temp/c64_memory.bin", p)) r = H->open(2, p, 0x0a);
    if (r == R_OK) {
        r = H->write(2, c64_ram(), 0x10000, &put);
        const int rc = H->close(2);
        if (r == R_OK) r = put != 0x10000 ? R_FULL : rc;
    }
    if (r == R_OK) { stat_s(ST_OK); return; }
    *put_str(put_str(s, "87,DISK ERR: "), res_name(r)) = 0;
    stat_s(s);
}

/* ---- settings from a text file: "[Section]" lines and "Item=Value" ---- */
static const char *const v_onoff[] = { "Disabled", "Enabled", 0 };
static const char *const v_reu[] = { "128 KB", "256 KB", "512 KB", "1 MB", "2 MB", "4 MB", "8 MB", "16 MB", 0 };
static const char *const v_offs[] = { "0 KB", "128 KB", "256 KB", "512 KB", "1 MB", "2 MB", "4 MB", "8 MB", "16 MB", 0 };
static const char *const v_mhz[] = { "1", "2", "3", "4", "5", "6", "8", "10", "12", "14", "16", "20", "24", "32", "40", "48", "64", 0 };
static const char *const v_turbo[] = { "Off", "Manual", "U64 Turbo Registers", "TurboEnable Bit", "C64U Turbo Registers", 0 };
static const struct { const char *section, *item; int opt; const char *const *values; } options[] = {
    { "C64 and Cartridge Settings", "RAM Expansion Unit", UCI_OPT_REU_ON, v_onoff },
    { "C64 and Cartridge Settings", "REU Size", UCI_OPT_REU_SIZE, v_reu },
    { "C64 and Cartridge Settings", "REU Preload Image", UCI_OPT_REU_IMAGE, 0 },
    { "C64 and Cartridge Settings", "REU Preload Offset", UCI_OPT_REU_OFFSET, v_offs },
    { "C64 and Cartridge Settings", "Map Ultimate Audio $DF20-DFFF", UCI_OPT_SAMPLER, v_onoff },
    { "U64 Specific Settings", "CPU Speed", UCI_OPT_CPU_MHZ, v_mhz },
    { "U64 Specific Settings", "Turbo Control", UCI_OPT_TURBO, v_turbo },
    { "U64 Specific Settings", "Badline Timing", UCI_OPT_BADLINE, v_onoff },
    { "Drive A Settings", "Drive", UCI_OPT_DRIVE, v_onoff },
    { "Drive B Settings", "Drive", UCI_OPT_DRIVE2, v_onoff },
};
enum { N_OPTIONS = sizeof options / sizeof options[0] };

static char *trim(char *s)
{
    while (*s == ' ') s++;
    for (size_t n = strlen(s); n && s[n - 1] == ' '; ) s[--n] = 0;
    return s;
}
static void cfg_log(unsigned line, const char *a, const char *b, const char *c)
{
    char t[400], *o = put_str(put_num(put_str(t, "Line "), line), ": ");
    o = put_str(put_str(put_str(o, a), b), c); *o++ = '\n';
    const uint32_t n = (uint32_t)(o - t), room = 511 - uci.resp_len, k = n < room ? n : room;
    memcpy(uci.resp + uci.resp_len, t, k);
    uci.resp_len += k;
}
/* One line. False if it is wrong (not merely unknown here). */
static bool cfg_line(char *line, unsigned nr, char *section, unsigned sec_max, int *known)
{
    if (!line[0] || line[0] == '#' || line[0] == ';') return true;
    if (line[0] == '[') {
        char *e = strchr(line, ']');
        if (!e) return true;
        *e = 0; *known = 0;
        for (unsigned i = 0; i < N_OPTIONS; i++) if (!ncmp(options[i].section, line + 1)) *known = 1;
        if (!*known) { *known = -1; cfg_log(nr, "Section '", line + 1, "' not known; ignored."); }
        strncpy(section, line + 1, sec_max - 1); section[sec_max - 1] = 0;
        return true;
    }
    if (!*known) { cfg_log(nr, "Not inside a section.", "", ""); return false; }
    if (*known < 0) return true;
    char *v = strchr(line, '=');
    if (v) *v++ = 0;
    const char *item = trim(line);
    if (!*item) { cfg_log(nr, "No item name.", "", ""); return false; }
    if (!v) { cfg_log(nr, "No value for '", item, "'."); return false; }
    for (unsigned i = 0; i < N_OPTIONS; i++) {
        if (ncmp(options[i].section, section) || ncmp(options[i].item, item)) continue;
        if (!options[i].values) { H->option(options[i].opt, 0, v); return true; }
        v = trim(v);
        for (int k = 0; options[i].values[k]; k++)
            if (!ncmp(options[i].values[k], v)) { H->option(options[i].opt, k, v); return true; }
        cfg_log(nr, "Value not possible for '", item, "'.");
        return false;
    }
    cfg_log(nr, "Item '", item, "' not known; ignored.");
    return true;
}
static void ctrl_load_config(const uint8_t *c, unsigned len)
{
    static char buf[16385];
    char p[PATH_MAX_ + 8], section[64] = "";
    uint32_t got = 0;
    int r = abs_path(len > 2 ? (const char *)c + 2 : "/Temp/uci_config.cfg", p) ? H->open(2, p, 0x01) : R_NOPATH;
    if (r != R_OK) { stat_s(ST_NOCONFIG); return; }
    r = H->read(2, buf, sizeof buf - 1, &got);
    H->close(2);
    bool ok = r == R_OK;
    int known = 0;
    unsigned nr = 0;
    for (uint32_t i = 0; i < got; ) {
        char line[128]; unsigned n = 0;
        while (i < got && buf[i] != '\n') { if (buf[i] != '\r' && n < sizeof line - 1) line[n++] = buf[i]; i++; }
        i++; line[n] = 0;
        if (!cfg_line(line, ++nr, section, sizeof section, &known)) ok = false;
    }
    H->option(UCI_OPT_APPLY, 0, 0);
    stat_s(ok ? ST_OK : ST_BADCONFIG);
}

/* ---- dispatcher ---- */
static void ctrl_command(uint8_t *c, unsigned len)
{
    c[len] = 0;
    ctrl_action = ACT_NONE;
    switch (len > 1 ? c[1] : 0) {
    case 0x01: resp_s("CONTROL TARGET V1.1"); stat_s(ST_OK); break;
    case 0x03: stat_s(ST_OK); break;                   /* end tape capture: no recorder */
    case 0x05: ctrl_action = ACT_MENU; break;          /* freeze: empty answer */
    case 0x06: ctrl_action = ACT_REBOOT; break;
    case 0x08: if (len >= 5) ctrl_reu_image(false); else stat_s(ST_PARAMS); break;
    case 0x09: if (len >= 5) ctrl_reu_image(true); else stat_s(ST_PARAMS); break;
    case 0x0f: ctrl_save_memory(c, len); break;
    case 0x11: ctrl_decode_track(c, len); break;
    case 0x20: stat_s(len < 5 || c[2] ? ST_PARAMS : ST_NOTIMPL); break;   /* UCI is off while an EasyFlash is in */
    case 0x28:
        if (len < 3 || c[2] == 0) { resp_s("K-Core Fusion 64"); stat_s(ST_OK); }
        else if (c[2] == 1) {                          /* SIDs: count, then address, second address, type */
            static const uint8_t sids[] = { 1, 0x00, 0xd4, 0, 0, 0x85 };   /* a real SID at $D400 */
            memcpy(uci.resp, sids, sizeof sids); uci.resp_len = sizeof sids; stat_s(ST_OK);
        } else stat_s(ST_PARAMS);
        break;
    case 0x29: {                                       /* drives: count, then type, bus ID, power */
        uint8_t d[1 + 3 * DRIVES] = { DRIVES };        /* type 0 = 1541, 2 = 1581 */
        for (int u = 0; u < DRIVES; u++) {
            d[1 + 3 * u] = drive_unit[u]->is_1581() ? 2 : 0;
            d[2 + 3 * u] = (uint8_t)drive_unit[u]->get_device();
            d[3 + 3 * u] = H->drive_on(u);
        }
        memcpy(uci.resp, d, sizeof d); uci.resp_len = sizeof d; stat_s(ST_OK);
        break;
    }
    case 0x30: case 0x31: case 0x32: case 0x33: {
        const bool on = !(c[1] & 1);
        const int u = (c[1] & 2) != 0;
        if (on != H->drive_on(u)) H->option(u ? UCI_OPT_DRIVE2 : UCI_OPT_DRIVE, on, 0);
        stat_s(ST_OK);
        break;
    }
    case 0x34: resp_s(H->drive_on(0) ? "on " : "off"); stat_s(ST_OK); break;
    case 0x35: resp_s(H->drive_on(1) ? "on " : "off"); stat_s(ST_OK); break;
    case 0x40: memset(uci.resp, 0, 8); uci.resp_len = 8; stat_s(ST_OK); break;    /* no RAM disks */
    case 0x50: ctrl_load_config(c, len); break;
    case 0x51:
        if (len != 2) { stat_s(ST_PARAMS); break; }
        H->palette(UCI_PAL_GET, 0, uci.resp); uci.resp_len = 48; stat_s(ST_OK);
        break;
    case 0x52:
        if (len != 50) { stat_s(ST_PARAMS); break; }
        H->palette(UCI_PAL_SET, 0, c + 2); stat_s(ST_OK);
        break;
    case 0x53:
        if (len != 6 || c[2] > 15) { stat_s(ST_PARAMS); break; }
        H->palette(UCI_PAL_SET_ONE, c[2], c + 3); stat_s(ST_OK);
        break;
    case 0x54:
        if (len != 2) { stat_s(ST_PARAMS); break; }
        H->palette(UCI_PAL_RESET, 0, 0); stat_s(ST_OK);
        break;
    default: stat_s(ST_UNKNOWN); break;
    }
}
