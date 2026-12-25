<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Image stamp

Some facts about a radio can't be read by the radio or known by the build. One example is the model of a unit sold
under several names, when nothing on the radio records the name. The installer learns such a fact before the install
and writes it into the image it installs, in a fixed record called the stamp. The radio has no menu for a stamped
fact, and no command changes one.

## Record

One 32-byte record per image, `image_stamp_t` in `core/app/image_stamp.h`. The build leaves it blank.
A second SoC's image that runs none of the radio core has no record: the registry's `image_stamp` is false, and its
release manifest has no `stamp`.

| Offset | Size | Field |
|---|---|---|
| 0 | 12 | Magic `RFoundryStmp` (ASCII, no NUL) |
| 12 | 1 | Version, 1 |
| 13 | 3 | Reserved, 0 |
| 16 | 16 | Model: printable ASCII, NUL ended; empty when none |

The magic appears once in an image. `tools/release.py` refuses an image where it doesn't, and records the record's
offset in the manifest. The manifest's hash covers the blank image. An installer checks the hash first, then fills
the record.

A record with another version or with a model that isn't printable ASCII ending in a NUL counts as blank.

## What the radio does with it

| Place | Shows |
|---|---|
| Splash, About, the codeplug identity page | The stamped model, else the kept or found one, else `board_t.name` |
| VERSION (debug link, stub entry listener) | `model=` with the stamped, kept or found model; no key when none. The debug link adds `model_from=`: `stamp`, `kept` (the model word) or `found` |
| The `/ws` hello (with FOTA) | `model` and `model_from`, the same |

A board can find the model itself while the stamp is blank: `board_t.model_found`, asked once per start. It reads
the flash past the image, which an install from the radio's update mode leaves as it was: the update mode erases only
what it writes. The board searches with `image_stamp_find`, which takes the text one byte high, so the image never
holds it and the tail of an older, longer image can't match.

A board with `board_t.model_word` then keeps the found model there: a 16-byte flash word at the top of the flash that
no install, update or FOTA stage writes, programmed once (`board_t.model_program`), NUL padded. While the stamp is
blank, the radio reads the word before it searches, so the model stays when the flash it was found in is overwritten,
such as by a FOTA stage. The word can't go in the image: a flash word programs only once, and an install programs
every byte of the pages it writes, erased ones too. Only a chip erase clears the word. Installers carry the model into
the next image's stamp through `model=`, as for any stamped model.

`board=` stays `board_t.name` everywhere: tools identify the board by it.

## Installers

The board's registry entry names the models: each look's `model`, the board's `model` for the default look, and
`[flash.anytone] stamp`, the identity answers that settle one ([board-registry.md](../dev/board-registry.md)). An
installer takes the first that applies:

| Order | Model from |
|---|---|
| 1 | A model the user names (rfoundry and stubtool `--model`) |
| 2 | VERSION `model=` of the RadioFoundry the install replaces, which the stub entry listener answers in every build |
| 3 | The update mode's identity answer, where the registry maps it |
| 4 | The look the user chose: the web flasher's look card; rfoundry has no choice, so the board's own |

A board with `detects_model` in its registry entry has no own-look model in step 4: nothing settled leaves the stamp
blank, and the radio finds the model. A board with no look `model` is installed blank, unless the user names a model. stubtool knows no registry models: it
writes `--model`, else keeps the running radio's `model=` (with `--rfoundry-enter`) in a blank record, else writes the
image as it is.

The installer patches a copy of the image after the hash check: `MAGIC` at the manifest's offset, then the model into
bytes 16 to 31, NUL padded. Without a manifest (a local build) it searches for the magic and refuses an image where it
appears more than once. Every later check (sector compares, CRCs) runs on the patched copy. An image without the
record (a build from before it) is written as it is, with a note. An installer that has no model writes the image
blank. The radio then shows `board_t.name`.

| Installer | Code |
|---|---|
| rfoundry, every route that writes an application | `tools/rfoundry/rfoundry/stamp.py`, `cli.py` `stamp_image` |
| `stub/stubtool.py --write-app`, `tools/anytone_update.py` | The same module |
| Web flasher | `site/static/js/flasher/stamp.js` |
