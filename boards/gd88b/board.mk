# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Radioddity GD-88, SoC B: the second receiver. The same HR_C7000 SoC and RF chip pair as
# SoC A, no display, keys or PC connector: it receives what A asks for over the link on UART3 (core/rx2) and plays it
# into A's audio routing. It runs none of the radio core: its start-up is app_gd88b.c. Receive only. The radio, DMR and
# calibration code is A's (boards/gd88/common)
PLATFORM   := hrc7000
MCU_DEFS   := -DHRC_HOST_UART=1 -DHRC_LOADER_CPU_HZ=72000000u -DHRC_CPU_HZ=72000000u
# B stays at the loader's 72 MHz: it draws no screen, and the link, FM and DMR keying and the PA drive points keep time
# there. Less heat than A's 168 MHz
# 2 MB program flash: the debug link's READ_MEM window over it (platform/hrc7000/mem_window.h)
MCU_DEFS   += -DHRC_XIP_FLASH_SIZE=0x200000u
# The RF chips this board drives, by their ID (Makefile, BOARD_RF_CHIPS)
BOARD_RF_CHIPS := bk4819 fd6818
BOARD_DIRS := boards/gd88b boards/gd88/common drivers/rf/rfbus drivers/rf/superhet drivers/rf/bk4819 drivers/rf/bk48xx drivers/rf/fd6818 drivers/rf/at1141 drivers/rf/subaudio drivers/modem/hrc7000 drivers/flash/spi_nand drivers/flash/nand_store
BOARD_INC  := boards/gd88/common
CORE_BASE_DIRS :=
BOARD_CORE_DIRS := core/rx2
# The debug link's text helpers: B's diagnostic lines and the crash log's summary use them. RTOS_TASK's create, the
# build's task stacks and the kernel's own static task memory (app/rtos_static.h): every task on B uses them, with
# none of core/app's radio-core code
BOARD_CORE_FILES := core/debuglink/dl_fmt.c core/app/rtos_static.c core/app/task_stacks.c
# Its own debug link server, answering through A (core/rx2/rx2_dl.c, docs/spec/rx2-link.md 2.3): the log ring, the
# chip checks, its RF chips' registers (CHIP_REG) and the crash log's view sections, without the debug link itself. B has no host port, so this is its
# debug link; GD88B_DEBUG=0 builds it without (B then answers every forwarded command "unknown")
ifneq ($(GD88B_DEBUG),0)
BOARD_CORE_FILES += core/debuglink/dlog.c core/debuglink/dl_chip.c core/debuglink/dl_crash_view.c core/debuglink/dl_mem.c \
	core/debuglink/dl_mem_target.c core/debuglink/debuglink_chipreg.c
MCU_DEFS += -DCONFIG_RX2_DL_SERVER=1
endif
# The image starts where B's IAP loader jumps, with the BL2 (boot/gd88b): it offers the boot ROM's handshake on
# the link (UART3), for a minute when the application asked for it, then runs the application right after it
APP_BASE   := 0x0300C000
BOOT_STAGE := gd88b
BOOT_SIZE  := 0x1000
BOOT_DEFS  := -DBOOT_WINDOW=10
BOOT_SIGNATURE := 2c1101c0
