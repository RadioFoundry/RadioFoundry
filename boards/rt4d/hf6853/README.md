# HF6853 baseband patch (RT-4D P25/NXDN symbol path)

This directory builds the patched HF6853 (BK7252) baseband image used by the
RT-4D P25/NXDN symbol provider (`boards/rt4d/air_rt4d.c`). The patch is
optional: the stock image continues to run normal DMR.

## User-supplied firmware dependency

The vendor baseband image is **not included in this repository** and must be
downloaded from Radtel / the OEM update package matching the radio's HF6853
version:

| HF6853 version | Package | File | Size | SHA-256 |
|---|---|---|---|---|
| V1.2.0.24 | DMR Upgrade Tool 251010 | `FM100B_V1.2.0.24_20251010.bin` | 1,527,808 bytes | `e4b679d39c972d07123dad62b6a50830f06bb73f91a4cdafa11ee958ed5cddb4` |
| V1.2.0.32 | DMR Upgrade Tool 260204 | `FM100B_V1.2.0.32_20260130.bin` | 1,527,808 bytes | `f8f84eaf8779fad28914204d75732bb48390aec57679a91f61129420d75d7c01` |

Vendor firmware is all rights reserved and is not redistributed here.

## Build

Requirements: Python 3 and an ARM cross-assembler/linker/objcopy
(`arm-none-eabi-as`, `arm-none-eabi-ld`, `arm-none-eabi-objcopy`; override the
prefix with `CROSS_COMPILE`).

```sh
# HF6853 V1.2.0.24 (DMR Tool 251010; pairs with AT32 V3.22/carried bench base)
python3 boards/rt4d/hf6853/build_patch.py /path/to/FM100B_V1.2.0.24_20251010.bin

# HF6853 V1.2.0.32 (DMR Tool 260204; pairs with stock AT32 V3.25)
python3 boards/rt4d/hf6853/build_patch.py /path/to/FM100B_V1.2.0.32_20260130.bin
```

The builder verifies the input SHA-256, selects the matching version profile,
de-interleaves the vendor image, patches three hooks and caves, and
re-interleaves it with CRC-16/CMS block tags:

| Target | Output (1,527,808 bytes) | Expected output SHA-256 |
|---|---|---|
| V1.2.0.24 | `build/rt4d/hf6853/hf6853_patch_1.2.0.24.bin` | `13f03fc1e23bb1362389f910c9ec3d2dd23efc00e0bc729c731e8994d2879c04` |
| V1.2.0.32 | `build/rt4d/hf6853/hf6853_patch_1.2.0.32.bin` | `0d3ad09d4ebed6529165ccd41059ed5003833ee14f9cc20cc30dee53036e5745` |

The builder fails if the input or output hash differs from these tested
values. Both targets are built from the same cave sources; the v1.2.0.32
profile updates the three hook offsets, helper/RAM addresses and B5 stock-start
argument for that image layout.

## Version compatibility (important)

Match the patch target to the HF6853/DMR version on the radio, and keep the
matching stock image for recovery:

- **V1.2.0.24:** AT32 V3.22-era pairing; bench base already hardware-flashed.
- **V1.2.0.32:** ships with stock **AT32 V3.25**; V1.2.0.32 changed the default
  parameter order for commands `0x82`/`0x83`, so do not mix a V1.2.0.24 baseband
  image with a V3.25 main firmware.

Never flash a patch built for one HF6853 version onto a radio running the other
version.

## Flashing and recovery

Use the stock **Windows OEM DMR Upgrade Tool** (from the matching Radtel
package) to flash the matching `hf6853_patch_<version>.bin`. With the
diagnostic RadioFoundry AT32 build (`K1_UPDATE=y`) the clean K1 bridge (KISS
`0x0F`) lets the OEM tool flash through K1 without the stock MENU+power update
mode (relay `--kiss-dmr` or `rt4d-cps/flash_hf6853_k1.py`; see
`docs/testing/rt4d-diag-k1-update.md`). On a normal RadioFoundry AT32 build
without the bridge, restore stock AT32 first: flash stock AT32 (V3.22 for
HF6853 V1.2.0.24) -> OEM tool flashes the HF6853 patch -> reflash the
RadioFoundry AT32 build over K1. Keep the unmodified same-version vendor file
(`FM100B_V1.2.0.24_20251010.bin` or `FM100B_V1.2.0.32_20260130.bin`) as the
HF6853 recovery image. Do not interrupt the flash. Flashing is a radio-writing
operation; only flash a radio you own and can recover.

See `docs/spec/rt4d-hf6853-patch.md` for the patch layout, protocol, emulator
results and current hardware validation status. For the step-by-step UTM
Windows VM / OEM DMR Upgrade Tool procedure, relay command, VNC access and
write-ACK verification checklist, see `docs/testing/rt4d-winvm-dmr-update.md`.
