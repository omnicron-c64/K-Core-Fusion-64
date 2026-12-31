/* SPDX-License-Identifier: GPL-2.0-or-later
 * K-Core Fusion 64 menu, Ultimate 64 (UCE) style. See ucemenu.h. */
#include "ucemenu.h"
#include "../xsid.h"
#include "../sidfile.h"
#include "cfgfile.h"
#ifdef UCE_HOST
#include <string.h>
#else
#include <circle/util.h>
#endif

/* ---------------- small string helpers (no C library needed) ---------------- */
static unsigned slen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }
static void scpy(char *d, const char *s, unsigned max)
{
    unsigned i = 0;
    if (!max) return;
    for (; s[i] && i + 1 < max; i++) d[i] = s[i];
    d[i] = 0;
}
static void scat(char *d, const char *s, unsigned max) { unsigned l = slen(d); if (l < max) scpy(d + l, s, max - l); }
static char lower(char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; }
static char upper(char c) { return (c >= 'a' && c <= 'z') ? char(c - 32) : c; }
static int icmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        const char x = lower(*a), y = lower(*b);
        if (x != y || !x) return x - y;
    }
}
static bool iprefix(const char *s, const char *p) { for (; *p; s++, p++) if (lower(*s) != lower(*p)) return false; return true; }
static void utoa(unsigned v, char *out, unsigned width = 0)
{
    char t[12]; unsigned n = 0;
    do { t[n++] = char('0' + v % 10); v /= 10; } while (v);
    unsigned i = 0;
    while (n + i < width) out[i++] = ' ';
    while (n) out[i++] = t[--n];
    out[i] = 0;
}
static const char *ext_of(const char *name)
{
    const char *dot = nullptr;
    for (const char *p = name; *p; p++) if (*p == '.') dot = p;
    return dot ? dot + 1 : "";
}
static bool is_ext(const char *name, const char *e) { return !icmp(ext_of(name), e); }
/* x.mod, x.med, x.mmd0 to 3, or as on the Amiga: mod.x, med.x, mmd0.x */
static bool is_mod(const char *name)
{
    static const char *const kinds[] = { "mod", "med", "mmd0", "mmd1", "mmd2", "mmd3" };
    for (const char *k : kinds) {
        if (is_ext(name, k)) return true;
        unsigned i = 0;
        while (k[i] && (name[i] >= 'A' && name[i] <= 'Z' ? name[i] | 32 : name[i]) == k[i]) i++;
        if (!k[i] && name[i] == '.') return true;
    }
    return false;
}
/* Disk images; an .img only with the size of a 720 KB PC disk (the RAD's own
   kernels have that name too). */
static bool is_disk(const char *name, uint32_t size)
{
    return is_ext(name, "d64") || is_ext(name, "g64") || is_ext(name, "d81") || is_ext(name, "d8h") || is_ext(name, "ima") || is_ext(name, "imd") || (is_ext(name, "img") && size == 737280);
}

/* ---------------- settings ---------------- */
static const char *const rom_keys[UCE_ROMS] = { "rom_kernal", "rom_basic", "rom_char", "rom_1541", "rom_1581" };
void uce_settings_default(UceSettings *s)
{
    s->scheme = 1;              /* UCE default: "Ultimate Black" */
    s->composite = 0;
    s->c64_video = 0;
    s->hdmi_sync = 0;                    /* not every display takes 50.12 or 59.83 Hz */
    s->video_std = 0; s->tv_out = 0; s->status_text = 1;
    s->reu_kb = 0;
    s->turbo = 1;
    s->turbo_mode = 1;
    s->badline = 0;
    s->hdmi_audio = 1;
    s->sid1_hdmi = 1;
    s->sid_model = 1;
    s->sampler = 1;
    s->drive_sound = 2;
    s->sid2 = 0;
    s->sid2_addr = 0; s->sid_split = 0; s->sid_mirror = 1; s->sid2_model = 1;
    for (int i = 0; i < 2; i++) { s->sid_vol[i] = SID_VOL_0DB; s->sid_pan[i] = 5; }
    s->cia_type = 0;
    s->uci = 1;
    s->usb_mouse = 1;
    s->mouse_speed = 1;
    s->keypad_joy = 0;
    s->reu_offset = 0;
    scpy(s->reu_image, "/SD/preload.reu", sizeof s->reu_image);
    s->jiffy = 0;
    s->drive_emulated = 0;
    s->start_home = 0;
    s->home[0] = 0;
    for (int i = 0; i < UCE_ROMS; i++) s->rom[i][0] = 0;
    s->drive_number = 8;
    s->drive2 = 0; s->drive2_number = 9;
    s->bus_share = 0;
    s->dolphin = 0; s->columns80 = 0;
    s->rest = 0; s->rest_password[0] = 0; s->ftpd = 0;
    s->modem = 0; s->modem_at = 0;
    s->printer = 0; s->printer_number = 4; s->printer_type = 0; s->printer_output = 0; s->printer_lf = 1;
    s->net_fixed = 0; s->net_ip[0] = s->net_mask[0] = s->net_gateway[0] = s->net_dns[0] = 0;
    scpy(s->net_name, "kcore64", sizeof s->net_name);
    s->net_time = 0; s->time_zone = 0; s->time_summer = NT_SUMMER_AUTO; s->time_ti = 1;
    scpy(s->time_server, "time.cloudflare.com", sizeof s->time_server);
}

unsigned uce_settings_write(const UceSettings *s, char *out, unsigned max)
{
    char n[12];
    out[0] = 0;
    scat(out, "# K-Core Fusion 64 settings\n", max);
    const struct { const char *k; int v; } iv[] = {
        { "scheme", s->scheme }, { "composite", s->composite }, { "hdmi_sync", s->hdmi_sync }, { "c64_video", s->c64_video }, { "video_std", s->video_std }, { "tv_out", s->tv_out }, { "status_text", s->status_text }, { "reu_kb", s->reu_kb }, { "turbo", s->turbo }, { "turbo_mode", s->turbo_mode }, { "badline", s->badline }, { "hdmi_audio", s->hdmi_audio }, { "sid1_hdmi", s->sid1_hdmi }, { "sid_model", s->sid_model }, { "sampler", s->sampler }, { "drive_sound", s->drive_sound }, { "sid2", s->sid2 }, { "sid2_addr", s->sid2_addr }, { "sid_split", s->sid_split }, { "sid_mirror", s->sid_mirror }, { "sid2_model", s->sid2_model },
        { "sid1_level", s->sid_vol[0] }, { "sid2_level", s->sid_vol[1] }, { "sid1_pan", s->sid_pan[0] }, { "sid2_pan", s->sid_pan[1] }, { "cia_type", s->cia_type }, { "uci", s->uci }, { "usb_mouse", s->usb_mouse }, { "mouse_speed", s->mouse_speed }, { "keypad_joy", s->keypad_joy }, { "reu_offset_kb", s->reu_offset },
        { "jiffy", s->jiffy }, { "drive_emulated", s->drive_emulated }, { "drive_number", s->drive_number }, { "drive2", s->drive2 }, { "drive2_number", s->drive2_number }, { "bus_share", s->bus_share }, { "dolphin", s->dolphin }, { "columns80", s->columns80 }, { "modem", s->modem }, { "modem_at", s->modem_at }, { "start_home", s->start_home }, { "net_fixed", s->net_fixed }, { "net_time", s->net_time }, { "time_summer", s->time_summer }, { "time_ti", s->time_ti },
        { "printer", s->printer }, { "printer_number", s->printer_number }, { "printer_type", s->printer_type }, { "printer_output", s->printer_output }, { "printer_lf", s->printer_lf }, { "rest", s->rest }, { "ftp_server", s->ftpd },
    };
    for (unsigned i = 0; i < sizeof iv / sizeof iv[0]; i++) {
        scat(out, iv[i].k, max); scat(out, "=", max); utoa(unsigned(iv[i].v), n); scat(out, n, max); scat(out, "\n", max);
    }
    scat(out, "reu_image=", max); scat(out, s->reu_image, max); scat(out, "\n", max);
    const struct { const char *k, *v; } tv[] = { { "net_ip", s->net_ip }, { "net_mask", s->net_mask }, { "net_gateway", s->net_gateway }, { "net_dns", s->net_dns }, { "net_name", s->net_name }, { "rest_password", s->rest_password }, { "time_zone", nt_zones[s->time_zone].name }, { "time_server", s->time_server } };
    for (const auto &t : tv) { scat(out, t.k, max); scat(out, "=", max); scat(out, t.v, max); scat(out, "\n", max); }
    scat(out, "home=", max); scat(out, s->home, max); scat(out, "\n", max);
    for (int i = 0; i < UCE_ROMS; i++) { scat(out, rom_keys[i], max); scat(out, "=", max); scat(out, s->rom[i], max); scat(out, "\n", max); }
    return slen(out);
}

void uce_settings_parse(UceSettings *s, const char *t, unsigned len)
{
    unsigned i = 0;
    while (i < len) {
        char line[128]; unsigned n = 0;
        while (i < len && t[i] != '\n' && t[i] != '\r') { if (n + 1 < sizeof line) line[n++] = t[i]; i++; }
        while (i < len && (t[i] == '\n' || t[i] == '\r')) i++;
        line[n] = 0;
        if (line[0] == '#') continue;
        char *eq = line; while (*eq && *eq != '=') eq++;
        if (!*eq) continue;
        *eq = 0;
        const char *v = eq + 1;
        unsigned num = 0; for (const char *p = v; *p >= '0' && *p <= '9'; p++) num = num * 10 + unsigned(*p - '0');
        if (!icmp(line, "scheme") && num <= 5) s->scheme = int(num);
        else if (!icmp(line, "composite")) s->composite = num ? 1 : 0;
        else if (!icmp(line, "c64_video")) s->c64_video = num ? 1 : 0;
        else if (!icmp(line, "hdmi_sync")) s->hdmi_sync = num ? 1 : 0;
        else if (!icmp(line, "status_text")) s->status_text = num ? 1 : 0;
        else if (!icmp(line, "tv_out") && num <= 5) s->tv_out = int(num);
        else if (!icmp(line, "video_std") && num <= 2) s->video_std = int(num);
        else if (!icmp(line, "reu_kb")) s->reu_kb = int(num);
        else if (!icmp(line, "turbo") && num >= 1 && num <= 64) s->turbo = int(num);
        else if (!icmp(line, "turbo_mode") && num <= 4) s->turbo_mode = int(num);
        else if (!icmp(line, "badline")) s->badline = num ? 1 : 0;
        else if (!icmp(line, "hdmi_audio")) s->hdmi_audio = num ? 1 : 0;
        else if (!icmp(line, "sid1_hdmi")) s->sid1_hdmi = num ? 1 : 0;
        else if (!icmp(line, "sid_model")) s->sid_model = num ? 1 : 0;
        else if (!icmp(line, "sampler")) s->sampler = num ? 1 : 0;
        else if (!icmp(line, "uci")) s->uci = num ? 1 : 0;
        else if (!icmp(line, "usb_mouse") && num <= 2) s->usb_mouse = int(num);
        else if (!icmp(line, "mouse_speed") && num <= 3) s->mouse_speed = int(num);
        else if (!icmp(line, "keypad_joy") && num <= 2) s->keypad_joy = int(num);
        else if (!icmp(line, "drive_sound") && num >= 0 && num <= 3) s->drive_sound = int(num);
        else if (!icmp(line, "cia_type") && num <= 2) s->cia_type = int(num);
        else if (!icmp(line, "sid2") && num <= 3) s->sid2 = int(num);
        else if (!icmp(line, "sid2_addr") && (!num || (num >= 0xd420 && num < 0xd800) || (num >= 0xde00 && num <= 0xdfe0))) s->sid2_addr = int(num & ~0x1fu);
        else if (!icmp(line, "sid_split") && num <= 7) s->sid_split = int(num);
        else if (!icmp(line, "sid_mirror")) s->sid_mirror = num ? 1 : 0;
        else if (!icmp(line, "sid2_model")) s->sid2_model = num ? 1 : 0;
        else if (!icmp(line, "sid1_level") && num < SID_VOLS) s->sid_vol[0] = int(num);
        else if (!icmp(line, "sid2_level") && num < SID_VOLS) s->sid_vol[1] = int(num);
        else if (!icmp(line, "sid1_pan") && num <= 10) s->sid_pan[0] = int(num);
        else if (!icmp(line, "sid2_pan") && num <= 10) s->sid_pan[1] = int(num);
        else if (!icmp(line, "jiffy")) s->jiffy = num ? 1 : 0;
        else if (!icmp(line, "drive_number") && num >= 8 && num <= 11) s->drive_number = int(num);
        else if (!icmp(line, "drive2")) s->drive2 = num ? 1 : 0;
        else if (!icmp(line, "drive2_number") && num >= 8 && num <= 11) s->drive2_number = int(num);
        else if (!icmp(line, "bus_share")) s->bus_share = num ? 1 : 0;
        else if (!icmp(line, "columns80")) s->columns80 = num ? 1 : 0;
        else if (!icmp(line, "dolphin")) s->dolphin = num == 2 ? 2 : 0;
        else if (!icmp(line, "modem")) s->modem = num >= 0 && num <= 2 ? num : 0;
        else if (!icmp(line, "modem_at")) s->modem_at = num >= 0 && num <= 3 ? num : 0;
        else if (!icmp(line, "drive_emulated")) s->drive_emulated = num ? 1 : 0;
        else if (!icmp(line, "start_home")) s->start_home = num ? 1 : 0;
        else if (!icmp(line, "reu_offset_kb") && num <= 16384) s->reu_offset = int(num);
        else if (!icmp(line, "reu_image")) scpy(s->reu_image, v, sizeof s->reu_image);
        else if (!icmp(line, "printer")) s->printer = num ? 1 : 0;
        else if (!icmp(line, "printer_number") && num >= 4 && num <= 5) s->printer_number = int(num);
        else if (!icmp(line, "printer_type") && num <= 2) s->printer_type = int(num);
        else if (!icmp(line, "printer_output") && num <= 2) s->printer_output = int(num);
        else if (!icmp(line, "printer_lf")) s->printer_lf = num ? 1 : 0;
        else if (!icmp(line, "net_fixed")) s->net_fixed = num ? 1 : 0;
        else if (!icmp(line, "net_ip")) scpy(s->net_ip, v, sizeof s->net_ip);
        else if (!icmp(line, "net_mask")) scpy(s->net_mask, v, sizeof s->net_mask);
        else if (!icmp(line, "net_gateway")) scpy(s->net_gateway, v, sizeof s->net_gateway);
        else if (!icmp(line, "net_dns")) scpy(s->net_dns, v, sizeof s->net_dns);
        else if (!icmp(line, "net_name")) { if (net_name_ok(v)) scpy(s->net_name, v, sizeof s->net_name); }
        else if (!icmp(line, "rest")) s->rest = num ? 1 : 0;
        else if (!icmp(line, "ftp_server")) s->ftpd = num ? 1 : 0;
        else if (!icmp(line, "rest_password")) scpy(s->rest_password, v, sizeof s->rest_password);
        else if (!icmp(line, "net_time")) s->net_time = num ? 1 : 0;
        else if (!icmp(line, "time_summer") && num <= 2) s->time_summer = int(num);
        else if (!icmp(line, "time_ti")) s->time_ti = num ? 1 : 0;
        else if (!icmp(line, "time_zone")) { const int z = nt_zone_find(v); if (z >= 0) s->time_zone = z; }
        else if (!icmp(line, "time_server")) { if (*v) scpy(s->time_server, v, sizeof s->time_server); }
        else if (!icmp(line, "home")) scpy(s->home, v, sizeof s->home);
        else for (int r = 0; r < UCE_ROMS; r++) if (!icmp(line, rom_keys[r])) scpy(s->rom[r], v, sizeof s->rom[r]);
    }
}

/* ---------------- screen ---------------- */
/* Box characters (codes below 32 in the screen buffer). */
enum { BX_BR = 1, BX_H = 2, BX_BL = 3, BX_V = 4, BX_TR = 5, BX_TL = 6, BX_MARK = 0x13 };

/* UCE colour schemes: border, background, text, selected, selected
   background, status, inactive, setting value. */
static const uint8_t schemes[6][8] = {
    { 14, 6, 14, 1, 6, 12, 12, 7 },   /* Standard Blue */
    { 0,  0, 12, 1, 6,  6,  6, 7 },   /* Ultimate Black */
    { 13, 11, 15, 13, 0, 15, 12, 7 }, /* C128 Style */
    { 6, 14,  1, 0, 14, 6, 6, 7 },    /* Retro 1 */
    { 6, 14, 15, 1, 14, 6, 6, 7 },    /* Retro 2 */
    { 6, 14,  0, 1, 14, 6, 6, 7 },    /* Retro 3 */
};
static const char *const scheme_names[6] = { "Standard Blue", "Ultimate Black", "C128 Style", "Retro 1", "Retro 2", "Retro 3" };

/* ASCII (and the box codes) to a screen code of the C64's lower/upper
   case character set. */
static uint8_t screen_code(uint8_t c)
{
    if (c == '_') return 0x64;          /* the font's bottom line */
    switch (c) {
    case BX_H: return 64;  case BX_V: return 93;
    case BX_TL: return 112; case BX_TR: return 110; case BX_BL: return 109; case BX_BR: return 125;
    case BX_MARK: return 42;
    }
    if (c >= 32 && c <= 63) return c;
    if (c == '@') return 0;
    if (c >= 'A' && c <= 'Z') return c;
    if (c >= 'a' && c <= 'z') return uint8_t(c - 96);
    switch (c) {
    case '[': case '{': return 27;
    case ']': case '}': return 29;
    case '^': case '~': return 30;
    case '_': return 100;
    case '`': return 39;
    case '|': return 93;
    case '\\': return 47;
    }
    return 32;
}

#define MAX_ENTS 512
static UceEntry ent_buf[MAX_ENTS], item_buf[MAX_ENTS];

UceMenu::UceMenu(UceHost &h, const uint8_t *chargen) : host(h), font(chargen)
{
    uce_settings_default(&settings);
    settings_dirty = false;
    released = false;
    esc = false; cx = cy = 0; fg = 12; bg_sel = 0; rev = false;
    path[0] = 0;
    ents = ent_buf; items = item_buf; n_items = 0; n_ents = cur = top = 0;
    seek_len = 0; seek[0] = 0;
    closing = restarted = false;
    shown_border = shown_bg = 0xff;
    apply_scheme();
    cls();
}

