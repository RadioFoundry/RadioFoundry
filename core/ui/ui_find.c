// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Find (information-architecture.md 6, task-flows.md 1, 3, 5): digits typed on Home search everything at once.
// The keys are read both as a number and as T9 letters (2 = abc ... 9 = wxyz), matched against the start of each
// word. Order of the results:
//  1. a channel at that position in the zone (numbers of up to 3 digits: "12" then OK = channel 12, P1), then the
//     digits as a frequency in one of the bands, read as VFO entry reads them ("Tune VFO to 438.250"),
//  2. channels of the zone, contacts and talkgroups, zones and places / settings whose names match the letters,
//     contacts whose ID starts with the number (3+ digits),
//  3. the number itself as a talkgroup and as a private call ("TG 3100 (not saved)", "Private call 3100"), so a
//     number that isn't in the codeplug is still usable (P6), and with the contact editor "Create contact 3100" when
//     no contact has that ID.
// Names match as the user reads them (the translation, i18n.h) and as written in English, so a setting is found by
// either; accented Latin-1 letters count as their plain letter on the keys.
#include <string.h>
#include "ui_nav.h"
#include "ui_svc.h"
#include "fmt.h"
#include "font.h"
#include "i18n.h"
#include "codeplug/codeplug.h"
#include "ui_screens.h"
#include "m17/m17_contact.h"
#include "config.h"
#if CONFIG_DMR_TRUNK_GW
#include "dmr/trunk/t3_pdu.h"
#endif

#define FIND_KEYS	12
#define FIND_MAX	16

// Places Find opens by name or synonym; the Tools pages hold settings of their own that aren't in Settings. The
// synonyms are English search words, not shown
static const struct {
	tr_id_t name;
	const char *syn;
	uint8_t scr;
} places[] = {
	{ TRN(TITLE_CONTACTS, "Contacts"), NULL, SCR_CONTACTS }, { TRN(TITLE_MESSAGES, "Messages"), NULL,
		SCR_MESSAGES },
	{ TRN(TITLE_RECENT, "Recent"), NULL, SCR_RECENT }, { TRN(TITLE_CHANNELS, "Channels"), NULL, SCR_ZONES },
		{ TRN(TITLE_TOOLS, "Tools"), NULL, SCR_TOOLS },
	{ TRN(TITLE_SETTINGS, "Settings"), NULL, SCR_SETTINGS },
	{ TRX(WORD_VFO, "VFO"), NULL, SCR_ZONES },
#if CONFIG_DMR_ROAMING
	{ TRN(TITLE_ROAMING, "Roaming"), "roam site survey beacon interval length wake probe lock", SCR_ROAM },
#endif
#if CONFIG_APRS
	{ TRX(WORD_APRS, "APRS"), "beacon smartbeaconing symbol path kiss tnc gps", SCR_APRS },
#endif
};
#define PLACES_N	((uint8_t)(sizeof places / sizeof places[0]))

typedef enum { FR_CHANNEL, FR_ZONE, FR_CONTACT, FR_TG, FR_PRIVATE, FR_SETTING, FR_PLACE, FR_FREQ, FR_NEW_CONTACT, FR_PHONE }
	find_kind_t;

typedef struct {
	uint8_t kind;
	uint32_t ref;
} find_result_t;

static char query[FIND_KEYS + 1];
static find_result_t results[FIND_MAX];
static uint8_t n_results;
static zone_t zone;		// the current zone's channels, for the search and the rows (one copy: RAM is short)
#if CONFIG_DMR
static uint16_t priv_index;	// the private contact whose ID is the digits (its name on that row), 0 for none
#endif

// Settings and places reachable by name (ui_menus.c)
uint8_t ui_set_group_count(void);
tr_id_t ui_set_group_name(uint8_t g);
uint8_t ui_set_item_count(uint8_t g);
// The name in the language in use, or in English
const char *ui_set_item_name(uint8_t g, uint8_t i, bool english, const char **synonyms);
void ui_open_setting(uint8_t g, uint8_t i);

uint8_t ui_t9_key(char c)
{
	static const char keys[] = "22233344455566677778889999";
	// A translation's accented letter as the plain one (Latin-1, as the fonts fold it): the o key types the o of
	// "Configuraci\xF3n"
	c = font_fold(c);
	if (c >= 'a' && c <= 'z')
		return (uint8_t)(keys[c - 'a'] - '0');
	if (c >= 'A' && c <= 'Z')
		return (uint8_t)(keys[c - 'A'] - '0');
	if (c >= '0' && c <= '9')
		return (uint8_t)(c - '0');
	return 0xFF;
}

