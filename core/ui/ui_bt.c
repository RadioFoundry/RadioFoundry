// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Settings > Connections > Bluetooth (docs/spec/bluetooth.md 7): the module on or off, pairing (a device found by a
// search, or a PTT button), the paired devices and what to do with each, the radio's name and PIN, and the settings
// each kind of device uses. Everything goes through core/bt (bt.h); the rows a build leaves out (hands-free audio,
// the host link) aren't shown

#include "config.h"
#include "ui_nav.h"
#if UI_BT
#include <string.h>
#include "ui_svc.h"
#include "fmt.h"
#include "i18n.h"
#include "bt/bt.h"

#define BT_LIST_MAX	16u	// rows a device list shows: more than any module finds or the paired list keeps

// The main page's rows, in order; those a build leaves out aren't in the enum
enum {
	R_ON, R_PAIR, R_PAIR_PTT, R_PAIRED, R_DISCONNECT, R_FORGET_ALL, R_NAME, R_PIN, R_PTT_MODE,
#if CONFIG_BT_AUDIO
	R_MIC, R_SPK, R_LOCAL,
#endif
#if CONFIG_BT_HOSTLINK
	R_HOST,
#endif
	R_COUNT
};

static hal_bt_peer_t bt_dev;			// the device SCR_BT_DEVICE shows
static char body[64];				// the body of whichever Bluetooth screen is drawn

static const char *kind_name(uint8_t kind)
{
	static const tr_id_t names[HAL_BT_KIND_COUNT] = {
		[HAL_BT_KIND_OTHER] = TRN(BT_KIND_DEVICE, "Device"),
		[HAL_BT_KIND_PTT] = TRN(BT_KIND_PTT_BUTTON, "PTT button"),
		[HAL_BT_KIND_HEADSET] = TRN(BT_KIND_HEADSET, "Headset"),
		[HAL_BT_KIND_CAR] = TRN(BT_KIND_CAR_KIT, "Car kit"),
		[HAL_BT_KIND_HEADPHONES] = TRN(BT_KIND_HEADPHONES, "Headphones"),
		[HAL_BT_KIND_MIC] = TRN(BT_KIND_SPEAKER_MIC, "Speaker mic"),
		[HAL_BT_KIND_PHONE] = TRN(BT_KIND_PHONE, "Phone or computer"),
	};
	return tr(names[kind < HAL_BT_KIND_COUNT ? kind : HAL_BT_KIND_OTHER]);
}

static void sb_addr(sbuf_t *b, const uint8_t addr[6])
{
	for (unsigned i = 0; i < 6u; i++) {
		if (i > 0u)
			sb_chr(b, ':');
		sb_hex(b, addr[i], 2);
	}
}

// A device's name, or its address when it gave none
static void peer_label(const hal_bt_peer_t *p, char *out, size_t len)
{
	sbuf_t b;
	sb_init(&b, out, len);
	if (p->name[0] != '\0')
		sb_str(&b, p->name);
	else
		sb_addr(&b, p->addr);
}

static bool is_linked(const uint8_t addr[6])
{
	hal_bt_peer_t p;
	for (uint8_t i = 0; bt_linked(&p, i, 1) != 0; i++) {
		if (memcmp(p.addr, addr, 6) == 0)
			return true;
	}
	return false;
}

static uint16_t list_count(uint8_t (*read)(hal_bt_peer_t *, uint8_t, uint8_t))
{
	hal_bt_peer_t p;
	uint16_t n = 0;
	while (n < BT_LIST_MAX && read(&p, (uint8_t)n, 1) != 0)
		n++;
	return n;
}

static bool bt_on(void)
{
	return ui_svc_setting_get(UI_SET_BLUETOOTH) != 0;
}

