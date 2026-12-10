// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 diagnostics page: the raw readings the first radio session needs to settle the open pin roles
// (docs/spec/hardware-gd77.md 11): key bits, the battery channel, the chips' answers, the clock
#include <stdio.h>
#include "gd77.h"
#include "dmr_gd77.h"
#include "config.h"
#include "platform.h"
#include "ftfa_math.h"
#include "cal_blocks_gd77.h"
#include "bus_cfg.h"
#include "pins.h"

#if CONFIG_DIAG
bool gd77_diag_line(uint8_t i, char *buf, uint8_t len)
{
	if (len == 0) {
		return false;
	}
	gd77_radio_diag_t d;
	gd77_radio_diag(&d);
	switch (i) {
	case 0:
		snprintf(buf, len, "keys %06lx", (unsigned long)gd77_key_raw());	// column * 5 + row; direct 20-23
		break;
	case 1:
		snprintf(buf, len, "bat raw %u", gd77_battery_raw());
		break;
	case 2:
		snprintf(buf, len, "1846 %s id %04x err %lu", d.rf_ok ? "ok" : "--", d.rf_id, (unsigned long)d.rf_errors);
		break;
	case 3:
		snprintf(buf, len, "c6000 %s", d.c6k_ok ? "ok" : "--");
		break;
	case 4:
		snprintf(buf, len, "rssi %u noise %u", d.rssi, d.noise);
		break;
	case 5: {
		// The NOR part, codeplug writes in place (storage_gd77.h): cpw on, off, or - when not built; status 1 and 2
		uint8_t s1 = 0xFF, s2 = 0xFF;
		(void)gd77_flash_status(&s1, &s2);
		snprintf(buf, len, "nor %06lx cpw %s sr %02x %02x", (unsigned long)gd77_flash_jedec(),
			 CONFIG_GD77_CODEPLUG_WRITE ? (gd77_flash_codeplug_writes() ? "on" : "off") : "-", s1, s2);
		break;
	}
	case 6:
		snprintf(buf, len, "clk %lu %s%s rst %s", (unsigned long)(SystemCoreClock / 1000u),
			 k22f_clock_on_pll() ? "pll" : "fll", k22f_clock_hsrun() ? " hs" : "",
			 k22f_reset_name(k22f_reset_cause()));
		break;
	case 7:
		// Bus status per bus_cfg.h (I2C A, I2C B, NOR, LCD, C6000): 0 ok, 3 = choice not implemented
		snprintf(buf, len, "bus %d%d%d%d%d", gd77_bus_status(0), gd77_bus_status(1), gd77_bus_status(2),
			 gd77_bus_status(3), gd77_bus_status(4));
		break;
	case 8: {
		// EEPROM answer, calibration block state per band (UHF, VHF: o ok, f read failed, b blank, r rejected) and
		// NOR writes refused below 1 MB
		static const char st[] = "-ofbr";
		snprintf(buf, len, "eep %s cal %c%c nor- %lu", gd77_eeprom_present() ? "ok" : "--",
			 st[gd77_cal_state(GD77_CAL_UHF)], st[gd77_cal_state(GD77_CAL_VHF)],
			 (unsigned long)gd77_flash_refusals());
		break;
	}
	case 9: {	// the RF side: DAC0 drive, transmit built, refusals
		snprintf(buf, len, "tx %s dac %u ref %lu", d.tx_build ? "built" : "off", d.drive,
			 (unsigned long)d.tx_refused);
		break;
	}
	case 10: {	// PCM stream: 20 ms blocks, dropped, transmit underruns, I2S errors
#if CONFIG_BEEP || CONFIG_DMR
		gd77_audio_stats_t a;
		gd77_audio_stats(&a);
		snprintf(buf, len, "pcm %s %lu d%lu u%lu e%lu", a.running ? "on" : "off", (unsigned long)a.blocks,
			 (unsigned long)a.dropped, (unsigned long)a.underruns, (unsigned long)a.i2s_errors);
#else
		snprintf(buf, len, "pcm -");
#endif
		break;
	}
	case 11: {	// DMR: slot interrupts (and the other edges dropped), system, RF TX, RF RX interrupts
		gd77_dmr_stats_t m;
		gd77_dmr_stats(&m);
		snprintf(buf, len, "dmr %s ts%lu/%lu si%lu tx%lu rx%lu", m.active ? "on" : "off",
			 (unsigned long)m.slot_ints, (unsigned long)m.slot_dups, (unsigned long)m.sys_ints,
			 (unsigned long)m.rftx_ints, (unsigned long)m.rfrx_ints);
		break;
	}
	case 12: {	// DMR bursts delivered: voice, data and control, CRC errors; voice port errors
		gd77_dmr_stats_t m;
		gd77_dmr_stats(&m);
		snprintf(buf, len, "V%lu D%lu crc%lu vp%lu", (unsigned long)m.rx_voice, (unsigned long)m.rx_data,
			 (unsigned long)m.rx_crc_err, (unsigned long)m.voice_errors);
		break;
	}
#if CONFIG_DMR
	case 13:	// DMR: voice LC headers, terminators, idle, CSBK / MBC delivered
	case 14:	// ... reports dropped: unusable or reverse channel, duplicates, 22 ms or more after the tick
	case 15:	// ... every report by 0x51 sync class (bits 1-0), before filtering
	case 16:	// ... last burst: CC, sync family, slot; raw 0x51 of the last report and the last non-voice one, 0x5F
	case 17:	// ... voice dropped: no superframe on the slot, stale number, lone voice sync
	case 18:	// ... embedded LC at burst F: new, stale, CRC error; at the next A; kept for the next voice burst
	case 19:	// ... post-access (late entry) interrupts and LCs from them, LCs held back as the other slot's
	case 20: {	// ... the last reception's LC trace: captures so far, how and source ID, <ev><res><ticks>/<voice> per look
		hrc6000_dmr_stats_t e;
		gd77_dmr_engine_stats(&e);
		if (i == 13) {
			snprintf(buf, len, "H%lu T%lu I%lu C%lu", (unsigned long)e.rx_lc_header,
				 (unsigned long)e.rx_terminator, (unsigned long)e.rx_idle, (unsigned long)e.rx_csbk);
		} else if (i == 14) {
			snprintf(buf, len, "rc%lu dup%lu oos%lu", (unsigned long)e.rx_rc, (unsigned long)e.rx_dup,
				 (unsigned long)e.rx_out_of_step);
		} else if (i == 15) {
			snprintf(buf, len, "cls %lu/%lu/%lu/%lu", (unsigned long)e.by_class[0],
				 (unsigned long)e.by_class[1], (unsigned long)e.by_class[2], (unsigned long)e.by_class[3]);
		} else if (i == 16) {
			snprintf(buf, len, "cc%u s%u ts%d %02X %02X %02X", e.last_cc, e.last_sync, e.last_ts, e.last_r51,
				 e.last_data_r51, e.last_r5f);
		} else if (i == 17) {
			snprintf(buf, len, "nc%lu st%lu ln%lu", (unsigned long)e.rx_no_call, (unsigned long)e.rx_stale,
				 (unsigned long)e.rx_lone);
		} else if (i == 18) {
			snprintf(buf, len, "lcf %lu/%lu/%lu a%lu k%lu", (unsigned long)e.lc_f_new, (unsigned long)e.lc_f_stale,
				 (unsigned long)e.lc_f_crc, (unsigned long)e.lc_a_new, (unsigned long)e.lc_kept);
		} else if (i == 19) {
			snprintf(buf, len, "le%lu pa%lu os%lu", (unsigned long)e.late_entry, (unsigned long)e.lc_pa_new,
				 (unsigned long)e.lc_other_slot);
		} else {
			int n = snprintf(buf, len, "lt%u %c%lu", e.lc_cap_seq, e.lc_cap_how != 0 ? e.lc_cap_how : '?',
					 (unsigned long)e.lc_cap_src);
			for (uint8_t k = 0; k < e.lc_n && k < HRC6000_LC_TRACE_N && n > 0 && n < (int)len; k++) {
				const hrc6000_lc_trace_t *x = &e.lc_tr[k];
				n += snprintf(buf + n, len - (size_t)n, " %c%c%u/%u", x->ev, x->res, x->tk, x->vss);
			}
		}
		break;
	}
#endif
	default:
		return false;
	}
	return true;
}
#endif

