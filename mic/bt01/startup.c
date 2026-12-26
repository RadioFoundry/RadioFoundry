// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the vector table and reset. The image starts at 0x08004000, after the mic's own
// 16 KB startup program (its firmware-update mode), which this firmware never touches
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include "console.h"

extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss, _estack;
int main(void);

// After the jump from the mic's startup program nothing is assumed: it may not have loaded the stack pointer from our
// first word (stock's C library sets its own, so stock doesn't care), may run on the process stack, and may have left
// its USB or a timer interrupting with the vector table still on its own handlers. So the first instructions take our
// stack, interrupts off, our vector table, every interrupt disabled and cleared; then the LED red (a sign of life before
// RAM is touched); then RAM
// Set while the RAM is being set up: a crash then blinks 16 (the stage record isn't valid yet)
__attribute__((section(".noinit"))) volatile uint32_t early_step;
#define EARLY_RAM	0xE0A1E0A1u

__attribute__((used, noreturn)) static void reset_c(void)
{
	early_step = EARLY_RAM;
	*(volatile uint32_t *)0xE000ED08u = 0x08004000u;		// VTOR: our vectors
	for (unsigned i = 0; i < 8u; i++) {
		*(volatile uint32_t *)(0xE000E180u + 4u * i) = 0xFFFFFFFFu;	// NVIC: all disabled
		*(volatile uint32_t *)(0xE000E280u + 4u * i) = 0xFFFFFFFFu;	// and nothing pending
	}
	*(volatile uint32_t *)0xE000E010u = 0;				// SysTick off
	*(volatile uint32_t *)0xE000ED04u = 1u << 25;			// SysTick pending cleared
	*(volatile uint32_t *)0x40021018u |= 1u << 4;			// GPIOC clock
	*(volatile uint32_t *)0x40011010u = 1u << 12;			// PC12 high: LED red
	*(volatile uint32_t *)0x40011004u = (*(volatile uint32_t *)0x40011004u & ~(0xFu << 16)) | (0x3u << 16);
	memcpy(&_sdata, &_sidata, (size_t)((char *)&_edata - (char *)&_sdata));
	memset(&_sbss, 0, (size_t)((char *)&_ebss - (char *)&_sbss));
	early_step = 0;
	main();
	for (;;) {
	}
}

__attribute__((naked)) void Reset_Handler(void)
{
	__asm volatile("cpsid i\n"
		       "ldr r0, =_estack\n"
		       "msr msp, r0\n"
		       "movs r1, #0\n"
		       "msr control, r1\n"	// thread mode on the main stack, privileged
		       "isb\n"
		       "mov sp, r0\n"
		       "b reset_c\n"
		       ".ltorg\n");
}

// A fault, or an interrupt nobody expects: the registers go into the RAM block that survives a reset (the next start
// prints them on the console), then power is released at once (on battery the mic turns off, and the next power-on goes
// through the startup program, so update mode is reachable). Still powered (key held, or USB): the LED blinks red and
// green fast; the watchdog resets the chip within ~2 s, or at once on a fresh press of the power key. Register-level
#define GPIOA_IDR	(*(volatile uint32_t *)0x40010808u)
#define GPIOA_BRR	(*(volatile uint32_t *)0x40010814u)
#define GPIOC_CRH	(*(volatile uint32_t *)0x40011004u)
#define GPIOC_BSRR	(*(volatile uint32_t *)0x40011010u)
#define GPIOC_BRR	(*(volatile uint32_t *)0x40011014u)
#define SCB(o)		(*(volatile uint32_t *)(0xE000ED00u + (o)))

