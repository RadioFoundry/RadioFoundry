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
#include "fec/crc16.h"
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

#define TX_KEEP		2u	// encoded frames the engine starts a transmission with: the encoder's jitter rides on them
#define VOICE_PRIME	4u	// frames queued before a transmission plays: they come a chunk of symbols at a time

static radio_dstar_run_t *run;		// while running: the engine and its counters' bases, in the engines' block
#define eng	(&run->e)
static bool voice;			// the voice path runs (its memory was there)
static radio_dstar_stats_t stats;
// The last transmission heard, as shown (radio_dstar_heard): one copy here, not one in every copy of the radio view.
// It outlives the engine, which starts over at every retune and dual watch hop
static radio_dstar_heard_t heard;
static uint8_t heard_gen, tx_gen;
static uint16_t tx_sum;			// a check of what PTT sends, as last announced by tx_gen
// What PTT sends, the station (the codeplug's D-STAR record) and the channel's routing, is loaded at begin and apply
// into the engine's block (run->station, run->chan): nothing of it is kept while D-STAR does not run
// UR chosen on the radio: for now (until the channel changes) and for one transmission (a gateway command). An empty
// one (first byte 0) is not set
static char ur_temp[RADIO_DSTAR_CALL], ur_once[RADIO_DSTAR_CALL];
static uint8_t ur_temp_mode, ur_once_mode;
// The routing for now (RDSTAR_RPT1, RDSTAR_RPT2), kept here as the URs are: the engine's block is loaded again at
// every begin. rpt_temp[0][0] == 0: none
static char rpt_temp[2][RADIO_DSTAR_CALL];
static uint16_t ur_chan;		// the channel they were chosen on (0: the VFO)
static bool once_sent;			// the one-transmission UR went out: dropped when the transmission is cleared

void radio_dstar_init(void)
{
	run = NULL;
	voice = false;
	ur_temp[0] = ur_once[0] = 0;
	memset(&heard, 0, sizeof heard);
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
		ur_temp[0] = ur_once[0] = rpt_temp[0][0] = 0;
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

// The UR in force: the one-transmission command, else the for-now choice, else the channel's
static const char *ur_now(const radio_dstar_run_t *r, uint8_t *mode)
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
	return r != NULL ? r->chan.ur : DSTAR_CP_UR_CQ;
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
	// n is checked before dst[n - 1] is read: radio_dstar_sends runs this from another task, where the block can
	// change between the blank test and the copy
	m = n >= 3 ? dst[n - 1] : '\0';
	if (n >= 3 && n < RADIO_DSTAR_CALL && dst[n - 2] == ' ' && m >= 'A' && m <= 'Z') {
		memset(&dst[n - 1], ' ', RADIO_DSTAR_CALL - (n - 1));
		dst[RADIO_DSTAR_CALL - 1] = m;
	}
}

// Flag 1 says via a repeater: set by the channel's flag, or by RPT1 naming one. A channel whose writer filled in the
// repeater's and gateway's callsigns but left "via a repeater" off otherwise sends a header that calls itself direct
// while naming a repeater, which a repeater or gateway may not route. A channel left blank, or with RPT1 written as
// "DIRECT", stays direct
static bool via_repeater(uint8_t flags, const char *rpt1)
{
	if ((flags & DSTAR_CP_VIA_RPT) != 0)
		return true;
	return !blank(rpt1, RADIO_DSTAR_CALL) && memcmp(rpt1, "DIRECT  ", RADIO_DSTAR_CALL) != 0;
}

