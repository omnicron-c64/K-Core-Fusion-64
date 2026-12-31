/* SPDX-License-Identifier: GPL-2.0-or-later
 * PC host harness for the RAD Kawari machine. The real C64's SID/CIAs are
 * replaced by a minimal CIA model (timers A/B, ICR, keyboard matrix) that
 * is just enough to boot BASIC, blink the cursor and type.
 *
 *   host_kawari ROMDIR [frames] [out.ppm] [--type "TEXT"] [--prg file.prg]
 *               [--bench]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../c64.h"
#include "../usbinput.h"
#include "../cia/rk-cia.h"
#include "../cart.h"
#include "../drive/drive.h"
#include "../audio.h"
#include "../audio_q.h"
#include "../xsid.h"
#include "../sidfile.h"
#include "../songlen.h"
#include "../uci.h"
#include "../modem.h"
#include "../tape.h"
#include "../printer.h"
uint32_t hn_millis(void); bool hn_info(uint8_t *mac, uint8_t *ip);       /* uci_net_host.c */
void hn_open(unsigned h, bool tcp, const char *name, uint16_t port); int hn_state(unsigned h);
int hn_recv(unsigned h, uint8_t *b, unsigned n); int hn_send(unsigned h, const uint8_t *b, unsigned n); void hn_close(unsigned h);
void uci_host_clock(const char *s);
void uci_host_start(const char *folder);
extern int uci_host_reboot, uci_host_menu;
#include <pthread.h>
static const char *disk2, *disk2_out, *tapf;
static int device2 = 9;
static bool share, real2;                /* --share: bus shared; --real2: the second drive is outside, on the real port */
#ifdef DRIVE_OUTSIDE
extern bool drive_b_outside;
#endif
static void *drive_thread2(void *a) { (void)a; drive_unit[1]->core_loop(); return NULL; }
static void *drive_thread(void *a) { (void)a; drive_core_loop(); return NULL; }
#ifdef RK_MC
/* Second-core drawing: a thread stands in for core 1. */
#include <pthread.h>
#include "../kawari/rk-draw-mc.h"
static volatile int core1_stop;
static void *core1_thread(void *arg) { (void)arg; rk_mc_core1_run(&core1_stop); return NULL; }
#endif

typedef struct {
    uint16_t ta_latch, ta, tb_latch, tb;
    uint8_t cra, crb, icr, mask, pra, prb, ddra, ddrb;
    uint64_t last;
} mini_cia;
static mini_cia cia[2];
static uint8_t sid[32];
static uint64_t io_reads, io_writes;
/* --key-at FRAME PA PB: a key held in the keyboard matrix for 5 frames. */
static int key_pa = -1, key_pb = -1;
static uint8_t joy2;   /* joystick 2 bits held (1 = pressed): up 1, down 2, left 4, right 8, fire 16 */
#ifdef C64_PCTRACE
/* PCTRACE=hexpc,fromframe: on the first visit to pc after fromframe, print
   the last instructions (with the cartridge mode) and stop. */
extern void (*c64_pctrace_cb)(uint16_t pc, uint64_t clk);
static uint16_t tr_pc[4096]; static uint8_t tr_m[4096]; static unsigned tr_n; static unsigned tr_trig; static uint64_t tr_from;
static void pctrace(uint16_t pc, uint64_t clk)
{
    int g, e; unsigned rl, rh; cart_state(&g, &e, &rl, &rh);
    tr_pc[tr_n & 4095] = pc; tr_m[tr_n & 4095] = (uint8_t)(g | e << 1 | rl << 4); tr_n++;
    if (pc == tr_trig && clk >= tr_from) {
        uint16_t last = 0; unsigned rep = 0;
        for (unsigned i = tr_n > 4096 ? tr_n - 4096 : 0; i < tr_n; i++) {
            const uint16_t p = tr_pc[i & 4095];
            if (p == last) { rep++; continue; }
            printf("tr $%04X g%u e%u b%u\n", p, tr_m[i & 4095] & 1, (tr_m[i & 4095] >> 1) & 1, tr_m[i & 4095] >> 4);
            last = p; (void)rep;
        }
        for (unsigned i = 0x100; i < 0x200; i += 16) {
            printf("stk %04X:", i);
            for (unsigned j = 0; j < 16; j++) printf(" %02X", c64_ram()[i + j]);
            printf("\n");
        }
        exit(0);
    }
}
#endif

static void cia_advance(mini_cia *c, uint64_t clk)
{
    uint64_t n = clk - c->last;
    c->last = clk;
    while (n--) {
        if (c->cra & 1) {
            if (c->ta == 0) {
                c->icr |= 1;
                c->ta = c->ta_latch;
                if (c->cra & 8) c->cra &= ~1;
            } else c->ta--;
        }
        if ((c->crb & 1) && !(c->crb & 0x60)) {
            if (c->tb == 0) {
                c->icr |= 2;
                c->tb = c->tb_latch;
                if (c->crb & 8) c->crb &= ~1;
            } else c->tb--;
        }
    }
}

