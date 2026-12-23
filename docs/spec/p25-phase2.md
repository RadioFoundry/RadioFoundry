<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# P25 Phase 2 receive

The receive side of a P25 Phase 2 (TDMA) outbound voice channel: two logical channels (slots) on one 12.5 kHz
carrier, H-DQPSK at 6000 symbols/s. Standards: TIA-102.BBAB (physical layer), TIA-102.BBAC and its addendum BBAC-1
(MAC layer). Clause numbers below are theirs. Switch: `CONFIG_P25_PHASE2`, off by default; needs `CONFIG_P25_TRUNK`
and `CONFIG_DMR` (the voice frames go through the DMR vocoder path). Code: `core/p25/p25p2*.c`, `core/p25/p25p2.h`,
`core/p25/p25p2_rx.h`. Phase 1 is [p25.md](p25.md); trunking is [p25-trunking.md](p25-trunking.md).

State:

| Part | State |
|---|---|
| Bursts, ISCH, DUID, scrambling, the RS codes, CRC-12, voice frames, ESS, MAC PDUs | written, host tested (`tests/host/p25p2Test.c`) |
| The engine (`p25p2_rx`), with its reasons for silence (7) | written, host tested on channels the test builds (slot 0 followed beside a busy slot 1), through the framer and through the soft modem on a modeled H-DQPSK signal |
| The follower tuning a Phase 2 grant, the radio core, the UI, the debug link view (7.2) | written, host tested (`radioCoreTestP25T2`, a fake site with a TDMA carrier; `radioCoreTestP25T2Lend` with a vocoder that lends its memory) |
| On air | run on radios against a mixed Phase 1 and Phase 2 site the SDR bench plays (`test_p25_trunk_phase_mix`): Phase 1 and Phase 2 calls of recorded speech in turn, each followed to its carrier and slot, its speech decoded and, by microphone, played. Not run on a live system ([feature matrix](../feature-matrix.md) for the radios) |
| Receive load | At 6000 symbols a second with two short syncs, a Phase 2 call is the most work the soft modem has, and the vocoder runs beside it: too much of it leaves the screen and the watchdog no time. `test_p25_trunk_phase2_load` checks what a long call leaves |

## 1. On air (BBAB 4)

| Item | Value |
|---|---|
| Symbol rate | 6000 symbols/s, 2 bits a symbol |
| Modulation | H-DQPSK: each symbol a phase step of +3, +1, -1 or -3 x pi/4 (dibits 01, 00, 10, 11) |
| Filter | raised cosine on I and Q, roll-off 1 |
| Deviation the receiver sees | a 3 pi/4 step in one symbol is 2250 Hz on average |

The receiver is the soft modem on an FM discriminator ([air-interface.md](air-interface.md)), shape
`AIR_SHAPE_HDQPSK`. The discriminator gives frequency, the time derivative of phase, so its sum over one symbol is
that symbol's phase step. The soft modem's box filter of one symbol does that sum; levels, timing and slicing are the
same as for C4FM. The outbound carrier is continuous (`AIR_TIMING_CONTINUOUS`).

The tap's band must reach 31/60 of the symbol rate (3100 Hz at 6000 symbols/s) at its -3 dB edge. An FM receive copy
through a radio's RF chip falls off near 2.7 kHz, so a board gives its measured inverse of the copy (`rx_eq`) and the
edge it reaches with it. Without one, bursts don't decode on air, while C4FM at 4800 symbols/s decodes the same either
way.

## 2. Bursts and the superframe (BBAC 3.3, 4)

A burst is 180 symbols (30 ms). Twelve bursts are a superframe (360 ms); four superframes are an ultraframe.

| Burst in the superframe | 0..9 | 10 | 11 |
|---|---|---|---|
| Logical channel | burst & 1 | 1 | 0 |

Bursts 10 and 11 are the inverted SACCH bursts. Each logical channel gets six bursts a superframe.

Symbols of a burst:

| Symbols | Field |
|---|---|
| 0..9 | the second half of the ISCH ahead of the burst |
| 10, 47, 132, 169 | DUID |
| 11..46, 48..131, 133..168 | payload: voice frames, a signaling PDU, ESS (5, 6) |
| 79..99 | the S-OEMI sync, in a FACCH burst only |
| 170..179 | the first half of the ISCH ahead of the next burst |

