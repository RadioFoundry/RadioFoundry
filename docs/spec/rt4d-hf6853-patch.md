# RT-4D HF6853 baseband patch

The RT-4D's DMR baseband is an HF6853 (BK7252) module that owns the DMR modem,
audio codec and speaker/microphone path. Stock DMR remains untouched; the
optional patch adds a calibration-mode symbol tap/feeder for the RadioFoundry
P25 and NXDN stacks.

## Firmware dependency (user-supplied)

The vendor image is **not shipped in this tree** and must be downloaded from
Radtel's RT-4D support package matching the radio's HF6853/DMR version. The
builder supports both current targets and selects the profile from the input
SHA-256; never cross-flash a V1.2.0.24 image onto V1.2.0.32 or vice versa
(V1.2.0.32 pairs with AT32 V3.25 and changed the default `0x82`/`0x83`
parameter order).

| Version | Package | File | Size | SHA-256 |
|---|---|---|---|---|
| V1.2.0.24 | DMR Upgrade Tool 251010 | `FM100B_V1.2.0.24_20251010.bin` | 1,527,808 bytes (`0x175000`) | `e4b679d39c972d07123dad62b6a50830f06bb73f91a4cdafa11ee958ed5cddb4` |
| V1.2.0.32 | DMR Upgrade Tool 260204 | `FM100B_V1.2.0.32_20260130.bin` | 1,527,808 bytes (`0x175000`) | `f8f84eaf8779fad28914204d75732bb48390aec57679a91f61129420d75d7c01` |

Vendor firmware is all rights reserved and is not redistributed.

The builder in `boards/rt4d/hf6853/` de-interleaves the vendor container
(32 code bytes + 2 CRC-16/CMS tag bytes per 34-byte block), patches the logical
image, and re-interleaves it. See `boards/rt4d/hf6853/README.md` for the build
command and flashing order. The diagnostic RadioFoundry AT32 build
(`K1_UPDATE=y`) implements a clean K1<->HF6853 bridge (KISS `0x0F`) so the
OEM tool can flash the HF6853 patch without the stock MENU+power red-LED update
mode; see `docs/testing/rt4d-diag-k1-update.md`. Otherwise restore stock AT32
before flashing the HF6853 patch with the OEM tool, then reflash the
RadioFoundry AT32 build over K1.

## Patch layout

All offsets are compact application offsets; link addresses are +0x10000 (the
patched hooks execute at the usual +4 offset).

Same cave sources, three version profiles (sizes identical; offsets differ):

| Target | RX cave (900 B) | TX/audio cave (468 B) | UART B5 feeder (588 B) | Audio capture cave (284 B) | Hooks / RAM globals |
|---|---|---|---|---|---|
| V1.2.0.24 | `0xC8A50` (link `0xD8A4C`) | `0xCB600` (link `0xDB5FC`) | `0xCB800` (link `0xDB7FC`) | `0xCBB00` (link `0xDBBFC`) | RX hook `0x42FB0`, TX hook `0x4071C`, B5 hook `0x24054`, audio hook `0x2E4B4`; ring base `0x419858`, ring write ptr `0x41A93A`, calibration byte `0x41C06B`, B5 start arg `0x1302` |
| V1.2.0.32 | `0xC8AC0` (link `0xD8ABC`) | `0xCB620` (link `0xDB61C`) | `0xCB820` (link `0xDB81C`) | `0xCBB00` (link `0xDBBFC`) | RX hook `0x4358C`, TX hook `0x40CF8`, B5 hook `0x243B0`, audio hook `0x2E9A8`; ring base `0x418EE8`, ring write ptr `0x419FCA`, calibration byte `0x41B6FB`, B5 start arg `0x1302` |

The TX/feeder/audio-capture caves live in the large application zero-padding
run (`0xCB5A1..0xCC632` in V1.2.0.24; `0xCB607..0xCC698` in V1.2.0.32) so the
RX timing-recovery cave has room. In V1.2.0.32 the TX hook is at the final
modulator scaling loop (`0x50CF4` label) after the stock pre-processing; the
earlier V1.2.0.24-equivalent loop position differs.

### Audio capture/playback caves (Task 08 prototype)

