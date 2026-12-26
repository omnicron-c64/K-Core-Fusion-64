/* SPDX-License-Identifier: GPL-2.0-or-later
 * See cfgfile.h. As on the Ultimate a file may hold any part of the settings,
 * unknown sections and settings are passed over, and spaces around names and
 * values do not count. */
#include "cfgfile.h"

const char *const sid_vol_names[SID_VOLS] = {
    "Off", "-42 dB", "-36 dB", "-30 dB", "-27 dB", "-24 dB", "-18 dB", "-17 dB", "-16 dB", "-15 dB", "-14 dB", "-13 dB",
    "-12 dB", "-11 dB", "-10 dB", "-9 dB", "-8 dB", "-7 dB", "-6 dB", "-5 dB", "-4 dB", "-3 dB", "-2 dB", "-1 dB",
    " 0 dB", "+1 dB", "+2 dB", "+3 dB", "+4 dB", "+5 dB", "+6 dB" };
const char *const sid_pan_names[11] = { "Left 5", "Left 4", "Left 3", "Left 2", "Left 1", "Center", "Right 1", "Right 2", "Right 3", "Right 4", "Right 5" };
const char *const sid_split_names[8] = { "Off", "1/2 (A5)", "1/2 (A6)", "1/2 (A7)", "1/2 (A8)", "1/4 (A5,A6)", "1/4 (A5,A8)", "1/4 (A7,A8)" };
static const signed char vol_db[SID_VOLS] = { -99, -42, -36, -30, -27, -24, -18, -17, -16, -15, -14, -13, -12, -11, -10, -9, -8, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6 };
static const char *const en_dis[] = { "Disabled", "Enabled" };
static const char *const turbo_modes[] = { "Off", "Manual", "U64 Turbo Registers", "TurboEnable Bit", "C64U Turbo Registers" };
static const char *const reu_names[] = { "128 KB", "256 KB", "512 KB", "1 MB", "2 MB", "4 MB", "8 MB", "16 MB" };

static char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
/* n characters without the spaces around them */
struct Str {
    const char *p; unsigned n;
    void trim() { while (n && (*p == ' ' || *p == '\t')) p++, n--; while (n && (p[n - 1] == ' ' || p[n - 1] == '\t')) n--; }
    bool is(const char *t) const
    {
        while (*t == ' ') t++;
        unsigned i = 0;
        while (i < n && t[i] && lower(p[i]) == lower(t[i])) i++;
        return i == n && !t[i];
    }
    bool starts(const char *t) const { unsigned i = 0; while (t[i]) { if (i >= n || lower(p[i]) != lower(t[i])) return false; i++; } return true; }
    int in(const char *const *list, int count) const { for (int i = 0; i < count; i++) if (is(list[i])) return i; return -1; }
    int number() const
    {
        int v = 0;
        if (!n || n > 5) return -1;
        for (unsigned i = 0; i < n; i++) { if (p[i] < '0' || p[i] > '9') return -1; v = v * 10 + p[i] - '0'; }
        return v;
    }
    int address() const                /* "$D420", 0 = "Unmapped", -1 = neither */
    {
        if (is("Unmapped")) return 0;
        if (n != 5 || p[0] != '$') return -1;
        int v = 0;
        for (unsigned i = 1; i < 5; i++) {
            const char c = lower(p[i]);
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (d < 0) return -1;
            v = v * 16 + d;
        }
        return !(v & 0x1f) && ((v >= 0xd400 && v < 0xd800) || (v >= 0xde00 && v < 0xe000)) ? v : -1;
    }
};

/* An array that text is added to. */
struct Out {
    char *t; unsigned n, max;
    void add(const char *s) { while (*s && n + 1 < max) t[n++] = *s++; t[n] = 0; }
    void add(const Str &s) { for (unsigned i = 0; i < s.n && n + 1 < max; i++) t[n++] = s.p[i] >= ' ' && s.p[i] < 127 ? s.p[i] : '?'; t[n] = 0; }
    void item(const char *name, const char *value) { add(name); add("="); add(value); add("\n"); }
};

static int nearest_vol(int db)
{
    int best = 1;
    for (int i = 1; i < SID_VOLS; i++) {
        const int a = vol_db[i] - db, b = vol_db[best] - db;
        if ((a < 0 ? -a : a) < (b < 0 ? -b : b)) best = i;
    }
    return best;
}

