// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// D-STAR DV on a channel, the radio core's side (radio_dstar.h)
#include "config.h"
#if CONFIG_DSTAR	// the whole file
#include <stddef.h>
#include <string.h>
#include "board.h"
#include "radio/radio_dstar.h"
#include "radio/radio_bands.h"
#include "dstar/dstar_engine.h"
#include "dstar/dstar_codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "imbe/imbeVoice.h"
#include "radio/radio_imbe.h"
#if !CONFIG_IMBE
// D-STAR's voice is the MCU's codec on the PCM voice path (features.mk turns CONFIG_IMBE on with D-STAR where the board
// has a PCM path or the modem's stream): a board with neither builds D-STAR off
#error "CONFIG_DSTAR needs CONFIG_IMBE: this board has no PCM path for the voice codec"
#endif

_Static_assert(DSTAR_VOICE_BYTES == MBE2400_BYTES, "the voice frame on air is the codec's");
_Static_assert(sizeof(imbe_voice_mem_t) <= HAL_VOCODER_LEND_MIN, "the voice path does not fit the memory the vocoder lends");
_Static_assert(RADIO_DSTAR_CALL == DSTAR_CALL_LEN && RADIO_DSTAR_SUFFIX == DSTAR_SUFFIX_LEN &&
	       RADIO_DSTAR_MSG == DSTAR_MSG_LEN, "one field size");

#define VOICE_PRIME	4u	// frames queued before a transmission plays: they come a chunk of symbols at a time

static dstar_engine_t *eng;		// while running
static bool voice;			// the voice path runs (its memory was there)
static radio_dstar_stats_t stats;
static radio_air_counts_t air_base;	// the engine's and the session's counters already counted
static uint32_t rx_base[9], gaps_base;	// the same for the deframer's
// What PTT sends: the station (the codeplug's D-STAR record) and the channel's routing, loaded at begin and apply
static dstar_station_t station;
static dstar_chan_t chan;
// UR chosen on the radio: for now (until the channel changes) and for one transmission (a gateway command). An empty
// one (first byte 0) is not set
static char ur_temp[RADIO_DSTAR_CALL], ur_once[RADIO_DSTAR_CALL];
static uint8_t ur_temp_mode, ur_once_mode;
static uint16_t ur_chan;		// the channel they were chosen on (0: the VFO)
static bool once_sent;			// the one-transmission UR went out: dropped when the transmission is cleared
static char last_my[RADIO_DSTAR_CALL];	// the last caller, for RDSTAR_UR_REPLY (first byte 0: none)

void radio_dstar_init(void)
{
	eng = NULL;
	voice = false;
	ur_temp[0] = ur_once[0] = last_my[0] = 0;
}

uint32_t radio_dstar_fit(void)
{
	return board.air != NULL ? dstar_engine_fit(board.air) : 0;
}

bool radio_dstar_fits(void)
{
	return (radio_dstar_fit() & (AIR_FIT_RX | AIR_FIT_TX)) != 0;
}

bool radio_dstar_take(channel_t *ch)
{
	if (ch->kind != CODEPLUG_KIND_DSTAR || !radio_dstar_fits() || radio_listen_band(ch->rx_hz))
		return false;
	ch->mode = RADIO_MODE_DSTAR;
	ch->bw = RADIO_BW_12K5;
	return true;
}

void radio_dstar_channel(uint16_t number)
{
	if (number != ur_chan) {
		ur_temp[0] = ur_once[0] = 0;
		ur_chan = number;
	}
}

// ── What goes out ──

static bool blank(const char *f, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (f[i] != ' ' && f[i] != '\0')
			return false;
	}
	return true;
}

// An on-air field as a string: trailing spaces dropped, bytes outside printable ASCII shown as '?'
static void text(char *out, const char *f, size_t n)
{
	while (n > 0 && (f[n - 1] == ' ' || f[n - 1] == '\0'))
		n--;
	for (size_t i = 0; i < n; i++)
		out[i] = f[i] >= 0x20 && f[i] < 0x7F ? f[i] : '?';
	out[n] = '\0';
}

