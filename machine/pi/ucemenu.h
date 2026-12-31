/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari menu in the style of the Ultimate 64 menu (Ultimate Community
 * Edition): a 40x25 character screen in the C64 font, a file browser with
 * per-file context menus, F2 settings, F3 help, F4 system information and
 * the F5 action menu. Layout, keys and colour schemes follow UCE's
 * userinterface code; the drawing and the code are our own.
 *
 * Platform-neutral: the Pi kernel (kernel.cpp) and the PC test
 * (host/menu_test.cpp) implement UceHost. No heap, no C library beyond
 * the string functions. */
#ifndef RK_UCEMENU_H
#define RK_UCEMENU_H
#include <stdint.h>
#include "../websearch.h"
#include "../ftp.h"
#include "../tape.h"
extern "C" {
#include "../c64.h"
#include "../monmem.h"
#include "../asm6502.h"
#include "../netaddr.h"
#include "../nettime.h"
}
struct Found; struct NetFile;

enum UceKeyCode {
    UK_NONE, UK_UP, UK_DOWN, UK_LEFT, UK_RIGHT, UK_RETURN, UK_STOP, UK_MENU,
    UK_F1, UK_F2, UK_F3, UK_F4, UK_F5, UK_F6, UK_F7, UK_F8,
    UK_HOME, UK_DEL, UK_INS, UK_SPACE, UK_CHAR, UK_PGUP, UK_PGDN,
    UK_DRIVES                 /* a USB stick came or went */
};
struct UceKey { int code; char ch; bool cbm; };   /* cbm: C= held (Ctrl on UCE) */

struct UceEntry { char name[64]; bool dir; uint32_t size; bool mark; };
/* What a copy or delete is about. room: what it needs on the other drive. */
struct UceTotal { uint32_t files, folders; uint64_t bytes, room; };
/* Work done so far; for a copy a file or folder counts as its bytes and FILE_WORK. */
typedef void (*UceTick)(void *arg, uint64_t done);

/* Settings kept on the SD card (rad-kawari.cfg). */
enum { UCE_AUDIO_HDMI, UCE_AUDIO_SID1, UCE_AUDIO_MODEL, UCE_AUDIO_SAMPLER, UCE_AUDIO_DRIVE, UCE_AUDIO_SID2 };

enum { UCE_ROM_KERNAL, UCE_ROM_BASIC, UCE_ROM_CHAR, UCE_ROM_1541, UCE_ROM_1581, UCE_ROMS };

