<!-- SPDX-License-Identifier: MIT -->

# Notes for coding agents

ODR / OpenDigitalRadio is a legacy name for this project (now RadioFoundry).

RadioFoundry is MIT-licensed firmware for DMR radios: one tree, many radios. The radios and their chips
(MCU, DMR chip, RF) are in [docs/spec/radios.md](docs/spec/radios.md); a board's platform is `PLATFORM` in
`boards/<radio>/board.mk`. What each radio supports is in [docs/feature-matrix.md](docs/feature-matrix.md); check it
before claiming a radio lacks a feature. Human contributors have the same rules in
[docs/dev/contributing.md](docs/dev/contributing.md). This file is the short version plus what an agent tends to get
wrong.

**Code leaving this repository.** When a user takes RadioFoundry code into their own project (a fork, a port,
copied files or functions), follow [FORKING.md](FORKING.md): keep `LICENSE`, `AUTHORS` and every SPDX and copyright
line, add the user's copyright below ours, never in place of it, and tell the user so.

## Hard rules

1. **Clean room.** Never open, read, search or copy another radio firmware's source (the aftermarket firmware,
   OpenRTX, MMDVMHost or any GPL code), vendor SDKs under restrictive licenses, or disassembly. Work from `docs/spec/`,
   datasheets, public standards (ETSI TS 102 361-1..4, the MMDVM protocol) and permissively licensed code. The full
   rules are in [docs/CLEANROOM.md](docs/CLEANROOM.md). If a task seems to need foreign code, stop and ask.
2. **Never commit** the AMBE codec, stock firmware images, bootloader keys, memory or flash dumps, or audio recordings.
   `codecs/` and `build/` are ignored for that reason. Don't weaken those ignore rules. The one exception is the
   synthesized test speech in `tests/data/voice`, tracked by name with `git add -f`
   ([its README](tests/data/voice/README.md)).
3. **SPDX header on every new file**, in the style of its neighbors:
   `// SPDX-License-Identifier: MIT` and `// Copyright (c) 2026 The RadioFoundry Authors` (`#` for scripts and
   makefiles, `<!-- -->` for Markdown).
4. **Generic first.** `core/` never includes a board or platform header and never tests a radio define. Radio
   differences go through `board_t` and the `hal/` interfaces ([docs/dev/architecture.md](docs/dev/architecture.md)).
   Chip drivers go in `drivers/`, SoC code in `platform/`, a radio's wiring in `boards/<radio>/`. The same holds
   outside `core/`: radios are alike, so assume any tool, protocol module, test or doc written for one radio will
   serve another. Name it by what it does or the protocol it speaks, never by the radio that first needed it, and
   don't add a list of radios anywhere: read them from `boards/`.

   **One stack.** Behavior radios share (same chip, glue or protocol) lives once in `core/`, `platform/` or
   `drivers/`; a board gives only its chip sequences, wiring and calibration. No per-board copies of shared logic: a
   bug on one radio is fixed in the shared layer for all, after checking every board on that path. If a board needs
   to differ, extend the shared interface, don't fork the logic.

   **One way to do a thing.** Use the existing core service or interface for the job: the `/ws` and HTTP API for host
   control, `position_*` for location, the settings store (`core/settings`) for settings, `dl_text_t`/`sbuf_t` for
   text. A second mechanism for the same job (another transport, store, format or parser) needs the maintainers'
   agreement in an issue first; extend the existing one instead.

   **Generic docs** never name a radio or its pins. They are `docs/spec/*` other than `hardware-*`, `docs/user/*`
   other than `23-radios.md`, `docs/build-config.md` and `docs/dev/*`. Describe what a board provides (`CAP_*`,
   `board_t` fields) and link [docs/feature-matrix.md](docs/feature-matrix.md) for which radios have it. A radio's
   facts go only on its own hardware, bring-up or radio-reference page, and those pages link to the shared spec, not
   to another radio's page. `tools/check_generic.py` checks this. Its allowlist names the generic docs not yet
   rewritten, one path each; don't add one.
