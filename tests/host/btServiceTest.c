// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The core's Bluetooth service (core/bt): the paired list in the codeplug settings area (its record packed and read
// back, one from before the choices, a device remembered once when the user linked it, a newer kind and name taken,
// forgotten, forgotten beside another link, forget all, a full list), paged reads, a device that links unasked (the question, accepted, refused: one disconnect,
// none that would end another link), idle ticks that read no flash, an unknown kind that keeps a paired device's,
// each device's choices sent to the module, Auto connect, and the user's settings sent to the module, against a fake
// module
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bt/bt.h"
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_kv.h"
#include "settings/settings.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

// The UI's changes run as a storage job on the housekeeping task: the test is that task too
static bool ran(bool posted)
{
	storage_job_poll();
	return posted;
}

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}

static settings_t set;
uint32_t settings_read_field(size_t offset, size_t size)
{
	uint32_t v = 0;
	memcpy(&v, (const uint8_t *)&set + offset, size);
	return v;
}

// The fake module: its linked list, its link counter and the last settings it took
static hal_bt_peer_t linked[4];
static uint8_t links, gen, disconnects, connects, state = HAL_BT_ON;
static hal_bt_peer_t connected;
static uint32_t now_ms;
uint32_t hal_millis(void) { return now_ms; }
static uint8_t set_saves;
settings_t *settings_begin(void) { return &set; }
void settings_end(uint32_t ms) { (void)ms; set_saves++; }
static hal_bt_config_t cfg;
static bool name_default;
static char set_name[HAL_BT_NAME_MAX + 1];
static unsigned names_set;

static void fake_status(hal_bt_status_t *st)
{
	memset(st, 0, sizeof(*st));
	st->state = state;
	st->present = true;
	st->links = links;
	st->link_gen = gen;
	st->name_default = name_default;
}

static bool fake_set_name(const char *n)
{
	snprintf(set_name, sizeof(set_name), "%s", n);
	names_set++;
	name_default = false;
	return true;
}

static hal_bt_peer_t found[2];	// the last search's results
static uint8_t n_found;

static uint8_t fake_peers(uint8_t list, uint8_t first, hal_bt_peer_t *out, uint8_t max)
{
	uint8_t k = 0;
	for (uint8_t i = first; list == HAL_BT_LINKED && i < links && k < max; i++) {
		out[k++] = linked[i];
	}
	for (uint8_t i = first; list == HAL_BT_FOUND && i < n_found && k < max; i++) {
		out[k++] = found[i];
	}
	return k;
}

static void fake_config(const hal_bt_config_t *c) { cfg = *c; }
static bool fake_disconnect(const hal_bt_peer_t *p) { (void)p; disconnects++; return true; }
static bool fake_scan(bool ptt) { (void)ptt; return true; }
static bool fake_connect(const hal_bt_peer_t *p) { connected = *p; connects++; return true; }

// What the core allowed each linked device: kept in the fake's list, as the driver keeps it. told: the device was told,
// nothing too (the driver holds a new link back until then)
static bool told[4];
static bool fake_allow(const uint8_t addr[6], uint8_t uses)
{
	for (uint8_t i = 0; i < links; i++) {
		if (memcmp(linked[i].addr, addr, 6) == 0) {
			linked[i].uses = uses;
			told[i] = true;
			return true;
		}
	}
	return false;
}

#if CONFIG_BT01
static hal_bt_mic_view_t mic_seen;
static uint8_t mic_set, mic_value;
static int zone_asked = -1, pos_asked = -1, vfo_asked = -1;
static int zone_index = -1, zone_size = -1;
static char zone_name[HAL_BT_MIC_NAME + 1];
static bool zone_found;

static void fake_mic_view(const hal_bt_mic_view_t *v)
{
	mic_seen = *v;
}

static uint8_t fake_mic_setting(uint8_t *value)
{
	uint8_t what = mic_set;
	*value = mic_value;
	mic_set = HAL_BT_MIC_SET_NONE;
	return what;
}

void radio_req_zone(uint16_t index)
{
	zone_asked = index;
}

void radio_req_zone_pos(uint16_t pos)
{
	pos_asked = pos;
}

void radio_req_vfo(bool on)
{
	vfo_asked = on;
}

static void fake_mic_zone(uint8_t index, const char *name, uint8_t size)
{
	zone_index = index;
	zone_found = name != NULL;
	memset(zone_name, 0, sizeof(zone_name));
	if (name != NULL) {
		memcpy(zone_name, name, HAL_BT_MIC_NAME);
	}
	zone_size = size;
}
#endif

static uint8_t fake_lacked;
static uint8_t fake_lacks(void)
{
	return fake_lacked;
}

static const hal_bt_t fake = {
	.lacks = fake_lacks,
	.status = fake_status, .peers = fake_peers, .config = fake_config, .scan = fake_scan, .connect = fake_connect,
	.disconnect = fake_disconnect, .set_name = fake_set_name, .allow = fake_allow,
#if CONFIG_BT01
	.mic_view = fake_mic_view, .mic_setting = fake_mic_setting, .mic_zone = fake_mic_zone,
#endif
};