struct UceSettings {
    int scheme;            /* 0-5, UCE's colour schemes */
    int composite;         /* palette: 0 RGB, 1 composite (YUV) */
    int c64_video;         /* the picture on the C64's own VIC-II too */
    int hdmi_sync;         /* HDMI picture rate as the C64's (50.12 or 59.83 Hz) */
    int status_text;       /* the line of technical text below the picture (HDMI) */
    int tv_out;            /* what the Pi sends, from the next start on: 0 as config.txt says, see tvout.h */
    int video_std;         /* 0 the same as the C64, 1 PAL, 2 NTSC; from the next start on */
    int reu_kb;            /* 0, 128 ... 16384 */
    int turbo;             /* CPU speed in MHz: 1 = normal, up to 48 */
    int turbo_mode;        /* who sets it: 0 nobody (1 MHz), 1 menu, 2 $D031, 3 also $D030, 4 $D031 with the C64 Ultimate's speeds */
    int badline;           /* turbo: the VIC-II stops the CPU as at 1 MHz */
    int hdmi_audio;        /* sound over HDMI */
    int sid1_hdmi;         /* emulated copy of SID 1 on HDMI */
    int sid_model;         /* that copy: 0 = 6581, 1 = 8580 */
    int sampler;           /* Ultimate Audio registers at $DF20-$DFFF */
    int drive_sound;       /* emulated drive's sounds on HDMI: 0 off, 1-3 low to high */
    int sid2;              /* second real SID: 0 none, 1 $D420, 2 $D500, 3 $DE00 */
    /* Emulated SIDs on HDMI (xsid.h). SID 1 is the copy of the real one. */
    int sid2_addr;         /* SID 2: 0 = none, $D420-$D7E0, $DE00-$DFE0 */
    int sid_split;         /* 0-7: each of them is 1, 2 or 4 SIDs */
    int sid_mirror;        /* fill the unused addresses in $D400-$D7FF */
    int sid2_model;        /* 0 = 6581, 1 = 8580 */
    int sid_vol[2];        /* 0-30: off ... 24 = 0 dB ... +6 dB */
    int sid_pan[2];        /* 0-10: left ... centre (5) ... right */
    int cia_type;          /* 0 as the C64's own chips, 1 old 6526, 2 new 6526A/8521 */
    int reu_offset;        /* KB; where the REU image goes (UCI load/save REU) */
    char reu_image[64];    /* "/SD/..." as the C64 sees it */
    int usb_mouse;         /* USB mouse as a 1351: 0 off, 1/2 control port */
    int mouse_speed;       /* 0 slow ... 3 very fast */
    int keypad_joy;        /* USB number pad: 0 digits, 1/2 joystick in that port */
    int uci;               /* Ultimate Command Interface at $DF1B-$DF1F */
    int jiffy;             /* 0 stock ROMs, 1 JiffyDOS */
    int drive_emulated;    /* 1 emulated drive, 0 real serial bus */
    int start_home;        /* enter the home folder when the menu opens */
    char home[96];
    /* ROMs, by slot (UCE_ROM_*): "" as the ROM Set, "C64" the C64's own chip,
       or a file ("SD:/flash/..."). */
    char rom[UCE_ROMS][64];
    int drive_number;      /* device number of the emulated drive, 8-11 */
    int drive2;            /* the second emulated drive: 1 on (beside the first) */
    int drive2_number;     /* 8-11, another one than the first */
    int modem;             /* 0 off, 1 SwiftLink, 2 Turbo232 */
    int modem_at;          /* 0 $DE00 NMI, 1 $DE00 IRQ, 2 $DF00 NMI, 3 $DF00 IRQ */
    int net_fixed;         /* the address: 0 from the router (DHCP), 1 as here */
    char net_ip[16], net_mask[16], net_gateway[16], net_dns[16];
    char net_name[NET_NAME_MAX + 1];
    int net_time;          /* the time from an NTP server */
    int time_zone;         /* nt_zones[] */
    int time_summer;       /* NT_SUMMER_* */
    int time_ti;           /* set BASIC's TI$ too */
    char time_server[48];
    int printer, printer_number, printer_type, printer_output, printer_lf;   /* printer.h; lf: carriage returns feed a line (Epson) */
    int bus_share;         /* real devices on the serial port work beside the internal drives */
    int columns80;         /* BASIC starts in the Kawari's 80 columns */
    int rest;              /* the web interface for programs (restapi.h) */
    char rest_password[32];        /* also the FTP server's */
    int ftpd;              /* the FTP server */
    int dolphin;           /* 2: DolphinDOS 2 in the C64 and the first internal drive; 0: off */
};
void uce_settings_default(UceSettings *s);
/* Text form, "key=value" lines. */
unsigned uce_settings_write(const UceSettings *s, char *out, unsigned max);
void uce_settings_parse(UceSettings *s, const char *text, unsigned len);

/* What the menu needs from the machine. Every call happens on the thread
   that runs the menu, with the emulation paused. */
class UceHost {
public:
    /* Online search: one request to a server. 0 and the answer (valid until
       the next call), or -1 and why ("stopped" by RUN/STOP). */
    virtual int web_get(const ws_server &s, const char *path, uint8_t **body, unsigned *len, UceTick tick, void *arg, char *err, unsigned n) = 0;
    /* Write a file, replacing one, with the folders it needs. 0, or -1 and why. */
    virtual int write_file(const char *path, const uint8_t *d, unsigned len, char *err, unsigned n) = 0;

    /* FTP: paths "FTP:/<server>/...", also for measure, copy_item, delete_item,
       rename_file, may_change and free_room. */
    virtual void ftp_sites(const ftp_site *s, int n) = 0;       /* the list as it is now */
    /* A folder: how many are in out, or -1 and why. part: not all of them. */
    virtual int ftp_folder(const char *path, struct UceEntry *out, unsigned max, bool *part, UceTick tick, void *arg, char *err, unsigned n) = 0;
    virtual void ftp_local_name(const char *remote, char *out, unsigned max) = 0;    /* a name for the RAD's own drives */
    virtual void ftp_close() = 0;                                /* the menu closes: leave the server */
    /* Write memory to a file: 0 the REU, 1 the C64's 64K, 2 the cartridge with
       its flash as a .crt. 0, or -1 and why. */
    virtual int save_memory(int what, const char *path, char *err, unsigned n) = 0;
    /* A file into the REU from offset on, as much as fits: the bytes, or -1 and why. */
    virtual int load_reu(const char *path, uint32_t offset, char *err, unsigned n) = 0;
    virtual int io_map(c64_io_user *u, int max) = 0;     /* who uses $D420-$DFFF */
    /* The monitor changes a byte that is not plain memory (c64_mon_write). */
    virtual bool mon_write(int space, uint32_t a, uint8_t v) = 0;
    /* The network as it runs now (texts, "" for none); false: no connection. */
    virtual bool net_now(char ip[16], char mask[16], char gateway[16], char dns[16]) = 0;
    virtual bool cart_flash() = 0;          /* the cartridge has flash memory */
    /* The newest messages of the firmware. */
    virtual void log_text(char *out, unsigned max) = 0;

