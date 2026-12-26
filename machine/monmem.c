/* SPDX-License-Identifier: GPL-2.0-or-later
 * Memory and registers for the machine code monitor (monmem.h); part of c64.c. */
#include "monmem.h"
#define MON_COLD __attribute__((cold, noinline))     /* c64.c is the hot path */

static int mon_drive(int space)          /* 0 or 1, or -1: not a drive that runs */
{
    const int n = space - MON_DRIVE1;
    return n >= 0 && n < DRIVES && (n ? drive2_on() : drive_enabled) ? n : -1;
}

MON_COLD uint32_t c64_mon_size(int space)
{
    switch (space) {
    case MON_KREG: return 256;
    case MON_REU: return reu_kb * 1024u;
    case MON_DRIVE1: case MON_DRIVE2: return mon_drive(space) >= 0 ? 65536 : 0;
    default: return 65536;
    }
}

MON_COLD static int mon_io_read(uint16_t a)
{
    switch ((a >> 8) & 0x0f) {
    case 0x0: case 0x1: case 0x2: case 0x3:
        return turbo_reg_at(a) ? turbo_reg_read(a) : vicii_peek(a);
    case 0x4: case 0x5: case 0x6: case 0x7:         /* write-only: what was written last */
        if ((a & 0x1f) > 0x18) return -1;
        return mon_sid[sid2_at(a) || xsid_at(a) ? a & 0x3ff : a & 0x1f];
    case 0x8: case 0x9: case 0xa: case 0xb:
        return mem_color_ram_vicii[a & 0x3ff] & 0x0f;
    case 0xc: case 0xd:
        return rk_cia_peek((a >> 8) & 1, a);
    default:
        switch (io_user_at(a)) {
        case IOU_REU: return (a & 0x1f) ? reu_io_read(a) : rec.status;
        case IOU_CART: return cart_kind == CRT_EASYFLASH && (a & 0x0f00) == 0x0f00 ? cart_io_read(a) : -1;
        default: return -1;
        }
    }
}

MON_COLD static int mon_cpu_read(uint16_t a)
{
    if (a == 0) return port_ddr;
    if (a == 1) return port_read();
    const unsigned port = port_lines() & 7, page = a >> 12;
    if (cart_mapped) {
        const uint8_t *const lo = cart_ram_on ? cart_ram : cart_roml_ptr;
        if (cart_game && !cart_exrom) {             /* Ultimax */
            if (page == 0) return mem_ram[a];
            if (page == 0xd) return mon_io_read(a);
            return page == 8 || page == 9 ? lo[a & 0x1fff] : page >= 0xe ? rk_cart_romh_ptr[a & 0x1fff] : -1;
        }
        if ((page == 8 || page == 9) && (port & 3) == 3) return lo[a & 0x1fff];
        if ((page == 0xa || page == 0xb) && cart_game) return port & 2 ? rk_cart_romh_ptr[a & 0x1fff] : mem_ram[a];
        if (page == 0xd && !(port & 4) && cart_game && !(port & 2)) return mem_ram[a];
    }
    if ((page == 0xa || page == 0xb) && (port & 3) == 3) return rom_basic[a & 0x1fff];
    if (page == 0xd && (port & 3)) return port & 4 ? mon_io_read(a) : rom_chargen[a & 0x0fff];
    if (page >= 0xe && (port & 2)) return rom_kernal[a & 0x1fff];
    return mem_ram[a];
}

MON_COLD int c64_mon_read(int space, uint32_t a)
{
    if (a >= c64_mon_size(space)) return -1;
    switch (space) {
    case MON_CPU: return mon_cpu_read((uint16_t)a);
    case MON_RAM: return mem_ram[a];
    case MON_ROM:
        switch (a >> 12) {
        case 0xa: case 0xb: return rom_basic[a & 0x1fff];
        case 0xd: return rom_chargen[a & 0x0fff];
        case 0xe: case 0xf: return rom_kernal[a & 0x1fff];
        }
        return -1;
    case MON_IO: return a >> 12 == 0xd ? mon_io_read((uint16_t)a) : -1;
    case MON_VRAM: return kawari_mon_vram((uint16_t)a);
    case MON_KREG: return kawari_mon_reg((uint8_t)a);
    case MON_REU: return c64_reu_ram()[a];
    default: return drive_unit[mon_drive(space)]->peek((uint16_t)a);
    }
}

MON_COLD bool c64_mon_plain(int space, uint32_t a)
{
    return space == MON_RAM || space == MON_ROM || space == MON_REU || space >= MON_DRIVE1
        || (space == MON_CPU && a >= 2 && a < 0x8000 && !cart_mapped);
}

MON_COLD bool c64_mon_write(int space, uint32_t a, uint8_t v)
{
    if (a >= c64_mon_size(space)) return false;
    switch (space) {
    case MON_CPU: mem_write((uint16_t)a, v); return true;
    case MON_RAM: mem_ram[a] = v; return true;
    case MON_IO: if (a >> 12 != 0xd) return false; io_write((uint16_t)a, v); return true;
    case MON_VRAM: kawari_mon_set_vram((uint16_t)a, v); return true;
    case MON_KREG: kawari_mon_set_reg((uint8_t)a, v); return true;
    case MON_REU: c64_reu_ram()[a] = v; return true;
    case MON_DRIVE1: case MON_DRIVE2: return drive_unit[mon_drive(space)]->poke((uint16_t)a, v);
    }
    return false;
}

MON_COLD void c64_mon_get_cpu(int space, c64_mon_cpu *r)
{
    const int d = mon_drive(space);
    const rk_cpu *c = d >= 0 ? drive_unit[d]->cpu : &cpu;
    r->pc = c->pc; r->a = c->a; r->x = c->x; r->y = c->y; r->sp = c->sp;
    r->p = rk_cpu_status(c); r->jammed = c->jammed;
}
MON_COLD void c64_mon_set_cpu(int space, const c64_mon_cpu *r)
{
    const int d = mon_drive(space);
    rk_cpu *c = d >= 0 ? drive_unit[d]->cpu : &cpu;
    if (c->pc != r->pc) c->jammed = false;
    c->pc = r->pc; c->a = r->a; c->x = r->x; c->y = r->y; c->sp = r->sp;
    rk_cpu_set_status(c, r->p);
    if (d < 0) { stats.pc = r->pc; stats.jammed = c->jammed; }
}
MON_COLD void c64_mon_raster(unsigned *line, unsigned *cycle) { *line = vicii.raster_line; *cycle = vicii.raster_cycle; }
