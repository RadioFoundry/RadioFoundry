// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// MD-9600 RF sequencing (rfseq_md9600.h; docs/spec/hardware-md9600.md 5.5, 19.8)
#include <stddef.h>
#include "rfseq_md9600.h"
#include "config.h"
#include "radio/apc_ramp.h"
#include "radio/ref_trim.h"
#include "rf/ak2365a/ak2365a.h"

// Per band: index md9600_band_t (VHF 0, UHF 1)
static const uint8_t ln_t5[2] = { MD9600_LN_T5_V, MD9600_LN_T5_U };
#if CONFIG_MD9600_TX
static const uint8_t ln_c5[2] = { MD9600_LN_C5_V, MD9600_LN_C5_U };
static const uint8_t ln_vco[2] = { MD9600_LN_VCO_V, MD9600_LN_VCO_U };
#endif

static void set(const md9600_rf_ops_t *o, uint8_t line, bool level)
{
	o->line(o->ctx, line, level);
}

static void wait_us(const md9600_rf_ops_t *o, uint32_t us)
{
	if (us != 0) {
		o->delay_us(o->ctx, us);
	}
}

static md9600_rf_err_t fail(md9600_rf_t *rf, md9600_rf_err_t e)
{
	rf->last_err = (uint8_t)e;
	if (e == MD9600_RF_E_BUS || e == MD9600_RF_E_LOCK) {
		rf->errors++;
	} else {
		rf->refused++;
	}
	return e;
}

// --- Lines ---

static void pa_lines_off(const md9600_rf_ops_t *o)
{
	set(o, MD9600_LN_APC, false);
	set(o, MD9600_LN_T5_U, false);
	set(o, MD9600_LN_T5_V, false);
}

// Keep the unused AK2365A receiver off during digital receive, including between TX bursts.
// Detection and FM need both receivers; C5 supplies and RX VCOs stay on in every case.
static void receivers_on(const md9600_rf_ops_t *o, const md9600_rev_desc_t *d, md9600_band_t band, bool dmr)
{
	bool both = !dmr || d == NULL || !d->if_chip;
	pa_lines_off(o);
	set(o, MD9600_LN_POWER, true);
	set(o, MD9600_LN_R5_U, both || band == MD9600_UHF);
	set(o, MD9600_LN_R5_V, both || band == MD9600_VHF);
	set(o, MD9600_LN_C5_U, true);
	set(o, MD9600_LN_C5_V, true);
	set(o, MD9600_LN_VCO_U, true);
	set(o, MD9600_LN_VCO_V, true);
}

static void receivers_off(const md9600_rf_ops_t *o)
{
	pa_lines_off(o);
	set(o, MD9600_LN_FM_SW, false);
	set(o, MD9600_LN_R5_U, false);
	set(o, MD9600_LN_R5_V, false);
	set(o, MD9600_LN_C5_U, false);
	set(o, MD9600_LN_C5_V, false);
	set(o, MD9600_LN_POWER, false);
}

// The APC reference from one value to another in steps (the PA's power ramp): the shared smoothstep shape over the
// span between them, so a ramp from the APC floor keeps the floor as its low end
static void apc_ramp(const md9600_rf_ops_t *o, uint16_t from, uint16_t to)
{
	bool up = to >= from;
	uint16_t lo = up ? from : to, span = (uint16_t)(up ? to - from : from - to);
	for (uint16_t i = 1; i <= MD9600_APC_RAMP_STEPS; i++) {
		uint16_t step = up ? i : (uint16_t)(MD9600_APC_RAMP_STEPS - i);
		o->dac(o->ctx, MD9600_DAC_APC_TUNE_V, (uint16_t)(lo + apc_ramp_level(span, step, MD9600_APC_RAMP_STEPS)));
		if (i < MD9600_APC_RAMP_STEPS) {
			wait_us(o, MD9600_APC_RAMP_STEP_US);
		}
	}
}

void md9600_rf_pa_safe(md9600_rf_t *rf)
{
	const md9600_rf_ops_t *o = rf->ops;
	pa_lines_off(o);
	o->dac(o->ctx, MD9600_DAC_APC_TUNE_V, 0);
	rf->pa_on = false;
}

// --- Synthesizer and IF ---

