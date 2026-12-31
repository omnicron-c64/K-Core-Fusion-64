/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAD Kawari machine: emulated 1541 disk drive (device 8).
 *
 * A cycle-based 1541: 6502 (the same VICE-derived core as the C64's),
 * 2 KB RAM, DOS ROM, VIA1 (serial bus) and VIA2 (head, motor, GCR data),
 * and a disk that turns bit by bit, so sync marks, fast loaders and .G64
 * images behave as on the real drive. The drive clock is 1 MHz; the C64
 * is 985248 Hz (PAL) or 1022727 Hz (NTSC): drive time = C64 time * 1000000 / c64_hz.
 *
 * The serial bus between the C64 and this drive is internal: when the
 * emulated drive is on, CIA 2's ATN/CLK/DATA never reach the real port. */
#ifndef RK_DRIVE_H
#define RK_DRIVE_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* 1541 DOS ROM, 16 KB ($C000-$FFFF). Call once. */
void drive_init(const uint8_t *rom16k);
/* Replace the 16K DOS ROM (e.g. JiffyDOS) and reset the drive. */
void drive_set_rom(const uint8_t *rom16k);
/* With a .d81 the drive is a 1581, which needs its ROM (32 KB, NULL: none);
   with a .d64 or .g64 it is a 1541. drive_insert() then resets the drive and
   must not run beside the C64: park the emulation first. */
void drive_set_rom_1581(const uint8_t *rom32k);
bool drive_is_1581(void);
void drive_set_device(int n);               /* 8-11; a change resets the drive */
int drive_get_device(void);
/* What an image is: 1581 (.d81), 720 (a 720 KB PC disk, raw or .imd) or 1541
   (anything else; drive_insert() looks closer). */
int drive_image_type(const uint8_t *image, unsigned bytes);
/* PC disks need a 1581 ROM that reads FAT12 (the 1581-RAMBOard project's).
   The drive uses it while such a disk is in, and is then in its PC mode. */
bool drive_rom_reads_pc(const uint8_t *rom32k);
void drive_set_rom_pc(const uint8_t *rom32k);
bool drive_is_pc(void);
/* An HD disk (.d8h, 1,638,400 bytes; type 1600) needs a 1581 ROM made for it. */
bool drive_rom_reads_hd(const uint8_t *rom32k);
void drive_set_rom_hd(const uint8_t *rom32k);
bool drive_is_hd(void);
void drive_blank_hd(uint8_t *out1638400, const char *name, const char *id);
void drive_blank_pc(uint8_t *out737280, const char *name);
/* Power-on reset of the drive (CPU, VIAs, RAM); the disk stays in. */
void drive_reset(void);
/* Disk images. Returns 0, or -1 with a short reason in err. */
int drive_insert(const uint8_t *image, unsigned bytes, char *err, unsigned err_len);
void drive_eject(void);
bool drive_has_disk(void);
/* true: the disk was written since it was inserted. */
bool drive_disk_dirty(void);

/* The disk as an image file: as a .d64 (the size it was inserted with; a
   .g64 cannot become one) or a .g64. Returns its size, or 0 and the reason
   (a .d64 cannot hold every disk). work: DRIVE_IMAGE_MAX bytes. Marks the disk as saved;
   drive_set_dirty() if storing the file then fails. */
#define DRIVE_IMAGE_MAX 1638400u
unsigned drive_export(bool g64, uint8_t *out, unsigned max, uint8_t *work, char *err, unsigned err_len);
/* An empty formatted .d64 (174848 bytes); name up to 16, id 2 characters. */
void drive_blank_d81(uint8_t *out819200, const char *name, const char *id);
void drive_blank_d64(uint8_t *out, const char *name, const char *id);
/* The directory of a .d64 or .g64 image as text lines, without inserting it.
   0, or -1 and why. */
int disk_directory(const uint8_t *img, unsigned bytes, char *text, unsigned max, char *err, unsigned err_len);
void drive_set_dirty(void);
/* The disk's write protection, until another disk is inserted. Some copy
   protections want it, as on the original disks (Bounty Bob Strikes Back). */
void drive_set_protect(bool on);
bool drive_is_protected(void);
bool drive_is_g64(void);                /* inserted as a .g64 */

/* Emulated drive in use (else the real serial bus is used). */
extern bool drive_enabled;

/* ---- serial bus, C64 side ----
   Run the drive up to C64 cycle clk (whole instructions: it may end a few
   cycles past it). Call before the C64 reads or writes CIA 2 port A. */
void drive_run_until(uint64_t c64_clk);
/* The C64's outputs, from CIA 2 port A pins (PRA | ~DDRA): bits 3-5 high
   pull ATN, CLK, DATA low (through the 7406). */
void drive_set_c64_port(uint8_t pa_pins);
/* Bus line levels for CIA 2 port A: bit 6 = CLK, bit 7 = DATA (1 = high). */
uint8_t drive_bus_in(void);

/* ---- the same, for any number of cores ----
   drive_threaded: core 3 runs drive_core_loop() (returns after
   drive_core_stop()); otherwise these run the drive on the calling core. */
extern bool drive_threaded;
void drive_core_loop(void);
void drive_core_stop(void);
/* CIA 2 port A written at C64 cycle clk (pins = PRA | ~DDRA). */
void drive_c64_port_write(uint64_t c64_clk, uint8_t pins);
/* Bus levels (as drive_bus_in) for a port A read at C64 cycle clk. */
uint8_t drive_c64_port_read(uint64_t c64_clk);
/* The C64 has reached cycle clk (lets the drive run on). */
void drive_c64_time(uint64_t c64_clk);
/* Set the drive's clock to C64 cycle clk (when the drive is switched on). */
void drive_set_time(uint64_t c64_clk);

uint64_t drive_c64_read_start(uint64_t c64_clk);
uint8_t drive_c64_read_end(uint64_t t);

/* ---- two drives ----
   drive-b.c builds this drive a second time as drive_b_...; drives.c joins
   them. Each has its own chips, ROMs and disk, and is a 1541 or a 1581. */
bool drives_have(int number);         /* an internal drive has this device number */
uint8_t drive_pulls(uint64_t t);
uint64_t drive_now(void);
bool drive_reached(uint64_t t, bool is81);
extern void (*drive_relax_fn)(void);

/* ---- DolphinDOS 2 ----
   Its ROM, more RAM and a parallel cable to the C64's user port, for the first
   drive as a 1541. NULL: off. Resets the drive. */
void drive_set_dolphin(const uint8_t *rom32k);
bool drive_cable(void);                 /* the cable is there now */
void drive_par_write(uint64_t clk, uint8_t what, uint8_t pins);    /* 1: port B pins, 2: PC2 pulse */
uint8_t drive_par_pins(uint64_t clk);
uint32_t drive_par_flags(uint64_t clk); /* how often FLAG2 fell so far */
/* The C64 reads $DD01 or $DD0D at cycle clk. */
uint8_t drives_par_read(uint64_t clk);
uint32_t drives_par_flags(uint64_t clk);

/* Status for the network interface and the menu. */
typedef struct {
    uint64_t cycles;          /* drive clock */
    uint16_t pc;
    uint8_t halftrack;        /* 2 = track 1 */
    bool motor, led, writing, disk;
    uint8_t tracks;          /* of the disk in it, 0: none */
} drive_status;
void drive_get_status(drive_status *s);
/* For tests: the drive's RAM (1541 2 KB, 1581 16 KB). */
const uint8_t *drive_ram(unsigned *bytes);
/* Bytes that passed the head, [0] read, [1] written, by track (1-42, 1581 1-80). */
#define DRIVE_TRACKS 84
extern uint32_t drive_track_bytes[2][DRIVE_TRACKS];

/* Everything about one drive by its number, 0 or 1 (the second). */
typedef struct {
    bool *enabled, *threaded;
    void (*init)(const uint8_t *), (*set_rom)(const uint8_t *), (*set_rom_1581)(const uint8_t *), (*set_rom_pc)(const uint8_t *), (*set_rom_hd)(const uint8_t *);
    bool (*is_1581)(void), (*is_pc)(void), (*is_hd)(void), (*is_g64)(void), (*has_disk)(void), (*disk_dirty)(void);
    void (*set_device)(int);
    int (*get_device)(void);
    void (*reset)(void);
    int (*insert)(const uint8_t *image, unsigned bytes, char *err, unsigned err_len);
    void (*eject)(void), (*set_dirty)(void);
    unsigned (*save)(bool g64, uint8_t *out, unsigned max, uint8_t *work, char *err, unsigned err_len);   /* drive_export */
    void (*get_status)(drive_status *);
    const uint8_t *(*ram)(unsigned *);
    uint32_t (*track_bytes)[DRIVE_TRACKS];
    void *sound_q;                          /* dq_buf, dq_head and dq_tail (audio_q.h) */
    volatile uint32_t *sound_head, *sound_tail;
    void (*core_loop)(void);
    void (*run_until)(uint64_t), (*port_write)(uint64_t, uint8_t), (*time)(uint64_t), (*set_time)(uint64_t);
    uint8_t (*port_read)(uint64_t), (*read_end)(uint64_t);
    uint64_t (*read_start)(uint64_t);
    bool (*wants_core)(void);
    unsigned (*lag)(void);
    /* For the monitor: memory without side effects (-1: a chip or nothing),
       RAM only for writes, and the drive's processor. */
    int (*peek)(uint16_t); bool (*poke)(uint16_t, uint8_t);
    void *cpu;                              /* its rk_cpu */
    void (*set_protect)(bool); bool (*is_protected)(void);
} drive_ops;
#define DRIVES 2
extern const drive_ops *const drive_unit[DRIVES];
bool drive2_on(void);
extern unsigned drives_lag_max[DRIVES];    /* most cycles a drive was behind the C64 */
/* The C64's side of the bus with both drives. */
void drives_port_write(uint64_t clk, uint8_t pins);
uint8_t drives_port_read(uint64_t clk);
void drives_time(uint64_t clk);
void drives_reset(uint64_t clk, uint8_t pins);
void drives_enable(int unit, bool on, uint64_t clk, uint8_t pins);

#ifdef __cplusplus
}
#endif
#endif