static uint8_t io_read(void *ctx, uint16_t a, uint64_t clk)
{
    (void)ctx; io_reads++;
    if (a < 0xdc00) {
        if ((a & 31) == 0x1b) return (uint8_t)rand();
        return 0x00;
    }
    mini_cia *c = &cia[a >= 0xdd00];
    cia_advance(c, clk);
    switch (a & 15) {
    case 0:
        if (real2 && c == &cia[1]) return (uint8_t)((c->pra | ~c->ddra) & (drive_unit[1]->port_read(clk) | 0x3f));
        return (uint8_t)((c->pra | ~c->ddra) & ~(c == &cia[0] ? joy2 : 0));
    case 1: {
        uint8_t v = (uint8_t)(c->prb | ~c->ddrb);
        if (c == &cia[0] && key_pa >= 0 && !((c->pra | ~c->ddra) & (1 << key_pa))) v &= (uint8_t)~(1 << key_pb);
        return v;
    }
    case 2: return c->ddra;
    case 3: return c->ddrb;
    case 4: return (uint8_t)c->ta;
    case 5: return (uint8_t)(c->ta >> 8);
    case 6: return (uint8_t)c->tb;
    case 7: return (uint8_t)(c->tb >> 8);
    case 13: {
        uint8_t v = c->icr | ((c->icr & c->mask) ? 0x80 : 0);
        c->icr = 0;
        return v;
    }
    case 14: return c->cra;
    case 15: return c->crb;
    default: return 0;
    }
}

static void io_write(void *ctx, uint16_t a, uint8_t v, uint64_t clk)
{
    (void)ctx; io_writes++;
    if (a < 0xdc00) { sid[a & 31] = v; return; }
    mini_cia *c = &cia[a >= 0xdd00];
    cia_advance(c, clk);
    switch (a & 15) {
    case 0: c->pra = v; if (real2 && c == &cia[1]) drive_unit[1]->port_write(clk, (uint8_t)(c->pra | ~c->ddra)); break;
    case 1: c->prb = v; break;
    case 2: c->ddra = v; if (real2 && c == &cia[1]) drive_unit[1]->port_write(clk, (uint8_t)(c->pra | ~c->ddra)); break;
    case 3: c->ddrb = v; break;
    case 4: c->ta_latch = (c->ta_latch & 0xff00) | v; break;
    case 5: c->ta_latch = (uint16_t)((c->ta_latch & 0xff) | (v << 8)); if (!(c->cra & 1)) c->ta = c->ta_latch; break;
    case 6: c->tb_latch = (c->tb_latch & 0xff00) | v; break;
    case 7: c->tb_latch = (uint16_t)((c->tb_latch & 0xff) | (v << 8)); if (!(c->crb & 1)) c->tb = c->tb_latch; break;
    case 13: if (v & 0x80) c->mask |= v & 0x1f; else c->mask &= ~(v & 0x1f); break;
    case 14: if (v & 0x10) c->ta = c->ta_latch; c->cra = v & ~0x10; break;
    case 15: if (v & 0x10) c->tb = c->tb_latch; c->crb = v & ~0x10; break;
    }
}

static void io_lines(void *ctx, bool *irq, bool *nmi)
{
    uci_service();                     /* core 0's work on the RAD */
    modem_step();
    (void)ctx;
    uint64_t clk = c64_clock();
    cia_advance(&cia[0], clk);
    cia_advance(&cia[1], clk);
    *irq = (cia[0].icr & cia[0].mask) != 0;
    *nmi = (cia[1].icr & cia[1].mask) != 0;
}

static int load(const char *dir, const char *name, uint8_t *buf, size_t size)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(buf, 1, size, f);
    fclose(f);
    return n == size;
}

static void write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return; }
    fprintf(f, "P6\n%d %d\n255\n", C64_FB_WIDTH, C64_FB_HEIGHT * 2);
    for (int y = 0; y < C64_FB_HEIGHT * 2; y++)
        for (int x = 0; x < C64_FB_WIDTH; x++) {
            uint32_t c = c64_palette_rgb[c64_framebuffer[y / 2][x] & 15];
            fputc((c >> 16) & 255, f); fputc((c >> 8) & 255, f); fputc(c & 255, f);
        }
    fclose(f);
}

/* Screen RAM as text, for automated checks. */
static const char *until;
static int keep_going;

/* Screen text as ASCII (same mapping as dump_screen). */
static int screen_has_any(const char *list)
{
    const uint8_t *ram = c64_ram();
    char text[1001];
    for (int i = 0; i < 1000; i++) {
        uint8_t c = ram[0x400 + i] & 0x7f;
        text[i] = c < 32 ? (char)(c + 64) : (char)c;
    }
    text[1000] = 0;
    char item[64];
    for (const char *p = list; *p; ) {
        size_t n = 0;
        while (*p && *p != '|' && n < sizeof item - 1) item[n++] = *p++;
        item[n] = 0;
        if (*p == '|') p++;
        if (n && strstr(text, item)) return 1;
    }
    return 0;
}

static void dump_screen(void)
{
    const uint8_t *ram = c64_ram(), *t = c64_text80();
    const int w = t ? 80 : 40;
    for (int row = 0; row < 25; row++) {
        char line[81];
        for (int col = 0; col < w; col++) {
            uint8_t c = (t ? t : ram + 0x400)[row * w + col] & 0x7f;
            line[col] = c < 32 ? (char)(c + 64) : (char)c;
        }
        line[w] = 0;
        int end = w - 1;
        while (end >= 0 && line[end] == ' ') line[end--] = 0;
        if (line[0]) printf("|%s\n", line);
    }
}