static uint32_t settle_us(const md9600_rev_desc_t *d, bool tx)
{
	switch (d->pll) {
	case MD9600_PLL_SKY72310: return MD9600_SETTLE_SKY72310_US;
	case MD9600_PLL_PLL1590: return MD9600_SETTLE_PLL1590_US;
	default: return tx ? MD9600_SETTLE_LMX2571_TX_US : MD9600_SETTLE_LMX2571_US;
	}
}

// The words, then the settle time (tx: the transmit one) or the lock indication (bounded). settle false: the words
// only (the caller waits)
static md9600_rf_err_t pll_words(const md9600_rf_ops_t *o, const md9600_rev_desc_t *d, const md9600_pll_plan_t *p,
				 bool settle, bool tx)
{
	for (uint8_t i = 0; i < p->count; i++) {
		if (!o->pll(o->ctx, p->band, p->words[i], p->bits)) {
			return MD9600_RF_E_BUS;
		}
	}
	if (!settle) {
		return MD9600_RF_OK;
	}
	if (o->locked == NULL) {
		wait_us(o, settle_us(d, tx));
		return MD9600_RF_OK;
	}
	for (uint32_t t = 0; t < MD9600_LOCK_TIMEOUT_US; t += MD9600_LOCK_POLL_US) {
		if (o->locked(o->ctx, p->band)) {
			return MD9600_RF_OK;
		}
		wait_us(o, MD9600_LOCK_POLL_US);
	}
	return o->locked(o->ctx, p->band) ? MD9600_RF_OK : MD9600_RF_E_LOCK;
}

static md9600_rf_err_t pll_program(const md9600_rf_ops_t *o, const md9600_rev_desc_t *d, const md9600_pll_plan_t *p)
{
	return pll_words(o, d, p, true, false);
}

// The LMX2571 power-on reset, VHF chip (vhf true) then UHF, then its wait (once per power-up, never on a retune)
static md9600_rf_err_t pll_reset(const md9600_rf_ops_t *o, md9600_rev_t rev, const md9600_rev_desc_t *d, bool vhf)
{
	uint32_t w;
	if (!md9600_pll_reset_word(rev, &w)) {
		return MD9600_RF_OK;
	}
	if ((vhf && !o->pll(o->ctx, MD9600_VHF, w, d->pll_bits)) || !o->pll(o->ctx, MD9600_UHF, w, d->pll_bits)) {
		return MD9600_RF_E_BUS;
	}
	wait_us(o, MD9600_LMX2571_RESET_US);
	return MD9600_RF_OK;
}

// The receiving band's IF: the AK2365A set-up (V1-V4) or the V5 filter and route lines
static md9600_rf_err_t if_setup(const md9600_rf_ops_t *o, const md9600_rev_desc_t *d, uint8_t band, bool wide)
{
	if (d->if_chip) {
		// Keep the unused IF receiver in standby across band changes. Leaving both
		// enabled can prevent the modem from decoding after switching bands.
		if (!o->ifw(o->ctx, (uint8_t)(1u - band), ak2365a_word(AK2365A_REG_SRST, AK2365A_SRST_VALUE)))
			return MD9600_RF_E_BUS;
		uint16_t w[MD9600_IF_WORDS];
		uint8_t n = md9600_if_words(wide, w);
		for (uint8_t i = 0; i < n; i++) {
			if (!o->ifw(o->ctx, band, w[i])) {
				return MD9600_RF_E_BUS;
			}
		}
		wait_us(o, MD9600_IF_CAL_US);
		return MD9600_RF_OK;
	}
	uint8_t lines = md9600_if_lines_v5(band, wide);
	set(o, MD9600_LN_V5_BW_V, (lines & 1u) != 0);
	set(o, MD9600_LN_V5_BW_U, (lines & 2u) != 0);
	set(o, MD9600_LN_V5_ROUTE_V, (lines & 4u) != 0);
	set(o, MD9600_LN_V5_ROUTE_U, (lines & 8u) != 0);
	return MD9600_RF_OK;
}

// --- Set-up ---

// The synthesizer plan for hz under the reference trim (radio-features.md 6.1): the LO goes to f x (1 + trim) +- IF
static bool plan(const md9600_rf_t *rf, uint32_t hz, bool tx, md9600_pll_plan_t *p)
{
	return md9600_pll_plan(rf->rev, ref_trim_tune_hz(hz, rf->trim_ppb), tx, p);
}

