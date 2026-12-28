// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An SCT baseband's board side, the same on every radio with one (docs/spec/modem-sct.md 8): the modem task that boots
// the chip, restarts one that stopped answering and polls its link under the engine's lock; the DMR engine's port
// (send, ready, lock, unlock); the field slot the debug link and the identity queries share; and, for a chip on SPI,
// its power-up and reset. The board gives its link (sct_link_t over its own sct_host_t), its sct_dmr_port_t with the
// four port calls below, and hooks for what only it does.
//
// One baseband a radio: the state is this file's own. RTOS glue, so not in the host tests; the engine, link and
// packet code under it are (drivers/modem/sct).
#ifndef SCT_BOARD_H
#define SCT_BOARD_H

#include <stdbool.h>
#include <stdint.h>
#include "sct_host.h"
#include "sct_link.h"
#include "sct_dmr.h"
#include "sct_spi.h"
#include "sct_nxdn.h"
#include "mcu_io.h"
#include "config.h"
#if CONFIG_AIR
#include "sct_ring.h"
#include "hal_air.h"
#endif

typedef struct {
	sct_link_t *link;		// its host does the boot (host.voice, app_kick, ...)
	const sct_dmr_port_t *port;	// .send, .ready, .lock and .unlock: sct_board_* below, or the board's own over them
	const char *ident;		// the identity's model prefix (sct_ident_init)
	uint16_t ident_word;		// SCT_IDENT_WORD's data memory address (sct_ident_word), 0 for none
	uint16_t ident_word_ok;		// ... its value in a supported software version
	uint32_t boot_timeout_ms;
	bool no_voice_ok;		// SCT_BOOT_NO_VOICE counts as booted: the DMR engine needs none of the voice set-up
	uint8_t poll_ms;		// the task's pass
	// Optional, each pass first, booted or not: true while the board holds the chip itself (another image); the
	// pass ends there
	bool (*own)(void);
	// Optional, each booted pass under the lock: before and after the link's poll
	void (*poll_pre)(void);
	void (*poll_post)(void);
	// Optional, each pass last, booted or not
	void (*each)(void);
	// Optional, the view's burst counters (sct_board_view_line): bursts seen while keyed
	uint32_t (*burst_count)(void);
	// Optional, the view's line of the chip's NXDN image (sct_nxdn.h): sct_nxdn_stats, on a board that boots one
	void (*nxdn_stats)(sct_nxdn_stats_t *out);
#if CONFIG_AIR
	// Optional, the symbol ring's session (sct_board_ring_*): the ring, also the link's (link->ring), and its buffer
	// of dibits
	sct_ring_t *ring;
	uint8_t *ring_dibits;
	uint16_t ring_size;
#endif
} sct_board_t;

// The DMR engine's start (sct_dmr_init with b->port), the locks and the identity. The board then creates the modem
// task, sct_board_task, with its own stack size and priority (make stack-check reads them at the board's RTOS_TASK)
void sct_board_init(const sct_board_t *b);
// The board's, once sct_board_init ran (else NULL)
const sct_board_t *sct_board_get(void);
// The modem task: boots the chip, then polls it every b->poll_ms
void sct_board_task(void *arg);

// The DMR engine's port: send drops while the chip boots; ready waits for the first boot's end
bool sct_board_send(const uint8_t *buf, uint16_t len, void *ctx);
bool sct_board_ready(void *ctx);
// The lock the engine sends under (recursive), the link's poll and the boot's switch too. No-ops before the scheduler
void sct_board_lock(void *ctx);
void sct_board_unlock(void *ctx);

// A boot from the modem task (a board's image switch or hook): the engine sees the chip down for its length, the task
// runs at idle priority + 1 meanwhile (the boot is a tight bus loop). The host may be changed before (app_addr). True:
// booted
bool sct_board_boot(void);

bool sct_board_booted(void);
bool sct_board_booting(void);			// the first boot hasn't ended
uint8_t sct_board_boot_result(void);		// sct_boot_result_t

// The debug link's baseband fields: a write sends data as the field (n bytes: a fixed-length field's length, 0 for a
// bare command; any length for a field with a length byte or an ID the length table doesn't know; one for a codec
// register), a query the field's ID alone. Returns the bytes of the answer copied to out (at most cap and
// SCT_DMR_FIELD_MAX), 0 for a write's plain ACK. -1: not booted, a length the field doesn't have, the slot busy,
// refused or no answer in SCT_FIELD_WAIT_MS
int sct_board_field_io(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, bool query, uint8_t *out, uint8_t cap);
// A field of up to 4 bytes, MSB first
bool sct_board_field(uint8_t type, uint8_t id, uint32_t *val, bool write);

// True in a task inside sct_board_field_io: the packet the port sends is the field's, not the DMR engine's
bool sct_board_field_sending(void);