#if CONFIG_DMR_TRUNK_GW
// A * or # typed: the query can only be a telephone number
static bool phone_sym(const char *q)
{
	return strchr(q, '*') != NULL || strchr(q, '#') != NULL;
}
#endif

static bool word_match(const char *w, const char *keys)
{
	for (; *keys; keys++, w++) {
		if (*w == 0 || *w == ' ')
			return false;
		if (ui_t9_key(*w) != (uint8_t)(*keys - '0'))
			return false;
	}
	return true;
}

bool ui_t9_match(const char *text, const char *keys)
{
	if (keys[0] == 0)
		return true;
	bool start = true;
	for (const char *p = text; *p; p++) {
		bool sep = *p == ' ' || *p == '-' || *p == '.' || *p == '/' || *p == '_';
		if (start && !sep && word_match(p, keys))
			return true;
		start = sep;
	}
	return false;
}

const char *ui_find_query(void) { return query; }

static bool add(uint8_t kind, uint32_t ref)
{
	if (n_results >= FIND_MAX)
		return false;
	for (uint8_t i = 0; i < n_results; i++)
		if (results[i].kind == kind && results[i].ref == ref)
			return true;
	results[n_results].kind = kind;
	results[n_results].ref = ref;
	n_results++;
	return true;
}

static uint32_t query_number(void)
{
	uint32_t n = 0;
	for (const char *p = query; *p; p++) {
		if (n > 1677721u)
			return 0;
		n = n * 10u + (uint32_t)(*p - '0');
	}
	return n;
}

#if CONFIG_DMR
static bool id_prefix(uint32_t id, const char *keys)
{
	char buf[12];
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);
	sb_u32(&b, id, 1);
	return strncmp(buf, keys, strlen(keys)) == 0;
}
#endif

#if CONFIG_DMR
typedef struct {
	uint32_t num;
	size_t len;
	uint8_t found;
	bool number;	// the digits are an ID: the rows for the number itself follow
	bool known;	// a contact has the number as its ID
	uint16_t priv;	// the private contact with it
} contact_scan_t;

static bool contact_match(uint16_t index, const contact_t *c, void *ctx)
{
	contact_scan_t *cs = ctx;
	if (c == NULL)
		return true;
	if (c->type & CONTACT_OF_KIND) {
		// An M17 contact matches by name or callsign (no ID: its octets are an address)
#if CONFIG_M17_CONTACTS
		uint64_t a;
		char call[RADIO_M17_CALL_LEN];
		if (cs->found < 6 && m17_contact_addr(c, &a) &&
		    (ui_t9_match(c->name, query) || ui_t9_match(ui_m17_destination(a, call), query))) {
			add(FR_CONTACT, index);
			cs->found++;
		}
#endif
		return cs->found < 6 || (cs->number && cs->priv == 0);
	}
	if (c->id == cs->num) {
		cs->known = true;
		if (c->type == CONTACT_PRIVATE && cs->priv == 0)
			cs->priv = index;
	}
	if (cs->found < 6 && (ui_t9_match(c->name, query) || (cs->len >= 3 && id_prefix(c->id, query)))) {
		add(FR_CONTACT, index);
		cs->found++;
	}
	// To the end while the number's own private contact isn't found: that settles known too, and the row's name
	// needs no scan of its own each time it is drawn
	return cs->found < 6 || (cs->number && cs->priv == 0);
}
#endif

