# RAD Kawari machine kernel. Circle Step44.3, AArch64 Cortex-A53.
# Circle runs single-core on core 0 (network, USB, SD, HDMI). Core 2 is
# started by hand (core1.S) and runs the emulation; with MC=1 (default)
# core 1 draws the VIC-II pixels, with MC=0 core 2 draws them itself.
MC ?= 1
CIRCLEHOME ?= ../../.deps/circle8
# Without this, interrupts damage the vector registers (tools/build_machine.sh sets it).
ifeq ($(shell grep -c SAVE_VFP_REGS_ON_IRQ $(CIRCLEHOME)/Config.mk),0)
$(error Circle is built without SAVE_VFP_REGS_ON_IRQ: run tools/build_machine.sh)
endif
# Without this, USB keyboards and mice are refused.
ifneq ($(shell grep -c '^.define NO_USB_SOF_INTR' $(CIRCLEHOME)/include/circle/sysconfig.h),0)
$(error Circle is built without USE_USB_SOF_INTR: run tools/build_machine.sh)
endif
ifeq ($(shell grep -c circle-usb-cancel $(CIRCLEHOME)/lib/usb/dwhcidevice.cpp),0)
$(error Circle lacks the USB removal fix: run tools/build_machine.sh)
endif
ifeq ($(shell grep -c usbpoll $(CIRCLEHOME)/lib/usb/usbhiddevice.cpp),0)
$(error Circle lacks the USB polling fix: run tools/build_machine.sh)
endif
AARCH = 64
RASPPI = 3
STDLIB_SUPPORT = 1
OPTIMIZE = -O3
GC_SECTIONS = 1
# SHARE=1: kernel8-share.img, without ROMs or a network key: the one that may
# be given to others (check it with tools/check_share.py). SHARE=test: the
# same with the developer's own key, for tests over the LAN.
SHARE ?= 0
ifeq ($(SHARE),1)
TARGET = kernel8-share
KERNEL_OBJ = kernel-share.o
else ifeq ($(SHARE),test)
TARGET = kernel8-sharetest
KERNEL_OBJ = kernel-sharetest.o
else
TARGET = kernel8-machine
KERNEL_OBJ = kernel.o
endif
ROMS_DIR ?= ../../build/machine
# FatFs with six drives, generated from Circle's copy.
FATFS = ../../build/fatfs
$(shell sh ./fatfs.sh $(CIRCLEHOME) $(FATFS))
FATFS_OBJS = $(addprefix $(FATFS)/fatfs/,ff.o ffsystem.o ffunicode.o)
# USB stick driver that does not wait, generated from Circle's.
USBMASS = ../../build/usbmass
$(shell sh ./usbmass.sh $(CIRCLEHOME) $(USBMASS))
# Web server that drops silent clients, generated from Circle's.
HTTPD = ../../build/httpd
$(shell sh ./httpd.sh $(CIRCLEHOME) $(HTTPD))
INCLUDE += -I $(HTTPD) -I $(FATFS) -I . -I .. -I ../../include -I ../../baremetal -I $(ROMS_DIR)

# hot-unity.c includes c64.c, cpu.c, vicii-cycle.c, vicii-fetch.c,
# vicii-coproc.c, vicii-mem.c and
# (MC=1) rk-draw-mc.c as one unit; UNITY=0 builds them separately.
UNITY ?= 1
ifeq ($(UNITY),1)
HOT_OBJS = hot-unity.o
else
HOT_OBJS = c64.o cpu.o vicii-cycle.o vicii-fetch.o vicii-coproc.o vicii-mem.o
endif
MACHINE_OBJS = $(HOT_OBJS) kawari-machine.o kawari-palette.o vicii-chip-model.o \
	vicii-draw-cycle.o vicii-irq.o vicii-lightpen.o vicii-phi1.o \
	ciacore.o ciatimer.o alarm.o rk-cia.o drive.o drive-b.o drives.o uci.o modem.o websearch.o ftp.o asm6502.o netaddr.o nettime.o printer.o xsid.o sidfile.o songlen.o modplay.o medplay.o tape.o romcheck.o
