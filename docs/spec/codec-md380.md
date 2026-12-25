<!-- SPDX-License-Identifier: MIT -->
# MD-380: hosting the AMBE+2 codec

The merge moves the code to sector 11 (Hosting), or for a 35.14 file next to its tables in sector 10; the placed
layout is checked on a host.

Rule: the radio runs exactly the codec its own TYT firmware shipped. The user's machine extracts it from a firmware
file the user supplies. No codec bytes go in this repository or in released binaries.

## Firmware files

| version | file | size | sha256 | code window |
|---|---|---|---|---|
| **D002.032** | `MD-380-D2.32(AD).bin` (TYT "Firmware 2.32", model string "JST51") | 994816 (0xF2E00) | `e1a1a11a84d9afd2d2ceed61be8395e32a8034785abd0be0236478f7d8609f43` | 0x08050C44 |
| D35.14 | `TYT-72310-11-MD380-D35.14.bin` (MD-380) | 947712 (0xE7400) | `ff6c3d79b205391c9c2096f8e4367c514c1e1e4dac7d421ed69077e5b42eaf2f` | 0x08087A10 |
| S35.14 | `TYT-72310-11-MD390-S35.14.bin` (MD-390, GPS) | 951808 (0xE8400) | `167e79f18e78d7d31460dc577c4efd0cb881344f5ee44a4c9a30798ead0fb79d` | 0x08088AC4 |

Both 35.14 files use the MD-380 key and the single-segment container. They carry a different codec build from
D002.032's: the MD-UV380 family's, with its entry offsets ([Entry points](#entry-points-and-calling-convention), the
35.14 column), behaving bit-identically to it, and three table windows (35.14, below). Other versions (for example the
D13.20 / S13.20 family) sit at other addresses and need their own profile.

### More MD-380 family files

Stock files from TYT and its dealers whose codec is one of the two builds above. Each has its own map in
`tools/rfoundry/rfoundry/codec_maps/md380/`, found by the code window's SHA-256, and a profile in
`tools/rfoundry/rfoundry/stockfw.py` (file SHA-256, windows, placed CRC-32s) and `boards/md380/vocoder_md380.c`. The
"D2 build" files have D002.032's entry offsets and are placed like it (code at 0x080E0000, five table windows). The "UV
build" files have the 35.14 entry offsets and are placed next to their main table window. Every map was checked as the
35.14 and D002.032 maps were (the same 30 frame hash from the whole image, from the windows alone and as placed). The
D3.32 (TYT-TFT-MD380) and S14.04 (Retevis RT3) files were uploaded by users; their provenance rests on the file name and
the vendor's release date, not on a hash match with a vendor download. The tags follow the existing scheme (0x04 in the
top byte for the MD-446).

