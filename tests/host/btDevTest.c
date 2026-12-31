// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Bluetooth device layer (drivers/bluetooth/bt_dev.c) over a command set and a fake transport, run as the board's
// key scan runs it, with the AT+ command set: the speaker mic's hello answered in its tunnel, the host stream's chunk and
// its trailer
#include <stdio.h>
#include <string.h>
#include "bluetooth/bt_dev.h"
#include "bluetooth/cmd_at/bt_at.h"
#include "bluetooth/cmd_at/bt_cmd_at.h"
#include "hal_time.h"

#define NAME	"btDevTest"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint32_t now;
static uint8_t out[4096];
static size_t out_n;
static unsigned sends;

uint32_t hal_millis(void)
{
	return now;
}

void hal_delay_ms(uint32_t ms)
{
	now += ms;
}

static bool fake_send(const bt_part_t *parts, uint8_t count)
{
	CHECK(count >= 1u && count <= BT_PARTS_MAX);
	for (uint8_t k = 0; k < count; k++) {
		CHECK(parts[k].n != 0u);
		if (out_n + parts[k].n <= sizeof(out)) {
			memcpy(out + out_n, parts[k].p, parts[k].n);
			out_n += parts[k].n;
		}
	}
	sends++;
	return true;
}

static bool fake_supply(bool on)
{
	(void)on;
	return true;
}

// One task here: the lock between tasks counts its depth, which must be back to 0 after every call
static int task_depth;
void bt_dev_task_lock(void) { task_depth++; }
void bt_dev_task_unlock(void) { task_depth--; }

const bt_port_t bt_port = {
	.cmdset = &bt_cmdset_at,
	.send = fake_send,
	.supply = fake_supply,
};

static const uint8_t MIC[6] = { 0x3C, 0x8D, 0xB2, 0x10, 0x1B, 0x00 };	// the speaker microphone's address

static void feed_n(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		bt_dev_byte(p[i]);
	}
}

static void feed(const char *s)
{
	feed_n((const uint8_t *)s, strlen(s));
}

// 10 ms key scans
static void run(uint32_t ms)
{
	for (uint32_t end = now + ms; now < end; now += 10u) {
		(void)bt_dev_poll(now);
	}
}

static void clear(void)
{
	out_n = 0;
	sends = 0;
}

// Answer the request lines the radio sends (none may be out while a data send waits), until it sends no more
static void settle(void)
{
	for (unsigned i = 0; i < 20u; i++) {
		unsigned was = sends;
		run(20);
		if (sends == was) {
			return;
		}
		feed("OK\r\n");
	}
}

// Where s (n bytes) sits in what was sent, -1 nowhere
static long sent_at(const void *s, size_t n)
{
	for (size_t i = 0; n <= out_n && i + n <= out_n; i++) {
		if (memcmp(out + i, s, n) == 0) {
			return (long)i;
		}
	}
	return -1;
}

static long sent_text(const char *s)
{
	return sent_at(s, strlen(s));
}

static uint8_t hal_state(void)
{
	hal_bt_status_t st;
	bt_dev_hal.status(&st);
	return st.state;
}

static void host_link_on(void)
{
	hal_bt_config_t c;
	memset(&c, 0, sizeof(c));
	c.on = true;
	c.host_link = true;
	c.mic_gain = HAL_BT_GAIN_DEFAULT;
	c.spk_gain = HAL_BT_GAIN_DEFAULT;
	bt_dev_hal.config(&c);
}

// On: the module answered and its set-up ran out
static void at_on(void)
{
	now = 0;
	bt_dev_init();
	host_link_on();
	feed("+READY\r\n");
	for (unsigned i = 0; i < 400u && hal_state() != HAL_BT_ON; i++) {
		run(50);
		feed("OK\r\n");
	}
	CHECK(hal_state() == HAL_BT_ON);
	CHECK(bt_dev_hal.lacks() == 0u);
}

