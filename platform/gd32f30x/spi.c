// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SPI master on the registers (GD32F30x user manual, SPI/I2S chapter; the AT32F403A's is the same): 8-bit frames, MSB
// first, full duplex, software chip select (the board drives its pin). A byte at a time on the CPU, no interrupt, so it
// works before the scheduler. The controller has no gap between frames: a slave that needs one (the SCT3288,
// sct_spi.h) gets it as a wait after each byte. gd32_spi_xfer_dma moves a block by DMA while the calling task sleeps,
// only with no gap set (DMA can't pace the bytes), on each controller's fixed channel pair (the manual's DMA request
// table): SPI0 DMA0 1 (receive) and 2 (send), SPI1 DMA0 3 and 4, SPI2 DMA1 0 and 1
#include "platform.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "app/rtos_static.h"

#define XFER_SPINS	100000u		// per byte: a byte takes 4 us at 2 MHz
#define DMA_MIN_BYTES	16u		// shorter on the CPU: a DMA set-up and a task switch cost more than they save
#define DMA_NS_PER_BYTE	20000u		// a block's wait: this a byte, plus the slack
#define DMA_SLACK_MS	5u
#define DMA_IRQ_PRIORITY	6u	// at or below the RTOS max syscall level 4: the handler gives a semaphore
#define DMA_CHCTL_ERRIE	(1u << 3)
#define DMA_INTF_FTF(c)	(2u << (4u * (c)))
#define DMA_INTF_ERR(c)	(8u << (4u * (c)))
#define SPI_CTL1_DMAREN	(1u << 0)
#define SPI_CTL1_DMATEN	(1u << 1)

static uint8_t gap_us[3];		// SPI0..SPI2

static uint32_t index_of(gd32_spi_t *s)
{
	return s == SPI0 ? 0u : s == SPI1 ? 1u : 2u;
}

uint32_t gd32_spi_master_init(gd32_spi_t *s, bool cpol, bool cpha, uint32_t max_hz)
{
	uint32_t pclk;
	if (s == SPI0) {
		RCU_APB2EN |= RCU_APB2EN_SPI0EN;
		(void)RCU_APB2EN;
		pclk = gd32_apb2_hz();
	} else {
		RCU_APB1EN |= s == SPI1 ? RCU_APB1EN_SPI1EN : RCU_APB1EN_SPI2EN;
		(void)RCU_APB1EN;
		pclk = gd32_apb1_hz();
	}
	uint32_t psc = 0;
	while (psc < 7u && (pclk >> (psc + 1u)) > max_hz) {
		psc++;
	}
	s->CTL0 = 0;
	s->CTL1 = 0;
	// SWNSS high with SWNSSEN: the controller never sees itself deselected, so it stays master
	s->CTL0 = SPI_CTL0_MSTMOD | SPI_CTL0_SWNSSEN | SPI_CTL0_SWNSS | (psc << SPI_CTL0_PSC_POS) |
		  (cpol ? SPI_CTL0_CKPL : 0u) | (cpha ? SPI_CTL0_CKPH : 0u);
	s->CTL0 |= SPI_CTL0_SPIEN;
	(void)s->DATA;
	uint32_t hz = pclk >> (psc + 1u);
	gap_us[index_of(s)] = 0;
	return hz;
}

void gd32_spi_gap(gd32_spi_t *s, uint32_t clocks)
{
	uint32_t hz = (s == SPI0 ? gd32_apb2_hz() : gd32_apb1_hz()) >> (((s->CTL0 >> SPI_CTL0_PSC_POS) & 7u) + 1u);
	uint32_t us = (uint32_t)(((uint64_t)clocks * 1000000u + hz - 1u) / hz);
	gap_us[index_of(s)] = (uint8_t)(us > 255u ? 255u : us);
}

bool gd32_spi_xfer(gd32_spi_t *s, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	uint32_t gap = gap_us[index_of(s)];
	for (uint32_t i = 0; i < len; i++) {
		uint32_t spins = XFER_SPINS;
		while ((s->STAT & SPI_STAT_TBE) == 0) {
			if (--spins == 0) {
				return false;
			}
		}
		s->DATA = tx != NULL ? tx[i] : 0xFFu;
		spins = XFER_SPINS;
		while ((s->STAT & SPI_STAT_RBNE) == 0) {
			if (--spins == 0) {
				return false;
			}
		}
		// The frame received: the one sent has left the shift register too, so the gap starts now
		uint8_t b = (uint8_t)s->DATA;
		if (rx != NULL) {
			rx[i] = b;
		}
		if (gap != 0) {
			hal_delay_us(gap);
		}
	}
	return true;
}

