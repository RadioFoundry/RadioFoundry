// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The crash log on a Cortex-M part (hal_crash.h, docs/spec/crash-log.md 2.4): the fault entry, the hang check, the task
// snapshot, the restart and, unless the platform has its own, the store. The exception frame is the same from the M3
// to the M33; only the kernel port's saved context differs (CTX_* below).
//
// A platform that uses this file:
// - adds platform/cortexm to PLATFORM_DIRS (platform.mk); every .c here is built, the clock (dwt_time.c) included, so
//   the platform has no time.c of its own
// - supplies hal_crash_reset_flags from its reset flags register
// - has its image start in flash at 0x08000000 or above, and its linker script defines _etext (the end of the code)
// - either reserves the .kept section at the top of the image's SRAM (KEPT_BYTES, the platform's common.ld) for the
//   store below, or defines CRASH_CM_OWN_STORE in platform.h and supplies hal_crash_store, hal_crash_boot and
//   hal_crash_ram_addr itself (a backup SRAM, a second RAM block)
// - defines no HardFault, MemManage, BusFault, UsageFault or NMI handler of its own
#include "config.h"

#if CONFIG_CRASH_LOG
#include <stddef.h>
#include <string.h>
#include "platform.h"
#include "board.h"
#include "crash/crash.h"
#include "cm_yield.h"
#include "../cortexm/stack_guard.h"

#define FAULT_STACK_WORDS	256
#define FAULT_STACK_BYTES	1024		// the same, for the entry's assembly
#define STR_(x)			#x
#define STR(x)			STR_(x)
#define FRAME_FPU_BIT		0x10u		// EXC_RETURN bit 4 clear: the frame has the FPU registers too
#define XPSR_ALIGN_BIT		0x200u		// stacked xPSR bit 9: the CPU padded the frame by a word
#define FLASH_BASE_ADDR		0x08000000u	// the code's lowest address on every part here
#define SRAM_BASE_ADDR		0x20000000u

// What the kernel port's PendSV handler saved below the CPU's frame, low to high, in words: the M33 port puts PSPLIM
// and EXC_RETURN under r4-r11, the M4F port EXC_RETURN over them. s16-s31 follow if the task used the FPU
#if defined(__ARM_ARCH_8M_MAIN__)
#define CTX_EXC_RETURN		1u
#define CTX_WORDS		10u
#else
#define CTX_EXC_RETURN		8u
#define CTX_WORDS		9u
#endif

extern uint32_t _etext[];			// the linker script: the end of the code

uint32_t cm_fault_stack[FAULT_STACK_WORDS] __attribute__((used, aligned(8)));	// only the entry's assembly uses it
_Static_assert(sizeof cm_fault_stack == FAULT_STACK_BYTES, "the entry's stack top");

#ifndef CRASH_CM_OWN_STORE
// A part without backup SRAM a reset keeps: the record lives at the top of the image's SRAM, in the .kept section,
// which the start-up neither copies nor clears and the main stack starts below. Whether the vendor bootloader, which
// runs before the application, leaves those bytes alone is unverified: the record's CRC and the restart cause's magic
// make a store it overwrote read as no record and a power-on. The record first, then the restart cause's words at the
// very top: if something before the application does use the top of SRAM (a stack coming down from it), the words go
// first and the next start reads a power-on, which says so
typedef struct {
	crash_record_t record;
	crash_boot_t boot;
} kept_t;

static kept_t kept __attribute__((section(".kept"), used));
_Static_assert(sizeof(kept_t) == 272, "the .kept region of each board's memory.ld (the platform's common.ld)");
_Static_assert(offsetof(kept_t, boot) == sizeof(crash_record_t), "a BL2 finds the words there (BOOT_KEPT)");

crash_record_t *hal_crash_store(void)
{
	return &kept.record;	// plain SRAM: nothing to turn on
}

crash_boot_t *hal_crash_boot(void)
{
	return &kept.boot;
}