// Why a row can't be used now, NULL if it can
static const char *why_not(uint16_t row)
{
	if (row == R_ON)
		return NULL;
	if (!bt_on())
		return TR(BT_WHY_OFF, "Turn Bluetooth on first");
#if CONFIG_BT_HOSTLINK
	if (bt_serial_only() && row != R_HOST)
#else
	if (bt_serial_only())
#endif
		// The bridge waits to be found: the phone or computer starts the link
		return row == R_PAIR ? TR(BT_WHY_CONNECT_FROM_PEER, "Connect from the phone or computer") :
				       TR(WHY_NOT_ON_THIS_RADIO, "Not on this radio");
	// What the module can't do at all (hal_bt_t.lacks)
	static const uint8_t needs[R_COUNT] = {
		[R_PAIR_PTT] = HAL_BT_CAP_LE, [R_NAME] = HAL_BT_CAP_NAME, [R_PIN] = HAL_BT_CAP_PIN,
#if CONFIG_BT_AUDIO
		[R_MIC] = HAL_BT_CAP_LEVELS, [R_SPK] = HAL_BT_CAP_LEVELS,
#endif
#if CONFIG_BT_HOSTLINK
		[R_HOST] = HAL_BT_CAP_DATA,
#endif
	};
	if (row < R_COUNT && bt_lacks(needs[row]))
		return TR(WHY_NOT_ON_THIS_RADIO, "Not on this radio");
	hal_bt_status_t st;
	bt_status(&st);
	if (row == R_DISCONNECT && st.links == 0)
		return TR(BT_WHY_NOTHING_LINKED, "No device connected");
	if (row == R_FORGET_ALL && list_count(bt_paired) == 0)
		return TR(BT_EMPTY_NO_PAIRED, "No paired devices");
	if ((row == R_PAIR || row == R_PAIR_PTT || row == R_NAME || row == R_PIN) && st.state != HAL_BT_ON)
		return TR(BT_WHY_STARTING, "Bluetooth is still starting");
	return NULL;
}

// ======================= Bluetooth (the main page) =======================

static uint16_t bt_count(void) { return R_COUNT; }

static void on_off(sbuf_t *b, bool on)
{
	sb_str(b, on ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
}

static void bt_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t labels[R_COUNT] = {
		[R_ON] = TRX(WORD_BLUETOOTH, "Bluetooth"),
		[R_PAIR] = TRN(BT_ROW_PAIR_DEVICE, "Pair a device"),
		[R_PAIR_PTT] = TRN(BT_ROW_PAIR_PTT_BUTTON, "Pair a PTT button"),
		[R_PAIRED] = TRN(BT_ROW_PAIRED_DEVICES, "Paired devices"),
		[R_DISCONNECT] = TRN(BT_ROW_DISCONNECT_ALL, "Disconnect all"),
		[R_FORGET_ALL] = TRN(BT_ROW_FORGET_ALL, "Forget all devices"),
		[R_NAME] = TRN(BT_ROW_RADIO_NAME, "Radio name"),
		[R_PIN] = TRN(BT_ROW_PIN, "Pairing PIN"),
		[R_PTT_MODE] = TRN(BT_ROW_PTT_BUTTON_PRESS, "PTT button press"),
#if CONFIG_BT_AUDIO
		[R_MIC] = TRN(BT_ROW_HEADSET_MIC, "Headset mic level"),
		[R_SPK] = TRN(BT_ROW_HEADSET_VOLUME, "Headset volume"),
		[R_LOCAL] = TRN(BT_ROW_RADIO_SPEAKER_TOO, "Radio speaker too"),
#endif
#if CONFIG_BT_HOSTLINK
		[R_HOST] = TRN(BT_ROW_COMPUTER_LINK, "Computer link"),
#endif
	};
	hal_bt_status_t st;
	sbuf_t b;
	bt_status(&st);
	str_copy(it->label, sizeof it->label, tr(labels[i]));
	sb_init(&b, it->value, sizeof it->value);
	switch (i) {
	case R_ON: on_off(&b, bt_on()); break;
	case R_PAIRED: sb_u32(&b, list_count(bt_paired), 1); break;
	case R_DISCONNECT:
		if (st.links > 0)
			sb_u32(&b, st.links, 1);
		break;
	case R_NAME: sb_str(&b, st.name); break;
	case R_PIN: sb_str(&b, st.pin); break;
	case R_PTT_MODE:
		sb_str(&b, ui_svc_setting_get(UI_SET_BT_PTT_TOGGLE) ? TR(BT_VALUE_TOGGLES, "Toggles") :
		       TR(BT_VALUE_HOLD, "Hold"));
		break;
#if CONFIG_BT_AUDIO
	case R_MIC:
	case R_SPK:
		sb_u32(&b, (uint32_t)ui_svc_setting_get(i == R_MIC ? UI_SET_BT_MIC_GAIN : UI_SET_BT_SPK_GAIN) + 1u, 1);
		break;
	case R_LOCAL: on_off(&b, ui_svc_setting_get(UI_SET_BT_LOCAL_SPK) != 0); break;
#endif
#if CONFIG_BT_HOSTLINK
	case R_HOST: on_off(&b, ui_svc_setting_get(UI_SET_BT_HOST_LINK) != 0); break;
#endif
	default: break;
	}
	if (why_not(i) != NULL)
		it->flags |= UI_ITEM_DIM;
}

