<!-- SPDX-License-Identifier: MIT -->
# Visual language

The look of the radio as a system: the color and surface tokens, the type roles, icons, spacing, and the character
the screens aim for. Drawing code uses these and nothing else, so a theme, a new display class or a refinement
changes one table and not a hundred call sites. [principles.md](principles.md) P5 and P10 are the rules this page
serves; [context-of-use.md](context-of-use.md) is why.

| Contents | |
|---|---|
| 1 | Character: the moodboard in words |
| 2 | Color tokens |
| 3 | Surfaces |
| 4 | Type roles |
| 5 | Icons and marks |
| 6 | Spacing and alignment |
| 7 | The specimen sheet |

## 1. Character

The radio is an **instrument**, not an app. Reference points, for the feel and not to copy: aviation and marine
instrument displays, a commercial radio's front display, a hiking GPS read in sun.

| Is | Is not |
|---|---|
| Calm: black or white ground, one or two text sizes doing the work | Busy: boxes around everything, borders, gradients, shadows |
| Legible first: large type for what is glanced at, high contrast | Small type to fit one more row, gray on gray |
| Purposeful color: color means TX, RX, warning, privacy, focus | Decorative color, color as branding inside screens |
| Aligned: a few fixed columns, the same row pitch everywhere | Ad hoc offsets per screen |
| Words with marks: an icon has a word or a convention everyone knows | Icon puzzles |
| Quiet success, clear failure (P9) | Celebrations, animations that delay |

Screens that show the character today (`docs/ux/screens/<class>/`): `home_dmr`, `rx_group`, `emergency`,
`channels`, `quick_dmr`. The splash (`boot`) is the one place for the brand's colors.

## 2. Color tokens

Every color on a screen comes from `ui_col` (`ui_colors_t`, `core/ui/ui_screens.h`), set per theme by
`ui_theme_set` and adjusted by the highlight color (`accent_apply`, `core/ui/ui_screens.c`). The token is a meaning;
the theme decides the value.

| Token | Meaning | Used for |
|---|---|---|
| `bg` | the screen's ground | everything is drawn on it |
| `fg` | primary text | names, values, titles |
| `dim` | secondary text | labels beside values, ages, units, hints |
| `line` | structure | separators, frames, a disabled row's text where it must still read |
| `tx` | transmitting, denied TX | the TX and NO TX pills, TX screen accents |
| `rx` | receiving | the RX pill, the caller |
| `warn` | needs attention | low battery, SCAN, MON, ROAM, unread count, pending hardware option |
| `priv` | privacy (encryption) | the "Priv" marker |
| `idle` | neither TX nor RX | the IDLE pill's ground |
| `pill_fg`, `idle_fg`, `pill_dark_fg` | text on a pill | the word in each pill |
| `focus`, `focus_fg` | the row or tile that OK acts on | list and tile highlight, its text |
| `hint_bg` | the key row | the bottom hint row's ground |
| `chnum` | Home's channel number | follows the highlight color |
| `strip_bg`, `strip_warn` | the filled status strip | its ground; warnings on it |

Values today (RGB, before RGB565 rounding):

| Token | Dark | Light | High contrast | Night |
|---|---|---|---|---|
| `bg` | 0,0,0 | 255,255,255 | 0,0,0 | 0,0,0 |
| `fg` | 255,255,255 | 0,0,0 | 255,255,255 | 255,0,0 |
| `dim` | 200,200,200 | 88,88,88 | 255,255,255 | 176,0,0 |
| `line` | 72,72,72 | 176,176,176 | 255,255,255 | 112,0,0 |
| `tx` | 224,32,32 | 200,0,0 | 255,0,0 | 255,0,0 |
| `rx` | 40,184,72 | 0,136,40 | 0,255,0 | 176,0,0 |
| `warn` | 240,168,0 | 176,96,0 | 255,255,0 | 255,0,0 |
| `priv` | 64,140,255 | 0,72,200 | 0,255,255 | 176,0,0 |
| `idle` | 96,96,96 | 128,128,128 | 255,255,255 | 56,0,0 |
| `focus` | 32,96,200 | 64,128,232 | 0,0,255 | 255,0,0 |
| `hint_bg` | 32,32,32 | 224,224,224 | 0,0,0 | 56,0,0 |

