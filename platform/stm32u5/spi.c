// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SPI master on the registers (RM0456, SPI chapter). 8-bit frames, MSB first, full duplex, software chip select (the
// board drives its pin). TSIZE 0, an endless transfer: the master clocks a frame for each byte written and stops while
// the TX FIFO is empty. Two ways to move the bytes: u5_spi_xfer a byte at a time on the CPU (no interrupt, so it works
// before the scheduler), and a GPDMA1 channel pair per controller that moves a block while the CPU does other work:
// u5_spi_dma_start / u5_spi_dma_done polled, or u5_spi_xfer_dma, which blocks the calling task until the receive
// channel's interrupt says the block is in. The DMA requests are on only during a DMA transfer: left on, the byte
// transfers raise them with no channel to serve them, and the receive channel, once enabled, takes the request left
// pending as a frame (an empty read first, the last frame missing)
#include "platform.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "app/rtos_static.h"

#define XFER_SPINS	100000u		// per byte: a byte takes 4 us at 2 MHz
#define DSIZE_8		7u		// CFG1 DSIZE: bits per frame - 1
#define HSI16_HZ	16000000u
#define KSEL_PCLK	0u		// SPIxSEL: the bus clock
#define KSEL_HSI16	2u		// SPIxSEL: HSI16
// GPDMA1 request lines (RM0456, GPDMA1 requests): SPI1 RX 6 and TX 7, SPI2 8 and 9, SPI3 10 and 11
#define REQ_SPI1_RX	6u
// Two channels per controller, RX then TX: SPI1 10-11, SPI2 12-13, SPI3 14-15 (nothing else on this platform uses
// GPDMA1)
#define DMA_CH_SPI1	10u
#define DMA_IRQ_PRIORITY	6u	// at or below the RTOS max syscall level 4: the handler gives a semaphore
// u5_spi_xfer_dma: shorter blocks on the CPU (a DMA set-up and a task switch cost more than they save), and a block's
// time-out: 20 us a byte (a byte with a slave's gap takes under 10), and a few ticks more
#define DMA_MIN_BYTES	16u
#define DMA_NS_PER_BYTE	20000u
#define DMA_SLACK_MS	5u
#define DMA_ERRORS	(DMA_CSR_DTEF | DMA_CSR_ULEF | DMA_CSR_USEF)
#define DMA_FLAGS_CLR	(DMA_CFCR_TCF | DMA_CFCR_HTF | DMA_CFCR_DTEF | DMA_CFCR_ULEF | DMA_CFCR_USEF | DMA_CFCR_SUSPF | \
			 DMA_CFCR_TOF)

// The register clock on, and the kernel clock ksel (SPIxSEL)
static void spi_clock(SPI_TypeDef *s, uint32_t ksel)
{
	if (ksel == KSEL_HSI16 && (RCC->CR & RCC_CR_HSIRDY) == 0) {
		RCC->CR |= RCC_CR_HSION;
		while ((RCC->CR & RCC_CR_HSIRDY) == 0) {
		}
	}
	if (s == SPI1) {
		RCC->CCIPR1 = (RCC->CCIPR1 & ~RCC_CCIPR1_SPI1SEL) | (ksel << RCC_CCIPR1_SPI1SEL_Pos);
		RCC->APB2ENR |= RCC_APB2ENR_SPI1EN;
		(void)RCC->APB2ENR;
	} else if (s == SPI2) {
		RCC->CCIPR1 = (RCC->CCIPR1 & ~RCC_CCIPR1_SPI2SEL) | (ksel << RCC_CCIPR1_SPI2SEL_Pos);
		RCC->APB1ENR1 |= RCC_APB1ENR1_SPI2EN;
		(void)RCC->APB1ENR1;
	} else {
		RCC->CCIPR3 = (RCC->CCIPR3 & ~RCC_CCIPR3_SPI3SEL) | (ksel << RCC_CCIPR3_SPI3SEL_Pos);
		RCC->APB3ENR |= RCC_APB3ENR_SPI3EN;
		(void)RCC->APB3ENR;
	}
}

