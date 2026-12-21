<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Experimental receive-only pager

Start with the [POCSAG quick start](pocsag-quick-start.md) for radio setup and DAPNET registration.

This local trial is off by default. This revision has software tests only. Do not flash a trial build or rely on it for alerts. Check the exact board, firmware layout, toolchain, RAM and stack margins first. Use a clean checkout without stock firmware or codec files.

## Optional web build

Choose **Install**, select the exact radio and power rating, then open **Custom** on the Build screen. Under **Radio and voice**, select **POCSAG pager (receive only)**. This turns off P25 trunking and Phase 2 to fit the tested profile. The standard presets leave the pager off. On an update choose **Edit Build** to opt in again.

The option requires a matching web pager profile for that release and hardware. The build service makes the image on request. If the option is missing or the returned build does not match, stop and check the version and power rating. Do not substitute another model or rating. A manually supplied pager image needs its matching manifest with the enabled feature and exact hardware options.

## Software-only checks

From the repository root in a Linux shell with the host build prerequisites, run

```sh
make -C tests/host -j2 pager-panel-test
make -C tests/host radioCoreTest uiFlowTest
tests/host/radioCoreTest
tests/host/uiFlowTest
```

The first target uses synthetic samples and simulated keys. The others check the default build. With the target compiler and project dependencies available, substitute the verified board ID for BOARD_ID in these build-only commands.

```sh
make BOARD=BOARD_ID CONFIG_POCSAG=y CONFIG_P25_TRUNK=n BUILD=build/pager
make BOARD=BOARD_ID CONFIG_POCSAG=n BUILD=build/pager-off
```

Keep FM, DMR, channel editing and at least one air mode enabled. The example disables P25 trunking for memory headroom.

Some boards cannot fit the pager alongside every feature in the maximal build. Their board files keep the original maximal configuration and add a separate **pager** CI build. To see the exact options, run `python3 tools/boards.py builds BOARD_ID --extra` and look for the pager row. Use its make assignments with a fresh build directory. The pager profile leaves out P25 trunking and Phase 2. On RAM-constrained boards it also leaves out APRS and either P25 and YSF or PPP and hotspot operation. These options apply only to that profile. Explicit combinations that exceed memory still fail at link time.

## Set up the pager

Open **Settings > My Radio > POCSAG**. Check the saved settings after an update. If moving from a trial that used build-time values, configure the radio here.

1. Choose **RX frequency (Hz)**. Type whole Hz without punctuation and press **OK**. The receive default is 439.987500 MHz. A saved nonzero frequency takes precedence. For the default enter **439987500**. Only supported receive frequencies in 10 Hz increments are accepted. Voice tuning steps do not apply.
2. Choose **Add RIC**, type your decimal address and press **OK**. Leading zeros are optional. RICs display as seven decimal digits and match by numeric value. Add up to eight different addresses from 1 through 2097151. Select **Remove RIC** beside an address and confirm with **OK** to remove it. A valid frequency is required. Leave the list empty for silent monitoring.
3. Toggle **Sound**, **LED** and, where available, **Vibration** separately. They start off. Sound uses the existing alert tone and volume. Press **OK** on **Alert plays** to cycle from 1 through 5 plays per new page, including the first. The default is 1. On boards with separate red and green outputs, **LED color** cycles through Green (default), Red and Alternating. Each LED burst has 16 half-second flashes over 10.4 seconds separated by 150 ms of darkness. Alternating cycles red and green eight times, even with Sound off or one tone. Voice, transmit and error indications take priority. A board without a vibration driver omits that option.
4. Optional **Callback** opens the existing keypad text editor. Press **OK** to save up to 16 characters. Delete all characters with **Back** and press **OK** to disable. A match must cover the entire decoded message, including case and internal spacing. Leading and trailing spaces are ignored.

