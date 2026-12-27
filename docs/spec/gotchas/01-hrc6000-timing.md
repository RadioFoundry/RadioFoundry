<!-- SPDX-License-Identifier: MIT -->

# Gotchas 1: DMR modem timing: HR_C6000

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**1.1 Startup silence before the first voice frame.**
Symptom: every hotspot call went on air about 1.2 s longer than its audio; the host's buffer didn't drain for
1.2-1.4 s after keying. Cause: six silence frames (360 ms, one superframe) were queued before the first voice frame, on
top of a 360 ms network timeout and a 720 ms stop delay. Rule: start voice straight after the voice LC headers; never
pad a transmission with silence superframes. Radios: all HR_C6000 / HR_C5000 / HR_C7000.

**1.2 The chip raises more than one Sys (RX) interrupt per slot.**
Symptom: a voice B reported 12 ms after a header, a header twice 26 ms apart, a "terminator" right after voice A that
ended a call early. Cause: the EMB parsing interrupt (sync class 0, data type 0x0D / 0x0E) and other extra reports
arrive for the same slot, sometimes with a wrong type. Rule: accept only the first report per slot; drop any report
within 45 ms of the last one (28 ms when listening to both slots); never map data types 0x0D / 0x0E to voice E / F.
Exception: an idle burst with BS sync is never a repeat. All idle bursts carry the same bits, and a base station
carrier idle on both slots sends one every slot; dropping them made the carrier look silent, and a trunked call's hang
timed out ([modem-hrc6000.md](../modem-hrc6000.md)).
Radios: HR_C6000 confirmed on air; the HR_C7000 hook applies the same 45 ms rule.

**1.3 Voice burst numbering lives in the low 3 bits.**
Symptom: after tightening the voice filter to data types 1-6, no RF voice reached the host at all. Cause: real voice
bursts are reported with bit 3 set (0x9-0xE). Rule: take the burst position (A-F = 1-6) from the low 3 bits, and filter
duplicates by timing (rule 1.2), not by the high bit. Radios: HR_C6000; HR_C5000 numbering (1-6 or 0-5) still unknown
on air.

**1.4 The decoded LC at the first header is still the previous call's.**
Symptom: calls went up to the network under the last talker's IDs. Cause: the chip's LC buffer is only refreshed once
the timeslot is agreed; on the first header it holds the old call. Late entry from the embedded LC has the same trap
(the stale embedded LC of the previous call). Rule: take a call's LC from the header burst's own info bits; for late
entry accept an embedded LC only when it differs from the stale one or is confirmed. Radios: HR_C6000, HR_C5000,
HR_C7000.

**1.4a The embedded LC reaches page 2 after F's first report (working conclusion, unconfirmed).**
Symptom: a late entry with a new talker (an LC different from the chip's sticky one) was taken a superframe late, at
the second F (13 of 36 bursts played instead of 18-19; HIL). Cause, as far as one run shows: the
driver reads page 2 at F's first report (the EMB one) and page 2 still held the old LC then. Rule: until a reception
has its LC, look at page 2 again at the next burst A (and at F's repeated report and the post-access interrupt); the
driver logs every look (`dle` lines, `lt` diagnostics line) so the next HIL run shows exactly when the LC appeared.
An unchanged page 2 at that A, after a whole superframe of this reception with a good F, is this call's LC: the same
talker again (HIL on the HR_C5000: held back to the second F, 8 bursts played instead of 12; traced `Av`).
Only a voice LC is kept, and only a voice LC ends the look. An unchanged page 2 at F can hold a talker alias or GPS
block, and handing that over as the LC dropped the call's LC just read at the post-access interrupt, so the call was
never joined (issue 1759, bench: traced `Pk` then `Fv`, and the core never took the `Fv` block as a call's LC).
Radios: HR_C6000, HR_C5000.

**1.4b Page 2 isn't per slot.**
Symptom: with a call on each slot, the wanted call went quiet with the other call's source shown (23 of 78 bursts
played; HIL on the HR_C5000). Cause: page 2 holds the embedded LC (or alias or GPS block) the chip
assembled last, of either slot, so at one call's F it held the other's, and the core took it for a new call. Rule:
keep each slot's call LC and check every embedded LC against both before handing it over; only voice LCs (FLCO 0, 3)
become a slot's call LC, and alias and GPS blocks wait while the other slot is busy. While a slot's call goes on,
never hand over another LC beside a call that may go on: page 2 can hold a mix of both that passes the 5-bit
checksum, steady for as long as both talk (bench, the same day). Forget the slots on a new
frequency or channel, and start a new reception there. The call stack ends its call on each, so a call still on air
across the change needs its LC again (issue 1759). The stack's changes on the same channel (slot, own ID, key, a
fade) come as `rx_call_ended`: the reception goes on, and a new look captures page 2 again with its count at 0. The
ended call's count must not carry over, because the next call heard can be another call on the other slot, and page
2 can still hold the old call's LC at its first F. Without `rx_call_ended` the rest of a call stayed silent (bench:
every LC after the change came from the post-access read, which runs only while a look is open). Digital monitor on
or off moves only the slot lock and the color code filter, keeps the call and the look, and does not restart the
receiver. When monitor goes off while the call heard is on the other slot or in another color code, the stack ends
that call and sends `rx_call_ended`. Only a slot the bursts name counts: a direct mode label without a TDMA sync can be
a guess, and no filter drops that call after the change. Rules: [modem-hrc6000.md](../modem-hrc6000.md) 5.2. Radios:
HR_C6000, HR_C5000.

