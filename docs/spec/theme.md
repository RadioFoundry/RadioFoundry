<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Themes

Home and the large-text page are drawn from a theme: a description of the screen's lines that is fitted to each display
when the firmware is built. The fitting happens on the build machine, so the radio carries only small tables and one
interpreter, and every display gets a layout measured for its size.

## 1. The pieces

| Piece | Where | What it does |
|---|---|---|
| Theme | `themes/default/theme.toml` | The screens' items, their conditions and the forms to choose from |
| Registry | `core/ui/theme/registry.toml` | Every screen, field, condition, list, role and color a theme may name, by a fixed number, with sample texts |
| Generator | `tools/theme.py` | Fits the theme to each of the build's displays and writes the pack (`gen/theme_pack.inc`) and the C enums (`gen/theme_cfg.h`) |
| Interpreter | `core/ui/theme/theme.c` | Picks the table for the display and draws a screen's records |
| Fields | `core/ui/theme/theme_fields.c`, `ui_home_field` in `core/ui/ui_screens.c` | Write each field's text from the radio's state |

The build runs the generator for the board's displays (`boards/<radio>/board.mk`); the host simulator runs it for every
simulator display (`tests/host/sim/ui_sim.c`).

## 2. Displays and tables

A table is the theme fitted to one display: its safe area's width and height, mono or color, and a text scale. The
scales are the standard text, a wide language's (CJK, whose small text is 16 px high) and the larger list text where the
build has it. A build with the larger text (`CONFIG_FONT_BIG`) always draws it on a color display, so a color display
gets only that table; the simulator, which draws radios built with and without it, gets both. A scale that changes
nothing on a display gets no table of its own. A build with one display and one
scale has one table, and the interpreter skips the search (`THEME_TABLES == 1`).

Each table carries its type roles (the font size of each role), its gaps and its leading. The roles come from the
display's class (its width and height), then Home's name and talk line grow while Home still fits (section 4).

## 3. The theme file

A screen is a list of items placed in order along its container's axis: down for a stack, across for a row. An item
with `side = "end"` is taken from the far end, the first listed nearest the end. `fill = true` takes the room left.

### 3.1 Item kinds

| Kind | Key | Notes |
|---|---|---|
| Stack | `stack = [...]` | Children down the screen |
| Row | `row = [...]` | Children across; `baseline` names the role the row's texts share a baseline with |
| One of | `one_of = [...]` | The first child whose conditions hold |
| Text | `text = "<field>"` | A field's text in a `role` and `color` |
| Rule | `rule = <height>` | Space, with a line across its middle (`line`) |
| Meter, bar | `meter`, `bar` | A numeric field drawn as a meter or a bar |
| List | `list = "<source>"` | A list source's entries across a row, each where it fits |

Containers nest at most four deep.

### 3.2 Conditions

- `when = "<condition>"` (`"!<condition>"` for its opposite) tests the radio's state at draw time: `tx`, `rx_call`,
  `gauge` and the others in the registry's `[pred]`.
- `panel = "<flag>"` is decided by the generator for each display, so an item a display can't show takes no room in its
  table. The flags are the display's (`mono`, `portrait`, `short`, `tall`, `big`, `narrow`) and what Home has room for
  (`zone`, `zone_num`, `act`).

An item takes two of each (`when2`, `panel2`), for instance from a component's use.

### 3.3 Sizes, gaps and rules

- `gap` is the space before an item: `none`, `tx` (the room under TALKING, up to 2 px), `lead`, `s`, `m`, `l`, `cell`
  (a detail character's width) or `half` (half a small character's width).
- A rule's height is a number of pixels, a gap's name, a list whose parts add up (`["s", 2, "s"]`), `vol` (the rows a
  two-knob radio's volume bars take), or `spread`: the room the screen leaves, shared by its spread rules, so lines are
  spaced evenly down the screen.
- A rule's `line` is `true` (drawn where the rule is 6 px or more on a color display), `"always"`, `"color"` (on color
  displays only) or `false`.

### 3.4 Components

A component (`[component.<name>]`) is a piece written once and placed with `{ use = "<name>" }`. The use's `side`,
`when` and `panel` go onto each of the component's top-level items, and its `role` onto every text in it. A component
uses no other component.

### 3.5 Texts

- **Alternates.** A field may give shorter forms of its text (`TEXT_ALT_OPEN`, `TEXT_ALT_NEXT`, `TEXT_ALT_CLOSE` in
  `core/ui/font.h`). The interpreter takes the longest form that fits.
- **Shrink.** `shrink = <n>` lets a text step down up to n font sizes (16x32, 12x24, 8x16, 6x12, 5x8) before a shorter
  form is cut. At each size its alternates are tried first.
- **Wrap.** `overflow = "wrap"` with `lines = <n>` wraps a text onto up to n lines where the height has room. A name
  takes one line a size or two down before two lines; with `size_first = true` it takes one size down at most, then two
  lines (the large-text page). At each size each of its forms is tried in those lines, the longest first.
  `overflow = "drop"` leaves out a text that doesn't fit.
- **Split texts.** A field may mark a break (`TEXT_BREAK`) between two parts, such as a callsign and the name after it.
  `part = "head"` shows the whole text where it fits, else the part before the break; `part = "tail"` with the same
  `slot` shows the rest on a line of its own. A text wrapped whole shows the break as a space.
- `min` keeps a text at least as wide as a sample string, `align` places it in its box and `plate` draws it on a filled
  plate.

### 3.6 Forms chosen at build time

A one-of with `fit = true` is decided by the generator: for each display it takes the first form for which, in every
state the form shows in, Home fits the height between the status strip and the hint row, and each row fits the width.
The form is measured at its worst-case text, the rest of the screen at typical text. With `fit = "typical"` the whole
screen is measured at typical text, and the interpreter shrinks or wraps a longer one.

