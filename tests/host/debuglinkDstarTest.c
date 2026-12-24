// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// D-STAR on the debug link (core/debuglink/debuglink_view_dstar.c, docs/spec/debuglink.md 3.7 and 3.34): the dstar
// and dstar_rx view sections each fit a reply with every field at its longest, their keys say what the view holds,
// DL_CMD_DSTAR hands UR to the radio core and refuses what it can't be, and the reset zeroes both sets of counters.
// The radio core and the voice path are faked
#include <stdio.h>
#include <string.h>
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "radio/radio_dstar.h"
#include "imbe/imbeVoice.h"

static int failures, checks;

#define CHECK(cond, ...)                                                                                           \
	do {                                                                                                       \
		checks++;                                                                                          \
		if (!(cond)) {                                                                                     \
			failures++;                                                                                \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                \
			printf(__VA_ARGS__);                                                                       \
			printf("\n");                                                                              \
		}                                                                                                  \
	} while (0)

// --- fakes ---

static radio_dstar_stats_t fake_stats;
static imbe_voice_stats_t fake_voice;
static unsigned resets, voice_resets, ur_calls;
static uint8_t ur_mode;
static char ur_ref[16];

static radio_dstar_heard_t fake_heard;
static radio_dstar_sends_t fake_sends;

void radio_dstar_heard(radio_dstar_heard_t *out)
{
	*out = fake_heard;
}

void radio_dstar_sends(radio_dstar_sends_t *out)
{
	*out = fake_sends;
}

void radio_dstar_stats(radio_dstar_stats_t *out)
{
	*out = fake_stats;
}

void radio_dstar_reset_stats(void)
{
	resets++;
}

void imbeVoiceGetStats(imbe_voice_stats_t *out)
{
	*out = fake_voice;
}

void imbeVoiceResetStats(void)
{
	voice_resets++;
}

void radio_req_dstar_ur(uint8_t mode, const char *ref)
{
	ur_calls++;
	ur_mode = mode;
	snprintf(ur_ref, sizeof ur_ref, "%s", ref != NULL ? ref : "(null)");
}

static radio_view_t view;
static char text[DL_REPLY_MAX + 1];

static size_t render(bool counters)
{
	dl_text_t t;

	dl_text_init(&t, text, DL_REPLY_MAX);
	debuglink_view_dstar(counters, &view, &t);
	text[t.len] = '\0';
	CHECK(!t.full, "the section was cut (%u bytes)", (unsigned)t.len);
	return t.len;
}

static bool has(const char *line)
{
	char want[80];
	const char *at;

	snprintf(want, sizeof want, "%s\n", line);
	at = strstr(text, want);
	return at != NULL && (at == text || at[-1] == '\n');
}

static uint8_t cmd(const uint8_t *req, uint16_t len)
{
	uint8_t out[4] = { 0xEE, 0xEE, 0xEE, 0xEE };
	size_t n = debuglink_cmd_dstar(req, len, out);

	CHECK(n == 1 && out[1] == 0xEE, "the reply is the status alone");
	return out[0];
}