// The engine's configuration from the station, the channel and the UR in force. Not running: nothing is loaded, and
// nothing can be sent (all blank, PTT inhibited). Any task (radio_dstar_sends): r is read once, and its block stays
// mapped when the engine ends
static void config(dstar_engine_cfg_t *c)
{
	const radio_dstar_run_t *r = run;
	uint8_t mode;
	const char *ur = ur_now(r, &mode);

	memset(c, 0, sizeof *c);
	c->tx_inhibit = true;
	if (r == NULL)
		return;
	if (rpt_temp[0][0] != 0) {
		c->tx.flag[0] = via_repeater(0, rpt_temp[0]) ? DSTAR_FLAG1_REPEATER : 0u;
		rpt_field(c->tx.rpt2, rpt_temp[1]);
		rpt_field(c->tx.rpt1, rpt_temp[0]);
	} else {
		c->tx.flag[0] = via_repeater(r->chan.flags, r->chan.rpt1) ? DSTAR_FLAG1_REPEATER : 0u;
		rpt_field(c->tx.rpt2, r->chan.rpt2);
		rpt_field(c->tx.rpt1, r->chan.rpt1);
	}
	memcpy(c->tx.ur, ur, RADIO_DSTAR_CALL);
	memcpy(c->tx.my, r->station.my, RADIO_DSTAR_CALL);
	memcpy(c->tx.suffix, r->station.suffix, RADIO_DSTAR_SUFFIX);
	memcpy(c->msg, r->station.msg, RADIO_DSTAR_MSG);
	c->has_msg = !blank(r->station.msg, RADIO_DSTAR_MSG);
	// Only the callsign set for D-STAR: a radio name is a label, and a callsign guessed from it would go on air
	// unasked
	c->tx_inhibit = blank(r->station.my, RADIO_DSTAR_CALL);
}

// Channel ch at number (0: the VFO): a live stored D-STAR channel's tag gives the routing, else CQCQCQ direct
static void load(const channel_t *ch, uint16_t number)
{
	(void)dstar_station_load(&run->station);
	if (number == 0 || !dstar_chan_load(number, ch, &run->chan))
		dstar_chan_decode(NULL, 0, &run->chan);
	if (blank(run->chan.ur, RADIO_DSTAR_CALL))
		memcpy(run->chan.ur, DSTAR_CP_UR_CQ, RADIO_DSTAR_CALL);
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
		radio_air_dv_mem_t *b = radio_air_engine_get(sizeof(radio_air_dv_mem_t));	// the block run is in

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
	if (run->tx_first) {
		// The preamble and the header went out while the encoder ran: the transmission starts with the newest
		// frames, not with the 270 ms before them
		run->tx_first = false;
		imbeVoiceTxTrim(TX_KEEP);
	}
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
	run = radio_air_engine_get(sizeof(radio_dstar_run_t));
	if (run == NULL || board.air == NULL || dstar_engine_fit(board.air) == 0) {
		run = NULL;
		stats.begin_fails++;
		return false;
	}
	load(ch, number);
	config(&cfg);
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
		run = NULL;
		stats.begin_fails++;
		return false;
	}
	memset(&run->air_base, 0, sizeof run->air_base);
	memset(run->rx_base, 0, sizeof run->rx_base);
	run->gaps_base = 0;
	once_sent = false;
	return true;
}

void radio_dstar_end(void)
{
	if (run == NULL)
		return;
	dstar_engine_end(eng);	// the provider calls nothing after its close
	if (voice) {
		radio_imbe_pcm_tx(false);
		imbeVoiceEnd();
	}
	voice = false;
	run = NULL;
}

bool radio_dstar_running(void)
{
	return run != NULL;
}

void radio_dstar_retuned(void)
{
	if (run != NULL)
		dstar_engine_retuned(eng);
}

void radio_dstar_apply(const channel_t *ch, uint16_t number)
{
	dstar_engine_cfg_t cfg;

	if (run == NULL || dstar_engine_tx_state(eng) != AIR_TX_IDLE)
		return;
	load(ch, number);
	config(&cfg);
	dstar_engine_set(eng, &cfg);
}

