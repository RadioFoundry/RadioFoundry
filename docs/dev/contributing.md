<!-- SPDX-License-Identifier: MIT -->

# Contributing

Issues and pull requests are welcome. Read this page and [docs/CLEANROOM.md](../CLEANROOM.md) first. New issues use
the forms in `.github/ISSUE_TEMPLATE/` (bug, feature, new radio), and pull requests open with the checklist in
`.github/PULL_REQUEST_TEMPLATE.md`. To use RadioFoundry in another project instead, read
[FORKING.md](../../FORKING.md).

## Branches and pull requests

All changes reach `main` through a pull request. Nobody pushes to `main` directly. Every pull request goes from a
feature branch into `main`. The release branches (`release/vYY.M`) take only fixes that are already on `main`, which a
maintainer brings over ([Backports](release.md#backports)).

### Repository members

1. Update `main`: `git switch main && git pull`.
2. Make a branch named as below: `git switch -c feat/aprs-path-menu`.
3. Commit, then push the branch to this repository: `git push -u origin feat/aprs-path-menu`.
4. Open the pull request into `main` (`gh pr create --base main`).
5. When it is merged, delete the branch.

### Everyone else

1. Fork the repository on GitHub.
2. In your fork, branch from an up to date `main` with the same naming rules.
3. Push the branch to your fork and open the pull request against `main` of this repository.
4. Keep the branch current by merging or rebasing on this repository's `main` (add it as the `upstream` remote).

### Branch names

`<type>/<area>-<short-description>`: lower case, words joined by hyphens, under about 40 characters, no personal
names or dates.

| Type | For | Example |
|---|---|---|
| `feat` | new behavior | `feat/aprs-path-menu` |
| `fix` | a bug fix; add the issue number when there is one | `fix/123-dmr-late-entry` |
| `radio` | a new radio, or bring-up of a radio that builds | `radio/<id>-bringup` |
| `test` | tests only (host or HIL) | `test/sfr-dedup-cases` |
| `docs` | documentation only | `docs/contributing-branches` |
| `refactor` | no change in behavior | `refactor/ui-svc-storage` |
| `tools` | host tools, CPS, scripts | `tools/rfoundry-retry` |
| `ci` | the CI workflows and `tools/ci.sh` | `ci/nightly-matrix` |

The area is the subsystem, matching the commit subjects: `aprs`, `dmr`, `fm`, `sfr`, `ui`, `hotspot`, `net`, `cps`,
a board id for one radio's code, and so on.

### Pull request titles

Pull requests are squash merged, so the title becomes the commit subject on `main`. Write it like a commit
subject: `<Area>: <what changed>`, in the present tense, no trailing period.

- `APRS: a Path row on the APRS page`
- `<Model>: FM receive audio for the AFSK demodulator` (one radio's change, under its board.toml model)
- `Fix: SFR repeats a late-entry call's first voice burst`

### What a pull request must have

- **Unit test coverage.** Every pull request that changes code includes host tests in `tests/host/` that exercise
  the change: new behavior gets new tests, a bug fix gets the test that fails without it. The pull request names
  the tests. A change the host tests can't reach (a register write, a board's wiring) says so, covers the logic
  around it with a host test, and adds a HIL test when one can be scripted. Pull requests that change only
  documentation are the only exception.
- **Size impact.** CI builds every radio and adds a size report to each firmware job's summary ([ci.md](ci.md)). Compare
  the report in your pull request's CI run with the one in `main`'s latest run before asking for review. The report has
  the flash (`Image bytes`). For the RAM, compare the link's `Memory region` lines, which are in the build logs of both
  runs (the `firmware-arm` and `firmware-csky` artifacts). When a radio's default build grows by more than 1 KB of flash
  or 256 bytes of RAM, the description says why and where the bytes go, and names the `CONFIG_` switch that removes them
  (rule 5 in `AGENTS.md`). Keep both as small as the change allows; RAM is the tighter limit on most radios. Don't use
  `size` on the `.elf`: on the HR_C7000 radios it leaves out `.ramfunc` and `.ram_lo` and counts `.modem_bss`, a separate
  region, so its RAM figure is several KB off. Pull requests that change no firmware have nothing to compare.
- `JOBS=8 tools/ci.sh` ending with "all checks passed".
- One topic. Split unrelated changes into separate pull requests.
- The filled-in template (`.github/PULL_REQUEST_TEMPLATE.md`).

## License of contributions

RadioFoundry has no contributor license agreement, and you keep the copyright in what you write. By submitting a
contribution (a pull request, a patch, or text or code that ends up in the tree), you:

- license it irrevocably under the project's MIT license ([LICENSE](../../LICENSE)), the same terms everyone
  receives it under;
- confirm that you wrote it, or otherwise have the right to submit it under that license (with your employer's
  permission, if your employer owns your work), and that it meets the clean-room rules below;
- agree that it is credited to "The RadioFoundry Authors". Your name is in the git history at once and in
  [CONTRIBUTORS](../../CONTRIBUTORS) from the next release. [AUTHORS](../../AUTHORS) lists the maintainers only.
  To change how your name appears, add a line to `.mailmap`.

Your copyright covers the code you wrote. It doesn't extend to the rest of the project, to other contributors' work
or to the RadioFoundry name. The maintainers decide what is merged and released.

## Clean room

RadioFoundry is MIT licensed and must stay free of code it may not use. The rules are in [docs/CLEANROOM.md](../CLEANROOM.md).
The short version:

- Write code from the prose specs in `docs/spec/`, datasheets, public standards (ETSI TS 102 361, the MMDVM protocol)
  and permissively licensed libraries. Never from another radio firmware's source.
- Don't open, copy or paraphrase GPL or non-commercial firmware, vendor SDKs or disassembly while writing code
  for this repository. If you have read them, write specs (facts, not code) and let someone else implement.
- Never add the AMBE codec, a stock firmware image, a bootloader key or a memory dump to the repository.
<!-- REUSE-IgnoreStart: an example header, not this file's -->
- Every file carries an SPDX header (`SPDX-License-Identifier: MIT` and the copyright line, in the style of its
  neighbors). `reuse lint` must pass ([CI](ci.md)): a file that can't hold a comment (data, an image) gets an entry
  in `REUSE.toml`.
<!-- REUSE-IgnoreEnd -->
- Test vectors come from standards or from your own captures.

The checks, all in `tools/ci.sh`: `tools/license_grep.sh` (markers of foreign code), `reuse lint` (when installed),
and before a release a similarity scan against the reference trees (only when `RFOUNDRY_SIMILARITY_REFS` is set; run by
the project lead, never in public CI).

## Code

- `core/` stays radio independent. Radio differences go through `board_t` and the `hal_*` interfaces
  ([Architecture](architecture.md)).
- Anything that costs flash goes behind a `CONFIG_` switch ([Building](building.md)).
- RAM is scarce. Write a feature to use as little as it can: size buffers, tables and task stacks to what the feature
  needs, keep fixed data `const`, and reuse a buffer that is already there before adding one. When you review a
  change, look at what it adds in static data, stack and heap, and point out where it could be less. Don't give up
  speed or usability to save a few bytes: a buffer or cache that makes the radio faster or easier to use is worth its
  RAM.
- Flash is small. Keep what a feature adds to the image small, with its switch on: use a shared helper or table
  before adding one, and keep tables, bitmaps and text to what the feature needs. The same goes for what it stores: a
  settings field or a stored record takes the fewest bytes that hold it. When you review a change, look at the image
  sizes `tools/ci.sh` reports and at what the change stores, and point out where it could be less. Don't give up speed
  or usability to save a few bytes.
- Flash wears out. A sector survives a limited number of erases. Write only when a value changed, never on a timer or
  once per received frame: keep it in RAM and save it when it settles. Settings go through `settings_save`, which is
  debounced, and other writes are storage jobs ([settings-store.md](../spec/settings-store.md) 3.0). When you review a
  change, ask how often each new write can happen at worst, and point out where writes could be fewer or batched.
  Don't lose what the user changed to save an erase: a setting the user set is saved.
- A fact about a radio that the build doesn't need goes in its `board.toml`, once ([The board registry](board-registry.md)).
  Tools, tests and docs read the boards from the registry; none keeps a list of radios.
- C11 (gnu11) with `-Wall -Wextra -Wshadow -Wdouble-promotion`. Zero warnings in every configuration.
- Follow the style of the file you edit. Comments say why, not what.
- Keep RTOS calls and blocking waits out of the UI's behavior code and the protocol engines, so the host tests can run them.
- Read the gotchas page for the subsystem you change ([the index](../spec/gotchas.md) lists them).
- One way to do a thing. When the firmware already has a service for a job, use it or extend it: the web control
  WebSocket (`/ws`) and the HTTP API for controlling the radio from a computer, `position_*` for the radio's location,
  the settings store for settings, `dl_text_t` and `sbuf_t` for building text. Don't add a second transport, store,
  file format or parser for the same job. Before a new transport, API, mode or file format, open an issue and agree on
  the design. [Architecture](architecture.md) shows where each service lives.

## Tests

- Host tests ([What a pull request must have](#what-a-pull-request-must-have)): new behavior gets one, a bug fix gets the test that would have caught it.
- A UI change updates the gallery (`make -C tests/host ui-gallery`) and commits the PNGs it meant to change.
- A parser of outside input gets a fuzz loop (`tests/host/fuzz.h`); run it under `SANITIZE=1` ([Testing](testing.md)).
- A change that touches hardware gets a HIL test when it can be scripted ([Testing](testing.md)).
- A HIL test skips with `rfoundry_hil.skip(kind, reason)`, never `pytest.skip`. The kind says why (`not_built`, `no_hw`,
  `state`, `opt_in`, `bench`, `other_board`; [tests/hil/README.md](../../tests/hil/README.md#skip-kinds)), and
  `tools/check_hil_skips.py` fails on a skip without one.

### The feature checklist

`tests/hil/features.toml` has one entry per feature, no radio columns and no test lists: each HIL test names its
feature with `@pytest.mark.feature("<id>")` ([tests/hil/README.md](../../tests/hil/README.md#bring-up-mode)).
`tools/bringup.py check` (in `tools/ci.sh`) fails when an entry is missing or a test marks a feature that has none.

| Change | What to do |
|---|---|
| A new switch or feature | Add a `[feature.<id>]` table: `switch`, `spec`, and `source` when the Makefile's files for the switch aren't the right ones. A feature may have no tests yet; `tools/bringup.py status` then shows "built, not yet recorded" |
| A new HIL test | Mark it `@pytest.mark.feature("<id>")`, with `optional=True` when it shouldn't gate, `owner="..."` when it asks a person for something, and `gate=True` on the one test that checks the radio offers a feature that needs hardware glue (its capability gate). Its needs come from its markers and fixtures. A required test not written yet goes in the feature's `planned_tests` |
| A radio lacks a feature | Add the switch to the board's `BOARD_UNSUPPORTED` in `config.mk`, one a line with the reason: `BOARD_UNSUPPORTED += AM_RX  # no air band receiver` (state `n/a`), only when the hardware can't. When the hardware could but the code isn't written for the radio yet: `CONFIG_X ?= n` and `BOARD_NOT_WRITTEN += X  # <what is missing>` (state `not written`). Built but known not to work yet: `board.toml` `[features] <id> = { state = "unsupported", reason = "..." }`. [The rule](../build-config.md#unsupported-not-written-unconfirmed) |
| A new radio | Nothing here: its states resolve from its build data |

To record a bring-up run, the owner (or someone at the bench) runs `tools/bringup.py list --radio <id>` for the
checklist and owner actions, then `tools/bringup.py run --radio <id> -- <HIL options>` with the radio on the debug
link. The run takes the radio lock, counts unexcused skips as failures and writes a record to
`docs/testing/results/<id>/`. Commit the record. Failures are allowed in a record: they are the to-do list.

## Text the radio or the site shows

The radio and the site are translated ([Translating](translating.md)). Text a user reads is marked (`TR(KEY, "...")`,
`TRN(KEY, "...")` on the radio, the key named by [Key names](translating.md#key-names); a catalog key on the site),
and the code works when its translation is missing: the English shows.

- Mark new text, run `python3 tools/i18n.py --sync`, and commit the catalogs with the code.
- Translate new and rewritten strings into every language when you can (radio `core/ui/lang/*.po`, site
  `site/i18n/*.json`). When you can't, list them as an open task in the pull request
  (`- [ ] translations: es, it`); CI fails on a missing translation, and they are done before the merge.
- English you changed while a translation stayed the same is a CI warning, not a failure: check each language and
  update it when the meaning changed.

## Documentation

- A behavior change updates its spec in `docs/spec/` and, if users see it, the user manual in `docs/user/`.
- A new setting goes into the user manual's settings reference ([docs/user/](../user/README.md)) with its default and status.
- A new feature switch goes into [build-config.md](../build-config.md) and [feature-matrix.md](../feature-matrix.md).
- [Writing style](doc-style.md) covers the docs, the text users read, comments, commit messages and PR text.
- `python3 tools/check_doc_links.py` checks every relative link, image and anchor in the docs (ci.sh runs it).
- `python3 tools/check_keys.py` checks that a codeplug settings area key is listed the same way in the spec, the
  firmware and the Codeplug Editor ([codeplug-settings.md](../spec/codeplug-settings.md) 3; ci.sh runs it).

## Before you open a pull request

```
JOBS=8 tools/ci.sh
```

It must end with "all checks passed". Skips (a missing compiler, `reuse` not installed) are reported; install what you
can. CI runs the quick part on every push and the feature matrix nightly ([CI](ci.md)); run the whole gate before you
open the pull request. Commit in small steps with messages that say what changed and why. Then open the pull request
into `main` as [Branches and pull requests](#branches-and-pull-requests) describes.
