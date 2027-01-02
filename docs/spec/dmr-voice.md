<!-- SPDX-License-Identifier: MIT -->

# DMR voice calls

What the voice side of the DMR stack does above the modem (`dmr-modem.md` covers the air interface and the modem
contract). Code: `core/dmr/call` (the call stack), `core/dmr/dmrPrivacy.c` (basic privacy), `core/radio/radio_sm.c`
(the radio core: channel, contacts, settings), `core/codeplug` (contacts, settings, the DMR ID database). Protocol
references are ETSI TS 102 361-1 and -2.

## 1. Who we hear

A voice call on our timeslot and color code starts from a voice LC header or by late entry (section 4). It is played
when it passes the filters, and shown either way. Digital monitor (hear all, below) also takes calls on any color code
and either timeslot (`dmr_listen_filter_t.any_cc`, `.both_ts`; the modem gets no color code filter and, through a
repeater, no slot lock). The first call heard keeps the voice until it ends: bursts on the other slot meanwhile are
dropped. On a TDMA direct-mode channel, voice bursts B-F keep the slot established by burst A's TS1 or TS2 sync, even
though their center field carries embedded signaling instead of sync. Once a call is active, the modem's slot-counter
phase keeps that slot if a later burst's slot label changes; a burst on the intervening phase is still dropped. The
phase comes from the call's voice bursts, and through a repeater only from those with a slot number: after a receiver
restart the modem numbers no slot until the CACH is read again, and a burst from that time may be the other slot's,
even when it carries this call's LC. Turning digital monitor on or off changes only the modem's filters: the call
being heard and the reply window stay, and a call heard as not ours plays at once. The view gives the call's color
code and slot (`rx_cc`, `rx_ts`; the slot 0 when unknown, the code from the first burst that carries one, never burst
A) beside the channel's (`cc`, `ts`), which PTT always uses.

