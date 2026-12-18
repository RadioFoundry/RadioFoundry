// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: clocks, pins, timers, UARTs, ADC, DAC (register level, no vendor library)
#include "hw.h"
#include "nr.h"
#include "console.h"
#include "dlink.h"

volatile uint32_t ms_now;
uint32_t hclk_hz = 8000000u;
static uint32_t apb1_hz = 8000000u, apb2_hz = 8000000u;

#define CRM_CTRL	REG32(0x40021000u)
#define CRM_CFG		REG32(0x40021004u)
#define CRM_CLKINT	REG32(0x40021008u)
#define CRM_APB2EN	REG32(0x40021018u)
#define CRM_APB1EN	REG32(0x4002101Cu)
#define CRM_MISC2	REG32(0x40021054u)
#define AFIO_MAPR	REG32(0x40010004u)
#define IWDG_KR		REG32(0x40003000u)
#define IWDG_PR		REG32(0x40003004u)
#define IWDG_RLR	REG32(0x40003008u)
#define IWDG_SR		REG32(0x4000300Cu)
#define DAC_CR		REG32(0x40007400u)
#define DAC_DHR12R2	REG32(0x40007414u)
#define DAC_DHR12R1	REG32(0x40007408u)

volatile bool test_tone;	// the bench tone plays (audiotest.c): the speaker amp held on
#define ADC1_SR		REG32(0x40012400u)
#define ADC1_CR2	REG32(0x40012408u)
#define ADC1_SMPR2	REG32(0x40012410u)
#define ADC1_SQR1	REG32(0x4001242Cu)
#define ADC1_SQR3	REG32(0x40012434u)
#define ADC1_DR		REG32(0x4001244Cu)
#define SYST_CSR	REG32(0xE000E010u)
#define SYST_RVR	REG32(0xE000E014u)
#define SYST_CVR	REG32(0xE000E018u)
#define NVIC_ISER(n)	REG32(0xE000E100u + 4u * (n))
#define NVIC_ICER(n)	REG32(0xE000E180u + 4u * (n))
#define NVIC_ICPR(n)	REG32(0xE000E280u + 4u * (n))
#define SCB_VTOR	REG32(0xE000ED08u)
#define SCB_AIRCR	REG32(0xE000ED0Cu)

typedef struct {
	volatile uint32_t SR, DR, BRR, CR1, CR2, CR3, GTPR;
} usart_t;
#define USART1	((usart_t *)0x40013800u)
#define USART2	((usart_t *)0x40004400u)
#define IRQ_USART1	37u
#define IRQ_USART2	38u

void pin_mode(gpio_t *g, unsigned pin, unsigned mode)
{
	volatile uint32_t *r = pin < 8u ? &g->CRL : &g->CRH;
	unsigned s = (pin & 7u) * 4u;
	*r = (*r & ~(0xFu << s)) | (mode << s);
}