void md9600_rf_init(md9600_rf_t *rf, const md9600_rf_ops_t *ops, md9600_rev_t rev, bool confirmed)
{
	*rf = (md9600_rf_t){ .ops = ops, .rev = MD9600_REV_UNKNOWN };
	const md9600_rev_desc_t *d = md9600_rev_desc(rev);
	if (d != NULL && md9600_rev_built(rev)) {
		rf->rev = rev;
		rf->desc = d;
		rf->confirmed = confirmed;
	}
	md9600_rf_pa_safe(rf);
	receivers_off(ops);
	rf->state = MD9600_RF_OFF;
}

md9600_rf_err_t md9600_rf_power_up(md9600_rf_t *rf)
{
	const md9600_rf_ops_t *o = rf->ops;
	if (rf->desc == NULL) {
		return fail(rf, MD9600_RF_E_REV);
	}
	receivers_on(o, rf->desc, rf->desc->vhf_tune_at_power_on ? MD9600_VHF : rf->band, rf->dmr);
	if (rf->desc->if_chip) {
		// The AK2365A needs a hardware reset after its supply comes up
		set(o, MD9600_LN_IF_RST, false);
		wait_us(o, MD9600_IF_RESET_US);
		set(o, MD9600_LN_IF_RST, true);
	}
	md9600_rf_err_t r = pll_reset(o, rf->rev, rf->desc, true);
	if (r != MD9600_RF_OK) {
		return fail(rf, r);
	}
	if (rf->desc->vhf_tune_at_power_on) {
		md9600_pll_plan_t p;
		if (!md9600_pll_plan(rf->rev, MD9600_V4_KICK_HZ, false, &p)) {
			return fail(rf, MD9600_RF_E_BAND);
		}
		md9600_rf_err_t e = pll_program(o, rf->desc, &p);
		if (e != MD9600_RF_OK) {
			return fail(rf, e);
		}
		rf->lo_hz = p.lo_hz;
		rf->band = p.band;
	}
	rf->state = MD9600_RF_RX;
	return MD9600_RF_OK;
}

void md9600_rf_set_dmr(md9600_rf_t *rf, bool dmr)
{
	rf->dmr = dmr;
}

void md9600_rf_sleep(md9600_rf_t *rf)
{
	(void)md9600_rf_pa(rf, false);	// ramped down if it was on, so the PA doesn't splash
	receivers_off(rf->ops);
	rf->state = MD9600_RF_OFF;
}

// --- Receive ---

md9600_rf_err_t md9600_rf_rx(md9600_rf_t *rf, uint32_t hz, bool wide)
{
	const md9600_rf_ops_t *o = rf->ops;
	if (rf->state == MD9600_RF_TX) {
		(void)md9600_rf_pa(rf, false);	// the PA ramped down before anything else moves
		rf->state = MD9600_RF_OFF;
	}
	md9600_rf_pa_safe(rf);
	if (rf->desc == NULL) {
		return fail(rf, MD9600_RF_E_REV);
	}
	md9600_pll_plan_t p;
	if (!plan(rf, hz, false, &p)) {
		return fail(rf, MD9600_RF_E_BAND);
	}
	bool w = wide && !rf->dmr;	// DMR is a 12.5 kHz channel
	rf->rx_valid = true;
	rf->rx_hz = hz;
	rf->rx_wide = wide;

	// Supplies and the RX VCOs before the words, so the loop locks onto the VCO it will use
	receivers_on(o, rf->desc, p.band, rf->dmr);
	md9600_rf_err_t e = pll_program(o, rf->desc, &p);
	if (e != MD9600_RF_OK) {
		md9600_rf_pa_safe(rf);
		return fail(rf, e);
	}
	o->dac(o->ctx, p.band == MD9600_VHF ? MD9600_DAC_APC_TUNE_V : MD9600_DAC_TUNE_U, o->rx_tune(o->ctx, hz));
	e = if_setup(o, rf->desc, p.band, w);
	if (e != MD9600_RF_OK) {
		return fail(rf, e);
	}
	set(o, MD9600_LN_AF_VHF, p.band == MD9600_VHF);
	set(o, MD9600_LN_FM_SW, !rf->dmr);	// FM audio comes from the IF chip's discriminator; DMR from the HR_C6000
	wait_us(o, MD9600_RX_SETTLE_US);
	rf->state = MD9600_RF_RX;
	rf->lo_hz = p.lo_hz;
	rf->band = p.band;
	rf->retunes++;
	return MD9600_RF_OK;
}

// --- Transmit ---

