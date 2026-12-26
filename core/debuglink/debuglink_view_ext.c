// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The dmr_ext view section (docs/spec/debuglink.md 3.7): DMR emergency (core/dmr/dmr_emergency.h), the ETSI short
// data counters and settings (core/dmr/dmrDataService.h) and the hotspot's CW ID (core/radio/radio_hotspot.h). Apart
// from dmr_data so that section keeps fitting one reply.
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_DMR_DATA_CORE
#include "dmr/dmr_data_api.h"
#endif
#if CONFIG_DMR_EMERGENCY
#include "dmr/dmr_emergency.h"
#endif
#if CONFIG_HOTSPOT
#include "radio/radio_hotspot.h"
#endif

#if CONFIG_DMR_EMERGENCY
static const char *em_state_key(uint8_t s)
{
	static const char *const names[] = { "idle", "alarm", "hot_mic", "active", "failed" };
	return s < sizeof(names) / sizeof(names[0]) ? names[s] : "?";
}

static const char *em_mode_key(uint8_t m)
{
	static const char *const names[] = { "alarm", "alarm_call", "call" };
	return m < sizeof(names) / sizeof(names[0]) ? names[m] : "?";
}
#endif

void debuglink_view_dmr_ext(dl_text_t *t)
{
#if CONFIG_DMR_DATA_CORE
	dmrDataStats_t s;
	dmrDataSettings_t set;

	dmrDataServiceGetStats(&s);
	dmr_data_get_settings(&set);
	dl_text(t, "data.\1sms_format=%s\nradio_check_etsi=%u\ntms_built=%u\n",
		set.smsFormat == DMR_SMS_FORMAT_DEFAULT ? "auto" : set.smsFormat == DMR_SMS_FORMAT_ETSI ? "etsi" :
		set.smsFormat == DMR_SMS_FORMAT_ETSI_IP ? "etsi_ip" : "tms",
		set.radioCheckEtsi, (unsigned)CONFIG_DMR_TMS);
	dl_text(t, "data.etsi_\1sms_received=%u\nsms_sent=%u\nresponses=%u\n",
		(unsigned)s.etsiSmsReceived, (unsigned)s.etsiSmsSent, (unsigned)s.etsiResponsesReceived);
	dl_text(t, "data.\1ip_text_received=%u\nip_text_sent=%u\npt_active=%u\npt_yielded=%u\n",
		(unsigned)s.ipTextReceived, (unsigned)s.ipTextSent, (unsigned)dmrDataServicePassthrough(),
		(unsigned)s.ptYielded);
	dl_text(t, "data.emergency_alarms_\1heard=%u\nreceived=%u\nsent=%u\n",
		(unsigned)s.emergencyAlarmsHeard, (unsigned)s.emergencyAlarmsReceived, (unsigned)s.emergencyAlarmsSent);
#endif
#if CONFIG_DMR_EMERGENCY
	dmr_emergency_settings_t es;
	dmr_emergency_alert_t a;
	dmr_emergency_stats_t st;
	bool active = dmr_emergency_alert(&a);

	dmr_emergency_get_settings(&es);
	dmr_emergency_get_stats(&st);
	dl_text(t, "em.\1built=1\nstate=%s\nserial=%u\n", em_state_key(dmr_emergency_state()),
		(unsigned)dmr_emergency_serial());
	dl_text(t, "em.\1mode=%s\ndst=%u\ndst_private=%u\ntries=%u\nhot_mic_s=%u\netsi_fid=%u\nrx_tone=%u\n",
		em_mode_key(es.mode), (unsigned)es.dst, es.dst_private, es.alarm_tries, es.hot_mic_s, es.etsi_fid,
		es.rx_tone);
	dl_text(t, "em.\1alert=%u\nalert_kind=%s\nalert_src=%u\nalert_dst=%u\nalert_group=%u\n"
		"alert_pending=%u\nalert_serial=%u\n", active,
		a.kind == DMR_EMERGENCY_ALERT_ALARM ? "alarm" : a.kind == DMR_EMERGENCY_ALERT_CALL ? "call" : "none",
		(unsigned)a.src, (unsigned)a.dst, a.group, a.pending, (unsigned)a.serial);
	dl_text(t, "em.\1started=%u\nfailed=%u\nalarms_started=%u\nhot_mic_keyed=%u\nalerts=%u\n"
		"alerts_alarm=%u\nalerts_call=%u\ntones=%u\n", (unsigned)st.started, (unsigned)st.failed,
		(unsigned)st.alarms_started, (unsigned)st.hot_mic_keyed, (unsigned)st.alerts, (unsigned)st.alerts_alarm,
		(unsigned)st.alerts_call, (unsigned)st.tones);
#else
	dl_text(t, "em.built=0\n");
#endif
#if CONFIG_HOTSPOT
	radio_hs_cw_stats_t cw;

	radio_hs_cw_get_stats(&cw);
	dl_text(t, "hs.cw_\1requests=%u\nsent=%u\nrefused=%u\nlast_ms=%u\nwpm=%u\nactive=%u\n",
		(unsigned)cw.requests, (unsigned)cw.sent, (unsigned)cw.refused, (unsigned)cw.last_ms, cw.wpm, cw.active);
#endif
}
