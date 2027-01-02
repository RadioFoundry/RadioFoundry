// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV radio: the four QA4818-class chips as two superhets, side A (receive and transmit) and side B (receive
// only, the second receiver), analog FM and DMR.
//
// Receive on f: chip 2 (side A's LO) runs at f - 38.85 MHz when that is at least 300 MHz, else at f + 38.85 MHz, and
// chip 0 receives and demodulates at the 38.85 MHz IF. Side B is the same with chips 3 (LO) and 1 at a 38.55 MHz IF:
// with CONFIG_DUAL_WATCH it is the core's second receiver (hal_rx2.h) for an FM channel, so dual watch hears
// both channels at once; it is off otherwise, and while side A transmits. Its squelch is decided here, by the core's
// noise levels (radio_sm.h). The speaker takes side B's audio through the level device's second channel.
//
// Air band AM (CONFIG_AM_RX, 5.4): side B's hardware as a superhet into the KTMicro AM/FM receiver on PB6/PB7 (I2C),
// set up as follows. Chip 3 runs as the LO at f + 29.25 MHz with its output bit 6 set (the receiver's input from chip
// 3's mixer, inferred), the receiver demodulates AM at 29.25 MHz, and chips 0-2 are off. Its squelch readings become
// the RSSI and the AM squelch value, scaled so the core's levels open at the radio's usual points. The receiver's audio
// is muted unless the core gives the main side the speaker; how it reaches the speaker isn't known (both level device
// channels play it, inferred). Side B (dual watch) waits while AM is on.
//
// Broadcast FM (CONFIG_BCAST_FM, 5.4): the same receiver in its FM mode on its own input, chip 3's output bit 6 clear
// (inferred), as the board's hal_bcast_t (d578uv_bcast). It shares the receiver with AM, so the core's order decides:
// an air band channel's rx_am() comes before the broadcast receiver is switched off, and a broadcast channel switches
// it on without a channel receiver call, so power(true) takes the receiver back from AM and power(false) leaves an AM
// set-up alone. One level for both modes (kt_level). Side A keeps its last set-up, muted by the core, as the core
// expects; dual watch's side B runs on as with an FM channel.
//
// TX tones: the 1750 Hz burst (tx_tone) from chip 0's tone generator, DTMF (tx_dtmf) synthesized on PB9
// (tone_d578uv.c) into the chip's audio input pin, and APRS (d578uv_afsk) the same way; chip 0's output bit 0 mutes the
// microphone meanwhile (inferred).
//
// Transmit on f: both side A chips off, chip 0 retuned to f with its TX constants and drive, then keyed; the PA level is
// PA4's DAC from the factory calibration (NAND, 7), every level as the factory set it (tx_drive_level). TX is refused
// without a valid calibration block and outside the bands.
//
// DMR transmit: tx() keys chip 0 once with the digital set and it stays keyed until tx_off(); only the PA follows
// the bursts, from the baseband's burst line PD0 (EXTI 0, both edges) and a one-shot on TIM2 (pa_gate.h): the DAC and
// PE6 on 5.75 ms after PD0 rises, the DAC off 5 ms after it falls and PE6 800 us later, because the burst's modulation
// lags PD0 by that much. The core calls tx() before the call stack starts the modem's transmission, so the RF is keyed
// before the baseband gets DMR_CALL_SLOT with the transmit bit.
//
// Around the chips: the 8-bit shift register (PE3 data, PE4 clock) switches audio paths and the status LED, PE6 enables
// the transmitter, PA7 mutes the speaker, the two-wire level device on PA13/PA14 sets the speaker level (SWD is off
// while it is in use), and the serial device on PA5 (4-bit address, 8-bit data on the RF bus lines) holds the backlight
// level in its register 8 and values written once at start-up. What a shift register bit does is inferred.
#include "d578uv.h"
#include "duplex_frame.h"
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_key_listen.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#if CONFIG_BT
#include "bluetooth/bt_dev.h"
#endif
#if CONFIG_VOX
#include "audio/miclevel/miclevel.h"
#endif
#include "rf/rfbus/rfbus.h"
#include "rf/qa4818/qa4818.h"
#include "front_io.h"
#include "pa_gate.h"
#include "rf_plan.h"
#include "radio/mic_gain.h"
#include "radio/ref_trim.h"
#include "FreeRTOS.h"
#include "task.h"
#if CONFIG_DTMF
#include "hal_dtmf.h"
#endif
#if CONFIG_DUAL_WATCH
#include "radio/radio_sm.h"
#endif
#if CONFIG_AIR
#include "air/air_tap.h"
#endif
// The KTMicro receiver: air band AM and broadcast FM
#define KT_USED			(CONFIG_AM_RX || CONFIG_BCAST_FM)
#if KT_USED
#include "bcast/ktamfm/ktamfm.h"
#include "bus/i2c_gpio/i2c_gpio.h"
#endif
#if CONFIG_BCAST_FM
#include "bcast/rda5807m/rda5807m_hal.h"
#endif

// The two-wire speaker level device on the SWD pins. 0 leaves SWD on and the device at its power-on level
#ifndef D578UV_LEVEL_IC
#define D578UV_LEVEL_IC		1
#endif

#define UHF_FROM_HZ		D578UV_UHF_FROM_HZ
// Chip GPIO (0x25) at init: chip 0, chip 1
#define GPIO_A_INIT		0x0001u
#define GPIO_B_INIT		(0x0031u | GPIO_B_RX_TAP)	// side A's audio gate shut: audio_route() opens it
// Chip 0 GPIO bits: 3/6 side A's complementary band pair (UHF sets 3, VHF 6), 7/4 side B's (UHF sets 7, VHF 4; both
// clear with side B off); 5 set while transmitting above 300 MHz, cleared at TX end (inferred); 1 the fan, high = on:
// while transmitting or while the PA is hot (fan_poll), the radio's "Fan Open" menu setting "Both"; 2 the GPS module's
// supply, high = on (d578uv_gps_power); 0 set in receive and while a TX tone sounds, clear for
// the microphone: a microphone mute (inferred)
#define GPIO_BAND_A_MASK	0x0048u
#define GPIO_BAND_A_UHF		0x0008u
#define GPIO_BAND_A_VHF		0x0040u
#define GPIO_BAND_B_MASK	0x0090u
#define GPIO_BAND_B_UHF		0x0080u
#define GPIO_BAND_B_VHF		0x0010u
#define GPIO_MIC_MUTE		0x0001u
#define GPIO_TX_UHF		0x0020u
#define GPIO_FAN		0x0002u
#define GPIO_GPS		0x0004u
// Chip 3 output bit 6: set for AM, clear for the receiver's broadcast FM input (inferred, 5.4)
#define GPIO_LO_B_AM		0x0040u
// Chip 1 GPIO bit 1: set passes side A's RF chip audio toward the speaker, clear holds it off (measured on a radio)
#define GPIO_B_A_AUDIO		0x0002u
// Chip 1 GPIO bit 6: what PC0 (ADC channel 10, the receive tap, rxtap_d578uv.c) hears, ahead of the squelch and the
// speaker gate: set, side A's demodulated receive audio; clear, side B's, flat with side B off (both measured on a
// radio). Set in receive, cleared while transmitting, where crossband repeat sends side B's
#define GPIO_B_RX_TAP		0x0040u

// Shift register bits (roles inferred)
#define SR_BOOT			0x02u	// the Bluetooth module's supply, on from boot (bt_d578uv.c); off for a P25 or
					// NXDN transmission while the module serves no link (tx)
#define SR_RX_DEMOD		0x04u	// the baseband's receive source: set, chip 0's demodulator (side A, FM and DMR alike;
					// measured: with it clear the baseband hears nothing from chip 0); clear, chip 1's
					// (side B), for a DMR channel on chip 1 (inferred)
#define SR_LED_GREEN		0x08u	// the face's status LED, one bit a color (d578uv_status_led)
#define SR_LED_RED		0x10u
#define SR_LED_BLUE		0x20u
#define SR_RX_AUDIO		0x40u	// receive audio gate
#define SR_RX			(SR_BOOT | SR_RX_DEMOD | SR_RX_AUDIO)

// Calibration (7): the current one of two blocks, its UHF and VHF blocks cached, the rest read when needed
#define CAL_A			0x02F60000u
#define CAL_B			0x02F80000u
#define CAL_MARKS		0x1FFF8u	// AA AA 55 55 (superseded), then 55 55 AA AA (written)
#define CAL_UHF			0x000u
#define CAL_VHF			0x040u
#define CAL_BLOCK_LEN		0x20u
#define CAL_PWR_UHF		0x200u		// four 121-byte tables (Low..Turbo) every 0x80, 400-520 MHz in 1 MHz steps
#define CAL_PWR_VHF		0x400u		// four 45-byte tables every 0x40, 136-175 MHz in 1 MHz steps (then 220-225)
#define CAL_PWR_UHF_REF		0x28u
#define CAL_PWR_VHF_REF		9u
#define CAL_AGC_VHF_A		0x500u		// 25 entries, 2 MHz steps from 136 MHz
#define CAL_AGC_UHF_A		0x520u		// 25 entries, 5 MHz steps from 400 MHz
#define CAL_AGC_VHF_B		0x640u		// side B's, laid out as side A's
#define CAL_AGC_UHF_B		0x660u
#define CAL_AGC_VHF_REF		5u
#define CAL_AGC_UHF_REF		8u
// UHF / VHF block bytes
#define BLK_PWR			1u		// 1..4: DAC base Low..Turbo
#define BLK_DRIVE		5u		// 0x40 drive level
#define BLK_TONE_CTCSS		6u		// 0x51 level with CTCSS or none (the UHF block's, on both bands)
#define BLK_TONE_DCS		7u
#define BLK_AGC_A		8u
#define BLK_AGC_B		9u
#define BLK_DTMF_UHF		0x17u		// the 0x40 level for DTMF above 200 MHz (the UHF block's, as both below)
#define BLK_DTMF_VHF		0x18u
#define BLK_DRIVE_220		0x17u		// the VHF block's 0x40 drive level for 200-300 MHz (BLK_DRIVE elsewhere)
#define HZ_200			200000000u	// 200-300 MHz (the 1.25 m band): the VHF path with its own cells
// Without calibration: the receive gain code (no default known, INF)
#define GAIN_DEFAULT		0x50u

// The model by the update mode's name (rf_plan.h), read once in init(). The update mode takes the program flash from its
// start to our image (board.mk APP_BASE)
#define MCU_FLASH_START		0x08000000u
extern const uint8_t __app_base[];
static d578uv_model_t model;
static char model_name[D578UV_NAME_MAX];

const char *d578uv_model_name(void)
{
	return model_name;
}

static rfbus_3w_t bus_if, bus_lo;
static qa4818_t chip_if, chip_lo;	// chips 0 and 2

// Side B: chips 1 and 3, run by the radio task (the task of the core's tune() calls), for dual watch and the air band
#define SIDE_B_CHIPS		(CONFIG_DUAL_WATCH || CONFIG_AM_RX)
static rfbus_3w_t bus_b;		// chip 1 is kept in every build: its GPIO gates side A's audio (chip1_gpio)
static qa4818_t chip_b;
#if SIDE_B_CHIPS
static rfbus_3w_t bus_lo_b;
static qa4818_t chip_lo_b;
#endif
#if D578UV_RF_WX
#include "rf/wx4818n/wx4818n.h"
#include "wx_noise.h"
// Both RF chip classes (d578uv.h): each slot's class from the probe in d578uv_bus_init. A WX4818N slot's bus above
// takes that class's address format and its qa4818_t a bus that goes nowhere (init())
static uint8_t chip_kind[4];
static wx4818n_t wx[4];
static uint16_t wx_rev_b;		// chip 1's revision code (0x51) at init, for side B's IF
#define IS_WX(i)		(chip_kind[i] == D578UV_CHIP_WX)
#define IS_QA(i)		(!IS_WX(i))
#define CHIP_GPIO(i, qa, mask, val) (IS_WX(i) ? wx4818n_gpio_mask(&wx[i], mask, val) : qa4818_gpio(qa, mask, val))

uint8_t d578uv_chip_kind(uint8_t chip)
{
	return chip < 4u ? chip_kind[chip] : D578UV_CHIP_NONE;
}
#else
#define IS_WX(i)		false
#define IS_QA(i)		true
#define CHIP_GPIO(i, qa, mask, val) qa4818_gpio(qa, mask, val)
#endif
#if KT_USED
static ktamfm_t kt;
static bool kt_present;			// the receiver answered at init
static uint8_t kt_level_out = 0xFFu;	// the receiver's level as written; 0xFF unknown

#if CONFIG_BCAST_FM
static bool rda_present;		// no KTMicro, but an RDA5807 on its bus answered at init: broadcast FM only
static uint16_t rda_raw[3];		// its 0x02, 0x0A and 0x0B as the last status poll read them (diag)
static int8_t rda_heard = -1;		// its audio as last written: 1 on, 0 muted, -1 unknown
#define RDA_VOLUME		9u	// a fixed chip volume: the level device after it follows the knob
#else
#define rda_present		false
#endif

#if CONFIG_BCAST_FM
void d578uv_bc_raw(uint16_t r[3])
{
	for (unsigned i = 0; i < 3u; i++) {
		r[i] = rda_present ? rda_raw[i] : 0;
	}
}
#endif

const char *d578uv_bc_chip(void)
{
	return kt_present ? "kt" : rda_present ? "rda" : "no";
}
#endif
#if CONFIG_AM_RX
static bool am_on;			// rx_am() took a channel: side B's chips and the receiver are AM's
#define AM_ON			am_on
#else
#define AM_ON			false
#endif
#if CONFIG_BCAST_FM
static bool bc_on;			// the core powered the broadcast receiver: the receiver is in FM
static bool bc_audio;			// the core plays it
static bool bc_silent;			// the core's broadcast volume is 0
static uint32_t bc_khz;			// the frequency it is tuned to
static bool bc_a_off;			// side A's chips are off for it (bc_side_a_off); rx_setup() turns them on
#define BC_LO_KHZ		87500u	// the radio's band and default
#define BC_HI_KHZ		108000u
#define BC_HEARD		(bc_on && bc_audio && !transmitting)
#else
#define BC_HEARD		false
#endif

#if CONFIG_DUAL_WATCH
static TaskHandle_t b_task;
static bool b_on;			// tuned (tune() took a channel), running unless side A transmits
static bool b_audio;			// the core gives side B the speaker
static bool b_open;			// its squelch is open
static uint8_t b_close_polls;		// polls in a row above the close level
static uint32_t b_hz;
static int16_t b_trim;			// the reference trim side B was set up with (synth_hz)
static uint8_t b_bw;
static uint8_t b_squelch;
static subtone_t b_tone;
static bool b_inverted;		// its IF spectrum is reversed (side_rx()): the DCS polarity its decoder flags
static bool b_dmr;			// its channel is DMR: chip 1 only senses it, the baseband hears it through rx() (src_b)
static uint8_t b_dmr_threshold;		// ... its carrier, as dmr_threshold for chip 0
static rx2_status_t b_st = { .up = true };	// what status() gives other tasks
#define B_ON			b_on
#else
#define B_ON			false
#endif

static uint32_t cal_base;		// 0: none
static uint8_t cal_uhf[CAL_BLOCK_LEN], cal_vhf[CAL_BLOCK_LEN];

static radio_mode_t mode = RADIO_MODE_FM;
static uint32_t rx_hz;
static radio_bw_t rx_bw = RADIO_BW_25K;
static subtone_t rx_tone;
static bool have_rx;
static bool asleep;			// rx_sleep(true): side A's two chips off until rx_sleep(false) or the next set-up
// The baseband takes side B's chip 1, already on rx_hz (rx() to side B's DMR channel: dual watch's look there). Chip
// 0 is left as it was, on side A's channel: nothing is retuned either way, so no burst is lost to a retune
static bool src_b;
// Chip 0 is still set up for these (a_kept): the way back from src_b writes nothing to it
static bool a_kept;
static struct { uint32_t hz; radio_bw_t bw; bool digital; subtone_t tone; int16_t trim; } a_set;
static bool transmitting;
// Crossband repeat between FM and DMR: side B's audio through the baseband's encoder, and its decoded voice out in FM
#define XBAND_VOICE	(CONFIG_CROSSBAND && CONFIG_DMR && D578UV_RF_WX)
#if XBAND_VOICE
static bool voice_on;			// hal_rx2_t.voice sends: chip 0 transmits and `transmitting` stays false
#define VOICE_ON	voice_on
#else
#define VOICE_ON	false
#endif
// A DMR repeater (hal_rx2_t.duplex): the baseband goes on hearing side B through our own transmission, between its
// bursts on one band, all along on the other (duplex_frame.h). What is switched for it is known for the WX4818N class alone
#define DUPLEX			(CONFIG_SFR && CONFIG_DUAL_WATCH && D578UV_RF_WX)
#if DUPLEX
static bool duplex_next;		// the next DMR transmission runs so
static bool duplexing;			// one does
static volatile uint32_t frame_rise_us;	// hal_micros() at the last rise of the baseband's burst line in it
static volatile bool frame_seen;	// ... which was not long ago (fan_poll)
static bool duplex_fan;			// the fan as last set in it
#define DUPLEXING		duplexing
#else
#define DUPLEXING		false
#endif
static bool bt_supply_off;	// the Bluetooth module's supply held off (d578uv_bt_supply): sr_set leaves SR_BOOT clear
static uint8_t sr;			// the shift register's outputs
static bool main_audio;			// side A's audio to the speaker (audio())
// The squelch tail: when an FM carrier goes, the chip's noise reading takes a poll or two to rise, and the core's
// squelch held open on it for about 30 ms of loud noise (measured by microphone). Its signal flag and the RSSI fall at
// once, so while side A's FM audio plays they are read every FM_WATCH_MS (hal_radio_t.rx_watch), and once its squelch
// is open on a carrier (the flag seen) the read that says it's gone shuts side A's audio gate: about 8 ms of the noise
// is left. The core still closes the squelch on its own; the carrier back opens the gate again, and so does FM_LOST_MS
// without a close (the monitor, squelch 0: they hear the channel's noise after it)
#define FM_LOST_MS	150u
#define FM_DROP		20u	// raw RSSI steps, 0.5 dB each
#define FM_WATCH_MS	5u	// between reads while side A's FM audio plays
static bool a_carrier_seen;		// since side A's audio went on, the chip's signal flag was set
static uint32_t a_lost_ms;		// nonzero: when the carrier went and the gate shut
static uint16_t a_rssi_last;		// side A's raw RSSI at the last poll
// After a retune the chip's noise reading dips while it settles, and the squelch opened on it for a moment (heard on a
// radio: a burst of noise as side A was set to another channel): no carrier for RX_SETTLE_MS after each set-up, on
// either side
#define RX_SETTLE_MS	40u
static uint32_t rx_setup_ms;		// hal_millis() at side A's last receive set-up, 0 before any
#if CONFIG_DUAL_WATCH
static uint32_t b_setup_ms;		// ... side B's
#endif
static bool beeping;			// side A's chip sounds a beep instead of its receiver (beep_tone())
static bool beep_quiet;			// side A's level held at its lowest while a beep starts or stops
static uint16_t beep_hz;		// the beep sounding: its tone and the chip's gain, for a set-up during it
static uint8_t beep_gain = 0x40;	// until a beep sets it: the generator runs during a lead at the last level
#define TONE_WARM_MS	100		// rx_setup()'s silent first tone
static uint8_t level_a_want;		// the level code audio_route() gives side A
static bool dmr_heard;			// in DMR side A hears a signal (status()): no beep then (beep_tone())
static int16_t level_code_vol = -1;	// the speaker level code for the volume, -1 until the core sets one
static bool vol_zero;			// the volume (knob A) is 0: side A and the KTMicro receiver stay silent
static spk_hang_t amp_hang = { .beep_ms = SPK_HANG_BEEP_MS, .rx_ms = SPK_HANG_RX_MS };	// PA7 (spk_hang())
static int16_t level_code_b = -1;	// side B's level code from knob B, -1 until side B's poll reads it
static bool vol_b_zero;			// knob B is at 0: side B stays silent
static uint8_t vol_a_pct, vol_b_pct;	// knob A's percent (the core's volume) and knob B's
static uint8_t beep_pct = 100;		// the beep level setting's percent, the loudest a beep gets
static bool knobs_swapped;		// dual watch with chip 0 on side B: chip 0 takes knob B, chip 1 knob A
#if D578UV_LEVEL_IC
static int16_t level_last[2] = { -1, -1 };	// level codes written, side A and B; -1 = none
#endif
// The FM transmission tx() set up, for the tones: the voice drive word and its 0x51 level to restore
static uint32_t tx_hz;
static bool tx_wide;
static uint16_t tx_r40;
static uint8_t tx_level;
static bool tx_dcs;		// the FM transmission's tone is DCS: tx_tail() sends the turn-off
typedef enum { AUX_NONE, AUX_TONE, AUX_LINE } aux_t;	// AUX_LINE: PB9's audio (DTMF, APRS) on the input pin, or an air session
static aux_t aux;			// what replaces the microphone now
static uint8_t rx_threshold;		// RSSI below which a signal counts as lost
// DMR's carrier for CARRIER_READY: on the QA4818 the RSSI alone, this many raw steps (0.5 dB each) under
// rx_threshold. Its noise reading moved too little near the decode limit to serve. The chip's signal flag (its analog
// squelch: the RSSI over register 0x78 and the noise at most 0x4F's limit) stayed off for a bench call at -102 to -106
// dBm that the baseband decodes, so no DMR call below about -104 dBm was heard. At 446.125 MHz this is raw 92 (about
// -114 dBm); with no signal the RSSI read 82-87
#define DMR_CARRIER_BELOW	10u
static uint8_t dmr_threshold;