void md9600_rf_confirm(md9600_rf_t *rf, bool on)
{
	if (!on) {
		// Lines and the DAC only (no bus), like the end of any path: nothing keys from here on
		rf->confirmed = false;
		md9600_rf_pa_safe(rf);
	} else if (rf->desc != NULL) {
		rf->confirmed = true;
	}
}

md9600_rf_err_t md9600_rf_tx_check(const md9600_rf_t *rf, uint32_t hz, uint8_t power)
{
	if (!CONFIG_MD9600_TX) {
		return MD9600_RF_E_TX_BUILD;
	}
	if (rf->desc == NULL) {
		return MD9600_RF_E_REV;
	}
	if (!rf->confirmed) {
		return MD9600_RF_E_TX_REV;
	}
	uint8_t band;
	if (!md9600_band_of(hz, &band)) {
		return MD9600_RF_E_BAND;
	}
	uint16_t apc;
	const md9600_rf_ops_t *o = rf->ops;
	if (o->apc == NULL || !o->apc(o->ctx, hz, power, &apc) || apc == 0) {
		return MD9600_RF_E_TX_CAL;
	}
	return MD9600_RF_OK;
}

md9600_rf_err_t md9600_rf_tx(md9600_rf_t *rf, uint32_t hz, bool wide, uint8_t power)
{
	(void)wide;	// FM deviation is the HR_C6000's; the IF filter is a receive setting
	md9600_rf_err_t e = md9600_rf_tx_tune(rf, hz, power, true);
	return e != MD9600_RF_OK ? e : md9600_rf_pa(rf, true);
}

md9600_rf_err_t md9600_rf_tx_tune(md9600_rf_t *rf, uint32_t hz, uint8_t power, bool settle)
{
	(void)md9600_rf_pa(rf, false);	// a retune in transmit: the PA ramped down before the carrier moves
	md9600_rf_err_t e = md9600_rf_tx_check(rf, hz, power);
	if (e != MD9600_RF_OK) {
		return fail(rf, e);
	}
#if CONFIG_MD9600_TX
	const md9600_rf_ops_t *o = rf->ops;
	md9600_pll_plan_t p;
	uint16_t apc = 0;
	if (!plan(rf, hz, true, &p) || !o->apc(o->ctx, hz, power, &apc)) {
		return fail(rf, MD9600_RF_E_BAND);
	}
	uint8_t b = p.band, other = (uint8_t)(1u - b);
	// Receivers off, the band's C5 on and (V4, V5) the other band's off, MOD2 to the band, its TX VCO
	set(o, MD9600_LN_R5_U, false);
	set(o, MD9600_LN_R5_V, false);
	set(o, MD9600_LN_FM_SW, false);
	o->dac(o->ctx, MD9600_DAC_TUNE_U, 0);	// the UHF front-end tune is a receive setting: at 0 in transmit
	set(o, ln_c5[b], true);
	set(o, ln_c5[other], !rf->desc->tx_other_c5_off);
	set(o, MD9600_LN_MOD_VHF, b == MD9600_VHF);
	set(o, ln_vco[b], false);
	set(o, ln_vco[other], true);
	if (!rf->desc->if_chip) {
		// V5: both IF routes to the HR_C6000 off while transmitting, as the original firmware does
		set(o, MD9600_LN_V5_ROUTE_V, false);
		set(o, MD9600_LN_V5_ROUTE_U, false);
	}
	e = pll_words(o, rf->desc, &p, settle, true);
	if (e != MD9600_RF_OK) {
		// No carrier off frequency: back to receive, and report the transmit failure
		md9600_rf_pa_safe(rf);
		if (rf->rx_valid) {
			(void)md9600_rf_rx(rf, rf->rx_hz, rf->rx_wide);
		}
		return fail(rf, e);
	}
	rf->state = MD9600_RF_TX;
	rf->tx_hz = hz;
	rf->tx_band = b;
	rf->apc = apc;
	rf->apc_floor = o->apc_floor != NULL ? o->apc_floor(o->ctx, hz, apc) : 0u;
	if (rf->apc_floor >= apc) {
		rf->apc_floor = 0;	// a drive under the floor (a tx_drive override, never a level): ramp from 0
	}
	rf->lo_hz = p.lo_hz;
	rf->band = b;
	rf->retunes++;
	return MD9600_RF_OK;
#else
	return fail(rf, MD9600_RF_E_TX_BUILD);
#endif
}