    /* Input: one event per press, with repeat for held cursor keys. */
    virtual UceKey wait_key() = 0;
    /* Output: the 40x25 screen was redrawn into the frame. */
    virtual void show() = 0;

    /* Files ("SD:/dir/"). Returns the count; 0 and false on error. */
    virtual bool sd_ok() = 0;
    /* Drives for the top level, i = 0, 1, ...: "SD", "Temp", "USB0", ...
       NULL past the end. */
    virtual const char *drive_name(unsigned i) = 0;
    /* Why a drive cannot be opened, or NULL. */
    virtual const char *drive_problem(const char *name) = 0;
    /* While true, wait_key() also returns UK_DRIVES when a stick came or went. */
    bool watch_drives = false;
    virtual unsigned list_dir(const char *path, UceEntry *out, unsigned max) = 0;
    /* The first bytes of a file: how many were read, or -1. */
    virtual int read_start(const char *path, uint8_t *buf, unsigned max) = 0;

    /* File actions. Return 0, or a short reason in err. */
    virtual int run_prg(const char *path, bool run, char *err, unsigned n) = 0;
    /* A .sid tune. song: 1 ..., 0 = the one the file starts with. */
    virtual int play_sid(const char *path, unsigned song, char *err, unsigned n) = 0;
    /* A .mod file, played by the Pi. */
    virtual int play_mod(const char *path, char *err, unsigned n) = 0;
    /* A .tap file into the datasette; run: reset, LOAD and RUN. tape.h knows its state. */
    enum { TAPE_PLAY, TAPE_STOP, TAPE_REWIND, TAPE_FORWARD, TAPE_OUT };
    virtual int insert_tape(const char *path, bool run, char *err, unsigned n) = 0;
    virtual void tape(int op) = 0;
    virtual int mount_disk(const char *path, bool run, char *err, unsigned n) = 0;
    virtual int attach_crt(const char *path, char *err, unsigned n) = 0;