// ---- The RF bus: shared clock and data, one enable per chip ----

// The data pin's direction is set only when it changes: setting it (the port's control words under an interrupt mask)
// on every bit made a register write about 190 us, and the receive set-up after a DMR transmission 15 ms. Only frames
// touch it, and they hold the bus lock
static bool bus_data_driven;

static void bus_clk(bool v) { mcu_pin_write(PIN_RF_SCLK, v); }

static void bus_data_out(bool v)
{
	if (bus_data_driven) {
		mcu_pin_write(PIN_RF_SDIO, v);
	} else {
		mcu_pin_out(PIN_RF_SDIO, v, false);
		bus_data_driven = true;
	}
}

static void bus_data_release(void)
{
	mcu_pin_in(PIN_RF_SDIO, MCU_PULL_NONE);
	bus_data_driven = false;
}

static bool bus_data_in(void) { return mcu_pin_read(PIN_RF_SDIO); }
static void cs0(bool v) { mcu_pin_write(PIN_RF_CS0, v); }
static void cs1(bool v) { mcu_pin_write(PIN_RF_CS1, v); }
static void cs2(bool v) { mcu_pin_write(PIN_RF_CS2, v); }
static void cs3(bool v) { mcu_pin_write(PIN_RF_CS3, v); }

// The radio task drives the chips, but the backlight (the PA5 device) is set from the UI and start-up tasks: a frame
// keeps other tasks off the shared lines until it ends. The scheduler is held, not the interrupts: the DMR burst
// interrupt must not wait. The one interrupt that uses the bus (DUPLEX) sees a task on it and comes again
#if DUPLEX
static volatile uint8_t bus_tasks;	// frames of tasks under way, one inside the other
#endif
static uint32_t bus_lock(void)
{
	vTaskSuspendAll();
#if DUPLEX
	bus_tasks++;
	__DMB();
#endif
	return 0;
}

static void bus_unlock(uint32_t saved)
{
	(void)saved;
#if DUPLEX
	__DMB();
	bus_tasks--;
#endif
	(void)xTaskResumeAll();
}

// Fast (rfbus.h): the QA4818s are BK4819-class, and with the 1 us waits per half bit a register write took 124 us and
// the receive set-up after a DMR transmission 8 ms of a 30 ms window (a reply's next frame)
#define BUS_PINS(cs) { cs, bus_clk, bus_data_out, bus_data_release, bus_data_in, hal_delay_us, bus_lock, bus_unlock, \
		       hal_delay_ms, true }
static const rfbus_3w_pins_t pins_chip[4] = { BUS_PINS(cs0), BUS_PINS(cs1), BUS_PINS(cs2), BUS_PINS(cs3) };
#if DUPLEX
static const rfbus_3w_pins_t pins_frame = { cs0, bus_clk, bus_data_out, bus_data_release, bus_data_in, hal_delay_us, NULL,
					    NULL, hal_delay_ms, true };	// chip 0 for an interrupt: no lock
#endif

// The PA5 device: 4-bit address then 8 data bits, MSB first, data set while the clock is low
static void aux_write(uint8_t addr, uint8_t val)
{
	uint16_t frame = (uint16_t)((addr & 0xFu) << 8 | val);
	uint32_t s = bus_lock();
	mcu_pin_write(PIN_AUX_CS, false);
	hal_delay_us(1);
	for (int i = 11; i >= 0; i--) {
		mcu_pin_write(PIN_RF_SCLK, false);
		bus_data_out(((frame >> i) & 1u) != 0);
		hal_delay_us(1);
		mcu_pin_write(PIN_RF_SCLK, true);
		hal_delay_us(1);
	}
	mcu_pin_write(PIN_RF_SCLK, false);
	hal_delay_us(1);
	mcu_pin_write(PIN_AUX_CS, true);
	bus_unlock(s);
}

#if D578UV_RF_WX
#define PROBE_TRIES		101u	// rounds of both classes: an answering chip answers at once, the rest for a slow start
#define WX_GPIO_OUTPUTS		0x00FFu	// the outputs this board uses (bits 0-7 of the QA4818N's 0x25 have the same index)
#endif

void d578uv_bus_init(void)
{
	mcu_pin_out(PIN_RF_SCLK, false, false);
	bus_data_release();
	mcu_pin_out(PIN_RF_CS0, true, false);
	mcu_pin_out(PIN_RF_CS1, true, false);
	mcu_pin_out(PIN_RF_CS2, true, false);
	mcu_pin_out(PIN_RF_CS3, true, false);
	mcu_pin_out(PIN_AUX_CS, true, false);
	// After a reset in transmit (a crash, the watchdog) the chips keep their last set-up: board_rf_safe takes the PA's
	// lines but not the bus. Every chip off now, before the slow start-up (the baseband's boot, the NAND); the radio's
	// init sets them up again
#if D578UV_RF_WX
	// Which class each slot holds, once a boot (the start calls this again later), each slot probed alone and the
	// classes in turn, so either answers at once. The WX4818N's first: its writes (0x40 and up, address << 1) reach a
	// QA4818N as reads. The QA4818N's 0x7F write reaches a WX4818N as a read of 0x3F, its id reads as writes of 0x40,
	// which the WX4818N's init writes again
	static bool probed;
	for (uint8_t i = 0; i < 4 && !probed; i++) {
		rfbus_3w_t b, lb;
		rfbus_3w_attach(&b, &pins_chip[i]);
		rfbus_3w_attach_lsb(&lb, &pins_chip[i]);
		chip_kind[i] = D578UV_CHIP_NONE;
		for (unsigned t = 0; t < PROBE_TRIES; t++) {
			if (wx4818n_probe(&lb.bus, 1)) {
				chip_kind[i] = D578UV_CHIP_WX;
				break;
			}
			if (qa4818_probe(&b.bus, 1)) {
				chip_kind[i] = D578UV_CHIP_QA;
				break;
			}
		}
	}
	probed = true;
#endif
	for (uint8_t i = 0; i < 4; i++) {
#if D578UV_RF_WX
		if (IS_WX(i)) {
			rfbus_3w_t lb;
			rfbus_3w_attach_lsb(&lb, &pins_chip[i]);
			rfbus_write(&lb.bus, WX4818N_REG_RUN, WX4818N_RUN_OFF);
			continue;
		}
#endif
		rfbus_3w_t b;
		rfbus_3w_attach(&b, &pins_chip[i]);
		rfbus_write(&b.bus, QA4818_REG_ENABLE, QA4818_ENABLE_OFF);
	}
	// The RF chips' GPIO set before the baseband's boot, in this order; the boot works only with them (tested on a
	// radio). Side A's audio gate (GPIO_B_A_AUDIO) stays shut, so the chips' set-up isn't heard
	static const struct { uint8_t chip, reg; uint16_t v; } boot_gpio[] = {
		{ 0, 0x26, 0x0000 }, { 0, 0x27, 0x0000 }, { 0, 0x25, 0x0001 },
		{ 1, 0x26, 0x0000 }, { 1, 0x27, 0x0000 }, { 1, 0x25, 0x0031 }, { 1, 0x25, 0x00B1 },
		{ 3, 0x26, 0x1111 }, { 3, 0x27, 0x0011 }, { 3, 0x25, 0x0000 },
	};
	for (unsigned i = 0; i < sizeof boot_gpio / sizeof boot_gpio[0]; i++) {
#if D578UV_RF_WX
		// The output values alone (0x25), one output a write; 0x26 and 0x27 have no counterpart known
		if (IS_WX(boot_gpio[i].chip)) {
			if (boot_gpio[i].reg == QA4818_REG_GPIO) {
				rfbus_3w_t lb;
				wx4818n_t t;
				rfbus_3w_attach_lsb(&lb, &pins_chip[boot_gpio[i].chip]);
				wx4818n_attach(&t, &lb.bus, false);
				wx4818n_gpio_mask(&t, WX_GPIO_OUTPUTS, boot_gpio[i].v);
			}
			continue;
		}
#endif
		rfbus_3w_t b;
		rfbus_3w_attach(&b, &pins_chip[boot_gpio[i].chip]);
		rfbus_write(&b.bus, boot_gpio[i].reg, boot_gpio[i].v);
	}
}

// The radio's five levels (front_io.h); 0 at the core's power-off. The panel stays awake
void d578uv_backlight(uint8_t percent)
{
	aux_write(AUX_BACKLIGHT, backlight_code(percent));
}

// Once, at the board's start: again later it would turn the lit screen off
void d578uv_aux_init(void)
{
	aux_start(aux_write);
}

// ---- Shift register: 8 bits LSB first, PE5 held high (no latch pulse) ----

static void sr_pause(void)
{
	for (volatile int d = 0; d < 4; d++) {
	}
}

// The 8 clocks, the lines already outputs. A leaf of its own: board_rf_safe sits under every task's deepest chain
static void sr_clock(uint8_t v)
{
	for (int i = 0; i < 8; i++) {
		mcu_pin_write(PIN_SR_CLK, false);
		mcu_pin_write(PIN_SR_DATA, ((v >> i) & 1u) != 0);
		sr_pause();
		mcu_pin_write(PIN_SR_CLK, true);
		sr_pause();
	}
	mcu_pin_write(PIN_SR_CLK, false);
}

static void sr_shift(uint8_t v)
{
	mcu_pin_out(PIN_SR_DATA, false, false);
	mcu_pin_out(PIN_SR_CLK, false, false);
	sr_clock(v);
	mcu_pin_in(PIN_SR_DATA, MCU_PULL_DOWN);
	mcu_pin_in(PIN_SR_CLK, MCU_PULL_DOWN);
}

#if DUPLEX
static volatile uint8_t sr_tasks;	// as bus_tasks, for this register's lines
#endif

static void sr_set(uint8_t set, uint8_t clear)
{
	if (bt_supply_off) {
		set &= (uint8_t)~SR_BOOT;	// every caller (receive set-up, the end of a transmission) keeps it off
	}
#if DUPLEX
	sr_tasks++;
	__DMB();
#endif
	uint8_t v = (uint8_t)((sr & ~clear) | set);
	if (v != sr) {
		sr = v;
		sr_shift(v);
	}
#if DUPLEX
	__DMB();
	sr_tasks--;
#endif
}

// The core's LEDs on the face's status LED
void d578uv_status_led(uint8_t which, bool on)
{
	uint8_t bit = which == LED_RED ? SR_LED_RED : which == LED_GREEN ? SR_LED_GREEN : SR_LED_BLUE;
	sr_set(on ? bit : 0, on ? 0 : bit);
}

// Before the rail comes up: the speaker amplifier muted (its line floats from the reset) and the shift register's
// outputs off, the receive audio gate among them, but the Bluetooth module's supply on
void d578uv_audio_off(void)
{
	mcu_pin_out(PIN_SPK_MUTE, true, false);
	mcu_pin_out(PIN_SR_LATCH, true, false);
	sr = SR_BOOT;
	sr_shift(sr);
}

// The standby (power_d578uv.c): every shift register output off
void d578uv_outputs_off(void)
{
	sr_set(0, 0xFFu);
}

#if CONFIG_BT
// No audio path live: not keyed, no receive audio to the speaker. The module loads the microphone line: its supply or
// state changes only then, so a level never moves under a transmission or a call
static bool bt_quiet(void)
{
	bool quiet = !transmitting && !VOICE_ON && !main_audio;
#if CONFIG_DUAL_WATCH
	quiet = quiet && !(b_audio && b_open);
#endif
	return quiet;
}

bool d578uv_bt_quiet(void)
{
	return bt_quiet();
}

uint8_t d578uv_bt_radio_audio(void)
{
	bool rx = main_audio;
#if CONFIG_DUAL_WATCH
	rx = rx || (b_audio && b_open);
#endif
	return transmitting ? BT_RADIO_TX : rx ? BT_RADIO_RX : BT_RADIO_IDLE;
}

// The Bluetooth module's supply (and the APRS add-on board's), from the input task (bt_d578uv.c); false, not now
// (bt_quiet): the caller asks again. In a critical section: the radio task, of higher priority, also writes the
// register, and a write it preempted would shift out a stale image
bool d578uv_bt_supply(bool on)
{
	taskENTER_CRITICAL();
	bool done = bt_quiet();
	if (done) {
		bt_supply_off = !on;
		sr_set(on ? SR_BOOT : 0, on ? 0 : SR_BOOT);
	}
	taskEXIT_CRITICAL();
	return done;
}
#endif

// ---- Speaker level device (PA13 data, PA14 clock) ----

#if D578UV_LEVEL_IC
#define LEVEL_SEL_A		2u
#define LEVEL_SEL_B		3u

static void level_pins(bool data, bool clk)
{
	mcu_pin_write(PIN_LEVEL_DATA, data);
	mcu_pin_write(PIN_LEVEL_CLK, clk);
	hal_delay_us(2);
}

static void level_bit(bool one)
{
	if (one) {
		level_pins(true, false);
		level_pins(true, true);
		level_pins(false, true);
		level_pins(false, false);
	} else {
		level_pins(false, false);
		level_pins(false, true);
		level_pins(false, false);
	}
}

// Channel select (2 bits) and level (7 bits), LSB first, then a 1 and the stop pattern
static void level_write(uint8_t sel, uint8_t code)
{
	level_pins(false, false);
	for (int i = 0; i < 2; i++) {
		level_bit(((sel >> i) & 1u) != 0);
	}
	level_pins(false, false);
	for (int i = 0; i < 7; i++) {
		level_bit(((code >> i) & 1u) != 0);
	}
	level_pins(true, false);
	level_bit(true);
	level_pins(true, true);
	level_pins(true, false);
	level_pins(false, false);
}

// Level 1..32 to the device's code: an attenuation index (0 = loudest), as 2 fine and 5 coarse bits
static const uint8_t level_index[33] = {
	44, 42, 40, 38, 36, 34, 32, 30, 29, 28, 27, 26, 25, 24, 23, 22, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7,
	6, 4, 0,
};

static uint8_t level_code_at(uint8_t i)
{
	return (uint8_t)((3u - i % 4u) << 5 | (21u - i / 4u));
}

// The attenuation index of a code (code 0 is 87, the most)
static uint8_t level_index_of(uint8_t code)
{
	return (uint8_t)((21u - (code & 0x1Fu)) * 4u + 3u - (code >> 5));
}

static uint8_t level_code(uint8_t level)
{
	if (level == 0) {
		return 0;
	}
	return level_code_at(level_index[level > 32 ? 32 : level]);
}
#endif

// Side (0 = A, 1 = B) at level code, skipped when unchanged
static void level_set(uint8_t side, uint8_t code)
{
#if D578UV_LEVEL_IC
	if (code == level_last[side]) {
		return;
	}
	level_last[side] = code;
	level_write(side != 0 ? LEVEL_SEL_B : LEVEL_SEL_A, code);
#else
	(void)side;
	(void)code;
#endif
}

// Side A to code one attenuation step per write (about 80 us each, 5-6 ms over the whole range). A beep's tone starts
// and stops at full strength whatever the RF chip's gains (its tone gain spans 8 dB, its AF gains sit at their
// lowest), and that edge was the tick at a beep's start (measured by microphone with the speaker path held open)
static void level_fade(uint8_t code)
{
#if D578UV_LEVEL_IC
	if (level_last[0] < 0) {
		level_set(0, code);
		return;
	}
	uint8_t i = level_index_of((uint8_t)level_last[0]), to = level_index_of(code);
	while (i != to) {
		i = i < to ? i + 1u : i - 1u;
		level_set(0, level_code_at(i));
	}
#else
	(void)code;
#endif
}

#if CONFIG_DUAL_WATCH
static bool b_heard(void)
{
	return b_on && b_audio && b_open && !transmitting && !AM_ON;
}
void d578uv_side_b_state(bool *busy, bool *audio)
{
	*busy = b_on && b_open && !transmitting;
	*audio = b_heard();
}
#else
static bool b_heard(void) { return false; }
void d578uv_side_b_state(bool *busy, bool *audio)
{
	*busy = false;
	*audio = false;
}
#endif

static bool chips_ready;	// init() has set chip 0 up: its output register can be written

static void chip1_gpio(uint16_t mask, uint16_t val)
{
	uint32_t s = bus_lock();
	CHIP_GPIO(1, &chip_b, mask, val);
	bus_unlock(s);
}

// The speaker's sources. Chip 1's GPIO bit 1 is the gate on side A's RF chip audio: FM while the squelch is open, a
// beep, the KTMicro receiver. The level device follows each side's knob and isn't the mute (its lowest code still
// passes audio, and a jump from it clicks: both measured on a radio), so side A's channel stays at the volume unless
// side B plays with side A shut. PA7 turns the amplifier on only while something plays (side A's audio, side B, a beep,
// the KTMicro receiver) and a knob is up: a hiss that doesn't follow the volume came from the speaker with the gate shut
// and no hand mic connected (heard on a radio), and switching it at the squelch's edges or for a beep adds no click
// (measured by microphone, the same as with it held on). The main receiver's calls win: the core gives side B the speaker
// only while side A is quiet. In AM, and while broadcast FM plays, both channels take the volume (which one carries
// the KTMicro receiver isn't known)
#if D578UV_LEVEL_IC
// A beep's level: the beep level setting, but no louder than the louder knob, so a beep follows the volume down and
// still sounds with only side B's knob up. The chip's tone runs at full gain (beep_tone()); this level sets it
static uint8_t beep_level_code(void)
{
	uint8_t knob = vol_a_pct > vol_b_pct ? vol_a_pct : vol_b_pct;
	uint8_t pct = beep_pct < knob ? beep_pct : knob;
	return level_code((uint8_t)((pct * 32u + 50u) / 100u));
}
#endif