// The hello in the speaker mic's tunnel: the answer in tunnel 01, as one send
static void test_at_hello(void)
{
	at_on();
	run(1000);
	clear();
	feed("+ADATA:01,7\r\n+BT MIC");
	run(20);
	CHECK(sent_text("AT+ADATA=01,009\r\n+RADIO OK\r\n") == 0 && sends == 1);
}

// A speaker mic's answer ends in CR LF: the module passes a payload on only once that comes
static void test_at_mic_answer(void)
{
	static const uint8_t open[] = "+ADATA:00,016\r\n\x01" "ANY-UV COM MODE\r\n";
	at_on();
	feed("+CONN:3C8DB2101B00,AG\r\n");
	run(1000);
	clear();
	// Sent once, before the core allowed it PTT and keys: answered then, and only once
	feed_n(open, sizeof(open) - 1u);
	run(1000);
	CHECK(sent_text("AT+ADATA=") < 0);
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_PTT));
	run(1000);
	long at = sent_text("AT+ADATA=01,");
	CHECK(at >= 0 && out_n >= 2u && out[out_n - 2u] == '\r' && out[out_n - 1u] == '\n');
	CHECK(sent_at("\x03\x01\x00\x00", 4) >= 0);
	settle();
	run(3000);
	settle();
	clear();
	CHECK(bt_dev_hal.allow(MIC, 0));
	run(100);
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_PTT));
	run(3000);
	CHECK(sent_at("\x03\x01\x00\x00", 4) < 0);
	// Its link ended before it might: a later one doesn't get the answer
	at_on();
	feed("+CONN:3C8DB2101B00,AG\r\n");
	feed_n(open, sizeof(open) - 1u);
	run(100);
	feed("+DISC:3C8DB2101B00,AG\r\n");
	run(100);
	feed("+CONN:3C8DB2101B00,AG\r\n");
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_PTT));
	clear();
	run(1000);
	CHECK(sent_at("\x03\x01\x00\x00", 4) < 0);
}

// An APRS packet as the add-on board passes it on: no text in it is read as the module's lines, even behind a "~" whose
// text so far carries a good FCS. The module's line right behind the packet still counts
static void aprs_packet(const char *text, bool inner_fcs)
{
	uint8_t f[200] = "+APRS:~\x82\xA0\xA4\xA6\x40\x40\x60\x9C\x60\x86\x82\x98\x98\x61\x03\xF0>hi";
	size_t n = 7u + 16u + 3u;

	for (unsigned k = inner_fcs ? 0u : 1u; k < 2u; k++) {
		if (k == 1u) {
			memcpy(f + n, text, strlen(text));
			n += strlen(text);
		}
		uint16_t crc = 0xFFFF;
		for (size_t i = 7; i < n; i++) {
			crc = bt_at_fcs(crc, f[i]);
		}
		f[n++] = (uint8_t)~crc;
		f[n++] = (uint8_t)(~crc >> 8);
	}
	f[n++] = 0x7E;
	feed_n(f, n);
}

static void test_at_aprs_text(void)
{
	static const char *const texts[] = { "~+PTTKEY=1", "~+PTTKEY=1\r\n", "~\r\n+PTTKEY=1\r\n", "\r\n+PTTKEY=1\r\n",
					     "~\n+CONN:112233445566,AG\r\n" };
	hal_bt_peer_t p[4];

	for (unsigned i = 0; i < 2u * sizeof(texts) / sizeof(texts[0]); i++) {
		at_on();
		feed("+CONN:AABBCCDDEEFF,PTT\r\n");
		run(200);
		CHECK(bt_dev_hal.allow((const uint8_t *)"\xAA\xBB\xCC\xDD\xEE\xFF", HAL_BT_USE_PTT));
		aprs_packet(texts[i / 2u], (i & 1u) != 0u);
		run(200);
		feed("OK\r\n");
		run(200);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
		CHECK(bt_dev_hal.peers(HAL_BT_LINKED, 0, p, 4) == 1u);
		aprs_packet(texts[i / 2u], (i & 1u) != 0u);
		feed("+PTTKEY=1\r\n");
		run(200);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
		// a device's payload right behind a packet is no line either
		aprs_packet(" plain", false);
		feed("+PTTKEY=0\r\n+DATA:00,012\r\n~+PTTKEY=1\r\n");
		run(200);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
		feed("+PTTKEY=1\r\n");
		run(200);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
		aprs_packet(" plain", false);
		feed("+PTTKEY=0\r\n+AUDIO=0\r\n");
		run(200);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
	}
}

