<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Writing the CJK face (DM-32UV)

Language: [中文](cjk-font-zh.md)

> For a DM-32UV that runs Chinese firmware but shows boxes where a channel or zone name has Chinese
> characters. Other radios have no face area yet, so this guide does not apply to them (see the end).

## Quick start

```bash
# 1. Build the face once; the image is reusable afterwards
python tools/cjkfont.py --font C:/Windows/Fonts/NotoSansSC-VF.ttf --weight 500 \
    --font-name "Noto Sans SC" \
    --copyright "2014-2021 Adobe (http://www.adobe.com/), with Reserved Font Name 'Source'." \
    --license LICENSES/OFL-1.1.txt --spdx OFL-1.1 \
    --gb2312-level1 --out-bin build/cjkfont.bin

# 2. Put the radio in USB network mode and turn on Settings > Connections > TFTP codeplug write

# 3. Write the image; the tool reads it back and compares
python tools/cjkfont_upload.py --host 192.168.10.2 build/cjkfont.bin
```

The run ends with `verified: the stored face is byte for byte the image`. The radio reloads the face by
itself; no reboot.

---

## 1. Why the face is written separately

| | Firmware (`rfoundry_dm32.bin`) | Face image (`cjkfont.bin`) |
|---|---|---|
| Where it lives | The MCU's internal flash (application slot) | The 0xE00000 area of the data flash |
| How it is written | An ordinary flashing tool | The radio's own TFTP server |
| Size | Limited by the application slot | About 656 KB (671,776 bytes) |

The face holds 3,755 common ideographs, which do not fit in the firmware, so it lives in the 16 MB data
flash. **Flashing the firmware does not write the face**: the two are separate steps.

The radio works without the face: menus, prompts, punctuation and the built-in name characters draw
normally. Only other characters in channel and zone names show as boxes.

---

## 2. Step one: flash firmware that carries the face

Build with three switches, all off by default:

```bash
make BOARD=dm32 CONFIG_LANG_ZH=y CONFIG_CJK_FONT_FLASH=y CONFIG_TFTP_CJKFONT=y
```

- For Chinese at first boot add `CONFIG_LANG_DEFAULT_ZH=y`; without it the radio starts in English and
  Chinese is picked in **Settings > Display > Language**.
- Flash `build/dm32/rfoundry_dm32.bin` the usual way.

> Firmware alone works: the Chinese menus are complete, and characters outside the built-in set in
> channel names are boxes.

---

## 3. Step two: build the face image

You need an open font that allows bitmap embedding (SIL OFL), such as Noto Sans SC. Microsoft YaHei,
which Windows ships, does not allow bitmap embedding; do not use it.
If `NotoSansSC-VF.ttf` is not installed, download the Noto Sans SC variable font from Google Fonts, or
use the `cjkfont.bin` from the release page and skip this step.
Building needs Python 3 and Pillow; the uploader needs no third-party package.

Windows (change the path to where the font is):

```powershell
python tools/cjkfont.py --font C:\Windows\Fonts\NotoSansSC-VF.ttf --weight 500 `
    --font-name "Noto Sans SC (Windows variable font)" `
    --copyright "2014-2021 Adobe (http://www.adobe.com/), with Reserved Font Name 'Source'." `
    --license LICENSES/OFL-1.1.txt --spdx OFL-1.1 `
    --gb2312-level1 --out-bin build/cjkfont.bin
```

Linux / macOS:

```bash
python3 tools/cjkfont.py --font /path/to/NotoSansSC-VF.ttf --weight 500 \
    --font-name "Noto Sans SC" \
    --copyright "2014-2021 Adobe (http://www.adobe.com/), with Reserved Font Name 'Source'." \
    --license LICENSES/OFL-1.1.txt --spdx OFL-1.1 \
    --gb2312-level1 --out-bin build/cjkfont.bin
```

A good run prints something like:

```
cjkfont: flash image build/cjkfont.bin: U+4E00..U+9FFF, 20992 slots (3755 with a glyph), 671776 bytes
```

`--gb2312-level1` is "all 3,755 common ideographs". If you downloaded `cjkfont.bin` from the release
page, skip this step.

Check the image without the radio:

```bash
python tools/cjkfont_upload.py --check build/cjkfont.bin
```

---

## 4. Step three: connect the radio

1. Connect the radio over USB and enter **USB network mode** (the same mode the web control and logs use).
2. Find the radio's address: usually `192.168.10.2`, or the mDNS name `rfoundry-xxxxxxx.local`.
3. On the radio, turn on **Settings > Connections > TFTP codeplug write**.
4. Close other tools that use TFTP: the radio serves one transfer at a time.

