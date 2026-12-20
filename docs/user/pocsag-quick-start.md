<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# RadioFoundry POCSAG quick start

Use a pager-enabled build for your DM-32UV, MD-UV390 5 W or MD-UV390 Plus 10 W.
Check the TYT output rating behind the battery. The 5 W and 10 W images are different.
Pager RX listens on one frequency at 1200 bit/s. PTT is blocked. A separate DAPNET
transmitter provides coverage. You can use an existing transmitter without running a hotspot.

## 1. Get a DAPNET pager address

A Radio Identity Code (RIC) is the numeric address used to deliver your pages.
Follow the [DAPNET new-user instructions](https://hampager.de/dokuwiki/doku.php?id=procedurenewuser)
and open a [support ticket](https://support.hampager.de/open.php).

- **Known fixed RIC or eligible DMR ID:** Select **New DAPNET account with RIC** and
  enter the number in the RIC field. RadioFoundry accepts 1 through 2097151.
  If your ID is outside this range, request an assignment. Never truncate it.
- **No RIC yet:** Select **New DAPNET account without RIC** and ask support to assign
  a RIC for your programmable receiver. Confirm the assignment before entering it.
- **Existing account:** Ask support to add your RIC or assign one to your existing
  callsign. You do not need another account.

## 2. Configure the radio

Open **Settings > My Radio > POCSAG**.

1. Set **RX frequency (Hz)** to the locally coordinated paging frequency.
   The default is 439.987500 MHz. Enter `439987500` and press **OK** for that frequency.
2. Choose **Add RIC**, enter your confirmed decimal RIC and press **OK**.
   The radio displays seven digits and accepts up to eight addresses.
3. Enable **Sound** and/or **LED** as desired. Leave **Callback** off for the first test.
4. Keep **Time RX** at **UTC** for DAPNET. **Time display** independently selects
   UTC or a fixed offset without automatic daylight saving changes.

Allow several seconds for settings to save.

## 3. Start listening

| Starting point | Keys and frequency |
| --- | --- |
| Voice channel or VFO | From unlocked, idle Home, stop scanning, dual watch and voice monitoring. Release PTT and **hold 0**. This uses the dedicated **RX frequency (Hz)** above. |
| Memory | Open **OK > 5 (Channels)**. Select a channel with **OK** or choose **New from current**. Set the name and RX frequency. On **Mode**, press **OK** until **POCSAG RX**. Include the channel in a zone and **hold OK** to save. Select the saved channel to listen on its RX frequency. |
| VFO | Open **OK > 4 (Zones) > VFO**. Enter the frequency, e.g. `43998750` then **OK** for 439.98750 MHz. Press **\*** for Quick and cycle **4 (Mode)** to **POCSAG**. Tap **Back** or **\*** to apply at the VFO frequency. Hold **Back** to cancel the pending pager choice. |

Check the frequency under the status bar. **Back** from Pager RX restores the previous
voice selection when available. Otherwise paging pauses safely. Select a voice channel
or voice mode to leave, or hold **0** on the paused selection to resume.

## 4. Read and monitor

- **No RIC configured:** Pager RX opens silent **All** with **MON** active. Monitor
  and Star cannot switch to Self. Add a RIC and reenter for personal alerts.
- **With a RIC:** Tap **Monitor** (normally **SK1**) to enable or disable MON.
  **\*: All** shows other addresses and **\*: Self** returns to personal pages.
  In All, tap **Down** for older or **Up** for newer messages. The three temporary
  entries cannot trigger alerts or callbacks. Monitor only authorized traffic.
- **Personal pages:** Press **OK** to read the newest stored page or use
  **Messages > POCSAG** for the three most recent. **Down** on the personal preview
  marks the latest page read and clears the preview. **Back** leaves the reader.

## 5. Optional DAPNET hotspot and one local test

1. Confirm your authorization, local frequency coordination and modem support.
   Follow [DAPNET's MMDVM guide for Pi-Star or WPSD](https://hampager.de/dokuwiki/doku.php?id=mmdvm).
2. Open a separate [New DAPNET Transmitter ticket](https://support.hampager.de/open.php).
   Provide the requested station details. Wait for approval and keep the transmitter's
   **DAPNET AuthKey** private. It belongs on the hotspot only.
3. Enable POCSAG/DAPNET on the hotspot. Enter the approved transmitter callsign,
   **Radio Frequency POCSAG** and **DAPNET AuthKey**. Follow the assigned transmitter
   group and time slot, if provided. Apply changes and check that DAPNET shows it online.
4. With your RIC configured and Pager RX tuned to the same frequency, use the DAPNET
   web interface to send **one short test to your own callsign**. Choose the smallest
   local transmitter group covering you. Avoid worldwide distribution. Check the inbox.

For more detail, see the [pager guide](pocsag.md) and [channel and VFO guide](07-channels-zones-vfo.md).
