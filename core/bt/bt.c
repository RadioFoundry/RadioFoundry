// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Bluetooth (see bt.h)
#include "config.h"
#if CONFIG_BT
#include <string.h>
#include "bt/bt.h"
#include "board.h"
#include "hal_time.h"
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_kv.h"
#include "settings/settings.h"
#include "storage/storage.h"
#if CONFIG_BT01
#include "ui/fmt.h"
#if CONFIG_POSITION
#include "position/position.h"
#endif
#endif

static volatile bool host_link;
static uint8_t seen_gen;
static uint16_t seen_sig;	// the linked devices at the last policy run (linked_sig)
static bool seen_any;
static volatile bool redo;		// something the policy goes by changed: run it at the next tick
static bool named;		// the module's own name replaced at this start
static bool was_on;		// the module was on at the last tick
static volatile uint32_t user_ms;	// the user's last search or connect: a link soon after is the user's (BT_USER_MS)
static volatile bool user_recent;
static uint8_t user_addr[6];		// the device the user connected to; all zero: a search
static volatile bool user_ptt;		// the search was for a PTT button (the module links the one it finds)
static volatile bool forgive;		// the user searched or connected: the refused devices may be asked about again
static hal_bt_peer_t asking;	// a device that linked unasked, waiting for the user's answer (ask)
static bool ask;
// The devices the user refused or forgot last: each gets nothing until the next search or start. Two: one may stay
// linked beside another (refuse), then a second is refused
#define BT_REFUSED_MAX	2u
static uint8_t refused[BT_REFUSED_MAX][6];
static uint8_t refused_next;
static uint8_t auto_next;	// the paired list's next entry to connect by itself (BT_AUTO_DONE: done)
static uint32_t auto_ms;	// when the last of those connects went out
static uint8_t auto_redo = 0xFFu;	// the entry whose audio-only link was ended to link it whole, 0xFF none
static uint8_t auto_again = 0xFFu;	// the microphone looked at once more after its connect, 0xFF none

#define BT_USER_MS	120000u	// a search, then pairing on the other device, takes this long at most
#define BT_AUTO_GAP_MS	6000u	// a connect pages for about 5 s: the next waits for it
#define BT_AUTO_DONE	0xFFu

#define KEY_LAST	((uint16_t)(CODEPLUG_KEY_BT_PEER + BT_PAIRED_MAX - 1u))

uint8_t bt_peer_pack(const hal_bt_peer_t *p, uint8_t *rec)
{
	size_t n = strnlen(p->name, HAL_BT_NAME_MAX);
	rec[0] = (uint8_t)(p->kind | BT_PEER_REC_FLAGS);
	memcpy(rec + 1, p->addr, 6);
	rec[7] = (uint8_t)((p->uses & HAL_BT_USE_ALL) | (p->flags & BT_PEER_AUTO));
	memcpy(rec + BT_PEER_REC_MIN, p->name, n);
	return (uint8_t)(BT_PEER_REC_MIN + n);
}

bool bt_peer_unpack(const uint8_t *rec, int n, hal_bt_peer_t *p)
{
	if (n < 7) {
		return false;
	}
	memset(p, 0, sizeof(*p));
	uint8_t kind = rec[0] & (uint8_t)~BT_PEER_REC_FLAGS;
	p->kind = kind < HAL_BT_KIND_COUNT ? kind : HAL_BT_KIND_OTHER;	// a kind added later reads as unknown
	memcpy(p->addr, rec + 1, 6);
	size_t at = 7u;
	if ((rec[0] & BT_PEER_REC_FLAGS) != 0u && n >= (int)BT_PEER_REC_MIN) {
		p->uses = rec[7] & HAL_BT_USE_ALL;
		p->flags = rec[7] & BT_PEER_AUTO;
		at = BT_PEER_REC_MIN;
	} else {
		p->uses = bt_kind_uses(p->kind);	// a record from before the choices: the kind's
		p->flags = bt_kind_flags(p->kind);
	}
	size_t k = (size_t)n - at;
	if (k > HAL_BT_NAME_MAX) {
		k = HAL_BT_NAME_MAX;
	}
	memcpy(p->name, rec + at, k);
	return true;
}

