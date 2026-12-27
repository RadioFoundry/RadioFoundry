<!-- SPDX-License-Identifier: MIT -->

# Gotchas 3: TX/RX state and PA handling

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**3.1 "Transmitting" must come from the modem's slot state, not the PA.**
Symptom: GET_STATUS dipped to idle for one poll during a call; the end of every call was lost. Cause: on the STM32
radios the PA is switched burst by burst and the RX switch between our own bursts cleared the "transmitting" flag (it
followed the PA); the hotspot then disabled transmission while the chip still had the rest of the superframe and the
terminator queued. Rule: derive "transmitting" from the modem's slot state machine (TX_START_1 through TX_END_3_DMO);
end a transmission like a PTT release (clear the request) and switch to receive only once the modem is idle. Radios:
all; on air on an HR_C6000 board (24 of 24 calls clean).

**3.2 TX_END_3 is the terminator's own slot.**
Symptom: treating TX_END_3 as "finished" made every call end "lost" (24 of 24) on the SDR. Rule: the transmission is
over only after the TX_END_3 slot has gone by.

**3.3 Don't reset the DMR state machine at every TX/RX switch.** On the HR_C5000 the RF TX / RX helpers re-ran the full
DMR mode set (resetting the chip's DLL / state machine) right after the TX ISR had started a transmission. Rule: mode
setup once per mode change; per-burst switching only touches the RF registers.

**3.4 PA off timing.** Ending a burst at "the first timeslot interrupt more than 20 ms later" has an unknown phase on
the HR_C5000; a 30 ms one-shot timer from the RF TX interrupt is the approach used, with the timeslot interrupt as a 35 ms fallback. A board that doesn't route the RF RX interrupt to the MCU can only drop the PA at
the next timeslot interrupt (about 1.3 ms into the following slot); a board that does route it can end the burst on
time.

**3.5 The AT1846S +3 kHz TX offset is a sequencing hack.** The driver adds 3 kHz to the TX frequency to compensate an
offset caused by turning the receiver on between the frequency write and TX. A switch that writes the frequency with
the receiver off and goes straight to TX must not add it (bursts were +2.93 kHz off). Rule: measure TX frequency per
switching sequence; don't carry a fixed offset. RadioFoundry's direct sequence (RX straight to TX, no idle; SFR roles only)
corrects the same shift with the HR_C6000 MOD1 offset, roughly (178-554 Hz off on other units), because the AT1846S
applies a frequency write only coming out of idle.

**3.6 Listen before talk for machine traffic.** Data, ACKs and CSBK answers collided with the far end. Rule: direct
mode: no voice, data burst or carrier for 120 ms; repeater: 180 ms without data bursts and wait for the hang time to
end. Replies give up after 3 s, new traffic after 10 s. The modem "slot state" end-of-call timeout is voice fade
tolerance (200-400 ms) and is not a channel-clear signal.

**3.7 Only saved settings count for background services.** ARS registered from an unsaved menu edit, then deregistered
when the user backed out. Rule: services read committed settings, never in-progress edits.

**3.8 Report "our call ended" from the modem state, not from PTT.** Location-after-call reports trigger on the end of
the voice TX state; a flag must keep the end of a data transmission from triggering another report, and none are sent
in hotspot mode.

**3.9 Data TX deadline.** 10 s plus 60 ms per burst covers repeater wakeup; abort if wakeup fails. In repeater mode
queue a data burst only on the channel's timeslot and once per slot.

**3.10 AT1846S voice source is reg 0x3A bits 14:12.** Symptom: APRS AFSK and the 1750 Hz burst keyed a carrier with
no tone (SDR bench: 0.6 s at 145.090 MHz with about 25 Hz RMS deviation; the burst's 300-3000 Hz band 226 Hz peak while
the CTCSS on the same carrier showed 2 kHz). Cause: `tx_tone` wrote the tone select into bits 6:4, which are squelch
and sub-audio detect enables; voice_sel (bits 14:12: 000 nothing, 001 tone1, 010 tone2, 011 both, 100 microphone,
AT1846S programming guide, TX voice channel select) stayed 000, and the HR_C6000 microphone input was muted. Rule:
tones go out with 0x3A bits 14:12 = 001 and 0x7A bit 14 (single tone enable), both put back after. Radios: any
AT1846S board where the HR_C6000 modulates the voice.

**3.11 Don't double the AT1846S tone deviation for 25 kHz.** The 25 kHz mode already doubles FM deviation. The
bandwidth table also doubled reg 0x59 bits 5:0 (0x0B90 to 0x0BA0), so CTCSS went out 4.0× the 12.5 kHz level (366 to
1464 Hz, SDR bench). With 0x0B90 for both it's 368 and 733 Hz (2.0×). `test_fm_tx_bandwidth` checks the ratio.

**3.12 Every TX state needs its own way out.** Symptom: on an HR_C5000 board, PTT on a simplex DMR channel left the radio
keyed for good: no RF, PTT release, keys and the time-out did nothing, only removing the battery helped. Cause: the
HR_C5000 gave no timeslot interrupts, so the modem queued the headers and the first voice burst and never sent one.
PTT release and the time-out only ask for the terminator at the next superframe boundary, and with no burst going
out that boundary never came; the only tx_done guard was in the ending state, which the call never reached. Rule:
every TX state ends on its own when the modem stops. Voice now aborts after `DMR_CALL_TX_STALL_MS` (1.5 s) without a
burst taken (`dmr-voice.md` 2). Radios: all; seen with the HR_C5000. Tests: `test_tx_modem_stalled` (dmrCallTest),
`test_dmr_stalled` (radioCoreTest).

**3.13 A crash or a reset must not leave the PA keyed.** A radio faulted while transmitting; the crash capture
soft-reset the chip, the radio came back stopped before the display was lit and drew about 15 W with the PA keyed
until a power cycle. Neither the fault path nor the reset turned the transmitter off, and the board's
pin set-up ran after the clock set-up. Rule: every fault handler, crash hook, software reset and stub jump calls
`board_rf_safe()` first, and so does `main()` before the clocks ([crash-log.md](../crash-log.md) 8). A new board must
provide it, and a new reset or jump path must call it.

**3.14 No receive set-up at the end of a DMR transmission.** Symptom: a commercial portable's link ACK to our confirmed
data, which comes one frame after our terminator in our own timeslot, was missed on every try on several radios. Cause: the board's `tx_off()` set the receiver up again
(idle, synthesizer, receive) just as the answer came in; the per-burst switch had already left the receiver on the
channel. Each radio that had fixed it did so with its own check in `rx()`. Rule: the radio core ends a DMR
transmission through `hal_radio_t.dmr_tx_end`; the modem glue implements it once and has the board's `tx_end` keep the
RF when the last burst's switch left it on the last `rx()` settings ([modem-hrc7000.md](../modem-hrc7000.md) 5.2a).
`rx()` is always a full set-up. Radios: the boards on both DMR modem glues. Test: `test_dmr_tx_end` (radioCoreTest).

**3.15 End the HR_C6000 transmission at the interrupt its queue runs dry.** Symptom: a link ACK starting as our last
data burst ended was missed on every try; one a slot later was taken. Cause: the slot engine went to its ending state
at that interrupt, closed the next slot, and finished only at the interrupt after. Then a receiver restart at the end
lost the answer that had already started. Rule: finish at that interrupt, hold the receiver on our timing for one slot
in direct mode, and restart only after that slot's report is no longer due ([modem-hrc6000.md](../modem-hrc6000.md) 6.6).
Radios: the boards on the HR_C6000 glue. Test: `test_tx_end_hold` (hrc6000DmrTest).

**3.16 An HR_C7000 PA control DAC needs its pin.** Symptom: FM TX on a board with no modem attached put the RF chip in
its TX state on the right frequency, with the TX supply and PA select pins high and DAC B ramped, and nothing reached
the air. DAC B (and C) reach their pins only after IO_DIPLEX2 bits 28 / 29 are cleared and the DAC's power mode is
set, which `hrc_modem_analog_init()` does from the modem's start-up; a board that never attached the modem never ran
it. Rule: a board that drives its PA control from DAC B calls `hrc_modem_analog_init()` in its radio init, with or
without the modem. Radios: HR_C7000 boards without DMR.

**3.17 An FD6818 register change acts at the next state entry.** Symptom: a new band word (0x1A) written while the chip
received left the receiver as deaf as before; the same word written before the chip went through idle and back to
receive worked. Rule: change the chip's settings with the state at idle and enter the state after, as
`fd6818sh` does (`FD6818SH_STATE_IDLE`, then the new state). The band word is the chip's band, not the radio's: a
word from another of the chip's bands leaves the receiver deaf with every other register right. Not measured: whether a
direct switch from transmit to receive, with no idle state between, counts as a state entry. A DMR transmission's normal
end on one frequency relies on it: 0x40's band word is written in transmit, just before that switch. If it doesn't
count, receive is worse after a transmission until the next retune, which goes through idle. Radios: boards with the
FD6818 as the transceiver.

**3.18 Test DMR receive with strong simplex bursts, not only near sensitivity.** Symptom: about a bit a frame
corrected on every DMR call from -85 to -40 dBm, and none near sensitivity. Cause: the AT1846S AGC with reg 0x32
bits 2:0 at 2 or more (undocumented bits) overloads the start of every simplex burst, as the carrier comes and goes
every 30 ms; a repeater's continuous carrier showed nothing. Sweeps near sensitivity, where receive settings are
usually tuned, never saw it. Rule: the AT1846S DMR mode table writes 0x32 bits 2:0 clear (`drivers/rf/at1846s`);
judge a receiver setting at strong simplex levels as well (`dmr-voice.md` 7.1). Up close the 12.5 kHz table's reg 0x66
= 0xEB2E failed again: from about -37 dBm the receiver collapsed a second into the call (RSSI down by tens of dB, call
lost), out of reach of an SDR bench over the air. The table now writes 0xFF2E, as at 25 kHz. Radios: AT1846S boards.
Tests: `test_dmr_audio_rx_strong`, and `test_dmr_audio_rx_strong_peer` with a second radio as the sender (tests/hil).

**3.19 Leave no FM sub-audio on in DMR.** Symptom: after a visit to an FM channel with a receive CTCSS tone, every DMR
over counted as sent (tx_voice reached, call.tx_calls + 1) and the SDR bench decoded none of the bursts. An FM channel
without a tone left DMR working. Cause: the FD6818's sub-audio register 0x51 still held the FM channel's receive tone
(0x9045), and its bit 15 also turns the chip's sub-audio transmitter on, so the tone rode on the 4FSK. Rule: the RF
chip driver turns the sub-audio off when it enters DMR (`fd6818_set_mode`; `fd6818sh_dmr_mode` does the same), not
each board's tune path; a radio's own counters can't show a transmission that doesn't decode, so a HIL check of a TX
path asserts what the bench heard. Radios: boards with the FD6818 as the transceiver. Test: `fd6818Test`
(`test_dmr_tone_off`, tests/host), `test_dmr_tx_after_toned_fm_channel` (tests/hil).

**3.20 An FD6818 sub-audio match holds.** Symptom: an FM channel with a receive CTCSS tone played every carrier and
noise, as with carrier squelch. Cause: the chip's compare result (the GPIO output for it) stays high after the carrier
and through the next one, even one with another tone, until the sub-audio set (0x51) is written again; a board that
read the line alone kept the tone squelch open after its first match. Rule: read the gate through
`fd6818sh_rx_tone_gate`, which counts a match only with the chip's squelch line open and writes the set again when
it finds the squelch closed and the match held, in analog receive only. Radios: boards with the FD6818 as the
transceiver that read the compare line. Test: `fd6818shTest` (`test_rx_tone_gate`, tests/host).
