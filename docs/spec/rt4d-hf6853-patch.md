# RT-4D HF6853 baseband patch

The RT-4D's DMR baseband is an HF6853 (BK7252) module that owns the DMR modem,
audio codec and speaker/microphone path. Stock DMR remains untouched; the
optional patch adds a calibration-mode symbol tap/feeder for the RadioFoundry
P25 and NXDN stacks.

## Firmware dependency (user-supplied)

The vendor image is **not shipped in this tree** and must be downloaded from
Radtel's RT-4D support package (DMR Upgrade Tool 251010). This builder targets
**V1.2.0.24 only**; do not flash this patched image onto V1.2.0.32 radios or mix
it with AT32 V3.25 (which ships with DMR V1.2.0.32). A V1.2.0.32 patch target
using `FM100B_V1.2.0.32_20260130.bin` (SHA-256 `f8f84eaf…`, package 260204)
must be rebuilt/validated separately.

| Item | Value |
|---|---|
| File | `FM100B_V1.2.0.24_20251010.bin` |
| Size | 1,527,808 bytes (`0x175000`) |
| SHA-256 | `e4b679d39c972d07123dad62b6a50830f06bb73f91a4cdafa11ee958ed5cddb4` |
| License | Vendor firmware, all rights reserved; not redistributed |

The builder in `boards/rt4d/hf6853/` de-interleaves the vendor container
(32 code bytes + 2 CRC-16/CMS tag bytes per 34-byte block), patches the logical
image, and re-interleaves it. See `boards/rt4d/hf6853/README.md` for the build
command.

## Patch layout

All offsets are compact application offsets; link addresses are +0x10000 (the
patched hooks execute at the usual +4 offset).

| Piece | Compact offset | Link address | Size | Hook / role |
|---|---:|---:|---:|---|
| RX symbol cave | `0xC8A50` | `0xD8A4C` | 900 B | Hooked at state-machine entry `0x42FB0` (original `ldrsh r3,[r8]`) |
| TX 4FSK cave | `0xCB600` | `0xDB5FC` | 320 B | Hooked at `0x4071C` (modulator scaling entry) |
| UART 0xB5 feeder | `0xCB800` | `0xDB7FC` | 544 B | Hooked at B5 dispatcher `0x24054` |

The RX cave grew for symbol-timing recovery; TX and feeder moved from the old
`0xC8D00`/`0xC8E40` slots into the large zero-padding run (`0xCB5A1..0xCC632`).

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

Options 2–6 return an extended ACK with the free FIFO byte count:

```
68 B5 00 00 CK CK 00 01 <free> 10
```

The TX cave emits 4800 sym/s at 5 samples/symbol (18 bytes per 15 ms) or
2400 sym/s at 10 samples/symbol (9 bytes per 15 ms) into the 24 kSa/s output
path.

## Build output

Expected patched flashable application image:

- `build/rt4d/hf6853/hf6853_patch.bin`, 1,527,808 bytes
- SHA-256 `d5c2cd8f43409f9b8572db7b9d35d48b5b9ab10ff70a74b0fb2f25a966489207`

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
  - The timing-recovery image (`d5c2cd8f…`) is emulator-validated and awaiting
    the next approved bench flash. The prior `099526a5…` image was also
    emulator-validated.

## Related RT-4D code

- `boards/rt4d/air_rt4d.c/.h` — P25/NXDN TX/RX provider over the patched
  HF6853 symbol stream.
- `boards/rt4d/baseband_rt4d.c/.h` — USART3 link, `5F 5F` parser and tap queue.
- `boards/rt4d/hf6853/` — cave assembly, de/re-interleave tools and builder.
- `boards/rt4d/config.mk` — P25/NXDN enabled through the HF6853 air provider.