#define FLASH_SIZE	0x200000u
static const hal_flash_map_t map = {
	.settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
	.openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = FLASH_SIZE,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
};
static band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 480000000, true } };
const board_t board = { .name = "test", .bands = bands, .band_count = 2, .power_count = 9, .flash = &sim_flash,
			.bt = &fake };

static hal_bt_peer_t peer(uint8_t last, uint8_t kind, const char *name)
{
	hal_bt_peer_t p;
	memset(&p, 0, sizeof(p));
	static const uint8_t a[6] = { 0xA0, 0xB1, 0xC2, 0xD3, 0xE4, 0x00 };
	memcpy(p.addr, a, 6);
	p.addr[5] = last;
	p.kind = kind;
	strcpy(p.name, name);
	return p;
}

// A device links; the link the module reports carries no choices (the driver's start nothing)
static void link_up(const hal_bt_peer_t *p)
{
	linked[links] = *p;
	linked[links].uses = 0;
	linked[links++].flags = 0;
	gen++;
	bt_tick();
}

// The UI's answer, for the device the question shows now
static bool answer(uint8_t how)
{
	hal_bt_peer_t q = { 0 };
	(void)bt_pair_request(&q);
	return bt_pair_answer(q.addr, how);
}

// The user searched first and found the device: the link is the user's
static void user_link_up(const hal_bt_peer_t *p)
{
	found[0] = *p;
	n_found = 1;
	CHECK(bt_scan(false));
	link_up(p);
}

static void test_record(void)
{
	uint8_t rec[BT_PEER_REC_MAX];
	hal_bt_peer_t p = peer(1, HAL_BT_KIND_HEADSET, "Headset X"), q;
	p.uses = HAL_BT_USE_AUDIO | HAL_BT_USE_HOST;
	p.flags = BT_PEER_AUTO;
	uint8_t n = bt_peer_pack(&p, rec);
	CHECK(n == BT_PEER_REC_MIN + 9u && rec[0] == (HAL_BT_KIND_HEADSET | BT_PEER_REC_FLAGS) && rec[6] == 1);
	CHECK(rec[7] == (HAL_BT_USE_AUDIO | HAL_BT_USE_HOST | BT_PEER_AUTO));
	CHECK(bt_peer_unpack(rec, n, &q) && memcmp(&p, &q, sizeof(p)) == 0);
	CHECK(!bt_peer_unpack(rec, 6, &q));
	rec[0] = 0x7F | BT_PEER_REC_FLAGS;	// a kind from a later release reads as unknown
	CHECK(bt_peer_unpack(rec, n, &q) && q.kind == HAL_BT_KIND_OTHER);
	memset(p.name, 'x', HAL_BT_NAME_MAX);
	CHECK(bt_peer_pack(&p, rec) == BT_PEER_REC_MAX);
	// A record from before the choices: no choices byte, the name right after the address; the kind's choices
	const uint8_t old[] = { HAL_BT_KIND_PTT, 1, 2, 3, 4, 5, 6, 'F', 'o', 'b' };
	CHECK(bt_peer_unpack(old, (int)sizeof(old), &q) && q.kind == HAL_BT_KIND_PTT && strcmp(q.name, "Fob") == 0);
	CHECK(q.uses == HAL_BT_USE_PTT && q.flags == BT_PEER_AUTO);
	const uint8_t old_phone[] = { HAL_BT_KIND_PHONE, 1, 2, 3, 4, 5, 6 };
	CHECK(bt_peer_unpack(old_phone, 7, &q) && q.uses == HAL_BT_USE_PTT && q.flags == 0 && q.name[0] == '\0');
}

// Paired entries compare by address, kind and name (the choices are checked on their own)
static bool same(const hal_bt_peer_t *a, const hal_bt_peer_t *b)
{
	return memcmp(a->addr, b->addr, 6) == 0 && a->kind == b->kind && strcmp(a->name, b->name) == 0;
}