int main(void)
{
	radio_dstar_view_t *d = &view.dstar;
	size_t n;

	// Nothing heard, no callsign: the flags as keys, empty fields
	d->flags = RADIO_DSTAR_NO_CALL;
	n = render(false);
	CHECK(n > 0 && has("dstar.built=1") && has("dstar.on=0") && has("dstar.rx=0") && has("dstar.no_call=1") &&
	      has("dstar.heard=0") && has("dstar.my=") && has("dstar.tx_my=") && has("dstar.ur_mode=channel"),
	      "idle view:\n%s", text);

	// Every flag, every field at its longest, every counter at its widest: both sections keep room in a reply
	d->flags = 0xFF;
	d->tx = 3;
	d->fit = 0xFFFF;
	view.tx_deny = TXDENY_NO_CALLSIGN;
	strcpy(fake_heard.my, "AB1CDE F");
	strcpy(fake_heard.suffix, "5100");
	strcpy(fake_heard.ur, "CQCQCQ");
	strcpy(fake_heard.rpt1, "XX1XXX B");
	strcpy(fake_heard.rpt2, "XX1XXX G");
	strcpy(fake_heard.msg, "Twenty characters ok");
	d->repeater = d->own = d->tx_repeater = true;
	strcpy(fake_sends.my, "AB1CDE F");
	strcpy(fake_sends.suffix, "5100");
	strcpy(fake_sends.ur, "       E");
	strcpy(fake_sends.rpt1, "XX1XXX B");
	strcpy(fake_sends.rpt2, "XX1XXX G");
	d->ur_mode = RDSTAR_UR_ECHO;
	memset(&fake_stats, 0xFF, sizeof fake_stats);
	fake_stats.polarity = -1;
	memset(&fake_voice, 0xFF, sizeof fake_voice);
	n = render(false);
	CHECK(n < DL_REPLY_MAX - 100, "dstar at its longest: %u bytes", (unsigned)n);
	CHECK(has("dstar.on=1") && has("dstar.rx=1") && has("dstar.played=1") && has("dstar.late=1") &&
	      has("dstar.data=1") && has("dstar.heard=1") && has("dstar.no_voice=1") && has("dstar.tx=3") &&
	      has("dstar.fit=65535"), "flags:\n%s", text);
	CHECK(has("dstar.my=AB1CDE F") && has("dstar.suffix=5100") && has("dstar.ur=CQCQCQ") &&
	      has("dstar.rpt1=XX1XXX B") && has("dstar.rpt2=XX1XXX G") && has("dstar.msg=Twenty characters ok") &&
	      has("dstar.repeater=1") && has("dstar.own=1"), "heard:\n%s", text);
	// A command letter in the eighth place keeps its seven spaces
	CHECK(has("dstar.tx_my=AB1CDE F") && has("dstar.tx_suffix=5100") && has("dstar.tx_ur=       E") &&
	      has("dstar.tx_rpt1=XX1XXX B") && has("dstar.tx_rpt2=XX1XXX G") && has("dstar.ur_mode=echo") &&
	      has("dstar.tx_repeater=1"), "what PTT sends:\n%s", text);
	CHECK(has("dstar.begins=4294967295") && has("dstar.begin_fails=4294967295") && has("dstar.rx_calls=4294967295") &&
	      has("dstar.tx_calls=4294967295") && has("dstar.tx_underruns=4294967295") &&
	      has("dstar.tx_failed=4294967295"), "engine counters:\n%s", text);
	n = render(true);
	CHECK(n < DL_REPLY_MAX - 100, "dstar_rx at its longest: %u bytes", (unsigned)n);
	CHECK(has("dstar.built=1") && has("dstar.headers=4294967295") && has("dstar.slow_headers=4294967295") &&
	      has("dstar.frames=4294967295") && has("dstar.sync_misses=4294967295") && has("dstar.losts=4294967295") &&
	      has("dstar.gaps=4294967295") && has("dstar.polarity=-1") && has("dstar.hdr_corrected=65535"),
	      "deframer counters:\n%s", text);
	CHECK(has("dstar.voice_in=4294967295") && has("dstar.voice_underruns=4294967295") &&
	      has("dstar.voice_overflows=4294967295") && has("dstar.voice_tx_dropped=4294967295") &&
	      has("dstar.voice_mic_peak=4294967295") && has("dstar.voice_tx_skipped=4294967295"),
	      "voice path counters:\n%s", text);
	// A UR mode past the names is shown as unknown, not read past the table
	d->ur_mode = RDSTAR_UR_INFO + 1;
	render(false);
	CHECK(has("dstar.ur_mode=?"), "unknown UR mode:\n%s", text);
	d->ur_mode = RDSTAR_UR_INFO;
	render(false);
	CHECK(has("dstar.ur_mode=info"), "the last UR mode's name");

	// DL_CMD_DSTAR, UR: a mode alone, a link with its text, the longest text
	{
		static const uint8_t cq[] = { DL_DSTAR_OP_UR, RDSTAR_UR_CQ };
		static const uint8_t link[] = { DL_DSTAR_OP_UR, RDSTAR_UR_LINK, 'R', 'E', 'F', '1', 'C' };
		static const uint8_t full[] = { DL_DSTAR_OP_UR, RDSTAR_UR_LINK, 'R', 'E', 'F', '0', '3', '0', 'C', 'L' };
		static const uint8_t over[] = { DL_DSTAR_OP_UR, RDSTAR_UR_LINK, 'R', 'E', 'F', '0', '3', '0', 'C', 'L', 'X' };
		static const uint8_t mode[] = { DL_DSTAR_OP_UR, RDSTAR_RPT2 + 1 };
		static const uint8_t op[] = { DL_DSTAR_OP_UR + 1, RDSTAR_UR_CQ };
		static const uint8_t rpt[] = { DL_DSTAR_OP_UR, RDSTAR_RPT1, 'Q', '1', 'R', 'P', ' ', ' ', ' ', 'B' };

		CHECK(cmd(cq, sizeof cq) == DL_ST_OK && ur_calls == 1 && ur_mode == RDSTAR_UR_CQ && ur_ref[0] == '\0',
		      "UR CQ");
		CHECK(cmd(link, sizeof link) == DL_ST_OK && ur_calls == 2 && ur_mode == RDSTAR_UR_LINK &&
		      strcmp(ur_ref, "REF1C") == 0, "UR link: %s", ur_ref);
		CHECK(cmd(full, sizeof full) == DL_ST_OK && ur_calls == 3 && strcmp(ur_ref, "REF030CL") == 0,
		      "UR link, eight characters: %s", ur_ref);
		CHECK(cmd(over, sizeof over) == DL_ST_BAD_ARG && cmd(mode, sizeof mode) == DL_ST_BAD_ARG &&
		      cmd(op, sizeof op) == DL_ST_BAD_ARG && cmd(cq, 1) == DL_ST_BAD_ARG && cmd(cq, 0) == DL_ST_BAD_ARG &&
		      ur_calls == 3, "refused: a longer text, an unknown mode, an unknown operation, a short request");
		CHECK(cmd(rpt, sizeof rpt) == DL_ST_OK && ur_calls == 4 && ur_mode == RDSTAR_RPT1 &&
		      strcmp(ur_ref, "Q1RP   B") == 0, "RPT1 for now, its spaces kept: %s", ur_ref);
	}

	debuglink_dstar_reset();
	CHECK(resets == 1 && voice_resets == 1, "the reset zeroes the D-STAR and the voice path counters");

	printf("debuglinkDstarTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