- **Capture:** hooks the stock ADC staging loop after each packed 240-sample
  block (label `0x3E4B0`/compact `0x2E4B4` in `.24`; `0x3E9A4`/`0x2E9A8` in
  `.32`), gated on the B5 feeder magic so it does not run before the heap is
  ready. Every 240 input samples (10 ms at 24 kSa/s) it decimates 1-of-3 to 80
  samples at 8 kSa/s, G.711 μ-law encodes them, and emits
  `5F 5F 00 52 D1 08 <80 bytes> 55 AA` (88 bytes total). It runs only after
  the feeder has initialized the shared state block (B5 opt 2–7).
- **Playback:** B5 opt 7 appends μ-law bytes to the same 128-byte FIFO and
  sets `TX_SYM_STATE+0xA0`; the TX cave at its scaling loop decodes each byte
  and writes three copies per sample into the 360-sample/15 ms half-slot
  buffer (120 bytes per half-slot).
- Emulator regression tool: `boards/rt4d/mock/emulator_audio_test.py` runs both
  directions against a patched full image (`--bekensim`, `--image`, `--t0`).

### RX cave: `5F 5F` symbol stream

When `B5 opt 6` has enabled the RX stream and the module is in calibration
digital RX (`0x41c06b == 2`), the cave slices the newest complete 720-sample
block of the 24 kSa/s ring (`0x419858`, write pointer `0x41a93a`) into:

```
5F 5F 00 26 D1 06 <36 packed hard dibits> 55 AA
```

- 4800 sym/s (`mode = 0`): 144 symbols, stride 5, all 36 bytes valid.
- 2400 sym/s (`mode = 1`): 72 symbols, stride 10, first 18 bytes valid; the
  remaining 18 bytes are zeroed.
- The cave reads from the ring write pointer (newest complete block), not the
  stock DMR read pointer, so it stays aligned to the 3 × 240-sample ring-writer
  blocks.
- Symbol-timing recovery: 4800 sym/s scans all 5 half-sample phases per block
  using a squared-magnitude metric. 2400 sym/s acquires with a full 10-phase
  scan, then tracks the previous phase ±1 per block. Tracking state is packed
  in `TX_SYM_STATE+0x98`: bit 8 = acquired, bits 16..23 = previous phase; B5
  opt 6 rewrites that word and clears the tracker on enable/disable.

### TX / feeder caves: `B5` options

The feeder extends the stock `0xB5` command; options 0/1 pass through to stock
DMR symbol start/stop. New options:

| Option | Payload | Meaning |
|---|---|---|
| `0x02` | symbol bytes | Append dibits to the 128-byte feeder FIFO |
| `0x03` | up to 8 LUT bytes | Update the 4-level 4FSK LUT |
| `0x04` | — | Disable custom TX and clear indices |
| `0x05` | `[mode]` | Set TX symbol mode (0 = 4800 sym/s, nonzero = 2400 sym/s) |
| `0x06` | `[enable, mode]` | Enable/disable RX symbol stream and select RX mode (0 = 4800, nonzero = 2400) |
| `0x07` | G.711 μ-law bytes | Append 8 kSa/s voice bytes to the same FIFO and select audio playback mode |

Option 7 sets an audio flag in `TX_SYM_STATE+0xA0`; the TX cave decodes each μ-law byte to
s16 and writes it three times to the 24 kSa/s half-slot buffer (120 bytes = 15 ms =
360 samples). B5 opt 2 clears the flag (symbol mode); opt 4 clears it with the rest of
the state. This is the playback half of the emulator-proven audio bridge (the AT32
voice path integration and D1 08 audio capture parser are still being wired).

Options 2–7 return an extended ACK with the free FIFO byte count:

```
68 B5 00 00 CK CK 00 01 <free> 10
```

The TX cave emits 4800 sym/s at 5 samples/symbol (18 bytes per 15 ms) or
2400 sym/s at 10 samples/symbol (9 bytes per 15 ms) into the 24 kSa/s output
path; in option 7 audio mode it emits the μ-law-playback 360-sample half-slot
instead.

## Build output

Expected patched flashable application image:

- V1.2.0.24: `build/rt4d/hf6853/hf6853_patch_1.2.0.24.bin`, 1,527,808 bytes,
  SHA-256 `13f03fc1e23bb1362389f910c9ec3d2dd23efc00e0bc729c731e8994d2879c04`
- V1.2.0.32: `build/rt4d/hf6853/hf6853_patch_1.2.0.32.bin`, 1,527,808 bytes,
  SHA-256 `0d3ad09d4ebed6529165ccd41059ed5003833ee14f9cc20cc30dee53036e5745`

## Validation and hardware status