bool bt_present(void)
{
	hal_bt_status_t st;
	bt_status(&st);
	return st.present;
}

bool bt_serial_only(void)
{
	return board.bt != NULL && board.bt->serial_only;
}

bool bt_lacks(uint8_t cap)
{
	return board.bt != NULL && board.bt->lacks != NULL && (board.bt->lacks() & cap) != 0u;
}

void bt_status(hal_bt_status_t *st)
{
	if (board.bt == NULL) {
		memset(st, 0, sizeof(*st));
		return;
	}
	board.bt->status(st);
}

uint8_t bt_found(hal_bt_peer_t *out, uint8_t first, uint8_t max)
{
	return board.bt != NULL ? board.bt->peers(HAL_BT_FOUND, first, out, max) : 0;
}

uint8_t bt_linked(hal_bt_peer_t *out, uint8_t first, uint8_t max)
{
	return board.bt != NULL ? board.bt->peers(HAL_BT_LINKED, first, out, max) : 0;
}

// The paired list's entries from the first-th on, oldest first. Each entry is its own key (a slot): a device is added
// to a free slot and forgotten by removing its key, one small write each, with no list held in RAM
static uint8_t paired_walk(hal_bt_peer_t *out, uint8_t first, uint8_t max, const uint8_t *addr, uint16_t *key_of)
{
	codeplug_kv_cursor_t c;
	uint8_t rec[BT_PEER_REC_MAX];
	hal_bt_peer_t p;
	uint16_t key;
	int n;
	uint8_t i = 0, k = 0;
	codeplug_kv_begin(&c, CODEPLUG_KEY_BT_PEER, KEY_LAST);
	while ((n = codeplug_kv_next(&c, &key, rec, sizeof(rec))) >= 0) {
		if (!bt_peer_unpack(rec, n > (int)sizeof(rec) ? (int)sizeof(rec) : n, &p)) {
			continue;
		}
		if (addr != NULL) {
			if (memcmp(p.addr, addr, 6) == 0) {
				*key_of = key;
				if (out != NULL) {
					*out = p;
				}
				return 1;
			}
			continue;
		}
		if (i++ >= first && k < max) {
			out[k++] = p;
		}
	}
	return addr != NULL ? 0 : k;
}

uint8_t bt_paired(hal_bt_peer_t *out, uint8_t first, uint8_t max)
{
	return paired_walk(out, first, max, NULL, NULL);
}

bool bt_is_paired(const uint8_t addr[6])
{
	uint16_t key;
	return paired_walk(NULL, 0, 0, addr, &key) != 0;
}