#if CONFIG_DEBUGLINK
static const char *bus_state(gd77_bus_id_t id)
{
	static const char *const names[] = { "ok", "timeout", "refused", "not_implemented", "flash", "nack", "bus" };
	k22f_status_t st = gd77_bus_status(id);
	return (unsigned)st < sizeof(names) / sizeof(names[0]) ? names[st] : "?";
}

// One key per line; every value is read without side effects: GPIO input registers, the clock state, cached ADC
// readings, what the chip drivers found at start-up (docs/spec/hardware-gd77.md 14)
bool gd77_view_line(uint8_t i, char *buf, uint8_t len)
{
	static const char *const bus_names[GD77_BUS_COUNT] = { "i2c_a", "i2c_b", "nor", "lcd", "c6000" };
	gd77_radio_diag_t d;
	hal_chip_t chip;
	uint16_t rst = k22f_reset_cause();

	if (len == 0) {
		return false;
	}
	if (i >= 9u && i < 9u + K22F_PORT_COUNT) {
		uint8_t p = (uint8_t)(i - 9u);
		snprintf(buf, len, "pins.%c=0x%08lx", 'a' + p, (unsigned long)GPIO_PDIR(p));
		return true;
	}
	if (i >= 20u && i < 20u + GD77_BUS_COUNT) {
		uint8_t b = (uint8_t)(i - 20u);
		snprintf(buf, len, "bus.%s=%s:%s", bus_names[b], gd77_bus_cfg[b].hw ? "hw" : "soft", bus_state(b));
		return true;
	}
	switch (i) {
	case 0:
		snprintf(buf, len, "clk.core_hz=%lu", (unsigned long)SystemCoreClock);
		break;
	case 1:
		snprintf(buf, len, "clk.bus_hz=%lu", (unsigned long)k22f_bus_clock());
		break;
	case 2:
		snprintf(buf, len, "clk.source=%s", k22f_clock_on_pll() ? "pll" : "fll");
		break;
	case 3:
		snprintf(buf, len, "clk.hsrun=%u", k22f_clock_hsrun());
		break;
	case 4:
		snprintf(buf, len, "clk.stepped_down=%u", k22f_clock_stepped_down());
		break;
	case 5:
		snprintf(buf, len, "reset.cause=%s", k22f_reset_name(rst));
		break;
	case 6:
		snprintf(buf, len, "reset.srs=0x%04x", rst);
		break;
	case 7:
		(void)k22f_system.chip(&chip);
		snprintf(buf, len, "chip.sdid=0x%08lx", (unsigned long)chip.idcode);
		break;
	case 8:
		(void)k22f_system.chip(&chip);
		snprintf(buf, len, "chip.flash_kb=%u", chip.flash_kb);
		break;
	// 9..13: pins.a .. pins.e above
	case 14:
		snprintf(buf, len, "keys.raw=0x%06lx", (unsigned long)gd77_key_raw());
		break;
	case 15:
		snprintf(buf, len, "adc.dp1=%u", gd77_adc_raw(ADC_CH_BATTERY));
		break;
	case 16:
		snprintf(buf, len, "adc.dp2=%u", gd77_adc_raw(ADC_CH_DP2));
		break;
	case 17:
		snprintf(buf, len, "adc.dp3=%u", gd77_adc_raw(ADC_CH_DP3));
		break;
	case 18:
		gd77_radio_diag(&d);
		snprintf(buf, len, "chip.at1846s=%s:0x%04x", d.rf_ok ? "ok" : "none", d.rf_id);
		break;
	case 19:
		gd77_radio_diag(&d);
		snprintf(buf, len, "chip.hrc6000=%s", d.c6k_ok ? "ok" : "none");
		break;
	// 20..24: bus.<name> above
	case 25:
		snprintf(buf, len, "chip.nor_jedec=0x%06lx", (unsigned long)gd77_flash_jedec());
		break;
	case 26:
		snprintf(buf, len, "chip.eeprom=%s", gd77_eeprom_present() ? "ok" : "none");
		break;
	case 27:
		snprintf(buf, len, "i2c0.errors=%lu", (unsigned long)k22f_i2c0_errors());
		break;
	case 28:
#if CONFIG_USB
		snprintf(buf, len, "usb.trim_error=%u", k22f_usb_trim_error());
#else
		snprintf(buf, len, "usb.built=0");
#endif
		break;
	case 29:
		snprintf(buf, len, "backlight.pwm=%u", gd77_backlight_pwm());
		break;
	case 32:
		snprintf(buf, len, "bus.ee_fast=%u", gd77_bus_fast());	// 0 not tried, 1 in use, 2 check failed, 3 built off
		break;
#if CONFIG_FM_FLAT
	case 33: {
		uint32_t h, o, c;
		gd77_tap_stats(&h, &o, &c);	// halves taken, dropped for a late reader, restarts
		snprintf(buf, len, "tap=%lu,%lu,%lu", (unsigned long)h, (unsigned long)o, (unsigned long)c);
		break;
	}
#endif
	case 30:
	case 31: {
		// EEPROM bytes, its ms, data flash bytes, its ms
		gd77_bus_io_t now, boot;
		gd77_bus_io(&now, &boot);
		const gd77_bus_io_t *x = i == 30 ? &now : &boot;
		snprintf(buf, len, "%s=%lu,%lu,%lu,%lu", i == 30 ? "bus.io" : "bus.io_boot",
			 (unsigned long)x->ee_bytes, (unsigned long)x->ee_ms, (unsigned long)x->nor_bytes,
			 (unsigned long)x->nor_ms);
		break;
	}
	default:
		return false;
	}
	return true;
}
#endif