#ifdef C64_FASTTEST
int c64_fasttest(unsigned seed, unsigned rounds);   /* fastcpu.c */
static unsigned ft_seed_arg, ft_rounds;
#endif
static int slow_ns; static double slow_t; static int slow_max; static uint64_t slow_n, slow_late;
static int io_lag(void *ctx, uint64_t clk)
{
    static uint64_t last_clk, last_i;
    const uint64_t in = c64_get_stats()->instructions;
    slow_t += (double)(clk - last_clk) * 0.3 + (double)(in - last_i) * slow_ns / 1000.0;   /* us of work */
    last_clk = clk; last_i = in;
    if (slow_t < (double)clk) slow_t = (double)clk;     /* in time: it waits */
    const int late = (int)(slow_t - (double)clk);
    if (late > slow_max) slow_max = late;
    slow_n++; if (late > 100) slow_late++;
    return late;
}
static bool prn_exists(const char *n) { FILE *f = fopen(n, "rb"); if (f) fclose(f); return f != NULL; }
static bool prn_store(const char *n, const uint8_t *d, unsigned k) { FILE *f = fopen(n, "wb"); if (!f) return false; fwrite(d, 1, k, f); fclose(f); printf("printer: %s, %u bytes\n", n, k); return true; }

static long time_start = -1;
int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s ROMDIR [frames] [out.ppm] [--type TEXT] [--prg FILE] [--bench]\n", argv[0]);
        return 2;
    }
    static uint8_t basic[8192], kernal[8192], chargen[4096];
    if (!(load(argv[1], "basic.901226-01.bin", basic, 8192) || load(argv[1], "basic.rom", basic, 8192)) ||
        !(load(argv[1], "kernal.901227-03.bin", kernal, 8192) || load(argv[1], "kernal.rom", kernal, 8192) || load(argv[1], "kernal.901227-02.bin", kernal, 8192)) ||
        !(load(argv[1], "characters.901225-01.bin", chargen, 4096) || load(argv[1], "chargen.rom", chargen, 4096))) {
        fprintf(stderr, "ROMs not found in %s\n", argv[1]);
        return 1;
    }
    int frames = argc > 2 && argv[2][0] != '-' ? atoi(argv[2]) : 150;
    const char *out = argc > 3 && argv[3][0] != '-' ? argv[3] : NULL;
    const char *sidf = NULL; int sidsong = 0;
    const char *type = NULL, *prg = NULL, *crt = NULL, *drom = NULL, *drom81 = NULL, *dolphin = NULL, *disk = NULL, *kfile = NULL;
    const char *wav_file = NULL; int wav_6581 = 0;
    int bench = 0, cia_new = 0, dthread = 0, dtrace = 0; unsigned dump_a = 0, dump_n = 0;
    const char *disk_out = NULL, *eeprom = NULL;
    int reset_at = -1;
    int at_frame[8]; const char *at_text[8]; int n_at = 0;
    int freeze_at[4], n_freeze = 0;
#ifdef C64_PCTRACE
    if (getenv("PCTRACE")) { unsigned fr = 0; sscanf(getenv("PCTRACE"), "%x,%u", &tr_trig, &fr); tr_from = (uint64_t)fr * c64_frame_cycles; c64_pctrace_cb = pctrace; }
#endif
    int key_at[64], key_a[64], key_b[64], n_key = 0;
    int joy_at[64], joy_v[64], n_joy = 0;
    FILE *usb = NULL; int usb_at = -1; char usb_line[80] = "";
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--ntsc")) c64_set_video(C64_NTSC_HZ, true);              /* NTSC C64 */
        else if (!strcmp(argv[i], "--ntsc-picture")) c64_set_video(C64_PAL_HZ, true);   /* PAL C64 that shows NTSC */
        else if (!strcmp(argv[i], "--type") && i + 1 < argc) type = argv[++i];
        else if (!strcmp(argv[i], "--prg") && i + 1 < argc) prg = argv[++i];
        else if (!strcmp(argv[i], "--sid") && i + 1 < argc) sidf = argv[++i];        /* play a .sid file */
        else if (!strcmp(argv[i], "--song") && i + 1 < argc) sidsong = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--tap") && i + 1 < argc) tapf = argv[++i];        /* in the datasette; PLAY when the KERNAL asks for it */
        else if (!strcmp(argv[i], "--crt") && i + 1 < argc) crt = argv[++i];
        else if (!strcmp(argv[i], "--eeprom") && i + 1 < argc) eeprom = argv[++i];   /* GMod2 saves: read at the start, written at the end */
        else if (!strcmp(argv[i], "--drive-rom") && i + 1 < argc) drom = argv[++i];
        else if (!strcmp(argv[i], "--dolphin") && i + 1 < argc) dolphin = argv[++i];   /* DolphinDOS 2 drive ROM; its KERNAL with --kernal */
        else if (!strcmp(argv[i], "--80")) c64_set_80(true);
        else if (!strcmp(argv[i], "--time") && i + 1 < argc) time_start = atol(argv[++i]);   /* tenths of a second since midnight, at the start */
        else if (!strcmp(argv[i], "--kernal") && i + 1 < argc) kfile = argv[++i];
        else if (!strcmp(argv[i], "--reu") && i + 1 < argc) { if (reu_set_size((unsigned)atoi(argv[++i]))) { fprintf(stderr, "bad REU size\n"); return 1; } }
        else if (!strcmp(argv[i], "--reu-file") && i + 1 < argc) {      /* after --reu */
            FILE *rf = fopen(argv[++i], "rb"); if (!rf) { perror(argv[i]); return 1; }
            const size_t rn = fread(c64_reu_ram(), 1, (size_t)reu_get_size() * 1024, rf); fclose(rf); printf("REU: %u bytes\n", (unsigned)rn);
        }
        else if (!strcmp(argv[i], "--turbo") && i + 1 < argc) c64_set_turbo((unsigned)atoi(argv[++i]));
        else if (!strcmp(argv[i], "--turbo-mode") && i + 1 < argc) c64_set_turbo_mode(atoi(argv[++i]));   /* 0 off, 1 manual, 2 registers, 3 C128 bit */
        else if (!strcmp(argv[i], "--slow-host") && i + 1 < argc) slow_ns = atoi(argv[++i]);   /* turbo limit: pretend an instruction takes so many ns */
        else if (!strcmp(argv[i], "--badline")) c64_set_badline(true);
        else if (!strcmp(argv[i], "--exact")) c64_set_fastcpu(false);   /* turbo with the exact CPU engine */
