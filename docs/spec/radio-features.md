<!-- SPDX-License-Identifier: MIT -->

# Everyday radio features

Scan, the FM transmit extras, beeps and power management in the radio core. Code: `core/radio/scan.c` (the scan
engine, pure), `core/radio/beep.c` (beep patterns and synthesis), `core/radio/vibe.c` (vibration patterns),
`core/radio/battery.c` (battery levels, the backlight helper), all glued into `core/radio/radio_sm.c`; board hooks in
`hal/hal_radio.h` (`tx_tone`, `tx_dtmf`, `rx_sleep`, `mic_gain`, `ref_trim`) and `hal/hal_power.h` (`mic_level`, `vibrate`). Build switches: `docs/build-config.md`. Debug link: the `features` view section
and RADIO ops 20-24 (`docs/spec/debuglink.md` 3.7, 3.8). Host tests: `tests/host/radioFeaturesTest.c`; HIL tests:
`tests/hil/test_radio_features.py`.

## 1. Settings

The radio core keeps one `radio_settings_t` (`core/radio/radio.h`). It loads it from the settings store at
start-up (the `rs_*` fields, `settings-store.md` 3) and saves every change made with `radio_set_settings()`, so the
settings screen hands the whole struct over on a change and reads it back with `radio_get_settings()`. The debug
link's SETTING op goes through `radio_set_settings()` too, so its changes are saved.

Every caller reads the struct, changes its own fields and sets it again. The settings screen reads it afresh for each
change, so a change made elsewhere (the debug link, a host, the radio core) is kept. Until the radio task has taken
in the last `radio_set_settings()`, `radio_get_settings()` answers with those settings, not the ones in force. A run of
quick changes therefore never reads back a value from before its own last change.

| Setting | Default | Meaning |
|---|---|---|
| `tot_s` | 180 | the radio's TX time-out, for channels whose own (codeplug) value is 0; 0 = none |
| `tot_warn_s` | 10 | warning beep this long before the time-out; 0 = none |
| `bcl` | off | busy channel lockout on FM: off, carrier (anything heard), wrong tone (a carrier without our RX tone) |
| `roger_beep` | off | FM: a 1200 Hz + 900 Hz tone pair (100 ms each) at the end of each transmission (the default of the end tone, 4.3) |
| `tx_inhibit` | off | refuse every transmission (`tx_deny=inhibit`) |
| `scan_resume` | carrier | time (move on after `scan_hold_s` on a signal, or when it ends), carrier (move on `scan_delay_ms` after it ends), stop (the scan ends on the first signal) |
| `scan_hold_s` | 5 | time mode's hold |
| `scan_delay_ms` | 2000 | wait after a signal ends before moving on (a pause between overs) |
| `scan_dwell_ms` | the board's dwell (150) | stored and shown only: the scan uses its board's dwell (`RADIO_SCAN_DWELL_MS`, below), so a board's measured value reaches radios whose settings were saved before it |
| `scan_priority` | off | zone scan: the start channel again after every 2 others |
| `scan_beep` | off | a short beep when the scan stops on a signal |
| `dual_delay_ms` | 1000 | dual watch on one receiver: its wait after a signal ends, in place of `scan_delay_ms` (0-10000; section 2.1) |
| `beep_level` | 50 | 0 (silent) to 100: the loudest a beep gets (section 4) |
| `key_beep` | on | `radio_req_beep(BEEP_KEY)` sounds |
| `talk_permit` | on | DMR: the talk permit tone when the voice goes on air, or just before on boards with `CAP_BEEP_NOT_ON_AIR` (4) (stored as `SETTINGS_RS_NO_TALK_PERMIT` in `rs_flags`, 0 = on) |
| `sig_dmr[3]`, `sig_fm[3]` | default | signaling tones (4.3): where the start of transmission, end of transmission and reception end tones sound, in DMR and in FM: default, off, speaker, on air, speaker + air |
| `sig_hz[3][10]`, `sig_ms[3][10]` | none | signaling tones: each event's chain of ten steps, a frequency in Hz (a multiple of 10) and a length in 10 ms (a step of length 0 ends the chain; no step = the event's standard sound) |
| `vox` | off | off, on channels whose codeplug entry allows it, on every FM channel (CONFIG_VOX) |
| `vox_level` | 5 | sensitivity 1 (loud voice needed) to 10 |
| `vox_tail_ms` | 1500 | stays keyed this long after the voice stops |
| `rx_save` | 0 (off) | receiver battery saving: sleep 200, 400 or 800 ms per 125 ms awake (1-3; 125 ms gives three squelch readings, so a wake hears a DMR portable's carrier, on one slot of two). A carrier heard in a listen window that the RX tone holds back keeps the receiver awake while it lasts: the tone detector takes longer than a window to report |
| `rx_save_idle_s` | 10 | battery saving starts after this long without activity |
| `battery_off_s` | 0 (never) | switch off after this long with the battery critical |
| `backlight_dim_s`, `backlight_off_s` | 30, 120; both 0 on a radio with no battery | for the UI's backlight policy (`radio_backlight_pct`, 5.3). A radio on a fixed supply (`CAP_NO_BATTERY`) leaves its screen on: it is read at a glance rather than operated, and has no battery to save. Either way the user sets the times in Settings > Display > Backlight Dim/Off |

TX time-out: one implementation for FM and DMR. A channel's codeplug `tot_s` wins; 0 there means the radio's
`tot_s`. The value in effect is `tot_s` in the core view, and the DMR call stack gets the same value. Open-firmware
codeplugs that wrote 0 for "no time-out" now get the radio's.

## 2. Scan (CONFIG_SCAN)

Requests: `radio_req_scan(cmd)` with stop, zone, VFO, dual, cancel, nuisance or toggle; `radio_req_scan_vfo(lo, hi)`;
`radio_req_scan_dual(pos)`; `radio_req_dual(ref, sel)` (2.1). The view shows `scan` (off / zone / vfo / dual), `scan_phase` and `scan_skipped`; the
tuned channel or frequency is the core view's as usual.

- **Zone scan** visits the current zone's channels in order, from the one it started on, skipping empty positions and
  channels marked "zone skip" in the codeplug. FM, DMR, P25, NXDN and YSF channels mix freely: each stop tunes the
  channel as a channel change would (P25, NXDN, YSF: the engine starts there). Left out: parked channels, P25 trunked
  channels, and NXDN channels at a rate the board can't receive ([p25.md](p25.md) 7.1, [nxdn.md](nxdn.md) 6.4).
- **VFO scan** steps the VFO frequency by its step from `lo` to `hi` and wraps. Without a range it sweeps the board
  band the VFO frequency is in. Both ends must be in one band, at least one step apart.
- **Dual watch** alternates between two channels, skip flags ignored (2.1). `radio_req_scan_dual(pos)` (the debug
  link's) watches the current channel and position `pos` of the current zone. The UI on top of it (A and B, the
  screens, the keys) is in [dual-watch.md](../ux/dual-watch.md).
- **Priority** (zone scan): the start channel again after every 2 others.

Each stop lasts the dwell, 150 ms from the retune. Its first 50 ms are the settle: readings then belong to the previous
frequency and are ignored. A signal is "active" when FM squelch opens (with the RX tone if the channel needs one) or DMR plays a call (`dmr.state` rx).
A carrier that isn't active yet earns a probe: 350 ms on FM channels that need a tone (CTCSS detection takes 100 to
250 ms), 700 ms on DMR; other FM channels move on at once. These are defaults, as overridable board defines
(`SCAN_SETTLE_MS`, `RADIO_SCAN_DWELL_MS`, `RADIO_SCAN_FM_PROBE_MS`, `RADIO_SCAN_DMR_PROBE_MS`,
`RADIO_SCAN_AIR_PROBE_MS`): a board whose receiver was measured on the SDR bench overrides them in its `board.mk`. A value is
measured, not estimated: the least that catches every call, most of them on the scan's first visit after the key-up,
plus a margin. It may be slower than the default where the board's receiver decodes more slowly. The scan polls the
receiver every 25 ms, so a dwell ends on the poll after it: 55, 60 and 75 ms cost the same. On DMR a carrier is the noise reading at the squelch level
or the signal strength at the DMR scale (level 1 above -112 dBm, 3 dB a level: -100 dBm at the default level; some
receivers' noise reading doesn't follow a DMR signal, [gotchas](gotchas/17-scan.md) 17.3). Level 1 is also at least 6 dB above
the floor: the lowest strength read past the settle on the last 8 stops (the first stop has none), since a strength
reading that isn't calibrated can sit above the scale on an empty channel ([gotchas](gotchas/17-scan.md) 17.4). A carrier seen in the last 150 ms still counts (direct
mode is on air 30 ms in every 60, and the noise reading drops between bursts), and once the modem delivers bursts with
the channel's color code since the stop's settle ("sync", from `dmr_call_last_activity`, a late entry still waiting for
its LC included) the probe lasts up to 1.5 s: a call already in progress is taken from its embedded LC, which needs the
next complete superframe at best and the one after it when the modem's sticky LC equals this call's (about 1.1 s from
the retune). Each DMR stop on a new frequency restarts the modem's receiver, so it searches from the retune and not on the
last transmitter's slot timing ([gotchas](gotchas/17-scan.md) 17.2). A call known not to be for us (another talkgroup) ends
the probe. P25, NXDN and YSF stops read a carrier as DMR does, probe up to 700 ms for a call of the channel's NAC, RAN or DG-ID,
up to 1.5 s while its squelch waits for a field (a late entry's talk group or group), hold on a call that plays and
move on from one that doesn't ([p25.md](p25.md) 7.1). Digital monitor on when a zone or VFO scan starts (the hear-all latch, [dmr-voice.md](dmr-voice.md) 1) stays on
at every stop (`hear_all_latch` in the view), so a call to any talkgroup is played and holds the scan; the channel the
scan ends on, by STOP, CANCEL or PTT, keeps it latched. Toggling it during the scan turns it on or off for the rest of
the scan. Dual watch doesn't carry it. Empty channels still move on after the dwell.

The screen follows the stops: while a zone or VFO scan runs and the light is on, the UI task looks for a new one every
20 ms (`gfx_idle_ms`), not every 100 ms. That wait and the redraw have to fit in a dwell, or the screen skips stops.
While the scan moves, only a new stop (another channel or frequency) redraws. Other changes, such as the meters, go out
with the next stop, or after 500 ms when the stops are slower (`gfx_redraw_now`). A scan that holds a signal or pauses
redraws as usual.

**A mixed frequency.** A zone may hold an FM channel and digital channels (DMR, P25, NXDN, YSF) on one receive frequency.
A digital signal can open the FM squelch, and a scan that held the FM stop would sit through the call there and never
reach the channel that plays it. So before an FM stop holds, the scan checks the zone's digital channels on that
frequency in zone order, each as a stop with its usual probe (`scan_mixed` in `radio_sm.c`). A call there holds it.
A stop that heard its own mode (a call not for us included) ends the check, and the sweep goes on from where it was.
When none heard its mode, the signal was FM: the scan goes back to the FM stop, which holds this time. Trunked
channels are not stops (above), so they are never checked.
The view counts the stops probed (`scan_probes`) and those with sync (`scan_synced`) for each scan. Active: the scan holds
(`scan_phase=hold`), then follows `scan_resume`; after the signal ends it waits `scan_delay_ms` (`resume`) and picks
up again if the signal comes back. MONITOR held pauses the scan (`paused`).

Stopping: STOP stays where the scan is. CANCEL goes back to the starting channel or frequency. PTT on a held signal
stops there and talks back on it; PTT while still searching goes back to the start channel and transmits there. A
channel, zone, VFO or frequency change by the user ends the scan where the user put it. **Nuisance delete** skips
the current channel (VFO: frequency, up to 8) until the scan ends, and moves on (not in dual watch). A scan starts
only when there is another channel to go to; it does not run in hotspot mode or while transmitting.

### 2.1 Dual watch

On a radio with one receiver, dual watch alternates it between two channels with the scan's timing (a pseudo dual
watch), but its own dwell (`RADIO_DUAL_DWELL_MS`): 150 ms, or the board's scan dwell if that is longer. A board's
measured dwell is for scan stops, and a shorter one wasn't checked for dual watch. A radio with a second receiver (2.2)
hears both at once. `radio_req_dual(ref, sel)` names the two, A and B: each a
channel (zone index and position, any zone) or a VFO with its own settings. `ref[sel]` is the selected channel.
`NULL` stops the watch on the selected channel. The view shows `scan=dual`, and the tuned channel as usual: its
`zone_index`, `zone_pos` and zone name, or `vfo=1` and `vfo_index`, so the screens can tell which of the two the
receiver is on. A tune closes the speaker before the receiver leaves the channel, so a hop from an open squelch never
plays the new channel's noise.

There are two VFOs, so each channel can have its own: a VFO ref's `pos` says which (0 or 1). The radio core keeps
the one in use in `vfo_ch` and the other in `vfo_other`; a hop to a VFO pane swaps them first. Both are saved, with
the one in use (`settings-store.md` 3, second VFO). Outside dual watch the VFO key opens the one last used. Copy to
VFO during the watch copies into a VFO the other channel isn't on: the one last used, else the other.

