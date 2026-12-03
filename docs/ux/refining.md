<!-- SPDX-License-Identifier: MIT -->
# Refining the UI

How to improve the UI and UX over time, for people and coding agents: how to see a screen as the user does, audit a
flow, critique a design, make the change and record what was learned. The design rules are in
[principles.md](principles.md), [context-of-use.md](context-of-use.md) and [visual-language.md](visual-language.md);
the implementation in [ui.md](../spec/ui.md). This page is the method.

| Contents | |
|---|---|
| 1 | The loop |
| 2 | Seeing a screen |
| 3 | Journeys and friction |
| 4 | States: empty, edge, long text |
| 5 | Critique: rubric, severity, the design critic |
| 6 | The cold read: usable without a manual |
| 7 | Making and checking the change |
| 8 | What needs the owner |

## 1. The loop

1. **Pick one problem.** From [findings.md](findings.md), from an observation on the radio, or from a review pass.
   One problem, one change.
2. **Read** the principle it touches, its spec section in ui.md, and its task flow in
   [task-flows.md](task-flows.md).
3. **See it** as the user does (section 2), through the whole journey (section 3) and in its edge states
   (section 4).
4. **Critique** against the rubric (section 5). Write the finding before the fix.
5. **Propose** the smallest change that fixes it, on every display class. Check it against the decisions already
   made (ui.md 8, findings.md: rejected ideas stay rejected unless something new is known).
6. **Make and check** it (section 7): the annotated before and after (`tools/ui_before_after.py`), the critic, the
   tests.
7. **Record** the result in findings.md: done with the commit, or rejected with the reason.

## 2. Seeing a screen

A PNG on a desktop monitor is not what the user sees. Look at each change in these conditions.

| Condition | Command |
|---|---|
| One screen, enlarged | `tests/host/uiSim --geom 240x320i10x5 --script "ok 4" --out s.png --scale 3` |
| Daylight | the same with `--glare 0.5` (shade) or `--glare 1` (sun on the glass) |
| Every class | `--geom 240x320i10x5`, `160x120i5`, `160x128`, `128x64` (mono) |
| Every theme | `theme:light`, `theme:high_contrast`, `theme:night` at the start of the script |
| Worst-case content | `worst` at the start of the script |
| Few keys | `--map M`, `F`, `P`: the hints change |
| A whole class at once | `tests/host/uiSim --sheets OUT 240x320i10x5` |
| A journey | `tests/host/uiSim --strip OUT.png --script "..."` (section 3) |
| Size and contrast, measured | `tests/host/uiSim --readability 240x320i10x5 --pitch 0.127` (pitches: [context-of-use.md](context-of-use.md) 2) |
| Tokens and type | `tests/host/uiSim --specimen OUT` |
| Before and after | `python3 tools/ui_gallery_compare.py BEFORE AFTER OUT --base-sha A --head-sha B --pr 0`, on two `--gallery` renders |
| The real radio | `tools/rfoundry_debug.py screenshot`, only when the task says a radio may be used (AGENTS.md rule 8); a photo outdoors beside a `--glare` render calibrates the daylight model |

Script tokens are in ui.md 7 and at the top of `tests/host/sim/ui_sim.c`. Build `uiSim` with
`make -C tests/host uiSim`.

Look at the render at the size it has on the radio too: at 0.127 mm a pixel, a 240x320 screen is 28 x 39 mm visible.
Text that reads well at 3x on a monitor may not at arm's length.

## 3. Journeys and friction

Single screens can each be fine while the task is not. A journey is a task from [task-flows.md](task-flows.md) as a
uiSim script; `uiFlowTest` already checks each one's press budget on every key map. Review the journey, not only
its count:

```
tests/host/uiSim --geom 240x320i10x5 --strip flow4.png --script "rx:9991234,91,g rxend ctx ok"
```

`--strip` saves a frame after every press, labeled with the key, in one image. Read it as the user would and note
each point of friction:

| Friction | Sign in the strip |
|---|---|
| Hesitation | the next key needed is not in the hint row and not a global meaning (P3) |
| Wrong turn | a likely press (OK, the obvious digit) leads somewhere else |
| Lost place | after Back or a banner the focus or the list position changed |
| Silent result | a press changed state and the screen doesn't say so, or says it only in a toast that goes |
| Mode confusion | the screen looks the same in two states that act differently (temporary versus saved, VFO versus channel) |
| Unneeded step | a confirmation for something reversible, a page with one choice |
| Dead end | an empty list or refused action that doesn't say what to do (P9) |
| Interruption | a call or message in the middle (`rx:`, `msg:`) loses the user's work |