void UceMenu::apply_scheme()
{
    const uint8_t *s = schemes[(unsigned)settings.scheme < 6 ? settings.scheme : 1];
    c_border = s[0]; c_bg = s[1]; c_fg = s[2]; c_sel = s[3]; c_selbg = s[4];
    c_status = s[5]; c_inactive = s[6]; c_config = s[7];
}

void UceMenu::cls()
{
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { ch[y][x] = ' '; col[y][x] = c_fg; bgc[y][x] = 0; }
    cx = cy = 0; fg = c_fg; bg_sel = 0; rev = false; esc = false;
}
void UceMenu::at(int x, int y) { cx = x; cy = y; }

void UceMenu::putc_raw(uint8_t c)
{
    if (cx >= 0 && cx < W && cy >= 0 && cy < H) {
        ch[cy][cx] = uint8_t(c | (rev ? 0x80 : 0));
        col[cy][cx] = fg;
        bgc[cy][cx] = bg_sel;
    }
    cx++;
}

void UceMenu::out(const char *s)
{
    for (; *s; s++) {
        const uint8_t c = uint8_t(*s);
        if (esc) {
            if (c == 'R') rev = true;
            else if (c == 'r') rev = false;
            else fg = c & 15;
            esc = false;
            continue;
        }
        if (c == 27) { esc = true; continue; }
        if (c >= 0x80) { int n; putc_raw(uint8_t(ftp_plain(s, &n))); s += n - 1; continue; }
        putc_raw(c);
    }
}

void UceMenu::repeat(uint8_t c, int n) { while (n-- > 0) putc_raw(c); }

void UceMenu::line_at(int y, const char *s, int x0, int width)
{
    at(x0, y);
    out(s);
    while (cx < x0 + width) putc_raw(' ');
}

static const char *const tv_names[] = { "As in config.txt", "HDMI 50 Hz", "HDMI 60 Hz", "Composite PAL", "Composite NTSC", "Composite PAL 60 Hz" };
/* dst: first line of the screen, picture row skip. single: the screen has that
   many lines and shows each row once (TV); 0: twice (HDMI). */
void UceMenu::render(uint8_t *dst, unsigned pitch, uint8_t pal, bool full, int skip, unsigned single)
{
    enum { PW = 768, PH = 544, TX = 64, TY = 72 };
    const auto line = [=](int y) -> uint8_t * {
        const int r = y / 2 - skip;
        if (!single) return dst + (y - 2 * skip) * int(pitch);
        return (y & 1) || r < 0 || r >= int(single) ? nullptr : dst + r * int(pitch);
    };
    if (full || shown_border != c_border || shown_bg != c_bg) {
        const uint8_t b = uint8_t(pal + c_border);
        const uint64_t bb = 0x0101010101010101ull * b;
        for (int y = 0; y < PH; y++) {
            uint64_t *r = (uint64_t *)line(y);
            if (!r) continue;
            if (y < TY || y >= TY + H * 16) { for (int x = 0; x < PW / 8; x++) r[x] = bb; continue; }
            for (int x = 0; x < TX / 8; x++) r[x] = bb;
            for (int x = (TX + W * 16) / 8; x < PW / 8; x++) r[x] = bb;
        }
        shown_border = c_border; shown_bg = c_bg;
        full = true;
    }
    for (int cy2 = 0; cy2 < H; cy2++) {
        for (int cx2 = 0; cx2 < W; cx2++) {
            const uint8_t c = ch[cy2][cx2], f = col[cy2][cx2], g = bgc[cy2][cx2];
            if (!full && shown_ch[cy2][cx2] == c && shown_col[cy2][cx2] == f && shown_bgc[cy2][cx2] == g) continue;
            shown_ch[cy2][cx2] = c; shown_col[cy2][cx2] = f; shown_bgc[cy2][cx2] = g;
            const uint8_t sc = uint8_t(screen_code(c & 0x7f) | (c & 0x80));
            const uint8_t fgc = uint8_t(pal + f), bgcol = uint8_t(pal + (g ? g - 1 : c_bg));
            const uint8_t *glyph = font + 0x800 + sc * 8;
            for (int r = 0; r < 8; r++) {
                const uint8_t bits = glyph[r];
                uint64_t lo = 0, hi = 0;
                for (int k = 0; k < 4; k++) {
                    const uint64_t p = (bits & (0x80 >> k)) ? fgc : bgcol;
                    lo |= (p | p << 8) << (16 * k);
                    const uint64_t q = (bits & (0x08 >> k)) ? fgc : bgcol;
                    hi |= (q | q << 8) << (16 * k);
                }
                for (int d = 0; d < 2; d++) {
                    uint8_t *l = line(TY + cy2 * 16 + r * 2 + d);
                    if (!l) continue;
                    uint64_t *row = (uint64_t *)(l + TX + cx2 * 16);
                    row[0] = lo; row[1] = hi;
                }
            }
        }
    }
}

/* ---------------- frame ---------------- */
void UceMenu::frame(const char *title)
{
    cls();
    const int len = int(slen(title));
    at((W - len) / 2, 0);
    out("\eA"); out(title); out("\eO");
    at(0, 1); repeat(BX_H, W);
    at(0, H - 1); repeat(BX_H, W);
}

void UceMenu::footer(const char *status, const char *right)
{
    if (status && *status) {
        at(0, H - 1); color(c_status);
        char t[W + 1]; scpy(t, status, int(slen(right)) + 2 < W ? unsigned(W - slen(right) - 1) : 1);
        out(t);
    }
    if (right && *right) {
        at(W - int(slen(right)) - 1, H - 1);
        out("\eA"); out(right);
    }
}

static int to_int(const char *s) { int n = 0; for (; *s >= '0' && *s <= '9' && n < 100000; s++) n = n * 10 + (*s - '0'); return n; }
#include "ftpmenu.inc"

/* ---------------- browser ---------------- */
static void display_path(const char *p, char *out, unsigned max)
{
    if (!*p) { scpy(out, "/", max); return; }
    /* "SD:/a/b/" -> "/SD/a/b" */
    out[0] = 0;
    scat(out, "/", max);
    unsigned i = 0;
    while (p[i] && p[i] != ':') i++;
    char dev[8]; unsigned n = i < 7 ? i : 7;
    for (unsigned k = 0; k < n; k++) dev[k] = p[k];
    dev[n] = 0;
    scat(out, dev, max);
    if (p[i] == ':') i++;
    char rest[160]; scpy(rest, p + i, sizeof rest);
    unsigned rl = slen(rest);
    if (rl > 1 && rest[rl - 1] == '/') rest[rl - 1] = 0;
    if (!(rest[0] == '/' && !rest[1])) scat(out, rest, max);
    /* Keep the end when it is too long for the status line. */
    const unsigned ol = slen(out);
    if (ol > 30) { char t[32]; t[0] = '~'; scpy(t + 1, out + ol - 29, 30); scpy(out, t, max); }
}

static void size_text(uint32_t s, char *out)
{
    char n[12];
    if (s < 1000) { utoa(s, n, 4); scpy(out, n, 12); scat(out, "B", 12); }
    else if (s < 1000u * 1024) { utoa((s + 1023) / 1024, n, 4); scpy(out, n, 12); scat(out, "K", 12); }
    else { utoa((s + 1024 * 1024 - 1) / (1024 * 1024), n, 4); scpy(out, n, 12); scat(out, "M", 12); }
}

void UceMenu::draw_browser()
{
    char title[48]; title[0] = 0;
    scat(title, "*** K-Core Fusion 64 ", sizeof title); scat(title, host.version(), sizeof title); scat(title, " ***", sizeof title);
    if (copying) { char n[26]; scpy(n, copying, sizeof n); scpy(title, "Copy ", sizeof title); scat(title, n, sizeof title); scat(title, " to...", sizeof title); }
    frame(title);
    char st[48]; display_path(path, st, sizeof st);
    char right[24] = "F8=CLOSE";
    if (copying) scpy(right, *path && !at_servers(path) ? "RETURN=COPY" : "RETURN=OPEN", sizeof right);
    else if (const unsigned n = marked()) { utoa(n, right); scat(right, " MARKED", sizeof right); }
    footer(st, right);
    keys_line();
    const int rows = H - 4;
    if (!n_ents) {
        at(0, 2); fg = c_fg; out(copying ? "\eS< No Folders >" : host.sd_ok() || !*path ? "\eS< No Items >" : "\eS< No SD card >");
        return;
    }
    for (int i = 0; i < rows; i++) {
        const unsigned idx = top + unsigned(i);
        if (idx >= n_ents) break;
        const UceEntry &e = ents[idx];
        const bool sel = idx == cur;
        fg = sel ? c_sel : c_fg;
        bg_sel = sel ? uint8_t(c_selbg + 1) : 0;
        rev = false;
        at(0, 2 + i);
        char name[30];
        scpy(name, e.name, sizeof name);
        if (e.mark) { fg = c_sel; name[27] = 0; }
        out(name);
        while (cx < 28) putc_raw(' ');
        if (e.mark) putc_raw('*');
        while (cx < 29) putc_raw(' ');
        if (e.dir) {
            out("\eJ DIR");
        } else {
            char ext[4] = "   ";
            const char *x = ext_of(e.name);
            for (int k = 0; k < 3 && x[k]; k++) ext[k] = upper(x[k]);
            char sz[12]; size_text(e.size, sz);
            if (!strcmp(e.name, ftp_add)) sz[0] = 0;
            out("\e7 "); out(ext); out(" "); out(sz);
        }
        while (cx < W) putc_raw(' ');
        bg_sel = 0;
    }
}

static void sort_entries(UceEntry *e, unsigned n)
{
    for (unsigned i = 1; i < n; i++) {
        UceEntry t = e[i]; unsigned j = i;
        while (j > 0 && ((t.dir && !e[j - 1].dir) || (t.dir == e[j - 1].dir && icmp(t.name, e[j - 1].name) < 0))) { e[j] = e[j - 1]; j--; }
        e[j] = t;
    }
}

void UceMenu::reload()
{
    if (!*path) {
        n_ents = 0;
        for (const char *d; n_ents < 8 && (d = host.drive_name(n_ents)) != nullptr; n_ents++) {
            scpy(ents[n_ents].name, d, sizeof ents[0].name); ents[n_ents].dir = true; ents[n_ents].size = 0; ents[n_ents].mark = false;
        }
        scpy(ents[n_ents].name, "FTP", sizeof ents[0].name); ents[n_ents].dir = true; ents[n_ents].size = 0; ents[n_ents++].mark = false;
    } else if (is_ftp(path)) ftp_reload();
    else {
        n_ents = host.list_dir(path, ents, MAX_ENTS);
        for (unsigned i = 0; i < n_ents; i++) ents[i].mark = false;
        sort_entries(ents, n_ents);
    }
    if (copying) {
        unsigned k = 0;
        for (unsigned i = 0; i < n_ents; i++) if (ents[i].dir) ents[k++] = ents[i];
        n_ents = k;
    }
    if (cur >= n_ents) cur = n_ents ? n_ents - 1 : 0;
    if (top > cur) top = cur;
}

/* A USB stick came or went: keep the drive list current, and leave the
   folder of a stick that is gone. */
void UceMenu::drives_changed()
{
    char keep[64] = "";
    if (!*path) { if (n_ents) scpy(keep, ents[cur].name, sizeof keep); }
    else {
        char drive[8] = "";
        for (unsigned i = 0; i < 7 && path[i] && path[i] != ':'; i++) { drive[i] = path[i]; drive[i + 1] = 0; }
        if (lower(drive[0]) != 'u') return;
        for (unsigned i = 0; const char *d = host.drive_name(i); i++)
            if (!icmp(d, drive) && !host.drive_problem(d)) { reload(); return; }
        path[0] = 0; cur = top = 0;
    }
    seek_len = 0;
    reload();
    for (unsigned i = 0; i < n_ents; i++) if (!icmp(ents[i].name, keep)) { cur = i; break; }
}

void UceMenu::enter_dir(const char *name)
{
    if (!*path) {
        if (const char *why = host.drive_problem(name)) { notice(why); return; }
        if (!icmp(name, "Flash")) scpy(path, "SD:/flash/", sizeof path);
        else { scpy(path, name, 16); scat(path, ":/", sizeof path); }
    }
    else if (slen(path) + slen(name) + 2 < sizeof path) { scat(path, name, sizeof path); scat(path, "/", sizeof path); }
    cur = top = 0; seek_len = 0;
    reload();
}

void UceMenu::level_up()
{
    if (!*path) return;
    char from[64] = "";
    const unsigned pl = slen(path);
    if (pl > 2 && path[pl - 2] == ':') { path[pl - 2] = 0; scpy(from, path, sizeof from); path[0] = 0; }
    else {
        unsigned l = slen(path);
        if (l && path[l - 1] == '/') path[--l] = 0;
        unsigned s = l; while (s && path[s - 1] != '/') s--;
        scpy(from, path + s, sizeof from);
        path[s] = 0;
    }
    cur = top = 0; seek_len = 0;
    reload();
    for (unsigned i = 0; i < n_ents; i++) if (!icmp(ents[i].name, from)) { cur = i; break; }
    if (cur >= unsigned(H - 4)) top = cur - (H - 4) / 2;
}

void UceMenu::quick_seek(char c)
{
    if (seek_len + 1 < sizeof seek) { seek[seek_len++] = c; seek[seek_len] = 0; }
    for (unsigned i = 0; i < n_ents; i++) if (iprefix(ents[i].name, seek)) { cur = i; break; }
}

/* ---------------- widgets ---------------- */
struct SavedScreen { uint8_t ch[UceMenu::H][UceMenu::W], col[UceMenu::H][UceMenu::W], bg[UceMenu::H][UceMenu::W]; };

void UceMenu::box(int x, int y, int w, int h)
{
    /* UCE's border: light top-left, grey edges, dark bottom-right. */
    rev = false; bg_sel = 0;
    at(x, y); color(1); putc_raw(BX_TL); color(15); repeat(BX_H, w - 2); putc_raw(BX_TR);
    for (int i = 1; i < h - 1; i++) {
        at(x, y + i); putc_raw(BX_V);
        color(c_fg); repeat(' ', w - 2);
        color(15); putc_raw(BX_V);
    }
    at(x, y + h - 1); color(15); putc_raw(BX_BL); repeat(BX_H, w - 2); color(12); putc_raw(BX_BR);
}

int UceMenu::pick(const char *title, const char *const *items, int n, int sel, int x, int y)
{
    SavedScreen sv; memcpy(sv.ch, ch, sizeof ch); memcpy(sv.col, col, sizeof col); memcpy(sv.bg, bgc, sizeof bgc);
    int w = title ? int(slen(title)) : 0;
    for (int i = 0; i < n; i++) if (int(slen(items[i])) > w) w = int(slen(items[i]));
    w += 4;
    if (w > W) w = W;
    const int max_rows = H - 4 - (title ? 1 : 0);
    const int rows = n < max_rows ? n : max_rows;
    const int h = rows + 2 + (title ? 1 : 0);
    if (x < 0) x = (W - w) / 2;
    if (y < 0) y = (H - h) / 2;
    if (x + w > W) x = W - w;
    if (y + h > H - 1) y = H - 1 - h;
    if (y < 2) y = 2;
    int top2 = 0, result = -1;
    if (sel < 0 || sel >= n) sel = 0;
    for (;;) {
        if (sel < top2) top2 = sel;
        if (sel >= top2 + rows) top2 = sel - rows + 1;
        box(x, y, w, h);
        int iy = y + 1;
        if (title) { at(x + 2, iy); out("\eA"); out(title); iy++; }
        for (int i = 0; i < rows; i++) {
            const int idx = top2 + i;
            const bool s = idx == sel;
            fg = s ? c_sel : c_fg;
            bg_sel = s ? uint8_t(c_selbg + 1) : 0;
            rev = s && c_selbg == c_bg;    /* no visible bar: reverse instead */
            at(x + 1, iy + i);
            putc_raw(' ');
            char t[W + 1]; scpy(t, items[idx], unsigned(w - 3));
            out(t);
            while (cx < x + w - 1) putc_raw(' ');
            bg_sel = 0; rev = false;
        }
        host.show();
        const UceKey k = get_key();
        if (k.code == UK_UP) sel = sel > 0 ? sel - 1 : n - 1;
        else if (k.code == UK_DOWN) sel = sel + 1 < n ? sel + 1 : 0;
        else if (k.code == UK_F1 || k.code == UK_PGUP) sel = sel > rows ? sel - rows : 0;
        else if (k.code == UK_F7 || k.code == UK_PGDN) sel = sel + rows < n ? sel + rows : n - 1;
        else if (k.code == UK_RETURN || k.code == UK_RIGHT) { result = sel; break; }
        else if (k.code == UK_STOP || k.code == UK_LEFT || k.code == UK_MENU) break;
        else if (k.code == UK_CHAR) {
            for (int i = 1; i <= n; i++) {
                const int j = (sel + i) % n;
                if (lower(items[j][0]) == lower(k.ch)) { sel = j; break; }
            }
        }
    }
    memcpy(ch, sv.ch, sizeof ch); memcpy(col, sv.col, sizeof col); memcpy(bgc, sv.bg, sizeof bgc);
    return result;
}