ifeq ($(MC),1)
ifneq ($(UNITY),1)
MACHINE_OBJS += rk-draw-mc.o
endif
MC_OBJS = shadow-draw.o
MC_DEF = -DRK_MC
endif
# rad_io.o right before the kernel: see RK_BUS_CODE in rad_io.h.
OBJS = rad_io.o $(KERNEL_OBJ) ucemenu.o cfgfile.o restapi.o usbinput.o audio.o resid-unity.o gpio_defs.o lowlevel_arm64.o $(MACHINE_OBJS) $(MC_OBJS) core1.o web.o diskio.o filetree.o usbwatch.o bootlog.o ucinet.o ftpclient.o ftphost.o ftpserver.o ftpdhost.o stream.o $(USBMASS)/usbmassdevice.o $(HTTPD)/httpdaemon.o $(FATFS_OBJS)
LIBS = $(CIRCLEHOME)/addon/SDCard/libsdcard.a \
       $(CIRCLEHOME)/lib/usb/libusb.a $(CIRCLEHOME)/lib/input/libinput.a \
       $(CIRCLEHOME)/lib/fs/libfs.a $(CIRCLEHOME)/lib/net/libnet.a \
       $(CIRCLEHOME)/lib/sched/libsched.a $(CIRCLEHOME)/lib/libcircle.a

vpath %.c .. ../kawari ../cia ../drive ../../src
vpath %.cpp rad ..

all: $(TARGET).img

include $(CIRCLEHOME)/Rules.mk

# The web page, built in as it is.
web.o: web.S web/index.html

# The VICE-derived C sources see the compat headers; the kernel does not.
MACHINE_CFLAGS = -I ../kawari -I ../cia -I ../compat -DRK_CIA -include ../compat/rk_baremetal.h -w $(MC_DEF)
$(MACHINE_OBJS) $(MACHINE_OBJS:.o=.d): CFLAGS += $(MACHINE_CFLAGS)
$(KERNEL_OBJ) $(KERNEL_OBJ:.o=.d): CPPFLAGS += -std=c++17 -I ../kawari $(MC_DEF)
# RadSound refills Circle's HDMI sound blocks itself (GetNextChunk is private).
$(KERNEL_OBJ) $(KERNEL_OBJ:.o=.d): CPPFLAGS += -fno-access-control
# From 2.84 on a kernel may be up to 2 MB for a RAM boot (older ones take 1 MB).
$(KERNEL_OBJ) $(KERNEL_OBJ:.o=.d): CPPFLAGS += -DRK_BOOT_MAX=2097152
# The menu runs with the C64 paused: small instead of fast.
ucemenu.o ucemenu.d restapi.o restapi.d ftpclient.o ftpclient.d ftpserver.o ftpserver.d: CPPFLAGS += -Os
# ucinet.cpp sets the receive window of Circle's connections.
ucinet.o ucinet.d: CPPFLAGS += -fno-access-control -std=c++17
ftpclient.o ftpclient.d ftphost.o ftphost.d ftpserver.o ftpserver.d ftpdhost.o ftpdhost.d: CPPFLAGS += -std=c++17
resid-unity.o resid-unity.d audio.o audio.d: CPPFLAGS += -DRESID_NO_DEBUG_OUTPUT -DVERSION='"1.0"' -I ../resid -w

# Core 1's copy of the drawing code, working on the shadow VIC-II state.
SHADOW_DEFS = -Dvicii=rk_vd -DRK_DRAW_SHADOW -Dvicii_draw_cycle=rk_shadow_draw_cycle \
	-Dvicii_draw_cycle_init=rk_shadow_draw_cycle_init -Dvicii_monitor_colreg_store=rk_shadow_colreg_store $(SHADOW_EXTRA)
# Its variables are written for every pixel by core 1: keep them in one
# block on their own cache lines (-fno-data-sections, 128-byte aligned), so
# that core 2's variables never share a line with them (false sharing made
# core 1 refetch a line from core 2 for nearly every pixel).
shadow-draw.o: ../kawari/vicii-draw-cycle.c
	@echo "  CC    $@"
	@$(CC) $(CFLAGS) $(MACHINE_CFLAGS) $(SHADOW_DEFS) -fno-data-sections -std=gnu11 -c -o $@ $<
	@$(PREFIX)objcopy --set-section-alignment .bss=128 --set-section-alignment .data=128 $@
shadow-draw.d:
	@touch $@
$(KERNEL_OBJ) $(KERNEL_OBJ:.o=.d) rad_io.o rad_io.d gpio_defs.o gpio_defs.d: CPPFLAGS += -I rad

-include $(DEPS)
