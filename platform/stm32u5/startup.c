// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32U5 start-up: the vector table and the reset handler. The image starts with the table at the board's APP_BASE,
// where the radio's bootloader jumps to it; the reset handler points VTOR at it, turns the FPU on, copies .data, clears
// .bss, runs the constructors (the boards' .preinit_array entries among them) and calls main()
#include <stdint.h>
#include "stm32u5.h"
#include "../cortexm/msp_stack.h"
#include "../cortexm/app_need.h"

extern uint32_t _sidata[], _sdata[], _edata[], _sbss[], _ebss[], _estack[], _boot_sp[], __mem_need[];
extern void __libc_init_array(void);
int main(void);
void Reset_Handler(void);
void u5_entry(void);

void Default_Handler(void);
void Default_Handler(void)
{
	for (;;) {
	}
}

// Cortex-M exceptions, then the interrupts some driver here may take. A handler nobody defines falls to
// Default_Handler, and so does every interrupt the table doesn't name. The EXTI has one interrupt a line on this part
#define WEAK_ALIAS __attribute__((weak, alias("Default_Handler")))
void NMI_Handler(void) WEAK_ALIAS;
void HardFault_Handler(void) WEAK_ALIAS;
void MemManage_Handler(void) WEAK_ALIAS;
void BusFault_Handler(void) WEAK_ALIAS;
void UsageFault_Handler(void) WEAK_ALIAS;
void SVC_Handler(void) WEAK_ALIAS;
void DebugMon_Handler(void) WEAK_ALIAS;
void PendSV_Handler(void) WEAK_ALIAS;
void SysTick_Handler(void) WEAK_ALIAS;
void EXTI0_IRQHandler(void) WEAK_ALIAS;
void EXTI1_IRQHandler(void) WEAK_ALIAS;
void EXTI2_IRQHandler(void) WEAK_ALIAS;
void EXTI3_IRQHandler(void) WEAK_ALIAS;
void EXTI4_IRQHandler(void) WEAK_ALIAS;
void EXTI5_IRQHandler(void) WEAK_ALIAS;
void EXTI6_IRQHandler(void) WEAK_ALIAS;
void EXTI7_IRQHandler(void) WEAK_ALIAS;
void EXTI8_IRQHandler(void) WEAK_ALIAS;
void EXTI9_IRQHandler(void) WEAK_ALIAS;
void EXTI10_IRQHandler(void) WEAK_ALIAS;
void EXTI11_IRQHandler(void) WEAK_ALIAS;
void EXTI12_IRQHandler(void) WEAK_ALIAS;
void EXTI13_IRQHandler(void) WEAK_ALIAS;
void EXTI14_IRQHandler(void) WEAK_ALIAS;
void EXTI15_IRQHandler(void) WEAK_ALIAS;
void GPDMA1_Channel0_IRQHandler(void) WEAK_ALIAS;
void GPDMA1_Channel1_IRQHandler(void) WEAK_ALIAS;
void GPDMA1_Channel10_IRQHandler(void) WEAK_ALIAS;
void GPDMA1_Channel12_IRQHandler(void) WEAK_ALIAS;
void GPDMA1_Channel14_IRQHandler(void) WEAK_ALIAS;
void ADC1_IRQHandler(void) WEAK_ALIAS;
void TIM2_IRQHandler(void) WEAK_ALIAS;
void TIM3_IRQHandler(void) WEAK_ALIAS;
void TIM4_IRQHandler(void) WEAK_ALIAS;
void TIM5_IRQHandler(void) WEAK_ALIAS;
void TIM6_IRQHandler(void) WEAK_ALIAS;
void TIM7_IRQHandler(void) WEAK_ALIAS;
void SPI1_IRQHandler(void) WEAK_ALIAS;
void SPI2_IRQHandler(void) WEAK_ALIAS;
void USART1_IRQHandler(void) WEAK_ALIAS;
void USART2_IRQHandler(void) WEAK_ALIAS;
void USART3_IRQHandler(void) WEAK_ALIAS;
void UART4_IRQHandler(void) WEAK_ALIAS;
void UART5_IRQHandler(void) WEAK_ALIAS;
void OTG_FS_IRQHandler(void) WEAK_ALIAS;

typedef void (*vector_t)(void);

#define IRQ(n)	[16 + (n)]