// Back to the internal 8 MHz first (the startup program may have left the PLL running), then the 12 MHz crystal times
// 10 = 120 MHz, both buses 60 MHz, the ADC 15 MHz. Without the crystal or the PLL it stays at 8 MHz on the internal
// clock: slower, still working
static void clock_init(void)
{
	// Every wait is bounded: a part that never answers leaves the clock as it is rather than hanging with the power
	// latch held
	CRM_CTRL |= 1u;					// HSI on
	for (uint32_t t = 0; (CRM_CTRL & 2u) == 0u && t < 1000000u; t++) {
	}
	CRM_CFG &= ~3u;					// system clock from HSI
	for (uint32_t t = 0; (CRM_CFG & 0xCu) != 0u; t++) {
		if (t > 1000000u) {
			return;
		}
	}
	CRM_CTRL &= ~(1u << 24);			// PLL off
	for (uint32_t t = 0; (CRM_CTRL & (1u << 25)) != 0u; t++) {
		if (t > 1000000u) {
			return;
		}
	}
	CRM_CLKINT = 0x009F0000u;			// clock interrupts off, flags cleared
	CRM_CFG = (CRM_CFG & ~(3u << 14)) | (1u << 14);	// ADC = APB2 / 4
	CRM_CTRL |= 1u << 16;				// HSE (12 MHz crystal) on
	for (uint32_t t = 0; (CRM_CTRL & (1u << 17)) == 0u; t++) {
		if (t > 500000u) {
			CRM_CTRL &= ~(1u << 16);
			return;
		}
	}
	uint32_t cfg = CRM_CFG;
	cfg &= ~((1u << 16) | (1u << 17) | (0xFu << 18) | (3u << 29) | (1u << 31));
	cfg |= (1u << 16) | (8u << 18) | (1u << 31);	// PLL from HSE undivided, x10, range above 72 MHz
	CRM_CFG = cfg;
	CRM_CTRL |= 1u << 24;
	for (uint32_t t = 0; (CRM_CTRL & (1u << 25)) == 0u; t++) {
		if (t > 500000u) {
			CRM_CTRL &= ~(1u << 24);
			return;
		}
	}
	CRM_CFG = (CRM_CFG & ~((0xFu << 4) | (7u << 8) | (7u << 11))) | (4u << 8) | (4u << 11);	// AHB /1, APB1 /2, APB2 /2
	CRM_MISC2 |= 0x30u;				// auto step for the switch to a fast clock
	CRM_CFG = (CRM_CFG & ~3u) | 2u;			// system clock from the PLL
	for (uint32_t t = 0; (CRM_CFG & 0xCu) != 0x8u; t++) {
		if (t > 1000000u) {	// not taken: back to HSI with undivided buses
			CRM_CFG &= ~(3u | (7u << 8) | (7u << 11));
			CRM_MISC2 &= ~0x30u;
			return;
		}
	}
	CRM_MISC2 &= ~0x30u;
	hclk_hz = 120000000u;
	apb1_hz = 60000000u;
	apb2_hz = 60000000u;
}

// Time. Nothing waits on a timer that might not run: stock uses neither SysTick nor the DWT cycle counter, so neither
// is trusted. Delays are counted loops (at least as long as asked, longer if the flash is slow). ms_now comes from the
// SysTick interrupt; if that never fires, from SysTick's wrap flag polled in wdg_kick (called in every wait), so the
// clock still moves, only coarser
bool systick_ok;

void SysTick_Handler(void)
{
	ms_now++;
}

void delay_us(uint32_t us)
{
	// One pass of this loop is 4 cycles or more
	uint32_t n = us * (hclk_hz / 4000000u) + 1u;
	for (volatile uint32_t i = 0; i < n; i++) {
	}
}

void delay_ms(uint32_t ms)
{
	for (uint32_t i = 0; i < ms; i++) {
		delay_us(1000);
		wdg_kick();
	}
}

// The watchdog: started in hw_init (about 2 s), fed in every loop. A hang anywhere ends in a reset, and the startup
// program then sees the keys (update mode with PTT + PF3 held)
void wdg_kick(void)
{
	if (!dl_wdg_starved()) {	// a debug link watchdog test stops the feeds
		IWDG_KR = 0xAAAAu;
	}
	if (!systick_ok && (SYST_CSR & (1u << 16)) != 0u) {
		ms_now++;
	}
}

static void wdg_start(void)
{
	IWDG_KR = 0xCCCCu;			// start (the LSI comes on with it)
	IWDG_KR = 0x5555u;			// unlock the settings
	IWDG_PR = 4u;				// LSI (~40 kHz) / 64
	IWDG_RLR = 1250u;			// ~2 s
	for (uint32_t t = 0; IWDG_SR != 0u && t < 100000u; t++) {
	}
	IWDG_KR = 0xAAAAu;
}

// ---- UARTs: receive by interrupt into a ring, send by polling ----
#define RXQ 1024u
static volatile uint8_t rxq[2][RXQ];
static volatile uint16_t rxh[2], rxt[2];