---

## 5. Step four: write the face

### Option A (recommended): `tools/cjkfont_upload.py`

Pure Python standard library, on Windows, Linux and macOS, with nothing to install:

```bash
python tools/cjkfont_upload.py --host 192.168.10.2 build/cjkfont.bin
```

It:

1. checks the image (magic, version, glyph size, slot count, CRC);
2. reads `info.txt`, prints the board and firmware version, and checks the write switch;
3. asks for confirmation and writes (an interrupted transfer loses the old face; the header is written
   last, so a half face never appears);
4. reads the face back and compares it byte for byte.

Common options:

| Option | Does |
|---|---|
| `--check` | Check the image only, without the radio |
| `--backup old.bin` | Read and save the radio's current face first |
| `--no-verify` | Skip the read back (faster) |
| `--force` | Skip the confirmation (for scripts) |
| `--blksize 554` | Bytes a block, 554 by default (the radio's maximum) |
| `--host rfoundry-1234567.local` | Use the mDNS name instead of an address |

### Option B: `curl`

```bash
curl -T build/cjkfont.bin tftp://192.168.10.2/cjkfont.bin
```

On Windows, if `curl` resolves to the PowerShell alias, use `curl.exe`.

### Option C: a `tftp` client

```bash
tftp 192.168.10.2
tftp> binary
tftp> put build/cjkfont.bin cjkfont.bin
tftp> quit
```

---

## 6. Verifying

**With the script**: the run ends with `verified: the stored face is byte for byte the image`.

**By hand**: read the face back and compare hashes.

```bash
# Linux / macOS
curl -o readback.bin tftp://192.168.10.2/cjkfont.bin
sha256sum build/cjkfont.bin readback.bin
```

```powershell
# Windows PowerShell
curl.exe -o readback.bin tftp://192.168.10.2/cjkfont.bin
Get-FileHash build/cjkfont.bin, readback.bin
```

**On screen**: pick Chinese in Settings > Display > Language and look at a channel or zone name; the
common ideographs should draw.

---

## 7. Problems

| What you see | Why and what to do |
|---|---|
| `cannot resolve ...` / no connection | Wrong address, or the radio is not in USB network mode; use the IP (for example `192.168.10.2`) if `.local` does not resolve |
| `error 2 (access denied)` | **TFTP codeplug write** is off on the radio |
| `error 0` / busy | Another transfer is running; close the web page or other tools and retry |
| The transfer stops and the screen shows boxes again | Expected: the header is written last, so an interrupted transfer leaves no face; run it again |
| The face is written but some characters are still boxes | They are outside GB2312 level 1's 3,755 characters (rare or traditional characters) |
| DMR names disappear after the face is written | The stored IDDB goes past the new 14 MB limit; upload an `iddb.bin` that fits (about 448,000 records or fewer) |
| Chinese menus but English at boot | English is the default language: pick Chinese in Settings > Display > Language, or build with `CONFIG_LANG_DEFAULT_ZH=y` |
| The upload succeeds but nothing changes | Check that the firmware was built with `CONFIG_CJK_FONT_FLASH=y` and `CONFIG_TFTP_CJKFONT=y` |

### Format (for troubleshooting)

The face image (`core/ui/cjk_font.h`):

- a 32-byte header: magic `CJK1`, the first code point (U+4E00), the slot count (20992), 32 bytes a
  glyph, the version, CRC32;
- then one slot per code point, 20992 × 32 bytes, an empty slot all zero;
- the radio indexes a glyph by code point; there is no lookup table.

---

## 8. Other radios

This guide applies only to radios whose flash map has a face area. Today only the DM-32UV's map has one
(0xE00000, 0xA5000 bytes). Which radios support Chinese is in
[feature-matrix.md](../../docs/feature-matrix.md).

A Chinese radio without a face area:
- draws menus and text normally;
- draws channel and zone names from the built-in glyphs (506 catalog characters plus a 297-character
  name table);
- shows boxes for characters outside that table;
- refuses `cjkfont.bin` (it has no area).

---

## 9. Notes

- The face area exists only in firmware built with `CONFIG_CJK_FONT_FLASH`. After flashing firmware
  without it, an IDDB of more than about 448,000 records that reaches above 14 MB overwrites the face
  area, and the face has to be written again.
- The face is data: flashing firmware normally does not erase the data flash, but a flashing tool that
  also formats the data flash leaves no face.
- Do not cut power during a transfer; run it again after an interruption.
- The image comes from an OFL font and is distributed with its license; do not rebuild it from a
  commercial font that forbids bitmap embedding.