int UceMenu::popup(const char *msg, const char *buttons)
{
    const int leaving = jump;            /* on the way out: still ask */
    jump = 0;
    SavedScreen sv; memcpy(sv.ch, ch, sizeof ch); memcpy(sv.col, col, sizeof col); memcpy(sv.bg, bgc, sizeof bgc);
    /* buttons: "Yes|No" */
    const char *bt[4]; char bbuf[48]; scpy(bbuf, buttons, sizeof bbuf);
    int nb = 0; bt[nb++] = bbuf;
    for (char *p = bbuf; *p && nb < 4; p++) if (*p == '|') { *p = 0; bt[nb++] = p + 1; }
    /* message lines, wrapped at 34 columns */
    char lines[6][36]; int nl = 0;
    const char *p = msg;
    while (*p && nl < 6) {
        int n = 0, cut = -1;
        while (p[n] && p[n] != '\n' && n < 34) { if (p[n] == ' ') cut = n; n++; }
        if (p[n] && p[n] != '\n' && cut > 0) n = cut;
        for (int i = 0; i < n; i++) lines[nl][i] = p[i];
        lines[nl][n] = 0; nl++;
        p += n;
        while (*p == ' ' || *p == '\n') p++;
    }
    int w = 0;
    for (int i = 0; i < nl; i++) if (int(slen(lines[i])) > w) w = int(slen(lines[i]));
    int bw = 0; for (int i = 0; i < nb; i++) bw += int(slen(bt[i])) + 3;
    if (bw > w) w = bw;
    w += 4;
    const int h = nl + 4, x = (W - w) / 2, y = (H - h) / 2;
    int sel = 0, result = -1;
    for (;;) {
        box(x, y, w, h);
        for (int i = 0; i < nl; i++) { at(x + 2, y + 1 + i); fg = c_fg; out(lines[i]); }
        at(x + (w - bw) / 2 + 1, y + h - 2);
        for (int i = 0; i < nb; i++) {
            fg = i == sel ? c_sel : c_fg;
            rev = i == sel;
            putc_raw(' '); out(bt[i]); putc_raw(' ');
            rev = false; putc_raw(' ');
        }
        host.show();
        const UceKey k = get_key();
        if (k.code == UK_LEFT || k.code == UK_UP) sel = sel > 0 ? sel - 1 : nb - 1;
        else if (k.code == UK_RIGHT || k.code == UK_DOWN) sel = sel + 1 < nb ? sel + 1 : 0;
        else if (k.code == UK_RETURN) { result = sel; break; }
        else if (k.code == UK_STOP || k.code == UK_MENU) break;
        else if (k.code == UK_CHAR) {
            int hit = -1;
            for (int i = 0; i < nb; i++) if (lower(bt[i][0]) == lower(k.ch)) hit = i;
            if (hit >= 0) { result = hit; break; }
        }
    }
    memcpy(ch, sv.ch, sizeof ch); memcpy(col, sv.col, sizeof col); memcpy(bgc, sv.bg, sizeof bgc);
    if (!jump) jump = leaving;
    return result;
}

/* The next key. The F keys do the same on every page: F3 and F4 show the help
   and the facts, and then put the screen back. F2, F5, F6 and F8 lead away: all
   open pages and questions see RUN/STOP until run() has the key (jump). On its
   own list (own) F2 or F5 just goes back. */
UceKey UceMenu::get_key(int raw1, int raw2)
{
    static const UceKey back = { UK_STOP, 0, false };
    for (;;) {
        if (jump) return back;
        const UceKey k = host.wait_key();
        if (k.code == raw1 || k.code == raw2) return k;
        if (k.code == UK_F3 || k.code == UK_F4) {
            SavedScreen sv; memcpy(sv.ch, ch, sizeof ch); memcpy(sv.col, col, sizeof col); memcpy(sv.bg, bgc, sizeof bgc);
            const bool watch = host.watch_drives;
            host.watch_drives = false;
            if (k.code == UK_F3) help(); else sysinfo();
            host.watch_drives = watch;
            memcpy(ch, sv.ch, sizeof ch); memcpy(col, sv.col, sizeof col); memcpy(bgc, sv.bg, sizeof bgc);
            if (!jump) host.show();
            continue;
        }
        if (own && k.code == own) return back;
        if (!leads_away(k.code)) return k;
        jump = k.code;
    }
}

bool UceMenu::leads_away(int code) { return code == UK_F2 || code == UK_F5 || code == UK_F6 || code == UK_F8 || code == UK_MENU; }

/* The line above the bottom one. */
void UceMenu::keys_line()
{
    at(0, H - 2); fg = c_config; bg_sel = 0; rev = false;
    out("F2 Settings F3 Help F4 Info F5 Actions");
}

void UceMenu::viewer(const char *title, const char *text)
{
    /* Split into lines. */
    enum { MAX_LINES = 2200 };
    static const char *ls[MAX_LINES]; static int ll[MAX_LINES]; int n = 0;
    int top2 = 0;
again:
    n = 0;
    const char *p = text;
    while (*p && n < MAX_LINES) {
        ls[n] = p; int l = 0;
        while (p[l] && p[l] != '\n') l++;
        ll[n++] = l;
        p += l; if (*p) p++;
    }
    const int rows = H - 3;
    for (;;) {
        char t[48]; t[0] = 0; scat(t, title, sizeof t);
        frame(t);
        footer(top2 + rows < n ? "More below" : "", "RUN/STOP=BACK");
        if (top2 > 0) { fg = c_sel; bg_sel = 0; rev = false; at(0, 1); out("More above"); }
        for (int i = 0; i < rows && top2 + i < n; i++) {
            char line[W + 1]; int l = ll[top2 + i] < W ? ll[top2 + i] : W;
            for (int k = 0; k < l; k++) line[k] = ls[top2 + i][k];
            line[l] = 0;
            fg = c_fg; bg_sel = 0; rev = false;
            line_at(2 + i, line);
        }
        host.show();
        const UceKey k = host.wait_key();
        if (k.code == UK_UP && top2 > 0) top2--;
        else if (k.code == UK_DOWN && top2 + rows < n) top2++;
        else if (k.code == UK_F1 || k.code == UK_PGUP) top2 = top2 > rows ? top2 - rows : 0;
        else if (k.code == UK_F7 || k.code == UK_PGDN) { top2 += rows; if (top2 > n - rows) top2 = n > rows ? n - rows : 0; }
        else if (k.code == UK_STOP || k.code == UK_LEFT || k.code == UK_RETURN || (k.code == UK_F3 && help_open) || (k.code == UK_F4 && info_open)) break;
        else if (leads_away(k.code)) { jump = k.code; break; }
        else if (k.code == UK_F3 || k.code == UK_F4) {     /* they use the same line table */
            if (k.code == UK_F3) help(); else sysinfo();
            if (jump) break;
            goto again;
        }
    }
}

/* ---------------- screens ---------------- */
void UceMenu::help()
{
    help_open = true;
    viewer("Keyboard Help",
        " These keys work on every page:\n"
        " F2             Settings\n"
        " F3             This help\n"
        " F4             System information\n"
        " F5             Actions: reset, drives,\n"
        "                cartridge, web browser,\n"
        "                tools\n"
        " F6 (SHIFT F5)  Online search\n"
        " F8             Close the menu\n"
        " RUN/STOP       One step back\n"
        " (The code monitor has its own keys.)\n"
        "\n"
        " In the file list:\n"
        " CRSR UP/DOWN   Move the cursor\n"
        " F1 / F7        Page up / page down\n"
        " RETURN         Actions for the item\n"
        " CRSR RIGHT     Enter a folder\n"
        " CRSR LEFT      Back to the parent\n"
        " Letters        Quick search by name\n"
        " DEL            Undo a quick search key\n"
        " HOME           Go to the home folder\n"
        " C= HOME        Make it the home folder\n"
        " SPACE          Mark or unmark an item\n"
        " C= A / C= N    Mark all / none\n"
        " SHIFT DEL      Delete the marked items,\n"
        "                or the one here\n"
        "\n"
        " FTP: RETURN on Add a Server, then use\n"
        " the server like a drive. RUN/STOP\n"
        " cancels a copy. The passwords are\n"
        " readable in Flash/config/ftp.json.\n"
        "\n"
        " C= R           Reset the C64\n"
        " C= Z           Reboot the C64 (cold)\n"
        " C= O           Machine code monitor\n"
        "\n"
        " Joystick: move, fire = RETURN.\n"
        " RAD button: open / close the menu.\n"
        "\n"
        " On a USB keyboard\n"
        " Letters and signs are where a US\n"
        " keyboard shows them.\n"
        "\n"
        " Esc            RUN/STOP\n"
        " Page Up        RESTORE\n"
        " Ctrl or Alt    C=\n"
        " Tab            CTRL\n"
        " Caps Lock      SHIFT LOCK\n"
        " Backspace, Del DEL\n"
        " Insert         INST\n"
        " Home / End     HOME / CLR\n"
        " Left of 1      Left arrow\n"
        " Shift 6        Up arrow\n"
        " Shift+left of 1  Pi\n"
        " Backslash      Pound sign\n"
        " F11            Freeze (freezer cart.)\n"
        " F12            Open / close the menu\n"
        "\n"
        " Mouse in the menu: wheel moves, left\n"
        " button RETURN, right button back.\n");
    help_open = false;
}

/* Who uses the expansion port's addresses, one line each, and what does not
   work because of it; returns how many of those. */
unsigned UceMenu::io_text(char *out, unsigned max)
{
    c64_io_user u[24];
    const int n = host.io_map(u, 24);
    unsigned bad = 0;
    for (int i = 0; i < n; i++) {
        char l[48]; unsigned o = 0;
        const uint16_t w[2] = { u[i].from, u[i].to };
        l[o++] = ' ';
        for (int k = 0; k < 2; k++) { if (k) l[o++] = '-'; l[o++] = '$'; for (int s = 12; s >= 0; s -= 4) l[o++] = "0123456789ABCDEF"[w[k] >> s & 15]; }
        l[o++] = ' '; l[o] = 0;
        scat(out, l, max); scat(out, u[i].name, max);
        for (unsigned p = o + slen(u[i].name); p < 33; p++) scat(out, " ", max);
        scat(out, u[i].lost ? u[i].lost == 1 ? "PARTLY" : "OFF" : "OK", max); scat(out, "\n", max);
        if (u[i].lost) {
            bad++;
            scat(out, "     used by: ", max); scat(out, u[i].by[0] ? u[i].by : "cartridge set-up", max); scat(out, "\n", max);
        }
    }
    if (!n) scat(out, " Nothing uses the expansion port.\n", max);
    return bad;
}
void UceMenu::expansion()
{
    static char buf[4096];
    char nm[40];
    scpy(buf, "\n Cartridge: ", sizeof buf);
    if (host.cart_present()) { host.cart_name(nm, 25); scat(buf, nm[0] ? nm : "attached", sizeof buf); } else scat(buf, "none", sizeof buf);
    scat(buf, "\n\n", sizeof buf);
    const unsigned bad = io_text(buf, sizeof buf);
    scat(buf, bad ? "\n Something is OFF or works only PARTLY\n because something else uses the same\n addresses. Change one of the two:\n\n"
                    " Cartridge          F5, Cartridge\n REU                F2, C64\n Command Interface  F2, C64\n Ultimate Audio     F2, Sound\n SIDs               F2, Sound\n Modem              F2, Modem\n"
                  : "\n There are no conflicts.\n", sizeof buf);
    viewer("Expansion Port", buf);
}

void UceMenu::sysinfo()
{
    static char buf[4096];
    buf[0] = 0;
    char line[64];
    scat(buf, "\n", sizeof buf);
    for (unsigned i = 0; i < 40 && host.info_line(i, line, sizeof line); i++) {
        scat(buf, " ", sizeof buf); scat(buf, line, sizeof buf); scat(buf, "\n", sizeof buf);
    }
    scat(buf, " Disks:     D64, G64: 1541; D81: 1581\n"
              " Real SID:  on the C64's audio out\n"
              " USB keys:  ", sizeof buf);
    scat(buf, host.usb_input_present(0) ? "keyboard found\n" : "no keyboard\n", sizeof buf);
    scat(buf, " USB mouse: ", sizeof buf);
    scat(buf, host.usb_input_present(1) ? "found\n" : "none\n", sizeof buf);
    scat(buf, "\n Expansion port\n", sizeof buf);
    io_text(buf, sizeof buf);
    scat(buf, "\n About K-Core Fusion 64\n"
        " A C64 on a Raspberry Pi 3B in a RAD\n"
        " Expansion Unit: 6510, RAM, ROMs and the\n"
        " Kawari VIC-II are emulated; the SID,\n"
        " the CIAs and the serial bus are real.\n"
        "\n"
        " Emulation code from VICE (GPL-2.0+).\n"
        " Kawari VIC-II by Randy Rossi.\n"
        " Pi framework: Circle by R. Stange.\n"
        " Menu layout after the Ultimate 64\n"
        " menu by Gideon Zweijtzer and the\n"
        " Ultimate Community Edition.\n", sizeof buf);
    info_open = true;
    viewer("System Information", buf);
    info_open = false;
}

/* The start of a file as text (lines broken at the screen's width) or as
   bytes. */
void UceMenu::view_file(const char *full, const char *name, uint32_t size, bool hex)
{
    static uint8_t data[16384];
    static char buf[90000];
    const int n = host.read_start(full, data, hex ? 8192 : sizeof data);
    if (n < 0) { notice("This file cannot be read."); return; }
    unsigned o = 0;
    if (hex) {
        static const char d[] = "0123456789ABCDEF";
        for (int i = 0; i < n; i += 8) {
            for (int s = 12; s >= 0; s -= 4) buf[o++] = d[i >> s & 15];
            for (int k = 0; k < 8; k++) {
                buf[o++] = ' ';
                buf[o++] = i + k < n ? d[data[i + k] >> 4] : ' ';
                buf[o++] = i + k < n ? d[data[i + k] & 15] : ' ';
            }
            buf[o++] = ' '; buf[o++] = ' ';
            for (int k = 0; k < 8 && i + k < n; k++) buf[o++] = data[i + k] >= 32 && data[i + k] < 127 ? char(data[i + k]) : '.';
            buf[o++] = '\n';
        }
    } else {
        int col = 0, lines = 0;
        unsigned word = 0;                 /* where the last word of this line starts */
        for (int i = 0; i < n && lines < 2100; i++) {
            const uint8_t c = data[i];
            if (c == '\r' && i + 1 < n && data[i + 1] == '\n') continue;
            if (c == '\n' || c == '\r') { buf[o++] = '\n'; col = 0; word = o; lines++; continue; }
            if (col == W) {
                const unsigned tail = o - word;
                if (c != ' ' && tail < unsigned(W) && word) {      /* the word goes to the next line */
                    buf[word - 1] = '\n'; col = int(tail);
                } else { buf[o++] = '\n'; col = 0; word = o; if (c == ' ') { lines++; continue; } }
                lines++;
            }
            buf[o++] = c == '\t' ? ' ' : c >= 32 && c < 127 ? char(c) : '.';
            col++;
            if (c == ' ' || c == '\t') word = o;
        }
    }
    buf[o] = 0;
    if (!n) scat(buf, "\n This file is empty.\n", sizeof buf);
    else if (uint32_t(n) < size) scat(buf, "\n (Only the start of the file is shown.)\n", sizeof buf);
    viewer(name, buf);
}