**1.4c The HR_C5000 doesn't always assemble the read call's embedded LC.**
Symptom: on a repeater outbound, a call with no header beside a call on the other slot showed the other slot's caller,
and a call with no header joined at burst D showed no call (SDR bench, every run). Cause: page 2 never got the read
call's embedded LC. Page 2 kept the other slot's, which the rule of 1.4b adopts after 8 superframes, or the last call's,
which the stale rule of 1.4a gives after a superframe. The engine also counted the joined call from D as A, since the
chip reports no voice burst. Rule: on the HR_C5000 put the slot's embedded LC together from the receive tap (page 2
0x30, read with each burst from the voice port) and name A, B, E and F from the tap (a first C or D as C); page 2 only
when that fails. A talker alias block from the tap still doesn't end the look (1.4a), but page 2 unchanged no longer
counts at F or A after one, for the rest of the reception or until a voice LC header. Rules:
[modem-hrc6000.md](../modem-hrc6000.md) 5.2. Radios: HR_C5000.

**1.5 Burst timing comes from the timeslot interrupt; a burst is "in step" 3-5 ms after it.**
A received burst is reported 3.4 ms (voice) or 4.3 ms (data) after the timeslot interrupt when the chip's slot timing
matches the call, and at another time when it doesn't (locked to noise before the call, or started from FM: 1-29 ms). From
9 ms on, the TC read at the interrupt names the wrong slot, so a call is heard on the other slot. Our bursts go out as far
off the repeater's slots as its reports come (repeats came out 68 ms instead of 90 ms after the inbound burst, over the
next one). Rule: time every RX report against the timeslot interrupt; if a repeater's is more than 0.8 ms off,
resynchronize the receiver before transmitting. Don't do it before a start needs it, since a restart cuts a call being received; up to
4.5 ms off its TCs are right. Limits: [modem-hrc6000.md](../modem-hrc6000.md) 4.2. Radios: HR_C6000.

**1.6 The DMO receiver locks to one slot.**
Symptom: whole header runs and data calls lost (only 8 bursts of a call reported). Cause: in direct mode the driver
writes "no receive" for the other slot; locked to the wrong slot (noise, a preamble) it misses everything until its
390 ms timeout. Rule: anything that must hear both slots (repeater, scanner, DCDM) keeps the chip receiving every slot
and derives slot parity itself from timeslot interrupt counts.

**1.7 The color code probe busy-waits in the ISR.**
Cause: a first RX path writes reg 0x40 and spins 3 ms inside the Sys interrupt to probe the color code. Rule: no
busy waits in modem interrupts; never probe while transmitting. Radios: HR_C6000; the HR_C7000 equivalent was removed
too.

**1.8 Access policy: polite to own color code after the first TX.**
Symptom: a repeater (SFR) refused to send while the inbound slot was busy. Cause: after the driver has transmitted,
reg 0x21 = 0xA2 makes the chip polite to our color code, and it rejects the send ("send request rejected"
interrupt). Rule: decide politeness explicitly per transmission (regs 0x20 / 0x21); repeater transmissions and replies
in a repeater's hang time must be impolite.