#ifdef C64_FASTTEST
        else if (!strcmp(argv[i], "--fasttest") && i + 2 < argc) { ft_seed_arg = (unsigned)atoi(argv[i+1]); ft_rounds = (unsigned)atoi(argv[i+2]); i += 2; }
#endif
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav_file = argv[++i];
        else if (!strcmp(argv[i], "--sids") && i + 1 < argc) {   /* SID 2 address,split 0-7,mirror 0/1: d420,7,1 = eight SIDs; panned left and right */
            unsigned xa = 0, xs = 0, xm = 1; sscanf(argv[++i], "%x,%u,%u", &xa, &xs, &xm);
            xsid_set((uint16_t)xa, xs, xm != 0); audio_set_group(0, 1, 24, 3); audio_set_group(1, 1, 24, 7);
            for (unsigned b = 0; b < 48; b++) printf("%X%s", xsid_block[b], b % 8 == 7 ? " " : ""); printf(" (SID per block)\n");
        }
        else if (!strcmp(argv[i], "--sampler")) c64_set_sampler(true);
        else if (!strcmp(argv[i], "--modem") && i + 1 < argc) {      /* MODE,BASE,IRQ: 1,de00,0 = SwiftLink with NMI; 2 = Turbo232 */
            static const modem_net net = { hn_millis, hn_open, hn_state, hn_recv, hn_send, hn_close, hn_info, UCI_SOCKETS + 1 };
            unsigned mm = 1, mb = 0xde00, mi = 0; sscanf(argv[++i], "%u,%x,%u", &mm, &mb, &mi);
            modem_init(&net); modem_enable(true); c64_set_modem((int)mm, (uint16_t)mb, mi != 0);
        }
        else if (!strcmp(argv[i], "--printer") && i + 1 < argc) {    /* TYPE,OUTPUT,NUMBER: files print-000.* here */
            static const prn_host ph = { prn_exists, prn_store, NULL };
            int pt = 0, po = 0, pn = 4; sscanf(argv[++i], "%d,%d,%d", &pt, &po, &pn);
            prn_init(&ph); prn_setup(pt, po, true); c64_set_printer(true, pn); atexit(prn_eject);
        }
        else if (!strcmp(argv[i], "--uci") && i + 1 < argc) { uci_host_start(argv[++i]); c64_set_uci(true); }
        else if (!strcmp(argv[i], "--clock") && i + 1 < argc) uci_host_clock(argv[++i]);
        else if (!strcmp(argv[i], "--sid6581")) wav_6581 = 1;
        else if (!strcmp(argv[i], "--drive-sound") && i + 1 < argc) audio_set_drive(atoi(argv[++i]));
        else if (!strcmp(argv[i], "--drive-rom81") && i + 1 < argc) drom81 = argv[++i];
        else if (!strcmp(argv[i], "--device") && i + 1 < argc) drive_set_device(atoi(argv[++i]));
        else if (!strcmp(argv[i], "--disk") && i + 1 < argc) disk = argv[++i];
        else if (!strcmp(argv[i], "--share")) share = true;
        else if (!strcmp(argv[i], "--real2")) real2 = true;
        else if (!strcmp(argv[i], "--device2") && i + 1 < argc) device2 = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--disk2") && i + 1 < argc) disk2 = argv[++i];           /* a second drive, device 9, with this disk ("-": none) */
        else if (!strcmp(argv[i], "--disk2-out") && i + 1 < argc) disk2_out = argv[++i];
        else if (!strcmp(argv[i], "--disk-out") && i + 1 < argc) disk_out = argv[++i];   /* write the disk back at the end (.d64/.g64) */
        else if (!strcmp(argv[i], "--drive-thread")) dthread = 1;
        else if (!strcmp(argv[i], "--dump") && i + 2 < argc) { dump_a = (unsigned)strtoul(argv[i+1], NULL, 16); dump_n = (unsigned)strtoul(argv[i+2], NULL, 16); i += 2; }
        else if (!strcmp(argv[i], "--dtrace") && i + 1 < argc) dtrace = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--type-at") && i + 2 < argc && n_at < 8) { at_frame[n_at] = atoi(argv[++i]); at_text[n_at++] = argv[++i]; }
        else if (!strcmp(argv[i], "--bench")) bench = 1;
        else if (!strcmp(argv[i], "--keep-going")) keep_going = 1;   /* do not stop at a $D7FF result (picture tests) */
        else if (!strcmp(argv[i], "--key-at") && i + 3 < argc && n_key < 64) { key_at[n_key] = atoi(argv[i+1]); key_a[n_key] = atoi(argv[i+2]); key_b[n_key++] = atoi(argv[i+3]); i += 3; }
        else if (!strcmp(argv[i], "--usb") && i + 1 < argc) {   /* reports: "FRAME k MMK1K2K3K4K5K6" or "FRAME m BUTTONS DX DY WHEEL" */
            usb = fopen(argv[++i], "r");
            if (!usb || fscanf(usb, "%d %79[^\n]", &usb_at, usb_line) != 2) { fprintf(stderr, "--usb: cannot read it\n"); return 2; }
        }
        else if (!strcmp(argv[i], "--joy-at") && i + 2 < argc && n_joy < 64) { joy_at[n_joy] = atoi(argv[i+1]); joy_v[n_joy++] = atoi(argv[i+2]); i += 2; }
        else if (!strcmp(argv[i], "--reset-at") && i + 1 < argc) reset_at = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--freeze") && i + 1 < argc && n_freeze < 4) freeze_at[n_freeze++] = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--until") && i + 1 < argc) until = argv[++i];
        else if (!strcmp(argv[i], "--cia-new")) cia_new = 1;
    }

    c64_io io = { io_read, io_write, io_lines, NULL };
    if (slow_ns) io.lag = io_lag;
    c64_init(basic, kernal, chargen, &io);