/* F5, Internal Drive: the disk with what was written to it. */
void UceMenu::save_disk()
{
    char name[48], to[300], err[80] = "", m[160];
    host.disk_name(name, sizeof name);
    if (!name[0]) { notice("No disk mounted."); return; }
    if (host.disk_busy() && !confirm("The drive is still working, so a file on the disk may be incomplete. Save anyway?")) return;
    to[0] = 0;
    const char *file = host.disk_file();
    if (!file[0] && !own_drive()) return;
    if (!file[0]) { scpy(to, path[0] ? path : "SD:/", sizeof to); scat(to, name, sizeof to); }
    int rc = host.save_disk(to, false, err, sizeof err);
    if (rc && !icmp(err, "exists")) {
        scpy(m, name, sizeof m); scat(m, " is already in this folder. Replace it?", sizeof m);
        if (!confirm(m)) return;
        rc = host.save_disk(to, true, err, sizeof err);
    }
    if (rc) { scpy(m, "Not saved. ", sizeof m); scat(m, err, sizeof m); notice(m); return; }
    host.disk_name(name, sizeof name);
    scpy(m, "Saved as ", sizeof m); scat(m, name, sizeof m); scat(m, ".", sizeof m);
    reload();
    notice(m);
}
/* One line of text, up to max - 1 characters. false: left with RUN/STOP. */
bool UceMenu::ask_text(const char *msg, char *text, unsigned max, bool empty_ok)
{
    SavedScreen sv; memcpy(sv.ch, ch, sizeof ch); memcpy(sv.col, col, sizeof col); memcpy(sv.bg, bgc, sizeof bgc);
    const int w = 36, h = 7, x = (W - w) / 2, y = (H - h) / 2;
    unsigned len = slen(text);
    bool ok = false;
    for (;;) {
        box(x, y, w, h);
        at(x + 2, y + 1); fg = c_fg; out(msg);
        at(x + 2, y + 3); fg = c_sel; out(len > unsigned(w - 5) ? text + len - (w - 5) : text);
        if (len + 1 < max) { rev = true; putc_raw(' '); rev = false; }
        at(x + 2, y + 5); fg = c_fg; out("RETURN = Ok   RUN/STOP = Cancel");
        host.show();
        const UceKey k = get_key();
        if (k.code == UK_RETURN) { if (len || empty_ok) { ok = true; break; } }
        else if (k.code == UK_STOP || k.code == UK_MENU) break;
        else if (k.code == UK_DEL || k.code == UK_LEFT) { if (len) text[--len] = 0; }
        else if (k.code == UK_HOME) text[len = 0] = 0;
        else if ((k.code == UK_CHAR && !k.cbm) || k.code == UK_SPACE) {
            const char c = k.code == UK_SPACE ? ' ' : k.ch;
            if (c >= ' ' && c < 127 && len + 1 < max) { text[len++] = c; text[len] = 0; }
        }
    }
    memcpy(ch, sv.ch, sizeof ch); memcpy(col, sv.col, sizeof col); memcpy(bgc, sv.bg, sizeof bgc);
    return ok;
}
/* Make text usable as a file name; false if nothing is left. */
static bool file_name(char *s)
{
    unsigned n = 0;
    for (const char *p = s; *p; p++) {
        const char c = *p;
        if (n || (c != ' ' && c != '.')) s[n++] = strchr("\\/:*?\"<>|", c) || uint8_t(c) < 32 ? '_' : c;
    }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '.')) n--;
    s[n] = 0;
    return n != 0;
}
void UceMenu::directory(const char *full, const char *name)
{
    static char buf[40000];
    char err[80] = "";
    if (host.disk_dir(full, buf, sizeof buf, err, sizeof err)) { notice(err); return; }
    viewer(name, buf);
}
/* The ending of a file stays, so it keeps its kind. */
void UceMenu::rename_entry(const UceEntry &e)
{
    char name[64], end[8] = "", from[300], to[300], msg[40], err[96] = "";
    scpy(name, e.name, sizeof name);
    const char *x = ext_of(name);
    const unsigned xl = slen(x);
    if (!e.dir && xl && xl <= 4 && x - name > 1) { scpy(end, x - 1, sizeof end); name[x - 1 - name] = 0; }
    scpy(msg, "New name", sizeof msg);
    if (end[0]) { scat(msg, " (without ", sizeof msg); scat(msg, end, sizeof msg); scat(msg, ")", sizeof msg); }
    scat(msg, ":", sizeof msg);
    if (!ask_text(msg, name, unsigned(sizeof name - slen(end)))) return;
    if (!file_name(name)) { notice("This name cannot be used."); return; }
    scat(name, end, sizeof name);
    if (!strcmp(name, e.name)) return;
    if (slen(path) + sizeof name > 240) { notice("The folder names are too long."); return; }
    scpy(from, path, sizeof from); scat(from, e.name, sizeof from);
    scpy(to, path, sizeof to); scat(to, name, sizeof to);
    if (host.rename_file(from, to, e.dir, err, sizeof err)) {
        notice(!icmp(err, "exists") ? "There is already a file or folder with this name." : err);
        return;
    }
    reload();
    for (unsigned i = 0; i < n_ents; i++) if (!strcmp(ents[i].name, name)) cur = i;
}
/* ---------------- copy and delete ---------------- */
unsigned UceMenu::marked()
{
    unsigned n = 0;
    for (unsigned i = 0; i < n_ents; i++) n += ents[i].mark;
    return n;
}
void UceMenu::collect()
{
    const bool m = marked() != 0;
    n_items = 0;
    for (unsigned i = 0; i < n_ents; i++) if (m ? ents[i].mark : i == cur) items[n_items++] = ents[i];
}
/* "BEFORE name AFTER" or "BEFORE 5 items AFTER". */
void UceMenu::item_text(char *o, unsigned max, const char *before, const char *after)
{
    char t[44];
    if (n_items == 1) {
        scpy(t, items[0].name, 40);
        if (slen(items[0].name) >= 40) scat(t, "...", sizeof t);
    } else { utoa(n_items, t); scat(t, " items", sizeof t); }
    scpy(o, before, max); scat(o, t, max); scat(o, after, max);
}
void UceMenu::work_tick(void *arg, uint64_t done)
{
    UceMenu &u = *static_cast<UceMenu *>(arg);
    char t[40], n[12];
    uint64_t pc = u.work_all ? (u.work_base + done) * 100 / u.work_all : 0;
    if (pc > 100) pc = 100;
    u.box(4, 8, 32, 7);
    u.at(6, 9); u.fg = u.c_fg; u.out(u.work_verb ? u.work_verb : u.copying ? "Copying" : "Deleting");
    if (u.n_items > 1) { scpy(t, " ", sizeof t); utoa(u.work_item + 1, n); scat(t, n, sizeof t); scat(t, " of ", sizeof t); utoa(u.n_items, n); scat(t, n, sizeof t); u.out(t); }
    utoa(unsigned(pc), n, 3); scat(n, "%", sizeof n);
    u.at(30, 9); u.fg = u.c_sel; u.out(n);
    scpy(t, u.work_name, 29); u.at(6, 11); u.out(t);
    u.at(6, 13); u.fg = u.c_fg; u.out("RUN/STOP = Cancel");
    u.host.show();
}
/* Browse to a folder on any drive. */
bool UceMenu::choose_folder(char *to, unsigned max)
{
    const unsigned rows = unsigned(H - 4);
    cur = top = 0; seek_len = 0;
    path[0] = 0;                               /* start at the drives */
    reload();
    for (;;) {
        if (cur < top) top = cur;
        if (cur >= top + rows) top = cur - rows + 1;
        draw_browser();
        if (ftp_error[0] || ftp_part) { ftp_messages(); draw_browser(); }
        host.show();
        host.watch_drives = true;
        const UceKey k = get_key();
        host.watch_drives = false;
        if (k.code == UK_STOP || k.code == UK_MENU || k.code == UK_F8) return false;
        if (k.code == UK_UP) { if (cur) cur--; }
        else if (k.code == UK_DOWN) { if (cur + 1 < n_ents) cur++; }
        else if (k.code == UK_F1 || k.code == UK_PGUP) cur = cur > rows / 2 ? cur - rows / 2 : 0;
        else if (k.code == UK_F7 || k.code == UK_PGDN) cur = cur + rows / 2 < n_ents ? cur + rows / 2 : n_ents ? n_ents - 1 : 0;
        else if (k.code == UK_LEFT) level_up();
        else if (k.code == UK_DRIVES) drives_changed();
        else if (k.code == UK_RIGHT || (k.code == UK_RETURN && (!*path || at_servers(path)))) { if (n_ents) enter_dir(ents[cur].name); }
        else if (k.code == UK_CHAR && !k.cbm) quick_seek(k.ch);
        else if (k.code == UK_RETURN) {
            /* By name: the marked folder, or the one that is open. */
            char open_name[48], into[2][40], enter[40], name[23];
            display_path(path, open_name, sizeof open_name);
            const char *list[3]; int n = 0;
            if (n_ents) {
                scpy(name, ents[cur].name, sizeof name);
                scpy(into[0], "Copy into ", sizeof into[0]); scat(into[0], name, sizeof into[0]);
                list[n++] = into[0];
            }
            scpy(into[1], "Copy into ", sizeof into[1]); scat(into[1], open_name, sizeof into[1]);
            list[n++] = into[1];
            if (n_ents) { scpy(enter, "Open ", sizeof enter); scat(enter, name, sizeof enter); list[n++] = enter; }
            const int a = pick(nullptr, list, n, 0);
            if (a == 2) enter_dir(ents[cur].name);
            else if (a >= 0) {
                scpy(to, path, max);
                if (n_ents && a == 0) { scat(to, ents[cur].name, max); scat(to, "/", max); }
                return true;
            }
        }
    }
}
/* The name a copy gets: a server's names may have characters the RAD's drives
   do not take. */
void UceMenu::copy_name(const char *name, const char *from, const char *to, char *out, unsigned max)
{
    if (is_ftp(from) && !is_ftp(to)) host.ftp_local_name(name, out, max < 200 ? max : 200); else scpy(out, name, max);
}
/* Copy items[] to a folder chosen now. Afterwards the menu is back where it
   was. */
void UceMenu::copy_items()
{
    char back[sizeof path], to[260] = "", title[60], m[300] = "";
    const unsigned back_cur = cur, back_top = top;
    collect();
    if (!n_items) return;
    scpy(back, path, sizeof back);
    item_text(title, sizeof title, "", "");
    copying = title;
    if (choose_folder(to, sizeof to)) {
        char from[300], dest[300], err[128] = "", where[48];
        const unsigned tl = slen(to), bl = slen(back);
        display_path(to, where, sizeof where);
        UceTotal all = { 0, 0, 0, 0 };
        unsigned copied = 0;
        int over = UceHost::COPY_ASK;
        const bool file = n_items == 1 && !items[0].dir;
        if (!icmp(to, back)) scpy(m, n_items > 1 ? "They are already in this folder." : "It is already in this folder.", sizeof m);
        box(10, 10, 20, 3); at(12, 11); fg = c_fg; out("Counting..."); host.show();
        for (unsigned i = 0; i < n_items && !m[0]; i++) {
            if (bl + slen(items[i].name) >= sizeof from || tl + slen(items[i].name) >= 250) { scpy(m, "The folder names are too long.", sizeof m); break; }
            scpy(from, back, sizeof from); scat(from, items[i].name, sizeof from);
            scpy(dest, to, sizeof dest); copy_name(items[i].name, back, to, dest + tl, unsigned(sizeof dest - tl));
            if (!host.may_change(dest, items[i].dir)) { scpy(m, items[i].name, 60); scat(m, " cannot go there: that place is for the RAD's own files. Use a folder.", sizeof m); }
            else if (host.measure(from, dest, &all, err, sizeof err)) { scpy(m, "Nothing copied. ", sizeof m); scat(m, err, sizeof m); }
        }
        if (!m[0] && all.room > host.free_room(to)) {
            char sz[12];
            size_text(all.room > 0xffffffffu ? 0xffffffffu : uint32_t(all.room), sz);
            scpy(m, "Nothing copied. This needs ", sizeof m);
            const char *z = sz; while (*z == ' ') z++;
            scat(m, z, sizeof m); scat(m, ", more than is free on that drive.", sizeof m);
        }
        const bool go = !m[0];
        work_base = 0; work_all = all.bytes + uint64_t(all.files + all.folders) * UceHost::FILE_WORK;
        for (unsigned i = 0; i < n_items && !m[0]; i++) {
            const char *name = items[i].name;
            scpy(from, back, sizeof from); scat(from, name, sizeof from);
            scpy(dest, to, sizeof dest); copy_name(name, back, to, dest + tl, unsigned(sizeof dest - tl));
            work_name = name; work_item = i;
            draw_browser();
            work_tick(this, 0);
            UceTotal one = { 0, 0, 0, 0 };
            if (n_items > 1) host.measure(from, "", &one, err, sizeof err);
            int rc = host.copy_item(from, dest, over, work_tick, this, err, sizeof err);
            if (rc && !icmp(err, "exists")) {
                /* One answer for everything that follows. */
                draw_browser();
                char q[200]; scpy(q, name, 60); scat(q, " is already there. ", sizeof q);
                int a;
                if (file) { scat(q, "Replace it?", sizeof q); a = popup(q, "No|Yes") == 1 ? UceHost::COPY_REPLACE : 0; }
                else {
                    scat(q, "Add what is missing? Files with the same names:", sizeof q);
                    a = popup(q, "Keep|Replace|Stop");
                    a = a == 0 ? UceHost::COPY_KEEP : a == 1 ? UceHost::COPY_REPLACE : 0;
                }
                if (a) {
                    over = a;
                    draw_browser();
                    rc = host.copy_item(from, dest, over, work_tick, this, err, sizeof err);
                } else scpy(err, "stopped", sizeof err);
            }
            work_base += one.bytes + uint64_t(one.files + one.folders) * UceHost::FILE_WORK;
            if (!rc) { copied++; continue; }
            if (!icmp(err, "stopped")) scpy(m, "Stopped. ", sizeof m);
            else { scpy(m, err, sizeof m); scat(m, " ", sizeof m); }
            char n[12];
            if (n_items == 1) scat(m, items[0].dir ? "Files copied so far stay there. Copy it again to go on." : "Not copied.", sizeof m);
            else { utoa(copied, n); scat(m, n, sizeof m); scat(m, " of ", sizeof m); utoa(n_items, n); scat(m, n, sizeof m); scat(m, " items copied. Copy them again to go on.", sizeof m); }
        }
        draw_browser();
        if (go && !m[0]) {
            if (n_items == 1) scpy(m, "Copied to ", sizeof m);
            else { char n[12]; utoa(copied, n); scpy(m, n, sizeof m); scat(m, " items copied to ", sizeof m); }
            scat(m, where, sizeof m); scat(m, ".", sizeof m);
            if (over == UceHost::COPY_KEEP) scat(m, " Files that were there already were kept.", sizeof m);
        }
        notice(m);
    }
    copying = nullptr;
    scpy(path, back, sizeof path);
    cur = back_cur; top = back_top; seek_len = 0;
    drives_changed();                          /* its stick may be gone by now */
    reload();
}
/* Delete the marked items, or the one under the cursor, with all that is in
   them. A single file asks as before; more than that starts at "No". */
void UceMenu::delete_items()
{
    char full[300], err[128] = "", m[300], n[12];
    if (at_servers(path)) return;
    collect();
    if (!n_items || !*path) return;
    UceTotal all = { 0, 0, 0, 0 };
    const bool file = n_items == 1 && !items[0].dir;
    if (!file) { box(10, 10, 20, 3); at(12, 11); fg = c_fg; out("Counting..."); host.show(); }
    for (unsigned i = 0; i < n_items; i++) {
        if (slen(path) + slen(items[i].name) >= sizeof full) { notice("The folder names are too long."); return; }
        scpy(full, path, sizeof full); scat(full, items[i].name, sizeof full);
        if (!host.may_change(full, items[i].dir)) {
            draw_browser();
            scpy(m, items[i].name, 60); scat(m, " belongs to the RAD and cannot be deleted here.", sizeof m);
            notice(m); return;
        }
        if (host.measure(full, "", &all, err, sizeof err)) { draw_browser(); scpy(m, "Nothing deleted. ", sizeof m); scat(m, err, sizeof m); notice(m); return; }
    }
    draw_browser();
    if (file) { item_text(m, sizeof m, "Delete ", "?"); if (!confirm(m)) return; }
    else {
        const unsigned inside = all.folders - (n_items == 1 ? 1 : 0);
        item_text(m, sizeof m, n_items == 1 ? "Delete folder " : "Delete ", "");
        if (n_items == 1 && !all.files && !inside) scat(m, "? It is empty.", sizeof m);
        else {
            scat(m, n_items == 1 ? " with everything in it: " : " with everything in them: ", sizeof m);
            utoa(all.files, n); scat(m, n, sizeof m); scat(m, all.files == 1 ? " file" : " files", sizeof m);
            if (inside) { scat(m, " and ", sizeof m); utoa(inside, n); scat(m, n, sizeof m); scat(m, inside == 1 ? " folder" : " folders", sizeof m); }
            scat(m, "? They cannot be brought back.", sizeof m);
        }
        if (popup(m, "No|Yes") != 1) return;
    }
    work_base = 0; work_all = all.files + all.folders;
    m[0] = 0;
    for (unsigned i = 0; i < n_items && !m[0]; i++) {
        scpy(full, path, sizeof full); scat(full, items[i].name, sizeof full);
        UceTotal one = { 0, 0, 0, 0 };
        work_name = items[i].name; work_item = i;
        if (!file) { work_tick(this, 0); if (n_items > 1) host.measure(full, "", &one, err, sizeof err); }
        if (host.delete_item(full, work_tick, this, err, sizeof err)) {
            if (!icmp(err, "stopped")) scpy(m, "Stopped. What was not deleted yet is still there.", sizeof m);
            else { scpy(m, "Not everything was deleted. ", sizeof m); scat(m, err, sizeof m); }
        }
        work_base += one.files + one.folders;
    }
    reload();
    draw_browser();
    if (m[0]) notice(m);
}
static const char *const drive_nums[] = { "8", "9", "10", "11" };
/* F5, Drive: a new empty disk in the open folder, and into the drive. */
void UceMenu::blank_disk()
{
    char name[17] = "", file[24], to[300], err[80] = "", m[160];
    if (!own_drive() || !drop_changes()) return;
    static const char *const types[] = { "D64 (1541, 664 blocks)", "D81 (1581, 3160 blocks)", "IMG (PC 720 KB, 1581)", "D8H (1581 HD, 6320 blocks)" };
    const int big = pick("New Disk", types, 4, host.drive_1581() ? 1 : 0);
    if (big < 0) return;
    if (!ask_text("Name of the new disk:", name, sizeof name)) return;
    /* The file has the same name, without what a file name cannot have. */
    unsigned n = 0;
    for (; name[n]; n++) file[n] = lower(name[n]);
    file[n] = 0;
    if (!file_name(file)) scpy(file, "disk", sizeof file);
    scat(file, big == 3 ? ".d8h" : big == 2 ? ".img" : big ? ".d81" : ".d64", sizeof file);
    scpy(to, path[0] ? path : "SD:/", sizeof to); scat(to, file, sizeof to);
    int rc = host.blank_disk(to, name, false, err, sizeof err);
    if (rc && !icmp(err, "exists")) {
        scpy(m, file, sizeof m); scat(m, " is already there. Replace it with an empty disk?", sizeof m);
        if (popup(m, "No|Yes") != 1) return;
        rc = host.blank_disk(to, name, true, err, sizeof err);
    }
    if (!rc) { reload(); draw_browser(); rc = host.mount_disk(to, false, err, sizeof err); }
    if (rc) { scpy(m, "No new disk. ", sizeof m); scat(m, err, sizeof m); notice(m); return; }
    settings.drive_emulated = 1; if (host.unit) { settings.drive2 = 1; settings_dirty = true; }
    scpy(m, file, sizeof m); scat(m, " is in drive ", sizeof m); scat(m, drive_nums[drive_number(host.unit) - 8], sizeof m); scat(m, ".", sizeof m);
    notice(m);
}
/* Before another disk goes in or this one comes out. */
bool UceMenu::drop_changes()
{
    if (!host.disk_changed()) return true;
    return popup(host.unit ? "The disk in the second drive was changed and not saved. Lose the changes?" : "The disk in the internal drive was changed and not saved. Lose the changes?", "No|Yes") == 1;   /* RETURN alone keeps them */
}

/* F5, Network: a code to type into the web page, instead of the long key. */
void UceMenu::connect_browser()
{
    char code[8], address[48];
    static char buf[640];
    host.pair_code(code, address, sizeof address);
    if (!address[0]) { notice("There is no network. Check the Pi's network cable."); return; }
    buf[0] = 0;
    scat(buf, "\n Open this address on your computer,\n phone or tablet:\n\n   ", sizeof buf);
    scat(buf, address, sizeof buf);
    scat(buf, "\n\n When the page asks for it, type this\n code:\n\n   ", sizeof buf);
    scat(buf, code, sizeof buf);
    scat(buf, "\n\n It works once, for 10 minutes. After\n that the browser stays connected.\n", sizeof buf);
    viewer("Connect a Web Browser", buf);
}

static const char *const reu_names[] = { "None", "128 KB (1700)", "256 KB (1764)", "512 KB (1750)", "1 MB", "2 MB", "4 MB", "8 MB", "16 MB" };
static const unsigned reu_sizes[] = { 0, 128, 256, 512, 1024, 2048, 4096, 8192, 16384 };
static const char *const turbo_names[] = { "1 MHz (Normal)", "2 MHz", "3 MHz", "4 MHz", "5 MHz", "6 MHz", "8 MHz", "10 MHz",
                                           "12 MHz", "14 MHz", "16 MHz", "20 MHz", "24 MHz", "32 MHz", "40 MHz", "48 MHz", "64 MHz" };
static const uint8_t turbo_mhz[17] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 14, 16, 20, 24, 32, 40, 48, 64 };   /* as on the Ultimate 64, and the C64 Ultimate's 64 */
static int turbo_index(unsigned mhz) { int i = 16; while (i && turbo_mhz[i] > mhz) i--; return i; }
static const char *const turbo_modes[] = { "Off", "Manual", "U64 Turbo Registers", "TurboEnable Bit", "C64U Turbo Registers" };
static int reu_index(unsigned kb) { for (int i = 0; i < 9; i++) if (reu_sizes[i] == kb) return i; return 0; }

static const char *const no_drive_rom = "There is no drive ROM. Press RETURN on a ROM file (16K for a 1541, 32K for a 1581), or put it on the SD card as roms/1541.rom or roms/1581.rom.";
bool UceMenu::drive_on(int unit)
{
    const int was = host.unit; host.unit = unit;
    const bool on = host.drive_available() && host.drive_emulated();
    host.unit = was;
    return on;
}
/* The second drive needs the first: on, it switches that on too; the first
   one off takes the second along, and back again when it is on. */