// The master divider for a kernel clock: 2^(mbr + 1), the smallest that keeps SCK at or below max_hz (at most 256)
static uint32_t spi_mbr(uint32_t kernel_hz, uint32_t max_hz)
{
	uint32_t mbr = 0;

	while (mbr < 7u && (kernel_hz >> (mbr + 1u)) > max_hz) {
		mbr++;
	}
	return mbr;
}

uint32_t u5_spi_master_init(SPI_TypeDef *s, bool cpol, bool cpha, uint32_t max_hz)
{
	// The bus clock's power-of-two steps can land far below max_hz (160 MHz gives 1.25 MHz for a 2 MHz part); HSI16's
	// steps fall elsewhere (2 MHz exactly). The kernel clock that comes closer to max_hz without passing it
	uint32_t mbr = spi_mbr(u5_pclk_hz(), max_hz), mbr16 = spi_mbr(HSI16_HZ, max_hz), ksel = KSEL_PCLK;
	uint32_t hz = u5_pclk_hz() >> (mbr + 1u), hz16 = HSI16_HZ >> (mbr16 + 1u);

	if (hz16 <= max_hz && hz16 > hz) {
		ksel = KSEL_HSI16;
		mbr = mbr16;
		hz = hz16;
	}
	spi_clock(s, ksel);
	// SPE off: CFG1 and CFG2 are written only then. SSI high first: with SSM the internal select follows SSI, and a
	// master configured while that select reads active takes a mode fault at once (MODF clears MASTER and SPE)
	s->CR1 = SPI_CR1_SSI;
	s->IFCR = 0xFFFFFFFFu;
	s->CFG1 = (mbr << SPI_CFG1_MBR_Pos) | (DSIZE_8 << SPI_CFG1_DSIZE_Pos);
	// Master, software slave management, the pins kept driven while SPE is off (AFCNTR: no floating clock line)
	s->CFG2 = SPI_CFG2_MASTER | SPI_CFG2_SSM | SPI_CFG2_AFCNTR | (cpol ? SPI_CFG2_CPOL : 0u) |
		  (cpha ? SPI_CFG2_CPHA : 0u);
	s->CR2 = 0;
	s->IFCR = 0xFFFFFFFFu;
	s->CR1 = SPI_CR1_SSI | SPI_CR1_SPE;
	s->CR1 = SPI_CR1_SSI | SPI_CR1_SPE | SPI_CR1_CSTART;
	return hz;
}

// Off (the FIFOs emptied), every flag cleared, on again and started. Also how a transfer that stopped comes back: a
// controller left suspended (SUSP, which only SUSPC clears) or stalled clocks nothing more until this
static void restart(SPI_TypeDef *s)
{
	s->CR1 = SPI_CR1_SSI;
	s->IFCR = 0xFFFFFFFFu;
	s->CR1 = SPI_CR1_SSI | SPI_CR1_SPE;
	s->CR1 = SPI_CR1_SSI | SPI_CR1_SPE | SPI_CR1_CSTART;
}

void u5_spi_gap(SPI_TypeDef *s, uint32_t clocks)
{
	// MIDI: idle clock periods between frames, 0-15. CFG2 is written only with SPE off
	s->CR1 = SPI_CR1_SSI;
	s->CFG2 = (s->CFG2 & ~SPI_CFG2_MIDI_Msk) | ((clocks > 15u ? 15u : clocks) << SPI_CFG2_MIDI_Pos);
	restart(s);
}

bool u5_spi_xfer(SPI_TypeDef *s, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++) {
		uint32_t spins = XFER_SPINS;
		while ((s->SR & SPI_SR_TXP) == 0) {
			if (--spins == 0) {
				restart(s);
				return false;
			}
		}
		// Byte stores and loads: a word access would move four frames through the FIFO
		*(volatile uint8_t *)&s->TXDR = tx != NULL ? tx[i] : 0xFFu;
		spins = XFER_SPINS;
		while ((s->SR & SPI_SR_RXP) == 0) {
			if (--spins == 0) {
				restart(s);
				return false;
			}
		}
		// The frame received: the one sent has left the shift register too
		uint8_t b = *(volatile uint8_t *)&s->RXDR;
		if (rx != NULL) {
			rx[i] = b;
		}
	}
	return true;
}