#ifdef C64_FASTTEST
    if (ft_rounds) return c64_fasttest(ft_seed_arg, ft_rounds);
#endif
    if (kfile) {
        static uint8_t k[8192];
        FILE *f = fopen(kfile, "rb");
        if (!f || fread(k, 1, sizeof k, f) != sizeof k) { fprintf(stderr, "cannot read %s\n", kfile); return 1; }
        fclose(f);
        c64_set_kernal(k);
        c64_reset();
    }
    if (cia_new) { rk_cia_set_model(0, 1); rk_cia_set_model(1, 1); }
    if (drom) {
        static uint8_t rom[16384], img[DRIVE_IMAGE_MAX];
        FILE *f = fopen(drom, "rb");
        if (!f || fread(rom, 1, sizeof rom, f) != sizeof rom) { fprintf(stderr, "drive ROM?\n"); return 1; }
        fclose(f);
        drive_init(rom);
        drive_enabled = true;
        if (drom81) {
            static uint8_t r81[32768];
            FILE *g = fopen(drom81, "rb");
            if (!g || fread(r81, 1, sizeof r81, g) != sizeof r81) { fprintf(stderr, "1581 ROM?\n"); return 1; }
            fclose(g);
            if (drive_rom_reads_hd(r81)) drive_set_rom_hd(r81);
            drive_set_rom_1581(r81);
            if (drive_rom_reads_pc(r81)) drive_set_rom_pc(r81);
        }
        { extern int drv_rd_adj, drv_rd_adj81, drv_ev_adj, drvb_rd_adj, drvb_rd_adj81, drvb_ev_adj;
          if (getenv("RDADJ")) drv_rd_adj = drv_rd_adj81 = drvb_rd_adj = drvb_rd_adj81 = atoi(getenv("RDADJ"));
          if (getenv("EVADJ")) drv_ev_adj = drvb_ev_adj = atoi(getenv("EVADJ")); }
        { extern int pb_vis_off; if (getenv("PBOFF")) pb_vis_off = atoi(getenv("PBOFF")); }
        if (dolphin) {
            static uint8_t dd[32768];
            FILE *g = fopen(dolphin, "rb");
            if (!g || fread(dd, 1, sizeof dd, g) != sizeof dd) { fprintf(stderr, "DolphinDOS ROM?\n"); return 1; }
            fclose(g);
            drive_set_dolphin(dd);
        }
        if (dthread) { pthread_t th; drive_threaded = true; pthread_create(&th, NULL, drive_thread, NULL); }
        if (disk) {
            f = fopen(disk, "rb");
            size_t n = f ? fread(img, 1, sizeof img, f) : 0;
            if (f) fclose(f);
            char err[64];
            if (drive_insert(img, (unsigned)n, err, sizeof err)) { fprintf(stderr, "disk: %s\n", err); return 1; }
            if (getenv("WP")) drive_set_protect(true);
        }
        if (disk2) {
            const drive_ops *b = drive_unit[1];
            char err[64];
            b->init(rom);
            b->set_device(device2);
            if (drom81) {
                static uint8_t r81[32768]; FILE *g = fopen(drom81, "rb"); if (g) { fread(r81, 1, sizeof r81, g); fclose(g); }
                if (drive_rom_reads_hd(r81)) b->set_rom_hd(r81);
                b->set_rom_1581(r81);
                if (drive_rom_reads_pc(r81)) b->set_rom_pc(r81);
            }
            if (dthread) { pthread_t th; *b->threaded = true; pthread_create(&th, NULL, drive_thread2, NULL); }
            if (strcmp(disk2, "-")) {
                f = fopen(disk2, "rb");
                size_t n = f ? fread(img, 1, sizeof img, f) : 0;
                if (f) fclose(f);
                if (b->insert(img, (unsigned)n, err, sizeof err)) { fprintf(stderr, "disk 2: %s\n", err); return 1; }
            }
            c64_set_drive2(true);
#ifdef DRIVE_OUTSIDE
            drive_b_outside = real2;
#else
            if (real2) { fprintf(stderr, "--real2 needs a build with -DDRIVE_OUTSIDE\n"); return 2; }
#endif
            io_write(NULL, 0xdd00, c64_share_bus(share), 0);
        }
        c64_reset();
    }
    if (tapf) {
        static uint8_t tap[8 << 20];
        FILE *f = fopen(tapf, "rb"); char err[80] = "?";
        const unsigned n = f ? (unsigned)fread(tap, 1, sizeof tap, f) : 0;
        if (f) fclose(f);
        if (c64_tape_insert(tap, n, err, sizeof err)) { fprintf(stderr, "tape: %s\n", err); return 1; }
        if (!c64_tape_kernal()) printf("tape: not with this KERNAL\n");
        c64_tape_auto();
    }
    if (crt) {
        static uint8_t buf[CART_MAX_FILE + 1];
        FILE *f = fopen(crt, "rb");
        size_t n = f ? fread(buf, 1, sizeof buf, f) : 0;
        if (f) fclose(f);
        char err[64];
        if (n > sizeof buf - 1 || cart_attach_crt(buf, (unsigned)n, err, sizeof err)) {
            fprintf(stderr, "crt: %s\n", n > sizeof buf - 1 ? "file too large" : err);
            return 1;
        }
        printf("crt: %s \"%s\"\n", cart_type_name(), cart_name());
        if (eeprom && cart_eeprom_size() && (f = fopen(eeprom, "rb"))) { static uint8_t e[2048]; if (fread(e, 1, sizeof e, f) == sizeof e) cart_eeprom_load(e); fclose(f); }
        c64_reset();
    }