    /* Machine. */
    virtual void reset_c64() = 0;
    virtual void reboot_c64() = 0;          /* cold start: RAM cleared, cartridge kept */
    virtual void release_bus() = 0;         /* give the bus back to the real C64 */
    virtual bool cart_present() = 0;
    virtual bool cart_freezer() = 0;
    virtual void cart_name(char *out, unsigned n) = 0;
    virtual void cart_freeze() = 0;
    virtual void set_usb_input(const UceSettings &) { }
    virtual bool usb_input_present(int /* 0 keyboard, 1 mouse */) { return false; }
    virtual const char *warning() { return nullptr; }     /* shown when the menu opens */
    virtual void cart_remove() = 0;         /* and reset */
    int unit = 0;                           /* 0 or 1 (the second drive): which one the functions about drive and disk mean */
    virtual bool drive_available() = 0;     /* there is a drive ROM */
    virtual bool drive_emulated() = 0;
    virtual void set_drive_emulated(bool on) = 0;
    virtual void set_bus_share(bool on) = 0;
    /* DolphinDOS 2 on or off (resets the C64): false and why if its ROMs are missing. */
    virtual bool set_dolphin(bool on, char *err, unsigned n) = 0;
    virtual bool dolphin() = 0;                                  /* running now */
    virtual void set_modem(int mode, int at) = 0;
    virtual void set_printer(const UceSettings *s) = 0;
    /* Store the page; the file's name, "" for none, false if it failed. */
    virtual bool printer_eject(char *name, unsigned n) = 0;
    virtual void disk_name(char *out, unsigned n) = 0;   /* "" for none */
    virtual void unmount_disk() = 0;
    virtual void protect_disk(bool on) = 0;              /* write protection, until the next disk */
    virtual bool disk_protected() = 0;
    virtual bool disk_changed() = 0;                     /* written to and not saved */
    virtual bool disk_busy() = 0;                        /* the motor is on */
    virtual const char *disk_file() = 0;                 /* the file it came from, or "" */
    /* Save the disk to its own file ("") or to a new one; over: may replace
       one. 0, or -1 and why ("exists"). */
    /* A new empty .d64, .d81 or .img (720 KB PC disk) (by the name); over: may replace a file. 0, or -1 and why ("exists"). */
    virtual int blank_disk(const char *path, const char *name, bool over, char *err, unsigned n) = 0;
    /* The directory of a disk image as text. 0, or -1 and why. */
    virtual int disk_dir(const char *path, char *text, unsigned max, char *err, unsigned n) = 0;
    /* A new name in the same folder. 0, or -1 and why ("exists"). */
    virtual int rename_file(const char *from, const char *to, bool folder, char *err, unsigned n) = 0;
    /* Files, or folders with all that is in them. 0, or -1 and why ("stopped"
       by RUN/STOP). measure adds to t; to is where it would be copied, or "". */
    enum { FILE_WORK = 32768 };
    virtual int measure(const char *path, const char *to, UceTotal *t, char *err, unsigned n) = 0;
    virtual uint64_t free_room(const char *path) = 0;
    /* over: COPY_ASK "exists" if it is there, COPY_REPLACE a file or the files
       with the same names in a folder, COPY_KEEP them and add what is missing. */
    enum { COPY_ASK, COPY_REPLACE, COPY_KEEP };
    virtual int copy_item(const char *from, const char *to, int over, UceTick tick, void *arg, char *err, unsigned n) = 0;
    virtual int delete_item(const char *path, UceTick tick, void *arg, char *err, unsigned n) = 0;
    /* false: one of the RAD's own files or folders. */
    virtual bool may_change(const char *path, bool folder) = 0;
    virtual int save_disk(const char *to, bool over, char *err, unsigned n) = 0;
    virtual void drive_reset() = 0;
    virtual bool drive_1581() = 0;         /* the drive is a 1581 now (a .d81 was inserted) */
    virtual void set_drive_number(int n) = 0;
    virtual unsigned reu_kb() = 0;
    virtual void set_reu_kb(unsigned kb) = 0;
    virtual unsigned turbo() = 0;
    virtual bool uci_enabled() = 0;
    virtual void set_uci(bool on) = 0;
    virtual int audio_opt(int which) = 0;            /* UCE_AUDIO_* */
    virtual void set_audio_opt(int which, int v) = 0;
    /* What the C64's own CIAs are, e.g. "new, new". */
    virtual const char *cia_names() = 0;
    virtual void set_cia_type(int v) = 0;   /* as UceSettings::cia_type */
    /* Listen for the second real SID: 1 found, 0 nothing there, 2 the same
       chip as SID 1 answers. */
    virtual int sid2_test() = 0;
    virtual void set_sids(const UceSettings &s) = 0;     /* the emulated SIDs' settings changed */
    /* A power problem to show when the menu opens, or NULL. */
    virtual const char *power_warning() = 0;
    virtual void set_turbo(unsigned n) = 0;
    virtual int turbo_mode() = 0;
    virtual void set_turbo_mode(int m) = 0;
    virtual bool badline() = 0;
    virtual void set_badline(bool on) = 0;
    virtual bool jiffy_available() = 0;
    virtual bool jiffy() = 0;
    virtual void set_jiffy(bool on) = 0;    /* resets the C64 */
    /* ROM slot from "" (ROM Set), "C64" or a file; a file is first copied to
       SD:/flash. Updates UceSettings::rom and resets the C64 (or drive). */
    virtual int set_rom(int slot, const char *src, char *err, unsigned n) = 0;
    /* Starts the program that reads a real drive's ROM; resets the C64. */
    virtual int copy_drive_rom(int device, char *err, unsigned n) = 0;
    virtual bool own_rom(int slot) = 0;     /* the C64's own chip was read */
    virtual const char *default_rom(int slot) = 0;  /* what "" in UceSettings::rom means now */
    virtual bool roms_built_in() = 0;       /* false: the kernel without ROMs */
    virtual bool composite() = 0;
    virtual void set_composite(bool on) = 0;
    virtual void set_hdmi_sync(bool on) = 0;
    virtual void set_c64_video(bool on) = 0;
    virtual bool composite_out() = 0;                         /* the 3.5 mm jack is in use, not HDMI */
    virtual bool set_tv_out(int kind, char *err, unsigned n) = 0;
    virtual const char *video_now() = 0;                      /* the picture made now: "PAL" or "NTSC" */
    virtual const char *video_c64() { return video_now(); }      /* the C64 itself: "PAL" or "NTSC" */
    virtual void set_columns80(bool on) = 0;
    virtual int columns80() = 0;            /* c64_get_80() */
    /* The time settings have changed (ask: ask the server now), and what the
       clock shows or why there is no time. */
    virtual void set_time(bool ask) = 0;
    virtual void time_text(char *out, unsigned n) = 0;
    /* System information lines (n = line, returns false past the end). */
    /* Let a web browser connect: a new 6-digit code for the web page, good
       for some minutes, and the page's address ("" without a network). */
    virtual void pair_code(char *code, char *address, unsigned n) = 0;
    virtual const char *network_key() = 0;                    /* "" none of its own; only shown when asked for */
    virtual bool info_line(unsigned n, char *out, unsigned max) = 0;
    virtual const char *version() = 0;
    virtual bool save_settings(const UceSettings *s) = 0;
};

