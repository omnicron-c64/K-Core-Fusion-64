/* SPDX-License-Identifier: GPL-2.0-or-later
 * USB keyboard and mouse as the C64's keyboard, control ports and a 1351.
 * Reports come in on core 0 (interrupts); the emulation (core 2) applies
 * them when it reads CIA 1's ports and the SID's POT registers. */
#ifndef RK_USBINPUT_H
#define RK_USBINPUT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* ---- from the USB drivers ---- */
#define USBIN_KEYBOARDS 4
/* Boot protocol report: modifier bits and up to six key usages. */
void usbin_key_report(unsigned dev, uint8_t mods, const uint8_t keys[6]);
/* buttons: bit 0 left, 1 right, 2 middle; dx, dy: right and down. */
void usbin_mouse_report(unsigned buttons, int dx, int dy, int wheel);
void usbin_mouse_present(int on);
void usbin_release_all(void);              /* unplugged, or reports will stop for a while */

/* ---- from the REST API ---- */
/* What it holds down, beside the USB devices: keys as in usbin_matrix(), joy
   1 = pressed: up, down, left, right, fire, second and third button. */
void usbin_api_hold(uint64_t keys, unsigned joy1, unsigned joy2);
void usbin_api_restore(void);

/* ---- settings ---- */
void usbin_set_mouse(int port);            /* 0 off, 1, 2 */
void usbin_set_mouse_speed(int s);         /* 0 slow ... 3 very fast */
void usbin_set_keypad(int port);           /* number pad: 0 digits, 1, 2 joystick there */

/* ---- for the menu (core 0) ---- */
uint64_t usbin_matrix(void);               /* byte n: column n (PA n), bits PB, 1 = pressed */
unsigned usbin_joy(int port);              /* 1 = pressed: up, down, left, right, fire */
unsigned usbin_mouse_buttons(void);
int usbin_take_wheel(void);                /* +1 up, -1 down, one step at a time */
enum { USBIN_MENU = 1, USBIN_FREEZE = 2 };
unsigned usbin_take_events(unsigned which);
int usbin_caps(void);                      /* SHIFT LOCK is down (for the LED) */
struct usbin_stats { unsigned key_reports, mouse_reports; };
extern struct usbin_stats usbin_stats;

/* ---- for the emulation (core 2) ---- */
extern uint8_t usbin_active;               /* 0: nothing below needs calling */
/* What the pins of CIA 1 port A (reg 0) or B (reg 1) read, from the real
   chip's value v. pa, pb: levels the C64 drives on the lines. */
uint8_t usbin_cia1(int reg, uint8_t v, uint8_t pa, uint8_t pb, uint64_t clk);
/* $D419 (0) / $D41A (1); pa as above. */
uint8_t usbin_pot(int which, uint8_t v, uint8_t pa, uint64_t clk);
int usbin_restore(uint64_t clk);           /* RESTORE pulls /NMI low */
void usbin_reset(void);
#ifdef __cplusplus
}
#endif
#endif