static const char *bt_body(void)
{
	hal_bt_status_t st;
	sbuf_t b;
	bt_status(&st);
	sb_init(&b, body, sizeof body);
	if (!st.present)
		sb_str(&b, TR(BT_STATE_NO_MODULE, "No Bluetooth module found"));
	else if (!bt_on() || st.state == HAL_BT_OFF)
		sb_str(&b, TR(BT_STATE_OFF, "Bluetooth is off"));
	else if (st.state != HAL_BT_ON)
		sb_str(&b, TR(BT_STATE_STARTING, "Starting"));
	else if (st.links == 0)
		sb_str(&b, TR(BT_STATE_READY, "Ready, nothing connected"));
	else if (st.links == 1)
		sb_str(&b, TR(BT_STATE_ONE_CONNECTED, "1 device connected"));
	else {
		sb_u32(&b, st.links, 1);
		sb_str(&b, TR(BT_STATE_N_CONNECTED, " devices connected"));
	}
	return body;
}

static void set(uint8_t id, int32_t v)
{
	if (ui_svc_setting_set(id, v))
		ui_svc_apply(id, v);
	else
		ui_toast(TR(TOAST_SAVE_FAILED, "Couldn't save: try again"));
}

static void name_kept(void)
{
	const char *t = ui_menus_text_kept();
	ui_toast(t[0] != '\0' && bt_set_name(t) ? TR(TOAST_SAVED, "Saved") :
		 TR(TOAST_SAVE_FAILED, "Couldn't save: try again"));
}

static void pin_kept(void)
{
	const char *t = ui_menus_text_kept();
	size_t n = strlen(t);
	bool digits = n == 4u || n == 6u;
	for (size_t k = 0; k < n; k++)
		digits = digits && t[k] >= '0' && t[k] <= '9';
	if (!digits)
		ui_toast(TR(BT_TOAST_PIN_DIGITS, "A PIN is 4 or 6 digits"));
	else
		ui_toast(bt_set_pin(t) ? TR(TOAST_SAVED, "Saved") : TR(TOAST_SAVE_FAILED, "Couldn't save: try again"));
}

