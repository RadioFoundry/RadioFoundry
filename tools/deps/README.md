# Optional external codec dependencies

The MIT RadioFoundry tree does **not** contain Codec 2, DVSI AMBE code, vendor
firmware, or other separately licensed codec sources/binaries. Optional mode packs
may use them only through an explicit external dependency boundary.

## Codec 2 (M17 voice, LGPL-2.1)

Fetch the pinned external source tree when building or testing M17 voice:

```sh
python3 tools/deps/fetch_codec2.py
# -> build/deps/codec2 (ignored by git); prints CODEC2_DIR=...
export CODEC2_DIR="$PWD/build/deps/codec2"
```

- Pinned upstream: `drowe67/codec2` tag `1.3.0`, tarball SHA-256 verified by the script.
- Default `make` / CI and firmware builds without `CODEC2_DIR` must still succeed; M17
  voice is reported unavailable until an external Codec 2 module is present.
- **LGPL-2.1 compliance:** keeping the source out of this repo does not remove LGPL
  obligations when distributing firmware or packs containing Codec 2. Preserve the
  license text (`LICENSES/LGPL-2.1.txt` is a reference copy) and copyright notices,
  provide corresponding Codec 2 source/source offer, document modifications, and
  preserve relinking/replacement rights (for example by shipping/build scripts and
  relocatable objects, or a separately replaceable codec module/pack). This is an
  engineering record, not legal advice.

## Other optional codecs

- **YSF AMBE+2:** prefer the HF6853 module's own vocoder tap once bench-validated; no
  DVSI code or binaries here. Any external licensed codec uses the same unpinned/pinned
  optional dependency boundary with its own license review.
- **D-STAR MBE2400:** prefer the existing in-tree ISC-attributed MBE work after audit; an
  external module can follow the same build-time dependency boundary.
