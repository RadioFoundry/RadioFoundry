<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 ChrisVDev -->
<!-- Copyright (c) 2026 Open25-DM32 Authors -->

# Troubleshooting

## Installing

The web installer's "Select the Symptom" step covers most of these on screen. The rows below also apply to the `rfoundry` command line.

| Problem | Cause and fix |
|---|---|
| "no radio bootloader found" | The radio isn't in its bootloader, or the cable is charge-only. Turn the radio off. Hold the radio's bootloader keys ([Radio reference](23-radios.md), your radio's "Installing" section) and turn it on; the screen stays dark. Try another USB port or cable. Windows: the bootloader's driver may be missing ([steps](02-installing.md#windows-the-bootloader-driver)) |
| "access denied" | Linux: add the udev rule rfoundry prints, then unplug and replug. Windows: install the bootloader's driver with Zadig ([steps](02-installing.md#windows-the-bootloader-driver)) |
| "the bootloader is busy" | Another program has it open (a CPS, a virtual machine with USB passthrough). Close it and replug |
| The web installer says the radio's port or USB connection is in use | Close the other program or browser tab that uses the radio (a CPS, qdmr, a hotspot host, a second installer tab), then try again. Windows: the bootloader's driver ([steps](02-installing.md#windows-the-bootloader-driver)). Linux: your user needs access to the device |
| The web installer can't use a firmware file | It says why: another radio's file, not the manufacturer's file, a version without a recipe yet, a damaged download. [What each one means](02-installing.md#when-the-installer-cant-use-a-file) |
| The radio stays in update mode after an interrupted backup or install, and the power switch does nothing | Choose **Radio Stuck in Update Mode** in the web installer, pick the radio (and the cable, if it asks), and it restarts the radio into normal mode or says how ([details](02-installing.md#if-something-goes-wrong)). If the loader does not answer, take the battery out for a few seconds |
| The screen stays dark after flashing | The radio is still in its bootloader. Turn it off and on again without holding any key |
| A white, backlit screen and a solid red LED at every power-on, and the radio never starts | The radio is stuck in its factory update mode because the application is missing or incomplete. Nothing else is damaged. Install again with the web installer ([Radio reference](23-radios.md), your radio's "Installing" section says whether this applies) |
| Preparing the radio, writes or backups are slow on Windows with an FTDI programming cable | The cable holds each answer for its latency timer, 16 ms by default. Set the timer to 1 ms in Device Manager ([steps](02-installing.md#windows-the-latency-timer-of-an-ftdi-cable)) |
| "Preparing the radio failed", or the radio does not respond on its programming cable | Push the cable plug fully in and try again, or try a cable with an FTDI, CP210x or PL2303 chip. Slow cable mode is always on now: there is no separate button. If it still fails, select **Use Factory Update Mode**: hold the radio's update mode keys while you turn it on ([Radio reference](23-radios.md), your radio's "Installing" section). It needs the stock firmware file or a program memory backup for the codec ([Installing](02-installing.md#if-something-goes-wrong)) |
| The web installer reports "Cable Problem Detected", or rfoundry says "the cable or USB link to the radio is unreliable" | The programming cable itself is at fault, not the radio: the cable sends data nobody asked for, dropped off the computer's USB, has an adapter that stopped responding or passes nothing to the radio, or the check before an install found damaged data. That check runs before anything is erased, so the radio is unchanged. Unplug the cable from the computer, wait a few seconds, plug the cable straight into the computer (no USB extension cable or hub), push the plug fully into the radio and select **Try Again**. If the problem returns, replace the cable with a better one, preferably one with an FTDI chip ([Installing](02-installing.md#if-something-goes-wrong)) |
| Flashing stopped half way | If the radio is still on and connected, run the same command again (or select **Try Again**): the install carries on through the loader that still runs. After a page reload or in a new browser tab, start the install or the update again: the installer finds the loader and carries on. Otherwise put the radio in its bootloader and run the same command again. rfoundry never erases the bootloader |
| The radio seems dead after an interrupted install: dark screen, no response to the power switch | The radio can be recovered: the bootloader is never written. If the radio is still on, keep the radio connected and select **Try Again** or run the same command again; the loader still runs and keeps the radio powered. After a page reload, in a new browser tab or with the installer closed and opened again, start the install or the update again: the installer finds the loader and carries on. If the radio was switched off: 1. Remove all power, the battery or supply and the USB cable, for 15 seconds. 2. Hold the radio's update mode keys. 3. Connect power. 4. Still holding the keys, turn the radio on, unless the radio is in update mode already. Then install again in update mode. Your radio's keys and LED are in its "Installing" section ([Radio reference](23-radios.md)). Plug the radio straight into the computer, with no USB extension cable or hub |

## Command line installs (advanced)

The web installer shows these on screen and walks through the fixes. They apply when you install with `rfoundry`,
also from the installer's [manual install kit](02-installing.md#install-from-the-command-line-with-a-kit).

| Problem | Cause and fix |
|---|---|
| "unknown stock file ... not a supported codec source" | rfoundry knows the stock files by SHA-256. Download the exact file [Installing](02-installing.md) names for your radio |
| "... is an official Baofeng/TYT firmware file, not a RadioFoundry image" | You gave the stock file as the image. Give the RadioFoundry image (or `--release`) and the stock file with `--stock` |
| "rfoundry can't tell whether the radio holds the codec" | Start the radio with RadioFoundry and run `rfoundry probe`, or give `--stock` so rfoundry writes the codec |
| "no libusb found" (running from source) | Install libusb (`brew install libusb`, or `apt install libusb-1.0-0`), or use the rfoundry executable, which carries it |

## Everyday use

| Problem | Cause and fix |
|---|---|
| DMR calls show but there is no audio, "No codec: voice off" | The radio has no usable codec. See [Installing, no codec](02-installing.md#no-codec-no-codec-voice-off) |
| A DMR call shows "Other TG: not played" | Its talkgroup isn't the talk target, in the listen list or the reply target. Press **Monitor** (digital monitor), or add the talkgroup to the channel's RX group list in qdmr. A parrot's playback of your own call (your own ID as the source) plays like any other call |
| "Encrypted: not played" | The call uses basic privacy and the radio has no matching key, or stronger encryption the radio can't play |
| "No DMR ID in codeplug" when transmitting | Write a codeplug with your DMR ID ([Programming the radio](04-programming.md)) |
| "Channel busy" | Someone is talking on the timeslot. Wait for the call to end |
| "No repeater answered" | The repeater didn't respond. Check the frequency, the color code, the timeslot and your distance to the repeater |
| No audio on FM | The squelch is closed or the channel needs a tone. Hold **Monitor** to open the squelch. Check the tone with **\***, **3** |
| A key does nothing and the screen says "Keys locked" | Hold **\*** to unlock. Check **Settings > Key lock > Auto lock** |
| "Not used here" | That key has no function on this screen |
| "...: not in this build" | The feature is switched off in this build, or isn't built yet |
| The radio is stuck on the hotspot screen | A host has the serial port open. Press **OK**, or stop the host program. Turn **Settings > Connections > Hotspot allowed** off to prevent it |
| Zone or channel changed by itself | A scan is running (SCAN in the status line). Press **Back** on Home |
| qdmr, rfoundry or a hotspot host doesn't find the radio's serial port | USB is in network mode. Switch back in **Tools > USB network**, or turn off **Settings > Connections > USB network at start** and restart. The debug link and MMDVM also answer on UDP port 3334 ([USB network](15-usb-network.md#serial-tools-in-network-mode)) |
| In network mode the computer gets no address | The radio goes back to serial when the computer doesn't set the adapter up within 10 s. Check that the computer shows a new network adapter, then switch again |

## Settings are not kept

If settings go back to their defaults after a restart, and qdmr writes fail, the radio has found another firmware's
data in the flash area where RadioFoundry keeps its settings. RadioFoundry doesn't erase it, so you don't lose data by accident. The
radio runs on the defaults in memory.

To give the area to RadioFoundry (developers, over the debug link):

```
tools/rfoundry_debug.py storage info     # shows region=foreign
tools/rfoundry_debug.py storage claim --out ~/rfoundry-backup    # saves a copy of the area, then erases it for RadioFoundry
```

`storage claim` saves the area's old contents and the calibration copy to files in the `--out` directory before it
erases anything. It refuses to save inside a git work tree.

Some settings are "not kept" by design today: see the Status column in [Settings](17-settings.md).

## Diagnostics

**OK**, **6**, **7** (Tools > Diagnostics) shows raw readings for bench checks: keys, receiver levels, the DMR
modem's state and counters, battery, the board's own lines. **\*** pages through them. **Back** leaves.

For FM reception, the SQL line shows the squelch level and the opening threshold, for example `SQL 1 nz<84`.
The noise reading `nz` must be below the threshold to open on a carrier. Level 0 keeps the carrier squelch open.
The line says unavailable when a current FM reading is not available, including during transmission or scanning.
Noise is not measured in dBm. The RX tone, Monitor, hysteresis and closing delay can also affect the audio.
RSSI is an approximate signal level and may not be calibrated.

On some radios the firmware reads a marker that tells hardware versions apart. When the marker suggests another
version than the installed firmware is for, the page shows "This firmware may be for another version of this radio"
under the title. The radio still transmits, because such a marker can be wrong. Check the label on the radio against
the firmware version chosen at install ([Radios](23-radios.md)).

<img src="../ux/screens/160x120i5/diagnostics.png" width="200" alt="The diagnostics page">

Developers get the same and more over USB with `tools/rfoundry_debug.py diag` and `tools/rfoundry_debug.py view`.

## Getting help

Ask on [Discord](https://discord.gg/V5qZWtJwXk) or in the
[RadioFoundry community group](https://www.facebook.com/groups/radiofoundry/) on Facebook: other users and the
developers answer questions there, help with installs, and post news. The web installer links Discord, the group, and
GitHub issues under every error message.

## Reporting a problem

Open an issue in the [project repository](https://github.com/radiofoundry/radiofoundry/issues/new/choose). Include the firmware version (**Settings > My radio > About**), the radio
model, what you did, what you expected and what happened. A screenshot helps: `tools/rfoundry_debug.py screenshot -o
screen.png` saves one over USB.

If the radio restarted by itself, look at **Settings > Advanced > Crash log** ([Settings](17-settings.md#crash-log))
and copy its lines into the issue. Developers get the whole record with `tools/rfoundry_debug.py crash`.

For gaps in received digital speech, include the mode, signal strength and whether they occur throughout the call or
only at its beginning or end.