void UceMenu::turn_drive(int unit, bool on)
{
    const int was = host.unit; host.unit = unit;
    if (on && !host.drive_available()) notice(no_drive_rom);
    else {
        host.set_drive_emulated(on); settings_dirty = true;
        if (unit) { settings.drive2 = on; if (on) settings.drive_emulated = 1; }
        else settings.drive_emulated = on;
    }
    host.unit = was;
}
/* F5, the first (0) or second (1) internal drive. */
void UceMenu::drive_tasks(int unit)
{
    if (!host.drive_available()) { notice(no_drive_rom); return; }
    enum { ONOFF, BLANK, SAVE, PROTECT, UNMOUNT, RESET };
    host.unit = unit;
    const bool on = host.drive_emulated();
    const char *items[6]; uint8_t id[6]; int n = 0;
    char dn[40]; host.disk_name(dn, sizeof dn);
    items[n] = !on ? "Turn On" : unit ? "Turn Off" : "Turn Off (Use Real Drives)"; id[n++] = ONOFF;
    items[n] = "New Blank Disk"; id[n++] = BLANK;
    if (on && dn[0]) {
        items[n] = "Save Disk"; id[n++] = SAVE;
        items[n] = host.disk_protected() ? "Allow Writing" : "Write-Protect Disk"; id[n++] = PROTECT;
        items[n] = "Unmount Disk"; id[n++] = UNMOUNT;
    }
    if (on) { items[n] = "Reset Drive"; id[n++] = RESET; }
    const int a = pick(nullptr, items, n, 0, 12, 5 + unit);
    if (a >= 0) switch (id[a]) {
    case ONOFF:
        turn_drive(unit, !on);
        break;
    case BLANK: blank_disk(); break;
    case SAVE: save_disk(); break;
    case PROTECT: host.protect_disk(!host.disk_protected()); break;
    case UNMOUNT: if (drop_changes()) host.unmount_disk(); break;
    case RESET: host.drive_reset(); break;
    }
    host.unit = 0;
}
/* Two drives cannot have the same number: they change places. */
void UceMenu::set_number(int unit, int n)
{
    const int old = drive_number(unit), was = host.unit;
    if (n == old) return;
    if (drive_number(!unit) == n) { drive_number(!unit) = old; host.unit = !unit; host.set_drive_number(old); }
    drive_number(unit) = n; host.unit = unit; host.set_drive_number(n);
    host.unit = was; settings_dirty = true;
}

/* "Drive 8", "Drive 9 (Off)" */
void UceMenu::drive_label(int unit, char *t, unsigned max)
{
    scpy(t, "Drive ", max); scat(t, drive_nums[drive_number(unit) - 8], max);
    if (!drive_on(unit)) scat(t, " (Off)", max);
}

/* F5 only does things; settings are in F2, facts in F4. What cannot work
   just now is not in the list. */
