<!-- SPDX-License-Identifier: MIT -->
# UX findings

The backlog of UI and UX problems found, and the record of what was fixed or rejected and why, so each review
builds on the last. The method is in [refining.md](refining.md). Read this before a UI change; add to it after.

| Status | Meaning |
|---|---|
| open | found, not decided |
| owner | needs the owner's decision (refining.md 8) |
| accepted | decided, not done |
| done | fixed: the commit |
| rejected | not to be done: the reason; reopen only with new evidence |

Severity S1 to S4 and the rubric rows are in [refining.md](refining.md) section 5. Display classes are the gallery's
(`docs/ux/screens/<class>/`). Evidence names the command or image so the next person can see it again.

## Summary

The first review (2026-12-02) covered the 240x320i10x5 class in depth and the 160x120i5 and 128x64 classes through
the design critic, plus a cold read of four screens. Not yet reviewed: the channel and zone editors in depth, the
dual watch screens, APRS, satellite, the 160x128 class, the light and night themes screen by screen.

| Severity | Open findings |
|---|---|
| S1 | none (UX-018 done) |
| S2 | UX-001 (reply hint), UX-005 (empty inbox), UX-019 (OK/# swap), UX-020 (banner hides the target) |
| S3 | UX-006, UX-007, UX-008, UX-009, UX-010, UX-011, UX-012, UX-013, UX-016, UX-021, UX-022, UX-023, UX-024, UX-025, UX-026, UX-028 |
| S4 | UX-014, UX-017, UX-027 |
| Done | UX-002, UX-003, UX-004, UX-015, UX-018, UX-029 (2026-12-02) |

Keep (the critic's and the review's): Back from Zones returns to the Hub with Zones focused; caller actions open from a
message banner with the list intact; "PTT replies" on RX; the reply window on Home ("↲TG 91 World (10s)",
"# caller  Back end reply"); the Hub's zone value; the 3x3 Quick grid mapped to the keypad.

## Entry format

```
### UX-NNN Short title
- Status: open | owner | accepted | done (commit) | rejected (reason)
- Screens: <gallery names>; classes: <classes>; themes: <themes>
- Rubric: <rows>  Severity: S1..S4  Found: YYYY-MM-DD, by <review, cold read, critic, radio>
- Observed: what a user sees or does
- Evidence: commands, images, numbers, quotes
- Proposal: the smallest change
```

## Open

### UX-001 Reply to the last caller is not discoverable from Home
- Status: open
- Screens: `home_dmr_lastheard`; classes: all
- Rubric: 1, 3, 6  Severity: S2  Found: 2026-12-02, cold read
- Observed: Inside the reply window Home says it well: the talk target becomes "↲TG 91 World (10s)" and the hint row
  "# caller  Back end reply". Once the window ends the caller stays on Home ("Q1ABC Joe", "TG 91 11s ago") but the
  hint row goes back to "OK Menu  * Quick": `#` (caller actions, task flow 4) is no longer mentioned. The cold-read
  participant, shown that screen and asked to talk back, would "press PTT and hope", then OK for the menu.
- Evidence: cold read of `home_dmr_lastheard` (240x320i10x5): "The screen doesn't show how to reply to Joe."
  Inside the window: `uiSim --script "rx:9991234,91,g rxend"`.
- Proposal: while the activity region shows a caller, the hint row keeps "# caller" (or "# Joe" where it fits) after
  the window ends, beside "OK Menu".

### UX-002 Hint row washes out in daylight
- Status: done (this PR: dark `dim` 168 → 200 gray; day flags 1091 → 140)
- Screens: every screen with a hint row; classes: color; themes: dark
- Rubric: 2, 3  Severity: S2  Found: 2026-12-02, review
- Observed: The hint row is the screen's built-in manual, drawn in `dim` (168 gray) on `hint_bg` (32 gray). Indoors
  it reads; under the daylight model it is the weakest text on the screen.
- Evidence: pixels (172,170,172) on (32,32,32) in `home_dmr` 240x320i10x5. `uiSim --readability 240x320i10x5
  --theme dark`: "OK Menu  * Quick" in 7.1:1, day 1.8:1 (flagged); the channel name beside it keeps 3.0:1.
- Proposal: hint text in `fg` on `hint_bg`, or `dim` on `bg` without the band; check both with `--glare 0.5`.

### UX-003 The small type role is under the reading minimum on the 2.0" panel
- Status: done, option C (this PR: strip and hint row in 12x24 at 240 px; strip capitals 13.1' → 15.3'; see UX-028)
- Screens: lists, settings, status strip, hints, Home's detail line; classes: 240x320i10x5
- Rubric: 2  Severity: S2  Found: 2026-12-02, review
- Observed: `small` is 9x18 on the 240 px class. At 0.127 mm a pixel that is a 2.3 mm cell and about 14 arc
  minutes of ink at 400 mm, under the 16' minimum ([context-of-use.md](context-of-use.md) 2). The same text on the
  1.77" panels is larger in the hand than on the 2.0" one.
- Evidence: `uiSim --readability 240x320i10x5 --pitch 0.127 --theme dark`: 2101 of 2881 texts under 16'. The
  status strip ("IDLE", "84%") 13.1', list rows and Home's "TS1 CC1 1W" 13.1', even Home's talk target "TG 3100 USA"
  15.3'.
- Proposal: a larger `small` on the fine-pitch class (12x24 for lists and labels gives 9 rows instead of 11). Trades
  rows for legibility, which P5 already prefers; costs no new font. Needs the owner: every list changes.

### UX-004 Idle Home leaves half the screen empty while its glance items stay mid-size
- Status: done, option A (this PR: talk target in `large` at 240 px, 15.3' → 21.8', regions fixed)
- Screens: `home_dmr`, `home_fm`; classes: 240x320i10x5 (also 160 px)
- Rubric: 2, 7, 8  Severity: S2  Found: 2026-12-02, review
- Observed: With no call heard, everything above the separator is in the top 40% and "No calls heard yet" floats
  alone in the rest. The channel name (the screen's subject) is the largest font, about 21 arc minutes; the talk
  target about 17'.
- Evidence: `docs/ux/screens/240x320i10x5/home_dmr.png`; `uiSim --readability`: "COUNTY DMR" 21.8',
  "TG 3100 USA" 15.3' (under the minimum for the second glance item).
- Proposal: give the idle space to the two glance items: the talk target in `large` and the channel name in a larger
  font where the class has room, or the activity region smaller while idle. A larger font costs flash: owner.

### UX-005 "New APRS message" in an empty inbox reads as a received message
- Status: open
- Screens: `messages_empty`; classes: all
- Rubric: 3, 5  Severity: S2  Found: 2026-12-02, cold read
- Observed: An empty inbox shows one highlighted row, "New APRS message", and the hint "OK open  # reply  Back".
  The participant read it as a message waiting to be opened and expected `#` to reply to it.
- Evidence: cold read of `messages_empty`: "An inbox with one item, 'New APRS message'".
- Proposal: an empty-state line ("No messages yet") as the list's text row, the action worded as an action
  ("Write APRS message"), and no "# reply" while nothing can be replied to.

### UX-006 "Priv" reads as private call
- Status: open
- Screens: `quick_dmr`, Home's chips, the "Priv" marker; classes: all
- Rubric: 3, 1  Severity: S3  Found: 2026-12-02, cold read
- Observed: The participant read the Quick tile "6 Priv" as private call. It is privacy (encryption), on a radio
  where private call is a common action. ui.md 1 already notes the two are different things.
- Evidence: cold read of `quick_dmr`: "I'd guess 'Priv' is private call".
- Proposal: "Encrypt" (or "Crypt" where short) on the tile and the marker, keeping the privacy color. Changes a
  standard abbreviation in principles.md 10: owner.

### UX-007 Quick tile labels a new user can't decode
- Status: open
- Screens: `quick_dmr`, `quick_fm`; classes: all
- Rubric: 3  Severity: S3  Found: 2026-12-02, cold read
- Observed: "DMon" (digital monitor), "To VFO" with the value "Copy", "Talk" with "3100" were not understood.
- Evidence: cold read of `quick_dmr`.
- Proposal: words over abbreviations where the tile has room at the class ("Hear all", "Copy to VFO"); "TG" before
  the number on the Talk tile ("TG 3100").

### UX-008 Hint rows show Back on some screens and not others
- Status: open
- Screens: with Back: `hub`, `settings`, `messages`, `caller_actions`, `settings_display`; without: `contacts`,
  `zones`, `find_name`, `channel`, `talk_target_picker`; classes: all
- Rubric: 3, 12  Severity: S3  Found: 2026-12-02, review
- Observed: The way out is named on some lists and not on similar ones (P4: every screen shows its way out). The
  hint code keeps a Back group when it is in the text, so this comes from the hint texts.
- Evidence: 240x320i10x5 sheet.
- Proposal: every screen below Home has a Back group; when room is short a left group goes first (the existing rule).

### UX-009 The long-OK hint is worded two ways
- Status: open
- Screens: `channel` ("hold OK save"), `talk_target_picker` ("Hold OK set"); classes: all
- Rubric: 4, 12  Severity: S3  Found: 2026-12-02, review
- Observed: The same gesture with the same global meaning (save/confirm, P3) has two verbs and two capitalizations.
- Proposal: one form everywhere, "Hold OK save", per the hint wording rules (a key and a verb).

### UX-010 Channel list values switch format row to row
- Status: open
- Screens: `channels`; classes: 240x320i10x5, 160 px
- Rubric: 10, 12  Severity: S3  Found: 2026-12-02, review
- Observed: One list shows "FM", "147.060 FM", "TG3100" and "444.500 3100" in the value column: the alternate that
  fits differs by row, and "TG3100" breaks the "TG 91 with a space" rule.
- Proposal: one value form per list at a class (the one the widest row can take), "TG 3100" with its space.

### UX-011 The warning color carries four meanings
- Status: open
- Screens: Home (temporary changes, the VFO's zone line, entry), Find's "Find:" prompt, warnings; classes: color
- Rubric: 11  Severity: S3  Found: 2026-12-02, review
- Observed: `warn` (amber) marks warnings (low battery, SCAN, a pending hardware option) and also a temporary change,
  the VFO, a number being typed and the Find prompt. A user can't tell "attention" from "editing".
- Evidence: `grep -n "ui_col.warn" core/ui/ui_screens.c`; `find_name.png`.
- Proposal: a new `edit` token for temporary, typing and VFO (it may start as the same amber, so nothing changes on
  screen), then choose its own value in each theme ([visual-language.md](visual-language.md) 2 rule 2).

### UX-012 "Radio's" as a power value
- Status: open
- Screens: `channel`; classes: all
- Rubric: 3  Severity: S3  Found: 2026-12-02, cold read
- Observed: Power "Radio's" (the radio's own level) was not understood.
- Proposal: "Default" or the level itself in `dim` ("1W, default").

### UX-013 Large text Home splits its two items
- Status: open
- Screens: `home_large_text`; classes: 240x320i10x5
- Rubric: 7, 10  Severity: S3  Found: 2026-12-02, review
- Observed: The channel name sits at the top and the talk target at mid-screen with an empty band between, so they
  read as unrelated.
- Proposal: the two lines as one block, centered vertically or both at the top with the activity below.

### UX-014 RX repeats the talkgroup
- Status: open
- Screens: `rx_group`; classes: 240x320i10x5
- Rubric: 8  Severity: S4  Found: 2026-12-02, review
- Observed: "TG 91 World" is the title and again the fourth line of the body.
- Proposal: drop the body line when it repeats the title, or give the line to the talker alias.

### UX-015 The default (dark) theme is the weakest in daylight
- Status: done, options A and B (UX-002; this PR: Sun on Quick tile 9; see UX-029)
- Screens: all; classes: color; themes: dark, light, high_contrast
- Rubric: 2  Severity: S2  Found: 2026-12-02, review
- Observed: Under the daylight model the dark theme's `dim`, `idle` and hint text drop to about 1.8:1; white on black
  keeps 3.0:1. The light and high-contrast themes keep far more. A published review of a 2.0" model of this class
  found the stock screen hard to read outdoors at full backlight.
- Evidence: `uiSim --readability 240x320i10x5 --pitch 0.127`, texts flagged "day" (G 0.5, under 2.0:1): dark 1091,
  light 196, high contrast 25 of 2739. The 160x120i5 class, dark: 934 of 2255.
- Proposal: (a) raise the dark theme's `dim` and `hint_bg` contrast (UX-002) so the default holds up; (b) make
  high contrast or light easy to reach in the field (a Quick tile or the brightness tile cycling into it); (c) a
  different default. (b) and (c) need the owner. Calibrate the model outdoors first (context-of-use.md 2).

### UX-016 Disabled rows vanish in daylight
- Status: open
- Screens: `caller_actions`, `settings_sound`, `scan_actions`, `zone_offer_preview`, `dual_pick`; classes: color;
  themes: dark
- Rubric: 2, 3, 5  Severity: S3  Found: 2026-12-02, review
- Observed: A disabled row is drawn in `line` (72 gray): 2.3:1 indoors, 1.1:1 in daylight. Disabled rows are meant to
  be focused and opened to say why they are unavailable (ui.md 1), so they must still be read.
- Evidence: `uiSim --readability 240x320i10x5 --theme dark`: "Position", "In contacts", "Speak status", "Voice
  prompts", "Always skip" all "low day".
- Proposal: disabled text in `dim` with a mark or the word in the value ("Not here"), not in `line`.

### UX-017 Low contrast on the diagnostics hint and frequency trim entry
- Status: open
- Screens: `diagnostics` ("* more  Back", 3.4:1), `freq_trim_typing` ("+1.2_", 3.7:1); classes: 240x320i10x5;
  themes: dark
- Rubric: 2  Severity: S4  Found: 2026-12-02, review
- Observed: Both under 4.5:1 indoors; the only indoor failures that aren't disabled rows.
- Evidence: `uiSim --readability 240x320i10x5 --theme dark`.
- Proposal: use the tokens the other hint rows and entries use.

### UX-018 Home's channel number is not the number Find takes
- Status: done, option A (this PR: Home and dual watch number by zone position; Find already ranks it first)
- Screens: Home after a zone change, Find; classes: all
- Rubric: 1, 3, 6, 12  Severity: S1  Found: 2026-12-02, design critic (verified)
- Observed: In zone Simplex, Home shows "17 2M CALLING" (the codeplug's channel number) with "Simplex 1/12" (its
  position in the zone). Typing `1 7` on Home offers "Talk to TG 17  Not saved", "Private call 17" and "Create
  contact 17", and no channel: the largest number on Home can't be typed to get back to it, and PTT on the first
  result talks to TG 17. The usability-test codeplug's first zone hides this: there the two numbers are equal.
- Evidence: `uiSim --geom 160x120i5 --script "ok 4 down ok"` (Home), then `... ok 1 7` (Find).
- Proposal: Home shows the number Find takes (the position in the zone), or Find matches the number Home shows.
  Which number users think of as "the channel" is the owner's call.

### UX-019 OK and # swap meanings between channel lists
- Status: open
- Screens: `channels` ("OK details  # go"), `zones` ("OK go  # channels"), a zone's channel list ("OK go  # edit");
  classes: all
- Rubric: 4, 12  Severity: S2  Found: 2026-12-02, design critic (verified on the 240 px sheet)
- Observed: The same channel row changes the channel from one list and opens its editor from another.
- Proposal: OK goes to the channel in every list; `#` opens its details or actions (P3: `CONTEXT` = actions for the
  thing in focus).

### UX-020 A message banner hides the talk target
- Status: open
- Screens: `banner_message`; classes: 160x120i5, 128x64
- Rubric: 1  Severity: S2  Found: 2026-12-02, design critic
- Observed: For about 8 s the banner covers "→TG 3100 USA". A user who answers "Message from Q1ABC Joe" with PTT
  can't see the call goes to TG 3100, not to Joe.
- Proposal: keep the talk target line visible (banner below it), or the banner's key line says "PTT TG 3100".

### UX-021 Lists open on the add row with a hint for an item
- Status: open
- Screens: `contacts` (focus "New contact", hint "OK talk"), a zone's channel list (focus "Add channel", hint
  "OK go"); classes: all
- Rubric: 3, 5, 6  Severity: S3  Found: 2026-12-02, design critic
- Observed: The obvious press opens the add page, not what the hint says.
- Proposal: open on the current or first item; or the hint follows the focus ("OK add").

### UX-022 Home at 128x64 never names the zone
- Status: open
- Screens: `home_dmr`, `home_fm`; classes: 128x64
- Rubric: 3, 5  Severity: S3  Found: 2026-12-02, design critic
- Observed: After the 2 s "Zone: Simplex" toast, nothing on Home says which zone; 160 px shows "Simplex 1/12".
- Proposal: the zone in the idle activity line, or in the strip in place of the mode word.

### UX-023 The reply mark has no word and fades first
- Status: open
- Screens: Home in the reply window; classes: 128x64, 160x120i5
- Rubric: 1, 2  Severity: S3  Found: 2026-12-02, design critic
- Observed: At 128x64 the reply mark is an inverse 6x12 block with a 3 px arrow, reaching below the text; no word.
  At 160 px the whole line is amber and is Home's weakest line under `--glare 1`.
- Proposal: "Reply TG 91 World (10s)" with the word, in `fg`; see UX-011 for the amber.

### UX-024 "Talking to TG 91" while idle
- Status: open
- Screens: Home after caller actions 1 or OK in Recent; classes: all
- Rubric: 1, 12  Severity: S3  Found: 2026-12-02, design critic
- Observed: The hint row becomes an inverse bar "Talking to TG 91" for about 2 s. "Talking" is the TX screen's word,
  and inverse video is how 128x64 draws the TX pill: it reads as transmitting.
- Proposal: "PTT talks to TG 91" or "Talk target: TG 91".

### UX-025 TX from a list at 128x64 shows only a two-letter pill
- Status: open
- Screens: `caller_actions`, `contacts`, `quick_dmr` during PTT; classes: 128x64
- Rubric: 1, 5  Severity: S3  Found: 2026-12-02, design critic
- Observed: Only the title row's pill changes to "TX", the same inverse shape as "IDLE"; no target, and nothing after
  release says where the call went.
- Proposal: "TX TG 91" in the title row while transmitting; after release a short "Sent to TG 91" or Home.

### UX-026 State words fade first in daylight at 160 px
- Status: open
- Screens: `tx`, `rx_group`; classes: 160x120i5; themes: dark
- Rubric: 2  Severity: S3  Found: 2026-12-02, design critic
- Observed: "TALKING" in red letters: 4.6:1 indoors, 1.4:1 at G 0.5, the weakest text on the screen; the RX pill
  1.7:1.
- Evidence: `uiSim --readability 160x120i5 --pitch 0.22 --theme dark`.
- Proposal: color on the ground, the word in `pill_fg` (as the pills do), not colored letters.

### UX-027 Margins and a focus jog on the small classes
- Status: open
- Screens: all lists; classes: 160x120i5, 128x64
- Rubric: 10  Severity: S4  Found: 2026-12-02, design critic
- Observed: At 160x120i5 text touches visible columns 0 and 149 (flush with the bezel). At 128x64 the focused row's
  text starts at x 1 to 3 and other rows at x 5, so text jumps sideways as focus moves. "Create New Zone" is in Title
  Case among sentence-case rows.
- Proposal: one inner margin on every row, focused or not; "Create new zone".

### UX-028 Hint row font size varies between screens at 240 px
- Status: open
- Screens: 44 of 82 distinct hints and toasts at 240x320i10x5 (three-group hints, dual watch, reply); classes: 240 px
- Rubric: 10, 12  Severity: S3  Found: 2026-12-02, UX-003 implementation
- Observed: The hint row is 12x24 where the hint fits in 18 characters, else it stays 9x18 (dropping groups lost
  needed keys such as "OK set" and "0-9", which the flow tests caught). The row's size changes from screen to screen.
- Proposal: shorter alternates for the long hints so all fit 12x24 (each needs translations), or accept 9x18 for the
  hint row and keep 12x24 for the strip only.

### UX-029 Quick tile 9 now cycles presets instead of opening the brightness editor
- Status: done (owner accepted 2026-12-02: keep the presets and Sun; fine steps in Settings)
- Screens: `quick_dmr`, `quick_fm`, `quick_sun`; classes: color
- Rubric: 4  Severity: S3  Found: 2026-12-02, UX-015 implementation
- Observed: To add Sun (UX-015 B), tile 9 changed from a 10-step editor (Up/Down, digits) to cycling 20 %, 50 %,
  100 %, Sun, like the Power tile. Fine steps stay in Settings > Display > Brightness. A change of muscle memory
  (refining.md 8).
- Proposal: keep (consistent with Power, one press to Sun), or restore the editor with Sun as the step above 100 %.

## Done

None yet.

## Rejected

None yet.