// Lines right behind an APRS packet that can't be read are dropped: a link line among them is asked for again
static void test_at_aprs_tail_asks_links(void)
{
	at_on();
	run(200);
	settle();
	clear();
	aprs_packet(" plain", false);
	feed("+CONN:112233445566,AG\r\n+PTTKEY=1");
	run(800);
	CHECK(sent_text("AT+CONN?") >= 0);
}

// The zone, the channel and the brightness change, and the screen's data goes out, only for a device that may use PTT and
// keys; one that loses the right loses its session
static void test_at_mic_rights(void)
{
	static const uint8_t zone[] = "+ADATA:01,3\r\n\x08\x39\x03", light[] = "+ADATA:01,3\r\n\x08\x0C\x00",
			     chan[] = "+ADATA:01,6\r\n\x04\x2C\x00\x55\x07\x01", read[] = "+ADATA:01,4\r\n\x04\x2C\x00\x00";
	hal_bt_mic_view_t v = { .rx_10hz = 43850000u, .tx_10hz = 43850000u, .pos = 1, .zones = 5, .zone_size = 16,
				.name = "TEST CHANNEL" };
	uint8_t value;

	at_on();
	feed("+CONN:3C8DB2101B00,AG\r\n");
	run(1000);
	bt_dev_hal.mic_view(&v);
	run(100);
	for (uint8_t k = 0; k < 4; k++) {
		bool may = k == 1 || k == 3;	// nothing, PTT and keys, audio only, PTT and keys again

		if (k > 0)
			CHECK(bt_dev_hal.allow(MIC, may ? HAL_BT_USE_PTT : HAL_BT_USE_AUDIO));
		run(100);
		feed_n(light, sizeof(light) - 1u);
		CHECK(bt_dev_hal.mic_setting(&value) == (may ? HAL_BT_MIC_SET_BACKLIGHT : HAL_BT_MIC_SET_NONE));
		feed_n(chan, sizeof(chan) - 1u);
		CHECK(bt_dev_hal.mic_setting(&value) == (may ? HAL_BT_MIC_SET_CHANNEL : HAL_BT_MIC_SET_NONE));
		feed_n(zone, sizeof(zone) - 1u);
		CHECK(bt_dev_hal.mic_setting(&value) == (may ? HAL_BT_MIC_SET_ZONE : HAL_BT_MIC_SET_NONE));
		run(3000);
		settle();
		clear();
		feed_n(read, sizeof(read) - 1u);
		for (uint8_t i = 0; i < 10; i++) {
			run(100);
			feed("OK\r\n");
		}
		CHECK((sent_text("TEST CHANNEL") >= 0) == may);
	}
	// Another device links: nothing goes out until it has its rights too, then the session goes on by itself
	static const uint8_t X[] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
	static const uint8_t open[] = "+ADATA:00,016\r\n\x01" "ANY-UV COM MODE\r\n";
	feed_n(open, sizeof(open) - 1u);
	run(1000);
	settle();
	feed("+ADATA:01,1\r\n\x64");	// its start-up done: it takes pushes
	run(1000);
	settle();
	feed("+CONN:112233445566,AG\r\n");
	run(100);
	clear();
	memcpy(v.name, "OTHER NAME", 11);
	v.pos = 3;
	bt_dev_hal.mic_view(&v);
	run(1000);
	CHECK(sent_text("AT+ADATA=") < 0);
	CHECK(bt_dev_hal.allow(X, HAL_BT_USE_AUDIO));	// no known kind: it may be the sender, so audio only isn't enough
	run(1000);
	CHECK(sent_text("AT+ADATA=") < 0);
	CHECK(bt_dev_hal.allow(X, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	run(1000);
	CHECK(sent_text("AT+ADATA=") >= 0);
	settle();
	// The right goes with a session open: a change is no longer pushed to it
	CHECK(bt_dev_hal.allow(MIC, 0));
	run(100);
	clear();
	v.pos = 2;
	bt_dev_hal.mic_view(&v);
	run(2000);
	CHECK(sent_text("AT+ADATA=") < 0);
	// The microphone goes and comes back while a PTT button stays linked: a new link, nothing before its opening
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	feed("+DISC:112233445566,AG\r\n+CONN=0011223344AA,PTT-1\r\n");
	feed_n(open, sizeof(open) - 1u);
	run(1000);
	settle();
	feed("+ADATA:01,1\r\n\x64");
	run(1000);
	settle();
	feed("+DISC:3C8DB2101B00,AG\r\n");
	run(100);
	feed("+CONN:3C8DB2101B00,AG\r\n");
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	run(100);
	clear();
	v.pos = 4;
	bt_dev_hal.mic_view(&v);
	run(2000);
	CHECK(sent_text("AT+ADATA=") < 0);
	feed_n(open, sizeof(open) - 1u);
	run(1000);
	CHECK(sent_text("AT+ADATA=") >= 0);
	settle();
}

// A receive error between lines drops what follows until the line is quiet: a link line among it is asked for again,
// so a device that left isn't kept
static void test_at_skip_asks_links(void)
{
	hal_bt_peer_t p[4];
	at_on();
	feed("+CONN:112233445566,AG\r\n");
	run(200);
	CHECK(bt_dev_hal.peers(HAL_BT_LINKED, 0, p, 4) == 1u);
	settle();
	clear();
	bt_dev_error();
	feed("+DISC:112233445566,AG\r\n");
	run(800);
	CHECK(sent_text("AT+CONN?") >= 0);
	feed("+CONN:000000000000,AG\r\nOK\r\n");
	run(200);
	CHECK(bt_dev_hal.peers(HAL_BT_LINKED, 0, p, 4) == 0u);
}

// A receive error inside a link line, where no skip follows: the links are asked for again
static void test_at_error_in_line_asks_links(void)
{
	at_on();
	run(200);
	settle();
	clear();
	feed("+CONN=AABBCC");
	bt_dev_error();
	feed("DDEEFF,HF\r\n");
	run(800);
	CHECK(sent_text("AT+CONN?") >= 0);
}

// Receive errors every 100 ms ask for the links once, after the line stays whole: one question per burst, so its
// answer can't itself be lost and ask again
static void test_at_loss_burst_asks_once(void)
{
	at_on();
	run(200);
	settle();
	clear();
	for (int i = 0; i < 10; i++) {
		feed("+CONN=AABB");
		bt_dev_error();
		feed("CCDDEEFF,HF\r\n");
		run(100);
	}
	CHECK(sent_text("AT+CONN?") < 0);
	run(800);
	int n = 0;
	for (size_t i = 0; i + 8u <= out_n; i++) {
		n += memcmp(out + i, "AT+CONN?", 8) == 0;
	}
	CHECK(n == 1);
}

// Each answer arrives damaged, as while something holds up the receive interrupt: the questions back off to one every
// 32 s instead of following every answer, and start over once the line stays whole for a minute
static void test_at_loss_loop_backs_off(void)
{
	at_on();
	run(200);
	settle();
	clear();
	feed("+CONN=AABB");
	bt_dev_error();
	int n = 0;
	for (int ms = 0; ms < 120000; ms += 100) {
		size_t before = out_n;
		run(100);
		for (size_t i = before; i + 8u <= out_n; i++) {
			if (memcmp(out + i, "AT+CONN?", 8) == 0) {
				n++;
				feed("+CONN:000000");
				bt_dev_error();	// its answer is lost too
			}
		}
		if (out_n > 3000u) {
			clear();
		}
	}
	CHECK(n >= 6 && n <= 10);	// 0.5, 1, 2, 4, 8, 16 s, then every 32 s
	run(61000);
	clear();
	feed("+CONN=AABB");
	bt_dev_error();
	run(800);
	CHECK(sent_text("AT+CONN?") >= 0);	// a minute whole: the first wait again
}

// A skip ends at the first byte after BT_SKIP_QUIET_MS of quiet, not at the next poll: with the poll late, the write after
// the damaged one still arrives whole (a host writes every 40 ms)
static void test_at_skip_late_poll(void)
{
	static const uint8_t H[6] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB };
	uint8_t got[16];
	at_on();
	feed("+CONN=0123456789AB,SPP\r\n");
	CHECK(bt_dev_hal.allow(H, HAL_BT_USE_ALL));
	settle();
	while (bt_dev_hal.stream->read(got, sizeof(got)) != 0u) {
	}
	uint32_t t0 = now;
	feed("+DATA:00,4\r\nab");
	bt_dev_error();
	feed("cd");
	now = t0 + 9u;
	(void)bt_dev_poll(now);
	now = t0 + 19u;
	(void)bt_dev_poll(now);
	now = t0 + 31u;
	feed("+DATA:00,4\r\nefgh");
	now = t0 + 33u;
	(void)bt_dev_poll(now);
	CHECK(bt_dev_hal.stream->read(got, sizeof(got)) == 6u && memcmp(got, "abefgh", 6) == 0);
}

// The same for a mic that sends its PTT as a line (+PTT=P): held through a new link's wait, let go at a refusal, and
// rights given later key nothing until the next press
static void test_at_mic_text_ptt_through_new_link(void)
{
	static const uint8_t X[] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
	at_on();
	feed("+CONN:3C8DB2101B00,AG\r\n+ADATA:00,016\r\n\x01" "ANY-UV COM MODE\r\n");	// the mic, by its opening
	run(200);
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_PTT));
	run(50);
	feed("+ADATA:01,8\r\n+PTT=P\r\n");
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	feed("+CONN=112233445566,HF\r\n");
	run(500);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	CHECK(bt_dev_hal.allow(X, 0));
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
	CHECK(bt_dev_hal.allow(X, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));	// a headset
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
	feed("+ADATA:01,8\r\n+PTT=P\r\n");
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	feed("+ADATA:01,8\r\n+PTT=R\r\n");
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
	// Pressed while a new link waits: let go, so the rights given later key nothing; the monitor key too
	static const uint8_t Y[] = { 0x66, 0x55, 0x44, 0x33, 0x22, 0x11 };
	feed("+CONN=665544332211,HF\r\n");
	run(50);
	feed("+ADATA:01,8\r\n+PTT=P\r\n+ADATA:01,8\r\n+KEY=03\r\n");
	run(50);
	CHECK((bt_dev_poll(now) & (BT_KEY_PTT | BT_KEY_MONITOR)) == 0u);
	CHECK(bt_dev_hal.allow(Y, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	run(50);
	CHECK((bt_dev_poll(now) & (BT_KEY_PTT | BT_KEY_MONITOR)) == 0u);
	feed("+ADATA:01,8\r\n+PTT=P\r\n");
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
}

// A Low Energy host's link holds its own rights: a speaker mic's payload in the classic tunnel neither takes the
// Computer link away nor sends the host's answers into the mic's tunnel
static void test_at_host_le_beside_mic(void)
{
	static const uint8_t H[6] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB };
	at_on();
	feed("+CONN:3C8DB2101B00,AG\r\n+ADATA:00,016\r\n\x01" "ANY-UV COM MODE\r\n");
	run(200);
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_PTT));
	feed("+CONN=0123456789AB,SPP\r\n");
	CHECK(bt_dev_hal.allow(H, HAL_BT_USE_ALL));
	feed("+DATA:00,2\r\nhi");
	settle();
	CHECK(bt_dev_hal.stream->connected());
	feed("+ADATA:01,8\r\n+PTT=R\r\n");	// the mic
	run(20);
	CHECK(bt_dev_hal.stream->connected());
	clear();
	CHECK(bt_dev_hal.stream->write((const uint8_t *)"abc", 3) == 3u);
	run(20);
	CHECK(sent_text("AT+DATA=00,003\r\nabc\r\n") >= 0 && sent_text("AT+ADATA=") < 0);
	feed("OK\r\n");
	settle();
}

