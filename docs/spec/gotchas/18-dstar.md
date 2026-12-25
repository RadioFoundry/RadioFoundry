<!-- SPDX-License-Identifier: MIT -->

# Gotchas 18: D-STAR

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections. The spec is
[dstar.md](../dstar.md); the codeplug's records are in [dstar-codeplug.md](../dstar-codeplug.md). These entries apply
to every provider of the air interface unless they say otherwise. Status: built, unless an entry says on air.

**18.1 The only recurring sync comes once in 21 frames.**
Symptom: none yet; this is the reason for the design. Cause: a D-STAR voice frame has no sync of its own. The resync
pattern sits in the data place of every 21st frame (420 ms), and the frame sync is sent once, after the preamble. The
air framer places a frame whose sync is missed by counting from the last one, which needs a sync in every frame or
nearly. Rule: D-STAR takes the received chunks whole (`air_mode_t.rx_stream`) and its own deframer counts the bits
(`dstar.md` 2, 3.4). Don't give the mode an `rx_frame` hook, and don't shorten `sync_every_syms` to make a provider's
correlator accept the profile: a provider that needs a 24-symbol pattern more often can't receive D-STAR with its own
demodulator, and receives through the soft modem.

**18.2 A hole in the symbols ends the transmission.**
Cause: the deframer knows where a frame starts only by counting bits from the last resync pattern. Across a chunk
flagged `AIR_CHUNK_GAP` or `AIR_CHUNK_NO_SIGNAL` the count means nothing, and the voice frames after it would be cut in
the wrong place for up to 420 ms. Rule: the engine calls `dstar_rx_lost` on such a chunk, on a retune and when the
radio's own transmission starts and ends. The far end, if it is still sending, comes back as a late entry.
(`dstarEngineTest`, "a hole in the symbols".)

**18.3 A late entry is not real until the second resync pattern.**
Symptom: without the rule, short bursts of noise would open the speaker. Cause: random bits match a 24-bit pattern
within one error about once a minute. Rule: a late entry hands on no voice and reports nothing until the resync
pattern turns up again where it is due, 420 ms later. One that doesn't confirm is dropped without an event. The first
420 ms of a transmission joined late are therefore not played (`dstar.md` 3.4).

**18.4 Either polarity is received; only one is sent.**
Cause: a receive path can invert the discriminator's output, and that can differ between two revisions of a board.
The deframer looks for the frame sync and the resync pattern in both polarities and decodes the rest of the
transmission the way it found them (`radio_dstar_stats_t.polarity` says which). A receiver is not required to do
that, so the transmit polarity has to be right: bit 1 is the positive deviation (JARL appendix 1.5), dibit `01` to the
provider. Rule: an inverted transmit path is a fault of the provider's path and is fixed there. Don't add an invert
option to the mode, and don't read a good receive as proof that transmit is the right way up.

**18.5 The header must come after the transmitter has settled.**
Symptom (on air, with the first D-STAR build on one radio and a hotspot): the hotspot never showed the transmission's
header and ran each transmission as a late entry under the last header it had heard, while RadioFoundry's own decoder
read the same transmissions. Cause: the frame sync and half the header went out while the carrier was still moving
(up to +770 Hz for the first 80 to 100 ms) and the power was still rising. The standard's 64 bits of preamble last
13 ms. Rule: the preamble is 640 bits (133 ms, `DSTAR_TX_PREAMBLE`), about what commercial radios send, which put
their frame sync 136 to 147 ms after the carrier comes up. A provider that also sends idle symbols while its path
settles (`tx_settle_ms`) adds to that; don't shorten the preamble to make up for it.

**18.6 The module letter is in the eighth place.**
Symptom (field report): a repeater channel written as `Q1RP B` was heard by every radio in range, and nothing went
past the repeater. Cause: a repeater or gateway compares all eight bytes of RPT1 and RPT2 with its own callsign field,
whose module letter is the eighth character. `Q1RP B  ` is another station's callsign. Rule: a field that ends in a
space and one letter before the eighth place has the letter moved there when the header is built (`rpt_field`,
`dstar.md` 5.3). A seven-character callsign with its letter run on, and anything else, goes as written: there is no
telling where its callsign ends.

**18.7 Naming a repeater sets the repeater flag.**
Symptom (field report): a channel with RPT1 and RPT2 filled in and "via a repeater" left off was not routed. Cause:
its header said direct (flag 1 bit 6 clear) while naming a repeater. Commercial radios set the bit whenever RPT1 names
a repeater. Rule: flag 1 says via a repeater when the channel's flag is set or when RPT1 is neither blank nor `DIRECT`
(`via_repeater`). Blank RPT1 and RPT2 go out as `DIRECT`, which is what other radios send and show for a simplex
transmission.