static void audio_route(void)
{
	bool b = b_heard();
	bool kt_out = (AM_ON && main_audio) || BC_HEARD;
	// Each side's knob sets its level (knob A the core's volume, knob B read in side B's poll), by the side each
	// receiver is on: with chip 0 on side B (knobs_swapped) chip 0 takes knob B and chip 1 knob A. The KTMicro
	// receiver takes knob A's on both channels
	bool swap = knobs_swapped && level_code_b >= 0 && !kt_out;
	int16_t code_a = swap ? level_code_b : level_code_vol;
	int16_t code_b = swap ? level_code_vol : kt_out || level_code_b < 0 ? level_code_vol : level_code_b;
	bool zero_a = swap ? vol_b_zero : vol_zero;
	bool zero_b = swap ? vol_zero : level_code_b < 0 ? vol_zero : vol_b_zero;
	// In DMR side A's RF chip audio is the demodulator's 4FSK, which the gate keeps off the speaker but for a beep or
	// the KTMicro receiver; the baseband's voice reaches the speaker without it
	// A beep's silent lead (beep_tone(): the chip's output held silent) opens the gate and powers the amplifier ahead
	// of the tone, so the amplifier comes on with its input held and settles before anything sounds
	bool lead = beep_hz != 0 && !beeping;
	bool a_rf = beeping || lead || kt_out || (mode != RADIO_MODE_DMR && main_audio && a_lost_ms == 0);
	if (level_code_vol >= 0) {
		level_a_want = a_rf || !b ? (uint8_t)code_a : 0;
#if D578UV_LEVEL_IC
		if (beeping || lead) {
			level_a_want = beep_level_code();
		}
#endif
		level_set(0, beep_quiet ? 0 : level_a_want);
		level_set(1, (b || kt_out) && code_b >= 0 ? (uint8_t)code_b : 0);
	}
	bool b_loud = b && !zero_b;
	// A beep sounds while either knob is up (beep_level_code())
	bool beep_loud = (beeping || lead) && !(vol_zero && vol_b_zero);
	bool want = !spk_amp_off(transmitting, beeping || lead || kt_out || main_audio || b, !zero_a || b_loud || beep_loud);
	bool amp = spk_hang(&amp_hang, want, beeping || lead, !transmitting && (!vol_zero || beep_loud), hal_millis());
	// Off before the gate shuts, on after it opens: the gate never switches with the amplifier coming on or going off
	if (!amp) {
		mcu_pin_write(PIN_SPK_MUTE, true);
	}
	if (chips_ready && !transmitting) {
		chip1_gpio(GPIO_B_A_AUDIO, a_rf ? GPIO_B_A_AUDIO : 0);
	}
	if (amp) {
		mcu_pin_write(PIN_SPK_MUTE, false);
	}
}

// Every status poll: the amplifier off once its hang has run out (with a hang: front_io.h)
static void amp_service(void)
{
	if (amp_hang.hanging && (int32_t)(hal_millis() - amp_hang.until) >= 0) {
		audio_route();
	}
}

static void volume(uint8_t percent)
{
	vol_zero = percent == 0;
#if D578UV_LEVEL_IC
	if (percent > 100) {
		percent = 100;
	}
	vol_a_pct = percent;
	level_code_vol = level_code((uint8_t)((percent * 32u + 50u) / 100u));
#else
	(void)percent;
#endif
	audio_route();
}

// ---- Calibration ----

static bool cal_read(uint32_t off, void *buf, uint32_t len)
{
	// The factory wrote the calibration's first page with the chip's ECC off: it reads back as an ECC failure
	// (measured on a radio, both blocks), so the failure is passed on
	return cal_base != 0 && nand_store_read_any(cal_base + off, buf, len, NULL);
}

static bool cal_current(uint32_t base)
{
	uint8_t m[8];
	if (!nand_store_read(base + CAL_MARKS, m, sizeof(m))) {
		return false;
	}
	bool superseded = m[0] == 0xAA && m[1] == 0xAA && m[2] == 0x55 && m[3] == 0x55;
	bool written = m[4] == 0x55 && m[5] == 0x55 && m[6] == 0xAA && m[7] == 0xAA;
	return written && !superseded;
}

static uint8_t cal_byte(uint32_t off, bool *ok)
{
	uint8_t b = 0;
	if (!cal_read(off, &b, 1)) {
		*ok = false;
	}
	return b;
}

// The WX4818N's own calibration block (from #291): 0x30 bytes at CAL_WX in the calibration copy,
// 16-bit little-endian words (the chip's transmit drive by band, the tone levels), the byte at 0x2E 'U' when valid.
// Kept as wx_tx_cal (wx4818n_board_t.tx_cal) and shown on the diagnostics line
#define CAL_WX			0x680u
#define CAL_WX_VALID		0x2Eu
#if D578UV_RF_WX
static uint16_t wx_tx_cal[WX4818N_CAL_WORDS];
#endif

static void cal_load(void)
{
	cal_base = 0;
	if (!nand_store_ready()) {
		return;
	}
	uint32_t base = cal_current(CAL_A) ? CAL_A : cal_current(CAL_B) ? CAL_B : 0;
	if (base == 0) {
		return;
	}
	cal_base = base;
	if (!cal_read(CAL_UHF, cal_uhf, CAL_BLOCK_LEN) || !cal_read(CAL_VHF, cal_vhf, CAL_BLOCK_LEN)) {
		cal_base = 0;
		return;
	}
#if D578UV_RF_WX
	{
		uint8_t w[2u * (WX4818N_CAL_WORDS - 1u)], mark = 0;
		bool got = cal_read(CAL_WX, w, sizeof(w)) && cal_read(CAL_WX + CAL_WX_VALID, &mark, 1);
		for (uint32_t i = 0; i < WX4818N_CAL_WORDS - 1u; i++) {
			wx_tx_cal[i] = (uint16_t)(w[2u * i] | (w[2u * i + 1u] << 8));
		}
		wx_tx_cal[WX4818N_CAL_VALID] = got && mark == 'U' ? 1u : 0u;
	}
#endif
	// 1.25 m transmits only where the factory calibrated the PA for it: a radio built without the band receives
	// there through filters made for 2 m, and its PA isn't matched for 220
	uint8_t low[6], mid[6];
	bool ok = true;
	for (uint32_t i = 0; i < 6u; i++) {
		low[i] = cal_byte(CAL_PWR_VHF + 39u + i, &ok);
		mid[i] = cal_byte(CAL_PWR_VHF + 0x40u + 39u + i, &ok);
	}
	d578uv_band_220_tx(ok && pa_220_calibrated(low, mid));
}

uint32_t d578uv_tx_hz(void)
{
	return tx_hz;
}

// The WX4818N's transmit words (drive by band, CTCSS level, DCS level) for the diagnostics line; false: none read
bool d578uv_wx_cal(uint16_t out[5])
{
#if D578UV_RF_WX
	for (uint32_t i = 0; i < 5u; i++) {
		out[i] = wx_tx_cal[i];
	}
	return wx_tx_cal[WX4818N_CAL_VALID] != 0;
#else
	(void)out;
	return false;
#endif
}

char d578uv_cal_copy(uint8_t *fqca)
{
	*fqca = cal_base != 0 ? cal_uhf[0] : 0;	// BLK_FQCA
	return cal_base == CAL_A ? 'A' : cal_base == CAL_B ? 'B' : 0;
}

// ---- The PA5 device's trims from the calibration (5.5, rf_plan.h) ----
#define AUX_FQCA		0x1u	// the UHF block's byte 0 ("FQCA"), after every side A trim
#define AUX_TRIM_B		0x2u	// side B's fixed trim: the air band's, side B's band's, broadcast FM's, else 0
#define AUX_TRIM_TX		0x4u	// by the TX band and power, at each key-up
#define AUX_TRIM_A_FIX		0x6u	// side A's fixed trim, by band
#define AUX_TRIM_A		0xAu	// side A's trim, interpolated over the frequency
#define AUX_TRIM_B_TABLE	0xCu	// side B's interpolated trim: the air band's, side B's frequency's, else 0
#define BLK_FQCA		0x00u
#define BLK_TRIM_A		0x0Au	// 0x0A..0x0C: side A's three points
#define BLK_TRIM_A_FIX		0x10u
#define BLK_TRIM_B		0x11u
#define BLK_TRIM_B_PTS		0x0Du	// 0x0D..0x0F: side B's three points
#define BLK_TRIM_TX		0x16u
#define BLK_TRIM_AM		0x1Bu	// the UHF block's 0x1B..0x1D: the air band's three points; the VHF block's: register 2

// After each side A retune, in this order: register 6 by band, 0xA interpolated over the tuned frequency (UHF above 300
// MHz, the VHF block's 220 MHz cells from 200 MHz), then FQCA. Without a calibration block the start-up's 0s stay. The
// cells take the frequency as tuned, before any reference trim
static void trims_a(uint32_t hz)
{
	if (cal_base == 0) {
		return;
	}
	uint32_t f = hz / 10u;
	aux_write(AUX_TRIM_A_FIX, (f >= F10(300) ? cal_uhf : cal_vhf)[BLK_TRIM_A_FIX]);
	aux_write(AUX_TRIM_A, trim_lookup((f > F10(300) ? cal_uhf : cal_vhf) + BLK_TRIM_A, f, f >= F10(200)));
	aux_write(AUX_FQCA, cal_uhf[BLK_FQCA]);
}

#if CONFIG_AM_RX || CONFIG_BCAST_FM || CONFIG_DUAL_WATCH
static void trims_b(void);
#endif

// The receive gain code for hz on a side: the band's AGC base plus the AGC table's reference entry minus this
// frequency's. Side B has its own bases and tables (its use of them is inferred from the calibration's layout)
static uint8_t rx_gain_code(uint32_t hz, bool side_b)
{
	if (cal_base == 0) {
		return GAIN_DEFAULT;
	}
	bool ok = true;
	uint8_t code;
	uint8_t blk = side_b ? BLK_AGC_B : BLK_AGC_A;
	if (hz > UHF_FROM_HZ) {
		uint32_t t = side_b ? CAL_AGC_UHF_B : CAL_AGC_UHF_A;
		uint32_t idx = hz >= 400000000u ? (hz - 400000000u) / 5000000u : 0;
		code = (uint8_t)(cal_uhf[blk] + cal_byte(t + CAL_AGC_UHF_REF, &ok) - cal_byte(t + (idx < 25 ? idx : 24), &ok));
	} else {
		uint32_t t = side_b ? CAL_AGC_VHF_B : CAL_AGC_VHF_A;
		// 2 MHz cells: 0-19 from 136 MHz, 20-24 from 220 MHz
		uint32_t idx = hz >= HZ_200 ? (hz >= 220000000u ? 20u + (hz - 220000000u) / 2000000u : 20u) :
			       hz >= 136000000u ? (hz - 136000000u) / 2000000u : 0;
		uint32_t top = hz >= HZ_200 ? 24u : 19u;
		code = (uint8_t)(cal_vhf[blk] + cal_byte(t + CAL_AGC_VHF_REF, &ok) - cal_byte(t + (idx < top ? idx : top), &ok));
	}
	return ok ? code : GAIN_DEFAULT;
}

// The PA DAC value (8 bits; the DAC gets it << 4) for power level p on hz: the level's base plus the power table's
// entry for hz minus its reference entry. 0 when the calibration can't say
static uint8_t tx_dac(uint32_t hz, uint8_t p)
{
	if (cal_base == 0 || p > 3) {
		return 0;
	}
	bool uhf = hz > UHF_FROM_HZ;
	const uint8_t *blk = uhf ? cal_uhf : cal_vhf;
	uint32_t table, idx, ref;
	if (uhf) {
		if (hz < 400000000u || hz >= 521000000u) {
			return 0;
		}
		table = CAL_PWR_UHF + 0x80u * p;
		idx = (hz - 400000000u) / 1000000u;
		ref = CAL_PWR_UHF_REF;
	} else if (hz >= HZ_200) {
		if (hz < 220000000u || hz >= 226000000u) {
			return 0;
		}
		table = CAL_PWR_VHF + 0x40u * p;
		idx = 39u + (hz - 220000000u) / 1000000u;	// cells 39-44
		idx = idx > 44u ? 44u : idx;
		ref = CAL_PWR_VHF_REF;
	} else {
		if (hz < 136000000u || hz >= 176000000u) {
			return 0;
		}
		table = CAL_PWR_VHF + 0x40u * p;
		idx = (hz - 136000000u) / 1000000u;
		ref = CAL_PWR_VHF_REF;
	}
	bool ok = true;
	uint8_t v = (uint8_t)(blk[BLK_PWR + p] + cal_byte(table + idx, &ok) - cal_byte(table + ref, &ok));
	return ok ? v : 0;
}

// The PA drive override (hal_radio_t.tx_drive, power calibration): the DAC word for the next transmission instead of
// its level's, 0 = the level's. tx() takes it, tx_off() clears it
static volatile uint16_t drive_next;

// The level transmitted for level on hz: 200-300 MHz has only the two lowest, so the higher ones give the second
static uint8_t band_level(uint32_t hz, uint8_t level)
{
	return hz >= HZ_200 && hz <= UHF_FROM_HZ && level > 1u ? 1u : level;
}

// hal_radio_t.tx_drive_level: the DAC word (12 bits) for a level at hz (pa_drive); 0 without calibration there
static uint16_t tx_drive_level(uint32_t hz, uint8_t level)
{
	level = band_level(hz, level);
	return pa_drive(level, tx_dac(hz, level));
}

static bool tx_drive(uint16_t drive)
{
	if (drive > 0xFFFu) {
		return false;
	}
	drive_next = drive;
	return true;
}

// The PA drive sweep (radio/pa_sweep.h): the top level's drive at the FM transmission's frequency, 0 when not
// transmitting FM; the DAC moves at once and stays where the sweep leaves it until tx_off()
static uint16_t fm_top;

static uint16_t tx_drive_top(void)
{
	return fm_top;
}

static bool tx_drive_now(uint16_t drive)
{
	if (fm_top == 0u || drive > 0xFFFu) {
		return false;
	}
	mcu_dac_write(0, drive);
	return true;
}

// ---- Chip 0's outputs ----

// The reference trim (hal_radio_t.ref_trim, radio-features.md 6.1): no reference control is known, so each synthesizer
// is programmed at f x (1 + trim): side A's and B's LOs, the air band LO and the transmitter. The IF chips keep their IF:
// every chip runs from the one reference, so the IF's share of the error cancels
static volatile int16_t trim_ppb;

static uint32_t synth_hz(uint32_t hz)
{
	return ref_trim_tune_hz(hz, trim_ppb);
}

#if CONFIG_REF_TRIM
// Taken at the next tune, so the RF chips' bus stays the radio task's: true asks the core for one
static bool ref_trim(int16_t ppb)
{
	trim_ppb = ppb;
	return true;
}
#endif

#if CONFIG_VOX
// The microphone meter for VOX (hal_power_t.mic_level): chip 0's voice amplitude (0x64), the input of the chip's own
// VOX detector in the BK4819 register map the QA4818 follows (inferred). Its scale is taken as
// 11 bits, the detector's thresholds' width. The radio task reads it while a reader has asked within MIC_METER_MS, with
// chip 0 on in FM; in receive the microphone mute (GPIO bit 0) is lifted for it. Any task reads the last level
#define MIC_METER_MS		1000u
#define MIC_AMP_MAX		0x7FFu
#define MIC_AMP_BITS		11u
static volatile uint32_t mic_asked_ms;
static volatile uint8_t mic_lvl;
static bool mic_rx_open;		// receiving with the microphone mute lifted for the meter

uint8_t d578uv_mic_level(void)
{
	uint32_t now = hal_millis();
	mic_asked_ms = now != 0 ? now : 1;
	return mic_lvl;
}

static bool mic_meter(void)
{
	uint32_t t = mic_asked_ms;
	return t != 0 && hal_millis() - t < MIC_METER_MS;
}
#endif

// The radio task and the GPS task both change chip 0's output register: each read-modify-write of its shadow runs
// under the bus lock, so neither loses the other's bits
static void chip0_gpio(uint16_t mask, uint16_t val)
{
	uint32_t s = bus_lock();
	CHIP_GPIO(0, &chip_if, mask, val);
	bus_unlock(s);
}

static bool fan_hot;		// the PA's temperature has reached the fan's on point (fan_poll)

// The fan's thresholds on the PA6 sensor's average of four readings: on from 0x3E0, off again at 0x364 and below
#define FAN_HOT_ON		0x3E0u
#define FAN_HOT_OFF		0x364u

bool d578uv_fan_on(void)
{
#if DUPLEX
	if (duplexing) {
		return duplex_fan;
	}
#endif
	return transmitting || VOICE_ON || fan_hot;
}

#if DUPLEX
// A repeater stays keyed between its calls: its fan runs while it sends and for FAN_AFTER_US, else by the temperature
#define FAN_AFTER_US		10000000u
static void fan_duplex(void)
{
	if (frame_seen && hal_micros() - frame_rise_us >= FAN_AFTER_US) {
		frame_seen = false;
	}
	bool on = fan_hot || frame_seen;
	if (on != duplex_fan) {
		duplex_fan = on;
		chip0_gpio(GPIO_FAN, on ? GPIO_FAN : 0);
	}
}
#endif

// The radio task, with each status poll: the fan follows the temperature while receiving; while transmitting it
// stays on (the key-up sets it)
static void fan_poll(void)
{
#if DUPLEX
	if (duplexing) {
		fan_duplex();
	}
#endif
	uint32_t sum = 0;
	for (int i = 0; i < 4; i++) {
		sum += mcu_adc_read(ADC_PA_TEMP);
	}
	uint32_t v = sum / 4u;
	bool hot = fan_hot ? v > FAN_HOT_OFF : v >= FAN_HOT_ON;
	if (hot == fan_hot) {
		return;
	}
	fan_hot = hot;
	uint32_t s = bus_lock();
	if (chips_ready && !transmitting && !VOICE_ON) {
		CHIP_GPIO(0, &chip_if, GPIO_FAN, hot ? GPIO_FAN : 0);
	}
	bus_unlock(s);
}

#if CONFIG_GPS
static bool gps_power;		// the GPS module's enable as last asked, applied once the chips are ready

void d578uv_gps_power(bool on)
{
	uint32_t s = bus_lock();
	gps_power = on;
	if (chips_ready) {
		CHIP_GPIO(0, &chip_if, GPIO_GPS, on ? GPIO_GPS : 0);
	}
	bus_unlock(s);
}
#endif

// ---- Receive and transmit ----

// Side A's band pair; side B's is b_band_bits()
static void band_bits(uint32_t hz)
{
	chip0_gpio(GPIO_BAND_A_MASK, hz >= UHF_FROM_HZ ? GPIO_BAND_A_UHF : GPIO_BAND_A_VHF);
}