static uint32_t spi_index(SPI_TypeDef *s)
{
	return s == SPI1 ? 0u : s == SPI2 ? 1u : 2u;
}

static DMA_Channel_TypeDef *dma_ch(uint32_t n)
{
	return (DMA_Channel_TypeDef *)(GPDMA1_Channel0_BASE + 0x80u * n);
}

// A channel stopped and its flags cleared. A channel still running is suspended first: clearing EN alone does not stop
// it (RM0456, GPDMA channel suspend and reset)
static void dma_ch_stop(DMA_Channel_TypeDef *c)
{
	if (c->CCR & DMA_CCR_EN) {
		c->CCR |= DMA_CCR_SUSP;
		for (uint32_t i = 0; i < XFER_SPINS && (c->CSR & DMA_CSR_SUSPF) == 0; i++) {
		}
		c->CCR |= DMA_CCR_RESET;
	}
	c->CFCR = DMA_FLAGS_CLR;
}

// One channel: len bytes, byte wide both sides, from src to dst, one side incrementing; req the request line, dreq
// set when the peripheral is the destination
static void dma_ch_start(DMA_Channel_TypeDef *c, uint32_t req, bool dreq, const volatile void *src, bool sinc,
			 volatile void *dst, bool dinc, uint32_t len, uint32_t ie)
{
	dma_ch_stop(c);
	c->CLLR = 0;
	c->CTR1 = (sinc ? DMA_CTR1_SINC : 0u) | (dinc ? DMA_CTR1_DINC : 0u);
	c->CTR2 = (req << DMA_CTR2_REQSEL_Pos) | (dreq ? DMA_CTR2_DREQ : 0u);
	c->CBR1 = len;
	c->CSAR = (uint32_t)(uintptr_t)src;
	c->CDAR = (uint32_t)(uintptr_t)dst;
	c->CCR = ie | DMA_CCR_EN;
}

// A side that moves no data reads its fill byte from here, or drops what it receives here
static const uint8_t dma_fill = 0xFFu;
static uint8_t dma_sink;

static bool dma_start(SPI_TypeDef *s, const uint8_t *tx, uint8_t *rx, uint32_t len, uint32_t ie)
{
	uint32_t i = spi_index(s);
	DMA_Channel_TypeDef *crx = dma_ch(DMA_CH_SPI1 + 2u * i), *ctx = dma_ch(DMA_CH_SPI1 + 2u * i + 1u);

	if (len == 0 || len > 0xFFFFu) {
		return false;
	}
	if ((RCC->AHB1ENR & RCC_AHB1ENR_GPDMA1EN) == 0) {
		RCC->AHB1ENR |= RCC_AHB1ENR_GPDMA1EN;
		(void)RCC->AHB1ENR;
	}
	// RM0456's order: the controller off (CFG1 is written only then; this also empties its FIFOs), the receive
	// request on, both channels, the transmit request, the controller on and started
	s->CR1 = SPI_CR1_SSI;
	s->CFG1 |= SPI_CFG1_RXDMAEN;
	dma_ch_start(crx, REQ_SPI1_RX + 2u * i, false, &s->RXDR, false, rx != NULL ? rx : &dma_sink, rx != NULL, len, ie);
	dma_ch_start(ctx, REQ_SPI1_RX + 2u * i + 1u, true, tx != NULL ? tx : &dma_fill, tx != NULL, &s->TXDR, false, len, 0);
	s->CFG1 |= SPI_CFG1_TXDMAEN;
	s->CR1 = SPI_CR1_SSI | SPI_CR1_SPE;
	s->CR1 = SPI_CR1_SSI | SPI_CR1_SPE | SPI_CR1_CSTART;
	return true;
}

bool u5_spi_dma_start(SPI_TypeDef *s, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	return dma_start(s, tx, rx, len, 0);
}