md9600_rf_err_t md9600_rf_pa(md9600_rf_t *rf, bool on)
{
	const md9600_rf_ops_t *o = rf->ops;
	if (!on) {
		if (rf->pa_on) {
			apc_ramp(o, rf->apc, rf->apc_floor);
		}
		md9600_rf_pa_safe(rf);
		return MD9600_RF_OK;
	}
	// confirmed again here: a confirmation dropped (md9600_rf_confirm) while a transmission runs must stop its next key-up
	if (rf->state != MD9600_RF_TX || !CONFIG_MD9600_TX || !rf->confirmed) {
		md9600_rf_pa_safe(rf);
		return fail(rf, rf->state != MD9600_RF_TX ? MD9600_RF_E_STATE
			       : !CONFIG_MD9600_TX ? MD9600_RF_E_TX_BUILD : MD9600_RF_E_TX_REV);
	}
	if (rf->pa_on) {
		return MD9600_RF_OK;
	}
	// The reference at the zero-output drive, the band's transmitter supply, the loop, then the reference up to the
	// level. Under the floor the loop loses control and the PA puts out about 10 W
	o->dac(o->ctx, MD9600_DAC_APC_TUNE_V, rf->apc_floor);
	set(o, ln_t5[1u - rf->tx_band], false);
	set(o, ln_t5[rf->tx_band], true);
	wait_us(o, MD9600_TX_SUPPLY_US);
	set(o, MD9600_LN_APC, true);
	rf->pa_on = true;
	apc_ramp(o, rf->apc_floor, rf->apc);
	return MD9600_RF_OK;
}

uint32_t md9600_rf_tx_settle_us(const md9600_rf_t *rf)
{
	return rf->desc != NULL ? settle_us(rf->desc, true) + MD9600_TX_SUPPLY_US : 0u;
}

md9600_rf_err_t md9600_rf_pa_burst(md9600_rf_t *rf, bool on)
{
	const md9600_rf_ops_t *o = rf->ops;
	if (!on) {
		// The ramp down, the loop open, then the transmitter supply off (2.5: per burst T5 and the loop toggle)
		if (rf->pa_on) {
			uint32_t span = (uint32_t)(rf->apc - rf->apc_floor);
			for (uint32_t i = 1; i <= MD9600_BURST_RAMP_STEPS; i++) {
				o->dac(o->ctx, MD9600_DAC_APC_TUNE_V,
				       (uint16_t)(rf->apc - span * i / MD9600_BURST_RAMP_STEPS));
				if (i < MD9600_BURST_RAMP_STEPS) {
					wait_us(o, MD9600_BURST_RAMP_STEP_US);
				}
			}
		}
		set(o, MD9600_LN_APC, false);
		o->dac(o->ctx, MD9600_DAC_APC_TUNE_V, 0);
		set(o, MD9600_LN_T5_U, false);
		set(o, MD9600_LN_T5_V, false);
		rf->pa_on = false;
		return MD9600_RF_OK;
	}
	uint32_t step = 0, us = 0;
	md9600_rf_err_t e;
	do {
		wait_us(o, us);
		e = md9600_rf_pa_step(rf, step++, &us);
	} while (e == MD9600_RF_OK && us != 0);
	return e;
}

md9600_rf_err_t md9600_rf_pa_step(md9600_rf_t *rf, uint32_t step, uint32_t *next_us)
{
	const md9600_rf_ops_t *o = rf->ops;
	*next_us = 0;
	// confirmed again here: a confirmation dropped (md9600_rf_confirm) while a transmission runs must stop its next key-up
	if (rf->state != MD9600_RF_TX || !CONFIG_MD9600_TX || !rf->confirmed) {
		md9600_rf_pa_safe(rf);
		return fail(rf, rf->state != MD9600_RF_TX ? MD9600_RF_E_STATE
			       : !CONFIG_MD9600_TX ? MD9600_RF_E_TX_BUILD : MD9600_RF_E_TX_REV);
	}
	if (step == 0) {
		if (rf->pa_on) {
			return MD9600_RF_OK;
		}
		o->dac(o->ctx, MD9600_DAC_APC_TUNE_V, rf->apc_floor);
		set(o, ln_t5[1u - rf->tx_band], false);
		set(o, ln_t5[rf->tx_band], true);
		*next_us = MD9600_BURST_T5_US;
		return MD9600_RF_OK;
	}
	if (step > MD9600_BURST_RAMP_STEPS) {
		return MD9600_RF_OK;
	}
	if (step == 1) {
		set(o, MD9600_LN_APC, true);
		rf->pa_on = true;
	}
	o->dac(o->ctx, MD9600_DAC_APC_TUNE_V,
	       (uint16_t)(rf->apc_floor + (uint32_t)(rf->apc - rf->apc_floor) * step / MD9600_BURST_RAMP_STEPS));
	*next_us = step < MD9600_BURST_RAMP_STEPS ? MD9600_BURST_RAMP_STEP_US : 0u;
	return MD9600_RF_OK;
}

