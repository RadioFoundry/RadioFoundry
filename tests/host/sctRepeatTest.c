// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A repeater role on a packet baseband (HAL_VF_REPEAT): the SCT driver and the repeater's runner on a simulated chip in
// full duplex, a millisecond at a time. A radio talks in one slot; what the chip reports of it (headers, blocks of four
// voice frames 80 ms apart, the terminator) goes through the driver and the runner back to the chip's modulator, which
// sends it in the other slot. Checked on what goes on the air: every voice frame, in order, none made up in between.
// Measured on a radio: the chip takes voice frames for the modulator only behind a voice LC header, else it sends silence
// for the whole call, and it puts one silent frame ahead of a call's. It looks for a talker after CARRIER_READY went
// from lost to ready, and after a call not again until then; it has one slot clock, so each such search stops what it sends
// for 240 ms and begins the voice's superframe again; a frame it has taken by then stays in it, and from there on each
// one goes out in the next one's place. A frame is taken, and answered, a slot ahead; a terminator waits for the end of
// the voice's superframe
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "modem/sct/sct_pkt.h"
#include "modem/sct/sct_dmr.h"
#include "dmr/sfr.h"
#include "dmr/sfrRunner.h"
#include "dmr/call/dmr_lc.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#if CONFIG_DEBUGLINK
void dlog(const char *fmt, ...) { (void)fmt; }
#endif

#define RADIO_TICK_MS	10	// the radio task takes the modem's events and polls the runner this often
#define MODEM_POLL_MS	2
#define SLOT		60
#define BURST		30
#define FRAME		9

static uint32_t now;

// ---- The chip ----

typedef struct { uint32_t at; uint8_t type, n, body[64]; } answer_t;
typedef struct { uint32_t at; uint8_t kind; uint8_t lc[9]; uint8_t f[3][FRAME]; uint8_t silent, slot; } air_t;
#define AIR_MAX 3200

static struct {
	uint8_t work[3];
	int work_sets, work_other;	// WORK_MODE writes, and those that aren't full duplex
	uint8_t io, slot_rx, slot_tx;
	answer_t ans[128];
	int nans;
	// the modulator
	struct { uint8_t prop, d[24]; } q[8], next, stuck;	// next: taken for the slot to come
	int nq;
	bool taken, has_stuck;
	int vi;				// the running voice's next burst
	uint8_t fifo[64][FRAME];
	int nf, fifo_max;
	bool voice;
	bool vocoder, lead;		// a voice LC header started the modulator's voice: it takes frames; its own first one is due
	uint32_t vocoder_at;		// ... 10 ms after the header came, once a terminator before it has gone out
	int refused;			// voice frames that came without it: gone
	bool ready, hunt;		// CARRIER_READY; looking for a talker since ready_at
	uint32_t ready_at, stopped_until;
	int losses;			// how often it went to lost: the talker it had is gone with it
	uint8_t lc[9];
	uint32_t phase;			// our slot starts where now % SLOT is this
	air_t air[AIR_MAX];
	int nair;
	int edges;
} chip;

static const uint8_t silence[FRAME] = { 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B };

static void say(uint32_t at, uint8_t type, const uint8_t *b, uint8_t n)
{
	answer_t *a = &chip.ans[chip.nans++];

	if (chip.nans > 128)
		abort();
	a->at = at;
	a->type = type;
	a->n = n;
	memcpy(a->body, b, n);
}

static bool chip_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	sct_fields_t it;
	uint8_t id, n;
	const uint8_t *d;
	bool ack;

	(void)ctx;
	if (buf[5] & SCT_TYPE_CODEC)
		return true;
	CHECK(sct_fields_begin(&it, buf, len, false));
	it.type |= SCT_TYPE_READ;	// a write has whole fields
	while (sct_fields_next(&it, &id, &d, &n, &ack)) {
		const uint8_t ok[2] = { id, SCT_ACK_OK };

		if (id == SCT_F_WORK_MODE) {
			memcpy(chip.work, d, 3);
			chip.work_sets++;
			chip.work_other += d[0] != 3 && d[0] != 0;
		} else if (id == SCT_F_CARRIER_READY) {
			if (d[0] != 0 && !chip.ready) {
				chip.hunt = true;
				chip.ready_at = now;
				chip.stopped_until = now + (chip.voice ? 240 : SLOT);
				chip.vi = 0;
				if (chip.taken && !chip.has_stuck && chip.next.prop != SCT_PROP_VOICE_LC) {
					static const uint8_t far[2] = { SCT_F_ACK, SCT_ACK_FAR_DONE };

					chip.has_stuck = true;
					chip.stuck = chip.next;
					chip.taken = false;
					say(now + 37, SCT_TYPE_READ, far, 2);
				}
			}
			chip.losses += d[0] == 0;
			chip.ready = d[0] != 0;
			chip.hunt = chip.hunt && chip.ready;
		} else if (id == SCT_F_VOCODER_IO_SET) {
			chip.io = d[0];
		} else if (id == SCT_F_DMR_CALL_SLOT) {
			if (d[0] & 0x80)
				chip.slot_tx = d[0];
			else
				chip.slot_rx = d[0];
		} else if (id == SCT_F_CHAN_D && n >= FRAME && d[0] != 0xFF) {
			if (!chip.vocoder && chip.vocoder_at != 0 && now >= chip.vocoder_at) {
				chip.vocoder = chip.lead = true;
				chip.vocoder_at = 0;
			}
			for (int i = 0; i + FRAME <= n; i += FRAME) {
				if (!chip.vocoder) {
					chip.refused++;
					continue;
				}
				CHECK(chip.nf < 64);
				memcpy(chip.fifo[chip.nf++], d + i, FRAME);
			}
			if (chip.nf > chip.fifo_max)
				chip.fifo_max = chip.nf;
		} else if (id == SCT_F_DATA_FRAME) {
			CHECK(chip.nq < 8 && (chip.work[0] & 2));
			if (d[0] == DMR_BURST_VOICE_LC_HEADER && !chip.vocoder)
				chip.vocoder_at = now + 10;
			chip.q[chip.nq].prop = d[0];
			memcpy(chip.q[chip.nq++].d, d + 2, d[1]);
			continue;		// answered as it is taken
		}
		say(now + 1, buf[5], ok, 2);
	}
	return true;
}