// The UR in force: the one-transmission command, else the for-now choice, else the channel's
static const char *ur_now(uint8_t *mode)
{
	if (ur_once[0] != 0) {
		*mode = ur_once_mode;
		return ur_once;
	}
	if (ur_temp[0] != 0) {
		*mode = ur_temp_mode;
		return ur_temp;
	}
	*mode = RDSTAR_UR_CHANNEL;
	return chan.ur;
}

// RPT1 and RPT2 left blank on a direct channel go out as "DIRECT", what other radios send and show for a simplex
// transmission. A repeater's field carries its module letter in the eighth place ("Q1RP   B"): a gateway or repeater
// compares the whole eight bytes with its own, so "Q1RP B  ", the callsign and letter as someone types them with one
// space, is another station's call and the transmission goes nowhere past the repeater. So a field ending in a space
// and one letter, in any place before the eighth, has the letter moved there. Anything else (a seven-character call
// with its letter run on, a gateway command) goes as written: there is no telling where its callsign ends
static void rpt_field(char *dst, const char *src)
{
	size_t n = RADIO_DSTAR_CALL;
	char m;

	if (blank(src, RADIO_DSTAR_CALL)) {
		memcpy(dst, "DIRECT  ", RADIO_DSTAR_CALL);
		return;
	}
	memcpy(dst, src, RADIO_DSTAR_CALL);
	while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\0'))
		n--;
	m = dst[n - 1];
	if (n >= 3 && n < RADIO_DSTAR_CALL && dst[n - 2] == ' ' && m >= 'A' && m <= 'Z') {
		memset(&dst[n - 1], ' ', RADIO_DSTAR_CALL - (n - 1));
		dst[RADIO_DSTAR_CALL - 1] = m;
	}
}

// Flag 1 says via a repeater: set by the channel's flag, or by RPT1 naming one. A channel whose writer filled in the
// repeater's and gateway's callsigns but left "via a repeater" off otherwise sends a header that calls itself direct
// while naming a repeater, which a repeater or gateway may not route. A channel left blank, or with RPT1 written as
// "DIRECT", stays direct
static bool via_repeater(void)
{
	if ((chan.flags & DSTAR_CP_VIA_RPT) != 0)
		return true;
	return !blank(chan.rpt1, RADIO_DSTAR_CALL) && memcmp(chan.rpt1, "DIRECT  ", RADIO_DSTAR_CALL) != 0;
}

// The engine's configuration from the station, the channel and the UR in force
static void config(dstar_engine_cfg_t *c)
{
	uint8_t mode;
	const char *ur = ur_now(&mode);

	memset(c, 0, sizeof *c);
	c->tx.flag[0] = via_repeater() ? DSTAR_FLAG1_REPEATER : 0u;
	rpt_field(c->tx.rpt2, chan.rpt2);
	rpt_field(c->tx.rpt1, chan.rpt1);
	memcpy(c->tx.ur, ur, RADIO_DSTAR_CALL);
	memcpy(c->tx.my, station.my, RADIO_DSTAR_CALL);
	memcpy(c->tx.suffix, station.suffix, RADIO_DSTAR_SUFFIX);
	memcpy(c->msg, station.msg, RADIO_DSTAR_MSG);
	c->has_msg = !blank(station.msg, RADIO_DSTAR_MSG);
	// Only the callsign set for D-STAR: a radio name is a label, and a callsign guessed from it would go on air
	// unasked
	c->tx_inhibit = blank(station.my, RADIO_DSTAR_CALL);
}

// Channel ch at number (0: the VFO): a live stored D-STAR channel's tag gives the routing, else CQCQCQ direct
static void load(const channel_t *ch, uint16_t number)
{
	(void)dstar_station_load(&station);
	if (number == 0 || !dstar_chan_load(number, ch, &chan))
		dstar_chan_decode(NULL, 0, &chan);
	if (blank(chan.ur, RADIO_DSTAR_CALL))
		memcpy(chan.ur, DSTAR_CP_UR_CQ, RADIO_DSTAR_CALL);
}

