# RT-4D bring-up checklist

Status: draft. Do not flash until the factory SPI backup is verified.
Related: `docs/testing/rt4d-winvm-dmr-update.md` for the Windows UTM VM
HF6853/DMR OEM update runbook (relay, VNC, ACK verification).

## 0. Preservation

- [ ] Full 16 MB SPI dump, e.g. `backups/rt4d-spi-16mb-20261210.bin`.
- [ ] Record size and SHA-256; confirm reads at 4/8/12 MB are non-empty.
- [ ] Keep the stock codeplug and calibration; do not overwrite the protected
      vendor loader.

## 1. Confirm the memory map

- [x] Vendor bootloader end / application base (`APP_BASE`) = **`0x08002800`**
      (first 10 KB preserved; verified from VTOR, reset vector and image size).
- [x] Internal flash is 256 KB; external SPI NOR is 16 MB.
- [x] Sector geometry: 2 KB internal sectors.

## 2. Clock tree

- [x] PLL: HICK 48 MHz, MS 1, NS 96, FR `/16` → **144 MHz** SYSCLK.
- [x] AHB `/1` 144 MHz, APB1 `/2` 72 MHz, APB2 `/1` 144 MHz; flash 4 wait
      states (`FLASH->PSR = 0x154`), PWC `LDOOV = 3`.
- [ ] Confirm the UART/SPI prescalers the drivers use against the 72/144 MHz
      buses.

## 3. Display

- [x] Identify the 128×64 controller (ST7565/UC1701 class; schematic module
      `LCD-144TFT/GV12864GF`, OpenRTX init is ST7565-style).
- [ ] Capture the init command sequence, reset timing and backlight PWM.
- [ ] Bring up a test pattern on PB3/PB5/PA15/PB4/PF6/PA3.

## 4. Input

- [x] Column/row assignment confirmed: KEYOUT1-4 = PA0/PA1/PF0/PB0,
      KEYIN1-4 = PF1/PA8/PA9/PB11 (schematic RT4DDLT01 V2.1 sheet 2).
- [x] Matrix key map confirmed from the printed key legends (S501-S516).
- [ ] Side keys: KEYIN1 is grounded by S517; KEYIN2/KEYIN3 also read as side
      keys in OpenRTX. Driver now suppresses those lines during the matrix scan.
- [ ] Confirm PTT on PA12 and the shared USART6 RX behavior.
- [ ] Verify side keys and the bootloader/menu key.

## 5. Storage

- [ ] Read the SPI NOR JEDEC ID.
- [ ] Map codeplug, calibration and protection ranges.
- [ ] Verify read/write on a disposable sector only.

## 6. Baseband and RF

- [ ] Determine PA6/PA7 UART parameters and framing.
- [ ] Confirm the PA4/PA10/PF8/PB1 audio and power sequencing.
- [ ] BK4819 bit-banged SPI init on PB9/PB7/PB8.
- [ ] BK1080 I2C on PC13/PC14.
- [ ] Receive-only test before any transmit.

## 7. Packaging

- [ ] Fill the `TODO` entries in `boards/rt4d/board.toml` and `board.mk`.
- [ ] Run `tools/boards.py check` in a RadioFoundry checkout.
- [ ] Add the board to CI and the site registry.
