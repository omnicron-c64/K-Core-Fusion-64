/* SPDX-License-Identifier: GPL-3.0-or-later
 * RAD Kawari: start and park core 1 (drawing) or core 2 (emulation) without Circle's multi-core support,
 * so the single-core LAN RAM boot keeps working.
 *
 * Start: core 0 fills rk_core1_ctx (stack, vectors and its own MMU
 * registers), writes rk_core1_entry to the boot stub's spin slot 0xe0 and
 * sends an event. Core 1 arrives here at EL2 (first wake, from the boot stub)
 * or EL1 (after an earlier park), drops to EL1, takes core 0's page tables
 * with caches on, and runs rk_core1_main.
 *
 * Park (before a RAM boot): rk_core1_main returns with the data cache
 * cleaned and off; core 1 turns the MMU off, clears its spin slot and
 * re-enters the boot stub's spin loop at 0x6c, where the next kernel can
 * wake it the same way.
 */
	.section .text
	.align	3

	.globl	rk_core1_entry
rk_core1_entry:
	msr	daifset, #0xf
	adrp	x9, rk_core1_progress		/* progress marker for core 0 */
	add	x9, x9, :lo12:rk_core1_progress
	mrs	x10, mpidr_el1			/* this core's progress line: core 1 or 2 */
	and	x10, x10, #3
	sub	x10, x10, #1
	add	x9, x9, x10, lsl #6
	mrs	x0, CurrentEL
	add	x1, x0, #0x100			/* 0x104 / 0x108: arrived at EL1 / EL2 */
	str	x1, [x9]
	dsb	sy
	ubfx	x0, x0, #2, #2
	cmp	x0, #2
	b.ne	1f

	/* EL2 -> EL1 (as Circle's startup64.S) */
	mrs	x0, cnthctl_el2
	orr	x0, x0, #3
	msr	cnthctl_el2, x0
	msr	cntvoff_el2, xzr
	mrs	x0, midr_el1
	mrs	x2, mpidr_el1
	msr	vpidr_el2, x0
	msr	vmpidr_el2, x2
	mov	x0, #0x33ff			/* no coprocessor traps to EL2 */
	msr	cptr_el2, x0
	msr	hstr_el2, xzr
	mov	x0, #(1 << 31)			/* HCR_EL2.RW: EL1 is AArch64 */
	msr	hcr_el2, x0
	mov	x0, #0x0800
	movk	x0, #0x30d0, lsl #16		/* SCTLR_EL1 reset value, MMU off */
	msr	sctlr_el1, x0
	mov	x0, #0x3c5			/* EL1h, DAIF masked */
	msr	spsr_el2, x0
	adr	x0, 1f
	msr	elr_el2, x0
	eret