| version | file | codec build | code window | tag |
|---|---|---|---|---|
| D3.32 | `TYT-TFT-MD380-D3.32.bin` | D2 build | 0x080532CC | 0x00440332 |
| S14.04 | `RETEVIS-Vocoder-RT3-with GPS-S14.04.bin` | UV build | 0x080541F4 | 0x00531404 |
| D13.034 | `D013.034.bin` | UV build | 0x080533A0 | 0x00441334 |
| D13.14 | `TYT-Vocoder-MD380-D13.14.bin` | UV build | 0x08053014 | 0x00441314 |
| D13.20 | `TYT-Vocoder-MD380-D13.20.bin` | UV build | 0x080530A8 | 0x00441320 |
| D13.33 | `TYT-Vocoder-MD380-D13.33.bin` | UV build | 0x08053394 | 0x00441333 |
| S13.32 | `TYT-Vocoder-MD380-S13.32.bin` | UV build | 0x08054184 | 0x00531332 |
| D14.004 | `D014.004.bin` | UV build | 0x080533B4 | 0x00441404 |
| D14.07 | `TYT-Vocoder-MD380-D14.07.bin` | UV build | 0x080535D0 | 0x00441407 |
| D15.01 | `TYT-Vocoder-MD380-D15.01.bin` | UV build | 0x08053908 | 0x00441501 |
| D15.05 | `TYT-Vocoder-MD380-D15.05.bin` | UV build | 0x08052C4C | 0x00441505 |
| D2.24 (upgrade pack) | `Upgraded software for newest version.bin` | D2 build | 0x08051FE8 | 0x00440224 |
| D2.25 | `MD-380-D2.25.bin` | D2 build | 0x08050A4C | 0x00440225 |
| D2.26 | `MD-380-D2.26.bin` | D2 build | 0x080509E0 | 0x00440226 |
| D2.27 | `MD-380-D2.27.bin` | D2 build | 0x080509E0 | 0x00440227 |
| D2.30 | `MD-380-D2.30.bin` | D2 build | 0x08050C1C | 0x00440230 |
| D2.34 | `MD-380-D2.34.bin` | D2 build | 0x08050D74 | 0x00440234 |
| D3.008 | `D003.008.bin` | D2 build | 0x08052D30 | 0x00440308 |
| D3.20 | `TYT-TFT-MD380-D3.20.bin` | D2 build | 0x08053044 | 0x00440320 |
| S13.12 | `TYT-Vocoder-MD390-S13.12.bin` | UV build | 0x08053CB0 | 0x00531312 |
| S13.20 | `TYT-Vocoder-MD390-S13.20.bin` | UV build | 0x08053EE8 | 0x00531320 |
| S14.07 | `TYT-Vocoder-MD390-S14.07.bin` | UV build | 0x08054238 | 0x00531407 |
| S15.04 | `TYT-Vocoder-MD390-S15.04.bin` | UV build | 0x08053C54 | 0x00531504 |
| S3.012 | `TYT-GPS-MD390-MD380-S003.012.bin` | D2 build | 0x08053C4C | 0x00530312 |
| D13.20 | `TYT-Vocoder-MD446-D13.20.bin` | UV build | 0x080530C4 | 0x04441320 |
| D3.20 | `TYT-TFT-MD446-D3.20.bin` | D2 build | 0x08053060 | 0x04440320 |

The third table window of D15.01, D15.05 and S15.04 is 0x87C bytes; the other UV builds have 0x868. D15.01's codec was run from the whole image,
from the windows alone and as placed, with the same 30 frame hash.

## Container and encryption

The file is a TYT "OutSecurityBin" container in its single-segment form ([hardware-md380.md](hardware-md380.md) 14.1):
segment count word 0xFFFFFFFF at 0x7C, one segment (0x0800C000, 0xF2C00) at 0x80, the payload at 0x100, then 0x100
trailing bytes. The payload is XORed with the MD-380's 1024-byte bootloader key:

```
plain[i] = file[0x100 + i] ^ key[i % 1024]
```

So for an application address A, file offset = A - 0x0800C000 + 0x100 and the key index = (A - 0x0800C000) % 1024.
The decrypted image has SP 0x2001DC10 and reset vector 0x080FA969.

### Key recovery

The key (SHA-256 `5254139c6b596d9413d106e6b7c0685ec245d69555cb28df98f061d6b879c4cd`, first bytes 2E DF 40 B5) was
derived from the firmware file alone, checked by that hash. The plain column vote (most common cipher byte per key
column) is wrong in 352 of the 1024 columns: the image is far less zero-dominated than the DM-1701's (0x00 is only
12 % of the plain bytes). In every column the true key byte is among the 8 most common cipher bytes, though.

What converges is a byte-pair refinement trained on the file itself: plain firmware byte pairs (Thumb-2 halfwords,
little-endian addresses) are strongly skewed, with even and odd offsets distinct. Learn a pair model from the 40 % of
columns with the clearest vote, re-pick every other column among its 8 vote candidates, then repeat with the model
learned from the whole image until nothing changes. Two rounds give the exact key. `rfoundry/stockfw.derive_key` does
this when the plain vote fails (about 5 s in Python), so neither rfoundry nor `tools/codec_extract.py` needs a key file
for the MD-380. The key file is never stored in the repository.