class UceMenu {
public:
    explicit UceMenu(UceHost &h, const uint8_t *chargen_4k);
    /* Runs until the menu is closed. Returns true if it was closed by an
       action that already restarts the machine (load, reset, ...). */
    bool run();
    /* Draw the screen into an 8-bit frame: 768x544 pixels (the C64
       picture area, 2x scaled), colours as pal_base + C64 colour. */
    void render(uint8_t *dst, unsigned pitch, uint8_t pal_base, bool full, int skip = 0, unsigned single = 0);
    UceSettings settings;
    bool settings_dirty;
    /* Take over other settings (of a .cfg file or the REST API) and make the machine follow. */
    void apply(const UceSettings &n);
    /* The screen as text, for the REST API: 1000 characters (bit 7: reversed), 1000 colours. */
    void screen_copy(uint8_t *to) const { for (int i = 0; i < W * H; i++) { to[i] = ch[i / W][i % W]; to[i + W * H] = col[i / W][i % W]; } }
    bool released;          /* "Give the bus back" was chosen */

    /* ---- screen ---- */
    enum { W = 40, H = 25 };
    void cls();
    void at(int x, int y);
    int row() const { return cy; }
    void color(int c) { fg = (uint8_t)c; }
    void reverse(bool r) { rev = r; }
    void out(const char *s);          /* "\e" + c sets colour c & 15, \eR/\er reverse */
    void putc_raw(uint8_t c);
    void repeat(uint8_t c, int n);
    void line_at(int y, const char *s, int x0 = 0, int width = W);

private:
    UceHost &host;
    const uint8_t *font;
    uint8_t ch[H][W], col[H][W], bgc[H][W];
    uint8_t shown_ch[H][W], shown_col[H][W], shown_bgc[H][W];
    uint8_t shown_border, shown_bg;
    bool esc;
    int cx, cy;
    uint8_t fg, bg_sel;   /* bg_sel: 0 = screen colour, else colour + 1 */
    bool rev;
    /* scheme colours */
    uint8_t c_border, c_bg, c_fg, c_sel, c_selbg, c_status, c_inactive, c_config;
    void apply_scheme();

    /* ---- browser ---- */
    char path[160];
    UceEntry *ents;
    unsigned n_ents, cur, top;
    char seek[24];
    unsigned seek_len;
    bool closing, restarted;

    void frame(const char *title);
    void footer(const char *status, const char *right);
    void draw_browser();
    void reload();
    void drives_changed();
    void enter_dir(const char *name);
    void level_up();
    void file_context();
    void quick_seek(char c);

    /* ---- widgets ---- */
    /* Bordered list at (x,y). Returns the chosen index or -1. */
    int pick(const char *title, const char *const *items, int n, int sel, int x = -1, int y = -1);
    /* Message box with buttons ("Ok" / "Yes|No"); returns button index or -1. */
    int popup(const char *msg, const char *buttons);
    void notice(const char *msg) { popup(msg, "Ok"); }
    void box(int x, int y, int w, int h);
    /* Full-window text viewer (lines split on '\n'). */
    void viewer(const char *title, const char *text);