The code is the source of truth; this table is regenerated from it with `uiSim --specimen` (section 7) when a value
changes. On 1 bpp panels every token is ink or paper and pills are inverse video. Sun (Quick tile 9, ui.md 8) draws
the high-contrast column at full backlight over whatever theme is stored, for daylight, until the user leaves it.

Rules:

1. **Draw code names a token, never a color.** `RGB565(...)` appears only in `ui_theme_set`, `accent_apply`, the
   splash (brand) and data colors that are not meanings (the GPS sky view's constellations). `tools/check_ui_tokens.py`
   checks this.
2. **A new meaning is a new token,** with a value in every theme, a mono mapping and a row in the table above. Don't
   reuse `warn` for "different".
3. **Every color cue has a word or a known mark** (P5). Test: the screen still works in the 1 bpp render and in night.
4. **Contrast targets**, measured with `uiSim --readability` (ui.md 7): text at least 4.5:1 indoors and 2.0:1 under
   the daylight model (G 0.5); `dim` is still text and meets them. A theme value change shows its effect on every
   screen in that report. The dark theme's `dim` is 200 gray for this: 2.2:1 on `bg` and 2.1:1 on the hint row's
   `hint_bg` in daylight (168 gray gave 1.8:1), and still a clear step below `fg` (12.9:1 against 21:1 indoors).
   Night is exempt: it keeps dark adaptation.
5. **Daylight order.** Under glare, `dim`, `idle`, `line`, `priv` and `focus` on the dark theme lose first. Check them
   with `--glare 0.5` before choosing a darker value.

## 3. Surfaces

A surface is a ground that text sits on. There are few, and each says where the user is.

| Surface | Ground | Text on it | Where |
|---|---|---|---|
| Screen | `bg` | `fg`, `dim` | everything |
| Status strip, filled | `strip_bg` | `pill_dark_fg`, `strip_warn` | the top row |
| Pill | `tx` / `rx` / `idle` | `pill_fg` / `idle_fg` | the state pill in the strip |
| Focus | `focus` | `focus_fg` | the selected row or tile |
| Hint row | `hint_bg` | `dim` | the bottom row |
| Banner, toast | as drawn in `ui_draw_banner` / `ui_draw_hint` | `fg` | over the lower screen |

Hierarchy comes from type size and from `fg` versus `dim`, not from boxes. A new frame or box needs a reason a
surface can't give (a tile grid is one).

## 4. Type roles

`ui_layout` (`ui_layout_init`) picks four roles per display class, and for the regions read at a glance, the role
each is drawn in. Screens use roles, never a font by name, so a class's fonts can change in one place.

| Role | 240 px class (`CONFIG_FONT_BIG`) | 240 px class | 160 px class | 128 px class |
|---|---|---|---|---|
| `tiny` | 8x16 | 6x12 | 5x8 | 5x8 |
| `small` | 9x18 | 8x16 | 6x12 | 5x8 |
| `medium` | 12x24 | 12x24 | 8x16 | 6x12 |
| `large` | largest | largest | 12x24 | 8x16 |
| `strip_f`: the status strip | `medium` | `medium` | `small` | `small` |
| `hint_f`: the hint row, its toasts | `medium` | `medium` | `small` | `small` |
| `talk_f`: Home's talk target | `large` | `large` | `medium` | `medium` |

A hint or toast that doesn't fit `hint_f` in the same alternate as `small`, whole and on one line, is drawn in `small`
(ui.md 1): the larger font never costs a word of the hint.

Color panels draw the anti-aliased versions (`CONFIG_FONT_AA`). Large text Home picks per line (ui.md 1).

| Role | For |
|---|---|
| `large` | the one thing a screen is about: Home's channel name, the caller on RX, the target on TX |
| `medium` | the second thing: the talk target on Home (`talk_f`; `large` where the class has the room), a value being edited |
| `small` | lists, labels, titles; the status strip and hints where `strip_f` and `hint_f` are `small` |
| `tiny` | only where `small` can't fit and the text is not needed at a glance (a unit beside a number) |

Rules:

1. **At most three roles on a screen**, usually two. The eye should land on one item first (the squint test,
   [refining.md](refining.md)).
2. **Fit with words, not with smaller type** (P5, ui.md 1): alternates, short forms, then an ellipsis.
3. **Size by visual angle.** On the fine-pitch 2.0" class `small` is about 13 arc minutes at 400 mm, under the
   16' reading minimum ([context-of-use.md](context-of-use.md) 2). Prefer larger roles for anything read in the field:
   there the status strip and the hint row, read at a glance on every screen, are in `medium` (12x24, capitals about
   15'); lists keep `small` and their rows.
4. Numbers that are compared (frequencies, IDs, ages) line up: same role, right-aligned or on the same column.
5. Title Case for page titles, sentence case elsewhere (ui.md 1).

Fonts: Spleen (bitmap, 5x8 to 16x32) and JetBrains Mono (anti-aliased) in `core/ui/fonts/`. A new font must have the
full Latin set the translations need (`docs/dev/translating.md`), a license that allows embedding in MIT firmware,
and a size that fits the flash budget; it goes behind a `CONFIG_` switch if it costs real flash (AGENTS.md rule 5).
Monospace keeps columns aligned without layout code; a proportional font would need width-aware layout everywhere.

## 5. Icons and marks

Marks in use: signal bars, battery, lock, envelope with count, GPS dish (hollow, solid, with waves), privacy, the
temporary-change dot, scroll marks. Each is drawn in code in `ui_screens.c`.

1. **Drawn for the mono class first.** A mark that only reads in color doesn't read in daylight either.
2. **As high as the words**: in the status strip a mark is as tall as the strip font's capitals (at most two rows
   under its ascent) and stands on their baseline, so it grows with the strip.
3. **Stroke**: 1 px on the 128 px and 160 px classes; 2 px on the 240 px classes, where a 1 px line is 0.13 mm and
   washes out in daylight. In the strip that is every mark from 14 px high: the battery, envelope and lock outlines
   are doubled, the GPS dish is drawn at twice its size.
4. **Strip priority** (a strip larger than `small`): what doesn't fit beside the pill, the mode and its word goes,
   in this order: the battery's percent (not while the battery is low; the icon still shows the level), the GPS dish,
   the signal bars, the mode's word (SCAN, MON, ...), the unread count. The pill, the lock and the battery icon stay.
5. **A mark has a word somewhere one press away**, or is a convention everyone knows (battery, bars). Status the user
   must act on (low battery, unread, lock) is also in words where there is room.
6. **New mark:** add it to the wireframes legend ([wireframes/README.md](wireframes/README.md)), a gallery screen
   that shows it, and the specimen sheet.

## 6. Spacing and alignment

- Regions in a fixed order on every class: status strip, place, talk target, activity, hint row
  ([wireframes/README.md](wireframes/README.md)).
- Row pitch per class is in ui.md 1 and checked by `uiSim --layout`: lines never touch.
- Content starts at the safe area's left edge plus the same small margin on every screen; values in a list end at
  the same right column.
- A title is centered; the Back hint sits at the right, above its key.
- Whitespace separates groups; a separator line (`line`) only where whitespace can't, as on Home above the activity.

## 7. The specimen sheet

`uiSim --specimen DIR` (ui.md 7) renders, from the code's own tokens, one sheet per display class and theme: each
color token as a swatch with its name, its value and the contrast of its sample text on its own ground (`dim` on
`hint_bg`, `pill_fg` on `tx`, text tokens on `bg`) indoors and in daylight, each type role with sample
text and its size in pixels, and the marks. It is the moodboard that can't drift from the firmware: look at it
before and after a token or font change, and with `--glare 0.5`.
