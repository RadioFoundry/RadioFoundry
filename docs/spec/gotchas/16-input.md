<!-- SPDX-License-Identifier: MIT -->

# Gotchas 16: Input

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**16.1 Rotary encoder counted on the edges of one line.**
Symptom: on a board with a rotary encoder the knob sometimes skipped a step, counted two, or stepped back. Cause: one
count per edge of B with A read in the interrupt; a knob leaving a detent and settling back counts a step and a step
back, and bounce edges merged by the single pending flag count twice. Rule: interrupt on both lines (or poll both fast)
and decode with a table that counts only whole detents at a rest state and ignores samples where both lines changed
(`drivers/input/quadrature`). Radios: all with an encoder. Also:
when the UI's event queue is full, carry the detents over to the next scan instead of dropping them.

**16.2 PTT on the programming cable's serial line.**
Symptom: a debug link host polling the radio started DMR transmissions on its own. Cause: the
two-pin K-type programming jack carries the host's serial data on the same line as PTT, so every 0 bit pulls the PTT
pin low, and two low key scans pass the debounce. Rule: on a radio whose PTT shares the host's RX line, count the pin
low as PTT only after a quiet time with no good UART byte (`drivers/input/sharedptt`). A real press holds the line
low, which the UART reads as a break, never a good byte. Radios: every board with a K-type jack wired this way; three
are confirmed. A filter of three low scans in a row still let debug link polling key one of them: hundreds of PTT
presses, each with a key beep, in one SFR test session. Many handhelds wire the K-type jack this way, so
check every new radio (adding-a-radio.md, bring-up order). The gate alone still leaked during PPP, hands off: 2
presses in 100 s. A key scan that ran late caught up with two scans in the same millisecond, and both
read the low bits of the first byte of a burst 65 ms after the last one, before the UART had reported it. Rule:
debounce the shared pin by time, not by scan count. The pin must read low, and not gated, for 20 ms
(`SHARED_PTT_HOLD_MS`). Noise on the line with the radio idle (issue #877, a 3 kHz square too slow for the UART's baud
rate) still pressed: a scan in step with the square read the low half every time, and the UART received only flagged
characters, no good byte. Rule: the 20 ms counts only time low with no flagged character; each one starts the hold over.
A held key gives its break and bounce, then nothing, so a press waits only for its contact to settle.
`tests/hil/test_ptt_host_traffic.py` checks it on the radio. The radio's own transmission,
picked up on a coiled cable, also reads as a press: the line goes low with flagged characters and no good byte, and
the press keeps the radio keyed, a latch (measured: a minute keyed, nothing touched). Rule: while the radio
transmits, no new press starts on the shared line, and a held press ends at a flagged character after its own break,
since a grounded line receives nothing. A good byte that ends a held press while the radio transmits is the radio's
own RF as well. The press then counts as released until the pin reads high, so the radio neither keys again into its
own RF nor reads the line as latched. RF that holds a released line steadily low, with no character, still reads as
held, and the transmit time-out ends it.