// ── Voice ──
// The 2400 bit/s MBE codec on the PCM voice path P25 uses (imbeVoice.h), in the memory the board's vocoder lends
// while its DMR stack is stopped; where the modem codes the DMR voice and there is no vocoder to lend, in a block
// behind the engine (radio_air.h)

static void *voice_mem(void)
{
	size_t len = 0;
	void *m = board.vocoder != NULL && board.vocoder->lend != NULL ? board.vocoder->lend(&len) : NULL;

#if RADIO_AIR_DV_OWN
	if (m == NULL) {
		radio_air_dv_mem_t *b = radio_air_engine_get(sizeof(radio_air_dv_mem_t));

		if (b == NULL)
			return NULL;
#if RFOUNDRY_NO_PCM
		radio_imbe_pcm_block(b->pcm);
#endif
		return &b->voice;
	}
#endif
	return m != NULL && len >= sizeof(imbe_voice_mem_t) && ((uintptr_t)m & 7u) == 0 ? m : NULL;
}

static void v_start(const dstar_call_t *c, void *ctx)
{
	(void)c;
	(void)ctx;
	imbeVoiceRxStart();
}

static void v_voice(const uint8_t v[DSTAR_VOICE_BYTES], void *ctx)
{
	uint8_t f[IMBE_BYTES] = { 0 };

	(void)ctx;
	memcpy(f, v, DSTAR_VOICE_BYTES);
	imbeVoiceRxFrame(f, 0);
}

static void v_end(void *ctx)
{
	(void)ctx;
	imbeVoiceRxEnd();
}

static bool v_tx(uint8_t v[DSTAR_VOICE_BYTES], void *ctx)
{
	uint8_t f[IMBE_BYTES];

	(void)ctx;
	if (!imbeVoiceTxNext(f))
		return false;
	memcpy(v, f, DSTAR_VOICE_BYTES);
	return true;
}

static const dstar_engine_hooks_t voice_hooks = { v_start, NULL, v_voice, v_end, v_tx };
// No memory for the codec: transmissions show, and don't play
static const dstar_engine_hooks_t mute_hooks = { NULL, NULL, NULL, NULL, NULL };

bool radio_dstar_begin(const channel_t *ch, uint16_t number)
{
	dstar_engine_cfg_t cfg;
	void *vm;

	radio_dstar_end();
	stats.begins++;
	load(ch, number);
	config(&cfg);
	eng = radio_air_engine_get(sizeof(dstar_engine_t));
	if (eng == NULL || board.air == NULL || dstar_engine_fit(board.air) == 0) {
		eng = NULL;
		stats.begin_fails++;
		return false;
	}
	vm = voice_mem();
	voice = vm != NULL;
	if (voice) {
		imbeVoiceBegin2400(vm, VOICE_PRIME, IMBE_VOICE_TX_QUEUE);
		imbeVoiceStart();
	}
	if (!dstar_engine_begin(eng, board.air, &cfg, voice ? &voice_hooks : &mute_hooks, NULL)) {
		if (voice)
			imbeVoiceEnd();
		voice = false;
		eng = NULL;
		stats.begin_fails++;
		return false;
	}
	memset(&air_base, 0, sizeof air_base);
	memset(rx_base, 0, sizeof rx_base);
	gaps_base = 0;
	once_sent = false;
	return true;
}

void radio_dstar_end(void)
{
	if (eng == NULL)
		return;
	dstar_engine_end(eng);	// the provider calls nothing after its close
	if (voice) {
		radio_imbe_pcm_tx(false);
		imbeVoiceEnd();
	}
	voice = false;
	eng = NULL;
}

bool radio_dstar_running(void)
{
	return eng != NULL;
}

void radio_dstar_retuned(void)
{
	if (eng != NULL)
		dstar_engine_retuned(eng);
}

void radio_dstar_apply(const channel_t *ch, uint16_t number)
{
	dstar_engine_cfg_t cfg;

	if (eng != NULL && dstar_engine_tx_state(eng) != AIR_TX_IDLE)
		return;
	load(ch, number);
	if (eng == NULL)
		return;
	config(&cfg);
	dstar_engine_set(eng, &cfg);
}