Run each journey once with an interruption in the middle. The journeys to review first are the top tasks:
change channel (1), change zone (2), switch talkgroup (3), call back (4), message (6, 7), volume, squelch and
power (9), lock (13).

## 4. States: empty, edge, long text

Each screen is checked in each of its states, not only the one the gallery shows.

| State | How to reach it in uiSim |
|---|---|
| Ordinary | the usability-test codeplug (default) |
| Empty | a fresh list: messages before any `msg:`, Recent before any `rx:` |
| One item | one `msg:` or `rx:` |
| Long list, end of list | `contacts:full`, `channels:full`, then `up` from the top |
| Longest text | `worst` (16-character names, 8-digit TGs, 31-character aliases, 143-character messages) |
| Refused or disabled | a disabled row, PTT where TX is denied (`pttdown timeout`, an RX-only channel) |
| Busy | a call in progress (`rx:` without `rxend`), scanning, sending |
| Interrupted | a banner over it (`msg:`, `alert:`) |
| Low resources | `battery:5`, the key lock, auto lock |
| Every theme and class | section 2 |

An empty state says what the list is for and how to fill it ("No messages. Messages you receive appear here").
A disabled row says why when opened. `uiSim --layout` already fails clipping and overlap in the gallery, settings and
worst-case screens; this table is for judgment the layout check can't make.

## 5. Critique

### Rubric

Score each screen or journey against these, in this order: an earlier one wins a conflict.

| # | Question | Principle |
|---|---|---|
| 1 | Does the user know what PTT will do and whether the radio is talking or listening? | P2 |
| 2 | Can it be read at arm's length, in daylight, at a glance? (`--readability`, `--glare`) | P5, context |
| 3 | Can a new user tell what this is, what OK does and how to leave, without a manual? (section 6) | P4, context |
| 4 | Does every key mean what it means everywhere? | P3 |
| 5 | Does each press get an answer, and each failure say what to do? | P8, P9 |
| 6 | Is the task within its press budget, with no friction from section 3? | P1 |
| 7 | Squint test: blur the screen. Does one item stand out, and is it the right one? | P5 |
| 8 | Density: is each region doing one job, with nothing that isn't needed now? | P5 |
| 9 | Hierarchy by type and `fg`/`dim`, not by boxes and lines? | visual-language 3, 4 |
| 10 | Whitespace and rhythm: same margins, same row pitch, aligned columns? | visual-language 6 |
| 11 | Color only for meaning, tokens only? | P5, visual-language 2 |
| 12 | Consistent with the screens next to it in the journey? | P3, P10 |

### Severity

| Severity | Meaning |
|---|---|
| S1 | Misleads about TX, RX or the talk target, loses data, or blocks a top task |
| S2 | Can't be read in daylight or at arm's length, needs the manual, or puts a top task over budget |
| S3 | Friction, inconsistency, a confusing word |
| S4 | Polish: alignment, spacing, rhythm, a nicer word |

Fix in severity order. An S4 change must not make anything worse on rubric rows 1 to 6.

### The design critic

`.claude/agents/design-critic.md` is a sub-agent that critiques screens from images and this rubric alone. Give it
the PNGs (before and after, the strip, the glare render, the specimen) and the goal, not your conclusion: its value
is a read that isn't anchored on yours. The before/after screens are in `build/ui-before-after/raw/`; give it the
annotated figure too only to check the notes (they are your claims). Use it after a change and before a pull request. It reports findings in the
[findings.md](findings.md) format; take what holds up, and say in the finding when you disagree.

## 6. The cold read

The best test of "usable without a manual" is someone who has never seen the radio. Until a person can do it,
an agent with no context can stand in:

1. Start a sub-agent with no repository access in its prompt. Give it the PNG (enlarged), one line on the device
   ("a handheld two-way radio; this is its screen; the keypad below has arrows, OK, Back, * , # and 0-9"), and a goal
   in the user's words ("call back the person who just spoke").
2. Ask: what is this screen, what would you press next and why, what do you expect to happen, what is confusing.
3. Compare its answer with the real flow. A wrong guess is a finding (rubric 3), with its words as the evidence.
   A still image hides timing: before filing, render the same screen at the other moments of the journey (inside
   and after a reply window, before and after a banner) and say in the finding which one was shown.

Run it on the first screen of each top journey and on any new screen. Its answers stand in for a usability session;
they don't replace one (usability-tests.md).