static md9600_rf_err_t pa_point_check(md9600_rf_t *rf)
{
	// confirmed again here: a confirmation dropped (md9600_rf_confirm) while a transmission runs must stop its next key-up
	if (rf->state != MD9600_RF_TX || !CONFIG_MD9600_TX || !rf->confirmed) {
		md9600_rf_pa_safe(rf);
		return fail(rf, rf->state != MD9600_RF_TX ? MD9600_RF_E_STATE
			       : !CONFIG_MD9600_TX ? MD9600_RF_E_TX_BUILD : MD9600_RF_E_TX_REV);
	}
	return MD9600_RF_OK;
}

md9600_rf_err_t md9600_rf_pa_supply(md9600_rf_t *rf)
{
	const md9600_rf_ops_t *o = rf->ops;
	md9600_rf_err_t e = pa_point_check(rf);
	if (e == MD9600_RF_OK) {
		set(o, ln_t5[1u - rf->tx_band], false);
		set(o, ln_t5[rf->tx_band], true);
	}
	return e;
}

md9600_rf_err_t md9600_rf_pa_loop(md9600_rf_t *rf)
{
	md9600_rf_err_t e = pa_point_check(rf);
	if (e == MD9600_RF_OK) {
		set(rf->ops, MD9600_LN_APC, true);
		rf->pa_on = true;
	}
	return e;
}

md9600_rf_err_t md9600_rf_pa_ref(md9600_rf_t *rf, uint16_t dac)
{
	md9600_rf_err_t e = pa_point_check(rf);
	if (e == MD9600_RF_OK) {
		rf->ops->dac(rf->ops->ctx, MD9600_DAC_APC_TUNE_V, dac < rf->apc_floor ? rf->apc_floor : dac);
	}
	return e;
}

md9600_rf_err_t md9600_rf_pa_drive(md9600_rf_t *rf, uint16_t dac)
{
	const md9600_rf_ops_t *o = rf->ops;
	md9600_rf_err_t e = pa_point_check(rf);
	if (e != MD9600_RF_OK) {
		return e;
	}
	if (dac == 0u) {
		set(o, MD9600_LN_APC, false);
		o->dac(o->ctx, MD9600_DAC_APC_TUNE_V, rf->apc_floor);
		return MD9600_RF_OK;
	}
	o->dac(o->ctx, MD9600_DAC_APC_TUNE_V, dac);
	set(o, MD9600_LN_APC, true);
	rf->pa_on = true;
	return MD9600_RF_OK;
}

md9600_rf_err_t md9600_rf_burst_rx(md9600_rf_t *rf)
{
	const md9600_rf_ops_t *o = rf->ops;
	if (rf->state != MD9600_RF_TX || !rf->rx_valid || rf->desc == NULL) {
		return MD9600_RF_E_STATE;
	}
	md9600_pll_plan_t p;
	if (!plan(rf, rf->rx_hz, false, &p)) {
		return fail(rf, MD9600_RF_E_BAND);
	}
	md9600_rf_pa_safe(rf);
	receivers_on(o, rf->desc, p.band, rf->dmr);
	md9600_rf_err_t e = pll_words(o, rf->desc, &p, false, false);
	if (e != MD9600_RF_OK) {
		return fail(rf, e);
	}
	o->dac(o->ctx, p.band == MD9600_VHF ? MD9600_DAC_APC_TUNE_V : MD9600_DAC_TUNE_U, o->rx_tune(o->ctx, rf->rx_hz));
	if (!rf->desc->if_chip) {
		// V5: the IF routes transmit dropped (lines only, no wait)
		(void)if_setup(o, rf->desc, p.band, rf->rx_wide && !rf->dmr);
	}
	set(o, MD9600_LN_AF_VHF, p.band == MD9600_VHF);
	set(o, MD9600_LN_FM_SW, false);
	rf->state = MD9600_RF_RX;
	rf->lo_hz = p.lo_hz;
	rf->band = p.band;
	return MD9600_RF_OK;
}

