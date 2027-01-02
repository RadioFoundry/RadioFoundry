<!-- SPDX-License-Identifier: MIT -->

# Installing

The recommended way to install RadioFoundry, update it, back up a radio and restore it is the **web installer** on the
project's web site, [radiofoundry.org](https://radiofoundry.org/flash/index.html). It runs in a Chromium-based browser
(Chrome, Edge) and needs nothing installed. The files you load into it never leave your computer. Nothing here changes
the radio's calibration.

Firefox 151 or later on a computer also works for radios without a USB bootloader. Your radio's section of the
[Radio reference](23-radios.md) says how it installs. Before the page can use a serial port, Firefox asks you to install
a site permission add-on, which you need to accept.

The command line tool **rfoundry** does the same from a terminal. It is the advanced option: use it for scripts, for a
browser that can't talk to a radio, or for a local build ([Advanced: rfoundry](#advanced-rfoundry-on-the-command-line)).

What differs from radio to radio (the stock firmware file, the keys that start the bootloader, the install route) is in
your radio's "Installing" section of the [Radio reference](23-radios.md). A radio that runs a manufacturer's stock
firmware and has a migration chapter is covered in [Moving from the stock firmware](README.md#moving-from-the-stock-firmware).

## What you need

| Item | Where it comes from |
|---|---|
| A computer with Windows, macOS or Linux, or an Android phone or tablet | Android: Chrome, and a USB OTG adapter for the cable ([FAQ](21-faq.md)) |
| A Chromium-based browser, or Firefox 151 or later on a computer for a radio without a USB bootloader | For the web installer |
| Your radio's stock firmware file | The manufacturer's file, in a version the installer recognizes. Your radio's "Installing" section names it and where to find it |
| The radio's USB or programming cable | The cable that came with the radio |

The release firmware has everything except the AMBE codec. The installer either keeps the codec already in your radio,
or takes it out of the stock firmware file on your computer and writes it to the radio. The stock file also gives the
installer the key the radio's bootloader expects. Once the radio runs RadioFoundry, the installer reads the key from
the radio instead. Files are checked by SHA-256, and unknown files are refused.

Back up the radio's current codeplug before you flash, with the program you use now (the manufacturer's CPS, or qdmr).
RadioFoundry uses a different codeplug layout from the stock firmware. If you go back to stock later, you need that
backup. The web installer's own backup (below) holds it too.

## Install with the web installer