#ifdef RK_MC
    pthread_t core1;
    pthread_create(&core1, NULL, core1_thread, NULL);
#endif

    clock_t t0 = clock();

    /* --wav FILE: render the audio (SID 1 copy and sampler) after every
       frame, 48 kHz stereo. */
    static int16_t *wav = NULL; size_t wav_n = 0, wav_cap = 0; double wav_acc = 0;
    if (wav_file) { audio_init(48000); audio_set(1, !wav_6581, 1); }

    uint64_t cycles = 0;
    for (int f = 0; f < frames; f++) {
        if (c64_printer()) prn_step(getenv("PRNSLOW") ? 9 : 100000, (uint32_t)f * 20);
        while (usb_at == f) {
            unsigned b[7]; int m[4];
            if (sscanf(usb_line, "k %2x%2x%2x%2x%2x%2x%2x", b, b + 1, b + 2, b + 3, b + 4, b + 5, b + 6) == 7) {
                uint8_t k[6]; for (int i = 0; i < 6; i++) k[i] = (uint8_t)b[i + 1];
                usbin_key_report(0, (uint8_t)b[0], k);
            } else if (sscanf(usb_line, "m %d %d %d %d", m, m + 1, m + 2, m + 3) == 4) usbin_mouse_report((unsigned)m[0], m[1], m[2], m[3]);
            if (fscanf(usb, "%d %79[^\n]", &usb_at, usb_line) != 2) usb_at = -1;
        }
        if (time_start >= 0) c64_time((unsigned)((time_start + (long)(c64_clock() * 10 / c64_hz)) % 864000), true);
        cycles += c64_run_frame(c64_frame_cycles * 2);
        if (uci_host_reboot) { uci_host_reboot = 0; printf("uci: reboot at frame %d\n", f); c64_clear_ram(); c64_reset(); }
        if (uci_host_menu) { uci_host_menu = 0; printf("uci: menu at frame %d\n", f); }
        if (wav_file) {
            wav_acc += c64_frame_cycles * 48000.0 / C64_PAL_HZ;
            const unsigned n = (unsigned)wav_acc; wav_acc -= n;
            if (wav_n + n > wav_cap) { wav_cap = (wav_cap + n) * 2; wav = realloc(wav, wav_cap * 4); }
            audio_render(wav + wav_n * 2, n); wav_n += n;
        }
        key_pa = -1;
        joy2 = 0;
        for (int k = 0; k < n_joy; k++) if (f >= joy_at[k] && f < joy_at[k] + 5) joy2 = (uint8_t)joy_v[k];
        for (int k = 0; k < n_key; k++) if (f >= key_at[k] && f < key_at[k] + 5) { key_pa = key_a[k]; key_pb = key_b[k]; }
        for (int k = 0; k < n_freeze; k++)
            if (f == freeze_at[k]) printf("freeze at frame %d: %s\n", f, cart_press_freeze() ? "no freezer" : "pressed");
        /* --until A|B: stop once the screen shows any of these texts */
        if (until && f > 140 && (f % 10) == 0 && screen_has_any(until)) break;
        if (!keep_going && (c64_get_stats()->exit_written)) break;     /* VICE debug register */
        if (dtrace && f % dtrace == 0 && drive_enabled) {
            drive_status ds; drive_get_status(&ds);
            printf("f%5d c64 pc=$%04X  drive pc=$%04X track %u%s motor %d led %d\n", f, c64_get_stats()->pc, ds.pc,
                   ds.halftrack / 2, (ds.halftrack & 1) ? ".5" : "", ds.motor, ds.led);
        }
        if (f == (c64_ntsc ? 150 : 120) && prg) {
            FILE *p = fopen(prg, "rb");
            if (p) {
                uint8_t *ram = c64_ram();
                int lo = fgetc(p), hi = fgetc(p);
                unsigned addr = (unsigned)(lo | (hi << 8)), end = addr;
                int ch;
                while ((ch = fgetc(p)) != EOF && end < 0x10000) ram[end++] = (uint8_t)ch;
                fclose(p);
                ram[0xae] = (uint8_t)end; ram[0xaf] = (uint8_t)(end >> 8); /* end of LOAD, as the KERNAL leaves it */
                if (addr == 0x0801) { /* BASIC program: set VARTAB etc. */
                    ram[0x2d] = ram[0x2f] = ram[0x31] = (uint8_t)end;
                    ram[0x2e] = ram[0x30] = ram[0x32] = (uint8_t)(end >> 8);
                }
                printf("loaded %s at $%04X-$%04X\n", prg, addr, end - 1);
            }
        }
        static char tq[1024];                  /* typed text still to go into the keyboard buffer */
        if (f == (c64_ntsc ? 150 : 120) && sidf) {
            static uint8_t sd[SID_FILE_MAX + 1]; char err[64], keys[12];
            FILE *p = fopen(sidf, "rb");
            const unsigned got = p ? (unsigned)fread(sd, 1, sizeof sd, p) : 0;
            if (p) fclose(p);
            if (sid_open(sd, got, (unsigned)sidsong, err, sizeof err)) { printf("sid: %s\n", err); return 1; }
            const sid_tune *t = &sid_now;
            xsid_set_tune(t->sid2, t->sid3);
            for (unsigned g = 0; g < 3; g++) {
                xsid_set_model(g, t->model[g] != 0);
                audio_set_group(g, t->model[g] != 0, 24, !t->sid2 || g == 2 ? 5 : g ? 7 : 3);
            }
            if (getenv("SONGLEN")) {
                static songlen sl; static char piece[4001]; size_t k;
                FILE *lf = fopen(getenv("SONGLEN"), "rb");
                songlen_begin(&sl, sd, got);
                while (lf && (k = fread(piece, 1, sizeof piece, lf)) > 0 && !songlen_feed(&sl, piece, (unsigned)k)) { }
                if (lf) fclose(lf);
                songlen_end(&sl);
                sid_lengths(sl.len, sl.songs);
                printf("song lengths: %u, first %u ms\n", sl.songs, (unsigned)sl.len[0]);
            }
            sid_begin(c64_ram(), keys);
            printf("sid: %s, %s $%04X-$%04X init $%04X play $%04X songs %u start %u SIDs $D400 $%04X $%04X, %s", t->name, t->rsid ? "RSID" : "PSID",
                   t->load, t->end, t->init, t->play, t->songs, t->start, t->sid2, t->sid3, keys);
            strcat(tq, keys);
        }
        { const int to = sid_frame(c64_ram(), c64_get_stats()->pc); if (to >= 0) { printf("frame %d: next song\n", f); c64_jump((uint16_t)to); } }
        if (f == reset_at) c64_reset();
        for (int k = 0; k < n_at; k++) if (f == at_frame[k]) strncat(tq, at_text[k], sizeof tq - 1 - strlen(tq));
        if (tq[0] && c64_ram()[0xc6] == 0) {
            char b2[11];
            size_t n = 0;
            for (; tq[n] && n < 10; n++) b2[n] = tq[n] == '|' ? '\r' : tq[n];
            b2[n] = 0;
            memmove(tq, tq + n, strlen(tq + n) + 1);
            c64_jam_inject_keys(b2);
        }
        if (f == (c64_ntsc ? 160 : 130) && type) {
            static char buf[256];
            size_t n = 0;
            for (const char *s = type; *s && n < sizeof buf - 1; s++)
                buf[n++] = *s == '\n' || *s == '|' ? '\r' : *s;
            buf[n] = 0;
            c64_jam_inject_keys(buf);
        }
    }
    if (getenv("WLOG")) {   /* WLOG=fromframe: write log (port, vectors, KERNAL interrupt entries) */
        const uint64_t from = (uint64_t)atoi(getenv("WLOG")) * c64_frame_cycles;
        for (uint32_t i = c64_wlog_head > C64_WLOG ? c64_wlog_head - C64_WLOG : 0; i < c64_wlog_head; i++) {
            const c64_wlog_ent *e = &c64_wlog[i & (C64_WLOG - 1)];
            if (e->clk >= from) printf("wlog f%llu clk %llu pc $%04X  $%04X=%02X port %02X x%u\n", (unsigned long long)(e->clk / c64_frame_cycles),
                                       (unsigned long long)e->clk, e->pc, e->addr, e->val, e->port, e->count);
        }
    }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    const c64_stats *st = c64_get_stats();
