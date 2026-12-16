// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D radio: the analog BK4819 path over the 3-wire bus (rf_rt4d.c). Receive and analog FM transmit are wired;
// the DMR baseband and AM receive are not. Transmit power is fixed at the chip's maximum until the board's levels
// are calibrated.
#include <stddef.h>
#include <string.h>
#include "rt4d.h"
#include "rt4d_math.h"
#include "rf_rt4d.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "hal_radio.h"
#include "baseband_rt4d.h"
#include "dmr_rt4d.h"
#include "vfo_auto.h"
#include "rt4d_codeplug.h"
#include "host_link.h"
#include "audio_hal.h"
#include "sim_rt4d.h"
#include "storage/storage.h"
#include "settings/settings.h"
#include "mode/mode_profile.h"
#include "config.h"
#if defined(RT4D_K1_UPDATE) || CONFIG_P25 || CONFIG_NXDN
#include "radio/radio.h"
#endif
#if CONFIG_AIR
#include "air_rt4d.h"
#endif
#include "rf/bk4819/bk4819.h"
#if defined(RT4D_DIAG)
#include <stdio.h>
#endif

#if CONFIG_AIR && (CONFIG_P25 || CONFIG_NXDN)
static void vfo_air_tap(const uint8_t *frame, uint16_t nsyms, void *ctx);
#endif

static bk4819_t dev;
static bool ready;
static uint32_t rx_hz;
static bool rx_on;

// The radio's rated bands (hardware-rt4d.md)
static bool in_band(uint32_t hz)
{
	return (hz >= 136000000u && hz <= 174000000u) || (hz >= 400000000u && hz <= 480000000u);
}

// The RT-4D's analog front end, as the stock's analog-mode entry writes it. The generic BK4819 power-on table
// carries the filter set and some of these, but not the VCO/PA bias words this board uses (0x1E, 0x1F, 0x26) and
// not its front-end switch word (0x33). Without them the receiver is deaf and the PA stays cold.
static void analog_setup(void)
{
	bk4819_write(&dev, 0x00, 0x8000);
	hal_delay_ms(10);
	bk4819_write(&dev, 0x00, 0x0000);
	bk4819_write(&dev, 0x37, 0x1D0F);
	bk4819_write(&dev, 0x13, 0x03BE);
	bk4819_write(&dev, 0x12, 0x037B);
	bk4819_write(&dev, 0x11, 0x027B);
	bk4819_write(&dev, 0x10, 0x007A);
	bk4819_write(&dev, 0x14, 0x0019);
	bk4819_write(&dev, 0x49, 0x2A38);
	bk4819_write(&dev, 0x7B, 0x8420);
	bk4819_write(&dev, 0x33, 0x0100);
	bk4819_write(&dev, 0x34, 0x0000);
	bk4819_write(&dev, 0x35, 0x0000);
	bk4819_write(&dev, 0x1E, 0x4C58);
	bk4819_write(&dev, 0x1F, 0xA656);
	bk4819_write(&dev, 0x3E, 0xA037);
	bk4819_write(&dev, 0x7D, 0xE950);
	bk4819_write(&dev, 0x26, 0x13A0);
}

#if defined(RT4D_BB_TRACE)
static void k1_text(const char *s)
{
	for (; *s != 0; s++) {
		at32_uart_put(USART6, (uint8_t)*s);
	}
}
#endif

#if defined(RT4D_BB_PROBE)
static uint32_t probe_at_ms;

static bool bb_ready;

static void probe_once(void)
{
	if (!bb_ready) {
		rt4d_baseband_init();	// lazy: after the UI is up, so a baseband stall cannot block boot
		bb_ready = true;
	}
#if defined(RT4D_BB_TRACE)
	k1_text("#PROBE\r\n");
#endif
	uint8_t f[32];
	uint16_t n = rt4d_dmr_build_simple(f, sizeof(f), 0x25u, 1u);
	if (n != 0u) {
		(void)rt4d_baseband_send(f, n, 100u);
	}
	n = rt4d_dmr_build_key(f, sizeof(f), 0u, 0u);
	if (n != 0u) {
		(void)rt4d_baseband_send(f, n, 100u);
	}
}
#endif

// PCM audio HAL transport: the HF6853 audio bridge through the baseband link (audio_hal.c).
static bool audio_pop(uint8_t ulaw[RT4D_AUDIO_CAPTURE_LEN])
{
	return rt4d_baseband_audio_pop(ulaw);
}

static bool audio_send(const uint8_t *ulaw, uint8_t len, uint8_t *free_out)
{
	if (rt4d_sim_active()) {
		if (free_out != NULL) {
			*free_out = 127u;	// keep the simulated FIFO flowing without touching the quiet HF6853
		}
		(void)ulaw;
		(void)len;
		return true;
	}
	return rt4d_dmr_audio_send_ex(ulaw, len, free_out);
}

static bool audio_query(bool mode2400, uint8_t *free_out)
{
	if (rt4d_sim_active()) {
		if (free_out != NULL) {
			*free_out = 127u;
		}
		return true;
	}
	return rt4d_dmr_audio_query_free(mode2400, free_out);
}

static const rt4d_audio_hal_ops_t audio_hal_ops = {
	.pop_capture = audio_pop,
	.send = audio_send,
	.query_free = audio_query,
};