// A device on the paired list, its choices into *uses. One already there keeps its slot and its choices, and takes a
// newer name and a known kind (one paired while unknown adds that kind's choices); written only when either changed.
// A new one (add) takes p's choices in a free slot, else the first slot's. False: not on the list
static bool remember(const hal_bt_peer_t *p, bool add, uint8_t *uses)
{
	uint8_t rec[BT_PEER_REC_MAX];
	hal_bt_peer_t old;
	uint16_t key;
	if (paired_walk(&old, 0, 1, p->addr, &key) != 0) {
		bool kind = p->kind != HAL_BT_KIND_OTHER && p->kind != old.kind;
		bool name = p->name[0] != '\0' && strncmp(p->name, old.name, HAL_BT_NAME_MAX) != 0;
		if (kind && old.kind == HAL_BT_KIND_OTHER) {
			old.uses |= bt_kind_uses(p->kind);
			old.flags |= bt_kind_flags(p->kind);
		}
		if (kind) {
			old.kind = p->kind;
		}
		if (name) {
			memcpy(old.name, p->name, sizeof(old.name));
		}
		*uses = old.uses;
		if (kind || name) {
			(void)codeplug_kv_set(key, rec, bt_peer_pack(&old, rec));	// failed: the next link tries again
		}
		return true;
	}
	if (!add) {
		return false;
	}
	// The first key not in use; the area keeps its entries in the order they were added, so with none free the
	// first entry walked is the device paired longest ago
	uint32_t used = 0;
	uint16_t oldest = 0;
	codeplug_kv_cursor_t c;
	codeplug_kv_begin(&c, CODEPLUG_KEY_BT_PEER, KEY_LAST);
	while (codeplug_kv_next(&c, &key, NULL, 0) >= 0) {
		if (used == 0u) {
			oldest = key;
		}
		used |= 1u << (key - CODEPLUG_KEY_BT_PEER);
	}
	key = CODEPLUG_KEY_BT_PEER;
	while (key < KEY_LAST && (used & (1u << (key - CODEPLUG_KEY_BT_PEER))) != 0u) {
		key++;
	}
	uint8_t n = bt_peer_pack(p, rec);
	bool ok;
	if ((used & (1u << (key - CODEPLUG_KEY_BT_PEER))) == 0u) {
		ok = codeplug_kv_set(key, rec, n);
	} else {
		// Full: the oldest makes room, its key removed and added again so the new device goes last
		codeplug_kv_op_t ops[2] = { { oldest, CODEPLUG_KV_REMOVE, NULL }, { oldest, n, rec } };
		ok = codeplug_kv_write(ops, 2);
	}
	if (ok) {
		*uses = p->uses;
	}
	return ok;
}

// What the user searched for or connected: p the device, NULL a search
static void user_asked(const hal_bt_peer_t *p, bool ptt_button)
{
	if (p != NULL) {
		memcpy(user_addr, p->addr, 6);
	} else {
		memset(user_addr, 0, 6);
	}
	user_ptt = ptt_button;
	user_ms = hal_millis();
	user_recent = true;
	forgive = true;	// the user pairs again: a device refused before may be the one
	redo = true;	// a device linked now is the user's
}

bool bt_scan(bool ptt_button)
{
	user_asked(NULL, ptt_button);
	return board.bt != NULL && board.bt->scan(ptt_button);
}

bool bt_connect(const hal_bt_peer_t *p)
{
	user_asked(p, p->kind == HAL_BT_KIND_PTT);	// the module links the button it finds
	return board.bt != NULL && board.bt->connect(p);
}

static bool set_uses(const uint8_t addr[6], uint8_t uses, uint8_t flags)
{
	uint8_t rec[BT_PEER_REC_MAX];
	hal_bt_peer_t p;
	uint16_t key;
	if (paired_walk(&p, 0, 1, addr, &key) == 0) {
		return false;
	}
	p.uses = uses & HAL_BT_USE_ALL;
	p.flags = flags & BT_PEER_AUTO;
	if (!codeplug_kv_set(key, rec, bt_peer_pack(&p, rec))) {
		return false;
	}
	if (board.bt != NULL && board.bt->allow != NULL) {
		(void)board.bt->allow(addr, p.uses);	// in effect at once if it is linked
	}
	return true;
}

// The module ends every classic link at once (the Low Energy one on its own): true when no other device shares the
// link side of r, so ending r's link ends only r's
bool bt_ends_alone(const hal_bt_peer_t *r)
{
	hal_bt_peer_t p;
	bool le = r->kind == HAL_BT_KIND_PTT;
	if (board.bt == NULL) {
		return true;
	}
	for (uint8_t i = 0; board.bt->peers(HAL_BT_LINKED, i, &p, 1) != 0; i++) {
		if (memcmp(p.addr, r->addr, 6) != 0 && (p.kind == HAL_BT_KIND_PTT) == le) {
			return false;
		}
	}
	return true;
}

// Ends r's link only when that ends no other device's; otherwise r stays linked, allowed nothing
static bool end_alone(const hal_bt_peer_t *r)
{
	if (board.bt != NULL && board.bt->allow != NULL) {
		(void)board.bt->allow(r->addr, 0);
	}
	return !bt_ends_alone(r) || bt_disconnect(r);
}

