# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
include boards/dm32/config.mk
# No GPS leaves room for French, which the shared settings leave out; beside it trunked telephone calls don't fit, so
# the maximal build turns those off (the default has them)
MAXIMAL_SKIP := $(filter-out LANG_FR LANG_DEFAULT_FR,$(MAXIMAL_SKIP)) DMR_TRUNK_GW
MAXIMAL_VARS += CONFIG_DMR_TRUNK_GW=n
# The TFTP server (codeplug and ID database files over PPP) is off, and stays out of the maximal build: the app region
# had no room left beside the rest. The codeplug and the ID database still go in over the serial host link
CONFIG_TFTP ?= n
MAXIMAL_SKIP += TFTP TFTP_IDDB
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
BOARD_NOT_WRITTEN += NET_WEBCTL_MIC # its network link is PPP on the programming cable: the page's 16-bit audio is too much for it, and ADPCM isn't written there