5. **Time RX** selects how to interpret incoming time announcements. Use **UTC** (default) for DAPNET. Choose **Quebec** only on a network sending Eastern local wall time on the same addresses and formats. This assumes Toronto rules since 2007 (UTC-5 in winter, UTC-4 in summer). The missing spring hour and repeated fall hour are rejected. It cannot identify a network automatically.
6. **Time display** defaults to UTC. Use Up or Down to select a fixed offset from UTC-12:00 through UTC+14:00 in 15-minute steps, then press **OK**. The clock and stored timestamps use YYYY-MM-DD. There is no automatic daylight saving adjustment.

Allow several seconds for the settings service to save after changes or new pages. The same applies to reading and deleting. A reset before the save can lose recent changes. A firmware version without this feature can drop pager data when saving preferences.

## Receive and read

From unlocked Home on an idle conventional voice channel or VFO, finish any digit entry, stop scanning, dual watch and monitoring, and release PTT. Hold **0**. Confirm **POCSAG** and the dedicated frequency. The frequency below the meter uses five decimal places, for example 439.98750 MHz. The notification row shows received pages and recognized batch sync words (P:2 / S:15). Reading a page does not decrease P. A trailing plus indicates a shortened count. Check the RIC in the inbox or settings. A new message wakes the display and appears at the top. The centered timestamp tracks the last valid signal from any RIC. Below the divider, **Delivered on** shows the previewed page’s stored receive time in the selected time zone. Later traffic leaves that time unchanged. The bottom clock continues to run. The latest accepted preview stays until replaced, dismissed or deleted. Tap **Down** to dismiss it and mark only the newest stored page read without opening it. Repeated taps leave older unread pages untouched. Hold **Down** to scroll the preview and use **Up** to scroll back. PTT is inhibited during paging.

The top strip shows **IDLE** while waiting and **RX** during recognized traffic, plus POCSAG, GPS status when available, held signal bars and battery. The **Signal:** row uses the same horizontal segmented meter as voice reception. The dBm value and bars reflect the most recent validated POCSAG batch, including idle words and traffic for other RICs. Only configured addresses can add messages or start alerts. Dashes mean no reading. The fixed footer shows YYYY-MM-DD and HH:MM:SS from the position service, or dashes without current data. A plus sign means the alert is enabled and a minus sign means it is off. Vib appears only on supported radios.

Press **OK** (left green key) in Pager RX to open the newest stored page and mark it read. An empty inbox opens the list. **Back** (right red key) from a message returns to the list, then **Back** returns to Pager RX. Reception continues in both screens. A new arrival leaves the open copy in place. Return to the list to see the new page.

A button press silences the current burst and retains its usual action. Every enabled and supported indication repeats every 30 seconds (one tone, one LED pattern and one vibration pattern as applicable) while any page remains unread, including after returning to voice. Read or delete all unread pages to stop reminders. A preview alone leaves a page unread. Voice activity can delay a tone. Missed reminders do not accumulate.

From Pager RX, release PTT and press **Back** to restore the previous voice channel or VFO. Paging pauses. From **Messages**, select the final **POCSAG** row. The three newest accepted messages are kept across restarts, newest first. A star marks unread pages. **OK** opens and marks one read. The message timestamp appears in the selected display time when UTC was available at receipt. Press **OK** again to request deletion, then **OK** to confirm or **Back** to cancel. Older messages are replaced when full. Deletion is logical and does not securely erase old flash records.

## Memory and VFO reception

- For a memory, open the channel editor, select **Mode**, press **OK** until **POCSAG RX**, set the RX frequency and hold **OK** to save. Select the saved memory to listen. The transmitter is disabled regardless of stored TX fields.
- In VFO, enter the frequency (for example **43998750** then **OK**), open **Quick** and cycle tile **4** to **POCSAG**. The tile previews POCSAG with TX inhibited. Tap **Back** or **Star** to apply on exit. **OK** on the focused Mode tile continues cycling. Hold **Back** to cancel the pending pager choice and return home. Earlier voice-mode changes still take effect immediately. Both paths listen on the selected RX frequency. Holding **0** from voice still uses the separate global frequency.
- **Back** returns to the previous valid voice selection. Without a usable voice selection it pauses on the receive-only selection. Choose another channel or change the VFO mode to return to voice. Holding **0** on a paused POCSAG selection restarts its receiver.
- Normal shutdown saves an active pager session. After startup check the frequency below the POCSAG status strip. Stored pages do not replay their arrival alerts. Unread reminders can resume after 30 seconds. Before downgrading to older firmware, switch the VFO to a voice mode and back up the codeplug. Older builds may interpret unknown VFO modes as FM.