    void help();
    void sysinfo();
    UceKey get_key(int raw1 = 0, int raw2 = 0);     /* raw: keys the page uses itself */
    bool info_open = false, help_open = false;
    int jump = 0, own = 0;               /* see get_key() */
    static bool leads_away(int code);
    void keys_line();
    void expansion();
    unsigned io_text(char *out, unsigned max);
    void view_file(const char *full, const char *name, uint32_t size, bool hex);
    void connect_browser();
    void save_disk();
    void drive_tasks(int unit);
    int &drive_number(int unit) { return unit ? settings.drive2_number : settings.drive_number; }
    void set_number(int unit, int n);
    void blank_disk();
    void directory(const char *full, const char *name);
    void rename_entry(const UceEntry &e);
    /* The marked items, or the one under the cursor, go into items[]. */
    unsigned marked();
    void collect();
    bool choose_folder(char *to, unsigned max);
    void copy_items();
    void copy_name(const char *name, const char *from, const char *to, char *out, unsigned max);
    void delete_items();
    void item_text(char *out, unsigned max, const char *before, const char *after);
    static void work_tick(void *arg, uint64_t done);
    UceEntry *items;
    unsigned n_items;
    const char *copying = nullptr;      /* choosing where this goes: folders only */
    const char *work_name;              /* progress box */
    unsigned work_item;
    uint64_t work_base, work_all;
    bool ask_text(const char *msg, char *text, unsigned max, bool empty_ok = false);
    /* Online search, searchmenu.inc. */
    void search();
    void read_servers();
    bool write_servers();
    bool edit_server(ws_server &s);
    bool choose_server();
    static void web_tick(void *arg, uint64_t got);
    uint8_t *web_get(const char *path, const char *what, unsigned *len);
    void read_presets();
    bool fetch_page(unsigned from, bool *more);
    void draw_list(const char *title, const char *status, unsigned n, unsigned sel, unsigned first, bool files, const char *last);
    int list_key(unsigned n, unsigned &sel, unsigned &first);
    bool download(const struct Found &f, const struct NetFile &e, const char *folder);
    bool release_files(const struct Found &f);
    bool results();
    bool drop_changes();
    /* FTP, ftpmenu.inc. */
    void read_ftp_sites();
    void write_ftp_sites();
    bool edit_ftp_site(ftp_site &s, int which);
    void ftp_context(const UceEntry &e, int y);
    static void ftp_tick(void *arg, uint64_t);
    bool ftp_reload();
    void ftp_messages();
    bool ftp_fetch(char *full, unsigned max, const UceEntry &e);
    bool own_drive();
    char ftp_error[230] = "", ftp_told[160] = "";
    bool ftp_part = false;
    const char *work_verb = nullptr;
    /* Machine code monitor, monitor.inc. */
    void monitor();
    void mon_clear();
    void mon_show(const char *status);
    void mon_print(const char *s);
    void mon_error(const char *s);
    void mon_count(unsigned n, const char *what);
    bool mon_poke(int space, uint32_t a, uint8_t v);
    bool mon_put(uint32_t a, const uint8_t *b, unsigned n);
    bool mon_space(int space);
    bool mon_choose(const char *s);
    bool mon_addr(const char *&s, int &space, uint32_t &a);
    bool mon_range(const char *&s, int &space, uint32_t &from, uint32_t &to);
    bool mon_name(const char *&s, char *full, unsigned max, bool *raw);
    void mon_list(char kind, uint32_t a, uint32_t to, int lines);
    void mon_page(int dir);
    void mon_registers();
    void mon_set_registers(const char *s);
    void mon_history();
    void mon_memory_line(const char *s);
    void mon_code_line(const char *s);
    void mon_assemble(const char *s);
    void mon_fill(const char *s);
    void mon_copy(const char *s, bool compare);
    void mon_hunt(const char *s);
    void mon_save(const char *s);
    void mon_load(const char *s);
    void mon_number(const char *s);
    void mon_help();
    bool mon_line();
    void tasks();
    void copy_rom();
    void drive_label(int unit, char *t, unsigned max);
    bool drive_on(int unit);
    void turn_drive(int unit, bool on);
    void config();
    void save_reset();
    void eject_page();
    void config_page(int page);
    void sid_page();
    void load_cfg(const char *full);
    void save_cfg();
    bool ask_file(const char *what, char *name, unsigned max, const char *ext, char *full, unsigned fmax);
    void save_memory(int what, const char *ask, const char *name, const char *ext);
    void load_reu(const char *file, unsigned offset_kb, uint32_t size);
    void show_log();
    void sid_map();
    bool confirm(const char *msg) { return popup(msg, "Yes|No") == 0; }
};

#endif