// A speaker mic found by a search keeps a headset's class until its opening tells it (here a classic host was up):
// its session and held PTT go on through a new link's wait as a known mic's do
static void test_at_headset_mic_through_new_link(void)
{
	static const uint8_t press[] = "+ADATA:01,5\r\n\x56\x01\x00\x00\x00";
	static const uint8_t H[6] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB };
	at_on();
	feed("+SCAN:3C8DB2101B00,240404,-065,\"BT01\"\r\n+CONN:3C8DB2101B00,AG\r\n+CONN=0123456789AB,SPP\r\n");
	run(200);
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	CHECK(bt_dev_hal.allow(H, HAL_BT_USE_ALL));
	run(50);
	feed_n(press, sizeof(press) - 1u);
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	feed("+SCAN:112233445566,5A020C,-070,\"Phone\"\r\n+CONN=112233445566,HF\r\n");	// a phone's class: no mic
	run(500);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
}

// A device that links while the speaker mic holds PTT, a headset or a phone app: the transmission goes on until the core
// judges it. A press meanwhile waits for its rights; a refusal lets PTT go
static void test_at_mic_ptt_through_new_link(void)
{
	static const uint8_t press[] = "+ADATA:01,5\r\n\x56\x01\x00\x00\x00",
			     let_go[] = "+ADATA:01,5\r\n\x56\x00\x00\x00\x00";
	static const uint8_t X[] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };

	for (int k = 0; k < 2; k++) {
		at_on();
		feed("+CONN:3C8DB2101B00,AG\r\n");
		run(200);
		CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_PTT));
		feed_n(press, sizeof(press) - 1u);
		run(50);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
		feed(k == 0 ? "+CONN=112233445566,HF\r\n" : "+CONN=112233445566,HOST\r\n");
		run(500);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
		feed_n(let_go, sizeof(let_go) - 1u);
		run(50);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
		feed_n(press, sizeof(press) - 1u);
		run(50);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
		CHECK(bt_dev_hal.allow(X, 0));		// refused
		feed_n(press, sizeof(press) - 1u);
		run(50);
		CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
		feed("+DISC=112233445566,HF\r\n");
		run(50);
	}
	// Held into a refusal: let go
	at_on();
	feed("+CONN:3C8DB2101B00,AG\r\n");
	run(200);
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_PTT));
	feed_n(press, sizeof(press) - 1u);
	run(50);
	feed("+CONN=112233445566,HF\r\n");
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	CHECK(bt_dev_hal.allow(X, 0));
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
}