static void count(const dstar_engine_view_t *ev)
{
	const dstar_rx_t *r = &eng->rx;
	unsigned i = 0;

	radio_air_count(&stats.air, &air_base, ev->rx_calls, ev->tx_calls, ev->tx_filler, &eng->av.session.stats);
#define COUNT(f)	do { uint32_t now = r->f; stats.f += now - rx_base[i]; rx_base[i++] = now; } while (0)
	COUNT(headers);
	COUNT(headers_bad);
	COUNT(slow_headers);
	COUNT(frames);
	COUNT(syncs);
	COUNT(sync_misses);
	COUNT(late_entries);
	COUNT(ends);
	COUNT(losts);
#undef COUNT
	stats.gaps += eng->gaps - gaps_base;
	gaps_base = eng->gaps;
	stats.polarity = r->polarity;
	stats.hdr_corrected = r->last_corrected;
}

bool radio_dstar_poll(radio_dstar_view_t *v)
{
	radio_dstar_view_t n = *v;	// the last transmission heard stays
	dstar_engine_cfg_t cfg;
	uint8_t mode;

	n.flags &= RADIO_DSTAR_HEARD | RADIO_DSTAR_LATE | RADIO_DSTAR_DATA;
	n.tx = AIR_TX_IDLE;
	if (eng != NULL) {
		dstar_engine_view_t ev;

		if (voice)
			imbeVoicePoll();	// a stream that did not start is started again
		dstar_engine_view(eng, &ev);
		count(&ev);
		n.flags |= RADIO_DSTAR_ON;
		if (!voice)
			n.flags |= RADIO_DSTAR_NO_VOICE;
		if (ev.rx_active) {
			n.flags |= RADIO_DSTAR_RX;
			if (ev.rx_played && voice)
				n.flags |= RADIO_DSTAR_PLAYED;
			if (!(v->flags & RADIO_DSTAR_RX)) {
				// A new one: the last one's fields go
				n.flags &= (uint8_t)~(RADIO_DSTAR_HEARD | RADIO_DSTAR_LATE | RADIO_DSTAR_DATA);
				n.my[0] = n.suffix[0] = n.ur[0] = n.rpt1[0] = n.rpt2[0] = n.msg[0] = '\0';
				n.repeater = false;
			}
			if (ev.rx.has_header) {
				n.flags |= RADIO_DSTAR_HEARD;
				n.flags = ev.rx.from_slow ? n.flags | RADIO_DSTAR_LATE : n.flags & (uint8_t)~RADIO_DSTAR_LATE;
				if (ev.rx.h.flag[0] & DSTAR_FLAG1_DATA)
					n.flags |= RADIO_DSTAR_DATA;
				text(n.my, ev.rx.h.my, RADIO_DSTAR_CALL);
				text(n.suffix, ev.rx.h.suffix, RADIO_DSTAR_SUFFIX);
				text(n.ur, ev.rx.h.ur, RADIO_DSTAR_CALL);
				text(n.rpt1, ev.rx.h.rpt1, RADIO_DSTAR_CALL);
				text(n.rpt2, ev.rx.h.rpt2, RADIO_DSTAR_CALL);
				n.repeater = (ev.rx.h.flag[0] & DSTAR_FLAG1_REPEATER) != 0;
				if (!blank(ev.rx.h.my, RADIO_DSTAR_CALL)) {
					// Through the callsign filter: what came off the air is not sent back as it came
					char my[RADIO_DSTAR_CALL + 1];

					memcpy(my, ev.rx.h.my, RADIO_DSTAR_CALL);
					my[RADIO_DSTAR_CALL] = '\0';
					dstar_field_set(last_my, RADIO_DSTAR_CALL, my);
					if (blank(last_my, RADIO_DSTAR_CALL))
						last_my[0] = 0;
				}
			}
			if (ev.rx.has_msg)
				text(n.msg, ev.rx.msg, RADIO_DSTAR_MSG);
		}
		n.tx = ev.tx;
	}
	config(&cfg);
	if (cfg.tx_inhibit)
		n.flags |= RADIO_DSTAR_NO_CALL;
	text(n.tx_my, cfg.tx.my, RADIO_DSTAR_CALL);
	text(n.tx_suffix, cfg.tx.suffix, RADIO_DSTAR_SUFFIX);
	text(n.tx_ur, cfg.tx.ur, RADIO_DSTAR_CALL);
	text(n.tx_rpt1, cfg.tx.rpt1, RADIO_DSTAR_CALL);
	text(n.tx_rpt2, cfg.tx.rpt2, RADIO_DSTAR_CALL);
	(void)ur_now(&mode);
	n.ur_mode = mode;
	n.tx_repeater = (cfg.tx.flag[0] & DSTAR_FLAG1_REPEATER) != 0;
	n.own = n.my[0] != '\0' && strcmp(n.my, n.tx_my) == 0;
	n.fit = (uint16_t)radio_dstar_fit();
	bool changed = memcmp(&n, v, sizeof n) != 0;
	*v = n;
	return changed;
}