#ifdef DRIVE_DEBUG
    { extern void drive_debug_dump(void); extern void drive_debug_ram(uint8_t *);
      extern void drive_debug_buslog(uint64_t, uint64_t); if (getenv("DBUS")) { unsigned long long f0, t0; sscanf(getenv("DBUS"), "%llu,%llu", &f0, &t0); drive_debug_buslog(f0, t0); }
      if (getenv("DDUMP")) { drive_debug_dump(); uint8_t r[2048]; drive_debug_ram(r); FILE *f = fopen(getenv("DDUMP"), "wb"); if (f) { fwrite(r, 1, 2048, f); fclose(f); } } }
#endif
    if (getenv("IOMAP")) {
        c64_io_user u[24]; const int n = c64_io_map(u, 24);
        for (int i = 0; i < n; i++) printf("IO %04X-%04X %-18s %u %s\n", u[i].from, u[i].to, u[i].name, u[i].lost, u[i].by);
    }
    if (getenv("CRT_OUT") && cart_has_flash()) {
        static uint8_t o[CART_MAX_FILE]; FILE *cf = fopen(getenv("CRT_OUT"), "wb");
        const unsigned k = cart_export_crt(o); if (cf) { fwrite(o, 1, k, cf); fclose(cf); }
        printf("flash changes %u, .crt %u bytes\n", (unsigned)cart_flash_serial(), k);
    }
    if (eeprom && cart_eeprom_size()) {
        static uint8_t e[2048];
        cart_eeprom_get(e);
        FILE *f = fopen(eeprom, "wb");
        if (f) { fwrite(e, 1, sizeof e, f); fclose(f); }
    }
    if (disk_out) {
        static uint8_t img[DRIVE_IMAGE_MAX], work[DRIVE_IMAGE_MAX];
        char err[80] = "";
        const size_t l = strlen(disk_out);
        const unsigned n = drive_export(l > 4 && !strcmp(disk_out + l - 4, ".g64"), img, sizeof img, work, err, sizeof err);
        FILE *f = n ? fopen(disk_out, "wb") : NULL;
        if (f) { fwrite(img, 1, n, f); fclose(f); }
        printf("disk-out %s: %u bytes %s\n", disk_out, n, err);
    }
    if (disk2_out) {
        static uint8_t img[DRIVE_IMAGE_MAX], work[DRIVE_IMAGE_MAX];
        char err[80] = "";
        const size_t l = strlen(disk2_out);
        const unsigned n = drive_unit[1]->save(l > 4 && !strcmp(disk2_out + l - 4, ".g64"), img, sizeof img, work, err, sizeof err);
        FILE *f = n ? fopen(disk2_out, "wb") : NULL;
        if (f) { fwrite(img, 1, n, f); fclose(f); }
        printf("disk2-out %s: %u bytes %s\n", disk2_out, n, err);
    }
    for (unsigned i = 0; i < dump_n; i += 16) {
        printf("%04X:", dump_a + i);
        for (unsigned j = 0; j < 16 && i + j < dump_n; j++) printf(" %02X", c64_ram()[(dump_a + i + j) & 0xffff]);
        printf("\n");
    }
    printf("frames=%llu cycles=%llu instr=%llu io_r=%llu io_w=%llu ba_stalls=%llu pc=$%04X jammed=%d\n",
           (unsigned long long)st->frames, (unsigned long long)cycles,
           (unsigned long long)st->instructions, (unsigned long long)io_reads,
           (unsigned long long)io_writes, (unsigned long long)st->ba_stalls, st->pc, st->jammed);
    if (slow_ns) printf("slow host: %u.%u MHz at the end, at most %d us late, over 100 us in %.2f%% of the checks\n", c64_turbo_x10() / 10, c64_turbo_x10() % 10, slow_max, 100.0 * slow_late / slow_n);
    if (bench) printf("speed: %.2fx real time (%.3f s for %.3f emulated s)\n",
                      (cycles / (double)C64_PAL_HZ) / secs, secs, cycles / (double)C64_PAL_HZ);