md9600_rf_err_t md9600_rf_rx_resume(md9600_rf_t *rf)
{
	const md9600_rf_ops_t *o = rf->ops;
	if (rf->state != MD9600_RF_RX || !rf->rx_valid || rf->desc == NULL || rf->pa_on) {
		return MD9600_RF_E_STATE;
	}
	o->dac(o->ctx, rf->band == MD9600_VHF ? MD9600_DAC_APC_TUNE_V : MD9600_DAC_TUNE_U, o->rx_tune(o->ctx, rf->rx_hz));
	return MD9600_RF_OK;
}

void md9600_rf_tx_off(md9600_rf_t *rf)
{
	(void)md9600_rf_pa(rf, false);
	if (rf->state != MD9600_RF_TX) {
		return;
	}
	rf->state = MD9600_RF_OFF;
	if (rf->rx_valid) {
		(void)md9600_rf_rx(rf, rf->rx_hz, rf->rx_wide);
	} else {
		receivers_on(rf->ops, rf->desc, rf->band, rf->dmr);
		rf->state = MD9600_RF_RX;
	}
}

// --- Probe ---

md9600_rev_t md9600_rf_probe(const md9600_rf_ops_t *o, uint32_t hz, uint16_t threshold)
{
	md9600_rev_t cand[MD9600_REV_COUNT];
	uint16_t level[MD9600_REV_COUNT];
	uint8_t n = 0;
	o->dac(o->ctx, MD9600_DAC_APC_TUNE_V, 0);
	receivers_on(o, NULL, MD9600_UHF, false);
	wait_us(o, MD9600_PROBE_SETTLE_US);
	uint16_t base = o->noise(o->ctx, MD9600_UHF);
	for (int r = MD9600_REV_COUNT - 1; r > MD9600_REV_UNKNOWN; r--) {
		const md9600_rev_desc_t *d = md9600_rev_desc((md9600_rev_t)r);
		md9600_pll_plan_t p;
		if (!md9600_rev_built((md9600_rev_t)r) || !md9600_pll_plan((md9600_rev_t)r, hz, false, &p)) {
			continue;
		}
		pa_lines_off(o);	// before every candidate: a wrong word may not leave anything keyed
		if (d->if_chip) {
			// Never drives PE15 on a board that may be V5 (its use there is unknown): no reset pulse
			(void)if_setup(o, d, MD9600_UHF, true);
		}
		(void)pll_reset(o, (md9600_rev_t)r, d, false);	// the probe listens on UHF only
		(void)pll_program(o, d, &p);
		if (!d->if_chip) {
			(void)if_setup(o, d, MD9600_UHF, true);
		}
		wait_us(o, MD9600_PROBE_SETTLE_US);
		cand[n] = (md9600_rev_t)r;
		level[n++] = o->noise(o->ctx, MD9600_UHF);
	}
	receivers_off(o);
	return md9600_rev_probe_pick(base, level, cand, n, threshold);
}

// --- AK2365A read test ---

#define IF_SOFT_RESET	0x08AAu		// register 4 = 0xAA: every register back to its default (hardware-md9600.md 5.4)

md9600_if_t md9600_rf_if_detect(const md9600_rf_ops_t *o)
{
	if (o->if_read == NULL || o->if_rst_pull == NULL) {
		return MD9600_IF_UNKNOWN;
	}
	uint16_t r[2][2][MD9600_IF_PATTERNS] = { 0 };
	bool ok = true;
	receivers_on(o, NULL, MD9600_UHF, false);
	wait_us(o, MD9600_RX_SETTLE_US);	// the AK2365A runs from the receiver supply
	// The reset low pulse (at least 1 us) from the pulls alone: on V5 nobody knows what PE15 reaches
	o->if_rst_pull(o->ctx, false);
	wait_us(o, MD9600_IF_PULL_US);
	o->if_rst_pull(o->ctx, true);
	wait_us(o, MD9600_IF_PULL_US);
	for (uint8_t band = 0; band < 2u; band++) {
		for (uint8_t k = 0; k < MD9600_IF_PATTERNS; k++) {
			ok = o->ifw(o->ctx, band, (uint16_t)(MD9600_IF_TEST_REG << 9 | md9600_if_patterns[k])) && ok;
			for (uint8_t pull = 0; pull < 2u; pull++) {
				ok = o->if_read(o->ctx, band, MD9600_IF_TEST_REG, pull != 0, &r[band][pull][k]) && ok;
			}
		}
		(void)o->ifw(o->ctx, band, IF_SOFT_RESET);
	}
	receivers_off(o);
	return ok ? md9600_if_verdict(r) : MD9600_IF_UNKNOWN;
}