// P25 voice memory borrows the 4 KB storage sector buffer while a P25 channel runs (task 09): the board's 48 KB
// SRAM has no room for the IMBE state beside the rest of the radio. Storage jobs and writes that need the buffer
// wait (storage_buffer_busy) until P25 ends and releases it.
static void *p25_voice_acquire(size_t *len)
{
	uint8_t *mem = storage_buffer_acquire();

	if (mem != NULL && len != NULL) {
		*len = STORAGE_SECTOR;
	}
	return mem;
}

static void p25_voice_release(void)
{
	storage_buffer_release();
}

static void init(void)
{
	rt4d_audio_hal_bind(&audio_hal_ops);
#if CONFIG_AIR && (CONFIG_P25 || CONFIG_NXDN)
	rt4d_air_set_rx_tap(vfo_air_tap, NULL);
#endif
	rt4d_rf_init();
	bk4819_attach(&dev, rt4d_bk4819_bus());
	bk4819_init_main(&dev);
	analog_setup();
	// Bench default: PA level 3 of 15 (~0x8C). Was 0xBF (maximum). Not per-transmission.
	bk4819_write(&dev, 0x36, 0x008Cu);
	rt4d_audio_set(false);	// analog path
	rt4d_af_mute(true);
#if defined(RT4D_DIAG)
	at32_pin_af(GPIOA, AT32_PIN(11), RT4D_AF_USART6, false);
	at32_uart_start(USART6, 115200, true);
#endif
#if defined(RT4D_BB_TRACE)
	// K1 UART here, after the clock tree and scheduler, so the divisor is valid and TX cannot stall
	// the board init.
	at32_pin_af(GPIOA, AT32_PIN(11), RT4D_AF_USART6, false);
	at32_uart_start(USART6, 115200, true);
	k1_text("#BOOT\r\n");
#endif
	// K1 programming link. PA12 is shared with PTT, so this build gives the host link the pin: the
	// recovery/pass-through path is the priority and input_rt4d.c leaves PA12 as USART6_RX while it is
	// enabled. The radio still receives; PTT is unavailable until the host link is disabled.
	rt4d_host_init(NULL, NULL, NULL);
	rt4d_host_enable(true);
#if defined(RT4D_K1_ECHO)
	rt4d_k1_echo_boot();
#endif
	ready = true;
#if defined(RT4D_BB_PROBE)
	probe_at_ms = hal_millis() - 25000u;	// first probe ~5 s after boot, then every 30 s
#endif
}

static bool dmr_on;

// ---------------------------------------------------------------------------------------------------------------
// VFO modulation auto-detect (Task 16a): HF6853 calibration symbol stream -> controller handoff.
// 16a only auto-enters stock DMR; P25/NXDN remain manual channels until their voice/data path lands.
static rt4d_vfo_dmr_hint_t vfo_dmr_hint = { .cc = 1u, .slot = 1u, .talkgroup = 9u };
static rt4d_vfo_auto_config_t vfo_auto_cfg = {
	.hold_ms = RT4D_VFO_HOLD_MS_DEFAULT,
	.dwell_ms = 1000u,
	.rate_hz = RT4D_VFO_AUTO_RATE_DEFAULT,
	.dmr = { .cc = 1u, .slot = 1u, .talkgroup = 9u },
};
static rt4d_vfo_auto_t vfo_auto;
static bool vfo_auto_inited, vfo_auto_started, vfo_auto_paused;
static uint32_t vfo_auto_hz;
// Extended-mode detection notice for the VFO screen (20 s cooldown; independent of the 10 s detector hold).
static uint8_t vfo_notice_mode;
static uint32_t vfo_notice_ms;

static uint8_t vfo_notice_code(uint8_t mode)
{
	switch (mode) {
	case RT4D_VFO_MODE_YSF: return RADIO_VFO_DETECT_YSF;
	case RT4D_VFO_MODE_M17: return RADIO_VFO_DETECT_M17;
	case RT4D_VFO_MODE_DSTAR: return RADIO_VFO_DETECT_DSTAR;
	default: return RADIO_VFO_DETECT_NONE;
	}
}

static void vfo_notice_note(uint8_t mode, uint32_t now)
{
	uint8_t code = vfo_notice_code(mode);
	if (code != RADIO_VFO_DETECT_NONE) {
		vfo_notice_mode = code;
		vfo_notice_ms = now != 0u ? now : 1u;
	}
}

static void vfo_notice_clear(void)
{
	vfo_notice_mode = RADIO_VFO_DETECT_NONE;
	vfo_notice_ms = 0u;
}
static void vfo_auto_stop(bool restore_analog);
// Task 16b: VFO auto-detect locking P25 or NXDN switches the core's VFO mode (radio_req_mode). While that air mode
// runs from auto, the controller stays locked and the air provider's received symbol records feed its detector
// (rt4d_vfo_air_tap) so the 10 s re-arm hold follows real P25/NXDN syncs; on expiry leave_digital asks the core for
// FM again and auto-detect resumes.
#if CONFIG_AIR
static bool vfo_air_auto;
static uint32_t vfo_air_hz;
#if CONFIG_P25 || CONFIG_NXDN
static void vfo_air_tap(const uint8_t *frame, uint16_t nsyms, void *ctx)
{
	rt4d_vfo_auto_event_t ev;

	(void)ctx;
	if (!vfo_air_auto || !vfo_auto_started) {
		return;
	}
	(void)rt4d_vfo_auto_feed(&vfo_auto, frame, nsyms, hal_millis(), &ev);
}
#endif
#endif
#if defined(RT4D_DIAG)
static uint32_t diag_cal_ok, diag_cal_fail, diag_tap_frames, diag_dmr_locks, diag_fm_fallbacks;
#endif
#if defined(RT4D_K1_UPDATE)
static volatile bool diag_vfo_req, diag_vfo_on;
static volatile uint32_t diag_vfo_hz;
static volatile bool diag_sim_req;
static volatile uint8_t diag_sim_mode, diag_sim_flags;
static volatile uint32_t diag_sim_hz;