static void bt_select(uint16_t i, bool hold)
{
	(void)hold;
	const char *why = why_not(i);
	if (why != NULL) {
		ui_toast(why);
		return;
	}
	hal_bt_status_t st;
	bt_status(&st);
	switch (i) {
	case R_ON: set(UI_SET_BLUETOOTH, !bt_on()); break;
	case R_PAIR:
		if (bt_scan(false))
			ui_push(SCR_BT_FOUND, 0);
		else
			ui_toast(TR(TOAST_BUSY_TRY_AGAIN, "Busy: try again"));
		break;
	case R_PAIR_PTT:
		ui_toast(bt_scan(true) ? TR(BT_TOAST_PRESS_PTT_BUTTON, "Press the PTT button to pair") :
			 TR(TOAST_BUSY_TRY_AGAIN, "Busy: try again"));
		break;
	case R_PAIRED: ui_push(SCR_BT_PAIRED, 0); break;
	case R_DISCONNECT:
		(void)bt_disconnect(NULL);
		ui_toast(TR(BT_TOAST_DISCONNECTING, "Disconnecting"));
		break;
	case R_FORGET_ALL: ui_push(SCR_BT_FORGET_ALL, 0); break;
	case R_NAME:
		ui_menus_text_from(st.name, HAL_BT_NAME_MAX, name_kept);
		break;
	case R_PIN:
		ui_menus_text_from(st.pin, HAL_BT_PIN_MAX, pin_kept);
		break;
	case R_PTT_MODE: set(UI_SET_BT_PTT_TOGGLE, !ui_svc_setting_get(UI_SET_BT_PTT_TOGGLE)); break;
#if CONFIG_BT_AUDIO
	case R_MIC:
	case R_SPK: {
		uint8_t id = i == R_MIC ? UI_SET_BT_MIC_GAIN : UI_SET_BT_SPK_GAIN;
		set(id, (ui_svc_setting_get(id) + 1) % HAL_BT_GAIN_LEVELS);	// 1 to 5, then 1 again
		break;
	}
	case R_LOCAL: set(UI_SET_BT_LOCAL_SPK, !ui_svc_setting_get(UI_SET_BT_LOCAL_SPK)); break;
#endif
#if CONFIG_BT_HOSTLINK
	case R_HOST: set(UI_SET_BT_HOST_LINK, !ui_svc_setting_get(UI_SET_BT_HOST_LINK)); break;
#endif
	default: break;
	}
}

const ui_scr_def_t ui_bt_screen = {
	.name = "bluetooth", .flags = SF_LIST, .prefix = TRX(WORD_BLUETOOTH, "Bluetooth"),
	.hint = TRN(HINT_OK_CHANGE_BACK, "OK change  Back"),
	.count = bt_count, .item = bt_item, .select = bt_select, .body = bt_body,
};

// ======================= Pair a device: what the search found =======================

static uint16_t found_n(void) { return list_count(bt_found); }

static bool searching(void)
{
	hal_bt_status_t st;
	bt_status(&st);
	return st.scanning;
}

// The devices found, then once the search has ended a row that searches again: the list's OK never reaches an
// empty list's select
static uint16_t found_count(void) { return (uint16_t)(found_n() + (searching() ? 0u : 1u)); }

static void found_item(uint16_t i, ui_item_t *it)
{
	hal_bt_peer_t p;
	if (i >= found_n()) {
		str_copy(it->label, sizeof it->label, TR(BT_ROW_SEARCH_AGAIN, "Search again"));
		return;
	}
	if (bt_found(&p, (uint8_t)i, 1) == 0)
		return;
	peer_label(&p, it->label, sizeof it->label);
	str_copy(it->value, sizeof it->value, is_linked(p.addr) ? TR(BT_VALUE_CONNECTED, "Connected") :
		 kind_name(p.kind));
}

static const char *found_body(void)
{
	if (searching())
		return TR(BT_BODY_SEARCHING, "Searching. Put the device in pairing mode.");
	return found_n() == 0 ? TR(BT_BODY_NONE_FOUND, "No devices found.") : NULL;
}

static void found_select(uint16_t i, bool hold)
{
	(void)hold;
	hal_bt_peer_t p;
	if (i >= found_n()) {
		if (!bt_scan(false))
			ui_toast(TR(TOAST_BUSY_TRY_AGAIN, "Busy: try again"));
		return;
	}
	if (bt_found(&p, (uint8_t)i, 1) == 0)
		return;
	ui_toast(bt_connect(&p) ? TR(BT_TOAST_CONNECTING, "Connecting") : TR(TOAST_BUSY_TRY_AGAIN, "Busy: try again"));
}

const ui_scr_def_t ui_bt_found_screen = {
	.name = "bluetooth-found", .flags = SF_LIST, .prefix = TRN(BT_TITLE_PAIR, "Pair a Device"),
	.hint = TRN(BT_HINT_OK_CONNECT_BACK, "OK connect  Back"),
	.count = found_count, .item = found_item, .select = found_select, .body = found_body,
};

// ======================= Paired devices =======================

static uint16_t paired_count(void) { return list_count(bt_paired); }