static void count(const dstar_engine_view_t *ev)
{
	const dstar_rx_t *r = &eng->rx;
	unsigned i = 0;

	radio_air_count(&stats.air, &run->air_base, ev->rx_calls, ev->tx_calls, ev->tx_filler, &eng->av.session.stats);
#define COUNT(f)	do { uint32_t now = r->f; stats.f += now - run->rx_base[i]; run->rx_base[i++] = now; } while (0)
	COUNT(headers);
	COUNT(headers_bad);
	COUNT(slow_headers);
	COUNT(frames);
	COUNT(syncs);
	COUNT(sync_misses);
	COUNT(late_entries);
	COUNT(ends);
	COUNT(losts);
	COUNT(late_held);
	COUNT(late_dropped);
#undef COUNT
	stats.gaps += eng->gaps - run->gaps_base;
	run->gaps_base = eng->gaps;
	stats.polarity = r->polarity;
	stats.hdr_corrected = r->last_corrected;
}

bool radio_dstar_poll(radio_dstar_view_t *v)
{
	radio_dstar_view_t n = *v;	// the last transmission heard stays
	dstar_engine_cfg_t cfg;
	uint8_t mode;
	uint16_t sum;

	n.flags &= RADIO_DSTAR_HEARD | RADIO_DSTAR_LATE | RADIO_DSTAR_DATA;
	n.tx = AIR_TX_IDLE;
	if (run != NULL) {
		dstar_engine_view_t ev;

		if (voice)
			imbeVoicePoll();	// a stream that did not start is started again
		dstar_engine_view(eng, &ev);
		count(&ev);
		n.flags |= RADIO_DSTAR_ON;
		if (!voice)
			n.flags |= RADIO_DSTAR_NO_VOICE;
		if (ev.rx_active) {
			radio_dstar_heard_t h = heard;

			n.flags |= RADIO_DSTAR_RX;
			if (ev.rx_played && voice)
				n.flags |= RADIO_DSTAR_PLAYED;
			if (!(v->flags & RADIO_DSTAR_RX)) {
				// A new one: the last one's fields go
				n.flags &= (uint8_t)~(RADIO_DSTAR_HEARD | RADIO_DSTAR_LATE | RADIO_DSTAR_DATA);
				memset(&h, 0, sizeof h);
				n.repeater = false;
			}
			if (ev.rx.has_header) {
				n.flags |= RADIO_DSTAR_HEARD;
				n.flags = ev.rx.from_slow ? n.flags | RADIO_DSTAR_LATE : n.flags & (uint8_t)~RADIO_DSTAR_LATE;
				if (ev.rx.h.flag[0] & DSTAR_FLAG1_DATA)
					n.flags |= RADIO_DSTAR_DATA;
				dstar_field_text(h.my, ev.rx.h.my, RADIO_DSTAR_CALL);
				dstar_field_text(h.suffix, ev.rx.h.suffix, RADIO_DSTAR_SUFFIX);
				dstar_field_text(h.ur, ev.rx.h.ur, RADIO_DSTAR_CALL);
				dstar_field_text(h.rpt1, ev.rx.h.rpt1, RADIO_DSTAR_CALL);
				dstar_field_text(h.rpt2, ev.rx.h.rpt2, RADIO_DSTAR_CALL);
				n.repeater = (ev.rx.h.flag[0] & DSTAR_FLAG1_REPEATER) != 0;
			}
			if (ev.rx.has_msg)
				dstar_field_text(h.msg, ev.rx.msg, RADIO_DSTAR_MSG);
			if (memcmp(&h, &heard, sizeof h) != 0) {
				heard = h;
				heard_gen++;
			}
		}
		n.tx = ev.tx;
	}
	config(&cfg);
	if (run != NULL && cfg.tx_inhibit)
		n.flags |= RADIO_DSTAR_NO_CALL;
	// What PTT sends is fetched (radio_dstar_sends): tx_gen says when it changed
	sum = fec_crc_x25((const uint8_t *)&cfg.tx, sizeof cfg.tx);
	if (sum != tx_sum) {
		tx_sum = sum;
		tx_gen++;
	}
	(void)ur_now(run, &mode);
	n.ur_mode = mode;
	n.tx_repeater = (cfg.tx.flag[0] & DSTAR_FLAG1_REPEATER) != 0;
	n.route_temp = rpt_temp[0][0] != 0;
	// Ours coming back: the caller's MY is the one we send
	n.own = false;
	if (heard.my[0] != '\0') {
		char my[RADIO_DSTAR_CALL + 1];

		dstar_field_text(my, cfg.tx.my, RADIO_DSTAR_CALL);
		n.own = strcmp(heard.my, my) == 0;
	}
	n.heard_gen = heard_gen;
	n.tx_gen = tx_gen;
	n.fit = (uint16_t)radio_dstar_fit();
	bool changed = memcmp(&n, v, sizeof n) != 0;
	*v = n;
	return changed;
}