static void usart_rx(int p, usart_t *u)
{
	uint32_t sr = u->SR;
	if ((sr & ((1u << 5) | 0xFu)) != 0u) {
		uint8_t c = (uint8_t)u->DR;	// SR then DR clears the flag and any error
		if ((sr & (1u << 5)) != 0u) {
			uint16_t h = rxh[p], n = (uint16_t)((h + 1u) % RXQ);
			if (n != rxt[p]) {
				rxq[p][h] = c;
				rxh[p] = n;
			}
		}
	}
}

void USART1_IRQHandler(void)
{
	usart_rx(PORT_CABLE, USART1);
}

void USART2_IRQHandler(void)
{
	usart_rx(PORT_BT, USART2);
}

static void usart_start(usart_t *u, uint32_t clk, uint32_t baud)
{
	u->CR1 = 0;
	u->BRR = (clk + baud / 2u) / baud;
	u->CR2 = 0;
	u->CR3 = 0;
	u->CR1 = (1u << 13) | (1u << 5) | (1u << 3) | (1u << 2);	// on, RX interrupt, TX, RX
}

void uart_put(int port, const void *b, unsigned n)
{
	usart_t *u = port == PORT_BT ? USART2 : USART1;
	const uint8_t *s = b;
	for (unsigned i = 0; i < n; i++) {
		for (uint32_t t = 0; (u->SR & (1u << 7)) == 0u && t < 100000u; t++) {
		}
		u->DR = s[i];
	}
}

int uart_get(int port)
{
	uint16_t t = rxt[port];
	if (t == rxh[port]) {
		return -1;
	}
	int c = rxq[port][t];
	rxt[port] = (uint16_t)((t + 1u) % RXQ);
	return c;
}

// ---- analog ----
uint16_t adc_read(unsigned ch)
{
	ADC1_SQR3 = ch;
	ADC1_SR = 0;
	ADC1_CR2 |= 1u << 22;			// start
	for (uint32_t t = 0; (ADC1_SR & 2u) == 0u; t++) {
		if (t > 100000u) {
			return 0xFFFFu;
		}
	}
	return (uint16_t)(ADC1_DR & 0xFFFu);
}

static void adc_init(void)
{
	ADC1_SMPR2 = (7u << 18) | (7u << 3);	// ch6 and ch1: longest sample time
	ADC1_SQR1 = 0;				// one conversion
	ADC1_CR2 = 1u;				// on
	delay_us(20);
	ADC1_CR2 |= 1u << 3;			// reset calibration
	for (uint32_t t = 0; (ADC1_CR2 & (1u << 3)) != 0u && t < 100000u; t++) {
	}
	ADC1_CR2 |= 1u << 2;			// calibrate
	for (uint32_t t = 0; (ADC1_CR2 & (1u << 2)) != 0u && t < 100000u; t++) {
	}
	ADC1_CR2 |= (1u << 20) | (7u << 17);	// software start
}

void backlight(uint8_t level)
{
	DAC_DHR12R2 = (uint32_t)level << 4;
}

void led_set(int mode)
{
	if (mode == 0) {
		pin_mode(GPIOC, 12, PM_IN);
	} else {
		if (mode == 1) {
			pin_lo(GPIOC, 12);
		} else {
			pin_hi(GPIOC, 12);
		}
		pin_mode(GPIOC, 12, PM_OUT);
	}
}

// The beeps, as the stock mic makes them: a 16-step sine on DAC1 (PA4, its output buffer off), stepped by TMR2, into the
// speaker amp. level 1-8, stock's volume steps (8 = 2.2 of the DAC's 4 thousand steps, peak to peak)
#define TMR2_CR1	REG32(0x40000000u)
#define TMR2_DIER	REG32(0x4000000Cu)
#define TMR2_SR		REG32(0x40000010u)
#define TMR2_EGR	REG32(0x40000014u)
#define TMR2_PSC	REG32(0x40000028u)
#define TMR2_ARR	REG32(0x4000002Cu)
#define IRQ_TMR2	28u
static const uint8_t sine[16] = {0, 7, 26, 55, 90, 125, 154, 173, 180, 173, 154, 125, 90, 55, 26, 7};
static volatile uint8_t tone_i, tone_level;