// K1 bench hook: queue a VFO auto-detect start/stop for the radio task (status()).
void rt4d_diag_vfo_test(bool on, uint32_t hz)
{
	diag_vfo_hz = hz;
	diag_vfo_on = on;
	diag_vfo_req = true;
}

// K1 bench hook: queue an on-chip receive-simulation start/stop for the radio task.
void rt4d_diag_sim(uint8_t mode, uint8_t flags, uint32_t hz)
{
	diag_sim_mode = mode;
	diag_sim_flags = flags;
	diag_sim_hz = hz;
	diag_sim_req = true;
}

static uint8_t sim_out[128];

static void diag_sim_apply(uint8_t mode, uint8_t flags, uint32_t hz)
{
	// Stop whatever simulation/VFO-auto lock was running before changing the synthetic source or rate.
	if (vfo_auto_started) {
		vfo_auto_stop(true);
	}
	rt4d_sim_stop();
	rt4d_sim_holdoff(hal_millis() + 5000u);
	vfo_auto_cfg.rate_hz = mode == RT4D_SIM_NXDN48 ? 2400u : RT4D_VFO_AUTO_RATE_DEFAULT;
	vfo_auto_inited = false;
	if (mode == RT4D_SIM_OFF) {
		radio_req_vfo(false);	// return to the programmed channel if there is one
		return;
	}
	rt4d_sim_start(mode, flags);
	radio_req_vfo(true);
	radio_req_vfo_set(hz != 0u ? hz : 145500000u);
	radio_req_retune();
}

static void sim_service(void)
{
	if (!rt4d_sim_active() || !vfo_auto_started) {
		return;
	}
	uint32_t now = hal_millis();
	for (uint8_t n = 0; n < 8u; n++) {
		uint16_t len = rt4d_sim_frame(now, sim_out, (uint16_t)sizeof(sim_out));
		if (len == 0u) {
			break;
		}
		rt4d_baseband_sim_feed(sim_out, len);
	}
}
#endif

static bool vfo_start_cal_rx(void *ctx)
{
	(void)ctx;
	if (rt4d_baseband_passthrough_active()) {
		return false;
	}
#if CONFIG_AIR
	bool ok = rt4d_air_calibration_start(vfo_auto_cfg.rate_hz == 2400u);
#else
	bool ok = false;
#endif
#if defined(RT4D_DIAG)
	if (ok) {
		diag_cal_ok++;
	} else {
		diag_cal_fail++;
	}
#endif
	return ok;
}

static void vfo_stop_cal_rx(void *ctx)
{
	(void)ctx;
#if CONFIG_AIR
	rt4d_air_calibration_stop();
#endif
}

static bool vfo_enter_dmr(uint32_t hz, const rt4d_vfo_dmr_hint_t *hint, void *ctx)
{
	(void)ctx;
	if (rt4d_sim_active()) {
		// On-chip simulator: the synthetic DMR stream detected the lock; keep the real HF6853 quiet
		// instead of sending stock-DMR 0x25/0x45/0x48/0x4C/B5 commands (which block status() for
		// 100 ms each when the module is quiet and fail the handoff in a lock/rearm loop).
		dmr_on = false;
		return true;
	}
	uint8_t cc = hint != NULL && hint->cc != 0u ? hint->cc : vfo_dmr_hint.cc;
	uint8_t slot = hint != NULL && hint->slot != 0u ? hint->slot : vfo_dmr_hint.slot;
	uint16_t tg = hint != NULL && hint->talkgroup != 0u ? hint->talkgroup : vfo_dmr_hint.talkgroup;
	if (cc > 15u) {
		cc = 15u;
	}
	if (!rt4d_dmr_enter(0u, 0u)) {
		return false;
	}
	rt4d_dmr_channel_t ch = {
		.power = 0u,
		.cc = cc,
		.slot = (uint8_t)(slot == 2u ? 1u : 0u),
		.tx_hz = hz,
		.rx_hz = hz,
		.bw = 1u,
		.has_offset = false,
		.offset_hz = 0u,
		.flag17 = 0u,
		.tg_low = (uint8_t)tg,
	};
	if (!rt4d_dmr_apply_channel(&ch)) {
		(void)rt4d_dmr_leave();
		return false;
	}
	dmr_on = true;
	rt4d_audio_set(true);
	return true;
}

static void vfo_leave_dmr(void *ctx)
{
	(void)ctx;
	if (dmr_on) {
		if (!rt4d_sim_active()) {
			(void)rt4d_dmr_leave();
		}
		dmr_on = false;
	}
}