The framer hands over a whole burst from symbol 0 (`frame_at` 10 behind the ISCH sync). The engine keeps the last
burst, so each ISCH is read from the end of one burst and the start of the next.

## 3. ISCH and DUID (BBAC 5.4, 5.5)

ISCH: 40 bits, either the S-ISCH sync or an I-ISCH. The I-ISCH carries 9 bits in a (40,9,16) coset code
(table 5-4 and the offset C0):

| Bits | Field |
|---|---|
| 6..5 | channel number: the logical channel of the burst |
| 4..3 | ISCH location: 0, 1, 2 for the first, second, third I-ISCH pair of the superframe |
| 2 | FR: the next inbound SACCH is free for a listener |
| 1..0 | ultraframe count |

The ISCH ahead of a burst is that burst's. I-ISCHs open bursts 0, 1, 4, 5, 8 and 9 (burst = 4 x location +
channel); S-ISCHs open bursts 2, 3, 6, 7, 10 and 11. The decoder searches all 512 codewords and takes the nearest
within 6 bits (the distance is 16). Both S-ISCH patterns of BBAC-1 table 5-1 are taken as the sync (8).

DUID: an (8,4,4) code over 4 bits, dibits at symbols 10, 47, 132 and 169, most significant first. One bit error is
corrected. Values read: 0 four voice frames (4V), 6 two voice frames (2V), 15 FACCH, 9 FACCH scrambled, 12 SACCH,
3 SACCH scrambled. Others count as `duid_bad`.

## 4. Scrambling (BBAC-1 7.2.5)

| Item | Value |
|---|---|
| Register | 44 bits, G(x) = x^44 + x^40 + x^35 + x^29 + x^24 + x^10 + 1 |
| Seed | WACN (20 bits) << 24, system ID (12) << 12, color code (12). An all-zero seed is all ones |
| Output | bit 43, then the register shifts left and bit 0 takes the sum of bits 43, 33, 19, 14, 8 and 3 |
| Span | the sequence starts over each superframe; burst p takes bits 360 p .. 360 p + 359 |
| Not scrambled | ISCH, DUID and the FACCH sync, which still use their bits of the sequence |

Voice bursts are always scrambled. A signaling burst says so in its DUID. The seed comes from the grant's system
(`p25p2_rx_open`), or from a network status broadcast heard on the channel itself, which wins.

## 5. Voice and ESS (BBAC-1 annex E)

A 4V burst holds four 72-bit voice frames from symbols 11, 48, 96 and 133; a 2V burst holds two. Each frame is the
half-rate vocoder's C0..C3 with the same FEC and interleave as a DMR voice frame, so the engine hands frames on in
the DMR 9-byte layout (`ambeFec.h`) and the hosted DMR vocoder path plays them. Nothing here encodes or decodes
speech.

ESS (encryption sync): ALGID (8 bits), KID (16) and MI (72) as 16 hexbits, in RS(44,16,29). ESS-B, 4 information
hexbits, sits at symbols 84..95 of each 4V burst; ESS-A, the 28 parity hexbits, at symbols 84..131 and 133..168 of
the 2V burst that ends the group. The engine reads the ESS once four 4V bursts and their 2V have come.

## 6. Signaling (BBAC 5.6, 8)

The RS codes are shortened and punctured forms of RS(63,35) over GF(64), roots alpha^1..alpha^28, generator in
BBAC 5.6. The shared decoder (`core/fec/rs63.c`) takes the punctured symbols as erasures.

| Burst | Code | Information | PDU |
|---|---|---|---|
| FACCH (S-OEMI) | RS(54,26,29), last 9 parity punctured | 26 hexbits, 156 bits | 144 bits + CRC-12 |
| SACCH (I-OEMI) | RS(58,30,29), last 6 parity punctured | 30 hexbits, 180 bits | 168 bits + CRC-12 |
| ESS | RS(44,16,29) | 16 hexbits | (5) |

Payload hexbits are read from symbols 11..168 in order, skipping the DUID symbols and, in a FACCH, the sync.

CRC-12: x^12 + x^11 + x^7 + x^4 + x^2 + x + 1, register zero at the start, the result inverted.