bool bt_pair_request(hal_bt_peer_t *p)
{
	if (ask && p != NULL) {
		*p = asking;
	}
	return ask;
}

// A device refused or forgotten: nothing for it until the next search or start, even while it stays linked (beside
// another device, or its disconnect not yet through)
static void forgive_now(void)
{
	if (forgive) {
		forgive = false;
		memset(refused, 0, sizeof(refused));
		refused_next = 0;
	}
}

static void refuse(const uint8_t addr[6])
{
	forgive_now();	// a search before this answer forgives only the devices refused before it
	memcpy(refused[refused_next], addr, 6);
	refused_next = (uint8_t)((refused_next + 1u) % BT_REFUSED_MAX);
}

static bool pair_answer(bool accept)
{
	if (!ask) {
		return false;
	}
	ask = false;
	redo = true;	// the next device waiting may be asked now
	if (!accept) {
		refuse(asking.addr);
		return end_alone(&asking);
	}
	hal_bt_peer_t p = asking;
	uint8_t uses = 0;
	p.uses = bt_kind_uses(p.kind);
	p.flags = bt_kind_flags(p.kind);
	bool ok = remember(&p, true, &uses);
	if (board.bt->allow != NULL) {
		(void)board.bt->allow(p.addr, ok ? uses : p.uses);
	}
	return ok;
}

bool bt_disconnect(const hal_bt_peer_t *p)
{
	return board.bt != NULL && board.bt->disconnect(p);
}

static bool forget(const hal_bt_peer_t *p)
{
	uint16_t key;
	refuse(p->addr);
	(void)end_alone(p);	// a module that is off or gone: the list changes anyway
	redo = true;
	return paired_walk(NULL, 0, 0, p->addr, &key) == 0 || codeplug_kv_remove(key);
}

static bool forget_all(void)
{
	hal_bt_peer_t p;
	uint16_t key;
	bool ok = true;
	for (uint8_t i = 0; board.bt->peers(HAL_BT_LINKED, i, &p, 1) != 0; i++) {
		refuse(p.addr);	// until each disconnect is through
	}
	(void)bt_disconnect(NULL);
	redo = true;
	while (ok && paired_walk(&p, 0, 1, NULL, NULL) != 0 && paired_walk(NULL, 0, 0, p.addr, &key) != 0) {
		ok = codeplug_kv_remove(key);
	}
	return ok;
}

// --- The UI's changes to the paired list: a storage job on the housekeeping task, as bt_tick, so the UI never waits for
// the flash and this file's state has one writer. One at a time: false while the last still waits ---
enum { REQ_USES, REQ_ACCEPT, REQ_REFUSE, REQ_FORGET, REQ_FORGET_ALL };
static struct {
	uint8_t op, uses, flags;
	hal_bt_peer_t p;
} req;

static void req_job(void *ctx)
{
	(void)ctx;
	switch (req.op) {
	case REQ_USES: (void)set_uses(req.p.addr, req.uses, req.flags); break;
	case REQ_ACCEPT: (void)pair_answer(true); break;
	case REQ_REFUSE: (void)pair_answer(false); break;
	case REQ_FORGET: (void)forget(&req.p); break;
	default: (void)forget_all(); break;
	}
}

static bool post(uint8_t op, const hal_bt_peer_t *p, uint8_t uses, uint8_t flags)
{
	if (storage_job_busy()) {
		return false;
	}
	req.op = op;
	req.uses = uses;
	req.flags = flags;
	if (p != NULL) {
		req.p = *p;
	}
	return storage_job_post(req_job, NULL);
}

bool bt_set_uses(const uint8_t addr[6], uint8_t uses, uint8_t flags)
{
	hal_bt_peer_t p;
	uint16_t key;
	return paired_walk(&p, 0, 1, addr, &key) != 0 && post(REQ_USES, &p, uses, flags);
}

bool bt_pair_answer(bool accept)
{
	return ask && post(accept ? REQ_ACCEPT : REQ_REFUSE, NULL, 0, 0);
}

