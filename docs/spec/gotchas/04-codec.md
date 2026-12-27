<!-- SPDX-License-Identifier: MIT -->

# Gotchas 4: AMBE codec calling

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**4.1 The STM32 codec glue must be built at -O0.** The codec entry calls were inline assembly that depended on the
unoptimized stack frame; at -Os DMR voice TX crashed the radio. Rule for new code: call the codec through a proper ABI
shim (explicit function pointers or a hand-written assembly veneer with declared clobbers), never through inline asm
that assumes a frame layout. Radios: STM32 boards; MK22 and HR_C7000 likewise.

**4.3 De-interleave table error (arr2[12] = 45 should be 46).** One entry duplicated another, so bit 46 (the MSB of
the C1 Golay(23,12) codeword) was never written and the decoder ran on uninitialized stack; Golay hid it at the cost of
one of C1's three correctable errors. Rule: build the 72-bit AMBE+2 de-interleave from ETSI / mbelib and test that the
tables cover all 72 codeword bits exactly once. Radios: all.

**4.4 No memory clobber around the codec.** The codec call asm had no "memory" clobber; anything that modifies codec
buffers between calls (privacy XOR on the 49 parameter bits, between the second encode call and the ECC call) needs a
compiler barrier.

**4.8 The mic route can switch with the PCM stream running.** A board's `tx()` may move its mic switch, and the PCM
stream (receive playback, or M17's capture started in transmit preparation) is already running, so the first blocks an
encoder gets can carry a large step (about 20k on one radio). Through a software mic gain it cuts the peak limiter for
half a second, and a high-pass turns it into a click on air. Rule: an encoder ignores its first blocks after the board
keyed (`MICLIMIT_KEYUP_BLOCKS`, [radio-features.md](../radio-features.md) 3.6) and seeds its filters and limiter after
them.

**4.9 DMR's codec is louder than ours.** The radio's AMBE+2 encoder decodes about 14 dB over its PCM input; Codec 2
and the full-rate codec decode at theirs. A board's `mic_pcm_db` is set against DMR, so the same PCM fed to M17 or P25
decoded 8 to 20 dB under DMR off air until each got its codec input gain (`M17_VOICE_CODEC_DB`,
`IMBE_VOICE_CODEC_DB`). Rule: a new digital mode on a codec of ours gets its own input gain, held to DMR's level by a
host test (`tests/host/voiceLevel.h`); `mic_pcm_db` is never the fix, and a level test with our own decoder alone
can't show it, since both ends of our codec agree.