static void test_paired(void)
{
	hal_bt_peer_t out[BT_PAIRED_MAX + 1u];
	bt_tick();	// the first look: nothing linked
	CHECK(bt_paired(out, 0, BT_PAIRED_MAX) == 0);
	hal_bt_peer_t a = peer(1, HAL_BT_KIND_HEADSET, "Headset X"), b = peer(2, HAL_BT_KIND_PTT, "");
	user_link_up(&a);
	user_link_up(&b);
	CHECK(bt_paired(out, 0, BT_PAIRED_MAX) == 2 && same(&out[0], &a) && out[1].kind == HAL_BT_KIND_PTT);
	CHECK(out[0].uses == (HAL_BT_USE_AUDIO | HAL_BT_USE_PTT) && out[0].flags == BT_PEER_AUTO);
	CHECK(linked[0].uses == out[0].uses && linked[1].uses == HAL_BT_USE_PTT && !bt_pair_request(NULL));
	CHECK(bt_is_paired(a.addr) && bt_is_paired(b.addr));
	// Paged: one at a time
	CHECK(bt_paired(out, 1, 1) == 1 && out[0].addr[5] == 2 && bt_paired(out, 2, 1) == 0);
	// Linked again: no second entry; the same tick with nothing new writes nothing
	uint32_t serial = codeplug_kv_serial();
	bt_tick();
	CHECK(codeplug_kv_serial() == serial);
	links = 0;
	link_up(&a);
	CHECK(bt_paired(out, 0, BT_PAIRED_MAX) == 2);
	// A newer name and kind; an unknown kind or no name keeps what the list has
	hal_bt_peer_t a2 = peer(1, HAL_BT_KIND_CAR, "Car kit");
	links = 0;
	link_up(&a2);
	CHECK(bt_paired(out, 0, 1) == 1 && out[0].kind == HAL_BT_KIND_CAR && strcmp(out[0].name, "Car kit") == 0);
	hal_bt_peer_t a3 = peer(1, HAL_BT_KIND_OTHER, "");
	links = 0;
	link_up(&a3);
	CHECK(bt_paired(out, 0, 1) == 1 && out[0].kind == HAL_BT_KIND_CAR && strcmp(out[0].name, "Car kit") == 0);
	// Forget: off the list and its link ended; the freed slot takes the next device
	uint8_t d = disconnects;
	CHECK(ran(bt_forget(&a)) && disconnects == d + 1u && !bt_is_paired(a.addr) && bt_paired(out, 0, BT_PAIRED_MAX) == 1);
	CHECK(ran(bt_forget(&a)));	// not there: nothing to do
	hal_bt_peer_t c = peer(3, HAL_BT_KIND_PHONE, "Phone");
	links = 0;
	user_link_up(&c);
	CHECK(bt_paired(out, 0, BT_PAIRED_MAX) == 2 && out[0].addr[5] == 2 && out[1].addr[5] == 3);
	// A full list: the device paired longest ago makes room, each time the next oldest
	for (uint8_t i = 0; i < BT_PAIRED_MAX; i++) {
		hal_bt_peer_t p = peer((uint8_t)(10u + i), HAL_BT_KIND_HEADPHONES, "Phones");
		links = 0;
		user_link_up(&p);
	}
	CHECK(bt_paired(out, 0, BT_PAIRED_MAX + 1u) == BT_PAIRED_MAX);
	CHECK(!bt_is_paired(b.addr) && !bt_is_paired(c.addr) && bt_is_paired(out[0].addr));
	CHECK(out[0].addr[5] == 10u && out[BT_PAIRED_MAX - 1u].addr[5] == 10u + BT_PAIRED_MAX - 1u);
	// Forget beside another classic link: the module would end both, so the link stays, allowed nothing
	hal_bt_peer_t last = out[BT_PAIRED_MAX - 1u], prev = out[BT_PAIRED_MAX - 2u];
	link_up(&prev);
	CHECK(links == 2 && !bt_ends_alone(&last) && !bt_ends_alone(&prev));
	d = disconnects;
	CHECK(ran(bt_forget(&last)) && disconnects == d && linked[0].uses == 0 && !bt_is_paired(last.addr));
	CHECK(bt_scan(false));	// the user's search a moment ago, then a tick: the forgotten device, still linked, stays off
	CHECK(ran(bt_forget(&last)));
	bt_tick();
	CHECK(!bt_is_paired(last.addr) && linked[0].uses == 0);
	// A PTT button's link is apart from the classic ones: the classic device left alone ends by itself
	links = 0;
	link_up(&prev);
	hal_bt_peer_t btn = peer(0x30, HAL_BT_KIND_PTT, "PTT");
	user_link_up(&btn);
	CHECK(bt_ends_alone(&prev) && bt_ends_alone(&btn));
	CHECK(ran(bt_forget(&prev)) && disconnects == d + 1u && !bt_is_paired(prev.addr));
	// Forget all: every device off the list, every link ended
	CHECK(bt_paired(out, 0, BT_PAIRED_MAX) > 1u);
	// The UI's changes wait for the housekeeping task, one at a time: nothing changes until the job runs
	CHECK(bt_forget_all() && !bt_forget_all() && !bt_forget(&prev) && bt_paired(out, 0, BT_PAIRED_MAX) != 0);
	CHECK(ran(true) && disconnects == d + 2u && bt_paired(out, 0, BT_PAIRED_MAX) == 0);
	CHECK(ran(bt_forget_all()) && bt_paired(out, 0, BT_PAIRED_MAX) == 0);	// an empty list: nothing to remove
}


// Forget all with a device linked in each of the module's roles: each is refused until its disconnect is through, so
// none the module links again is asked about or given anything
static void test_forget_all_linked(void)
{
	hal_bt_peer_t q;
	links = 0;
	hal_bt_peer_t a = peer(0x50, HAL_BT_KIND_PTT, "PTT"), b = peer(0x51, HAL_BT_KIND_HEADSET, "Headset");
	hal_bt_peer_t c = peer(0x52, HAL_BT_KIND_PHONE, "Phone");
	link_up(&a);
	link_up(&b);
	link_up(&c);
	now_ms += 121000u;	// no search of the user's
	bt_tick();
	CHECK(ran(bt_forget_all()));
	links = 0;
	gen++;
	bt_tick();
	link_up(&a);
	link_up(&b);
	link_up(&c);
	CHECK(!bt_pair_request(&q) && linked[0].uses == 0 && linked[1].uses == 0 && linked[2].uses == 0);
}

