---
name: ui-taste
description: Visual taste and ergonomics for RadioFoundry's radio UI (core/ui, uiSim, docs/ux). Use whenever changing or reviewing a screen, a layout, wording on screen, colors, fonts, icons, hints or a UI flow, or when asked to refine, polish, declutter or make the UI easier to use. Gives information density budgets, typographic hierarchy over boxes, micro-interaction and state polish, and radio-specific UX heuristics, and points to the method in docs/ux/refining.md.
---
<!-- SPDX-License-Identifier: MIT -->

# Visual taste and ergonomics for the radio UI

This skill is the short, opinionated version. The method (seeing, journeys, states, critique, checks) is
`docs/ux/refining.md`; read it before a change. The device and its users are in `docs/ux/context-of-use.md`, the
tokens and type roles in `docs/ux/visual-language.md`, the rules in `docs/ux/principles.md`. Known problems and
rejected ideas are in `docs/ux/findings.md`: read it first, add to it last.

The one-line brief: **a calm instrument read in a glance, outdoors, at arm's length, by someone who never read the
manual.**

## 1. Before you touch anything

1. Render what you are about to change, before: `tests/host/uiSim --geom <class> --script "<to the screen>" --out
   before.png --scale 3`, and the same with `--glare 0.5`. All four classes if layout is involved.
2. Write the finding (problem, rubric row, severity) in `docs/ux/findings.md` terms before the fix.
3. Decide what the screen is *about*: the one item the eye must land on. Everything else serves it.

## 2. Information density budgets

Budgets per screen type. Over budget means something goes, moves one press away, or merges with another item; never
a smaller font.

| Screen type | Large | Medium | Small lines of content (besides strip and hint row) | Marks in the strip |
|---|---|---|---|---|
| Glance (Home, RX, TX, emergency) | 1 (2 on Home at 240 px: channel and talk target) | at most 1 | 240 px: 4, 160 px: 3, 128 px: 2 | pill + at most 5 |
| Banner, toast | 0 | 0 | 2 (title, text), toast 1 | unchanged |
| List | 0 | 0 | rows only: one label, at most one value, at most one mark per row | unchanged |
| Page (detail, info, editor field) | 0 or 1 (the value being edited) | 0 or 1 | what fits without scrolling, one idea per page | unchanged |
| Quick tiles | 0 | tile value | tile label | unchanged |

- **Hint row:** at most 3 groups at 240 px and 160 px, 2 at 128 px. The key that does the main thing is first; Back
  is right, above its key.
- **Strip priority** when marks don't fit: the pill, the lock, low battery, then unread, privacy, scan/monitor,
  signal, GPS. The pill never goes.
- **One new thing in, one thing out.** Adding an item to a glance screen means naming what leaves or moves.

## 3. Typographic hierarchy over boxes

- Hierarchy is size first (`large` > `medium` > `small`), then `fg` versus `dim`, then position. Boxes, frames,
  underlines and separators are the last resort.
- At most three type roles on a screen; two is better.
- Labels are `dim`, values `fg`. A label the user knows by position (a unit, "TS") can go.
- Group by whitespace; a `line` separator only where whitespace can't (Home's activity region).
- Fill a box only for state the user acts on: focus, the pill, a tile grid. Never for decoration.
- Align numbers: same role, same column, right-aligned when compared.
- Words beat marks; a mark that isn't universal has a word one press away.
- Squint test before and after: blur the render. One item stands out, and it is the right one.

## 4. Micro-interactions and state polish

Every element that can change has every state designed, not just the default.

| State | What it looks like |
|---|---|
| Default | `fg` on `bg` |
| Focused | `focus` ground, `focus_fg` text, full row width |
| Disabled | `dim` (or `line` where it must still read); opening it says why (P9) |
| Busy / in progress | a word ("Sending", "Scanning"), not only a spinner; the pill if it's the radio |
| Success | quiet: a short toast and a tone (P9); then back to where the user was |
| Failure | what happened and what to do, two short lines at the smallest class (P9) |
| Temporary change | the edited dot and the changed field highlighted (P7) |
| Empty | what the list is for and how to fill it |

Feedback rules (P8):

- Something on screen changes within 50 ms of every press: focus, value, or a "not available here" hint.
- No animation that delays an answer. No marquee text. No blinking except emergency.
- Long press: the tick at the threshold, then the action; nothing happens on release that the tick didn't promise.
- A toast lasts long enough to read twice at a glance; anything the user must act on is not a toast.
- Focus survives Back, banners and redraws (refining.md 3: "lost place").
- Values that step (volume, squelch, power) show the new value at once, in place, with their range.

## 5. Radio heuristics

What a generic UI review misses on a two-way radio:

1. **PTT is never ambiguous.** The talk target is on Home in large type (the 240 px class) or the second-largest,
   always; a temporary target
   says so in words and says how to go back (P2).
2. **TX and RX are words and colors and the LED,** never color alone, and readable in sun at a glance.
3. **The screen is not read during TX** (the radio is at the mouth): everything about a transmission is shown before
   PTT or after release, including a denial and a timeout.
4. **The last caller is one press away**, with the reply target named, inside the hang time.
5. **Channel versus VFO, saved versus temporary** look different at a glance; a temporary change never silently
   becomes permanent (P7).
6. **Numbers are the radio's language:** TG and ID numbers stay whole (never ellipsized), frequencies are never
   shortened, units follow the wording rules (principles.md 10).
7. **The battery and signal tell the truth**, with a word when it matters ("Low battery"), never a cheerful icon over
   a real problem.
8. **Emergency is unmistakable** and can't be triggered or cancelled by an ordinary press.
9. **Interruptions are normal:** a call arriving mid-task is a banner, and the user's place survives it.
10. **Muscle memory is sacred:** a key's meaning, a menu's order and a Quick tile's position change only with the
    owner's OK (refining.md 8).
11. **Night and day are both real:** the night theme keeps dark adaptation; the daylight render keeps glances
    working. Check both.
12. **Every display class, every key map:** the same task works at 128x64 with five keys (P10).

## 6. After the change

- Make the annotated before and after with `tools/ui_before_after.py SPEC.json` (refining.md 7): same script both
  sides, a numbered box on each change, one numbered note per box saying what changed and why. Set
  `"readability": true` and a `pitch` to get the readability summary lines before and after.
- Box what a user would notice, not every pixel: the changed text, the region that moved. Box an unchanged neighbor
  on both sides only when it explains the change (UX-018's "1/12"). Glare panels (`"glare": 0.5`) for anything about
  daylight.
- Publish the figures (`--publish REMOTE`), paste `pr.md` as the `## UI before/after` section, and run
  `tools/check_pr_ui_evidence.py --body FILE` before `gh pr create`.
- Hand the before and after PNGs (`build/ui-before-after/raw/`), the glare renders and the goal (not your verdict)
  to the `design-critic` sub-agent, and the figure so it checks your notes; for a new or reworked screen also run
  the cold read (refining.md 6).
- Run the checks in refining.md 7, regenerate the gallery, commit only the PNGs you meant to change.
- Update the finding in `docs/ux/findings.md`: done with the commit, or rejected with the reason.
