<!-- SPDX-License-Identifier: MIT -->

# Gotchas 2: DMR modem timing: HR_C7000

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**2.2 Write the modem registers once at init.** RF_CONTROL 0x41F1A; RF_MODE stays 0x03269860. Entering DMR turns the PA
bias DAC on and pulses WORK_MODE 0x80 then 0x6E (layer 2, slots chosen by LAYER2_TXRX_CTRL; layer 3 never used). RX
(re)start uses LAYER2_SLOTON with TXRX 0x800000 / 0x40 and VOICE_EMB_CTRL 2; TX start sets LAYER2_CONTROL 0xC3, with no
bit 31 write. Confirmed on a radio.

**2.3 Interrupt masking.** Disable / enable the modem interrupts through PIC_MASK bits 29-31 and PIC_MASK_1 bit 0, not
vector numbers 93-95. Setting PIC_MASK_1 bits 29-31 (vectors 93-95) in a "critical section" masks nothing at all.

**2.4 PA per burst by a one-shot timer.** PA band select and bias are switched per burst by a one-shot timer, with a
configurable delay (default 28 ms, range 1-35 ms); the FD6818 must be put into TX for DMR and the audio path pin 0x2E
set per mode. Repeater wake is the BS activation CSBK sent in two consecutive slots with the PA keyed.
A wake burst sent with the PA unkeyed (the repeater hears a bare carrier). RF_CONTROL 0x41F1A (was
0x40A0A) moves the RF TX interrupt from about 1.0 ms to 3.1 ms before the burst so the FD6818 has time to switch; the PA timer uses Timer4 because Timer3 drives the ADC. TX needs active timing: LAYER2_CONTROL 0xC3 at TX start
(0xC0 is passive, for RX); arm RX with LAYER2_TXRX_CTRL 0x40, not 0x8040. TX audio encoding must run from the tick, or the transmission is silence.