## Codec in the D002.032 file

| window | flash | length | file offset | key phase | sha256 (decrypted) | CRC-32 |
|---|---|---|---|---|---|---|
| code | 0x08050C44..0x080614C8 | 0x10884 | 0x44D44 | 0x044 | `00d9565dc459c47119690e47c35daf9ae1a89c13bb3513d966390e0835b0c0ad` | 0x32F0A7C1 |
| tables | 0x0808FC64..0x0809AC5C | 0xAFF8 | 0x83D64 | 0x064 | `9c7b66b08a6d397565c70551df9097870757f8de719b8d31525eba72e1db4840` | 0x91E708C1 |
| small table 1 | 0x080D0FC8..0x080D0FEC | 0x24 | 0xC50C8 | 0x3C8 | `d69f60c456d316fd4506d66f706a093a172792e97f21a7d4eb69b94cbf91a1d2` | 0x7AAFE1D3 |
| small table 2 | 0x080F9698..0x080F96B0 | 0x18 | 0xED798 | 0x298 | `6679872ccda55797e8d51692e9a59bcc0ac2c87eaff31736302976be446a6375` | 0x33E82E70 |
| small table 3 | 0x080F9E74..0x080F9E88 | 0x14 | 0xEDF74 | 0x274 | `0af022f016edcb28a3b29d60abdf42846456f22b8b4579a14b2069c7f6f31017` | 0xFFF0E930 |
| small table 4 | 0x080FD490..0x080FD4B0 | 0x20 | 0xF1590 | 0x090 | `b6bc2f43d9a7779d7a8ac938db131b049f72620bc6d288db19bd9ecc15a8c812` | 0xDA18C5EF |

First word of the code window: 0x4FF0E92D (`push.w {r4-r11, lr}`), as on the DM-1701.

What the windows hold:

* **Code window.** The codec library from 0x08050C44, and at its end the compiler's 64-bit shift helpers
  (0x08061480..0x080614C6) that the codec calls. 0x08051C28..0x08053538 inside it is non-codec code (calls out, a CRC routine); the codec never executes it, and it is carried only to keep the window contiguous.
* **Table window.** The codec's constant tables, plus two short codec code islands placed among them by the linker,
  as on the DM-1701 (whose table window holds a codec function at 0x080D5A80): 0x08092954..0x080932EE (reached through
  a code pointer at 0x08055034 that holds 0x08092A4D, and calling back into the code window with BL) and
  0x080963C4..0x0809647C (a Golay (23,12) encoder and decoder). The rest between the tables is other data and code
  (for example a flash sector address table at 0x08095B70); the codec doesn't read it. The window ends with the last
  table (0x0809AC34, 40 bytes).
* **Small tables.** Constants the compiler merged into other read-only data: 0x080D0FCA (6 halfwords), 0x080D0FD8 and
  0x080D0FE4 (FEC decode); 0x080F9698 (12 halfwords, encode ECC); 0x080F9E74 (10 halfwords); 0x080FD490..0x080FD4AB
  (8 + 8 + 8 + 4 bytes). Each window is cut to whole tables (the DM-1701 image holds the same bytes inside its single
  table window). The codec faults without each of them.

## Entry points and calling convention

All AAPCS, Thumb, arguments beyond four on the stack in order, results in r0. Same library as the DM-1701's: the
prologues, argument lists and stack argument offsets match; only the addresses differ.

