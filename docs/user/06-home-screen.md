<!-- SPDX-License-Identifier: MIT -->

# The Home Screen

Home answers four questions at a glance: where you are, what **PTT** will do, what is happening, and whether the radio
is OK.

<img src="../ux/screens/160x120i5/home_dmr.png" width="200" alt="Home on a DMR channel">
<img src="../ux/screens/160x120i5/home_fm.png" width="200" alt="Home on an FM channel">

## Regions, top to bottom

| Region | Shows |
|---|---|
| Status line | Left: the state (IDLE, RX, TX, or NO TX when a transmission is refused; RX whenever the squelch is open, monitor included), the mode (DMR or FM), SCAN or MON when scan or monitor is on, and IP while USB is a network adapter, with an up and a down arrow after it once the computer has connected to it. Right: "L" when the keys are locked, "M" and a number for unread messages, a satellite dish on a radio with GPS (hollow while GPS is off, solid while it searches, with its feed arm and waves once it has a fix), the signal bars (in the high-contrast theme, only a line when there is no signal), the battery icon (with a lightning bolt through it while a charger charges the battery, on radios that report charging) and the battery percentage. On a color screen the line is filled with the highlight color, its text black (Settings > Display > Filled status bar) |
| Place | The zone name and the channel's position in the zone ("3/16"). In the VFO: "VFO" |
| Channel | The channel number and name, as large as they fit. In the VFO: the frequency |
| Talk target | DMR: an arrow and where **PTT** goes, a talkgroup or person, as "TG 91 World"; a name too long to fit is cut ("TG 201 Main O…") before the name is dropped. FM channel: the frequency the channel listens on, then a repeater's offset when the row has room ("147.060 MHz +600k"), with no arrow. On FM, while you hold **PTT**, and in the VFO (where the large frequency is the receive frequency), an arrow and the transmit frequency. Trunked P25 channel: what the radio is doing ([P25 trunked channels](07-channels-zones-vfo.md#p25-trunked-channels)), and "RX only", in the warning color, while it waits on a system it can't transmit on. During the reply window: a return arrow in a filled box, and a countdown. To read the talkgroup's name first ("World TG 91"), turn on **Settings > Display > Talkgroup name first**, or give a side key **TG name / number** (Settings > Keys) |
| Chips | DMR: timeslot, color code, "Rpt" on a repeater channel, power (the signal bars show when the repeater is heard). FM: tone, bandwidth, power, squelch level. Trunked P25 channel: power, the site the radio is on and the network access code ([P25 trunked channels](07-channels-zones-vfo.md#p25-trunked-channels)) |
| Activity | Idle: the last station heard and how long ago, or "No calls heard yet". A setting the radio needs before it can transmit comes first, in the warning color ("Set: Board revision", or "Restart to apply"), with the hint row saying where to set it. Receiving or transmitting: see below |
| Hint row | What the nearest keys do now |

A field changed for now (a temporary change) is drawn in a highlight color on Home, and the hint row says
"Back undo  Hold OK save".

<img src="../ux/screens/160x120i5/home_temporary.png" width="200" alt="Home with a temporary power change">

The battery percentage turns to the warning color at the low battery warning level (15 % by default) and below.

## Hint row messages

The hint row changes with the situation. What the **Back** key does is always at the right end of the row, above the
key. The most common hints:

| Hint | Meaning |
|---|---|
| OK Menu  \* Quick  # Joe | The normal hint. The name after # is the last caller. **#** opens actions for them |
| Back undo  Hold OK save | The channel has temporary changes |
| # caller  Back end reply | The reply window is running. **PTT** answers the last call |
| Back: channel's talkgroup | A talk target chosen for now is in use ("Back default target" where the row is narrow) |
| Digital monitor  Back off | Digital monitor is on |
| # skip  Back stop scan | Scan is running |
| No codec: voice off | DMR channel without the codec merged |
| 0-9 freq  \* Quick  Up/Dn | In the VFO |
| Keys locked: hold \* to unlock | The keys are locked ("Locked: hold \* to unlock" where the row is narrow) |

## Receiving

Home keeps its layout while a call is heard; the lines show the call. During a DMR call:

- the channel line shows the caller: the name from your contacts, or else the DMR ID database's text in the
  codeplug. A text too long for the line shows its callsign there, and the rest (name, town) in the activity region;
- the talk target line shows where the call goes: the talkgroup, or "Private to you";
- the activity region shows the talker alias as it arrives, unless **Settings > Talk & listen > Show talker alias**
  is off, and the DMR ID and timeslot where there is room;
- the foot shows the signal strength as bars and in dBm (in DMR, the peak of the last 120 ms, so the empty timeslot
  doesn't show as a drop).

<img src="../ux/screens/160x120i5/rx_group.png" width="200" alt="Receiving a group call">
<img src="../ux/screens/160x120i5/rx_private.png" width="200" alt="Receiving a private call">

A call that the radio hears but doesn't play shows why. The reasons are "Other TG: not played" (a talkgroup you don't
listen to), "Encrypted: not played" and "No codec: voice off". Hold **Monitor** to hear a call on another talkgroup.

On FM, the activity region shows "Receiving" while the squelch is open, or "Squelch open" (monitor).

On a trunked P25 channel, the radio waits for a voice grant before playing a call or lighting the green receive LED.

## Transmitting

While you hold **PTT**, Home keeps its layout. The channel line shows where the call goes, the line under it TALKING
in red with the power beside it, then the transmit frequency and, on DMR, the timeslot and color code. The foot shows
the time on air and the transmit timeout as "0:07 of 3:00", with a bar that fills toward the timeout.

On DMR the channel line names the call: "TG 3100 USA" for a group call, the contact's name for a private call, with
its ID on the line under TALKING. Without a contact name it shows "Private 9991234".

<img src="../ux/screens/160x120i5/tx.png" width="200" alt="Transmitting a group call">
<img src="../ux/screens/160x120i5/tx_private.png" width="200" alt="Transmitting a private call">

On DMR the screen may first show WAITING (the radio waits for a free slot) or WAKING RPT (it wakes up the repeater).
While it wakes the repeater, the red LED blinks once for each wake-up signal it sends, and lights steady once you are
on the air.

The radio also transmits without PTT on DMR: registration (ARS), text messages, positions, call alerts and their
answers, and packet data from a computer on USB or serial. While it does, the status line shows TX, the red LED
lights and Home says SENDING. Data the radio receives shows RX on the status line.

When the radio refuses to transmit, the status line shows NO TX and the LEDs flash red, green, red, green, red, green
once with the deny tone. On a busy channel there is no tone, and the call you are hearing keeps playing. The screen says why, and the hint row says what to do:

| Message | Cause | What to do |
|---|---|---|
| This channel is RX only | The channel is set receive only | Pick another channel |
| Outside ... | The frequency is outside the radio's transmit bands | Pick another channel, or tune into a band in the VFO |
| TX time-out reached | You talked longer than the transmit timeout | Release **PTT** and press it again |
| No TX frequency set | The channel has no transmit frequency | Fix the channel in the codeplug |
| No codec: voice off | DMR voice without the codec | "Add codec with rfoundry" ([Installing](02-installing.md#no-codec-no-codec-voice-off)) |
| Channel busy | Someone else is talking on the slot | Wait for the call to end |
| No repeater answered | The repeater didn't wake up | "Check CC and range" |
| Trunked system heard | The channel is a conventional DMR channel, and its frequency carries a trunked (Tier III) system's control channel, which conventional calls can't use | "Pick a trunked channel" set up for that system |
| Hotspot mode: PTT off | The radio is a hotspot | Press **OK** to leave hotspot mode |
| No DMR ID in codeplug | The codeplug has no DMR ID | Set your ID in the codeplug |
| DMR modem not running | The DMR chip didn't start | Restart the radio. See [Troubleshooting](20-troubleshooting.md) |
| Set: Board revision (or another hardware option) | The radio can't detect it and won't transmit until it knows | Settings > Advanced > Hardware ([Radios](23-radios.md) says what to pick) |
| Restart to apply | A hardware option was changed and applies from the next start | Switch the radio off and on |
| Power level not calibrated | The radio's calibration has no setting for this power level at this frequency | Pick another power level |
| Can't tune this frequency | The radio can't tune to this frequency, so the radio can't receive or transmit there. The channel may be for a radio with other bands, or in a range that Settings > Advanced > RX past bands turns on. This can also happen near the edge of a frequency range, especially when the radio is very hot or cold | Pick another channel, or tune the VFO to a nearby frequency |
| Radio refused to send | The radio's transmitter refused this transmission, or a P25, NXDN or YSF transmission stopped because the radio's audio path to the transmitter stopped | "Release PTT, try again". If it repeats, restart the radio |
| Modem refused to send | The DMR chip refused the call, or took it and sent nothing for 1.5 s | "Release PTT, try again". If it repeats, restart the radio |
| DMR modem is restarting | The DMR chip stopped answering, and the radio restarts the chip | "Release PTT, try again" after a few seconds |
| Unsupported baseband version | P25, NXDN or YSF on a radio whose DMR chip runs a software version RadioFoundry doesn't support yet | Report the version on the Diagnostics page's `sct sw` line in an issue |

The low and critical battery levels also limit transmitting. See [Battery and power](16-battery-and-power.md).

## Large text

**Settings > Display > Large text** shows only the status line, the channel name and a second line, each as large as
the screen has room for, spaced evenly down it. The second line shows what the standard layout's talk line shows: the
talk target, or why the radio can't transmit (TX refused, a frequency the radio can't tune, an RX-only channel). On a
plain analog channel, the second line shows the mode and power. While a call is heard, the channel name gives way to
the caller's callsign; while you transmit, the second line says TALKING. A long second line takes two lines rather
than a smaller font. On a VFO, the large frequency shows the digits typed so far while you type, and the TX frequency while you
transmit. The radio keeps this setting across power off. It keeps **Settings > Display > Hint row** too.

<img src="../ux/screens/160x120i5/home_large_text.png" width="200" alt="Home in large text">
