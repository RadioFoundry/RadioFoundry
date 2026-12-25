<!-- SPDX-License-Identifier: MIT -->

# Gotchas 5: Data bursts, CRCs and rates

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**5.1 Send data with CRC_MCU_Control (HR_C6000 reg 0x40 bit 3).** With the bit set the chip sends the 96 info bits as
given (it still does FEC, slot type, sync), so any CSBK / header / block and its CRC can be sent. Clear it for bursts
without a checksum (idle). It also appears to affect the deframer: received headers decoded while the chip framed a
burst with the bit set came out corrupt.
The state that rewrites reg 0x40 at the end of a transmission also clears the bit, so any cached copy of it must be
invalidated at the start of each burst list.

**5.2 HR_C5000 and HR_C7000 add CSBK / header CRCs themselves.** Write 10 bytes (80 bits) for CSBK, MBC header and data
header; blocks go as given (12 / 18 / 24 bytes). There is no CRC_MCU_Control on the HR_C5000. Consequence: a burst with a deliberately wrong or
non-standard CRC can't be sent on those chips (the chip "fixes" it).

**5.3 Rate 1 has no FEC.** Rate 1 packets fail on a single RF bit error (TMS 1 of 3 over a real path); Rate 3/4 is
Trellis coded and corrected 1-2 bit errors per block on air. Rule: default to Rate 1/2, offer 3/4, use Rate 1 only on
clean links.

**5.4 Data blocks without their own CRC only count inside a data transmission.** Noise decodes as Rate 1/2 / 3/4 / 1
blocks. Accept blocks only within 400 ms of a header, CSBK, MBC or previous block. Equally, never drop received data blocks on the modem's per-burst CRC flag: the packet CRC-32 decides.

**5.5 Data list sizing.** A data header must always set how many bursts follow (preamble count + header's blocks); the
old code compared with the preamble's count and stopped after the header (blocks never sent). A list goes out when
complete or 180 ms after its last frame, max 64 bursts (`DMR_DATA_MAX_BURSTS`); frames that can't be sent are NAKed, not silently ACKed.

**5.6 TMS ACK sequence number is 7 bits.** The ACK carried only the low 5 bits, so senders numbering past 31 never
matched. Bytes must equal what commercial portables and BrandMeister send (00 04 BF 00 9E 60 for s/n 126; header 0xBF,
not 0x9F: the 0x20 bit is set in every TMS header), sent as its own transmission after the ETSI response, with
preambles. Confirmed data from BrandMeister has N(S) 0 every time: a repeat must match the data too, not only N(S).

**5.7 Reply queue, not a single slot.** ACKs written by the modem task and read by the main task in one slot were
overwritten by a second message. Use a single-producer / single-consumer queue (4 entries usable with one slot kept
free, entries older than 5 s dropped), with compiler barriers so the entry is written before the index store.

**5.8 Duplicate message suppression.** A sender that missed our ACK resends: ACK again but don't store or ring again
when radio and text match within 60 s. Not the sequence number: BrandMeister resends an unacknowledged text with a
new one.

**5.9 BrandMeister ignores data with few preambles.** Confirmed TMS sent with 2 preamble CSBKs reached BrandMeister
intact and got nothing back: no link ACK, no NACK. The same packet with 16 got its link ACK in under a second. Text and
IP packets go with 16 where the burst list has room ([dmr-data.md](../dmr-data.md) 12.6.4). The hotspot reaches
BrandMeister over UDP, often on Wi-Fi, so a single unanswered packet may just be lost; the preamble rule rests on 10
unanswered sends in a row and one identical pair. The TMS ACK goes with 16 too, 1.5 s after our link ACK, and confirmed,
as commercial portables send it: BrandMeister ignored an unconfirmed one with 16 preambles twice ([dmr-data.md](../dmr-data.md) 5.1).