// The image's SRAM, the kept area at its top included
bool hal_crash_ram_addr(uint32_t a)
{
	return a >= SRAM_BASE_ADDR && a < (uint32_t)(uintptr_t)(&kept + 1);
}
#endif

uint8_t hal_crash_arch(void)
{
	return CRASH_ARCH_CM4;
}

// The flash up to the end of our code: the vendor bootloader below the image is readable too, and the parts' flash
// sizes differ, so the linker's end of .text is the bound that never reads past the chip
bool hal_crash_code_addr(uint32_t a)
{
	return a >= FLASH_BASE_ADDR && a < (uint32_t)(uintptr_t)_etext;
}

// The instruction before pc ends a kernel wait (cm_yield.h)
static bool after_yield(uint32_t pc)
{
	pc &= ~1u;
	if (!hal_crash_code_addr(pc - 4u))
		return false;
	const volatile uint16_t *h = (const volatile uint16_t *)(uintptr_t)(pc - 4u);
	return cm_yield_before(h[0], h[1]);
}

uint32_t hal_crash_task_where(const void *task)
{
	// pxTopOfStack: what the PendSV handler (port.c) pushed (CTX_*), s16-s31 if the task used the FPU, then the CPU's
	// frame (r0-r3, r12, lr, pc, xPSR, with s0-s15 and FPSCR after it for the FPU)
	const uint32_t f = *(const uint32_t *)task;
	if ((f & 3u) || !hal_crash_ram_addr(f) || !hal_crash_ram_addr(f + 4u * CTX_WORDS - 1u))
		return 0;
	const uint32_t exc_return = ((const uint32_t *)(uintptr_t)f)[CTX_EXC_RETURN];
	const uint32_t hw = f + 4u * CTX_WORDS + ((exc_return & FRAME_FPU_BIT) ? 0u : 64u);
	if (!hal_crash_ram_addr(hw + 31u))
		return 0;
	const uint32_t *frame = (const uint32_t *)(uintptr_t)hw;
	const uint32_t pc = frame[6];
	if (!after_yield(pc))
		return pc & ~1u;	// an interrupt took it while ready
	const uint32_t above = hw + ((exc_return & FRAME_FPU_BIT) ? 32u : 104u) + ((frame[7] & XPSR_ALIGN_BIT) ? 4u : 0u);
	const uint32_t ret = crash_stack_return(above, CRASH_TASK_SCAN_WORDS);
	return ((ret != 0 ? ret : pc) & ~1u) | 1u;
}

void hal_crash_stack_probe(void)
{
	stack_guard_probe();
}

bool hal_crash_stack_guarded(void)
{
	return stack_guard_on();
}

// Every caller has turned the transmitter off just before (crash_commit, the soft capture), so this is the reboot's
// mark and reset without its board_rf_safe: the restart then adds no frames under a capture on the idle task's small
// stack, which an assertion in the kernel runs on (make stack-check)
void hal_crash_restart(void)
{
	__disable_irq();
	hal_crash_soft_mark();
	NVIC_SystemReset();
}

// From the entry below: frame = the pushed r0-r3, r12, lr, pc, xPSR; hi = r4-r11 as they were
void cm_fault(const uint32_t *frame, uint32_t exc_return, const uint32_t *hi) __attribute__((used, noreturn));
void cm_fault(const uint32_t *frame, uint32_t exc_return, const uint32_t *hi)
{
	board_rf_safe();	// first: the capture and the restart take a while, and the start-up may not finish
	crash_record_t r;
	memset(&r, 0, sizeof r);
	r.arch = CRASH_ARCH_CM4;
	r.kind = CRASH_KIND_FAULT;
	r.cause = __get_IPSR() & 0x1FFu;	// 3 HardFault; 4-6 when the configurable faults are enabled
	uint32_t f = (uint32_t)(uintptr_t)frame;
	if ((f & 3u) == 0 && hal_crash_ram_addr(f) && hal_crash_ram_addr(f + 31u)) {
		for (int k = 0; k < 4; k++)
			r.r[k] = frame[k];
		r.r[12] = frame[4];
		r.lr = frame[5];
		r.pc = frame[6];
		r.psr = frame[7];
		r.sp = f + ((exc_return & FRAME_FPU_BIT) ? 32u : 104u) + ((r.psr & XPSR_ALIGN_BIT) ? 4u : 0u);
		if (r.psr & 0x1FFu)
			r.flags |= CRASH_F_ISR;	// an exception number in the stacked IPSR: an interrupt handler was running
	} else {
		r.sp = f;			// the CPU couldn't push the frame there (a stacking error: see CFSR)
	}
	for (int k = 0; k < 8; k++)
		r.r[4 + k] = hi[k];
	r.r[13] = exc_return;
	r.status[0] = SCB->CFSR;
	r.status[1] = SCB->HFSR;
	r.status[2] = SCB->MMFAR;
	r.status[3] = SCB->BFAR;
	crash_commit(&r);
}