static void paired_item(uint16_t i, ui_item_t *it)
{
	hal_bt_peer_t p;
	if (bt_paired(&p, (uint8_t)i, 1) == 0)
		return;
	peer_label(&p, it->label, sizeof it->label);
	str_copy(it->value, sizeof it->value, is_linked(p.addr) ? TR(BT_VALUE_CONNECTED, "Connected") :
		 kind_name(p.kind));
}

static void paired_select(uint16_t i, bool hold)
{
	(void)hold;
	if (bt_paired(&bt_dev, (uint8_t)i, 1) != 0)
		ui_push(SCR_BT_DEVICE, i);
}

const ui_scr_def_t ui_bt_paired_screen = {
	.name = "bluetooth-paired", .flags = SF_LIST, .prefix = TRN(BT_TITLE_PAIRED, "Paired Devices"),
	.hint = TRN(HINT_OK_PICK_BACK, "OK pick  Back"),
	.empty = TRN(BT_EMPTY_NO_PAIRED, "No paired devices"),
	.count = paired_count, .item = paired_item, .select = paired_select,
};

// ======================= Forget all devices (defaults to No) =======================
// One action for the whole list: the module can't end one classic link alone

static uint16_t forget_all_count(void) { return 2; }

static void forget_all_item(uint16_t i, ui_item_t *it)
{
	str_copy(it->label, sizeof it->label, i == 0 ? TR(BT_ROW_KEEP_DEVICES, "No, keep them") :
		 TR(BT_ROW_FORGET_ALL_YES, "Yes, forget all"));
	if (i == 1)
		it->flags |= UI_ITEM_WARN;
}

static void forget_all_select(uint16_t i, bool hold)
{
	(void)hold;
	if (i == 0) {
		ui_pop();
		return;
	}
	bool ok = bt_forget_all();
	ui_pop();
	ui_toast(ok ? TR(BT_TOAST_ALL_FORGOTTEN, "All devices forgotten") :
		 TR(TOAST_SAVE_FAILED, "Couldn't save: try again"));
}

static const char *forget_all_body(void)
{
	return TR(BT_ASK_FORGET_ALL, "Forget every paired device and end every Bluetooth connection?");
}

const ui_scr_def_t ui_bt_forget_all_screen = {
	.name = "bluetooth-forget-all", .flags = SF_LIST, .prefix = TRN(BT_TITLE_FORGET_ALL, "Forget All"),
	.hint = TRN(HINT_OK_CHOOSE_BACK_CANCELS, "OK choose  Back cancel"),
	.count = forget_all_count, .item = forget_all_item, .select = forget_all_select, .body = forget_all_body,
};

// ======================= One paired device =======================

// Its rows: connect, its choices (those a build leaves out aren't in the enum), forget
enum {
	D_CONNECT, D_AUTO,
#if CONFIG_BT_AUDIO
	D_AUDIO,
#endif
	D_PTT,
#if CONFIG_BT_HOSTLINK
	D_HOST,
#endif
	D_FORGET, D_COUNT
};

static uint8_t dev_use(uint16_t i)
{
	switch (i) {
#if CONFIG_BT_AUDIO
	case D_AUDIO: return HAL_BT_USE_AUDIO;
#endif
#if CONFIG_BT_HOSTLINK
	case D_HOST: return HAL_BT_USE_HOST;
#endif
	case D_PTT: return HAL_BT_USE_PTT;
	default: return 0;
	}
}

// The device's kind can do it, and the module can carry it
static bool dev_can(uint8_t use)
{
	return (bt_kind_can(bt_dev.kind) & use) != 0u && (use != HAL_BT_USE_HOST || !bt_lacks(HAL_BT_CAP_DATA));
}

static uint16_t dev_count(void) { return D_COUNT; }