- `fallback = true` marks a form that sizing never counts on (section 4).
- `optional = true` marks a line the interpreter may leave out where there is no room, so the measure doesn't count it.
- `worst = true` measures a line at its worst-case text.
- `activity = true` marks Home's activity area, which tells the generator the screen is Home.

### 3.7 Colors

Items name color tokens (`color = "tx"`); the theme gives the colors:

- `[palette.<theme>]` for each color theme of Settings > Display (the registry's `[palette]`): every color token, as
  `"#RRGGBB"`. `focus_fg`, `chnum`, `strip_bg` and `strip_warn` are the theme's own highlight.
- `[accent]`: for each other highlight color, its shade (the filled status strip, the focus highlight, Home's channel
  number) and the warning color on a strip of that shade. Night ignores the highlight color.

The generator rounds each color to RGB565 and writes `theme_palette` and `theme_accent` after the pack. A build without
color settings (`CONFIG_UI_COLOR`) gets the dark theme only and no highlight colors. Monochrome displays draw ink on
paper whatever the theme.

### 3.8 The rest of the UI

Lists, titles, dialogs, the status strip, hints and toasts take their fonts and row spacing from the theme's display
classes, `[[ui]]`. A display takes the first class whose `min = [width, height]` it has:

| Key | What it styles |
|---|---|
| `small` | List rows, labels, the status strip and the hint row; Home's `small`, `strip` and `hint` roles |
| `tiny` | The smallest text, on pages of figures |
| `title`, `big` | Titles, dialogs and big figures; Home's `medium` and `large` roles start from them |
| `row_gap` | Pixels between list rows: a number, or `[least height, gap]` pairs, the first the display has |
| `larger` | `tiny` and `small` in a build with the larger text (`CONFIG_FONT_BIG`) |

Fonts are cells: `5x8`, `6x12`, `8x16`, `9x18`, `12x24` or `largest` (16x32 with `CONFIG_FONT_XL`, else 12x24). A
wide language moves `small` up to 8x16 where it is smaller, and `tiny` with it: a CJK character is 16 px tall. The
interpreter gives them to the rest of the UI as `theme_ui()` and `theme_role_font(THEME_R_SMALL)`.

## 4. Fitting Home

For a screen with an activity area the generator settles the type sizes and flags before choosing forms:

1. The name's role (TALKING's too), then the talk line's, step one size up while Home, with its zone row and a call
   line, fits every state at typical text, the role's worst-case text still fits the width, and the talk line stays a
   size below the name. The other roles keep the display class's sizes.
2. `zone` is set where idle Home has room for the zone row, and `act` where a call heard has room for its call line
   above the gauge. Growth is given back, the talk line's first, while a call line doesn't fit.
3. The fit one-ofs are chosen (section 3.6).

The states measured are idle, receiving a call and transmitting a call. A one-of under its own condition (last heard,
another system heard, a trunked system's state) is also measured idle with that condition true.

The interpreter never changes a size at draw time; what the generator chose is what is drawn. The large-text setting
draws the `large` screen instead of `main`.

## 5. The registry

`core/ui/theme/registry.toml` gives every name a theme may use a fixed number: screens, fields, conditions, list
sources, roles, color tokens, color themes and highlight colors. Numbers are append-only. A feature that isn't built keeps its numbers, and its fields draw
empty.

Each field has three sample texts: short, typical and worst case. The generator measures with them, so a field whose
longest real text grows must have its worst-case sample updated.

## 6. The pack

`gen/theme_pack.inc` holds `theme_pack[]`, little-endian:

| Offset | Size | Contents |
|---|---|---|
| 0 | 4 | `RFLK` |
| 4 | 1 | Format (1) |
| 5 | 1 | Registry version |
| 6 | 2 | The pack's length |
| 12 | 1 | Tables (`THEME_TABLES`) |
| 24 | 8 per table | Width (2), height (2), flags (1: 0x80 wide language, 0x40 larger text, low bits 1 mono or 4 color), 0, the table's offset (2) |

Each table starts with a 24-byte header: the role sizes (8), the gaps (8), the screen count (1), the leading (1), and
the rest of the UI's tiny, title and big fonts and list row gap (4, section 3.8).
A directory of 4 bytes per screen follows (screen number, record count, offset), then each screen's records. A screen
whose records are the same as another table's (a scale that changes only fonts) points at those and isn't stored again.

A record is 8 bytes as drawn: the kind and flags (side end 0x40, fill 0x80), the condition, the field or list, a
container's child count or a text's role, shrink and overflow, the color, the gap and alignment, a width and a height.
A height is pixels (up to 127), or with bit 7 set n lines of a role (n in bits 3-6, the role in bits 0-2), times the
table's own font for that role: the generator writes that form where it is exact, so tables that differ only in fonts
share their screens.
It is stored as its first byte, a byte that says which of the other seven follow, and those. A text with lines, a least
width, a part, a plate or a second condition has an extension record after it.

The interpreter picks the table with the most of the text scale's changes (a change that changes nothing on a display
has no table of its own), of those the largest that fits. With nothing that fits it takes the first table, clipped.

## 7. Changing a theme

- A new field gets a number and samples in the registry, then its text in `theme_field` or `ui_home_field`.
- After a change, run the host tests (`make -C tests/host`). The layout check (`uiSim --layout`) draws every screen
  in every state on every simulator display and fails on overlaps and text out of bounds.
- Look at the result on the displays the change touches, at worst-case text (`worst` in the simulator), and regenerate
  the gallery (`make -C tests/host ui-gallery`).
