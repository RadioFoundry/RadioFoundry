/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* The Cortex-M first stage's entry (boot/stage.c; boot/README.md). The radio's loader starts the image at the board's
 * APP_BASE through this vector table: the stack pointer it checks (low in SRAM: pad.py checks the signature), the reset
 * vector, and the NMI, which a platform may handle (the STM32U5's flash ECC error while the stage reads a page a power
 * cut left half written); without one it parks, as every other exception does. */
	.syntax	unified
	.thumb
	.section .vectors, "a"
	.align	2
	.global	boot_vectors
boot_vectors:
	.long	_boot_sp
	.long	boot_reset
	.long	boot_nmi
	.rept	13
	.long	boot_park
	.endr

	.weak	boot_nmi
	.thumb_set boot_nmi, boot_park

	.text
	.thumb_func
	.global	boot_park
boot_park:
	b	boot_park

	.thumb_func
	.global	boot_reset
boot_reset:
	@ The loader jumps here with its interrupts maybe still live: none may reach this short table
	cpsid	i
	ldr	r1, =0xE000E010		@ SysTick CTRL
	movs	r0, #0
	str	r0, [r1]
	ldr	r1, =0xE000E180		@ NVIC ICER0, then ICPR0 0x100 above
	mvn	r0, #0
	movs	r2, #16
1:	str	r0, [r1]
	str	r0, [r1, #0x100]
	adds	r1, r1, #4
	subs	r2, r2, #1
	bne	1b
	dsb
	isb
	ldr	r0, =_boot_sp
	mov	sp, r0
	bl	boot_main
	b	boot_park