// Every entry Default_Handler first, then the named ones over it: GCC's range initializer, whose later entries
// replace earlier ones on purpose. VTOR needs the table aligned to its size rounded up to a power of two (142 entries:
// 1 KB); the image's start is aligned far more than that
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
__attribute__((section(".isr_vector"), used)) const vector_t u5_vectors[16 + U5_IRQ_COUNT] = {
	[2 ... 16 + U5_IRQ_COUNT - 1] = Default_Handler,
	[0] = (vector_t)(uintptr_t)_boot_sp,
	[1] = u5_entry,
	[2] = NMI_Handler,
	[3] = HardFault_Handler,
	[4] = MemManage_Handler,
	[5] = BusFault_Handler,
	[6] = UsageFault_Handler,
	[APP_VEC_MARK] = (vector_t)(uintptr_t)APP_MARK,	// reserved: for the first stage (app_need.h)
	[APP_VEC_NEED] = (vector_t)(uintptr_t)__mem_need,
	[9] = 0, [10] = 0,
	[11] = SVC_Handler,
	[12] = DebugMon_Handler,
	[13] = 0,
	[14] = PendSV_Handler,
	[15] = SysTick_Handler,
	IRQ(EXTI0_IRQn) = EXTI0_IRQHandler,
	IRQ(EXTI1_IRQn) = EXTI1_IRQHandler,
	IRQ(EXTI2_IRQn) = EXTI2_IRQHandler,
	IRQ(EXTI3_IRQn) = EXTI3_IRQHandler,
	IRQ(EXTI4_IRQn) = EXTI4_IRQHandler,
	IRQ(EXTI5_IRQn) = EXTI5_IRQHandler,
	IRQ(EXTI6_IRQn) = EXTI6_IRQHandler,
	IRQ(EXTI7_IRQn) = EXTI7_IRQHandler,
	IRQ(EXTI8_IRQn) = EXTI8_IRQHandler,
	IRQ(EXTI9_IRQn) = EXTI9_IRQHandler,
	IRQ(EXTI10_IRQn) = EXTI10_IRQHandler,
	IRQ(EXTI11_IRQn) = EXTI11_IRQHandler,
	IRQ(EXTI12_IRQn) = EXTI12_IRQHandler,
	IRQ(EXTI13_IRQn) = EXTI13_IRQHandler,
	IRQ(EXTI14_IRQn) = EXTI14_IRQHandler,
	IRQ(EXTI15_IRQn) = EXTI15_IRQHandler,
	IRQ(GPDMA1_Channel0_IRQn) = GPDMA1_Channel0_IRQHandler,
	IRQ(GPDMA1_Channel1_IRQn) = GPDMA1_Channel1_IRQHandler,
	IRQ(GPDMA1_Channel10_IRQn) = GPDMA1_Channel10_IRQHandler,
	IRQ(GPDMA1_Channel12_IRQn) = GPDMA1_Channel12_IRQHandler,
	IRQ(GPDMA1_Channel14_IRQn) = GPDMA1_Channel14_IRQHandler,
	IRQ(ADC1_IRQn) = ADC1_IRQHandler,
	IRQ(TIM2_IRQn) = TIM2_IRQHandler,
	IRQ(TIM3_IRQn) = TIM3_IRQHandler,
	IRQ(TIM4_IRQn) = TIM4_IRQHandler,
	IRQ(TIM5_IRQn) = TIM5_IRQHandler,
	IRQ(TIM6_IRQn) = TIM6_IRQHandler,
	IRQ(TIM7_IRQn) = TIM7_IRQHandler,
	IRQ(SPI1_IRQn) = SPI1_IRQHandler,
	IRQ(SPI2_IRQn) = SPI2_IRQHandler,
	IRQ(USART1_IRQn) = USART1_IRQHandler,
	IRQ(USART2_IRQn) = USART2_IRQHandler,
	IRQ(USART3_IRQn) = USART3_IRQHandler,
	IRQ(UART4_IRQn) = UART4_IRQHandler,
	IRQ(UART5_IRQn) = UART5_IRQHandler,
	IRQ(OTG_FS_IRQn) = OTG_FS_IRQHandler,
};
#pragma GCC diagnostic pop

// The main stack's top (common.ld), set again before any C code pushes: a bootloader may jump here without loading
// the table's stack pointer
__attribute__((naked, noreturn)) void u5_entry(void)
{
	__asm volatile("ldr r0, =_estack\n\tmsr msp, r0\n\tb Reset_Handler\n\t.ltorg");
}

__attribute__((noreturn, used)) void Reset_Handler(void)	// used: only u5_entry's asm names it
{
	// The bootloader jumps here with its own vector table and maybe its interrupts still set up
	__disable_irq();
	SysTick->CTRL = 0;
	for (uint32_t i = 0; i < (U5_IRQ_COUNT + 31u) / 32u; i++) {
		NVIC->ICER[i] = 0xFFFFFFFFu;
		NVIC->ICPR[i] = 0xFFFFFFFFu;
	}
	SCB->VTOR = (uint32_t)u5_vectors;
	SCB->CPACR |= (3u << 20) | (3u << 22);	// CP10 and CP11: the FPU, before any code that may use it
	// The main stack's limit stays 0 (none): the interrupt handlers' stack has its canary (../cortexm/msp_stack.h)
	__DSB();
	__ISB();

	for (uint32_t *s = _sidata, *d = _sdata; d < _edata;) {
		*d++ = *s++;
	}
	for (uint32_t *d = _sbss; d < _ebss;) {
		*d++ = 0;
	}
	msp_stack_fill();	// the interrupt handlers' stack, before anything else uses it deeply
	__libc_init_array();
	__enable_irq();	// PRIMASK as after a reset: the RTOS masks by BASEPRI
	(void)main();
	for (;;) {
	}
}