static void dev_item(uint16_t i, ui_item_t *it)
{
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	uint8_t use = dev_use(i);
	switch (i) {
	case D_CONNECT:
		str_copy(it->label, sizeof it->label, !is_linked(bt_dev.addr) ? TR(BT_ROW_CONNECT, "Connect") :
			 bt_ends_alone(&bt_dev) ? TR(BT_ROW_DISCONNECT, "Disconnect") :
			 TR(BT_ROW_DISCONNECT_ALL, "Disconnect all"));
		if (!bt_on())
			it->flags |= UI_ITEM_DIM;
		return;
	case D_AUTO:
		str_copy(it->label, sizeof it->label, TR(BT_ROW_AUTO_CONNECT, "Auto connect"));
		on_off(&b, (bt_dev.flags & BT_PEER_AUTO) != 0u);
		return;
	case D_FORGET:
		str_copy(it->label, sizeof it->label, TR(BT_ROW_FORGET, "Forget"));
		it->flags |= UI_ITEM_WARN;
		return;
	default:
		break;
	}
	str_copy(it->label, sizeof it->label, use == HAL_BT_USE_AUDIO ? TR(BT_ROW_DEV_AUDIO, "Audio") :
		 use == HAL_BT_USE_HOST ? TR(BT_ROW_COMPUTER_LINK, "Computer link") : TR(BT_ROW_DEV_PTT, "PTT and keys"));
	if (!dev_can(use)) {
		it->flags |= UI_ITEM_DIM;
		sb_str(&b, TR(BT_VALUE_NOT_THIS_DEVICE, "n/a"));
		return;
	}
	on_off(&b, (bt_dev.uses & use) != 0u);
}

// Its name, or its kind when it gave none (the address is in the body)
static const char *dev_title(void)
{
	return bt_dev.name[0] != '\0' ? bt_dev.name : kind_name(bt_dev.kind);
}

static const char *dev_body(void)
{
	sbuf_t b;
	sb_init(&b, body, sizeof body);
	sb_str(&b, kind_name(bt_dev.kind));
	sb_chr(&b, '\n');
	sb_addr(&b, bt_dev.addr);
	return body;
}

// A choice changed: stored, and in effect at once if the device is linked
static void dev_choose(uint8_t uses, uint8_t flags)
{
	if (bt_set_uses(bt_dev.addr, uses, flags)) {
		bt_dev.uses = uses;
		bt_dev.flags = flags;
	} else {
		ui_toast(TR(TOAST_SAVE_FAILED, "Couldn't save: try again"));
	}
}

static void dev_select(uint16_t i, bool hold)
{
	(void)hold;
	uint8_t use = dev_use(i);
	if (i == D_FORGET) {
		bool ok = bt_forget(&bt_dev);
		ui_pop();
		ui_toast(ok ? TR(BT_TOAST_FORGOTTEN, "Device forgotten") : TR(TOAST_SAVE_FAILED, "Couldn't save: try again"));
		return;
	}
	if (i == D_AUTO) {
		dev_choose(bt_dev.uses, bt_dev.flags ^ BT_PEER_AUTO);
		return;
	}
	if (use != 0u) {
		if (!dev_can(use))
			ui_toast(TR(BT_WHY_NOT_THIS_DEVICE, "This kind of device can't do that"));
		else
			dev_choose(bt_dev.uses ^ use, bt_dev.flags);
		return;
	}
	if (!bt_on()) {
		ui_toast(TR(BT_WHY_OFF, "Turn Bluetooth on first"));
		return;
	}
	if (is_linked(bt_dev.addr)) {
		(void)bt_disconnect(bt_ends_alone(&bt_dev) ? &bt_dev : NULL);	// the module can't end one classic link alone
		ui_toast(TR(BT_TOAST_DISCONNECTING, "Disconnecting"));
	} else {
		ui_toast(bt_connect(&bt_dev) ? TR(BT_TOAST_CONNECTING, "Connecting") :
			 TR(TOAST_BUSY_TRY_AGAIN, "Busy: try again"));
	}
}

const ui_scr_def_t ui_bt_device_screen = {
	.name = "bluetooth-device", .flags = SF_LIST, .prefix = TR_NONE,
	.hint = TRN(HINT_OK_CHOOSE_BACK, "OK choose  Back"),
	.count = dev_count, .item = dev_item, .select = dev_select, .title = dev_title, .body = dev_body,
};

// ======================= A device the user didn't pair links =======================

// Pushed by ui_bt_tick while core/bt waits for the answer
// A device that can carry the Computer link is offered it here, so one answer does it all. It comes second: the cursor
// starts on Pair, so a habitual OK never gives a stranger the host link
static uint8_t ask_addr[6];	// the device the screen asks about: its rows are that one's

