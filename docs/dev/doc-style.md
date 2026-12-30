<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Writing style

How we write everything people read in this project: the documentation, the text on the radio and the web site, code
comments, commit messages and pull requests. For anything this page doesn't cover, use the
[Google developer documentation style guide](https://developers.google.com/style).

## For all text

- Write natural, professional English, the way an engineer or a technical writer who is a native speaker would write it.
  Read the text aloud. If it sounds clipped or translated, rewrite it, and check the text around it.
- Be concise by leaving out what the reader doesn't need, not by dropping words from a sentence. Keep the connectives
  (so, then, because, to) that show how two ideas relate.
- Vary sentence length. One idea per sentence is a good default, but a row of very short sentences is as hard to read as
  one long one. Join ideas that belong together.
- Lead with what the reader cares about, and put detail after it.
- Prefer active verbs. Use the passive when who did it doesn't matter: "The settings are stored in flash."
- Don't narrate a device as if it were a person: "The calibration is missing", not "The radio doesn't know its
  calibration".
- Use one term for one thing. The [glossary](glossary.md) has the terms.
- Use US English (color, center, behavior).
- Don't imitate older text that breaks these rules.

## Text on the radio and the site

This applies to screens, buttons, error messages and the web site. The user manual follows it too, except for the rule
on status labels.

| Rule | Write | Not |
|---|---|---|
| Use full sentences, and don't join two clauses with a colon to save words | Turn the radio off and on to start RadioFoundry. | Turn it off and on: it starts RadioFoundry. |
| Put detail in a trailing phrase instead of a second clause | This installation includes the radio's DMR voice codec, previously saved in this browser. | This browser saved this radio's codec earlier, and the installation uses it. |
| Tell the user what to do, and when the action ends | Keep the cable plugged in until this page says the installation is complete. | Keep the cable as it is. |
| Join the last step with a comma | Hold SK1 until the screen shows IAP_B, then select Continue. | Hold SK1. IAP_B shows. Continue. |
| Name the thing instead of writing "it" | Cannot join | This radio can't join it |
| Keep status labels, tooltips and readouts to a short state phrase | Idle | The radio answers and is idle |

- Say only what the user needs at that point. Don't claim a result before it happens, and don't warn against something
  the user had no reason to do.
- Leave out internal terms such as loader, slot, SoC and probe. Name things by what they do for the user.
- The site calls itself "this page".
- Text on a small screen can be a phrase, but it still has to read as English.
- Mark new text for translation as [Translating](translating.md) describes.

## Comments, commit messages and pull requests

- Write plain engineering English: "One link per run, shared by every step", not "The link opens once, and every step
  after reuses what came".
- A comment says why the code is the way it is. The code already says what it does.
- [Contributing](contributing.md#branches-and-pull-requests) has the format of titles and branch names.

## Documentation pages

### What goes where

| Directory | Readers | Contents |
|---|---|---|
| `docs/user/` | Users | The user manual, built for the site and as a PDF |
| `docs/dev/` | Contributors | How to build, test, release and extend the project |
| `docs/spec/` | Contributors | What the firmware does and the protocols it uses |
| `docs/testing/` | Contributors | How to test, and the bring-up records |
| `docs/ux/` | Contributors | The design of the user interface |

- Each fact has one home. Find the page that covers the subject, change it there, and link to it from other pages.
- Text between `generated:` and `end generated` markers comes from another file. Change that file, then regenerate.
- Describe the firmware as it is on `main`. Planned work belongs in issues. Whether a feature is tested on a radio
  belongs in the bring-up records and the pull request.
- State a hardware fact directly, without the story of how it was found.
- Leave out dates and words that go out of date, such as "currently" and "new".
- [AGENTS.md](../../AGENTS.md), "Generic docs", says which pages must not name a radio.

### Structure

- Give each page one H1. Use sentence case for headings.
- Keep section numbers in specs. The code cites them (`docs/spec/aprs.md 4.2`), so renumbering a section means updating
  every citation.
- Prefer bullets for facts, options and steps, and number the steps when their order matters. Write each one as a full
  sentence that reads naturally. Use a paragraph only where the reasoning needs one, because the ideas depend on each
  other.
- Use a table for facts with the same attributes, such as settings and their defaults.
- Use relative links, with link text that says what the reader will find.
- Take pictures of the radio's screen from the generated gallery (`docs/ux/screens/`), and give every image alt text.
- Wrap lines at 120 characters.

### Format

| Item | Format | Example |
|---|---|---|
| Keys, buttons, menu items and screen names | Bold | Press **Menu**, then select **Settings > Display**. |
| Files, commands, switches, symbols and registers | Code | Set `CONFIG_APRS=n` in `config/features.mk`. |
| Numbers with units | A space between them | 12.5 kHz, 20 ms |
| Transmit power | Watts or milliwatts, not a level name | 5 W, 100 mW |

After you edit a page, run `python3 tools/check_doc_links.py` and `python3 tools/check_generic.py`.