PDUs read:

| Opcode | PDU | Fields used |
|---|---|---|
| 1 | MAC_PTT | ALGID, KID, source, group |
| 2 | MAC_END_PTT | color code, source (all ones: the whole call), group |
| 3 | MAC_IDLE | its messages |
| 4 | MAC_ACTIVE | its messages |
| 6 | MAC_HANGTIME | its messages |

Messages read from MAC_IDLE, MAC_ACTIVE and MAC_HANGTIME:

| Code | Message | Fields used |
|---|---|---|
| `0x80`, `0xA0` (MFID `0x90`) | regroup voice channel user | protection, supergroup, source |
| `0x01`, `0x21` | group voice channel user | service options, group, source |
| `0x02`, `0x22` | unit to unit voice channel user | service options, target, source |
| `0x03` | telephone interconnect voice channel user | service options, unit |
| `0x7B`, `0xFB` | network status broadcast | WACN, system ID, color code: the scrambler's seed |

The walk through a PDU takes each message's length from table 8-2, the manufacturer's messages from their length
octet, paging from its count. TIA-102.AABH 6.2 specifies fixed lengths for the MFID `0x90` abbreviated
regroup user (8 bytes) and regroup update (7 bytes). The extended user must declare 16 bytes. An update
describes another channel and never replaces this slot's destination. A null or unknown message ends the walk. Every message goes to the sink's `msg` hook
for the follower.

## 7. The engine (`core/p25/p25p2_rx.c`)

`p25p2_rx_t` follows one logical channel. A framer on `p25p2_air_mode` feeds the engine, which makes no RTOS or board call.

| Call | Does |
|---|---|
| `p25p2_rx_init(rx, sink, ctx)` | sets the hooks |
| `p25p2_rx_open(rx, slot, sys)` | follows slot 0 or 1; `sys` is the WACN, system ID and color code from the control channel, NULL if not known |
| `p25p2_rx_close(rx)` | stops; a call in hand ends without a hook (the caller is leaving) |
| `p25p2_rx_why(rx)` | the current reason (below) |

Hooks (`p25p2_sink_t`): `start` (a MAC_PTT or the first voice), `update` (a call field came in or changed), `voice`
(a frame of a clear call and its corrected bits), `end` (the call is over, with the reason), `why` (the reason
changed), `msg` (each MAC message).

### 7.1 Reasons for silence

The engine always holds one reason, so the UI can explain any silence and the follower can leave promptly.

| Reason | When | Ends a call |
|---|---|---|
| `P25P2_WHY_NONE` | voice is being handed on | |
| `P25P2_WHY_NO_SIGNAL` | no sync found since open, or the framer lost the sync (6 bursts) | yes |
| `P25P2_WHY_WEAK` | 6 or more of the slot's last 12 bursts failed: RS or CRC failure, a bad DUID, or half its voice frames with C0 failed | |
| `P25P2_WHY_NO_SEED` | scrambled bursts and no seed yet: the system's identity not known from the grant, and no network status broadcast heard | |
| `P25P2_WHY_ENCRYPTED` | the call's ALGID (MAC_PTT or ESS) is not clear, or its service options say protected | |
| `P25P2_WHY_END_PTT` | MAC_END_PTT | yes |
| `P25P2_WHY_IDLE` | MAC_IDLE | yes |
| `P25P2_WHY_HANGTIME` | MAC_HANGTIME: the talker let go, the channel held for a reply | yes |

Encrypted voice is never handed on. Encryption shows through the same call fields as Phase 1 (`algid`, `svc`), so
the follower's skip of encrypted calls applies to Phase 2. On a late entry, before a MAC_PTT, the ESS or a voice
channel user message is read, the first voice frames of an encrypted call go out; the ESS marks the call within one
superframe.

`p25p2_stats_t` counts bursts, ISCHs, slips, failures of each code, voice frames, ESS, seeds heard, calls, signal
losses and each time a reason was entered.

### 7.2 In the radio

`core/radio/radio_p25.c` follows Phase 2 grants on a trunked channel ([p25-trunking.md](p25-trunking.md) 7) when all
of these hold; otherwise the grant is refused and the reason shows in the view (`p25.p2`, `RADIO_P25_P2_*`):