// Task 16b: P25 Phase 1 / NXDN auto-start. The core's VFO mode is switched (radio_req_mode); while the air mode runs
// the calibration stream stays up and the air provider supplies received symbol records to the detector above, with
// the voice path (P25 IMBE from the HF6853 audio bridge / NXDN frames) on the AT32. The request is asynchronous: the
// core processes it at its next loop turn (mode_request -> tune -> air_begin), while the controller remains locked.
static bool vfo_enter_p25(uint32_t hz, uint32_t rate_hz, void *ctx)
{
	(void)rate_hz;
	(void)ctx;
#if CONFIG_P25
#if CONFIG_AIR
	vfo_air_auto = true;
	vfo_air_hz = hz;
#endif
	radio_req_mode(RADIO_MODE_P25);
	return true;
#else
	(void)hz;
	return false;
#endif
}

static bool vfo_enter_nxdn(uint32_t hz, uint32_t rate_hz, void *ctx)
{
	(void)ctx;
#if CONFIG_NXDN
#if CONFIG_AIR
	vfo_air_auto = true;
	vfo_air_hz = hz;
#endif
	// The detector rate picks NXDN48 (2400 sym/s) vs NXDN96 (4800 sym/s); the engine's VFO settings take the
	// rate. Post the settings before the mode so the radio task applies them in order.
	{
		radio_nxdn_settings_t s;

		radio_nxdn_settings(&s);
		bool r9600 = rate_hz != 2400u;
		if (s.rate9600 != r9600) {
			s.rate9600 = r9600;
			radio_req_nxdn_settings(&s);
		}
	}
	radio_req_mode(RADIO_MODE_NXDN);
	return true;
#else
	(void)hz;
	(void)rate_hz;
	return false;
#endif
}

static void vfo_leave_digital(void *ctx)
{
	(void)ctx;
#if CONFIG_AIR
	if (vfo_air_auto) {
		vfo_air_auto = false;
		radio_req_mode(RADIO_MODE_FM);	// hold expired or leaving: core returns the VFO to FM (auto-detect restarts)
	}
#endif
}

static void vfo_fm_listen(bool on, void *ctx)
{
	(void)ctx;
	if (on) {
		rt4d_rx_audio();
	} else {
		rt4d_audio_set(true);
	}
}

static const rt4d_vfo_auto_ops_t vfo_auto_ops = {
	.start_cal_rx = vfo_start_cal_rx,
	.stop_cal_rx = vfo_stop_cal_rx,
	.enter_dmr = vfo_enter_dmr,
	.leave_dmr = vfo_leave_dmr,
	.enter_p25 = vfo_enter_p25,
	.enter_nxdn = vfo_enter_nxdn,
	.leave_digital = vfo_leave_digital,
	.fm_listen = vfo_fm_listen,
};

static bool vfo_auto_ensure_init(void)
{
	if (!vfo_auto_inited) {
		// Radio mode profile: Auto (0, default), Radio 1 baseline, Radio 2 extended modes.
		vfo_auto_cfg.profile = mode_profile_normalize((uint8_t)SETTINGS_FIELD(mode_profile));
		vfo_auto_inited = rt4d_vfo_auto_init(&vfo_auto, &vfo_auto_ops, NULL, &vfo_auto_cfg);
	}
	return vfo_auto_inited;
}

static void vfo_auto_stop(bool restore_analog)
{
	vfo_notice_clear();
	if (vfo_auto_started) {
		rt4d_vfo_auto_stop(&vfo_auto);
		vfo_auto_started = false;
		vfo_auto_paused = false;
	}
	if (restore_analog) {
		rt4d_rx_audio();
	}
}

// hal_radio_t.vfo_auto: called by the core after tune() on every VFO/channel change.
static void vfo_auto_hook(bool on, uint32_t hz)
{
	uint32_t now = hal_millis();
	rt4d_vfo_auto_event_t ev;
#if CONFIG_AIR
	bool from_air = false;
#endif

	if (!on) {
#if CONFIG_AIR
		// Tuning the same VFO frequency into the P25/NXDN mode we asked for: keep the locked controller and its
		// calibration stream; the air provider feeds the detector from now on.
		if (vfo_air_auto && hz == vfo_air_hz) {
			return;
		}
		if (vfo_air_auto) {
			// Manual retune or channel change while auto-locked in an air mode: drop the auto lock. A VFO retune
			// returns the VFO to FM (auto-detect restarts at the new frequency); on a programmed channel the core
			// refuses the mode request (kind is not the VFO), so the channel keeps its own mode.
			vfo_air_auto = false;
			radio_req_mode(RADIO_MODE_FM);
		}
#endif
		vfo_auto_stop(true);
		return;
	}
#if CONFIG_AIR
	if (vfo_air_auto) {
		vfo_air_auto = false;
		from_air = true;	// user (or a re-arm) came back to FM: retune the controller so it acquires again
	}
#endif
	if (!vfo_auto_ensure_init()) {
		return;
	}
#if CONFIG_AIR
	if (from_air) {
		vfo_notice_clear();
		rt4d_vfo_auto_tune(&vfo_auto, hz, now, &ev);
		vfo_auto_started = true;
		vfo_auto_paused = false;
		vfo_auto_hz = hz;
		return;
	}
#endif
	if (vfo_auto_started && vfo_auto_hz == hz) {
		// tune() ran rx() (analog AF) again; restore the route the current auto state needs.
		if (rt4d_vfo_auto_locked(&vfo_auto)) {
			rt4d_audio_set(true);
		} else if (rt4d_vfo_auto_fm_fallback(&vfo_auto)) {
			rt4d_rx_audio();
		} else {
			rt4d_audio_set(true);
		}
		return;
	}
	vfo_notice_clear();
	rt4d_vfo_auto_tune(&vfo_auto, hz, now, &ev);
	vfo_auto_started = true;
	vfo_auto_paused = false;
	vfo_auto_hz = hz;
}

