// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV diagnostics page lines: the raw readings the bring-up needs: the
// baseband's boot result, the key ladders and microphone lines (to place the keys), the supply and volume pots, the
// NAND's ID, the baseband's CARRIER_READY and received frames, the DMR PA gate's bursts, the GPS receiver's sentences,
// whether the KTMicro receiver answered, side A's raw RSSI, the ID database's NAND range, the serial hand
// microphone's frames, the baseband's own product, versions, customer ID and serial, the Bluetooth module's state
// and versions, and the model with its IFs. Each line keeps its number whatever is built. The gps and rssi lines are in the shape the HIL health
// tests read on every radio (tests/hil/test_health.py)
#include <stddef.h>
#include "d578uv.h"
#include "model_line.h"
#include "pins.h"
#include "mcu_io.h"
#include "config.h"
#if CONFIG_GPS
#include "gps_uart/gps_uart.h"
#endif
#if CONFIG_DMR
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_ident.h"
#endif
#if CONFIG_DEBUGLINK
#include "debuglink/dl_fmt.h"
#endif

#if CONFIG_DIAG

#define DIAG_LINES	(16u + D578UV_RF_WX)
#define DIAG_BT		(13u + D578UV_RF_WX)
#define DIAG_PCM	(14u + D578UV_RF_WX)
#define DIAG_MODEL	(15u + D578UV_RF_WX)	// last, so the lines before keep their numbers

typedef struct {
	char *p, *end;
} out_t;

static void put(out_t *o, const char *s)
{
	while (*s && o->p < o->end) {
		*o->p++ = *s++;
	}
}