void TMR2_IRQHandler(void)
{
	TMR2_SR = 0;
	tone_i = (uint8_t)((tone_i + 1u) & 15u);
	DAC_DHR12R1 = (uint32_t)(sine[tone_i] * tone_level >> 3) * 12u;
}

void tone_stop(void)
{
	TMR2_CR1 = 0;
	NVIC_ICER(IRQ_TMR2 / 32u) = 1u << (IRQ_TMR2 % 32u);
	DAC_DHR12R1 = 0;
}

void tone_start(uint32_t hz, uint8_t level)
{
	CRM_APB1EN |= (1u << 0) | (1u << 29);	// TMR2, DAC
	tone_stop();
	pin_mode(GPIOA, 4, PM_ANA);
	DAC_CR |= 3u;				// DAC1 on, its output buffer off
	tone_i = 0;
	tone_level = level > 8u ? 8u : level;
	uint32_t clk = apb1_hz == hclk_hz ? apb1_hz : 2u * apb1_hz;	// a timer runs at twice a divided bus
	TMR2_PSC = 0;
	TMR2_ARR = clk / (16u * hz) - 1u;
	TMR2_EGR = 1;
	TMR2_SR = 0;
	TMR2_DIER = 1;
	NVIC_ICPR(IRQ_TMR2 / 32u) = 1u << (IRQ_TMR2 % 32u);
	NVIC_ISER(IRQ_TMR2 / 32u) = 1u << (IRQ_TMR2 % 32u);
	TMR2_CR1 = 1;
}

void amp_set(bool on)
{
	if (on || test_tone) {
		pin_lo(GPIOA, 8);
	} else {
		pin_hi(GPIOA, 8);
	}
}

void power_hold(bool on)
{
	if (on) {
		pin_hi(GPIOA, 15);
	} else {
		pin_lo(GPIOA, 15);
	}
}

void sys_reset(void)
{
	SCB_AIRCR = 0x05FA0004u;
	for (;;) {
	}
}