bool bt_forget(const hal_bt_peer_t *p)
{
	return post(REQ_FORGET, p, 0, 0);
}

bool bt_forget_all(void)
{
	return post(REQ_FORGET_ALL, NULL, 0, 0);
}

bool bt_set_name(const char *name)
{
	return board.bt != NULL && board.bt->set_name(name);
}

bool bt_set_pin(const char *pin)
{
	return board.bt != NULL && board.bt->set_pin(pin);
}

void bt_apply(void)
{
	if (board.bt == NULL) {
		return;
	}
	uint8_t f = SETTINGS_FIELD(bt_flags);
	hal_bt_peer_t p;
	hal_bt_config_t c = {
		.on = (SETTINGS_FIELD(bt_off) & SETTINGS_BT_OFF) == 0,
		.mic_power = CONFIG_BT01 && SETTINGS_BT_MIC_POWER_ON(SETTINGS_FIELD(bt_off)),
		.ptt_toggle = (f & BT_FLAG_PTT_TOGGLE) != 0,
		.local_speaker = (f & BT_FLAG_LOCAL_SPK) != 0,
		.host_link = CONFIG_BT_HOSTLINK && host_link,
		.mic_gain = bt_flag_level(f, BT_FLAG_MIC_SHIFT),
		.spk_gain = bt_flag_level(f, BT_FLAG_SPK_SHIFT),
		.has_paired = bt_paired(&p, 0, 1) != 0,
	};
	board.bt->config(&c);
}

bool bt_host_link(void)
{
	return CONFIG_BT_HOSTLINK && host_link;
}

void bt_set_host_link(bool on)
{
	host_link = on;
	bt_apply();
}

static bool is_refused(const uint8_t addr[6])
{
	for (uint8_t i = 0; i < BT_REFUSED_MAX; i++) {
		if (memcmp(refused[i], addr, 6) == 0) {
			return true;
		}
	}
	return false;
}

// A linked device is the one the user just asked for: the device connected to, a PTT button after a button search or
// connect, else one of the search's results. Anyone else nearby who links meanwhile is asked about
static bool user_pick(const hal_bt_peer_t *p)
{
	static const uint8_t zero[6];
	static hal_bt_peer_t f;		// static: the policy's task is the only caller
	if (user_ptt) {
		return p->kind == HAL_BT_KIND_PTT;
	}
	if (memcmp(user_addr, zero, 6) != 0) {
		return memcmp(p->addr, user_addr, 6) == 0;
	}
	for (uint8_t i = 0; board.bt->peers(HAL_BT_FOUND, i, &f, 1) != 0; i++) {
		if (memcmp(f.addr, p->addr, 6) == 0) {
			return true;
		}
	}
	return false;
}

// Each linked device gets what the user allowed it: a paired one its choices, the one the user just searched for or
// connected the kind's (one device per search or connect), a refused one and any other nothing (any other: the user
// is asked, ask)
static void policy(void)
{
	static const uint8_t zero[6];
	hal_bt_peer_t p;
	bool still_asking = false;
	for (uint8_t i = 0; ask && !still_asking && board.bt->peers(HAL_BT_LINKED, i, &p, 1) != 0; i++) {
		still_asking = memcmp(p.addr, asking.addr, 6) == 0;
	}
	ask = still_asking;	// it went away before the user answered: the next one may be asked now
	for (uint8_t i = 0; board.bt->peers(HAL_BT_LINKED, i, &p, 1) != 0; i++) {
		if (memcmp(p.addr, zero, 6) == 0) {
			continue;	// a data link with no address: nothing to go by, so it gets nothing
		}
		uint8_t uses = 0, now_uses = p.uses;
		if (!is_refused(p.addr)) {
			p.uses = bt_kind_uses(p.kind);	// taken only by a device new to the list
			p.flags = bt_kind_flags(p.kind);
			bool known = remember(&p, false, &uses);
			bool mine = !known && user_recent && user_pick(&p);
			if (mine && remember(&p, true, &uses)) {
				user_recent = false;	// the device the user asked for: the next one is asked about
			} else if (!known && !mine && !ask) {
				asking = p;
				ask = true;
			}
		}
		if (now_uses != uses && board.bt->allow != NULL) {
			(void)board.bt->allow(p.addr, uses);
		}
	}
}

