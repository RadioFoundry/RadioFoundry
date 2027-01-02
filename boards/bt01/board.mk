# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# AnyTone BT01, a Bluetooth hand mic: AT32F403A, a 240x320 ST7789V on an 8-bit bus, a Bluetooth
# module on a UART. It is no radio and runs none of the radio core: its start-up is app_bt01.c, its screens and its
# side of the radio's link are here
PLATFORM   := gd32f30x
MCU        := at32f403a
# The image starts at 0x08004000, after the 16 KB bootloader
APP_BASE   := 0x08004000
# Twice the platform's: the mic's one task runs the link, the menus and the screen
STACK_MARGIN := 128
BOARD_DIRS := boards/bt01 drivers/display/st7789
CORE_BASE_DIRS :=
# RTOS_TASK's create, the build's task stacks and the kernel's own static task memory; the debug link's text helpers and
# framing; the image's hash for the support info
BOARD_CORE_FILES := core/app/rtos_static.c core/app/task_stacks.c core/debuglink/dl_fmt.c core/debuglink/dl_frame.c \
	core/debuglink/dl_crash_view.c core/support/sha256.c core/storage/storage.c \
	core/stubentry/stub_load.c
# The BL2 (boot/gd32f30x) takes the 16 KB at APP_BASE: with no application to start it shows its screen and takes the
# flash stub over USB. The staging area is the first 256 KB of the second bank; the menu cache and the mic's settings
# follow it (flash_bt01.h)
BOARD_FOTA_AREA := 0x08080000
BOARD_FOTA_SIZE := 0x00040000
BOOT_STAGE := gd32f30x
BOOT_SIZE  := 0x4000
BOOT_KEPT  := 0x20017EF0
BOOT_SIGNATURE := 00c00020
BOOT_BOARD_SRC := boards/bt01/stage_bt01.c
BOOT_SHARED_SRC := platform/gd32f30x/dac.c boards/bt01/panel.c drivers/display/st7789/st7789.c
