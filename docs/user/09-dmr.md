<!-- SPDX-License-Identifier: MIT -->

# DMR

The [Radio reference](23-radios.md) says which radios have DMR verified. DMR voice needs the codec
([Installing](02-installing.md)) and a DMR ID in the codeplug.

## Terms

| Term | Meaning |
|---|---|
| Talkgroup (TG) | A DMR group number with an optional name |
| Contact | A person: DMR ID, name, callsign |
| Talk target | Where **PTT** goes now: a talkgroup, a person, or all call |
| Listen list | The talkgroups a channel listens to (the codeplug's RX group list) |
| Recent | Stations heard and calls made, newest first |
| Digital monitor | Play every call on this frequency: any talkgroup, timeslot or color code (promiscuous mode) |
| Timeslot (TS) | One of the two time slots of a DMR channel |
| Color code (CC) | A number from 0 to 15 that a DMR channel uses, like a tone on FM |

## Ending a call

Release **PTT** and the screen goes back to normal at once. The radio stays on the air for up to about half a second to
finish the frames it has started, and the transmit LED stays on until it stops. Nothing you say after the release is sent.

## Who you hear

The radio plays a group call when one of these is true:

- its talkgroup is the talk target's talkgroup, or the call is an all call;
- its talkgroup is in the channel's listen list;
- it is the reply target during the reply window ([below](#replying));
- digital monitor is on.

The radio plays a private call addressed to your DMR ID. It shows every other call on the slot as "Other TG: not
played" and treats the channel as busy while it lasts.

Transmitting keeps the channel's color code even while listening on any color code.

Unless digital monitor is on, a repeater channel hears only its own timeslot. A call the radio joins partway
through shows that call's caller and talkgroup, never those of a call on the other timeslot or of an earlier call.

## Who you talk to

**PTT** sends to, in this order:

1. The talkgroup or person with the focus in a list, once (one-shot). If you highlight the channel's default
   in the picker, PTT uses it even during a reply to someone else. Until the reply window ends, the radio still
   plays calls on the channel's timeslot to the channel's talkgroup, or to the talkgroup you chose for now. A call
   that plays meanwhile starts its own reply window, as any call does, and PTT answers that call until its window ends.
2. The reply target, while the reply window runs.
3. A talk target chosen for now.
4. The channel's talk target from the codeplug. A channel without one talks to the first talkgroup of its RX group
   list, and uses talkgroup 9 only when it has no talkgroup there either.

Home shows the result after "PTT→".

## Choosing a talk target

Hold **#** on a DMR channel to open the talk target picker: the channel's default, the reply target, the RX group
list's talkgroups, recent talkgroups, and "Type a number..." to dial an ID or talkgroup by hand. The **Talk target**
side key opens the same picker.

A talk target has three lifetimes.

| Lifetime | How | Lasts |
|---|---|---|
| Once | Focus a talkgroup or person in any list (Contacts, Recent, Find, the picker, actions) and press **PTT** | This call and its reply window |
| For now | Focus it and press **OK**. The radio shows "Talking to ..." | Until you change the channel or press **Back** on Home |
| Permanent | Focus it and hold **OK**. The radio shows "... is the default now" | Written to the channel |

A permanent talk target must be a contact in the codeplug. A typed number is used for now only. The radio shows
"Not a stored contact: for now only". If you choose another target for now while the radio saves the default,
the new choice stays in effect when the save finishes.

The talk target cannot be changed while transmitting. Release **PTT** before choosing the target for the next over.

### The talk target picker

Press **Talk target** on a DMR channel (or **\***, **8**). The picker lists, in order:

| Row | Tag |
|---|---|
| The channel's talk target | default |
| The last call heard: its talkgroup, or the caller for a private call | reply |
| The talkgroups of the channel's listen list | listen |
| Talkgroups from Recent | recent |
| Type a number... | |
| Select contact... | |

The focus starts on the reply row when there is one.

| Key | Does with the focused row |
|---|---|
| **PTT** | Talks to it once |
| **OK** | Uses it for now |
| Hold **OK** | Makes it the channel's default |
| **#** | Opens its actions |

"Type a number..." opens Find. Type the talkgroup or ID, focus the line you want and press **PTT** or **OK**.

"Select contact..." opens [Contacts](#contacts), every contact and talkgroup in the codeplug. Turn the knob, or press
**Up** and **Down**, to go through them, or type letters of the name or digits of the ID to find one. The keys are the
picker's. **Up** from the top goes to the last contact.

<img src="../ux/screens/160x120i5/talk_target_picker.png" width="200" alt="The talk target picker">

On an FM channel **Talk target** shows "Talk target: DMR channels only".

### Typing a talkgroup or ID

On Home, type the number. Find lists "Talk to TG 3100" and "Private call 3100" (with a name when the ID is a contact).
Focus one and press **PTT** for one call, or **OK** for now.

On a trunked channel, Find also lists "Phone call 5551234" last: **PTT** on it calls that number through the system's
telephone gateway (the system refuses it when it has none; not in every radio's default image, see the
[feature matrix](../feature-matrix.md)). In Find, \* types a star, and # types a hash once the number has a \* or #. To start a number with \* (\*43), hold # and pick **Type a number...** first. During the call the screens show
"Phone 5551234". A call from the telephone network shows the caller's number, or "Phone line" when the system didn't
send one.

A press of **PTT** on that row dials: you don't need to hold it while the number goes through. Home shows TX Request,
then Calling while it rings, and **Back** on Home cancels until the call is answered. A telephone call stays up between
overs, and **PTT** talks over the far end as on a telephone (you don't hear them while you talk). Press **Back** on
Home to hang up, as the hint line says, also while the far end talks. "Call ended" shows when a telephone call ends,
whoever ended it. A private call between radios needs no hanging up: it ends on its own after its last over.

A call that doesn't go through says why, for a radio or a telephone number:

| Shown | Meaning |
|---|---|
| Busy | the called radio or number is busy |
| Not reachable | the called radio isn't on the system |
| System busy | no channel or telephone line is free, or the telephone call couldn't be placed |
| Call refused | the called party or the system refused the call |
| No answer | it rang and nobody answered |

## Replying

After a call the radio played, the reply window opens. During the window **PTT** answers the call. A group call is
answered on the same talkgroup, a private call to the caller. After your own call, **PTT** goes to the same target again. Home shows "Reply→" with
the target and a countdown.

<img src="../ux/screens/160x120i5/home_reply.png" width="200" alt="Home during the reply window">

The window lasts as long as **Settings > Talk & listen > Reply window** says (0 to 30 s). 0 turns it off. When that
setting is left at its start value, the codeplug's hang time applies. Without a hang time in the codeplug, the window
lasts 10 s. **Back** on Home ends the window ("Reply ended"). Changing channels also ends it, even if the caller
is still talking when you switch.

## Calling back later

On Home, **#** opens the actions for the current or last caller. A digit picks an action.

<img src="../ux/screens/160x120i5/caller_actions.png" width="200" alt="Actions for the last caller">

| # | Action | What it does |
|---|---|---|
| 1 | Talk to | Talks to the talkgroup they were heard on, for now. After a private call, talks to them. **PTT** on this row talks once |
| 2 | Private call | Calls them privately, for now. **PTT** on this row calls them once |
| 3 | Message | Opens the message composer ([Messages](10-messages-and-signaling.md)) |
| 4 | Radio check | Checks that their radio is on and in range |
| 5 | Call alert | Pages their radio |
| 6 | Position | Not built yet |
| 7 | Save as contact | Opens New Contact with their ID and name ([Contacts](#contacts)). "In contacts" when they are one |
| 8 | Speak status | Not built yet |
| 9 | Save to channel | Shown only when the channel has temporary changes |
| last | Poll short data | Shown only on a trunked channel. Asks their radio for its short data; the answer arrives as a message. "Poll: no short data" when none comes |

For a talkgroup the actions are Talk to, Make channel default and Message, and 4 Save as contact when it isn't a contact.

Without anyone heard yet, **#** shows "No calls heard yet".

## Recent

**OK**, **3**. Recent lists the last 12 stations heard and calls made, newest first. Calls you made
start with an arrow. Calls to you are highlighted, and private calls show "you" or "priv". Recent is kept in memory
and starts empty after a restart.

<img src="../ux/screens/160x120i5/recent.png" width="200" alt="Recent">

**PTT** talks to the focused entry (the talkgroup a station was heard on). **OK** uses it for now. Holding **OK** makes
it permanent. **#** opens its actions. If a call moves entries while Recent is open, **PTT** uses the entry
now highlighted.

## Contacts

**OK**, **1** lists the codeplug's contacts and talkgroups, all of them. Type letters of the name, or digits of the ID,
to filter. Contacts are for the talkgroups and people you call; the [ID database](04-programming.md#dmr-id-database-and-contacts-from-radioidnet)
names everyone else.
**OK** talks to the focused entry for now. Holding **OK** makes it the channel's default. **PTT** talks to it once.
**#** opens its actions.

<img src="../ux/screens/160x120i5/contacts.png" width="200" alt="Contacts">
<img src="../ux/screens/160x120i5/contact_actions.png" width="200" alt="Actions for a contact">

### New contact

Make a contact on the radio from Contacts, a number or a call:

- In Contacts (**OK**, **1**), the first row is **New contact**. Press **OK**, then type the name and the ID and pick
  the type.
- On Home, type the ID or talkgroup. Find's last row is "Create contact 3100" when no contact has that number. Press
  **OK**. Up to 6 digits start as a talkgroup, 7 and more as a person.
- In a caller's or talkgroup's actions (**#**), pick **Save as contact**.

<img src="../ux/screens/160x120i5/contact_edit.png" width="200" alt="New Contact">

| Row | **OK** does |
|---|---|
| Name | Type the name with the keypad ([text entry](07-channels-zones-vfo.md#text-entry)) |
| ID | Type the ID. **Back** takes back a digit, **OK** keeps it |
| Type | Talkgroup or Private |
| Timeslot | Channel's, TS 1 or TS 2 |
| Save | Saves it. Holding **OK** on any row saves too |

The radio refuses a contact that is already there ("Already a contact: ..."). Editing or deleting a stored contact is
not built yet: use qdmr. A codeplug write from a CPS replaces the contacts you made on the radio, so read the codeplug
into the CPS first.

## Private calls

- From a contact: **OK**, **1**, find the person, **#**, **2** (Private call), then **PTT**. Or focus the person and
  press **PTT**.
- By ID: type the ID on Home, focus "Private call ..." and press **PTT**.
- To answer a private call, press **PTT** during the reply window.

While you talk, the top line says "Private" and the screen shows the contact's name
([Transmitting](06-home-screen.md#transmitting)).

## Timeslot and color code

On a DMR channel, **\*** opens these tiles:

<img src="../ux/screens/160x120i5/quick_dmr.png" width="200" alt="Quick settings on a DMR channel">

| Key | Tile | What it does |
|---|---|---|
| **1** | Power | Steps through the radio's lowest level, its default and its highest ([power levels](16-battery-and-power.md#transmit-power)) |
| **2** | Slot | Switches between timeslot 1 and 2, for now. On a channel with an SFR user role, the role's inbound slot is the timeslot, so the slot stays as set. On a trunked channel it shows Auto and is off: the system sets the slot |
| **3** | Color | Opens the color code editor. On a trunked channel it shows Auto and is off, as Slot |
| **4** | Mode | Shows DMR. Press it to listen and talk in FM on the same frequencies, for now |
| **5** | DMon | Digital monitor on or off |
| **6** | Privacy | Privacy on or off. In the VFO this tile is TX freq ([Split](07-channels-zones-vfo.md#split-repeater-offset)) |
| **7** | Dual | Dual watch on or off |
| **8** | Talk to | Opens the talk target picker |
| **9** | Bright | Opens the brightness editor |
| **0** | | Opens Settings |

To change the color code, press **\***, **3**. Press **Up** or **Down**, or type the code (0 to 15). Press **OK** to
apply it. The new
color code takes effect when the editor closes.

<img src="../ux/screens/160x120i5/quick_cc_editor.png" width="200" alt="Editing the color code">

Timeslot and color code are temporary. They can't be changed while transmitting. Hold **OK**
to save them to the channel. In the VFO they are the VFO's own settings and are kept ([the VFO](07-channels-zones-vfo.md#dmr-in-the-vfo)).

On a direct channel set to polite to own color code, **PTT** waits or is refused while the radio hears data with
the channel's color code, even if no one is talking.

## Waking a repeater

A repeater that is idle may need a wake-up before it carries your call. On a repeater channel (TX and RX frequencies
differ) the radio sends the wake-up when you press **PTT** and then waits up to 360 ms for an answer on each attempt.
A short press is enough: let go of **PTT** and the radio keeps trying, up to the usual number of attempts.
If the repeater's signal drops during the talk permit tone, the radio uses any remaining wake-up attempts.

| What you hear | Meaning |
|---|---|
| The talk permit tone (if it is on) | The repeater answered. If you were still holding **PTT**, the call starts. If not, nothing more is sent, and you can press **PTT** again |
| The low error tone | The repeater did not answer or its signal dropped before the call could start. Check the color code and your range |

On a radio that can hear the repeater between its own transmissions, losing the repeater during a call ends the
transmission and tries to wake it again. If it is lost again while you still hold **PTT**, the radio stops transmitting
and plays the error tone. Release **PTT** before trying again.

On a repeater channel set to **Polite to own color code**, a data transfer on your color code and timeslot can
hold off **PTT** even when you hear no audio. Once the slot is quiet, it becomes available again.

## The talk permit tone

The talk permit tone tells you the radio has the channel and you can talk. Turn it off for every channel in
**Settings > Sound > Talk permit tone**, or for one channel with the channel's **Talk permit beeps** field.

Most radios play two short beeps as your voice goes on air. The radio mutes the microphone while the beeps play, so
other stations don't hear them. Start talking after the beeps. A radio whose beeps would be transmitted plays one short
beep just before it transmits instead ([the radio's notes](23-radios.md)):

| Screen | What happens |
|---|---|
| WAKING RPT | On a repeater channel, the radio wakes the repeater (as above) |
| ADMITTED | The channel is yours: the beep plays while the radio is still receiving |
| TALKING | The radio transmits. Start talking |

The wait for the beep is under half a second. Releasing **PTT** during it cancels the call.

The beep at the end of a call you hear is the call end tone. The channel's **Talk permit beeps** field turns it off too.

## Digital monitor

Digital monitor plays every call on this frequency: any talkgroup, either timeslot, any color code. It plays one
call at a time, the first it hears, until that call ends. Home shows the call's timeslot, and its color code
when it differs from the channel's ("TS2 CC7"). To talk to them, set the channel to that timeslot and color code
(**\***, **2** and **\***, **3**).

- Press **Monitor** on a DMR channel (a short press; it acts when you let go). The radio shows "Digital monitor on" and
  the chips show "DMon". Press it again to turn it off. On an FM channel the same key opens the squelch while you hold it.
- Or **\***, **5**.
- Or a key set to **Monitor toggle** in [Settings > Keys](17-settings.md), which does what **\***, **5** does.

Digital monitor stays on until you turn it off, change the channel or the mode, or press **Back** on Home. A
[scan](12-scan.md) started with it on keeps it on at every channel. While it
is on, the reply window lets you answer any call you heard with **PTT**. **PTT** always sends on the channel's
timeslot and color code, so a call heard on another one doesn't hear the reply. While digital monitor plays a call on
the other timeslot, the channel counts as busy.

A repeater heard on another color code does not count as the channel's repeater. The radio still wakes the channel's
repeater for voice or data if it has not heard it.

On a [Tier III trunked channel](#setting-one-up) digital monitor follows calls on every talkgroup of the system, not
only the channel's RX group list. It still plays only the system's calls, on their own timeslot. While it plays one,
**PTT** talks on that call, as on any call the radio follows (not on a broadcast or an all-call someone else made). If
you pick another contact or ID first, **PTT** leaves the call and calls the one you picked. Turning digital monitor
off, or picking another talkgroup, leaves at once a call the radio no longer listens to (after your over, if you are
talking). Turn monitor back on or pick that talkgroup while the call goes on, and the radio joins it again. Between
calls a trunked channel plays and shows nothing: the radio only hears calls the system sends it to.

## Privacy

RadioFoundry has two kinds of basic privacy, named by key size: 8-bit (keys 1 to 255) and 16-bit (keys 0 to 65535). Basic
privacy is a fixed scrambling of the voice. It keeps casual listeners out but isn't encryption. The scrambling hasn't
been checked against another radio yet ([Radio reference](23-radios.md)).

- The radio plays an encrypted call only when it has the matching key. Without the key the call shows as
  "Encrypted: not played". A call counts as encrypted only by its privacy setting or privacy header: a clear call
  through a repeater that sends reverse channel signaling plays normally.
- On builds with AES-256 enabled, the radio can play a call when it receives the opening privacy header and has the matching AES key. AES transmissions repeat the message indicator during the call for receivers joining late.
- Text messages and other data follow the key too. With an 8-bit key they are scrambled the same way, and the
  radio reads scrambled data sent with its key. Messages in the **ETSI short** format can't be scrambled, so they
  fail with an 8-bit key: use **ETSI** or **TMS** ([Messages](10-messages-and-signaling.md)). 16-bit basic privacy has no form for data, so with a 16-bit key
  the radio sends no text messages or other data: a message you send fails. Scrambled data the radio can't read is
  not shown.
- **\***, **6** turns privacy on for your calls ("Privacy on for now"). Home shows "Priv". **Back** on Home turns it
  off again.

Most countries don't allow encrypted or scrambled messages on amateur frequencies: read
[Encryption on amateur frequencies](04-programming.md#encryption-on-amateur-frequencies) before using basic privacy or AES
there.

For **AES-256 voice**, open **Systems** in the Codeplug Editor, add a **DMR AES-256** system, and name it.
Add each traffic key with its on-air PI key ID (0–255). **Generate** fills the key with 64 random hexadecimal
digits from your browser; use it rather than typing a key, since typed keys tend to be weak. **Show AES keys**
shows the digits. On the channel, choose **DMR AES-256**, select the system and PI key ID, then write the codeplug
to the radio. Both radios must have the same key bytes and ID. The system and channel must both allow transmit.

Reception accepts AES-256 PI algorithm IDs **0x25** and **0x05** with that key ID. Transmissions use **0x25**.

On the handset, open the DMR channel editor and press **OK** on **AES key** to cycle through the provisioned
system number/key ID pairs. **None** removes channel AES. Save the channel to keep the choice across restarts.
A protected channel without its key refuses PTT ("AES key or TX disabled"). Text messages and packet data aren't
sent on these channels yet ("Encrypted channels can't send text"), and your GPS position is not sent on them. Radio
check, call alert and emergency alarms work as on any DMR channel. The editor's image export omits key bytes by
default. Including keys produces a file that contains the keys.

For a couple of seconds after power-up, PTT on an AES channel shows "AES: saving, try again": the radio first saves
where its encryption sequence stands, so it never reuses one after a restart. Press PTT again.

Two radios running RadioFoundry always understand each other. Radios of other makes also need the key's number repeated
during the call. RadioFoundry repeats the number on every radio, but this hasn't been confirmed on each model yet. In
the [Feature matrix](../feature-matrix.md#built-by-default-on-each-radio), the `DMR_AES` row shows ● for the confirmed
models and ◐ for the others. If a radio of another make plays the first moments of your call and then noise, please
report the problem.

What AES does not do:

- The radio IDs, the talkgroup and the talker alias stay readable to anyone listening.
- A recorded over can be played back on air later, and nothing tells the listener it is a replay.
- A clear call on an AES channel is still played.
- Anyone with the radio and a USB cable can read the keys from its codeplug. If a radio is lost, give everyone new
  keys.
- Change the key after a factory reset. The radio repairs its saved encryption position after a settings restore
  while it's running, but a restart before it saves the repair can reuse part of the sequence. Change the key if
  settings were restored while the radio was off or you're unsure the repair was saved.
- Change a key that has carried a lot of traffic, for example once a year on a busy channel.

To set a basic privacy key on the radio, open **Settings > Privacy** (**OK**, **7**, **4**).

1. On **Key type**, press **OK** until the screen shows **8-bit (1-255)** or **16-bit (0-65535)** (just **8-bit** or
   **16-bit** where the range doesn't fit beside the name).
2. On **Key**, press **OK**. Type the key in decimal with the number keys (8-bit 1 to 255, 16-bit 0 to 65535).
   Press **OK** again.

The radio keeps the key across restarts. Setting the type back to Off removes the key and turns privacy off. The codeplug
doesn't store these basic privacy keys. Developers can also load a key over USB with the debug tool:

```
tools/rfoundry_debug.py radio privacy moto 5          # 8-bit basic privacy, key 5
tools/rfoundry_debug.py radio privacy anytone 4660    # 16-bit basic privacy, key 4660
tools/rfoundry_debug.py radio privacy off
```

Without a key, the Privacy tile shows "No privacy key: set one in Settings > Privacy". The keys are stored without
protection in the radio's flash.

## Position in calls

Some DMR radios send their position inside a voice call (ETSI GPS Info). When a caller does, the receive screen shows
how far away it is and in which direction, for example "12.3 km NE". When the radio doesn't know your own position,
it shows the caller's coordinates. Recent keeps the distance with the call.

Your own position goes into your calls when the radio knows where it is (see [Position](17-settings.md#position))
and one of these asks for it:

| Where | Applies to |
|---|---|
| **Settings > Location > Send in DMR calls** (off by default) | every DMR call |
| The codeplug: a channel's talker alias setting for its timeslot set to APRS or Both | calls on that channel |

The codeplug setting is the one to use when radios are programmed from a computer: nothing has to be set on the radio. This works on a radio without APRS, and on a radio
without a GPS when you set a fixed position. Every other superframe carries it, taking turns with your
talker alias. Some radios send it only after the first seconds of a call, or not at all: [Radios](23-radios.md) says
which.

## Talker alias

The receive screen shows the talker alias other radios send, as it arrives. **Settings > Talk & listen > Show talker
alias** turns this off. The radio sends your callsign from the codeplug (8 characters) as your own alias when the
channel's talker alias setting in the codeplug asks for it.

## Roaming

On a system of DMR repeaters that carry the same talkgroups at different sites, the radio can move to a better
repeater by itself when the one it's on gets weak. You turn roaming on per zone. [Digital monitor](#digital-monitor) has to be disabled for roaming to work.

1. Put the repeater channels of one system in a zone, each set to the same contact.
2. Pick one of them, then open **Tools > Roaming** and turn on **Roam in this zone**.

While idle, the radio watches the signal of the repeater it's on. When the signal stays below the threshold, the radio
listens to the zone's other sites and moves to the strongest one it can hear. It never moves during a call, a scan or
hotspot use, while you transmit, or in the 3 seconds after a call ends, when a reply may come. Home shows `Roam` next
to the repeater chip, or an amber `Roam?` when the current site is weak. The status strip shows `ROAM` during a search.
A toast says "Moved to" and the new channel's name.

| Row | Does |
|---|---|
| Roam in this zone | Turns roaming on or off for the current zone |
| Roam now | Searches the sites at once |
| Lock to this site | Stays on the current repeater until you unlock (Home shows `Lock`) |
| Site survey | How the repeaters' beacons line up: Synced (default), Per site, or Off |
| Beacon interval | How often the repeaters beacon: 60 s (default), 2, 5 or 10 min, 10 to 30 s, or None |
| Beacon length | How long each beacon lasts: 1 to 10 s (4 s by default) |
| Wake probe | On: the radio briefly keys up a quiet repeater to measure it. This transmits. Off by default |

Many repeater systems make every repeater transmit briefly while idle. This is a "beacon", for example 4 s every
minute, all at the same moment. The radio learns when its repeater's beacons come. During each beacon it hops to a few of
the other sites for under a second each, measures them and comes back. The screens keep showing your repeater. A key
press, **PTT** or a call on the visited site brings it straight back. A call that starts on your repeater while the
radio is away is joined up to about 3 s late, so the radio skips the survey for a while after traffic. When your
repeater gets weak, the radio checks the best site it measured at the next beacon and moves there, usually within a
minute. Set **Beacon interval** and **Beacon length** to match the system (ask its operator). If each repeater beacons
on its own schedule, pick **Per site**. If they don't beacon, pick **None**: the radio then relies on calls it hears.
The screen says "Beacons: learning" until the radio knows the schedule, then "Beacons: surveying".

A site is a repeater channel in the zone (TX and RX frequencies differ) with the same contact as the channel you
picked. When any channel in the zone has the codeplug's Roaming flag set, only flagged channels are sites. You need
at least two sites. Changing channel or zone yourself makes the new channel home.

The threshold (default -105 dBm), the hysteresis (6 dB) and the optional periodic search of the other sites are set
over the debug link for now ([dmr-roaming](../spec/dmr-roaming.md) section 5.1). The debug link also sets the idle
beacon that a hotspot running MMDVM SFR can send for roaming radios (`rpt_beacon`, off by default).

Polite channel access waits for recent activity to expire before transmitting. A quiet channel becomes available again even if no further bursts arrive.

## Trunked systems

A DMR Tier III trunked system gives out a channel for each call. The radio stays on the system's control channel,
registers there, and goes to the channel the system grants. The system sets the frequency, slot and color code of each
call, so a trunked channel has none of its own.

A conventional DMR channel can't transmit on a frequency that carries a trunked system's control channel, because the
system drops conventional calls there. When the radio hears the control channel, **PTT** gives the deny tone and the
screen says **Trunked system heard**. Use a trunked channel for that system instead. In an emergency the radio
transmits anyway.

What has been checked on each radio is in the
[feature matrix](../feature-matrix.md#checked-on-each-radio).

### Setting one up

In the Codeplug Editor ([Programming](04-programming.md#digital-modes-and-systems)):

1. On the **Systems** tab add a system of type DMR Tier III Trunking. Enter its network model, NET, category and color
   code, and its channels with **Control** ticked on the control channels. The system's operator has these values.
2. Make a channel, set its **Mode** to DMR Tier III Trunking and pick the system. Set **TX Contact** to the default
   call destination and **RX Group List** to the talkgroups you want to follow.
3. Put the channel in a zone, with any other channels.

For receive-only use, set the system's transmit setting to **Never (listen only)** or tick **RX Only** on the channel.
You can leave the DMR radio ID blank and still follow talkgroups.

When a Tier III private call rings, you can release **PTT** while the other person answers. If the system grants
the call while **PTT** is released, press it again to speak. The screen shows **Calling** while the
other radio rings. Press **Back** to cancel the pending call.

On a busy Tier III system, a call request may go out just before the access timer runs out. The radio still waits
through that request's full reply window before reporting a timeout.

For an incoming private call, the radio beeps every two seconds and shows who is calling. Press **Back** to
reject or **PTT** to answer. Release it, then
press again to speak once the system grants the call.

| Setting | Does |
|---|---|
| Transmit | Never (listen only): the radio follows the system and its calls, and never registers or transmits there. Use it until the operator has enabled your radio's ID |
| Needs its key | For a system that authenticates its radios. Enter the key in the form's **Key** section; without it the channel can't be used |
| Radio ID on this system | Your ID there, when it isn't the radio's DMR ID |
| Fallback channel | A conventional channel to use when the system can't be found (below). A channel can name its own, or none |
| Follow every talkgroup | Plays calls on all the system's talkgroups, not only the channel's RX group list. Digital monitor does the same while it is on. Off by default |
| Learn the system from the air | For listening to a system whose model and NET you don't know: the radio takes the first control channel it hears as the system. Only while it listens (Transmit off, or a receive-only channel). Off by default |

A channel that is receive only in the editor stays receive only on the system: the radio listens and refuses PTT.

### A ham system

For a ham Tier III system, RadioFoundry recommends one setup, so that a radio set up once works on every ham site
that follows the recommendation. Your DMR ID is the radio's ID and the talkgroups are BrandMeister's. The values and
the reasons for each are in [Recommended ham trunked systems](../spec/ham-trunking.md).

- On the **Systems** tab pick DMR Tier III Trunking and press **Add Recommended Ham System**. Enter a name, the
  control channel's frequencies and the site's number from the site's operator. The system form opens with the rest
  filled in: network model Huge, NET 1, category A, color code 1, registration on.
- Nothing is filled in for the site: the frequencies and the site's number come from its operator. A site's number
  differs from its neighbors', so radios can tell the sites apart.
- One system covers every ham site. To roam, add each nearby site's control channel to the same system (up to 4);
  don't add a system per site.
- Or open the template
  [ham-tier3.yaml](https://github.com/radiofoundry/radiofoundry/blob/main/docs/examples/ham-tier3.yaml) with **Open
  File** in the Codeplug Editor, change the radio ID, name and frequencies, and write the codeplug. The template holds
  the system, the BrandMeister talkgroups 91, 93, 3100 and 9 and one channel.

### On the air

Select the channel. Home shows the system's name and what the radio is doing there, in place of slot and color code:

| Home shows | Meaning |
|---|---|
| Searching | Looking for the system's control channel |
| Site asleep | The site switched its control channel off while nobody uses it. **PTT** wakes it (below) |
| Waking site | Waking a sleeping site: for your **PTT**, or when you picked the system and heard nothing (below) |
| Asleep, no TX | The site is asleep and the radio may not transmit to wake it (transmit inhibited, a receive-only channel or system) |
| Other system | Looking for the system, and hearing only another one. The line below names what was heard ("Heard: Huge, net 0, site 83"): compare that with the system's network model and network number in the editor. "Incompatible system" means the channel carries another kind of trunking system, which this radio cannot join. No setting changes that |
| Registering | Found; registering with the system. **PTT** here registers at once (and is refused, "Not registered yet": the radio can't call until it is registered); release and press again once Home says Ready |
| Reg. refused | The system doesn't accept this radio, most often because your DMR ID isn't in its records. Ask the system's administrator to add it. The radio keeps asking. PTT says "Registration refused" |
| Ready | On the control channel. Hold **PTT** to call |
| TX Request | **PTT** is held and the radio is asking the system for a channel. Keep holding **PTT**: the radio starts transmitting once the system grants one, or shows why not. Releasing **PTT** cancels the request |
| In call | On a channel the system granted, in a call. In a private or telephone call, **Back** ends it |
| Refused | The system refused the registration. PTT is refused |
| Fallback | No control channel found: on the fallback channel |
| System not set up | The channel's system is missing, has no control channel or lacks its key. The channel is receive only |

If none of the six registration requests gets an answer, or if the registration timer expires first, the radio
resumes searching for a control channel and registers again as soon as it finds one. After a second such attempt in a
row it waits 30 s before the next, or less if you press **PTT**.

When you switch the radio off, or select a channel outside the system (a conventional channel, the VFO or a channel of
another trunked system), a registered radio first de-registers, so the system removes it from its records. The new
channel follows when the system answers, within 2 seconds, or at once when you press **PTT**. Nothing is sent when the
system hasn't accepted a registration from the radio, or when the radio may not transmit: on a receive-only channel or
system, with TX inhibit on, with a critical battery, or when stunned. Another channel of the same system, or a talkgroup
picked for now, keeps the registration. A site that switched its control channel off (below) isn't woken for it: the
new channel follows at once.

Some sites switch their control channel off while nobody uses them. When it goes quiet, Home shows **Site asleep**, but
the radio keeps listening there and stays registered, so calls to you still reach you once the site wakes. **PTT**
wakes the site first (Home shows **Waking site**), which adds about a second before the call request. If the site
doesn't answer, **PTT** is refused ("No control channel") and the radio searches as usual, going to the fallback channel
after its hold time. With transmit inhibited the radio never wakes the site, and Home shows **Asleep, no TX**.

A site that is already asleep when you turn the radio on, or pick one of its channels, sends nothing the radio could
find. Mark its control channels **Hibernates** in the editor's system page: the radio then listens first, and when it
hears nothing it wakes the marked control channels one after another and registers. If none answers, it goes to the
fallback channel at once. The radio also marks a control channel by itself the first time it hears that site say it is
going to sleep (the editor shows it as **Learned**; clear it there if the site changes). In the system's
**Hibernation** section you can choose:

- **Wake on PTT only**: the radio never wakes the site by itself. It shows **Site asleep** until you press **PTT**,
  and doesn't go to the fallback channel meanwhile.
- **Retry**: when no marked control channel answered, wake them all again every so many minutes, also from the
  fallback channel. Off, they are woken again when you pick the system again or press **PTT**.

The radio can't tell a sleeping site from one out of range. If you carry it out of range while the site sleeps, it
keeps searching and doesn't go to the fallback channel until you press **PTT**: the wake fails, and the fallback
channel follows after its hold time. With transmit inhibited, or on a receive-only system, it stays until it finds a
control channel again.

If PTT says **Unknown channel N**, the system granted your call on channel N and the system's channel list doesn't
have it. Add channel N with its frequencies; on a site with one carrier, give the control channel the number N. The
number is the one the control channel sends. A site tool or scanner that counts each timeslot as a channel shows
2 × N + 1 and 2 × N + 2 instead (623 and 624 for 311); the radio takes those too.

Hold **PTT**: the radio asks the system for a channel and talks once the system grants it. When the system refuses or
doesn't answer, PTT is refused, and the screen says why: no control channel, another system heard, not registered yet,
denied by the system, or no answer. If the system temporarily bars the request, the radio picks a later slot at
random to spread waiting radios across slots. The talk target is the channel's contact, or one you pick as on any
DMR channel ([Choosing a talk target](#choosing-a-talk-target)).

During a call, **PTT** talks in that call. Once the system ends the call, the [reply window](#replying) works as on a
conventional channel: **PTT** asks the system for a call back to the caller, or to the talkgroup you heard, until the
window ends. A telephone call stays up until either end hangs up. Each call has a time limit the system sets: when it
runs out the radio ends the call (a talkgroup call someone else started: the radio only leaves it, and joins again if
the call is still going). If you are talking then, the radio stops transmitting and shows "System stopped
TX" until you release **PTT**. On a system that sets none, the radio's own limit is 5 minutes, or 10 for a telephone
call.

A talkgroup you pick for now (Find, or **\***, **8** Talk to) also changes what the radio listens to: when the system
takes talkgroups with the registration, the radio registers again with that talkgroup first (Home says Registering for
a moment), and it hears that talkgroup's calls, not only talks to it. The pick lasts through calls, a return to the
control channel and a search for the same system. **Back** on Home or another channel ends it, and the radio registers
again with the channel's own talkgroups. A private call target picked for now leaves the registration as it was.

Zone and channel lists name a trunked channel's system where the frequency would be. A channel whose system isn't set
up is dimmed, and channel stepping passes it. Scan passes trunked channels by.

### Fallback

When the radio has found no control channel for the hold time (30 s unless the system sets another), it goes to the
fallback channel and works there as on any channel. While that channel is quiet it looks for the system again every
10 s. When it finds it, it goes back, beeps and says "Back on" with the system's name. A site that switched its
control channel off (above) doesn't count as not found: the radio waits for it instead.

### Stun and kill

A system can disable a radio it no longer trusts. Both are off unless you turn them on for the system (**Accept a
stun**, **Accept a kill**).

| | What happens | Undone by |
|---|---|---|
| Stun | The radio stays on the system and can't call or follow calls there. Kept across power-off | The system's revive, or a factory reset |
| Kill | All DMR stops, on every channel and the hotspot. FM still works. Taken only from a system whose key the radio holds | A factory reset only |

On a system without a key a stun is taken as sent, from any transmitter that sends one: leave **Accept a stun** off
there.

## Accept invalid CRC

Some systems send their control messages and call headers with a checksum (CRC) the standard doesn't accept. The radio
drops those: a trunked channel stays on **Searching**, and calls on a DMR channel may not be heard. To listen to such
a system, turn on **Accept Invalid CRC** for its channels in the Codeplug Editor's channel settings. It works on DMR,
DMR trunked and P25 trunked channels, and is off on a new channel.

- **Accept Invalid CRC** also lets the radio join a call already in progress on such a system, so scan stops on the
  call and the voice plays within a second. Some radios hear such a call only from its start. The [Radio Reference](23-radios.md) says which.
- The radio takes a message that fails its checksum only when the same message failed shortly before. These systems
  repeat their messages; a message damaged on the air rarely comes out the same twice. On a trunked channel, a call to
  a talkgroup in the channel's list is followed from the first message, unless the radio knows the call's frequency only
  from the system's fixed channel plan.
- On a trunked channel the radio doesn't register, answer or call while the last control message it took failed its
  checksum. On a system whose messages all fail, it only listens, and PTT is refused.
- Leave it off on systems the radio hears normally.
