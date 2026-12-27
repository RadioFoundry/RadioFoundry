// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The M17 view sections (m17, m17_rx, m17_voice) with voice and packets built and every field at its widest: a debug
// link reply holds each whole. dl_text drops a piece that doesn't fit, so a key would go missing without an error
#include <stdio.h>
#include <string.h>

#include "debuglink/debuglink.h"
#include "debuglink/dl_fmt.h"
#include "debuglink/dl_frame.h"
#include "m17/m17.h"
#include "m17/m17Voice.h"
#include "radio/radio_m17.h"

#define REPLY_ROOM	(DL_REPLY_MAX - 6u - 16u)	// less the reply's header and the truncation mark (debuglink.c)
#define CALL		"AB2CDE/PX"			// 9 characters, the longest an address holds

static int fails, checks;
#define CHECK(c, ...) do { \
	checks++; \
	if (!(c)) { \
		fails++; \
		printf("FAIL %s:%d: ", __FILE__, __LINE__); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
} while (0)

_Static_assert(sizeof CALL == RADIO_M17_CALL_LEN, "the longest callsign");

// The state the sections read, every number at its type's largest
bool m17_addr_decode(const uint8_t raw[M17_ADDR_BYTES], char *out, size_t cap)
{
	(void)raw;
	snprintf(out, cap, "%s", CALL);
	return true;
}

void radio_m17_stats(radio_m17_stats_t *out)
{
	memset(out, 0xff, sizeof *out);
	out->bert_synced = true;
}

bool radio_m17_in_force(radio_m17_settings_t *out)
{
	memset(out, 0xff, sizeof *out);
	out->can_squelch = true;
	strcpy(out->callsign, CALL);
	return true;
}

bool radio_m17_bert_on(void) { return true; }
void radio_m17_reset_stats(void) {}
size_t radio_m17_engine_bytes(void) { return UINT32_MAX; }
void m17VoiceFecReset(void) {}
void m17VoiceGetCounts(m17_voice_counts_t *out) { memset(out, 0xff, sizeof *out); }

void m17VoiceGetFec(m17_voice_fec_t *call, m17_voice_fec_t *total)
{
	memset(call, 0xff, sizeof *call);
	memset(total, 0xff, sizeof *total);
}

void radio_m17_packet_stats(radio_m17_packet_stats_t *out) { memset(out, 0xff, sizeof *out); }

void radio_m17_packet_rx_snap(radio_m17_packet_rx_snap_t *out)
{
	memset(out, 0xff, sizeof *out);
	strcpy(out->rx_src, CALL);
	out->rx_cut = true;
	out->rx_wire_len = sizeof out->rx_wire;
}

void radio_m17_packet_tx_snap(radio_m17_packet_tx_snap_t *out) { memset(out, 0xff, sizeof *out); }

static void render(uint8_t section, dl_text_t *t, char *buf, size_t cap)
{
	static radio_view_t v;

	memset(&v.m17, 0xff, sizeof v.m17);
	strcpy(v.m17.caller, CALL);
	strcpy(v.m17.dest, CALL);
	dl_text_init(t, buf, cap);
	if (section == DL_VIEW_M17) {
		dl_text(t, "section=m17\n");
		debuglink_view_m17(&v, t);
	} else if (section == DL_VIEW_M17_RX) {
		dl_text(t, "section=m17_rx\n");
		debuglink_view_m17_rx(t);
	} else {
		dl_text(t, "section=m17_voice\n");
		debuglink_view_m17_voice(t);
	}
}

// keys: every key of the section in its order, NULL last
static void check_section(uint8_t section, const char *name, const char *const *keys)
{
	char reply[REPLY_ROOM + 1], whole[4096];
	dl_text_t r, w;
	const char *line = whole;

	render(section, &w, whole, sizeof whole);
	render(section, &r, reply, REPLY_ROOM);
	printf("# %s at its widest: %u bytes of %u\n", name, (unsigned)w.len, (unsigned)REPLY_ROOM);
	CHECK(!w.full && !r.full, "%s was cut: %u bytes, a reply holds %u", name, (unsigned)w.len, (unsigned)REPLY_ROOM);
	CHECK(strcmp(reply, whole) == 0, "%s: the reply isn't the whole section", name);
	for (; *keys != NULL; keys++) {
		size_t n = strlen(*keys);
		char at[64];

		CHECK(strncmp(line, *keys, n) == 0 && line[n] == '=', "%s: %s expected at: %.40s", name, *keys, line);
		snprintf(at, sizeof at, "\n%s=", *keys);
		CHECK(strstr(reply, at) != NULL || strncmp(reply, at + 1, n + 1) == 0, "%s: %s is missing from the reply",
		      name, *keys);
		line = strchr(line, '\n');
		if (line == NULL)
			break;
		line++;
	}
	CHECK(line != NULL && *line == '\0', "%s: a key this test doesn't list: %.40s", name, line != NULL ? line : "");
}

int main(void)
{
	static const char *const m17[] = { "section", "m17.built", "m17.on", "m17.fit", "m17.src", "m17.dst", "m17.can",
		"m17.late", "m17.voice_mem", "m17.engine_bytes", "m17.run.can", "m17.run.squelch", "m17.run.dst",
		"m17.run.call", "m17.bert.on", "m17.bert.sync", "m17.bert.bits", "m17.bert.errs", "m17.bert.frames",
		"m17.begins", "m17.begin_fails", "m17.packet.built", "m17.packets", "m17.packet_crc_fail", "m17.fec_bits",
		"m17.fec_reject", "m17.can_reject", "m17.packet.unsupported", "m17.packet.bad_address",
		"m17.packet.malformed", "m17.packet.fec_peak", "m17.packet.rx_seq", "m17.packet.rx_src",
		"m17.packet.rx_len", "m17.packet.rx_cut", "m17.packet.rx_hex", "m17.packet.tx_seq", "m17.packet.tx_dst",
		"m17.packet.tx_result", NULL };
	static const char *const m17_rx[] = { "section", "m17v.fec_limit", "m17v.last_fec_frames", "m17v.last_fec_sum",
		"m17v.last_fec_peak", "m17v.last_fec_hist", "m17v.last_fec_over", "m17v.last_lich_bad",
		"m17v.last_lich_played", "m17v.last_lsf", "m17v.last_lsf_sum", "m17v.last_lsf_peak", "m17v.fec_frames",
		"m17v.fec_sum", "m17v.fec_peak", "m17v.fec_hist", "m17v.fec_over", "m17v.lich_bad", "m17v.lich_played",
		"m17v.lsf", "m17v.lsf_sum", "m17v.lsf_peak", NULL };
	static const char *const m17_voice[] = { "section", "m17v.rx_frames", "m17v.rx_lost", "m17v.rx_underruns",
		"m17v.rx_dropped", "m17v.rx_discarded", "m17v.rx_own", "m17v.rx_shed", "m17v.spk_reprimes",
		"m17v.last_frames", "m17v.last_lost", "m17v.last_underruns", "m17v.last_dropped", "m17v.last_discarded",
		"m17v.last_reprimes", NULL };

	check_section(DL_VIEW_M17, "m17", m17);
	check_section(DL_VIEW_M17_RX, "m17_rx", m17_rx);
	check_section(DL_VIEW_M17_VOICE, "m17_voice", m17_voice);
	printf("# m17ViewTest: %d checks, %d failed\n", checks, fails);
	return fails != 0;
}