**1.10 The CACH TC is valid only after two received slots in a row.**
Symptom: through a duplex repeater, the slot lock built from the TC (0x52 bit 2) resynced on its own while the
outbound was steady, and a lock that was right was thrown away. Cause: once locked, the driver closes the other slot,
so every later compare reads the TC after a slot not received. On the HR_C6000 those reads agreed with the lock 43% of
the time (5485 reads), against 557 of 557 for reads after two received slots (bench). The HR_C5000 has
the same weakness in another form: its TC stops changing while a slot is closed. A burst's own
report on the HR_C6000 is no better: 464 of 752 wrong after a closed slot, none of 1,714 after a received one. Rule: take a
TC only when the slot that ended and the one before it were both opened for receive, and hold the number by the slot's own
bursts in between ([modem-hrc6000.md](../modem-hrc6000.md) 5.3). The HR_C5000 reports no voice burst, so its TC is read at
the tick, by the same rule.
Nor does every report come from the repeater: when it stops, the HR_C6000 goes on reporting a voice burst with no sync
in each slot, on time and with BS sync, its color code and TC junk. They gave the slots the wrong numbers, and the next
key-up went out there. Rule: take the TC and the timing only from a burst with a sync. Radios: HR_C6000, HR_C5000.

**1.11 The HR_C5000 lost every silent burst.**
Symptom: bench calls played 2-17 of 120 voice bursts, in a trace with the headers, one burst A, then nothing. Cause: a
burst on this chip is a change in the voice port, read at the ticks, and the read was compared with this slot's last
burst. A silent talker's bursts are the same bytes every time (the bench sends one AMBE+2 silence frame throughout), so
each looked like a port that had stopped, and six ended the reception. Bit errors made a few reads differ, which is
why some got through. Speech never showed it, and a pause in speech can. Rule: read the port at every tick and compare
with the last tick's read; only a port that stopped moving is a lost burst. Test with bursts that repeat, not only
with varied ones. The host test reproduces it (1 of 36 bursts before, 36 after), and on the radio on air a silent
call played 94 of 120 bursts, up from 2-10.
Radios: HR_C5000.

**1.12 A short dropout costs a second, and the restart is most of it.**
Symptom: bursts stop mid-call, and voice plays again about 1.7 s later, on a stream the radio otherwise took
whole. Cause: the wait for the loss (420 ms) is the smaller part. The restart drops the chip's sync: it needs the next
voice sync (up to 360 ms) and a superframe of embedded LC before its late entry report. Then the sticky rule (1.4)
waited 22 more ticks for an LC the radio already knew. What starts the gap isn't known: neither the driver nor the chip
reports it. Rule: count lost reads by cause (`tr same bad`), don't read an empty trace as a quiet chip on a chip that
doesn't report voice (1.11), and take a call back only on proof it's the same call
([modem-hrc6000.md](../modem-hrc6000.md) 5.6). The LC wait is shorter now. The restart still costs what it did: holding
it off helps only if the chip keeps its sync through a gap, which isn't known. Radios: HR_C5000 measured; the LC rule
applies to any chip with a post-access interrupt.

**1.13 After a wake-up, the receiver can stay deaf to the repeater that answered it.**
Symptom: through a duplex repeater, "Modem refused" on 3 to 9 of every 16-24 key-ups, each one after a wake-up; the
repeater answered at once and stayed on the air. Cause: the wake-up's CSBK ends with a receiver restart (own timing),
and the aligned voice start follows a slot later. On some key-ups the chip then raised no receive interrupt and read
the same 0x52 (0x73) at every tick for the whole 1.5 s wait, so no slot timing was found. The RF path was ruled out
(the synthesizer was back on receive, no PA). What leaves the chip in that state isn't known. Any restart cleared it,
and the repeater's timing came on the next slot. Rule: an aligned start that hears nothing for 9 ticks restarts the
receiver (reason `a`), every 9 ticks until it aligns or times out. Each restart costs up to about 0.5 s of the
key-up's first voice. On the SDR bench, with the wake-up rules of [dmr-modem.md](../dmr-modem.md) 2.7, this took the
key-ups that failed from 3-9 of 16-24 to 0 of 60. Radios: HR_C5000
measured. The HR_C6000 has the rule too, but waits 13 ticks: its voice shows the repeater only once a superframe.