static void set_mode(radio_mode_t mode)
{
	// Entering the P25/NXDN air mode we requested from auto (or coming back to FM from it): the vfo_auto hook owns
	// the controller's life across that switch, so don't stop it here (the hook's on=false same-hz path keeps it).
#if CONFIG_AIR
	if (!vfo_air_auto)
#endif
	{
		vfo_auto_stop(false);
	}
	if (mode == RADIO_MODE_DMR) {
		return;	// the channel hook starts the baseband with its CC/slot/TG
	}
	if (dmr_on) {
		(void)rt4d_dmr_leave();
		rt4d_audio_set(false);
		dmr_on = false;
	}
}

// The core hands a DMR channel's air parameters here (hal_radio_t.dmr_channel): the HF6853 takes a whole channel,
// unlike the core's burst modem, so this is the board's high-level DMR entry point.
static void dmr_channel(uint32_t rx_freq, uint32_t tx_freq, uint8_t cc, uint8_t slot, uint16_t talkgroup,
			bool high_power)
{
	if (!dmr_on) {
		rt4d_baseband_init();
		(void)rt4d_dmr_enter(0u, 0u);
		dmr_on = true;
	}
	rt4d_audio_set(true);	// the baseband's digital AF path
	rt4d_dmr_channel_t ch = {
		.power = high_power ? 1u : 0u,
		.cc = (uint8_t)(cc & 0x0Fu),
		.slot = (uint8_t)(slot == 2u ? 1u : 0u),
		.tx_hz = tx_freq,
		.rx_hz = rx_freq,
		.bw = 1u,
		.has_offset = tx_freq != rx_freq,
		.offset_hz = tx_freq > rx_freq ? tx_freq - rx_freq : rx_freq - tx_freq,
		.flag17 = 0u,
		.tg_low = (uint8_t)talkgroup,
	};
	(void)rt4d_dmr_apply_channel(&ch);
	// Per-channel AES-256 policy (docs/spec/rt4d-dmr.md, "AES and regulation"): the stock codeplug's
	// 1-based key index selects the channel's AES-256 key, and 0 means clear. Never force a key from
	// another channel; clear the baseband key when the channel selects none or its selected record is
	// missing/invalid/not AES-256 (ARC/AES-128 are not loaded). SMS follows the same key selection:
	// encrypted when the channel's AES-256 key is active, clear when the channel is clear. No
	// frequency-based gate: the operator selects frequency and encryption mode and is responsible for
	// compliance.
	rt4d_stock_channel_t stock;
	bool matched = rt4d_stock_find_air(rx_freq, tx_freq, (uint8_t)(cc & 0x0Fu),
					   (uint8_t)(slot == 2u ? 1u : 0u), &stock);
	(void)rt4d_stock_apply_key(matched ? &stock : NULL);
}

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone)
{
	if (!ready || !in_band(hz)) {
		return false;
	}
	rt4d_rx_audio();
	bk4819_analog_mode(&dev);
	bk4819_set_freq(&dev, hz);
	// The stock's receive power word and its two-step state entry
	bk4819_write(&dev, 0x37, 0x1F0F);
	bk4819_write(&dev, 0x30, 0x0200);
	if (rx_tone != NULL && rx_tone->type != TONE_NONE) {
		bk4819_set_rx_tone(&dev, (bk4819_tone_t)rx_tone->type, rx_tone->value);
	} else {
		bk4819_set_rx_tone(&dev, BK4819_TONE_NONE, 0);
	}
	bk4819_set_bandwidth(&dev, bw == RADIO_BW_25K ? BK4819_BW_25K : BK4819_BW_12K5);
	// The stock's FM audio-on: set_af(1) = 0x6140. Bit 1 is the mute bit
	// (AF_MUTE is 0x6042), so 0x6142 leaves the audio muted.
	bk4819_set_state(&dev, BK4819_STATE_RX);
	// The chip drops the AF word across the RX transition on the first entry;
	// writing it again after the state change is what a second tune was doing.
	hal_delay_ms(5);
	bk4819_write(&dev, BK4819_REG_AF, 0x6140u);
	rx_hz = hz;
	rx_on = true;
	rt4d_af_mute(false);
	return true;
}