// The next frame given, for the slot to come
static void chip_take(void)
{
	static const uint8_t ok[2] = { SCT_F_DATA_FRAME, SCT_ACK_OK };

	if (chip.nq == 0 || (chip.q[0].prop == DMR_BURST_TERMINATOR_LC && chip.voice && chip.vi % 6 != 0))
		return;
	chip.next = chip.q[0];
	chip.taken = true;
	chip.nq--;
	memmove(&chip.q[0], &chip.q[1], sizeof(chip.q[0]) * (size_t)chip.nq);
	say(now + 5, SCT_TYPE_DMR, ok, 2);
}

// Our slot: the frame taken for it, else the running voice, else nothing
static void chip_slot(void)
{
	air_t *a = &chip.air[chip.nair];

	if (now < chip.stopped_until)
		return;
	memset(a, 0, sizeof(*a));
	a->at = now;
	a->slot = chip.slot_tx;
	if (chip.taken && chip.next.prop == SCT_PROP_VOICE_LC) {
		chip.voice = true;
		chip.vi = 0;
		memcpy(chip.lc, chip.next.d, 9);
	} else if (chip.taken) {
		static const uint8_t far[2] = { SCT_F_ACK, SCT_ACK_FAR_DONE };

		if (chip.has_stuck) {
			chip.q[7] = chip.stuck;
			chip.stuck = chip.next;
			chip.next = chip.q[7];
		}
		if (chip.next.prop == DMR_BURST_TERMINATOR_LC) {
			chip.voice = chip.vocoder = false;
			chip.nf = 0;
			for (int i = 0; i < chip.nq; i++)	// the next call's header is behind it
				if (chip.q[i].prop == DMR_BURST_VOICE_LC_HEADER)
					chip.vocoder_at = now;
		}
		a->kind = chip.next.prop;
		memcpy(a->lc, chip.next.d, 9);
		if (chip.nq == 0)
			say(now + 37, SCT_TYPE_READ, far, 2);
		chip.nair++;
		chip.edges += 2;
		chip.taken = false;
		chip_take();
		return;
	}
	chip.taken = false;
	if (chip.voice) {
		a->kind = DMR_BURST_VOICE;
		memcpy(a->lc, chip.lc, 9);
		for (int i = 0; i < 3; i++) {
			if (chip.lead) {
				chip.lead = false;
				memcpy(a->f[i], silence, FRAME);
				continue;
			}
			if (chip.nf == 0) {
				a->silent++;
				continue;
			}
			memcpy(a->f[i], chip.fifo[0], FRAME);
			chip.nf--;
			memmove(chip.fifo[0], chip.fifo[1], FRAME * (size_t)chip.nf);
		}
		chip.vi++;
		chip.nair++;
		chip.edges += 2;
	}
	chip_take();
}

// ---- The radio that talks ----

typedef struct {
	uint32_t start;		// its first burst goes on the air
	int headers, bursts, terms;
	uint8_t lc[9];
	bool deaf_voice;	// its headers are heard, then it is lost until its second voice burst: joined late from there
	bool deaf_start;	// its headers go unheard: a late entry, from the LC of its first superframe
	bool pi;		// encrypted: its last header is a PI header
	uint8_t tag;		// its voice frames: tag, number, ...
	int blocks;		// blocks reported so far
	int heard_from;		// the first voice burst whose frames come
	bool found;		// the chip found it ...
	int losses;		// ... and has it until the next loss (chip.losses)
	int late_a;		// joined late: the voice burst A that brings its LC
	bool data;		// a data call: bursts of data, no header and no terminator
	int preambles;		// ... so many CSBKs that announce it first, then a data header and blocks
	int miss;		// ... a burst of it the chip can't read (0: none)
} talk_t;

static void frame_of(const talk_t *t, int i, uint8_t f[FRAME])
{
	for (int k = 0; k < FRAME; k++)
		f[k] = (uint8_t)(k == 0 ? t->tag : k == 1 ? i >> 8 : k == 2 ? i : 0x40 + k + i);
}

static void report_frame(uint8_t prop, const uint8_t *lc)
{
	uint8_t b[14] = { SCT_F_DMR_CC, 1, SCT_F_DATA_FRAME, prop, 9 };

	memcpy(&b[5], lc, 9);
	say(now, 0x30, b, 14);
}

// A data call's burst: its number and the call's tag in it
static uint8_t data_kind(const talk_t *t, int i)
{
	return i < t->preambles ? DMR_BURST_CSBK : i == t->preambles ? DMR_BURST_DATA_HEADER : DMR_BURST_RATE_12_DATA;
}

static void report_data(const talk_t *t, int i)
{
	uint8_t kind = data_kind(t, i), n = kind == DMR_BURST_RATE_12_DATA ? 12 : 10;
	uint8_t b[17] = { SCT_F_DMR_CC, 1, SCT_F_DATA_FRAME, kind, n, kind == DMR_BURST_CSBK ? 0xBD : 2, 0, 0x80, (uint8_t)i, t->tag };

	say(now, 0x30, b, (uint8_t)(5 + n));
}

static bool has(const talk_t *t)
{
	return t->found && t->losses == chip.losses;
}