// A device that links with no search or connect by the user: it gets nothing and the user is asked
static void test_ask(void)
{
	hal_bt_peer_t out[BT_PAIRED_MAX], q;
	now_ms += 121000u;	// the last search is long over
	bt_tick();
	links = 0;
	hal_bt_peer_t x = peer(0x40, HAL_BT_KIND_HEADSET, "Stranger");
	link_up(&x);
	CHECK(bt_pair_request(&q) && same(&q, &x) && !bt_is_paired(x.addr) && linked[0].uses == 0);
	// A second unasked device waits its turn; the first one leaving ends its question
	hal_bt_peer_t y = peer(0x41, HAL_BT_KIND_PHONE, "Phone 2");
	link_up(&y);
	CHECK(bt_pair_request(&q) && same(&q, &x) && linked[1].uses == 0);
	linked[0] = linked[1];
	links = 1;
	bt_tick();
	CHECK(bt_pair_request(&q) && same(&q, &y));
	// Accepted: paired with its kind's choices (a phone: PTT only, no host link, no Auto connect), allowed at once
	CHECK(ran(answer(BT_PAIR_KIND)) && !bt_pair_request(NULL) && bt_is_paired(y.addr));
	CHECK(linked[0].uses == HAL_BT_USE_PTT);
	uint8_t n = bt_paired(out, 0, BT_PAIRED_MAX);
	CHECK(n > 0 && same(&out[n - 1u], &y) && out[n - 1u].uses == HAL_BT_USE_PTT && out[n - 1u].flags == 0);
	CHECK(!ran(answer(BT_PAIR_KIND)));	// nothing asked
	// Accepted for the Computer link: that too, on the link it has, and the radio's own setting turned on
	links = 0;
	hal_bt_peer_t h = peer(0x47, HAL_BT_KIND_OTHER, "");
	bt_set_host_link(false);
	link_up(&h);
	CHECK(bt_pair_request(&q) && same(&q, &h) && linked[0].uses == 0);
	CHECK(ran(answer(BT_PAIR_HOST)) && bt_is_paired(h.addr) &&
	      linked[0].uses == (CONFIG_BT_HOSTLINK ? HAL_BT_USE_HOST : 0) && bt_host_link() == (CONFIG_BT_HOSTLINK != 0));
	CHECK(ran(bt_forget(&h)) && !bt_is_paired(h.addr) && linked[0].uses == 0);
	bt_set_host_link(false);
	// ... but not when the pairing can't be stored: the user is told it failed, and nothing is given
	links = 0;
	hal_bt_peer_t hf = peer(0x49, HAL_BT_KIND_OTHER, "");
	link_up(&hf);
	CHECK(bt_pair_request(&q) && same(&q, &hf));
	sim_flash_bad_range(0, FLASH_SIZE);
	CHECK(ran(answer(BT_PAIR_HOST)) && !bt_pair_request(NULL));
	sim_flash_bad_range(0, 0);
	CHECK(!bt_is_paired(hf.addr) && !bt_host_link() && (linked[0].uses & HAL_BT_USE_HOST) == 0);
	// A headset can't carry it: its kind's choices only
	links = 0;
	hal_bt_peer_t hs = peer(0x48, HAL_BT_KIND_HEADSET, "Headset 2");
	link_up(&hs);
	CHECK(ran(answer(BT_PAIR_HOST)) && linked[0].uses == bt_kind_uses(HAL_BT_KIND_HEADSET) && !bt_host_link());
	CHECK(ran(bt_forget(&hs)));
	// An answer for a device that left before the job ran is not given to the one asked about now
	links = 0;
	hal_bt_peer_t ga = peer(0x4A, HAL_BT_KIND_OTHER, ""), gb = peer(0x4B, HAL_BT_KIND_OTHER, "");
	link_up(&ga);
	CHECK(bt_pair_request(&q) && same(&q, &ga));
	CHECK(bt_pair_answer(ga.addr, BT_PAIR_HOST));	// posted, the job not run yet
	links = 0;
	link_up(&gb);
	CHECK(bt_pair_request(&q) && same(&q, &gb));
	storage_job_poll();
	CHECK(!bt_is_paired(gb.addr) && !bt_is_paired(ga.addr) && !bt_host_link() && linked[0].uses == 0);
	CHECK(bt_pair_request(&q) && same(&q, &gb));	// still asked
	CHECK(ran(answer(BT_PAIR_NO)));
	// Every linked device is told what it may do, nothing too: one asked about, or refused, isn't held as not yet judged
	links = 0;
	hal_bt_peer_t gq = peer(0x4D, HAL_BT_KIND_OTHER, "");
	told[0] = false;
	link_up(&gq);
	bt_tick();
	CHECK(bt_pair_request(&q) && same(&q, &gq) && told[0] && linked[0].uses == 0);
	CHECK(ran(answer(BT_PAIR_NO)));
	// Paired from a search while the question was open: the answer finds it on the list without the Computer link, so
	// the radio's own setting stays off
	links = 0;
	hal_bt_peer_t gs = peer(0x4C, HAL_BT_KIND_PHONE, "Phone 3");
	bt_set_host_link(false);
	link_up(&gs);
	CHECK(bt_pair_request(&q) && same(&q, &gs));
	(void)bt_connect(&gs);
	gen++;
	bt_tick();
	CHECK(bt_is_paired(gs.addr) && bt_pair_request(&q) && same(&q, &gs));
	CHECK(ran(answer(BT_PAIR_HOST)) && (linked[0].uses & HAL_BT_USE_HOST) == 0 && !bt_host_link());
	CHECK(ran(bt_forget(&gs)));
	// Refused, the only classic link: its link ends once. Linked again it gets nothing until the user searches, with
	// no question and no second disconnect
	links = 0;
	link_up(&x);
	uint8_t d = disconnects;
	CHECK(bt_pair_request(NULL) && ran(answer(BT_PAIR_NO)) && disconnects == d + 1u && !bt_is_paired(x.addr));
	links = 0;	// the module ended the link
	link_up(&x);
	for (uint8_t k = 0; k < 3u; k++) {
		now_ms += 1000u;
		bt_tick();
	}
	CHECK(!bt_pair_request(NULL) && disconnects == d + 1u && linked[0].uses == 0);
	links = 0;
	user_link_up(&x);	// the user searched: the same device is the user's now
	CHECK(bt_is_paired(x.addr) && linked[0].uses == (HAL_BT_USE_AUDIO | HAL_BT_USE_PTT) && disconnects == d + 1u);
	// Refused beside another classic link: the module's disconnect would end both, so it stays linked with nothing
	now_ms += 121000u;
	bt_tick();
	hal_bt_peer_t w = peer(0x42, HAL_BT_KIND_CAR, "Car 2");
	link_up(&w);
	CHECK(bt_pair_request(&q) && same(&q, &w) && ran(answer(BT_PAIR_NO)) && disconnects == d + 1u);
	for (uint8_t k = 0; k < 3u; k++) {
		now_ms += 1000u;
		bt_tick();
	}
	CHECK(disconnects == d + 1u && !bt_pair_request(NULL) && linked[1].uses == 0);
	CHECK(linked[0].uses == (HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	// A PTT button refused beside them: its own link ends; the car kit refused before is still not asked about
	hal_bt_peer_t f = peer(0x43, HAL_BT_KIND_PTT, "");
	link_up(&f);
	CHECK(bt_pair_request(&q) && same(&q, &f) && ran(answer(BT_PAIR_NO)) && disconnects == d + 2u);
	links = 2;	// the button's link ended
	gen++;
	bt_tick();
	CHECK(!bt_pair_request(NULL) && linked[1].uses == 0 && disconnects == d + 2u);
	// A data link with no address gets nothing and no question
	now_ms += 121000u;
	links = 0;
	hal_bt_peer_t anon = peer(0, HAL_BT_KIND_PHONE, "");
	memset(anon.addr, 0, 6);
	link_up(&anon);
	CHECK(!bt_pair_request(NULL) && linked[0].uses == 0);
	links = 0;
	bt_tick();
}

// The policy reads the paired list only when the links change: an idle tick reads no flash, and a device's choices
// the driver dropped with no new link stay dropped until one
static void test_idle(void)
{
	hal_bt_peer_t y = peer(0x41, HAL_BT_KIND_PHONE, "Phone 2");
	links = 0;
	link_up(&y);
	CHECK(linked[0].uses == HAL_BT_USE_PTT);
	uint32_t reads = sim_flash_reads();
	for (uint8_t k = 0; k < 5u; k++) {
		now_ms += 1000u;
		bt_tick();
	}
	CHECK(sim_flash_reads() == reads);
	linked[0].uses = 0;
	bt_tick();
	CHECK(linked[0].uses == 0);
	gen++;
	bt_tick();
	CHECK(linked[0].uses == HAL_BT_USE_PTT);
	links = 0;
	bt_tick();
}

// A data link's kind before its payloads tell it is unknown: a paired speaker mic keeps its kind and nothing is
// written; one paired while unknown takes its kind's choices once the kind is known
static void test_unknown_kind(void)
{
	hal_bt_peer_t out[BT_PAIRED_MAX];
	hal_bt_peer_t m = peer(0x50, HAL_BT_KIND_MIC, "Mic");
	links = 0;
	user_link_up(&m);
	CHECK(bt_is_paired(m.addr) && linked[0].uses == (HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	uint32_t serial = codeplug_kv_serial();
	hal_bt_peer_t m0 = peer(0x50, HAL_BT_KIND_OTHER, "");
	links = 0;
	link_up(&m0);
	CHECK(codeplug_kv_serial() == serial && linked[0].uses == (HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	CHECK(bt_paired(out, 0, BT_PAIRED_MAX) > 0 && bt_is_paired(m.addr));
	uint8_t n = bt_paired(out, 0, BT_PAIRED_MAX), i = 0;
	while (i < n && memcmp(out[i].addr, m.addr, 6) != 0) {
		i++;
	}
	CHECK(i < n && out[i].kind == HAL_BT_KIND_MIC);
	// Paired while unknown: nothing allowed; the payloads tell a speaker mic (no new link): its choices added
	hal_bt_peer_t u = peer(0x51, HAL_BT_KIND_OTHER, "");
	links = 0;
	user_link_up(&u);
	CHECK(bt_is_paired(u.addr) && linked[0].uses == 0);
	linked[0].kind = HAL_BT_KIND_MIC;
	bt_tick();
	CHECK(linked[0].uses == (HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	n = bt_paired(out, 0, BT_PAIRED_MAX);
	i = 0;
	while (i < n && memcmp(out[i].addr, u.addr, 6) != 0) {
		i++;
	}
	CHECK(i < n && out[i].kind == HAL_BT_KIND_MIC && out[i].flags == BT_PEER_AUTO);
	CHECK(bt_kind_can(HAL_BT_KIND_OTHER) == (HAL_BT_USE_PTT | HAL_BT_USE_HOST));	// never audio
	now_ms += 121000u;
	links = 0;
	bt_tick();
}

// The user's choices for a paired device: stored, and in effect at once while it is linked
static void test_uses(void)
{
	hal_bt_peer_t out[BT_PAIRED_MAX];
	hal_bt_peer_t y = peer(0x41, HAL_BT_KIND_PHONE, "Phone 2");
	links = 0;
	link_up(&y);
	CHECK(linked[0].uses == HAL_BT_USE_PTT);	// paired: its choices, no question
	CHECK(ran(bt_set_uses(y.addr, HAL_BT_USE_PTT | HAL_BT_USE_HOST, BT_PEER_AUTO)) && linked[0].uses == (HAL_BT_USE_PTT | HAL_BT_USE_HOST));
	uint8_t n = bt_paired(out, 0, BT_PAIRED_MAX), i = 0;
	while (i < n && !same(&out[i], &y)) {
		i++;
	}
	CHECK(i < n && out[i].uses == (HAL_BT_USE_PTT | HAL_BT_USE_HOST) && out[i].flags == BT_PEER_AUTO);
	hal_bt_peer_t z = peer(0x99, HAL_BT_KIND_HEADSET, "Nobody");
	CHECK(!ran(bt_set_uses(z.addr, HAL_BT_USE_ALL, 0)));	// not paired
	links = 0;
	bt_tick();
}

// The module coming on links the paired devices with Auto connect, one at a time, not those linked already
static void test_auto(void)
{
	hal_bt_peer_t out[BT_PAIRED_MAX];
	uint8_t n = bt_paired(out, 0, BT_PAIRED_MAX), want = 0;
	for (uint8_t i = 0; i < n; i++) {
		// a speaker mic is paged twice: the module's own reconnect may bring back only its audio link
		uint8_t k = out[i].kind == HAL_BT_KIND_MIC ? 2u : 1u;
		want = (uint8_t)(want + ((out[i].flags & BT_PEER_AUTO) != 0u ? k : 0u));
	}
	CHECK(want >= 2u);
	state = HAL_BT_OFF;
	links = 0;
	bt_tick();
	state = HAL_BT_ON;
	uint8_t c = connects;
	bt_tick();
	CHECK(connects == c + 1u && (connected.flags & BT_PEER_AUTO) != 0u);
	linked[0] = connected;	// it linked: skipped when its turn would come again
	links = 1;
	bt_tick();
	CHECK(connects == c + 1u);	// the next waits for the page to end
	for (uint8_t k = 0; k < BT_PAIRED_MAX + 2u; k++) {
		now_ms += 6000u;
		bt_tick();
	}
	CHECK(connects == c + want);
	now_ms += 6000u;
	bt_tick();
	CHECK(connects == c + want);	// once per time the module comes on
	links = 0;
	bt_tick();
}

// The module's own reconnect brought back only a speaker mic's audio link: ended (no other device on it) and
// connected again, once
static void test_auto_mic(void)
{
	hal_bt_peer_t m = peer(0x50, HAL_BT_KIND_MIC, "Mic");
	CHECK(bt_is_paired(m.addr));
	state = HAL_BT_OFF;
	links = 0;
	bt_tick();
	state = HAL_BT_ON;
	linked[0] = m;
	linked[0].kind = HAL_BT_KIND_OTHER;
	links = 1;
	uint8_t d = disconnects, mic_conn = 0;
	for (uint8_t k = 0; k < 2u * BT_PAIRED_MAX + 6u; k++) {
		uint8_t c = connects;
		bt_tick();
		if (disconnects != d) {
			links = 0;	// every classic link ended
		}
		if (connects != c && memcmp(connected.addr, m.addr, 6) == 0) {
			mic_conn++;
			linked[0] = m;	// linked whole: its data link tells a speaker mic
			links = 1;
		}
		now_ms += 6000u;
	}
	CHECK(disconnects == d + 1u && mic_conn == 1u);
	// Another device on the classic side: the mic's audio-only link stays (ending it would end that one too)
	state = HAL_BT_OFF;
	links = 0;
	bt_tick();
	state = HAL_BT_ON;
	linked[0] = m;
	linked[0].kind = HAL_BT_KIND_OTHER;
	linked[1] = peer(0x60, HAL_BT_KIND_HEADSET, "Set");
	links = 2;
	d = disconnects;
	for (uint8_t k = 0; k < 2u * BT_PAIRED_MAX + 6u; k++) {
		bt_tick();
		now_ms += 6000u;
	}
	CHECK(disconnects == d);
	links = 0;
	bt_tick();
}

static void test_apply(void)
{
	set.bt_off = 0;
	set.bt_flags = 0;
	bt_apply();
	CHECK(cfg.on && !cfg.ptt_toggle && !cfg.local_speaker && !cfg.host_link);
	CHECK(cfg.mic_gain == HAL_BT_GAIN_DEFAULT && cfg.spk_gain == HAL_BT_GAIN_DEFAULT);	// a record from before
	set.bt_flags = (uint8_t)(bt_flag_set_level(bt_flag_set_level(BT_FLAG_PTT_TOGGLE, BT_FLAG_MIC_SHIFT, 0),
						   BT_FLAG_SPK_SHIFT, 4) | BT_FLAG_LOCAL_SPK);
	set.bt_off = 1;
	bt_apply();
	CHECK(!cfg.on && cfg.ptt_toggle && cfg.local_speaker && cfg.mic_gain == 0 && cfg.spk_gain == 4);
	for (uint8_t l = 0; l < HAL_BT_GAIN_LEVELS; l++) {
		CHECK(bt_flag_level(bt_flag_set_level(0xFF, BT_FLAG_SPK_SHIFT, l), BT_FLAG_SPK_SHIFT) == l);
	}
	CHECK(bt_flag_level(0x07, BT_FLAG_MIC_SHIFT) == HAL_BT_GAIN_DEFAULT);	// out of range
	hal_bt_peer_t p;
	CHECK(cfg.has_paired == (bt_paired(&p, 0, 1) != 0));
	bt_set_host_link(true);
	CHECK(bt_host_link() == (CONFIG_BT_HOSTLINK != 0) && cfg.host_link == (CONFIG_BT_HOSTLINK != 0));
	// Stored, beside the other bits of its byte: a start (the settings applied again) has the link as the user left it
	set.sound_flags = SETTINGS_KNOB_LOCK | SETTINGS_TONES_OFF_MASK;
	CHECK(!bt_host_link());
	uint8_t n = set_saves;
	bt_set_host_link(true);
	CHECK(set_saves == (uint8_t)(n + 1u));
	CHECK(set.sound_flags == (SETTINGS_KNOB_LOCK | SETTINGS_TONES_OFF_MASK | SETTINGS_BT_HOST_LINK));
	cfg.host_link = false;
	bt_apply();
	CHECK(cfg.host_link == (CONFIG_BT_HOSTLINK != 0));
	bt_set_host_link(false);
	CHECK(!bt_host_link() && !cfg.host_link);
	CHECK(set.sound_flags == (SETTINGS_KNOB_LOCK | SETTINGS_TONES_OFF_MASK));
	set.sound_flags = 0;
}

// What the module can't do: the menu dims those rows
static void test_lacks(void)
{
	CHECK(!bt_lacks(HAL_BT_CAP_NAME) && !bt_lacks(HAL_BT_CAP_LE) && !bt_lacks(0));
	fake_lacked = HAL_BT_CAP_LE | HAL_BT_CAP_NAME;
	CHECK(bt_lacks(HAL_BT_CAP_NAME) && bt_lacks(HAL_BT_CAP_LE) && !bt_lacks(HAL_BT_CAP_PIN) && !bt_lacks(0));
	fake_lacked = 0;
}

// A module with the name it came with is named once after the radio (no callsign here: the firmware's name)
static void test_name(void)
{
	name_default = true;
	bt_tick();
	CHECK(names_set == 1u && strcmp(set_name, "RadioFoundry") == 0);
	name_default = true;	// the user named it so later: not again at this start
	bt_tick();
	CHECK(names_set == 1u);
}

#if CONFIG_BT01
// A speaker microphone's screen: the radio's brightness as its backlight level and back, its zone select
static void test_mic_view(void)
{
	static radio_view_t v;
	memset(&v, 0, sizeof(v));
	v.zone_index = 0;
	v.zone_pos = 2;
	v.zone_size = 7;
	strcpy(v.zone_name, "SAE");
	strcpy(v.ch.name, "Ch 3");
	CHECK(bt_mic_view(&v, 100) == 0);
	CHECK(mic_seen.backlight == 4 && mic_seen.pos == 3 && mic_seen.zone_size == 7 && mic_seen.zones >= 1);
	CHECK(memcmp(mic_seen.zone_name, "SAE\0", 4) == 0 && memcmp(mic_seen.name, "Ch 3\0", 5) == 0);
	strcpy(v.zone_name, "Sixteen chars ok");	// a full name: no terminator
	CHECK(bt_mic_view(&v, 50) == 0 && memcmp(mic_seen.zone_name, "Sixteen chars ok", 16) == 0);
	v.ch.rx_hz = 461462500;
	CHECK(bt_mic_view(&v, 50) == 0 && mic_seen.rx_10hz == 46146250);
	CHECK(bt_mic_view(&v, 10) == 0 && mic_seen.backlight == 0);
	CHECK(bt_mic_view(&v, 50) == 0 && mic_seen.backlight == 2);
	mic_set = HAL_BT_MIC_SET_BACKLIGHT;	// the microphone's menu set level 3
	mic_value = 3;
	CHECK(bt_mic_view(&v, 50) == 80 && mic_seen.backlight == 3);
	mic_set = HAL_BT_MIC_SET_BACKLIGHT;	// out of range: ignored
	mic_value = 9;
	CHECK(bt_mic_view(&v, 50) == 0);
	mic_set = HAL_BT_MIC_SET_ZONE;		// a zone the codeplug doesn't have: ignored
	mic_value = 200;
	CHECK(bt_mic_view(&v, 50) == 0 && zone_asked < 0);
	mic_set = HAL_BT_MIC_SET_ZONE;
	mic_value = 0;
	CHECK(bt_mic_view(&v, 50) == 0 && zone_asked == 0);
	mic_set = HAL_BT_MIC_SET_CHANNEL;	// channel up or down: a place in the zone
	mic_value = 9;				// past the zone: ignored
	CHECK(bt_mic_view(&v, 50) == 0 && pos_asked < 0);
	mic_set = HAL_BT_MIC_SET_CHANNEL;
	mic_value = 4;
	CHECK(bt_mic_view(&v, 50) == 0 && pos_asked == 4 && vfo_asked < 0);
	// the zone list asks about any zone: the core answers with its name and size
	mic_set = HAL_BT_MIC_ASK_ZONE;
	mic_value = 0;
	CHECK(bt_mic_view(&v, 50) == 0 && zone_index == 0 && zone_found && zone_name[0] != '\0' && zone_size >= 1);
	mic_set = HAL_BT_MIC_ASK_ZONE;
	mic_value = 200;
	CHECK(bt_mic_view(&v, 50) == 0 && zone_index == 200 && !zone_found && zone_size == 0);
	v.vfo = true;
	CHECK(bt_mic_view(&v, 50) == 0 && mic_seen.pos == 0);
	mic_set = HAL_BT_MIC_SET_CHANNEL;	// from the VFO: back to the zone first
	mic_value = 1;
	CHECK(bt_mic_view(&v, 50) == 0 && vfo_asked == 0 && pos_asked == 1);
#if CONFIG_DMR
	// Our own call shows the talk target at once: the call record is still empty when keying starts
	v.state = RS_TX;
	v.dmr.own_id = 3101276;
	v.dmr.target_id = 201;
	v.dmr.target_private = false;
	memset(&v.dmr.call, 0, sizeof v.dmr.call);
	CHECK(bt_mic_view(&v, 50) == 0 && mic_seen.call == HAL_BT_MIC_TX && mic_seen.dst == 201 && mic_seen.group &&
	      mic_seen.src == 3101276);
	v.dmr.target_id = 3100001;
	v.dmr.target_private = true;
	CHECK(bt_mic_view(&v, 50) == 0 && mic_seen.dst == 3100001 && !mic_seen.group);
#endif
}
#endif

// Only the device the user asked for pairs by itself: a search's result (one per search) or the device connected to.
// Anyone else nearby who links meanwhile is asked about
static void test_user_pick(void)
{
	hal_bt_peer_t q;
	now_ms += 121000u;
	bt_tick();
	links = 0;
	hal_bt_peer_t mine = peer(0x70, HAL_BT_KIND_HEADSET, "Mine"), other = peer(0x71, HAL_BT_KIND_PHONE, "Other");
	found[0] = mine;
	n_found = 1;
	CHECK(bt_scan(false));
	link_up(&other);
	CHECK(!bt_is_paired(other.addr) && linked[0].uses == 0 && bt_pair_request(&q) && same(&q, &other));
	CHECK(ran(answer(BT_PAIR_NO)));
	links = 0;
	link_up(&mine);
	CHECK(bt_is_paired(mine.addr) && linked[0].uses == (HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	hal_bt_peer_t late = peer(0x72, HAL_BT_KIND_HEADSET, "Late");
	found[1] = late;
	n_found = 2;
	link_up(&late);
	CHECK(!bt_is_paired(late.addr) && linked[1].uses == 0 && bt_pair_request(&q) && same(&q, &late));
	CHECK(ran(answer(BT_PAIR_NO)));
	// Connect: that device only
	links = 0;
	n_found = 0;
	hal_bt_peer_t target = peer(0x73, HAL_BT_KIND_HEADSET, "Target"), near = peer(0x74, HAL_BT_KIND_PHONE, "Near");
	CHECK(bt_connect(&target));
	link_up(&near);
	CHECK(!bt_is_paired(near.addr) && linked[0].uses == 0 && bt_pair_request(&q) && same(&q, &near));
	CHECK(ran(answer(BT_PAIR_NO)));
	links = 0;
	link_up(&target);
	CHECK(bt_is_paired(target.addr) && linked[0].uses == (HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	// Connect to a PTT button: the module links the button it finds, which may be another one
	links = 0;
	hal_bt_peer_t named = peer(0x75, HAL_BT_KIND_PTT, "PTT-1"), button = peer(0x76, HAL_BT_KIND_PTT, "PTT-2");
	CHECK(bt_connect(&named));
	link_up(&button);
	CHECK(bt_is_paired(button.addr) && linked[0].uses != 0u);
}

int main(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	codeplug_init();
	test_record();
	test_paired();
	test_ask();
	test_idle();
	test_unknown_kind();
	test_uses();
	test_auto();
	test_auto_mic();
	test_apply();
	test_lacks();
	test_name();
	test_user_pick();
#if CONFIG_BT01
	test_mic_view();
	test_forget_all_linked();	// last: it leaves every device refused
#endif
	if (failures) {
		printf("# btServiceTest FAILED (%d)\n", failures);
		return 1;
	}
	printf("# btServiceTest PASSED\n");
	return 0;
}