// Whether the question is still about the device the screen opened for
static bool ask_same(void)
{
	hal_bt_peer_t p;
	return bt_pair_request(&p) && memcmp(p.addr, ask_addr, sizeof ask_addr) == 0;
}

static bool ask_host(void)
{
#if CONFIG_BT_HOSTLINK
	hal_bt_peer_t p;
	return bt_pair_request(&p) && (bt_kind_can(p.kind) & HAL_BT_USE_HOST) != 0u && !bt_lacks(HAL_BT_CAP_DATA);
#else
	return false;
#endif
}

static bool ask_rows_host;	// the rows as the screen opened: an index keeps its meaning while the question shows

static uint16_t ask_count(void) { return ask_rows_host ? 3 : 2; }

static uint8_t ask_how(uint16_t i)
{
	return i + 1u >= ask_count() ? BT_PAIR_NO : i == 1u ? BT_PAIR_HOST : BT_PAIR_KIND;
}

static void ask_item(uint16_t i, ui_item_t *it)
{
	const uint8_t how = ask_how(i);
	str_copy(it->label, sizeof it->label, how == BT_PAIR_NO ? TR(BT_ROW_REFUSE_PAIR, "Don't pair") :
#if CONFIG_BT_HOSTLINK
		 how == BT_PAIR_HOST ? TR(BT_ROW_COMPUTER_LINK, "Computer link") :
#endif
		 TR(BT_ROW_ALLOW_PAIR, "Pair"));
}

static const char *ask_body(void)
{
	hal_bt_peer_t p;
	if (!bt_pair_request(&p))
		return NULL;
	sbuf_t b;
	sb_init(&b, body, sizeof body);
	// No name: what kind of device, and its address
	if (p.name[0] != '\0') {
		sb_str(&b, p.name);
	} else {
		sb_str(&b, kind_name(p.kind));
		sb_chr(&b, '\n');
		sb_addr(&b, p.addr);
	}
	sb_chr(&b, '\n');
	sb_str(&b, TR(BT_BODY_WANTS_TO_CONNECT, "wants to connect"));
	return body;
}

static void ask_select(uint16_t i, bool hold)
{
	(void)hold;
	if (!ask_same()) {
		ui_pop();	// another device's question now: the next tick asks it
		return;
	}
	const uint8_t how = ask_how(i);
	bool ok = bt_pair_answer(ask_addr, how);
	ui_pop();
	if (how != BT_PAIR_NO)
		ui_toast(ok ? TR(BT_TOAST_PAIRED, "Paired") : TR(TOAST_SAVE_FAILED, "Couldn't save: try again"));
}

// Back is no (the list then closes the screen); Home leaves the question for the next tick to bring back
static bool ask_key(const input_event_t *ev)
{
	if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS && ask_same())
		(void)bt_pair_answer(ask_addr, BT_PAIR_NO);	// another device's question now: only the screen closes
	return false;
}

const ui_scr_def_t ui_bt_ask_screen = {
	.name = "bluetooth-ask", .flags = SF_LIST, .prefix = TRN(BT_TITLE_PAIR_REQUEST, "Bluetooth Pairing"),
	.hint = TRN(BT_HINT_OK_CHOOSE_BACK_NO, "OK choose  Back no"),
	.count = ask_count, .item = ask_item, .select = ask_select, .body = ask_body, .key = ask_key,
};

// About once a second, after bt_tick: the question up while core/bt waits for the answer, down when the device left
bool ui_bt_tick(void)
{
	bool asking = bt_pair_request(NULL);
	uint8_t scr = ui_frame()->scr;
	if (scr == SCR_BT_ASK && !ask_same()) {
		ui_pop();
		return true;
	}
	hal_bt_peer_t p;
	if (asking && scr != SCR_BT_ASK && scr != SCR_EMERGENCY && scr != SCR_INCOMING_CALL && bt_pair_request(&p)) {
		memcpy(ask_addr, p.addr, sizeof ask_addr);
		ask_rows_host = ask_host();
		ui_push(SCR_BT_ASK, 0);
		return true;
	}
	return false;
}

#endif