static void find(talk_t *t)
{
	t->found = true;
	t->losses = chip.losses;
	chip.hunt = false;
}

// Its burst i: the chip has the talker, or finds them with it
static bool heard(talk_t *t, int i)
{
	if (!has(t) && chip.hunt && (int32_t)(t->start + (uint32_t)i * SLOT - chip.ready_at) >= 12) {
		if (!t->found)
			t->heard_from = i;
		find(t);
	}
	return has(t);
}

// What the chip reports of a talker, at the end of each burst and 5 ms; the voice as blocks of four frames, every 80 ms
// from the first (as measured: up to 70 ms after the burst's own time)
static void talker(talk_t *t)
{
	if (!(chip.work[0] & 1) || now < t->start + BURST + 5)
		return;
	uint32_t at = now - t->start - BURST - 5;

	if (t->data) {
		int i = (int)(at / SLOT);

		if (at % SLOT == 0 && i < t->bursts && heard(t, i) && (t->miss == 0 || i != t->miss))
			report_data(t, i);
		return;
	}
	if (at % SLOT == 0) {
		int i = (int)(at / SLOT);

		if (!has(t)) {
			if (!chip.hunt || (int32_t)(t->start + (uint32_t)i * SLOT - chip.ready_at) < 12 ||
			    i >= t->headers + t->bursts || (t->deaf_start && i < t->headers))
				return;
			find(t);
			if (i >= t->headers) {	// its voice from here on, its LC with the next burst A (modem-sct.md 6)
				t->deaf_start = true;
				t->blocks = 0;
				t->heard_from = i - t->headers;
				t->late_a = (t->heard_from / 6 + 1) * 6;
			}
		}
		if (i == t->headers && t->deaf_voice) {
			static const uint8_t lost[2] = { SCT_F_NEW_EVENT, SCT_EV_SYNC_LOST };

			say(now, 0x30, lost, 2);
			t->deaf_start = true;
			t->heard_from = 1;
			t->late_a = 6;
		}
		if (i == t->headers - 1 && t->pi) {
			static const uint8_t b[] = { SCT_F_DMR_CC, 1, SCT_F_DATA_FRAME, DMR_BURST_PI_HEADER, 10, 0x25, 0, 5, 1, 2, 3, 4, 0, 0, 91 };

			say(now, 0x30, b, sizeof(b));
		} else if (i < t->headers) {
			report_frame(DMR_BURST_VOICE_LC_HEADER, t->lc);
		} else if (t->deaf_start && i == t->headers + t->late_a) {
			report_frame(SCT_PROP_VOICE | 1, t->lc);
		} else if (i >= t->headers + t->bursts && i < t->headers + t->bursts + t->terms) {
			report_frame(DMR_BURST_TERMINATOR_LC, t->lc);
		}
	}
	if (!has(t) || !(chip.io & 4))
		return;
	uint32_t first = (uint32_t)(t->headers + t->heard_from + 1) * SLOT;	// the second burst's end: four frames are in
	int frames = 3 * (t->bursts - t->heard_from);

	if (at >= first && (at - first) % 80 == 0 && 4 * t->blocks + 4 <= frames) {
		uint8_t b[2 + 4 * FRAME] = { SCT_F_CHAN_D, 4 * FRAME };

		for (int i = 0; i < 4; i++)
			frame_of(t, 3 * t->heard_from + 4 * t->blocks + i, &b[2 + FRAME * i]);
		t->blocks++;
		say(now, 0x30, b, sizeof(b));
	}
}

static bool on_air(const talk_t *t, uint32_t at)
{
	return at >= t->start && at < t->start + (uint32_t)(t->headers + t->bursts + t->terms) * SLOT &&
	       (at - t->start) % SLOT < BURST;
}

// How the board reads the carrier: every so many ms, from a time on; its detector is late behind the edges of the
// talker's bursts, and nothing is read from the rise of the burst line (7 ms ahead) to the end of our own burst. All 0:
// at once, with every tick of the radio task
static struct { uint8_t every, from, up, down; } reads;

static bool ours(void)
{
	return (chip.nair != 0 && now - chip.air[chip.nair - 1].at < BURST) ||
	       ((now + 7 - chip.phase) % SLOT < 7 && (chip.taken || chip.voice) && now >= chip.stopped_until);
}

static void read_carrier(const talk_t *t, int nt)
{
	bool carrier = false;

	if (reads.every != 0 ? now % reads.every != reads.from || ours() : now % RADIO_TICK_MS != 3)
		return;
	for (int i = 0; i < nt; i++)
		carrier = carrier || (on_air(&t[i], now) && on_air(&t[i], now - reads.up)) ||
			  (!on_air(&t[i], now) && on_air(&t[i], now - reads.down));
	sct_dmr_carrier(carrier ? 2 : 0);
}

// ---- The driver and the runner, as the radio's tasks run them ----

static uint32_t burst_edges(void)
{
	return (uint32_t)chip.edges;
}

static bool aux_ok(void)
{
	return true;
}

// tx_aux as on the boards that have this role: what it changes is for our own overs, not for a repeater's calls
static const uint8_t aux[4] = { 0x3B, 0x45, 0x3B, 0xB5 };
static const sct_dmr_port_t port = { .send = chip_send, .call_option = { 0x01, 0x40, 0x42, 0x4F, 0x08 },
				     .rx_ready = 2, .rx_settle_ms = 14, .burst_edges = burst_edges, .tx_aux = aux,
				     .tx_aux_ok = aux_ok };
static const hal_dmr_modem_t *m = &sct_dmr_modem;

static struct { uint8_t kind; bool has; dmr_burst_t b; } evq[64];
static int nevq, evq_max;