**18.8 A one-letter gateway command is read from the eighth place only.**
Symptom (field report): information and unlink commands got no answer. Cause: a form trimmed the spaces a user typed
in front of the letter, so `       I` was stored and sent as `I       `, a call to a station named I. Rule: no callsign
is one character, so a UR that holds one letter and nothing else is moved to the eighth place, by the firmware when it
reads or writes the block and by the Codeplug Editor (`ur_command`, `urCommand`; `dstar-codeplug.md` 2.3). A text field
whose spaces carry meaning must not be trimmed on the way in (`modefields.js`, a field's `keep`).

**18.9 Short reflector names are filled out with zeros.**
Symptom (field report): linking `REF1C` did nothing. Cause: padded with spaces it becomes `REF1  CL`, which names a
reflector called REF1. Reflectors are named with three letters and three digits. Rule: `RDSTAR_UR_LINK` fills a name of
three letters and one or two digits out to three digits (`REF001CL`), and takes the closing `L`, lower case and a space
before the module as typed. Any other name goes as typed (`radio_dstar_link_ur`, `dstar.md` 6).

**18.10 One FCS for AX.25 and the D-STAR header.**
Cause: the standard gives the header's CRC as CRC-CCITT with its polynomial and nothing else. It is the ISO 3309 /
X.25 FCS: preset `0xFFFF`, reflected, complemented, low byte first, with the check value `0x906E` for "123456789".
That is the FCS of APRS's AX.25 frames. Status: on air, in that headers recorded from two commercial radios check.
Rule: both call `fec_crc_x25`. Don't add a second CRC-CCITT for D-STAR. A CRC-CCITT with another preset, without the
complement or with the high byte first fails on every D-STAR header.

**18.11 Two bit orders meet in the engine.**
Cause: D-STAR sends every byte least significant bit first, and `core/dstar` packs bits that way: bit i is bit `i % 8`
of byte `i / 8`, and a pattern's leftmost bit is bit 0. The air interface packs dibits most significant first, the
first symbol on air in bits 7-6 of byte 0, and the shared convolutional code also works most significant bit first.
Rule: cross the boundary one bit at a time with the accessors (`dstar_bit`, `dstar_bit_put`, `air_sym_get`,
`air_sym_put`), as the engine and `dstar_fec.c` do. Never copy a buffer across it, and never reverse bytes by hand in a
new place. A voice frame is nine bytes in D-STAR's air order end to end: the framing, the engine and the codec's frame
packing all use that order, so no conversion belongs between them. The silence frame decoding with no corrections is
the check ([mbe-2400.md](../mbe-2400.md) 3.6).

**18.12 A chip's fixed pulse filter is not Gaussian.**
Applies to: a provider that transmits through a modem chip's raw-symbol path. Cause: the chip shapes every symbol with
its own filter, made for a 4-level mode, and the mode can't change it. The 2-level symbols then go out at the right
rate and deviation with another pulse than BT 0.5 Gaussian, so the spectrum and the eye differ from a GMSK
transmitter's. Rule: such a provider answers the profile with `AIR_FIT_SHAPE_APPROX` (`radio_dstar_view_t.fit`
carries it), and whether other equipment decodes the signal is recorded in the radio's bring-up record. Don't clear
the bit because a loop-back or the radio's own receiver decodes the signal. A provider that transmits through a sample
tap uses the soft modem's Gaussian table and doesn't set the bit.

**18.13 The callsign is never guessed.**
Cause: the radio name is a label, and on many radios it holds a callsign only by habit. Rule: MY comes from the
codeplug's D-STAR record and from nowhere else. With no MY there, PTT is refused with `TXDENY_NO_CALLSIGN`; nothing
falls back to the radio name or the DMR settings (`dstar.md` 5.2).

**18.14 An erased flags byte is not "via a repeater".**
Cause: an erased or short block reads `0xFF` or nothing at offset 24, and bit 0 of `0xFF` is set. Rule: `0xFF` in the
channel block's flags reads as 0, and a missing byte reads as 0, in the firmware and in the Codeplug Editor
(`dstar-codeplug.md` 2.1).

**18.15 Received text is not trusted.**
Cause: a callsign field or a message heard on air can hold any byte: a bit error, or another maker's character set.
A control byte would reach the text layer as one of its own codes. Rule: every received field is shown with bytes
outside printable ASCII as `?`, and every stored field is cleaned to its field's characters before it is sent
(`dstar.md` 3.1, `dstar-codeplug.md` 1). A received field never goes to the UI or into a stored record without that
cleaning.

**18.16 Without the codec's memory D-STAR shows and doesn't play.**
Cause: the voice path runs in memory the board's vocoder lends while its DMR stack is stopped, or in a block behind
the engine where the board has no vocoder to lend. A lent block that is too small or not 8-aligned is not used.
Rule: the engine still starts, headers and messages are shown, `RADIO_DSTAR_NO_VOICE` is set and PTT is refused with
`TXDENY_NO_CODEC`. A new user of the lent memory must stop before a D-STAR channel is tuned, as the DMR stack does
(`dstar.md` 5.4).