// ── UR chosen on the radio ──

// Three letters and one to three digits: how reflectors are named
static bool reflector(const char *name, size_t len)
{
	if (len < 4 || len > 6)
		return false;
	for (size_t i = 0; i < len; i++) {
		if (i < 3 ? name[i] < 'A' || name[i] > 'Z' : name[i] < '0' || name[i] > '9')
			return false;
	}
	return true;
}

// The link command for a reflector and module as typed: the name padded to six, its module letter in the seventh place,
// 'L' in the eighth ("REF030CL"), the eight bytes a gateway compares. Typed with the L already on ("REF030CL", as the
// command is usually written down), in lower case, or with a space before the module ("Q1RP C") all mean the same.
// A reflector's number is three digits (REF001, XRF757, DCS933), so a short one ("REF1C") is filled out with zeros:
// left as typed, "REF1  CL" names a reflector called REF1, which no gateway knows. Only three letters and one or two
// digits are filled out; anything else (a repeater's callsign) goes as typed. False when text isn't a name and a module
static bool link_ur(char out[RADIO_DSTAR_CALL], const char *in)
{
	char s[RADIO_DSTAR_CALL + 1];
	size_t n = RADIO_DSTAR_CALL, lead = 0, end, len;
	const char *name;
	char module;

	dstar_field_set(s, RADIO_DSTAR_CALL, in != NULL ? in : "");
	s[RADIO_DSTAR_CALL] = '\0';
	while (n > 0 && s[n - 1] == ' ')
		n--;
	while (lead < n && s[lead] == ' ')
		lead++;
	if (n == RADIO_DSTAR_CALL && s[n - 1] == 'L' && s[n - 2] != ' ') {
		n--;		// the closing L typed: the module is the letter before it
	} else if (n >= lead + 6u && s[n - 1] == 'L' && reflector(&s[lead], n - lead - 2u) && s[n - 2] >= 'A' &&
		   s[n - 2] <= 'Z') {
		n--;		// a short one with its L ("REF1CL"): a reflector's name, its module, L
	}
	if (n < lead + 2u || s[n - 1] < 'A' || s[n - 1] > 'Z')
		return false;
	module = s[n - 1];
	end = n - 1;
	while (end > lead && s[end - 1] == ' ')
		end--;
	len = end - lead;
	if (len == 0 || len > 6)
		return false;
	name = &s[lead];
	memset(out, ' ', RADIO_DSTAR_CALL);
	if (len < 6 && reflector(name, len)) {
		memcpy(out, name, 3);
		memset(&out[3], '0', 3);
		memcpy(&out[6 - (len - 3)], &name[3], len - 3);
	} else {
		memcpy(out, name, len);
	}
	out[6] = module;
	out[7] = 'L';
	return true;
}

// The engine sends the UR now in force (not while it transmits: the header on air is what it is)
static void ur_changed(void)
{
	dstar_engine_cfg_t cfg;

	if (eng == NULL || dstar_engine_tx_state(eng) != AIR_TX_IDLE)
		return;
	config(&cfg);
	dstar_engine_set(eng, &cfg);
}