static superhet_tone_t chip_tone(uint8_t type)
{
	switch (type) {
	case TONE_CTCSS:
		return SUPERHET_TONE_CTCSS;
	case TONE_DCS:
		return SUPERHET_TONE_DCS;
	case TONE_DCS_INV:
		return SUPERHET_TONE_DCS_INV;
	default:
		return SUPERHET_TONE_NONE;
	}
}

static void pa_off(void)
{
	mcu_pin_write(PIN_TX_ENABLE, false);
	mcu_dac_write(0, 0);
}

#if CONFIG_DMR
// ---- DMR: the PA per burst (pa_gate.h) ----

#define BURST_LINE		(1u << 0)		// EXTI 0: PD0
#define BURST_TIM_N		2u			// TIM2 (the GD32 manual's TIMER1)
#define BURST_TIMER		MCU_TIM(BURST_TIM_N)
// Above the RTOS's syscall level: the handlers make no RTOS calls, and a critical section mustn't delay the PA edge
#define BURST_IRQ_PRIORITY	3

// The guard: true from the key-up until tx_off(). The handlers read it before switching anything on, so once it is
// false (tx_off, board_rf_safe) a late edge or timer can only switch the PA off
static volatile bool burst_keyed;
static volatile uint16_t burst_dac;	// the DAC word while a burst goes out
static volatile uint32_t burst_count;	// rising edges while keyed (diag_d578uv.c)
static volatile uint32_t burst_edges;	// level changes of the burst line seen, never reset (the modem's burst_edges)
static bool burst_level;
static pa_phase_t burst_phase;		// the handlers' (one priority, so neither interrupts the other)
static uint32_t burst_refused;		// key-ups refused with the burst line high (pa_gate_can_key)
// The receiver's way back after a DMR transmission: hal_micros() at the last burst line fall while keyed (0 none
// yet), and from it to tx_off() and to the end of its receive set-up. A reply can come 30 ms after the last burst
static volatile uint32_t burst_fall_us;
static uint32_t rx_back_us[2];

static void burst_timer_stop(void)
{
	MCU_TIM_CR1(BURST_TIMER) &= ~MCU_TIM_CR1_CEN;
	MCU_TIM_SR(BURST_TIMER) = 0;
}

