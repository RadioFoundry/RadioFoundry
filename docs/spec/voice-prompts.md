<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
# Voice prompts

The radio speaks short sentences (the channel, the zone, a frequency, the status) through its speaker, built from a
**phrase pack**: recorded phrases as 4-bit IMA ADPCM in the radio's data flash. The pack is not in the firmware image
and not in this repository (recordings are never committed). `tools/voice_pack.py` builds one on the user's computer
from a speech engine they have, or from their own recordings, and writes it to the radio.

Built with `CONFIG_VOICE_PROMPTS` (needs `CONFIG_BEEP`; off by default, on in the `config.mk` of a radio that has a
voice area). A board takes part by giving its flash map a voice area (`hal_flash_map_t.voice_addr`, `voice_size`); a
board without one reports "no room" and the setting stays dimmed. Which radios have the area is in [the feature
matrix](../feature-matrix.md).

## 1. The phrase pack

Little endian throughout. The pack starts at `voice_addr` and is at most `voice_size` bytes.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `RFVP` |
| 4 | 1 | format version: 1 |
| 5 | 1 | codec: 1 = IMA ADPCM, 4 bits a sample |
| 6 | 2 | sample rate: 8000 |
| 8 | 2 | count: table entries (phrase IDs 0 to count - 1) |
| 10 | 2 | reserved, 0 |
| 12 | 4 | length of the whole pack in bytes |
| 16 | 4 | CRC-32 (the storage CRC, `storage_crc32`) of the table: bytes 32 to 32 + 8 x count |
| 20 | 4 | CRC-32 of the clip data: bytes 32 + 8 x count to length |
| 24 | 4 | language, NUL padded (`en`) |
| 28 | 4 | reserved, 0 |
| 32 | 8 x count | the table: per phrase ID, offset u32 (from the pack's start) and samples u32. 0 and 0: the phrase is absent |

A clip at its offset: predictor i16, step index u8 (0 to 88), reserved u8, then (samples + 1) / 2 bytes of 4-bit codes,
the first sample in the low nibble. Decoding is the IMA ADPCM algorithm (IMA Digital Audio Focus and Technical Working
Groups, "Recommended Practices for Enhancing Digital Audio Compatibility in Multimedia Systems", 1992): the 89-entry
step table and the 16-entry index table, the predictor clamped to 16 bits, the index to 0..88.

At 8 kHz a second of speech is 4000 bytes. The default phrase set, spoken by a speech engine, is about 120 KB.

The radio checks the header and the table's CRC when it opens the pack (at start-up, and again after the area is
written). It doesn't read the clip data's CRC; the tool checks it after writing (section 5). A pack whose header or
table doesn't check is treated as absent.

## 2. Phrase IDs

The phrases and their IDs are in `core/radio/vprompt_phrases.h`, one `VP(ID, "text")` line each, in ID order. The
tool reads the same file, so the firmware and the packs never disagree. IDs are **append only**: a new phrase gets the
next ID, and a pack built before it simply lacks it (the radio skips an absent phrase). The texts are what the tool
asks a speech engine to say, and the file names it expects in a folder of recordings (`<id>-<name>.wav`).

Numbers are spoken digit by digit ("one four four point five two five"), as radios usually do.

## 3. Playback

`core/radio/vprompt.c`, in the radio task, with the beep engine (`core/radio/beep.c`) as its output:

1. The UI (or anything else) writes a sentence, up to 32 phrase IDs, with `vprompt_say()`. Two buffers alternate, as
   for the custom beep patterns, so a sentence still playing is never rewritten. A new sentence replaces the one
   playing. `radio_req_say()` then wakes the radio task.
2. The radio task starts the sentence when voice prompts are on (`settings_t.voice_prompts`), the pack is present and
   the radio isn't transmitting. It plays as a beep pattern whose samples come from a PCM ring
   (`beep_play_source`): on the beep's own stream when no voice stream runs, mixed into DMR or P25 voice otherwise,
   with the beep's lead-in and amplifier warm-up. Like a beep, it cuts the modem's FM audio while it plays.
3. Every radio poll, `vprompt_service()` moves the next ADPCM bytes from the flash into a ring of 512 bytes (128 ms
   of speech; up to 512 bytes a poll), and queues where each phrase starts (its predictor and step index) in a
   segment queue of 8. The audio task decodes the ring into each 20 ms block as it plays: the ring holds the
   compressed bytes, not PCM, because the smallest radios have under 2 KB of RAM to spare (the player takes about
   700 bytes). Between two spoken phrases it plays 60 ms of silence; an absent phrase is skipped without one. A ring
   that runs dry (a slow flash, a long erase elsewhere) plays silence until it fills again; the sentence ends when
   the last phrase has played. A new sentence moves a generation counter on, and the audio side drops whatever of
   the old sentence it still held.
4. The level is the beep level (Settings > Sound), which follows the volume like a beep.
5. Keying PTT stops the sentence.

## 4. What is spoken

| When | Sentence |
|---|---|
| The channel changes on Home (keys, knob) | "channel" and its number in the zone |
| The zone changes | "zone" and its number |
| The VFO's frequency changes | the frequency in MHz |
| Speak status (Actions, or the key with that role) | the channel and its number, or the VFO's frequency; the mode (FM, DMR, P25, NXDN) and on DMR the talkgroup; the power level; the battery in percent |
| Voice prompts switched on | "voice prompts on" |

## 5. Loading a pack

The voice area is reachable over the fast codeplug protocol (`cps-fast.md`): its blocks are addressed at their offset
from `openfw_eeprom` (`voice_addr - openfw_eeprom`; a board whose voice area lies below `openfw_eeprom` can't be
loaded this way), and INFO reports that offset and the size. The tool writes in direct mode: the first block (the
header) erased first, every other block, then the header block last, so a cut transfer leaves no pack rather than a
broken one. It then reads the area's CRCs back and compares. The radio opens the pack again when the session ends.

`tools/voice_pack.py`:

```
voice_pack.py build OUT.rfvp --engine espeak|piper|sapi [--voice NAME]   from a speech engine
voice_pack.py build OUT.rfvp --wav DIR                                    from recordings, <id>-<name>.wav
voice_pack.py write OUT.rfvp [--port PORT]                                to the radio
voice_pack.py info PACK                                                   what a pack holds
voice_pack.py --self-test
```

The engines are programs the user installs: `espeak-ng`, Piper, or Windows' own voices through `powershell.exe`
(also from WSL). Each phrase is resampled to 8 kHz mono, trimmed of leading and trailing silence and
normalized before it is encoded.

## 6. Tests

Host: `tests/host` — the ADPCM decoder against the tool's encoder (vectors), the pack's checks (bad magic, a table
CRC that doesn't match, offsets past the length), a sentence through `vprompt_service` and the beep source into PCM
blocks, the inter-phrase gap, an absent phrase skipped, a sentence replaced while playing, PTT stopping it.
`voice_pack.py --self-test` round-trips a synthetic pack.
