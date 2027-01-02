// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RT10's RF chip, an FD6818 or a BK4829 on the same two-wire bus (docs/spec/hardware-rt10.md 7), chosen by the ID
// in register 0x00 at start-up. radio_rt10.c makes these calls for either chip; the FD6818 runs on fd6818.h with the
// RT10's register set, the BK4829 on the bk48xx.h engine with a BK4829 set-up (rf/bk4829/bk4829_setup.h). No platform
// calls here, so the host tests drive it on a fake bus
#ifndef RFCHIP_RT10_H
#define RFCHIP_RT10_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_radio.h"
#include "rf/rfbus/rfbus.h"
#include "rf/bk48xx/bk48xx.h"

// BK48XX: the bk48xx engine (the BK4829, or a BK4819 where BOARD_RF_CHIPS lists one)
typedef enum { RT10_RF_NONE, RT10_RF_FD6818, RT10_RF_BK48XX } rt10_rf_chip_t;

// The chip with this ID on bus, attached; RT10_RF_NONE (and every other call a no-op) for an ID BOARD_RF_CHIPS
// doesn't list
// A part this board attaches (bk48xx_id_start's drives: another ID gets the soft reset and a second read)
bool rt10_rf_drives(uint16_t id);
rt10_rf_chip_t rt10_rf_attach(rfbus_t *bus, uint16_t id);
rt10_rf_chip_t rt10_rf_chip(void);
// The part's name for the chip with this ID (bk48xx_id_name), "unknown" for none
const char *rt10_rf_name(uint16_t id);
// Power-on set, then the analog mode; ends idle. Task level
void rt10_rf_init(void);
// The digital set (DMR) or the analog one; both end idle, the caller tunes
void rt10_rf_mode(bool dmr);
// The BK4829's receive bandwidth for an open P25 or NXDN session, in the digital mode. The FD6818 has one digital set.
// receiving: false while a transmission is on or DMR TX is armed: the bandwidth waits for the next receive tune
void rt10_rf_air(bk48xx_air_t air, bool receiving);
void rt10_rf_idle(void);
// Receive on hz: tune, the bandwidth and receive sub-audio (analog), the AF output, the RX state
void rt10_rf_rx(uint32_t hz, bool wide, const subtone_t *tone, bool af);
// The AF output on (the speaker's audio, or the modem's in DMR) or muted
void rt10_rf_set_af(bool on);
// FM transmit: the TX words while still receiving (sub-audio, PA gain, AF muted), then the tune into TX. The chip sends
// the carrier, the sub-audio and the tones, its microphone input stays off: the modem sends the voice (radio_rt10.c)
void rt10_rf_tx_prepare(const subtone_t *tone, uint32_t hz, uint8_t pa_gain);
void rt10_rf_tx_tune(uint32_t hz, bool wide);
// Tones, tail and sub-audio off, back to RX on the TX frequency
void rt10_rf_tx_end(void);
void rt10_rf_tone(uint16_t hz, uint8_t gain);		// hz 0 = stop
void rt10_rf_dtmf(uint16_t low_hz, uint16_t high_hz);	// low 0 = stop
bool rt10_rf_tx_tail(bool on);
void rt10_rf_tone_key(bool down);
// DMR transmit: the PA gain for the bursts, then each burst's tune (TX on hz, or back to receive at hz)
void rt10_rf_dmr_tx_prepare(uint8_t pa_gain);
void rt10_rf_burst(uint32_t hz, bool tx);
// The receive tone gate: the FD6818's squelch (sq) and compare (css) lines, the BK4829's status register. may_clear as
// fd6818_rx_tone_gate; analog false (DMR): true without a bus frame on the BK4829
bool rt10_rf_tone_gate(const subtone_t *tone, bool sq, bool css, bool analog, bool may_clear);
// The chip is receiving and its synthesizer has no lock. False in any other state, which says nothing
bool rt10_rf_unlocked(void);
// The debug link's CHIP_REG on the chip: page 1 only on the FD6818. False for another chip, page or register
bool rt10_rf_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);
// DAC C in the digital modes: the bias of the modem's AF ADC (its N input), which sets where the chip's 4FSK sits in the
// ADC's range. The two chips rest at different levels, and one's bias loses the other's DMR (hardware-rt10.md 7.1 and
// 7.5). make RT10_DMR_DAC_C=N replaces both on the bench
#ifdef RT10_DMR_DAC_C
#define RT10_DMR_DAC_C_FD6818	RT10_DMR_DAC_C
#define RT10_DMR_DAC_C_BK4829	RT10_DMR_DAC_C
#else
#define RT10_DMR_DAC_C_FD6818	1850u
#define RT10_DMR_DAC_C_BK4829	1620u
#endif
uint16_t rt10_rf_dmr_dac_c(void);
// HR_C7000 RF_MODE bit 15 (receive IQ invert) for this chip's demodulated audio
bool rt10_rf_iq_invert(void);

#endif