- **Emulator (BekenEmulator, BK7252 audio + GDMA model, upstream PR #6):**
  - Full TX loopbacks with RadioFoundry bench tools: P25 2228/2228 symbols
    (18/18 voice frames), NXDN 9600 1760/1760 (16/16), native NXDN 4800
    1184/1184 (16/16), all `disc` rc=0 with 0 FEC errors.
  - RX symbol cave emits 23 frames; the earlier symbol-92 discontinuity was
    removed by using the ring write pointer. With timing tracking, steady
    4800 sym/s frames match 136–140/144 synthetic random symbols (sum
    2896/3024) and 2400 sym/s frames match 56–72/72 unshifted (sum 1465/1512)
    and 67–72/72 with a half-symbol input shift (sum 1478/1512, previously
    1424/1512 with a 47/72 outlier). Residual errors are concentrated at the
    first few symbols of a block (filter/block-boundary warm-up and threshold
    imbalance); the tracking cave was validated in the emulator.
- **Hardware:**
  - An early combined cave image was flashed on a physical RT-4D with the stock
    Windows OEM DMR Upgrade Tool (CRC matched); the radio boots and operates
    normally as DMR on 145.500 MHz and is detected by a DM-32UV.
  - Bench 2026-12-15 (own RT-4D, stock AT32 V3.22 + HF6853 V1.2.0.24):
    flashed `hf6853_patch_1.2.0.24.bin` (`13f03fc1…`) via the UTM WinVM
    OEM DMR Upgrade Tool and stock-AT32 red-mode bridge; tool completed in
    177 s with host/chip CRC both `0x411d0233`, final write ACK `0x185000`,
    HF6853 boot banner `VERSION:01020024`, normal heartbeat. Then flashed
    RadioFoundry AT32 `build/rt4d/rfoundry_rt4d.bin` (`280a7066…`, 199,860 B)
    over K1 in green-loader mode (246/246 chunks, 31.6 s). Feature bench
    checklist (VFO auto-catch, audio caves, P25/NXDN) still pending.
  - Current builder images (`13f03fc1…` for V1.2.0.24, `0d3ad09d…` for
    V1.2.0.32) include the timing-recovery symbol cave, audio capture cave,
    and B5 opt 7 audio playback; the V1.2.0.24 image is now bench-flashed and
    the V1.2.0.32 image remains emulator-validated pending bench flash. The prior `32cc8754…`/`63b0f289…` (playback only),
    `d5c2cd8f…`/`d62b52a3…` and `099526a5…` images were also validated.
  - Bench feedback (RT-4D V3.25 + DMR 1.2.0.32, @allesand): the V1.2.0.32
    `d62b52a3…` timing/symbol image was flashed successfully through the OEM
    tool; the tool listed image CRC `0x3a655676` vs stock `0x0294A822`
    (expected difference for a patched image). The radio booted as RT-4D
    V3.25 / DMR 01.02.00.32, DMR RX on TG91 and a parrot call worked, BER
    0.2% as before.
  - Audio bridge prototype (both versions): ADC capture emits `5F 5F D1 08`
    with 80 μ-law bytes per 10 ms (1-of-3 decimation to 8 kSa/s); playback
    B5 opt 7 feeds 120 μ-law bytes to the TX cave and produces 360 DAC samples
    per 15 ms half-slot (e.g. decoded 0,924,1884 -> DAC 2850,3391,3953 =
    2850 + 0.5859375*decoded). Symbol loopback regression still 1000/1000.
    `emulator_audio_test.py`: capture 63 frames x 80 bytes (periodic 100 Hz)
    and playback 117 x 3-sample triples on both versions.
  - V1.2.0.32 emulator validation: boot/command replies work (commands are
    serviced later than V1.2.0.24; bench emulator schedule uses ~40 ms); RX
    streams 28 frames (4800: 135–140/144 steady, one 117 outlier; 2400
    shifted-half-symbol: 48–72/72 with one startup outlier); TX loopback
    1000/1000 symbols at 4800 sym/s with extended B5 ACKs; cave layout and
    helper addresses verified.

## Related RT-4D code

- `boards/rt4d/air_rt4d.c/.h` — P25/NXDN TX/RX provider over the patched
  HF6853 symbol stream.
- `boards/rt4d/baseband_rt4d.c/.h` — USART3 link, `5F 5F` parser and tap queue.
- `boards/rt4d/hf6853/` — cave assembly, de/re-interleave tools and builder.
- `boards/rt4d/config.mk` — P25/NXDN enabled through the HF6853 air provider.
