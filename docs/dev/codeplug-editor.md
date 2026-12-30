<!-- SPDX-License-Identifier: MIT -->

# The Codeplug Editor

The browser tool for editing a codeplug, hosted on the site ([website.md](website.md)). For users it is the recommended
way to edit a codeplug ([Programming the radio](../user/04-programming.md)); this page is for people who change it.

`site/templates/codeplug.html` and `site/static/js/editor/` make the page (`codeplug/index.html`).
`site/static/js/codeplug/` holds what doesn't depend on the page, so the Tools page, the flasher and the tests can
use it too. Both are plain ES modules that also run in Node. The user's view is in
[Programming the radio](../user/04-programming.md#the-codeplug-editor).

| Module | Does |
|---|---|
| `codeplug/image.js` | The codeplug as one flat image, file offset = the STM32 wire address ([open-firmware-cps.md](../spec/open-firmware-cps.md) 7.1), as `tools/cps_client.py` and backups store it. Keeps every byte the editor doesn't decode |
| `codeplug/unused.js` | Erases the parts of an image that hold no record, and another firmware's passwords, for a saved file or a report ([channel-modes.md](../spec/channel-modes.md) 8) |
| `codeplug/fields.js` | Field encodings: BCD frequencies, IDs and tones, 0xFF-padded names, 24-bit locations |
| `codeplug/records.js` | Each record decoded into a plain object and encoded back. An encoder writes only the fields it owns, so vendor bytes survive an edit |
| `codeplug/model.js` | The editing model. References are the records themselves, so a delete or renumber can't leave one pointing at the wrong record. `encode()` rewrites only changed records: an unedited codeplug round-trips byte for byte. `validate()` returns the Problems list |
| `codeplug/iddb.js` | The DMR ID database, format N (7.5): area 1, then area 2 up to the radio's end |
| `codeplug/csv.js` | Tables as CSV (RFC 4180): fixed English headers, references by name, import matched by number then name |
| `codeplug/chirp.js` | Imports and exports FM, NFM and air band AM in CHIRP CSV files. Import replaces the channels and zones |
| `codeplug/chirp_img.js` | A CHIRP `.img` of one radio model: the memory layout learned from an image and the CSV CHIRP wrote from it, never from CHIRP's source. Gives rows to the CSV reader. A model is added by learning its layout the same way; the footer names the model, and any other is refused ([layout](../spec/hardware-uv5r-chirp-image.md)) |
| `codeplug/yaml.js` | The YAML subset qdmr writes: block and flow maps and lists, quoted values, `!default` tags, comments. Anchors are refused |
| `codeplug/qdmr.js` | qdmr YAML to the model and back ([qdmr-yaml.md](../spec/qdmr-yaml.md)), with notes on what each side can't hold |
| `codeplug/merge.js` | Another codeplug merged into the open one ([Merging](#merging)): a plan, then its application |
| `codeplug/mergesource.js`, `partstream.js` | The codeplug to merge, from a file or a web address, whole or in parts ([qdmr-yaml.md](../spec/qdmr-yaml.md#7-parts-of-a-codeplug)) |
| `codeplug/detect.js`, `codeplug/stock_tyt.js` | Telling the open-firmware layout from a vendor codeplug, where a dump holds it, and converting a vendor one to the editing model ([codeplug-stock-tyt.md](../spec/codeplug-stock-tyt.md)) |
| `codeplug/stock_baofeng.js` | The same for a paged vendor codeplug in an HR_C7000 radio's data flash (spec in the radio's own `<id>-stock-codeplug.md`) |
| `codeplug/g77.js` | Reads the OpenGD77 CPS's `.g77` files into the editing model ([codeplug-g77.md](../spec/codeplug-g77.md)) |
| `codeplug/channelmodes.js` | The channel-mode layer ([channel-modes.md](../spec/channel-modes.md)): channel tags, systems and their entries and secrets, radio-wide mode settings, their validation. Knows no mode: records of a kind, type, class or setting it doesn't know are kept byte for byte |
| `codeplug/modes.js` | The registry of kinds and system types, the same rows as `core/codeplug/codeplug_modes.h` (`tools/check_modes.py`), each with its mode module and the firmware feature that runs it |
| `codeplug/mode_t3.js`, `mode_p25.js` | Mode modules: a kind's parameter block, a type's block, entry classes and secret, as fields the forms show ([adding-a-mode.md](adding-a-mode.md)) |
| `codeplug/modebytes.js` | Little-endian helpers and the name check (channel-modes.md 2.2) for mode modules |
| `codeplug/transport.js` | How the page reaches a radio (below) |
| `codeplug/fakecps.js` | A simulated RadioFoundry radio: VERSION, CPS reads, sector writes and `C 5`, writes refused outside the codeplug as the radio refuses them |
| `codeplug/fastlink.js` | The fast codeplug protocol ([cps-fast.md](../spec/cps-fast.md)): block CRCs, LZ4 reads and pipelined writes |
| `codeplug/iddb.js` | The DMR ID database in format N and format C ([iddb-compact.md](../spec/iddb-compact.md)): write, read, convert, size |
| `codeplug/sources/` | Contacts sources: `radioid.js` (RadioID.net's `user.csv` and API), `regions.js` (generated region names), `output.js` (users to the ID database or contacts) |
| `editor/app.js` | The page: tabs, the file menu, radio read and write, the draft |
| `editor/grid.js`, `views.js` | The table (in-place edit, sort, filter, selection, keyboard) and each record kind's columns, form and membership editor |
| `editor/undo.js` | Snapshots of every table's order and every record's fields |
| `editor/modesview.js`, `modefields.js` | The Systems tab, its dialogs (system, entries, key) and the Radio tab's mode settings; the fields a mode module declares turned into form fields |
| `codeplug/open.js` | What an opened file holds and the image in it: the one opener of the editor and the Tools page. It leaves out the radio's settings ring and journal, which can hold keys ([Codeplug files](#codeplug-files)) |
| `editor/files.js` | What Save writes, `codeplug.bin`, and the draft in IndexedDB |
| `editor/extensions.js`, `parts.js` | Optional parts register their Save items, table actions, toolbar buttons, text file openers and DMR ID Database views. `parts.js` lists them, so a part is added without touching `app.js` |
| `editor/csvpart.js`, `qdmrpart.js`, `chirppart.js`, `contactspart.js`, `mergepart.js` | The CSV, qdmr YAML, CHIRP CSV, RadioID and Merge parts |

Add `#sim` to the page's address to read and write a simulated radio (`fakecps.js`), `#sim-compact` for one that
reads format C ID databases, `#sim-modes` for one whose features report every channel mode in the registry. Append `&release=vYY.M` for a radio that runs that release, or `&git_time=N` for a build
of a commit from that time, which brings up the update notice when `releases.json` lists a newer one.

After a read, the radio is offered the newest release for its board from `releases.json` when that is newer
(`updateFor` in `flasher/version.js`). A radio that runs a release (`release=` in VERSION) is compared by release name,
and is offered pre-releases only when it runs one. Any other build (a developer's, one from a version link) is
compared by commit time (`git_time=` against the release's `git_time`) and is offered only final releases. Firmware
from before `git_time=` that isn't a release gets no offer. The dialog lists what the editor gains (`CPS_FAST`,
`IDDB_COMPACT`, when the release has them and the radio doesn't) and opens the installer for the radio. It comes once
per tab for each radio, running release and new release, after the compact database offer when both apply.

## Codeplug files

The editor and the Tools page take the same files, because both open them with `openFile` (`codeplug/open.js`). A file is
told by the records in it, never by its size: a saved codeplug ends with its DMR ID database, so its size varies. The
editor also goes by the extension of a text file (`.csv`, `.yaml`).

| File | Where the codeplug is |
|---|---|
| A saved codeplug (`.bin`), `codeplug.bin` | From 0, the same layout for every radio |
| A dump of the data flash | At the radio's `codeplug.base` in `data/radios.json`. The file doesn't say which radio it came from, so `locate` (`codeplug/detect.js`) tries every base in the registry and takes the one with the most open-firmware records |
| A backup bundle | At the base of the board the bundle names, in the part that holds its data flash from 0 (`spi-flash`, `c7000-data`) |
| A CPS file (`.g77`) | The whole file, 128 KB in a layout of its own. Tried after every other format, and refused when a value doesn't fit ([codeplug-g77.md](../spec/codeplug-g77.md) 3) |
| A dump of an SPI NAND (`nand.bin`) | Not supported: the firmware's sector map moves the sectors, and a backup bundle's part is refused. Read the radio, or save from the editor |

A data flash can hold a stock codeplug at 0 and RadioFoundry's at another base. A backup gives the one of the firmware
the radio ran. A plain dump gives RadioFoundry's when it has any channels, zones, contacts, lists or a callsign with a
DMR ID, else the stock one. A stock TYT-family codeplug is weighed against RadioFoundry's at the same
address ([codeplug-stock-tyt.md](../spec/codeplug-stock-tyt.md) 2).

"Blank" from `classify` means only that no records were found. A codeplug that holds only settings, such as a DMR ID or
boot text, is still found (`hasSettings`). A file with nothing in it is opened as an empty codeplug when its size is one
the editor saves. Any other, such as an erased chip's dump or a backup of one, is refused.

Both pages load the registry with `loadRadios` (`codeplug/registry.js`). When it can't be loaded, a dump or backup that
needs it is refused with a message, because the codeplug at 0 may not be the one the radio uses.

A new radio needs nothing here: its base comes from its flash map (`tools/boards.py` `Board.codeplug()`).

## Merging

`planMerge(mine, theirs)` works out a merge of two editing models without changing either, so the page can show it and
plan again when the user changes a choice. `applyMerge` carries it out in one undoable change. Any format that opens
into a model can be merged.

A zone can be brought up to date instead of added (`findUpdates`, and `planMerge`'s `update` and `drop`). The changed
channels are copies in the plan's `changed`, so nothing is altered until `applyMerge`. `updated()` decides what the file
may change: the repeater's data, never the user's own choices, and never from receive only to transmit or from
encrypted to clear.

The merge knows no mode. A system type's module says how two systems of the same identity combine:
`mergeEntries(mine, theirs)` returns the entries mine lacks, or null when they are different systems after all. A type
without it always comes in as a new system, except a `conventional` one, which only holds keys and is matched by them. A
new kind needs nothing: channels are compared by the module's `encode`.

## Transports

A transport has `identify(radios)`, `read({iddb, progress, signal})`, `write(image, current, {progress, signal})` and
`close()`. Addresses are image addresses; the transport adds the radio's base on the wire. `cps-serial` is the only one
today: the open-firmware CPS ([cps-protocol.md](../spec/cps-protocol.md) 2) over the radio's USB serial port or the
programming cable (Web Serial). It identifies the radio by the board name the debug link reports, matched against
`codeplug.names` in `data/radios.json`. The registry (`tools/boards.py` `Board.codeplug()`) fills that entry from the
board's flash map: the base (the CPS address offset, nonzero on some radios), the end of the room for the codeplug and ID database, and whether
the radio has a TFTP staging area. The radio can say it has less room: the fast protocol's image end, or a memory
chip smaller than the board's usual one (the radio info's flash part id, `flashBytes`); `tr.end` is the smallest of
the three, and the ID database is sized for it. A radio whose STORAGE INFO answers unavailable has no settings region
(a chip too small for the board's flash map): it stores no codeplug and refuses every codeplug write, so `identify`
stops with `no_storage`, which says so, before anything is read. A read takes the ID database's header first
(`readIddbHeader`), then the codeplug's regions and the database in one pass, so one progress bar covers it. The
database's size and the last read's speed (a guess on a radio's first read) give its time: at `IDDB_ASK` (20 s) or
more the editor asks before reading. A skipped database stays out of the model (its header erased there, kept in `S.conn.image`), so no write
touches it; the DMR ID Database tab reads it later into the model, or removes it unread (the erased header then goes
with the next write). It also removes a header `iddb.readHeader` doesn't take (`iddb.unreadable`). A write whose
database runs past the radio's room (`transport.end`) stops before planning and offers `fitIddb` (cut to fit, its own
format) or, for a format it can't read back, removal; the write then starts again. A write compares with the
radio and sends only the changed bytes inside the codeplug's regions, never whole sectors, since a sector can hold the
radio's own settings (0x6000). It verifies, then ends with `C 5` so the radio reloads the codeplug without a restart.

The radio's bytes a write compares with (`S.conn.image`) belong to one radio. A programming cable stays open while the
radio on it is swapped, so before every read and write the page asks `who(radios)`: the board again and the chip UID
(INFO_CHIP). A different UID, or none, drops the image and the write reads the radio first. `keepFor(want, have, base)`
copies the radio's name, DMR ID and boot text (`IDENTITY`) into the image it writes, for one codeplug written to
several radios. `keepUnitIds` does the same for the radio-wide P25 and NXDN unit IDs, which are records of the settings
area: a radio without one gets none, so no radio takes over another's ID. A field edited since the codeplug was opened,
read or last written (`model.opened`, which `written` moves after each write and a draft keeps) is written as edited. A settings area with no room for the
radio's unit IDs keeps the file's (`unitsFull`), and the dialog says so. The dialog shows the unit IDs the radio
transmits (`unitIdsSent`): its own, else the DMR ID, else the shared NXDN default.

A browser can't reach the radio's UDP port or its http server (see USB network mode above), so for a radio in USB
network mode the editor saves `codeplug.bin` for `tftp put` instead.

A radio that lists `CPS_FAST` in its features is read and written with the fast protocol (`fastlink.js`) on the
same port: SUMS compares 4 KB blocks by CRC, so a read with a cached image moves only blocks that differ, and a
write sends only changed blocks, LZ4 coded. The codeplug goes in one staged session when it fits the staging area.
The ID database goes in its own direct session, its header block first with the header erased and again last.
Blocks the radio refuses as out of range fall back to CPS sector writes; `tr.noFast` turns the protocol off.

The ID database is kept as records and written in the format the radio reads: format C when it lists
`IDDB_COMPACT`, else format N. A format N database read from a radio that reads C is offered for conversion; a format
C database written to a radio that doesn't is converted to N, with a warning when records don't fit.

APRS records are similar: a radio that doesn't list `APRS_CPS` gets them in our earlier form, except one it already has
in the CPS's form with the same frequency (`aprsForOlder`, [open-firmware-cps.md](../spec/open-firmware-cps.md) 7.3.8).
Only the bytes sent are converted: the model and saved files hold the record as the editor encodes it for any radio.

## RadioID.net

RadioID.net's API sends no CORS headers. `radioid.js` tries a request directly, then through a public CORS proxy
(`PROXIES`), until RadioID allows the site's origin. The user's own API key (optional) is sent only on direct requests
(`X-API-Token`), never through a proxy, and is kept in the browser's `localStorage` with the user's choices. Pages
come 200 users at a time, one request after another. Larger selections use a `user.csv` the user downloads. No user
data is in the repository or on the site: `regions.js` holds only country and state names
(`site/rfoundrysite/radioid_regions.py`).

## Tests

`site/tests/codeplug.test.mjs` checks the decoder and encoder against the radio's own codeplug code: `fixtures.py`
builds `tests/host/cpsSim`, stores a populated codeplug, and records what the radio reads back (`--detail`). The JS
decode must match it, and the encode must store what the radio then reads. `csv.test.mjs` covers the CSV round trips and
import problems; `sources.test.mjs` covers the RadioID parser, the API client against a fake `fetch` (the key never sent
through the proxy), templates and outputs. `chirp.test.mjs` covers the CHIRP CSV mapping, its round trip and what it
can't read, and the CHIRP image reader: a made-up image in the documented layout, other radios, cut short images and
receive-only channels. `qdmr.test.mjs` covers the YAML parser, the mapping, round trips and the converters; when
`dmrconf` (qdmr's command line tool) is installed it also encodes an exported file. `codeplugfiles.test.mjs` opens
every kind of codeplug file for every radio in the registry, in the editor and on the Tools page. `g77.test.mjs` covers
`.g77` files in the editor: every imported field, what is left out and what is refused. `merge.test.mjs` covers
merging: every mode in the registry, limits, streams and the dialogs. Nothing reaches the network.