The radio's own sound gets onto the line too. On a hand mic in the jack, the speaker and the PTT line share a
ground, so the start tone that plays after a press reaches the line as flagged characters, the odd good byte, and
high reads with the key still held, 100 ms and more at a time. Each press then ended as noise about 100 ms in, before the radio keyed, and the
next press started as soon as the tone stopped: the backlight came on at every press and nothing went out (issue
#1764, measured: about 9 flagged characters a 10 ms scan from the tone; with the tone off the mic worked). Rule:
the board says when its speaker plays the radio's own sound (`shared_ptt_line_t.sound`), and a press held through the
sound and `SHARED_PTT_SOUND_TAIL_MS` after it stays held whatever the line reads; the key is judged once the sound is
over, so a release during it counts then. Own sound means a beep or a sidetone, not received audio: a press refused on a busy
channel would otherwise stay held after its release until the call ended. Digital voice and beeps use the same speaker
PCM, so a board asks `beep_on_speaker()` which one plays. Outside that window the rules above are unchanged, and noise
never starts a press, sound or not. Radios: one confirmed.

**16.3 PTT on an empty mic jack.**
Symptom: a radio powered on without its hand mic transmitted at once (issue #230). Cause: the PTT pin's
pad pull-up was left off, so with nothing in the jack the line floated and read low from power-on, which is a press. A
floating line also picks up levels from a cable, and a mic without its own pull-up never reads high, so its PTT never
keys. Rule: turn on the pad pull-up of every PTT input that comes through a connector, in the board's pin set-up.
Where a board can't, or as a second guard, count a low as a press only once the line has idled high for 100 ms
(`drivers/input/plugptt`, which `drivers/input/sharedptt` uses for a line shared with the cable's serial data). Highs
read while the lines settle at start-up don't count: radios that counted them still keyed at power-on with a mic or a
cable in (issue #716), since a line that reads high on the first scans and then falls to rest low reads as a press
held from power-on. A press is a fall from idle high, the edge a pin interrupt sees, never a level found at start-up.
Without a pull-up, pulling the plug while armed reads as a held press, which only the transmit timeout ends. Radios:
one confirmed. Check every radio with a mic jack: power on with the jack empty and watch the raw PTT pin
(adding-a-radio.md, bring-up order).

**16.4 Encoder interrupt lost for good.**
Symptom: the encoder stopped after a while; every key still worked. Cause: not found. The
GPIO bank had both encoder bits pending, enabled and unmasked, and the handler never ran, so the interrupt controller
had most likely masked the source; a fallback handler that masks a source it has no handler for is one way. Rule: on a
board whose encoder runs on one level interrupt, the key scan checks that a pending encoder interrupt is taken. Pending
on two scans running with no handler entry between them, keep the controller and bank state for the debug link, serve
the bank from the scan and unmask the source (the steps of the stall window may be lost). Count every source the fallback handler masks. Radios: the HR_C7000
boards with an interrupt-driven encoder; one confirmed.

**16.5 Both directions at once on the shared PTT line.**
Symptom: on a radio whose PTT shares the host's RX line (16.2), PPP died soon after LCP opened and never came back:
the radio sent and received nothing, the line read low with the cable unplugged, and only a power cycle cleared it.
The radio kept running (keys, LEDs, its tasks). Cause: electrical, most likely a latch-up at the pad. When the radio
starts sending while the host is still sending, the line is clamped low: driving the PTT pin high from the SoC didn't
lift it, and a full SoC reset by the watchdog didn't release it. PPP isn't needed: debug link requests sent back to
back, without waiting for the answers, did it within 15 ms. Request and answer in turn (the debug link, CPS) never
did. Rule: on such a radio a host port write waits until the line has been quiet for a few milliseconds
(`HRC_HOST_TX_IDLE_MS`, `platform/hrc7000/uart_idle.h`), and PPP, whose host sends at any time, stays off. The wait
can't stop a host that starts sending during the radio's answer; MMDVM and KISS hosts do that too, unchecked. A
latched line reads as a held PTT, and a chip reset would start a new press, so a press on the shared line needs the
pin to have idled high since start-up (16.3), read high since the last exchange (a good byte and a send of the radio's
own, both after the last high read), and not to have gone low within 20 ms of the radio's own serial send
(`drivers/input/sharedptt`). A good byte alone is no latch: a key's bounce as the contact closes can frame one, and so
can a hand mic as its key goes down. A first version took any good byte since the last high read for a latch, and on
radios in the field a mic's PTT then never keyed: nothing for 2 s, then the stuck LEDs. The start-up key guard can't
catch it: the first scan reports nothing during the 20 ms hold. A line that stays low that way for 2 s flashes the
LEDs red and green fast until a power cycle. Don't reproduce it more than needed: a latch-up draws current. Radios:
one confirmed.

**16.6 A programming cable whose adapter stopped sending.**
Symptom: through one K-type PL2303 cable on macOS a radio never took the boot ROM load and answered no debug link
request, while everything the radio sent arrived. Cause: the adapter's sending side had stopped; only unplugging the
cable's USB end and plugging it back in made it send again. Closing the port while data is still going out does it,
and through Chromium two to four open and close cycles did it with nothing left to send. In that state the adapter
also kept an earlier baud rate and ignored the page's 115200, so the boot ROM's frames came in garbled. Rules: close a
port only after what was written has had its time on the line; check a USB-serial cable as it opens with a write
larger than all the queues, never by draining (Chromium's writer `close()` drains on the browser's main thread and
froze the whole browser); know the ROM's garbled frames by their shape and show the cable fault at once. The checks
are in [web-flasher.md](../../dev/web-flasher.md). With that cable in, the radio also flashed its stuck-line pattern
(16.5).
