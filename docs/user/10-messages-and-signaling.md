<!-- SPDX-License-Identifier: MIT -->

# Messages, Call Alert and Radio Check

DMR text messages, call alert and radio check work on DMR channels. M17 text messages can be sent and received on
supported M17 channels. APRS text messages can also be sent over FM on builds with an AFSK transmit path. The
[Radio reference](23-radios.md) says which radios have each path verified; the [feature matrix](../feature-matrix.md)
says which builds include M17 packet messaging (`CONFIG_M17_PACKET`). None of them needs the codec. DMR sending
needs a DMR channel you may transmit on and your DMR ID; M17 sending needs a valid M17 callsign and a
transmit-capable M17 channel or VFO ([M17](24-m17.md#set-your-callsign)); APRS sending needs a valid callsign in
**Settings > My radio**, an amateur APRS frequency and a board with AFSK transmit.

## Receiving a message

When a message arrives, the radio shows a banner with the sender and the first words for 8 s. Press **#** while the
banner is up to open the message. The radio plays a short three-note tone with the banner unless **Settings > Sound >
Message tone** is off. On a radio with a vibration motor it also vibrates twice, unless **Settings > Sound > Vibrate**
is off. A call alert or a private call to you gives one long vibration, an emergency four.

<img src="../ux/screens/160x120i5/banner_message.png" width="200" alt="A message banner">

After the banner, the status line shows "M" and the number of unread messages, and the hub shows "1 new" next to
Messages.

## Reading messages

1. Press **OK**, **2** (Messages). The newest message is first. Unread messages are highlighted.
2. Focus a message and press **OK**. The radio shows the sender, how long ago it arrived and the text. It marks the
   message read.
3. Below the text:

   | Row | Does |
   |---|---|
   | Full message | Shows the whole text on its own page. **Up** and **Down** scroll it, **Back** returns. When the text is too long for the screen, which ends it with "…", or stored M17 text was truncated |
   | Reply "OK" | Sends "OK" to the sender |
   | Reply "On my way" | Sends "On my way" to the sender |
   | Call | Makes the sender the talk target for now |
   | Delete | Deletes the message. There is no undo |

An open DMR message stays selected when another arrives. If the inbox fills and replaces it, Delete returns to Messages
so you can choose another.

**#** on a DMR message opens the actions for its sender. **PTT** in an open DMR message calls the sender. The Call
action is unavailable for APRS messages, whose sender is a callsign. **#** on an APRS message opens a composer addressed
to that callsign. An M17 message shows the sender callsign. When the selected M17 channel can transmit, the open
message offers Reply "OK", Reply "On my way", **Write...** and Delete, and **#** replies to that sender. Otherwise
it offers Full message and Delete; Call and sender PTT stay unavailable. A **[Stored text truncated]** marker means the received text exceeded storage, independently of the screen preview.

<img src="../ux/screens/160x120i5/messages.png" width="200" alt="Messages">
<img src="../ux/screens/160x120i5/message_view.png" width="200" alt="A message">
<img src="../ux/screens/160x120i5/message_long.png" width="200" alt="A long message: the Full message row, and its whole text">
<img src="../ux/screens/160x120i5/message_read.png" width="200" alt="">
<img src="../ux/screens/160x120i5/m17_message_view.png" width="200" alt="An M17 message with truncated stored text">

The radio keeps DMR, APRS and M17 messages in memory. They are lost when the radio turns off. On DMR, it keeps the messages
sent to you, to the channel's talkgroup or its listen list, and to a talkgroup you chose for now.

## Sending a message

1. Open the actions for the person or talkgroup. Press **#** on Home for the last caller, or **#** on a contact.
2. Press **3** (Message).
3. Pick a preset ("OK", "On my way", "Call me" or "Can't talk now"), or choose **Write...** to type your own text.
   Press **OK** to send. Presets are sent in the radio's language (Settings > Display > Language).

<img src="../ux/screens/160x120i5/compose.png" width="200" alt="The message composer">

The radio shows "Sending to ..." and returns to Home. A message to a person asks for a confirmation. When none comes, the radio tries again, in every format. The result
comes as a banner:

| Banner | Meaning |
|---|---|
| "Delivered to ..." | The person's radio confirmed the message |
| "No answer from ...", with "Not delivered: send it again" | No confirmation came. The message isn't kept for a retry. Send it again from the actions |
| "Sent to ..." | A message to a talkgroup has gone out. Talkgroup messages have no confirmation |

With confirmed IP data turned off (`tools/rfoundry_debug.py data ip-settings auto off`), ETSI messages to a person also go
once, with "Sent to".

In **Write...**, use the number keys to enter letters, **#** to switch between ABC, 123 and abc, and **Back** to
delete. A DMR message can hold up to 143 characters. Messages you send aren't stored in the radio.

### Sending over APRS

1. Open **Messages > New APRS message** when APRS is built and your callsign is set. You can also open **Stations heard**,
   select a station and choose **Message** to fill its callsign.
2. Select **To callsign** and enter the recipient's callsign, with an optional
   SSID (for example, `K1ABC-9`). Press **OK** to keep it.
3. Choose **Request acknowledgment** and **Include position** if needed, then pick a preset or **Write...** and press
   **OK** to send. Both choices apply only to this message. APRS messages hold up to 67 characters. Presets use the
   radio's language; accented letters are sent without accents to keep the AX.25 text printable. The radio queues
   the APRS message on the configured FM frequency. "Sending to ..." means queued, not delivered.

**Request acknowledgment** starts on. The radio retries while waiting for a reply. Turn it off for a one-shot message
that needs no delivery confirmation. **Include position** starts off. When on, the radio adds the current GPS, computer
or fixed position as decimal coordinates to the message text. It refuses to send if no position is available or the
text plus coordinates exceeds 67 characters. The position is part of the message body, not a separate position beacon.

The APRS destination is a callsign, not a DMR ID. A new outgoing message replaces one still awaiting an acknowledgment.
Sending is refused if the callsign or text is invalid or the APRS RF path is unavailable. **Tools > APRS** shows the
configured frequency and any blocking reason. Received APRS messages appear in Messages; replies go over APRS.

### Sending and replying over M17

Sending needs a valid M17 callsign ([Set your callsign](24-m17.md#set-your-callsign)) and the selected M17 channel
or VFO able to transmit, not receive-only. A build without `CONFIG_M17_PACKET` ([feature matrix](../feature-matrix.md))
has no M17 text messaging at all, sending or receiving; **New M17 message** doesn't appear without a selected M17
channel either.

1. Select an M17 channel or VFO that can transmit, then open **Messages > New M17 message**. The destination field
   opens on that channel's programmed address; a temporary **Talk to** choice from Quick settings is not used.
   Clear the field, or enter `ALL`, to send to everyone; the radio shows that as **All**. Addresses use the
   callsign alphabet (A-Z, 0-9, `-`, `/`, `.`, and spaces inside the address, as in `M17-M17 A`); one it can't use
   shows **Not an M17 address** and stays in the editor.
2. Pick a preset or **Write...** (up to 143 characters) and press **OK**. The radio sends what you typed as up to
   821 bytes of text on the air; a received message that exceeds the 143 characters the radio stores gets the
   **[Stored text truncated]** marker described above.
3. To reply, open the M17 message and choose a reply, or press **#** on its row in the list. The reply addresses
   the sender's verified callsign privately, even when the original message was broadcast to **All**.

<img src="../ux/screens/160x120i5/m17_message_to.png" width="200" alt="Destination for a new M17 message">
<img src="../ux/screens/160x120i5/m17_message_reply.png" width="200" alt="Replying to an M17 message">

The radio shows "Sending to ..." and returns to Home. "Sent to ..." means the message went out on the air: M17
defines no delivery receipt, so the radio never says "Delivered" for one. A blank message is not sent. None of
the failures below falls through to sending over DMR or APRS instead:

| Banner | Meaning |
|---|---|
| "Channel busy: try again" | The channel was busy when the radio checked for a clear slot before keying up (CSMA). The composer stays open; **OK** tries again |
| "Radio refused the message" | The transmitter refused to key up |
| "Channel changed" | The channel or its destination changed between opening the composer and pressing **OK** |
| "M17: set your callsign" | No valid M17 callsign is set |
| "M17: receive only" | The radio's M17 hardware path can't transmit |
| "Message was not sent" | The transmission failed, timed out, or was cut off |

A receive-only channel refuses sooner, with the shared **This channel is RX only**.

## Message formats

**Settings > Connections > Message format** picks the encoding of new DMR messages. The setting does not affect
reception. Canned inbox replies use the received format where available. Text sent from the composer uses the
selected setting.

| Format | Use it for |
|---|---|
| Automatic (default) | Uses Tier III control-channel short data for up to 23 characters on a Tier III channel without data privacy. Longer messages and messages on other channels use ETSI IP text. |
| ETSI | The standard DMR text message (ETSI IP text). Radios and dispatch software set to "DMR standard" text read it. Delivery to a person is confirmed |
| ETSI short | Radios that only show ETSI short data messages. Delivery is confirmed |
| TMS | Commercial radios and dispatch software set to TMS text messages. Delivery is confirmed. Not in builds made without TMS support |

If your radio was set up before ETSI became the default and its data settings were saved, the radio keeps sending TMS
messages until you change the setting.

## Call alert

A call alert pages another radio. It rings there, even when that radio's user isn't listening to your talkgroup.

1. Open the actions for the person (**#** on Home, or **#** on a contact).
2. Press **5** (Call alert). The radio shows "Call alert to ..." and returns to Home.
3. The radio tries up to 3 times. The result is a banner: "... answered the alert" or "No answer from ...".

When someone sends you a call alert, the radio rings twice and shows "Call alert from ..." with "PTT replies". A
radio with a vibration motor also vibrates once, unless **Settings > Sound > Vibrate** is off. The ring has no setting
of its own: **Settings > Sound > Tone volume** sets the ring's loudness, and 0 silences every tone. Press **#** while
the banner is up for the caller's actions. Your radio acknowledges the alert unless **Settings > Connections > Answer call
alerts** is off.

<img src="../ux/screens/160x120i5/banner_call_alert.png" width="200" alt="A call alert banner">

## Radio check

A radio check asks another radio to answer, without its user doing anything. It shows whether that radio is on and in
range.

1. Open the actions for the person.
2. Press **4** (Radio check). The radio shows "Checking ...".
3. The radio tries up to 3 times. The result is a banner. "... answered (0.8 s)" gives the round-trip time. "...: no
   answer" comes with "Off, out of range or elsewhere".

<img src="../ux/screens/160x120i5/banner_radio_check.png" width="200" alt="A radio check result">

Your radio answers radio checks from others while **Settings > Connections > Answer radio checks** is on, the default.
An answer is a short transmission the radio makes without you pressing PTT; turn the setting off if you don't want that.

Radio checks work both ways with commercial DMR portables. Radio checks between a newer and an older RadioFoundry
build get no answer until both radios are updated.

## Registration (ARS) and location (LRRP)

ARS registers the radio with a presence server at power-up and after a channel change. It is off until a server ID is
set: **Settings > Connections > Data services > ARS server**. Type the server's DMR ID and press **OK**; 0 turns ARS
off. The screen shows the registration: Registering, Registered, Refused or No answer. The ID is saved in the
codeplug, so the [Codeplug Editor](04-programming.md) can set it too.

LRRP answers location requests from a dispatcher. A radio without GPS ([Radio reference](23-radios.md)) answers "no
fix". Periodic reports go 30 s to 1 day apart, whatever the dispatcher asks. **Settings > Location > Answer GPS
requests** turns the answers off.
