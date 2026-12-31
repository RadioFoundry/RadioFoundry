# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
include boards/dm32/config.mk
# No GPS leaves room for French, which the shared settings leave out; beside it trunked telephone calls don't fit, so
# the maximal builds turn those off, and the TFTP server (about 8 KB) for the same reason (the default has them)
MAXIMAL_SKIP := $(filter-out LANG_FR LANG_DEFAULT_FR,$(MAXIMAL_SKIP)) DMR_TRUNK_GW TFTP TFTP_IDDB
MAXIMAL_VARS += CONFIG_DMR_TRUNK_GW=n CONFIG_TFTP=n
CONFIG_VIBRATE ?= n
BOARD_NOT_WRITTEN += VIBRATE # the motor is held off at boot
CONFIG_GPS ?= n
BOARD_UNSUPPORTED += GPS # no GPS module in the photos or manual
BOARD_UNSUPPORTED += GPS_SKY # no GPS receiver
CONFIG_DMR_CONTROL_STATION ?= n
BOARD_UNSUPPORTED += DMR_CONTROL_STATION # control station mode is the USB network adapter's; no USB data port
BOARD_UNSUPPORTED += NAND_STORAGE # 16 MiB SPI NOR data flash
BOARD_UNSUPPORTED += SPEAKER_SELECT	# one speaker, in the radio
BOARD_NOT_WRITTEN += VOX # the board has no microphone level hook
BOARD_NOT_WRITTEN += BT_HOSTLINK # no Bluetooth serial link is given as the host link's second port
BOARD_NOT_WRITTEN += BT_AUDIO # no hands-free audio path is switched to a Bluetooth module