**1.14 NXDN calls were decoded but the speaker stayed silent.**
Symptom: every voice frame of a received NXDN call reached the vocoder, with a normal PCM peak, and nothing came out
of the speaker. Cause: a receive through the FM copy ([modem-hrc6000.md](../modem-hrc6000.md) 10.6) puts the chip in FM
mode (4:0x10 = 0x80), where I2S PCM doesn't reach the codec's line out ([modem-hrc6000.md](../modem-hrc6000.md) 8). The
I2S stream itself keeps running. No codec or system register lets I2S through in FM mode. Fix: while the FM copy holds
the chip, the I2S stream copies each speaker block into a ring, and a feeder task writes it to the chip's prompt tone
FIFO, which does reach the line out in FM mode (`platform/cortexm/hrc/hrc_pcm.c`, `hrc_prompt_*`). Setting 0x06 bit 1
alone plays nothing: the FIFO needs samples. The feeder runs at the top task priority. At the audio task's priority it
missed its 8 ms turn whenever the copy interrupt read its 512 bytes with interrupts masked, which gave a gap every
32 ms. The FIFO and the I2S stream share the chip's clock, so they never drift. Checked on the SDR bench by ear and by
microphone: NXDN 4800 speech, every frame played, no gaps. The view keys `audio.fifo_chunks`, `audio.fifo_gaps` and
`audio.fifo_full` count the path. The same cause made every beep silent in FM receive on a board whose FM audio comes
through the chip: the board reports its chip in FM receive (`hrc_pcm_fm_chip`), and a beep goes through the
FIFO while its PCM route is on (`audio.fifo_fm`, `test_beep_fm_fifo`). Radios: HR_C6000; the HR_C5000's FIFO is not
known, so a board turns the path on with `prompt_fifo`.

**1.15 The HR_C5000 hears BS sync only in repeater mode.** Symptom: on a direct channel, a call framed with BS sync (as
a simplex hotspot sends) was not heard at all: 0 of 8 calls, no timeslot interrupt, no report, while MS calls on the
same channel played. Cause: with 4:0x10 = 0x6B (ISRepeater clear) the chip finds MS and direct mode sync only; with
0x4F (ISRepeater set) it finds BS sync only. Rule: on a direct channel the engine hunts both modes while nothing is
taken, gated by the board's carrier detector; a dwell shorter than a superframe lost whole calls, since voice A, the
only sync after the headers, fell at a switch. The dwells, the hold between a portable's bursts, the restarts and the
first dwell after a transmission are in [modem-hrc6000.md](../modem-hrc6000.md) 5.3. Test direct mode receive with
both sync families, from a portable and from a hotspot. Radios: HR_C5000 (chip flag `bs_by_mode`); the HR_C6000 hears
both families in either mode.

**1.16 The HR_C5000 keeps a received burst in the voice port for only about 1 ms.** Symptom: voice comes and goes in a
call at any signal level: 5-10 % of bursts lost at random, mostly reads with no frame that checks (`tr ... bad`), while
the bit errors of the bursts taken were no higher than another radio's on the same signal. Cause: the port holds the
burst from the tick for about 1 ms, then the chip overwrites the burst with bytes that don't check. Reads of the same
port after the tick read (86 ticks):

| After the tick read | 0.5 ms | 1 ms | 2 ms or more |
|---|---|---|---|
| Port changed | 0 | 8 | 85 |

Frames that check fell from 233 at the tick read to 2 from 2 ms on. Two things put the read past that window: the tick's
own register work ahead of the read (the slot status, a system report serviced first), and a system interrupt already
running when the tick came. The two lines share one priority, and the system interrupt took up to 1.15 ms. Rule: read
the voice port first, from an interrupt that preempts the system one. The STM32 glue runs the timeslot line one level up
for such a chip and pends the rest of the tick at the modem level (`hrc6000_dmr_isr_tick_port`); bus transfers still
mask the port read, so the read never lands inside one. The host test (`test_tick_rx_port_first`) models a port that
holds the burst only until the tick's first other transfer. On a part with 3 priority bits ([13.11](13-build.md)) the two levels are
one: the read stays the tick's first transfer but waits for a system interrupt already running. Radios: HR_C5000.