**2.6 HR_C5000 register differences.** Configuration page 0 (page 4 on the HR_C6000); reg 0x10 = 0x6B simplex,
0x4F repeater (never the C6000's 0x6E, which audio routing code wrote mid-DMR); no 0x21 / 0x22 vocoder writes at TX
start (set once at init); no reg 0x5F, so DMO / RMO come from the channel; the MCU must write the embedded LC LCSS in
reg 0x50 for voice B-E (0x08 0x19 0x2B 0x3B 0x4A 0x58 for A-F) or receivers can't assemble the embedded LC; regs
0x14-0x16 hold the radio's own DMR ID (a fixed value is wrong); voice SPI is hardware SPI2 with chip select on
PB12, 27 bytes per burst with command 0x03 / 0x83 (the flash SPI bus never reaches the chip); TX
reg 0x26 = 0xFE with DMR_SW low, RX 0x26 = 0xFD. Running on a radio (see the feature matrix).

**2.7 Set the XIP flash mode even when the PLL is already running.** At application entry the PLL is on but the
flash controller is in single-bit mode at divider 4. Skipping quad mode and divider 2 with the PLL steps made all code run
from flash about 6 times slower: the idle radio used about 80% of the CPU and voice encoding starved the other tasks.
Undo both before a soft reset or the stub entry: the soft reset keeps the divider, and the ROM can't read flash in
single-bit mode at divider 2.

**2.8 Don't set a receive UART's baud rate while its line is held low.** The UART ignores a line control write while
it is busy, and an unpowered GPS module holds its RX line low, a break the UART keeps receiving. Setting the baud rate
again when switching the GPS back on left the UART deaf on a board with a GPS module. Set it up once, before the module is first
powered; to switch on again, clear the RX FIFO and status (`hrc_uart_rx_clear`) and enable the interrupt.

The host port can't wait for a quiet line: it is set up at every boot, and after a reset the host may still be
sending (the next request of a test run). On a board whose host port is a UART, a reset with the host polling left the debug link
deaf until a power cycle (bench; quiet resets came back every time): the divisor write was dropped and the
low divisor byte went out as data. So every HR_C7000 UART set-up (`platform/hrc7000/uart_format.h`) drains the RX FIFO, writes,
reads LCR, DLL and DLH back, and tries again until they stick (about 100 ms at most).

**2.9 A modem interrupt lost for good.**
Symptom: field report #375: every DMR transmission through a repeater ended in "No repeater answered" until a power
cycle, often after a zone switch. Cause: not confirmed. The HR_C7000 PIC acts on a request line rising, in level
mode too (measured with a spare timer as the source): a rise while the source is masked is kept and delivered when it
is unmasked, but a line still high after its request was taken never interrupts again, unmasked or not, until it falls
and rises. A modem request whose cause stays set (the system interrupt handler stops after four passes with causes
still listed) leaves its source silent for good. A dead timeslot interrupt means no repeater wake-up is ever sent. Rule: drop every pending modem request at each receiver restart and after a stalled
transmission; drop a system request pending for 50 ms with no handler run; count both and keep the first one's PIC
state (`modem-hrc7000.md` 3.3). An air session (P25, NXDN, YSF) halts the slot engine and that check with it, so a lost
FM copy request there, or the modem's system source left masked at the PIC, leaves receive deaf until the session
closes (suspected in #923; the masked source measured so, the lost request not reproduced): the session's poll sets
the copy up again and unmasks the modem sources after 200 ms with no half (`airp.copy_restarts`, the first one's PIC
words in `airp.copy_lost_regs`). Radios: the HR_C7000 boards; one report. The HR_C6000 boards keep their check for a
system line left low running under a session, and their copy has the same 200 ms watchdog
(`modem-hrc6000.md` 10.6).

**2.10 A receiver restart in the middle of a burst.**
Symptom: a direct answer in the other timeslot, right after our terminator (30 ms after its start), was lost: decoded but with BS sync, its timeslot
taken from a TC bit there is none of in direct mode and so often the wrong one, and on some radios with a header CRC
error. Answers 60 and 90 ms after, and the same bursts sent unsolicited, were taken. Cause: the end of a
transmission comes on the TX tick a slot after the terminator, about 25 ms into the answer's slot, and the full
receiver restart there (the WORK_MODE pass, passive timing, both slot syncs released) leaves the chip to report the
burst it is in the middle of with a reset state. Dropping only the WORK_MODE pass didn't help. Rule: a direct
transmission ends with receive in passive timing and the slot syncs kept, and the restart waits until the channel
has been quiet for 150 ms (`modem-hrc7000.md` 5.2a). Any restart from a tick can land in a burst: keep them to
quiet channels. Radios: the HR_C7000 boards. The syncs kept can be a stranger's, taken between the key-up
and our first burst: the receive slot sync is released as the last burst goes on air (5.2a).

**2.11 A prompt FIFO push right after the half switch.**
Symptom: beeps and speaker audio with a faint buzz under low tones, some beeps and not others, for seconds at a time;
on a swept tone, stretches with broadband energy as loud as the tone. Cause: the prompt FIFO is two 32-sample halves;
a push in the first microseconds after AUDIO_CONTROL b31 clears lands in the half being played, and every chunk then
plays 4 ms early or late until the halves line up again. No samples are lost, so the queue counters stay clean. Rule:
every push waits 200 µs after it saw the bit clear (`platform/hrc7000/prompt_fifo.h`, `modem-hrc7000.md` 8.4); check
speaker audio with the sweep (`test_speaker_sweep`), not with steady tones alone. Radios: the HR_C7000 boards.

**2.12 Don't spin on a full UART TX FIFO in a task.** At 115200 a 1 KB debug link reply takes about 90 ms, and a writer
that spins keeps the CPU the whole time. A host polling the debug link through a 3 s DMR transmission (an emergency
call's hot mic) kept the idle task out for about 3 s, and the watchdog's hang check reset the radio. The host UART
sends by interrupt, and the other UARTs' `hrc_uart_write` sleeps a tick while the FIFO is full when called from a task
with interrupts on, and spins only in an interrupt, a fault handler or a section with interrupts off. A CPS read is no
slower.

**2.13 A character with a line error is not data.** Where the host UART's RXD is also the PTT line, a transmit burst can
disturb the line, and the UART then delivers a 0x00 with a framing error, about one per burst. Handed to the protocols,
that byte read as the start of a CPS request and put the host link in CPS mode. The host UART's receive interrupt counts
a flagged character (`rx_line_errors`, and the receive tap still sees it) and drops it. A real PTT press is read from
the pin by the shared PTT gate. The disturbance can still corrupt a host request sent during the burst, so a host polling
through a transmission retries. The line can also deliver clean bytes: a short low pulse reads as 0xE0 or 0xC0, so an idle
port changes protocol only for a plausible request (mmdvm-protocol.md 5.1), and a debug client can hold it
([debuglink.md](../debuglink.md) 3.31).

**2.14 Bit errors at the end of every burst from a sender in direct mode.** In AF receive, a burst followed by no
carrier (every MS burst in direct mode, a hotspot's uplink) has its last 3-4 symbols pulled toward the level the AF
input rests at with no carrier. Where the board's AF bias put an on-channel carrier half a symbol step from that rest
level, the third voice frame's last bits came out one level wrong in nearly every burst, while no frame was lost or out
of order, and a continuous carrier decoded clean. The receive delay, the RF chip's AF gate and its receive filters
don't move it. Rule: a board sets its AF bias in DMR so an on-channel carrier sits at the no-carrier level
([modem-hrc7000.md](../modem-hrc7000.md) 2.1), from a measurement of the burst ends on each band, and keeps the RF
chip's AFC on where it holds. Check a weak continuous carrier off frequency too: the bias that levels the burst ends can
cost frames there; the hotspot uplink test checks the frames bit-exact. HR_C7000; on air.

**2.15 Bit errors in the first voice frame of every burst we send.** Where the RF chip modulates the modem's 4FSK
through its own TX audio path, that path's DC filter sees a step at each burst's key-up. A 15 Hz high-pass was still
settling 4-7 ms in and flipped the same bits of the first voice frame in most bursts; bypassing it put the modem's DC on
air. Rule: set the RF chip's TX DC filter in DMR from a measurement of the bursts' first frames, before reaching for the
key-up timing, and measure a repeater on one frequency with it too: a higher cutoff cost the first symbols of the burst
heard right after our own (30 Hz served both on one board). HR_C7000; on air.