| call | address | offset from 0x08050C44 | DM-1701 offset | 35.14 offset | arguments |
|---|---|---|---|---|---|
| encode | 0x08050D90 | +0x14C | +0x130 | +0x130 | (bits out, 0, PCM in, 80, stack: flags, half, 0x2000, E) |
| encoder set | 0x08050E24 | +0x1E0 | +0x1C0 | +0x1C0 | (E, 128, -20) |
| encoder init | 0x08050ED8 | +0x294 | +0x284 | +0x284 | (E, 1, 1) |
| FEC init | 0x08051140 | +0x4FC | +0x4CC | +0x4CC | (F, 1) |
| encode ECC | 0x08051158 | +0x514 | +0x4E8 | +0x4E8 | (bit buffer, same buffer, 0, F_enc): 49 bits in, 72 air bits out |
| decode | 0x08051248 | +0x604 | +0x5D8 | +0x5D8 | (PCM out, 80, bits in, 0, stack: flags, half, D) |
| decoder set | 0x080512F0 | +0x6AC | +0x688 | +0x688 | (D, 128, -20) |
| decoder init | 0x08051334 | +0x6F0 | +0x6D0 | +0x6D0 | (D, 1) |
| encoder parameters | 0x08051498 | +0x854 | +0x848 | +0x848 | (E, -22, 20, -10, stack: -40, 0x4000, 3276, 3276, 1310, 10, 20) |
| FEC decode | 0x0805170C | +0xAC8 | +0xB54 | +0xB78 | (49 bits out, 0, 72 bits in, 1, stack: flags, F_dec): returns 0 good, 4 C0 uncorrectable |

