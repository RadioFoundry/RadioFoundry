<!-- SPDX-License-Identifier: MIT -->

# FAQ

**Why allow commercial use?**

Commercial use is the reason $40 DMR radios exist. If everything DMR were ham-only, a decent radio would still cost
$500. The project authors don't make money from RadioFoundry, so nobody loses when someone else uses it in a product. The
project doesn't sell DMR firmware. The goal is a decent firmware that everyone can use.

**Why reinvent the wheel?**

RadioFoundry covers most of these radios with one core under a license that lets anyone use it, so work on one
radio helps every other.

**Why another radio firmware?**

DMR has many features that inexpensive radios rarely implement. They are useful for commercial applications and for
amateur use.

**How can I help?**

Any way you can:

- **Test and report.** Run RadioFoundry on your radio and [report what breaks](https://github.com/radiofoundry/radiofoundry/issues/new?template=bug_report.yml). If the radio restarted,
  include the crash log from **Settings > Advanced > Crash log** ([settings](17-settings.md#crash-log)).
- **Help others.** Answer questions and share what works on [Discord](https://discord.gg/V5qZWtJwXk) or in the
  [community group](https://www.facebook.com/groups/radiofoundry/) on Facebook.
- **Ask.** [Request a feature](https://github.com/radiofoundry/radiofoundry/issues/new?template=feature_request.yml) or [a radio](https://github.com/radiofoundry/radiofoundry/issues/new?template=radio_request.yml) you'd like supported.
- **Contribute.** Send pull requests for code or docs ([contributing](../dev/contributing.md)).
- **Donate or lend a radio.** This helps the most, especially older models that are hard to find now, because every
  port needs the hardware on the bench.

**Can I use RadioFoundry in my own project?**

Yes, including commercial and closed-source products. The license has one condition: keep our copyright and
license notices in the code you copy and with the firmware you ship. We also ask that you give your project its
own name. If you're adding a feature, we'd be glad to have it here, credited to you, on every radio whose
hardware can run it: start a [discussion](https://github.com/radiofoundry/radiofoundry/discussions) or send a pull
request. Details: [using RadioFoundry in your project](../../FORKING.md).

**Can RadioFoundry brick my radio?**

No. RadioFoundry never touches the bootloader. Installing writes only the processor's application and codec areas;
the bootloader and the factory calibration are never written. Whatever state the firmware is in, you should always be
able to start the bootloader with your radio's key sequence and load the factory firmware
([going back to stock](02-installing.md#going-back-to-the-stock-firmware), your radio's keys in the
[Radio reference](23-radios.md)). RadioFoundry is early software. Test it before you depend on it, and transmit only
where you are licensed to.

**When will RadioFoundry have P25 Phase 2?**

It won't. The chips in these radios can't send or receive Phase 2's modulation (H-CPM and H-DQPSK). They handle the
4-level FSK modes: DMR, P25 Phase 1 and NXDN.

**When will RadioFoundry do 700 or 800 MHz?**

It won't. The firmware supports the TX and RX ranges each radio was built for ([Radio reference](23-radios.md)).

**But I need Phase 2 and 700/800 MHz for my local public service system.**

The radios RadioFoundry supports are designed as ham radios, and in most countries it isn't legal to transmit with
them outside the ham bands. Scanning is incidental. We are glad it helps some people as a scanner, but that isn't the
project's goal.

**But fork XYZ says it does 700/800 MHz, or scans much faster.**

Each radio is designed for its own TX and RX ranges. Its band-pass filters make the receiver deaf not far outside
them, and transmitting outside them can damage the power amplifier. An SDR is the better answer for wideband
scanning: it doesn't have those limits.

**Why must public service channels be RX only?**

A trunked system can register your radio without you knowing it, and it will then be detected as an illegal radio.
Repeated abuse of this kind could lead to takedown orders against RadioFoundry. **Never program a public service
channel to transmit.**

**Why does RadioFoundry scan slower than fork XYZ?**

RadioFoundry's scan rate is set to one that works on every radio and in every mode. We are tuning it for each radio
on the SDR bench: some will be faster, some not. Some fast scan speeds seen in forks don't work on the air: they skip
a call for two or three passes, or don't stop until the voice starts. Our test protocol tunes for a stop on the first
pass, on the call's headers before the voice, so no part of the transmission is lost ([Scan](12-scan.md)).

**How do I do ABC on fork XYZ of RadioFoundry?**

Ask that fork's own site. This project supports the core RadioFoundry firmware and has no information on forks. We
are happy people fork it, and we hope they contribute their additions back to the core project.

**Why can't RadioFoundry add ABC like fork XYZ?**

Some additions in forks have patent, legal or trade dress problems, so they won't come into core RadioFoundry. We
follow US law, and as a group we don't want to risk takedown orders. This includes codecs, screens that mimic well
known litigious companies' products, and radio hacking tools.

**The web flasher or the Codeplug Editor failed. How do I report it?**

On radiofoundry.org most errors are reported automatically. Once the developers' error tracker has the report, the
message says so and gives a reference. Type what you were doing in the box under it and click **Send Details**; the
developers review every report and work on the underlying problem. To send more, or when the message doesn't say the
error was reported, use **Report a Problem**.

Click **Report a Problem** under the error message, describe what you were doing, and click **Send Report**. The report
lists the steps the page took, the errors and your browser's details, and the page shows its reference. Quote the
reference if you write to the developers. Where sending isn't available, download the report instead: it's a zip file
to email to the developers, attach to a GitHub issue, or share on [Discord](https://discord.gg/V5qZWtJwXk) or in the
[community group](https://www.facebook.com/groups/radiofoundry/).

A codeplug holds your callsign, DMR ID and contacts, so the Codeplug Editor never sends one. If the problem is reading
or writing a codeplug, tick the box that includes it, download the report and email the zip file to the developers.
Developers can also open the browser's console (F12): every error is printed there with its details.

**Writing a codeplug fails with "The radio refused to write the codeplug". What now?**

If the radio came straight from its original firmware, choose **Write to Radio** again: the editor offers **Prepare
Radio**, which erases the original firmware's data from the area RadioFoundry keeps its settings in. Without that, the radio
refuses every write and forgets its settings when it's turned off. If the error comes back after that, use **Report a
Problem**.

**Why doesn't the release include the codec?**

The AMBE+2 codec DMR voice needs is DVSI's, and RadioFoundry can't distribute it. Your radio already has it, in its stock
firmware. rfoundry leaves it in place when it's already there, or takes it from your radio's stock firmware file on
your own computer ([Installing](02-installing.md)).

**Can I use RadioFoundry without the codec?**

Yes. FM works and DMR calls show on the screen. DMR data (messages, call alert, radio check) and hotspot mode work.
DMR voice is off.

**Does qdmr work with RadioFoundry?**

Yes, through a compatibility layer. qdmr's open-firmware driver reads and writes the codeplug
([Programming the radio](04-programming.md)). On a radio whose codeplug sits where qdmr's driver can't write, use the Codeplug Editor ([Radio reference](23-radios.md#programming)).

**Can I program the radio without installing anything?**

Yes. The Codeplug Editor on the project's web site reads and writes the radio from a Chromium-based browser (Chrome,
Edge, Opera) and builds the DMR ID database from RadioID.net
([The Codeplug Editor](04-programming.md#the-codeplug-editor)).

**Can I use a phone?**

Android, yes: Chrome on Android runs the web installer and the Codeplug Editor. Plug the radio's USB cable or the
programming cable into the phone through a USB OTG adapter.

**Do not switch to another app or let the screen time out while a radio transfer is active.** Android slows a page in the
background, and a backup or an install then takes much longer and can fail. The pages keep the screen on while the
radio is connected.

| Point | Why |
|---|---|
| Cables with an FTDI chip and radios with their own USB port work. Other USB-serial cables (CH340, CP210x, PL2303) don't yet | Chrome on Android reaches USB serial devices only through WebUSB, and the page brings its own driver for each kind |
| Accept Android's "Allow Chrome to access ..." prompt after picking the radio or cable in Chrome's list | Without it the page can't open the device |
| Close any app that opens when the radio or cable is plugged in, and don't pick it in Android's "open with" prompt | An app holding the cable takes the radio's replies; the page then reports that the radio didn't answer |
| Keep Chrome in front and the screen on (above) | Android slows a page in the background to about one step a second |

iPhone and iPad: no. iOS has no WebUSB or Web Serial.

**Is basic privacy secure?**

No. Basic privacy scrambles voice with a fixed key. It keeps casual listeners out, nothing more.