static const uint32_t dma_base[3] = { DMA0_BASE, DMA0_BASE, DMA1_BASE };
static const uint8_t dma_rx_ch[3] = { 1u, 3u, 0u };	// the send channel is the next one
static const IRQn_Type dma_irq[3] = { DMA0_Channel1_IRQn, DMA0_Channel3_IRQn, DMA1_Channel0_IRQn };
static SemaphoreHandle_t dma_sem[3];
static StaticSemaphore_t dma_sem_mem[3] RFOUNDRY_RTOS_RAM;	// one per instance (app/rtos_static.h)
static const uint8_t dma_fill = 0xFFu;
static uint8_t dma_sink;

static void dma_stop(gd32_spi_t *s, uint32_t i)
{
	uint32_t b = dma_base[i], c = dma_rx_ch[i];

	s->CTL1 &= ~(SPI_CTL1_DMAREN | SPI_CTL1_DMATEN);
	DMA_CHCTL(b, c + 1u) = 0;
	DMA_CHCTL(b, c) = 0;
	DMA_INTC(b) = DMA_INTC_ALL(c) | DMA_INTC_ALL(c + 1u);
}

// The receive channel's interrupt (done or an error): its interrupts off, the flags kept for the waiting task
static void dma_isr(uint32_t i)
{
	BaseType_t woken = pdFALSE;

	DMA_CHCTL(dma_base[i], dma_rx_ch[i]) &= ~(DMA_CHCTL_FTFIE | DMA_CHCTL_ERRIE);
	if (dma_sem[i] != NULL) {
		xSemaphoreGiveFromISR(dma_sem[i], &woken);
	}
	portYIELD_FROM_ISR(woken);
}

void DMA0_Channel1_IRQHandler(void);
void DMA0_Channel3_IRQHandler(void);
void DMA1_Channel0_IRQHandler(void);
void DMA0_Channel1_IRQHandler(void) { dma_isr(0); }
void DMA0_Channel3_IRQHandler(void) { dma_isr(1); }
void DMA1_Channel0_IRQHandler(void) { dma_isr(2); }

bool gd32_spi_xfer_dma(gd32_spi_t *s, const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	uint32_t i = index_of(s), b = dma_base[i], c = dma_rx_ch[i];

	// The CPU for a short block, before the scheduler, with a gap to pace, or when another user (a USART's
	// receive DMA) has either channel
	if (len < DMA_MIN_BYTES || len > 0xFFFFu || gap_us[i] != 0 || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING ||
	    __get_IPSR() != 0 || ((DMA_CHCTL(b, c) | DMA_CHCTL(b, c + 1u)) & DMA_CHCTL_CHEN) != 0) {
		return gd32_spi_xfer(s, tx, rx, len);
	}
	if (dma_sem[i] == NULL) {
		dma_sem[i] = xSemaphoreCreateBinaryStatic(&dma_sem_mem[i]);
		RCU_AHBEN |= b == DMA0_BASE ? RCU_AHBEN_DMA0EN : RCU_AHBEN_DMA1EN;
		(void)RCU_AHBEN;
		NVIC_SetPriority(dma_irq[i], DMA_IRQ_PRIORITY);
		NVIC_EnableIRQ(dma_irq[i]);
	}
	(void)xSemaphoreTake(dma_sem[i], 0);	// a give left from a block that timed out
	(void)s->DATA;				// no stale frame for the receive channel
	DMA_INTC(b) = DMA_INTC_ALL(c) | DMA_INTC_ALL(c + 1u);
	DMA_CHPADDR(b, c) = (uint32_t)(uintptr_t)&s->DATA;
	DMA_CHMADDR(b, c) = (uint32_t)(uintptr_t)(rx != NULL ? rx : &dma_sink);
	DMA_CHCNT(b, c) = len;
	DMA_CHCTL(b, c) = (rx != NULL ? DMA_CHCTL_MNAGA : 0u) | DMA_CHCTL_FTFIE | DMA_CHCTL_ERRIE | DMA_CHCTL_PRIO_HIGH;
	DMA_CHPADDR(b, c + 1u) = (uint32_t)(uintptr_t)&s->DATA;
	DMA_CHMADDR(b, c + 1u) = (uint32_t)(uintptr_t)(tx != NULL ? tx : &dma_fill);
	DMA_CHCNT(b, c + 1u) = len;
	DMA_CHCTL(b, c + 1u) = DMA_CHCTL_DIR | (tx != NULL ? DMA_CHCTL_MNAGA : 0u);
	DMA_CHCTL(b, c) |= DMA_CHCTL_CHEN;
	DMA_CHCTL(b, c + 1u) |= DMA_CHCTL_CHEN;
	s->CTL1 |= SPI_CTL1_DMAREN | SPI_CTL1_DMATEN;	// the send request starts the block (TBE is set)
	bool ok = xSemaphoreTake(dma_sem[i], pdMS_TO_TICKS(len * DMA_NS_PER_BYTE / 1000000u + DMA_SLACK_MS)) == pdTRUE &&
		  (DMA_INTF(b) & (DMA_INTF_FTF(c) | DMA_INTF_ERR(c) | DMA_INTF_ERR(c + 1u))) == DMA_INTF_FTF(c);
	dma_stop(s, i);
	return ok;
}
