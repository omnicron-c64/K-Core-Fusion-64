/* SPDX-License-Identifier: GPL-2.0-or-later
 * K-Core Fusion 64: 720 KB PC disks (FAT12, 80 tracks, 2 sides, 9 sectors of
 * 512 bytes) for the emulated 1581 with a ROM that reads them. Raw images
 * (.img, .ima) and ImageDisk files (.imd), an empty disk, and the contents
 * as text. Included by drive.c. */
#define PC_BYTES 737280u

static bool is_imd(const uint8_t *p, unsigned n) { return n >= 4 && !memcmp(p, "IMD ", 4); }

/* An .imd as a raw image (out: PC_BYTES, or NULL to check only).
   0, or why not. */
static const char *imd_read(const uint8_t *p, unsigned n, uint8_t *out)
{
    static const char other[] = "This .imd is not a 720 KB PC disk.", cut[] = "This .imd is damaged.";
    uint8_t have[1440 / 8];
    unsigned at = 0, got = 0;
    memset(have, 0, sizeof have);
    while (at < n && p[at] != 0x1a) at++;                /* a comment */
    for (at++; at < n; ) {
        if (n - at < 5) return cut;
        const unsigned cyl = p[at + 1], head = p[at + 2] & 0x3f, flags = p[at + 2] & 0xc0, count = p[at + 3], size = p[at + 4];
        at += 5;
        const unsigned maps = count * (1u + (flags & 0x80 ? 1 : 0) + (flags & 0x40 ? 1 : 0));
        if (n - at < maps) return cut;
        const uint8_t *num = p + at;
        at += maps;
        if (count && (size != 2 || head > 1)) return other;
        for (unsigned s = 0; s < count; s++) {
            if (at >= n) return cut;
            const unsigned type = p[at++], len = !type ? 0 : type & 1 ? 512 : 1;
            if (type > 8 || n - at < len) return cut;
            const unsigned lba = (cyl * 2 + head) * 9 + num[s] - 1u;
            if (cyl < 80) {
                if (num[s] < 1 || num[s] > 9) return other;
                if ((type == 1 || type == 2) && !(have[lba >> 3] >> (lba & 7) & 1)) {
                    have[lba >> 3] |= (uint8_t)(1 << (lba & 7));
                    got++;
                    if (out) { if (len == 1) memset(out + lba * 512, p[at], 512); else memcpy(out + lba * 512, p + at, 512); }
                }
            }
            at += len;
        }
    }
    return got == 1440 ? 0 : "This .imd has missing or damaged sectors.";
}

/* The boot sector says 720 KB FAT12, as the drive's ROM wants it. */
static bool pc_fat12(const uint8_t *b)
{
    return le16(b + 11) == 512 && b[13] == 2 && le16(b + 14) == 1 && b[16] == 2 && le16(b + 17) == 112
        && le16(b + 19) == 1440 && b[21] == 0xf9 && le16(b + 22) == 3 && le16(b + 24) == 9 && le16(b + 26) == 2;
}
/* Another FAT12 layout, which that ROM cannot read (an unformatted disk is
   none: the drive can format it). */
static bool pc_other_layout(const uint8_t *b)
{
    return !pc_fat12(b) && le16(b + 11) == 512 && b[13] && b[21] >= 0xf0 && le16(b + 19) && le16(b + 22) && b[16];
}
/* Where things are on a disk (any layout that fits into the image). */
typedef struct { unsigned per, root, entries, data, clusters; } pc_layout;
static bool pc_find_layout(const uint8_t *b, pc_layout *l)
{
    if (!pc_fat12(b) && !pc_other_layout(b)) return false;
    l->per = b[13];
    l->root = le16(b + 14) + b[16] * le16(b + 22);
    l->entries = le16(b + 17);
    l->data = l->root + (l->entries + 15) / 16;
    if (le16(b + 14) != 1 || l->data >= 1440) return false;
    l->clusters = (1440 - l->data) / l->per;
    return l->clusters && (l->clusters + 2) * 3 / 2 + 2 <= le16(b + 22) * 512;
}
static unsigned fat12_next(const uint8_t *d, unsigned c)
{
    const unsigned v = le16(d + 512 + c * 3 / 2);
    return c & 1 ? v >> 4 : v & 0xfff;
}