bool cfg_load(const char *text, unsigned len, UceSettings *s, CfgReport *r)
{
    enum { NONE, OTHER, ADDRESSING, MIXER, ULTISID, U64, CART } section = NONE;
    static const char *const sections[] = { "SID Addressing", "Audio Mixer", "UltiSID Configuration", "U64 Specific Settings", "C64 and Cartridge Settings" };
    r->used = r->skipped = r->bad = 0; r->text[0] = 0;
    Out log = { r->text, 0, sizeof r->text };
    /* The Ultimate's two UltiSIDs; ours: SID 1 stays at $D400. */
    int addr[2] = { 0xd400, s->sid2_addr }, model[2] = { s->sid_model, s->sid2_model };
    int vol[2] = { s->sid_vol[0], s->sid_vol[1] }, pan[2] = { s->sid_pan[0], s->sid_pan[1] };
    bool named[2] = { false, false };
    int reu = s->reu_kb ? 1 : 0, reu_kb = s->reu_kb ? s->reu_kb : 2048, master = SID_VOL_0DB;
    bool found = false;
    Str head = { "", 0 };
    for (unsigned i = 0; i < len; ) {
        Str line = { text + i, 0 };
        while (i < len && text[i] != '\n' && text[i] != '\r') i++;
        line.n = unsigned(text + i - line.p);
        while (i < len && (text[i] == '\n' || text[i] == '\r')) i++;
        line.trim();
        if (!line.n || line.p[0] == '#' || line.p[0] == ';') continue;
        if (line.p[0] == '[') {
            unsigned e = 1; while (e < line.n && line.p[e] != ']') e++;
            head = { line.p + 1, e - 1 };
            const int k = head.in(sections, 5);
            section = k < 0 ? OTHER : ADDRESSING + k == ADDRESSING ? ADDRESSING : k == 1 ? MIXER : k == 2 ? ULTISID : k == 3 ? U64 : CART;
            found = true;
            continue;
        }
        unsigned e = 0; while (e < line.n && line.p[e] != '=') e++;
        if (section == NONE) continue;
        Str name = { line.p, e }, v = { line.p + (e < line.n ? e + 1 : e), e < line.n ? line.n - e - 1 : 0 };
        name.trim(); v.trim();
        int x = -1; bool ours = true;
        const int two = name.n && name.p[name.n - 1] == '2' ? 1 : 0;       /* "Vol UltiSid 2" */
        switch (section) {
        case ADDRESSING:
            if (name.is("UltiSID 1 Address") || name.is("UltiSID 2 Address")) {
                const int g = name.is("UltiSID 2 Address") ? 1 : 0;
                x = v.address(); if (x >= 0) { addr[g] = x; named[g] = true; }
            }
            else if (name.is("UltiSID Range Split")) { x = v.in(sid_split_names, 8); if (x >= 0) s->sid_split = x; }
            else if (name.is("Auto Address Mirroring")) { x = v.in(en_dis, 2); if (x >= 0) s->sid_mirror = x; }
            else ours = false;
            break;
        case MIXER:
            if (name.is("Vol UltiSid 1") || name.is("Vol UltiSid 2")) { x = v.in(sid_vol_names, SID_VOLS); if (x >= 0) vol[two] = x; }
            else if (name.is("Vol Master")) { x = v.in(sid_vol_names, SID_VOLS); if (x >= 0) master = x; }
            else if (name.is("Pan UltiSID 1") || name.is("Pan UltiSID 2")) { x = v.in(sid_pan_names, 11); if (x >= 0) pan[two] = x; }
            else if (name.is("Vol Drive 1")) { x = v.in(sid_vol_names, SID_VOLS); if (x >= 0) s->drive_sound = !x ? 0 : vol_db[x] <= -18 ? 1 : vol_db[x] < -8 ? 2 : 3; }
            else ours = false;
            break;
        case ULTISID:
            if (name.is("UltiSID 1 Filter Curve") || name.is("UltiSID 2 Filter Curve")) {
                const int g = name.is("UltiSID 2 Filter Curve") ? 1 : 0;
                if (v.starts("8580")) x = 1; else if (v.starts("6581")) x = 0;
                if (x >= 0) model[g] = x; else ours = false;               /* "U2 Low" ...: curves of their own */
            }
            else ours = false;
            break;
        case U64:
            if (name.is("Turbo Control")) { x = v.in(turbo_modes, 5); if (x >= 0) s->turbo_mode = x; }
            else if (name.is("CPU Speed")) {
                static const unsigned char mhz[] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 14, 16, 20, 24, 32, 40, 48, 64 };
                const int m = v.number();
                for (unsigned char k : mhz) if (k == m) { x = m; s->turbo = m; }
            }
            else if (name.is("Badline Timing")) { x = v.in(en_dis, 2); if (x >= 0) s->badline = x; }
            else ours = false;
            break;
        case CART:
            if (name.is("RAM Expansion Unit")) { x = v.in(en_dis, 2); if (x >= 0) reu = x; else if (v.is("GeoRAM")) ours = false; }
            else if (name.is("REU Size")) { x = v.in(reu_names, 8); if (x >= 0) reu_kb = 128 << x; }
            else if (name.is("Map Ultimate Audio $DF20-DFFF")) { x = v.in(en_dis, 2); if (x >= 0) s->sampler = x; }
            else if (name.is("Command Interface")) { x = v.in(en_dis, 2); if (x >= 0) s->uci = x; }
            else ours = false;
            break;
        default: ours = false;
        }
        if (ours && x >= 0) { r->used++; continue; }
        if (ours) r->bad++; else r->skipped++;
        log.add(ours ? "Not understood: " : ""); log.add(name); if (ours) { log.add("="); log.add(v); }
        log.add(ours ? "\n" : " (not used here)\n");
    }
    if (!found) return false;
    if (named[0] && addr[0] != 0xd400 && addr[1] == 0xd400) {      /* the other way round */
        int *const both[] = { addr, model, vol, pan };
        for (int *a : both) { const int t = a[0]; a[0] = a[1]; a[1] = t; }
    }
    else if (named[0] && addr[0] != 0xd400) log.add("SID 1 stays at $D400 here: it is the copy of the real SID.\n");
    s->sid2_addr = addr[1] == 0xd400 ? 0 : addr[1];                /* both at $D400: the same sound twice */
    s->sid_model = model[0]; s->sid2_model = model[1];
    for (int g = 0; g < 2; g++) {
        s->sid_vol[g] = !vol[g] || !master ? 0 : master == SID_VOL_0DB ? vol[g] : nearest_vol(vol_db[vol[g]] + vol_db[master]);
        s->sid_pan[g] = pan[g];
    }
    s->reu_kb = reu ? reu_kb : 0;
    return true;
}

