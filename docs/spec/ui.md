<!-- SPDX-License-Identifier: MIT -->

# The user interface

How `core/ui` implements the first-principles UX in `docs/ux` (`principles.md`, `information-architecture.md`,
`task-flows.md`, `wireframes/`, `usability-tests.md`). The UX documents say what the radio does; this page says how
the code is laid out, who owns the data behind each screen, and how the UI is tested without a radio.

| Contents | |
|---|---|
| 1, 2 | File layout, screens and the stack |
| 3 | Key meanings and key assignment |
| 4, 5, 6 | Data other packages own, build switches, debug link |
| 7, 8 | Host simulator and tests, decisions and open points |

## 1. Layout

| File | What |
|---|---|
| `gfx.c`, `fonts.c`, `fmt.c` | drawing in a viewport inside the display's safe-area insets, fonts, number / text formatting |
| `ui_screens.c` | drawing only: status strip, title, hint row, lists, Home, call screens, Quick tiles, banners, emergency |
| `ui_app.c` | behavior without the RTOS: the navigation stack, global keys, Home and Quick keys, filters, Recent, events, banners |
| `ui_menus.c` | every list screen and the screen table `ui_scr[]`: Hub, Actions, Compose, Contacts, Messages, Recent, Zones, Zone, the zone editor's (2.2), Channels, Channel, Tools, Settings, Picker, Info, Confirm, Scan, Roaming |
| `ui_find.c` | type-to-find (T9 word starts, numbers, channel positions) |
| `ui_svc.h`, `ui_svc_stub.c` | the thin interface to data other packages own, with weak "not in this build" stubs (section 4) |
| `ui_svc_radio.c`, `ui_svc_data.c`, `ui_svc_storage.c` | the strong implementations on the radio core, the DMR data service and the settings store / codeplug editing |
| `ui.c` | the UI task: splash (the mark, beside the name on a panel too short to stack them (128x64), the name, the two CPS boot text lines from the codeplug, board and version; `ui_draw_splash` in ui_screens.c; held while `board_t.boot_busy` says a chip is still starting), 50 ms frame pacing, backlight, status copy for the debug link |

`ui_app.c` and `ui_menus.c` never call the RTOS. The firmware drives them from `ui.c`; the host simulator
(section 7) drives the same files.