| Call | Played when |
|---|---|
| Group (FLCO 0) | its talkgroup is the talk target's, all call (0xFFFFFF), in the channel's RX group list (listen list), the reply target's during the reply window, the talkgroup a one-shot target stands in for, on the one-shot's timeslot (section 2, item 0), or hear all, "digital monitor" in the UI (the hear-all latch: the MONITOR key's press toggles it on a DMR channel, its release does nothing (#19); Quick 5; `radio_req_dmr_hear_all`; until the channel changes, DMR stops (a mode change), or BACK on Home; the end of a call doesn't end it, nor does a pause that comes back to the channel: an FM APRS beacon or a roam probe (#2112). A zone or VFO scan started with it on keeps it on at every stop and latches it on the channel the scan ends on; turning it off during the scan ends it for the scan, [radio-features.md](radio-features.md) 2). On a trunked channel it follows every talkgroup's grant instead ([dmr-trunking.md](dmr-trunking.md), Grants): the call plays on its own slot and the system's color code, not any |
| Private (FLCO 3) | addressed to our ID (the channel's DMR ID override, else the radio's), or all call, or hear all |
| Our own ID as source | not while we transmit. Through a repeater or as an SFR user, also not for `DMR_CALL_OWN_ECHO_MS` (700 ms) after our call ended or was cut short (the repeater's echo of our call), unless the echo has already ended with its terminator. On plain simplex nothing echoes us, so the window does not apply: a hotspot's parrot can answer within 700 ms. Otherwise our ID is judged as any other call, so a parrot's playback of our call plays (#294). A terminator from our ID ends only the call with its LC, never another station's |
| Encrypted | with the applicable privacy key; AES requires the opening PI header and a matching key (section 5) |

A call that doesn't pass is shown as busy ("not played") while it lasts, and counts for polite channel access.

A voice LC header or terminator whose RS(12,9) check fails is not taken. With the channel's Accept invalid CRC
(`dmr_listen_filter_t.accept_bad_crc`, [open-firmware-cps.md](open-firmware-cps.md) 7.3.3) it is taken when the same
9 LC octets are among the last 12 different ones that failed (`core/fec/rx_seen.h`): a system that sends every LC that
way repeats it, and a burst damaged on the air rarely decodes the same twice. A voice burst's embedded LC whose
checksum failed (`dmr_burst_t.lc_bad`, [dmr-modem.md](dmr-modem.md) 2.4) is taken by the same rule, so a late entry on
such a system opens at the second superframe's burst F. A modem whose chip gives no voice before it reports the call
can't do that when the chip reports no such late entry (the modem's or the radio's page says so). The table is shared
with the headers (the same 9 octets) and holds a call's LC, its talker alias and its position together. The call stack
counts those (`rx_lc_taken`).

Some of these systems also send a manufacturer's FLCOs, with FID 0x10, in the embedded LC, while their headers and
terminators carry the standard's (seen on the air). An LC taken by this rule is first rewritten in the standard's
numbers (`dmr_lc_to_standard`), so both name the same call:

| FID 0x10, FLCO | Taken as |
|---|---|
| 0x10 | group voice (FLCO 0, FID 0) |
| 0x20 | group voice with the privacy option (FLCO 0, the FID kept) |
| 0x14-0x17 | talker alias header and blocks 1-3 (FLCO 4-7, FID 0) |
| any other | not taken |

The caller is shown by name when one is known: the channel's talk target and listen list contacts first, then every
codeplug contact with that ID (group and private IDs are separate name spaces), then, for a private ID, the DMR ID
database text (callsign and name, cut to the 16-character name field). The radio core keeps the last four answers
(including "no name"), so flash is read once per new ID.

The emergency service option (bit 7) marks the call (`emergency` in the view, the call screen's warning color). With
`CONFIG_DMR_EMERGENCY` a played emergency call also raises the emergency alert and tone, and the radio's own
emergency calls carry the option (`dmr-emergency.md`).

## 2. Who we talk to

PTT sends to, in order:

0. a one-shot target: the row with the focus in the talk target picker or a list (`radio_req_dmr_focus`, handed over by
   the UI as the focus moves). The focused row takes precedence even when it names the configured target and a reply
   would go elsewhere. PTT talks to it once; after the call the radio follows it (plays its calls and sends to it on
   PTT) for the reply window, then goes back to the channel's target. A focused row that is a contact
   (`radio_req_dmr_focus` carries its index) uses that contact's timeslot override at PTT down. If the index no longer
   holds the same ID and kind, the first matching contact supplies the override. A row without an index or a match
   uses the channel's slot. The Quick settings timeslot beats the override, and the VFO ignores it.
   For a contact, "where PTT goes already" means the same ID, kind and slot, so the same talkgroup
   on the other slot starts a one-shot. The exception is a contact without an override while a reply
   window runs for its ID and kind: PTT is not a new one-shot and answers on the slot in force. An answer on the talk
   target itself has no reply window. The picker's Reply row therefore carries a contact only if that contact goes out
   on the slot the call was heard on (`ui.md`). The target the one-shot stands in for (the chosen or the channel's talk
   target, never a reply target), when a talkgroup, is still heard meanwhile on the one-shot's timeslot only (#1814).
   When the contact's override puts the one-shot on the other slot, that talkgroup is not heard until the reply window
   ends: the radio does not receive both slots. A call played meanwhile starts its own reply window (item 1), which PTT
   answers first; the one-shot comes back after it while its own window runs. A channel change, Reply cancel, a new
   manual target, or the focus moving to the talk target itself end it (`dmr.one_shot`, `dmr.focus_id`).
1. the reply target while the reply window runs: after a call we played, its talkgroup (group call) or its caller
   (private call to us); after our own call, its target again. The window is the codeplug's group or private call
   hang time (rounded up to whole seconds, at most 30 s), or 10 s when the codeplug has none; the reply time setting
   (`reply_s`, 0 to 30 s, Settings > Talk & listen) replaces the codeplug's for both. Changing stored channels ends
   the old reception and its reply, even when both channels have the same contact, slot and color code. BACK on Home
   ends the window, as does a zone or VFO scan leaving the stop (including a skip, #1515). Dual watch keeps it.
2. a talk target chosen for now: a typed ID or talkgroup, a codeplug contact (with its timeslot override), or "call
   back", which takes the last call heard (its caller for a private call, its talkgroup for a group call). An ID or
   talkgroup that is a codeplug contact takes that contact's timeslot override too, however it was chosen. Where the
   target was picked as a contact (a list row, the picker, Up / Down stepping), `radio_req_dmr_target` carries its
   codeplug index, and that contact's override applies if the index holds the same ID and kind when the target is
   chosen. The override is read then, so a later edit or deletion of the contact does not move the slot. Without an
   index (a typed ID, call back, a reply, Recent), or if it does not match then, the first contact with the ID and
   kind counts. Saving the target as the channel's default follows the same rule. `dmr.target_contact` in the radio view
   is the index PTT's target came from (the channel's own contact when nothing is chosen, 0 for none or a reply to
   someone else, including a Tier III reply), and `dmr.target_name` is that contact's name
   (on a trunked system a gateway with digits to dial is named by its number, [dmr-trunking.md](dmr-trunking.md)). The chosen target lasts
   until the channel changes or it is cleared. The VFO keeps the target's ID and kind only, so it shows the name of
   the first contact with them.
3. the channel's TX contact; with none, the first talkgroup of its RX group list (private calls skipped); with neither,
   talkgroup 9. `codeplug_channel_talk_contact()` is the one place this is decided.

The call is unit to unit (FLCO 3) for a private target, else group (FLCO 0).
Choosing, clearing, or calling back a talk target is refused while transmitting, so the target in the voice LC stays
fixed for the whole over. Release PTT before choosing the target for the next over.

For now changes (Quick settings, P7): `radio_req_dmr_timeslot` and `radio_req_dmr_color_code` set the timeslot
(temp bit 0x20; it overrides a contact's timeslot) and the color code (0x40) without touching the channel;
`radio_req_mode` listens in FM or DMR on the same frequencies (0x80). They are refused while transmitting or busy, and
BACK on Home (`radio_req_clear_temporary`) or a channel change undoes them. Save to channel writes them into the
channel. In the VFO the same requests change the VFO's own settings instead (section 2.1).

TX time-out: the channel's codeplug TOT (15 s units) when it has one, else the radio's (180 s by default). The
transmission ends at the next superframe boundary with its terminator, and PTT shows "timed out" until released.

PTT release: the call runs on to the next superframe boundary, up to about half a second, so the voice ends on a
whole superframe. From the release the rest of the call carries silence: the stack stops taking frames from the
vocoder, and a modem with its own microphone path stops using it (`tx_release`). The time-out does the same. The screen
follows the key at once (`radio_view_for_screen`, view `tx_released`, debug link `dmr.tx_released`) and the LED follows
the RF. A modem that makes the voice itself needs no audio queued in the stack, so it keeps fewer bursts ahead of the air
(`dmr_call_config_t.tx_ahead`, 2 rather than `DMR_CALL_TX_MAX_INFLIGHT`): each one is 60 ms more before the end goes out.

Stalled modem: PTT release and the time-out both wait for a superframe boundary, which only comes while the modem
sends bursts. When the modem takes no burst for `DMR_CALL_TX_STALL_MS` (1.5 s; a burst counts when it is queued or its
slot starts), the stack aborts the transmission and returns to receive with `DMR_TX_ERR_STALLED` (`dmr.tx_error=stalled`
on the debug link). With PTT still held the radio shows "Modem refused to send" until release. A modem without slot
timing (a modem that stops answering) otherwise kept the radio keyed until the battery came out
([gotchas](gotchas/03-tx-rx-pa.md) 3.12). Through a repeater, before the first burst's slot, the wait is 300 ms longer
(`DMR_CALL_TX_ALIGN_GRACE_MS`): the modem's own aligned-start timeout (1.5 s and a slot) must come first, so its
refusal wakes the repeater again ([dmr-modem.md](dmr-modem.md) 2.7). With an encoder slow to start, the headers are
the last bursts queued, so without the margin the stall cut comes first.

### 2.1 The DMR VFO

With `CONFIG_VFO` and `CONFIG_DMR` the VFO has a mode, FM or DMR, as a setting of its own, next to its frequency, bandwidth and
tones. In DMR it works like a DMR channel that has no codeplug record behind it:

| What | In the DMR VFO |
|---|---|
| Frequency | The VFO's. RX and TX are the same (simplex, direct mode). A VFO A record written by a CPS with a TX offset keeps it, and then the VFO is a repeater-mode channel by the channel rule (RX and TX differ) |
| Color code | 0 to 15, default 1 |
| Timeslot | 1 or 2, default 1. A contact's timeslot override is not applied: the VFO's slot is the slot |
| Own ID | The radio's, as on a channel without an ID of its own |
| Talk target | A typed ID or talkgroup, or a codeplug contact, private or group. Default: talkgroup 9, as a channel with no contact and no RX group list |
| Heard | The talk target's group, all call, private calls to our ID, the reply window, and everything with digital monitor. The VFO has no RX group list, so no other talkgroup is played (it is shown as busy), as on a DMR channel whose list is empty |
| Power, TOT, privacy key | The radio's, as on a channel (the VFO's power level, the radio's TOT, the radio-wide privacy key) |

Not in the VFO: talker alias (a channel's setting), roaming, the "hear all by default" setting, saving to a channel.

These are the VFO's own settings, so they are not temporary changes: no dot on Home, BACK on Home doesn't undo them,
they stay while the radio is on a channel, and they are kept across power cycles with the VFO's frequency
(`settings-store.md` 3). Squelch has no VFO value: changed in the VFO it becomes the radio's default squelch at once,
so it is not temporary either. The requests are the ones a channel uses and the radio core gives them the VFO meaning:
`radio_req_mode` (needs `CONFIG_FM` and `CONFIG_DMR`; on a channel the mode is no longer a quick menu change, Copy to VFO (2.2) is the way in), `radio_req_dmr_color_code`,
`radio_req_dmr_timeslot`, and `radio_req_dmr_target` / `radio_req_dmr_contact` for the talk target. A typed or
chosen target is the VFO's from then on (`dmr.target_manual` stays 0); "call back" is for now as on a channel and
`radio_req_dmr_target_clear` returns to the VFO's target. All are refused while transmitting.

On a new frequency the call being heard ends, and bursts still queued from the last one are dropped: one of them could
start that call again or claim its timeslot for the next.

A mode change retunes the same frequency. FM to DMR starts the call stack and sets the board to DMR; DMR to FM stops
it, and the VFO's FM bandwidth and tones come back. No sub-audio squelch is set while in DMR, whatever tone the VFO
holds. DMR, P25, NXDN and YSF always receive and transmit with the 12.5 kHz filter, on both receivers. The stored
bandwidth is FM's: a channel or VFO that holds 25 kHz keeps it for FM, and digital modes don't use it. A build without `CONFIG_FM` has a DMR VFO and no mode change; one without `CONFIG_DMR` has an FM VFO only.

A split VFO's TX frequency is set by `radio_req_vfo_tx` (`RREQ_VFO_TX`, the quick tile TX freq, [information-architecture.md](../ux/information-architecture.md) 5): any frequency in a transmit band, 0 for simplex, in the VFO only, not while transmitting or in hotspot mode. The receiver isn't retuned. It is saved with the VFO's settings (`vfo_tx_hz`).

### 2.2 Copy to VFO

From a channel (FM, DMR, or a conventional P25, NXDN or YSF one), Copy to VFO (`radio_req_vfo_copy`, `RREQ_VFO_COPY`) makes the channel's settings the VFO's
own and opens the VFO. It is in the channel's quick menu (tile 4, "To VFO"), on the assignable key function "Copy to
VFO" (`KEYFN_COPY_VFO`, short or long press) and on the debug link (RADIO op 32). It needs `CONFIG_VFO`.

What is copied is what is in effect now, so a temporary change on the channel (bandwidth, tone, mode, color code,
timeslot, power, a talk target chosen for now) goes along. The channel itself is unchanged: leaving the VFO brings
back the channel as it was, without the temporary changes, as any channel change does.

| Channel | VFO |
|---|---|
| RX and TX frequency | Both, so a repeater offset stays (the VFO is then a split VFO; a new RX frequency, typed or stepped, keeps the offset while RX stays in its transmit band and TX lands there too, `board_offset_carries`; a move to another band, or TX off the band, makes the VFO simplex). Direct-mode channels (DMO) copy RX only |
| Mode, bandwidth | Both |
| Power | The level in effect; a channel on "default" stays on the radio's default |
| CTCSS / DCS, RX and TX (FM) | Both. A digital channel has none: the VFO keeps its own for its FM mode |
| Color code, timeslot (DMR) | Both. The slot is the one in use: a timeslot chosen for now, else the talk contact's override, else the channel's |
| Talk target (DMR) | The ID and the group / private flag of what the channel would send now: a target chosen for now, else its contact, else the first talkgroup of its RX group list, else talkgroup 9 (the channel default). A one-shot or reply target is not copied |
| P25, NXDN, YSF | The mode's settings, which the VFO runs on (RAM only, as the VFO's P25, NXDN and YSF settings are): P25 the NACs, talk group, selective squelch and talkaround; NXDN the rate, RANs, group and selective squelch; YSF the DG-IDs and DN / VW, those set on the channel for now where there are. The unit ID stays the VFO's, and so does NXDN's emergency bit |
| FM channel into a VFO that has DMR values | Color code, timeslot and talk target stay as the VFO had them |

Not copied, because the VFO has nothing to hold them: the RX group list, the privacy key, roaming, the data and
emergency settings, the talker alias, TOT and the squelch level (a radio setting, not the VFO's). They apply to the VFO
as the radio-wide values.

The VFO's values are saved as its own settings (`settings-store.md` 3) and the VFO's temporary marks are cleared.
Nothing changes, and the UI says why (`radio_vfo_copy_check`), when:

| Reason | Toast | Debug link status |
|---|---|---|
| No VFO in the build | "VFO: not in this build" | UNAVAILABLE |
| A DMR channel without `CONFIG_DMR`, or an FM channel without `CONFIG_FM` | "VFO: no DMR in this build" / "VFO: no FM in this build" | REFUSED |
| A channel of a kind the VFO can't be (trunked, AES, an NXDN channel that scrambles or enciphers), or one of a kind not running in its mode (parked: the board or the band can't carry it) | "VFO: can't copy this channel" | REFUSED |
| RX or TX frequency outside the board's bands | "VFO: frequency outside its bands" | REFUSED |
| Already in the VFO | "Already in VFO" | UNAVAILABLE |

The radio core also ignores the request while transmitting and in hotspot mode. A scan in progress ends first (the
channel it stopped on is the one copied).

## 3. Talker alias

Receive: header (FLCO 4) and blocks 1-3 (FLCO 5-7) in the embedded LC, in any order, all four formats. 7-bit text
starts at the header's first data bit; ISO 8-bit, UTF-8 and UTF-16 (big endian) at its second. Characters outside
printable ASCII show as one `?` each (a UTF-8 multi-byte sequence or a UTF-16 surrogate pair is one character). The
announced length counts characters, but some senders count UTF-8 bytes or overstate it, so an alias also counts as
complete at the first zero character (padding) or once all four parts are in. A different header (format or length)
starts a new alias; a new talker resets it.

Transmit (`CONFIG_DMR_TALKER_ALIAS`): the radio name (the codeplug callsign, 8 characters) in ISO 8-bit, when the
channel's talker alias setting asks for text on its timeslot. The first three superframes (`DMR_CALL_TX_ALIAS_LEAD_SF`)
carry the voice LC alone; from the fourth, every other superframe carries one alias LC instead (LC, LC, LC, header,
LC, block 1, LC, header, ...) for the whole over, so late entry still finds the voice LC within two superframes. The
lead is for receivers that lose the start of an over and take the first embedded LC they decode as the call's,
whatever its FLCO: one logged a call of ours under a source and talkgroup made of our alias header's text (issue 898).
The modem takes the new embedded LC at the next burst A it sets up; the stack hands it over before queueing that
burst A.

### 3.1 GPS Info

`CONFIG_DMR_GPS` (= DMR). The GPS Info LC (TS 102 361-2 7.1.1, FLCO 8, FID 0) rides in the embedded LC like a talker
alias block. After the FLCO and FID octets: 4 reserved bits, the position error (3 bits: below 2 m, 20 m, 200 m,
2 km, 20 km, 200 km, more, 7 unknown), the longitude (25 bits, two's complement, 360 / 2^25 degree steps, east
positive) and the latitude (24 bits, two's complement, 180 / 2^24 degree steps, north positive). One step is about
1.2 m. `dmr_lc.c` (`dmr_gps_encode`, `dmr_gps_decode`) packs and unpacks it; a manufacturer FID or 0, 0 (no fix) is
not a position.

Receive: `dmr_call` decodes every GPS Info LC on the call into `dmr_caller_t.gps` / `gps_valid` (counter `rx_gps`);
a new talker clears it, and `last_heard` keeps it after the call. The radio core adds the distance and bearing from
our own position (the position service, [position.md](position.md)) in `radio_dmr_call_t`, the receive screen shows "12.3 km NE"
(or the coordinates when we have no position of our own), Recent keeps the distance with the entry, and in
`CONFIG_APRS_RX` builds the caller goes into the APRS station list (named by its alias's callsign, else its DMR ID).

Transmit, when either asks for it:

| Setting | Where | Scope |
|---|---|---|
| "Send in DMR calls" | Settings > Location (`position_cfg_t.dmr_gps`, off by default, P7) | every DMR call |
| The channel's talker alias field for its timeslot: APRS or Both | the codeplug (`open-firmware-cps.md` 7.3.3, offset 0x30; `channel_t.alias_tx` `CODEPLUG_ALIAS_TS1_GPS` / `_TS2_GPS`), so a CPS sets it | calls on that channel; not the VFO |

At
PTT the radio core takes the position in use (`position_now`: GPS on boards with one, the host's NMEA, else the fixed
position; position ambiguity applied) and hands it to the stack (`dmr_call_set_tx_gps`); no position, no GPS Info. The GPS Info
LC is one more entry at the end of the talker alias rotation, after the same three-superframe lead: LC, LC, LC,
header, LC, block 1, LC, block 2, LC, GPS, ... with an alias, or LC, LC, LC, GPS, LC, GPS without (counter
`tx_gps_lcs`). The position error says 20 m
for GPS and host fixes, 200 m for a typed position, or the ambiguity's blur. It needs no APRS: the setting and the
position are the position service's, built with `CONFIG_DMR_GPS`. A radio without a GPS sends its fixed position.
A modem that can't send the LC mid-call says so in `hal_dmr_modem_t.tx_no_gps_lc` (asked as each over starts), and
its overs carry no GPS Info (debug link `dmr.tx_gps=0`); receive is unchanged.

The hotspot already passes FLCO 4-8 embedded LCs through to the host (`hotspot.c`).

## 4. Late entry

A call heard without its header is acquired from the embedded LC once two consecutive voice bursts were seen (a lone
burst is noise) and the LC differs from the previous call's (the modem's stale LC, gotcha 1.4), or the same LC came
in two superframes. Playback starts at the burst that completed the LC. A new talker on a running call (a repeater
passing overs without a header) switches the caller from the embedded LC. An all-zero embedded LC passes its checksum
but names nobody: it neither starts a call nor switches the caller. The host tests cover joining at burst C, the lone
burst, the stale LC needing confirmation, a fresh LC taken at once, a talker change and the all-zero LC.

On a weak signal the embedded LC can stay unreadable for seconds while the voice is still good enough to follow. Two
consecutive voice bursts therefore play without an LC when it is known whose they are (`rx_presume`):

| Voice without an LC | Taken for | Until |
|---|---|---|
| After a call that faded or lost its sync, no terminator heard, the same frequency, slot (an SFR user: either) and color code (with digital monitor on, both must be known), not when turning digital monitor off ended the call | that call, and it counts as one ([dmr-modem.md](dmr-modem.md) 2.4) | 1.5 s after the call ended |
| On a channel a trunked system granted (`dmr_call_expect`) | the granted call. The talker is the grant's; in a group call after a terminator nobody until an LC names one, and the screens show the talkgroup. A terminator names the talker of a call that ends without an LC | the next channel |

The first LC read settles it: the same target plays on without a break, another target ends the presumed call and is
judged by the listen rules. Nothing is presumed in the fade time after a terminator (its call's last bursts can be
reported behind it), for a burst whose slot is not known through a repeater, or for a granted target that may be
encrypted, which a grant doesn't say and the LC does: one whose last call was encrypted waits for an LC, and one not the
last heard waits for the burst F of a superframe heard whole from its burst B, whose LC would have told. An LC to that
target whose checksum failed is enough to mark the call encrypted. Nor for 1.5 s after a PI header that could be this
call's (section 5: not on the other slot, no terminator since), as the call it begins is encrypted, nor while our own
over may be coming back from a repeater.

With both timeslots heard, the first voice burst picks the slot and bursts numbered as the other one wait. A burst that
comes before the modem has numbered the slots (after a channel change) is placed by the modem's slot counter, and takes
its number from the next numbered burst on the same slot. A receiver restart
before that takes its place away: a burst still without a number goes on with it, a numbered one starts over.

## 5. Privacy

Basic privacy (`CONFIG_DMR_PRIVACY`): Motorola BP (key 1-255) and Anytone 16-bit BP (`dmrPrivacy.c`). The keystream
is XORed onto the 49 AMBE+2 parameter bits of each frame by superframe position: on TX as the burst is queued (the
encoder's bits as they are), on RX before the voice sink (after the FEC decode, `core/dmr/ambe/ambeFec.c`). With a key
loaded our calls carry FID 0x10 and the privacy service option (0x40), and received calls with the privacy service
option are descrambled. Without a key such bursts are never played; they count as `rx_enc_dropped`.

The same key covers packet data where its scheme defines a data form (Motorola BP encrypts it, Anytone BP blocks
data TX): [dmr-data.md](dmr-data.md) 13.

The key is set over the debug link (RADIO op 19, `radio_req_dmr_privacy`). The radio core saves it in settings slot 1
and loads the active slot at boot (`settings-store.md` 3.1); the open-firmware codeplug has no key storage, so qdmr can't
set it.

PI header (data type 0, CRC-CCITT masked 0x6969): heard between the voice LC header and burst A, it marks the call
encrypted. Its algorithm ID (octet 0), key ID (octet 2) and MI (octets 3-6) go to the caller info (`pi_alg`, `pi_key`,
`pi_mi`); octet 1 is not interpreted (0x10 from the radios measured, their FID). A PI header is attached to a late entry
whose LC comes up to 1.1 s after it (the fade time and two superframes), unless a terminator came in between or the call
is on the other slot (an SFR user hears one call on both, so there the slot doesn't count). Through a repeater a
terminator counts only once both slots are known. A longer wait could give a call the header of another over. A call
that fades and resumes by late entry keeps its PI header. When the next over's voice LC header comes with the last over
still open (its terminator missed), the last over's PI header is dropped, also for the same caller, but one that came
after the last voice is the new over's and is kept. An embedded LC with another caller drops none, as it can be a
corrupted one. The same MI reported again, in the call's voice or before the call is joined, is the same header: the
keystream's time counts from the first report. The static keystream can't undo an MI-based scheme, so such a call plays
only through the crypt hook (`dmr_crypt_fn`, 5.1) with a key for its algorithm and key ID; otherwise it is dropped as
`rx_enc_dropped`. We send PI headers only for our own AES overs (5.1).

### 5.1 AES-256 with a message indicator

The scheme behind PI headers with algorithm ID 0x25, as other radios send it (`CONFIG_DMR_AES`, `core/dmr/dmrAes.c`).
Measured on air with the SDR bench and checked against a reference decoder used as a black box;
`tests/host/dmrAesTest.c` decrypts a captured test call with it.

RX also accepts the short algorithm ID 0x05 in a PI header and selects the provisioned 0x25 key with the same key ID.
This alias is confined to the receive crypt hook: stored keys, channel tags and our transmitted PI headers use 0x25.
Other algorithm IDs are rejected. The captured-vector test checks that either accepted ID gives identical plaintext;
the radio-core test checks both PI IDs through to the voice sink.

| Part | Layout |
|---|---|
| Voice LC | FID 0x10, service options 0x40 (privacy) |
| PI header | octet 0 algorithm ID (0x25), 1 not interpreted (0x10 sent), 2 key ID, 3-6 MI (most significant octet first), 7-9 not interpreted on RX (`00 00 01` seen on a call to TG 1; we send the destination ID there, which gives the same bytes for TG 1, unconfirmed for other targets), then the CRC. One per over |
| MI words | w0 = the PI header's MI; each next word is 32 steps of the LFSR x^32 + x^22 + x^2 + x + 1 (shift left, new bit 0 = bits 31, 21, 1 and 0 XORed). Its period is 2^32 - 1 (`dmrAesTest` checks it from the step matrix) |
| IV | superframe s (0 = the one after the PI header): w(s) w(s+1) w(s+2) w(s+3), 128 bits |
| Keystream | AES-256 in OFB mode from the IV; the first 16 octets are not used |
| Per frame | frame j of the superframe (burst A frames 0-2 ... burst F frames 15-17) takes the next 7 octets, 7j to 7j+6; their top 49 bits are XORed onto the 49 AMBE+2 parameter bits (after the FEC decode, parameter bit 0 = the most significant keystream bit) |
| Burst F | the embedded field carries the algorithm's low 3 bits and the key ID (`dmrFecPrivacyField`) in every superframe, for late entry |

Receive keeps what the channel did to each frame (`dmrPrivacyRxOpen` / `dmrPrivacyRxClose`, every scheme): a frame
whose C0 word failed is left as received, so the voice layer counts it bad and conceals it as in a clear call; a
corrected one is re-encoded with the same bit errors added back, so the voice layer corrects and counts them
(`voice.rx_bit_errors`). A clean re-encode once made every encrypted frame read as good: errors counted 0 at any
level, and a failed frame played as wrong voice instead of being concealed.

What stays readable: the voice LC (source and destination IDs, so the talkgroup), the embedded LC and the talker alias
are in the clear, as the format has them. Our overs leave out the GPS Info LC on an encrypted over (the position would
go out in the clear in the embedded LC). The radios measured encrypt whatever their vocoder held before the call in
bursts A and B of the first superframe; that decrypts like any other frame.

The call stack (`dmr_call.c`) counts bursts from burst A of superframe 0 and hands the hook the PI header's algorithm,
key ID and MI with the burst's superframe. A burst index seen again without being a repeat is a superframe on; bursts
lost in a row are counted from the modem's slot counter (2 slots a burst) or, without one, from the time (60 ms a
burst). A slot counter difference past the resume window (a counter that restarted) is not a gap in the call: the time
decides. The hook refuses a superframe past `DMR_AES_SF_MAX` (8192, 49 minutes), so a bad position never turns into
minutes of LFSR steps. The first burst after the PI header goes to the nearest burst with its index: by the slot
counter while that says it is within a superframe (12 slots) of the PI header, so a call whose first bursts are
handled late still starts at superframe 0, and otherwise by the time since the PI header (a late entry a superframe or
two in). Past a superframe the counter isn't used: a receiver restarted after 13 quiet slots has no slot interrupts
until it finds the sync again, and the counter stands still. Nor is it used across a receiver restart the modem
reports sooner (`DMR_EV_SYNC_LOST`). A PI header is attached to a late entry only when that call's LC has the privacy
option. A call whose PI header was missed has no MI and is not played until the next over (reading the MI from the
late-entry field is #863).

A conventional AES channel selects its own persistent system and PI key ID
([channel-modes.md](channel-modes.md) section 4). A missing or invalid traffic key inhibits transmit (`aes_key`).

TX: on an AES channel whose key is present, our overs carry FID 0x10 and the privacy option in the voice LC, one PI
header after the voice LC headers, and every voice burst encrypted from burst A of superframe 0
(`dmr_call_config_t.tx_crypt_alg`, `tx_crypt_key_id`, `crypt_mi`). The PI header goes to the modem with its CRC
(masked 0x6969) as a host CRC burst; a modem that makes its own CRC must use the PI mask. On an AES channel
`tx_crypt_required` is set whether the key loaded or not: the call stack itself refuses an over it can't encrypt (no
hook, no key, no MI) with `DMR_TX_ERR_CRYPT`, and never sends it in the clear. If the key goes away during an over,
its voice goes out as silence.

The modem driver writes burst F's field from the PI header it sends (`dmrFecPrivacyFieldOfHeader`). TX to a receiver
of another make needs it: without it such a receiver played the first superframe and then noise, and through a
repeater the over played garbled. Between two radios running this firmware it isn't needed, since our RX counts from
the PI header. The terminator, the next voice LC header or the next transmission clears the field, so a clear call
after it carries no key, also one repeated without its header. Which radios have been seen to send it: the `dmr_aes`
row of [feature-matrix.md](../feature-matrix.md#checked-on-each-radio). A single frequency repeater or a hotspot
passes on the PI header, so the call that goes out has the field too. One joined after its PI header goes out with a
null message: the repeater doesn't read the key from the voice bursts it hears. The split duplex outbound frames its
own bursts and keeps the field for each slot (`core/dmr/bsOutbound.c`).
In an [on-air test](https://github.com/RadioFoundry/RadioFoundry/pull/758#issuecomment-7090126707), one repeater
preserved the PI header and MI fragments but replaced burst F's field on its outbound. A late joiner there can
receive the MI fragments without receiving the algorithm and key ID from burst F.

TX embeds the next superframe's MI after encrypting the voice. Append the four-bit CRC (polynomial 0x13, initial zero,
final XOR 0xF, MSB first) to the 32-bit MI and split the result into three 12-bit words, most significant first. Each
frame position carries one word across A-F. Start with the AMBE extended Golay codeword and toggle parity bits 9 and 0
(LSB numbered 0) when the data word masked by 0x0DC has odd parity, as measured on air. Send the resulting 24 bits in
six nibbles, most significant first. Each nibble replaces on-air bits 71, 67, 63, 59 of its 72-bit encrypted voice
frame in that order (air index 0 first). These four speech bits cannot be recovered by decrypting the frame. Host
tests check the transmitted nibbles against captured calls with different input speech.

#### 5.1.1 The MI sequence

OFB gives the same keystream whenever an IV comes back, and two overs under one keystream give a listener the XOR of
their voice (near-silence frames at the start and end of an over then decrypt the other outright). Superframe s of an
over uses words s..s+3, so overs with different MIs still share keystream once their word ranges meet. OFB needs a
position that never repeats, not one that can't be guessed (the late-entry field announces the next one anyway).

| Rule | How (`dmrAesSeq_t`) |
|---|---|
| One sequence per radio, every key | the next over's MI is the word after the last superframe sent, w(S) after S superframes. A superframe counts from its first burst the hook encrypted, a cut-short one included |
| First position | a radio with none: the first 4 bytes of a two-block CBC-MAC under the channel's key over (the chip UID with a tag; the own DMR ID and the uptime in ms), never 0 (`dmrAesSeqSeed`). Radios sharing a key start at unrelated places |
| Reservation | positions are used only inside a reservation in the settings record (`settings_t.aes_mi_res`, the word 16,384 superframes past the position it was made from, about 98 minutes of talk). It is asked for on an AES channel when less than 8,192 are left, between overs (`radio_aes_poll`), and counts once the settings store holds it |
| After a restart | the sequence goes on from the saved reservation, and TX is refused (`aes_wait`) until the next one is saved, about 2 s (the settings save delay). A settings store in RAM only never saves one: AES TX stays refused |
| Past the reservation | the hook refuses the burst (silence goes out); `dmrAesNewMi` returns 0 and the over is refused |

Two radios with the same key meet only if their stretches of the sequence do. After a settings restore while the
radio is running, the radio writes back its last saved reservation between overs. TX continues from the in-memory
position. A restart before the repair reaches flash, a restore while the radio is off, or a factory reset can still
repeat keystream under the same key. Change the key in those cases or if unsure the repair was saved. The period is
2^32 - 1 superframes; change a key that has carried a lot of traffic (`docs/user/09-dmr.md`).

#### 5.1.2 Open points

- The first burst's late-entry nibbles of the captured call differ from what its PI header predicts in three bits
  (the second and third frames' nibbles read 7 / 5, the MI gives 5 / 0); our TX sends what the MI gives
  (`dmrAesTest`, `test_tx_matches_capture`).
- A TX underrun makes the modem driver send a clear silence burst, as for clear calls. In an encrypted over the
  receiver decrypts it to 60 ms of noise, and its late-entry bits are wrong.
- The AES core's S-box lookups are table reads indexed by secret data: it is not hardened against timing.

Privacy is recognized from the service options and PI headers only. The EMB PI bit a modem reports is the pre-emption
and power control indicator (ETSI TS 102 361-1 9.3.2): a repeater sets it on burst F of a clear call when that burst
carries a reverse channel, so the call stack never reads it as privacy ([dmr-modem.md](dmr-modem.md) 3). The HR_C6000
driver clears it for voice (`modem-hrc6000.md`).

## 6. Encoding the microphone

The vocoder encodes each 20 ms of microphone audio (`core/dmr/ambe/ambeVoice.c`, in the audio task). Before that the
samples are scaled by the mic gain (Settings > Talk & listen, 2 dB a step). The codec itself can also clean up the
input. Audio from a host (a USRP session, [usrp-adpcm.md](usrp-adpcm.md) 8) skips both: no mic gain and no options,
the level sent is the level encoded. These are generic encode options in `hal_vocoder_t`; the board maps them to its codec, and `core/` never sees
codec bits.

| Option | Effect | Default | Setting |
|---|---|---|---|
| `VOCODER_OPT_NOISE_REDUCTION` | Suppresses steady background noise, also between words. It also lowers a steady tone held into the mic | on | Settings > Talk & listen > Mic noise reduction |
| `VOCODER_OPT_TONE_FRAMES` | A steady tone or tone pair (DTMF) is sent as a tone frame and comes out at its frequency on the other side. Speech is not affected | on | none |
| `VOCODER_OPT_AGC` | Input level control: quiet speech raised (about 4x), loud speech lowered. The codec's own parameters; not yet checked on air | off | Settings > Talk & listen > Mic AGC |

* `options()` says which options the board's codec takes. A board without them leaves `options`, `set_options` and
  `encode_flags` NULL. Then the settings are shown dimmed ("Not on this radio") and nothing changes.
* `ambeVoiceSetEncodeOptions` may be called from any task. The audio callback hands the options to the vocoder before
  the next frame it encodes, so every codec call of a frame uses the same options. The board keeps them across
  `reset()`, so a new transmission starts with the options in force.
* The options are read at start-up from the settings and on every change (`ui_svc_apply`). With AGC on, the mic gain
  is step 5, the board's levels (FM too on a radio whose board sets the gain), and Mic gain is dimmed, showing "AGC".
* Voice is simplex: while a transmission runs, nothing is decoded. A call still being heard goes on as silence, and
  the decoder starts fresh once the transmission ends; a call that begins meanwhile resets nothing until then. A
  platform may keep the encoder's and the decoder's state in one block (`hal_vocoder_t`): a decode during the
  transmission would cost it its encoder.
* Each board's codec mapping is on its `codec-<id>.md` page ("Encode flags"). Boards with an AMBE+2 host share
  `drivers/vocoder/ambe2_flags.h`.

### 6.1 A tone in place of the microphone

`ambeVoiceTxTone` (`ambeVoice.h`, radio task) hands the audio callback a tone sequence of up to `SIG_AIR_STEPS` steps (`SIG_STEPS` and a guard of silence, `SIG_AIR_GUARD_MS`)
([radio-features.md](radio-features.md) 4.3). From the next block of a transmission (the first, if it has not started)
the encoder gets the generated tone instead of the microphone, after the mic gain. While it plays the encode options are
`VOCODER_OPT_TONE_FRAMES` set and `VOCODER_OPT_NOISE_REDUCTION` cleared, and the options in force come back after it.

* The encoder waits for room in its queue (`AMBE_VOICE_QUEUE`) before each block of the tone, instead of letting the
  queue overflow, so a tone longer than the headers' time is not cut.
* `final`: the microphone stays muted after the tone until the transmission ends.
* `dmr_voice_source_t.busy` tells the call stack the tone's frames are not all pulled yet. After PTT is let go the stack
  then goes on at each superframe boundary, for at most `DMR_CALL_TX_TAIL_HOLDS` superframes, before it ends the over
  with the terminator. A time-out ends it at once.
* `ambeVoiceTxToneCancel` drops a request, and the source's `end` does it too: a request for a transmission that never
  went on air is not played in the next one. `busy` is false while no transmission runs.
* The tone's amplitude is fixed (`TONE_AMP_Q15`). It is not checked on air, nor how other makes of radio play a tone
  frame.

## 7. Observing it

Debug link (`debuglink.md`): the `core` view's `mode` and `vfo`, the `dmr` view's `dmr.cc`, `dmr.ts`, `dmr.target_id`,
`dmr.target_private`, `dmr.target_manual`, `dmr.privacy`, `dmr.alias_tx`, `dmr.gps_tx_channel` (the channel's own position setting); RADIO op 31 sets the mode, color code and timeslot (the VFO's
own in the VFO), op 15 the talk target and op 32 copies the channel to the VFO (2.2); the `dmr_call` view's
`emergency`, `pi_header`, `alias_complete`, `fid`, `svc`, `pi_alg`, `pi_key`, `pi_mi`; the counters `rx_private_calls`,
`rx_emergency_calls`, `rx_encrypted_calls`, `rx_pi_headers`, `rx_alias_complete`, `tx_alias_lcs`, `rx_gps`,
`tx_gps_lcs`; GPS Info as `call.gps_valid gps_lat gps_lon gps_err gps_dist_m gps_bearing` (and `last.`). HIL tests:
`tests/hil/test_dmr_call_features.py` (`test_gps_info`: the bench sends a call with a GPS block, a `bench_tx`
`voice --gps LAT,LON[,ERR]` job), `tests/hil/test_dmr_tx.py` (`test_dmr_gps_tx`: our GPS Info decoded by the
bench modem's listener).

### 7.1 Receive level

A DMR receiver decodes 4FSK well only while the demodulated level at its modem sits in a window: too high and the outer
symbol threshold is crossed (corrected bits on every frame, even far above sensitivity), too low and sync is lost. That
level is the receiver's audio gain times the transmitter's deviation, and transmitters differ by 10-20 % in deviation,
so the gain a board sets has to sit in the middle of the window, not at its best point for an exact transmitter. A
carrier offset shifts the same level: a gain with no headroom clips on one side of the channel first, and a fixed
receive offset moves the whole window off the channel. Transmitters a kHz or two off frequency are common, so a board
keeps its window centered on the channel. Where a board's window was measured is on its hardware page
([feature-matrix.md](../feature-matrix.md) for the radios).

| Tool | What it does |
|---|---|
| `tools/dmr_rx_sweep.py` | Steps a chip register (debug link CHIP_REG), or one bit field of it (`--field HI:LO`), through values while the SDR bench sends speech, over bench levels, deviations and carrier offsets (`--detune` makes the offset by tuning the radio away instead); ranks the values by their worst cell. About three minutes a grid |
| `test_dmr_audio_rx_strong` | The bench's simplex speech at -75 and -55 dBm at the radio: 95 % of the frames and at most 0.2 corrected bits a frame at each (a level the bench can't reach is left out) |
| `test_dmr_audio_rx_strong_peer` | A second radio (`--strong-peer-port`) a few meters away sends one call: the radio reads -40 dBm or more (else it fails), plays the call with 95 % of the frames sent decoded without error and its audio peak at least 1000 (with modem voice: 95 % of the voice bursts), and its RSSI in the second half stays within 12 dB of the first second |
| `test_dmr_audio_rx_deviation` | The bench's speech at 0.85 and 1.15 of the standard deviation, at -100 dBm at the radio: 95 % of the frames and at most 0.8 corrected bits a frame, both ways |
| `test_dmr_audio_rx_offset_wide` | The bench's speech with its carrier 2.5 kHz below and above the channel, at -100 dBm at the radio: 90 % of the frames and at most 2 corrected bits a frame, both ways |

Measure near sensitivity (-90 to -105 dBm at the radio) for the level window: there a fraction of a dB shows. Measure
strong simplex signals too (-75 to -45 dBm): a simplex transmitter keys one 30 ms burst every 60 ms, so the receiver's
AGC sees the carrier come and go with every burst, and one that settles too slowly overloads the start of each burst.
That costs a bit or more a frame however strong the signal, and only on simplex: a repeater's continuous carrier
hides it. A clean receiver corrects almost nothing at those levels. Use speech or another varied recording, never
AMBE silence: its errors land in bits with no FEC.
Let the radio drop the last call before the next one starts (about 2 s): a call that begins while it still follows the
last one's slot timing can be decoded at that timing to its end.

## 8. Open points

- The codeplug's hang time unit is not confirmed. The interop spec lists the group and private hang bytes
  (general settings 0x18, 0x19) only as vendor layout that the open-firmware layout does not use
  (`open-firmware-cps.md` 7.3.2), and neither the reference notes nor the vendor guide give a unit.
  Assumed: 500 ms steps (`codeplug.c`, `GEN_HANG_UNIT_MS`), so a stored 6 is 3 s. A byte above 131 is more than
  the 16-bit millisecond field holds and reads as the longest time, 65.5 s. Confirm with the vendor CPS
  (set a known hang time, read the byte) on the bench; the reply time setting (`rs_reply_s`) overrides it meanwhile.
- DMR ID database plain format: the 4-byte BCD ID is read as a little-endian word (the spec doesn't say).
- A codeplug TOT of 0 means "off" in the vendor layout; here it falls back to the radio's TOT.
- Emergency alarm and emergency call TX are in `dmr-emergency.md`. No enhanced privacy. GPS Info is host-tested
  (`dmrCallTest`) and on air both ways against the SDR bench (`docs/testing/on-air-coverage.md`). Not done: GPS Info in the hotspot's own
  transmissions (it relays the host's), a separate Settings > Location toggle for it (it lives on the APRS page).
