// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D168UV debug link view keys (the `board` section, docs/spec/debuglink.md 3.7), for the bring-up's pin checks:
// board.keys_raw is the last matrix scan's closed positions (bit drive x 3 + sense), board.pins the raw levels of the
// power switch (PA0), PF1 (PA13), PF2 (PA14), PTT (PD0) and the charger line (PC13), board.nand_id the NAND's
// manufacturer and device bytes, board.rx_cal the crystal trim and receive filter voltage in use, board.audio the
// speaker request, PA7's level and the chip GPIO lines last written, board.tx the PA's calibration and lines,
// board.adc the receive audio and volume ADC inputs, board.amp_users why the speaker amplifier is on, board.fm_chip
// whether the baseband is set up for FM. The baseband's lines follow (sct_board_view_line)
#include "config.h"
#if CONFIG_DEBUGLINK	// the whole file
#include "d168uv.h"
#include "debuglink/dl_fmt.h"
#include "pins.h"
#include "mcu_io.h"
#include "modem/sct/sct_board.h"

#define BOARD_LINES	10u	// the board's own, then the baseband's

bool d168uv_view_line(uint8_t i, char *buf, uint8_t len)
{
	switch (i) {
	case 0:
		dl_fmt(buf, len, "keys_raw=%05lx", (unsigned long)d168uv_key_raw());
		return true;
	case 1:
		dl_fmt(buf, len, "pins=pa0:%u,pa13:%u,pa14:%u,pd0:%u,pc13:%u", (unsigned)d168uv_power_switch_level(),
		       (unsigned)mcu_pin_read(PIN_KEY_PF1), (unsigned)mcu_pin_read(PIN_KEY_PF2),
		       (unsigned)mcu_pin_read(PIN_PTT), (unsigned)mcu_pin_read(PIN_CHARGER));
		return true;
	case 2:
		dl_fmt(buf, len, "nand_id=%04x", (unsigned)nand_store_id());
		return true;
	case 3:
		dl_fmt(buf, len, "rx_cal=trim:%u,filter:%u", (unsigned)d168uv_rx_trim(), (unsigned)d168uv_rx_filter());
		return true;
	case 4:
		dl_fmt(buf, len, "audio=rx:%u,pa7:%u,gpio:%04x", (unsigned)d168uv_rx_audio(),
		       (unsigned)mcu_pin_read(PIN_SPK_AMP), (unsigned)d168uv_chip_gpio());
		return true;
	case 5:		// the receive audio (PC0) and the volume knob (PC2) ADC inputs, one reading each
		dl_fmt(buf, len, "adc=pc0:%u,pc2:%u", (unsigned)mcu_adc_read(ADC_RX_AUDIO), (unsigned)mcu_adc_read(ADC_VOLUME));
		return true;
	case 6:
#if CONFIG_DMR
		dl_fmt(buf, len, "fm_chip=analog:%u", (unsigned)d168uv_modem_analog_on());
#else
		dl_fmt(buf, len, "fm_chip.built=0");
#endif
		return true;
	case 7:	// the PA DAC at the lowest level at 146 and 446 MHz, the TX enables
		dl_fmt(buf, len, "tx=dac146:%u,dac446:%u,c4:%u,e6:%u,mic:%u", (unsigned)d168uv_tx_dac(146000000u, 0),
		       (unsigned)d168uv_tx_dac(446000000u, 0), (unsigned)mcu_pin_read(PIN_TX_EN_C4),
		       (unsigned)mcu_pin_read(PIN_TX_EN_E6), (unsigned)mcu_pin_read(PIN_MIC_EN));
		return true;
#if CONFIG_NAND_STORAGE
	case 8: {	// the NAND sector layer: status, blocks (bad, free, used, retired), writes, erases, failures, sectors
		nand_sectors_stats_t st;
		nand_store_stats(&st);
		dl_fmt(buf, len, "nand=st:%u,bad:%u,free:%u,used:%u,ret:%u,wr:%lu,er:%lu,vf:%lu,err:%lu,sec:%u", st.status,
		       st.blocks_bad, st.blocks_free, st.blocks_used, st.retired, (unsigned long)st.writes,
		       (unsigned long)st.erases, (unsigned long)st.verify_fails, (unsigned long)st.errors, st.sectors_used);
		return true;
	}
#else
	case 8:		// a placeholder: the lines after it stay listed
		dl_fmt(buf, len, "nand.built=0");
		return true;
#endif
	case 9:		// who keeps the speaker amplifier on (D168UV_AMP_*): 0 while nothing plays
		dl_fmt(buf, len, "amp_users=0x%02x", (unsigned)d168uv_amp_users());
		return true;
	default:
		return sct_board_view_line((uint8_t)(i - BOARD_LINES), buf, len);
	}
}

#endif	// CONFIG_DEBUGLINK