// --- Readings ---

// hardware-md9600.md 5.7: dBm = floor + raw8 / 2 (V4A / V5: / 1.95), raw8 = the 12-bit average >> 4. V1-V4 measured
// on a V1-V3 radio across both bands (within 4 dB from -115 to -50 dBm); the V4A / V5 fit is unverified
#define RSSI_FLOOR_V		(-130)
#define RSSI_FLOOR_U		(-128)
#define RSSI_FLOOR_V5		(-155)

int16_t md9600_rf_rssi_dbm(md9600_rev_t rev, uint8_t band, uint16_t raw12)
{
	int32_t raw8 = raw12 >> 4;
	const md9600_rev_desc_t *d = md9600_rev_desc(rev);
	if (d != NULL && d->pll == MD9600_PLL_LMX2571) {
		return (int16_t)(RSSI_FLOOR_V5 + raw8 * 100 / 195);
	}
	return (int16_t)((band == MD9600_VHF ? RSSI_FLOOR_V : RSSI_FLOOR_U) + raw8 / 2);
}

uint8_t md9600_rf_noise(uint16_t raw12, uint16_t l1_open, uint16_t l9_open)
{
	if (l1_open == l9_open) {
		return (uint8_t)(raw12 >> 4);
	}
	// Linear through (l1_open, 64) and (l9_open, 40), whichever way the reading runs
	int32_t v = MD9600_SQL_CORE_L1 + ((int32_t)raw12 - (int32_t)l1_open) * (MD9600_SQL_CORE_L9 - MD9600_SQL_CORE_L1) /
		    ((int32_t)l9_open - (int32_t)l1_open);
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

uint16_t md9600_rf_sql_wide(uint16_t open12)
{
	return (uint16_t)((uint32_t)open12 * MD9600_SQL_WIDE_NUM / MD9600_SQL_WIDE_DEN);
}

void md9600_noise_clear(md9600_noise_win_t *w)
{
	w->valid = false;
}

uint16_t md9600_noise_floor(md9600_noise_win_t *w, uint16_t raw12, int16_t rssi_dbm, uint32_t now_ms)
{
	uint32_t b = now_ms / MD9600_NOISE_BUCKET_MS;
	bool dropped = w->valid && rssi_dbm <= w->last_dbm - MD9600_NOISE_RSSI_DROP_DB;
	if (!w->valid || dropped || b - w->bucket >= MD9600_NOISE_BUCKETS) {
		for (uint32_t i = 0; i < MD9600_NOISE_BUCKETS; i++) {
			w->min[i] = 0xFFFFu;
		}
		w->valid = true;
	} else {
		for (uint32_t k = 1; k <= b - w->bucket; k++) {
			w->min[(w->bucket + k) % MD9600_NOISE_BUCKETS] = 0xFFFFu;	// buckets begun since the last reading
		}
	}
	w->bucket = b;
	w->last_dbm = rssi_dbm;
	uint16_t *cur = &w->min[b % MD9600_NOISE_BUCKETS];
	if (raw12 < *cur) {
		*cur = raw12;
	}
	uint16_t lo = 0xFFFFu;
	for (uint32_t i = 0; i < MD9600_NOISE_BUCKETS; i++) {
		if (w->min[i] < lo) {
			lo = w->min[i];
		}
	}
	return lo;
}

uint8_t md9600_rf_squelch_noise(md9600_noise_win_t *w, bool receiving, uint16_t raw12, int16_t rssi_dbm,
				uint32_t now_ms, uint16_t l1_open, uint16_t l9_open)
{
	if (!receiving) {
		md9600_noise_clear(w);
		return 255u;
	}
	return md9600_rf_noise(md9600_noise_floor(w, raw12, rssi_dbm, now_ms), l1_open, l9_open);
}

const char *md9600_rf_err_name(uint8_t err)
{
	static const char *const names[MD9600_RF_E_COUNT] = {
		"ok", "no rev", "band", "bus", "lock", "tx not built", "rev not set", "no PA cal", "state",
	};
	return err < MD9600_RF_E_COUNT ? names[err] : "?";
}