#ifdef RK_MC
    rk_mc_wait_idle();
    core1_stop = 1;
    pthread_join(core1, NULL);
    printf("mc: core 0 waited for ring space %llu times\n", rk_mc_waits);
#endif
    if (c64_get_stats()->exit_written) printf("exitcode=%u\n", c64_get_stats()->exit_code);
    if (wav_file) {
        FILE *w = fopen(wav_file, "wb");
        const uint32_t bytes = (uint32_t)(wav_n * 4), rate = 48000, brate = rate * 4;
        const uint16_t fmt = 1, ch = 2, align = 4, bits = 16; const uint32_t fsz = 16, riff = 36 + bytes;
        fwrite("RIFF", 1, 4, w); fwrite(&riff, 4, 1, w); fwrite("WAVEfmt ", 1, 8, w); fwrite(&fsz, 4, 1, w);
        fwrite(&fmt, 2, 1, w); fwrite(&ch, 2, 1, w); fwrite(&rate, 4, 1, w); fwrite(&brate, 4, 1, w);
        fwrite(&align, 2, 1, w); fwrite(&bits, 2, 1, w); fwrite("data", 1, 4, w); fwrite(&bytes, 4, 1, w);
        fwrite(wav, 4, wav_n, w); fclose(w);
        audio_stats as; audio_get_stats(&as);
        printf("wav: %s, %zu samples, %u stalls, %u resyncs, lag %u us, dropped %u\n", wav_file, wav_n, as.stalls, as.resyncs, as.lag_us, aq_dropped);
    }
    if (tapf) { tape_status t; tape_get_status(&t); printf("tape: %u of %u ms, play %d, turns %d\n", t.ms, t.length_ms, t.play, t.motor); }
    dump_screen();
    if (getenv("DUMP80")) {     /* video memory from $6000: text and colours in 80 columns, and the RAM */
        extern unsigned char extraMem[]; FILE *f8 = fopen(getenv("DUMP80"), "wb");
        if (f8) { fputc(c64_get_80(), f8); fwrite(extraMem + 0x6000, 1, 0x1000, f8); fwrite(c64_ram(), 1, 65536, f8); fclose(f8); }
    }
    if (out) write_ppm(out);
    return 0;
}