Spacing on the displays under 200 px high (`UI_TALL_PX`): the status strip and, from 100 px high, each list row take
one pixel more than the text cell, so lines never touch (easy to read comes before one more row; principles.md 5).
The board's safe-area insets (`hal_display_t.inset_*`) are outside the drawing area (`gfx_width` / `gfx_height`),
for panel edges hidden by the case (for example 5 px left and right under a lens). They show the last `gfx_clear`
color. A 16-color board may keep only the safe area in RAM (`hal_display_t.fb_safe_area`): the drawing is the same
to the pixel, the board paints the insets when that color changes, and captures (`gfx_read_rgb565`,
`gfx_read_packed`, the debug link's screenshot) give the whole panel. At 160x120i5 a list shows 7 rows, at 160x128 7, at
240x320i10x5 11, at 128x64 5; the 160 px class shows 5 of them while a wide language is in use, whose lines are 16 px
high (2.5). The 240 px class keeps 6 px between rows and a separate title row;
`uiSim --layout` fails a class whose row pitch drops below these. A narrow portrait panel (120x160) keeps the 128 px
class's small font (24 characters a line) and takes the 160 px class's channel and talk target fonts. The 240 px class
also needs 200 rows (`UI_TALL_PX`): a wide but short panel (220x176) has large pixels and takes the 160 px class's
fonts and row pitch. A board whose panel is found at start-up sets `hal_display_t.width` / `height` in its display's
`init`, which runs before the UI lays out, so one image serves both sizes. Home's Activity region shows the last caller on two lines
(name, then "TG 91 11s ago") where it has the rows for them, else one line where the name gives way first; a single
line ("No calls heard yet") is centered in the region. While a hardware option is pending (`board_hwopt_pending`: one
the board asks for, or one waiting for a restart) the idle region says so first, in the warning color ("Set: Board
revision", or "Restart to apply"), with "Transmit waits for it" under it where there is a second line, and the hint
row gives the place to set it ("Settings>Advanced>Hardware") or "Turn the radio off and on". PTT then shows the same
reason (`TXDENY_HWOPT`). While receiving, the region's signal line is the meter (ten segments, -120 to -60 dBm) with
the reading right-aligned in a field as wide as "-120 dBm", whatever its digits, so the meter keeps its length when
the reading passes from -99 to -100; the DMR call screen's signal line is the same. Text that doesn't fit is
shortened (an alternate, the name dropped, then an ellipsis), never drawn in a smaller font.

A page title is in Title Case: every word capitalized except a, an, the, and, or, to, of, in, on, for and by
inside the title; acronyms and units as written ("Unsaved Changes", "RX Group List", "Single-Freq Repeater", "Send To").
A fixed prefix ahead of a name is lowercase in the middle ("Talk to Ops", "Zone for A"). Names and counts in a title
("1 of 3", a zone's name) are shown as stored. List rows, values, hints, toasts and banners keep sentence case, so the
row that opens a page can differ from its title: the Settings row "Talk & listen" opens "Talk & Listen".
A page title is centered on the screen at every display class, moved only as far as it must to clear what shares its
row (the state pill, the lock, the unread count).

The hint row is groups separated by two spaces (`"OK open  # more  Back"`). The group for the Back key (it starts with
"Back") is drawn against the right edge, under the key; the other groups run from the left, and those that don't fit
are left out whole from the right. A toast is one centered line instead. A banner or a two-line toast starts in a gap
between lines of the screen under it (a row all one color), never through a line of text.

Hints and toasts call the QUICK and CONTEXT keys `*` and `#`. A radio without those keys gives its own names
(`board.quick_label`, `board.context_label`: for example a front panel's own key names), and each `*` or `#` that stands alone is
drawn as that name ("OK Menu  P1 Quick"). When the key lock is another key's hold, `board.lock_label` names it in
"hold *" ("hold EXIT to unlock"). With `board.lock_on_back` (a radio whose menu key's hold is held OK) long Back
locks the keys from Home and unlocks them anywhere; elsewhere long Back still goes Home. With `board.no_key_lock` (a
mobile) nothing locks: no hold, no auto lock, and Settings > Key lock keeps its number but is dimmed, OK on it saying
"Not on this radio". A held QUICK is then a QUICK press
and a held CONTEXT off a DMR channel a CONTEXT press, so a hand mic with Down and Up on `*` and `#` reaches Quick and
Context from their holds; on a DMR channel the hold stays the talk target picker. A side key set to key lock still
locks, and a held QUICK unlocks it, as the lock toast says. The rule's reasoning: on a mobile the key lock is not likely to be used, so its hold may serve the Quick menu
where that keypad has no other way to it, and a mic whose `*` and `#` are also its Up and Down has stepping as their
primary function, so Quick and Context can only be their holds ([information-architecture.md](../ux/information-architecture.md),
Mobiles). On a radio with no digit keys
a hint group that starts with a digit ("0-9 find") is left out. Toasts keep their numbers.

Text is shortened with a middle ellipsis only as a last resort (P5 allows it for names on Home). Before that:

- A list row keeps its label whole and gives the value the room left: values carry text alternates (`font.h`) down to
  a short form or nothing (Hub's zone name, Find's kind, Zones' "Here, 16 channels" / "Here, 16 ch" / "Here", ages: "11s ago" / "11s").
  A row marked `UI_ITEM_PREVIEW` (a message) is cut at its end, at a word.
- Hints and toasts take the longest alternate that fits; a toast that still doesn't fit takes a second line above the
  hint row. Banners give the title and the text two lines each ("Call alert from" / "Jodi Ruiz"), and a message
  banner shows two lines of the message from the inbox.
- Home's talk target line (DMR target or FM frequency) drops to the small font as a whole, then takes the target's
  short form; a frequency is never shortened. An FM channel's line is its RX frequency and a repeater's offset
  ("147.060 MHz +600k", no arrow), which drops " MHz", then the offset. While PTT is held (transmitting or refused),
  and in the VFO, the line is the arrow and the TX frequency. A trunked P25 channel's line is the follower's state
  ([p25-trunking.md](p25-trunking.md) 7); idle on the control channel of a system that can't transmit (listen only,
  or blocked) it is `WORD_RX_ONLY` in the warning color, as an RX-only channel's is. Large-text Home picks the
  largest font each line fits in, and takes the short form before it would go below the medium font. The short form
  of a talkgroup is its number ("TG 91 World" becomes "TG 91"); of a private contact, its name ("Joe Smith 9991234"
  becomes "Joe Smith"). A contact's ID alone says nothing at a glance, so it is what goes. An ID without a contact is
  shown as the ID.
- While a VFO frequency is being typed, Home shows the digits and blanks for the remaining places in place of the old
  frequency, on Large text Home too. In dual watch the selected pane shows them and the other pane keeps its
  frequency. Back removes a digit; OK or # tunes the selected pane.
- Dual watch derives P25, NXDN and YSF pane modes from their channel kinds. DMR AES and Tier III retain the record's DMR
  mode. An AES pane keeps its talk target, timeslot and color code; a call without caller details says "DMR call".
- The RX and TX screens put the number in the title ("TG 91") and the talkgroup's or contact's name on a line of its
  own; a talker alias takes two lines when it needs them. A private call's title says "Private" where a group call's
  says "TG": "Private 9991234" while transmitting (just "Private" where that doesn't fit), "Private to you" or
  "Private to Joe Smith" while receiving. The TX screen's target line follows the short form rule above, and its
  detail line ends in "Private" or "Group". The word is the cue, not a color: the privacy (encryption) marker is
  "Priv" in blue, and a private call is not encrypted.
- NXDN Home shows an ENC marker with the caller and destination when a scrambled call plays. It shows "Encrypted: not played" when
  the radio receives an encrypted call and holds its audio.
- YSF Home names the call and its caller: "DN: N1ABC", "VW: N1ABC", "DATA: N0RPT" (room data), at the right the distance and
  direction when its position and ours are known ("12.3 km NE", "12km" where short); no DG-ID. Idle, the last
  caller the same way, its age below (a one-line display has no distance). A call of
  another DG-ID shows "Other DG-ID: not played", one whose voice the radio doesn't play (VW without the full-rate vocoder) "Not DN voice: not played". The talk line
  shows the DG-ID PTT sends and what goes out ("TX DG 00 DN", "DN+GPS" with our position, "VW"), or "No callsign" in the warning color while PTT is refused for want of one;
  the chips show the power and the DG-ID heard ("RX DG 00"). The radio ID is not on Home ([ysf.md](ysf.md) 6.5).

`uiSim --ellipsis` (section 7) lists what is still shortened; `uiSim --layout` fails the build on a middle ellipsis
with ordinary content.

When entering a list screen, if the screen has not set a nonzero focus, select the first row that is neither
informational nor disabled. If every row is one or the other, select the first disabled row (a text row is never
focused). Returning with Back preserves the parent focus; manual navigation can still reach disabled rows to explain
why they are unavailable.

Core code never includes a board header and never tests a radio define. What differs by radio comes from the board
descriptor: the display geometry and insets (`hal_display_t`), and the key map (`board.keymap`), which turns keys
into logical actions (`hal_input.h`).

## 2. Screens and the stack

The stack holds up to 6 frames; Home is frame 0. Each screen is a `ui_scr_def_t` (`ui_nav.h`): a name (the debug
link's `ui.screen`), flags, and callbacks for list rows, SELECT, CONTEXT, the talk target of the focused row, a title,
a body, raw keys, drawing and entry. List screens need only `count` and `item`; the generic list code does focus,
scrolling, numbered shortcuts (`SF_NUMBERED`: 1-9, then 0 for the 10th row; later rows have none), T9 filtering (`SF_FILTER`), and the long-press target.

A filtered list's rows are raw rows (`raw_count`, `raw_label`) that have a label and, with keys typed, match them.
With keys typed the list is the first `UI_FILTER_MAX` (128) matches. With none it is every row: the first 126 are kept
in an index, and in a longer list its last two slots are a cursor (its row and raw row) stepped over the raw rows, so a list of 1024 contacts
scrolls to its end (and Up from the top wraps to it) without RAM for a full index. A jump to the end steps over every
raw row once.

A record a row costs a flash read a row, about 0.2-0.3 ms each on a radio with polled SPI flash, so the long lists
(every contact, every channel) give two more callbacks. `raw_each` gives every row's label in one pass, a block of
records a read (`codeplug_contacts_each`, `codeplug_channel_names_each`); with no key typed only which rows exist
counts, and a list of channels then reads nothing (the in-use map is in RAM). `raw_used` says whether a row exists
without its label, for the cursor's steps. With 1024 channels a key took 0.34 s before, 0.11 s after; opening the list
0.29 s before, under 10 ms after. A list without them reads its rows one by one.

| Screen | Name | Reached by |
|---|---|---|
| Home | `home` | start, long BACK from anywhere |
| Quick settings | `quick` | QUICK (`*`), or long SELECT on a radio without a QUICK key |
| Hub | `hub` | SELECT on Home: 1 Contacts, 2 Messages, 3 Recent, 4 Zones, 5 Channels, 6 Tools, 7 Settings (0 Last caller on a radio without CONTEXT) |
| Find | `find` | a digit on Home |
| Actions | `actions` | CONTEXT (`#`) on a person, a talkgroup, the last caller, a message |
| Recent | `recent` | Hub 3 |
| Zones | `zones` | Hub 4: the VFO, then every zone with its channel count, then "Create New Zone" with `CONFIG_ZONE_EDIT` (2.2). OK goes to the zone, CONTEXT opens its channels (`zone`; long OK on a radio without CONTEXT) |
| Zone | `zone` | CONTEXT in Zones: the zone's channels in order, OK goes to one. With `CONFIG_ZONE_EDIT` also the zone's editor (2.2): "Add channel" first, "Zone options" last, CONTEXT on a channel opens Channel actions |
| Channel actions | `zchannel` | CONTEXT (long OK without CONTEXT) on a channel in a zone's list (2.2) |
| Add Channel | `zpick` | "Add channel" in a zone's list: the stored channels the zone doesn't hold, T9 filtered (2.2) |
| In Zones | `chzones` | the channel editor's Zones row (2.1, `CONFIG_ZONE_EDIT`): every zone, "In" where it holds the channel. OK puts the channel in (at the end) or takes it out, at once, as the zone editor's changes (2.2) |
| Zone options | `zoneedit` | "Zone options" in a zone's list: Rename, Copy as new zone, Share zone to... (with `CONFIG_ZONE_SHARE`), Delete zone (2.2) |
| Delete Zone | `zonedel` | Delete zone in Zone options: the confirmation, "No, keep it" first (P7) |
| Channels | `channels` | Hub 5: every codeplug channel as number and name, in number order, filtered by T9. The value (also in a zone's list): RX frequency and talkgroup, "438.250 TG3100", or FM; beside a long name "438.250 3100", then "TG3100" (the name is never cut for it). The first row is "New from current", New channel from current settings (2.1). OK opens the channel (`channel`), CONTEXT goes to it |
| Channel | `channel` | OK in Channels: the channel's settings, editable (2.1). The last rows go to it (in the zone in use if it holds the channel, else the first zone that does; in none, "Not in any zone"), share it (with `CONFIG_ZONE_SHARE`), save, and save as a new channel |
| Text entry | `text` | OK on a text row (a channel's name): keypad letters, 2.1 |
| Unsaved Changes | `discard` | BACK in the channel editor with unsaved changes (2.1), or in the contact editor (2.4); titled "Save as FM?" or "Save as DMR?" before a save that would remove a channel's own mode (2.1) |
| New Contact | `contactedit` | New contact in Contacts, Find's "Create contact 3100", or Save as contact in a station's or talkgroup's actions (`CONFIG_CONTACT_EDIT`): the contact editor (2.4) |
| List picker | `chpick` | OK on a channel's TX contact or RX group list row: "None", then every stored contact or list, T9 filtered |
| Talk target picker | `picker` | long CONTEXT on a DMR channel (else "Talk target: DMR channels only"), TALK_TARGET (a side key set to it), Quick 8. Its last rows: "Type a number..." (Find) and "Select contact..." (Contacts, whose keys are the picker's) |
| Diagnostics | `diag` | Tools 7, Settings > Advanced. A line wider than the screen goes on in the next row, and a board line that doesn't fit whole starts the next page |
| Share | `zone_share` | without `CONFIG_ZONE_EDIT`: CONTEXT in a zone's channels (`zone`): Share zone to..., Share channel to... ([zone-share.md](zone-share.md) 7). With the zone editor these are rows of Zone options and Channel actions (2.2) |
| Share To | `zone_share_to` | a pick in Share, Channel actions, Zone options or the channel editor: the contacts, T9 filtered. Digits that make an ID add "Private ID 9991234" and "TG 9991234" after the contacts ("Not saved"), so a station that isn't a contact can be sent to. OK sends and returns to the zone's list (to the channel editor from there) |
| Zone Share Received | `zone_offer` | CONTEXT on the offer's banner, or Tools > Zones/Chs Received while one waits; titled Channel Share Received (shorter where it doesn't fit) for one channel: the offer's text, then Import, Preview, Reject ([zone-share.md](zone-share.md) 5.2) |
| Offer preview | `zone_offer_preview` | Preview in Zone Share Received: the offered channels, "Not in band" dimmed |
| Add to zone | `zone_offer_zone` | Import of a one-channel offer: the zone it goes in |
| Roaming | `roaming` | Tools 8 (7 without diagnostics): roaming on for this zone, roam now, lock to this site ([dmr-roaming.md](dmr-roaming.md) 6.2) |
| Freq Trim | `freq-trim` | Settings > Advanced > Freq trim (radio-features.md 6.1): the trim in ppm (-10.0..+10.0) in large type, a slider under it from -10 to +10 (filled from 0 to the value; the -10 / 0 / +10 scale where there's room), then what it moves a carrier by at 440 MHz and at 144 MHz, in Hz ("At 440 MHz" where it fits beside -4400 Hz, else "@ 440 MHz"), and "+ to increase frequency" ("+ to increase freq" where the full line doesn't fit) above the hint where there's room. Up / Right / Down / Left (or the knob, one step a detent) step 0.1 ppm, 0.5 ppm a repeat while held, and are saved at once. A board that applies the trim when it tunes retunes once the value has held still for 400 ms
(radio-features.md 6.1), so a counter or a hotspot shows each step without a reception dropped at every press. # flips the sign; on 0 it starts a negative entry (a radio without CONTEXT gets a minus by stepping below 0, and typed digits keep it). Digits type the size in tenths as a calculator does (4 5 = 4.5 ppm), keeping the sign; a digit past 10.0 is refused ("Up to 10.0 ppm"); BACK takes the last digit back and with none left drops the entry; OK sets it. OK with nothing typed leaves the page |
| My Radio | `dmr-id` | Settings > My radio > DMR ID and name: the radio model above the rows DMR ID (`CONFIG_DMR`), Radio name, Boot 1 and Boot 2, from the codeplug. On DMR ID, digits type an ID as the channel editor's Own ID (2.1): the first digit replaces the shown one, a digit that would take it past `CODEPLUG_DMR_ID_MAX` (16776415) is refused, BACK takes the last digit back and with none typed leaves the ID as it was, OK writes it into the codeplug (with nothing typed, leaves it; 0 is refused: "IDs start at 1"). OK on a name row opens Text entry (2.1, `CONFIG_CHANNEL_EDIT`; without it "Typing: not in this build"); OK there writes the radio name (`codeplug_set_radio_name`) or the boot line (`codeplug_set_boot_text`) as a storage job (`ui_svc_name_set`), "Saved" |
| Signaling Tone Steps | `sig-chain` | Settings > Signaling tones > Start / End / Idle steps (the title is Start Tone, End Tone or Idle Tone): the event's ten steps, a row each ("Step 1", value "1570 Hz  40 ms", or "-" when its length is 0), above them "Length: n / 900 ms" or "Standard sound" with no step. OK on a step opens its frequency (digits type it, Up / Down / the knob step it by 10, 0 to 3400), OK takes it and opens the length (0 to 900 ms in steps of 10), OK saves both; a value off the steps or out of the range is refused with what fits, BACK leaves the step as it was. A step that was off starts at 40 ms. A length of 0 ends the chain ([radio-features.md](radio-features.md) 4.3) |
| Data Services | `data-services` | Settings > Connections > Data services (`CONFIG_DMR_ARS` or `CONFIG_DMR_IP_GATEWAY`): the rows ARS server and IP gateway, each a DMR ID or Off, and above them "Saved in the codeplug" and the ARS state (Off, Registering, Registered, Refused, No answer). Digits type an ID as My Radio's DMR ID; 0 is Off. OK sets it as a storage job, "Saved": the key goes into the codeplug's settings area when the area can be written, and the setting is saved as the radio's own ([codeplug-settings.md](codeplug-settings.md) 5.2). It isn't a codeplug write that asks about another firmware's codeplug. Only a key that is present and can't be updated refuses it: "Couldn't write the codeplug: not saved" |
| Language | `language` | Settings > Display > Language (the last row; its value is the language in use): every language the firmware has a catalog for, each in its own name ("English", "Español"), the one in use marked "In use". OK switches at once and goes back; a language this image was built without is dimmed and OK says "Not in this build" (2.5) |
| About | `about` | Settings > My radio > About, and Settings > Advanced > About: a text page (`ui_draw_text_page`) in the smallest font, word-wrapped and never shortened, Up / Down / the knob scroll a line. `SF_NO_STRIP`: no status strip while the radio is idle (the owner's request); RX or TX draws it again, so the TX / RX pill still shows (P2) |
| Message text | `message-read` | The Full message row, first in a message (`message`) whose text the screen shortens: the sender, the age and the whole text on a text page as About's (no dim labels: the sender wrote the colons). Whether the row is there is decided when the message opens, so the rows never shift under the cursor. PTT calls the sender |
| Hardware | `hwopt` | Settings > Advanced > Hardware, only on a radio with hardware options (`hal/hal_hwopt.h`, such as a board revision) the board didn't detect (`HWOPT_ST_HIDDEN` rows are left out, and with none left the row is too): each option with the stored choice, "Not set" in the warning color while the board asks for it (`HWOPT_ST_ASK`). OK shows the next choice (marked `*` until stored), long OK stores it; the toast says "Stored: restart to apply" when a restart is still due (a board without a state hook: whenever the option applies from the next start-up). The simulator has no options, so the gallery has no picture of it |

The gallery (section 7) shows every screen at every display class.

### 2.1 Channel editor

The Channel screen edits a working copy of the channel. Nothing is written until the user saves.

Rows by kind. A row with two values flips on OK; a row with more opens the spinner, so the knob picks the value
instead of OK pressed once per step. The rows shown follow the copy's mode, so a mode change adds or removes rows at once.

| Kind | OK does | Rows |
|---|---|---|
| Toggle | the other value, at once | Mode (steps through the modes, below; in a listen band it shows what the radio receives, AM or FM, and OK keeps it there with the band's receive-only toast), RX only, Bandwidth (FM), Timeslot (DMR), VOX (FM), Direct mode (DMR), Talk permit beeps (DMR), Talker alias TS1 / TS2 (DMR), Scan, Battery saver |
| Spin | opens the spinner: the knob or Up / Down step through the values, shown as they change; digits type where the value is a number; OK keeps, BACK cancels (the quick-tile and Settings-number editor) | Power (the board's levels, then "Radio's"), Color code (0-15), TX time-out (0 = "Radio's", 15-495 s in steps of 15), RX CTCSS/DCS and TX CTCSS/DCS (None, the CTCSS (PL) tones, the DCS codes normal then inverted. Digits type a tone: CTCSS in Hz with the last digit the tenths, "885" 88.5, and a value under 60 Hz read as whole Hz, "67" 67.0; a leading 0 types a DCS code, "023" D023N, digits 8 and 9 refused. OK refuses a CTCSS tone outside 60.0-260.0 Hz and a DCS code not on the standard list; a step of the knob goes on from the typed tone. In a build without `CONFIG_SUBTONE`, such as a small-flash board's, the tone rows only show the stored tone and OK toasts "Tones: not in this build") |
| Direct entry | opens an editor that takes digits | RX and TX frequency (as VFO entry: MHz digits, then decimals, refused out of band as typed), Own ID (0 = "Radio's", up to 16776415, `CODEPLUG_DMR_ID_MAX`) |
| Text | opens Text entry | Name |
| Pick | opens the List picker | TX contact, RX group list |
| Read only | nothing | Number; Zones without `CONFIG_ZONE_EDIT` |
| Zones | opens In Zones (`chzones`) with `CONFIG_ZONE_EDIT` | Zones (a stored channel only) |
| Action | runs it | Tune to this ch, Share channel to... (with `CONFIG_ZONE_SHARE`: Share To for the stored channel; with unsaved changes "Save first: hold OK"), Save, Save as new channel |

- A changed row shows the temporary mark (`UI_ITEM_TEMP`, the dot Home uses).
- Long SELECT anywhere saves, as long SELECT makes a quick setting permanent. The Save row does the same.
- BACK with unsaved changes opens Unsaved Changes (`discard`): "No, keep editing" first (the default, P7), then "Yes,
  discard". Long BACK still goes Home (P3) and drops the copy without asking.
- Save checks the copy first and names the first problem in a toast: an empty name, RX out of every band, TX out of
  the transmit bands on a channel that isn't RX only, a DMR channel whose RX takes no DMR ("Receive only band: set
  FM"), a DMR channel without a TX contact unless it is RX only (the contact is whom PTT calls).
- DMR goes wherever FM goes: any band of the table, receive-only ones included, but never a listen band (the air band
  on a radio with AM receive, the broadcast receiver's range). `radio_listen_band()` (`core/radio/radio_bands.h`) is
  the rule, the same one the VFO's mode change follows. A typed RX in a receive-only band makes the copy RX only, and FM
  only in a listen band. A DMR channel in a receive-only band, or on a radio with no transmit band, saves RX only.
- Save writes with `codeplug_set_channel` as a storage job (`ui_svc_write_channel`), like Save to channel, so the UI
  never waits for a flash erase. A failed write raises `UI_EV_SAVE_FAILED`. The radio core re-reads the channel in
  use when `codeplug_serial()` changes, so a channel editor save drops its temporary changes, whichever channel was written.
  Whether the written channel is the one in use is decided when the job is posted, on the UI task.
- In dual watch, a power-only Quick save on a stored channel leaves the other channel's temporary power in
  place. The storage job records the saved channel number and codeplug serial under the storage lock. The radio
  keeps the other channel's power on that reload if its number and stored power are unchanged.
- Save as new channel writes the copy to the lowest free number (`codeplug_free_channel`) and opens that channel.
  "No free channel" when all 1024 are used. The new channel is in no zone until its Zones row or a zone's Add channel puts it in one (2.2);
  Copy here makes a copy that goes in a zone as it is saved.
- New from current (the first row in Channels: New channel from current settings) fills a copy from what the radio uses now: the channel in use
  with its temporary changes, or the VFO. It opens as an unsaved channel at the lowest free number, named after the
  source with a number appended (or the frequency, from the VFO).
- OK on Mode steps FM, DMR, P25, NXDN, YSF, then the channel's own kind, and round to FM. A step is offered where it can
  run: DMR with `CONFIG_DMR`; P25, NXDN and YSF where the radio runs them (`UI_FEAT_P25`, `UI_FEAT_NXDN`, `UI_FEAT_YSF`, as the VFO's
  mode tile), and not in a copy made by Copy here, which takes its source's tag and has no block of its own; a kind
  of its own (a trunked channel, [channel-modes.md](channel-modes.md)) only on the channel opened as one, since its
  system can't be picked here. In a listen band only FM. The step back to the mode the channel was opened with
  restores it as it was, with its system and its NAC or RAN: a slip on the row is taken back by pressing on. A
  channel made P25 starts with NAC 293 both ways and squelch normal, one made NXDN with RAN 1 both ways at 9600 bit/s,
  one made YSF with DG-ID 0 both ways; each keeps its talk target and own ID, and Save writes it as a stored channel of the kind with that block. The
  row's changed mark counts the kind. Saving a stored channel of a kind as a plain one or one of another kind
  replaces its tag, so Save asks first on the `discard` screen, titled "Save as FM?" (or "Save as DMR?"; "Unsaved
  Changes" when it becomes another kind): the kind's name and "settings will be removed", "No, keep editing" first (the default; BACK is the same), then "Yes,
  save". Save as new channel takes nothing from the stored channel and isn't asked. Save as new channel and Copy here pass the source's number
  (`ui_svc_write_channel`'s `from`, `zone_op_t.from`), so the copy takes the source's tag (channel-modes.md 2.4).
- A P25 channel (a stored one, or New from current on a channel or VFO in P25) shows Mode as "P25" and only the rows
  P25 uses: Name, Number, Mode, NAC, RX, TX, Power, RX only, TX contact (the talk target), Own ID (the unit ID),
  Talkaround (On or Auto, the record's direct-mode bit), the TX time-out, Scan, Battery saver. Saving a plain channel in
  P25 writes a stored P25 channel from the radio's P25 settings ([p25-codeplug.md](p25-codeplug.md) 2.3).
- An NXDN channel the same way: Mode "NXDN", then RAN and Rate in place of NAC, no Talkaround. Own ID over 65519 is
  refused ("NXDN IDs go up to 65519").
- A YSF channel: Mode "YSF", then TX DG-ID, RX DG-ID (00 hears every one) and Voice (what PTT sends: DN or VW, OK changes it) in place of NAC; no TX contact,
  Own ID or Talkaround (YSF names the radio by callsign and radio ID). OK opens a row, digits type 0-99, Up and Down
  step through 0-99, and OK sets it.
- On YSF the quick settings are: 2 RX DG-ID (the squelch doesn't gate YSF), 3 Rooms (no tones), 5 Send GPS on a
  channel (Monitor opens FM's audio only; On / Off, the radio-wide setting of Settings > Location, [ysf.md](ysf.md) 5.6; the VFO's 5 stays TX freq), 6 Voice
  (OK changes what PTT sends, DN or VW), 8 TX DG-ID (no width). A
  DG-ID tile: Up/Down step 0-99, digits type two, OK sets it, the other one stays (`ui_svc_ysf_set`). In the VFO they stay; on a
  stored channel they last until another channel is taken (`radio_ysf_settings_t.temp_chan`). # on Home opens Rooms (a YSF call has no
  caller's actions). Recent lists a YSF call the same way ("VW: N1ABC") with, when known, the last distance (`ui_recent_t.ysf`); a dual watch pane names the caller the same way, the distance on its third row where the second has no room; Hub > last caller, call back
  and # skip it, its actions toast "No actions here".
- Settings > My radio adds, with `CONFIG_YSF`, two rows. YSF callsign: OK opens text entry (up to 10 characters); OK
  there writes the YSF record ([ysf-codeplug.md](ysf-codeplug.md) 1), refusing anything but letters, digits, `-` and
  `/` with a toast; saved empty, the radio name's callsign is used again. YSF RID: read only, OK says it is made from
  the MCU's unique ID and can't be edited ([ysf.md](ysf.md) 6); a radio ID from the fallback ends in "?". About shows
  it too ("YSF RID: ").
- NAC shows the received NAC in hex, then the sent one where they differ ("F7E/293"); RAN the same in decimal. OK opens
  it. NAC: digits type hex digits (up to 3; a fourth starts over), Up and Down step the last one through 0-F (so A-F
  are reached), with none typed they step the whole NAC; BACK takes a digit back. RAN: a spinner 0-63 that also takes
  digits, as Color code. OK sets both ways, except F7E (every NAC) and RAN 0 (every RAN), which set the received one
  only; F7F (a repeater's) is refused ("F7F is for repeaters"). Rate: OK toggles 9600 and 4800 bit/s. A changed NAC, RAN
  or rate is saved with the channel (`ui_svc_write_channel_air`): the record, then the block over its tag's, the rest
  of the tag kept (`p25_conv_save`, `nxdn_conv_save`), or for a plain channel in that mode the block given with the
  talk target and talkaround from the radio's settings. Copy here shows no NAC, RAN or Rate row: the copy takes its
  source's tag, and they are changed on the copy afterwards.

Text entry supports both keypad conventions radios use: more presses of the same key (2: A B C 2 a b c) and `#` for
the input mode, with BACK to delete (and to leave once the field is empty). In ABC and abc, keys 2-9 cycle their
letters, the digit, then the letters in the other case; 1 cycles `. - / , ' & ( ) @ _ ! ? 1`, 0 a space, 0, `+ # *`.
The same key again within 1 s takes the next character; another key or the pause moves on. The title shows the mode
("Name ABC"). The text wraps over the lines above the hint, with the count of characters typed and the field's
limit ("12/16") at the bottom right on a line of its own. Once the text fills those lines, it scrolls so the cursor
stays on the last one. In 123 a digit types itself, and a held digit types itself in any mode (principles 3).
CONTEXT (`#`) cycles ABC → 123 → abc (ABC first). BACK deletes the last character and, on an empty field, leaves
without changing the name (the phone convention, the one exception to P4); QUICK (`*`) and Left delete too, and in
text entry QUICK doesn't open quick settings. A board whose keypad prints the space on `*` and `+` on 0 (the AnyTone
keypads, `board.text_star_space`) makes QUICK type a space (held, it still deletes) and 0 start at `+`: `+`, 0,
`# *`. OK keeps the name. Without a keypad (class F): Up / Down step the last character (down past the space deletes it), OK adds the next
one, long OK keeps. Names stop at `CODEPLUG_NAME_LEN` (16).

Typed rows (frequencies, the ID): BACK takes back the last digit, and with none typed closes the editor; OK keeps what
is typed, and with nothing typed leaves the row as it was. A new RX frequency moves TX with it, keeping a repeater's
offset. Where that offset would put TX outside every band, TX becomes the new RX (simplex). Own ID refuses a digit
that would take it past 16776415 (the IDs above it are the network's: gateways, all call), and takes at most 8
digits.

### 2.2 Zone editor

With `CONFIG_ZONE_EDIT` a zone's list (`zone`) edits the zone. Every change is written at once, as a storage job
(`ui_svc_zone_edit`), so there is nothing to save or discard and the UI never waits for a flash erase. Changes made
faster than the flash takes them (a digit pressed again in Channel actions) wait in a queue of 4 and are written in
order by one job; a fifth is refused. The job runs `zone_edit_apply` (`core/codeplug/zone_edit.h`), the same layer an
import uses. A failed change raises `UI_EV_SAVE_FAILED` with the reason ("Zone full", "No room for another zone",
"Already at the end", "That zone is gone", "That channel is gone", "Couldn't write the codeplug") and drops the changes
queued after it, since they were made on a list that didn't happen. A change is checked whole before anything is
written: a new zone with a missing or repeated channel is refused, and a Copy here whose zone can't be written deletes
the channel it wrote. The lists read the codeplug again when `codeplug_serial()` changes and the queue is empty, so
they show the change within a fraction of a second.

| Where | Row or key | Does |
|---|---|---|
| A zone's list | "Add channel" (first row) | opens Add channel (`zpick`): every stored channel the zone doesn't hold, number and name, T9 filtered. OK inserts it after the channel in use when this is the zone in use, else at the end |
| | a channel, OK | goes to it (as before) |
| | a channel, CONTEXT (long OK without CONTEXT) | opens Channel actions (`zchannel`) on it |
| | "Zone options" (last row) | opens Zone options (`zoneedit`) |
| Zones | "Create New Zone" (last row) | Text entry on the name; OK writes an empty zone with it (`ZONE_OP_NEW`, the lowest free slot, as Copy as new zone), "Added <name>", and Zones focuses it once written. An empty name makes none. Its list then starts with Add channel |
| Channel actions | 1 Move up, 2 Move down | swaps it with its neighbor. The menu stays open, so the digit again moves it on; the toast gives the position ("Position 4 of 16"), and "Already first" / "Already last" at the ends |
| | 3 Copy here | the channel editor (2.1) on an unsaved copy at the lowest free number, named with " 2" appended (a copy of the channel in use keeps its temporary changes). Save writes it and inserts it after its source in one job (`ZONE_OP_ADD_NEW`); BACK asks as for any unsaved channel. Refused first with "No free channel" or "Zone full" |
| | 4 Edit channel | the channel editor on the channel |
| | 5 Share channel to... | with `CONFIG_ZONE_SHARE`: Share To (`zone_share_to`) for this channel ([zone-share.md](zone-share.md) 7). Waits while a zone change is still being saved ("Saving the zone: try again"): the send reads the stored zone |
| | 6 Remove from zone (5 without zone sharing) | takes it out of this zone at once, "Removed from <zone>". The channel stays in Channels and any other zone |
| Zone options | 1 Rename | text entry on the zone's name (2.1); OK writes it, an empty name is refused |
| | 2 Copy as new zone | a new zone with the same channels, named with " 2" appended, then back to Zones |
| | 3 Share zone to... | with `CONFIG_ZONE_SHARE`: Share To (`zone_share_to`) for the whole zone (zone-share.md 7) |
| | 4 Delete zone (3 without zone sharing) | asks first (`zonedel`): "Delete <name>? Channels stay." with "No, keep it" focused (P7). Yes deletes it and returns to Zones |

- Channel actions and Edit channel replace their menu on the stack, so the deepest path (Home, Hub, Zones, the zone,
  the channel editor, text entry) fits the six frames.
- A zone holds at most `codeplug_zone_capacity()` channels (80, or 16 with the old layout) and a channel once; there
  are at most `CODEPLUG_ZONES_MAX` zones.
- With no zones stored the radio shows one zone, "All channels", that holds every channel. The first change stores it
  as a real zone 0, so the user keeps what they saw; it can't be deleted until then ("It holds every channel").
- A new zone takes the lowest free slot, so it can come ahead of zones already there, and deleting a zone moves the
  ones after it up. `zone_edit.c` logs each such shift (`zone_edit_shifts`, the last `ZONE_SHIFT_LOG` = 8 kept), and
  every holder of a zone index maps it with `zone_edit_map` once no zone write is under way (`zone_edit_busy`). Zone
  sharing's import adds its zones through the same layer and is followed the same way, editor or not
  (`CONFIG_ZONE_WRITE`). A reader more than 8 shifts behind keeps
  its indexes.
- The settings hold zone indexes too (the zone in use, the roaming zones). An add or delete that moves indexes is
  noted in the settings before the codeplug write, and the saved indexes are moved in the settings record that clears
  the note (`core/codeplug/zone_settle.c`). After a power cut anywhere in between, the next power on finishes the
  note from the zone list (`zone_edit_settle`), so the radio comes back on the same zone. The radio core's own saves
  leave the zone fields alone until it has followed.
- What follows a moved zone, and what happens when the zone itself was deleted:

  | Holder | Moved | Deleted |
  |---|---|---|
  | The zone in use (radio core, saved as the settings' zone) | follows; the radio stays on its channel | the zone that took its index (the last zone when it was the last), on the same channel if that zone holds it, else its first usable channel |
  | Dual watch's channels (radio core and `ui_dual.c`) | follow | the pane's channel is found by number in another zone; when no zone holds it the watch ends ("Dual watch off") |
  | The last B and A kept while the watch is off | found again by channel number | found again by channel number |
  | Roaming zone flags (settings `roam_zones`) | follow, saved again | the flag is cleared |
  | Open screens: Zones' focus, a zone's list, Zone options, Channel actions | follow | the zone's screens close, "That zone was deleted" |

- Saved references by channel number (dual watch's B setting, scan lists) need no change.
- A zone scan ends when the zone in use's channel list changes under it (its skipped channels are kept by position); a
  rename doesn't end it.
- Removing the channel in use from the zone in use moves the radio to the next usable channel in the zone. A move in
  the zone in use keeps the radio on its channel at its new position.
- The debug link's `zone.edits` counts the zone edits written since start-up and `zone.edit_last` is the last result
  (`zone_edit_result_t`, 0 = OK).

### 2.3 GPS screen

With `CONFIG_GPS_SKY`, Tools > Position (`gps`, `ui_gps.c`) has four pages, three on a panel at least `UI_TALL_PX` tall
(Status takes in Grid there). Up and Down (the knob) turn them and wrap; the digits go to one. It opens on Status. Every draw reads `ui_svc_position` and the satellites one at a time
(`ui_svc_gps_sat`), so the screen keeps one byte, its page.

| Page | Shows |
|---|---|
| Status | the fix in large type (3D Fix, 2D Fix, or Fix when no GSA gave the mode, in the RX color; Searching, No signal in the warning color), then as many rows as fit: satellites used and seen, latitude and longitude (6 decimals, `sb_coord`), altitude, speed with a compass point, HDOP with good / fair / poor, UTC (with a fix only: it is the fix's time). On a tall panel, with a fix, also the locator right of the fix and each coordinate in degrees, minutes, seconds under it, dim |
| Sky | a polar plot, north up: the horizon and 45 degree rings, each satellite with a known position as a dot, filled when the fix uses it, hollow when not, gray when it has no signal. Labeled (G12, C23) where the plot is 80 px or wider: right of the dot, else left, and left out where it would touch another dot or label. A legend names each system heard with used / seen: full names where they fit, else GPS, GLO, GAL, BDS, QZS. Beside the plot, or under it in two columns on a tall panel |
| Signal | satellites in the fix of those seen, then one bar per satellite with a signal (SNR above 0), its height the SNR (50 dB-Hz full), filled when used. The satellite numbers under the bars: one row where two digits fit a bar, else two rows taking turns |
| Grid | the Maidenhead locator (6 characters) large, then the position in degrees, minutes, seconds and in decimal degrees (6 decimals). "No fix yet" without a fix. Not on a tall panel |

Colors name the system (GPS blue, GLONASS red, Galileo yellow, BeiDou green, QZSS purple; darker on the light theme;
all the text color in the night theme),
and the legend says them in words (P5). A monochrome panel draws everything in ink. Without a GPS, or with it off, the
screen says so and points to Settings > Location. Without `CONFIG_GPS_SKY` the same Tools row opens a page of text
(fix, satellites, position, altitude).

### 2.4 Contact editor

With `CONFIG_CONTACT_EDIT` (DMR and the channel editor), New Contact (`contactedit`) makes a contact on the radio. It
opens from:

- Contacts: New contact, the first row (before the contacts, so 1024 of them never push it out of reach, and a typed
  filter, which keeps the first 128 matches, keeps it when it matches). The editor starts empty, on a talkgroup. With the editor Contacts is never empty; a filter that matches nothing says "No contact
  matches".
- Find: "Create contact 3100", the last row for a typed number no contact has as its ID. Up to 6 digits start it as a
  talkgroup, 7 and more (a DMR ID) as a person.
- Actions: Save as contact (item 7 for a person, item 4 for a talkgroup), for a target that isn't a contact. Its ID,
  type and name come with it.

The name starts as the target's name, else "TG 3100" for a talkgroup or the ID for a person.

| Row | OK does |
|---|---|
| Name | opens Text entry (2.1) |
| ID | opens an editor that takes digits, as the channel editor's Own ID: the first digit starts a new ID, a digit past 16777214 is refused, BACK takes back a digit and with none typed closes it, OK keeps (nothing typed: unchanged) |
| Type | Talkgroup / Private, flips |
| Timeslot | Channel's / TS 1 / TS 2: the contact's timeslot override |
| Save | saves |

- Long SELECT anywhere saves. BACK opens Unsaved Changes ("Discard this new contact?"), "No, keep editing" first.
- Save checks first and names the first problem in a toast: an empty name, a private ID past 16776415
  (`CODEPLUG_DMR_ID_MAX`), a contact with the same ID and type ("Already a contact: Q1AAA Joe"), no free contact
  ("No room for more contacts", 1024).
- Save writes the lowest free contact with `codeplug_set_contact` as a storage job (`ui_svc_write_contact`). A failed
  write raises `UI_EV_SAVE_FAILED`. The radio core's name cache follows `codeplug_serial()`.
- After a save the editor closes. From actions they show again, "In contacts" and under the new name; from Contacts
  the list shows again and lists the contact once the job has written it; from Find the radio goes Home, since Find's
  rows are the number's.
- Editing or deleting a stored contact is not built yet (#74). A CPS write afterwards replaces contacts made on the
  radio.

### 2.5 Languages

The UI's text is English in the source, marked for translation with a key (`core/ui/i18n.h`): `TR(KEY, "...")`
returns the text in the language in use, `TRN(KEY, "...")` is a `tr_id_t` for a static table's entry that is
translated where it is shown (screen titles, hints and empty texts are translated in `list_draw`), and `TRX(KEY, "...")`
one for table text no catalog translates. With a language built a `tr_id_t` is the key's number and a lookup reads
the language's table at it; a key without a translation shows its English, from the English table. Without any
language built it is the English itself. Anything that isn't marked (names, numbers, the standard abbreviations) is
shown as it is. The tables are built by `tools/i18n.py` from the marks and `core/ui/lang/<code>.po`, an entry per key
([translating.md](../dev/translating.md)).

| Rule | |
|---|---|
| Which languages | Every catalog is listed in Settings > Display > Language. Each has a build switch, `CONFIG_LANG_<CODE>` (section 5); one built without is dimmed |
| Switching | At once, no restart; nothing caches translated text. Stored in `settings_t.lang` ([settings-store.md](settings-store.md) 3); a stored language the image lacks reads as English |
| Default | Until the user picks one (the setting empty, also after a factory reset), the build's default: the language whose `CONFIG_LANG_DEFAULT_<CODE>` is on, else English. Picking English stores `en`, so it stays English in any build. The web flasher sets the switch from its Radio language choice |
| Characters | One byte a character: ASCII, the glyph bytes of `font.h`, and Latin-1 0xA0..0xFF. The fonts carry the Latin-1 glyphs only in a build with a language (`CONFIG_LANG_ANY`); the 5x8 font has none. Without them a Latin-1 byte is drawn as its letter without the accent ("Espanol"), so names stay readable |
| CJK languages | A language whose script the fonts have no glyph for (Chinese, `CONFIG_LANG_ZH`) writes its catalog in UTF-8 instead, marked by an `X-Glyphs: utf8` header. The text layer decodes a character at a time (`gfx_utf8_next`), draws it from the CJK face (`core/ui/cjk_font_data.c`, one 16x16 glyph per character the catalogs use, built by `tools/cjkfont.py`), and advances 16 px; Latin and digits in the same line keep their font's cell. The 16 px cell is the height of the 8x16 font: in a larger font it sits at the bottom of the cell, on the Latin baseline. A line must therefore be 16 px high, and while a wide language is in use the text layer's layouts move up to a font that tall: the 240 px class moves its text pages from 6x12 to 8x16, and the 160 px class (160x120, 160x128) moves lists, labels, the status strip, the hints and the text pages too, which costs Home its zone line and a 160x120 panel 2 of its 7 list rows (`ui_layout_init`). English and Spanish keep the tighter layout in the same image. A line still drawn in a font shorter than 16 px clips the glyph's top rows (`gfx_text`), so a 128x64 layout, which cannot afford 16 px lines at all, leaves `CONFIG_LANG_ZH` off (`BOARD_UNSUPPORTED`). A character with no glyph is a box. Text is cut at the end, whole characters only (`gfx_text_fit`), and a line may wrap after any CJK character (`wrap_line`): neither ever splits a character |
| Lengths | A translation may be longer than its English. Text goes into fixed buffers through `str_copy` or `sb_str`, which cut it; a row too long for the screen is shortened as any row is (`gfx_text_fit`, text alternates) |
| Not translated | Search words of the settings (Find matches the English words and the shown name), debug link names and values, protocol text sent off the radio (APRS, the debug link). The canned text messages are the exception: sent in the language in use |

A panel whose words stay shorter than 16 px needs its own CJK face and a layout to go with it. The face is a
hand-tuned bitmap at that line height: an outline font scaled to 12x12 loses the strokes of all but the simplest
characters (`tools/cjkfont.py`). It needs an advance width and row pitch of its own in `ui_layout_init`, and every
screen that draws words needs checking at the new pitch. The generated 16x16 face is cropped there and cannot be
reused, so a board with such a panel keeps `CONFIG_LANG_ZH` unsupported until a face with a suitable license exists.

### 2.6 D-STAR

On a D-STAR channel (`RADIO_MODE_DSTAR`; `CONFIG_DSTAR`, [dstar.md](dstar.md) 5) Home shows D-STAR's talk target, UR
([dstar.md](dstar.md) 6); receiving and sending stay on Home, as the other air modes do (`air_call`,
`air_call_line`). Code: `ui_screens.c` (Home), `ui_dstar.c` (the page), `ui_menus.c` (My radio, the channel editor); the data is the radio view's
`radio_dstar_view_t` (flags and modes) and, for the callsigns and the message, `ui_svc_dstar_heard` and
`ui_svc_dstar_sends`, fetched once where they are drawn (the view carries no text; its `heard_gen` and `tx_gen` move
when the text changes). The mode word is `DV`, the kind's short name ([dstar-codeplug.md](dstar-codeplug.md)).

| Where | What |
|---|---|
| Home, talk line | UR: the channel's (`CQCQCQ`), a callsign picked for now (`M0XYZ for now`) or a gateway command for one transmission (`Echo test once`, `Link REF030 C once`), the last two in the warn color; too wide, UR alone. `No callsign` with no MY set (`RADIO_DSTAR_NO_CALL`), `RX only` |
| Home, chips | Power, then the route: `Direct`, or `via` and RPT1 |
| Home, activity | The last caller with their suffix and how long ago (`M0XYZ/5100 12s ago`), on the second line their message in quotes, else `UR` and where the transmission went; `No calls heard yet`; `No memory for voice` where the voice codec has no memory (`RADIO_DSTAR_NO_VOICE`) |
| Home, receiving | The activity line names the caller with their suffix and UR (`M0XYZ/5100 > CQCQCQ`, and `late` for a header from the slow data); `Receiving` until a header is in; `Data: not played` for a data transmission. Where the activity has two rows the caller's message is under the callsign, in quotes, else the signal meter is above the line |
| Home, sending | As any mode: `TALKING`, the time and the time-out; the talk line has UR and the chips the route |
| The D-STAR page (`dstar`) | `CONTEXT` on Home and the talk target key (long `CONTEXT`) on a D-STAR channel; Find "D-STAR". Numbered rows: 1 Send to (UR now; `SELECT` goes back to the channel's), 2 Call CQ, 3 Call last caller (their callsign as UR, for now), 4 Echo test, 5 Link reflector (typed, `REF030C`: the name and the module letter; needs `CONFIG_CHANNEL_EDIT` for the text entry), 6 Unlink, 7 Gateway info. Each calls `radio_req_dstar_ur` and sends the user Home with a toast, so the talk line confirms what PTT does. The Link row first asks `radio_dstar_link_ok`, the radio core's own rule ([dstar.md](dstar.md) 6): text it would refuse, such as `REF030` with no module letter, sends no request and leaves the user on the page with the toast `Type the reflector and module: REF030C`; the row opens an empty entry again. Body, from `ui_svc_dstar_heard`: the last caller with their suffix, `via` RPT1 `>` RPT2 when the transmission came through a repeater (the view's `repeater`), then the message in quotes; the body wraps and a short panel cuts its end. Off a D-STAR channel the rows are dimmed and say `D-STAR channels only` |
| Lifetimes | As a DMR talk target's (P7): the channel's UR; for now (CQ, the caller) until the channel changes or `BACK` on Home (`radio_req_clear_temporary`, "Changes undone"); one transmission (link, unlink, echo, information), then back. Nothing here writes the codeplug |
| Settings > My radio | Three rows with `CONFIG_DSTAR`: D-STAR callsign (MY, 8 characters), D-STAR suffix (4) and D-STAR message (20, sent in the slow data). `SELECT` opens text entry; keeping the text writes the codeplug's D-STAR record ([dstar-codeplug.md](dstar-codeplug.md) 3) through the UI's storage job (`ui_svc_name_set`, `UI_NAME_DSTAR_*`), the other two fields kept. The radio core takes the change by itself. `None` for the callsign: PTT refused |
| Channel editor (2.1) | Mode steps to `DV` where the radio runs D-STAR (`UI_FEAT_DSTAR`). A D-STAR channel has UR, RPT1, RPT2 (text entry, 8 characters; no UR is `CQCQCQ`) and Via repeater (On / Off) in place of the NAC, and no TX contact, Own ID, tones or bandwidth. Save writes a plain channel in D-STAR as a stored one: the base record, then its tag with the block (`dstar_chan_write`); one saved without routing of its own is `CQCQCQ`, direct |
| Mode tile, dual watch | The VFO's mode tile steps to `DV` after the other air modes; a dual watch pane takes the mode from the channel's kind and names the caller by callsign and suffix (`M0XYZ/5100`) through the YSF caller's path, or says `D-STAR call` until a header is read. The pane shows no UR, routing or message, as the other air modes' panes show no talk target. Large text: Home's second line is what PTT sends (`> CQCQCQ`, `> Echo test`), where a DMR channel has its target; as in every mode it shows no caller, and dual watch shows the two channels' names alone |
| PTT refused | No MY callsign (`TXDENY_NO_CALLSIGN`: `No callsign set`, hint `Set callsign in My radio`); no memory for the voice codec (`TXDENY_NO_CODEC` on a D-STAR channel: `No memory for voice`, hint `Pick another channel`) |

A D-STAR caller is not in Recent. Task flows:
[task-flows.md](../ux/task-flows.md) 28. Flows in `uiFlowTest` ("D ...", and the "S" and "E" ones that name D-STAR);
the gallery's `home_dstar*`, `rx_dstar`, `tx_dstar*`, `dstar`, `dstar_link_entry`, `my_radio_dstar`,
`channel_dstar` (in a `uiSim` built with `CONFIG_DSTAR`; the committed gallery is the default build's and has
none of them); the simulator's `largetext:on|off`, `dstar` (the radio runs D-STAR), `dstarch[:rpt|:nocall|:novoice]` (the channel is a
stored D-STAR one), `dstarrx:CALL,SUFFIX,UR,MESSAGE` and `dstarend` tokens.

## 3. Key meanings

The same on every screen (information-architecture.md, key maps 7.1 to 7.5):

| Action | Press | Long press |
|---|---|---|
| BACK | up one level, or clear one thing on Home (entry, banner, scan, reply, digital monitor, temporary change) | Home |
| SELECT | open / choose | the alternative (save, permanent, Quick on radios without a QUICK key) |
| QUICK | Quick settings (closes them again) | lock / unlock the keys |
| CONTEXT | the focused item's actions; a banner's target while one is up | Recent |
| TALK_TARGET | the talk target picker | |
| digits | Find on Home, numbered rows in lists, T9 letters in filters; nothing while PTT keys the radio; on FM the input task gives them, \* and # to the radio core as DTMF and the UI never sees them (`radio-features.md` 3.7) | speed dial (a toast for now); nothing while PTT keys the radio |
| PTT | talk to the focused person or talkgroup once (one-shot), else the channel's target | |

Radios without some keys fall back as the key maps say (few-key map F in the tests). Up / Down on Home change the
channel (Settings > Keys > Up/Down on Home: or the zone, or on a DMR channel the talk target, stepping through the
channel's contact and its listen list; the arrow keys only: the channel knob, ENC_STEP, always steps the channel or the
VFO frequency, #25), USER_1 / USER_4 the zone, USER_3 the power, long USER_3 speaks the status (a
toast until voice prompts exist).

A channel switch read as a position (`hal_input_t.position`, `drivers/input/chswitch`) isn't a step: the input task
selects that position in the zone (`radio_req_zone_pos`), at power-on too, so the channel is always the one the knob
points at, and again after a zone change (a new zone starts on its first channel). It asks again until the radio is
on it, so a turn during a transmission, in hotspot mode or before the codeplug is loaded takes effect afterward; a
position past the end of the zone changes nothing. Once on it, the knob is left alone until it moves or the zone
changes, so a scan stands. A host's zone and channel request ([tcp-services.md](tcp-services.md) 8) holds too: the
radio stays on the host's choice, in that zone, until the knob moves. Its position is `input.switch_pos` in the debug
link view
(-1: no switch, or not settled). A radio's hardware page says which kind of knob it has.

VFO_TOGGLE goes between the channel and the VFO, "VFO" and "Back to channels" (in dual watch, on the selected side).
It is the VFO / MR key's short press, and any side key can send it with the VFO/Channel function (3.1). The VFO / MR
key's long press, COPY_VFO, copies the channel to the VFO (`dmr-voice.md` 2.2). A board with a dedicated VFO/MR key
gives its long press to COPY_VFO, and `keyassignTest` checks every board's key map for it. That key is a key map entry
with fixed meanings (not one of the `board.side_keys`), so Settings > Keys doesn't change it.

EMERGENCY is hold-to-activate (principles P2): a key whose long action is EMERGENCY needs `INPUT_HOLD_MS` (1.5 s)
whatever the long press time (`input_long_threshold`, core/input). Which key carries it is the board's key map
(`board.keymap`): for example a side key's long action in builds with `CONFIG_DMR_EMERGENCY` (else long USER_3 as above), or a dedicated SOS key; the short press stays USER_3. A hold toggles:
"EMERGENCY sent: hold again to cancel", "Emergency canceled" (`ui_svc_emergency_active` reads the radio core's state,
so a cancel from elsewhere counts). A board whose key map has no EMERGENCY entry has no emergency key (for example a board whose third side key isn't located yet).

PTT while the keys are locked works unless Settings > Key lock > PTT when locked is off: the UI then tells the input
layer (`ui_svc_ptt_block`, `input_set_ptt_block`), which keeps PTT DOWN from the radio core (UP always passes), and the
UI gives an error beep and "PTT is off while locked: hold * to unlock".
The same setting blocks Tone burst DOWN; UP always passes so locking cannot prevent an existing burst from ending.

The state pill follows `radio_view_t.state`. RX also shows while the monitor holds an FM squelch open (MON stays beside
the mode). DMR's monitor key is digital monitor and leaves it IDLE; so does the key held on P25, NXDN, YSF and
D-STAR, where no audio opens.

On DMR the pill shows TX whenever the stack is on the air, with or without PTT. Data burst lists (ARS, SMS, a
position, a call alert or its ACK, the IP gateway, a roaming probe) set `RS_TX` with `RDMR_TX_DATA` (`dmr_follow`).
Home keeps its own screen for them, and the activity line says SENDING instead of TALKING (in dual watch, "SENDING on
A"). The pill shows RX while data or CSBK bursts arrive on our slot and color code, until the call fade time
(`DMR_CALL_FADE_MS`) after the last one, even with no call running (`dmr_call.c` `data_receiving`). The green LED
stays for a call being played.

The status strip's GPS icon, left of the signal bars: a satellite dish, rim up and to the right, as tall as the bars.
Hollow while Settings > Location > GPS is off; solid while it is on without a fix (silent included); with a fix (one
under a minute old, position.md) its feed arm and two waves join it. The shape, not a color, tells them apart. None
on a radio without a GPS (`board_has_gps`: a module detected after start-up gets it then). The dish is drawn by hand
at 6, 8, 11 and 13 pixels, the tallest no taller than the bars, so it keeps the strip's top margin, and always takes
the waves' width, so the strip doesn't move when a fix comes. On is what the position service was last told
(`position_gps_enabled`), so a change from the debug link counts as one from the menu. The UI checks once a second
(`ui_state_t.gps`, debug link view key `ui.gps`). On a radio without a GPS, Settings > Location > GPS reads Off whatever is stored: the
stored value stays, as the module is detected after start-up and its driver follows the setting once heard.

Small displays (under 200 px tall) merge a screen's title into the status strip: the state pill shows only when not
idle, the bars, the GPS icon and the battery (icon and percent) give way, so the title is centered across the whole row; the lock
and the unread count stay. Home shows the battery, and the low battery banner warns on any screen. On a radio without
a battery, `CAP_NO_BATTERY`, the battery is drawn nowhere, and Settings > Power saving > Battery saver and Low battery
warning are left out of their lists. The Battery tool is not present; tools retain their assigned numbers. Only the name part of the title is
shortened with a middle ellipsis (the prefix stays whole: "Quick COUNTY DMR", not "Quick ..tions").

### 3.1 Key assignment

Switch: `CONFIG_KEY_ASSIGN`. The board lists the keys a user may reassign (`board.side_keys`, `side_key_count` of them,
up to 9) and their names (`board.side_key_names`, as printed on the radio; without it the rows say "Key 1", "Key 2",
...). The list holds every key with a function of its own: side keys first, numbered SK1, SK2, ... from the top, then
any others. Keys the menus need (OK, Back, the arrows, digits, QUICK, CONTEXT, PTT, volume) are not on it. A key's
position in the list is its role. Each role has a press and a long press, and each takes one function:

| Function (`keyfn_t`) | Action sent | Press | Long press |
|---|---|:-:|:-:|
| Default (0) | what the board's key map gives | yes | yes |
| Nothing (1) | none | yes | yes |
| Monitor (2) | MONITOR as raw edges; the radio core picks by mode (#19): FM, the squelch open while held; DMR, a short press toggles digital monitor (the hear all latch) on its release; P25, NXDN, YSF and D-STAR, a scan or dual watch pauses while held | yes | no (but the key's hold slot works with it: on DMR channels a hold runs the hold function and doesn't toggle; on FM holding is the squelch break and on P25, NXDN, YSF and D-STAR it pauses the scan, so the UI drops it) |
| Talk target (3) | TALK_TARGET | yes | yes |
| Power level (4) | POWER: the next level | yes | yes |
| Next zone (5), Prev zone (6) | ZONE_UP, ZONE_DOWN | yes | yes |
| Scan (7) | SCAN: on / off | yes | yes |
| Emergency (8) | EMERGENCY, hold to activate (1.5 s) | no: P2 | yes |
| (9) | retired (was Hear all / Digital monitor): reads as Default. The Monitor function toggles digital monitor on DMR (#19) | no | no |
| (10) | retired (was Monitor on/off): reads as Default. The Monitor function does both jobs (#19) | no | no |
| Key lock (11) | LOCK: lock, and unlock while locked (as long QUICK) | yes | yes |
| Call back (12) | CALL_BACK: talk for now to the last call heard, its talkgroup or, for a private call, its caller (`dmr-voice.md` 2) | yes | yes |
| Home zone (13) | HOME_ZONE: the codeplug's first zone (the CPS's zone order picks it; no setting, the settings record has no byte to spare). Leaves the VFO; "Home zone: <name>" | yes | yes |
| Copy to VFO (14) | COPY_VFO: copy the channel in effect to the VFO and open it (`dmr-voice.md` 2.2). In the VFO: "Already in VFO". A channel the VFO can't hold gets a "VFO: ..." toast and nothing changes. Offered in builds with a VFO (`CONFIG_VFO`) | yes | yes |
| VFO/Channel (17) | VFO_TOGGLE: between the channel and the VFO, as a VFO / MR key does ("VFO", "Back to channels"; in dual watch, the selected side). Offered in builds with a VFO | yes | yes |
| Tone burst (18) | TONE_BURST raw edges: FM repeater access, at least 1 s; offered with `CONFIG_FM_TX_TONES` | yes | no |
| TG name / number (19) | TALK_LABEL: Home's talk line puts the talkgroup's name first, or back to its number first; the same as Settings > Display > Talkgroup name first, and saved. Toast "Talkgroup name first" / "Talkgroup number first". Offered in builds with DMR | yes | yes |
| Scan skip (20) | SCAN_SKIP: what the scan action's "Skip channel for now" does, without the menu: the nuisance delete of the channel that stopped the scan, until the scan stops. Toast "Skipped until the scan stops", "Nothing to skip yet" when the radio has no channel to skip, "Not scanning" (and nothing else) when no scan is running. Allowed on a home key like Scan: it is a plain press or long press function | yes | yes |
| Monitor toggle (21) | MONITOR_TOGGLE: what quick tile 5 does, on one key: on an FM channel it latches the squelch open (status line MON) or closes it again, and the latch lasts until the channel changes, as digital monitor does; on a DMR channel it turns digital monitor on or off (toast "Digital monitor on" / "Digital monitor off"); on P25, NXDN, YSF and D-STAR the key only says "FM only" (YSF's own tile 5 is Send GPS). It is not the Monitor key: that one still opens the FM squelch only while held, and the retired values 9 and 10 stay retired. Allowed on a home key like Scan: it is a plain press or long press function, and works in the VFO too | yes | yes |
| Talkaround/Rev (22) | SPLIT: on a duplex channel, repeat, talkaround, reverse (FM only) and round again, for now ([radio-features.md](radio-features.md) 6.3). Toast DIR, RVS, RPT, the status strip's word (DIR or RVS). "Not used here" on a simplex channel and in the VFO; nothing while transmitting. Never saved: when it is the only temporary change Home's hint is the normal one and Hold OK says "Nothing to save". Allowed on a home key | yes | yes |

POWER, ZONE_UP, ZONE_DOWN, SCAN, SCAN_SKIP, MONITOR_TOGGLE, SPLIT, CALL_BACK, HOME_ZONE, COPY_VFO, VFO_TOGGLE and TALK_LABEL do the same on a press and a long
press and work on any screen. LOCK also gets through while the keys are locked, to unlock them. TALK_TARGET opens the picker on
a long press too. A monitor key given a press of its own loses its hold: its long press is nothing until set. A Monitor press with a hold
function: the input engine sends DOWN, the LONG (value 1) at the threshold and UP (value 1 when the LONG ran); the
radio core then doesn't toggle digital monitor (RREQ_MONITOR 2), and the UI drops the LONG on every other mode.

Tone burst uses both edges of the press key and suppresses its long-press function. A tap sends 1 s; a longer hold
sends until release. Timing, PTT interaction and refusals are in [radio-features.md](radio-features.md#33-roger-beep-and-1750-hz-burst-config_fm_tx_tones).

Storage: the open-firmware codeplug's ten quick-key slots (EEPROM 0x7524, 2 bytes LE each,
`open-firmware-cps.md` 7.2). Slot 0 is the marker 0x4B02 ("K", layout 2); slot 1 + k is role k, its press in the low
byte and its long press in the high byte, for 9 roles. Layout 1 (marker 0x4B01: slot 1 + 2k role k's press, slot 2 + 2k
its long press, 3 roles) is still read; the first change rewrites it as layout 2 with its roles kept. Without either
marker the slots are another firmware's and every key is the board's; the first change clears them and writes the
marker. A value that isn't a `keyfn_t`, or isn't allowed in its
slot (monitor on a long press, emergency on a press), reads as Default. The values are append-only (gotchas 9.11).

**Home keys.** A board may also list keys the menus need but that are printed as programmable keys (arrows printed P1,
P2): `board.home_keys`, `home_key_names`, `home_key_count`, up to `KEYASSIGN_HOME_KEYS` (4). Their roles follow the
side keys (`side_key_count + i`), in the same slots and Settings > Keys rows. A home key with a function in either slot
sends `ACT_HOME_KEY_1 + i` on a press and a long press (`keyassign_build_home`, repeat kept). The UI turns that back
first thing (`ui_svc_home_key`, `keyassign_home_event`): on Home (the bottom of the stack, no frequency being typed)
the slot's function, or the key map's own action for Default, nothing for Nothing, and a long press's repeats send
nothing once it has a function; on any other screen the key map's own action, so the arrows keep working in the menus.
Monitor and Tone burst need raw edges, and Emergency the 1.5 s hold the input engine gives only a key whose long action
is Emergency (a home key's long action is its home key action, so its hold would fire at the ordinary long press). None
of the three can go on a home key (`keyassign_home_allowed`): Settings skips them and a slot holding one reads as
Default. Settings shows Default as what the key does on Home ("Prev zone", "Next zone").
With dual watch on, Home's arrows stay the zone keys and move the selected channel to another zone when the key map
has an A/B key (`ACT_AB`), which switches A and B; without one they pick A or B. A home key left at Default does the
same as its arrow.

Both places edit the same slots, so there is one copy:

- Settings > Keys (rows SK1, SK1 hold, SK2, ...: a pair per role, named by `side_key_names`): the change applies at once
  (`keyassign_build`, then `input_set_keymap`, which the input task takes when no key is held) and a storage job
  writes the slots. A failed write shows "Couldn't save the keys: for now only". Rows past `side_key_count + home_key_count` are left
  out of the list.
- The codeplug (a CPS or TFTP write): `ui_svc_keys_poll` reads the slots again when `codeplug_serial()` changes and
  rebuilds the key map. qdmr has no editor for them; a CPS that writes back an old image brings back its keys.

## 4. Data other packages own

The UI asks through `ui_svc.h`. Each call has a weak definition in `ui_svc_stub.c` that behaves as "not in this
build" (screens dim what isn't there and say why on SELECT); the owning package's strong definition replaces it at
link time. `ui_svc_features()` ORs the bits each package reports.

| Calls | Owner | State in this branch |
|---|---|---|
| `ui_svc_talk_to` temporary / default | dmr-voice (radio core) | `ui_svc_radio.c`: `radio_req_dmr_target`, `radio_req_dmr_target_clear` |
| `ui_svc_talk_to` permanent (`ui_svc_save_talk_target`), `ui_svc_save_channel`, `ui_svc_setting_get/set`, `ui_svc_feat_storage` | storage-cps | `ui_svc_storage.c`: the channel is rewritten with `codeplug_set_channel` (power, bandwidth, tones; a temporary squelch goes to the default squelch preference); settings are read from where they are kept: the radio core's settings (`radio_get_settings`, saved by the radio core), `settings_t` (brightness, default squelch, hotspot allowed), the data service's answers (`dmr_data_get_settings`); the reply window, mic gain, the reference trim (`ref_trim_ppb`), mic AGC and mic noise reduction (`accent` bits 6-7), auto lock, long press and repeat times, the GPS options, theme, Up/Down on Home, talkgroup name first (`updown_home` bit 7), low battery level, auto power off and the `ui_flags` bits (large text, hint row, message tone, talker alias, PTT when locked, hear all by default, vibrate as an off bit) have `settings_t` fields (appended, settings-store.md); the talk permit and scan stop tones are the radio core's (`radio_settings_t.talk_permit`, `scan_beep`), the emergency tone the emergency service's (`rx_tone`); the call end, TOT warning, battery and TX denied tones are the radio core's (`radio_settings_t.tones_off`), each with a key of the codeplug's settings area that holds over it (`radio_tone_rows`, [codeplug-settings.md](codeplug-settings.md) 3); a set follows the keyed-setting rule (5.2) as a storage job, like the data service's IDs; the privacy key type and key (Settings > Privacy) are key slot 1 of the key store (`privacy_type[0]`, `privacy_key[0]`, `privacy_active`), and a change while privacy is on goes to the radio core at once (`radio_req_dmr_privacy`); only the ones without a field stay in RAM (voice prompts). Both saves run as a storage job on the housekeeping task (`storage_job_post`), not on the UI task: the change takes effect for now at once, the temporary mark goes when the write lands, and a failed write raises `UI_EV_SAVE_FAILED` ("Couldn't save: still for now only"). Save to channel also writes the temporary mode, color code and timeslot |
| `ui_svc_factory_reset` | storage-cps | `ui_svc_storage.c`, as a storage job: `settings_t` back to its defaults and saved, then `storage_native_erase` (the native area, only when it carries the native magic or is already blank; never the open-firmware codeplug, calibration or a foreign region), then a restart (`board.system->reboot`), or a radio core reload where the board can't restart |
| `ui_svc_focus_target` (one-shot PTT to the focused row), `ui_svc_dmr_timeslot`, `ui_svc_dmr_color_code`, `ui_svc_mode`, `ui_svc_hear_all` | dmr-voice / radio core | `ui_svc_radio.c` on the new requests `radio_req_dmr_focus`, `radio_req_dmr_timeslot`, `radio_req_dmr_color_code`, `radio_req_mode`, `radio_req_dmr_hear_all` (radio-features.md, dmr-voice.md). Timeslot, color code and mode are temporary changes (temp bits 0x20, 0x40, 0x80) that BACK on Home undoes and Save to channel keeps; the hear-all latch ends with the channel, a mode change or BACK on Home (not with the call) |
| `ui_svc_privacy`, `ui_svc_monitor`, `ui_svc_vox` | radio core | `ui_svc_radio.c`: `radio_req_dmr_privacy` on the active privacy slot (else the first set one), `radio_req_monitor_latch` (RREQ_MONITOR 3: a press with no release, which the radio core ignores on P25, NXDN, YSF and D-STAR and ends on a tune to another channel or a mode that isn't FM), the `vox` setting (all / off) with `radio_view_t.vox_on` for the tile |
| `ui_svc_emergency`, `ui_svc_feat_ext` | dmr-ext | weak seams: the EMERGENCY key action calls `ui_svc_emergency`, and dmr-ext reports `UI_FEAT_EMERGENCY` through its own strong `ui_svc_feat_ext`; without it the key says "Emergency isn't in this build" |
| `ui_svc_scan`, `ui_svc_scan_skip`, `ui_svc_feat_radio`; scanning state from `radio_view_t.scan` | radio-features | `ui_svc_radio.c`: `radio_req_scan` (toggle, stop, nuisance) |
| `ui_svc_roam` (`UI_FEAT_ROAMING`); roaming state from `radio_view_t.roam` (the Home chip, `ROAM` in the strip, Tools > Roaming, the "Moved to" toast) | radio core (CONFIG_DMR_ROAMING) | `ui_svc_radio.c`: `radio_req_roam` |
| `hostlink_network_mode`, `board.netif->up`: the strip's USB word (`ui_state_t.usb_net`, polled in `ui_app_tick` so a change without a key press redraws): `IP` while USB is a network adapter, and right after it an up and a down arrow standing close (as U+21C5, a phone's data link mark) once the computer has brought the adapter up (the debug link's `usb.net_up`, [usb-network.md](usb-network.md) 1); after SCAN / ROAM / MON, which win while they last; not on screens that merge their title into the strip | host link and the board's netif (CONFIG_USB_NETWORK, CONFIG_HOSTLINK) | direct calls; Tools > USB network uses the first too |
| `ui_svc_beep` | radio-features | `ui_svc_radio.c`: `radio_req_beep(BEEP_KEY)` on every press and long press |
| `ui_svc_apply` (key tones, tone volume, TX timeout, backlight time, battery saver, talk permit tone, mic gain, reference trim, mic AGC, mic noise reduction) | radio-features | `ui_svc_radio.c`: `radio_set_settings`, at start-up and on each change; the reference trim goes to `radio_set_ref_trim` (radio-features.md 6.1); mic gain goes to `radio_set_mic_gain` (2 dB a step, 5 = the board's levels: the board's FM and DMR mic gain where it has `hal_radio_t.mic_gain`, else DMR scales the samples before the vocoder, with a peak limiter; radio-features.md 3.6); mic AGC and mic noise reduction to `ambeVoiceSetEncodeOptions` (tone frames always, plus each option that is on; `dmr-voice.md` 6), and with AGC on the mic gain is step 5 |
| `ui_svc_beep` kinds (key, error, message, battery low) | radio-features | `ui_svc_radio.c`: a table from `UI_BEEP_*` to `BEEP_*` (`BEEP_MESSAGE` is the new-message tone) |
| `UI_FEAT_VOLUME`, `UI_SET_VOLUME` | radio-features | `ui_svc_radio.c`: the feature bit when `radio_volume_soft()` (no knob, a board volume hook); `ui_svc_storage.c`: the step in `settings_t.volume`, and `radio_req_volume` so it is in force at once. The UI side is the volume screen (`SCR_VOLUME`, opened by `ACT_VOLUME`) and Settings > Sound > Volume, both only with the feature (`radio-features.md` 4.2) |
| `UI_SET_DMR_ID` | storage-cps | `ui_svc_storage.c`: the codeplug's own DMR ID (`codeplug_dmr_id`); a set (1..`CODEPLUG_DMR_ID_MAX`) posts a storage job that calls `codeplug_set_dmr_id`, and the radio core takes the new ID when `codeplug_serial()` changes. A CPS read shows it |
| `ui_svc_vibrate` patterns (message, call, emergency), `UI_FEAT_VIBRATE` | radio-features | `ui_svc_radio.c` (CONFIG_VIBRATE): a table from `UI_VIBE_*` to `VIBE_*` for `radio_req_vibrate`; the feature bit when the board has `hal_power_t.vibrate` (`radio-features.md` 4.1). Weak no-op otherwise |
| `ui_svc_ptt_block`, `ui_svc_emergency_active` | input / dmr-ext | `ui_svc_radio.c`: `input_set_ptt_block`; `ui_svc_emergency.c`: `dmr_emergency_state` |
| backlight dim / off | radio-features | `ui.c`: `radio_backlight_pct` (dims on a low battery too); full again on a key, a banner or the emergency screen (`ui_app_take_wake`) and while `radio_view_wakes` (radio-features.md 5.3). A board with a keypad light (`hal_display_t.set_key_light`) has it on only while the backlight is at the set brightness (`batt_key_light`) |
| `ui_svc_msg_*`, `ui_svc_radio_check`, `ui_svc_call_alert`, `ui_svc_poll`, `ui_svc_feat_data` | dmr-data | `ui_svc_data.c` on `dmr_data_api.h`; `ui_svc_msg_delete` is `sms_inbox_delete` |
| `ui_svc_position` | the position service (`ui_svc_position.c`, `position_gps`): the board GPS's last fix and satellite count, false while it is off or silent for a minute | stub (no `CONFIG_GPS`): "No GPS, or it is off"; the GPS settings are dimmed with "No GPS on this radio" on boards without `CAP_GPS` or whose module wasn't heard at start-up |
| USB mode (Tools > USB network) | hostlink | `hostlink_network_mode`, `hostlink_request_usb_network` (with `CONFIG_USB_NETWORK` and `CONFIG_HOSTLINK`) |
| talker alias, private call start | dmr-voice | read from `radio_view_t.dmr`; `UI_EV_PRIVATE_CALL` is not raised by anyone yet |

A request to save channel changes reports the reason when it cannot start: the VFO keeps its settings
automatically, hotspot mode must end first, a stored channel must be selected, or another storage job must finish.
The Home and Quick save keys and Actions > Save to channel use the same messages.

Auto power off is the UI's: `ui_app_power_off_due()` turns true after Settings > Power saving > Auto power off without use
(keys, RX, TX, scan and hotspot count as use), with a banner and beep one minute before; the housekeeping loop
(core/app) then powers off as for the knob, except that if the power is still on 2 s after releasing the latch it
latches again, cancels the radio core's power off (`radio_req_power_off_cancel`) and raises `UI_EV_POWER_OFF_FAILED`
("Couldn't switch off / Turn the knob off"). The low battery warning is the UI's too: a banner (and the low beep
while the radio core's level is still OK) at Settings > Power saving > Low battery warning, repeated every 5 minutes, reset
3 % above it.

Inbound events go through `ui_notify()` (a ring of 4, safe from any task) or, for packages the UI polls, through
`ui_svc_poll()` once per UI pass. They become banners for 8 s: message received, delivered / not delivered, call
alert, alert answered, radio check answered (with the round trip) or not, private call, emergency, hotspot started.
A zone share offer's banner has no timer (`ui_banner_t.hold`): it stays over every screen until CONTEXT opens it, BACK
(on any screen, before anything else) hides it, the offer screen opens from Tools, or the offer ends ([zone-share.md](zone-share.md) 5.2).

## 5. Build switches

| Switch | Default | Off |
|---|---|---|
| `CONFIG_UI_SETTINGS` | y | the Settings menu is left out (about 5.3 KB, `docs/feature-matrix.md`); settings keep their stored values and are set with qdmr; Settings shows one row saying so, Find finds no settings |
| `CONFIG_DIAG` | y | no diagnostics page (Tools has no Diagnostics row; Roaming moves up to 7) |
| `CONFIG_FONT_XL` | n | the 16x32 font for 240 px and wider displays |
| `CONFIG_FONT_AA` | n | the bitmap fonts (Spleen) on color panels; on, the sizes from 6x12 up are anti-aliased (JetBrains Mono Bold, coverage 0..3 a pixel, blended with what is under them; `gfx.c`). Mono radios leave it off. On a 4 bpp panel (every color board) the edge grays share the 16 palette entries with the screen's own colors; a screen that already uses many colors loses some of them, and some font sizes or colors can then be slightly harder to read |
| `CONFIG_FONT_BIG` | n | on (needs `FONT_AA`), the 240 px class draws lists, labels, the status strip and hints in a 9x18 font instead of 8x16, and its small print in 8x16 instead of 6x12 |
| `CONFIG_ZONE_EDIT` | = `CHANNEL_EDIT` | a zone's list only goes to its channels: no Add channel, Channel actions or Zone options (2.2). Needs `CONFIG_CHANNEL_EDIT` |
| `CONFIG_CONTACT_EDIT` | = `CHANNEL_EDIT` and `DMR` | no contact editor (2.4): Contacts has no New contact row, Find has no Create contact row and Save as contact stays dimmed. Needs `CONFIG_CHANNEL_EDIT` and `CONFIG_DMR` |
| `CONFIG_GPS_SKY` | = GPS and APRS | Tools > Position is a page of text instead of the GPS screen (2.3) and the satellite sentences aren't read (about 5.2 KB, 176 B of RAM) |
| `CONFIG_LANG_ES` | y | Spanish is listed dimmed in Settings > Display > Language (2.5); without any language the lookup and the fonts' Latin-1 glyphs are left out |
| `CONFIG_UI_COLOR` | y (n on a board with a monochrome panel) | Settings > Display has no Theme, Highlight color or Filled status bar row and the screen keeps the dark theme's colors (about 600 B). For radios whose only screen is monochrome |

Screens for features that are off (`CONFIG_DMR`, `CONFIG_HOTSPOT`, `CONFIG_VFO`, `CONFIG_SCAN`, data features) are
left out or dimmed with the feature. Some radios' default images have only a few KB free (`docs/feature-matrix.md`); the UI was about 50 KB when last measured (`gfx` + fonts about 11 KB, screens and behavior the rest). The frame buffer (40 KB by default) bounds the display: 240x320 at
16 bpp renders only in the simulator, which overrides `GFX_FB_BYTES` and `GFX_MAX_ROWS`. Every color board builds the 16-color frame buffer instead
(`GFX_INDEXED`, bpp 4): 37.5 KB at 240x320, 9.6 KB at 160x120 and 10 KB at 160x128, against 150, 37.5 and 40 KB at
16 bpp. A mono board sizes the buffer to its panel (128x64 at 1 bpp is 1 KB). Drawing still takes RGB565 colors, and
`gfx.c` keeps a 16-entry palette of the ones on the screen. An entry gets a new color
only once nothing drawn since the last clear uses it; anti-aliased edges never take the last 4 free entries and
otherwise get the nearest color already there. The debug link's screen captures read it as RGB565; `/api/screen.bmp` sends the indexes with the palette.

With `CONFIG_NET_WEBCTL` the web control page keeps a copy of the screen (`docs/spec/tcp-services.md` 5.1).
`gfx_flush` marks each row it sends the panel, and `webctl.c` sends the marked rows and unmarks them. The UI task
calls `gfx_frame_begin` before it draws and `gfx_flush` ends the frame, so the host link task, which runs above the UI,
reads rows only between frames (`gfx_frame_idle`).

`gfx_flush` finds the rows that changed by a 32-bit FNV-1a hash of each group of 4 rows (`HASH_ROWS`, a divisor of
`GFX_SEND_ROWS`), and sends a changed group whole, to the panel and to the web control's copy. A change is missed about
once in 2^32. The table takes 4 bytes per 4 rows.

Without `CONFIG_FONT_AA` a screen uses at most 9 colors (the gallery, all 93 screens), so 4 bpp renders it exactly as
16 bpp does. With `CONFIG_FONT_AA` the edge grays add up to 20 colors on the busiest screen (Messages); on 14 of the
93 screens some edge grays and colors are replaced by the nearest palette entry, and some font sizes or colors can be
slightly harder to read. The 160 px boards leave `FONT_AA` off for that reason.

## 6. Debug link

The link section (`docs/spec/debuglink.md`) carries the UI's state for HIL tests: `ui.screen`, `ui.depth`,
`ui.focus`, `ui.count`, `ui.locked`, `ui.banner`, `ui.toast`, `ui.query`, `ui.draws`. Tests check these rather than
pixels, so they hold on any display.

## 7. Host simulator and tests

`tests/host/sim/` runs the real `core/ui` files against a simulated board (any display geometry, any of the key
maps K full keypad, M navigation keys, V a mobile's front panel with a hand-mic keypad, F few keys, P that front
panel alone), radio core, the usability-test codeplug (3 zones,
40 channels, 30 contacts) and the services of section 4.

```
make -C tests/host run-ui                                      # gfxTest, uiFlowTest, the layout check
make -C tests/host ui-gallery                                  # docs/ux/screens/<class>/<screen>.png, sheets/<class>.png
make -C tests/host ui-sheets GEOM=128x64                       # contact sheet only, tests/host/out/sheets/
tests/host/uiSim --geom 160x120i5 --script "ok 4 down ok expect:zone=1" --out zone.png --scale 3
```

The gallery draws a color page (Home with its filled status bar, the Channels list) once more in each highlight color
`UI_GALLERY_COLORS` names, as `<screen>__<color>.png` right after the page, on color displays only; screens that only
differ in color (`home_plain`) are left out at 128x64. The list is set in
`.github/workflows/ui-gallery.yml` (`docs/dev/ci.md`), and `make ui-gallery` reads it from there. Home (filled and plain
status bar), RX, TX, the Channels list and Settings > Display are also drawn in the light, high-contrast and night
themes, as `<screen>__light.png`, `<screen>__high_contrast.png` and `<screen>__night.png` (color displays).


Geometries: `160x120i5` (160x120 visible, 5 px inset left and right), `160x128` (both 160 px classes render through the 4 bpp frame buffer, as the boards do),
`240x320i10x5` (16 colors, insets 10 px left and right, 5 px top and bottom), `128x64` (mono), `240x320`, `320x240` (landscape, 16 colors),
`220x176` (16 colors, the 160 px class's fonts), or any
`WxH`, `WxHiN` (inset N all round), `WxHiNxM` (N left and right, M top and bottom), `WxHm` (mono). The 240 px classes
draw the anti-aliased fonts (`CONFIG_FONT_AA`), and `240x320i10x5` and `320x240` the larger text too
(`CONFIG_FONT_BIG`); the others the bitmap ones. Script tokens:

| Token | Meaning |
|---|---|
| `up down left right ok back quick ctx 0..9 tt mon user1..user4 emerg enc+ enc-` | a short press (counted) |
| `long:<key>` | a long press (counted) |
| `ptt`, `ptt:<ms>`, `pttdown`, `pttup` | PTT (counted) |
| `mondown`, `monup` | the monitor key held, then released (FM: the squelch held open) |
| `color:<name>`, `strip:on\|off` | Settings > Display > Highlight color (`red orange yellow teal light_blue purple pink default`) and Filled status bar, set directly |
| `wait:<ms>` | time passes |
| `rx:<src>,<dst>,g\|p[,name]`, `rxend`, `call:<src>,<dst>,g\|p` | a DMR call heard |
| `msg:<src>,<text>`, `alert:<src>`, `emergency:<src>`, `privcall:<src>`, `hotspot:on\|off`, `battery:<pct>` | events |
| `shot:<name>` | save the screen |
| `offfailed` | the auto power off didn't cut the power (`UI_EV_POWER_OFF_FAILED`) |
| `worst` | worst-case codeplug content from here on (`sim_worst`: 16-character names, 8-digit talkgroups, 7-digit IDs, channels 985-1024, 80-channel zones) |
| `power:<n>` | the radio's power level index |
| `expect:<key>=<value>` | check: `screen focus depth count zone pos vfo freq mode tx txid txpriv talk locked query banner toast power sq ts cc temporary writes checks sent text scanning privacy hearall monitor hotspot beeps radio_tot radio_backlight beep pttblock poweroff wake usbnet set<id>` (`wake` 1 when a banner or the emergency screen asked for the backlight since the last check, `beep` the last beep kind, `set<id>` a setting's stored value; `_` = space, `*` = anything) |

`uiFlowTest` runs every task flow of `task-flows.md` with the press budgets of `usability-tests.md` on four display
and key map pairs (K at 160x120i5, M at 128x64, V at 128x64, K at 240x320) plus the few-key fallbacks and the
front panel alone (P at 128x64: no digits, the panel's key names in the hints).
A crawler then visits every reachable screen and checks the rules that hold everywhere: BACK leaves every screen, long
BACK reaches Home, long QUICK locks on Home and nowhere else, long CONTEXT opens the talk target picker on a DMR channel, the status strip is drawn (except About while idle),
PTT shows TX, and every field-use screen is at most 3 presses deep. The crawler runs with K, M, F and P. The About check scrolls the page to its end at
every display class and fails if any text was shortened.

`uiSim --ellipsis [GEOM]` lists every text shortened with a middle ellipsis on the gallery screens and the settings
pages (lists scrolled through): `gfx_text_fit` reports each one through `gfx_fit_trace` in host builds
(`GFX_FIT_TRACE`). Use it after changing wording or layout.

`uiSim --layout [GEOM]` (run by `run-ui`, so CI) is the layout check: the gallery screens, the settings pages and the
worst-case screens at every geometry, with ordinary and worst-case content. `gfx_draw_trace` (host builds) reports
every text, fill and clear with its rectangle; the check fails on a text outside the safe area or cut by its clip box,
overlapping texts, words with no space between them, a box over part of a text, an overlay cutting a line in half, an
invisible text (its cells one color after it is drawn), and a middle ellipsis with ordinary content
(`docs/ux/wireframes/README.md`). On color displays it runs in every theme. `RFOUNDRY_LAYOUT_SHOTS=DIR` saves every screen
checked.

HIL: `tests/hil/test_ui.py` (`tests/hil/README.md`) replays the main sequences on the radio over the debug link.

## 8. Decisions and open points

- Task flow 12 budgets 3 presses into the VFO, but flow 2 opens Zones on the current zone (so a zone two away is
  2 presses); the VFO row is first, so entering it takes 4 (OK 4 Up OK). The test uses 4; the owner decides.
- Power on radios with many levels: the Quick tile cycles three presets (low, the board's default, highest); the full
  list is in Settings.
- Long BACK on Home no longer opens diagnostics (P3: one meaning per key); they are in Tools 7. The firmware boots
  into Home.
- The long-press and key-repeat times are stored in `settings_t` and handed to the input layer (`input_set_timing`,
  clamped to 200..3000 ms and 40..1000 ms); auto lock locks the keys after its time without a key press (counted on
  Home and in menus alike; injected keys count). A key map with neither QUICK nor BACK (side keys only) is never
  locked by auto lock, since no key there unlocks it; a side key set to key lock still locks and unlocks.
- Mic AGC and mic noise reduction are the vocoder's (DMR only). Each is dimmed ("Not on this radio") when the board's
  vocoder lacks the option (`hal_vocoder_t.options`), and in a build without DMR. While Mic AGC is on, Mic gain shows
  "AGC", is dimmed, OK says "Mic AGC sets the level"
  and the gain is step 5, the board's levels (FM too on a radio whose board sets the gain).
- Mic gain acts on FM and DMR where the board sets it in its audio path (`hal_radio_t.mic_gain`), else on DMR only,
  in software before the vocoder with a peak limiter (radio-features.md 3.6). The
  GPS options are stored but act on nothing (no GPS owner); they are dimmed on boards without `CAP_GPS`.
- Freq trim (Advanced, the last row: Up from the top) is shown only on a radio whose board has `hal_radio_t.ref_trim`
  (`UI_FEAT_REF_TRIM`). The row shows the trim in ppm and opens the Freq Trim page (`freq-trim`, section 2).
- Voice prompts are dimmed ("Voice prompts aren't built yet: no recorded speech").
- Theme switches the color palette (dark, light, high contrast, night). Night is four shades of pure red on black
  (red 255, 176, 112, 56; green and blue 0), for eyes adapted to the dark: the meanings other themes give hues take
  brightness and their word instead (P5). Text, TX, warnings, the focus and the filled strip are the brightest red,
  with black text on them; RX, privacy and secondary text the next; separators and dimmed rows the third; the darkest
  is only a background (the IDLE pill, whose word is the brightest red, and the hint row). Night ignores Highlight
  color, whose row is dimmed ("Night theme: red only"), and draws the GPS systems in the text color, as a monochrome
  panel does. The boot splash is drawn before the settings are read and keeps its colors in every theme. Highlight
  color (Default, Red, Orange, Yellow, Teal, Light blue, Purple, Pink) and Filled status bar
  (Settings > Display, `settings_t.accent`) are for color displays
  too. On a 1 bpp display the three rows are dimmed ("Colors are for color screens"); a build without
  `CONFIG_UI_COLOR` (section 5) has no such rows. A color other than
  Default is the list and tile focus (with black text) and Home's channel number (on the light theme the number stays
  the text color: the light shades don't read on white). The filled bar (on by default) is reverse video: the status
  strip's background in the color (light gray with Default, white in the high-contrast theme, red in night), its text and icons
  black, the IDLE pill inverse on it; RX, TX and NO TX keep their own pill colors and words (P5). On it the pill is the strip's full height (a one-cell
  pill left a line of the strip's color under it) against the bezel, its corners rounded by two pixels. Left of the
  pill's middle the strip is the screen's background, so no strip color shows beside its left end. On the right a
  one-pixel black edge follows the curve: the pill colors are close in lightness to the strip colors, so hue alone
  would not separate them. The strip's unlit signal bars are gray (dark red in night). High contrast has no gray, so it
  draws only the lit bars, over a one-pixel line in the strip's text color that stays when there is no signal.
  Warnings on the strip (SCAN, MON, ROAM, unread messages, the lock, a low battery) keep
  a color: a dark shade picked per strip color, dark amber where it reads and dark blue on red, orange and pink, at
  least 5:1 on its strip after RGB565 rounding. The shades are light so black
  text reads on them (at least 7.5:1 after RGB565 rounding); the red is lighter and pinker than TX's red, and there is
  no green, which would hide the RX pill. Gallery: `home_dmr*`, `home_plain`, `channels*` (section 7).
- The VFO has a mode of its own (`dmr-voice.md` 2.1). The Mode tile (tile 4 in the VFO only) switches it FM / DMR ("VFO: DMR", no "for now": it is kept), and in a build with only one VFO kind the tile is dimmed ("VFO: one mode in this build"). On a channel tile 4 is "To VFO" (`dmr-voice.md` 2.2): it copies what is in effect on the channel to the VFO and opens it on Home ("Copied to VFO"); a channel the VFO can't hold is refused with a toast. A channel has no temporary mode change any more. In DMR the quick menu is the DMR one: Timeslot, Color and Talk to change the VFO's own settings, with no dot on Home. The talk target picker lists the VFO's current target first ("Current"); both OK and hold OK keep the target for the VFO.
- The privacy key types are named by key size with the key's range, "8-bit (1-255)" and "16-bit (0-65535)"; where the
  range doesn't fit beside the row's label it drops out ("16-bit"), so the label stays whole. The key is typed in
  decimal. Number rows take typed digits; a value outside the range or between steps is refused with the
  range. Only key slot 1 is reachable from the menu.
- Switching USB to network has no confirmation (P7: reversible); the info page says what stops and how to get back.
- A failed message isn't kept for a retry: the banner says "Not delivered: send it again".
- Compose offers canned texts only ("OK", "On my way", "Call me", "Can't talk now"), sent in the language in use (2.5); free text is dimmed.
- Deleting a message has no undo. An open DMR message keeps its local inbox ID through new arrivals; display, Reply,
  Call and Delete resolve that ID. An entry evicted from the RAM inbox has no action target; Delete treats it as
  already gone and returns to Messages.
- Save to channel and the permanent talk target write the codeplug as a storage job on the housekeeping task, so the
  UI no longer stalls for the flash write. A permanent target must be a stored contact: a typed ID is set for now at
  once and the job then says "Not a stored contact: for now only". The channel reload retires only the provisional
  target for that save. A later choice on either channel stays in effect.
- One-shot PTT: the row with the focus in the picker or a list is handed to the radio core (`radio_req_dmr_focus`);
  PTT then talks to it once, and the radio follows it for a reply window (the reply time setting, else the
  codeplug's hang time) before going back to the channel's talk target. A channel change, the call ending outside
  the window, Reply cancel or a new manual target end it. When Recent changes while open, it hands the radio the
  target now at the focused row, even if the row number stayed the same.
