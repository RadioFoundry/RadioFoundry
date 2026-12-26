// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The ui_svc.h calls for text messages, call alert and radio check, on the DMR data service's API
// (core/dmr/dmr_data_api.h, safe from any task). Its events are polled (dmr_data_serial) and handed to the UI as
// ui_notify events, which become banners. Built only with the data core; otherwise the weak stubs stay.
#include "config.h"

#if CONFIG_DMR_DATA_CORE
#include <string.h>
#include "ui_svc.h"
#include "dmr/dmr_data_api.h"
#include "codeplug/codeplug.h"
#include "hal_time.h"

static dmrDataMessage_t inbox_message;	// shared by the UI task; too big for its stack

uint32_t ui_svc_feat_data(void)
{
	return (CONFIG_DMR_SMS ? UI_FEAT_SMS : 0) | (CONFIG_DMR_SIGNALING ? UI_FEAT_SIGNALING : 0) |
	       (CONFIG_ZONE_SHARE ? UI_FEAT_ZONE_SHARE : 0);
}

static void contact_name(uint32_t id, bool group, char *out, size_t len)
{
	contact_t c;
	out[0] = 0;
	if (codeplug_contact_find(id, group, &c)) {
		strncpy(out, c.name, len - 1);
		out[len - 1] = 0;
	}
}

uint16_t ui_svc_msg_count(void)
{
	int n = sms_inbox_count();
	return (uint16_t)(n < 0 ? 0 : n);
}

uint16_t ui_svc_msg_unread(void)
{
	int n = sms_inbox_unread();
	return (uint16_t)(n < 0 ? 0 : n);
}

static void message_copy(ui_msg_t *out)
{
	memset(out, 0, sizeof *out);
	out->src = inbox_message.src;
	out->group = inbox_message.group;
	out->unread = inbox_message.unread;
	out->age_ms = hal_millis() - inbox_message.receivedAt;
#if CONFIG_YSF_GM
	if (inbox_message.format == DMR_SMS_FORMAT_YSF) {
		out->ysf = true;
		strncpy(out->name, inbox_message.ysf_call, sizeof out->name - 1);
		out->name[sizeof out->name - 1] = 0;
		strncpy(out->ysf_rid, inbox_message.ysf_rid, sizeof out->ysf_rid - 1);
		out->ysf_rid[sizeof out->ysf_rid - 1] = 0;
	} else
#endif
	{
		contact_name(inbox_message.src, false, out->name, sizeof out->name);
	}
	strncpy(out->text, inbox_message.text, UI_MSG_TEXT_MAX);
	out->text[UI_MSG_TEXT_MAX] = 0;
}

uint16_t ui_svc_msg_get(uint16_t i, ui_msg_t *out)
{
	if (!sms_inbox_get(i, &inbox_message))
		return 0;
	if (out != NULL)
		message_copy(out);
	return inbox_message.inboxId;
}

int ui_svc_msg_find(uint16_t id, ui_msg_t *out, bool mark_read)
{
	int i = sms_inbox_find(id, out != NULL ? &inbox_message : NULL, mark_read);
	if (i >= 0 && out != NULL)
		message_copy(out);
	return i;
}

bool ui_svc_msg_delete(uint16_t id)
{
	return sms_inbox_delete_id(id);
}

bool ui_svc_msg_send(uint32_t dst, bool group, const char *text)
{
	// A message to a person asks for the acknowledgment ("Delivered") where its format has one; a group message
	// can't. The format (ETSI IP text, ETSI short data or TMS) is the radio's setting (dmrDataSettings_t smsFormat)
	return sms_send(dst, group, text, !group, DMR_SMS_FORMAT_DEFAULT);
}

bool ui_svc_msg_reply(uint16_t id, const char *text)
{
	if (sms_inbox_find(id, &inbox_message, false) < 0)
		return false;
#if CONFIG_YSF_GM
	if (inbox_message.format == DMR_SMS_FORMAT_YSF)
		return ui_svc_ysf_send_sms(inbox_message.ysf_rid, inbox_message.ysf_call, text);
#endif
	return sms_send(inbox_message.src, false, text, true, (dmr_sms_format_t)inbox_message.format);
}

static uint32_t check_sent_ms;

