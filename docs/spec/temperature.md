<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Temperature sensors and the fan

Many radios carry a temperature sensor the firmware can read: a thermistor at the power amplifier, one on the board or
in the battery pack, and every MCU's own. A board lists its sensors in `board_t.temp` (`hal/hal_temp.h`); the core
reads them on request (`core/app/temp.c`) for the debug link and SNMP. Which radios have which sensors:
[feature-matrix.md](../feature-matrix.md) and each radio's hardware page.

The readings are built only for radios whose board lists sensors (the `BOARD_TEMP` trait,
[build-config.md](../build-config.md)). Elsewhere the `sensors` view shows `sensor.count=0` and the SNMP table has no
rows.

What a board does with a reading itself (running a fan, cutting the TX power back) stays in the board. The core only
reports, apart from one consumer: the over-temperature monitor (section 4), which acts on the MCU's own sensor.

## 1. A sensor

| Field | Meaning |
| --- | --- |
| `kind` | `TEMP_KIND_PA`, `TEMP_KIND_BOARD`, `TEMP_KIND_MCU` or `TEMP_KIND_BATTERY` |
| `read_mv` | the sensor's output in mV, or NULL for a sensor that only gives degrees |
| `read_dc` | the temperature in 0.1 degree C, read directly (a digital sensor, an MCU's sensor with its factory constants), or NULL to use the curve. It may answer false: no reading now |
| `curve`, `curve_len` | points of mV and 0.1 degree C, in mV order, rising or falling with temperature the same way throughout. NULL while the board doesn't know the sensor's curve |

`hal_temp_t.fan_on` (optional) says whether the fan the firmware drives runs now.

## 2. Readings

`temp_read` gives each sensor's kind, its mV (when it has `read_mv`) and its temperature (from `read_dc`, else from
the curve). `temp_curve_dc` interpolates linearly between the two points around the reading and rounds to the nearest
0.1 degree. A reading outside the curve gets the end point's temperature. A board without a curve still reports mV,
so a sensor is useful before it is calibrated: a curve is two or more readings at known temperatures.

## 3. Where it shows

| Where | What |
| --- | --- |
| Debug link view `sensors` ([debuglink.md](debuglink.md) 3.7) | `sensor.count`, then per sensor `sensor.<i>.kind` (`pa board mcu battery`), `sensor.<i>.mv`, `sensor.<i>.dc`, `-` where there is none; `fan.on` (`-` without a fan hook) |
| SNMP ([snmp.md](snmp.md) 4) | rfoundryTempTable: a row per sensor (the first four) with kind, mV and 0.1 degree C, a cell missing where the sensor has none; rfoundryFanState |

## 4. The over-temperature monitor

The monitor ([radio-features.md](radio-features.md) 5.8, `CONFIG_THERMAL`) is a consumer of this framework, not a second
reader of the sensor. Once a second the radio core asks `temp_kind_dc` for the first sensor of kind `TEMP_KIND_MCU` in
`board_t.temp` that has a temperature now, and hands that reading to `core/radio/thermal.c`. The thresholds, the TX halt
and the UI are the monitor's, behind the switch; this page and `temp.c` know nothing of them.

| Rule | Meaning |
| --- | --- |
| Where the reading comes from | the board lists a `TEMP_KIND_MCU` sensor with `read_dc` (`BOARD_TEMP`). Without one the monitor has no reading and the board lists `THERMAL` in `BOARD_NOT_WRITTEN`. A board whose only sensor is a PA thermistor has none |
| Which builds have it | on by default where the board lists that sensor. A board short of flash lists `THERMAL` in `BOARD_DEFAULT_OFF` and can make the default follow its clock profile: on at the faster clock, off at the standard one ([feature matrix](../feature-matrix.md)). A custom build can turn it on at the standard clock; a build at the STM32F4's 144 MHz profile stops without it (`platform/stm32f4/platform.mk`) |
| The calibration | the sensor's, in the board's provider. An STM32F4 board's `read_dc` answers false until its ADC readings have settled, then gives `stm32_ts_read_c10` (`platform/stm32f4/temp_sensor.c`): the factory points, or TS_CAL1 alone with the data sheet slope, or the typical slope ([debuglink.md](debuglink.md) 3.7) |
| One view of the reading | the `sensors` view carries the MCU sensor's `sensor.<i>.dc` and, in a `CONFIG_THERMAL` build, the monitor's keys after `fan.on`: `thermal`, `thermal.c10` (the reading it last acted on, the test value while one is set), `thermal.warnings`, `thermal.popups`, `thermal.halts`, `thermal.off`, `thermal.test` |
| The test hook | RADIO op 47 puts a temperature in the monitor's input in place of the sensor's; it does not change what the sensors view reports for the sensor |

Code: `hal/hal_temp.h`, `core/app/temp.c`; tests in `tests/host/tempTest.c` (an STM32F4 board's reading and levels through
the framework).