// Lost bytes may have held the microphone's release: its own PTT is let go, and a new press keys again
static void test_at_mic_ptt_lost_bytes(void)
{
	static const uint8_t press[] = "+ADATA:01,5\r\n\x56\x01\x00\x00\x00";
	at_on();
	feed("+CONN:3C8DB2101B00,AG\r\n");
	run(200);
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_PTT));
	feed_n(press, sizeof(press) - 1u);
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	bt_dev_error();
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
	feed_n(press, sizeof(press) - 1u);
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	// a press read after a loss, before the next poll: it counts (the microphone sends it once)
	feed_n(press, sizeof(press) - 1u);
	feed("+CONN=AABB");
	bt_dev_error();
	feed("CCDDEEFF,HF\r\n");
	feed_n(press, sizeof(press) - 1u);
	run(10);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	// held while a new link waits, its release lost, pressed again: a press made while the link waits keys nothing
	feed("+CONN=112233445566,HF\r\n");
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	bt_dev_error();
	now += 30u;	// the skip ends at the press, before any poll
	feed_n(press, sizeof(press) - 1u);
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
}

// The session goes off with a host linked and not yet judged: on again with no +READY, nothing of that host is left to
// hold back the microphone that links next
static void test_at_off_clears_host(void)
{
	static const uint8_t press[] = "+ADATA:01,5\r\n\x56\x01\x00\x00\x00";
	hal_bt_config_t c;
	at_on();
	feed("+CONN:AABBCCDDEEFF,SPP\r\n");
	run(50);
	memset(&c, 0, sizeof(c));
	c.host_link = true;
	c.mic_gain = HAL_BT_GAIN_DEFAULT;
	c.spk_gain = HAL_BT_GAIN_DEFAULT;
	bt_dev_hal.config(&c);
	run(2000);
	CHECK(hal_state() != HAL_BT_ON);
	c.on = true;
	bt_dev_hal.config(&c);
	for (unsigned i = 0; i < 400u && hal_state() != HAL_BT_ON; i++) {
		run(50);
		feed("OK\r\n");
	}
	CHECK(hal_state() == HAL_BT_ON);
	feed("+CONN:3C8DB2101B00,AG\r\n");
	run(200);
	CHECK(bt_dev_hal.allow(MIC, HAL_BT_USE_PTT));
	feed_n(press, sizeof(press) - 1u);
	run(50);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
}