Bits are one per halfword in all buffers, the frame is two calls of 80 samples (half 0, then half 1). Flags: encode
see [Encode flags](#encode-flags); decode 0 for a good frame, 4 (repeat the previous frame) or 8. These are the
DM-1701's semantics ([codec-dm1701.md](codec-dm1701.md), "Per-frame calls").

### Encode flags

The encode call's flags word (stack argument 0) is a set of feature bits, not a "first frame" marker. Measured on
the DM-1801 Pro build and checked bit for bit against this MD-380 build; the DM-32UV runs the same build as the
DM-1801 Pro.

| Bit | Effect |
|---|---|
| 0x0040 | Noise suppression. Noise alone: 2130 -> 486 RMS. Between words in noisy speech: 1611 -> 522. It also lowers steady tones |
| 0x0100 | Turns the input DC-removal filter off. Never set |
| 0x0800 | Noise gate. Acts only while E[0x138A] is not 0 |
| 0x1000 | Tone detection: a steady tone or tone pair is sent as an AMBE tone frame and is decoded at the right frequency. No effect on speech |
| 0x2000 | Input AGC: quiet speech about 4x louder, loud speech reduced. Its parameters are E+0x16A2..0x16B6, left at their values after init. The defaults have not been tested on air |
| 0x4000 | Test mode: one fixed frame whatever the input |
| others | No measurable effect |

Radios use one of two patterns, each a constant value on every call of a transmission: 0x800, or 0x1840
(0x1000 | 0x800 | 0x40). A word that changes from call to call is not one of them. A host that passes 0x1840 on
the first call and 0x800 afterwards gets the 0x800 behavior: over 234 frames the output equals 0x800 on every call.

What RadioFoundry passes (`drivers/vocoder/ambe2_flags.h`, used by the MD-380 and DM-1701 hosts and by
`platform/hrc7000/vocoder.c` for the DM-1801 Pro and DM-32UV): one word on every call, 0x800 plus 0x40 for
`VOCODER_OPT_NOISE_REDUCTION`, 0x1000 for `VOCODER_OPT_TONE_FRAMES` and 0x2000 for `VOCODER_OPT_AGC`. Noise
reduction and tone frames are on by default and AGC is off, which gives 0x1840 (0x3840 with Mic AGC on). 0x100 and
0x4000 are never set ([dmr-voice.md](dmr-voice.md) 6).

Cross-check with the 0x2000 bit: with the same values in the AGC parameter block, all 43 tested flag words give the
same output on the two builds. The difference seen earlier with 0x2000 set came from different values in that
block (state), not from different code.

### Init

The encoder block E has its FEC state at E+0x16E4 and the decoder block D has its FEC state at D+0x7F8: the same offsets as the DM-1701's. Store the
constants (0x1840, 0x2000, -22, 20, -10, -40, 0x4000, 3276, 3276, 1310, 10, 20, 128, -20) and then calls
encoder init (E, 1, 1), FEC init (E+0x16E4, 1), decoder init (D, 1), FEC init (D+0x7F8, 1), encoder parameters,
encoder set (E, 128, -20), decoder set (D, 128, -20), and one decode of an all-zero frame with flags 8. RadioFoundry runs the same
sequence on its own blocks.

### State sizes (measured)

| block | size | notes |
|---|---|---|
| decoder state D | 0x7EC bytes | 0x7E8 faults (decoder init) |
| encoder state E | 0x16E0 bytes | 0x16DC faults (encoder init) |
| FEC state | 0x44 bytes each | 0x40 faults; only for the codec's own FEC routines |
| stack | 4046 bytes peak from the entry | 4234 through RadioFoundry's call veneer and vocoder; allow 4.5 KB plus the caller |

The blocks are passed by pointer and can live anywhere. No fixed RAM address is touched: with only the windows, the
state blocks, the buffers and a stack mapped, init and 300 frames of encode, ECC, FEC decode (with 0 to 4 injected bit
errors per frame, random frames, flags 8) and decode ran without a fault. The executed code contains no FPU
instruction.

## Position dependence

* Calls inside the codec are PC-relative, but they cross between the code window and the code islands in the table
  window (BL from 0x08092E18 and others to 0x08056xxx), and the encoder reaches 0x08092A4C through an absolute code
  pointer. The code also reaches its tables through 49 distinct absolute literals at 70 sites, into the table window
  and all four small windows.
* The literals and the code pointer point into the table windows, so they stay valid while the tables stay at their
  original addresses. Moving the code alone needs two kinds of rewrite: the two movw/movt pairs in the code that point
  into the code, and the 12 calls (BL) from the islands back into the code. The codec map
  (`tools/rfoundry/rfoundry/codec_maps/md380/md380-d2032.json`) lists both, and the merge applies them
  ([codec-placement.md](codec-placement.md), "STM32 radios").

## Hosting

Run in place from flash, no copy. The merge moves every window as one block into sector 11: the code, then the main
table window, then the small ones, each at its original address modulo 16, and rewrites every address between them
([codec-placement.md](codec-placement.md), "STM32 radios"). D002.032's map lists 2 self references, 71 table
references, 3 island pointers, 3 island references and 12 island calls into the code.

| window | placed at | length | CRC-32 as placed |
|---|---|---|---|
| code | 0x080E0004 (sector 11) | 0x10884 | 0xBAA2C858 (references to itself and the tables rewritten) |
| tables | 0x080F0894 | 0xAFF8 | 0x04DF1EE4 (island pointers and the 12 island calls rewritten) |
| small tables 1-4 | 0x080FB898, 0x080FB8C8, 0x080FB8E4, 0x080FB900 | as above | unchanged (0x7AAFE1D3, 0x33E82E70, 0xFFF0E930, 0xDA18C5EF) |
| descriptor | 0x080FFF80 (end of sector 11) | 128 | its own (`platform/cortexm/codec_desc.h`), tag 0x2032 |

The placed CRCs follow from the earlier layout's and the map (`codecmap.relocate_crcs`); no placed SHA-256 is listed,
so a copy read from a radio is checked by taking it back to the original windows and their SHA-256s.

* **Flash map.** The application gets sectors 3-10, 0x0800C000..0x080DFFFF, 848 KB in one piece, and
  `boards/md380/memory.ld` asserts that the image ends before 0x080E0000. The codec uses sector 11 only. Every
  supported build fits: D002.032 leaves 18,016 bytes free below the descriptor, the 35.14 builds the least (S35.14
  9,614 bytes).
* **Earlier layout.** Releases before this one kept the code at 0x080E0000 and the table windows at their original
  addresses (sectors 8, 10 and 11; the 35.14 builds' main window in sectors 9 and 10) and reported
  `md380-d2032-s11`. The flashing tools read such a codec back and move it on the first install of this layout
  ([codec-placement.md](codec-placement.md), "Moving to a new layout"); its profiles are the `former` entries in
  `stockfw.py`.
* **Updates.** No codec byte shares a sector with the application, so an update writes sectors 3-10 only and keeps the
  codec (`boards/md380/board.toml`: `keep_codec = true`; the STM32 stub `stub/f4stub.py` owns sectors 3-10). The codec
  is merged on a first install from the manufacturer's firmware, or when it can't be kept or checked. It comes from the firmware file, or from
  the copy the flashing tools keep: rfoundry and the web flasher read the codec from a radio running RadioFoundry over the
  debug link (READ_MEM), in the original, the placed or the earlier placed layout, check it against the profile and
  save it on the computer (rfoundry's config directory, the browser's IndexedDB; `rfoundry/codecsave.py`,
  `site/static/js/flasher/codecsave.js`).
* **Boot check, D002.032 (`platform/cortexm/hrc/vocoder.c`, the profiles in `boards/md380/vocoder_md380.c`).** Once,
  before the first call: the descriptor (its own CRC, tag 0x2032, the code and every table window at the addresses
  and with the CRCs above), then the signature word 0x4FF0E92D at 0x080E0004, then the CRC-32 of every window (about
  112 KB). Otherwise the vocoder reports no codec and the radio is FM only. Entry points are offsets from the code
  start (encode +0x14C, decode +0x604, the rest in `vocoder_md380.c`), the same offsets as in the original layout. The
  35.14 builds' tags, code addresses and entry offsets are in [35.14](#3514).
* **Profile id.** `md380-d2032-s11v2` (debug link VERSION `codec=`), for a codec from any supported file: the
  descriptor's tag tells the builds apart. A release with the earlier layout reports `md380-d2032-s11`, and the tools
  move its codec. A build from before the first move reports `md380-d2032`, so the tools know the codec isn't where
  either layout keeps it and ask for the firmware file.
* **Older releases.** The id is the same for every build, but a release only accepts the tags it was built with.
  Releases before the one that added the 35.14 maps accept D002.032's tag only. A radio whose codec came from a 35.14
  file and is flashed with such a release, keeping the codec, finds no codec and is FM only. Going back to it needs the
  codec merged again from D002.032's file.
* **Calls.** Through the generic veneer `platform/cortexm/hrc/codec_call.c`, as on the DM-1701, with the init sequence and
  per-frame calls above. One CCM block holds the encoder's state or the decoder's, never both
  ([codec-placement.md](codec-placement.md), "STM32 radios").

### 35.14

The same rule: the code at the start of sector 11, the main table window after it, the two small windows after that
(`stockfw.py` PROFILES, `boards/md380/vocoder_md380.c`):

| build | tag | code (address, length, CRC-32) | tables (address, length, CRC-32) | small tables (address, length, CRC-32) |
|---|---|---|---|---|
| D35.14 | 0x00443514 | 0x080E0000, 0x10366, 0x632E7F32 | 0x080F0368, 0xCD68, 0x3F7F60A1 | 0x080FD0D8, 0x87C, 0xA5F0D272; 0x080FD954, 0xE, 0xEFDB66A5 |
| S35.14 | 0x00533514 | 0x080E0004, 0x10372, 0x446271B6 | 0x080F0378, 0xCDE8, 0x2DCB2F57 | 0x080FD168, 0x87C, 0xA2B85A33; 0x080FD9E4, 0xE, 0xEFDB66A5 |

* The earlier layout kept the main table window at its original address in sectors 9 and 10 and the code right after
  it; the flashing tools move it as for D002.032.
* Code and tables in the earlier layout were checked on a host over a 300 frame stress run: the same hash as
  D002.032's and the DM-1701's codec, from the whole image, from the windows only and from the placed layout. The
  current layout has not had that run (Open items).

## Extraction recipe (D002.032)

1. Check the file's SHA-256 (`e1a1a11a...`), its size 0xF2E00, and the single-segment table (0x0800C000, 0xF2C00).
2. Get the key: a key file checked by SHA-256 (`5254139c...`), or derive it from the file (above).
3. Decrypt each of the six windows: file offset = A - 0x0800C000 + 0x100, key index (A - 0x0800C000) % 1024. Check
   each window's SHA-256 and the code's first word 0x4FF0E92D.
4. Write the code at 0x080E0004, the main table window at 0x080F0894 and the four small ones after it (Hosting),
   with every reference between the windows rewritten (self references, table references, island pointers and
   references, the 12 island calls), and the descriptor at 0x080FFF80. Check the placed CRC-32s (Hosting). 0xFF fills the rest after the application image. The codec map
   drives the rewrites. The merge happens on the user's machine (`make` with the firmware file in `codecs/`,
   `tools/codec_extract.py`, rfoundry or the web flasher), never in a release.

## Verification on a host

The windows were run on the host with only the six windows, the state blocks, the I/O buffers and a stack mapped, so any
other access faults.

* For a 1 kHz tone (30 frames) and a 300 frame stress run (noise, silence, full scale sweeps, injected bit errors,
  random frames, flags 8), the MD-380 codec's air bits and decoded PCM are bit-identical to the DM-1701 codec's. Their
  FEC decode results agree (0 and 4).
* RadioFoundry's own `boards/md380/vocoder_md380.c` and `platform/cortexm/hrc/codec_call.c`, compiled with the firmware
  flags, were run against the windows of the merged image that `make BOARD=md380` writes, with a deliberately
  misaligned caller stack. `present()` passes, and the encoded bits and decoded PCM over 30 frames are bit-identical
  to calling the codec directly.
* The codec in the earlier layout (code at 0x080E0000, rewrites applied), run with only its placed windows mapped,
  gives the same air bits and PCM as the original layout over 60 frames, plain and stressed, with the same FEC results
  and a stack peak of 4046 bytes. The current layout (every window moved) has not had that run yet.

## Only a radio can check

* Audio: TX and RX voice quality and levels through the MD-380's own audio path (the I2S format, gain staging).
* Timing: encode and decode within 20 ms at the MD-380's clock, and the audio task's stack (5 KB) under the codec's
  4.2 KB plus the audio callback.
* That D002.032's bootloader accepts an image that writes sectors 3-11 in one session, and that nothing else in flash
  (for example the bootloader's own checks) cares about sectors 8-10.
* Voice TX and RX with every window moved, an update in keep mode that leaves the codec working, and the move from the
  earlier layout through the bootloader route, the loader route and the web flasher, including one stopped halfway and
  run again.
* Calls against the HR_C5000 path with real frames, including the FEC decode results on air.

## Open items

* On-air check of the encode flags (0x800 against 0x1840): speech in a quiet room and with background noise, a
  1 kHz tone and a DTMF key into the mic, received on a second radio or the SDR bench. AGC (0x3840): a quiet and a
  loud talker, levels and pumping between words; whether the parameter block's values after init are usable.

* Other firmware versions (D13.20 and similar) need their own profile; D002.032, D35.14, S35.14 and the files in [More MD-380 family files](#more-md-380-family-files) are supported.
* On a radio: voice through a 35.14 codec as placed (untested on the radio).
* A host run of the current layout (every window moved, `table_refs` rewritten) against the original layout, as for
  the earlier one: the map's table references have not been exercised by a table move on this codec before.