void hw_init(void)
{
	// Interrupts the startup program may have left on: all off and cleared
	for (unsigned i = 0; i < 4u; i++) {
		NVIC_ICER(i) = 0xFFFFFFFFu;
		NVIC_ICPR(i) = 0xFFFFFFFFu;
	}
	SYST_CSR = 0;
	SCB_VTOR = 0x08004000u;
	con_init();				// reset cause, what the previous run left: RAM only

	// First sign of life: LED red. The power key still powers the mic (it is held to turn it on)
	CRM_APB2EN |= (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4);	// AFIO, GPIOA, GPIOB, GPIOC
	AFIO_MAPR = (AFIO_MAPR & ~(7u << 24)) | (2u << 24);		// JTAG off, SWD on: PA15, PB3, PB4 free
	pin_hi(GPIOC, 12);
	pin_mode(GPIOC, 12, PM_OUT);

	// The watchdog before anything that could wait: from here on any hang ends in a reset
	wdg_start();
	con_stage(ST_WDG, "about 2 s");
	clock_init();				// every wait in it bounded
	con_stage(ST_CLOCK, "%lu MHz%s", (unsigned long)(hclk_hz / 1000000u),
		  hclk_hz == 120000000u ? " from the 12 MHz crystal" : ", internal clock: the crystal or PLL failed");
	if (hclk_hz == 120000000u) {
		pin_lo(GPIOC, 12);		// LED green: the crystal and the 120 MHz clock run
	}

	// Backlight on, then the power latch: the mic stays on once the power key is let go
	CRM_APB1EN |= 1u << 29;			// DAC
	pin_mode(GPIOA, 5, PM_ANA);
	DAC_CR = 1u << 16;			// DAC2 on: the backlight
	backlight(200);
	pin_hi(GPIOA, 15);
	pin_mode(GPIOA, 15, PM_OUT);
	con_stage(ST_LATCH, "backlight on");

	// SysTick: 1 ms. Checked: if its interrupt doesn't come within ~5 ms, ms_now is polled instead (wdg_kick)
	SYST_RVR = hclk_hz / 1000u - 1u;
	SYST_CVR = 0;
	SYST_CSR = 7u;
	__asm volatile("cpsie i");
	delay_us(5000);
	systick_ok = ms_now != 0u;
	con_stage(ST_SYSTICK, "%s", systick_ok ? "1 ms interrupt running" : "interrupt never came: time is polled");

	CRM_APB2EN |= (1u << 9) | (1u << 14);	// ADC1, USART1
	CRM_APB1EN |= (1u << 17) | (1u << 29);	// USART2, DAC

	// Port A
	pin_lo(GPIOA, 0);
	pin_mode(GPIOA, 0, PM_PULL);		// power key, pull-down
	pin_mode(GPIOA, 1, PM_ANA);
	pin_mode(GPIOA, 2, PM_AF);		// USART2 TX
	pin_hi(GPIOA, 3);
	pin_mode(GPIOA, 3, PM_PULL);		// USART2 RX
	pin_mode(GPIOA, 5, PM_ANA);		// DAC2: backlight
	pin_mode(GPIOA, 6, PM_ANA);		// side keys
	pin_lo(GPIOA, 7);
	pin_mode(GPIOA, 7, PM_OUT);		// BT module enable, off for now
	pin_hi(GPIOA, 8);
	pin_mode(GPIOA, 8, PM_OUT);		// speaker amp off
	pin_mode(GPIOA, 9, PM_AF);		// USART1 TX
	pin_hi(GPIOA, 10);
	pin_mode(GPIOA, 10, PM_PULL);		// USART1 RX

	// Port B: LCD bus and key rows
	GPIOB->ODR = (1u << 8) | (1u << 9) | (1u << 10) | (1u << 12) | (1u << 13) | (1u << 15) | 0xF0u;
	for (unsigned p = 0; p < 8u; p++) {
		pin_mode(GPIOB, p, PM_OUT);
	}
	pin_mode(GPIOB, 8, PM_OUT);		// LCD RD, held high
	pin_mode(GPIOB, 9, PM_OUT);		// SPI flash select, held high (not used)
	pin_mode(GPIOB, 10, PM_PULL);
	pin_mode(GPIOB, 12, PM_OUT);
	pin_mode(GPIOB, 13, PM_OUT);
	pin_mode(GPIOB, 14, PM_OUT);
	pin_mode(GPIOB, 15, PM_OUT);

	// Port C: key columns, PTT, LED
	GPIOC->ODR |= 0x0Fu | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 13);
	for (unsigned p = 0; p < 4u; p++) {
		pin_mode(GPIOC, p, PM_PULL);
	}
	pin_mode(GPIOC, 4, PM_ANA);
	pin_mode(GPIOC, 5, PM_PULL);		// PTT
	nr_pins();			// the noise-reduction chip's bus, idle low (nr.c)
	pin_mode(GPIOC, 13, PM_PULL);
	// (the LED keeps its start-up color until the screen code takes it over)

	adc_init();

	usart_start(USART1, apb2_hz, 115200u);
	usart_start(USART2, apb1_hz, 115200u);
	NVIC_ISER(IRQ_USART1 / 32u) = 1u << (IRQ_USART1 % 32u);
	NVIC_ISER(IRQ_USART2 / 32u) = 1u << (IRQ_USART2 % 32u);
	con_stage(ST_PINS, "");
	__asm volatile("cpsie i");
}

// As stock: SWD's pins become GPIO. PA13 high (the mic's audio enable), PA14 the second PTT input
void hw_late(void)
{
	AFIO_MAPR = (AFIO_MAPR & ~(7u << 24)) | (4u << 24);
	pin_hi(GPIOA, 13);
	pin_mode(GPIOA, 13, PM_OUT);
	pin_hi(GPIOA, 14);
	pin_mode(GPIOA, 14, PM_PULL);
}