__attribute__((used, noreturn)) void fault_record(uint32_t *sp)
{
	__asm volatile("cpsid i");
	uint32_t ipsr;
	__asm volatile("mrs %0, ipsr" : "=r"(ipsr));
	noinit.exc = ipsr & 0x1FFu;
	noinit.sp = (uint32_t)sp;
	// The stacked frame only if it lies in RAM (a stack overflow leaves the SP outside it)
	if ((uint32_t)sp >= 0x20000000u && (uint32_t)sp <= 0x2000C000u - 32u && ((uint32_t)sp & 3u) == 0u) {
		noinit.lr = sp[5];
		noinit.pc = sp[6];
		noinit.psr = sp[7];
	} else {
		noinit.lr = noinit.pc = noinit.psr = 0;
	}
	noinit.cfsr = SCB(0x28);
	noinit.hfsr = SCB(0x2C);
	noinit.mmfar = SCB(0x34);
	noinit.bfar = SCB(0x38);
	noinit.fmagic = FAULT_MAGIC;
	*(volatile uint32_t *)0x40021018u |= (1u << 2) | (1u << 4);	// GPIOA, GPIOC clocks
	GPIOA_BRR = 1u << 15;						// power latch off
	GPIOC_CRH = (GPIOC_CRH & ~(0xFu << 16)) | (0x3u << 16);	// PC12 output
	// A blink code (no USB or screen needed): (stage + 1) slow red blinks, a pause, then repeated. The stage is the
	// start-up step that was running (console.h: 1 = before the watchdog, 2 = clock, 3 = power latch, 4 = SysTick,
	// 5 = pins, 6 = screen, 7 = UI, 8 = radio link, 9 = USB, 10 = main loop, more = running). The watchdog is kept
	// fed so the code repeats until a fresh press of the power key restarts the mic
	// The clock back to the internal 8 MHz first, so the blinks have the same speed whatever ran before (the startup
	// program's clock or ours): about 0.4 s on, 0.4 s off
	*(volatile uint32_t *)0x40021000u |= 1u;				// HSI on
	for (volatile uint32_t d = 0; d < 20000u && !(*(volatile uint32_t *)0x40021000u & 2u); d++) {
	}
	*(volatile uint32_t *)0x40021004u &= ~3u;				// system clock: HSI
	for (volatile uint32_t d = 0; d < 1000u && (*(volatile uint32_t *)0x40021004u & 0xCu); d++) {
	}
	uint32_t unit = 8000000u / 40u;
	// 16 = while the RAM was being set up, 17 = the stage record not valid, else stage + 1 (1-15)
	uint32_t count = early_step == EARLY_RAM ? 16u : noinit.magic != NOINIT_MAGIC || noinit.stage >= 15u ? 17u :
			 noinit.stage + 1u;
	bool armed = (GPIOA_IDR & 1u) == 0u;
	for (;;) {
		for (uint32_t n = 0; n < 2u * count + 6u; n++) {
			if (n < 2u * count && (n & 1u) == 0u) {
				GPIOC_BSRR = 1u << 12;		// red
			} else {
				GPIOC_CRH = (GPIOC_CRH & ~(0xFu << 16)) | (0x4u << 16);	// PC12 floating: LED off
			}
			if (n < 2u * count && (n & 1u) == 0u) {
				GPIOC_CRH = (GPIOC_CRH & ~(0xFu << 16)) | (0x3u << 16);
			}
			for (volatile uint32_t d = 0; d < unit; d++) {
				*(volatile uint32_t *)0x40003000u = 0xAAAAu;	// watchdog fed
				bool key = (GPIOA_IDR & 1u) != 0u;
				if (!key) {
					armed = true;
				} else if (armed) {
					SCB(0x0C) = 0x05FA0004u;	// reset
				}
			}
		}
	}
}

// The stack the exception frame went to (main or process), then the C part
__attribute__((naked)) static void Fault_Handler(void)
{
	__asm volatile("tst lr, #4\n"
		       "ite eq\n"
		       "mrseq r0, msp\n"
		       "mrsne r0, psp\n"
		       "b fault_record\n");
}
#define Default_Handler Fault_Handler

void SysTick_Handler(void);
void TMR2_IRQHandler(void);
void USART1_IRQHandler(void);
void USART2_IRQHandler(void);
void USB_IRQHandler(void);

#define IRQS 80
__attribute__((section(".isr_vector"), used))
static void (*const vectors[16 + IRQS])(void) = {
	[0] = (void (*)(void))&_estack,
	[1] = Reset_Handler,
	[2] = Default_Handler,		// NMI
	[3] = Fault_Handler,		// HardFault
	[4] = Fault_Handler,
	[5] = Fault_Handler,
	[6] = Fault_Handler,
	[11] = Default_Handler,		// SVC
	[14] = Default_Handler,		// PendSV
	[15] = SysTick_Handler,
	[16 + 20] = USB_IRQHandler,		// USB low priority
	[16 + 28] = TMR2_IRQHandler,
	[16 + 37] = USART1_IRQHandler,
	[16 + 38] = USART2_IRQHandler,
};