**1.17 Just after a retune, an idle burst can come as a PI header.** Symptom: dual watch showed Busy for a repeater with
nobody talking. Cause: until the receiver's slot timing settles, the chip reports some of a repeater's idle bursts as data
type 0 (PI header) with no CRC error, about 1 ms after the timeslot interrupt, and the stack counted them as activity on
the channel. The 12 bytes are the idle message's and fail the PI header's CRC. Rule: check the PI header's own CRC (mask
0x6969) before it counts for anything (`pi_header_ok`, `dmrCallTest` test_pi_header_activity). Radios: HR_C6000.

**1.18 Before the timing settles, a voice LC header can come as a PI header too.** Symptom: an encrypted direct call
played nothing. The log shows four data type 0 reports in place of three voice LC headers and the PI header, and only
one passed the PI header's CRC. With no header the call opened by late entry, 0.8 s after the PI header. Rule: a type 0
burst that fails the PI CRC and passes the voice LC header's checksum with no error is a voice LC header
(`hrc6000DmrTest` test_header_as_type_0). Page 2 keeps the last header through the voice and after it, and stale type 0
reports show it. So the last header seen again does not count unless a terminator came between (test_type_0_old_header,
test_type_0_stale). Otherwise the stale report would open a call nobody makes, or a superframe on the empty slot (1.19).
The same caller's next call after a missed terminator, or a call whose receiver restarted between two such headers, is
then a late entry. A late entry keeps a PI header heard up to 1.1 s before its LC
([dmr-voice.md](../dmr-voice.md) 5). That the first three bursts were the headers follows from their count and order;
their octets were not logged. Radios: HR_C6000.

**1.19 A receiver restart must also forget the superframes in progress.** Symptom: on a direct call the radio heard two
interleaved streams on ticks 30 ms apart, one of them a burst behind. Either the call played and a false call from the
same caller followed it for about 1 s, or nothing played. Cause: the reports went out of step between two headers, the
restart moved the call to the other tick, and the superframe the first header had opened on the old tick stayed open. It
took the stale reports there, and the call's own bursts, less than 28 ms after them, were dropped as repeats (1.2).
Rule: a restart closes the superframes of both ticks, and voice is taken again from the next voice sync
(`hrc6000DmrTest` test_resync_between_headers, test_resync_in_voice). The restart also ends the call in the core. A call
with no header after the restart opens again under the last caller at its next voice bursts, with the PI header it had.
One whose PI header comes after the restart waits for the embedded LC, which equals the one its headers gave. The driver
then looks for the LC afresh, and page 2 unchanged counts as the call's once the receive tap shows the same LC
(test_lc_after_resync, test_lc_after_resync_new_talker). Before that rule, an encrypted call stayed silent although its
PI header was heard. Radios: HR_C6000.

**1.20 The receiver can keep its timing and lose the call.** Symptom: on a strong direct call the radio took the first
voice LC header, then played nothing or noise, and the call ended by fade about 1 s after the sender stopped. The
reports after the header had no voice number, no voice sync and no terminator (0x51 read 0x00: class 0). The delays
stayed in step, so the out-of-step rule (1.5) did not act, and the one idle restart of the quiet period was already
spent. Rule: six such reports in a row after a header on its slot, a whole superframe, restart the receiver, but not
once a voice sync came or a number other than the last one reported, since that is a fade (the same one can be left over
from the last call), nor while a call or data is decoded on the other slot (`hrc6000DmrTest` test_lost_sync_restart).
There such reports are stale and dropped, else they would play as a second stream (test_stale_after_header). A report
with an old number counts as one with none, but not with any color code deframed, where a real call can have it. The
restart also waits for 390 ms after a good terminator, as an SFR's repeat can go on (test_repeat_after_terminator), and
after a call seen but not joined yet. A clear call is then joined late. The rule does not cover a call whose headers
were all missed that way, which was seen once. Why the sync is lost is not known. Diagnostics: `v1 ... d`. Radios:
HR_C6000.