## Callback and Responded

A matching callback stores the page, returns to voice automatically when a valid selection is available and announces the transition on screen with your selected local alerts. If holding PTT, release it before a fresh press. Other pages leave the pager active. **POCSAG does not authenticate senders.** Anyone able to send a matching page could cause a local mode change. Keep the callback blank if that would be disruptive. No callback sends a reply or keys the transmitter.

**Responded** is a local marker for the callback page. It requires a fresh local PTT press and a successful voice transmission on the restored selection. Opening the page only marks it read. Retuning, restarting or deleting the page ends eligibility. No acknowledgment is sent. If a memory or VFO has no valid return context the receiver stays in paging mode.

See the [decoder limits](../spec/pocsag.md). Do not use this trial for safety-critical alerts.

### Monitor

With no RICs, a POCSAG VFO, memory, long-0 entry or valid startup resume opens **All** with **MON** active. The display reads **No RIC configured - Monitoring Mode activated** until a monitored message arrives. Monitor and Star cannot switch to Self in this state. The temporary three-message buffer stays separate from the personal inbox. Personal alerts and reminders are silent and no callback runs. Stored alert preferences and previous personal messages are retained. A valid supported frequency and working receiver are still required.

Leave Pager RX to edit the list under **Settings > My Radio > POCSAG**. Add the first RIC to restore normal operation on next entry. Remove the last one to resume automatic monitoring on next entry.

With at least one configured RIC, tap the Monitor key (default **SK1**) to toggle **MON**. It starts off for each session and works on the selected paging frequency, including VFO and stored channels. The decoder still requires complete, valid 1200 bit/s text and uses its existing 80-character limit.

With MON enabled, a complete text for another RIC appears with its seven-digit address and position. On your personal preview, **\*: All** switches directly to monitored traffic, including an empty view. **\*: Self** returns directly to your personal preview. In All, tap **Down** for older messages or **Up** for newer ones. Both wrap through the three most recent monitored messages. Returning to All starts with the newest. A fourth monitored arrival replaces only the oldest monitored item. **OK** always opens the personal inbox. Hold **Down** or **Up** to scroll monitored text. Tapping **Down** in Self still marks the newest personal page read and dismisses its preview. Toggle MON off or leave Pager RX to clear the temporary buffer.

Only configured personal RICs use the persistent inbox, unread reminders, alert settings and callback. Monitor does not add to the personal page counter, transmit or forward messages. The dedicated time decoder still handles its specific beacons separately. Monitor only traffic you are authorized to receive.

### Pager clock sources

The centered bottom clock prefers the radio's existing UTC source. Only when that is unavailable, a complete validated function 3 text announcement can supply the bottom clock for up to ten minutes in the current session. The clock advances from receipt without compensating for network delay. Time announcements are unauthenticated. They never set the radio clock, change the RF or delivery timestamps, create inbox entries or trigger a callback. A missing trusted timestamp stays unknown. The independent Time display offset is applied after UTC conversion.

The receiver recognizes Swissphone RIC 200 (two identical XTIME=HHMMDDMMYY blocks) and AlphaPoc RIC 216 (literal YYYYMMDDHHMMSS followed by YYMMDDhhmmss), with years 2007–2099. No personal RIC entry is needed for these beacons. Skyper numeric time and German local RICs 208/224 are excluded. See the [DAPNET protocol examples](https://hampager.de/dokuwiki/doku.php?id=dapnetprotocol) for payloads and function numbers and the [updated RIC assignments](https://hampager.de/dokuwiki/doku.php?id=blog%3Auhrzeitsynchronisation_mit_lokaler_zeitzone) for addresses.

See the [feature matrix](../feature-matrix.md) for board-specific installation and testing links.