typedef struct { char *text; unsigned o, max, entries; } pc_text;
static void pc_put(pc_text *t, const char *s) { while (*s && t->o + 1 < t->max) t->text[t->o++] = *s++; }
static void pc_num(pc_text *t, unsigned v, unsigned width)
{
    char b[12]; unsigned k = sizeof b - 1;
    b[k] = 0;
    do { b[--k] = (char)('0' + v % 10); v /= 10; } while (v);
    while (sizeof b - 1 - k < width && k) b[--k] = ' ';
    pc_put(t, b + k);
}
static char pc_char(unsigned c) { return c >= 32 && c < 127 ? (char)c : '_'; }
/* One folder (cluster 0: the root) and those in it. */
static void pc_folder(const uint8_t *d, const pc_layout *l, unsigned cluster, unsigned depth, pc_text *t)
{
    char lfn[64]; unsigned want = 0;                    /* the long name's next part, counting down */
    memset(lfn, 0, sizeof lfn);
    for (unsigned slot = 0, hops = 0; ; slot++) {
        const uint8_t *e;
        if (!cluster) { if (slot >= l->entries) return; e = d + l->root * 512 + slot * 32; }
        else {
            if (slot == l->per * 16) { slot = 0; cluster = fat12_next(d, cluster); if (++hops > l->clusters) return; }
            if (cluster < 2 || cluster > l->clusters + 1) return;
            e = d + (l->data + (cluster - 2) * l->per) * 512 + slot * 32;
        }
        if (!e[0] || t->entries >= 1500) return;
        if (e[0] == 0xe5) { want = 0; continue; }
        if (e[11] == 15) {
            static const uint8_t pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
            const unsigned part = e[0] & 0x1f;
            if (e[0] & 0x40) { memset(lfn, 0, sizeof lfn); want = part; }
            if (!part || part != want) { want = 0; lfn[0] = 0; continue; }
            for (unsigned i = 0; i < 13; i++) {
                const unsigned c = le16(e + pos[i]), k = (part - 1) * 13 + i;
                if (c && c != 0xffff && k < sizeof lfn - 1) lfn[k] = pc_char(c);
            }
            want--;
            if (!want) want = 100;                       /* complete: the next entry has this name */
            continue;
        }
        const bool named = want == 100 && lfn[0];
        want = 0;
        if (e[11] & 8 || e[0] == '.') continue;
        t->entries++;
        const bool folder = e[11] & 16;
        const unsigned bytes = le32(e + 28);
        for (unsigned i = 0; i < depth; i++) pc_put(t, "  ");
        if (folder) pc_put(t, "  Dir"); else pc_num(t, bytes / 1024 + (bytes % 1024 != 0), 5);
        pc_put(t, " ");
        char s[14]; unsigned n = 0; bool dot = false;
        if (named) pc_put(t, lfn);
        else {
            for (unsigned i = 0; i < 11; i++) {
                if (e[i] == ' ') continue;
                if (i >= 8 && !dot) { s[n++] = '.'; dot = true; }
                char c = pc_char(e[i]);
                if (c >= 'A' && c <= 'Z' && (e[12] & (i < 8 ? 8 : 16))) c = (char)(c + 32);
                s[n++] = c;
            }
            s[n] = 0;
            pc_put(t, s);
        }
        pc_put(t, folder ? "/\n" : "\n");
        if (folder && depth < 4 && le16(e + 26)) pc_folder(d, l, le16(e + 26), depth + 1, t);
    }
}
static int pc_directory(const uint8_t *d, char *text, unsigned max)
{
    pc_text t = { text, 0, max, 0 };
    char label[12] = "";
    pc_layout l;
    if (!pc_find_layout(d, &l)) { pc_put(&t, "This disk is not formatted for a PC.\n"); text[t.o] = 0; return 0; }
    for (unsigned i = 0; i < l.entries; i++) {
        const uint8_t *e = d + l.root * 512 + i * 32;
        if (!e[0]) break;
        if (e[0] == 0xe5 || (e[11] & 0x18) != 8 || e[11] == 15) continue;
        for (unsigned k = 0; k < 11; k++) label[k] = pc_char(e[k]);
        break;
    }
    pc_put(&t, "   KB PC disk "); pc_put(&t, label); pc_put(&t, "\n");
    pc_folder(d, &l, 0, 0, &t);
    unsigned left = 0;
    for (unsigned c = 2; c <= l.clusters + 1; c++) if (!fat12_next(d, c)) left++;
    pc_num(&t, left * l.per / 2, 5); pc_put(&t, " KB free\n");
    text[t.o] = 0;
    return 0;
}

/* An empty 720 KB disk as DOS formats it. */
void drive_blank_pc(uint8_t *out, const char *name)
{
    static const uint8_t bpb[] = { 0xeb, 0x3c, 0x90, 'K', 'C', 'O', 'R', 'E', '6', '4', ' ',
        0, 2, 2, 1, 0, 2, 112, 0, 0xa0, 5, 0xf9, 3, 0, 9, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x29 };
    uint8_t label[11];
    uint32_t id = 2166136261u;
    memset(out, 0, PC_BYTES);
    memcpy(out, bpb, sizeof bpb);
    unsigned n = 0;
    for (const char *p = name; *p && n < 11; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        const bool good = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || (c == ' ' && n);
        label[n++] = (uint8_t)(good ? c : '_');
        id = (id ^ (uint8_t)c) * 16777619u;
    }
    if (!n) { memcpy(label, "NO NAME", 7); n = 7; }
    memset(label + n, ' ', 11 - n);
    for (unsigned i = 0; i < 4; i++) out[39 + i] = (uint8_t)(id >> 8 * i);
    memcpy(out + 43, label, 11);
    memcpy(out + 54, "FAT12   ", 8);
    out[62] = 0xeb; out[63] = 0xfe;                      /* started on a PC: it just stops */
    out[510] = 0x55; out[511] = 0xaa;
    for (unsigned f = 1; f <= 4; f += 3) { out[f * 512] = 0xf9; out[f * 512 + 1] = out[f * 512 + 2] = 0xff; }
    uint8_t *e = out + 7 * 512;
    memcpy(e, label, 11);
    e[11] = 8;
    e[24] = 0x21;                                        /* 1 January 1980 */
}