static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone)
{
	if (!ready || !in_band(hz)) {
		return false;
	}
#if CONFIG_AIR
	if (vfo_auto_started && !vfo_air_auto)
#else
	if (vfo_auto_started)
#endif
	{
		rt4d_vfo_auto_stop(&vfo_auto);
		vfo_auto_started = false;
		vfo_auto_paused = true;
		rt4d_rx_audio();
	}
	rt4d_audio_set(false);
	bk4819_set_bandwidth(&dev, bw == RADIO_BW_25K ? BK4819_BW_25K : BK4819_BW_12K5);
	if (tx_tone != NULL && tx_tone->type != TONE_NONE) {
		bk4819_tx_prepare(&dev, (bk4819_tone_t)tx_tone->type, tx_tone->value);
	} else {
		bk4819_tx_prepare(&dev, BK4819_TONE_NONE, 0);
	}
	(void)power;	// TODO: power levels once the board's levels are calibrated; 0x36 stays at its maximum
	// The stock's transmit audio path: AF source 0, the microphone on (0x31 bit 2), the modulator's audio word.
	bk4819_write(&dev, 0x47, 0x6040);
	bk4819_write(&dev, 0x31, (uint16_t)(bk4819_read(&dev, 0x31) | 0x0004u));
	bk4819_write(&dev, 0x28, 0x6B38);
	// The stock's keying sequence: the transmit power word, the sub-audio detector thresholds, the state word 0x0200,
	// then the transmit state. This radio uses the LO's carrier stage (0xC1FE), not the main transmitter (0xC3FE);
	// with a tone it is 0xC3FA instead.
	bk4819_set_freq(&dev, hz);
	bk4819_write(&dev, 0x37, 0x1D0F);
	hal_delay_ms(10);
	bk4819_write(&dev, 0x52, 0x028F);
	bk4819_write(&dev, 0x30, 0x0200);
	bk4819_write(&dev, 0x30, tx_tone != NULL && tx_tone->type != TONE_NONE ? 0xC3FA : 0xC1FE);
	// rx_on stays true: the last receive set-up is still valid, and tx_off()
	// restores it. Clearing it here skipped the whole restore.
	return true;
}

static void tx_off(void)
{
	if (!ready) {
		return;
	}
	bk4819_tx_end(&dev);
	bk4819_write(&dev, 0x31, (uint16_t)(bk4819_read(&dev, 0x31) & ~0x0004u));	// microphone off
	if (rx_on && rx_hz != 0) {
		rt4d_rx_audio();	// back to the radio AF at the amplifier, not the microphone
#if CONFIG_AIR
		if (rt4d_air_open()) {
			rt4d_audio_set(true);	// P25/NXDN: back to the HF6853 digital audio path after the transmission
		}
#endif
		bk4819_set_freq(&dev, rx_hz);
		bk4819_set_state(&dev, BK4819_STATE_RX);
		hal_delay_ms(5);
		bk4819_write(&dev, BK4819_REG_AF, 0x6140u);
		rt4d_af_mute(false);
		if (vfo_auto_paused && vfo_auto_ensure_init() && rx_hz != 0) {
			rt4d_vfo_auto_event_t ev;
			rt4d_vfo_auto_tune(&vfo_auto, rx_hz, hal_millis(), &ev);
			vfo_auto_started = true;
			vfo_auto_paused = false;
			vfo_auto_hz = rx_hz;
		}
	}
}

static void rx_open(bool on)
{
	(void)on;	// no separate receive gate on this board yet
}

static void speaker_mute(bool mute)
{
	rt4d_af_mute(mute);
}

static bool rx_am(uint32_t hz, radio_bw_t bw)
{
	(void)hz; (void)bw;
	return false;	// AM receive is not wired
}

static void rx_sleep(bool sleep)
{
	(void)sleep;
}

static bool tx_dtmf(char digit)
{
	(void)digit;
	return false;
}

static bool tx_tail(bool on)
{
	(void)on;
	return false;
}

static void audio(bool on)
{
	rt4d_af_mute(!on);
}

static void volume(uint8_t percent)
{
	// The stock audio curve for this BK4819: 16 steps, 3 dB each, step 16 the
	// stock top (0 dB, 0xB3FF) and step 1 -45 dB; step 0 mute. The RT-4D's
	// amplifier is quieter than the reference board's and the core defaults to step 8
	// (-24 dB), so floor the range at -12 dB to keep the default audible.
	// The physical VR500 knob remains the main loudness control.
	if (percent > 100) {
		percent = 100;
	}
	unsigned step = rt4d_volume_step(percent);
	if (step == 0) {
		bk4819_write(&dev, BK4819_REG_AF, BK4819_AF_MUTE);
		return;
	}
	int db = rt4d_volume_db((int)step);
	bk4819_write(&dev, BK4819_REG_AF, 0x6140u);
	bk4819_set_af_level_db(&dev, 15, db);
}

#if defined(RT4D_DIAG)
static uint16_t battery_mv_diag(void);
#endif

#if defined(RT4D_DIAG)
static uint16_t battery_mv_diag(void)
{
	uint32_t c = at32_adc_read(20);
	return (uint16_t)(c * 3300u / 4095u * 347u / 47u);
}
#endif