void ui_find_run(void)
{
	char rec_name[CODEPLUG_NAME_LEN + 1];
	const radio_view_t *v = ui_view();
	size_t len = strlen(query);
	uint32_t num = query_number();
	n_results = 0;
	if (len == 0)
		return;
#if CONFIG_DMR_TRUNK_GW
	if (phone_sym(query)) {	// * or # typed (find_key): only a telephone number
		if (v->t3.on)
			add(FR_PHONE, 0);
		return;
	}
#endif

	bool have_zone = codeplug_zone(v->zone_index, &zone);
	// 1. Channel by position in the zone
	if (have_zone && len <= 3 && num >= 1 && num <= zone.count)
		add(FR_CHANNEL, num - 1u);
	// The digits as a frequency
	if (CONFIG_VFO) {
		uint32_t hz = ui_freq_parse(query, (uint8_t)len);
		if (hz != 0)
			add(FR_FREQ, hz);
	}
	// 2. Names: channels in this zone
	uint8_t found = 0;
	for (uint16_t i = 0; have_zone && i < zone.count && found < 4; i++) {
		if (codeplug_channel_name(zone.channels[i], rec_name) && ui_t9_match(rec_name, query)) {
			add(FR_CHANNEL, i);
			found++;
		}
	}
#if CONFIG_DMR
	// Contacts and talkgroups: by name, or by ID for 3 digits and more. One scan, many records per flash read
	// (codeplug_contacts_each): read one at a time, 1024 slots kept the UI and the idle task busy for 0.7 s a key
	contact_scan_t cs = { .num = num, .len = len, .number = num >= 1 && num <= 0xFFFFFEu };
	codeplug_contacts_each(contact_match, &cs);
	bool known = cs.known;
	priv_index = cs.priv;
#endif
	// Zones by name
	uint16_t zn = codeplug_zone_count();
	found = 0;
	for (uint16_t i = 0; i < zn && found < 2; i++) {
		if (codeplug_zone_name(i, rec_name) && ui_t9_match(rec_name, query)) {
			add(FR_ZONE, i);
			found++;
		}
	}
	// Places and settings by name, in the language in use and in English (the same text in an English-only build),
	// and by synonym ("promiscuous" finds Hear all)
	for (uint8_t i = 0; i < PLACES_N && len >= 2; i++) {
		const char *name = tr(places[i].name), *en = tr_en(places[i].name);
		if (ui_t9_match(name, query) || (en != name && ui_t9_match(en, query)) ||
		    (places[i].syn && ui_t9_match(places[i].syn, query)))
			add(FR_PLACE, (uint32_t)i << 8 | places[i].scr);
	}
	found = 0;
	for (uint8_t g = 0; g < ui_set_group_count() && len >= 2; g++) {
		for (uint8_t i = 0; i < ui_set_item_count(g) && found < 3; i++) {
			const char *syn = NULL;
			if (ui_t9_match(ui_set_item_name(g, i, false, &syn), query) ||
			    (CONFIG_LANG_ANY && ui_t9_match(ui_set_item_name(g, i, true, &syn), query)) ||
			    (syn != NULL && ui_t9_match(syn, query))) {
				add(FR_SETTING, (uint32_t)g << 8 | i);
				found++;
			}
		}
	}
#if CONFIG_DMR
	// 3. The number itself
	if (num >= 1 && num <= 0xFFFFFEu) {
		add(FR_TG, num);
		add(FR_PRIVATE, num);
		if (CONFIG_CONTACT_EDIT && !known)
			add(FR_NEW_CONTACT, num);
	}
#endif
#if CONFIG_DMR_TRUNK_GW
	// On a trunked system, the digits as a telephone number: a private call to the PSTN gateway, which asks for them
	// (dmr-trunking.md 7.6). The radio takes the digits when the row is focused or chosen (find_target)
	if (v->t3.on)
		add(FR_PHONE, 0);
#endif
}

void ui_find_set(const char *q)
{
	if (q != query) {
		strncpy(query, q, FIND_KEYS);
		query[FIND_KEYS] = 0;
	}
	ui_find_run();
	ui_frame()->focus = 0;
	ui_frame()->top = 0;
	ui_focus_changed();
	ui_dirty();
}

// --- the Find screen ---

static uint16_t find_count(void) { return n_results; }

static bool find_target(uint16_t i, ui_target_t *t)
{
	if (i >= n_results)
		return false;
	memset(t, 0, sizeof *t);
	const find_result_t *r = &results[i];
	switch (r->kind) {
#if CONFIG_DMR
	case FR_CONTACT: {
		contact_t c;
		if (!codeplug_contact((uint16_t)r->ref, &c))
			return false;	// (an M17 contact is no numeric target: find_m17)
		t->id = c.id;
		t->group = c.type != CONTACT_PRIVATE;
		t->saved = true;
		strcpy(t->name, c.name);
		return true;
	}
#endif
	case FR_TG:
		t->id = r->ref;
		t->group = true;
		return true;
#if CONFIG_DMR_TRUNK_GW
	case FR_PHONE:
		// The row focused (PTT talks to it) or chosen: the radio holds these digits for the gateway's request, and
		// a search typed without calling leaves the system's dial alone
		t->id = T3_ID_PSTNI;
		str_copy(t->name, sizeof t->name, query);
		ui_svc_t3_dial(query);
		return true;
#endif
	case FR_PRIVATE: {
		t->id = r->ref;
#if CONFIG_DMR
		// The contact the search found (no scan here: the row is drawn every frame)
		contact_t c;
		if (priv_index != 0 && codeplug_contact(priv_index, &c) && c.id == r->ref && c.type == CONTACT_PRIVATE) {
			t->saved = true;
			strcpy(t->name, c.name);
		}
#endif
		return true;
	}
	default:
		return false;
	}
}