static void on_event(const dmr_event_t *ev, void *ctx)
{
	(void)ctx;
	if (ev->kind == DMR_EV_SLOT_TICK || nevq == 64)
		return;
	evq[nevq].kind = ev->kind;
	evq[nevq].has = ev->burst != NULL;
	if (ev->burst != NULL)
		evq[nevq].b = *ev->burst;
	if (++nevq > evq_max)
		evq_max = nevq;
}

static void run(uint32_t until, talk_t *t, int nt)
{
	for (; now < until; now++) {
		if (now % SLOT == chip.phase)
			chip_slot();
		for (int i = 0; i < nt; i++)
			talker(&t[i]);
		if (now % MODEM_POLL_MS == 0) {
			for (int i = 0; i < chip.nans;) {
				if (chip.ans[i].at > now) {
					i++;
					continue;
				}
				answer_t a = chip.ans[i];
				uint8_t p[SCT_PKT_MAX] = { SCT_SYNC0, SCT_SYNC1, SCT_SYNC2, 0, a.n, a.type };

				memmove(&chip.ans[i], &chip.ans[i + 1], sizeof(a) * (size_t)(--chip.nans - i));
				memcpy(&p[6], a.body, a.n);
				sct_dmr_packet(p, (uint16_t)(6 + a.n), now);
			}
			sct_dmr_poll(now);
		}
		read_carrier(t, nt);
		if (now % RADIO_TICK_MS == 3) {
			for (int i = 0; i < nevq; i++)
				sfrRunnerEvent(&sfr_runner, evq[i].kind, evq[i].has ? &evq[i].b : NULL, now);
			nevq = 0;
			sfrRunnerPoll(&sfr_runner, now);
		}
	}
}

static bool other_freq;		// the repeat goes out on another frequency (crossband repeat)
static uint8_t inbound;		// the role's inbound slot: 0 the first, 1 the second