static void vfo_auto_service(void)
{
	if (!vfo_auto_started) {
		return;
	}
	uint32_t now = hal_millis();
	uint8_t frame[RT4D_TAP_BYTES];
	rt4d_vfo_auto_event_t ev;
	// Apply a Radio mode profile change immediately: safely drop any current lock/detection and
	// re-acquire under the new allowed mode class. The stored setting is read live (no flash read stall).
	uint8_t profile = mode_profile_normalize((uint8_t)SETTINGS_FIELD(mode_profile));
	if (profile != rt4d_vfo_auto_profile(&vfo_auto)) {
		uint32_t pmask = rt4d_vfo_auto_set_profile(&vfo_auto, profile, now, &ev);
		if ((pmask & RT4D_VFO_AUTO_EV_PROFILE) != 0u) {
			vfo_notice_clear();
			vfo_auto_cfg.profile = profile;
		}
	}
	while (rt4d_baseband_rx_pop(frame)) {
#if defined(RT4D_DIAG)
		diag_tap_frames++;
#endif
		uint16_t nsyms = vfo_auto_cfg.rate_hz == 2400u ? 72u : (uint16_t)(RT4D_TAP_BYTES * 4u);
		uint32_t dmask = rt4d_vfo_auto_feed(&vfo_auto, frame, nsyms, now, &ev);
		if ((dmask & (RT4D_VFO_AUTO_EV_DETECT | RT4D_VFO_AUTO_EV_SYNC)) != 0u &&
		    rt4d_vfo_auto_state(&vfo_auto) == RT4D_VFO_AUTO_DETECTED) {
			vfo_notice_note(ev.mode, now);
		}
#if defined(RT4D_DIAG)
		if ((dmask & RT4D_VFO_AUTO_EV_LOCK_DMR) != 0u) {
			diag_dmr_locks++;
		}
#else
		(void)dmask;
#endif
	}
	// Simulated DMR: the continuous synthetic symbol stream keeps the detected lock alive (no stock DMR call
	// activity callback on hardware yet); without this the 10 s hold expires and re-arms during a sim segment.
	if (rt4d_sim_mode() == RT4D_SIM_DMR && rt4d_vfo_auto_state(&vfo_auto) == RT4D_VFO_AUTO_LOCK_DMR) {
		rt4d_vfo_auto_activity(&vfo_auto, now);
	}
	uint32_t tmask = rt4d_vfo_auto_tick(&vfo_auto, now, &ev);
#if defined(RT4D_DIAG)
	if ((tmask & RT4D_VFO_AUTO_EV_FM_FALLBACK) != 0u) {
		diag_fm_fallbacks++;
	}
#else
	(void)tmask;
#endif
}

static void status(radio_status_t *st)
{
	if (rt4d_baseband_passthrough_active()) {
		// The K1 bridge needs USART3 interrupts serviced within one byte time. The BK4819's
		// bit-banged 3-wire reads disable interrupts for hundreds of microseconds, so skip
		// all RF polling (and its critical sections) while the bridge owns the link. Keep
		// polling the baseband layer so the bridge's idle auto-reset and LED still run.
		rt4d_baseband_poll();
		st->rssi_dbm = -130;
		st->noise = 255u;
		st->carrier = false;
		st->tone_ok = true;
		st->vfo_detected = RADIO_VFO_DETECT_NONE;
		st->vfo_detected_ms = 0u;
		return;
	}
#if defined(RT4D_K1_UPDATE)
	if (diag_sim_req) {
		diag_sim_req = false;
		diag_sim_apply(diag_sim_mode, diag_sim_flags, diag_sim_hz);
	}
	if (diag_vfo_req) {
		diag_vfo_req = false;
		if (diag_vfo_on) {
			uint32_t hz = diag_vfo_hz != 0u ? diag_vfo_hz : 145500000u;
			static const subtone_t no_tone = { TONE_NONE, 0 };
			if (rx(hz, RADIO_BW_12K5, &no_tone)) {
				vfo_auto_hook(true, hz);
			}
		} else {
			vfo_auto_hook(false, 0u);
		}
	}
	sim_service();
#endif
#if CONFIG_AIR
	rt4d_air_service();
#endif
	vfo_auto_service();
	(void)rt4d_audio_hal_poll();
	if (rt4d_host_enabled()) {
		rt4d_host_poll();
	}
#if defined(RT4D_BB_TRACE)
	static uint32_t hb_ms;
	uint32_t now = hal_millis();
	if (now - hb_ms >= 2000u) {
		hb_ms = now;
		k1_text("#ALIVE\r\n");
	}
#if defined(RT4D_BB_PROBE)
	if ((int32_t)(now - probe_at_ms) >= 30000) {
		probe_at_ms = now;
		probe_once();
	}
#endif
#endif
	// VFO auto-detect leaves the HF6853 streaming 5F5F frames over USART3; the BK4819's
	// bit-banged 3-wire reads disable interrupts long enough to overrun that stream, so
	// skip the RSSI/noise reads while it runs (same rule as the K1 bridge).
	uint16_t r67 = 0, r65 = 0;
	if (!vfo_auto_started) {
		r67 = bk4819_read(&dev, BK4819_REG_RSSI);
		r65 = bk4819_read(&dev, BK4819_REG_NOISE);
	}
	st->rssi_dbm = bk4819_rssi_dbm(r67);
	// 0x65's low seven bits: lower is quieter. The core's squelch opens when this
	// falls under its level's line, so a hard-coded UINT8_MAX kept it shut for good.
	// A quiet channel must stay closed: below -120 dBm there is no carrier to
	// squelch on, so report "can't hear" rather than let the noise number open
	// the audio into static.
	// The BK4819's 0x65 falls on a quiet channel and rises with a signal, which is the opposite
	// of the core's squelch scale (open under the line, closed over it). Feeding it raw meant every
	// quiet channel looked like a carrier: static after every tune, replaced by voice only when a
	// real signal arrived. Mirror it into the core's 0..255 scale with margin around the 58 line
	// (level 3): quiet ~60 -> 80, signal ~90 -> 50.
	// Recovery: inverted 0x65 only (MON fixed, RX audible).
	st->noise = rt4d_squelch_noise(st->rssi_dbm, r65);
	st->carrier = st->rssi_dbm > -105;
	st->tone_ok = true;	// the sub-audio check is the core's
	uint32_t vfo_now = hal_millis();
	if (vfo_notice_mode != RADIO_VFO_DETECT_NONE &&
	    (uint32_t)(vfo_now - vfo_notice_ms) >= RADIO_VFO_DETECT_MS) {
		vfo_notice_clear();
	}
	st->vfo_detected = vfo_notice_mode;
	st->vfo_detected_ms = vfo_notice_mode != RADIO_VFO_DETECT_NONE ? vfo_notice_ms : 0u;
	if (vfo_auto_started && rt4d_vfo_auto_locked(&vfo_auto) &&
	    rt4d_vfo_auto_mode(&vfo_auto) == RT4D_VFO_MODE_DMR) {
		// Stock DMR audio comes from the HF6853, not the BK4819 squelch; keep the core's speaker open.
		if (st->rssi_dbm < -90) {
			st->rssi_dbm = -90;
		}
		st->noise = 0u;
		st->carrier = true;
	}
#if defined(RT4D_DIAG)
	static uint32_t n;
	if ((n++ % 60u) == 0 && !rt4d_baseband_passthrough_active() && !rt4d_baseband_sniff_active()) {
		uint32_t sim_frames = 0, sim_audio = 0, sim_faults = 0, airf = 0;
		rt4d_audio_service_stats_t asvc;
		rt4d_audio_stream_stats_t ast;
		rt4d_sim_get_stats(&sim_frames, &sim_audio, &sim_faults);
		rt4d_audio_hal_get_stats(&asvc, &ast);
#if CONFIG_AIR
		airf = rt4d_air_rx_frames();
#endif
		char line[448];
		int len = snprintf(line, sizeof(line),
			"batt=%u mv=%u r65=%04x r67=%04x rssi=%d noise=%u run=%d st=%u mode=%u hz=%u calok=%u calfail=%u taps=%u ataps=%u rep=%u locks=%u fb=%u rx_on=%d rxb=%u rxe=%u f5f=%u f106=%u f108=%u fbad=%u sim=%u smf=%u sma=%u smx=%u airf=%u ah=%u ab=%u af=%u ap=%u\r\n",
			(unsigned)at32_adc_read(20), (unsigned)battery_mv_diag(),
			(unsigned)r65, (unsigned)r67, (int)st->rssi_dbm, (unsigned)st->noise,
			(int)vfo_auto_started, (unsigned)rt4d_vfo_auto_state(&vfo_auto),
			(unsigned)rt4d_vfo_auto_mode(&vfo_auto), (unsigned)vfo_auto_hz,
			(unsigned)diag_cal_ok, (unsigned)diag_cal_fail, (unsigned)rt4d_baseband_tap_seen_count(),
			(unsigned)diag_tap_frames, (unsigned)rt4d_baseband_replies_count(),
			(unsigned)diag_dmr_locks, (unsigned)diag_fm_fallbacks, (int)rx_on,
			(unsigned)rt4d_baseband_rx_bytes_count(), (unsigned)rt4d_baseband_rx_errors_count(),
			(unsigned)rt4d_baseband_tap_magic_count(), (unsigned)rt4d_baseband_d106_count(),
			(unsigned)rt4d_baseband_d108_count(), (unsigned)rt4d_baseband_tap_bad_count(),
			(unsigned)rt4d_sim_mode(), (unsigned)sim_frames, (unsigned)sim_audio, (unsigned)sim_faults,
			(unsigned)airf, (unsigned)(rt4d_audio_hal_streaming() ? 1u : 0u), (unsigned)asvc.blocks,
			(unsigned)asvc.frames_in, (unsigned)ast.play_bytes);
		for (int i = 0; i < len; i++) {
			at32_uart_put(USART6, (uint8_t)line[i]);
		}
	}
#endif
}