static void find_item(uint16_t i, ui_item_t *it)
{
	char rec_name[CODEPLUG_NAME_LEN + 1];
	if (i >= n_results)
		return;
	const find_result_t *r = &results[i];
	sbuf_t b;
	sb_init(&b, it->label, sizeof it->label);
	sbuf_t vb;
	sb_init(&vb, it->value, sizeof it->value);
	ui_target_t t;
	switch (r->kind) {
	case FR_CHANNEL: {
		const radio_view_t *v = ui_view();
		sb_str(&b, TR(FIND_ROW_CH, "Ch "));
		sb_u32(&b, r->ref + 1u, 1);
		if (codeplug_zone(v->zone_index, &zone) && r->ref < zone.count &&
		    codeplug_channel_name(zone.channels[r->ref], rec_name)) {
			sb_chr(&b, ' ');
			sb_str(&b, rec_name);
		}
		sb_str(&vb, TR(FIND_CHIP_CHANNEL, TEXT_ALT_OPEN "Channel" TEXT_ALT_NEXT TEXT_ALT_CLOSE));
		break;
	}
	case FR_ZONE:
		if (codeplug_zone_name((uint16_t)r->ref, rec_name))
			sb_str(&b, rec_name);
		sb_str(&vb, TR(FIND_CHIP_ZONE, TEXT_ALT_OPEN "Zone" TEXT_ALT_NEXT TEXT_ALT_CLOSE));
		break;
	case FR_CONTACT:
#if CONFIG_M17_CONTACTS
		{
			contact_t mc;
			uint64_t ma;
			char call[RADIO_M17_CALL_LEN];
			if (ui_m17_slot((uint16_t)r->ref, &mc, &ma)) {
				sb_str(&b, mc.name);
				sb_chr(&b, ' ');
				sb_str(&b, ui_m17_destination(ma, call));
				sb_str(&vb, TR(FIND_CHIP_CONTACT, TEXT_ALT_OPEN "Contact" TEXT_ALT_NEXT TEXT_ALT_CLOSE));
				break;
			}
		}
#endif
		if (find_target(i, &t)) {
			char name[32];
			if (t.group) {
				ui_sb_target(name, sizeof name, &t);
				sb_str(&b, name);
			} else {
				sb_str(&b, t.name);
				sb_chr(&b, ' ');
				sb_u32(&b, t.id, 1);
			}
			sb_str(&vb, TR(FIND_CHIP_CONTACT, TEXT_ALT_OPEN "Contact" TEXT_ALT_NEXT TEXT_ALT_CLOSE));
		}
		break;
	case FR_TG:
		sb_str(&b, TR(FIND_ROW_TALK_TO_TG, "Talk to TG "));
		sb_u32(&b, r->ref, 1);
		sb_str(&vb, TR(CHIP_NOT_SAVED, TEXT_ALT_OPEN "Not saved" TEXT_ALT_NEXT TEXT_ALT_CLOSE));
		break;
	case FR_PRIVATE:
		sb_str(&b, TR(FIND_ROW_PRIVATE_CALL, "Private call "));
		sb_u32(&b, r->ref, 1);
		if (find_target(i, &t) && t.name[0]) {
			sb_chr(&b, ' ');
			sb_str(&b, t.name);
		}
		break;
	case FR_FREQ:
		sb_str(&b, TR(FIND_ROW_TUNE_VFO_TO, "Tune VFO to "));
		sb_freq(&b, r->ref);
		sb_str(&vb, TEXT_ALT_OPEN "VFO" TEXT_ALT_NEXT TEXT_ALT_CLOSE);
		break;
	case FR_NEW_CONTACT:
		sb_str(&b, TR(FIND_ROW_CREATE_CONTACT, "Create contact "));
		sb_u32(&b, r->ref, 1);
		break;
	case FR_PHONE:
		sb_str(&b, TR(TRUNK_ROW_PHONE_CALL, "Phone call "));
		sb_str(&b, query);
		break;
	case FR_SETTING: {
		const char *syn;
		sb_str(&b, ui_set_item_name((uint8_t)(r->ref >> 8), (uint8_t)r->ref, false, &syn));
		sb_str(&vb, TEXT_ALT_OPEN);	// the group, left out where the setting's name needs the room
		sb_str(&vb, tr(ui_set_group_name((uint8_t)(r->ref >> 8))));
		sb_str(&vb, TEXT_ALT_NEXT TEXT_ALT_CLOSE);
		break;
	}
	case FR_PLACE: {
		sb_str(&b, tr(places[(r->ref >> 8) % PLACES_N].name));
		sb_str(&vb, TR(FIND_CHIP_MENU, "Menu"));
		break;
	}
	default:
		break;
	}
}