## 7. Making and checking the change

Follow AGENTS.md: generic code (no radio names in `core/`), US English, translations (`TR()`, `tools/i18n.py --sync`),
zero warnings.

| Check | Command |
|---|---|
| Unit, flow and layout tests | `make -C tests/host` (`run-ui` alone for the UI) |
| Press budgets and the crawler | in `uiFlowTest`, part of the above |
| Shortened text | `tests/host/uiSim --ellipsis` |
| Readability, before and after | `tests/host/uiSim --readability <class> --pitch <mm>`: no new low, day or small flags |
| Tokens | `python3 tools/check_ui_tokens.py` |
| Gallery | `make -C tests/host ui-gallery`; commit only the PNGs the change meant to change |
| New screen | a `uiFlowTest` flow that opens it and checks `screen=<name>`, and a gallery entry |
| Docs | ui.md for behavior, `docs/user/` if users see it, `python3 tools/check_doc_links.py` |
| Before and after | `tools/ui_before_after.py SPEC.json`, then `tools/check_pr_ui_evidence.py --body FILE` (below) |

### Before and after in the pull request

A pull request that changes what the radio draws carries annotated before/after figures in its description, in a
`## UI before/after` section. CI checks it (`ui-pr-evidence.yml`, [ci.md](../dev/ci.md)). The UI gallery comment
shows every changed screen; the figures show the ones that matter and say why they changed.

| Rule | Detail |
|---|---|
| Same script | Each panel is one uiSim script drawn by the base's uiSim and by the branch's, side by side |
| Numbered boxes | A magenta box on each thing that changed, on the before, the after or both |
| Numbered notes | One line per box under the figure: what changed and why |
| Made by the tool | `tools/ui_before_after.py`; boxes are placed by on-screen text, so a moved text moves its box |
| Checked | `tools/check_pr_ui_evidence.py` before `gh pr create`; CI runs it again on every edit |
| No visible change | A UI file change that draws nothing differently says `No visible change: <why>` in the section instead (not allowed when gallery PNGs changed) |

| Step | Command |
|---|---|
| Write a spec | JSON, below; the full schema is in the header of `tools/ui_before_after.py` |
| Make the figures | `tools/ui_before_after.py SPEC.json`: `build/ui-before-after/<name>.png` and `pr.md` |
| Before from another commit | `--base REF` (default: the merge base with `origin/main`), or `--before-bin PATH` |
| Publish them | `--publish REMOTE`: pushes the PNGs to the `ui-annotations` branch, `<branch>/<name>.png`, and links them in `pr.md` |
| Check the description | `tools/check_pr_ui_evidence.py --body pr-body.md --base origin/main` |

```json
{
  "geom": "240x320i10x5", "readability": true, "pitch": 0.127,
  "figures": [{
    "name": "ux018",
    "title": "UX-018: Home numbers the channel by its place in the zone",
    "summary": "240x320, zone Simplex. Same script both sides.",
    "panels": [
      {"caption": "Home", "script": "ok 4 down ok wait:3000", "annotations": [
        {"n": 1, "on": "before", "text": "17", "note": "Before: the codeplug number."},
        {"n": 2, "on": "after", "text": "1", "note": "After: the place in the zone, as 1/12 says."}]},
      {"caption": "Find, type 1", "script": "ok 4 down ok wait:3000 1", "annotations": [
        {"n": 3, "text": "Ch 1 2M CALLING", "span": "row", "note": "Typing that number offers the channel first."}]}
    ]
  }]
}
```

An annotation boxes a `text` (exact, or `"match": "contains"`; `"index"` picks one of several; `"span": "row"`
widens it edge to edge) or a `region` (`strip`, `hint` or `[x0, y0, x1, y1]` in safe-area pixels). A text that isn't
on the screen is an error, so a figure never loses a box. `pr.md` holds each figure, its notes, the uiSim commands to
reproduce it and, with `"readability": true`, the readability summary lines before and after.

On a private repository the published images render for signed-in viewers (blob URLs with `?raw=true`). On macOS the
host build needs `SDKROOT` (the tool sets `/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk` when it exists).

## 8. What needs the owner

Ask before:

- changing a principle, a key's global meaning or a press budget;
- changing a default (theme, highlight color, hint row, key tones);
- removing a feature, a setting or a screen, or moving one to a different place in the menus (muscle memory);
- a font or asset that costs flash;
- anything on a real radio.

Everything else (wording, spacing, alignment, contrast within a theme, a hint, an empty state) is a normal change
with its finding and its before and after.