bool radio_dstar_ur(uint8_t mode, const char *in)
{
	char once[RADIO_DSTAR_CALL];

	switch (mode) {
	case RDSTAR_UR_CHANNEL:
		ur_temp[0] = ur_once[0] = 0;
		break;
	case RDSTAR_UR_CQ:
		memcpy(ur_temp, DSTAR_CP_UR_CQ, RADIO_DSTAR_CALL);
		ur_temp_mode = mode;
		break;
	case RDSTAR_UR_REPLY:
		if (last_my[0] == 0 || last_my[0] == ' ')
			return false;
		memcpy(ur_temp, last_my, RADIO_DSTAR_CALL);
		ur_temp_mode = mode;
		break;
	case RDSTAR_UR_LINK:
		if (!link_ur(once, in))
			return false;
		memcpy(ur_once, once, RADIO_DSTAR_CALL);
		ur_once_mode = mode;
		break;
	case RDSTAR_UR_UNLINK:
	case RDSTAR_UR_ECHO:
	case RDSTAR_UR_INFO:
		// A gateway's commands: one letter in the eighth place
		memset(ur_once, ' ', RADIO_DSTAR_CALL);
		ur_once[RADIO_DSTAR_CALL - 1] = mode == RDSTAR_UR_UNLINK ? 'U' : mode == RDSTAR_UR_ECHO ? 'E' : 'I';
		ur_once_mode = mode;
		break;
	default:
		return false;
	}
	once_sent = false;
	ur_changed();
	return true;
}

bool radio_dstar_clear_temporary(void)
{
	if (ur_temp[0] == 0 && ur_once[0] == 0)
		return false;
	ur_temp[0] = ur_once[0] = 0;
	ur_changed();
	return true;
}

// ── Transmit (radio_air.h) ──

static bool dstar_no_tx(void)
{
	return eng != NULL && (eng->av.session.fit & AIR_FIT_TX) == 0;
}

static bool dstar_tx_prepare(void)
{
	// Without the codec there is nothing to say: refused (the view says why)
	if (eng == NULL || !voice || !dstar_engine_tx_prepare(eng))
		return false;
	once_sent = ur_once[0] != 0;
	radio_imbe_tx(true, 0);
	radio_imbe_pcm_tx(true);
	return true;
}

static bool dstar_tx_go(void)
{
	return eng != NULL && dstar_engine_tx_go(eng);
}

// The engine sends the frames it holds, then the end pattern
static void dstar_tx_stop(void)
{
	if (eng != NULL) {
		radio_imbe_tx(false, 0);
		dstar_engine_tx_stop(eng);
	}
}

static void dstar_tx_abort(void)
{
	if (eng != NULL) {
		radio_imbe_tx(false, 0);
		dstar_engine_tx_abort(eng);
	}
}

static uint8_t dstar_tx_state(void)
{
	return eng != NULL ? (uint8_t)dstar_engine_tx_state(eng) : (uint8_t)AIR_TX_IDLE;
}

static void dstar_tx_clear(void)
{
	if (eng == NULL)
		return;
	radio_imbe_tx(false, 0);
	dstar_engine_tx_clear(eng);
	radio_imbe_pcm_tx(false);	// the engine is off the air: the board's tx_off has run
	if (once_sent) {
		// The command went out: the next transmission is the channel's (or the for-now choice) again
		once_sent = false;
		ur_once[0] = 0;
	}
	ur_changed();	// and a UR chosen or dropped while this one was on the air is the next one's
}

static bool dstar_tx_failed(void)
{
	return eng != NULL && dstar_engine_tx_failed(eng);
}

const radio_air_ops_t radio_dstar_air = {
	radio_dstar_running, dstar_no_tx, dstar_tx_prepare, dstar_tx_go, dstar_tx_stop, dstar_tx_abort, dstar_tx_state,
	dstar_tx_clear, dstar_tx_failed,
};

void radio_dstar_stats(radio_dstar_stats_t *out)
{
	*out = stats;
}

void radio_dstar_reset_stats(void)
{
	memset(&stats, 0, sizeof stats);
}

#endif	// CONFIG_DSTAR