// board.chip_reg's baseband chips (debug link CHIP_REG): SCT_BOARD_CHIP the fields (page the packet TYPE, register the
// field ID; page SCT_BOARD_LOG_PAGE the report log: 1 logs the field ID's reports, 0 stops, register 0xFF every
// field), SCT_BOARD_CHIP_OPTION the bytes of DMR_CALL_OPTION. False for any other chip. chip_reg_bytes:
// SCT_BOARD_CHIP's fields of any length (n > 0 writes, n == 0 queries); -1 otherwise
#define SCT_BOARD_CHIP		5u
#define SCT_BOARD_CHIP_OPTION	6u
#define SCT_BOARD_LOG_PAGE	0xFFu
bool sct_board_chip_reg(uint8_t chip, uint8_t pg, uint8_t reg, uint32_t *val, bool write);
int sct_board_chip_reg_bytes(uint8_t chip, uint8_t pg, uint8_t reg, const uint8_t *data, uint8_t n, uint8_t *out,
			     uint8_t cap);

// The debug link's baseband lines (the board section's, after the board's own): the boot, the DMR engine, the PCM
// stream, the encoder's frames, the vocoder's play, voice frames through the MCU, the symbol ring, the NXDN image and the
// early transmission ends.
// A line a build or board lacks stays as a placeholder. False past the last
#define SCT_BOARD_VIEW_LINES	9u
bool sct_board_view_line(uint8_t i, char *buf, uint8_t len);
// Its sct_tx_early line alone, for a board without room for the rest
void sct_board_view_tx_early(char *buf, uint8_t len, const sct_board_t *b, const sct_dmr_stats_t *st);

// The RF chip's carrier, for the engine's sync search (port.rx_ready while there is one)
void sct_board_carrier(bool carrier);
bool sct_board_synced(void);

#if CONFIG_IMBE
// The P25 voice codec on the PCM stream (sct_dmr_pcm_run): a block's encode is too long for the modem task's poll, so
// a task of its own just below it, which the board creates. The port's .pcm_wake and .pcm_wait
void sct_board_vocoder_task(void *arg);
void sct_board_pcm_wake(void *ctx);
void sct_board_pcm_wait(void *ctx);
#endif

#if CONFIG_AIR
// The air modes' poll (air_tap_poll, then sct_air_poll): the soft modem, the framer and the mode's receive hooks take
// several ms a frame, too long to hold the chip's link, so a task (the board creates it, at the modem task's priority)
// and a lock of their own: the air tap's and sct_air's lock hooks
void sct_board_air_task(void *arg);
void sct_board_air_lock(void);
void sct_board_air_unlock(void);
// The symbol ring's calls for sct_air_cfg_t (sct_air.h), on a board with sct_board_t.ring: the chip in DMR receive with
// its demodulator free-running (sct_dmr_raw_rx), the reader on the link
bool sct_board_ring_start(uint16_t sym_rate, uint16_t gain, const air_sync_t *lead);
void sct_board_ring_stop(void);
uint16_t sct_board_ring_read(uint8_t *dibits, uint16_t max, uint32_t *t_us);
void sct_board_ring_flush(void);
#endif

// ---- A chip on SPI (sct_spi.h), on a platform with an SPI master (mcu_io.h's MCU_SPI_MASTER) ----
#if defined(MCU_SPI_MASTER)

typedef struct {
	mcu_gpio_t *port;
	uint16_t pin;
} sct_pin_t;

typedef struct {
	sct_pin_t nss, sck, miso, mosi;
	sct_pin_t power;		// high = on
	sct_pin_t reset;		// low = in reset
	sct_pin_t nmi, int0;		// the chip's NMI and INT0 inputs, held low; nmi's pulse starts the application
	sct_pin_t hobi, ready2;		// data waiting, packet waiting (inputs, pulled down)
	mcu_spi_t *spi;
	uint8_t af;			// the SPI pins' alternate function
	uint32_t max_hz;		// the chip's slave clock limit: the fastest divider step at or below it
} sct_spi_pins_t;

// The link's bus and lines from pins (one chip a radio: the pins are kept here), before sct_board_init
void sct_spi_board_link(sct_spi_t *link, const sct_spi_pins_t *pins);
// sct_host_t.reset, ctx the link: reset held, supply on, the SPI up, chip select high, NMI and INT0 low, then reset
// high 100 ms, low 100 ms and high: the chip runs its boot ROM, which greets (sct_host_boot waits for it) after a
// settle
void sct_spi_board_reset(void *ctx);
// sct_host_t.app_kick: the 20 ms NMI pulse that starts the application
void sct_spi_board_kick(void *ctx);
// sct_host_t.app_started, ctx the link: framed reads from here on, after the application's start
void sct_spi_board_started(void *ctx);
#endif

#endif