// A frame ends at a short quiet: a host writing every 40 ms never leaves the old 100 ms, and the line behind it counts
static void test_at_aprs_then_stream(void)
{
	at_on();
	feed("+CONN:AABBCCDDEEFF,PTT\r\n");
	run(200);
	CHECK(bt_dev_hal.allow((const uint8_t *)"\xAA\xBB\xCC\xDD\xEE\xFF", HAL_BT_USE_PTT));
	aprs_packet(" plain", false);
	for (int i = 0; i < 6; i++) {
		run(40);
		feed("+DATA:00,004\r\nabcd");
	}
	feed("+PTTKEY=1\r\n");
	run(20);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) != 0u);
	// no poll in the quiet: the next byte ends the frame
	aprs_packet(" plain", false);
	now += 30u;
	feed("+PTTKEY=0\r\n");
	run(10);
	CHECK((bt_dev_poll(now) & BT_KEY_PTT) == 0u);
}

// The host stream: the chunk in the tunnel the last payload came in, CR LF after, the next after the module's answer
static void test_at_stream(void)
{
	at_on();
	feed("+CONN=0123456789AB,SPP\r\n");
	CHECK(bt_dev_hal.allow((const uint8_t *)"\x01\x23\x45\x67\x89\xAB", HAL_BT_USE_ALL));
	feed("+ADATA:00,2\r\nhi");
	uint8_t got[4];
	CHECK(bt_dev_hal.stream->read(got, sizeof(got)) == 2u && memcmp(got, "hi", 2) == 0);
	settle();
	clear();
	CHECK(bt_dev_hal.stream->write((const uint8_t *)"abc", 3) == 3u);
	run(20);
	CHECK(sent_text("AT+ADATA=00,003\r\nabc\r\n") == 0 && sends == 1);
	feed("OK\r\n");	// the module's answer frees the chunk (a writer waits for that: one thread here)
	settle();
	clear();
	CHECK(bt_dev_hal.stream->write((const uint8_t *)"d", 1) == 1u);
	run(20);
	CHECK(sent_text("AT+ADATA=00,001\r\nd\r\n") == 0 && sends == 1);
	// ERR to a send: the rest of the write is dropped, counted refused
	feed("ERR\r\n");
	run(10);
	bt_diag_t d;
	bt_dev_diag(&d);
	CHECK(d.chunks == 2u && d.refused == 1u);
	// The SPP link stays the host's through the refusal, until BT_DATA_GONE_MS without a payload
	CHECK(bt_dev_hal.stream->connected());
	settle();
	run(11000);
	CHECK(!bt_dev_hal.stream->connected());
	feed("+ADATA:00,1\r\nz");
	run(10);
	CHECK(bt_dev_hal.stream->connected());
}