static void begin(uint32_t phase, uint16_t hang_ms)
{
	const sfrChannelSettings_t cs = { .role = SFR_ROLE_RPT_STANDARD, .framing = SFR_FRAMING_MS, .inboundSlot = inbound };
	const dmr_config_t mc = { .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	sfrConfig_t cfg;

	memset(&chip, 0, sizeof(chip));
	chip.phase = phase;
	nevq = evq_max = 0;
	now = 1000;
	sct_dmr_init(&port);
	sfrConfigBuild(&cs, 1, 0, &cfg);
	cfg.hangMs = hang_ms;
	cfg.otherFreq = other_freq;
	m->voice_frames(HAL_VF_REPEAT);
	CHECK(m->start(&mc, on_event, NULL));
	m->rx_lock_slot(0);
	m->set_cc_filter(1);
	sfrRunnerStart(&sfr_runner, m, &cfg, NULL);
	run(now + 200, NULL, 0);
	CHECK(chip.work[0] == 3 && chip.work_other == 0 && chip.io == 0x44 && chip.nair == 0);
	CHECK(sfr_runner.eng.rfClean && !sfr_runner.stats.tx_split);	// hears as well while it sends, on one transmitter
}

static void end(void)
{
	sfrRunnerStop(&sfr_runner);
	m->stop();
	m->voice_frames(HAL_VF_OFF);
}

// What went on the air of a talker's call: from air entry *i on. Headers, its voice frames in order from first on with
// nothing between them, terminators. Returns the delay of its first voice burst
static int check_call(const talk_t *t, int *i, int first, int want_headers)
{
	int headers = 0, terms = 0, frame, bursts = 0, made_up = 0, wrong = 0;
	uint32_t va = 0, last = 0;

	if (first < 0) {	// joined late: from the first of its frames that went out
		for (int k = *i; k < chip.nair && first < 0; k++)
			for (int n = 0; n < 3 - chip.air[k].silent && first < 0; n++)
				if (chip.air[k].kind == DMR_BURST_VOICE && chip.air[k].f[n][0] == t->tag)
					first = chip.air[k].f[n][1] << 8 | chip.air[k].f[n][2];
		CHECK(first >= 0);
	}
	frame = first;

	while (*i < chip.nair && chip.air[*i].kind == DMR_BURST_VOICE_LC_HEADER && memcmp(chip.air[*i].lc, t->lc, 9) == 0) {
		headers++;
		last = chip.air[*i].at;
		(*i)++;
	}
	while (*i < chip.nair && chip.air[*i].kind == DMR_BURST_VOICE && memcmp(chip.air[*i].lc, t->lc, 9) == 0) {
		const air_t *a = &chip.air[*i];

		if (va == 0)
			va = a->at;
		CHECK(last == 0 || a->at == last + SLOT);	// no slot without a burst from the header on
		last = a->at;
		for (int k = 0; k < 3; k++) {
			uint8_t f[FRAME];

			if (bursts == 0 && k == 0 && memcmp(a->f[0], silence, FRAME) == 0)
				continue;	// the chip's own
			if (frame == 3 * t->bursts)
				break;		// past its last frame: the terminator comes a burst or two later
			frame_of(t, frame, f);
			if (k >= 3 - a->silent || memcmp(a->f[k], f, FRAME) != 0) {
				if (frame >= 3 * t->bursts - (3 * (t->bursts - t->heard_from)) % 4)
					break;		// the frames past the talker's last whole block of four never came
				if (a->f[k][0] == t->tag && k < 3 - a->silent)
					wrong++;
				else
					made_up++;
				continue;
			}
			frame++;
		}
		bursts++;
		(*i)++;
	}
	while (*i < chip.nair && chip.air[*i].kind == DMR_BURST_TERMINATOR_LC && memcmp(chip.air[*i].lc, t->lc, 9) == 0) {
		// The hang's can pause for the search for the next talker; none may stay in the chip and go out later
		CHECK(chip.air[*i].at == last + SLOT || (terms != 0 && chip.air[*i].at <= last + 3 * SLOT));
		last = chip.air[*i].at;
		terms++;
		(*i)++;
	}
	int delay = (int)(va - (t->start + (uint32_t)t->headers * SLOT + (uint32_t)(first / 3) * SLOT));

	printf("# call %c: %d headers, %d voice bursts, frames %d-%d of %d, %d made up, %d out of order, %d terminators, %d ms later\n",
	       t->tag, headers, bursts, first, frame - 1, 3 * t->bursts, made_up, wrong, terms, delay);
	CHECK(headers >= want_headers && made_up == 0 && wrong == 0 && terms >= 1);
	// The frames past the last whole block never came. The chip's own silent one, and a late start with a block already
	// begun, leave up to three more in it at the terminator
	return delay * (frame >= 3 * t->bursts - (3 * (t->bursts - t->heard_from)) % 4 - 3 ? 1 : -1);
}

static talk_t talk(uint32_t start, char tag, int superframes)
{
	talk_t t = { .start = start, .headers = 3, .bursts = 6 * superframes, .terms = 2, .tag = (uint8_t)tag,
		     .lc = { 0, 0, 0, 0, 0, 91, 0x2F, 0x52, (uint8_t)tag } };

	return t;
}

// One call, at every distance between the talker's slots and ours that a poll can see
static void test_call(void)
{
	for (uint32_t phase = 0; phase < SLOT; phase += 7) {
		begin(phase, 1000);
		talk_t t = talk(1500, 'a', 8);
		sct_dmr_stats_t st;
		int i = 0;

		run(7000, &t, 1);
		int d = check_call(&t, &i, 0, 1);
		CHECK(i == chip.nair && d > 0 && d < 450);
		for (int k = 0; k < chip.nair; k++)
			CHECK(chip.air[k].slot == 0xC2);	// the slot between the talker's bursts, in step with them
		sct_dmr_get_stats(&st);
		CHECK(st.vf_rx_short == 0 && st.vf_lost == 0 && st.naks == 0 && st.tx_rejected == 0 && chip.work_other == 0);
		CHECK(!m->is_transmitting() && sfr_runner.stats.tx_starts == 1);
		printf("#   the modulator held at most %d frames, the event queue %d\n", chip.fifo_max, evq_max);
		CHECK(chip.fifo_max <= 16 && evq_max <= 8);
		end();
	}
}

// Two calls: the second in the first one's hang time, or right behind it, while the first is still going out. The search
// for it waits for the first one's end, which must not suffer: a quick reply is joined late, a little of it lost
static void test_two_calls(uint16_t hang_ms)
{
	static const uint16_t gaps[] = { 0, 60, 180, 420, 900, 1500 };

	for (unsigned g = 0; g < sizeof(gaps) / sizeof(gaps[0]); g++) {
		begin(37, hang_ms);
		talk_t t[2] = { talk(1500, 'a', 4), talk(0, 'b', 5) };
		sct_dmr_stats_t st;
		int i = 0;

		t[1].start = t[0].start + (3 + 24 + 2) * SLOT + gaps[g];
		run(8000, t, 2);
		printf("# the second %d ms after the first, hang time %d ms\n", gaps[g], hang_ms);
		bool quick = gaps[g] < 600;
		int d = check_call(&t[0], &i, 0, 1), e = check_call(&t[1], &i, quick ? -1 : 0, 1);
		CHECK(i == chip.nair && d > 0 && e > 0 && e <= d + 240);
		CHECK(!quick || t[1].late_a <= 12);
		sct_dmr_get_stats(&st);
		// b's 90 frames are no whole number of blocks: its last one or two never come
		CHECK(st.vf_rx_short <= 3 && st.vf_lost == 0 && st.naks == 0 && chip.fifo_max <= 16);
		end();
	}
}

// The channel's inbound slot set to the second one. A direct mode call has no slot, and the repeat goes between its bursts
static void test_inbound_slot(void)
{
	inbound = 1;
	begin(20, 1000);
	talk_t t = talk(1500, 'i', 3);
	int i = 0;

	run(5000, &t, 1);
	check_call(&t, &i, 0, 1);
	CHECK(i == chip.nair && chip.air[0].slot == 0xC2);
	end();
	inbound = 0;
}

// A stream from a host with nobody talking: on the chip's own slot clock, whole and in order. A talker cuts in: the
// stream goes out as far as it was queued, and the talker's call is joined once the chip holds none of its frames
static void test_host_stream(bool cut)
{
	static const uint8_t lc[9] = { 0, 0, 0, 0, 0, 9, 0x2F, 0x52, 's' };
	talk_t t = talk(cut ? 2400 : 100000, 'u', 6);
	const int bursts = 24;
	int n = 0, i = 0, frame = 0;

	begin(11, 1000);
	while (now < 8000) {
		sfrBurst_t b = { .kind = SFR_BURST_DATA, .length = 12, .flags = SFR_BURST_FLAG_MCU_CRC };

		if (n <= bursts + 1 && sfrRunnerSpace(&sfr_runner) > 8) {
			if (n == 0 || n == bursts + 1) {
				b.type = n == 0 ? DMR_BURST_VOICE_LC_HEADER : DMR_BURST_TERMINATOR_LC;
				dmr_lc_encode_full(lc, n == 0 ? DMR_RS_MASK_VOICE_HEADER : DMR_RS_MASK_TERMINATOR, b.payload);
			} else {
				talk_t h = { .tag = 's' };

				b = (sfrBurst_t){ .kind = SFR_BURST_VOICE, .type = (uint8_t)((n - 1) % 6), .length = SFR_VOICE_LENGTH };
				for (int k = 0; k < 3; k++)
					frame_of(&h, 3 * (n - 1) + k, &b.payload[k * FRAME]);
			}
			n = sfrRunnerNetBurst(&sfr_runner, &b, now) == 0 ? n + 1 : bursts + 2;	// refused: a talker has the slot
		}
		run(now + 10, &t, 1);
	}
	for (; i < chip.nair && memcmp(chip.air[i].lc, lc, 9) == 0; i++) {
		const air_t *a = &chip.air[i];

		CHECK(a->slot == 0x82);			// no talker to be in step with
		for (int k = 0; a->kind == DMR_BURST_VOICE && k < 3 - a->silent; k++)
			if (a->f[k][0] == 's') {
				CHECK((a->f[k][1] << 8 | a->f[k][2]) == frame);
				frame++;
			}
	}
	printf("# a host's stream%s: %d of %d frames, then %d bursts of the talker's\n", cut ? ", cut by a talker" : "", frame,
	       3 * bursts, chip.nair - i);
	CHECK(cut ? frame < 3 * bursts && chip.nair - i > 12 : frame >= 3 * bursts - 3 && i == chip.nair);
	for (; i < chip.nair; i++)
		CHECK(memcmp(chip.air[i].lc, t.lc, 9) == 0);
	CHECK(!m->is_transmitting());
	end();
}

// A host's stream that breaks off without its terminator and another right behind it: the driver has one call with a new LC
// in the middle, and what goes out from there on must name the new one, or whoever joins late sees the one before
static void test_host_stream_broken(void)
{
	static const uint8_t lcs[2][9] = { { 0, 0, 0, 0, 0, 9, 0x2F, 0x52, 'x' }, { 0, 0, 0, 0, 0, 9, 0x2F, 0x52, 'y' } };
	int voice[2] = { 0, 0 }, wrong = 0, terms = 0;

	begin(11, 1000);
	for (int c = 0; c < 2; c++) {
		talk_t h = { .tag = lcs[c][8] };

		for (int n = 0; n <= 18;) {	// a header and three superframes, as fast as the runner takes them
			sfrBurst_t b = { .kind = SFR_BURST_DATA, .type = DMR_BURST_VOICE_LC_HEADER, .length = 12, .flags = SFR_BURST_FLAG_MCU_CRC };

			if (n == 0) {
				dmr_lc_encode_full(lcs[c], DMR_RS_MASK_VOICE_HEADER, b.payload);
			} else {
				b = (sfrBurst_t){ .kind = SFR_BURST_VOICE, .type = (uint8_t)((n - 1) % 6), .length = SFR_VOICE_LENGTH };
				for (int k = 0; k < 3; k++)
					frame_of(&h, 3 * (n - 1) + k, &b.payload[k * FRAME]);
			}
			if (sfrRunnerSpace(&sfr_runner) > 8 && sfrRunnerNetBurst(&sfr_runner, &b, now) == 0)
				n++;
			else
				run(now + 10, NULL, 0);
		}
	}
	run(now + 4000, NULL, 0);
	for (int k = 0; k < chip.nair; k++) {
		const air_t *a = &chip.air[k];

		terms += voice[1] == 0 && a->kind == DMR_BURST_TERMINATOR_LC;
		for (int c = 0; a->kind == DMR_BURST_VOICE && a->silent == 0 && c < 2; c++)
			if (a->f[1][0] == lcs[c][8]) {
				voice[c]++;
				wrong += memcmp(a->lc, lcs[c], 9) != 0;
			}
	}
	printf("# two streams, the first without its end: %d and %d voice bursts, %d with the other's LC, %d terminators between\n",
	       voice[0], voice[1], wrong, terms);
	CHECK(voice[0] >= 12 && voice[1] >= 12 && terms == 0);
	CHECK(wrong <= 6);	// the superframe that runs when the new LC comes
	CHECK(!m->is_transmitting());
	end();
}

// An encrypted call with its PI header: the chip sends the voice a frame later in the superframe, so nobody could read
// the repeat, and none goes out. The next call does
static void test_encrypted(void)
{
	begin(33, 120);
	talk_t t[2] = { talk(1500, 'k', 4), talk(5000, 'l', 4) };
	int i = 0;

	t[0].pi = true;
	t[0].lc[2] = 0x40;
	run(4900, t, 2);
	CHECK(chip.nair == 0 && t[0].blocks > 10 && !m->is_transmitting() && sfr_runner.stats.rx_tot != 0);
	run(9500, t, 2);
	check_call(&t[1], &i, 0, 1);
	CHECK(i == chip.nair);
	end();
}

static talk_t data_call(uint32_t start, char tag, int preambles, int blocks)
{
	talk_t t = { .start = start, .bursts = preambles + 1 + blocks, .tag = (uint8_t)tag, .data = true, .preambles = preambles };

	return t;
}

// What went on the air of a data call: from air entry *i on, every burst from the first one heard to its last, in order
// and with no slot between them. Returns the delay
static int check_data(const talk_t *t, int *i)
{
	int first = *i, n = t->heard_from;
	uint32_t at = first < chip.nair ? chip.air[first].at : 0;

	for (; *i < chip.nair && chip.air[*i].lc[4] == t->tag; (*i)++, n++) {
		const air_t *a = &chip.air[*i];

		n += t->miss != 0 && n == t->miss;
		CHECK(a->kind == data_kind(t, n) && a->lc[3] == n && a->at == at + (uint32_t)(*i - first) * SLOT);
	}
	int delay = (int)(at - (t->start + (uint32_t)t->heard_from * SLOT));

	printf("# data %c: heard from burst %d on, repeated up to %d of %d, %d ms later\n", t->tag, t->heard_from, n, t->bursts, delay);
	CHECK(t->found && n == t->bursts && delay > 0);
	return delay;
}

// A text message: the CSBKs that announce it, more than the runner's queue holds with the message, its header and its
// blocks. The radio it is for answers in its hang time, shortly after the repeat: nothing else is sent there, as the chip
// can't look for the answer while it has something to send
static void test_text(int preambles, int blocks)
{
	static const uint16_t gaps[] = { 120, 200, 500, 1400 };

	for (unsigned g = 0; g < sizeof(gaps) / sizeof(gaps[0]); g++) {
		begin((uint32_t)(7 + 13 * g), 1000);
		talk_t t[2] = { data_call(1500, 't', preambles, blocks), data_call(100000, 'r', 2, 1) };
		int i = 0;
		uint32_t over = t[0].start + (uint32_t)t[0].bursts * SLOT;

		run(over + 100, t, 2);
		while ((chip.nair == 0 || now - chip.air[chip.nair - 1].at < 60) && now < over + 6000)
			run(now + 1, t, 2);
		t[1].start = chip.air[chip.nair - 1].at + BURST + gaps[g];
		run(t[1].start + 4000, t, 2);
		int d = check_data(&t[0], &i);
		CHECK(t[0].heard_from <= 1 && d < 400);	// CARRIER_READY comes with its first burst: too late for that one
		printf("#   the answer %d ms after the repeat\n", gaps[g]);
		check_data(&t[1], &i);
		CHECK(t[1].heard_from <= 2 && i == chip.nair && !m->is_transmitting());
		for (int k = 0; k < chip.nair; k++)
			CHECK(chip.air[k].slot == 0xC2);
		end();
	}
}

// The board reads the carrier only so often, late, and not at all while our own burst is out: a gap in its readings is no
// new talker, and the chip must not start over in the middle of a call. With every relation of the readings to the
// talker's bursts; a text message whose burst miss the chip can't read, or a voice call. Then an answer, right behind the
// repeat or a little later, with what the chip may make of the noise before it: no talker either
static void test_readings(uint8_t up, bool data, int miss)
{
	static const uint8_t noise[] = { SCT_F_DMR_CC, 1, SCT_F_DATA_FRAME, SCT_PROP_BAD | DMR_BURST_CSBK, 10, 5, 8, 0, 0, 0, 0, 0, 0, 0, 0,
					 SCT_F_DMR_CC, 5, SCT_F_DATA_FRAME, DMR_BURST_CSBK, 10, 5, 8, 0, 0, 0, 0, 0, 0, 0, 0 };
	int lost = 0;

	for (uint8_t from = 0; from < 25; from++) {
		reads.every = 25;
		reads.from = from;
		reads.up = up;
		reads.down = 5;
		begin(30, 1000);	// our slot between the talker's, as in step with them
		talk_t t[2] = { data ? data_call(1500, 't', 16, 6) : talk(1500, 'a', 8), data_call(100000, 'r', 6, 1) };
		int i = 0, was = failures;
		bool quick = from % 2 == 0;	// before the chip holds none of ours: joined late, but before its header

		t[0].miss = miss;
		run(1500 + (uint32_t)(t[0].headers + t[0].bursts + t[0].terms) * SLOT + 100, t, 2);
		while (now - chip.air[chip.nair - 1].at < BURST && now < 9000)
			run(now + 1, t, 2);
		say(now, 0x30, noise, sizeof(noise));
		t[1].start = now + (quick ? 20 : 300);
		run(t[1].start + 4000, t, 2);
		if (data) {
			check_data(&t[0], &i);
			CHECK(t[0].heard_from <= 2);
		} else {
			check_call(&t[0], &i, 0, 1);
		}
		check_data(&t[1], &i);
		CHECK(t[1].heard_from <= (quick ? 5 : 3) && i == chip.nair && !m->is_transmitting());
		end();
		lost += failures != was;
	}
	memset(&reads, 0, sizeof(reads));
	printf("# readings %d ms late, a %s%s: %d of 25 with something lost\n", up, data ? "text message" : "voice call",
	       miss != 0 ? ", a burst of it missed" : "", lost);
}

// The idle beacon: idle bursts for three seconds, on the chip's own slot clock. A talker in the middle of it goes first
static void test_beacon(bool cut)
{
	begin(29, 1000);
	sfrRunnerSetBeacon(&sfr_runner, 60, 3, now - 58000);
	talk_t t = talk(cut ? 4200 : 100000, 'w', 6);
	int i = 0;

	run(9500, &t, 1);
	while (i < chip.nair && chip.air[i].kind == DMR_BURST_IDLE) {
		CHECK(chip.air[i].slot == 0x82 && (i == 0 || chip.air[i].at == chip.air[i - 1].at + SLOT));
		i++;
	}
	printf("# the beacon%s: %d idle bursts from %u ms on\n", cut ? ", a talker in it" : "", i, chip.nair != 0 ? (unsigned)chip.air[0].at : 0);
	if (cut) {
		CHECK(chip.air[i - 1].at < t.start + 3 * SLOT);
		check_call(&t, &i, -1, 1);
		CHECK(t.found && t.late_a <= 6);
	} else {
		CHECK(i >= 50 && i <= 54);	// up to four more are queued when it is over
	}
	CHECK(i == chip.nair && !m->is_transmitting());
	end();
}

// CSBKs and right behind them the voice, in one transmission: the voice waits for its blocks as in any call
static void test_csbks_voice(int csbks)
{
	begin(41, 1000);
	talk_t t[2] = { data_call(1500, 'p', csbks, -1), talk(1500 + (uint32_t)csbks * SLOT, 'v', 4) };
	int i = 0;

	t[1].found = true;	// with the CSBKs: the chip has the talker
	t[1].losses = chip.losses;
	run(8000, t, 2);
	check_data(&t[0], &i);
	check_call(&t[1], &i, 0, 1);
	CHECK(i == chip.nair && !m->is_transmitting());
	end();
}

// Two CSBKs (a radio check, say): too few to start on, so repeated once they are over, in order
static void test_csbks(void)
{
	begin(9, 120);
	run(1500, NULL, 0);
	for (uint8_t k = 0; k < 2; k++) {
		const uint8_t b[] = { SCT_F_DMR_CC, 1, SCT_F_DATA_FRAME, DMR_BURST_CSBK, 10, 0xBD, 0, 0x80, k, 0, 0, 91, 0x2F, 0x52, 0x77 };

		say(now, 0x30, b, sizeof(b));
		run(now + SLOT, NULL, 0);
	}
	CHECK(chip.nair == 0);
	run(now + 1500, NULL, 0);
	int n = 0;

	for (int k = 0; k < chip.nair; k++)
		if (chip.air[k].kind == DMR_BURST_CSBK) {
			CHECK(chip.air[k].lc[0] == 0xBD && chip.air[k].lc[3] == n);
			n++;
		}
	printf("# CSBKs: %d of 2 repeated, %d bursts in all\n", n, chip.nair);
	CHECK(n == 2 && chip.nair == 2 && !m->is_transmitting());
	end();
}

// Heard late: no header, the LC from the first superframe's embedded signaling
static void test_late(void)
{
	for (uint32_t phase = 0; phase < SLOT; phase += 7) {
		begin(phase, 1000);
		talk_t t = talk(1500, 'c', 6);
		int i = 0;

		t.deaf_start = true;
		run(7000, &t, 1);
		int d = check_call(&t, &i, -1, 1);
		CHECK(i == chip.nair && d > 0 && d < 560 && t.late_a == 6);
		end();
	}
}

// The chip reads its headers, loses it, and has it again from the second voice burst on: one call, not a header alone and
// then the rest. Of a call that ends there nothing goes out, and the next one goes as any other
static void test_deaf_voice(void)
{
	for (uint32_t phase = 0; phase < SLOT; phase += 7) {
		begin(phase, 120);
		talk_t t = talk(1500, 'v', 6);
		int i = 0;

		t.deaf_voice = true;
		run(7000, &t, 1);
		check_call(&t, &i, -1, 1);
		CHECK(i == chip.nair && sfr_runner.stats.tx_starts == 1);
		end();

		begin(phase, 120);
		talk_t u[2] = { talk(1500, 'h', 0), talk(4000, 'n', 4) };

		u[0].deaf_voice = true;
		u[0].terms = 0;
		i = 0;
		run(4000, u, 2);
		CHECK(chip.nair == 0 && sfr_runner.stats.tx_starts == 0);
		run(9000, u, 2);
		check_call(&u[1], &i, 0, 1);
		CHECK(i == chip.nair && sfr_runner.stats.tx_starts == 1);
		end();
	}
}

// A short press: one superframe
static void test_short(void)
{
	begin(50, 1000);
	talk_t t = talk(1500, 'd', 1);
	int i = 0;

	run(5000, &t, 1);
	check_call(&t, &i, 0, 1);
	CHECK(i == chip.nair && !m->is_transmitting());
	end();
}

// Three minutes: the driver's pace must not drift from the chip's (a poll late is up to 2 ms, a burst 60 ms)
static void test_long(void)
{
	begin(23, 1000);
	talk_t t = talk(1500, 'e', 0);
	sct_dmr_stats_t st;

	t.bursts = 2976;	// 496 superframes, 178.6 s
	run(1500 + (3 + 2976) * SLOT - 2000, &t, 1);
	sct_dmr_get_stats(&st);
	printf("# three minutes: %u blocks sent, %u frames short, %u received short, %u lost\n", (unsigned)st.vf_tx_blocks,
	       (unsigned)st.vf_tx_short, (unsigned)st.vf_rx_short, (unsigned)st.vf_lost);
	CHECK(st.vf_tx_short == 0 && st.vf_rx_short == 0 && st.vf_lost == 0 && chip.fifo_max <= 16);
	end();
}

// Crossband repeat: the repeat goes out on another frequency, so on the chip's own slot clock, wherever the talker's slots
// are. A call, a quick reply and one after a pause, a text
static void test_crossband(void)
{
	other_freq = true;
	for (uint32_t phase = 0; phase < SLOT; phase += 7) {
		begin(phase, 120);
		talk_t t = talk(1500, 'a', 8);
		int i = 0;

		run(7000, &t, 1);
		int d = check_call(&t, &i, 0, 1);
		CHECK(i == chip.nair && d > 0 && d < 450);
		for (int k = 0; k < chip.nair; k++)
			CHECK(chip.air[k].slot == 0x82);
		CHECK(!m->is_transmitting());
		end();
	}
	test_two_calls(120);
	test_late();
	test_deaf_voice();
	other_freq = false;
}

int main(void)
{
	test_crossband();
	test_call();
	test_two_calls(1000);
	test_two_calls(120);
	test_inbound_slot();
	test_encrypted();
	test_csbks();
	test_text(16, 2);	// as sent on a radio: header and blocks behind 16 CSBKs
	test_text(2, 60);
	test_readings(5, true, 0);
	test_readings(10, true, 0);
	test_readings(20, true, 0);
	test_readings(10, true, 5);	// the last one before ours go out: the readings have their gap there
	test_readings(10, true, 8);
	test_readings(5, false, 0);
	test_readings(10, false, 0);
	test_csbks_voice(2);
	test_csbks_voice(8);
	test_beacon(false);
	test_beacon(true);
	test_host_stream(false);
	test_host_stream(true);
	test_host_stream_broken();
	test_late();
	test_deaf_voice();
	test_short();
	test_long();
	printf("sctRepeatTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
