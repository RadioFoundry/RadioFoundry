# RadioFoundry firmware for the AnyTone BT01 hand mic (beta)

Our own firmware for the BT01 Bluetooth hand mic of the AT-D578UV III Plus. It replaces only the mic's program: the
mic's own 16 KB startup program (its update mode) is never written, so stock firmware can always go back on.

**Beta.** What works today:

- start-up with RadioFoundry's splash, then a home screen in RadioFoundry's style (status strip, main band large, the
  other band, the last call, a hint bar);
- the link to the radio over Bluetooth or the cable: sync, channel and zone up/down, PTT;
- the screen upright, sideways either way or upside down: hold `#` for 1 s (not kept after power-off yet);
- a USB port (1209:0001) with a text console and RadioFoundry's debug link (`tools/rfoundry_debug.py`).

Not yet: menus and the other keys (MENU only shows its code), settings kept across power-off, battery level, the
noise-reduction chip. The radio side of the BT01 link is RadioFoundry/RadioFoundry#1660.

## Install

1. Mic off. Hold **PTT + PF3**, then press **power**; keep holding until the red light blinks. The mic shows up on USB
   as a serial port (2E3C:5740).
2. Write `beta/BT01_RF_b13.spi` (with the `.CDI` and `.CDD` beside it) with AnyTone's firmware updater, as for a stock
   BT01 update, or with
   ```
   python flash_mic.py beta/BT01_RF_b13.CDD
   ```
   (needs pyserial; it checks the device says `BT-MIC` first, and writes from 0x08004000 only). About 2 s.
3. Turn the mic off and on: RadioFoundry's splash, then the home screen once it has synced with the radio. The
   build number is in `python bt01_debug.py version` and the console's first line (`python bt01_console.py`).

**Back to stock:** the same update mode, then AnyTone's BT01 V1.03 files with AnyTone's updater, or
`python flash_mic.py --restore BT01_V1.03_20261107.CDD` (its `.CDI` and `.spi` beside it).

## Debug link

`python bt01_debug.py <command>` finds the mic and runs `tools/rfoundry_debug.py`: `version`, `diag`, `log --follow`,
`screenshot -o shot.png`, `key up`, `ptt --seconds 2`, `crash`, `watchdog`, `support`, `chip`, `peek ADDR:LEN`,
`bt "AT+VER?"`, `reboot`. Its own: `trace on|off|at|link|keys`, `live`, `screen upright|left|right|flipped`.
Nothing on the link writes flash; memory reads are limited to flash, RAM, the ID bytes and NVIC/SCB.

`python bt01_console.py` is the text console (`help` lists its commands); `--report` saves version, status and the
last crash in one go. `dump_bootloader.py` saves the mic's startup program to your PC (keep it there: never commit it).

After a crash the LED blinks red in groups: the count is the start-up step that crashed (see `startup.c`).

## Build

```
CROSS=<path>/arm-none-eabi- sh build.sh       # writes out/BT01_RF_bNN.CDD/.CDI/.spi, NN = BUILD_NO in console.h
sh check.sh                                   # vector table, no flash-controller access, stack
```

It links no C library (`-nostdlib`, `minilibc.c`), so a toolchain without Cortex-M multilibs can't slip ARM-mode code
in. Fonts come from `core/ui/fonts`. The hardware facts are in [HARDWARE.md](HARDWARE.md).