| Condition | Reason when not met |
|---|---|
| `CONFIG_P25_PHASE2` is on | 1, not built |
| `board.air` receives `p25p2_air_mode` (`air_session_fit`, `AIR_FIT_RX`) | 2, the radio can't receive Phase 2 |
| The DMR vocoder can play: the modem's voice playback or the MCU vocoder present | 3, no codec |

| Step | What happens |
|---|---|
| Grant | The follower gives the slot (`view.slot`) with the tune. The radio task ends the Phase 1 engine and voice path, then opens `p25p2_rx` on the slot in their memory (below), keeping the engine's set-up for its restart, with the WACN, system ID and NAC the control channel gave (NULL when any is unknown: the engine waits for a network status broadcast), an air session on `p25p2_air_mode` and the DMR voice playback (`core/radio/voice_play.c`, shared with NXDN) |
| Call | The engine's hooks run in the provider's task and leave news for the radio task, which feeds the follower (`p25_follow_slot`: voice, encrypted, wrong destination, nobody talking, the slot free). Voice plays only once the call's ALGID or service options are known and clear. Group grants also require a matching destination from MAC_PTT or a voice user message. A simulselect member grant also accepts its learned supergroup. A mismatch mutes the slot and returns to control with the same retry delay as Phase 1. |
| Return | Leaving the slot (the call's end as [p25-trunking.md](p25-trunking.md) 4 has it, the follower's timers, another grant) closes the engine and the playback, adds its calls and voice frames to `p25.rx_calls`, `p25.voice`, `p25.voice_bad`, then starts the Phase 1 voice path and engine again on the control channel |

Memory. The slot's receiver shares P25's memory with the Phase 1 engine and voice path (`p25_mem_t`), so the engine's
view, counters and transmit calls are closed to the rest of the radio core while it runs (`engine()` is NULL). Where
the DMR vocoder lends P25 its memory (`hal_vocoder_t.lend`), the vocoder decodes the Phase 2 voice in that same
memory: its decoder uses the first `HAL_VOCODER_DECODE_BYTES`, so the receiver and the follower sit above them, and
the radio core lends the memory again after the receiver closes, so the vocoder rebuilds its state at its next decode.

The view during a Phase 2 call: `p25.trunk` VOICE, the call flags (RX, PLAYED, ENC, UNIT), source and destination
(the grant's until the call's own come in), and `p25.p2` 4 (following), 5 (encrypted), 6 (weak) or 7 (no seed). Idle
on the control channel, home says "Phase 2 call skipped" for a refused grant (reasons 1 and 2) and "No codec: voice
off" for reason 3. The debug link's `p25_trunk` section adds `p25t.tdma_rx` (1: Phase 2 grants followed),
`p25t.slot` (255: none), `p25t.p2_why` (the reason above) and, with the switch, the engine's counters
(`p25t.p2_bursts` ... `p25t.p2_calls`, [debuglink.md](debuglink.md) 3.7).

## 8. Choices where the standard is unclear

| Point | Choice |
|---|---|
| The scrambler's jump matrix, printed "SH(243)" | read as SH(2^43); the register here matches all 44 rows of that matrix (host test) |
| The first bit of the sequence | the seed's bit 43, before the first shift |
| Which ISCH belongs to which burst | the one ahead of the burst: the start of the superframe is the first I-ISCH symbol of a burst (BBAC 3.4.2), slots are "preceded by" their I-ISCH, and the inverted bursts get the S-ISCH |
| The two S-ISCH patterns of BBAC-1 table 5-1 | both taken as the sync; the column headings leave unclear which one the voice channel sends |
| MAC_END_PTT color code | the low 12 bits of octets 2 and 3 |
| A CRC on voice bursts | none: the vocoder's own FEC judges each frame |
| Codes shared by an inbound request and an outbound message | the outbound message's length |
| The manufacturer's message length | AABH 6.2 for regrouping, otherwise the length octet (BBAC-1 8.3.1.37) |

## 9. Not written

- The message indicator of MAC_PTT and of the ESS is not used (no decryption).
- The control channel on a TDMA carrier (CCH S-ISCH, LCCH).
- Inbound (H-CPM) transmit.
