<!-- SPDX-License-Identifier: MIT -->

# Gotchas 6: Privacy

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**6.1 Apply the keystream where the burst position is known.** Static keystream schemes (the basic privacy
schemes) XOR the 49 AMBE+2 parameter bits by superframe position: on TX when the burst is handed to the modem, on RX before
the vocoder, after the FEC decode. The privacy voice LC uses FID 0x10 and service options 0x40.

**6.2 Burst numbering must be right for privacy.** A wrong A-F numbering (1-6 vs 0-5) breaks decryption and voice frame
A; it is unverified on the HR_C5000 and HR_C7000.

**6.3 ISR-safe contact lookup.** The privacy contact's ID must come from a cache that is safe to read in the modem ISR.

**6.4 PI headers carry the MI.** MI-based schemes need the modem to send and receive a PI header (data type 0). The
call stack receives them and keeps the algorithm, key ID and MI; such a call plays only through the crypt hook with a
key for them (dmr-voice.md 5, 5.1). On receive, a call joined late, PI header missed, is not played until the next
PI header: reading the late-entry MI from the voice bursts is not implemented (#863). Our overs send both
(dmr-voice.md 5.1): the modem driver sets burst F's field from the PI header it sends, so a call that a repeater or a
hotspot passes on has the field too.