// The linked devices by address and kind: a data link that ends or whose kind its payloads tell changes no link_gen
static uint16_t linked_sig(void)
{
	hal_bt_peer_t p;
	uint16_t h = 0;
	for (uint8_t i = 0; board.bt->peers(HAL_BT_LINKED, i, &p, 1) != 0; i++) {
		h = (uint16_t)(h * 31u + p.kind + 1u);
		for (uint8_t k = 0; k < 6u; k++) {
			h = (uint16_t)(h * 31u + p.addr[k]);
		}
	}
	return h;
}

// One paired device with Auto connect that isn't linked, then the next after BT_AUTO_GAP_MS
static void auto_step(void)
{
	if (auto_next == BT_AUTO_DONE || hal_millis() - auto_ms < BT_AUTO_GAP_MS) {
		return;
	}
	hal_bt_peer_t p, l;
	while (paired_walk(&p, auto_next, 1, NULL, NULL) != 0) {
		uint8_t at = auto_next++;
		if ((p.flags & BT_PEER_AUTO) == 0u) {
			continue;
		}
		// A speaker microphone is linked once its data link is: the module's own reconnect brings back only its
		// audio, and won't page a device it holds. Ending that link (if no other device's) lets it link whole
		bool mic = p.kind == HAL_BT_KIND_MIC, linked = false, held = false;
		for (uint8_t i = 0; !linked && board.bt->peers(HAL_BT_LINKED, i, &l, 1) != 0; i++) {
			bool same = memcmp(l.addr, p.addr, 6) == 0;
			held |= same;
			linked = (same && (!mic || l.kind == HAL_BT_KIND_MIC)) ||
				 (p.kind == HAL_BT_KIND_PTT && l.kind == HAL_BT_KIND_PTT);
		}
		if (!linked && held) {
			if (auto_redo != at && bt_ends_alone(&p) && bt_disconnect(&p)) {
				auto_redo = at;
				auto_next = at;	// its connect after the gap
				auto_ms = hal_millis();
				return;
			}
			continue;
		}
		if (!linked && board.bt->connect(&p)) {
			if (mic && auto_again != at) {
				auto_again = at;
				auto_next = at;	// once more after the gap: the module's own reconnect may have won
			}
			auto_ms = hal_millis();
			return;
		}
	}
	auto_next = BT_AUTO_DONE;
}

#if CONFIG_BT01
static volatile bool mic_off_due;	// the microphone turned off, and the user asked the radio to follow

static bool mic_power(void)
{
	return SETTINGS_BT_MIC_POWER_ON(SETTINGS_FIELD(bt_off));
}

bool bt_mic_power_off_due(void)
{
	return mic_off_due;
}

bool bt_mic_wakes(void)
{
	return mic_power() && board.bt != NULL;
}

void bt_mic_power_off(void)
{
	if (mic_power() && board.bt != NULL && board.bt->mic_off != NULL) {
		board.bt->mic_off();
	}
}

// The microphone's backlight levels as the radio's brightness, percent
static const uint8_t mic_backlight_pct[HAL_BT_MIC_LEVELS] = { 10, 30, 50, 80, 100 };

// Another zone's name and size for the microphone's zone list (HAL_BT_MIC_ASK_ZONE)
static void mic_zone(uint8_t index)
{
	char n[CODEPLUG_NAME_LEN + 1];
	char name[HAL_BT_MIC_NAME] = { 0 };
	bool found = codeplug_zone_name(index, n);
	if (found) {
		memcpy(name, n, strnlen(n, HAL_BT_MIC_NAME));
	}
	uint16_t k = found ? codeplug_zone_size(index) : 0u;
	board.bt->mic_zone(index, found ? name : NULL, (uint8_t)(k < 0xFFu ? k : 0xFFu));
}

