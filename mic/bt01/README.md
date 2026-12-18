# RadioFoundry firmware for the AnyTone BT01 hand mic (alpha)

Our own firmware for the BT01 Bluetooth hand mic of the AT-D578UV III Plus. It replaces only the mic's program: the
mic's own 16 KB startup program (its update mode) is never written, so stock firmware can always go back on.

**Alpha 85.** Builds are named Alpha and a number, on the mic's start screen and in the file names. What works today:

- start-up with RadioFoundry's splash, then a home screen in RadioFoundry's style (status strip, main band large, the
  other band, the last call, a hint bar);
- the link to the radio over Bluetooth or the cable: sync, channel and zone up/down, PTT;
- your voice over Bluetooth (Alpha 20): the mic's noise-reduction chip is woken and switched to transmit at
  each press, without which no voice leaves the mic (`nr.c`);
- with a radio running RadioFoundry, the radio's own menus (Alpha 51): its main menu and every screen under it as the
  radio has them (Contacts, Messages, Recent, Zones, Channels, Tools, Settings), the radio sending each screen's rows
  and doing what OK on a row does there, its own screen left as it was (a screen that isn't a list, such as typing a
  text, opens on the radio). Each radio's screens are kept in the mic's flash (`mcache.c`, 254 KB of bank 2 between
  the update area and the settings): a screen's text and up to 40 rows (the rest of a list is asked for in the
  background), and where each row's OK went. A screen opened before shows at once, a row that opened a screen opens
  it again at once (the radio's answer checks it), and the radio's rows then bring it up to date; another radio, or a
  radio's new firmware, is kept apart. Settings > Mic > Menu cache says how much is kept, and OK clears it (Alpha 53). The mic asks for a list's rows only when none are on their way (another request made the radio start again and
  send rows twice): with the radio's faster rows, Tools opens whole in 0.7 s (Alpha 54).
- With no link (the radio out of range or off), MENU opens the mic's own settings and says "No link: mic settings
  only"; before, every key did nothing. The radio's menus come back with the link, which the mic finds again by
  itself (about 25 s on the bench) (Alpha 55).
- Settings > Mic > Bluetooth: OK turns the mic's Bluetooth module off (no radio can find or reach it, so another mic
  can pair; the screen says "BT OFF"; the cable still works) or on again (it reconnects to its radio in a few
  seconds). Kept across power-off (Alpha 56).
- A radio screen whose rows change (a search's result coming in) counts as a key for the menu's 15 s close: the
  result stays up 15 s after it came (Alpha 57).
- Settings > Mic > Volume (Off, 1-10, 5 at first) sets how loud the mic plays: the mic sends it to a radio running
  RadioFoundry (frame 7B), which sets its own audio level to it while the mic is linked; the radio's knob no longer
  changes the mic (Alpha 58). The BT module's own gain (AT+SPKGAIN) did nothing. No "Radio" choice for volume any
  more (Alpha 59). Settings is the mic's copy of the radio's Settings
  groups, then Mic, the mic's own settings. With a stock radio the mic's own small menu (Alpha 50): Zones, Tools,
  Settings.
  MENU opens it, up / down move, MENU picks, EXIT backs out, digits jump to a row (Alpha 21-22). Settings > Mic:
  speaker volume, mic gain (never 0 from the menu), the noise-reduction chip's level (the last two "Radio" until
  changed), key beep, brightness, dim after, rotate (portrait or landscape for a car mount), About. Zones (a list of
  the radio's zones; the mic steps the radio there one zone key at a time); Tools > Position (the radio's position
  page), Tools > Main band A/B (`menu.c`);
- Home follows the radio: with dual watch off the one channel fills the screen, with the radio's channel line
  (talk group, color code, slot, or the tone) under it and the encryption badge on the zone line (Alpha 60-62).
  Menu cache space is cleared in the background, so the mic never pauses while it is (Alpha 72). In a dual
  watch each band plays at its own volume; the keys and Settings > Mic > Volume set the main band's (Alpha 73). Idle, Home shows the
  last call heard and how long ago, as the radio's Home does (Alpha 76).
- the mic's battery in the top strip (`batt.c`, Alpha 84): three bars at the stock firmware's levels, green on a PC's USB,
  amber at one bar, red with none; "Battery low" with a beep at its low level, again every 5 minutes; the voltage in
  Settings > Mic > About. Alpha 85 sees the USB cable pulled (no frame starts from the PC for 500 ms);
  before, the icon stayed green and the low battery notice never came. Checked on and off USB, not yet over a full discharge
- Talk Permit Tone (Alpha 79-83): three short beeps when the radio is on the air after PTT, a long one when it refuses.
  Off and on in Settings > Mic > Sound, with the key beep. It needs a radio firmware that says so (frame 7C,
  `bt01_rf.h`); the top strip's mode word (P25, NXDN) and SCAN come from the radio's state frame the same way
- (Alpha 23-24) the P1-P3 keys (press, long, 3 s) and the top and front keys, each set in Keys; key lock; three long
  beeps when the link is lost, two short ones when it is back; themes (dark, light, night, high contrast); text size
  (normal, small, large); a Bands view (dual, single, A or B); a battery log kept in RAM (`batlog.c`);