// A request line and a data send are never out together: the module's OK or ERR carries no tag, and an ERR meant for
// the request line must not end the data link
static void test_at_request_then_data(void)
{
	at_on();
	feed("+CONN=0123456789AB,SPP\r\n");
	CHECK(bt_dev_hal.allow((const uint8_t *)"\x01\x23\x45\x67\x89\xAB", HAL_BT_USE_ALL));
	feed("+ADATA:00,2\r\nhi");
	settle();
	clear();
	CHECK(bt_dev_hal.set_name("Radio"));
	run(10);
	CHECK(sent_text("AT+") == 0 && sends == 1);	// the request line, no answer yet
	CHECK(bt_dev_hal.stream->write((const uint8_t *)"abc", 3) == 3u);
	run(20);
	CHECK(sends == 1);				// the chunk waits for the request's answer
	feed("ERR\r\n");				// the module refuses the request line
	for (unsigned i = 0; i < 20u && sent_text("AT+ADATA=") < 0; i++) {
		run(20);
		if (sent_text("AT+ADATA=") < 0) {
			feed("OK\r\n");		// the request lines queued behind it
		}
	}
	CHECK(sent_text("AT+ADATA=00,003\r\nabc\r\n") > 0);
	feed("OK\r\n");
	run(10);
	bt_diag_t d;
	bt_dev_diag(&d);
	CHECK(d.refused == 0u);
}