#if CONFIG_POSITION
// The position and time for the microphone's clock and GPS page, once a second. Off the UI task's stack: its deepest
// chain has no room for a fix
static void mic_fix(uint32_t now)
{
	static uint32_t sent_ms;
	static position_fix_t p;
	static hal_bt_mic_fix_t f;
	if (board.bt->mic_fix == NULL || now - sent_ms < 1000u) {
		return;
	}
	sent_ms = now;
	bool have = position_fix(&p, now) != POSITION_SRC_NONE;
	bool on = have;
#if CONFIG_GPS
	on = on || position_gps_enabled();
#endif
	f.gps = (uint8_t)((on ? HAL_BT_MIC_GPS_ON : 0u) | (have ? HAL_BT_MIC_GPS_FIX : 0u));
	f.lat = have ? p.lat : 0;
	f.lon = have ? p.lon : 0;
	f.alt_m = have ? p.alt_m : INT32_MIN;
	f.speed_kmh = have ? p.speed_kmh : 0xFFFFu;
	f.date = have ? p.date : 0u;
	f.utc_hms = have ? p.utc_hms : 0xFFFFFFFFu;
	f.tz_min = position_tz_min();
	board.bt->mic_fix(&f);
}
#endif

static hal_bt_mic_side_t mic_other;	// the dual watch's other band (bt_mic_dual)
static uint8_t mic_side = 0xFFu;	// the view's band in a dual watch, 0xFF none
static uint8_t mic_band = 0xFFu;	// the band the microphone picked, not taken yet

void bt_mic_dual(uint8_t side, const hal_bt_mic_side_t *other)
{
	mic_side = other != NULL ? (uint8_t)(side & 1u) : 0xFFu;
	if (other != NULL) {
		mic_other = *other;
	}
}

uint8_t bt_mic_band_take(void)
{
	uint8_t b = mic_band;
	mic_band = 0xFFu;
	return b;
}

uint8_t bt_mic_view(const radio_view_t *v, uint8_t brightness)
{
	if (board.bt == NULL || board.bt->mic_view == NULL) {
		return 0;	// every UI tick: the driver keeps it only when it changed
	}
	uint8_t want = 0, value = 0;
	uint8_t set = board.bt->mic_setting != NULL ? board.bt->mic_setting(&value) : HAL_BT_MIC_SET_NONE;
	if (set == HAL_BT_MIC_SET_BACKLIGHT && value < HAL_BT_MIC_LEVELS) {
		want = brightness = mic_backlight_pct[value];
	} else if (set == HAL_BT_MIC_SET_ZONE && value < codeplug_zone_count()) {
		radio_req_zone(value);	// the view shows the new zone once the radio took it
	} else if (set == HAL_BT_MIC_ASK_ZONE && board.bt->mic_zone != NULL) {
		mic_zone(value);
	} else if (set == HAL_BT_MIC_SET_BAND) {
		mic_band = value;	// the UI selects that band of its dual watch (ui_dual_select)
	} else if (set == HAL_BT_MIC_POWER_OFF && value != 0u && mic_power()) {
		mic_off_due = true;	// the start-up task powers off (app.c)
	} else if (set == HAL_BT_MIC_SET_CHANNEL && value < v->zone_size) {
		if (v->vfo) {
			radio_req_vfo(false);	// the microphone steps the zone's channels only
		}
		radio_req_zone_pos(value);
	}
	static hal_bt_mic_view_t m;	// static: the UI task's stack has no room for it
	memset(&m, 0, sizeof(m));
	if (mic_side != 0xFFu) {
		m.dual = 1;
		m.side = mic_side;
		m.other = mic_other;
	}
	memcpy(m.name, v->ch.name, strnlen(v->ch.name, sizeof(m.name)));
	m.mode = v->ch.mode & 0x0Fu;
	m.wide = v->ch.mode == RADIO_MODE_FM && v->ch.bw == RADIO_BW_25K;
	m.cc = v->ch.color_code & 0x0Fu;
	m.ts = v->ch.timeslot & 3u;
	m.rx_10hz = v->ch.rx_hz / 10u;
	m.tx_10hz = v->ch.tx_hz / 10u;
	m.pos = (uint8_t)(v->vfo || v->zone_pos >= 0xFFu ? 0u : v->zone_pos + 1u);
	uint16_t zones = codeplug_zone_count();
	m.zones = (uint8_t)(zones < 0xFFu ? zones : 0xFFu);
	m.zone = (uint8_t)(v->zone_index < m.zones ? v->zone_index : 0u);
	m.zone_size = (uint8_t)(v->zone_size < 0xFFu ? v->zone_size : 0xFFu);
	memcpy(m.zone_name, v->zone_name, strnlen(v->zone_name, sizeof(m.zone_name)));
	m.power = v->power < 3u ? v->power : 3u;
	m.call = v->state == RS_TX ? HAL_BT_MIC_TX : v->state == RS_RX ? HAL_BT_MIC_RX : HAL_BT_MIC_IDLE;
	m.backlight = (uint8_t)((brightness * (HAL_BT_MIC_LEVELS - 1u) + 50u) / 100u);	// the nearest level
#if CONFIG_DMR
	// Our own call shows the talk target: the call record fills in only after keying
	bool tx = m.call == HAL_BT_MIC_TX;
	m.group = tx ? !v->dmr.target_private : v->dmr.call.group;
	m.src = (tx ? v->dmr.own_id : v->dmr.call.src) & 0xFFFFFFu;
	m.dst = (tx ? v->dmr.target_id : v->dmr.call.dst) & 0xFFFFFFu;
#endif
	board.bt->mic_view(&m);
#if CONFIG_POSITION
	mic_fix(hal_millis());
#endif
	return want;
}
#endif