1:	msr	daifset, #0xf
	adrp	x9, rk_core1_progress
	add	x9, x9, :lo12:rk_core1_progress
	mrs	x10, mpidr_el1			/* this core's progress line: core 1 or 2 */
	and	x10, x10, #3
	sub	x10, x10, #1
	add	x9, x9, x10, lsl #6
	mov	x1, #0x201			/* running at EL1, MMU off */
	str	x1, [x9]
	dsb	sy
	adrp	x1, rk_core1_ctx
	add	x1, x1, :lo12:rk_core1_ctx
	add	x1, x1, x10, lsl #6		/* core 2: second half of the table */
	ldr	x0, [x1, #0]			/* stack top */
	mov	sp, x0
	ldr	x0, [x1, #8]
	msr	vbar_el1, x0
	mov	x0, #(3 << 20)			/* FP/NEON on */
	msr	cpacr_el1, x0
	ldr	x0, [x1, #16]
	msr	mair_el1, x0
	ldr	x0, [x1, #24]
	msr	tcr_el1, x0
	ldr	x0, [x1, #32]
	msr	ttbr0_el1, x0
	isb
	tlbi	vmalle1
	dsb	sy
	isb
	ic	iallu
	dsb	sy
	isb
	ldr	x0, [x1, #40]			/* core 0's SCTLR_EL1: MMU and caches on */
	msr	sctlr_el1, x0
	isb
	mrs	x1, sctlr_el1			/* low bits = SCTLR M, A, C: 0x305 = MMU and D-cache on */
	and	x1, x1, #7
	orr	x1, x1, #0x300
	str	x1, [x9]
	dc	civac, x9
	dsb	sy

	mrs	x0, mpidr_el1
	and	x0, x0, #3
	cmp	x0, #2
	b.eq	4f
	cmp	x0, #3
	b.eq	6f
	bl	rk_core1_main
	b	5f
4:	bl	rk_core2_main
	b	5f
6:	bl	rk_core3_main			/* core 3: the emulated 1541 */
5:

	/* Park. Data cache off first, then clean and invalidate L1 by
	   set/way using registers only (no memory access in between). */
	mrs	x0, sctlr_el1
	bic	x0, x0, #(1 << 2)		/* C */
	msr	sctlr_el1, x0
	isb
	msr	csselr_el1, xzr			/* level 1 data cache */
	isb
	mrs	x0, ccsidr_el1
	and	x1, x0, #7
	add	x1, x1, #4			/* log2(line bytes) */
	ubfx	x2, x0, #3, #10			/* ways - 1 */
	ubfx	x3, x0, #13, #15		/* sets - 1 */
	clz	w4, w2				/* way field shift */
	mov	x5, x2
2:	mov	x6, x3
3:	lsl	x7, x5, x4
	lsl	x8, x6, x1
	orr	x7, x7, x8
	dc	cisw, x7
	subs	x6, x6, #1
	b.ge	3b
	subs	x5, x5, #1
	b.ge	2b
	dsb	sy
	isb

	mrs	x0, sctlr_el1
	bic	x0, x0, #1			/* M */
	bic	x0, x0, #(1 << 12)		/* I */
	msr	sctlr_el1, x0
	isb
	ic	iallu
	tlbi	vmalle1
	dsb	sy
	isb
	mrs	x1, mpidr_el1
	and	x1, x1, #3
	lsl	x1, x1, #3
	add	x1, x1, #0xd8			/* spin slot: 0xe0 core 1, 0xe8 core 2 */
	str	xzr, [x1]			/* clear our spin slot */
	dsb	sy
	isb
	mov	x0, #0x6c			/* boot stub: secondary spin loop */
	br	x0

	.section .data
	.align	6
	.globl	rk_core1_progress
rk_core1_progress:
	.quad	0
	.space	56
	.globl	rk_core2_progress
rk_core2_progress:
	.quad	0
	.space	56
	.globl	rk_core3_progress
rk_core3_progress:
	.quad	0
	.space	56

/* void rk_co_switch (u64 *save, u64 *load): core 3 goes on with the other of its
 * two drives. 21 values: x19-x30, sp, d8-d15.
 */
	.section .text
	.align	4
	.globl	rk_co_switch
rk_co_switch:
	stp	x19, x20, [x0]
	stp	x21, x22, [x0, #16]
	stp	x23, x24, [x0, #32]
	stp	x25, x26, [x0, #48]
	stp	x27, x28, [x0, #64]
	stp	x29, x30, [x0, #80]
	mov	x9, sp
	str	x9, [x0, #96]
	stp	d8, d9, [x0, #104]
	stp	d10, d11, [x0, #120]
	stp	d12, d13, [x0, #136]
	stp	d14, d15, [x0, #152]
	ldp	x19, x20, [x1]
	ldp	x21, x22, [x1, #16]
	ldp	x23, x24, [x1, #32]
	ldp	x25, x26, [x1, #48]
	ldp	x27, x28, [x1, #64]
	ldp	x29, x30, [x1, #80]
	ldr	x9, [x1, #96]
	mov	sp, x9
	ldp	d8, d9, [x1, #104]
	ldp	d10, d11, [x1, #120]
	ldp	d12, d13, [x1, #136]
	ldp	d14, d15, [x1, #152]
	ret