| Event | What happens |
|---|---|
| Start | Refused when both name the same channel, or one can't be read (an empty position, no such zone, a build without a VFO). The receiver listens where it is when that is one of the two, else it tunes the selected one |
| The same pair again | Only the selection changes: no retune, the stop goes on (cheap; the UI asks again on every change) |
| A new pair | The receiver stays where it is when that channel is still one of the two (a call it holds too), else it tunes the selected one |
| A signal | Holds the receiver as in a scan, then the wait (`dual_delay_ms`, below). Resume mode stop counts as carrier: a signal never ends the watch |
| The wait after a signal | The receiver stays on that channel for the reply, and after each dwell there looks at the other channel for one dwell (squelch shut). A call found there sets its bit in the view's `dual_busy` (the pane shows Busy) and is not played or held. On FM a carrier is a call. On DMR it takes bursts other than idle ones and terminators (a repeater's call hang repeats the finished call's) on the channel's color code and timeslot, on P25, NXDN and YSF a call of the channel's NAC, RAN or DG-ID, and none of them a call decided against: a repeater's carrier between calls sets nothing. A modem reports a call it hasn't joined as activity (`DMR_EV_ACTIVITY`, [dmr-modem.md](dmr-modem.md)), with its slot. Through a repeater a slot the CACH hasn't named yet counts for no slot. A DMR look that hears a carrier or a burst of the channel's color code (idle ones too), or a P25, NXDN or YSF look that hears a carrier, stays until it decides for a call or against one, up to `SCAN_SETTLE_MS` + `RADIO_DUAL_DECIDE_MS` (650 ms) and never past a dwell before the wait ends: some modems find a call in progress only at its next voice sync or embedded LC, a superframe and a slot in, and the other modes' frame syncs come further apart than a look is long. An idle repeater so costs the selected channel up to that long per look. A look can still miss a call in progress, when the modem doesn't find it within the look. After the look the receiver goes back and the wait goes on. A look starts only if a look and a dwell back fit in what is left of the wait. When the wait ends the watch alternates again, so a busy channel is held then. The bit stays while the looks hear a carrier there, since a look is shorter than a DMR superframe and can miss a call that goes on. The first look of each wait needs the call itself: the call that set the bit may have ended during our transmission or a hold, with the repeater's carrier still up. A look that hears no carrier, or a call decided against, clears it, as does the watch's own hop to that channel and a stop. A hold (a signal, the DMR reply window) has no looks |
| Signal level | On one receiver the view's `rssi_dbm` is the selected channel's, read while the receiver is there and past its settle (`SCAN_SETTLE_MS`), and the other channel's only while a signal holds the receiver there. Where the wait has no looks (a second receiver that only senses, or a build without `CONFIG_DUAL_WATCH`), the wait after that signal shows the other channel's too. The floors of two channels can be 10 dB apart, so the meter would jump at every hop. Squelch, scan and roaming use the receiver's own reading |
| DMR reply window | Holds the selected channel while it runs (PTT talks there). On the other channel it doesn't |
| PTT | Tunes the selected channel first if the receiver is on the other, and transmits there. The watch goes on: after the transmission (DMR: after its tail) the selected channel waits (`dual_delay_ms`, with looks at the other), and a reply holds it |
| Monitor down | Tunes the selected channel first if the receiver is on the other, then acts as without the watch (FM: squelch open; DMR: digital monitor on the release; P25, NXDN, YSF: nothing more). The watch pauses there while the key is held, except on DMR |
| Power, squelch, Clear changes, a talk target or hear all (`RREQ_POWER`, `_SQUELCH`, `_CLEAR_TEMP`, `_DMR_TARGET`, `_DMR_CONTACT`, `_DMR_CALL_BACK`, `_DMR_TARGET_CLEAR`, `_DMR_HEAR_ALL`) | Tunes the selected channel first if the receiver is on the other, then applies the change there. The watch goes on |
| Each hop | The channel the receiver leaves keeps its changes for now (power, squelch, bandwidth, mode, color code, timeslot, tones, the manual talk target, hear all; `dual_keep[]`), and the channel it tunes gets its own back. A pair with a new channel drops that channel's; a stop drops both |
| A channel, zone, VFO, tone, bandwidth, mode, timeslot or color code change | Ends the watch on the selected channel, then applies the change there. The UI then asks for the watch again with the new channel (dual-watch.md 5) |
| Hotspot mode | Ends it where the receiver is |
| `radio_req_scan` stop, cancel or toggle (the debug link) | Ends it on the selected channel and counts it in the view's `dual_stops`: the UI takes it as the user's stop and doesn't start the watch again. The radio has stopped already, so the UI asks for nothing and takes on a watch started right after it at once |
| `radio_req_dual` with the same pair and the other selected (the debug link's select) | The view's `dual_sel` changes; the UI follows a change it didn't ask for, so the next channel, zone or VFO request changes that channel |
| A VFO request, a frequency or Copy to VFO with a channel selected | The selected channel goes into a VFO the other channel isn't on: the one last used, else the other one |
| Typed frequency on a selected VFO pane | OK or # commits it to that pane, even while the receiver listens on the other pane. # opens the dual watch actions only when no frequency is being typed |
| Power off | The saved position is the selected channel's, wherever the receiver is: the radio powers up there |

`radio_get_dual()` returns the pair, the selected one and the one the receiver is on (the debug link's `dual.a dual.b
dual.sel dual.at`, [debuglink.md 3.7](debuglink.md#37-get_view)); the view's `dual_busy` is `dual.busy`. `radio_get_vfo(index)` returns a VFO's settings while something else is tuned (a VFO pane). Built without `CONFIG_DUAL_WATCH`
only the debug link's dual watch is left: two channels of the current zone, and PTT ends it as it ends any scan.

A P25, NXDN or YSF channel (a stored one, or the VFO in that mode) can be either side. The scan's rules apply to it (2):
it is one only where the board receives that mode at the channel's rate, never as a trunked channel, and a look there
starts its engine, probes a carrier for up to 700 ms and holds for a call that plays. The air interface runs one engine
at a time, so with two air modes on the two sides (P25 and NXDN, say) each hop stops one engine and starts the other.
The UI refuses a trunked channel (P25 or Tier III) and one outside the bands (6.2.2) at once, and a start from the Dual
watch key or tile doesn't use one it remembers or finds itself: when the last B (or the last A, taken when the radio is
on the last B) is trunked, outside the bands or can't be read, B is the next channel that can be watched. A mode the
board can't receive is refused by the radio core, and the watch doesn't start. The panes name the mode and show no tone
or bandwidth for it. They show the caller of a YSF call, not of a P25 or NXDN call. A Tier III system that starts while
the watch runs (the debug link's system) ends the watch on the selected channel, as a stop the UI follows: a look at
the other channel would tune the radio off the system and stop it, and the radio comes back to the selected channel
when the system stops.

### 2.2 A second receiver

A board with a second receiver sets `board.rx2` (`hal/hal_rx2.h`; a second SoC, over the link in
[rx2-link.md](rx2-link.md)). In dual watch the main receiver then stays on the selected channel and the second one gets
the other. Nothing alternates, and the scan's hold and resume timing aren't used. It takes FM and DMR only: when the
channel not selected is P25, NXDN or YSF, the main receiver alternates as in 2.1. The view's `rx2` is 1 while this is
so (the debug link's `dual.both`).

A single frequency repeater's role takes the second receiver on a radio whose modem hears through its own transmissions
([sfr.md](sfr.md) 3 item 8). The role waits while dual watch runs, so the two never share it.

| Event | What happens |
|---|---|
| Start, a new pair, a new selection | The second receiver gets the channel not selected: its frequency, mode, bandwidth, RX tone and squelch level (the channel's own, else the radio's default; not a change for now); DMR: color code, timeslot, our ID, the talk group and the RX group list's groups (up to 16). The main receiver tunes the selected one |
| Its settings change (a codeplug edit, the default squelch) | Sent again every 2 s; the link drops repeats |
| Audio | The selected channel's always wins. The second receiver has the speaker only while the main one plays nothing (FM squelch closed, no DMR call) and the radio isn't transmitting |
| PTT | On the selected channel, where the main receiver already is. The second receiver keeps listening; its audio is muted while the radio transmits |
| It only senses its channel (`rx2_status_t.sense`: a DMR channel on a board with one DMR decoder) | It reports a carrier there as `active`. While the selected channel is quiet (no signal or call, no DMR reply window, monitor off), a carrier there moves the main receiver to it to decode: a look, which runs as on one receiver (2.1): the scan holds the call and waits after it, then the main receiver goes back. The board can make the move without a retune (the DMR decoder switched to the second receiver's signal). A look that found no call for us is repeated only after the carrier drops or 5 s. During a look the main receiver doesn't look back at the selected channel |
| Talk back (the UI setting, [12-scan.md](../user/12-scan.md)) | A call that ends on the other channel makes it the selected one, so the main receiver retunes there, the second receiver gets the old channel, and PTT answers on the new one. The second receiver never transmits: `hal_rx2_t` has no transmit call, and a receive-only SoC's bands are all `tx = false` |
| It doesn't answer, or isn't on its settings 1.5 s after them | The core falls back to alternating the main receiver (2.1) and tries the second receiver again every 10 s. PTT, a new selection and talk back work as in 2.1 meanwhile |
| The watch ends | The second receiver stops and its audio goes off |

`ui_svc_receivers()` is 2 on such a radio, and `ui_svc_dual_rx(pane)` reports each pane's own receiver while the
second one has its channel: the dual watch screens then show a call on each pane at once.

### 2.3 Crossband repeat (CONFIG_CROSSBAND)

With dual watch on two receivers (2.2), what one channel hears is sent on the other, both ways, one at a time. Code:
`core/radio/xband.c` (when to key), the crossband block of `core/radio/radio_sm.c`, `drivers/audio/relay_dsp` (the audio).
A board takes part with `hal_rx2_t.relay`: the second receiver goes on receiving while the radio transmits, and its audio is what is sent.
Between two DMR channels it needs `hal_rx2_t.duplex` and a modem that receives while it sends, between an FM and a DMR
one `hal_rx2_t.voice`, see below.

| Rule | Behavior |
|---|---|
| Where | Dual watch on, both channels FM, one on each side of 300 MHz, or both DMR, on one band or two, or one FM and one DMR, on two bands, both receivers up. Otherwise it waits (`xband.state` 0) |
| Modes | Off, On, Tones only: then only a channel with an RX tone is relayed, so a stray signal keys nothing. RAM only: off at power-on, and when dual watch ends |
| Keying | A relay is a PTT on the selected channel: its power, TX tone, transmit checks and time-out (180 s at most) hold. A call on the selected channel is relayed after the two receivers swap channels, and the selection stays there |
| Start | A signal 8 dB under the noise reading that opens the squelch: after 150 ms. A weaker one: after 1 s |
| End | 300 ms after the signal ends. After 1.2 s when it had been weak for 400 ms, so a fading signal doesn't key the radio on and off |
| After a relay | Its transmit channel isn't taken for 1.5 s: a far repeater's hang time would be relayed back. A hang time longer than that still is |
| Time-out, refused key | The channel is locked out until it has been quiet for 2 s |
| The operator's PTT | Ends a relay or an ID at once and talks with the microphone. Crossband goes on after it |

The audio: 300 to 3000 Hz, so the source's sub-audio isn't sent on. The peaks are brought to one level, two thirds of the
most the path sends. It is sent 80 ms late, so the squelch has shut before its noise would go out.

**Between two DMR channels.** The single frequency repeater's runner ([sfr.md](sfr.md) 3 item 8, `CONFIG_SFR`) on two
frequencies: the voice goes out as it was heard, bit for bit, about half a second later, with the talker's ID and
talkgroup. What differs from FM:

| Rule | Behavior |
|---|---|
| Channels | On two bands or on one, 12.5 kHz apart at least. Both in direct mode (no offset) with the same color code: the modem has one color code for both ways. Not trunked. A repeater's channel is not possible: its slots would have to be kept |
| Modes | Off and On. DMR has no tones; the color code does that job, so Tones only is On |
| Start | A carrier for 80 ms, not a call decoded: nothing is sent before there is one, and the sooner the runner listens, the less of the call is lost: 0.24 or 0.6 s of its voice, measured, by which superframe the modem finds first. The dual watch's looks (2.2) don't run meanwhile |
| No call in it | Another color code, or no DMR: given up after 1 s, and that channel waits until it has been quiet for 0.5 s |
| End | After the call and its two terminators. The other channel is heard again at once; the one just sent on after 0.3 s. A call that starts while the last one is still being sent is taken up after it: one 0.3 s behind it on the same channel lost its first 1.7 s, an answer from the other channel after 0.2 s its first 1.3 s. An answer after about a second loses the usual 0.6 s |
| Slot timing | On two bands the modem's own clock (`sfrConfig_t.otherBand`): there is no talker to fit between. On one band our bursts go between the talker's, as the single frequency repeater's do (`hal_rx2_t.duplex`): the second receiver doesn't have to hear a weak station through our own transmitter |
| Both channels hear something | The one heard first, as with FM. But a strong station is heard on a near channel too: a carrier 15 dB weaker than the other one's counts for nothing, unless the stronger one was given up on |
| Not repeated | A call encrypted frame by frame (AES, ARC4), as with the single frequency repeater |
| Text and data | Repeated as the single frequency repeater does. An answer from the far side comes after the relay has ended, so a confirmed message may be sent more than once |
| Callsign ID | In FM on the DMR channel's frequency, as the single frequency repeater's |

**Between an FM and a DMR channel.** A modem with its own vocoder encodes what the second receiver hears in FM, and its
decoded voice modulates the transmitter in FM. No voice passes through the MCU.

| Rule | Behavior |
|---|---|
| Channels | On two bands. The DMR one in direct mode, not trunked. The FM one with no TX tone: nothing makes one on this way out |
| Tones only | Holds for the FM channel. The DMR one has its color code and talkgroups |
| FM to DMR | A PTT on the DMR channel with the second receiver's audio (`hal_rx2_t.relay`): the call goes out with this radio's ID, as FM carries none, on the channel's talkgroup, and encrypted if the channel is. Start and end as between two FM channels; nothing is sent of what is heard with the squelch shut |
| DMR to FM | A call the radio would play: the channel's talkgroup, receive list, color code and slot. Dual watch's look (2.2) takes the main receiver to it, and `hal_rx2_t.voice` sends FM while the reception goes on (`RS_RX`, both LEDs). The core makes the transmit checks for the FM channel before and during it, and holds the time-out |
| Not sent in FM | Private calls and encrypted ones, with a key or without. One that turns out encrypted is dropped at once |
| End of a DMR call | 100 ms after the call stack has ended it, and the main receiver is back on the FM channel at once, not after the watch's wait |
| Selection | Best on the FM channel: dual watch then listens as a DMR call needs it. With the DMR channel selected a call there first swaps the two receivers and loses more of its start. After each relay the selection is as it was |
| After a relay | The FM channel isn't taken for 1.5 s, the DMR one for 0.3 s |
| Text and data | Not relayed |

**Callsign ID.** Morse, on each channel the relay transmitted on, 2 s after the talk ends and then at the interval while
there is new traffic (`radio_cwid.h`, as the SFR repeater's: [sfr.md](sfr.md) 4). The interval is the same stored setting,
`sfr_cwid`, off by default. The text is the radio name's callsign; without one the menu refuses it. It never goes out over
a signal on either channel, and switching crossband off sends no last one.

Debug link: RADIO op 46, view section `audio` (`xband.*`), [debuglink.md](debuglink.md). Tests: `xbandTest` (the
decisions), `relayDspTest` (the audio), `radioFeaturesTest` (`test_xband`), `uiFlowTest` (the menu); for DMR `radioCoreTestModemVoice` (`test_modem_voice_xband`) and `sctRepeatTest`
(`test_crossband`); for FM and DMR `radioCoreTestModemVoice` (`test_modem_voice_xband_mixed`).

## 3. FM transmit extras

### 3.1 Busy channel lockout and TX inhibit

`tx_check` refuses PTT, before keying: TX inhibit (`inhibit`), a critical battery (`battery`, 5.2), busy channel
lockout (`busy`; carrier = squelch open or noise below the open threshold; wrong tone = that, while the channel's RX
tone is not decoded). The deny beep sounds, except for `busy`; the state is `tx_denied` until PTT is released. A
busy refusal is quiet so the call being received is heard in full: no deny beep (FM and DMR), and on FM a reception
that was playing plays on while PTT is held (`deny_rx`), until the squelch would have closed. After the release it is
an ordinary reception again, its RX tone still counted as heard.

The squelch is asked as PTT goes down, before the reception is ended for the key-up: it holds open above the line it
opens at and through a voice peak, so the last noise reading alone would miss a call that is playing. Squelch level 0
is always open and is no sign of a carrier: there the noise reading decides alone, against the default level's
threshold.

TX inhibit, a critical battery and a hardware option still to be set or applied hold for every transmission, not only
PTT: `key_tx`, which every keying goes through (the list below), refuses them too. What the radio sends by itself
(DMR replies, trunking signaling, hotspot bursts, the CW ID, APRS beacons) is then not sent. The hotspot's keying,
armed between bursts, is dropped when TX inhibit is set and armed again when it is cleared.

The test TX limit (`core/radio/tx_limit.h`, built with `CONFIG_DEBUGLINK`) is a limit a test harness sets over the
debug link (RADIO op 35, [debuglink.md](debuglink.md) 3.8): block every transmission, or allow only a list of up to 10
frequencies. It lives in RAM and is never saved, so a restart clears it; the TX inhibit setting is saved and is left
alone. The radio core checks it wherever it keys the transmitter (`key_tx`: PTT, DMR data and replies, roaming probes,
APRS beacons, the SFR repeater role, the hotspot, the CW ID), against the frequency it is about to key on. PTT is denied
as by the TX inhibit (`inhibit`); what the radio sends by itself is not keyed and counted (`txlim.refused`). A
transmission already on air when the limit is set goes on until it ends. The HIL harness uses it to keep each test on
the rig's transmit frequencies (`tests/hil/README.md`, "Transmit frequencies").

### 3.2 Time-out warning

`tot_warn_s` before the time-out the TOT warning beep sounds once in the speaker (FM and DMR; the view's
`tot_warning=1`). At the time-out the transmitter goes off, `tx_deny=timeout` until PTT is released.

### 3.3 Roger beep and 1750 Hz burst (CONFIG_FM_TX_TONES)

Both go out over the air through the board's `tx_tone(hz)` hook: an audio tone into the modulator in place of the
microphone. Roger beep: at PTT release the radio stays keyed for 1200 Hz then 900 Hz, 100 ms each (`roger=1`), then
unkeys; PTT again during the beep cancels it and the transmission goes on. Tone burst: `radio_req_tone_burst(true, max_ms)`
keys up if needed and sends 1750 Hz until `false` or until `max_ms` has passed (repeater access); `tone_burst=1` in
the view. The debug link always gives a limit (at most `INPUT_INJECT_MAX_MS`), so a lost "off" unkeys as the "off"
would; 0 means no limit but the TX time-out. A board without
`tx_tone` gets neither.
The debug link's `DL_OP_TONE_BURST` now gives the error beep when refused on a DMR channel, in hotspot mode or
without `tx_tone`, instead of silently doing nothing.
A debug-link burst requested during the roger beep tail after PTT release now re-keys, cancels the roger beep and
owns the transmission until burst off, the host deadline or the TX time-out.

The **Tone burst** side-key press function sends raw down/up requests (`radio_req_tone_burst_key`). The core starts
1750 Hz on down and holds it for at least `RADIO_BURST_MIN_MS` (1000 ms). A tap releases at that minimum; a longer
hold ends on up. The 10 ms radio tick ends a released timed burst. From receive it keys and unkeys through the usual
TX checks (including TX inhibit and RX-only); DMR, hotspot and boards without `tx_tone` refuse with an error beep.
During PTT it replaces the mic, then restores it while PTT keeps the transmitter keyed. Releasing PTT during the
burst stops the tone and unkeys, without a roger beep. PTT pressed during a burst takes over the transmission.
There is no duration setting or host deadline for the side key; the TX time-out still applies.
The debug link's explicit on/off request keeps its `max_ms` limit. A new burst starts with only its own timing;
an on/down request while a burst is already sounding does not restart it or change its deadline.
A side-key up releases only its own burst or TX denial; down/up during a host burst leaves that burst running.
Power-off cancels a held or timed burst and unkeys without a roger beep before shutdown waits.
VOX cannot release during a burst; its full quiet tail starts after the burst ends.

A channel can send the burst by itself (`channel_t.tone_burst`, the channel editor's **Tone burst** row; stored in SFR
byte B bit 6, [open-firmware-cps.md](open-firmware-cps.md) 7.3.3). Each PTT key-up on it opens with one timed burst,
as the side key pressed during PTT: 1750 Hz for `RADIO_BURST_MIN_MS`, then the mic. Only a PTT press that keys the
transmitter starts one: not a press during a transmission, not VOX, the side key or the debug link. FM channels
only, never the VFO, DMR or hotspot mode, and nothing on a board without `tx_tone`. A board whose `tx_tone` refuses
the tone gives the error beep and the transmission goes on.

Why 1 s: the [UK repeater access standard](https://www.ukrepeater.net/access.htm) accepts 1750 Hz +/- 25 Hz
after 200-400 ms, and some decoders need 500 ms; a 1 s minimum exceeds both. Once open, a repeater stays open on
carrier through its hang time, so one burst opens a contact.

The board restores the microphone path on `tx_tone(0)` and on every return to receive. An AT1846S board makes the
tone with the voice source select (tone 1, tone 2 or both) in place of the microphone. Verified on air on an HR_C6000 + AT1846S board (HIL 2026-10-10): the burst, the roger beep and APRS
AFSK (`docs/testing/on-air-coverage.md`).

### 3.3a DCS turn-off tail (CONFIG_SUBTONE)

A DCS transmission ends with the turn-off code: 134.4 Hz (the DCS bit rate) as a steady tone in place of the code.
Receivers set to the code close their squelch on it while the carrier is still up, so they don't play the noise burst
of the carrier dropping.

| Step | Behavior |
|---|---|
| PTT release (after the roger beep, if on) | the core calls the board's `tx_tail(true)`. True: the radio stays keyed `RADIO_SUBTONE_TAIL_MS` (300 ms), then `tx_tail(false)` and unkeys. False (no DCS, or no tail on the radio): unkeys at once |
| Microphone during the tail | off: PTT is up. Each board's `tx_tail` turns it off and back on |
| PTT again during the tail | `tx_tail(false)`: the code again, the microphone back, the transmission goes on |
| Time-out during the tail | the tail ends with the transmission |

The board maps the hook to its chip; the core owns the timing. The screen shows the release at once
(`radio_view_for_screen`), during the roger beep too; the LED follows the RF.

| Chip | Tail | Measured (SDR bench, D023N, 12.5 kHz) |
|---|---|---|
| BK4819 | 0x52 bit 15 | 134.4 Hz for 0.30 s |
| HR_C7000 | FM_PTT off with FM_MOD b9 (`modem-hrc7000.md` 8.2) | 134.4 Hz for 0.20 s, then 0.10 s of carrier without modulation (one board measured) |
| AT1846S | TX select from CDCSS to CTCSS, 0x4A already 134.4 Hz | not yet measured |
| software (PWM), HR_C5000 boards | the generator's 134.4 Hz sine (`subaudio_tx_tail`) | not yet measured |

`tools/sdr_fm_check.py` reports the tail on every DCS segment ("sub-audio tail: 134.4 Hz for 0.30 s, ...");
`test_fm_tx_dcs` requires at least 0.15 s.

### 3.4 VOX (CONFIG_VOX; the `vox` setting is off by default)

On FM channels (all, or those with the codeplug VOX flag) the microphone level (`mic_level()`, 0-100 logarithmic) at
or above `100 - 8 x vox_level` for 2 polls (50 ms) keys up; below it for `vox_tail_ms` unkeys (with the roger beep
if on). Received audio, MONITOR, and 500 ms after a reception never key VOX (the speaker into the microphone). PTT
works as usual and wins. The level comes from the board's `board.power->mic_level` hook; a board without it has no
VOX. Boards put their reading on the hal's scale with `miclevel_log()` in `drivers/audio/miclevel/miclevel.h` (100 / 12
steps per bit, about 0.72 dB per step), so a threshold `100 - 8 x vox_level` sits `(8 x vox_level) x 0.72` dB below
the top of the scale: about 6 dB at sensitivity 1, 29 dB at 5, 58 dB at 10.

| Board kind | Where the level comes from | Checked |
|---|---|---|
| STM32 boards with an analog level tap | an ADC channel on the microphone level, 12 bits, passed straight in | in silence only (`test_vox_quiet`) |
| HR_C7000 boards | the codec ADC's mic PCM, 80 samples every 10 ms (`platform/hrc7000/audio_pcm.c`, `drivers/audio/miclevel`): the peak of each half from its mean, 100 = a full-scale 16-bit peak; the level follows a louder half at once and falls 4 steps per half. These radios have no analog level tap. The first `mic_level()` call starts the meter (AUDIO_CONTROL b4 and the PCM interrupt, shared with the PCM stream) and returns 0; 1 s without a call stops it. The meter's interrupt clears b4 itself, so every AUDIO_CONTROL update in the driver (FM receive, transmit and idle, DMR entry) runs with interrupts off (`hrc7000_set_crit`, set by `hrc_audio_pcm_attach`). Needs `CONFIG_DMR` (the PCM stream); without it there is no hook | not on the bench |

The debug link's `vox.level` (features section) calls the hook on FM channels outside hotspot mode, so the level can
be read with VOX off.

The Quick VOX tile (FM) turns the `vox` setting to all or off; `vox_on` in the view says whether VOX is armed on
the current channel. On a board without the hook the tile refuses to turn it on ("VOX: not on this radio yet")
rather than show "VOX on" for a VOX that never keys.

### 3.5 Squelch tail elimination

No reverse burst or tone-loss signal from the other station is acted on yet; closing early on CTCSS loss conflicts
with the tone debounce (8 polls) that keeps fades from chopping audio.

The noise squelch shortens the tail itself. It closes after `RADIO_SQL_CLOSE_POLLS` (2) polls over the close line
(open threshold + `RADIO_SQL_HYST_DB`), 50 ms, but after one poll when the noise is `RADIO_SQL_FAST_CLOSE_DB` (12 dB)
or more over it: a carrier that goes takes the noise far over the line at once, while a fade crosses it by a little.
A voice peak doesn't close the squelch. On a 12.5 kHz channel, speech above about 2 kHz (fricatives such as S, SH
and T) raises some receivers' noise reading over the close line for 100-300 ms, past the fast close line from a sender
that deviates wide, while the carrier stays as strong as it was. On a 12.5 kHz channel, noise over the line with the
RX tone still heard and the signal strength within `RADIO_SQL_PEAK_RSSI_DB` (3 dB) of the last poll that held the
squelch open closes only after `RADIO_SQL_PEAK_POLLS` (16) polls, 400 ms: the longest sibilant plus 100 ms. A carrier
that goes takes the strength down with the noise up: one poll past the fast close line, two otherwise. If the strength
reading lags the noise reading by a poll, the second poll sees the drop and closes on schedule. A lost RX tone closes
as before. Wider channels never hold.

The hold needs a carrier `RADIO_SQL_PEAK_FLOOR_DB` (10 dB) over the receiver's floor, so that a weak carrier's drop
always moves the strength by more than 3 dB. The core learns the floor from idle polls with the noise over the level
1 close line: the floor follows a lower reading at once and rises 1 dB every `RADIO_SQL_FLOOR_RISE_POLLS` (4) polls.
Until the first idle poll there is no floor and no hold. A weaker carrier closes on voice peaks as before.

The core view's `sql_close` gives the number of polls over the line at the last close: 1 or 2 for a carrier that went,
16 for a hold that ran out. Widening the receive filter also lowered the reading on voice, but raised the reading on
weak signals by up to 8 dB, so the squelch would open later on a weak station.

Squelch level 0 (always open) and the APRS hold (`RADIO_SQL_CLOSE_POLLS_APRS`) keep their own timing. On one board
(BK4819 receiver) the tail at the speaker went from 55 ms to 15-35 ms in three calls (measured,
`test_fm_rx_speaker`); what is left is the poll and the chip's noise reading lag.

A second receiver that runs its own squelch (`hal_rx2.h`) uses the same rule, `radio_squelch_read` and
`radio_squelch_step` in `radio_squelch.h`: the same open line, hysteresis and fast close, and closing after
`RADIO_SQL_CLOSE_MS` (50 ms) at whatever rate it polls. `test_fm_rx_speaker_second_receiver` checks its tail at the
speaker.

### 3.6 Mic gain

Settings > Talk & listen > Mic gain: a step 0-10, 2 dB a step, 5 = the board's own levels (`core/radio/mic_gain.c`).
The UI stores it (`settings_t.mic_gain`) and applies it at start-up and on each change with `radio_set_mic_gain()`;
the debug link's SETTING op 29 sets it in RAM only. It is the microphone's gain only: transmit audio from a host (USRP)
is encoded at unity gain ([usrp-adpcm.md](usrp-adpcm.md) 8).

| Board | FM | DMR |
|---|---|---|
| with `hal_radio_t.mic_gain` | the board's FM level (for the channel bandwidth, where the board has two) plus (step - 5) x 2 dB, rounded to the board's gain step (a board whose gains span less than the steps gives the lowest steps its lowest gain), at each FM transmit start (on an HR_C6000 or HR_C7000 board, written into the modem's mic gain) | DMR, and P25, NXDN and YSF where the board's codec feeds their encoder: the board's digital level plus the same offset, at each digital transmission start (on an HR_C6000 or HR_C7000 board also at each DMR entry); the PCM gain is the board's `mic_pcm_db` alone |
| without it | not changed | the PCM gain is the board's `mic_pcm_db` plus (step - 5) x 2 dB |

**PCM gain.** The mic samples go to DMR's AMBE+2 encoder and P25's IMBE encoder (`ambeVoiceSetMicGainQ8` and
`imbeVoiceSetMicGainQ8`, both pushed by `radio_set_mic_gain` with the same gain, the DMR column above) through a gain
with a peak limiter (`core/dsp/miclimit.h`): one gain a
20 ms block, never more than the set gain, never so much that the block's peak passes 28000 (about -1.4 dBFS). It
falls at once and recovers by 0.5 dB a block. At 0 dB nothing is applied, so a board at its own level encodes the
samples as delivered. `hal_radio_t.mic_pcm_db` is a board's gain at step 5 for a mic that reaches the PCM quiet:
one radio has 12 dB (its digital voice decoded off air at -31 dBFS against another maker's handheld's -18 dBFS,
2026-11-19; its hardware page has the measurement).
The debug link shows the gain in force (`voice.mic_pcm_db`, the `dmr` section) and the latest transmission: the mic's
peak, the encoder's peak after the gain and the limiter's lowest gain in dB (`voice.tx_mic_peak voice.tx_enc_peak
voice.tx_mic_low_db`). A lowest gain under the set gain means the
limiter cut: some cut on a shout is expected, a cut on normal speech says the gain is too high.
P25 has the same pair in its own section: `p25v.tx_mic_peak` (after the gain) and `p25v.tx_mic_low_db`.

The board only stores the offset in the hook; a change takes effect at the next transmission (the PCM gain at the
next block). On an HR_C7000 radio the register is clamped to 0-42 dB (`hrc7000_mic_db`). On an HR_C6000 radio the
register (4:0xE4 bits 3-0) moves in 3 dB steps, so `hrc6000_mic_gain` rounds the offset to the nearest step and clamps
the result to 0-15: steps 0-10 give -3, -3, -2, -1, -1, 0, +1, +1, +2, +3, +3 register steps around the board's level
(-9 to +9 dB). Host audio injected into the microphone input for FM transmit (`fm_tx_inject`) keeps the board's level,
so the setting doesn't move a host's audio. On an HR_C7000 radio the VOX meter reads the same codec ADC, so the
board's mic gain also moves the VOX level; the PCM gain doesn't. The HR_C6000 boards read VOX from an MCU ADC level tap
ahead of the codec, so the setting leaves VOX alone. Without
`CONFIG_DMR` and without the hook the row is dimmed.

### 3.7 DTMF transmit (CONFIG_DTMF)

Touch tones on FM while PTT is held (#54, step 1: manual digits). Stored DTMF codes and DTMF decode are not built.

**Keys.** With PTT held on an FM channel, 0-9, \* and # (the QUICK and CONTEXT keys on keypad radios) send their DTMF
pair for as long as the key is held. A key map entry names its digit (`keymap_entry_t.dtmf`); a digit key's is its
own digit. A microphone with extra keys (P4-P7) sends A-D. The input engine hands these keys' down and up edges to the input task
before any gesture. When the radio core's `dtmf_ready` is set (`radio_dtmf_ready()`), the input task sends the edge
to the radio core (`radio_req_dtmf(digit, down)`), as it does for PTT, and the engine sends none of that hold's
gestures: no Find, Quick settings or key lock under the TX screen, and the tone follows the key, not the UI. Locked
keys send nothing (`input_set_dtmf_block`, from the UI's key lock). Otherwise (DMR, or a digit that wouldn't send now) the
digits, \* and # do nothing while PTT is held ([ui.md 3](ui.md#3-key-meanings)).

**Accepted** only while `dtmf_ready`: state TX on an FM channel, PTT held (the radio's key or the host's), no roger
beep or 1750 Hz burst on the air, no host audio (USRP), not a hotspot, and a board with `tx_dtmf`. Anything else is
ignored, never queued. PTT release and the time-out end a digit still sounding before the roger beep and the DCS
turn-off tail (3.3a) start, so a digit never sounds over either; PTT is up during the tail, so keys send nothing then.

**Timing** (radio core, every poll):

| Item | Value | Why |
|---|---|---|
| Shortest tone | `RADIO_DTMF_MIN_MS` 100 ms | a quick tap still decodes (decoders want 40 ms or more) |
| Shortest gap between two digits | `RADIO_DTMF_GAP_MS` 60 ms | the same digit twice decodes as two (decoders want a 40 ms pause) |
| A key pressed while a tone sounds or within the gap | waits (one digit); the sounding tone ends once it has had its shortest length, the next starts after the gap | rollover from a fast thumb |
| PTT released, time-out, any end of TX | the tone stops with the transmitter | no tone outlives the transmission |

The microphone is muted while a tone sounds and comes back between digits. The speaker plays no sidetone; the TX
screen's second line shows "DTMF" and the last digits sent in this transmission instead of the time left.

**View** (debug link `features` section): `dtmf_ready` and, only while they are not at rest (the view is near the reply's size cap), `dtmf` (the digit
sounding), `dtmf_sent` (digits sent since start-up) and `dtmf_digits` (the last 8 of this transmission). The RADIO op `DTMF` (`docs/spec/debuglink.md`
3.8) presses and releases a digit as a key would, including A-D, which no key gives.

**Board hook** `hal_radio_t.tx_dtmf(digit)`: `'0'`-`'9'`, `'*'`, `'#'`, `'A'`-`'D'` on, 0 = off (the microphone
again); false when the board can't (not in FM TX). The pairs (`hal/hal_dtmf.h`, ITU-T Q.23):

| Low \ high | 1209 Hz | 1336 Hz | 1477 Hz | 1633 Hz |
|---|---|---|---|---|
| 697 Hz | 1 | 2 | 3 | A |
| 770 Hz | 4 | 5 | 6 | B |
| 852 Hz | 7 | 8 | 9 | C |
| 941 Hz | \* | 0 | # | D |

| Chip | How | Deviation |
|---|---|---|
| HR_C7000 | the DTMF sender as for `tx_tone` (`modem-hrc7000.md` 8.3): the low tone's step in FM_TONE1's high half, the high tone's in FM_TONE3's, digit "1" sent; TONE_SEND_CTRL b6 = 0 mutes the microphone | SUBVOICE_COEF b15:8 as for the 1750 Hz burst (`hrc7000_dtmf_dev`) |
| AT1846S (HR_C6000 radios) | the pair synthesized as PCM (`dtmf_synth_t`) into the HR_C6000 microphone input by the board's PWM audio path, because the AT1846S two-tone generator adds third-order products 11 dB under the tones | PCM peaks `DTMF_SYNTH_PEAK_LOW` / `DTMF_SYNTH_PEAK_HIGH` |
| BK4819 | tone 1 and tone 2 on (0x70), frequencies in 0x71 / 0x72, microphone ADC off | levels 0x70 = 0x9090, 0x40 = 0x348A |
| HR_C5000 boards | none: no FM TX tone path yet | |

**Twist** (the high tone's level over the low tone's) is judged on the audio a receiver hears, after its de-emphasis
(6 dB per octave, 750 us), where the usual DTMF receiver limits apply: the high tone -8 to +4 dB from the low one (the
North American telephone criteria; other countries' are similar or wider). A tone that goes through the transmitter's
pre-emphasis reads 3 to 7 dB higher on the carrier than it is received. Measured on the SDR bench (2026-10-21 and -22,
12.5 and 25 kHz; `sdr_fm_check.py --dtmf` prints both; digits 1, #, 5, D, 0):

| Chip | On the carrier | Received | Why |
|---|---|---|---|
| AT1846S (HR_C6000 radios) | +3.8 to +6.3 dB | -0.4 to +1.8 dB | PCM with the high tone 2.4 dB above the low one, through the HR_C6000's pre-emphasis (digits 1, 5, 9, 3, \*, #) |
| HR_C7000 | +5.0 dB, every digit | +0.4 to +2.1 dB | the chip's DTMF sender sets the low tone below the high one by design (`modem-hrc7000.md` 8.3), after the pre-emphasis |
| BK4819 | +3.6 to +7.0 dB | +0.7 to +2.3 dB | equal tones (0x70 = 0x9090) through the microphone's pre-emphasis, as a DTMF microphone's would be |

The HR_C7000 and BK4819 need no correction in the driver. The HIL test (`test_fm_tx_dtmf`) checks the received twist;
`test_fm_tx_dtmf_stop` checks on air that a held digit ends with the carrier at PTT release and at the time-out.

### 3.8 Bluetooth PTT and keys (CONFIG_BT)

A board with a Bluetooth module on a UART reads its text lines (`drivers/bluetooth`) and adds what they say to its
key scan, so the core sees PTT and keys as from any other key. Which radios have a module:
[feature-matrix.md](../feature-matrix.md); the module's lines are on each radio's hardware page.

| Source | Held while |
|---|---|
| A PTT button (key fob) | its press line until its release line |
| A hands-free button | latched: one press on, the next off |
| A Bluetooth hand mic | its PTT press line until its release line, sent through the module's data tunnel |

Any one held is PTT. A link that ends, or the module restarting, releases all three: a link lost mid-transmission
doesn't hold the transmitter on, and the core's TX time-out still applies. A module reports a release once, so lost
bytes may have held one: an error on the module's UART, or a payload that stops short, lets go of a held PTT button and
of a hand mic's PTT and Monitor. A latched press stays on. A hand mic's knob steps and Monitor key
are under **Keys** below. The parser also counts the links up (a connection line with an address adds one, a
disconnection removes one, a restart clears them). A board whose module shares an audio line with a
transmit path may power the module off for a transmission while no link is up, so the module starts clean after it.
Present, PTT, the last key, the links, those power-offs and the counts are in the debug link's `input.bt_*` keys
(`board.bt` status, `hal_bt_status_t`). Pairing, audio, the host link and the menu: [bluetooth.md](bluetooth.md).

**Reading.** Lines up to 300 bytes are taken; the first 64 are kept for parsing. A data line that gives a payload
length (the module's classic and LE data tunnels) is followed by that many bytes, read by count, not by line ends,
so a payload may hold any byte. The hand mic's lines are parsed inside those payloads; other payloads are data for
the host. An add-on board between the module and the UART may send AX.25 frames the board received itself, a fixed prefix
then the frame between flags: these are read as binary, their FCS checked and counted, and not decoded (the core
decodes APRS from its own receiver).

**Keys.** Besides PTT, a hand mic sends four key codes: two step the channel knob one detent each way (added to the
board's encoder count), two press and release Monitor (a key of its own, mapped to Monitor in the key map).

**Session** (`cmd_at/bt_at_session.h`, pure, ticked from the key scan):

| Step | What happens |
|---|---|
| Start | The module's supply is on from power-on; the module gets 1.1 s to start, or until it reports ready |
| Probe | A version query every 200 ms, five times. Any line means a module (or a board in front of one) |
| Restart | No line: the board cuts the module's supply for 400 ms and the probe runs once more after the start time. Still no line: no module, for good |
| Set-up | With the setting on: a board in front gets its own module-on command first; then queries of the PIN, LE name and connection, a query of the role, the normal role set only when the answer isn't normal or there was none (the module restarts and reports ready), automatic reconnect, mid-range microphone and speaker gains, the headset speaker path off. These last four have no query form the radio uses, so they are sent each time. Each command waits for its reply and goes again a few times; an error reply ends the wait |
| On | PTT, keys and data. A ready report nobody asked for (the module restarted) runs the set-up again |
| Wake | The board cut the supply for a transmission and restored the supply after it. The module's ready report, or an answer to a version query 3 s on, resumes the set-up at the role query, so a module back in the normal role isn't restarted again. No answer: the restart above |
| Off | The setting off: the module's lines are ignored (no PTT, keys or links). Nothing is sent and the supply stays on. On again runs the set-up |

A module on a microphone line loads that line, so its supply and state move the transmit level. The session acts
(sends a command, changes the supply) only while no audio path is live (not keyed or keying, no receive audio to the
speaker) and 3 s after one last was; the board checks again right before each send and holds the command when audio
went live since. What is left: a transmission keyed during the send itself (about 1.5 ms), and the module's own
reaction to a command already sent, such as the restart after the role is set. The user's off leaves the module
powered, so the levels the radio was calibrated with hold.

A board may also cut the module's supply for a transmission of its own and restore the supply when the transmission
ends, while the module serves no link. That transmission's samples are scaled for the module being off. The module
then starts again by itself after the transmission, whatever the session does: a reply keyed in its first second
meets a module starting up. The session only resumes the set-up from the role (Wake) and doesn't restart the module
a second time when the role is already normal. A module that is off or not set up serves no link.

**Setting.** Settings > Connections > Bluetooth opens the Bluetooth menu ([bluetooth.md](bluetooth.md) 7). Its first
row turns the module on or off (`settings_t.bt_off`, 0 = on).

**Data link.** The first payload from the module marks a data link up (a serial link prints no connection line); an
error reply to a payload sent (the module's data send command, the length then the bytes) marks the link down. A
restart clears the link. The link counts for `input.bt_links` and keeps the board from cutting the module's supply for a
transmission. The board answers the hand mic's hello through the tunnel. The host link over the tunnel is
[bluetooth.md](bluetooth.md) 6.

## 4. Beeps (CONFIG_BEEP)

| Beep | Sound | When |
|---|---|---|
| key | 1000 Hz 25 ms | `radio_req_beep(BEEP_KEY)` from the UI, if `key_beep` |
| error | 400 Hz 150 ms | UI errors |
| TX permit | 1600 Hz 50 ms twice | DMR: the channel is granted (unless the codeplug channel has "no beep", or `talk_permit` is off: Settings > Sound > Talk permit tone) |
| TX permit, before keying | 1600 Hz 80 ms | The TX permit on boards with `CAP_BEEP_NOT_ON_AIR`, whose beeps can't sound while DMR transmits: once the call is admitted, the stack holds the key-up (`dmr_call_config_t.permit_hold_ms`, `permit_busy`) while the radio still receives and this tone plays. It keys once the tone and the driver's buffers have played out (`hal_audio_t.spk_pending`): at least 40 ms, at most 400 ms (`DMR_CALL_PERMIT_MAX_MS`). The same conditions as the TX permit |
| TX deny | 300 Hz 400 ms | any TX refusal but a busy channel (3.1), unless Settings > Sound > TX denied tone is off (settings area key 0x0006) |
| call end | 1200 Hz 50 ms, 900 Hz 70 ms | DMR: a played call ended (unless "no beep", or Settings > Sound > Call end tone is off: settings area key 0x0003) |
| TOT warning | 1000 Hz 100 ms twice | 3.2, unless Settings > Sound > TOT warning tone is off (settings area key 0x0004) |
| battery low | 800 Hz, 600 Hz | entering low, then every 2 min, unless Settings > Sound > Battery tone is off (settings area key 0x0005) |
| battery critical | 600 Hz three times | entering critical, then every 30 s; the same setting as battery low |
| custom | up to 10 steps, 900 ms | a signaling tone on the speaker (4.3); not a fixed pattern: it has no entry in the pattern table or the beep reel |
| scan hold | 1400 Hz 40 ms | the scan stops on a signal, if `scan_beep` (Settings > Sound > Scan stop tone, off by default) |
| emergency | 1500 / 900 Hz warble, 6 x 160 ms | someone's emergency heard (alarm or emergency call), if the emergency setting's tone is on (Settings > Sound > Emergency tone, `dmr-emergency.md`) |
| message | 1000, 1300, 1700 Hz rising, 60-90 ms each | a text message arrived: the UI asks for it (`radio_req_beep(BEEP_MESSAGE)`) when Settings > Sound > Message tone is on |
| system back | 1000 Hz, 1400 Hz, 60 ms each | a trunked system found again from its fallback channel ([dmr-trunking.md](dmr-trunking.md) 12.5) |
| call alert | 1400 / 1100 Hz trill, 40 ms steps, twice with 200 ms between (680 ms) | DMR: a call alert received: the UI asks for the ring (`radio_req_beep(BEEP_CALL_ALERT)`) with the banner; also every 2 s while a Tier III individual call rings this radio ([dmr-trunking.md](dmr-trunking.md)). No setting of its own: only Tone volume 0 (or a volume of 0, where beeps follow the volume) silences the ring, so a setting meant for messages never hides a page |
| sweep | 400 ms silence, then 150 Hz to 3.8 kHz over 4 s, phase continuous | the speaker test, from the debug link only (op 22, which can delay it); `test_speaker_sweep` measures the speaker's response and whether the audio path plays it whole |

The four tones with a settings area key (`radio_tone_rows` in `core/radio/radio_keys.h`,
[codeplug-settings.md](codeplug-settings.md) 3) are silenced in `beep()` by `radio_settings_t.tones_off`, saved with
the radio core's settings (`sound_flags` bits 4..7). A key that is present holds over it: the radio core applies the keys at
start, on a codeplug reload, when `codeplug_kv_serial()` moves on and on every settings change (codeplug-settings.md
5.2). Every request for those beeps is
silenced, the debug link's (`RREQ_BEEP`) too.

Synthesis: a 64-entry sine table with linear interpolation, 2 ms fades (no clicks); level 100 is about half of full
scale so a beep mixed over voice doesn't clip. Beeps follow the radio's volume up to `beep_level`. A radio with an analog
knob (no `hal_radio_t.volume`) and one whose volume hook also scales the PCM path (`volume_pcm`: an HR_C6000
board's RX gain, an HR_C7000 board's line out gain) play the beep at `beep_level`, and the volume acts on it in the
speaker path. Beeps stop getting louder above volume step 7 (`RADIO_BEEP_VOLUME_STEP`) on a `volume_pcm` board that
gives the gain its volume adds to the PCM path at the speaker (`hal_radio_t.volume_db10`, tenths of a dB): above that
step, each beep's samples are played softer by the gain over step 7's (`radio_beep_pcm_level`, rounded to a whole
level, never below 1), so the beep sounds as at step 7. The speaker volume itself never changes for a beep, so voice
playing at the same time (a DMR call with a beep mixed in) keeps its level. Steps 1-7 play `beep_level` unchanged. The
curve comes from the board: on an HR_C6000 board the curve is measured at the speaker (about 0.77 dB per RX gain step, 26.9 dB
from step 7 to the top). A radio with an analog knob the MCU only reads (`hal_power_t.volume`, no
`hal_radio_t.volume`) gives the knob's gain at each position the same way, and the core softens each beep by the gain the
knob adds over 44 % (step 7's percent). A `volume_pcm` board without the hook has beeps follow the volume to the top. This holds for
FM and DMR beeps alike. On a radio where the MCU sets the volume somewhere the PCM path doesn't pass, the core plays each beep at the
volume percent last given to the board, capped at `beep_level` (`radio_beep_level`): volume 0 gives no beep. When the DMR voice stream runs, the beep is mixed into it (`ambeVoiceSetMixer`). A DMR call
leaves that stream running until the radio leaves DMR, so most beeps on a DMR channel are mixed. A voice stream that
takes over from a beep's own stream (the talk permit, then the over) sets the speaker route on its first block: on only
while a call plays or a beep is mixed. The beep's stream leaves the route as it was, and an amplifier that follows the
route stayed powered until the radio left DMR. A mixed beep the
amplifier isn't ready for (more than one lead-in block, below) gets the same lead-in as silence mixed in with the speaker
routed. Otherwise a mixed beep with the speaker not routed yet takes one silent lead-in block, so a board that drops its
speaker queue when the route comes on loses silence, not the tone's start; within `BEEP_ROUTE_HOLD_BLOCKS` (80 ms) after
the last mixed beep the route is still up and the tone starts in the first block. `beep_mix` keeps the route up for
those blocks, so a short beep's queued tail plays out. A beep mixed while the radio transmits (the talk permit, which
sounds once the voice is on air) reaches the microphone through the air: a handheld's speaker sits next to the mic. The
voice layer mutes the mic for those blocks (`ambeVoiceSetMicGate`, `imbeVoiceSetMicGate`, with `beep_mic_echo`): from
the block after the first mixed one until `BEEP_ECHO_BLOCKS` (3, 60 ms) after the last, the encoder gets silence, so
the beep never goes on air with the voice. The stream's delay from a speaker block to the mic block that hears it is
two blocks. `voice.tx_mic_muted` (DMR, `dmr` section) and `p25v.tx_mic_muted` count the muted blocks of the latest
transmission. Signaling tones sent on air and the test signal replace the mic and are not muted, nor is a host audio
session's DMR audio ([usb-audio.md](usb-audio.md)), which never hears the speaker. On a board whose audio path drops
the speaker's audio for every DMR and air transmission (`hal_audio_t.speaker_blocked`), neither voice path (DMR, NXDN
and YSF DN; P25 and YSF VW) holds the gate once the drop has lasted `BEEP_ECHO_BLOCKS` mic blocks of the
transmission in a row: the speaker sounds nothing, and what it played before is out of the mic. The lift follows the
live drop and counts again from each transmission's first block, so the blocks an air mode encodes before the drop
starts, and the echo of a key beep that played just before it, keep the gate. On the DMR voice
path, a board with a second speaker output (4.4) keeps the gate, held also while that output is powered
(`spk_aux_pending`): its sound reaches the speaker later than the stream's would. A mixed beep's silent lead-in (a cold amplifier) mutes the mic too, which keeps the
amplifier's turn-on click off the air. Without the voice stream the beep
starts the board's PCM audio stream itself, routes the speaker for silent lead-in blocks before the tone (one 20 ms
block, or `hal_audio_t.speaker_lead_ms` rounded up to blocks, at most 200 ms, for an amplifier that unmutes slowly), holds
the route for four silent blocks after the pattern, and then stops the stream. A beep in that hold plays at once, with no
lead-in. When the DMR or P25 voice stream starts while a beep's own stream runs (the first key-up after power-on or an
FM channel), the voice stream takes the running stream over; its first block sets the speaker route to what the voice
stream wants, so a route the beep had on doesn't stay on (and keep the amplifier on) after the beep. A board
with `speaker_hang_s` (a mobile on a supply; 0 on battery radios) keeps its amplifier powered and
silent (`speaker_warm`) from any key, PTT, reception or beep until that many seconds after the last one, so a key click
or the DMR talk permit tone plays at once: while it is warm, beeps take the one-block lead-in. If that stream delivers no
block for 200 ms (8 radio polls), its clock has stopped: the beep stops the stream, gives the speaker route back and
drops the pattern, so a codec that goes quiet can't leave the analog receive audio muted. A start that fails (no codec
clock) is stopped the same way, in case a block already ran. Counters in the view:
`beep.played` (started), `beep.no_stream` (no audio stream could be started: on a board that can't stream PCM in FM
mode this counts instead; on the tone route, the sweep, which a tone hook can't play; on an HR_C6000 board whose FM audio comes through the chip, the stream runs and the beep
plays through the chip's prompt FIFO, [modem-hrc6000.md](modem-hrc6000.md) 8), `beep.blocks` (audio blocks with beep in them), `beep.stalls` (streams given up that way),
`beep.busy`; in the `audio` section, `beep.shared` (patterns mixed into the voice stream), `beep.leads` (lead-in blocks
played), `beep.tone` (1: the beeps are the radio's own tones, with no stream or blocks) and, on a board with an
amplifier hang, `beep.warm` (1: the amplifier is held warm) and `beep.warms` (times it was powered up for that).

A board with no PCM speaker audio (no `board.audio`) can give `hal_radio_t.beep_tone(hz, level)` instead: the core
then plays each segment of the pattern as one tone on the board's own tone generator, `hz` 0 for a silent segment and
once at the end, timed by the radio poll: a segment ends on the first poll at or after its length, counted from the first poll after
the pattern starts. The poll it starts in doesn't count, so a segment never plays shorter than its length (up to one poll
longer). `level` is the
same level a PCM beep would play at. A board whose tone needs time to settle sets `hal_radio_t.beep_lead_ms`: each
tone first runs that long at level 0, and a silent segment before a tone shorter than the lead is stretched to it. The
board ignores the hook while it transmits. `beep.played` counts these beeps too.

To hear the beeps in context, `tools/beep_reel.py` makes a video of the UI simulator's screen in which every beep sounds
in a scene that sounds it on a radio, captioned (`build/beep-reel/beep_reel.mp4`; needs ffmpeg built with libass). It
uses `beep.c` only through `beep_init`, `beep_play` and `beep_service`, so the patterns and their synthesis can change
freely. The scenes are in `tests/host/beepReel.c`; a new beep needs one there, or the host tests fail. A pull request
that changes the beeps gets the reel before and after (`beep-reel.yml`, [ci.md](../dev/ci.md) "Beep reel").

### 4.1 Vibration (CONFIG_VIBRATE)

On a radio with a vibration motor (`hal_power_t.vibrate` not NULL), the alerts that already reach the user also
vibrate. The UI decides, as it does for the message tone: `handle_event` (`core/ui/ui_app.c`) calls
`ui_svc_vibrate()` for each event below when Settings > Sound > Vibrate is on, and `ui_svc_radio.c` passes it to the
radio core as `radio_req_vibrate()` (`RREQ_VIBRATE`).

| Pattern | Pulses | When (UI event) |
|---|---|---|
| message | 150 ms, 150 ms rest, 150 ms | a text message arrived (`UI_EV_MESSAGE`) |
| call | 500 ms | a call alert (`UI_EV_CALL_ALERT`) or a private call to us (`UI_EV_PRIVATE_CALL`) |
| emergency | 400 ms four times, 200 ms rests | someone's emergency heard (`UI_EV_EMERGENCY`, `dmr-emergency.md`) |

The board's `vibrate(ms)` runs the motor for one pulse and returns at once (the board stops it, from a timer). `vibe.c` times the pattern from the radio poll (25 ms): each pulse starts when the previous one's on and rest
times have passed, measured from that pulse's start, so the timing doesn't drift with the poll. A new pattern replaces
one still running and starts at the next poll. A vibration request is not user activity: it doesn't reset the battery
save idle time, abort an APRS transmission or cancel a roaming search, like a beep. On a radio without a motor the
pattern is dropped at the next poll.

The setting is `SETTINGS_UI_NO_VIBRATE` in `settings_t.ui_flags` (`settings-store.md` 3), on by default: an "off" bit,
so records saved before it existed keep it on. The Settings row is in Sound when the image has `CONFIG_VIBRATE`, and
is dimmed ("This radio has no vibration motor") when the board has no motor (`UI_FEAT_VIBRATE`, reported by
`ui_svc_feat_radio`). `CONFIG_VIBRATE` is off by default and on in the config of radios with a motor
([build-config.md](../build-config.md)). The debug link shows `vibe.built vibe.motor vibe.played vibe.busy` in the
`features` view and plays a pattern with RADIO op 29 (`debuglink.md` 3.7, 3.8), whatever the setting.

### 4.2 Speaker volume

Where the MCU can set the speaker level, the radio core owns it. The board gives it a `hal_radio_t.volume(percent)`
hook; `hal_power_t.volume()` says where the level comes from (`radio_volume_src_t`, the `volume.src` view key):

| `volume.src` | Board | Level in force |
|---|---|---|
| `none` | No hook (the volume control works in analog hardware, after the chip) | Not set by RadioFoundry. The debug link operation answers "unavailable". A board may still report the knob's position (below) |
| `knob` | A hook and a knob the MCU reads | The knob's 0..100 % |
| `soft` | A hook and no knob (`hal_power_t.volume()` = -1); `radio_volume_soft()`, reported to the UI as `UI_FEAT_VOLUME` | The stored step |
| `override` | As `knob`, with the debug link's level in force | The step the debug link set, whatever the knob does |
| `hold` | As `knob`, with the keys locked and Settings > Key lock > Knob when locked Off | The level in force when the hold began, whatever the knob does |

| Item | Value |
|---|---|
| Steps | 0 (mute) to `RADIO_VOLUME_MAX` (16), default `RADIO_VOLUME_DEFAULT` (8). The step count is that one constant: the stored form, the screen bar, Settings, the debug link, and the boards' maps follow it |
| Percent | The hook gets round(step * 100 / `RADIO_VOLUME_MAX`) (`radio_volume_percent`): step 1 is 6 %, step 8 is 50 %, step 16 is 100 %. The board decides what a percent means; step 0 must be silent |
| Stored | `settings_t.volume` (`settings-store.md` 3): 0 = the default, else `0x80 \| (step + 1)`; a byte 1..11 from the first version (steps 0..10) reads as round(step * 16 / 10). Settings > Sound > Volume (`UI_SET_VOLUME`) and the volume screen write it, `soft` radios only |
| To the board | `follow_volume` (radio poll) calls `hal_radio_t.volume(percent)` at start-up and after each change (the knob's as "Knob position" filters them); the same level twice calls nothing |
| A change | `ui_svc_setting_set(UI_SET_VOLUME)` saves the step and posts `RREQ_VOLUME` (`radio_req_volume`), so it is in force at once. The request counts as neither user activity nor an interruption: a transmission or a roaming search goes on |
| Override | `radio_req_volume_override(step)` (`RREQ_VOLUME_OVERRIDE`) holds a level over the knob until `-1`; RAM only, so a restart gives the knob back. Without a knob there is nothing to override, and the request changes nothing |
| Hold | `radio_req_volume_hold(true)` (`RREQ_VOLUME_HOLD`, from the UI's key lock through `ui_svc_volume_hold`) keeps the level in force and ignores the knob; `false` follows the knob again, and its level goes out at once. RAM only; ignored without a knob or under an override |
| Knob position | `radio_view_t.volume_knob`: the knob's 0..100 %, in force or not (also while held), -1 without a knob the MCU reads. The readings are filtered ("Knob filter"). It needs no hook: a board whose `hal_power_t.volume()` reports the position of a knob that sets the level itself has it too. While held, a change shows the unlock hint, as a key does. `radio_volume_follows_knob()` (`UI_FEAT_VOLUME_KNOB`) says whether the level follows such a knob (a hook and a knob); Settings > Key lock > Knob when locked (`UI_SET_KNOB_WHEN_LOCKED`) is shown only then, and a radio without the feature shows no unlock hint for a turn: it can't hold the level |
| Transmitting | A knob on a radio that can't set the volume (no hook) isn't read while the transmitter is in use (a transmission, or DMR keying between its bursts), nor for `RADIO_KNOB_TX_QUIET_MS` (200 ms) after: switching between transmit and receive can disturb the reading. The last position stands for everything that follows it (the bar, beep levels scaled by it, a board's mute made as it reads the knob), and a turn made meanwhile is picked up afterwards. Until there is a first position, the knob is read anyway. With the hook, the knob is followed through a transmission. Test: `radioCoreTest` (`test_soft_volume`) |
| Knob filter | A change of 2 % or more counts at once, and the ends exactly. That is enough for a steady reading. On some radios receive audio on the potentiometer, or the supply step at key-up, moves single readings by several percent and the volume bar jumps with the knob at rest. Such a board sets `BOARD_KNOB_FILTER := y` in `board.mk`; without it none of this is built |
| Filter for noisy readings | `volume_knob_follow` (`core/radio/volume_pot.c`) adds up how far the readings, one a radio poll (25 ms), are off the last position, less `VOLUME_KNOB_SLACK` (1 %) a reading, and takes a sum of `VOLUME_KNOB_LIMIT` (18 %) as a turn, to the average of those readings. A steady reading d % off counts after LIMIT / (d - SLACK) polls: 20 % at the first, 6 % after 4 (100 ms), 3 % after 9, 1 % never. An end counts after `VOLUME_KNOB_END` (20) polls in a row (0.5 s), which matters for the last percent only: a real turn to the stop gets that far by the sum. Fewer aren't enough, because noise on a knob resting 1 or 2 % from a stop often reads exactly 0 or 100 several times in a row. A board can set its own values in `board.mk`, e.g. `MCU_DEFS += -DVOLUME_KNOB_LIMIT=60`: a higher limit is steadier and follows a turn later. A single reading off by LIMIT + SLACK is a turn by itself, so set the limit above the largest single error. A disturbance that holds the readings to one side for longer than a turn may take can't be told from a turn here. Tests: `volumePotTest`, `volumePotTestTuned`, `radioCoreTest` (`test_soft_volume`; `radioCoreTestNoAm` without the filter) |
| Potentiometer mapping | `core/radio/volume_pot.c` for a board that reads the volume potentiometer on an ADC: two linear segments (min..mid is 0..50 %, mid..max 50..100 %, where mid is the reading at mid-rotation), an optional mute zone at the bottom with 5 counts of hysteresis; without it the position never reads 0. A knob measured at more points (`volume_pot_step_percent`): up to 8 readings at evenly spaced points of the turn, linear between them, read as a number of steps with a hysteresis in percent so a knob resting on a boundary holds its step; the stops give the end steps, the bottom step is 0 %. Test: `volumePotTest` |
| Second knob | A radio with a volume knob per side (side B's level set by the board itself; [feature matrix](../feature-matrix.md)) gives `hal_power_t.volume_b()`; `radio_view_t.volume_b` is its 0..100 % with the same filter, -1 without one. The UI only shows it: when either knob turns, the bar is two rows, "Vol A" over "Vol B" in the smallest font at the bottom of the screen, the side whose knob moved in the focus highlight (`ui_draw_volume_bar`). Home in dual watch shows one activity line less while they are up. A radio without one draws the one bar as before |
| Beeps | Key and status tones keep their own level (Tone volume, 4) and are mixed at the board's speaker path as before |

**Debug link.** RADIO op 30 (`debuglink.md` 3.8) sets a step 0..16, or `0xFF` for "back to the knob". On a `soft` radio
it stores the step as the UI does (`0xFF` stores the default); on a `knob` radio it sets the override; on a radio with
`volume.src=none` it answers unavailable. The `features` view shows `volume.src`, `volume.max`, `volume.step` (the
stored step), `volume.override` (-1 = none), `volume.sent` (the percent last given to the board, -1 = none yet),
`volume.soft`, and on a `none` radio that reads its knob `volume.knob` (the position). `rfoundry_debug.py volume [N|knob]` prints them and sets.

The volume screen (`SCR_VOLUME`) opens on `ACT_VOLUME`, a board key map entry (a radio with a knob answers with a
toast). Up, Down and the encoder change the step by one and save it on each step; OK, Back or the same key close it,
and so does 3 s without a key. The screen shows the step as a large number over a bar of 16 segments (7 px pitch at
the smallest display, 5 px filled). On the radio without the feature the setting is left out of Settings.

**The knob's bar** (#354). On a `knob` radio, when the level the radio core passed on changes (`radio_view_t.volume`,
with `volume_src` `knob` before and after), or on a `none` radio when the position it reads changes
(`radio_view_t.volume_knob`), the UI shows the same 16-segment bar, the label and the step over whatever
screen is open, for 3 s after the last change (`VOLUME_MS`); no screen is pushed, so a call or a menu goes on. It
takes a row no screen puts its content in: the hint row's place when the frame drew a hint row (`ui_hint_draws`),
else the status strip's (Quick's tiles at 160x128, a list with the hint row off), so nothing is cut. The step is `radio_volume_step_of(percent)`: 0 only at 0 %, at least 1 above it, 100 % is 16. The
first level after start-up and a change of source (the override set or given back) show nothing, and a bar that is
showing goes when the override takes over; nor does a `soft`
radio, whose volume screen does the job. The bar asks for the backlight (`ui_app_take_wake`): turning the knob is using
the radio. No new view field: `follow_volume` already filters the knob (4.2, "Knob position"). Tests: `uiFlowTest`
(`volume_bar_checks`, every display class, a seeded property run), `radioCoreTest` (`test_volume_step_of`), gallery
`volume_bar`, `volume_bar_call`.

**Decoded voice's gain.** A board whose speaker plays decoded digital voice quieter than its FM sets
`hal_radio_t.spk_voice_db`: that many dB on DMR's, NXDN's, YSF's and P25's decoded voice at every step, through the peak limiter
of 3.6 (`core/dsp/miclimit.h`), so loud speech is held under full scale rather than clipped. The gain goes on before
beeps are mixed in, so beeps keep their level. 0 = as decoded. Tests: `imbeVoiceTest` (`testSpkVoiceGain`).

### 4.2a Speaker outputs (CONFIG_SPEAKER_SELECT)

Some radios have a speaker besides the one in the body: a speaker microphone's, wired to the microphone connector.
The body speaker always plays; the other is the user's to switch on beside it, in Settings > Sound > Hand mic speaker.
Which radios have one is in the [feature matrix](../feature-matrix.md).

A board with one names it in `hal_radio_t.speaker_outputs`, a set of `SPK_OUT_*` bits, and switches the set in
`hal_radio_t.speaker_select(outputs)`:

| Bit | The speaker |
|---|---|
| `SPK_OUT_HANDSET` | the one in the hand microphone |

`speaker_out_available()` (`core/radio/speaker_out.h`) is the set this radio has, 0 where it has none, and the row is
then left out of Settings (`UI_FEAT_SPEAKER_SELECT`). `radio_set_speaker_out(outputs)` masks the set to that one
before handing it to the board, so a settings record written on a radio with more outputs, or by a later firmware,
switches on nothing this board can drive. The UI applies the setting at start-up and on every change
(`ui_svc_apply`), and the board drives its own pins from its speaker path, so a sound already playing moves without a
gap.

The body speaker is never in the set: it is not the user's to switch off. How the board carries the audio to the
other speaker, and whether its amplifier is shared with the body speaker's, is the board's own business
([feature matrix](../feature-matrix.md) for which radios have one, and the radio's hardware page for its wiring).

This is not 4.4, which is a second path to the *same* amplifier for while the stream's own output can't be heard.

Stored in `settings_t.sound_flags` (`SETTINGS_SOUND_HANDSET_SPK`); a record written before it reads as off. Test:
`speakerOutTest`.

### 4.3 Signaling tones (CONFIG_SIG_TONES)

Short tone sequences at three events, on the speaker, on air or both, set separately for DMR and for FM
(`core/radio/sigtone.h`, Settings > Sound). Each sequence is up to 10 steps of `{Hz, ms}` (`SIG_STEPS`), at most 900 ms in
all (`SIG_MAX_MS`), a pause being a step of 0 Hz: the shape of the rows of a CPS alert tone page.

| Event | Where it fires | Default (the output setting 0) |
|---|---|---|
| start (`SIG_EV_BEGIN`) | DMR: the talk permit's place. FM: when the transmitter keys | DMR: the talk permit (`talk_permit`). FM: none |
| end (`SIG_EV_END`) | DMR: our transmission is over. FM: PTT released | DMR: none. FM: the roger beep, if `roger_beep` is on |
| idle (`SIG_EV_IDLE`) | DMR: a call heard ended. FM: the squelch closed after a reception | DMR: the call end beep. FM: none |

Output (`sig_out_t`): *default* leaves the row above as it was and an older settings record reads it, *off* silences
the event (the talk permit, the call end beep and the roger beep included), *speaker*, *on air* and *speaker + air*
replace it with the sequence. The idle event has no on air copy: `clamp_settings` maps it to what the speaker can do. The FM start tone
on air plays right after the transmitter keys (`fm_lead_start`, on the `roger_seg` chain through `tx_tone`) and the
microphone goes live when it ends; releasing the PTT during it cancels it. A board without `tx_tone` sends none. A channel with "no beep" has none of
the speaker or on air copies. The tones on the speaker are the `BEEP_CUSTOM` pattern of `beep.c` (`beep_play_custom`:
two copies of the steps alternate, so a pattern still playing is not rewritten), and a *default* output keeps the fixed
beeps and their Settings > Sound switches (the FM roger beep has none: `roger_beep` is set over the debug link). The sound is the event's chain (`sig_chain`): up to `SIG_STEPS` (10) steps, each a frequency (0 = a pause, up to
`SIG_HZ_MAX`, 3400 Hz, a multiple of `SIG_HZ_UNIT`, 10 Hz) and a length (multiples of 10 ms), the same shape as the Frequency / Period rows of a CPS alert
tone page. A step of length 0 ends the chain, and the whole chain is cut to `SIG_MAX_MS` (900 ms: on air the call stack holds the over open for three superframes, about 1.08 s). A chain with no step
is the event's standard sound (the permit beep at the start, the call end beep otherwise). Settings > Signaling tones
edits the three chains in `settings_t` (the `sig-chain` screen, [ui.md](ui.md) 2): nothing is built in beyond that standard
sound.

The three events are also keys of the codeplug's settings area (0x0007-0x0009, [codeplug-settings.md](codeplug-settings.md)
3.3): the outputs and the chain of an event, as one record. A key that is present holds over the radio's own copy, and a
change from the menu writes the event's record (one write for a step's frequency and length) as every keyed setting
does (5.2). A record with a value the setting can't take reads as absent. Without `CONFIG_SIG_TONES` the keys are kept
and carried but do nothing.

| On air | How |
|---|---|
| DMR start | `ambeVoiceTxTone` is asked for as PTT goes down; the encoder sends the sequence in place of the microphone from the transmission's first block, after the headers. The encoder waits for room in its queue (`AMBE_VOICE_QUEUE`, 8 frames) before each block of the tone, so none of it is lost to an overflow |
| DMR end | asked for as PTT is let go while on air, with the microphone muted after it (`final`). The call stack holds the over open while the source is busy (`dmr_voice_source_t.busy`: the tone not yet pulled), one superframe at a time, at most `DMR_CALL_TX_TAIL_HOLDS` (3, about 1.1 s). A time-out ends the over at once |
| FM end | `roger_poll` steps through the sequence with `hal_radio_t.tx_tone`, from each step's own start (a step begins at the first poll, `RADIO_POLL_MS`, after its time), then unkeys. The default is the two step roger beep. A board with no `tx_tone` sends none |

The tone is encoded as a tone frame (`VOCODER_OPT_TONE_FRAMES`) with the noise reduction off while it plays, and the
options are put back after it. AMBE is a speech codec: a steady tone passes, a sequence of steps shorter than about
60 ms is two or three frames each and may sound rough, and what another make's radio does with a tone frame is not
specified here. A start tone is sent with the host's audio (USRP) never, and a start tone longer than the encoder queue
can hold waits for the call stack, which delays the voice that much. The tone counts in the TX time-out.

The DMR on air copy carries `SIG_AIR_GUARD_MS` (60 ms) of silence on its outer side before a start tone and `SIG_AIR_END_GUARD_MS` (100 ms) after an end tone, which a receiver slow to close its audio cut now and then at 60. A
link that drops the first or last frames of a transmission (a hotspot, a repeater that opens late) then loses the
silence and not the tone. The guard counts in the tone's length for the tail hold: 900 ms and the longer guard (1000 ms) are inside the
three superframes (1080 ms) the over is held for.

On the speaker the start tone follows the board. A board with `CAP_BEEP_NOT_ON_AIR` plays a DMR start tone before
keying, in the talk permit's hold (`permit_before_key`). A board with `CAP_BEEP_NOT_IN_FM_TX` plays the FM start tone on
the speaker before keying (`fm_start_before_key`): it can't play the speaker while it transmits FM (it gates the codec's
speaker PCM because the ring playback mixes into the modulator, or it switches the speaker amplifier off). The two flags
are independent: a radio can play beeps in one mode's transmission and not the other's, and the flag is set whether or
not DMR is built in. The radio stays on the receive frequency while the tone plays, for at most `FM_PREKEY_MAX_MS`
(1200 ms), and the carrier follows. The squelch handling doesn't run during the wait, so a signal that arrives then isn't
heard. A PTT let go meanwhile never keys, and the channel is checked again before it does. The 1750 Hz burst key keys at once, without the wait, because the repeater needs the tone and not the speaker's copy. A channel's key-up burst (`channel_t.tone_burst`) starts once the carrier follows the wait. A board with `hal_radio_t.tx_tone_side` (the modem's sidetone) hears an FM start tone set to speaker + air from the tone sent on air: the core turns the sidetone on with the tone and off when it ends, and plays no separate beep. The end
tone plays once the transmitter is off, and on a board whose audio path is closed while the DMR engine sends its last burst
(`hal_audio_t.speaker_blocked`) a little after that: audio queued while the path is closed is dropped when it opens, so the
core waits for it, at most `DMR_END_WAIT_MS` (400 ms), and then plays it whole.


### 4.4 The speaker's second output

Some speakers have no level while DMR is on air: the codec output that feeds the amplifier loses its supply in
transmit. A board with another path to the amplifier (a PWM pin) gives that path as `hal_audio_t.spk_aux`
(`hal_spk_aux_t`), and the core sends the speaker's sound there while the board says the stream's output can't be
heard (`active`). The users of the stream don't change: beeps, DMR and P25 voice take the stream from `pcm_audio()`,
which wraps the board's (`spk_aux_stream`, `core/radio/spk_aux.c`), and every block they fill passes through
`spk_aux_block`:

| Step | When | What |
|---|---|---|
| Lead | the first block with sound | `power(SPK_AUX_ARMED)`: the amplifier on, the speaker muted; the block is queued (`write`) |
| Open | `lead_ms` of blocks queued | `power(SPK_AUX_OPEN)`: the output plays its queue, so the sound starts `lead_ms` late and whole |
| Mute | `lead_ms` and one block of silence queued after the sound (a block the stream hands over early makes the queue a block deeper) | `power(SPK_AUX_ARMED)` |
| Off | `tail_ms` later | `power(SPK_AUX_OFF)` |

Each block moved to the output goes down the stream as silence. A sound in the tail is queued again with the
amplifier still on. When `active` turns false (the radio stops transmitting), the output goes off at once and the
stream's own output plays from the next block. The mic gate (4) holds from the first queued block until the output is
off, so the beep's echo stays off the air. A board picks `lead_ms` long enough to keep its amplifier's turn-on step
out of the sound. `tests/host/spkAuxTest.c` checks the sequence. There is no build switch: the core reaches its step
only through the table the board names (`hal_spk_aux_t.core = SPK_AUX_CORE`), so a board without the output links no
step code.

## 5. Power

### 5.1 Battery

The radio core reads `battery_mv` every second (not while transmitting nor for 3 s after: the sag under TX is not the
battery's state) and shows `battery_mv`, `battery_pct` (the board's) and `battery` (ok / low / critical). Thresholds
are per board (`board.battery_low_mv`, `battery_critical_mv`; 0 means no warnings; values in each radio's hardware
page). Three readings in a row
below a threshold lower the level; it goes back up 200 mV above it.

A board may also give `board.battery_empty_mv`, the level below which the radio can't run its loads. Three readings in a
row below it switch the radio off, whatever the `battery_off_s` setting. At start-up the battery needs 100 mV more
(`batt_can_start()`), so the run-time check doesn't switch the radio off right after the start. Below that, the red LED
(if the board has one) blinks five times, fast, and the radio switches off before the display, the storage and the radio
chips come on, instead of resetting over and over. A radio with a FOTA BL2 makes the same check there first,
before any install step ([fota.md](fota.md) 5). 0 means no such level.
A board that can tell when its charger is charging gives `hal_power_t.charging` (NULL otherwise). The UI reads the hook
with the battery, once a second, and draws a lightning bolt through the battery icon, the level kept, while the hook returns true; the
debug link reports `charging` (`debuglink.md`, view 7). Charging changes nothing else: warnings, battery save and
the transmit checks run as on battery.

A board with `CAP_NO_BATTERY` (a mobile on a fixed supply) has no battery monitor. The core never reads
`battery_mv`, the level stays ok, `battery_pct` and `battery_mv` stay 0, and nothing warns or refuses a transmission
for the battery. The UI shows no battery icon, percentage, Battery saver setting or Low battery warning setting. The
debug link reports `battery=none` (with `battery_pct=0` and `battery_mv=0`), `/status` leaves
`battery_pct` and `battery_mv` out, and SNMP reports rfoundryBatteryVoltage 0, rfoundryBatteryPercent 0 and rfoundryBatteryState
ok(1) without ever sending rfoundryLowBattery.

Such a board may measure its DC input instead: it sets `hal_power_t.supply_mv`, and `board_volts()` (`hal/board.h`)
says `BOARD_VOLTS_SUPPLY`. The radio core reads it once a second, outside transmissions like the battery, into the
view's `supply_mv`. Nothing acts on it: no level, percentage, warning, TX refusal or power off, since no supply
thresholds are defined yet. The UI's last tool is then Supply, showing the reading in volts (13.8 V), with no battery
settings. The debug link has `supply_mv` in place of `battery_pct` and `battery_mv`, `/status` has `supply_mv`, and
SNMP reports as for no battery. The feature matrix and the web site show each radio's reading: Battery, Supply or
None.

### 5.2 Low and critical

Low: the battery low beep, again every 2 minutes; the backlight is capped at 30 % (5.3). Critical: the critical beep
every 30 s, every transmission refused (`tx_deny=battery`), and with `battery_off_s` set the radio core asks for
power off after that long (`power_off=1`, `radio_power_off_wanted()`); `core/app/app.c` then powers off as with the
switch.

### 5.3 Backlight

`radio_backlight_pct(brightness, idle_ms)`: the UI's brightness, dimmed to a fifth (at least 5 %) after
`backlight_dim_s` without input, off after `backlight_off_s`, capped at 30 % while the battery is low or critical.
The UI owns the backlight and calls it; the radio core doesn't drive the backlight itself. A board's keypad light
(`hal_display_t.set_key_light`) follows it: on only while the backlight is at the set brightness (`batt_key_light`), so
off when it dims, goes off or is capped on a low battery.

Either time 0 means never: `backlight_dim_s` 0 never dims, `backlight_off_s` 0 never turns the backlight off, so a
dim time with off 0 dims and stays on. The UI's setting (`UI_SET_BACKLIGHT_S`, Settings > Display > Backlight
Dim/Off) carries both in one value: a time T > 0 dims after T and goes off after 4T, 0 is always on, and -T dims after
T and never goes off (the "T/dim" choices).

Idle time restarts on input and while `radio_view_wakes(view)` holds: something the user would want to see. With the
backlight off, a key only wakes it, except the ones `ui_app_key_while_dark` lets through (PTT, Monitor, Emergency).
Emergency sends only its long press, so it must act on the first event.

| State | Wakes | Why |
|---|---|---|
| `RS_TX`, `tx_auto` 0 | yes | the user's PTT (or VOX) |
| `RS_TX`, `tx_auto` 1 | no | the radio's own: a data list (ARS, ACK, LRRP answer, IP), a roaming probe, an APRS beacon |
| `RS_TX_DENIED` | yes | PTT held: the screen says why |
| `RS_RX`, FM | yes | the squelch opened: something plays |
| `RS_RX`, FM, on the APRS frequency with APRS audio muted | no | nothing to hear (Monitor open: yes) |
| `RS_RX`, DMR, `dmr.state` `RDMR_RX` | yes | a call that plays |
| `RS_RX`, DMR, otherwise | no | data heard (ARS ACK, others' CSBKs), a call not played (other talkgroup, encrypted) |
| `RS_RX`, `bcast` | no | a broadcast program plays continuously |
| `hotspot` | no | the host's traffic |

What does reach the user (a message, call alert, private call, radio check result, emergency) comes as a UI banner
or screen, and the UI wakes the backlight for it (`ui_app_take_wake`). `last_tx_ms` in the view records when the
last transmission began, so an unattended one can be placed afterwards (debuglink.md 3.7).

### 5.4 Receiver battery save (CONFIG_BATTERY_SAVE, `rx_save` off by default)

On an idle FM channel after `rx_save_idle_s` without activity (keys, requests, receptions, PTT), the receiver sleeps
200 / 400 / 800 ms and listens 100 ms (`rx_sleeping` in the view). Any signal in the listen window keeps it awake;
anything else (a key, a request, MONITOR, scan, VOX, DMR channel, hotspot, a channel with the codeplug "no eco" flag,
APRS receive listening on the APRS frequency, `aprs.md` 5.3) stops it. The board's `rx_sleep` hook turns the receiver off and back on. A board that sets `rx_sleep_dmr` also lets a
trunked system's power save use it on a DMR channel (`dmr-trunking.md` 7.13). On air
on an AT1846S board since 2026-10-10 (`test_battery_save*`: cycles when idle, MONITOR and a call wake it); the setting stays off by default.

### 5.5 Power switch

A radio has one of two kinds, and `core/radio/power_switch.h` has the rule for both. A board gives only which one it
has (board trait `BOARD_POWER_BUTTON`) and its level now, unfiltered (`hal_power_t.switch_off`):

| Kind | Off when | At start-up |
|---|---|---|
| A switch on the volume knob (handhelds) | It has read off at three polls in a row, 100 ms apart | Its position counts from the first poll, so a knob turned off during the start-up is never missed |
| A power button (mobiles) | It has been held for 20 polls in a row (2 s). A shorter press doesn't count toward the next | The press that switched the radio on is usually still held, so it counts only once it has been seen released |

Neither cuts the supply: the MCU holds its own with the power latch. Where the knob's switch only breaks the battery
sense line, the unfiltered battery reading drops to about 0 V the moment the knob turns off, and the board's
`switch_off()` is a reading below 5.5 V. That sits well under a flat 2S pack (critical 6.0 V), so a weak battery never
reads as the switch. The board answers false for the first 1.5 s after power-up while the readings settle.

`core/app/app.c` polls the switch every 100 ms once the radio runs, and switches off: settings saved, latch released.
The start-up looks at the knob twice (`power_start_check()`, `core/app/power_off.c`): before the storage is mounted,
and once every write of the start-up is done, before the radio is set up. A step under way is never cut, so a slow
mount ends first. A knob at on costs the start-up no time.

The latch drops under the storage lock, so no flash write is cut (a codeplug write of many blocks can stop between two
of them; the next start finishes it). If the knob is turned on again before the supply is gone, the knob holds the
supply with the radio already shut down: the radio restarts 2.5 s after the latch dropped.

On some radios external power (a charger, a computer on USB) runs the MCU with the switch off. Such a board has a
second-stage bootloader that reads the switch (its `stage_board.switch_off`), and the radio then charges with that
stage's charging screen up. The application only restarts into it (`hal_power_t.switch_at_start`, built with the board
trait `BOARD_CHARGE`):

| When | What the radio does |
|---|---|
| Starts with the switch off | The second-stage bootloader lets go of the supply and shows the charging screen: the battery with a bolt while it charges, its level, redrawn every 5 s. The switch on for 100 ms restarts the radio, which then starts as usual ([boot/README.md](../../boot/README.md)). |
| Switched off and still running 2 s later | Restarts (crash log reason `O`): into the charging screen with the switch still off, or as usual when it was switched back on in those 2 s. |
| Too flat to start (five red blinks, screen dark), then switched off and still running 2 s later | Restarts the same way, into the charging screen. |

### 5.6 Time of day

RadioFoundry keeps no wall clock. `hal_time.h` gives only time since start-up, and that is what every record uses: the crash
log's `uptime_ms`, messages (`ui_msg_t.age_ms`), call history and the APRS station list ("14m ago"). Nothing on the screen shows a time of day, so a
radio never shows a made-up one after power-on.

The only time of day is the UTC time a GPS or host NMEA fix carries. It travels with that position into DMR GPS and
LRRP reports. A fixed position carries none, and the reports leave the time out (`utc_hms` 0xFFFFFFFF, date 0).

Some radios have a real-time clock, and some keep it running through power-off. `board.toml` `[hardware] clock`
records which, with its source (`backed`, `unbacked`, `none`, or `unknown`), and the feature matrix and the site show
it. A clock driver arrives behind a hardware switch (`CONFIG_RTC`, `hardware` in `tests/hil/features.toml`). Until GPS,
the network or the user sets it, the radio shows "no time", and records keep using uptime or mark the time unknown.

### 5.7 LEDs

The radio core drives the board's red and green LEDs (`board.power->led`); `view.leds` (debug link `leds`) is what it
drives. Red: transmitting. Green: a reception that plays (FM squelch open, a DMR call played), but not a broadcast station.

Two capabilities change that, for a board that sets them ([feature matrix](../feature-matrix.md)):

| Capability | What the core does |
| --- | --- |
| `CAP_LED_RGB` | The core also drives `LED_BLUE`. Green with blue (cyan): a DMR call played. Red with green (orange): an SFR repeater role is on and not transmitting |
| `CAP_LED_SCAN_FLASH` | Green flashes, `RADIO_LED_SCAN_STEP_MS` (250 ms) on and off, while a zone or VFO scan runs and nothing else lights the LED. Dual watch doesn't flash |

Two timed signals go over that (`radio_sm.c` `led_signals`, the times in `radio_sm.h`), for radios without a screen above all:

| Signal | LEDs |
| --- | --- |
| Waking a repeater (DMR, PTT through a repeater that isn't up) | red once per wake-up burst sent, `RADIO_LED_WAKE_MS` (100 ms) each, dark while the radio listens for the answer. The call stack counts the bursts (`dmr_call_view_t.wake_sent`) |
| A TX deny, every reason (`RS_TX_DENIED`), and a repeater that didn't wake after a short press was let go | red, green, red, green, red, green, `RADIO_LED_DENY_STEP_MS` (100 ms) each, once, with the deny tone (none for a busy channel, 3.1); then what the state shows. A transmission that starts during it ends it |
| The PTT line stuck low, which only a power cycle releases ([gotchas](gotchas/16-input.md) 16.5) | red and green in turn, 125 ms each, until the power cycle |

Once the repeater answers and the voice goes out, red is solid as for any transmission. The tick and the poll keep
calling `outputs()` while a signal runs, so it keeps time when nothing else changes.

The green state before the timed signals also goes to the board as `hal_radio_t.rx_open` (optional, sent on change):
receive audio from a signal is open, P25, NXDN and YSF calls included. A board whose own noise reaches the audio only with
a carrier present uses this state: backlight PWM that reaches the synthesizer, for one.
A beep or other local PCM alone never sets `rx_open`.

## 6. TX power, calibration, band limits

Checked, unchanged: the board clamps the power level, uses the calibration table's drive value for the band and level,
and refuses a TX frequency outside the board's bands (`tx_deny=band`). Without a calibration the board either drives
a low fixed value or refuses to transmit; the board's hardware page says which. While a hardware option is pending
(`board_hwopt_pending`, `hal/hal_hwopt.h`: unset, or stored and waiting for a restart) the core refuses PTT itself with
`tx_deny=hwopt` (the screen names the option), before the board is asked: a board may still key while a restart is
due. When the board's `tx` refuses a frequency inside its bands, the reason is `tx_deny=hwopt` while an option is
pending, then `tx_deny=no_pa_cal` ("Power level not calibrated", hint "Pick another power level") when the board's
`tx_drive_level` gives the power level no drive at the frequency but another level one, else `tx_deny=refused` ("Radio
refused to send"); never `band`. A P25, NXDN or YSF transmission whose provider path fails mid-call ends with
`tx_deny=refused` too, while PTT is held ([air-interface.md](air-interface.md) 6.2).

### 6.1 Reference trim

Settings > Advanced > Freq trim: a fraction of the reference, -10.0 to +10.0 ppm in 0.1 ppm steps, 0 by default
(`core/radio/ref_trim.c`). It is for a radio whose reference oscillator is off even with its calibration: it moves
receive and transmit together, FM and DMR. A fraction of the reference moves every carrier by the same fraction, so
one value holds on every band; the Hz it comes to grows with the frequency.

| Trim | At 440 MHz | At 144 MHz |
|---|---|---|
| 0.1 ppm (one step) | 44 Hz | 14.4 Hz |
| 4.5 ppm | 1980 Hz | 648 Hz |
| 10.0 ppm (the limit) | 4.4 kHz | 1.44 kHz |

The value is held in parts per billion (ppb, 100 a step), an int16: `hal_radio_t.ref_trim`, `settings_t.ref_trim_ppb`,
the debug link. The UI stores it and applies it at start-up and on each change with `radio_set_ref_trim()`, which
clamps, rounds to the step and calls `hal_radio_t.ref_trim` when the value differs from the one the board has (the
board starts at 0, so a start-up with no trim calls nothing). The debug link's SETTING op 35 sets it in RAM only.

| Board | Trim |
|---|---|
| with a reference control (`hal_radio_t.ref_trim` sets it) | adds the trim to the control its calibration sets, at every tune; its hardware page gives the scale |
| with synthesizers only (`hal_radio_t.ref_trim` keeps the value) | programs each RF chip at f x (1 + trim) instead of f, at every tune and burst (`ref_trim_tune_hz`). A superhet's LO takes f x (1 + trim) + IF and its IF stays as it is: both chips run from one reference, so the IF's share of the error cancels |
| without the hook, or built with `CONFIG_REF_TRIM=n` | the row is hidden; nothing changes |

The hook returns whether the board takes the trim at the next tune. A board that applies it at once returns false;
one that applies it when it tunes returns true, and the caller (the UI, the debug link) then asks the radio task to
tune again (`radio_req_retune`, the `RREQ_RETUNE` request). A tune ends a reception in progress, so the radio task tunes
once the trim has held still `RADIO_RETUNE_SETTLE_MS` (400 ms), not at each step: when idle, after an APRS
transmission, or at the end of a transmission or the hotspot. Until then the hotspot or a transmission in progress
keeps the trim it started with on receive. The RF chips' bus stays the radio task's.

The value is a correction to enter by hand: measure the carrier against a reference (a frequency counter, a service
monitor, or a hotspot's MMDVMCal BER test) and enter the error with its sign reversed. A radio 2 kHz high at 448.7 MHz
is 4.5 ppm high and takes -4.5 ppm. [feature-matrix.md](../feature-matrix.md) lists which radios have the hook.

### 6.2 Receive past the band table (CONFIG_RX_EXT)

A board may list receive-only ranges past its rated bands: the last `board_t.rx_ext_count` entries of `bands`, with
`tx` false. They count only while `*board_t.rx_ext_on` is set.

| Rule | Detail |
|---|---|
| Setting | Settings > Advanced > RX past bands, off by default. Stored in `settings_t.cp_flags`, cleared by a factory reset. Hidden on a board with no range. A radio with no VFO and no menu lists its ranges without `rx_ext_count`: always in force, since only a channel programmed there tunes there. |
| Table | Everything that reads the bands uses `board_bands()` and `board_band_count()`: the VFO's tuning and wrap, the keypad entry, VFO scan, the channel editor, `rigctld` and the debug link's `board.bands=`. |
| Variants | A board whose hardware variants lock over different ranges builds with `BOARD_BANDS_ALT` and defines `board_bands()` itself: one table per variant, all of `band_count` entries, picked once start-up knows the variant. |
| Transmit | Never: `board_in_band(hz, true)` skips the entries, so PTT gives `TXDENY_BAND`. |
| Modes | Every mode the radio receives. Only the air and broadcast bands are limited to AM and FM ([airband-and-broadcast.md](airband-and-broadcast.md)). |
| Turning it off | The radio core reloads. A VFO past the table returns to a band; a channel there stays stored and doesn't tune (6.2.2). |

A board's ranges come from its receiver chip's documents and, where measured, from where its synthesizer locks.
Ranges are separate entries, so a gap between them (where the synthesizer can't lock) is refused like any frequency
outside the table. Front-end filters may cut sensitivity well inside a range, and spurs aren't specified. A radio's
ranges, and which of them are measured, are on its hardware page.

### 6.2.1 Synthesizer lock

An edge can drift with temperature, and units differ, so the radio also watches the lock itself. A board whose RF chip
reports lock sets `radio_status_t.unlocked` from its status poll; a board that can't tell leaves it false.

| Rule | Detail |
|---|---|
| Debounce | A change counts after `RADIO_UNLOCK_POLLS` status polls in a row (100 ms), lost or back, so one wrong read while the synthesizer settles or hunts doesn't. |
| View | `radio_view_t.rx_unlocked`, debug link `rx_unlocked`. |
| Screen | Home shows "Can't tune this frequency" in place of the meter and last activity, while the radio isn't transmitting. |
| Transmit | Refused with `TXDENY_UNLOCKED` on a channel that transmits on its receive frequency: the transmitter shares the synthesizer and would key off frequency. A split channel keys (its transmit frequency may lock). |
| Scope | Any frequency, rated bands included. |
| Build | `CONFIG_SYNTH_LOCK`, derived: on with `CONFIG_RX_EXT` on a board that sets `BOARD_SYNTH_LOCK := y` in its `config.mk` (its driver fills `unlocked`). Other builds have none of the code; `unlocked` stays in `radio_status_t` as the hook for any RF driver. |

### 6.2.2 A channel outside the bands

A codeplug can hold a channel whose receive frequency is in none of the board's bands: one written for a radio with
other bands, or one in the receive range past the bands after that range is turned off. `board.radio->rx()` refuses the
frequency and the receiver stays on the last one, so the core works such a channel as one it can't hear and never calls
`rx()` for it.

| Rule | Detail |
|---|---|
| Test | The receive frequency against `board_in_band()`. The radio core treats the channel as it treats one of a kind it doesn't run ([channel-modes.md](channel-modes.md) 6). A P25 trunked channel is left out: its follower checks each frequency it tunes to. |
| View | `radio_view_t.rx_off_band`, debug link `rx_off_band`. |
| Screen | Home shows "Can't tune this frequency", as for a lost lock. |
| Receive | Silent, Monitor included. No DMR, P25, NXDN or YSF engine runs, and APRS and host audio get no receive audio. The level reads `RADIO_OFF_BAND_DBM` and the noise 255. |
| Scan, dual watch | Never a stop, and never one of the two channels. |
| Transmit | Refused with `TXDENY_UNLOCKED`, also when the transmit frequency is in a band or the channel is receive only. Without a receiver there is no busy check, and in DMR no repeater or reply to hear. DMR data and the emergency alarm are refused with it, and the alarm reports failed at once. |
| Tier III | The engine asks the core for each frequency (`t3_cfg_t.tunes`) and never goes to one outside the bands: a control channel there isn't hunted, a neighbor site isn't sampled, a move is ignored and a call isn't followed. |

### 6.3 Talkaround and reverse

On a duplex channel (its TX frequency set and not its RX frequency), the radio can leave the repeater for now:
talkaround transmits on the receive frequency, to the stations that hear the repeater's output; reverse swaps the two
frequencies, to hear a station on the repeater's input; FM only. Both are temporary changes (`ux/principles.md` P7): the stored
channel never changes. `view.split` (`RADIO_SPLIT_OFF`, `_TALKAROUND`, `_REVERSE`) says which is in effect; `view.ch`
has the frequencies and tones in effect, set from the channel's own (`base_rx_hz`, `base_tx_hz`, `base_rx_tone`,
`base_tx_tone`) by `split_apply`.

| Rule | Detail |
|---|---|
| Request | `radio_req_split(split)`, RREQ_SPLIT. Refused while transmitting or in hotspot mode (busy), for a value past `RADIO_SPLIT_COUNT`, for reverse on a DMR channel, where `view.split_ok` is false and while a satellite pass is tracked or its restore waits (Doppler sets the frequencies). |
| Where | `view.split_ok` (`set_temporary`): a channel, not the VFO (its offset is its own setting), with a TX frequency other than its RX frequency, not RX only, not a trunked channel (the system says where). It doesn't follow a satellite pass, so the key's toast during one names a step the request refuses. A pass that starts while a split is on ends the split, and the pass ends on the channel's own frequencies and tones; a transmission under way keeps the split's until it ends. |
| Talkaround | TX on the RX frequency. FM: the TX tone becomes the RX tone, so the radios listening to the repeater with tone squelch open; a channel without an RX tone keeps its TX tone. DMR: one frequency, so the call stack runs direct (`cfg.rmo` false), as a direct mode channel does. |
| Reverse | RX on the TX frequency, TX on the RX frequency, the FM RX and TX tones swapped. Not on DMR: the call stack would keep repeater framing (`cfg.rmo`), and a radio heard on the repeater's output couldn't answer, with no repeater sync there. A mode change to DMR for now ends it (`split_dmr`): back to the repeater. |
| Tone burst | A channel's access burst (`channel_t.tone_burst`) is not sent at key-up while a split is on: the transmission doesn't go to the repeater's input. |
| Tones | Each change of the split sets both tones from the channel's own, so a tone chosen for now ends with it. While a split is on, no tone counts as a temporary change (no `RADIO_TEMP_*_TONE`), so Save to channel never writes one. |
| Ends | With the other temporary changes: a channel change (scan, dual watch, zone), BACK on Home, entering the VFO, a codeplug write. `view.temporary` is set while one is in effect, so Home shows the temporary dot. |
| Kept | Dual watch keeps it per channel, with a tone chosen for now under it, and a detour returns to it (`radio_dual_keep_t`). |
| Save to channel | Never saves it: frequencies are not saved fields, and tones aren't flagged while it is on. Offered, and Home's hint says "Hold OK save", only when another temporary change is in effect (`view.temp`); the save then ends the split with the other changes. |
| Copy to VFO, New from current | Copy what is in effect: talkaround gives a simplex VFO, reverse the swapped pair. |
| Home | The status strip's mode word: DIR for talkaround, RVS for reverse, after SCAN and ROAM, before MON (`ui_split_word`). |
| Key | The side key function Talkaround/Rev (`KEYFN_SPLIT`, [ui.md](ui.md) 3.1) steps repeat, talkaround, reverse and back (on DMR repeat and talkaround only), with a toast of the strip's word: RPT, DIR, RVS. On a channel without `split_ok`: "Not used here". In hotspot mode the Hotspot screen takes every key ("Hotspot on: OK stops it"). |
| Debug link | The `core` view's `split=` (0, 1, 2) and `split_ok=`. |

Host tests: `test_split`, `test_split_dmr`, the satellite pass in `test_satellite_override` and the P25 trunked channel in `test_p25_trunk_tx` in
`tests/host/radioCoreTest.c`; dual watch and the tone burst in `tests/host/radioFeaturesTest.c`; the key in
`tests/host/uiFlowTest.c`.

## 7. Verification status

Host-tested (`radioFeaturesTest`): scan engine and glue (zone, skip flags, nuisance, resume modes,
priority, dual watch with its wait and looks and the debug link's requests during it, VFO band scan, mixed FM / DMR, a DMR call already in progress with a direct mode carrier and a
late entry at every superframe phase, PTT and retune behavior), battery levels and power off, beep
patterns and mixing, vibration patterns and their timing through the radio core, TOT warning, BCL, inhibit, roger beep, burst, DTMF timing and refusals (`inputTest` for the key routing), VOX, battery save, DMR permit / call-end beeps.
On the radio (`docs/testing/on-air-coverage.md`, HIL 2026-10-10): zone scan stopping for DMR calls, VFO scan, dual
watch, the battery saver, the 1750 Hz burst and the roger beep on air; TX inhibit and the TOT warning on the radio's
state; VOX only in silence (the `mic_level` hook is unverified); whether PCM beeps play in FM mode is still open
(`beep.no_stream` / `beep.blocks` answer that).