#if CONFIG_BT01 && CONFIG_BT01_RF
void bt_mic_rf_frame(const uint8_t *f, uint16_t n)
{
	if (board.bt != NULL && board.bt->mic_rf_frame != NULL) {
		board.bt->mic_rf_frame(f, n);
	}
}

bool bt_mic_rf_free(void)
{
	return board.bt == NULL || board.bt->mic_rf_free == NULL || board.bt->mic_rf_free();
}

uint16_t bt_mic_rf_take(uint32_t *arg)
{
	*arg = 0;
	return board.bt != NULL && board.bt->mic_rf_take != NULL ? board.bt->mic_rf_take(arg) : 0u;
}
#endif

void bt_tick(void)
{
	if (board.bt == NULL) {
		return;
	}
	forgive_now();
	hal_bt_status_t st;
	board.bt->status(&st);
	if (!named && st.state == HAL_BT_ON && st.name_default) {
		// A module with the name it came with is named after the radio: its callsign, else the firmware
		char name[CODEPLUG_NAME_LEN + 1];
		codeplug_radio_name(name);
		named = bt_set_name(name[0] != '\0' ? name : "RadioFoundry");
	}
	if (!seen_any) {
		bt_apply();	// the first tick: the stored settings to the module
	}
	bool on = st.state == HAL_BT_ON;
	if (on && !was_on) {
		auto_next = 0;	// the module came on: the paired devices that connect by themselves, one by one
		auto_redo = 0xFFu;
		auto_again = 0xFFu;
		auto_ms = hal_millis() - BT_AUTO_GAP_MS;
	}
	was_on = on;
	if (user_recent && hal_millis() - user_ms >= BT_USER_MS) {
		user_recent = false;
	}
	// The policy walks the paired list in the NAND: only when the links or the user's answers changed
	uint16_t sig = linked_sig();
	if (!seen_any || redo || st.link_gen != seen_gen || sig != seen_sig) {
		redo = false;
		policy();
	}
	seen_any = true;
	seen_gen = st.link_gen;
	seen_sig = sig;
	if (on) {
		auto_step();
	}
}
#endif