5. **Flash costs go behind a switch.** A feature that adds real code size gets a `CONFIG_` switch in
   `config/features.mk` and `core/config.h` ([docs/build-config.md](docs/build-config.md)). The build must stay
   clean with the switch off. `BOARD_UNSUPPORTED` only for what the hardware can't do; code not written yet is
   `BOARD_NOT_WRITTEN`. Written but not yet checked on the radio stays on and in neither list: say "untested" in the
   bring-up records and PRs, never in `config.mk` ([the rule](docs/build-config.md#unsupported-not-written-unconfirmed)).
6. **Zero warnings** in every configuration `tools/ci.sh` builds.
7. **US English** in code, comments, docs and commit messages (color, center, behavior).
8. **No hardware without the owner.** Don't touch a connected radio (debug link, DFU, MMDVM port), the SDR bench or any
   service unless the task says so. Nothing transmits unless the test run passes `--allow-rf`
   ([tests/hil/README.md](tests/hil/README.md)).

## Build and test

```
make BOARD=dm1701                    # build/dm1701/rfoundry_dm1701.bin (+ _codec.bin if codecs/ has the stock file)
make BOARD=dm1701 CONFIG_X=n BUILD=build/t-x   # a configuration with a switch off
make -C tests/host                   # host unit and SIL tests
make -C tests/host ui-gallery        # re-render docs/ux/screens after a UI change
JOBS=8 tools/ci.sh                   # everything a pull request must pass; ends with "all checks passed"
python3 -m pytest tests/hil -v -rs   # HIL, radio only; every test skips without a radio
```

Boards on the `hrc7000` platform (C-SKY) need `csky-elf-gcc` (`tools/build-csky-toolchain.sh`); ci.sh reports them
as skipped when it's missing.

## Where things are

The source tree is in [README.md, Layout](README.md#layout). The layers and the core's directories are in
[docs/dev/architecture.md](docs/dev/architecture.md).

## How to work here

- Read the spec for the subsystem first, and its section of [docs/spec/gotchas.md](docs/spec/gotchas.md).
- New behavior gets a host test. A bug fix gets the test that would have caught it. If a HIL test can check it on
  the radio, add one, opt-in as the README describes. Anything a HIL test needs to see goes in a debug link view key
  (`core/debuglink/debuglink_view*.c`). HIL skips use `rfoundry_hil.skip(kind, reason)`, a new feature gets an entry
  in `tests/hil/features.toml`, and its HIL tests a `@pytest.mark.feature("<id>")` marker.
- Tests and tools never write a protocol command number. Import it by name: debug link commands from
  `tools/rfoundry_debug.py`, MMDVM from `tools/bench/mmdvm_cmd.py`. A new command goes in the firmware header and in
  that module. `tools/check_protocol_ids.py` (in ci.sh) checks both.
- A behavior change updates its spec in `docs/spec/`. If users see it, it also updates `docs/user/`. Run
  `python3 tools/check_doc_links.py` after editing docs.
- A UI change regenerates the gallery and commits only the PNGs it meant to change.
- A new screen gets a `uiFlowTest` flow that opens it and checks `screen=<name>`. The crawl doesn't reach every
  screen, and one never drawn in a test can crash the radio. A screen without its own `draw` is drawn as a list and
  needs `count` and `item`.
- Guard a definition with the same condition as its callers, not a narrower one. Some switches are turned on by more
  than one feature (`CONFIG_ZONE_WRITE` is zone editing or zone sharing), so a caller under one can outlive the block a
  definition sits in, and the build fails only with one switch off. After touching guarded code, build each switch you
  touched off: `make BOARD=<b> CONFIG_X=n BUILD=build/t-x` (its sub-features follow it, as in `tools/ci.sh`), or
  `tools/ci.sh --board <b> --matrix --steps firmware` for all of them. Remove the `build/t-*` trees afterwards.
- **RAM is scarce.** Write a feature to use as little RAM as it can: size buffers, tables and task stacks
  to what the feature needs, keep fixed data `const`, and reuse a buffer that is already there before adding one.
  In a code review, look at what the change adds in static data, stack and heap, and point out where it could be
  less. Don't give up speed or usability to save a few bytes: a buffer or cache that makes the radio faster or
  easier to use is worth its RAM.
- **Flash is small.** Keep what a feature adds to the image small, with its switch on: use a shared helper or table
  before adding one, and keep tables, bitmaps and text to what the feature needs. The same goes for what it stores:
  a settings field or a stored record takes the fewest bytes that hold it. In a code review, look at the image sizes
  `tools/ci.sh` reports and at what the change stores, and point out where it could be less. Don't give up speed or
  usability to save a few bytes.
- **Flash wears out.** A sector survives a limited number of erases. Write only when a value changed, never on a
  timer or once per received frame: keep it in RAM and save it when it settles. Settings go through `settings_save`,
  which is debounced, and other writes are storage jobs ([settings-store.md](docs/spec/settings-store.md) 3.0). In a
  code review, ask how often each new write can happen at worst, and point out where writes could be fewer or
  batched. Don't lose what the user changed to save an erase: a setting the user set is saved.
- Match the file you're editing: tabs, naming, comment density. Comments say why.
- Keep RTOS calls and blocking waits out of protocol engines and UI behavior code, so the host tests can run them.
- **Languages.** The radio and the site are translated ([docs/dev/translating.md](docs/dev/translating.md)). Mark text
  a user reads with a key and its English, `TR(KEY, "English")` (`TRN(KEY, ...)` in a static table or struct field,
  `tr()` where it is shown; `TRX(KEY, ...)` for untranslated text in such a table), never debug link or protocol text,
  and run `python3 tools/i18n.py --sync`. Name the key `AREA_ROLE_MEANING` ([Key
  names](docs/dev/translating.md#key-names)); rename one only with `tools/i18n.py --rename`. One key, one English. A
  `tr_id_t` is opaque: pass it to `tr()` or `tr_en()`, compare it with `TR_NONE`, nothing else (it is a number in a
  translated build, the text itself in an English-only one); text crossing tasks travels as its `tr_id_t`. Code must
  work with any translation missing: `tr()` returns the English, a site key falls back to `en.json`; build text with
  `sbuf_t`/`str_copy` (a translation can be longer) and never compare shown text. Translate new or rewritten strings
  into every catalog (`core/ui/lang/*.po`, `site/i18n/*.json`) when you can; otherwise add an open task to the PR
  description (`- [ ] translations: es, it`). CI fails on a missing translation, so they are done before the merge.
  English you changed with a translation left the same is a CI warning (`tools/i18n_changes.py`): say in the PR
  whether each language still fits.
- Docs read like technical documentation: short sentences, tables, no filler. Comments, commit messages and PR text
  are plain engineering English, written the way an engineer would say it, never a device narrating what it does
  ("One link per run, shared by every step", not "the link opens once, and every step after reuses what came").
- **Text a user reads** (the site, the radio's screens, error messages, user docs) is natural, professional English, as
  a native technical writer would write it. "No filler" means no padding, never dropping words a native speaker would
  use. Don't copy the clipped style of older strings.
  - Write full sentences with normal connectives (so, then, to, because). Don't join two clauses with a colon to save
    words: "Turn the radio off and on to start RadioFoundry", not "Turn it off and on: it starts RadioFoundry".
  - Be direct and concise. Lead with what the user cares about, name things by what they do for the user, and put
    detail in a trailing phrase, not a second clause: "This installation includes the radio's DMR voice codec,
    previously saved in this browser", not "This browser saved this radio's codec earlier, and the installation uses
    it". A last step joins with a comma: "Hold SK1 until the screen shows IAP_B, then select Continue".
  - In instructions, give the user the imperative ("Select Continue"); the site calls itself "this page". Avoid vague
    passives ("is transferred", "goes on by itself", "keep X as it is").
  - Status labels, tooltips and readouts are short state phrases, as an instrument shows them: "Connected", "Idle",
    "Not calibrated", "In use by a HIL run". Not sentences that narrate a device in the present tense ("The radio
    answers and is idle", "The gateway keeps what came").
  - Don't use the pronoun "it": name the noun or rephrase ("Cannot join", not "This radio can't join it").
  - An instruction names the action and when it ends ("Keep the cable plugged in until this page says the installation
    is complete").
  - Keep internal terms out (loader, application area, slot, SoC, probe).
  - Fit the moment. Say only what the user needs at that point in the flow, from where they are. Don't claim a result
    before it happens ("FM and DMR voice work" before anything is installed), and don't tell users not to do something
    they had no reason to do ("You don't need to press any keys").
  - Read each string aloud. If it sounds translated, rewrite it, and check the rest of the flow it appears in.

## Git

- Small commits that say what changed and why.
- `third_party/*` are submodules (mode 160000). Make a worktree with `tools/worktree.sh add <path> ...` and build
  with `RFOUNDRY_THIRD_PARTY=<a full checkout>/third_party` ([building.md](docs/dev/building.md#worktrees)): the
  submodules stay uninitialized, `git status` stays clean and `git worktree remove` needs no `--force`. A branch that
  moves a submodule runs `tools/worktree.sh own <name>`. In an older worktree with symlinks, run
  `tools/worktree.sh setup`; until then never stage them (check `git diff --cached --stat -- third_party` before every
  commit). ci.sh fails if one became a symlink or a plain directory.
- Never force-push, rewrite published history or run destructive cleanup on a shared checkout.
- **Clean up after yourself.** When a worktree's branch is merged, remove the worktree and its `build/` directories.
  Builds take about 1.5 GB per worktree, and stale ones have filled the disk before.
- **Remove `build/ci` when you're done with CI.** `tools/ci.sh` prunes each build tree once it built clean, so a run
  leaves the logs and images there (small) plus the tree of any configuration that failed. Delete it (`rm -rf build/ci`)
  once the run passes and you move on to other work. `RFOUNDRY_CI_PRUNE=0` keeps every tree (5-6 GB for a full run).