unsigned cfg_save(const UceSettings *s, char *out, unsigned max)
{
    Out o = { out, 0, max };
    char a[6] = "$", mhz[3] = { ' ', 0, 0 };
    for (int i = 0; i < 4; i++) a[1 + i] = "0123456789ABCDEF"[(s->sid2_addr >> (12 - 4 * i)) & 15];
    a[5] = 0;
    if (s->turbo >= 10) mhz[0] = char('0' + s->turbo / 10);
    mhz[1] = char('0' + s->turbo % 10);
    o.add("# Settings of K-Core Fusion 64, for the Ultimate's \"Load Settings\" too.\n\n[SID Addressing]\n");
    o.item("UltiSID 1 Address", "$D400");
    o.item("UltiSID 2 Address", s->sid2_addr ? a : "Unmapped");
    o.item("UltiSID Range Split", sid_split_names[s->sid_split & 7]);
    o.item("Auto Address Mirroring", en_dis[s->sid_mirror != 0]);
    o.add("\n[UltiSID Configuration]\n");
    for (int g = 0; g < 2; g++) {
        const bool m8580 = (g ? s->sid2_model : s->sid_model) != 0;
        o.item(g ? "UltiSID 2 Filter Curve" : "UltiSID 1 Filter Curve", m8580 ? "8580 Lo" : "6581");
        o.item(g ? "UltiSID 2 Combined Waveforms" : "UltiSID 1 Combined Waveforms", m8580 ? "8580" : "6581");
    }
    o.add("\n[Audio Mixer]\n");
    static const char *const drive_vol[] = { "OFF", "-18 dB", "-12 dB", "-6 dB" };
    for (int g = 0; g < 2; g++) o.item(g ? "Vol UltiSid 2" : "Vol UltiSid 1", s->sid_vol[g] ? sid_vol_names[s->sid_vol[g] < SID_VOLS ? s->sid_vol[g] : SID_VOL_0DB] : "OFF");
    o.item("Vol Drive 1", drive_vol[s->drive_sound & 3]);
    for (int g = 0; g < 2; g++) o.item(g ? "Pan UltiSID 2" : "Pan UltiSID 1", sid_pan_names[s->sid_pan[g] < 11 ? s->sid_pan[g] : 5]);
    o.add("\n[U64 Specific Settings]\n");
    o.item("Turbo Control", turbo_modes[s->turbo_mode == 4 ? 2 : s->turbo_mode & 3]);
    o.item("CPU Speed", mhz);
    o.item("Badline Timing", en_dis[s->badline != 0]);
    o.add("\n[C64 and Cartridge Settings]\n");
    o.item("RAM Expansion Unit", en_dis[s->reu_kb != 0]);
    for (int i = 0; i < 8; i++) if (s->reu_kb == 128 << i) o.item("REU Size", reu_names[i]);
    o.item("Map Ultimate Audio $DF20-DFFF", en_dis[s->sampler != 0]);
    o.item("Command Interface", en_dis[s->uci != 0]);
    return o.n;
}