Open the [web installer](https://radiofoundry.org/flash/index.html), choose **Install**, and follow the steps (a radio
that runs RadioFoundry already: [Updating RadioFoundry](#updating-radiofoundry)):

1. **Radio.** Pick your radio. A radio sold under several names has a card for each name: pick the name on your
   radio's label. The radio shows that model on its start screen and in About, and an update keeps it.
2. **Build.** Pick **Full** (the standard set of features for the radio), **Amateur**, **Commercial**, or **Custom** to choose
   features one by one. Features the radio can't have are marked. A custom build is made when you continue and takes
   under a minute. When your browser asks for a language the radio can show but the build leaves out, the page offers
   to include it (Settings > Display > Language on the radio, [Settings](17-settings.md)). **Radio language** picks
   the language the radio starts in, preset to the page's language when the build has it. Picking a language the
   build leaves out adds it to the build. You can change it on the radio later. When a build is too big for the
   radio, the page first leaves out the languages other than the radio language, builds again and lists the languages
   it left out. If the build still doesn't fit, the page says by how much: turn some features off in **Custom**, or
   pick a smaller build, and build again.
3. **Current firmware.** Say what the radio runs now:

   | Choice | When |
   | --- | --- |
   | **RadioFoundry** | Connect the radio and turn it on. The installer reads the installed version. |
   | **Original firmware** | The firmware installed at the factory. |
   | **Another open firmware** | Another open firmware project, such as one of the OpenGD77 family. |
   | **Other / Not sure** | Any other firmware, or you don't know what the radio runs. |

   The installer asks for the stock firmware file only when it needs it for the codec or the key. If you choose
   RadioFoundry and the radio runs an OpenGD77-family firmware, the installer says so and offers **Another open
   firmware** instead. A RadioFoundry build without the debug link answers the same way.

   On some radios, **Original firmware** and **Other / Not sure** also offer **Back Up Now** before anything is
   written (recommended). Connect the radio switched on normally and pick **Everything** (several minutes) or
   **Channels and settings only** (under a minute). The installer reads the radio's factory data, the start of its
   program memory and its memory chip, saves them as a `.zip` on your computer and restarts the radio. Nothing is
   written to the radio and nothing is sent anywhere. In update mode the radio gives less (part of the memory chip);
   the installer says so, and the installation can go on from there. Keep the file, and keep it private: it holds
   your radio's calibration.

   Some radios come in hardware revisions that RadioFoundry can't always tell apart, while the version of their original
   firmware does. On such a radio, **Original firmware** and **Other / Not sure** offer **Read Firmware Version**:
   connect the radio switched on normally (not in its bootloader) and select it. Reading changes nothing on the radio.
   After the installation the installer stores the revision on the radio, so you don't have to pick it. If the radio
   already holds a different one, the installer shows both and keeps yours (Settings > Advanced > Hardware). The step
   is optional: when the radio can't detect the revision itself, the installer asks for it right after the
   installation, and the radio reminds you on its home screen until it is set. It won't transmit before that.
4. **Back up.** The installer saves a backup file (a `.zip`) on your computer: the firmware, the channels and settings
   and the calibration. Keep it. Where the original firmware can't be read first, the installer backs the radio up
   right after the installation, before anything else changes.

   On a radio installed over its programming cable the cable is slow, so the installer shows how long each part
   takes. The program memory is required, unless you use a stock file instead (below). **All channels and settings** is optional and off by default: the
   installer never changes them, and the whole data memory can take many minutes. If you have the radio's stock
   firmware file, **Use a Stock File Instead** skips the firmware backup, before or during the read. The installer
   then reads only the codec area and takes the codec from the file in the next step. The firmware in the radio is
   not backed up, but the stock file can restore the original firmware.

   **Without a firmware backup or a stock file, the installer has no codec to give the radio.** If you skip the
   firmware backup and select no supported stock file, **Install without the codec** is the only way on. The installer
   then warns, above the Install button, that this installation will not include the DMR voice codec: analog FM will
   work, but DMR voice will not until you install RadioFoundry again with a supported manufacturer firmware file.
   Installing again keeps your channels and settings. When you press **Install**, a dialog asks once more:
   **Go Back and Add the Codec** returns to the step where you select the file, **Install Anyway** installs without
   DMR voice.

   The same choice comes when the backup finds a firmware version whose codec RadioFoundry has not mapped yet. The
   backup is still complete; the codec step asks for a supported stock firmware file instead. The installer also offers
   to send the firmware it read to the RadioFoundry team, so the version can be mapped. It sends nothing unless you
   select the button.

5. **Install.** Put the radio in its bootloader when asked ([your radio's keys](23-radios.md)). The installer writes
   the changed parts and restarts the radio. Do not unplug the radio until it says the installation is complete.
6. **Verify.** The installer reads what the radio reports: the version it wrote, and "DMR voice is ready" when the
   codec is in place.
7. **Channels.** If the radio still holds its original firmware's codeplug, the installer converts it to the
   RadioFoundry layout and writes it to the radio, then reads it back and shows how many channels, zones and contacts
   came over. This runs on its own once the backup holds the original codeplug. If you skipped the backup, the installer
   asks first: on some radios the converted codeplug replaces the original bytes. On radios that keep the original
   codeplug apart from RadioFoundry's, it runs with or without a backup, and asks only before replacing a RadioFoundry
   codeplug already on the radio. An update of RadioFoundry skips this step. If the installer can't read, convert or write the original codeplug, it says so and the radio starts without
   channels: convert the backup as described in [Backing up and restoring](#backing-up-and-restoring).

On Windows the bootloader needs a driver once ([Windows: the bootloader driver](#windows-the-bootloader-driver)).

Then continue with [First boot](03-first-boot.md).

### Coming from another open firmware

On a radio that runs an OpenGD77-family firmware, the installer can back up the whole radio through that firmware
before installing, and take the update key and the voice codec from the backup. You then need no stock firmware file.
The installer offers this only on radios where it works. On others the stock firmware file is needed as usual.

1. On **Current firmware**, choose **Another open firmware** and then **Check the Radio**, with the radio connected and
   on. Choosing **RadioFoundry** finds the other firmware too. The installer reports its version.
2. Choose **Back Up and Read**. The backup takes about a minute and a half. It only reads; nothing on the radio
   changes. Keep the file it saves.
3. The installer says whether it found the update key and the codec. If it found both, continue: the codec step uses
   the codec from your radio. If it found neither or only one, select your stock firmware file on the codec step. The
   same holds when you skip the backup or the radio reports another model: the codec step asks for the stock file.
   The open firmware's installer may have put a codec from another radio's firmware there, wherever it chose; the
   backup finds it, and your radio's section in [Radio Reference](23-radios.md) says which files count.
4. Install as usual through the bootloader.

If the radio stops responding during the backup, turn it off and on, then choose **Continue Reading**: the backup
continues where it stopped. **Save What Was Read** keeps what was read so far.

To go back, choose **Restore** with that backup and **Previous open firmware**. The firmware is written back; the
channels and settings are not. Write them with that firmware's own programming software if they are missing.

This path has not been tested on a real radio yet. Keep your stock firmware file at hand.

### Radios installed through the manufacturer's update mode

Some radios are installed through the manufacturer's own update mode, over the radio's USB cable, instead of a
bootloader the installer controls. Your radio's section in the [Radio reference](23-radios.md) says whether yours is
one of them, and which keys start the update mode. The steps differ from the list above:

1. **Radio** and **Build** as above.
2. **Connect.** Turn the radio off, connect the USB cable, hold the update mode keys and turn the radio on. Choose
   **Connect** and pick the radio's serial port. The installer asks the radio for its model and tells which hardware
   variant it is. If you know the variant, you can pick it first; the installer stops if the radio reports another one.
   A variant RadioFoundry has no image for is refused: nothing is written, and its original firmware can still be
   written back (below).
3. **Install.** The installer writes the image in small frames, each confirmed by the radio, and takes a minute or two.
   The image is complete as released, DMR included: no original firmware file is needed. If the write stops (a cable
   pulled, **Stop**), the radio stays in update mode: choose **Write Again**.
4. **Done.** The radio installs the image on its own and restarts. Don't turn it off while it does.

These radios have no backup in the installer: back up the codeplug with the manufacturer's CPS first. To put the
original firmware back, choose **Help**, pick the radio and the original firmware, and select the three files of one
manufacturer firmware version at once (`.CDD`, `.CDI` and `.spi`). The installer writes them only if the `.spi` names
the model the radio reports.

#### Bringing your codeplug to RadioFoundry

Between **Build** and **Connect**, the installer offers to read the codeplug from the original firmware. RadioFoundry
can't read that codeplug after the installation, so this is the time to do it. Turn the radio on as usual, connect the
USB cable, and choose **Read Codeplug**. This step writes nothing to the radio. When the installation is complete and
the radio shows RadioFoundry, choose **Check Radio**. The installer offers a backup of the original data, then writes
your codeplug. If the button says **Write Codeplug** instead, there is no backup step.

The installer converts the channels, zones, scan lists, contacts, and RX group lists, and lists what it changed or left
out:

- A scan list becomes a zone, because RadioFoundry scans the channels of a zone. A scan list with exactly the same
  channels as one of your zones is left out.
- Hidden zones become visible, because RadioFoundry does not hide zones.
- Channels that are in no zone go into a zone called Other.
- A zone of more than 80 channels is split into several zones.
- RadioFoundry holds up to 1024 channels, 1024 contacts, 76 RX group lists, and 68 zones. If the radio has more, the
  channels in a zone or scan list, and the contacts and lists your channels use, are kept first.
- A contact whose ID is not a DMR ID (1 to 16777215) is left out.
- A letter the radio can't show, such as a Greek or Cyrillic one, becomes a question mark. A name with no other letters
  or digits is replaced with a default name.

The contact list of DMR IDs and names, the radio's settings, and its APRS settings are not converted.

### Updating RadioFoundry

Start the radio normally with RadioFoundry running and choose **Update** in the web installer:

1. Connect the radio and press **Connect**. One port list shows the radio's USB port and programming cables. If your
   cable isn't in the list, close the list and choose **Show All Serial Ports**.
2. The installer shows the radio, the installed version, the new version and the radio's build (Full, Amateur,
   Commercial or Custom). The update installs the same build of the new release.
   - If a feature is no longer included in your preset, the installer names the feature. To keep it, select
     **Edit Build**, then **Build Firmware**: your current features are already selected.
   - To change to another preset or choose features yourself, select **Edit Build**. To return to the radio's own
     build, go back to the first step and select **Undo Changes**.
   - If the build exceeds the radio's memory in the new version, the installer leaves out languages that you didn't add
     and that the radio doesn't start in, and names them. Select **Update** again to continue, or **Edit Build** to make a
     different choice.
   - If the build still exceeds the radio's memory, nothing is installed. The installer opens **Edit Build** and shows by
     how much, so that you can choose which features to turn off. Then select **Build Firmware**.
   - A custom build keeps its features. New features are included if the Full preset has them.
   - If the new release can't support one of your custom build's features on this radio, the installer names the
     feature and turns it off.
   - If the installer can't tell which features the radio has, it asks you to check them on the next screen. It
     starts with the closest preset. For a custom build, the features the installer could read are already set to match
     the radio. Future updates remember what you choose.
   - The radio keeps the language it starts in. If an earlier update may have changed it by mistake, the installer
     asks whether to keep that language or start in English.
3. **Save a backup first** is optional and off. An update keeps the channels, settings, calibration and codec.
4. Press **Update**. The installer builds the image, writes it and checks the version.

The radio goes straight from RadioFoundry into the loader: no keys to hold, no stock file. The codeplug and the settings
stay: they live in flash that updating never touches. **Install** still works on a radio that runs RadioFoundry, with
every question asked.

### Backing up and restoring

**Back Up** saves a file with the radio's firmware, codec, channels and settings. **Restore** takes that file and
writes back the whole radio, only the firmware, or only the channels and settings. It can also return the radio to its
original firmware, from your stock firmware file. Any version of the manufacturer's file for your radio works, not only
the one the installer needs for the codec. A restore from the update mode works even when the firmware is damaged.

**Back Up** asks what the radio runs now, as the install does. **RadioFoundry** reads it over the debug link.
**Another open firmware** reads it through that firmware, on radios where the installer supports it. A radio on its
original firmware is not backed up here: choose Install, which backs it up right after the installation.

Each radio lists every backup option and the time it takes: the program memory, the factory calibration and all
channels and settings. **Calibration only** (or **Factory calibration**) reads just the factory calibration. On a radio
that keeps a calibration copy in its program memory, that option is named **Program Memory & Calibration**. On a radio
whose channels and settings are in NAND memory, **All channels and settings** reads the whole NAND, which can take
20 minutes or more. If the radio stops answering, check the cable and leave the page open: the backup goes on from where
it was. If part of the NAND can't be read, the page says how much, and **Save the Log** saves the details for a problem
report. Blocks that the chip itself marks as bad are counted apart: that's normal, and the radio doesn't use them.
Restore doesn't write the NAND back yet, so the NAND copy stays in the backup file for the record.

Without the program memory, a backup can't be restored to your initial radio firmware using these tools. Restore
writes back the program memory only; a backup's calibration and data memory are kept for the record. When you pick
such a backup, Restore says so and offers **Select a Firmware File**: pick a manufacturer firmware file for your
radio instead, in a version the installer supports. A whole program memory dump of the radio also works, even when its
firmware version has not been mapped yet: Restore puts it back as it is, never touching the bootloader. An install
can't use that dump's codec until the version is mapped, so the installer offers to send the dump to the RadioFoundry
team for mapping and asks for a supported manufacturer firmware file instead.

A backup you unpacked and zipped again (macOS unpacks downloads by itself) still restores. The backup is the .zip file
itself (its name is the radio's model, `_Backup_` and the date), not one of the files inside it. When you pick a file
that is not a backup, Restore says what it is and what to pick instead. An original firmware file goes on to the
restore of the original firmware where the radio supports that without a backup.

If the backup holds the original firmware's codeplug, open the file in the
[Codeplug Editor](04-programming.md#the-codeplug-editor). It converts the channels, zones and contacts to the
RadioFoundry layout.

## Windows: the bootloader driver

Windows has no driver for the USB bootloader of radios that flash over USB, so neither the web installer nor rfoundry
can open it until you install one. Do this once per computer, with Zadig:

1. Download Zadig from [zadig.akeo.ie](https://zadig.akeo.ie) and run it. It needs no install.
2. Put the radio in its bootloader (your radio's keys are in its [Radio reference](23-radios.md) section) and plug it
   in.
3. In Zadig's list, pick **Digital Radio in USB mode**. The USB ID boxes show `0483` `DF11`. If it isn't listed,
   choose **Options > List All Devices**.
4. Choose **WinUSB** as the driver (to the right of the green arrow) and click **Install Driver** (or **Replace
   Driver**). Wait until Zadig says it succeeded.
5. Unplug the radio, put it back in its bootloader and connect again.

Only the bootloader needs this. The radio's serial port, once it runs RadioFoundry, works without a driver.

Vendor tools that use the same USB ID (the manufacturer's upgrade tool or CPS) need their own driver back. In Device
Manager, uninstall the device with **Delete the driver software for this device** checked, then replug.

## Windows: the latency timer of an FTDI cable

A programming cable with an FTDI chip holds the bytes it receives for its latency timer, 16 ms by default, before it
passes them to the computer. When the computer reaches the radio through the cable, that wait can come with every answer.
A browser can't change the timer on Windows. You can, once for each cable, in Device Manager:

1. Plug in the cable and open **Device Manager**.
2. Under **Ports (COM & LPT)**, right-click the cable's port (**USB Serial Port (COMn)**) and choose **Properties**.
3. On the **Port Settings** tab, click **Advanced...**.
4. Set **Latency Timer (msec)** to **1** and click **OK** in both windows.
5. Unplug the cable and plug it in again.

On one radio, reading the codeplug with `tools/cps_client.py` then took 27 seconds instead of 66.

FTDI's driver notes advise against 1, because a USB frame is as long. If transfers fail with 1, set the timer to 2, or
back to 16. These steps are for cables with an FTDI chip only. On Linux, RadioFoundry's tools set the timer themselves.

## Install from the command line with a kit

When the web installer can't install, it offers a **manual install kit**: a zip with everything to install the firmware
you chose from a terminal on this computer, with rfoundry. Choose and build the firmware as usual; the kit takes it from
there.

| The installer offers it | Where |
|---|---|
| The browser has no WebUSB or Web Serial (Safari), or no WebUSB (Firefox) | The start page says so. The installation step that needs the radio shows the kit instead, with a picker for the stock firmware file. Without WebUSB alone, radios without a USB bootloader still install in the browser |
| The bootloader connect or the write fails | A line under the error |
| The radio doesn't answer the cable within three minutes, or preparing it fails | A line under the error |

| In the kit | What |
|---|---|
| `README.txt` | Setup on Windows, macOS and Linux (Python, the bootloader driver, the serial port), how to put the radio in update mode, and the commands to check (`--dry-run`) and install, with the file names filled in |
| `firmware/` | The image and its manifest |
| `stock/` | Your stock firmware file, if you gave one. Otherwise the README says which file to put there |
| `rfoundry.py`, `tools/`, `stub/`, `requirements.txt` | rfoundry from the same version as the web installer. It runs from the folder; `pip` installs its packages in a virtual environment |

It needs Python 3.8 or later. The README says how to install Python and rfoundry's packages on each system, and the
driver a USB bootloader needs on Windows and Linux. The kit is put together in the browser; nothing is uploaded. A
radio that rfoundry can't install gets no kit: use Chrome or Edge on a computer. The [feature
matrix](../feature-matrix.md) and your radio's section of the [Radio reference](23-radios.md) say how each radio
installs.

## Advanced: rfoundry on the command line

Each release carries **rfoundry**, one file per system, `rfoundry-<version>-<system>`. You can also `pipx install` it
([tools/rfoundry/README.md](../../tools/rfoundry/README.md)).

No release has been published yet. Until the first one, `pipx install` rfoundry, and in the commands below give an
image you built (`build/BOARD/rfoundry_BOARD.bin --board BOARD`) in place of `--release latest`, or install from the
web installer or its manual install kit (above).

| System | Once |
|---|---|
| Windows | Install the bootloader's driver ([above](#windows-the-bootloader-driver)). Windows may warn about the unsigned rfoundry file |
| macOS | In Terminal: `xattr -d com.apple.quarantine rfoundry-*` and `chmod +x rfoundry-*` (the file isn't signed) |
| Linux | `chmod +x rfoundry-*`. If rfoundry says access is denied, it prints the udev rule to add. To reach the radio's serial port once it runs RadioFoundry (`rfoundry probe`, updates), join the `dialout` group: `sudo usermod -aG dialout $USER`, then log in again |

The examples call it `rfoundry`, and the stock file `STOCK.bin`. If you'd rather not pass the stock file every time, let
rfoundry keep the key:

```
rfoundry key --stock STOCK.bin --save
```

### Flash

```
rfoundry flash --release latest --stock STOCK.bin
```

Some radios come in hardware versions one image can't cover, such as a UHF and a VHF board. They have one image per
version. rfoundry picks it from what a radio already running RadioFoundry reports, otherwise it asks, or takes
`--option BAND=vhf`. Your radio's section names its versions.

rfoundry downloads the newest release, checks it, decides about the codec ([below](#keep-the-codec-or-write-it)) and
prints a plan: which flash sectors it will erase and write, and which it leaves alone. Add `--dry-run` to see the plan
without touching the radio. Then it asks you to put the radio in its bootloader:

1. Turn the radio off.
2. Connect the cable to the radio and the computer.
3. Hold the radio's bootloader keys and turn it on. The screen stays dark.
4. Release the keys.

rfoundry finds the bootloader, asks once more, and writes. When it finishes, the radio restarts into RadioFoundry, and
rfoundry checks what the radio reports.

On a radio whose hardware revision only its original firmware's version tells (above), rfoundry first offers to read
that version: connect the radio switched on normally, before you enter the bootloader. It stores the revision once
RadioFoundry runs, unless the radio already holds one. `--no-version-read` skips this. When the radio still can't tell
its revision after the installation, rfoundry asks for it on the terminal.

### Keep the codec, or write it

| The radio runs | rfoundry |
|---|---|
| RadioFoundry, and DMR voice works | Keeps the codec: it writes only RadioFoundry's own sectors. It asks the running radio over USB before you switch it to the bootloader (or run `rfoundry probe` first) |
| Anything else, or you're not sure | Writes the codec: from the copy it saved from this radio the last time it ran RadioFoundry, otherwise from the stock file (`--stock`) |

The stock firmware keeps the codec where RadioFoundry's own firmware goes, so a radio fresh from stock needs the stock
file once. After that, rfoundry keeps a copy of the codec on your computer.

If rfoundry keeps a codec that isn't actually in the radio, nothing breaks: RadioFoundry checks the codec before it
uses it. FM works, and DMR calls show "No codec: voice off". Flash again with `--stock` to fix it.

### Update

```
rfoundry flash --release latest
```

### Radios with the manufacturer's update mode

On a radio installed through the manufacturer's update mode (above), rfoundry speaks that mode over the radio's USB
serial port. Put the radio in update mode first. The install needs no original firmware file:

```
rfoundry detect --board BOARD                                      # the model and variant the radio reports
rfoundry flash --release latest --board BOARD                       # install
rfoundry restore-stock FIRMWARE.CDD --board BOARD                   # the original firmware back (.CDI, .spi beside it)
```

`--port` names the serial port when there is more than one. `--variant` refuses the write if the radio reports
another variant than the one you name. rfoundry refuses a variant without a RadioFoundry image, and a firmware set
whose `.spi` doesn't name the radio's model.

### Building it yourself

Developers build with `make BOARD=<board>` and flash the result with
`rfoundry flash build/<board>/rfoundry_<board>.bin --board <board>` (same codec choices). With the stock file in
`codecs/`, the build also writes `rfoundry_<board>_codec.bin`, which carries the codec: `rfoundry flash
build/<board>/rfoundry_<board>_codec.bin` flashes it with no `--board`, and `--stock` is needed only for the
bootloader key. See [building](../dev/building.md).

If the build also writes `rfoundry_<board>_install.bin`, flash that file instead of `rfoundry_<board>.bin`. The install
file includes the bootloader that starts RadioFoundry, and the radio would not start without it.

## No codec ("No codec: voice off")

DMR calls show on the screen but there's no audio: the radio has no usable codec. Run the installer again and give it
the stock firmware file, or from a terminal:

```
rfoundry flash --release latest --codec merge --stock STOCK.bin
```

## When the installer can't use a file

If a firmware file can't be used, the installer says what it found and what to do:

| It says | Do this |
|---|---|
| This File Is for Another Radio | Pick your radio's file, or open the installer for the radio the file is for |
| This Is Not the Manufacturer's Firmware File | Pick the manufacturer's original file. Another open firmware project's build can't be used |
| This File Is Not for the (your radio) | It is for another model, or a modified build. Pick the manufacturer's file for your radio |
| This Version's Codec Is Not Supported Yet | Pick one of the supported files listed under it, or send the file so the version can be added |
| The File Is Damaged or Incomplete | Download it again |
| The Radio Programming Utility Could Not Use This File | Nothing is wrong with the file. The installer reports the fault, or shows how to report it; you can send the file to help |

A version that isn't supported yet may still give the bootloader key; the notice says so. You can also go on without a
usable file: the installer then keeps the codec already in the radio and says, before writing, that DMR voice depends on
it.

**Technical details** shows the exact message. Sending the file is offered only for the manufacturer's firmware file,
and only when you click. An automatic error report names the file (name, size and checksum), never its contents.

## If something goes wrong

The bootloader lives in a part of the flash the installer never erases, so you can always start over: put the radio in
its bootloader and install again. If the radio stays dark after flashing, that's what to do. The web installer's help
page walks through the update mode. See also [Troubleshooting](20-troubleshooting.md#installing).

**Report a Problem** sits under every failure, in the bar of buttons under every step and on the Verify step. Use it
when the page seems stuck with no error, before reloading: a reload loses its log. It sends what the installer decided
and its last steps. You can add a message, an email address for a reply and the files it lists (the stock firmware
file, a backup, the firmware read from the radio). A backup holds your channels, contacts and the radio's calibration:
uncheck it to leave it out. Attached files and your email address are deleted within 90 days.

The report also says where the radio's firmware last crashed, if it did. Leave the radio on after a crash, because the
record is lost when the radio is switched off.

**A radio left in update mode:** a backup or install interrupted by a cable pull, or a page closed in the middle, can leave
a radio in its loader (update mode), where the power switch may do nothing. Choose **Radio Stuck in Update Mode** on the
installer's first page and pick the radio. On a radio the installer programs through its cable, pick the cable too, and
the installer restarts it into normal mode; for the others the page says how to restart it by hand. When you connect
again and the loader is already running (after a page reload, in a new tab or for another task), the installer finds
the loader and offers **Continue**, and **Restart Radio** next to it when the radio's firmware is complete.
On a radio with two chips, the firmware of both must be complete.
If the page cannot check the second one, it asks you to turn the radio off and on instead.
If the loader does not answer at all, turn the radio off and on; if the power switch does nothing, take the battery out
for a few seconds.

**An install that stops part way:** the installer first retries by itself, through the loader that still runs. If that
fails too, the page says that the radio has no complete firmware and not to turn the radio off. The loader keeps the
radio powered, and the radio's screen shows "Do Not Power Off". Leave the radio on and connected, fix the cable, and
select **Try Again**: the install carries on from the last finished step. A page reload or a new tab doesn't lose the
install: start the install or the update again, and the installer finds the loader and carries on. A radio switched off anyway is recovered through update
mode ([Troubleshooting](20-troubleshooting.md#installing)). After a **Back Up**, **Restart Radio** ends the task on a finished screen that offers Install or
Finish (and Update when the radio runs RadioFoundry).

**Programming cables:** cables with a CH340 chip can be unreliable for backups and installs. If one fails, try a cable
with an FTDI, CP210x or PL2303 chip. The installer warns when it sees a CH340 cable.

**Cable problems the installer names:** the connect step tells a faulty cable from a radio that doesn't answer, and
says what to do about it.

| The installer says | What it found |
|---|---|
| The cable keeps delivering data that nothing asked for | The line never goes quiet, so the radio can't be heard. **Continue Anyway** goes on with the same cable |
| The cable disconnected from the computer | The cable left the computer's USB while the page used it |
| The cable stopped taking data from the computer | The cable's adapter or its driver stopped sending. The page checks this each time it opens the cable. Some adapters stay that way until they are unplugged |
| The radio received none of this page's answers | The radio's greeting came through when it was turned on, but nothing the page sent reached the radio, and it started normally. The cable carries data from the radio only. Such a cable can also hold the radio's PTT line: unplug it from the radio |
| A check before the installation found damaged data | Before an install erases anything, the installer sends a few seconds of data both ways through the loader and checks every frame. A damaged one stops the install, and the radio is unchanged. Plug the radio straight into the computer, with no USB extension cable or hub |

For each: unplug the cable from the computer, wait a few seconds, plug it back in (not through a hub), push the plug
fully into the radio and select **Try Again**. If it returns, replace the cable with a better one, preferably one with
an FTDI chip.

While the installer waits for the radio to turn on, it shows how much the cable has carried (bytes and line errors).
A count that stays at zero while you turn the radio off and on means the plug isn't making contact or the cable is
faulty. A count that moves without the radio being found means the cable reads the radio badly: push the plug fully
in, or use a cable with another chip.

**When the cable can't prepare the radio:** a radio installed over its programming cable first gets a small loader in
its memory. When the radio turns on, it waits only about 1/20 of a second for the installer's answer, and some cables
and USB hubs are slower than that. So the installer keeps sending its answer while the radio starts (this used to be the
separate **Slow Cable Mode**; it is now always on). Turn the radio off, select **Radio Is Off**, then turn it on.
A radio already running RadioFoundry skips that step.

If the load fails ("Preparing the radio failed"), the radio starts normally instead, or it never answers, the installer
offers **Use Factory Update Mode**: the radio's own update mode, entered by holding keys while you turn the radio
on (your radio's "Installing" section in the [Radio reference](23-radios.md)). Nothing can be read from the radio that
way, so no backup is taken and the voice codec comes from a file: the stock firmware file, or a program memory backup
of the radio where the installer knows no stock file for it. Troubleshooting offers the same route ("Reinstall in
Factory Update Mode"), and Restore uses it too.

## Going back to the stock firmware

1. Put the radio in its bootloader.
2. In the web installer choose **Restore**, load your backup and pick the original firmware, with your stock firmware
   file (any version for your radio). If the installer backed up the original firmware before the first installation
   (see your radio's section), load that backup; without one, load the manufacturer's firmware file. Or run the manufacturer's firmware
   upgrade tool and load the stock file.
3. Write your codeplug backup with the manufacturer's CPS. The stock firmware can't read the codeplug RadioFoundry used.

A radio installed through the manufacturer's update mode goes back from the update mode itself, with the three files
of a manufacturer firmware version ([above](#radios-installed-through-the-manufacturers-update-mode)).

On a radio installed over its programming cable, a restore writes only the parts of the radio's memory that differ
from the backup. When it finishes, it says how many parts it wrote and how many already matched. A codec the radio
still holds as the backup has it is one of those: the installer says that the codec space was not written.

Your radio's section in the [Radio reference](23-radios.md) says which way applies.