int u5_spi_dma_done(SPI_TypeDef *s)
{
	uint32_t i = spi_index(s);
	DMA_Channel_TypeDef *crx = dma_ch(DMA_CH_SPI1 + 2u * i), *ctx = dma_ch(DMA_CH_SPI1 + 2u * i + 1u);
	uint32_t err = (crx->CSR | ctx->CSR) & DMA_ERRORS;

	if (err != 0) {
		u5_spi_dma_stop(s);
		return -1;
	}
	// The last frame received: every frame sent has left the shift register too
	if ((crx->CSR & DMA_CSR_TCF) == 0) {
		return 0;
	}
	u5_spi_dma_stop(s);
	return 1;
}

// The channels stopped and the requests off, the controller started again for byte transfers
void u5_spi_dma_stop(SPI_TypeDef *s)
{
	uint32_t i = spi_index(s);

	dma_ch_stop(dma_ch(DMA_CH_SPI1 + 2u * i + 1u));
	dma_ch_stop(dma_ch(DMA_CH_SPI1 + 2u * i));
	s->CR1 = SPI_CR1_SSI;
	s->CFG1 &= ~(SPI_CFG1_RXDMAEN | SPI_CFG1_TXDMAEN);
	restart(s);
}

// u5_spi_xfer_dma's wait: the receive channel's interrupt (done or an error) gives the controller's semaphore
static SemaphoreHandle_t dma_sem[3];
static StaticSemaphore_t dma_sem_mem[3] RFOUNDRY_RTOS_RAM;	// one per instance (app/rtos_static.h)
static const IRQn_Type dma_irq[3] = { GPDMA1_Channel10_IRQn, GPDMA1_Channel12_IRQn, GPDMA1_Channel14_IRQn };

static void dma_isr(uint32_t i)
{
	DMA_Channel_TypeDef *c = dma_ch(DMA_CH_SPI1 + 2u * i);
	BaseType_t woken = pdFALSE;

	// Its interrupts off: the flags stay for u5_spi_dma_done
	c->CCR &= ~(DMA_CCR_TCIE | DMA_CCR_DTEIE | DMA_CCR_ULEIE | DMA_CCR_USEIE);
	if (dma_sem[i] != NULL) {
		xSemaphoreGiveFromISR(dma_sem[i], &woken);
	}
	portYIELD_FROM_ISR(woken);
}

void GPDMA1_Channel10_IRQHandler(void);
void GPDMA1_Channel12_IRQHandler(void);
void GPDMA1_Channel14_IRQHandler(void);
void GPDMA1_Channel10_IRQHandler(void) { dma_isr(0); }
void GPDMA1_Channel12_IRQHandler(void) { dma_isr(1); }
void GPDMA1_Channel14_IRQHandler(void) { dma_isr(2); }

bool u5_spi_xfer_dma(SPI_TypeDef *s, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	uint32_t i = spi_index(s);

	if (len < DMA_MIN_BYTES || len > 0xFFFFu || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING ||
	    __get_IPSR() != 0) {
		return u5_spi_xfer(s, tx, rx, len);
	}
	if (dma_sem[i] == NULL) {
		dma_sem[i] = xSemaphoreCreateBinaryStatic(&dma_sem_mem[i]);
		NVIC_SetPriority(dma_irq[i], DMA_IRQ_PRIORITY);
		NVIC_EnableIRQ(dma_irq[i]);
	}
	(void)xSemaphoreTake(dma_sem[i], 0);	// a give left from a block that timed out
	if (!dma_start(s, tx, rx, len, DMA_CCR_TCIE | DMA_CCR_DTEIE | DMA_CCR_ULEIE | DMA_CCR_USEIE)) {
		return false;
	}
	TickType_t wait = pdMS_TO_TICKS(len * DMA_NS_PER_BYTE / 1000000u + DMA_SLACK_MS);
	int r = 0;

	if (xSemaphoreTake(dma_sem[i], wait) == pdTRUE) {
		r = u5_spi_dma_done(s);
	}
	if (r == 0) {
		u5_spi_dma_stop(s);
	}
	return r > 0;
}