// The copy is taken by the UI and the debug link while the radio task may write a new transmission's text. heard_gen
// moves after each write, so a copy the write cut in two (old callsign, new message) is taken again; both readers run
// below the radio task, which therefore never stops halfway through its write under them
void radio_dstar_heard(radio_dstar_heard_t *out)
{
	uint8_t g, tries = 0;

	do {
		g = *(volatile uint8_t *)&heard_gen;
		*out = heard;
	} while (g != *(volatile uint8_t *)&heard_gen && ++tries < 4u);
}

void radio_dstar_sends(radio_dstar_sends_t *out)
{
	dstar_engine_cfg_t cfg;

	config(&cfg);
	dstar_field_text(out->my, cfg.tx.my, RADIO_DSTAR_CALL);
	dstar_field_text(out->suffix, cfg.tx.suffix, RADIO_DSTAR_SUFFIX);
	dstar_field_text(out->ur, cfg.tx.ur, RADIO_DSTAR_CALL);
	dstar_field_text(out->rpt1, cfg.tx.rpt1, RADIO_DSTAR_CALL);
	dstar_field_text(out->rpt2, cfg.tx.rpt2, RADIO_DSTAR_CALL);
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
	} else if (n >= lead + 6u && s[n - 1] == 'L' && s[n - 2] >= 'A' && s[n - 2] <= 'Z') {
		// a short one with its L ("REF1CL", "REF1 CL"): a reflector's name, its module, L
		size_t e = n - 2u;

		while (e > lead && s[e - 1] == ' ')
			e--;
		if (reflector(&s[lead], e - lead))
			n--;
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

	if (run == NULL || dstar_engine_tx_state(eng) != AIR_TX_IDLE)
		return;
	config(&cfg);
	dstar_engine_set(eng, &cfg);
}

uint64_t radio_dstar_ur_pack(uint8_t mode, const char *text)
{
	uint64_t bits = 0;
	size_t len = text != NULL ? strlen(text) : 0;
	unsigned n = 0, max = mode >= RDSTAR_RPT1 ? 8u : 7u;

	if (mode == RDSTAR_UR_LINK && len == 8u && (text[7] == 'L' || text[7] == 'l') && text[6] != ' ')
		len = 7u;
	for (size_t i = 0; i < len && n < max; i++) {
		if (text[i] != ' ' || mode >= RDSTAR_RPT1)
			bits |= (uint64_t)((uint8_t)text[i] & 0x7Fu) << (7u * n++);
	}
	return bits;
}

void radio_dstar_ur_unpack(uint64_t bits, char text[RADIO_DSTAR_CALL + 1])
{
	for (unsigned i = 0; i < RADIO_DSTAR_CALL; i++)
		text[i] = (char)(bits >> (7u * i) & 0x7Fu);
	text[RADIO_DSTAR_CALL] = '\0';
}

bool radio_dstar_link_ok(const char *text)
{
	char ref[RADIO_DSTAR_CALL + 1], out[RADIO_DSTAR_CALL];

	radio_dstar_ur_unpack(radio_dstar_ur_pack(RDSTAR_UR_LINK, text), ref);
	return link_ur(out, ref);
}