static void find_select(uint16_t i, bool hold)
{
	if (i >= n_results)
		return;
	const find_result_t *r = &results[i];
	const radio_view_t *v = ui_view();
	ui_target_t t;
	switch (r->kind) {
	case FR_CHANNEL:
		if (v->vfo)
			radio_req_vfo(false);
		radio_req_zone_pos((uint16_t)r->ref);
		ui_go_home();
		break;
	case FR_ZONE:
#if CONFIG_DUAL_WATCH
		if (ui_dual_zone_pick((uint16_t)r->ref))	// dual watch: as the Zones list
			break;
#endif
		radio_req_zone((uint16_t)r->ref);
		ui_go_home();
		break;
	case FR_FREQ:
		radio_req_vfo_set(r->ref);	// opens the VFO there; its mode, power and tones stay
		ui_go_home();
		break;
#if CONFIG_CONTACT_EDIT
	case FR_NEW_CONTACT:
		// A typed number: the editor starts on a person for a DMR ID's 7 digits and more, else a talkgroup
		memset(&t, 0, sizeof t);
		t.id = r->ref;
		t.group = r->ref < 1000000u;
		ui_new_contact(&t);
		break;
#endif
	case FR_CONTACT:
#if CONFIG_M17_CONTACTS
		{
			contact_t mc;
			uint64_t ma;
			if (ui_m17_slot((uint16_t)r->ref, &mc, &ma)) {
				ui_m17_contact_talk(ma);
				break;
			}
		}
#endif
		// fall through
	case FR_TG:
	case FR_PRIVATE:
		if (find_target(i, &t))
			ui_talk(&t, hold);
		break;
	case FR_PHONE:
		if (find_target(i, &t))
			ui_talk(&t, false);	// a gateway with these digits: never the channel's own target
		break;
	case FR_SETTING:
		ui_open_setting((uint8_t)(r->ref >> 8), (uint8_t)r->ref);
		break;
	case FR_PLACE:
		ui_push((uint8_t)r->ref, 0);
		break;
	default:
		break;
	}
}

static void find_context(uint16_t i)
{
	ui_target_t t;
	if (i < n_results && results[i].kind != FR_PHONE && find_target(i, &t))
		ui_open_actions(&t);
	else
		ui_toast(TR(FIND_TOAST_NO_ACTIONS, "No actions for this result"));
}

static bool find_key(const input_event_t *ev)
{
	int d = ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9 ? ev->action - ACT_DIGIT_0 : -1;
	if (d >= 0 && (ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG)) {
		size_t len = strlen(query);
		if (len < FIND_KEYS) {
			query[len] = (char)('0' + d);
			query[len + 1] = 0;
			ui_find_set(query);
		}
		return true;
	}
#if CONFIG_DMR_TRUNK_GW
	// On a trunked system * is a telephone number's digit too ("*43"): not Quick here. # is one once the number has
	// a * or # (only the telephone row is left, which has no actions for # to open)
	char sym = ev->action == ACT_QUICK ? '*' : ev->action == ACT_CONTEXT && phone_sym(query) ? '#' : 0;
	if (sym != 0 && ev->gesture == GESTURE_PRESS && ui_view()->t3.on) {
		size_t len = strlen(query);
		if (len < FIND_KEYS) {
			query[len] = sym;
			query[len + 1] = 0;
			ui_find_set(query);
		}
		return true;
	}
#endif
	if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS) {
		size_t len = strlen(query);
		if (len <= 1) {
			query[0] = 0;
			ui_pop();
		} else {
			query[len - 1] = 0;
			ui_find_set(query);
		}
		return true;
	}
	return false;
}

const ui_scr_def_t ui_find_screen = {
	.name = "find", .flags = SF_LIST | SF_FIND | SF_FIELD,
	.hint = TRN(FIND_HINT, "PTT talk  OK open  # more"),
	.empty = TRN(LIST_EMPTY_NO_MATCH, "No match: Back deletes a key"),
	.count = find_count, .item = find_item, .select = find_select, .context = find_context, .target = find_target,
	.key = find_key,
};