static void clock_text(char *o, unsigned s)      /* 1:05 */
{
    char t[12]; utoa(s / 60, o); utoa(s % 60, t); const unsigned l = slen(o); o[l] = ':'; o[l + 1] = s % 60 < 10 ? '0' : t[0];
    o[l + 2] = s % 60 < 10 ? t[0] : t[1]; o[l + 3] = 0;
}
void UceMenu::tasks()
{
    enum { G_RESET, G_DRIVE, G_DRIVE2, G_TAPE, G_CART, G_MEMORY, G_PRINTER, G_NETWORK, G_TOOLS, G_SEARCH };
    enum { A_RESET, A_REBOOT, A_FREEZE, A_BUS, A_CART_OFF, A_CART_SAVE, A_REU_SAVE, A_REU_LOAD, A_MEM_SAVE,
           A_PAGE, A_BROWSER, A_KEY, A_MONITOR, A_COPY_ROM, A_IOMAP, A_LOG, A_TAPE };        /* A_TAPE + UceHost::TAPE_...: the last ones */
    int last = G_RESET;
    for (;;) {
        draw_browser();                  /* a new file may be in the list by now */
        const char *groups[10]; uint8_t gid[10]; int gn = 0, g = 0;
        char d1[20], d2[20];
        const auto group = [&](int id, const char *name) { if (id == last) g = gn; groups[gn] = name; gid[gn++] = uint8_t(id); };
        drive_label(0, d1, sizeof d1); drive_label(1, d2, sizeof d2);
        group(G_RESET, "Reset");
        group(G_DRIVE, d1); group(G_DRIVE2, d2);
        if (tape_in) group(G_TAPE, "Tape");
        if (host.cart_present()) group(G_CART, "Cartridge");
        group(G_MEMORY, "Memory");
        if (settings.printer) group(G_PRINTER, "Printer");
        group(G_NETWORK, "Network"); group(G_TOOLS, "Tools"); group(G_SEARCH, "Online Search");
        own = UK_F5;
        g = pick(nullptr, groups, gn, g, 22, 3);
        own = 0;
        if (g < 0) return;
        last = gid[g];
        if (last == G_DRIVE || last == G_DRIVE2) { drive_tasks(last == G_DRIVE2); continue; }
        if (last == G_SEARCH) { search(); if (closing) return; continue; }

        const char *items[5]; uint8_t id[5]; int n = 0;
        const auto item = [&](int i, const char *name) { items[n] = name; id[n++] = uint8_t(i); };
        char reu[80] = "", tape_at[32] = "";
        switch (last) {
        case G_RESET:
            item(A_RESET, "Reset C64");
            if (host.cart_present()) item(A_CART_OFF, "Detach Cartridge & Reset C64");
            item(A_REBOOT, "Reboot C64");
            if (host.cart_present() && host.cart_freezer()) item(A_FREEZE, "Freeze");
            item(A_BUS, "Give Bus to Real C64");
            break;
        case G_TAPE: {
            tape_status t; tape_get_status(&t);
            clock_text(tape_at, t.ms / 1000); scat(tape_at, " of ", sizeof tape_at); clock_text(tape_at + slen(tape_at), t.length_ms / 1000);
            if (t.play) item(A_TAPE + UceHost::TAPE_STOP, "Stop"); else item(A_TAPE + UceHost::TAPE_PLAY, "Press Play");
            item(A_TAPE + UceHost::TAPE_REWIND, "Rewind"); item(A_TAPE + UceHost::TAPE_FORWARD, "Forward 1 Minute");
            item(A_TAPE + UceHost::TAPE_OUT, "Remove Tape");
            break;
        }
        case G_CART:
            item(A_CART_OFF, "Remove Cartridge");
            if (host.cart_flash()) item(A_CART_SAVE, "Save Flash to SD");
            break;
        case G_MEMORY: {
            if (host.reu_kb()) item(A_REU_SAVE, "Save REU Memory");
            const char *p = settings.reu_image; if (*p == '/') p++;      /* "/SD/x.reu", as the C64 sees it */
            unsigned i = 0; while (p[i] && p[i] != '/' && i < 8) reu[i] = p[i], i++;
            reu[i] = 0; scat(reu, ":", sizeof reu); scat(reu, p[i] ? p + i : "/", sizeof reu);
            uint8_t one;
            if (*p && host.read_start(reu, &one, 1) == 1) item(A_REU_LOAD, "Load REU Image");
            item(A_MEM_SAVE, "Save C64 Memory");
            break;
        }
        case G_PRINTER: item(A_PAGE, "Eject Page"); break;
        case G_NETWORK:
            item(A_BROWSER, "Connect a Web Browser");
            if (*host.network_key()) item(A_KEY, "Show Network Key");
            break;
        case G_TOOLS:
            item(A_MONITOR, "Machine Code Monitor");
            if (!host.cart_present()) item(A_COPY_ROM, "Copy ROM from Real Drive");
            item(A_IOMAP, "Addresses & Conflicts"); item(A_LOG, "Show Log");
            break;
        }
        const int a = pick(last == G_TAPE ? tape_at : nullptr, items, n, 0, 12, 4 + g);
        if (a < 0) continue;
        if (id[a] >= A_TAPE) { host.tape(id[a] - A_TAPE); if (id[a] == A_TAPE + UceHost::TAPE_PLAY) closing = true; if (closing) return; continue; }
        switch (id[a]) {
        case A_RESET: host.reset_c64(); restarted = closing = true; break;
        case A_REBOOT: host.reboot_c64(); restarted = closing = true; break;
        case A_FREEZE: host.cart_freeze(); restarted = closing = true; break;
        case A_BUS:
            if (confirm("Give the bus back to the real C64? The RAD stops until you press its button.")) { released = true; host.release_bus(); closing = true; }
            break;
        case A_CART_OFF: host.cart_remove(); restarted = closing = true; break;
        case A_CART_SAVE: {
            char nm[40]; host.cart_name(nm, 33);
            for (char *p = nm; *p; p++) if (!((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || *p == '-')) *p = ' ';
            save_memory(2, "Save the cartridge as:", nm[0] && nm[0] != ' ' ? nm : "cartridge", "crt");
            break;
        }
        case A_REU_SAVE: save_memory(0, "Save the REU memory as:", "reu", "reu"); break;
        case A_REU_LOAD: load_reu(reu, unsigned(settings.reu_offset), 0); break;
        case A_MEM_SAVE: save_memory(1, "Save the C64's 64K as:", "memory", "bin"); break;
        case A_PAGE: eject_page(); break;
        case A_BROWSER: connect_browser(); break;
        case A_KEY: {
            char b[160];
            scpy(b, "\n This key lets programs on your PC\n control the C64. Keep it to yourself.\n\n ", sizeof b);
            scat(b, host.network_key(), sizeof b); scat(b, "\n", sizeof b);
            viewer("Network Key", b);
            break;
        }
        case A_MONITOR: monitor(); break;
        case A_COPY_ROM: copy_rom(); break;
        case A_IOMAP: expansion(); break;
        case A_LOG: show_log(); break;
        }
        if (closing) return;
    }
}

/* F5, Tools: the ROM of a real 1541, 1571 or 1581 to the SD card. */
void UceMenu::copy_rom()
{
    static const char *const nr[] = { "Drive 8", "Drive 9", "Drive 10", "Drive 11" };
    char err[64] = "";
    const int r = pick("Copy the ROM of", nr, 4, 0);
    if (r < 0 || !confirm("This resets the C64. The internal drives are off until the copy is done. Continue?")) return;
    if (host.copy_drive_rom(8 + r, err, sizeof err)) { notice(err[0] ? err : "Failed."); return; }
    restarted = closing = true;
}

/* ---- F2: settings pages ---- */
enum { PG_C64, PG_DRIVES, PG_VIDEO, PG_SOUND, PG_ROMS, PG_NETWORK, PG_MODEM, PG_INPUT, PG_CLOCK, PG_MENU, PG_SAVE, PAGES };
static const char *const page_names[PAGES] = {
    "C64", "Drives", "Video", "Sound", "ROMs", "Network", "Modem and Printer",
    "Keyboard and Mouse", "Clock", "Menu", "Save and Reset",
};

void UceMenu::save_reset()
{
    static const char *const items[] = { "Save to SD", "Save to .cfg File", "Reset to Defaults" };
    const int a = pick("Save and Reset", items, 3, 0);
    if (a == 0) { notice(host.save_settings(&settings) ? "Settings saved." : "Could not write the SD card."); settings_dirty = false; }
    else if (a == 1) save_cfg();
    else if (a == 2 && popup("Reset all settings to their defaults?", "No|Yes") == 1) {
        bool roms = host.jiffy();
        for (int i = 0; i < UCE_ROM_1541 + 1; i++) if (settings.rom[i][0]) roms = true;
        UceSettings n = settings;
        uce_settings_default(&n);
        n.tv_out = settings.tv_out;          /* the output itself is in kcore-tv.txt and stays */
        apply(n);                            /* all of it now: a real drive left on the bus upsets fast loaders */
        host.set_cia_type(0);
        if (host.dolphin()) { char e[64]; host.set_dolphin(false, e, sizeof e); restarted = closing = true; }
        if (host.composite()) host.set_composite(false);
        apply_scheme();
        settings_dirty = true;
        notice("Done. Network and HDMI sync change at the next power-on.");
        if (roms) { host.set_jiffy(false); restarted = closing = true; }
    }
}

void UceMenu::config()
{
    const int n = PAGES;
    int sel = 0;
    for (;;) {
        frame("Settings");
        footer("/Config", "RUN/STOP=BACK");
        keys_line();
        for (int i = 0; i < n; i++) {
            const bool s = i == sel;
            fg = s ? c_sel : c_fg; bg_sel = s ? uint8_t(c_selbg + 1) : 0; rev = false;
            line_at(2 + i, page_names[i]);
            bg_sel = 0;
        }
        host.show();
        own = UK_F2;
        const UceKey k = get_key();
        own = 0;
        if (k.code == UK_UP) sel = sel > 0 ? sel - 1 : n - 1;
        else if (k.code == UK_DOWN) sel = sel + 1 < n ? sel + 1 : 0;
        else if (k.code == UK_RETURN || k.code == UK_RIGHT) { if (sel == PG_SAVE) save_reset(); else config_page(sel); }
        else if (k.code == UK_STOP || k.code == UK_LEFT) return;
        if (closing) return;
    }
}

/* ---------------- more SIDs on HDMI ---------------- */
struct SidSetup { const char *name; int addr, split; };
static const SidSetup sid_setups[] = {
    { "One SID", 0, 0 },
    { "Two SIDs ($D400, $D420)", 0xd420, 0 },
    { "Two SIDs ($D400, $D500)", 0xd500, 0 },
    { "3 or 4 SIDs ($D400-$D460)", 0xd420, 2 },
    { "Eight SIDs", 0xd420, 7 },
};
enum { SID_SETUPS = sizeof sid_setups / sizeof sid_setups[0] };

static const char *sid_setup_name(const UceSettings &s)
{
    for (const SidSetup &p : sid_setups) if (p.addr == s.sid2_addr && (!p.addr || p.split == s.sid_split)) return p.name;
    return "Own Setup";
}

/* "$D420" */
static const char *hex_addr(int a, char *t)
{
    t[0] = '$';
    for (int i = 0; i < 4; i++) t[1 + i] = "0123456789ABCDEF"[(a >> (12 - 4 * i)) & 15];
    t[5] = 0;
    return t;
}

/* Which SID answers where, as UCE's address editor shows it. */
void UceMenu::sid_map()
{
    static const char *const cols[] = { "D400", "D500", "D600", "D700", "DE00", "DF00" };
    frame("SID Addresses");
    footer("/Config", "Any key: back");
    for (int c = 0; c < 6; c++) { at(5 + c * 6, 2); fg = c_config; out(cols[c]); }
    const bool split = settings.sid_split != 0;
    for (int r = 0; r < 8; r++) {
        char t[4] = { "02468ACE"[r], '0', 0 };
        at(1, 4 + r); fg = c_config; out(t);
        for (int c = 0; c < 6; c++) {
            const int n = xsid_block[c * 8 + r];
            t[0] = '.'; t[1] = 0;
            if (n) { t[0] = char('1' + (n - 1) / 4); if (split) { t[1] = char('A' + (n - 1) % 4); t[2] = 0; } }
            at(6 + c * 6, 4 + r); fg = n > 4 ? c_sel : c_fg; out(t);
        }
    }
    fg = c_fg;
    at(1, 13); out("1: SID 1, the copy of the real SID");
    if (settings.sid2_addr) { at(1, 14); out("2: SID 2"); }
    if (split) { at(1, 15); out("A-D: the parts made by Range Split"); }
    at(1, 17); out("The real SID plays all of $D400-$D7FF");
    at(1, 18); out("that is 1, 1A or a dot here.");
    host.show();
    get_key();
}

void UceMenu::sid_page()
{
    static const char *const en_dis[] = { "Disabled", "Enabled" };
    static const char *const models[] = { "6581", "8580" };
    const char *const *const splits = sid_split_names, *const *const vols = sid_vol_names, *const *const pans = sid_pan_names;
    int sel = 0;
    for (;;) {
        char a2[8];
        const struct { const char *name; const char *value; } it[] = {
            { "SID Setup", sid_setup_name(settings) },
            { "SID 2 Address", settings.sid2_addr ? hex_addr(settings.sid2_addr, a2) : "Unmapped" },
            { "Range Split", splits[settings.sid_split] },
            { "Auto Address Mirroring", en_dis[settings.sid_mirror] },
            { "SID 2 Model", models[settings.sid2_model] },
            { "Vol SID 1", vols[settings.sid_vol[0]] },
            { "Vol SID 2", vols[settings.sid_vol[1]] },
            { "Pan SID 1", pans[settings.sid_pan[0]] },
            { "Pan SID 2", pans[settings.sid_pan[1]] },
            { "Show SID Addresses", "-->" },
        };
        const int n = int(sizeof it / sizeof it[0]);
        frame("SID Setup");
        footer("/Config", "RUN/STOP=BACK");
        keys_line();
        for (int i = 0; i < n; i++) {
            const bool s = i == sel;
            fg = s ? c_sel : c_fg; bg_sel = s ? uint8_t(c_selbg + 1) : 0; rev = false;
            at(0, 2 + i);
            out(it[i].name);
            const int vl = int(slen(it[i].value));
            while (cx < W - vl - 1 && cx < W) putc_raw(' ');
            fg = c_config; out(it[i].value);
            while (cx < W) putc_raw(' ');
            bg_sel = 0;
        }
        host.show();
        const UceKey k = get_key();
        if (k.code == UK_UP) sel = sel > 0 ? sel - 1 : n - 1;
        else if (k.code == UK_DOWN) sel = sel + 1 < n ? sel + 1 : 0;
        else if (k.code == UK_STOP || k.code == UK_LEFT || k.code == UK_MENU) return;
        else if (k.code == UK_RETURN || k.code == UK_RIGHT) {
            int r = -1;
            switch (sel) {
            case 0: {
                const char *names[SID_SETUPS]; int now = 0;
                for (int i = 0; i < SID_SETUPS; i++) { names[i] = sid_setups[i].name; if (!icmp(names[i], it[0].value)) now = i; }
                r = pick("SID Setup", names, SID_SETUPS, now);
                if (r < 0) break;
                settings.sid2_addr = sid_setups[r].addr; settings.sid_split = sid_setups[r].split; settings.sid_mirror = 1;
                settings.sid_vol[0] = settings.sid_vol[1] = SID_VOL_0DB;
                settings.sid_pan[0] = r ? 3 : 5; settings.sid_pan[1] = r ? 7 : 5;
                if (r && !settings.sid1_hdmi) notice("The SID 1 Copy is off, so SID 1 is only heard from the real chip.");
                break;
            }
            case 1: {
                static char text[48][8]; const char *names[48]; int now = 0;
                names[0] = "Unmapped";
                for (int i = 1; i < 48; i++) {
                    const int a = i < 32 ? 0xd400 + i * 32 : 0xde00 + (i - 32) * 32;
                    names[i] = hex_addr(a, text[i]);
                    if (a == settings.sid2_addr) now = i;
                }
                r = pick("SID 2 Address", names, 48, now);
                if (r < 0) break;
                settings.sid2_addr = !r ? 0 : r < 32 ? 0xd400 + r * 32 : 0xde00 + (r - 32) * 32;
                if (settings.sid2_addr >= 0xde00)
                    notice(settings.sid2_addr < 0xdf00 ? "Only works while no cartridge is attached."
                                                       : "Only works without cartridge and REU, and with UCI ($DF00) or Ultimate Audio ($DF20-$DFFF) off.");
                break;
            }
            case 2: r = pick("Range Split (SIDs 1 and 2)", splits, 8, settings.sid_split); if (r >= 0) settings.sid_split = r; break;
            case 3: r = pick("Auto Address Mirroring", en_dis, 2, settings.sid_mirror); if (r >= 0) settings.sid_mirror = r; break;
            case 4: r = pick("SID 2 Model", models, 2, settings.sid2_model); if (r >= 0) settings.sid2_model = r; break;
            case 5: case 6: r = pick(it[sel].name, vols, SID_VOLS, settings.sid_vol[sel - 5]); if (r >= 0) settings.sid_vol[sel - 5] = r; break;
            case 7: case 8: r = pick(it[sel].name, pans, 11, settings.sid_pan[sel - 7]); if (r >= 0) settings.sid_pan[sel - 7] = r; break;
            case 9: sid_map(); continue;
            }
            if (r >= 0) { host.set_sids(settings); settings_dirty = true; }
        }
    }
}

void UceMenu::eject_page()
{
    char f[32], t[80];
    if (!host.printer_eject(f, sizeof f)) { notice("The page could not be stored. The drive may be full or removed."); return; }
    if (!f[0]) { notice("Nothing has been printed."); return; }
    scpy(t, "Stored as ", sizeof t); scat(t, f, sizeof t); scat(t, " in the folder printer.", sizeof t);
    notice(t);
}

/* What a line of a settings page is. */
enum {
    IT_SCHEME, IT_START_HOME, IT_HOME, IT_REU, IT_SPEED, IT_ROM_SET, IT_UCI, IT_CIA,
    IT_TURBO, IT_BADLINE, IT_DOLPHIN, IT_DRIVE_NO, IT_DRIVE2_NO, IT_SHARE, IT_NET_FROM, IT_NET_NAME,
    IT_MODEM, IT_MODEM_AT, IT_REST, IT_REST_PW, IT_FTPD, IT_MODEL, IT_CLICKS, IT_TIME, IT_ZONE,
    IT_SUMMER, IT_TI, IT_SERVER, IT_CLOCK, IT_SID2, IT_SIDS, IT_MOUSE, IT_MOUSE_SPEED,
    IT_DRIVE, IT_DRIVE2, IT_PAD, IT_PALETTE, IT_SYNC, IT_C64VIDEO, IT_COLUMNS, IT_STATUS, IT_TV, IT_STD, IT_AUDIO,
    IT_SID1, IT_SAMPLER, IT_PRN, IT_NET = IT_PRN + 5, IT_ROM = IT_NET + 4
};

void UceMenu::config_page(int page)
{
    static const char *const prn_types[] = { "Commodore MPS-801", "Epson FX-80", "Okimate 20 (Color)" };
    static const char *const prn_outputs[] = { "Picture (PNG)", "Text (TXT)", "As Received (PRN)" };
    static const char *const prn_numbers[] = { "4", "5" };
    static const char *const prn_lfs[] = { "Only Goes Back", "Feeds a Line" };
    static const char *const en_dis[] = { "Disabled", "Enabled" };
    static const char *const pal_names[] = { "RGB", "YUV (TV Look)" };
    static const char *const rom_names[] = { "Stock", "JiffyDOS" };
    static const char *const summers[] = { "Automatic", "Off", "On (one hour more)" };
    char now[40], server[33];
    static const char *const net_labels[] = { "IP Address", "Subnet Mask", "Gateway", "DNS Server" };
    char net[4][16]; bool net_changed = false;
    static const char *const sid2_names[] = { "None", "$D420", "$D500", "$DE00" };
    static const char *const mouse_ports[] = { "Off", "1351 in Port 1", "1351 in Port 2" };
    static const char *const mouse_speeds[] = { "Slow", "Normal", "Fast", "Very Fast" };
    static const char *const pad_modes[] = { "Digits", "Joystick in Port 1", "Joystick in Port 2" };
    static const char *const drive_vols[] = { "Off", "Low", "Medium", "High" };
    static const char *const modem_names[] = { "Off", "SwiftLink (38400 baud)", "Turbo232 (230400 baud)" };
    static const char *const modem_places[] = { "$DE00, NMI", "$DE00, IRQ", "$DF00, NMI", "$DF00, IRQ" };
    int sel = 0;
    for (;;) {
        struct Item { int id; const char *name; const char *value; };
        Item it[12]; int n = 0;
        char home_val[40], cia_val[32], rom_val[UCE_ROMS][25], std_now[56];
        switch (page) {
        case PG_C64:
            it[n++] = { IT_SPEED, "CPU Speed", turbo_names[turbo_index(host.turbo())] };
            it[n++] = { IT_TURBO, "Turbo Control", turbo_modes[host.turbo_mode() <= 4 ? host.turbo_mode() : 1] };
            it[n++] = { IT_BADLINE, "Turbo Badline Timing", en_dis[host.badline() ? 1 : 0] };
            it[n++] = { IT_REU, "REU Size", reu_names[reu_index(host.reu_kb())] };
            it[n++] = { IT_UCI, "Command Interface (UCI)", en_dis[host.uci_enabled() ? 1 : 0] };
            scpy(cia_val, settings.cia_type == 1 ? "6526 (old)" : settings.cia_type == 2 ? "6526A/8521 (new)" : "As C64: ", sizeof cia_val);
            if (!settings.cia_type) scat(cia_val, host.cia_names(), sizeof cia_val);
            it[n++] = { IT_CIA, "CIA Type", cia_val };
            break;
        case PG_DRIVES:
            it[n++] = { IT_DRIVE, "First Internal Drive", drive_on(0) ? "On" : "Off (Real Drives)" };
            it[n++] = { IT_DRIVE_NO, "First Drive Number", drive_nums[settings.drive_number - 8] };
            it[n++] = { IT_DRIVE2, "Second Internal Drive", drive_on(1) ? "On" : "Off" };
            it[n++] = { IT_DRIVE2_NO, "Second Drive Number", drive_nums[settings.drive2_number - 8] };
            it[n++] = { IT_DOLPHIN, "DolphinDOS", !settings.dolphin ? "Off" : host.dolphin() ? "DolphinDOS 2" : "DolphinDOS 2 (no ROMs)" };
            it[n++] = { IT_SHARE, "Join C64 IEC Bus to Internal", en_dis[settings.bus_share ? 1 : 0] };
            break;
        case PG_VIDEO: {
            static const char *const name[] = { "Same as the C64", "PAL", "NTSC" };
            const char *is = host.video_now();
            it[n++] = { IT_TV, "TV Output", tv_names[settings.tv_out] };
            scpy(std_now, name[settings.video_std], sizeof std_now);
            if (!settings.video_std) { scat(std_now, " (", sizeof std_now); scat(std_now, host.video_c64(), sizeof std_now); scat(std_now, ")", sizeof std_now); }
            if (icmp(settings.video_std ? name[settings.video_std] : host.video_c64(), is)) scat(std_now, " (after a restart)", sizeof std_now);
            it[n++] = { IT_STD, "Video Standard", std_now };
            it[n++] = { IT_PALETTE, "Palette", pal_names[host.composite() ? 1 : 0] };
            if (!host.composite_out()) it[n++] = { IT_SYNC, "HDMI Sync to C64", settings.c64_video && settings.hdmi_sync ? "Waits (C64 Video Port)" : en_dis[settings.hdmi_sync] };
            it[n++] = { IT_C64VIDEO, "C64 Video Port (Experimental)", en_dis[settings.c64_video] };
            it[n++] = { IT_COLUMNS, "BASIC Columns", !settings.columns80 ? "40" : host.columns80() < 0 ? "40 (KERNAL not known)" : "80 (Kawari)" };
            if (!host.composite_out()) it[n++] = { IT_STATUS, "Status Line", en_dis[settings.status_text] };
            break;
        }
        case PG_SOUND:
            it[n++] = { IT_AUDIO, host.composite_out() ? "Sound on the 3.5 mm Jack" : "HDMI Audio", en_dis[host.audio_opt(UCE_AUDIO_HDMI) ? 1 : 0] };
            it[n++] = { IT_SID1, "SID 1 Copy", en_dis[host.audio_opt(UCE_AUDIO_SID1) ? 1 : 0] };
            it[n++] = { IT_MODEL, "SID 1 Copy Model", host.audio_opt(UCE_AUDIO_MODEL) ? "8580" : "6581" };
            it[n++] = { IT_SIDS, "SID Setup", sid_setup_name(settings) };
            it[n++] = { IT_SID2, "Second Real SID", sid2_names[host.audio_opt(UCE_AUDIO_SID2) & 3] };
            it[n++] = { IT_SAMPLER, "Ultimate Audio ($DF20)", en_dis[host.audio_opt(UCE_AUDIO_SAMPLER) ? 1 : 0] };
            it[n++] = { IT_CLICKS, "Drive Sounds", drive_vols[host.audio_opt(UCE_AUDIO_DRIVE) & 3] };
            break;
        case PG_ROMS: {
            static const char *const nm[UCE_ROMS] = { "KERNAL", "BASIC", "Characters", "1541 Drive", "1581 Drive" };
            if (host.jiffy_available()) it[n++] = { IT_ROM_SET, "ROM Set", rom_names[host.jiffy() ? 1 : 0] };
            for (int i = 0; i < UCE_ROMS; i++) {
                const char *f = settings.rom[i], *base = f;
                for (const char *q = f; *q; q++) if (*q == '/') base = q + 1;
                scpy(rom_val[i], !f[0] ? host.default_rom(i)
                               : !icmp(f, "C64") ? "From the C64" : base, 25);
                it[n++] = { IT_ROM + i, nm[i], rom_val[i] };
            }
            break;
        }
        case PG_NETWORK:
            it[n++] = { IT_NET_FROM, "IP Address from", settings.net_fixed ? "These settings" : "The router (DHCP)" };
            if (settings.net_fixed) {
                const char *const v[4] = { settings.net_ip, settings.net_mask, settings.net_gateway, settings.net_dns };
                for (int i = 0; i < 4; i++) it[n++] = { IT_NET + i, net_labels[i], v[i][0] ? v[i] : "None" };
            }
            it[n++] = { IT_NET_NAME, "Name", settings.net_name };
            it[n++] = { IT_REST, "Ultimate REST API", en_dis[settings.rest] };
            it[n++] = { IT_FTPD, "FTP Server", en_dis[settings.ftpd] };
            it[n++] = { IT_REST_PW, "API and FTP Password", settings.rest_password[0] ? "********" : "None" };
            break;
        case PG_MODEM:
            it[n++] = { IT_MODEM, "Modem", modem_names[settings.modem] };
            it[n++] = { IT_MODEM_AT, "Modem Address", modem_places[settings.modem_at] };
            it[n++] = { IT_PRN + 0, "Printer", en_dis[settings.printer] };
            it[n++] = { IT_PRN + 1, "Printer Number", prn_numbers[settings.printer_number - 4] };
            it[n++] = { IT_PRN + 2, "Printer Type", prn_types[settings.printer_type] };
            it[n++] = { IT_PRN + 3, "Pages as", prn_outputs[settings.printer_output] };
            if (settings.printer_type == 1) it[n++] = { IT_PRN + 4, "Carriage Return (Epson)", prn_lfs[settings.printer_lf] };
            break;
        case PG_INPUT:
            it[n++] = { IT_MOUSE, "USB Mouse", mouse_ports[settings.usb_mouse] };
            it[n++] = { IT_MOUSE_SPEED, "Mouse Speed", mouse_speeds[settings.mouse_speed] };
            it[n++] = { IT_PAD, "Number Pad", pad_modes[settings.keypad_joy] };
            break;
        case PG_CLOCK:
            it[n++] = { IT_TIME, "Network Time", en_dis[settings.net_time] };
            it[n++] = { IT_ZONE, "Time Zone", nt_zones[settings.time_zone].label };
            it[n++] = { IT_SUMMER, "Summer Time", summers[settings.time_summer] };
            it[n++] = { IT_TI, "Set TI$ in BASIC", en_dis[settings.time_ti] };
            scpy(server, settings.time_server, sizeof server); it[n++] = { IT_SERVER, "Server", server };
            if (settings.net_time) { host.time_text(now, sizeof now); it[n++] = { IT_CLOCK, "Set Clock Now", now }; }
            break;
        case PG_MENU:
            it[n++] = { IT_SCHEME, "Color Scheme", scheme_names[settings.scheme] };
            it[n++] = { IT_START_HOME, "Enter Home on Startup", en_dis[settings.start_home] };
            scpy(home_val, settings.home[0] ? settings.home : "(none)", sizeof home_val);
            it[n++] = { IT_HOME, "Home Directory", home_val };
            break;
        }
        if (sel >= n) sel = n - 1;
        frame(page_names[page]);
        footer("/Config", "RUN/STOP=BACK");
        keys_line();
        for (int i = 0; i < n; i++) {
            const bool s = i == sel;
            fg = s ? c_sel : c_fg; bg_sel = s ? uint8_t(c_selbg + 1) : 0; rev = false;
            at(0, 2 + i);
            out(it[i].name);
            const int vl = int(slen(it[i].value));
            while (cx < W - vl - 1 && cx < W) putc_raw(' ');
            fg = c_config; out(it[i].value);
            while (cx < W) putc_raw(' ');
            bg_sel = 0;
        }
        host.show();
        const UceKey k = get_key();
        if (k.code == UK_UP) sel = sel > 0 ? sel - 1 : n - 1;
        else if (k.code == UK_DOWN) sel = sel + 1 < n ? sel + 1 : 0;
        else if (k.code == UK_STOP || k.code == UK_LEFT || k.code == UK_MENU) {
            if (!net_changed) return;
            const char *why = settings.net_fixed ? net_problem(settings.net_ip, settings.net_mask, settings.net_gateway, settings.net_dns) : nullptr;
            if (!why) { notice(settings.net_fixed && !settings.net_dns[0] ? "This works after the next power-on. Without a DNS server, the RAD finds no internet names." : "This works after the next power-on."); return; }
            char t[180]; scpy(t, why, sizeof t); scat(t, " Until it is right, the router sets the IP address. Leave it so?", sizeof t);
            if (confirm(t)) return;
            jump = 0;                    /* stay here */
        }
        else if (k.code == UK_RETURN || k.code == UK_RIGHT) {
            int r;
            const int id = it[sel].id;
            switch (id) {
            case IT_PRN: case IT_PRN + 1: case IT_PRN + 2: case IT_PRN + 3: case IT_PRN + 4: {
                const int w = id - IT_PRN;
                static const char *const nm[] = { "Printer", "Printer Number", "Printer Type", "Pages as", "Carriage Return (Epson)" };
                static const char *const *const li[] = { en_dis, prn_numbers, prn_types, prn_outputs, prn_lfs };
                static const uint8_t cnt[] = { 2, 2, 3, 3, 2 };
                int *const v[] = { &settings.printer, &settings.printer_number, &settings.printer_type, &settings.printer_output, &settings.printer_lf };
                const int base = w == 1 ? 4 : 0;
                r = pick(nm[w], li[w], cnt[w], *v[w] - base);
                if (r < 0 || r + base == *v[w]) break;
                *v[w] = r + base; host.set_printer(&settings); settings_dirty = true;
                if (!w && r) notice("Pages go to the folder printer on the SD card. A real printer with the same number must be off.");
                break;
            }
            case IT_SCHEME:
                r = pick("Color Scheme", scheme_names, 6, settings.scheme);
                if (r >= 0) { settings.scheme = r; apply_scheme(); settings_dirty = true; }
                break;
            case IT_START_HOME:
                r = pick("Enter Home on Startup", en_dis, 2, settings.start_home);
                if (r >= 0) { settings.start_home = r; settings_dirty = true; }
                break;
            case IT_HOME: {
                static const char *const hd[] = { "Set to Current Folder", "Clear" };
                r = pick("Home Directory", hd, 2, 0);
                if (r == 0 && is_ftp(path)) notice("The home folder must be on one of the RAD's own drives.");
                else if (r == 0) { scpy(settings.home, path, sizeof settings.home); settings_dirty = true; }
                if (r == 1) { settings.home[0] = 0; settings_dirty = true; }
                break;
            }
            case IT_REU:
                r = pick("REU Size", reu_names, 9, reu_index(host.reu_kb()));
                if (r >= 0) { host.set_reu_kb(reu_sizes[r]); settings.reu_kb = int(reu_sizes[r]); settings_dirty = true; }
                break;
            case IT_SPEED:
                r = pick("CPU Speed", turbo_names, 17, turbo_index(host.turbo()));
                if (r >= 0) {
                    host.set_turbo(turbo_mhz[r]); settings.turbo = turbo_mhz[r]; settings_dirty = true;
                    if (r > 0) notice("The 6510 runs up to this fast, as far as the Pi keeps up. It drops to 1 MHz during disk access. Timing-sensitive games and demos may break.");
                }
                break;
            case IT_ROM_SET:
                r = pick("ROM Set", rom_names, 2, host.jiffy() ? 1 : 0);
                if (r >= 0 && (r == 1) != host.jiffy()) {
                    if (confirm("Changing the ROMs resets the C64. Continue?")) {
                        host.set_jiffy(r == 1); settings.jiffy = r; settings_dirty = true;
                        restarted = closing = true; return;
                    }
                }
                break;
            case IT_UCI:
                r = pick("Command Interface (UCI)", en_dis, 2, host.uci_enabled() ? 1 : 0);
                if (r >= 0) { host.set_uci(r == 1); settings.uci = r; settings_dirty = true; }
                break;
            case IT_CIA: {
                static const char *const cias[] = { "Same as the C64's Chips", "6526 (Old)", "6526A/8521 (New)" };
                r = pick("CIA Type", cias, 3, settings.cia_type);
                if (r >= 0) { host.set_cia_type(r); settings.cia_type = r; settings_dirty = true; }
                break;
            }
            case IT_TURBO:
                r = pick("Turbo Control", turbo_modes, 5, host.turbo_mode());
                if (r >= 0) {
                    host.set_turbo_mode(r); settings.turbo_mode = r; settings_dirty = true;
                    if (r == 2) notice("Programs set the speed with $D031. It starts at 1 MHz.");
                    if (r == 3) notice("Programs switch between 1 MHz and CPU Speed with bit 0 of $D030, or set the speed with $D031. It starts at 1 MHz.");
                }
                break;
            case IT_BADLINE:
                r = pick("Turbo Badline Timing", en_dis, 2, host.badline() ? 1 : 0);
                if (r >= 0) { host.set_badline(r == 1); settings.badline = r; settings_dirty = true; }
                break;
            case IT_DOLPHIN: {
                static const char *const dd[] = { "Off", "DolphinDOS 2 (parallel cable)" };
                char err[128] = "";
                r = pick("DolphinDOS (resets the C64)", dd, 2, host.dolphin() ? 1 : 0);
                if (r < 0 || (r == 1) == host.dolphin()) break;
                if (!host.set_dolphin(r == 1, err, sizeof err)) { notice(err); break; }
                settings.dolphin = r ? 2 : 0; settings_dirty = true;
                if (r && !host.drive_emulated()) notice("DolphinDOS is on. It is fast only with the internal drive, which is off now.");
                else if (r && host.drive_1581()) notice("DolphinDOS is on. It is fast with D64 and G64 disks; the drive is a 1581 now.");
                break;
            }
            case IT_DRIVE: case IT_DRIVE2: {
                static const char *const first[] = { "Off (Real Drives)", "On" }, *const second[] = { "Off", "On" };
                const int unit = id == IT_DRIVE2;
                r = pick(it[sel].name, unit ? second : first, 2, drive_on(unit));
                if (r >= 0 && (r == 1) != drive_on(unit)) turn_drive(unit, r == 1);
                break;
            }
            case IT_DRIVE_NO: {
                r = pick("Drive Number (resets the drive)", drive_nums, 4, settings.drive_number - 8);
                if (r >= 0) set_number(0, r + 8);
                break;
            }
            case IT_DRIVE2_NO:
                r = pick("Second Drive Number (resets it)", drive_nums, 4, settings.drive2_number - 8);
                if (r >= 0) set_number(1, r + 8);
                break;
            case IT_NET_FROM: {
                static const char *const from[] = { "The router (DHCP)", "These settings" };
                r = pick("IP Address from", from, 2, settings.net_fixed);
                if (r < 0 || r == settings.net_fixed) break;
                settings.net_fixed = r; settings_dirty = net_changed = true;
                if (!r) break;
                /* Start with what works now. */
                char *const to[4] = { settings.net_ip, settings.net_mask, settings.net_gateway, settings.net_dns };
                if (!settings.net_ip[0] && host.net_now(net[0], net[1], net[2], net[3])) for (int i = 0; i < 4; i++) scpy(to[i], net[i], 16);
                if (!settings.net_mask[0]) scpy(settings.net_mask, "255.255.255.0", 16);
                notice("Take an IP address that the router gives to no other device.");
                break;
            }
            case IT_NET: case IT_NET + 1: case IT_NET + 2: case IT_NET + 3: {
                const int w = id - IT_NET;
                char *const to[4] = { settings.net_ip, settings.net_mask, settings.net_gateway, settings.net_dns };
                char t[16]; uint8_t b[4]; scpy(t, to[w], sizeof t);
                while (ask_text(net_labels[w], t, sizeof t, w >= 2)) {
                    if (*t && !net_parse4(t, b)) { notice("Four numbers from 0 to 255 with dots, for example 10.0.0.20."); continue; }
                    if (strcmp(t, to[w])) { scpy(to[w], t, 16); settings_dirty = net_changed = true; }
                    break;
                }
                break;
            }
            case IT_NET_NAME: {
                char t[NET_NAME_MAX + 1]; scpy(t, settings.net_name, sizeof t);
                while (ask_text("Name in the network", t, sizeof t)) {
                    if (!net_name_ok(t)) { notice("Letters, digits and hyphens only, and no hyphen at the start or end."); continue; }
                    if (strcmp(t, settings.net_name)) { scpy(settings.net_name, t, sizeof settings.net_name); settings_dirty = net_changed = true; }
                    break;
                }
                break;
            }
            case IT_MODEM:
                r = pick("Modem", modem_names, 3, settings.modem);
                if (r < 0 || r == settings.modem) break;
                settings.modem = r; host.set_modem(r, settings.modem_at); settings_dirty = true;
                if (r) notice("Choose SwiftLink in your terminal program, then dial with ATDT and an address, for example ATDT BBS.EXAMPLE.COM:6400. Fast Turbo232 speeds need a faster CPU.");
                break;
            case IT_MODEM_AT:
                r = pick("Modem Address (as in the program)", modem_places, 4, settings.modem_at);
                if (r < 0 || r == settings.modem_at) break;
                settings.modem_at = r; host.set_modem(settings.modem, r); settings_dirty = true;
                if (r >= 2 && host.reu_kb()) notice("The REU uses $DF00 too and does not work while the modem is on.");
                break;
            case IT_REST:
                r = pick("Ultimate REST API", en_dis, 2, settings.rest);
                if (r < 0 || r == settings.rest) break;
                settings.rest = r; settings_dirty = true;
                if (r) notice(settings.rest_password[0] ? "Programs in your network can use this C64 as they use an Ultimate. They need the password."
                                                        : "Programs in your network can use this C64 as they use an Ultimate. Without a password anyone in your network can.");
                break;
            case IT_FTPD: {
                r = pick("FTP Server", en_dis, 2, settings.ftpd);
                if (r < 0 || r == settings.ftpd) break;
                settings.ftpd = r; settings_dirty = true;
                if (!r) break;
                char m[200] = "FTP programs find the RAD's drives at ftp://"; scat(m, settings.net_name, sizeof m);
                scat(m, settings.rest_password[0] ? ". Any user name and the password below." : ". Without a password anyone in your network can change your files.", sizeof m);
                notice(m);
                break;
            }
            case IT_REST_PW: {
                char t[sizeof settings.rest_password]; scpy(t, settings.rest_password, sizeof t);
                if (!ask_text("Password (empty: none)", t, sizeof t, true) || !strcmp(t, settings.rest_password)) break;
                scpy(settings.rest_password, t, sizeof settings.rest_password); settings_dirty = true;
                break;
            }
            case IT_SHARE:
                r = pick("Join C64 IEC Bus to Internal", en_dis, 2, settings.bus_share ? 1 : 0);
                if (r < 0 || r == settings.bus_share) break;
                settings.bus_share = r; host.set_bus_share(r == 1); settings_dirty = true;
                if (r) notice("Give each device its own number: an internal drive hides a real one with the same number. For demos and copy protected games, switch this off.");
                break;
            case IT_AUDIO: case IT_SID1: case IT_SAMPLER: {
                const int which = id == IT_AUDIO ? UCE_AUDIO_HDMI : id == IT_SID1 ? UCE_AUDIO_SID1 : UCE_AUDIO_SAMPLER;
                r = pick(it[sel].name, en_dis, 2, host.audio_opt(which) ? 1 : 0);
                if (r >= 0) { host.set_audio_opt(which, r); settings_dirty = true; }
                break;
            }
            case IT_MODEL: {
                static const char *const models[] = { "6581", "8580" };
                r = pick("SID 1 Copy Model", models, 2, host.audio_opt(UCE_AUDIO_MODEL));
                if (r >= 0) { host.set_audio_opt(UCE_AUDIO_MODEL, r); settings_dirty = true; }
                break;
            }
            case IT_CLICKS:
                r = pick("Drive Sounds (internal drive)", drive_vols, 4, host.audio_opt(UCE_AUDIO_DRIVE));
                if (r >= 0) { host.set_audio_opt(UCE_AUDIO_DRIVE, r); settings_dirty = true; }
                break;
            case IT_TIME:
                r = pick("Network Time", en_dis, 2, settings.net_time);
                if (r < 0 || r == settings.net_time) break;
                settings.net_time = r; settings_dirty = true;
                if (r && !settings.time_zone) goto zone;    /* no zone chosen yet */
                host.set_time(false);
                break;
            case IT_ZONE: zone: {
                const char *z[64]; int zn = nt_zone_count < 64 ? nt_zone_count : 64;
                for (int i = 0; i < zn; i++) z[i] = nt_zones[i].label;
                r = pick("Time Zone (hours from UTC)", z, zn, settings.time_zone);
                if (r >= 0 && r != settings.time_zone) { settings.time_zone = r; settings_dirty = true; }
                host.set_time(false);
                break;
            }
            case IT_SUMMER:
                r = pick("Summer Time", summers, 3, settings.time_summer);
                if (r >= 0) { settings.time_summer = r; host.set_time(false); settings_dirty = true; }
                break;
            case IT_TI:
                r = pick("Set TI$ after a Reset", en_dis, 2, settings.time_ti);
                if (r >= 0) { settings.time_ti = r; settings_dirty = true; }
                break;
            case IT_SERVER: {
                char t[sizeof settings.time_server]; scpy(t, settings.time_server, sizeof t);
                if (!ask_text("NTP server", t, sizeof t) || !strcmp(t, settings.time_server)) break;
                scpy(settings.time_server, t, sizeof settings.time_server); settings_dirty = true;
                host.set_time(false);
                break;
            }
            case IT_CLOCK:
                host.set_time(true);
                host.time_text(now, sizeof now);
                notice(now);
                break;
            case IT_ROM: case IT_ROM + 1: case IT_ROM + 2: case IT_ROM + 3: case IT_ROM + 4: {
                const int w = id - IT_ROM;
                const char *opts[2]; int no = 0;
                opts[no++] = w == UCE_ROM_1581 ? "File on the SD Card" : host.roms_built_in() ? "As the ROM Set" : "Default (C64 or SD Card)";
                if (w < 3) opts[no++] = "From the C64's Own Chip";
                r = pick("ROM (for a file: RETURN on it)", opts, no, !icmp(settings.rom[w], "C64") ? 1 : 0);
                if (r < 0) break;
                if (r == 1 && !host.own_rom(w)) { notice("This ROM could not be read from the C64."); break; }
                if (w < 3 && !confirm("Changing the ROMs resets the C64. Continue?")) break;
                char err[64] = "";
                if (host.set_rom(w, r ? "C64" : "", err, sizeof err)) { notice(err[0] ? err : "Failed."); break; }
                settings_dirty = true;
                if (w < 3) { restarted = closing = true; return; }
                break;
            }
            case IT_SID2: {
                r = pick("Second Real SID in the C64", sid2_names, 4, host.audio_opt(UCE_AUDIO_SID2) & 3);
                if (r < 0) break;
                host.set_audio_opt(UCE_AUDIO_SID2, r); settings_dirty = true;
                if (r == 0) break;
                if (r == 3 && host.cart_present()) { notice("$DE00 belongs to the cartridge while one is attached. Remove it to use a SID there."); break; }
                const int t = host.sid2_test();
                notice(t == 1 ? "A second SID answers at this address."
                       : t == 2 ? "Only SID 1 answers at this address. No second SID found there."
                       : "No SID answers at this address.");
                break;
            }
            case IT_SIDS: sid_page(); break;
            case IT_MOUSE:
                r = pick("USB Mouse", mouse_ports, 3, settings.usb_mouse);
                if (r >= 0) { settings.usb_mouse = r; host.set_usb_input(settings); settings_dirty = true; }
                break;
            case IT_MOUSE_SPEED:
                r = pick("Mouse Speed", mouse_speeds, 4, settings.mouse_speed);
                if (r >= 0) { settings.mouse_speed = r; host.set_usb_input(settings); settings_dirty = true; }
                break;
            case IT_PAD:
                r = pick("Number Pad", pad_modes, 3, settings.keypad_joy);
                if (r >= 0) { settings.keypad_joy = r; host.set_usb_input(settings); settings_dirty = true; }
                break;
            case IT_PALETTE:
                r = pick("Palette", pal_names, 2, host.composite() ? 1 : 0);
                if (r >= 0) { host.set_composite(r == 1); settings.composite = r; settings_dirty = true; }
                break;
            case IT_SYNC:
                r = pick("HDMI Sync to C64", en_dis, 2, settings.hdmi_sync);
                if (r >= 0) { settings.hdmi_sync = r; host.set_hdmi_sync(r == 1); settings_dirty = true; }
                break;
            case IT_C64VIDEO:
                r = pick("C64 Video Port (Experimental)", en_dis, 2, settings.c64_video);
                if (r >= 0) { settings.c64_video = r; host.set_c64_video(r == 1); settings_dirty = true; }
                break;
            case IT_COLUMNS: {
                static const char *const cols[] = { "40", "80 (Kawari)" };
                r = pick("BASIC Columns", cols, 2, settings.columns80);
                if (r < 0 || r == settings.columns80) break;
                if (r && host.columns80() < 0) { notice("The KERNAL in use has another screen editor, so only 40 columns work with it."); break; }
                settings.columns80 = r; host.set_columns80(r == 1); settings_dirty = true;
                if (r) notice("BASIC now uses 80 columns. WIDTH 40 and WIDTH 80, or CTRL+X, switch. Programs that need the 40-column screen get it by themselves.");
                break;
            }
            case IT_STATUS:
                r = pick("Status Line", en_dis, 2, settings.status_text);
                if (r >= 0 && r != settings.status_text) { settings.status_text = r; settings_dirty = true; }
                break;
            case IT_TV: {
                r = pick("TV Output", tv_names, 6, settings.tv_out);
                if (r < 0 || r == settings.tv_out) break;
                if (r >= 3 && popup("Picture and sound then come from the Pi's 3.5 mm jack, and HDMI is dark. To go back without a picture, empty kcore-tv.txt on the SD card.", "OK|Cancel") != 0) break;
                char err[80] = "";
                if (!host.set_tv_out(r, err, sizeof err)) { notice(err); break; }
                settings.tv_out = r; settings_dirty = !host.save_settings(&settings);   /* now: the power goes off next */
                notice("Switch the power off and on to change the output.");
                break;
            }
            case IT_STD: {
                static const char *const stds[] = { "Same as the C64", "PAL", "NTSC" };
                r = pick("Video Standard", stds, 3, settings.video_std);
                if (r < 0 || r == settings.video_std) break;
                settings.video_std = r; settings_dirty = !host.save_settings(&settings);
                notice("The picture changes at the next start. The speed always follows the C64's own clock: a PAL C64 shows NTSC at 57.6 pictures a second, an NTSC C64 shows PAL at 52.");
                break;
            }
            }
            if (closing) return;
        }
    }
}

/* A name for a new file in this folder; name holds a proposal. */
bool UceMenu::ask_file(const char *what, char *name, unsigned max, const char *ext, char *full, unsigned fmax)
{
    if (!*path) { notice("Open the folder for the file first."); return false; }
    if (!own_drive()) return false;
    uint8_t one;
    if (!ask_text(what, name, max - 4, false)) return false;
    if (!is_ext(name, ext)) { scat(name, ".", max); scat(name, ext, max); }
    for (const char *p = name; *p; p++) if (*p == '/' || *p == '\\' || *p == ':' || *p == '*' || *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|') { notice("A name cannot have / \\ : * ? \" < > or |."); return false; }
    scpy(full, path, fmax); scat(full, name, fmax);
    if (!host.may_change(full, false)) { notice("Files of the RAD itself are here. Choose another folder or name."); return false; }
    return host.read_start(full, &one, 1) < 0 || confirm("There is a file with this name. Replace it?");
}

/* ---------------- REU, C64 memory, cartridge ---------------- */
void UceMenu::save_memory(int what, const char *ask, const char *def, const char *ext)
{
    char name[44], full[240], err[80] = "", m[140];
    scpy(name, def, sizeof name - 4);
    for (unsigned l = slen(name); l && name[l - 1] == ' '; ) name[--l] = 0;
    if (!ask_file(ask, name, sizeof name, ext, full, sizeof full)) return;
    SavedScreen sv; memcpy(sv.ch, ch, sizeof ch); memcpy(sv.col, col, sizeof col); memcpy(sv.bg, bgc, sizeof bgc);
    box(12, 10, 16, 3); at(14, 11); fg = c_fg; out("Saving..."); host.show();
    const int rc = host.save_memory(what, full, err, sizeof err);
    memcpy(ch, sv.ch, sizeof ch); memcpy(col, sv.col, sizeof col); memcpy(bgc, sv.bg, sizeof bgc);
    if (rc) { notice(err[0] ? err : "The file cannot be written."); return; }
    reload();
    scpy(m, "Saved as ", sizeof m); scat(m, name, sizeof m); scat(m, ".", sizeof m);
    notice(m);
}

/* size: the file's, for a REU that is large enough; 0 = as it is. */
void UceMenu::load_reu(const char *file, unsigned offset_kb, uint32_t size)
{
    char err[80] = "", m[140], d[12];
    int i = 1; while (i < 8 && uint32_t(reu_sizes[i]) * 1024 < size) i++;
    const bool grow = host.reu_kb() < reu_sizes[i] && (size || !host.reu_kb());
    if (grow) {
        if (!size) i = 8;
        host.set_reu_kb(reu_sizes[i]); settings.reu_kb = int(reu_sizes[i]); settings_dirty = true;
    }
    const int got = host.load_reu(file, uint32_t(offset_kb) * 1024, err, sizeof err);
    if (got < 0) { notice(err[0] ? err : "Cannot read the file."); return; }
    utoa(unsigned(got + 1023) / 1024, d);
    scpy(m, d, sizeof m); scat(m, " KB loaded into the REU.", sizeof m);
    if (grow) { scat(m, " Its size is now ", sizeof m); scat(m, reu_names[i], sizeof m); scat(m, ".", sizeof m); }
    notice(m);
}

/* F5, Tools: long lines go on in the next one. */
void UceMenu::show_log()
{
    static char raw[8192], text[9000];
    host.log_text(raw, sizeof raw);
    unsigned o = 0; int x = 0;
    for (const char *p = raw; *p && o + 2 < sizeof text; p++) {
        if (*p == '\n') { text[o++] = '\n'; x = 0; continue; }
        if (x == W) { text[o++] = '\n'; x = 0; }
        text[o++] = *p; x++;
    }
    text[o] = 0;
    viewer("Log", o ? text : "\n There are no messages.\n");
}

/* Settings that a .cfg file or the REST API can change. */
void UceMenu::apply(const UceSettings &n)
{
    const UceSettings o = settings;
    settings = n;
    if (n.reu_kb != o.reu_kb) host.set_reu_kb(unsigned(n.reu_kb));
    if (n.turbo != o.turbo) host.set_turbo(unsigned(n.turbo));
    if (n.turbo_mode != o.turbo_mode) host.set_turbo_mode(n.turbo_mode);
    if (n.badline != o.badline) host.set_badline(n.badline != 0);
    if (n.uci != o.uci) host.set_uci(n.uci != 0);
    if (n.sampler != o.sampler) host.set_audio_opt(UCE_AUDIO_SAMPLER, n.sampler);
    if (n.drive_sound != o.drive_sound) host.set_audio_opt(UCE_AUDIO_DRIVE, n.drive_sound);
    host.set_audio_opt(UCE_AUDIO_MODEL, n.sid_model);             /* with the other SID settings */
    host.set_sids(settings);
    if (n.drive_number != o.drive_number || n.drive2_number != o.drive2_number) {
        const int was = host.unit;
        host.unit = 0; host.set_drive_number(n.drive_number);
        host.unit = 1; host.set_drive_number(n.drive2_number);
        host.unit = was;
    }
    if (n.drive_emulated != o.drive_emulated || n.drive2 != o.drive2) {
        const int was = host.unit;
        host.unit = 0; if ((n.drive_emulated != 0) != host.drive_emulated()) host.set_drive_emulated(n.drive_emulated != 0);
        host.unit = 1; if ((n.drive2 && n.drive_emulated) != host.drive_emulated()) host.set_drive_emulated(n.drive2 && n.drive_emulated);
        host.unit = was;
    }
    if (n.bus_share != o.bus_share) host.set_bus_share(n.bus_share != 0);
    if (n.modem != o.modem || n.modem_at != o.modem_at) host.set_modem(n.modem, n.modem_at);
    if (n.printer != o.printer || n.printer_number != o.printer_number || n.printer_type != o.printer_type) host.set_printer(&settings);
    if (n.columns80 != o.columns80) host.set_columns80(n.columns80 != 0);
    if (n.usb_mouse != o.usb_mouse || n.mouse_speed != o.mouse_speed || n.keypad_joy != o.keypad_joy) host.set_usb_input(settings);
}

/* ---------------- the Ultimate's settings files ---------------- */
void UceMenu::load_cfg(const char *full)
{
    static char t[32768]; static CfgReport rep;
    const int got = host.read_start(full, reinterpret_cast<uint8_t *>(t), sizeof t);
    if (got < 0) { notice("Cannot read the file."); return; }
    UceSettings n = settings;
    if (!cfg_load(t, unsigned(got), &n, &rep) || !rep.used) { notice("There are no Ultimate settings in this file that this machine has."); return; }
    apply(n);
    char m[160], d[12];
    utoa(rep.used, d); scpy(m, d, sizeof m); scat(m, rep.used == 1 ? " setting loaded" : " settings loaded", sizeof m);
    if (rep.bad) { utoa(rep.bad, d); scat(m, ", ", sizeof m); scat(m, d, sizeof m); scat(m, " not understood", sizeof m); }
    if (rep.skipped) { utoa(rep.skipped, d); scat(m, ", ", sizeof m); scat(m, d, sizeof m); scat(m, " not used here", sizeof m); }
    scat(m, ". Keep them after a restart?", sizeof m);
    if (confirm(m)) settings_dirty = true;
    if (rep.bad) viewer("Settings not loaded", rep.text);
}

void UceMenu::save_cfg()
{
    char name[40] = "settings", full[240], err[64] = "";
    if (!ask_file("Name of the .cfg file:", name, sizeof name, "cfg", full, sizeof full)) return;
    static char t[2048];
    const unsigned n = cfg_save(&settings, t, sizeof t);
    if (host.write_file(full, reinterpret_cast<const uint8_t *>(t), n, err, sizeof err)) { notice(err[0] ? err : "The file cannot be written."); return; }
    reload();
    char m[80]; scpy(m, "Saved as ", sizeof m); scat(m, name, sizeof m); scat(m, ". An Ultimate can load it too.", sizeof m);
    notice(m);
}

/* ---------------- file context menu ---------------- */
void UceMenu::file_context()
{
    if (!n_ents) return;
    const UceEntry e = ents[cur];
    const int y = 2 + int(cur - top) + 1;
    if (at_servers(path)) { ftp_context(e, y); return; }
    const bool ftp = is_ftp(path);
    if (const unsigned m = marked()) {
        char n[12], copy[24], del[24];
        utoa(m, n); scat(n, m == 1 ? " item" : " items", sizeof n);
        scpy(copy, "Copy ", sizeof copy); scat(copy, n, sizeof copy); scat(copy, " to...", sizeof copy);
        scpy(del, "Delete ", sizeof del); scat(del, n, sizeof del);
        const char *const list[] = { copy, del, "Unmark all" };
        const int a = pick(nullptr, list, 3, 0, 18, y);
        if (a == 0) copy_items();
        else if (a == 1) delete_items();
        else if (a == 2) for (unsigned i = 0; i < n_ents; i++) ents[i].mark = false;
        return;
    }
    if (e.dir) {
        static const char *const list[] = { "Enter", "Rename", "Delete", "Copy to..." };
        const int a = pick(nullptr, list, *path ? 4 : 1, 0, 20, y);
        if (a == 0) enter_dir(e.name);
        else if (a == 1) rename_entry(e);
        else if (a == 2) delete_items();
        else if (a == 3) copy_items();
        return;
    }
    char full[240]; scpy(full, path, sizeof full); scat(full, e.name, sizeof full);
    char err[64] = "";
    const char *items[13]; int n = 0; char mount2[20];
    unsigned songs = 0, song = 0;
    enum { A_REU, A_REUSET, A_CFG, A_SID, A_SONG, A_MOD, A_TAPERUN, A_TAPEIN, A_ROM_KERNAL, A_ROM_BASIC, A_ROM_CHAR, A_ROM_1541, A_ROM_1581, A_RUN, A_LOAD, A_RUNDISK, A_RUNWP, A_MOUNT, A_MOUNT2, A_DIR, A_CRT, A_VIEW, A_HEX, A_RENAME, A_DELETE, A_COPY };
    int act[13];
    if (is_ext(e.name, "prg")) { items[n] = "Run"; act[n++] = A_RUN; items[n] = "Load"; act[n++] = A_LOAD; }
    if (is_ext(e.name, "cfg")) { items[n] = "Load Settings"; act[n++] = A_CFG; }
    if (is_ext(e.name, "sid")) {
        uint8_t head[18];
        items[n] = "Play"; act[n++] = A_SID;
        if (!ftp && host.read_start(full, head, sizeof head) == int(sizeof head)) { songs = head[14] * 256u + head[15]; song = head[16] * 256u + head[17]; }
        if (songs > 255) songs = 255;
        if (songs > 1) { items[n] = "Play Song..."; act[n++] = A_SONG; }
    }
    if (is_mod(e.name)) { items[n] = "Play"; act[n++] = A_MOD; }
    if (is_ext(e.name, "tap")) { items[n] = "Run Tape"; act[n++] = A_TAPERUN; items[n] = "Insert Tape"; act[n++] = A_TAPEIN; }
    if (is_disk(e.name, uint32_t(e.size))) {
        items[n] = "Run Disk"; act[n++] = A_RUNDISK; items[n] = "Mount Disk"; act[n++] = A_MOUNT;
        mount2[0] = 0; scat(mount2, "Mount on Drive ", sizeof mount2); scat(mount2, drive_nums[settings.drive2_number - 8], sizeof mount2);
        items[n] = mount2; act[n++] = A_MOUNT2;
        items[n] = "Run Write-Protected"; act[n++] = A_RUNWP;
        items[n] = "Directory"; act[n++] = A_DIR;
    }
    if (is_ext(e.name, "reu")) { items[n] = "Load into REU"; act[n++] = A_REU; if (!ftp) { items[n] = "Set as REU Image"; act[n++] = A_REUSET; } }
    if (is_ext(e.name, "crt")) { items[n] = "Run Cartridge"; act[n++] = A_CRT; }
    if (is_ext(e.name, "bin") || is_ext(e.name, "rom")) {
        if (e.size == 8192) { items[n] = "Use as KERNAL"; act[n++] = A_ROM_KERNAL; items[n] = "Use as BASIC"; act[n++] = A_ROM_BASIC; }
        if (e.size == 4096) { items[n] = "Use as Characters"; act[n++] = A_ROM_CHAR; }
        if (e.size == 16384) { items[n] = "Use as 1541 ROM"; act[n++] = A_ROM_1541; }
        if (e.size == 32768) { items[n] = "Use as 1581 ROM"; act[n++] = A_ROM_1581; }
    }
    items[n] = "View"; act[n++] = A_VIEW;
    items[n] = "Hex View"; act[n++] = A_HEX;
    items[n] = "Rename"; act[n++] = A_RENAME;
    items[n] = "Delete"; act[n++] = A_DELETE;
    items[n] = "Copy to..."; act[n++] = A_COPY;
    const int a = pick(nullptr, items, n, 0, 20, y);
    if (a < 0) return;
    int rc = 0;
    if (ftp && act[a] < A_RENAME && !ftp_fetch(full, sizeof full, e)) return;
    switch (act[a]) {
    case A_CFG: load_cfg(full); break;
    case A_REU:
        if (e.size > 16384u * 1024) { notice("This file is larger than the largest REU, 16 MB."); break; }
        load_reu(full, 0, uint32_t(e.size));
        break;
    case A_REUSET: {
        char v[240]; unsigned o = 0;                     /* "SD:/x.reu" -> "/SD/x.reu" */
        v[o++] = '/'; for (const char *p = full; *p; p++) if (*p != ':') v[o++] = *p;
        v[o] = 0;
        if (o >= sizeof settings.reu_image) { notice("The path of this file is too long. Put it into a folder further up."); break; }
        scpy(settings.reu_image, v, sizeof settings.reu_image); settings.reu_offset = 0; settings_dirty = true;
        notice("F5, Memory & REU, \"Load REU Image\" now loads this file; so does the Command Interface.");
        break;
    }
    case A_SONG: {
        static char text[255][4]; const char *names[255];
        for (unsigned i = 0; i < songs; i++) { utoa(i + 1, text[i]); names[i] = text[i]; }
        const int r = pick("Song", names, int(songs), song >= 1 && song <= songs ? int(song) - 1 : 0);
        if (r < 0) return;
        rc = host.play_sid(full, unsigned(r) + 1, err, sizeof err);
        if (!rc) { restarted = closing = true; return; }
        break;
    }
    case A_MOD:
        rc = host.play_mod(full, err, sizeof err);
        if (!rc) { restarted = closing = true; return; }
        break;
    case A_TAPERUN: case A_TAPEIN:
        rc = host.insert_tape(full, act[a] == A_TAPERUN, err, sizeof err);
        if (!rc) { if (act[a] == A_TAPERUN) { restarted = closing = true; return; } notice("The tape is in. Type LOAD on the C64, then F5, Tape, Press Play."); }
        break;
    case A_SID:
        rc = host.play_sid(full, 0, err, sizeof err);
        if (!rc) { restarted = closing = true; return; }
        break;
    case A_ROM_KERNAL: case A_ROM_BASIC: case A_ROM_CHAR: case A_ROM_1541: case A_ROM_1581:
        rc = host.set_rom(act[a] - A_ROM_KERNAL, full, err, sizeof err);
        if (rc) break;
        settings_dirty = true;
        if (act[a] < A_ROM_1541) { restarted = closing = true; return; }
        notice(act[a] == A_ROM_1581 ? "The internal drive uses this ROM for D81 disks." : "The internal drive uses this ROM for D64 and G64 disks.");
        break;
    case A_RUN: case A_LOAD:
        rc = host.run_prg(full, act[a] == A_RUN, err, sizeof err);
        if (!rc) { restarted = closing = true; return; }
        break;
    case A_RUNDISK: case A_RUNWP:
        if (!drop_changes()) break;
        rc = host.mount_disk(full, true, err, sizeof err);
        if (!rc && act[a] == A_RUNWP) host.protect_disk(true);
        if (!rc) { restarted = closing = true; return; }
        break;
    case A_MOUNT: case A_MOUNT2:
        host.unit = act[a] == A_MOUNT2;
        if (drop_changes()) {
            rc = host.mount_disk(full, false, err, sizeof err);
            if (!rc) {
                settings.drive_emulated = 1; if (host.unit && !settings.drive2) { settings.drive2 = 1; settings_dirty = true; }
                scpy(err, "Mounted on drive ", sizeof err); scat(err, drive_nums[drive_number(host.unit) - 8], sizeof err);
                scat(err, host.drive_1581() ? " (1581)." : " (1541).", sizeof err); notice(err);
            }
        }
        host.unit = 0;
        break;
    case A_CRT:
        rc = host.attach_crt(full, err, sizeof err);
        if (!rc) { restarted = closing = true; return; }
        break;
    case A_DIR: directory(full, e.name); break;
    case A_VIEW: case A_HEX: view_file(full, e.name, e.size, act[a] == A_HEX); break;
    case A_RENAME: rename_entry(e); break;
    case A_COPY: copy_items(); break;
    case A_DELETE: delete_items(); break;
    }
    if (rc) { char m[96]; scpy(m, "Error: ", sizeof m); scat(m, err[0] ? err : "failed", sizeof m); notice(m); }
}

#include "searchmenu.inc"
#include "monitor.inc"

/* ---------------- main loop ---------------- */
bool UceMenu::run()
{
    apply_scheme();
    closing = restarted = released = false;
    settings.reu_kb = int(host.reu_kb());
    settings.turbo = int(host.turbo());
    settings.turbo_mode = host.turbo_mode();
    settings.badline = host.badline() ? 1 : 0;
    settings.jiffy = host.jiffy() ? 1 : 0;
    settings.composite = host.composite() ? 1 : 0;
    settings.drive_emulated = host.drive_emulated() ? 1 : 0;
    if (settings.drive_emulated) { host.unit = 1; settings.drive2 = host.drive_emulated() ? 1 : 0; host.unit = 0; }
    static bool first = true;
    if (first || settings.start_home) {
        if (settings.home[0] && settings.start_home && !is_ftp(settings.home)) scpy(path, settings.home, sizeof path);
        else if (first) scpy(path, host.sd_ok() ? "SD:/" : "", sizeof path);
        cur = top = 0;
    }
    first = false;
    seek_len = 0;
    if (!is_ftp(path) || at_servers(path)) reload();         /* a server's folder is still in ents[] */
    shown_border = 0xff;      /* full redraw */
    if (const char *w = host.power_warning()) { draw_browser(); notice(w); }
    if (const char *w = host.warning()) { draw_browser(); notice(w); }
    const int rows = H - 4;
    jump = own = 0;
    while (!closing) {
        if (cur < top) top = cur;
        if (cur >= top + unsigned(rows)) top = cur - unsigned(rows) + 1;
        draw_browser();
        if (ftp_error[0] || ftp_part) { ftp_messages(); draw_browser(); }
        UceKey k = { jump, 0, false };
        if (!jump) {
            host.show();
            host.watch_drives = true;
            k = get_key();
            host.watch_drives = false;
            if (jump) k.code = jump;
        }
        jump = 0;
        const bool move = k.code == UK_UP || k.code == UK_DOWN || k.code == UK_F1 || k.code == UK_F7;
        if (move) seek_len = 0;
        if (k.cbm && k.code == UK_CHAR) {
            const char c = lower(k.ch);
            if (c == 'r') { host.reset_c64(); restarted = true; break; }
            if (c == 'z') { host.reboot_c64(); restarted = true; break; }
            if (c == 'o') { monitor(); continue; }
            if ((c == 'a' || c == 'n') && *path && !at_servers(path)) for (unsigned i = 0; i < n_ents; i++) ents[i].mark = c == 'a';
            continue;
        }
        switch (k.code) {
        case UK_STOP: case UK_MENU: case UK_F8: closing = true; break;
        case UK_UP: if (cur > 0) cur--; break;
        case UK_DOWN: if (cur + 1 < n_ents) cur++; break;
        case UK_F1: case UK_PGUP: cur = cur > unsigned(rows / 2) ? cur - unsigned(rows / 2) : 0; break;
        case UK_F7: case UK_PGDN: cur = cur + unsigned(rows / 2) < n_ents ? cur + unsigned(rows / 2) : (n_ents ? n_ents - 1 : 0); break;
        case UK_RETURN: seek_len = 0; file_context(); break;
        case UK_RIGHT: seek_len = 0; if (n_ents && ents[cur].dir) enter_dir(ents[cur].name); break;
        case UK_LEFT: level_up(); break;
        case UK_DRIVES: drives_changed(); break;
        case UK_F2: config(); break;
        case UK_F5: tasks(); break;
        case UK_F6: search(); break;
        case UK_HOME:
            if (k.cbm) {
                if (is_ftp(path)) notice("The home folder must be on one of the RAD's own drives.");
                else if (confirm("Set the current folder as the home folder?")) { scpy(settings.home, path, sizeof settings.home); settings_dirty = true; }
            } else if (settings.home[0]) { scpy(path, settings.home, sizeof path); cur = top = 0; reload(); }
            else notice("No home folder set. Use C= HOME to set one.");
            break;
        case UK_DEL:
            if (seek_len) { seek[--seek_len] = 0; if (seek_len) { seek_len--; quick_seek(seek[seek_len]); } }
            break;
        case UK_INS:
            delete_items();
            break;
        case UK_SPACE:
            seek_len = 0;
            if (n_ents && *path && !at_servers(path)) { ents[cur].mark = !ents[cur].mark; if (cur + 1 < n_ents) cur++; }
            break;
        case UK_CHAR: quick_seek(k.ch); break;
        default: break;
        }
    }
    host.ftp_close();
    if (settings_dirty) { host.save_settings(&settings); settings_dirty = false; }
    return restarted;
}