bool radio_dstar_ur(uint8_t mode, const char *in)
{
	char once[RADIO_DSTAR_CALL];

	switch (mode) {
	case RDSTAR_UR_CHANNEL:
		ur_temp[0] = ur_once[0] = 0;
		once_sent = false;
		break;
	case RDSTAR_UR_CQ:
		memcpy(ur_temp, DSTAR_CP_UR_CQ, RADIO_DSTAR_CALL);
		ur_temp_mode = mode;
		break;
	case RDSTAR_UR_REPLY:
		// Through the callsign filter: what came off the air is not sent back as it came
		dstar_field_set(once, RADIO_DSTAR_CALL, heard.my);
		if (blank(once, RADIO_DSTAR_CALL))
			return false;
		memcpy(ur_temp, once, RADIO_DSTAR_CALL);
		ur_temp_mode = mode;
		break;
	case RDSTAR_UR_LINK:
		if (!link_ur(once, in))
			return false;
		memcpy(ur_once, once, RADIO_DSTAR_CALL);
		ur_once_mode = mode;
		once_sent = false;
		break;
	case RDSTAR_UR_UNLINK:
	case RDSTAR_UR_ECHO:
	case RDSTAR_UR_INFO:
		// A gateway's commands: one letter in the eighth place
		memset(ur_once, ' ', RADIO_DSTAR_CALL);
		ur_once[RADIO_DSTAR_CALL - 1] = mode == RDSTAR_UR_UNLINK ? 'U' : mode == RDSTAR_UR_ECHO ? 'E' : 'I';
		ur_once_mode = mode;
		once_sent = false;
		break;
	case RDSTAR_RPT1:
	case RDSTAR_RPT2:
		// The other field starts as the channel's, so one alone can be changed
		if (run == NULL)
			return false;
		if (rpt_temp[0][0] == 0) {
			memcpy(rpt_temp[0], run->chan.rpt1, RADIO_DSTAR_CALL);
			memcpy(rpt_temp[1], run->chan.rpt2, RADIO_DSTAR_CALL);
		}
		dstar_field_set(rpt_temp[mode - RDSTAR_RPT1], RADIO_DSTAR_CALL, in);
		ur_changed();
		return true;
	default:
		return false;
	}
	// once_sent is cleared above only where the command itself changes: a choice for now made while a command is on
	// the air leaves it, so that command still ends with its transmission
	ur_changed();
	return true;
}

bool radio_dstar_clear_temporary(void)
{
	if (ur_temp[0] == 0 && ur_once[0] == 0 && rpt_temp[0][0] == 0)
		return false;
	ur_temp[0] = ur_once[0] = rpt_temp[0][0] = 0;
	ur_changed();
	return true;
}

// ── Transmit (radio_air.h) ──

static bool dstar_no_tx(void)
{
	return run != NULL && (eng->av.session.fit & AIR_FIT_TX) == 0;
}

static bool dstar_tx_prepare(void)
{
	// Without the codec there is nothing to say: refused (the view says why)
	if (run == NULL || !voice || !dstar_engine_tx_prepare(eng))
		return false;
	run->tx_first = true;
	radio_imbe_tx(true, 0);
	radio_imbe_pcm_tx(true);
	return true;
}

static bool dstar_tx_go(void)
{
	if (run == NULL || !dstar_engine_tx_go(eng))
		return false;
	// Only now is the command on its way: a transmission the board refused to key was cleared without it, and the
	// command stays for the next one
	once_sent = ur_once[0] != 0;
	return true;
}

// The engine sends the frames it holds, then the end pattern
static void dstar_tx_stop(void)
{
	if (run != NULL) {
		radio_imbe_tx(false, 0);
		dstar_engine_tx_stop(eng);
	}
}

static void dstar_tx_abort(void)
{
	if (run != NULL) {
		radio_imbe_tx(false, 0);
		dstar_engine_tx_abort(eng);
	}
}

static uint8_t dstar_tx_state(void)
{
	return run != NULL ? (uint8_t)dstar_engine_tx_state(eng) : (uint8_t)AIR_TX_IDLE;
}

static void dstar_tx_clear(void)
{
	if (run == NULL)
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
	return run != NULL && dstar_engine_tx_failed(eng);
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
