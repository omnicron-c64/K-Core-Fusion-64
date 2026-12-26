# The start stub named in config.txt, unchanged from RAD v0.14 ("ARM STUB").
PREFIX ?= aarch64-none-elf-
rad-prefetch.bin: rad-prefetch.S
	$(PREFIX)gcc -mcpu=cortex-a53 -c rad-prefetch.S -o rad-prefetch.o
	$(PREFIX)ld -o rad-prefetch.elf rad-prefetch.o
	$(PREFIX)objcopy rad-prefetch.elf -O binary rad-prefetch.bin
	rm -f rad-prefetch.o rad-prefetch.elf