// The one-shot from now: the period loaded at once (UG, which URS keeps from interrupting)
static void burst_timer_start(uint16_t us)
{
	MCU_TIM_CR1(BURST_TIMER) &= ~MCU_TIM_CR1_CEN;
	MCU_TIM_ARR(BURST_TIMER) = us - 1u;
	MCU_TIM_EGR(BURST_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(BURST_TIMER) = 0;
	MCU_TIM_CR1(BURST_TIMER) |= MCU_TIM_CR1_CEN;
}

// From the handlers and, with them masked, the task: plain register writes
static void burst_apply(pa_gate_t a)
{
	switch (a) {
	case PA_GATE_ON:
		mcu_dac0_put(burst_dac);
		mcu_pin_write(PIN_TX_ENABLE, true);
		break;
	case PA_GATE_DOWN:
		mcu_dac0_put(0);
		break;
	case PA_GATE_OFF:
		burst_timer_stop();
		mcu_dac0_put(0);
		mcu_pin_write(PIN_TX_ENABLE, false);
		break;
	case PA_GATE_NONE:
		break;
	}
}

static void burst_step(pa_step_t st)
{
	if (st.timer_us != 0) {
		burst_timer_start(st.timer_us);
	} else if (st.act != PA_GATE_OFF) {
		burst_timer_stop();
	}
	burst_apply(st.act);
}

#if DUPLEX
// ---- A DMR repeater: each frame's steps (duplex_frame.h) on TIM3, a one-shot in 1 us ticks. The burst
// line, the PA's timer and this one share a priority, so none of them interrupts another ----
#define FRAME_TIM_N		3u
#define FRAME_TIMER		MCU_TIM(FRAME_TIM_N)
static duplex_frame_t frame = { .next = FRAME_STEPS };
static uint8_t frame_b_out;		// chip 0's output that feeds side B's front end on its band
static rfbus_3w_t frame_bus;		// chip 0, on the tasks' lines without their lock: frame_due asks bus_tasks

// The lines are the caller's
static void frame_switch(frame_step_t s)
{
	switch (s) {
	case FRAME_TX_ON:
		if (burst_keyed) {
			rfbus_write(&frame_bus.bus, WX4818N_REG_RUN, WX4818N_RUN_TX);
		}
		break;
	case FRAME_TX_OFF:
		rfbus_write(&frame_bus.bus, WX4818N_REG_RUN, WX4818N_RUN_OFF);
		break;
	case FRAME_B_OFF:
	case FRAME_B_ON:	// past the driver's shadow, which stays at on
		rfbus_write(&frame_bus.bus, WX4818N_REG_GPIO, wx4818n_gpio_word(frame_b_out, s == FRAME_B_ON));
		break;
	case FRAME_BB_AWAY:
		sr_set(SR_RX_DEMOD, 0);
		break;
	case FRAME_BB_BACK:
		sr_set(0, SR_RX_DEMOD);
		break;
	case FRAME_PA_DOWN:
		mcu_dac0_put(0);
		break;
	case FRAME_PA_OFF:
		mcu_pin_write(PIN_TX_ENABLE, false);
		break;
	case FRAME_STEPS:
		break;
	}
}

static bool frame_due(frame_step_t s)
{
	if (s == FRAME_BB_AWAY || s == FRAME_BB_BACK) {
		if (sr_tasks != 0) {
			return false;
		}
	} else if (s != FRAME_PA_DOWN && s != FRAME_PA_OFF && bus_tasks != 0) {
		return false;
	}
	frame_switch(s);
	return true;
}

static void frame_timer(uint16_t us)
{
	MCU_TIM_CR1(FRAME_TIMER) &= ~MCU_TIM_CR1_CEN;
	if (us == 0) {
		return;
	}
	MCU_TIM_ARR(FRAME_TIMER) = us > 1u ? us - 1u : 1u;
	MCU_TIM_EGR(FRAME_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(FRAME_TIMER) = 0;
	MCU_TIM_CR1(FRAME_TIMER) |= MCU_TIM_CR1_CEN;
}

void MCU_TIM3_HANDLER(void)
{
	MCU_TIM_SR(FRAME_TIMER) = 0;
	frame_timer(frame_run(&frame, hal_micros() - frame_rise_us, frame_due));
}

static void frame_init(void)
{
	rfbus_3w_attach_lsb(&frame_bus, &pins_frame);
	mcu_tim_clock_on(FRAME_TIM_N);
	MCU_TIM_CR1(FRAME_TIMER) = MCU_TIM_CR1_URS | MCU_TIM_CR1_OPM;
	MCU_TIM_PSC(FRAME_TIMER) = SystemCoreClock / 1000000u - 1u;
	MCU_TIM_EGR(FRAME_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(FRAME_TIMER) = 0;
	MCU_TIM_DIER(FRAME_TIMER) = MCU_TIM_DIER_UIE;
	NVIC_SetPriority(MCU_TIM3_IRQn, BURST_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_TIM3_IRQn);
}

// Keyed, before the burst line counts: chip 0 is set up and rests until the first burst
static void frame_begin(uint32_t hz)
{
	frame.cross = (hz >= UHF_FROM_HZ) != (b_hz >= UHF_FROM_HZ);
	frame_b_out = (uint8_t)__builtin_ctz(b_hz >= UHF_FROM_HZ ? GPIO_BAND_B_UHF : GPIO_BAND_B_VHF);
	frame_seen = false;
	frame.late_us = 0;
	uint32_t s = bus_lock();
	frame_switch(FRAME_TX_OFF);
	bus_unlock(s);
}

// The transmission is over, maybe in the middle of a frame: side B as between two bursts
static void frame_end(void)
{
	__disable_irq();
	frame_timer(0);
	frame.next = FRAME_STEPS;	// an interrupt already pending finds nothing to do
	__enable_irq();
	uint32_t s = bus_lock();
	frame_switch(FRAME_TX_OFF);
	frame_switch(FRAME_B_ON);
	frame_switch(FRAME_BB_BACK);
	bus_unlock(s);
}

// Our burst is on the air, or side B still getting over it: a level read now isn't the talker's
static bool frame_ours(void)
{
	return !frame.cross && frame_seen && hal_micros() - frame_rise_us < FRAME_OURS_US;
}
#endif

void MCU_EXTI0_HANDLER(void)
{
	mcu_exti_clear(BURST_LINE);
	bool burst = mcu_pin_read(PIN_DMR_TX_BURST);
	pa_phase_t was = burst_phase;

	if (burst != burst_level) {
		burst_level = burst;
		burst_edges++;
#if DUPLEX
		if (burst && duplexing) {
			frame_rise_us = hal_micros();
			frame_seen = true;
			frame_timer(frame_rise(&frame));
		}
#endif
	}
	pa_step_t st = pa_gate_edge(&burst_phase, burst_keyed, burst);

	if (burst_phase == PA_RISING && was != PA_RISING) {
		burst_count++;
	}
	if (!burst && burst_keyed) {
		uint32_t now = hal_micros();
		burst_fall_us = now != 0 ? now : 1u;
	}
	if (st.act == PA_GATE_NONE && st.timer_us == 0) {
		return;		// a repeat: the running delay stays
	}
	burst_step(st);
}

void MCU_TIM2_HANDLER(void)
{
	MCU_TIM_SR(BURST_TIMER) = 0;
	burst_step(pa_gate_timer(&burst_phase, burst_keyed));
}

// PD0 an input with pull-up on EXTI 0, both edges, its interrupt off until a key-up; TIM2 a one-shot in 1 us ticks, its
// period set at each start
static void burst_init(void)
{
	mcu_pin_in(PIN_DMR_TX_BURST, MCU_PULL_UP);
	mcu_exti_route(GPIOD, 0);
	mcu_exti_disable(BURST_LINE);
	mcu_exti_both_edges(BURST_LINE);
	mcu_exti_clear(BURST_LINE);
	NVIC_SetPriority(MCU_EXTI0_IRQn, BURST_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_EXTI0_IRQn);

	mcu_tim_clock_on(BURST_TIM_N);
	MCU_TIM_CR1(BURST_TIMER) = MCU_TIM_CR1_URS | MCU_TIM_CR1_OPM;
	MCU_TIM_PSC(BURST_TIMER) = SystemCoreClock / 1000000u - 1u;	// 1 us ticks (the timer clock is the core's)
	MCU_TIM_ARR(BURST_TIMER) = PA_TAIL_US - 1u;
	MCU_TIM_EGR(BURST_TIMER) = MCU_TIM_EGR_UG;			// load them; URS keeps it from interrupting
	MCU_TIM_SR(BURST_TIMER) = 0;
	MCU_TIM_DIER(BURST_TIMER) = MCU_TIM_DIER_UIE;
	NVIC_SetPriority(MCU_TIM2_IRQn, BURST_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_TIM2_IRQn);
#if DUPLEX
	frame_init();
#endif
}

static void burst_arm(uint16_t dac_word)
{
	burst_dac = dac_word;
	burst_fall_us = 0;
	mcu_exti_clear(BURST_LINE);
	__disable_irq();
	burst_phase = PA_IDLE;
	burst_level = false;	// low: pa_gate_can_key() checked it
	burst_keyed = true;
	mcu_exti_enable(BURST_LINE);	// an edge from here on is pending: it follows
	__enable_irq();
}

// The guard first, so a handler that runs before the line is off can only switch off
static void burst_disarm(void)
{
	burst_keyed = false;
	__DSB();
	mcu_exti_disable(BURST_LINE);
	mcu_exti_clear(BURST_LINE);
	burst_apply(PA_GATE_OFF);
}

uint32_t d578uv_burst_edges(void)
{
	__disable_irq();	// the three from the same moment: the handlers change them together
	uint32_t n = pa_gate_edges_done(burst_edges, burst_phase, burst_level);
	__enable_irq();
	return n;
}

void d578uv_pa_counts(uint32_t *bursts, uint32_t *refused)
{
	*bursts = burst_count;
	*refused = burst_refused;
}

void d578uv_rx_back(uint32_t *off_us, uint32_t *rx_us)
{
	*off_us = rx_back_us[0];
	*rx_us = rx_back_us[1];
}

int32_t d578uv_duplex_late(void)
{
#if DUPLEX
	if (duplexing) {
		return (int32_t)frame.late_us;
	}
#endif
	return -1;
}

void d578uv_pa_counts_reset(void)
{
	burst_count = 0;
	burst_refused = 0;
}
#endif

#if D578UV_RF_WX
// ---- The WX4818N class (rf/wx4818n): this radio's values and set-ups ----

// The analog microphone's level word (0x10) at the default gain; the gain steps are 0x1F, 0x22, 0x25, 0x2C, 0x2F
#define WX_MIC_WORD		0x25u

#define WX_N(t)			(sizeof(t) / sizeof((t)[0]))

// The init tables. 0x40 and 0x53 are written as eight steps; 0x5B only to chip 1 (and to the LOs, with a WX4818N as
// a transceiver)
#define WX_STEPS_40 { 0x40, 0x70E6 }, { 0x40, 0x60FF }, { 0x40, 0x50F4 }, { 0x40, 0x40E8 }, { 0x40, 0x30DC }, \
		    { 0x40, 0x20CD }, { 0x40, 0x10C3 }, { 0x40, 0x00B9 }
#define WX_BAND_53 { 0x53, 0x773F }, { 0x53, 0x673F }, { 0x53, 0x56FF }, { 0x53, 0x46BE }, { 0x53, 0x34BC }, \
		   { 0x53, 0x247B }, { 0x53, 0x1279 }, { 0x53, 0x0076 }, { 0x43, 0x1A40 }
#define WX_TRX_PRE { 0x41, 0x711A }, { 0x42, 0x4A61 }, { 0x44, 0x1490 }, { 0x45, 0x8874 }, { 0x46, 0x006E }
static const rfbus_regval_t wx_trx_pre0[] = { WX_STEPS_40, WX_BAND_53, WX_TRX_PRE };
static const rfbus_regval_t wx_trx_pre1[] = { WX_STEPS_40, WX_BAND_53, { 0x5B, 0xB085 }, WX_TRX_PRE };
static const rfbus_regval_t wx_trx_post[] = {
	{ 0x49, 0x0050 }, { 0x49, 0x1078 }, { 0x49, 0x7034 }, { 0x49, 0xB0CC }, { 0x4D, 0x0000 }, { 0x57, 0xA008 },
	{ 0x5C, 0x0001 }, { 0x5D, 0x8611 }, { 0x5E, 0x0768 }, { 0x5F, 0x0768 }, { 0x60, 0x0300 }, { 0x2A, 0x1081 },
	{ 0x30, 0x5F6B },
};
#define WX_19_INIT		0x0381u
static const rfbus_regval_t wx_trx_end[] = { { 0x59, 0x221C }, { 0x29, 0x1090 }, { 0x56, 0x0000 }, { 0x3C, 0x00FC } };
static const rfbus_regval_t wx_lo_pre[] = {
	WX_STEPS_40, { 0x53, 0x773C }, { 0x53, 0x677C }, { 0x53, 0x56BB }, { 0x53, 0x46BF }, { 0x53, 0x3674 },
	{ 0x53, 0x2474 }, { 0x53, 0x1233 }, { 0x53, 0x0030 },
};
static const rfbus_regval_t wx_lo_post[] = {
	{ 0x41, 0x7152 }, { 0x43, 0x0A57 }, { 0x44, 0x1490 }, { 0x45, 0x8874 }, { 0x46, 0x006E }, { 0x47, 0x07FE },
	{ 0x49, 0x0050 }, { 0x49, 0x1078 }, { 0x49, 0x7034 }, { 0x49, 0xB0CC }, { 0x4D, 0x0000 }, { 0x57, 0xA008 },
	{ 0x5A, 0x8005 }, { 0x5D, 0xA610 }, { 0x5C, 0x0000 }, { 0x5F, 0x0768 }, { 0x2A, 0x1081 }, { 0x30, 0x5F6B },
	{ 0x59, 0x221C }, { 0x29, 0x1090 }, { 0x66, 0xAA84 }, { 0x56, 0x0000 },
};
static const rfbus_regval_t wx_band[] = { WX_BAND_53 };
// A channel's 0x48 (inferred: the receive bandwidth), then 0x49 = 0x704F and 0x43 = 0x1A40
#define WX_48_NARROW		0x082Eu
#define WX_48_WIDE		0x9826u
#define WX_48_DIGITAL		0x09EEu

#define WX_INIT_HZ		435125000u

// The job sequences' radio values (wx4818n_rx_run, wx4818n_tx_run)
static const wx4818n_board_t wx_board = {
	wx_band, WX_N(wx_band), WX_48_NARROW, WX_48_WIDE, WX_48_DIGITAL, WX_MIC_WORD, wx_tx_cal,
};

#if D578UV_RF_WX
// PB9 into side A's modulator: 0x19 bit 2 with it, from the analog transmit word; 0x10 keeps the line word
static const wx4818n_line_t wx_line = { .digital_bit = true };
#endif

static void wx_init_lo(uint8_t i)
{
	wx4818n_init_t t = { wx_lo_pre, WX_N(wx_lo_pre), 0, 0, NULL, 0 };
	wx4818n_init(&wx[i], &t);
	if (IS_WX(0) || IS_WX(1)) {
		rfbus_write(wx[i].bus, 0x5B, 0xB085);
	}
	rfbus_write_table(wx[i].bus, wx_lo_post, WX_N(wx_lo_post));
}

static void wx_init_trx(uint8_t i, uint16_t gpio)
{
	wx4818n_t *c = &wx[i];
	wx4818n_init_t t = { i == 0 ? wx_trx_pre0 : wx_trx_pre1, i == 0 ? WX_N(wx_trx_pre0) : WX_N(wx_trx_pre1),
			     0x27FE, 0x67FE, wx_trx_post, WX_N(wx_trx_post) };
	uint16_t rev = wx4818n_init(c, &t);
	if (i == 1) {
		wx_rev_b = rev;
	}
	wx4818n_path(c, false, false);
	rfbus_write(c->bus, 0x19, WX_19_INIT);
	wx4818n_chan(c, &wx_board, true, false);
	wx4818n_tune(c, WX_INIT_HZ);
	rfbus_write_table(c->bus, wx_trx_end, WX_N(wx_trx_end));
	wx4818n_gpio_mask(c, WX_GPIO_OUTPUTS, gpio);
}

// After the attach of every slot: a WX4818N slot's bus to its class's address format and the wx4818n_t on it. Then
// (wx_init) the WX4818Ns' init, in the QA4818Ns' order: the LOs, side B, side A. Chip 3's bus is init()'s own without
// SIDE_B_CHIPS: nothing drives chip 3 after init() then
static void wx_attach(rfbus_3w_t *const b[4])
{
	for (uint8_t i = 0; i < 4u; i++) {
		if (IS_WX(i)) {
			rfbus_3w_attach_lsb(b[i], &pins_chip[i]);
			wx4818n_attach(&wx[i], &b[i]->bus, i >= 2u);
		}
	}
}

static void wx_init(void)
{
	for (uint8_t i = 2; i < 4u; i++) {
		if (IS_WX(i)) {
			wx_init_lo(i);
		}
	}
	if (IS_WX(1)) {
		wx_init_trx(1, GPIO_B_INIT);
	}
	if (IS_WX(0)) {
		wx_init_trx(0, GPIO_A_INIT);
	}
}

static const superhet_spur_t wx_spur_a = { 449460000u, 449625000u };
static const superhet_spur_t wx_spur_b_rev3 = { 446800000u, 446900000u };
static const superhet_spur_t wx_spur_b = { 417090000u, 417200000u };
#endif

// ---- Each slot's jobs by its chip's class: one switch per job, direct QA4818N calls without D578UV_RF_WX ----

// The model a side is set up for (rf_plan.h side_model)
static d578uv_model_t trx_model(uint8_t trx)
{
#if D578UV_RF_WX
	return side_model(model, IS_WX(trx), IS_WX(trx + 2u));
#else
	(void)trx;
	return side_model(model, false, false);
#endif
}

// A side's IF (trx: 0 side A, 1 side B; rx_if_hz) and the band where its usual LO side lands on a spur (NULL: none).
// The spur bands are the WX4818N LO's
static uint32_t side_if_hz(uint8_t trx, const superhet_spur_t **spur)
{
	*spur = NULL;
#if D578UV_RF_WX
	bool wx_lo = IS_WX(trx + 2u);
	uint32_t hz = rx_if_hz(trx_model(trx), trx, IS_WX(trx), wx_rev_b == 3u);
	if (wx_lo) {
		*spur = hz == IF_A_HIGH_HZ ? &wx_spur_a : hz == IF_B_REV3_HZ ? &wx_spur_b_rev3 :
			hz == IF_B_HIGH_HZ ? &wx_spur_b : NULL;
	}
	return hz;
#else
	return rx_if_hz(trx_model(trx), trx, false, false);
#endif
}

uint32_t d578uv_if_hz(uint8_t side)
{
	const superhet_spur_t *spur;
	return side_if_hz(side, &spur);
}

// A local oscillator at hz; subband: the QA4818N's VCO sub-band for it
static void lo_run(uint8_t i, qa4818_t *qa, uint8_t subband, uint32_t hz)
{
#if D578UV_RF_WX
	if (IS_WX(i)) {
		wx4818n_lo_run(&wx[i], hz);
		return;
	}
#endif
	qa4818_lo_run(qa, subband, hz);
}

// A QA4818N transceiver's values for this model, at the channel's frequency (qa_set)
static void qa_model_set(qa4818_t *c, uint8_t trx, uint32_t hz)
{
	d578uv_qa_set_t s = qa_set(trx_model(trx), trx, hz, D578UV_AT32);
	qa4818_if_set(c, s.if_subband, s.r13, s.r13_digital);
}

// A side's receive set-up (trx: 0 side A, 1 side B; its LO is trx + 2): the LO by the plan, then the transceiver.
// Returns whether the IF spectrum is reversed (the DMR polarity, a beep's AF word)
static bool side_rx(uint8_t trx, qa4818_t *qa_trx, qa4818_t *qa_lo, uint32_t hz, const superhet_rx_t *job)
{
	const superhet_spur_t *spur;
	superhet_rx_t r = *job;
	r.if_hz = side_if_hz(trx, &spur);
	superhet_rx_plan_t p;
	superhet_rx_plan(synth_hz(hz), r.if_hz, QA4818_PLAN_SPLIT_HZ, spur, &p);
	r.inverted = p.lo_above;
	lo_run((uint8_t)(trx + 2u), qa_lo, qa4818_lo_subband(p.lo_hz, p.lo_above), p.lo_hz);
#if D578UV_RF_WX
	if (IS_WX(trx)) {
		wx4818n_rx_run(&wx[trx], &wx_board, &r);
		return r.inverted;
	}
#endif
	qa_model_set(qa_trx, trx, hz);
	qa4818_rx_run(qa_trx, &r);
	return r.inverted;
}

// Side A's transmitter set up and keyed
#if D578UV_RF_WX
static uint16_t wx_drive, wx_level;	// a WX4818N's FM drive and sub-audio level (0x31, 0x2E) for this transmission
#define WX_LINE_BOOST		0x0100u	// one coarse drive step
#define WX_DRIVE_MAX		0x0FFFu
#endif
static void a_tx_run(const superhet_tx_t *t)
{
#if D578UV_RF_WX
	if (IS_WX(0)) {
		wx4818n_tx_levels(&wx_board, t, &wx_drive, &wx_level);
		wx4818n_tx_run(&wx[0], &wx_board, t);
		return;
	}
#endif
	qa_model_set(&chip_if, 0, t->hz);
	qa4818_tx_run(&chip_if, t);
}

// Side A's drive off at the end of a transmission
static void a_tx_end(void)
{
#if D578UV_RF_WX
	if (IS_WX(0)) {
		wx4818n_tx_drive(&wx[0], 0, 0);
		return;
	}
#endif
	qa4818_tx_drive_off(&chip_if);
}

// Side A's transmit sub-audio (the DCS turn-off), the calibrated level
#if CONFIG_SUBTONE
static void a_tx_tone(superhet_tone_t type, uint16_t value, uint8_t level)
{
#if D578UV_RF_WX
	if (IS_WX(0)) {
		wx4818n_tx_tone(&wx[0], (wx4818n_tone_t)type, value, level);
		return;
	}
#endif
	qa4818_tx_tone(&chip_if, (qa4818_tone_t)type, value, level, level);
}
#endif

// Side A's beep tone at hz (0: off). heard: the speaker's gate is open; before that the QA4818N runs the tone with its
// AF output silent (beep_tone()), and a WX4818N, with no silent output known, starts the tone only then. The receive
// words put back are those of chip 0's set-up (a_set), not the mode's: on side B's DMR channel (src_b) chip 0 keeps
// side A's, and the way back writes nothing to it
static bool a_inverted;		// side A's IF spectrum is reversed (side_rx()): the receive AF word, the DCS polarity heard
static void a_beep(uint16_t hz, bool heard)
{
	bool digital = a_set.digital;
#if D578UV_RF_WX
	if (IS_WX(0)) {
		if (hz == 0 || heard) {
			wx4818n_beep(&wx[0], hz, digital);
		}
		return;
	}
#endif
	qa4818_beep(&chip_if, hz, beep_gain, qa4818_af_rx(digital, a_inverted));
	if (hz != 0 && !heard) {
		qa4818_af_out(&chip_if, QA4818_AF_SILENT);	// in its silent lead: the gate still opens on silence
	}
}

// A beep cut by a key-up: its tone generator off before the TX set-up
static void a_beep_cut(void)
{
#if D578UV_RF_WX
	if (IS_WX(0)) {
		wx4818n_beep(&wx[0], 0, a_set.digital);
		return;
	}
#endif
	qa4818_tone_gen(&chip_if, false);
}

// Status in the QA4818N's terms, so the squelch and the thresholds read both classes alike: each chip compares its
// own RSSI word with the calibration's gain code (0x49 on a WX4818N). The noise: wx_noise.h
static void chip_status(uint8_t i, qa4818_t *qa, qa4818_status_t *s)
{
#if D578UV_RF_WX
	if (IS_WX(i)) {
		wx4818n_status_t w;
		wx4818n_status(&wx[i], &w);
		s->signal = w.carrier;
		s->rssi = w.rssi;	// 10 bits: chip_rssi_dbm reads it on its own scale
		bool fm = mode == RADIO_MODE_FM;
#if CONFIG_DUAL_WATCH
		if (i == 1u) {		// side B's chip, also when the main receiver takes it (src_b)
			fm = !b_dmr;
		}
#endif
		s->noise = wx_noise_raw(w.noise, w.carrier, fm);	// not in DMR: dmr_carrier() reads the noise itself
		s->tone_flags = (uint16_t)(((w.flags & WX4818N_CTCSS_HEARD) ? QA4818_CTCSS_HEARD : 0u) |
					   ((w.flags & WX4818N_DCS_HEARD) ? QA4818_DCS_HEARD : 0u) |
					   ((w.flags & WX4818N_DCS_INV_HEARD) ? QA4818_DCS_INV_HEARD : 0u));
		return;
	}
#else
	(void)i;
#endif
	qa4818_status(qa, s);
}

// A chip's RSSI word in dBm: the WX4818N's word is in quarter-dB steps, the QA4818N's in half-dB steps
static int16_t chip_rssi_dbm(uint8_t i, uint16_t rssi)
{
#if D578UV_RF_WX
	if (IS_WX(i)) {
		return wx4818n_rssi_dbm(rssi);
	}
#else
	(void)i;
#endif
	return qa4818_rssi_dbm(rssi);
}

// DMR's carrier on slot i. A WX4818N's RSSI has its own scale (an empty channel reads far over every QA4818N gain
// code), so there the noise decides: about 0x6E with nothing on the channel, under 0x0A with a signal (raw, measured on
// a WX4818N radio); WX_DMR_NOISE is raw 0x3C in the QA4818N's range above
#define WX_DMR_NOISE		(0x3Cu * 0x2Bu / 0x50u)
static bool dmr_carrier(uint8_t i, const qa4818_status_t *s, uint8_t threshold)
{
#if D578UV_RF_WX
	if (IS_WX(i)) {
		return s->noise < WX_DMR_NOISE;
	}
#else
	(void)i;
#endif
	return s->rssi >= threshold;
}

// A slot's chip off
static void chip_off(uint8_t i, qa4818_t *qa)
{
#if D578UV_RF_WX
	if (IS_WX(i)) {
		wx4818n_run(&wx[i], WX4818N_RUN_OFF);
		return;
	}
#else
	(void)i;
#endif
	qa4818_enable(qa, QA4818_ENABLE_OFF);
}

#if SIDE_B_CHIPS
// Side B's pair: its receiver and its LO. The air band takes them too, so outside the dual watch
static void b_chips_off(void)
{
	chip_off(1, &chip_b);
	chip_off(3, &chip_lo_b);
}
#endif

#if XBAND_VOICE
static void chips_off(void);

// While a DMR relay runs with side B's squelch shut, the baseband hears side A, whose chip transmits: silence
static void relay_dmr_mute(bool mute)
{
	sr_set(mute ? SR_RX_DEMOD : 0, mute ? 0 : SR_RX_DEMOD);
}

// The end of b_voice's transmission. Side A's receiver stays off until the next set-up for it (rx_setup)
static void voice_end(void)
{
	if (!voice_on) {
		return;
	}
	voice_on = false;
	pa_off();
	a_tx_end();
	d578uv_modem_route(D578UV_ROUTE_MIC);
	chip0_gpio(GPIO_TX_UHF | GPIO_FAN | GPIO_MIC_MUTE, GPIO_MIC_MUTE | (fan_hot ? GPIO_FAN : 0));
	chips_off();
}
#endif

// The RX set-up, side A: LO and IF tuned, path constants, tone, gain, both chips on, band bits, audio paths
static void rx_setup(void)
{
#if XBAND_VOICE
	voice_end();
#endif
	bool digital = mode == RADIO_MODE_DMR;
	bool from_b = src_b;
	asleep = false;
#if CONFIG_BCAST_FM
	bc_a_off = false;
#endif
	if (beeping) {		// a retune during a beep: the speaker off until the tone is back (audio_route() below)
		mcu_pin_write(PIN_SPK_MUTE, spk_amp_off(true, false, false));
		amp_hang.on = false;
		amp_hang.hanging = false;
	}
#if CONFIG_DUAL_WATCH
	src_b = digital && b_on && b_dmr && rx_hz == b_hz && !AM_ON;
	if (src_b) {
		// Side B's DMR channel: chip 1 is on it; the baseband switches to it, chip 0 stays on side A
		rx_threshold = b_dmr_threshold + DMR_CARRIER_BELOW;
		dmr_threshold = b_dmr_threshold;
		pa_off();
		sr_set(SR_BOOT | SR_RX_AUDIO, SR_RX_DEMOD);
		audio_route();
		return;
	}
#endif
	if (from_b && a_kept && a_set.hz == rx_hz && a_set.bw == rx_bw && a_set.digital == digital &&
			a_set.tone.type == rx_tone.type && a_set.tone.value == rx_tone.value && a_set.trim == trim_ppb) {
		// Back from side B's DMR channel to the one chip 0 kept: the baseband switches back, nothing retuned
		uint8_t code = rx_gain_code(rx_hz, false);
		rx_threshold = code < QA4818_RSSI_FLOOR + 3u ? QA4818_RSSI_FLOOR : (uint8_t)(code - 3u);
		dmr_threshold = rx_threshold < QA4818_RSSI_FLOOR + DMR_CARRIER_BELOW ? QA4818_RSSI_FLOOR :
			(uint8_t)(rx_threshold - DMR_CARRIER_BELOW);
		pa_off();
		sr_set(SR_RX, 0);
		audio_route();
		return;
	}
	superhet_rx_t r = {
		.tone = digital ? SUPERHET_TONE_NONE : chip_tone(rx_tone.type), .tone_value = rx_tone.value,
		.digital = digital, .wide = rx_bw == RADIO_BW_25K, .gain = rx_gain_code(rx_hz, false),
	};
	a_inverted = side_rx(0, &chip_if, &chip_lo, rx_hz, &r);
	rx_threshold = r.gain < QA4818_RSSI_FLOOR + 3u ? QA4818_RSSI_FLOOR : (uint8_t)(r.gain - 3u);
	dmr_threshold = rx_threshold < QA4818_RSSI_FLOOR + DMR_CARRIER_BELOW ? QA4818_RSSI_FLOOR :
		(uint8_t)(rx_threshold - DMR_CARRIER_BELOW);
	band_bits(rx_hz);
	trims_a(rx_hz);
	chip0_gpio(GPIO_MIC_MUTE, GPIO_MIC_MUTE);
#if CONFIG_VOX
	mic_rx_open = false;
#endif
	pa_off();
	mcu_pin_write(PIN_RF_SPLIT, false);
	sr_set(SR_RX, 0);
	a_set.hz = rx_hz;
	a_set.bw = rx_bw;
	a_set.digital = digital;
	a_set.tone = rx_tone;
	a_set.trim = trim_ppb;
	a_kept = true;
	// A set-up during a beep (the A/B key's beep, then side A retuned) left the chip in plain receive: the tone again,
	// else the open gate plays the receiver's noise for the rest of the beep
	if (beep_hz != 0) {
		a_beep(beep_hz, beeping);
	}
	// The tone generator's first tone after power-up came out 6 dB low (measured by microphone): one silent tone of
	// TONE_WARM_MS at the first set-up, the gate shut
	static bool tone_warmed;
	if (!tone_warmed && beep_hz == 0 && !main_audio && IS_QA(0)) {
		tone_warmed = true;
		qa4818_beep(&chip_if, 1000, beep_gain, qa4818_af_rx(digital, a_inverted));
		vTaskDelay(pdMS_TO_TICKS(TONE_WARM_MS));
		qa4818_beep(&chip_if, 0, 0, qa4818_af_rx(digital, a_inverted));
	}
	rx_setup_ms = hal_millis() | 1u;
	audio_route();		// side B may need the RF audio with side A on DMR
}

#if CONFIG_DUAL_WATCH
// ---- Side B (hal_rx2.h) ----

// In AM side B's chips carry the air band, just below VHF: the VHF pair, the nearest filter (inferred)
static void b_band_bits(void)
{
	uint16_t v = AM_ON ? GPIO_BAND_B_VHF : !b_on ? 0 : b_hz >= UHF_FROM_HZ ? GPIO_BAND_B_UHF : GPIO_BAND_B_VHF;
	chip0_gpio(GPIO_BAND_B_MASK, v);
}

// The side B set-up, FM: side A's receive steps on chips 3 and 1 at side B's IF, the tone generator off, then
// side B's band pair. Its squelch starts closed
static void b_setup(void)
{
	b_trim = trim_ppb;
	superhet_rx_t r = {
		.tone = b_dmr ? SUPERHET_TONE_NONE : chip_tone(b_tone.type), .tone_value = b_tone.value,
		.digital = b_dmr, .wide = b_bw == RADIO_BW_25K, .gain = rx_gain_code(b_hz, true),
	};
	b_inverted = side_rx(1, &chip_b, &chip_lo_b, b_hz, &r);
	uint8_t thr = r.gain < QA4818_RSSI_FLOOR + 3u ? QA4818_RSSI_FLOOR : (uint8_t)(r.gain - 3u);
	b_dmr_threshold = thr < QA4818_RSSI_FLOOR + DMR_CARRIER_BELOW ? QA4818_RSSI_FLOOR : (uint8_t)(thr - DMR_CARRIER_BELOW);
	b_band_bits();
	trims_b();
	b_open = false;
	b_close_polls = 0;
	b_setup_ms = hal_millis();
}

#if CONFIG_CROSSBAND
static volatile bool b_relay_on;	// hal_rx2_t.relay: the next FM transmissions carry side B's audio
#endif
static bool b_relaying;			// one does: side B stays on through it
#if XBAND_VOICE
static bool b_relay_dmr;		// ... and it is a DMR one: the baseband encodes what side B hears
#endif

// Side A transmits: side B stops until tx_off()
static void b_pause(void)
{
	if (b_on) {
		b_chips_off();
		b_open = false;
	}
}

static void b_resume(void)
{
	if (b_on && !AM_ON) {
		b_setup();
	}
}

// Side B's channel changed or stopped while the baseband had it: the main receiver's set-up again, on chip 0
static void b_src_end(void)
{
	if (src_b && have_rx && !transmitting) {
		rx_setup();
	}
}

// FM: chip 1 receives and plays it. DMR: chip 1 only senses it (rx2_status_t.sense), as the one baseband has one
// input; the core moves the main receiver to it to decode, and rx() then switches the baseband to chip 1 (src_b). The
// same settings again write nothing, unless the reference trim changed since: the core's refresh then takes it
static bool b_tune(const rx2_tune_t *t)
{
	b_task = xTaskGetCurrentTaskHandle();
	b_squelch = t->squelch;
	bool dmr = t->mode == RADIO_MODE_DMR;
	if ((t->mode != RADIO_MODE_FM && !(dmr && CONFIG_DMR)) || !board_in_band(t->rx_hz, false)) {
		return false;
	}
	if (b_on && t->rx_hz == b_hz && t->bw == b_bw && dmr == b_dmr && t->rx_tone.type == b_tone.type &&
			t->rx_tone.value == b_tone.value && b_trim == trim_ppb) {
		return true;
	}
	b_hz = t->rx_hz;
	b_bw = t->bw;
	b_tone = t->rx_tone;
	b_dmr = dmr;
	b_on = true;
	b_src_end();		// the main receiver had side B's old channel: chip 0 takes it
	if (!transmitting && !AM_ON) {
		b_setup();
	}
	audio_route();
	return true;
}

static void b_stop(void)
{
#if XBAND_VOICE
	voice_end();
#endif
	if (!b_on) {
		return;
	}
	b_on = false;
	b_open = false;
	knobs_swapped = false;
	b_src_end();
	if (!AM_ON) {
		b_chips_off();
	}
	b_band_bits();
	trims_b();
	audio_route();
}

// Knob B: side B's level, followed in steps of 2 % or more and at the ends, as the core follows knob A
static void b_knob(void)
{
	static int16_t sent = -1;
	int16_t v = (int16_t)d578uv_pot_percent(mcu_adc_read(ADC_VOL_B));
	int16_t d = (int16_t)(v - sent);
	if (sent >= 0 && d < 2 && d > -2 && !((v == 0 || v == 100) && v != sent)) {
		return;
	}
	sent = v;
	vol_b_zero = v == 0;
	vol_b_pct = (uint8_t)v;
#if D578UV_LEVEL_IC
	level_code_b = level_code((uint8_t)((v * 32 + 50) / 100));
#else
	level_code_b = 0;
#endif
	audio_route();
}

// The radio task polls the chip and runs the squelch (the core's levels: open below the level's noise, closed after
// RADIO_SQL_CLOSE_POLLS polls RADIO_SQL_HYST_DB above it, or without the tone); any other task gets the last copy
static void b_status(rx2_status_t *st)
{
	if (b_task != NULL && xTaskGetCurrentTaskHandle() == b_task) {
		rx2_status_t n = { .up = true, .tuned = b_on, .rssi_dbm = -160, .noise = 127 };
#if XBAND_VOICE
		n.sending = voice_on;
#endif
		if (b_on && (!transmitting || b_relaying) && !AM_ON) {
			// Which side chip 0 is on: the core's dual watch state, read here (not under the bus lock)
			radio_dual_ref_t ref[2];
			uint8_t sel = 0, at = 0;
			bool swapped = radio_get_dual(ref, &sel, &at) && at == 1;
			if (swapped != knobs_swapped) {
				knobs_swapped = swapped;
				audio_route();
			}
			b_knob();
			qa4818_status_t s;
			chip_status(1, &chip_b, &s);
			bool was = b_open;
			uint8_t open_below = radio_squelch_open_below(b_squelch);
			bool tone = qa4818_tone_heard(qa4818_tone_heard_as((qa4818_tone_t)chip_tone(b_tone.type), b_inverted),
						      s.tone_flags);
			uint8_t noise = qa4818_noise(s.noise);
			if (b_dmr) {
				b_open = false;		// nothing of chip 1's to the speaker: the baseband plays the call
			} else if (!b_open) {
				b_open = noise < open_below && tone && hal_millis() - b_setup_ms >= RX_SETTLE_MS;
				b_close_polls = 0;
			} else if (!tone || noise >= open_below + RADIO_SQL_HYST_DB) {
				if (++b_close_polls >= RADIO_SQL_CLOSE_POLLS) {
					b_open = false;
				}
			} else {
				b_close_polls = 0;
			}
			if (b_open != was) {
				audio_route();
			}
#if CONFIG_CROSSBAND
			// Shut from the first look that finds noise: d578uv_relay_mute's delay is counted from here
			bool shut = !b_open || !tone || noise >= open_below + RADIO_SQL_HYST_DB;
#if XBAND_VOICE
			if (b_relay_dmr) {
				relay_dmr_mute(shut);
			} else
#endif
			{
				d578uv_relay_mute(shut);
			}
#endif
			n.rssi_dbm = chip_rssi_dbm(1, s.rssi);
			n.noise = noise;
			n.active = b_dmr ? dmr_carrier(1, &s, b_dmr_threshold) : b_open;
			n.sense = b_dmr;
			n.heard = b_heard();
		}
		uint32_t saved = bus_lock();
		b_st = n;
		bus_unlock(saved);
	}
	uint32_t saved = bus_lock();
	*st = b_st;
	bus_unlock(saved);
}

static void b_audio_on(bool on)
{
	b_audio = on;
	audio_route();
}

#if DUPLEX
// The core has side B and the main receiver on DMR, so the baseband hears side B (src_b, rx_setup)
static bool b_duplex(bool on)
{
	duplex_next = on && src_b && IS_WX(0) && IS_WX(1);
	return !on || duplex_next;
}
#endif

#if CONFIG_CROSSBAND
static bool b_relay(bool on)
{
	b_relay_on = on;
#if XBAND_VOICE
	if (on && mode == RADIO_MODE_DMR && !(IS_WX(0) && IS_WX(1))) {
		return false;		// measured on WX4818N chips only
	}
#else
	if (on && mode == RADIO_MODE_DMR) {
		return false;
	}
#endif
	return !on || (b_on && !b_dmr && !AM_ON);
}
#endif

#if XBAND_VOICE
// hal_rx2_t.voice. Chip 0 is free, as the baseband hears chip 1 (src_b): it sends a steady carrier with the baseband's
// voice on its 4FSK entry, set up as an air session's (tx())
static bool b_voice(const rx2_voice_t *t)
{
	if (t == NULL) {
		voice_end();
		return true;
	}
	uint16_t dac = board_in_band(t->tx_hz, true) ? tx_drive_level(t->tx_hz, t->power) : 0;
	if (voice_on || transmitting || !src_b || !IS_WX(0) || !IS_WX(1) || dac == 0 ||
	    (t->tx_hz >= UHF_FROM_HZ) == (b_hz >= UHF_FROM_HZ)) {
		return false;
	}
	if (beep_hz != 0) {		// as tx()
		beeping = false;
		beep_hz = 0;
		beep_quiet = false;
		a_beep_cut();
	}
	chips_off();
	voice_on = true;
	aux_write(AUX_TRIM_TX, trim_tx(t->tx_hz / 10u, band_level(t->tx_hz, t->power), cal_uhf[BLK_TRIM_TX], cal_vhf[BLK_TRIM_TX]));
	superhet_tx_t job = { .hz = t->tx_hz, .synth_hz = synth_hz(t->tx_hz), .tone = SUPERHET_TONE_NONE, .digital = true, .wide = true };
	a_tx_run(&job);
	band_bits(t->tx_hz);
	chip0_gpio(GPIO_TX_UHF | GPIO_FAN | GPIO_MIC_MUTE, (t->tx_hz > UHF_FROM_HZ ? GPIO_TX_UHF : 0) | GPIO_FAN);
	d578uv_modem_route(t->bw == RADIO_BW_25K ? D578UV_ROUTE_TX : D578UV_ROUTE_TX_NARROW);
	hal_delay_ms(10);
	mcu_dac_write(0, dac);
	mcu_pin_write(PIN_TX_ENABLE, true);
	return true;
}
#endif

const hal_rx2_t d578uv_rx2 = {
#if CONFIG_CROSSBAND
	.relay = b_relay,
#endif
#if XBAND_VOICE
	.voice = b_voice,
#endif
	.tune = b_tune,
	.stop = b_stop,
	.status = b_status,
	.audio = b_audio_on,
#if DUPLEX
	.duplex = b_duplex,
#endif
};
#else
static void b_pause(void) {}
static void b_resume(void) {}
#endif

#if KT_USED
// ---- The KTMicro receiver's bus and level ----

#define KT_TRIES		3u	// tries for a refused address

static void kt_scl(bool high) { mcu_pin_write(PIN_KT_SCL, high); }
static bool kt_sda_in(void) { return mcu_pin_read(PIN_KT_SDA); }

// Released, the pin's pull-up takes the line high (input mode)
static void kt_sda(bool high)
{
	if (high) {
		mcu_pin_in(PIN_KT_SDA, MCU_PULL_UP);
	} else {
		mcu_pin_out(PIN_KT_SDA, false, false);
	}
}

static const i2c_gpio_t kt_i2c = {
	.scl = kt_scl, .sda = kt_sda, .sda_in = kt_sda_in, .delay_us = hal_delay_us, .half_us = 4,
};

static bool kt_read(uint8_t reg, uint8_t *val)
{
	for (uint32_t i = 0; i < KT_TRIES; i++) {
		if (i2c_gpio_write_read(&kt_i2c, KTAMFM_I2C_ADDR, &reg, 1, val, 1)) {
			return true;
		}
	}
	return false;
}

static bool kt_write(uint8_t reg, uint8_t val)
{
	uint8_t b[2] = { reg, val };
	for (uint32_t i = 0; i < KT_TRIES; i++) {
		if (i2c_gpio_write(&kt_i2c, KTAMFM_I2C_ADDR, b, sizeof(b))) {
			return true;
		}
	}
	return false;
}

// The receiver's power-up waits (50 ms the longest) sleep; the short ones spin
static void kt_delay(uint32_t us)
{
	if (us >= 1000u) {
		vTaskDelay(pdMS_TO_TICKS((us + 999u) / 1000u));
	} else {
		hal_delay_us(us);
	}
}

static const ktamfm_bus_t kt_bus = { .read = kt_read, .write = kt_write, .delay_us = kt_delay };

#if CONFIG_BCAST_FM
// Some units carry an RDA5807 instead of the KTMicro, on the same two pins: broadcast FM through the shared
// driver (rda5807m_hal), no air band. The board's routing stays as for the KTMicro's FM
static void rda_delay_ms(uint32_t ms)
{
	vTaskDelay(pdMS_TO_TICKS(ms));
}

static const rda5807m_hal_cfg_t rda_cfg = {
	.bus = &kt_i2c,
	.delay_ms = rda_delay_ms,
	// A 32.768 kHz crystal, 75 us; GPIO1 low while on and high while off (what it switches on the board isn't
	// known)
	.cfg = { .clk_mode = 0, .rclk_direct = false, .de_50us = false, .seek_th = 8, .gpio_on = RDA5807M_GPIO1_LOW,
		 .gpio_off = RDA5807M_GPIO1_HIGH },
	.start_khz = BC_LO_KHZ,
};

static void rda_attach(void)
{
	uint16_t id = 0;
	rda5807m_hal_init(&rda_cfg);
	rda_present = rda5807m_i2c_bus.read(NULL, RDA5807M_REG_CHIPID, &id) && (id >> 8) == RDA5807M_CHIP_ID;
}
#endif

// The pins, a bus recovery and the ID read (none of it waits for long)
static void kt_attach(void)
{
	mcu_pin_out(PIN_KT_SCL, true, false);
	kt_sda(true);
	i2c_gpio_recover(&kt_i2c);
	ktamfm_attach(&kt, &kt_bus);
	kt_present = ktamfm_probe(&kt);
#if CONFIG_BCAST_FM
	if (!kt_present) {
		rda_attach();
	}
#endif
}

// The receiver's level: AM's while AM is on and the core gives the main side the speaker, broadcast FM's while the core
// plays it, muted otherwise. Only once it is set up. Radio task only
static void kt_level(void)
{
#if CONFIG_BCAST_FM
	if (rda_present) {
		// Muted unless the core plays it, the volume is up and the radio isn't transmitting (the core's order of
		// audio(), volume() and the key-up can each change it); written only when that changes
		int8_t want = (int8_t)(BC_HEARD && !bc_silent && !vol_zero);
		if (bc_on && want != rda_heard) {
			rda5807m_hal.audio(want != 0);
			rda_heard = want;
		}
		return;
	}
#endif
	if (!kt.ready) {
		return;
	}
	uint8_t want = KTAMFM_VOL_MUTE;
	if (AM_ON) {
		want = main_audio ? KTAMFM_VOL_AM : KTAMFM_VOL_MUTE;
	}
#if CONFIG_BCAST_FM
	else if (bc_on && bc_audio && !bc_silent) {
		want = KTAMFM_VOL_FM;
	}
#endif
	if (want != kt_level_out) {
		kt_level_out = ktamfm_volume(&kt, want) ? want : 0xFFu;	// a refused write is tried again
	}
}

// Set up once, ending muted
static bool kt_init(void)
{
	bool was = kt.ready;
	if (!ktamfm_init(&kt)) {
		return false;
	}
	if (!was) {
		kt_level_out = KTAMFM_VOL_MUTE;
	}
	return true;
}
#endif

static void chips_off(void);	// the AM set-up and the broadcast receiver's side A

#if CONFIG_AM_RX
// ---- Air band AM: chip 3 and the KTMicro receiver ----

// The RSSI shown at the calibrated level-1 point (VHF block byte 0x1A), where the core's AM squelch level 1 opens: the
// squelch value (hal_radio.h rx_am) is AM_NOISE_LEVEL1 there and falls 1 per count of the reading, so each core level
// adds 3 counts
#define AM_LEVEL1_DBM		(-82)
#define AM_NOISE_LEVEL1		64
#define BLK_AM_CARRIER		0x19u	// the VHF block's floor for the receiver's 0xEC reading
#define BLK_AM_LEVEL		0x1Au	// its level-1 point for the 0xEA reading

// The AM set-up: side B's chips off, the receiver set up and tuned to the IF, chip 3 to the LO and on. Chips 0 and 2
// are off too: the main receiver is the AM one. The LO below the signal, the radio's "AM Offset" menu default
// (rf_plan.h); shift register bit 0x04 set whenever a side is in AM
static bool rx_am(uint32_t hz, radio_bw_t bw)
{
	(void)bw;	// the receiver's AM filter is its own
	if (hz < 108000000u || hz >= 137000000u || !kt_present || cal_base == 0 || transmitting) {
		return false;	// the squelch needs the calibrated floors
	}
	if (!kt_init() || !ktamfm_am(&kt) || !ktamfm_tune_am(&kt, AM_IF_HZ / 1000u)) {
		return false;
	}
	chips_off();
	b_chips_off();
	if (IS_QA(1)) {
		qa4818_tone_gen(&chip_b, false);
	}
	am_on = true;
#if CONFIG_DUAL_WATCH
	b_open = false;
	b_band_bits();
#endif
	CHIP_GPIO(3, &chip_lo_b, GPIO_LO_B_AM, GPIO_LO_B_AM);
#if D578UV_RF_WX
	if (IS_WX(3)) {
		// A WX4818N's LO above the signal: 137-166 MHz, in the range its VHF LOs already use (rf-wx4818n.md 2); below
		// it would be 79-108 MHz, never tried on this class. AM has no polarity, so either side gives the same audio
		wx4818n_lo_run(&wx[3], am_lo_hz(synth_hz(hz), false));
	} else
#endif
	{
		uint32_t lo = am_lo_hz(synth_hz(hz), true);
		qa4818_tune(&chip_lo_b, am_lo_subband(lo), lo);
		qa4818_out(&chip_lo_b, QA4818_OUT_LO);
		qa4818_enable(&chip_lo_b, QA4818_ENABLE_LO);
	}
	rx_hz = hz;
	rx_tone = (subtone_t){ TONE_NONE, 0 };
	have_rx = true;
	sr_set(SR_RX_DEMOD, 0);
	trims_b();
	kt_level();
	audio_route();
	return true;
}

// Back from AM before side A tunes again: the receiver muted, chip 3 off and its AM bit clear, side B again if tuned.
// True when AM was on
static bool am_leave(void)
{
	if (!am_on) {
		return false;
	}
	am_on = false;
	trims_b();
	kt_level();
	chip_off(3, &chip_lo_b);
	CHIP_GPIO(3, &chip_lo_b, GPIO_LO_B_AM, 0);
#if CONFIG_DUAL_WATCH
	b_band_bits();		// side B's own pair again, or none
#endif
	b_resume();
	return true;
}

// The receiver's readings: no carrier below the calibrated floor, else the level relative to the calibrated level-1 point
static void am_status(radio_status_t *st)
{
	ktamfm_status_t k;
	bool carrier = ktamfm_status(&kt, &k) && k.carrier > cal_vhf[BLK_AM_CARRIER];
	st->rssi_dbm = carrier ? (int16_t)(AM_LEVEL1_DBM + (int)k.level - (int)cal_vhf[BLK_AM_LEVEL]) : -160;
	int32_t n = AM_NOISE_LEVEL1 + AM_LEVEL1_DBM - (int32_t)st->rssi_dbm;
	st->noise = (uint8_t)(n < 0 ? 0 : n > 255 ? 255 : n);
	st->carrier = carrier;
	st->tone_ok = true;
}
#else
static bool am_leave(void) { return false; }
#endif

#if CONFIG_BCAST_FM
// ---- Broadcast FM: the KTMicro receiver's FM mode (hal_bcast.h, 5.4) ----


// The broadcast receiver plays through the same gate as side A (audio_route(): a_rf), so side A's chips, still
// tuned to the last channel, would sound under the station: the open squelch's noise, or that channel's calls. The
// air band stops them the same way (rx_am). Called at power-on and on every retune: something that ran rx_setup()
// meanwhile (an APRS beacon's tx_off()) turned them on again. The flag keeps a station scan's retunes to one write
static void bc_side_a_off(void)
{
	if (chips_ready && !transmitting && !bc_a_off) {
		chips_off();
		bc_a_off = true;
	}
}

// On: taken back from AM first (chip 3 off, side B again), then the broadcast set-up: chip 3's output bit 6 clear, the
// receiver set up once, FM mode, the last frequency, and side A's chips off. Muted until audio(true). Off: muted, and
// the receiver stays powered (no standby write is known); an AM set-up made since is left alone. Side A tunes again
// with the next rx()
static bool bc_power(bool on)
{
	if (!on) {
		if (rda_present && bc_on) {
			(void)rda5807m_hal.power(false);
		}
		bc_on = bc_audio = false;
		trims_b();
		kt_level();
		audio_route();
		return true;
	}
	if (!kt_present && !rda_present) {
		return false;
	}
	am_leave();
#if SIDE_B_CHIPS
	if (kt_present) {
		CHIP_GPIO(3, &chip_lo_b, GPIO_LO_B_AM, 0);	// the KTMicro's FM input; the RDA5807 path leaves it alone
	}
#endif
	if (bc_khz == 0) {
		bc_khz = BC_LO_KHZ;
	}
	if (rda_present) {
		if (!rda5807m_hal.power(true) || !rda5807m_hal.tune(bc_khz)) {
			return false;
		}
		rda5807m_hal.volume(RDA_VOLUME);
		rda_heard = 0;		// powered up muted
	} else if (!kt_init() || !ktamfm_fm(&kt) || !ktamfm_tune_fm(&kt, bc_khz)) {
		return false;
	}
	bc_side_a_off();
	bc_on = true;
	bc_audio = false;
	trims_b();
	kt_level();
	return true;
}

static bool bc_tune(uint32_t khz)
{
	if (!bc_on || khz < BC_LO_KHZ || khz > BC_HI_KHZ ||
	    !(rda_present ? rda5807m_hal.tune(khz) : ktamfm_tune_fm(&kt, khz))) {
		return false;
	}
	bc_khz = khz;
	bc_side_a_off();
	return true;
}

// The KTMicro's seek isn't used (a scan steps the frequency); the RDA5807's own seek stays inside the board's band only
// with the core's checks, so neither seeks here (the core doesn't seek)
static bool bc_seek(bool up)
{
	(void)up;
	return false;
}

// The level device after the receiver follows the radio's volume (volume()), as for AM: the receiver stays at a fixed
// broadcast level, muted only at 0
static void bc_volume(uint8_t level)
{
	bc_silent = level == 0;
	kt_level();
}

// No tune-done or stereo reading is known: a tune counts as done at once, mono. station is the receiver's station test
// (a 3-poll debounce left to the caller), rssi the receiver's 0xE6 reading (its scale against dBuV isn't known)
static bool bc_status(bcast_status_t *st)
{
	if (rda_present) {
		if (!bc_on) {
			return false;
		}
		static const uint8_t regs[3] = { RDA5807M_REG_CTRL, RDA5807M_REG_STATUS, RDA5807M_REG_RSSI };
		for (unsigned i = 0; i < 3u; i++) {
			if (!rda5807m_i2c_bus.read(NULL, regs[i], &rda_raw[i])) {
				rda_raw[i] = 0xFFFFu;
			}
		}
		return rda5807m_hal.status(st);
	}
	ktamfm_fm_status_t f;
	if (!bc_on || !ktamfm_fm_status(&kt, &f)) {
		return false;
	}
	st->khz = bc_khz;
	st->tuning = false;
	st->seek_failed = false;
	st->stereo = false;
	st->station = f.station;
	st->rssi = f.rssi;
	return true;
}

static void bc_audio_on(bool on)
{
	bc_audio = on && bc_on;
	kt_level();
	audio_route();
}

const hal_bcast_t d578uv_bcast = {
	.lo_khz = BC_LO_KHZ,
	.hi_khz = BC_HI_KHZ,
	.grid_khz = KTAMFM_FM_STEP_KHZ,
	.power = bc_power,
	.tune = bc_tune,
	.seek = bc_seek,
	.volume = bc_volume,
	.status = bc_status,
	.audio = bc_audio_on,
};
#endif

static void init(void)
{
	mcu_pin_out(PIN_TX_ENABLE, false, false);
	mcu_dac_init(0);
	mcu_pin_out(PIN_RF_SPLIT, false, false);
	sr_shift(sr);	// again with the rail up: whether the register is on it isn't known

	d578uv_bus_init();
	model = d578uv_model_find((const uint8_t *)MCU_FLASH_START, (uint32_t)(uintptr_t)__app_base - MCU_FLASH_START, model_name);

	// Chips in this order: the two LOs, then side B's and side A's transceivers. Side B stays off until the core
	// tunes it (chip 3 kept only with CONFIG_DUAL_WATCH or CONFIG_AM_RX)
#if SIDE_B_CHIPS
	rfbus_3w_t *b3 = &bus_lo_b;
	qa4818_t *c3 = &chip_lo_b;
#else
	rfbus_3w_t bus_lo_b;
	qa4818_t chip_lo_b;
	rfbus_3w_t *b3 = &bus_lo_b;
	qa4818_t *c3 = &chip_lo_b;
#endif
	rfbus_3w_t *b1 = &bus_b;
	qa4818_t *c1 = &chip_b;
	rfbus_3w_attach(&bus_lo, &pins_chip[2]);
	rfbus_3w_attach(b3, &pins_chip[3]);
	rfbus_3w_attach(b1, &pins_chip[1]);
	rfbus_3w_attach(&bus_if, &pins_chip[0]);
	qa4818_attach(&chip_lo, &bus_lo.bus, true);
	qa4818_attach(c3, &b3->bus, true);
	qa4818_attach(c1, &b1->bus, false);
	qa4818_attach(&chip_if, &bus_if.bus, false);
#if D578UV_RF_WX
	rfbus_3w_t *const bus_slot[4] = { &bus_if, b1, &bus_lo, b3 };
	wx_attach(bus_slot);
#endif
	if (IS_QA(2)) {
		qa4818_init_lo(&chip_lo);
	}
	if (IS_QA(3)) {
		qa4818_init_lo(c3);
	}
	if (IS_QA(1)) {
		qa4818_init_trx(c1, GPIO_B_INIT, qa_set(trx_model(1), 1, 0, D578UV_AT32).r49);
	}
	if (IS_QA(0)) {
		qa4818_init_trx(&chip_if, GPIO_A_INIT, qa_set(trx_model(0), 0, 0, D578UV_AT32).r49);
	}
#if D578UV_RF_WX
	wx_init();
#endif
	// The GPS task may have asked for the module's power before the chip was set up; the fan starts off
	uint32_t s = bus_lock();
	chips_ready = true;
#if CONFIG_GPS
	CHIP_GPIO(0, &chip_if, GPIO_GPS, gps_power ? GPIO_GPS : 0);
#endif
	CHIP_GPIO(0, &chip_if, GPIO_FAN, fan_hot ? GPIO_FAN : 0);
	bus_unlock(s);
	chip_off(1, c1);
	chip_off(3, c3);

#if D578UV_LEVEL_IC
	mcu_pin_out(PIN_LEVEL_DATA, false, false);
	mcu_pin_out(PIN_LEVEL_CLK, false, false);
	mcu_swd_release();
#endif
	cal_load();
#if CONFIG_DMR
	burst_init();
#endif
#if KT_USED
	kt_attach();
#endif
}

static void set_mode(radio_mode_t m)
{
	if (!am_leave() && m == mode) {
		return;
	}
	mode = m;
	if (have_rx && !transmitting) {
		rx_setup();
	}
}

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *t)
{
	if (!board_in_band(hz, false)) {
		return false;
	}
	rx_hz = hz;
	rx_bw = bw;
	rx_tone = t != NULL ? *t : (subtone_t){ TONE_NONE, 0 };
	have_rx = true;
	am_leave();
	if (!transmitting) {
		rx_setup();
	}
	return true;
}

static void chips_off(void)
{
	a_kept = false;
	chip_off(0, &chip_if);
	chip_off(2, &chip_lo);
}

// Power saving (hal_radio_t.rx_sleep), FM only: side A's two chips off as before a transmission (chip 0's outputs,
// the band and supply bits, stay), and the whole receive set-up again to wake. Side B and the broadcast receiver run on
static void rx_sleep(bool sleep)
{
	if (mode != RADIO_MODE_FM || transmitting || !have_rx || AM_ON || sleep == asleep) {
		return;
	}
	if (sleep) {
		chips_off();
		asleep = true;
	} else {
		rx_setup();
	}
}

#if CONFIG_DMR
// The digital TX-on: chips off, chip 0 to hz with the digital set, keyed, band bits, 10 ms, then the
// PA is the bursts'. Called before the modem's transmission starts (the core's order), held until tx_off()
static uint16_t dmr_tx_dac;	// the DAC word of the last dmr_tx, for dmr_wake_listen to key again with
static key_listen_t key_listen;	// when dmr_wake_listen keys and when it receives

static bool dmr_tx(uint32_t hz, uint16_t dac)
{
	bool relay = false;
	if (!pa_gate_can_key(mcu_pin_read(PIN_DMR_TX_BURST))) {
		burst_refused++;
		return false;
	}
	transmitting = true;
	dmr_tx_dac = dac;
	tx_hz = hz;	// the modem's set-up for this transmission reads it (d578uv_tx_hz)
	mcu_pin_write(PIN_SPK_MUTE, true);	// the speaker is off while transmitting, as audio_route() keeps it
	chips_off();
#if DUPLEX
	duplexing = duplex_next && src_b;
	duplex_fan = fan_hot;
#endif
#if XBAND_VOICE
	relay = !DUPLEXING && b_relay_on && b_on && !b_dmr && !AM_ON;
	b_relaying = b_relay_dmr = relay;
#endif
	if (!DUPLEXING && !relay) {
		b_pause();
	}
	superhet_tx_t job = { .hz = hz, .synth_hz = synth_hz(hz), .tone = SUPERHET_TONE_NONE, .digital = true, .wide = true };
	a_tx_run(&job);
	band_bits(hz);
	chip0_gpio(GPIO_TX_UHF | GPIO_FAN | GPIO_MIC_MUTE,
		   (hz > UHF_FROM_HZ ? GPIO_TX_UHF : 0) | (!DUPLEXING || fan_hot ? GPIO_FAN : 0));
	chip1_gpio(GPIO_B_RX_TAP, 0);
#if XBAND_VOICE
	if (relay) {
		relay_dmr_mute(!b_open);
		d578uv_modem_route(D578UV_ROUTE_RX);
	}
#endif
	hal_delay_ms(10);
#if DUPLEX
	if (duplexing) {
		frame_begin(hz);
	}
#endif
	burst_arm(dac);
	return true;
}
#endif

#if CONFIG_AIR
// An air session's transmission: chip 0 keyed for it (tx), the samples fed by the baseband's DAC (rxtap_d578uv.c)
bool d578uv_air_keyed(void)
{
	return transmitting && mode == RADIO_MODE_DMR && aux == AUX_LINE;
}
#endif

// Each Mic gain step's gain code (page 0 0x18) and page 1 0x17 level field, from voice at the microphone. The
// calibration block's byte for that field put every code at the deviation limiter, so the steps did nothing. A low
// field keeps the codes linear (their order isn't their level order); step 10 raises the field to reach the limiter
static const uint8_t fm_mic_steps[MIC_GAIN_STEPS + 1][2] = {
	{ 1, 0x08 }, { 1, 0x08 }, { 2, 0x08 }, { 4, 0x08 }, { 3, 0x08 }, { 8, 0x08 },
	{ 9, 0x08 }, { 10, 0x08 }, { 11, 0x08 }, { 15, 0x08 }, { 15, 0x20 },
};
// The FM step, one byte so a change can't pair one row's code with another's field; its row is read at each FM key-up
// and after each tone. A WX4818N keeps its default level: its steps aren't measured
static volatile uint8_t fm_step = MIC_GAIN_UNITY;

// hal_radio_t.mic_gain: the FM code and field here, the digital modes' codec gain in the baseband's set-up
static void mic_gain(int8_t db)
{
	int step = db / MIC_GAIN_STEP_DB + (int)MIC_GAIN_UNITY;

	step = step < 0 ? 0 : step > (int)MIC_GAIN_STEPS ? (int)MIC_GAIN_STEPS : step;
	fm_step = (uint8_t)step;
#if CONFIG_DMR
	d578uv_modem_mic_gain(db);
#endif
}

static void tx_off(void);

static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *t)
{
#if CONFIG_DMR
	bool listen_first = key_listen_tx(&key_listen);	// for this tx() only, refused or not
#endif
#if XBAND_VOICE
	voice_end();
#endif
	if (!board_in_band(hz, true)) {
		return false;
	}
	uint16_t dac = tx_drive_level(hz, power);
	if (dac == 0) {
		return false;	// no calibration here: the override doesn't stand in for one
	}
	if (drive_next != 0) {
		dac = drive_next;
	}
#if CONFIG_AIR
	// P25, NXDN, YSF: an air session's transmission, chip 0 on the 4FSK entry as for DMR, the soft modem's samples on it
	// through the baseband's DAC (rxtap_d578uv.c)
	bool air = mode == RADIO_MODE_DMR && air_tap_is_open();
#else
	bool air = false;
#endif
#if CONFIG_DMR
	burst_disarm();		// keyed again without tx_off(): no burst switches the PA of the new set-up
#endif
	if (beep_hz != 0) {	// a beep cut by the key-up: its tone generator off before the TX set-up
		beeping = false;
		beep_hz = 0;
		// Cut in its silent lead, the beep never comes back to lift side A's level (beep_tone() returns early for
		// a beep that isn't sounding): the receiver's audio after the transmission takes the level again
		beep_quiet = false;
		a_beep_cut();
	}
#if D578UV_PB9
	d578uv_tone_stop();
#endif
	aux = AUX_NONE;
	// The TX start's register 4, by band and level
	aux_write(AUX_TRIM_TX, trim_tx(hz / 10u, band_level(hz, power), cal_uhf[BLK_TRIM_TX], cal_vhf[BLK_TRIM_TX]));
	if (mode == RADIO_MODE_DMR && !air) {
#if CONFIG_DMR
		if (listen_first) {	// still receiving: the first burst keys (dmr_wake_listen)
			dmr_tx_dac = dac;
			tx_hz = hz;
			key_listen_arm(&key_listen);
			return true;
		}
		return dmr_tx(hz, dac);
#else
		return false;
#endif
	}
	bool uhf = hz > UHF_FROM_HZ;
	bool wide = bw == RADIO_BW_25K && !air;
	const uint8_t *mic = fm_mic_steps[fm_step];
	superhet_tx_t job = {
		.hz = hz, .synth_hz = synth_hz(hz), .tone = t != NULL ? chip_tone(t->type) : SUPERHET_TONE_NONE,
		.tone_value = t != NULL ? t->value : 0, .wide = wide,
		.drive = uhf ? cal_uhf[BLK_DRIVE] : cal_vhf[hz >= HZ_200 ? BLK_DRIVE_220 : BLK_DRIVE],
		.cal_ctcss = cal_uhf[BLK_TONE_CTCSS], .cal_dcs = cal_uhf[BLK_TONE_DCS],
		.mic_gain = mic[0], .mic_cal = mic[1],
	};
	if (air) {	// chip 0 on the 4FSK entry, as dmr_tx sets it up
		job.digital = true;
		job.wide = true;
		job.tone = SUPERHET_TONE_NONE;
	}
	tx_hz = hz;
	tx_wide = wide;
	tx_r40 = qa4818_drive_word(hz, wide, job.drive);
	tx_level = superhet_tx_level(&job);
	tx_dcs = superhet_tone_dcs(job.tone);

	transmitting = true;
	mcu_pin_write(PIN_SPK_MUTE, true);	// the speaker is off while transmitting, as audio_route() keeps it
	chips_off();
#if CONFIG_CROSSBAND
	b_relaying = b_relay_on && mode == RADIO_MODE_FM && b_on && !b_dmr && !AM_ON;
	if (!b_relaying)
#endif
	{
		b_pause();
	}
	a_tx_run(&job);
#if CONFIG_AIR
	if (air) {
		aux = AUX_LINE;
	}
#endif
	band_bits(hz);
	chip0_gpio(GPIO_TX_UHF | GPIO_FAN | GPIO_MIC_MUTE,
		   (hz > UHF_FROM_HZ ? GPIO_TX_UHF : 0) | GPIO_FAN);	// the microphone live, as for DMR
	chip1_gpio(GPIO_B_RX_TAP, 0);	// PC0 on side B's audio, which a relay sends
#if CONFIG_CROSSBAND
	if (b_relaying && !d578uv_relay_start()) {
		tx_off();		// nothing to send: not keyed
		return false;
	}
#endif
	hal_delay_ms(10);
	mcu_dac_write(0, dac);
	fm_top = air ? 0u : tx_drive_level(hz, 3u);
	// The PA enable toggled three times 2 ms apart, then held
	for (int i = 0; i < 3; i++) {
		mcu_pin_write(PIN_TX_ENABLE, true);
		hal_delay_ms(2);
		mcu_pin_write(PIN_TX_ENABLE, false);
		hal_delay_ms(2);
	}
	mcu_pin_write(PIN_TX_ENABLE, true);
	return true;
}

// The microphone again after a tone: the chip's voice set-up first, then the mute bit
static void mic_again(void)
{
#if D578UV_PB9
	if (aux == AUX_LINE || IS_WX(0)) {	// a WX4818N's tones come from PB9 too
		d578uv_tone_stop();
	}
#endif
#if D578UV_RF_WX
	if (IS_WX(0)) {
		if (mode == RADIO_MODE_FM) {	// an air session keys with no voice set-up
			wx4818n_line_in(&wx[0], false, &wx_line);
			wx4818n_mic(&wx[0], false, wx_board.mic_word);	// line_in left 0x10 at the line's gain
			wx4818n_tx_drive(&wx[0], wx_drive, wx_level);	// the APRS step (d578uv_line_in) undone
		}
	} else
#endif
	{
		const uint8_t *mic = fm_mic_steps[fm_step];

		qa4818_tx_mic(&chip_if, tx_r40, tx_level, mic[0], mic[1]);
	}
	chip0_gpio(GPIO_MIC_MUTE, 0);
	aux = AUX_NONE;
}

static bool fm_keyed(void)
{
	return transmitting && mode == RADIO_MODE_FM;
}

#if D578UV_PB9
static void line_in(void);
#endif
#if CONFIG_FM_TX_TONES && D578UV_RF_WX
static uint16_t wx_tone_hz;	// the tone a WX4818N side A plays from PB9, tx_tone_key keys it
#endif

// The 1750 Hz burst: on a QA4818N tone drive by band, page 1 0x1B = 5, the microphone muted, then the generator; on a
// WX4818N the tone from PB9 through the line input. Any tone; the core sends 1750 Hz
static bool tx_tone(uint16_t hz)
{
	if (!fm_keyed()) {
		return false;
	}
	if (hz == 0) {
		if (aux != AUX_NONE) {
			mic_again();
		}
		return true;
	}
#if CONFIG_FM_TX_TONES && D578UV_RF_WX
	if (IS_WX(0)) {
		if (aux != AUX_TONE) {
			line_in();
			aux = AUX_TONE;
		}
		wx_tone_hz = hz;
		d578uv_tone_start(hz, true);
		return true;
	}
#endif
	if (aux != AUX_TONE) {
		if (aux != AUX_NONE) {
			mic_again();
		}
		qa4818_tx_aux(&chip_if, false, qa4818_tone_drive_word(tx_hz, tx_wide));
		chip0_gpio(GPIO_MIC_MUTE, GPIO_MIC_MUTE);
		aux = AUX_TONE;
	}
	qa4818_tone_start(&chip_if, hz);
	return true;
}

#if CONFIG_SUBTONE
#define DCS_TURNOFF_DHZ	1344u	// 134.4 Hz, in the tone's Hz x 10 (hal_radio.h)

// The DCS turn-off (hal_radio_t.tx_tail): the sub-audio generator from the code to a 134.4 Hz tone at the DCS level,
// the microphone muted (PTT is up); off: no sub-audio, still keyed. tx_off() ends the transmission as always
static bool tx_tail(bool on)
{
	if (!fm_keyed() || !tx_dcs) {
		return false;
	}
	if (on) {
		chip0_gpio(GPIO_MIC_MUTE, GPIO_MIC_MUTE);
		a_tx_tone(SUPERHET_TONE_CTCSS, DCS_TURNOFF_DHZ, tx_level);
	} else {
		a_tx_tone(SUPERHET_TONE_NONE, 0, 0);
	}
	return true;
}
#endif

// A silent carrier between the marks: the generator off, the microphone still muted
static bool tx_tone_key(bool down)
{
	if (!fm_keyed() || aux != AUX_TONE) {
		return false;
	}
#if CONFIG_FM_TX_TONES && D578UV_RF_WX
	if (IS_WX(0)) {
		d578uv_tone_start(wx_tone_hz, down);
		return true;
	}
#endif
	qa4818_tone_gen(&chip_if, down);
	return true;
}

#if D578UV_PB9
// The DTMF set-up: the chip's audio input pin, the microphone muted, for PB9's audio (tone_d578uv.c): on a QA4818N at
// the calibrated DTMF drive, on a WX4818N the line words at the voice drive. APRS sends its tones the same way; the
// deviation that gives them is inferred
static void line_in(void)
{
	if (aux != AUX_LINE) {
		if (aux != AUX_NONE) {
			mic_again();
		}
#if D578UV_RF_WX
		if (IS_WX(0)) {
			wx4818n_line_in(&wx[0], true, &wx_line);
		} else
#endif
		{
			uint8_t level = cal_uhf[tx_hz > 200000000u ? BLK_DTMF_UHF : BLK_DTMF_VHF];
			qa4818_tx_aux(&chip_if, true, qa4818_line_drive_word(tx_hz, tx_wide, level));
		}
		chip0_gpio(GPIO_MIC_MUTE, GPIO_MIC_MUTE);
		aux = AUX_LINE;
	}
}
#endif

#if CONFIG_APRS || CONFIG_CROSSBAND
bool d578uv_line_in(bool on, bool boost)
{
	if (!on) {
		if (aux == AUX_LINE && fm_keyed()) {
			mic_again();
		}
		return true;
	}
	if (!fm_keyed()) {
		return false;
	}
	line_in();
#if !D578UV_RF_WX
	(void)boost;
#else
	// APRS's tones: one coarse drive step up on a WX4818N (AFSK_AMP_NOMINAL_WX is the level with it); mic_again()
	// puts the drive back. The step raises the chip's deviation limit too, so a relay's voice goes without it
	if (boost && IS_WX(0) && wx_drive != 0) {
		uint16_t d = (uint16_t)(wx_drive + WX_LINE_BOOST);
		wx4818n_tx_drive(&wx[0], d > WX_DRIVE_MAX ? WX_DRIVE_MAX : d, wx_level);
	}
#endif
	return true;
}

#if D578UV_RF_WX
bool d578uv_a_wx(void)
{
	return IS_WX(0);
}
#endif
#endif

#if CONFIG_DTMF
// DTMF: the line input and the pair from PB9. A new digit only changes the pair
static bool tx_dtmf(char digit)
{
	if (!fm_keyed()) {
		return false;
	}
	if (digit == 0) {
		if (aux != AUX_NONE) {
			mic_again();
		}
		return true;
	}
	uint16_t lo, hi;
	if (!dtmf_pair(digit, &lo, &hi)) {
		return false;
	}
	line_in();
	d578uv_dtmf_start(lo, hi);
	return true;
}
#endif

// Side A reports no carrier for RX_BACK_MS after a transmission: back in receive, the chip's signal flag opened the
// squelch on noise for one poll at every unkey, about 50 ms of loud noise from the speaker (measured by microphone)
#define RX_BACK_MS	150u
static uint32_t rx_back_ms;		// hal_millis() at the last tx_off, 0 before any

static void tx_off(void)
{
#if XBAND_VOICE
	voice_end();
#endif
#if CONFIG_DMR
	uint32_t off_us = hal_micros();
	uint32_t fall_us = burst_fall_us;	// before the disarm: no edge counts after it
#endif
	drive_next = 0;		// the override is for one transmission
	fm_top = 0;
#if CONFIG_DMR
	burst_disarm();
	bool armed = key_listen.armed;

	key_listen_end(&key_listen);
	if (armed && !transmitting) {
		return;		// never keyed, or receiving after a wake-up burst: the receiver is as rx() left it
	}
#endif
	pa_off();
#if CONFIG_CROSSBAND
	if (b_relaying) {
		b_relaying = false;
#if XBAND_VOICE
		if (b_relay_dmr) {
			b_relay_dmr = false;
			d578uv_modem_route(D578UV_ROUTE_MIC);
		} else
#endif
		{
			d578uv_relay_stop();
		}
	}
#endif
	if (aux != AUX_NONE) {
		mic_again();	// the chip's voice path for the next key-up, and the tone generator off
	}
	bool b_kept = DUPLEXING;
#if DUPLEX
	if (duplexing) {
		frame_end();
		duplexing = false;
	}
#endif
	sr_set(0, SR_RX_AUDIO);
	a_tx_end();
	chip0_gpio(GPIO_TX_UHF | GPIO_FAN | GPIO_MIC_MUTE, GPIO_MIC_MUTE | (fan_hot ? GPIO_FAN : 0));
	chip1_gpio(GPIO_B_RX_TAP, GPIO_B_RX_TAP);
	chips_off();
	transmitting = false;
	if (have_rx) {
		rx_setup();
	}
#if CONFIG_DMR
	if (fall_us != 0) {
		rx_back_us[0] = off_us - fall_us;
		rx_back_us[1] = hal_micros() - fall_us;
		burst_fall_us = 0;
	}
#endif
	if (b_kept) {
		return;		// side B never stopped, and the baseband has it
	}
	rx_back_ms = hal_millis();
	b_resume();
}

#if CONFIG_DMR
// hal_radio_t.dmr_wake_listen: the chips stay on the transmit frequency from dmr_tx on, so between wake-up bursts the
// radio could not hear the repeater answer
static void dmr_wake_listen(bool listen)
{
	switch (key_listen_set(&key_listen, transmitting, listen)) {
	case KEY_LISTEN_RECEIVE: {
		// A lone burst's modulation outlasts the burst line by 4.5 ms and PE6 by 5.8 ms (top of this file): off at the
		// line's fall would cut the end of every wake-up CSBK
		uint32_t fall_us = burst_fall_us;

		while (fall_us != 0 && hal_micros() - fall_us < 6500u)
			;
		tx_off();
		key_listen_arm(&key_listen);	// after tx_off(), which ends a pending key-up
		break;
	}
	case KEY_LISTEN_KEY:
		if (!dmr_tx(tx_hz, dmr_tx_dac)) {
			key_listen_arm(&key_listen);	// refused: the burst goes without the PA and the wake-up tries again
		}
		break;
	case KEY_LISTEN_NONE:
		break;
	}
}
#endif

// Side A's last raw RSSI (bits 15:0), noise (30:16) and signal flag (31), as status() read them for the radio task
static volatile uint32_t diag_rx;

void d578uv_rx_raw(uint16_t *rssi, uint16_t *noise, bool *signal)
{
	uint32_t v = diag_rx;
	*rssi = (uint16_t)v;
	*noise = (uint16_t)((v >> 16) & 0x7FFFu);
	*signal = (v >> 31) != 0;
}

#if CONFIG_VOX
// The meter's reading, each poll: on an FM transmission (the microphone live unless a tone replaces it) or in FM
// receive, which lifts the microphone mute while the meter runs and puts it back after
static void mic_poll(void)
{
	bool rx = have_rx && !transmitting && mode == RADIO_MODE_FM && !AM_ON;
	bool on = mic_meter() && (fm_keyed() || rx);
	if (rx && on != mic_rx_open) {
		chip0_gpio(GPIO_MIC_MUTE, on ? 0 : GPIO_MIC_MUTE);
		mic_rx_open = on;
	}
	if (!on) {
		mic_lvl = 0;
		return;
	}
	uint16_t v = IS_QA(0) ? qa4818_voice(&chip_if) : 0;	// no voice level known on a WX4818N: VOX never keys
	mic_lvl = miclevel_log(v > MIC_AMP_MAX ? MIC_AMP_MAX : v, MIC_AMP_BITS);
}
#endif

// Side A's FM carrier at a status poll or between them (rx_watch): the gate shut the moment it goes (a_lost_ms)
static void a_carrier(bool signal, uint16_t rssi)
{
	if (mode == RADIO_MODE_DMR || !main_audio) {
		a_rssi_last = rssi;
		return;
	}
	// Gone: both say so, or a read catches it falling (the RSSI down FM_DROP raw steps since the last read, to within
	// FM_DROP of the threshold)
	bool gone = (!signal && rssi < rx_threshold) || (a_rssi_last >= rssi + FM_DROP && rssi < rx_threshold + FM_DROP);
	uint32_t now = hal_millis();
	a_rssi_last = rssi;
	if (!gone) {
		a_carrier_seen = a_carrier_seen || signal;
		if (a_lost_ms != 0) {
			a_lost_ms = 0;
			audio_route();
		}
	} else if (a_carrier_seen && a_lost_ms == 0) {
		a_lost_ms = now | 1u;
		audio_route();
	} else if (a_lost_ms != 0 && now - a_lost_ms >= FM_LOST_MS) {
		a_carrier_seen = false;		// no close: the channel's noise is wanted
		a_lost_ms = 0;
		audio_route();
	}
}

static uint8_t rx_watch(void)
{
	if (!main_audio || mode == RADIO_MODE_DMR || transmitting || !have_rx || asleep || AM_ON) {
		return 0;
	}
	bool signal;
	uint16_t rssi;
#if D578UV_RF_WX
	if (IS_WX(src_b ? 1 : 0)) {
		qa4818_status_t ws;
		chip_status(src_b ? 1 : 0, src_b ? &chip_b : &chip_if, &ws);
		signal = ws.signal;
		rssi = ws.rssi;
	} else
#endif
	qa4818_carrier(src_b ? &chip_b : &chip_if, &signal, &rssi);
	a_carrier(signal, rssi);
	return FM_WATCH_MS;
}

static void status(radio_status_t *st)
{
	fan_poll();
	amp_service();
#if CONFIG_VOX
	mic_poll();
#endif
	if ((transmitting && !DUPLEXING) || !have_rx || asleep || (rx_back_ms != 0 && hal_millis() - rx_back_ms < RX_BACK_MS) ||
	    (rx_setup_ms != 0 && hal_millis() - rx_setup_ms < RX_SETTLE_MS)) {
		st->rssi_dbm = -160;
		st->noise = 127;
		st->carrier = false;
		st->tone_ok = false;
		dmr_heard = false;
		return;
	}
#if CONFIG_AM_RX
	if (am_on) {
		am_status(st);
		return;
	}
#endif
#if DUPLEX
	static radio_status_t talker;	// a repeater: the last reading in the talker's part of a frame
	if (duplexing && frame_ours()) {
		*st = talker;
		return;
	}
#endif
	qa4818_status_t s;
	chip_status(src_b ? 1 : 0, src_b ? &chip_b : &chip_if, &s);
	diag_rx = (uint32_t)s.rssi | (uint32_t)(s.noise & 0x7FFFu) << 16 | (s.signal ? 1u << 31 : 0u);
	a_carrier(s.signal, s.rssi);
	st->rssi_dbm = chip_rssi_dbm(src_b ? 1 : 0, s.rssi);
	st->noise = qa4818_noise(s.noise);
	st->carrier = mode == RADIO_MODE_DMR ? dmr_carrier(src_b ? 1 : 0, &s, dmr_threshold) :
		s.signal && s.rssi >= rx_threshold;
	dmr_heard = false;
#if CONFIG_DMR
	if (mode == RADIO_MODE_DMR) {
		// The level reading starts the chip's sync search; one stuck above its threshold no longer leaves the chip
		// deaf, the engine re-arms it (modem-sct.md 3)
		d578uv_modem_carrier(st->carrier);
		// By the baseband's sync, not the carrier: the carrier threshold sits near the noise, and on a quiet channel
		// it flickered on and dropped beeps (heard as only the amplifier's pop)
		dmr_heard = d578uv_modem_synced();
	}
#endif
	st->tone_ok = qa4818_tone_heard(qa4818_tone_heard_as((qa4818_tone_t)chip_tone(rx_tone.type), a_inverted),
					s.tone_flags);
#if DUPLEX
	talker = *st;
#endif
}

// Beeps (hal_radio_t.beep_tone): side A's chip plays the tone generator to its AF output, which the speaker takes
// whatever the squelch, at the volume. In DMR this takes the chip's output from the baseband for the beep's length.
// Not while transmitting, in AM or with broadcast FM (the speaker's source is the KTMicro receiver then). Not while a
// DMR signal is heard either: the baseband gets nothing to demodulate for the beep's length and loses the call (HIL: an
// emergency call's alert beep cost 12 voice bursts, or ended the call and the rest came as a second, late call). A
// beep sounding when one comes stops
// The tone generator's level rises about 10 dB over its first 30 ms (it runs on the transmit DSP), so each tone runs
// silent first (hal_radio_t.beep_lead_ms): without it a 25 ms key beep never reached its level and sounded louder or
// softer with its length (measured by microphone). The lead also powers the amplifier with the gate open on the chip's
// silent output (audio_route()), so its turn-on pop comes ahead of the tone, not on it. A longer lead (150 ms) or the
// gate open first made the pop no smaller: it is the amplifier's own (PA7). With no hang (front_io.h) each beep has
// its own
#ifndef D578UV_BEEP_LEAD_MS
#define D578UV_BEEP_LEAD_MS	40
#endif
static void beep_tone(uint16_t hz, uint8_t level)
{
	if (hz != 0 && (transmitting || VOICE_ON || !have_rx || AM_ON || BC_HEARD)) {
		return;
	}
	if (dmr_heard) {
		hz = 0;
	}
	if (hz == 0 && beep_hz == 0) {
		return;
	}
	bool sound = hz != 0 && level != 0;
	// The speaker's edges (the tone starts sounding or stops, or the receiver's audio gives way to a silent lead) go
	// through the level faded to its lowest (level_fade()); a change of tone inside a beep doesn't
	if ((sound != beeping || (hz != 0) != (beep_hz != 0)) && level_code_vol >= 0 && !beep_quiet) {
		level_fade(0);
		beep_quiet = true;
	}
	uint16_t was = beep_hz;
	beeping = sound;
	if (hz == 0) {
		beep_hz = 0;
		audio_route();	// the gate shuts first: the chip's output goes back to the receiver below
	}
	if (level != 0) {
#if D578UV_LEVEL_IC
		beep_pct = level;	// the level device carries it (beep_level_code()); the tone at full gain
		beep_gain = 0x7F;
#else
		beep_gain = (uint8_t)((level * 0x7Fu + 50u) / 100u);
#endif
	}
	bool chip = !transmitting && have_rx && (hz != was || level != 0);
	// The gate opens on silence: a running tone (or the receiver's audio) heard through a gate as it opened clicked, so
	// the chip's AF output carries nothing for a silent lead and takes the tone only once the gate is open
	if (chip && !beeping) {
		a_beep(hz, false);
	}
	if (hz != 0) {
		beep_hz = hz;
		audio_route();
	}
	if (chip && beeping) {
		a_beep(hz, true);
	}
	if (beep_quiet && (beeping || hz == 0)) {
		beep_quiet = false;
		level_fade(level_a_want);	// up to the beep, or back to the receiver's audio after it
	}
}

static void audio(bool on)
{
	main_audio = on;
	a_carrier_seen = false;
	a_lost_ms = 0;
#if KT_USED
	kt_level();
#endif
	audio_route();
}

#if CONFIG_APRS_RX || CONFIG_AIR
bool d578uv_rx_a(radio_mode_t m)
{
	return have_rx && mode == m && !transmitting && !AM_ON && !src_b;
}
#endif
#if CONFIG_AIR
bool d578uv_digital(void)
{
	return mode == RADIO_MODE_DMR;
}
#endif

// Side B's trims: in AM register 2 the VHF block's 0x1B and 0xC the air band table at the AM frequency; with side B
// receiving, its band's 0x11 and the table from 0x0D..0x0F at its frequency (with both 0 it hears nothing: measured,
// RSSI unmoved by a strong signal); with broadcast FM and no dual receive register 2 side B's 0x11; else both 0.
// Radio task
#if CONFIG_AM_RX || CONFIG_BCAST_FM || CONFIG_DUAL_WATCH
static void trims_b(void)
{
	uint8_t r2 = 0, rc = 0;
	if (cal_base != 0 && AM_ON) {
		r2 = cal_vhf[BLK_TRIM_AM];
		rc = trim_am(cal_uhf + BLK_TRIM_AM, rx_hz / 10u);
	}
#if CONFIG_DUAL_WATCH
	else if (cal_base != 0 && B_ON) {
		uint32_t f = b_hz / 10u;
		const uint8_t *blk = f >= F10(300) ? cal_uhf : cal_vhf;
		r2 = blk[BLK_TRIM_B];
		rc = trim_lookup(blk + BLK_TRIM_B_PTS, f, f >= F10(200));
	}
#endif
#if CONFIG_BCAST_FM
	else if (cal_base != 0 && bc_on && !B_ON && kt_present) {	// the KTMicro's set-up only
		r2 = cal_vhf[BLK_TRIM_B];
	}
#endif
	aux_write(AUX_TRIM_B, r2);
	aux_write(AUX_TRIM_B_TABLE, rc);
}
#endif

#define REPORT_LOG_PAGE		0xFFu	// chip 5's page for the baseband's report log (no packet TYPE)

// board.chip_reg (debuglink.md 3.24): chips 0-3 are the QA4818s, pages 0 and 1 (not the page register itself); chip
// 4 is the PA5 trims device, registers 0-0xF, write-only; chip 5 the baseband's fields (page the packet TYPE,
// register the field ID; page 0xFF the report log, value 1 logs the field ID's reports, 0 stops, register 0xFF every
// field: sct_dmr_report_log) and chip 6 the bytes of its DMR_CALL_OPTION
bool d578uv_chip_reg(uint8_t chip, uint8_t pg, uint8_t reg, uint32_t *val, bool write)
{
#if CONFIG_DMR
	if (chip == 5 && pg == REPORT_LOG_PAGE) {
		if (write && (*val > 1u || !sct_dmr_report_log(reg, *val != 0)))
			return false;
		*val = sct_dmr_report_logged(reg);
		return true;
	}
	if (chip == 5) {
		return d578uv_modem_field(pg, reg, val, write);
	}
	if (chip == 6) {
		if (pg != 0 || *val > 0xFFu) {
			return false;
		}
		uint8_t b = (uint8_t)*val;

		if (!sct_dmr_call_option(reg, &b, write)) {
			return false;
		}
		*val = b;
		return true;
	}
#endif
	if (!chips_ready || pg > 1) {
		return false;
	}
	if (chip == 4) {
		if (!write || pg != 0 || reg > 0xFu || *val > 0xFFu) {
			return false;
		}
		aux_write(reg, (uint8_t)*val);
		return true;
	}
#if SIDE_B_CHIPS
	qa4818_t *const chips[4] = { &chip_if, &chip_b, &chip_lo, &chip_lo_b };
#else
	qa4818_t *const chips[4] = { &chip_if, &chip_b, &chip_lo, NULL };
#endif
	if (chip > 3 || chips[chip] == NULL || reg == QA4818_REG_PAGE || *val > 0xFFFFu) {
		return false;
	}
	uint32_t s = bus_lock();
#if D578UV_RF_WX
	if (IS_WX(chip)) {
		*val = pg != 0 ? 0u : wx4818n_reg(&wx[chip], reg, (uint16_t)*val, write);
		bus_unlock(s);
		return pg == 0;
	}
#endif
	*val = qa4818_reg(chips[chip], pg, reg, (uint16_t)*val, write);
	bus_unlock(s);
	return true;
}

// board.chip_reg_bytes (debuglink.md 3.24): chip 5's baseband fields of any length, such as the identity queries'
// text, or a write of the vocoder's frames (CHAN_D)
int d578uv_chip_reg_bytes(uint8_t chip, uint8_t pg, uint8_t reg, const uint8_t *data, uint8_t n, uint8_t *out,
			  uint8_t cap)
{
#if CONFIG_DMR
	if (chip == 5 && pg != REPORT_LOG_PAGE) {
		return d578uv_modem_field_bytes(pg, reg, data, n, out, cap);
	}
#else
	(void)chip, (void)pg, (void)reg, (void)data, (void)n, (void)out, (void)cap;
#endif
	return -1;
}

void d578uv_rf_safe(void)
{
#if CONFIG_DMR
	burst_keyed = false;	// a burst edge or the timer after this only switches off
	mcu_exti_disable(BURST_LINE);
#endif
	mcu_pin_force(PIN_TX_ENABLE, false);
#if D578UV_PB9
	d578uv_tone_stop();
#endif
	if (mcu_dac_clocked()) {
		mcu_dac_write(0, 0);
	}
}

const hal_radio_t d578uv_radio = {
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
#if CONFIG_DMR
	.dmr_wake_listen = dmr_wake_listen,
#endif
	.tx_tone = tx_tone,
	.tx_tone_key = tx_tone_key,
#if CONFIG_SUBTONE
	.tx_tail = tx_tail,
#endif
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
	.status = status,
	.rx_watch = rx_watch,
	.audio = audio,
	.rx_sleep = rx_sleep,
	.volume = volume,
	.volume_pcm = true,	// beeps go through the level device, which the volume sets
	.beep_tone = beep_tone,
	.beep_lead_ms = D578UV_BEEP_LEAD_MS,
#if CONFIG_AM_RX
	.rx_am = rx_am,
#endif
#if CONFIG_REF_TRIM
	.ref_trim = ref_trim,
#endif
	.tx_drive_level = tx_drive_level,
	.tx_drive = tx_drive,
	.tx_drive_top = tx_drive_top,
	.tx_drive_now = tx_drive_now,
	.mic_gain = mic_gain,
};
