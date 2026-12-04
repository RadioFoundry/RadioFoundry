# Optional external CJK font

`CONFIG_CJK_EXTERNAL` (default off) extends the existing 16x16 CJK face without replacing its built-in glyphs.
The build requires a compatible board-provided flash region and `CONFIG_CJK_GLYPHS=y`.
The board declares an optional, sector-aligned 88 KiB area (`0xFEA000` through `0xFFFFFF`, inclusive) in its
16 MiB SPI NOR map. This is a proposed allocation, tested on one supported hardware variant, not a claim about every
radio or every stock firmware's use of that area.

The built-in face has priority. For an absent glyph in U+4E00 through U+9FFF, the decoder uses the external
area only if the map supplies it, the chip and erase sizes match, and all other mapped data ends below it.
The exact 32-byte header must match the built-in pack metadata; the page directory and sorted low-byte index
locate a glyph. Each glyph consists of a 32-bit row-mode mask, dictionary or literal row data, and CRC8 over
its code point and decoded pixels. A failed read, missing glyph, invalid header or record CRC falls back to
normal missing-glyph rendering. The firmware does not verify the whole payload CRC32 at runtime; the host
pack generator and test validate the pack. The decoder never writes or erases the flash. No automatic pack
installation, update, backup migration or general flash-write permission is introduced here. Full-chip
restore or other raw flash operations can overwrite the pack; provisioning policy needs maintainer review.

The generated font asset is `tools/cjk-extension.bin` (OFL-1.1, not a device dump): 86,843 bytes of data plus
padding to 90,112 bytes. It adds 2,974 glyphs to the 803 built into this base revision. The 256-entry dictionary
and exact header are in `core/ui/cjk-row-dict.h`. Both are derived from the same Noto Sans SC variable font as
`core/ui/cjk_font_data.c` (SHA-256 `763146584cf0710223441356b4395e279021b0806c196614377a7a0174ae074a`),
with weight 400, 32-pixel supersampling and threshold 100. The font-derived data are OFL-1.1, not MIT;
see [the font license](../../LICENSES/OFL-1.1.txt). The generator and decoder code are MIT.

Regenerate into a separate directory with Pillow and fontTools installed:

```sh
python3 tools/cjk_pack.py --source . --font /path/to/NotoSansSC-VF.ttf --output /tmp/cjk-pack
```

Compare the regenerated pack and dictionary to the committed assets. Different rasterizer versions may
produce different pixels; regenerate the header and pack as a pair and run `make -C tests/host run-cjk-extension`.

The existing official Chinese firmware profile leaves satellite TLE off for app-region capacity; the added
CI configuration uses that same profile. This feature does not change existing feature defaults or remove
any feature itself. The opt-in UI task stack grows by 128 bytes; the disabled build keeps the original stack.