- with a radio running RadioFoundry (its own frames, `bt01_rf.h`; a stock radio just acks them): the signal in S
  units, the channel's encryption badge, the caller's ID and name, the radio's supply voltage, the
  receiving band in the single view, the radio's zone names in Zones, VFO as its first row (as on the radio), a channel or VFO frequency
  typed on the keypad (a frequency in the big frequency line), radio functions on the P keys
  (monitor, dual watch, A/B, power and more) and Menu > Tools > Net > Zeroize keys (confirmed on the radio); the radio's own messages
  ("Radio silence off") small on the bottom row (Alpha 33-34); Menu > Settings, a copy of the radio's own
  Settings kept on the mic (Alpha 40): the radio sends them all when the mic connects and a setting again whenever it
  changes, so a change on either side shows on both and the menu opens at once; Menu > Messages (the radio's texts, "N new" in the menu, read on
  the mic and marked read on the radio; MENU on one talks back to its sender), Recent (MENU on one: PTT talks
  to that station) and Menu > Tools > Net > Status (a radio with a net: its net and keys) (Alpha 44-49; Tools holds Position and Net, as
  on the radio, Alpha 49). The mic's own settings are Settings > Mic;
- the bottom row labels the keys under it: MENU (green) on the left, EXIT (red) on the right, a note or the radio's
  voltage between them; the power key turns the mic off after a 2 s hold, with a notice from 0.5 s (Alpha 25-26);
- volume on the CH keys: a short press of the power key switches CH+ / CH- between channel and volume, as on the
  stock mic;
- the mic's own settings kept across power-off, in the last 2 KB of its flash (`settings.c`);
- the screen dims after 30 s without a key or a call (the first key only lights it);
- the screen upright, sideways either way or upside down: hold `#` for 1 s, or Display > Rotate;
- a USB port (1209:0001) with a text console and RadioFoundry's debug link (`tools/rfoundry_debug.py`);
- updates over USB with no keys to hold (Alpha 14 and later): `python flash_mic.py` with the mic on and plugged in.

Not yet: the book, the radio's own settings from the mic, a battery percentage (the battery log measures the curve first). Not checked yet: radio audio on the mic's speaker, cable mode, voice
level next to stock. The
radio side of the BT01 link is RadioFoundry/RadioFoundry#1660.

## Install

The first time (or from stock firmware), through the mic's update mode:

1. Mic off. Hold **PTT + PF3**, then press **power**; keep holding until the red light blinks. The mic shows up on USB
   as a serial port (2E3C:5740).
2. Write `beta/BT01_RF_alpha85.spi` (with the `.CDI` and `.CDD` beside it) with AnyTone's firmware updater, as for a stock
   BT01 update, or with
   ```
   python flash_mic.py --keys beta/BT01_RF_alpha85.CDD
   ```
   (needs pyserial; it checks the device says `BT-MIC` first, and writes from 0x08004000 only). About 2 s.
3. Turn the mic off and on: RadioFoundry's splash, then the home screen once it has synced with the radio. The
   build ("Alpha 85") is on the start screen, in `python bt01_debug.py version` and the console's first line
   (`python bt01_console.py`).

After that, with the mic running Alpha 14 or later and on USB, no keys: `python flash_mic.py FILE.CDD` (or no file:
the newest `out/BT01_RF_alphaN.CDD`). The image goes into the mic's spare flash first (0x08080000), the mic checks its
length, CRC-32 and vector table, and only then copies it over the running program and restarts (`selfupd.c`; about 2
s, the screen says "Installing update"). A bad transfer is refused and the old build keeps running. If power is lost
during the copy itself, update mode above still works: the startup program is never in reach.

**Back to stock:** the same update mode, then AnyTone's BT01 V1.03 files with AnyTone's updater, or
`python flash_mic.py --restore BT01_V1.03_20261107.CDD` (its `.CDI` and `.spi` beside it).

## Debug link

`python bt01_debug.py <command>` finds the mic and runs `tools/rfoundry_debug.py`: `version`, `diag`, `log --follow`,
`screenshot -o shot.png`, `key up`, `ptt --seconds 2`, `crash`, `watchdog`, `support`, `chip`, `peek ADDR:LEN`,
`bt "AT+VER?"`, `reboot`. Its own: `trace on|off|at|link|keys`, `live`, `screen upright|left|right|flipped`.
The only flash writes are the USB update's (command 0x42, `flash_mic.py`), from 0x08004000 up; memory reads are
limited to flash, RAM, the ID bytes and NVIC/SCB.

`python bt01_console.py` is the text console (`help` lists its commands); `--report` saves version, status and the
last crash in one go. `dump_bootloader.py` saves the mic's startup program to your PC (keep it there: never commit it).

After a crash the LED blinks red in groups: the count is the start-up step that crashed (see `startup.c`).

## Build

```
CROSS=<path>/arm-none-eabi- sh build.sh       # writes out/BT01_RF_alphaN.CDD/.CDI/.spi, N = BUILD_NO
sh check.sh                                   # vector table, flash-controller users, stack
```

It links no C library (`-nostdlib`, `minilibc.c`), so a toolchain without Cortex-M multilibs can't slip ARM-mode code
in. Fonts come from `core/ui/fonts`. The hardware facts are in [HARDWARE.md](HARDWARE.md).