// A data send whose answer is lost holds the request lines back BT_SEND_WAIT_MS at most
static void test_at_lost_answer(void)
{
	at_on();
	feed("+CONN=0123456789AB,SPP\r\n");
	CHECK(bt_dev_hal.allow((const uint8_t *)"\x01\x23\x45\x67\x89\xAB", HAL_BT_USE_ALL));
	feed("+ADATA:00,2\r\nhi");
	settle();
	clear();
	CHECK(bt_dev_hal.stream->write((const uint8_t *)"x", 1) == 1u);
	run(20);
	CHECK(sent_text("AT+ADATA=00,001\r\nx\r\n") == 0);
	CHECK(bt_dev_hal.set_name("Radio"));
	run(500);
	CHECK(sent_text("AT+LENAME=") > 0);
}

// The debug link's AT line goes through the same gate: the chunk waits for its answer
static void test_at_raw_then_data(void)
{
	at_on();
	feed("+CONN=0123456789AB,SPP\r\n");
	CHECK(bt_dev_hal.allow((const uint8_t *)"\x01\x23\x45\x67\x89\xAB", HAL_BT_USE_ALL));
	feed("+ADATA:00,2\r\nhi");
	settle();
	clear();
	CHECK(bt_dev_hal.at("AT+VER"));
	run(10);
	CHECK(sent_text("AT+VER") == 0 && sends == 1);
	CHECK(bt_dev_hal.stream->write((const uint8_t *)"abc", 3) == 3u);
	run(20);
	CHECK(sends == 1);
	feed("ERR\r\n");
	for (unsigned i = 0; i < 20u && sent_text("AT+ADATA=") < 0; i++) {
		run(20);
		if (sent_text("AT+ADATA=") < 0) {
			feed("OK\r\n");
		}
	}
	CHECK(sent_text("AT+ADATA=00,003\r\nabc\r\n") > 0);
	feed("OK\r\n");
	run(10);
	bt_diag_t d;
	bt_dev_diag(&d);
	CHECK(d.refused == 0u);
}

int main(void)
{
	test_at_hello();
	test_at_mic_answer();
	test_at_mic_rights();
	test_at_skip_asks_links();
	test_at_error_in_line_asks_links();
	test_at_loss_burst_asks_once();
	test_at_loss_loop_backs_off();
	test_at_skip_late_poll();
	test_at_mic_ptt_through_new_link();
	test_at_mic_text_ptt_through_new_link();
	test_at_host_le_beside_mic();
	test_at_headset_mic_through_new_link();
	test_at_aprs_text();
	test_at_aprs_then_stream();
	test_at_mic_ptt_lost_bytes();
	test_at_off_clears_host();
	test_at_aprs_tail_asks_links();
	test_at_stream();
	test_at_request_then_data();
	test_at_lost_answer();
	test_at_raw_then_data();
	CHECK(task_depth == 0);
	if (failures != 0) {
		printf("# " NAME " FAILED: %d\n", failures);
		return 1;
	}
	printf("# " NAME " PASSED\n");
	return 0;
}