#if defined(RT4D_K1_UPDATE)
// Synthetic public test key for the diagnostic on-chip AES-256 RX simulation (key ID 1, P25 ALGID 0x84 / NXDN
// cipher 3). Not a real traffic key: it is only returned while the simulator is active; release builds never use it.
static const uint8_t rt4d_sim_aes_key[32] = {
	0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
	0x0f, 0x1e, 0x2d, 0x3c, 0x4b, 0x5a, 0x69, 0x78, 0x87, 0x96, 0xa5, 0xb4, 0xc3, 0xd2, 0xe1, 0xf0,
};

static bool rt4d_traffic_key(uint8_t alg, uint16_t kid, uint8_t key[32])
{
	if (!rt4d_sim_active() || kid != 1u || (alg != 0x84u && alg != 3u)) {
		return false;
	}
	memcpy(key, rt4d_sim_aes_key, 32);
	return true;
}
#endif

// Not in board_t yet: hal_radio_t's transmit, DMR and tone entries have no implementation
const hal_radio_t rt4d_radio = {
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
	.audio = audio,
	.volume = volume,
	.status = status,
	.rx_open = rx_open,
	.speaker_mute = speaker_mute,
	.rx_am = rx_am,
	.rx_sleep = rx_sleep,
	.tx_dtmf = tx_dtmf,
	.tx_tail = tx_tail,
	.dmr_channel = dmr_channel,
	.vfo_auto = vfo_auto_hook,
	.p25_voice_acquire = p25_voice_acquire,
	.p25_voice_release = p25_voice_release,
#if defined(RT4D_K1_UPDATE)
	.traffic_key = rt4d_traffic_key,
#endif
};