static void put_u(out_t *o, uint32_t v)
{
	char t[11];
	int n = 0;
	do {
		t[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v && n < 10);
	while (n && o->p < o->end) {
		*o->p++ = t[--n];
	}
}

static void put_x(out_t *o, uint32_t v, int digits)
{
	for (int i = digits - 1; i >= 0 && o->p < o->end; i--) {
		*o->p++ = "0123456789ABCDEF"[(v >> (4 * i)) & 0xF];
	}
}

#if CONFIG_DMR
// sct_boot_result_t in order (drivers/modem/sct/sct_host.h)
static const char *boot_name(uint8_t r)
{
	static const char *const names[] = { "ok", "bus", "no app", "silent", "no voice" };
	return r < sizeof(names) / sizeof(names[0]) ? names[r] : "?";
}
// The baseband's identity answers (d578uv_modem_identity): product, hardware and software versions as text, then a
// 3-byte BCD customer ID and a 5-byte BCD serial

// A text answer: printable characters up to a NUL, trailing spaces dropped; "?" for none
static void put_text(out_t *o, int q)
{
	const uint8_t *d = NULL;
	int n = d578uv_modem_identity((uint8_t)q, &d);
	while (n > 0 && (d[n - 1] == ' ' || d[n - 1] == 0))
		n--;
	if (n <= 0) {
		put(o, "?");
		return;
	}
	for (int k = 0; k < n && d[k] != 0 && o->p < o->end; k++) {
		uint8_t c = d[k];
		*o->p++ = c >= 0x20 && c < 0x7F ? (char)c : '.';
	}
}

// BCD bytes from..to of the Q_CID_SN answer, two digits each
static void put_bcd(out_t *o, int from, int to)
{
	const uint8_t *d = NULL;
	if (d578uv_modem_identity(SCT_IDENT_CID, &d) < to) {
		put(o, "?");
		return;
	}
	for (int k = from; k < to; k++)
		put_x(o, d[k], 2);
}
#endif

bool d578uv_diag_line(uint8_t i, char *buf, uint8_t len)
{
	if (len == 0 || i >= DIAG_LINES) {
		return false;
	}
	out_t o = { buf, buf + len - 1 };
	switch (i) {
	case 0:
		put(&o, "bb ");
#if CONFIG_DMR
		put(&o, boot_name(d578uv_modem_boot_result()));
		{
			// The last CARRIER_READY, how many went and the re-arms, the frames reported and those after an FEC error
			sct_dmr_stats_t st;
			sct_dmr_get_stats(&st);
			put(&o, " cr ");
			put_u(&o, st.carrier);
			put(&o, "/");
			put_u(&o, st.carrier_sent);
			put(&o, "/");
			put_u(&o, st.carrier_rearms);
			put(&o, " rx ");
			put_u(&o, st.rx_frames);
			put(&o, " fec ");
			put_u(&o, st.rx_fec);
			put(&o, " nak ");
			put_u(&o, st.naks);
			put(&o, "/");
			put_u(&o, st.last_nak);
			put(&o, " rst ");
			put_u(&o, st.chip_restarts);
			put(&o, " wm ");
			put_u(&o, st.mode_timeouts);
			put(&o, " rej ");
			put_u(&o, st.tx_rejected);
			put(&o, " uns ");
			put_u(&o, st.rx_unsupported);
			put(&o, " ply ");
			put_u(&o, st.play_blocks);
		}
#else
		put(&o, "-");
#endif
		break;
	case 1:
		// The ladders' 12-bit samples (4095: no key), PA1 and the microphone lines PA9, PA10: 1 = pulled low
		put(&o, "keys ");
		put_u(&o, mcu_adc_read(ADC_KEY_LADDER0));
		put(&o, " ");
		put_u(&o, mcu_adc_read(ADC_KEY_LADDER1));
		put(&o, " a1 ");
		put_u(&o, !mcu_pin_read(PIN_KEY_SINGLE));
		put(&o, " mic ");
		put_u(&o, !mcu_pin_read(PIN_MIC_LINE9));
		put_u(&o, !mcu_pin_read(PIN_MIC_LINE10));
		break;
	case 2:
		put(&o, "sup ");
		put_u(&o, d578uv_power.supply_mv());
		put(&o, " temp ");
		put_u(&o, mcu_adc_read(ADC_PA_TEMP));
		break;
	case 3:
		put(&o, "vol ");
		put_u(&o, mcu_adc_read(ADC_VOL_A));
		put(&o, " ");
		put_u(&o, mcu_adc_read(ADC_VOL_B));
		break;
	case 4: {
		uint8_t fqca = 0;
		char copy = d578uv_cal_copy(&fqca);
		put(&o, "nand ");
		put_x(&o, nand_store_id(), 4);
		put(&o, copy == 'A' ? " cal A fqca " : copy == 'B' ? " cal B fqca " : " cal none");
		if (copy != 0) {
			put_x(&o, fqca, 2);
		}
		{	// the WX4818N's transmit words: three drives, the CTCSS level, the DCS level; "-" when none were read
			uint16_t w[5];
			bool ok = d578uv_wx_cal(w);
			put(&o, ok ? " wx " : " wx -");
			for (uint8_t k = 0; ok && k < 5u; k++) {
				put_x(&o, w[k], 4);
				put(&o, k < 4u ? "." : "");
			}
		}
		break;
	}
	case 5: {
		// Bursts the gate switched the PA on for, key-ups refused with the burst line already high, and from the last
		// burst's line fall to tx_off() and to the receiver back, in 0.1 ms
		put(&o, "burst ");
#if CONFIG_DMR
		uint32_t bursts, refused, off_us, rx_us;
		d578uv_pa_counts(&bursts, &refused);
		d578uv_rx_back(&off_us, &rx_us);
		put_u(&o, bursts);
		put(&o, " ref ");
		put_u(&o, refused);
		put(&o, " rx ");
		put_u(&o, off_us / 100u);
		put(&o, "/");
		put_u(&o, rx_us / 100u);
#else
		put(&o, "-");
#endif
		break;
	}
	case 6: {
#if CONFIG_GPS
		uint32_t good, bad, bytes;
		mcu_gps_counts(&good, &bad, &bytes);
		put(&o, mcu_gps_present() ? "gps yes " : "gps no ");
		put_u(&o, good);
		put(&o, "/");
		put_u(&o, bad);
		put(&o, " b");
		put_u(&o, bytes);
#else
		put(&o, "gps not built");
#endif
		break;
	}
	case 7:
		put(&o, "bc ");
#if CONFIG_AM_RX || CONFIG_BCAST_FM
		put(&o, d578uv_bc_chip());
#if CONFIG_BCAST_FM
		{
			uint16_t r[3];
			d578uv_bc_raw(r);
			for (unsigned k = 0; k < 3u; k++) {
				put(&o, " ");
				put_x(&o, r[k], 4);
			}
		}
#endif
#else
		put(&o, "-");
#endif
		break;
	case 8: {
		// Chip 0's raw RSSI and noise as the radio task last read them, and its signal flag; a dead bus reads a constant.
		// Then the baseband's DMR sync (no beep while it holds, radio_d578uv.c beep_tone())
		uint16_t rssi, noise;
		bool signal;
		d578uv_rx_raw(&rssi, &noise, &signal);
		put(&o, "rssi ");
		put_u(&o, rssi);
		put(&o, " nz ");
		put_u(&o, noise);
		put(&o, signal ? " sig" : " -");
#if CONFIG_DMR
		put(&o, d578uv_modem_synced() ? " sync" : " -");
#endif
		break;
	}
	case 9: {
		// The ID database's NAND range (nand-blocks.md): logical blocks holding data, spare blocks, bad blocks, and
		// pages lost (unreadable when copied); "off" when it didn't mount (foreign data in it, the stats' first block)
		put(&o, "iddb ");
#if CONFIG_NAND_STORAGE
		nand_blocks_stats_t st;
		nand_store_ext_stats(&st);
		if (st.status == NAND_BLOCKS_MOUNTED) {
			put_u(&o, st.blocks_used);
			put(&o, " free ");
			put_u(&o, st.blocks_free);
			put(&o, " bad ");
			put_u(&o, st.blocks_bad);
			put(&o, " lost ");
			put_u(&o, st.lost);
		} else {
			put(&o, "off ");
			put_u(&o, st.status);
			put(&o, " ");
			put_u(&o, st.foreign_block);
		}
#else
		put(&o, "-");
#endif
		break;
	}
	case 10: {
		// The serial hand microphone: present, its frames accepted, bytes dropped and the key code held (hex)
		hal_hand_mic_stats_t hm;
		d578uv_hand_mic(&hm);
		put(&o, hm.present ? "hmic yes " : "hmic no ");
		put_u(&o, hm.frames);
		put(&o, "/");
		put_u(&o, hm.errors);
		put(&o, " k");
		put_x(&o, hm.key, 2);
		break;
	}
	case 11:
		// The baseband's software and hardware versions and product as it reports them, the software version first so
		// a long answer cuts the product off rather than it
		put(&o, "sct sw ");
#if CONFIG_DMR
		put_text(&o, SCT_IDENT_SW);
		if (sct_ident_supported() >= 0)
			put(&o, sct_ident_supported() > 0 ? " [P]" : " [X]");
		put(&o, " hw ");
		put_text(&o, SCT_IDENT_HW);
		put(&o, " ");
		put_text(&o, SCT_IDENT_PRO);
#else
		put(&o, "-");
#endif
		break;
#if D578UV_RF_WX
	case 13:
		// The RF chip class each slot's probe found, chips 0 to 3: qa (QA4818N), wx (WX4818N) or no
		put(&o, "rf");
		for (uint8_t k = 0; k < 4u; k++) {
			uint8_t kind = d578uv_chip_kind(k);
			put(&o, kind == D578UV_CHIP_WX ? " wx" : kind == D578UV_CHIP_QA ? " qa" : " no");
		}
		break;
#endif
	case DIAG_BT: {
		// The Bluetooth module: its state (probe, cut, boot, none, setup, on, off), its version and the APRS board's,
		// the board's APRS frames (FCS good / bad) and the supply restarts the probe made
		put(&o, "bt ");
#if CONFIG_BT
		bt_diag_t bt;
		bt_dev_diag(&bt);
		put(&o, bt.state);
		put(&o, " ");
		put(&o, bt.module[0] != '\0' ? bt.module : "-");
		if (bt.board[0] != '\0') {
			put(&o, " ");
			put(&o, bt.board);
			put(&o, " a");
			put_u(&o, bt.aprs);
			put(&o, "/");
			put_u(&o, bt.aprs_bad);
		}
		put(&o, " r");
		put_u(&o, bt.restarts);
#else
		put(&o, "-");
#endif
		break;
	}
	case DIAG_MODEL: {
		// The model by the update mode's name and each side's first IF in MHz
		char m[D578UV_MODEL_LINE_MAX];
		d578uv_model_line(m, sizeof(m));
		put(&o, "model ");
		put(&o, m);
		break;
	}
	case DIAG_PCM: {
		// The baseband's PCM stream (pcm_start): microphone blocks in, speaker blocks out, speaker blocks made but
		// never asked for, requests that came before a block was made, microphone blocks dropped while the codec
		// still ran on the previous one, stalls that set the stream up again, a transmission's
		// speaker stalls and the requests in it that took no block
		put(&o, "pcm ");
#if CONFIG_DMR
		sct_dmr_stats_t st;
		sct_dmr_get_stats(&st);
		put_u(&o, st.pcm_mic);
		put(&o, " spk ");
		put_u(&o, st.pcm_spk);
		put(&o, " lost ");
		put_u(&o, st.pcm_spk_lost);
		put(&o, " wait ");
		put_u(&o, st.pcm_spk_wait);
		put(&o, " miclost ");
		put_u(&o, st.pcm_mic_lost);
		put(&o, " stall ");
		put_u(&o, st.pcm_stalls);
		put(&o, "/");
		put_u(&o, st.spk_stalls);
		put(&o, "/");
		put_u(&o, st.spk_held);
#else
		put(&o, "-");
#endif
		break;
	}
	default:
		// Its customer ID and serial number
		put(&o, "sct id ");
#if CONFIG_DMR
		put_bcd(&o, 0, 3);
		put(&o, " sn ");
		put_bcd(&o, 3, 8);
#else
		put(&o, "-");
#endif
		break;
	}
	*o.p = '\0';
	return true;
}

void d578uv_diag_reset(void)
{
#if CONFIG_DMR
	d578uv_pa_counts_reset();
#endif
}

#endif

#if CONFIG_DEBUGLINK && CONFIG_DMR
// sct_tx_early: transmissions ended at the baseband's last burst, not by its report (the key of sct_board_view.c)
bool d578uv_view_line(uint8_t i, char *buf, uint8_t len)
{
	sct_dmr_stats_t st;

	if (i != 0)
		return false;
	sct_dmr_get_stats(&st);
	dl_fmt(buf, len, "sct_tx_early=%lu", (unsigned long)st.tx_early);
	return true;
}
#endif