// The hang and stall checks (core/app/watchdog.c; the kind is theirs), from SysTick (dwt_time.c), which
// runs at the kernel's priority, the lowest: when it runs no other handler is active, so it interrupted a task, whose
// frame the CPU pushed on the PSP. Only that frame is kept: r4-r11 belong to the handler's callers by now, and without
// EXC_RETURN the frame's size is unknown, so sp is the frame's address and stack[] starts with the frame. The record is
// built in the fault stack, which runs nothing until a fault, rather than in 256 bytes of its own (RAM is short on
// these radios) or on the main stack, which every interrupt shares. A fault during the capture takes that stack over
// and keeps its own record
_Static_assert(sizeof(crash_record_t) <= sizeof cm_fault_stack / 2, "the hang record leaves the fault entry room");

void hal_crash_hang(uint8_t kind, uint32_t ms)
{
	crash_record_t *const r = (crash_record_t *)cm_fault_stack;	// the bottom: the entry pushes from the top
	__disable_irq();
	board_rf_safe();
	memset(r, 0, sizeof *r);
	r->arch = CRASH_ARCH_CM4;
	r->kind = kind;
	r->cause = ms;
	const uint32_t *frame = (const uint32_t *)__get_PSP();
	uint32_t f = (uint32_t)(uintptr_t)frame;
	if ((f & 3u) == 0 && hal_crash_ram_addr(f) && hal_crash_ram_addr(f + 31u)) {
		for (int k = 0; k < 4; k++)
			r->r[k] = frame[k];
		r->r[12] = frame[4];
		r->lr = frame[5];
		r->pc = frame[6];
		r->psr = frame[7];
	}
	r->sp = f;
	r->status[0] = SCB->CFSR;
	r->status[1] = SCB->HFSR;
	crash_commit(r);
}

// Every fault. Interrupts off, then the stack the frame is on (EXC_RETURN bit 2: PSP, a task), our own stack, and
// r4-r11 pushed there for the C part
__attribute__((naked, used)) void HardFault_Handler(void)
{
	__asm volatile(
		"cpsid	i\n"
		"tst	lr, #4\n"
		"ite	eq\n"
		"mrseq	r0, msp\n"
		"mrsne	r0, psp\n"
		"mov	r1, lr\n"
		"movw	r2, #:lower16:cm_fault_stack\n"
		"movt	r2, #:upper16:cm_fault_stack\n"
		"add	r2, r2, #" STR(FAULT_STACK_BYTES) "\n"
		"mov	sp, r2\n"
		"push	{r4-r11}\n"
		"mov	r2, sp\n"
		"b	cm_fault\n");
}

// Off unless SCB->SHCSR enables them (they then escalate no more): the same capture. The NMI too (the clock monitor,
// if it is ever turned on): the start-up's default handler would spin with the transmitter as it was
void NMI_Handler(void) __attribute__((alias("HardFault_Handler")));
void MemManage_Handler(void) __attribute__((alias("HardFault_Handler")));
void BusFault_Handler(void) __attribute__((alias("HardFault_Handler")));
void UsageFault_Handler(void) __attribute__((alias("HardFault_Handler")));

#endif
