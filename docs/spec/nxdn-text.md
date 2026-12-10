<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# NXDN text messages

Enable `CONFIG_NXDN_TEXT` to use experimental Kenwood text messages on a conventional NXDN channel.
It defaults off. Enabling it also enables `CONFIG_NXDN_DATA` unless explicitly set, and explicitly turning the
transport off with text enabled is a configuration error. Kenwood calls the user-facing feature **Short Message**.
The captured text uses a conventional Data Call on UDCH. See the [shared transport](nxdn-data.md).

## Format and addressing

One clear simplex capture contained the two bytes `83 00` followed by the exact known 11-byte ASCII
message. The current profile uses that prefix and one to 100 printable US-ASCII bytes, preserving
leading and trailing spaces. The reported length includes the prefix. There is no terminator.

**Messages > Write** uses the active channel's destination. Sending from a contact uses its group or
individual ID. Replies target the sender's individual ID. Group AllCall and configured special groups
use the transport's normal group rules. The inbox combines DMR and NXDN messages in four RAM entries.

## Shared interfaces

The radio task adds the prefix and calls `radio_sm_nxdn_data_ex()` with ten header-delay frames and a
TX ticket. The countdown matches the observed Kenwood simplex burst. The task polls
`radio_nxdn_data_take_tx_result()` for that ticket. **Sent** means successful local burst completion.
**Failed** covers refusal, abort, or a local transmit failure.

The UI task drains the one shared receive mailbox and recognizes the prefix and entire text before
creating an inbox entry. Future feature recognizers use the same dispatch point. Transport checks
and keyed data, when built, apply independently of the text format. Other payload formats produce
no text inbox entry.

For bench transmission see [Debug link, NXDN text](debuglink.md#nxdn-text).

## Verification

Host tests cover typed and canned sends, individual and group addressing through the simulated UI,
reply to sender, and mixed inbox behavior. The opt-in NXDN transmit test checks local completion.
Exact stock-radio text display in both directions on simplex and through a conventional repeater
remains to be verified.
