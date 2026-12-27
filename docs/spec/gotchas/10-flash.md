<!-- SPDX-License-Identifier: MIT -->

# Gotchas 10: Flash and storage

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**10.2 Place the open-firmware area clear of the radio's own data.** The area on the external data flash keeps the radio's own codeplug and factory calibration untouched; it may overlap a region used for voice recordings:
check before switching back and forth. Never write the
factory calibration sector. A status read needs the chip select, and write enable must be sent before a write.

**10.5 Read many records in one flash read.** On a radio whose SPI flash is polled a byte at a time, a read costs
about 0.15 ms before its first byte. A search or list that read 1024 contacts or channels one by one took 0.2-0.35 s a
key, and fast typing kept the idle task out for 1.8 s. Scans read blocks (`codeplug_contacts_each`,
`codeplug_channel_names_each`), a search by name reads the name alone (`codeplug_channel_name`, `codeplug_zone_name`),
and a scan per drawn row is a scan per frame ([ui.md](../ui.md) 2, [watchdog.md](../watchdog.md) 4).

**10.6 A contact slot with a type above 2 is not empty.** An M17 contact (type `0x86`, [m17-codeplug.md](../m17-codeplug.md) 5)
reads as no contact through `codeplug_contact`, but a scan passes it, and a callback that takes `NULL` for "free" must
take it as used, or New contact overwrites it. A callback that reads `id` must skip it: the field holds address octets.
