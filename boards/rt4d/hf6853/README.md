# HF6853 baseband patch (RT-4D P25/NXDN symbol path)

This directory builds the patched HF6853 (BK7252) baseband image used by the
RT-4D P25/NXDN symbol provider (`boards/rt4d/air_rt4d.c`). The patch is
optional: the stock image continues to run normal DMR.

## User-supplied firmware dependency

The vendor baseband image is **not included in this repository** and must be
downloaded from Radtel / the OEM update package:

| Dependency | Value |
|---|---|
| Package | Radtel RT-4D DMR Upgrade Tool package, V1.2.0.24 (251010) — e.g. `DMR Upgrade Tool 251010.zip` |
| File | `FM100B_V1.2.0.24_20251010.bin` |
| Size | 1,527,808 bytes |
| SHA-256 | `e4b679d39c972d07123dad62b6a50830f06bb73f91a4cdafa11ee958ed5cddb4` |
| Licensing | Vendor firmware; all rights reserved, not redistributed here |

## Build

Requirements: Python 3 and an ARM cross-assembler/linker/objcopy
(`arm-none-eabi-as`, `arm-none-eabi-ld`, `arm-none-eabi-objcopy`; override the
prefix with `CROSS_COMPILE`).

```sh
python3 boards/rt4d/hf6853/build_patch.py /path/to/FM100B_V1.2.0.24_20251010.bin
```

The builder verifies the dependency SHA-256, de-interleaves the vendor image,
patches three hooks and caves, and re-interleaves it with CRC-16/CMS block tags:

- Output: `build/rt4d/hf6853/hf6853_patch.bin` (1,527,808 bytes)
- Expected output SHA-256:
  `d5c2cd8f43409f9b8572db7b9d35d48b5b9ab10ff70a74b0fb2f25a966489207`
- Caves: RX 900 B at `0xC8A50` (app compact offset), TX 320 B at `0xCB600`,
  UART feeder 544 B at `0xCB800`; the TX/feeder caves moved to the large
  application zero-padding run to make room for RX timing recovery.

The builder fails if the input or output hash differs from these tested values.

## Version compatibility (important)

This builder/source targets **HF6853/DMR firmware V1.2.0.24 only**. Do not flash
the V1.2.0.24 patched image onto a radio running V1.2.0.32, and do not downgrade
the main AT32 firmware just to use it: AT32 V3.25 ships with DMR V1.2.0.32
(which changed the default parameter order for commands `0x82`/`0x83`), so
mixing V1.2.0.24 with a V3.25 main firmware is not a tested combination.
Support for V1.2.0.32 (`FM100B_V1.2.0.32_20260130.bin`, SHA-256
`f8f84eaf8779fad28914204d75732bb48390aec57679a91f61129420d75d7c01`) is a
separate patch target to be built and validated from the same cave sources.

## Flashing and recovery

Use the stock **Windows OEM DMR Upgrade Tool** (from the same Radtel package)
to flash `hf6853_patch.bin`. Keep the unmodified `FM100B_V1.2.0.24_20251010.bin`
as the recovery image. Do not interrupt the flash. Flashing is a radio-writing
operation; only flash a radio you own and can recover.

See `docs/spec/rt4d-hf6853-patch.md` for the patch layout, protocol, emulator
results and current hardware validation status.