_Static_assert((int)UI_ARS_OFF == (int)DMR_ARS_STATE_OFF &&
	       (int)UI_ARS_REGISTERING == (int)DMR_ARS_STATE_REGISTERING &&
	       (int)UI_ARS_REGISTERED == (int)DMR_ARS_STATE_REGISTERED &&
	       (int)UI_ARS_REFUSED == (int)DMR_ARS_STATE_REFUSED &&
	       (int)UI_ARS_NO_ANSWER == (int)DMR_ARS_STATE_NO_ANSWER, "ui_svc.h UI_ARS_*");

uint8_t ui_svc_ars_state(void)
{
	return (uint8_t)dmr_data_ars_state();
}

bool ui_svc_radio_check(uint32_t id)
{
	check_sent_ms = hal_millis();
	return dmr_signal_radio_check(id);
}

bool ui_svc_call_alert(uint32_t id)
{
	return dmr_signal_call_alert(id);
}

void ui_svc_poll(void)
{
#if CONFIG_DMR_EMERGENCY
	ui_svc_emergency_poll();
#endif
#if CONFIG_APRS_RX
	ui_svc_aprs_msg_poll();
#endif
#if CONFIG_YSF_GM
	ui_svc_ysf_msg_poll();
#endif
	// The event's own serial, not dmr_data_serial(): that one also moves when a message is read or deleted, and the
	// last event would come again ("Message from" over "Message deleted", with its tone)
	static uint32_t seen;
	dmrDataEvent_t d = dmr_data_last_event();
	if (d.serial == seen)
		return;
	seen = d.serial;
	ui_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.id = d.id;
	switch (d.kind) {
	case DMR_DATA_EV_SMS_RECEIVED: {
		ui_msg_t m;
		ev.kind = UI_EV_MESSAGE;
		ev.index = 0;	// the newest
		if (ui_svc_msg_get(0, &m)) {
			strncpy(ev.text, m.text, sizeof ev.text - 1);
#if CONFIG_YSF_GM
			if (m.ysf) {
				strncpy(ev.name, m.name, sizeof ev.name - 1);
				ev.name[sizeof ev.name - 1] = 0;
				ui_notify(&ev);
				return;
			}
#endif
		}
		break;
	}
	case DMR_DATA_EV_SMS_SENT:
	case DMR_DATA_EV_SMS_FAILED:
		ev.kind = UI_EV_MESSAGE_SENT;
		ev.ok = d.kind == DMR_DATA_EV_SMS_SENT;
		ev.index = (ev.ok && !sms_send_confirmed()) ? 1 : 0;	// on air, but nothing confirms delivery
		break;
	case DMR_DATA_EV_SMS_BLOCKED:
		ev.kind = UI_EV_MESSAGE_SENT;
		ev.index = 2;	// never on air: not "no answer"
		break;
	case DMR_DATA_EV_CALL_ALERT:
		ev.kind = UI_EV_CALL_ALERT;
		break;
	case DMR_DATA_EV_CALL_ALERT_ACKED:
	case DMR_DATA_EV_CALL_ALERT_FAILED:
		ev.kind = UI_EV_CALL_ALERT_RESULT;
		ev.ok = d.kind == DMR_DATA_EV_CALL_ALERT_ACKED;
		break;
	case DMR_DATA_EV_RADIO_CHECK_OK:
	case DMR_DATA_EV_RADIO_CHECK_FAILED:
		ev.kind = UI_EV_RADIO_CHECK;
		ev.ok = d.kind == DMR_DATA_EV_RADIO_CHECK_OK;
		ev.ms = d.atMs - check_sent_ms;
		break;
#if CONFIG_ZONE_SHARE
	case DMR_DATA_EV_ZONE_OFFER:
	case DMR_DATA_EV_ZONE_SENT:
	case DMR_DATA_EV_ZONE_FAILED:
		// ui_svc_zone.c fills these whole (the offer's text, a talkgroup's name)
		if (ui_svc_zone_event(d.kind, d.id, &ev))
			ui_notify(&ev);
		return;
#endif
	default:
		return;		// ARS changes and checks of us stay off the screen
	}
	contact_name(d.id, false, ev.name, sizeof ev.name);
	ui_notify(&ev);
}
#endif
