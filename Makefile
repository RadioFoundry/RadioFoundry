# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
## Firmware build, one tree for every radio:
##
##   make BOARD=<radio>         -> build/<radio>/rfoundry_<radio>.{elf,bin,map}, plus rfoundry_<radio>_codec.bin when the
##                                 radio's stock firmware is in codecs/ (codecs/README.md)
##   make BOARD=<radio> size    -> section sizes and the space left before the codec
##   make BOARD=<radio> ram-report -> static RAM by directory, object and symbol (docs/dev/ram.md)
##   make test                  -> host tests (no BOARD needed)
##   make                       -> lists the boards
##
## Each board says its platform, image address and source directories in boards/<board>/board.mk, and how it
## differs from its platform's defaults (platform/<platform>/platform.mk, config.mk, common.ld, FreeRTOSConfig.h).
## Every *.c in the listed directories is built, so adding a file needs no Makefile change.

# The flashing tools' view of the board registry (tools/boards.py), regenerated when one of its sources changes. Every
# build and the host tests depend on it, so a board.toml edit reaches rfoundry without a separate step. Without a
# Python 3.11 (tools/rfoundry_python.sh) it stays as it is, with a note; tools/boards.py check fails on a stale copy
REGISTRY_JSON := tools/rfoundry/rfoundry/registry.json
REGISTRY_SRC := $(wildcard boards/*/board.toml boards/*/board.mk boards/*/config.mk boards/*/*.ld boards/*/*.c \
	boards/*/pins.h platform/*/platform.toml platform/*/platform.mk platform/*/config.mk) tools/boards.py
RFOUNDRY_PYTHON = $(shell tools/rfoundry_python.sh 2>/dev/null)
$(REGISTRY_JSON): $(REGISTRY_SRC)
	@py="$(RFOUNDRY_PYTHON)"; if [ -n "$$py" ]; then "$$py" tools/boards.py json --for rfoundry --out $@ && touch $@; \
	else echo "note: $@ is older than the board registry; no Python 3.11 to regenerate it (tools/rfoundry_python.sh)"; fi
registry: $(REGISTRY_JSON)
.PHONY: registry
# the rule above is the first in the file: plain make still means all
.DEFAULT_GOAL := all

# The standalone /ws demo page carries a copy of the radio page's screen and audio decoders; this brings the copy up
# to date (site/tests/wsdemo.test.mjs fails until it is)
ws-demo:
	python3 -I tools/sync_ws_demo.py
.PHONY: ws-demo

# No default radio: an image for the wrong one is easy to miss. Without BOARD, only the host tests run; anything else
# lists the boards
ifeq ($(BOARD),)
test: $(REGISTRY_JSON)
	$(MAKE) -C tests/host
.PHONY: test
ifneq ($(filter-out test registry ws-demo,$(or $(MAKECMDGOALS),all)),)
$(error say which radio: make BOARD=<board>, one of: $(sort $(patsubst boards/%/board.mk,%,$(wildcard boards/*/board.mk))))
endif
else
include boards/$(BOARD)/board.mk
# Board values, not feature switches (docs/build-config.md, Board build variables): board.mk sets them where the radio
# differs, the command line overrides. The display's safe area in pixels, the edges the bezel or lens hides
# (DISPLAY_INSET sets all four)
DISPLAY_INSET ?= 0
DISPLAY_INSET_TOP ?= $(DISPLAY_INSET)
DISPLAY_INSET_BOTTOM ?= $(DISPLAY_INSET)
DISPLAY_INSET_LEFT ?= $(DISPLAY_INSET)
DISPLAY_INSET_RIGHT ?= $(DISPLAY_INSET)
# The DMR data service's air queue in octets (docs/spec/dmr-data.md 12.6.1): queued packets take their own length plus
# a 36-octet header. 2048 holds two longest packets (612) with room to spare, a zone's four fragments, or about
# thirteen 120-octet datagrams
DMR_AIR_QUEUE_BYTES ?= 2048
# The gap the data service keeps after our own data transmission before it keys up for another, in ms (0: none;
# docs/spec/dmr-data.md 12.6). A workaround: receivers lost a packet that came in a new transmission right after
# ours ended, cause not yet known; packets to the same destination go in one transmission instead, with no gap
DMR_DATA_TX_GUARD_MS ?= 250
BOARD_VALUE_DEFS := $(foreach v,DISPLAY_INSET_TOP DISPLAY_INSET_BOTTOM DISPLAY_INSET_LEFT DISPLAY_INSET_RIGHT \
	DMR_AIR_QUEUE_BYTES DMR_DATA_TX_GUARD_MS,-D$(v)=$(strip $($(v))))
# A release variant (config/variants/<name>.mk): a preset that turns features off. Read before the board's defaults,
# so it wins over them and the command line wins over it. Empty: the full default build (docs/build-config.md)
VARIANT ?=
ifneq ($(VARIANT),)
ifeq ($(wildcard config/variants/$(VARIANT).mk),)
$(error unknown VARIANT=$(VARIANT): the variants are $(basename $(notdir $(wildcard config/variants/*.mk))))
endif
include config/variants/$(VARIANT).mk
endif
-include boards/$(BOARD)/config.mk
# The platform's defaults, after the board's: ?= keeps the first value, so the board's wins
-include platform/$(PLATFORM)/config.mk
# The board values' old switch-style names (CONFIG_DISPLAY_INSET_LEFT ...): a board, variant or command line that still
# sets one stops the build, which would otherwise take the default without a word
$(foreach v,DISPLAY_INSET DISPLAY_INSET_TOP DISPLAY_INSET_BOTTOM DISPLAY_INSET_LEFT DISPLAY_INSET_RIGHT DMR_AIR_QUEUE_BYTES \
	DMR_DATA_TX_GUARD_MS,$(if $(filter-out undefined,$(origin CONFIG_$(v))),$(error CONFIG_$(v) is a board value now: \
	$(v) in board.mk or on the command line (docs/build-config.md))))
# What the board or platform lists as unsupported or not written is off by default: the list is enough, no
# CONFIG_X ?= n beside it (docs/build-config.md). A command-line CONFIG_X=y still builds it
$(foreach f,$(sort $(BOARD_UNSUPPORTED) $(BOARD_NOT_WRITTEN)),$(eval CONFIG_$(f) ?= n))
include config/features.mk
include platform/third_party.mk
include platform/$(PLATFORM)/platform.mk
$(TP_CHECK)

# Hardware build options: hardware versions one image can't serve (a radio sold with UHF and VHF boards). board.mk names
# them in BUILD_OPTIONS and lists each one's values in <NAME>_VALUES, the default first; board.toml [[build_options]]
# only adds the words people read (tools/boards.py check holds the two to the same values). Each value reaches C as
# RFOUNDRY_<NAME>_<VALUE> = 0 or 1 (RFOUNDRY_BAND_VHF). A non-default value names the build directory and the image
# (build/md380-vhf/rfoundry_md380-vhf.bin), the names tools/release.py and rfoundry look for
upper = $(shell echo '$1' | tr a-z- A-Z_)
$(foreach o,$(BUILD_OPTIONS),$(eval $(o) ?= $(firstword $($(o)_VALUES))))
$(foreach o,$(BUILD_OPTIONS),$(if $(filter $($(o)),$($(o)_VALUES)),,$(error $(o)=$($(o)) is not a $(BOARD) build: \
	the values are $($(o)_VALUES))))
OPTION_SUFFIX := $(subst $() ,,$(foreach o,$(BUILD_OPTIONS),$(if $(filter-out $(firstword $($(o)_VALUES)),$($(o))),-$($(o)))))
OPTION_DEFS := $(foreach o,$(BUILD_OPTIONS),$(foreach x,$($(o)_VALUES),-DRFOUNDRY_$(call upper,$(o)_$(x))=$(if $(filter $(x),$($(o))),1,0)))
MCU_DEFS += $(OPTION_DEFS)
# Hardware options (hal/hal_hwopt.h): a board that has some says BOARD_HWOPTS := y in its board.mk. The others build
# none of the code that lists, asks for and stores them
MCU_DEFS += -DRFOUNDRY_HWOPTS=$(if $(filter y,$(BOARD_HWOPTS)),1,0)
# Hardware traits few boards share (hal/hal_traits.h): a board that has one says BOARD_<TRAIT> := y in its board.mk
# (BOARD_NO_PCM in its config.mk). The others build none of the code for it
BOARD_TRAITS := PACKET_MODEM NO_PCM SLOPE_TAP VOLUME_B KNOB_FILTER TEMP HELD_STAR_QUICK CHARGE NXDN_MODEM RX_SETTLES POWER_BUTTON AIR_PCM_TX
MCU_DEFS += $(foreach t,$(BOARD_TRAITS),-DRFOUNDRY_$(t)=$(if $(filter y,$(BOARD_$(t))),1,0))
# The image's one HR_C chip: its description is a constant (hrc_chip in hrc.h), and the link leaves out nearly all
# the shared code for what only the other chip does
MCU_DEFS += $(foreach c,hrc5000 hrc6000,$(if $(filter drivers/modem/$(c),$(BOARD_DIRS)),-DRFOUNDRY_HRC_CHIP=$(c)_chip))
# The voice path on the MCU (core/dmr/ambe/ambeVoice.c) needs its PCM audio (hal/hal_traits.h)
MCU_DEFS += -DRFOUNDRY_MCU_VOICE=$(if $(filter y,$(BOARD_NO_PCM)),0,1)
MCU_DEFS += $(if $(filter drivers/modem/hrc5000,$(BOARD_DIRS)),-DRFOUNDRY_HRC_VOICE_AT_TICKS=1)
MCU_DEFS += $(if $(filter drivers/modem/hrc6000,$(BOARD_DIRS)),-DRFOUNDRY_HRC_VOICE_AT_TICKS=0)
# APRS receive from the shared PCM stream: a board whose audio tap gives FM receive audio (hal_audio_tap.h
# AUDIO_TAP_FM_RX) says BOARD_APRS_TAP := y in its board.mk. The others receive through board.afsk and build no stream
# for APRS (its buffers cost about 6.5 KB of RAM)
# YSF VW on a board whose vocoder lends no memory (its modem codes the DMR voice): BOARD_YSF_VW_OWN := y in its
# board.mk gives the full-rate voice a block of its own beside the YSF engine (radio_air.h), up to about 4.5 KB of RAM
MCU_DEFS += -DRFOUNDRY_YSF_VW_OWN=$(if $(filter y,$(BOARD_YSF_VW_OWN)),1,0)
MCU_DEFS += -DRFOUNDRY_APRS_TAP=$(if $(filter y,$(BOARD_APRS_TAP)),1,0)
# The sixth character of the APRS tocall (APRDF?, docs/spec/aprs.md 4.2): board.toml aprs_tocall, one per radio
# (tools/boards.py check validates the file; this only reads the value, and refuses a build without a valid one)
APRS_TOCALL_ID := $(shell sed -n "s/^aprs_tocall[ 	]*=[ 	]*[\"']\([^\"']*\)[\"'].*/\1/p" boards/$(BOARD)/board.toml 2>/dev/null)
ifeq ($(filter $(APRS_TOCALL_ID),1 2 3 4 5 6 7 8 9 A B C D E F G H I J K L M N O P Q R S T U V W X Y Z),)
$(error boards/$(BOARD)/board.toml: aprs_tocall "$(APRS_TOCALL_ID)" is not one character 1-9 or A-Z (docs/dev/board-registry.md))
endif
MCU_DEFS += -DAPRS_TOCALL_ID='"$(APRS_TOCALL_ID)"'
# The fastest APRS receive audio the board gives (board.afsk rx_rate_hz; the audio mux's copy is 8 kHz): sizes the
# demodulator's bit of input (core/aprs/afsk.h). A board with a faster receive path sets it in its board.mk
AFSK_RATE_MAX ?= 9600
MCU_DEFS += -DAFSK_RATE_MAX=$(AFSK_RATE_MAX)u

BUILD := build/$(BOARD)$(if $(VARIANT),-$(VARIANT))$(OPTION_SUFFIX)
TARGET := $(BUILD)/rfoundry_$(BOARD)$(OPTION_SUFFIX)

# The radio core every radio runs. A board that runs none of it (a receiver-only second SoC with its own start-up in
# its board directory, boards/gd88b) sets CORE_BASE_DIRS empty in its board.mk
CORE_BASE_DIRS ?= core/app core/radio core/ui core/input core/codeplug core/settings core/storage
CORE_DIRS := $(CORE_BASE_DIRS)
ifeq ($(CONFIG_DMR),y)
CORE_DIRS += core/dmr/call core/dmr/ambe core/dmr/fec
endif
# DMR Tier III trunking (the mobile station side): PDUs, system rules, channel plans, the engine
ifeq ($(CONFIG_DMR_TRUNK),y)
CORE_DIRS += core/dmr/trunk
endif
ifeq ($(CONFIG_HOSTLINK),y)
CORE_DIRS += core/hostlink
endif
ifeq ($(CONFIG_BT),y)
CORE_DIRS += core/bt
endif
ifeq ($(CONFIG_USB),y)
CORE_DIRS += $(BOARD_USB_DIRS)
endif
ifeq ($(CONFIG_HOTSPOT),y)
CORE_DIRS += core/hotspot
endif
ifeq ($(CONFIG_CPS_OPENFW),y)
CORE_DIRS += core/cps
endif
ifeq ($(CONFIG_DEBUGLINK),y)
CORE_DIRS += core/debuglink
endif
ifeq ($(CONFIG_STUB_ENTRY),y)
CORE_DIRS += core/stubentry
endif
ifeq ($(CONFIG_APRS),y)
CORE_DIRS += core/aprs
endif
ifeq ($(CONFIG_AIR),y)
CORE_DIRS += core/air core/fec
endif
ifeq ($(CONFIG_P25),y)
CORE_DIRS += core/p25
endif
ifeq ($(CONFIG_NXDN),y)
CORE_DIRS += core/nxdn
endif
ifeq ($(CONFIG_M17),y)
CORE_DIRS += core/m17
endif
ifeq ($(CONFIG_YSF),y)
CORE_DIRS += core/ysf
endif
ifeq ($(CONFIG_MBE),y)
CORE_DIRS += core/mbe
endif
ifeq ($(CONFIG_IMBE),y)
CORE_DIRS += core/imbe
endif
ifeq ($(CONFIG_POSITION),y)
CORE_DIRS += core/position
endif
ifeq ($(CONFIG_SATELLITE_TLE),y)
CORE_DIRS += core/satellite
endif
ifeq ($(CONFIG_SNMP),y)
CORE_DIRS += core/snmp
endif
ifeq ($(CONFIG_CRASH_LOG),y)
CORE_DIRS += core/crash
endif
# Core directories only some boards use (BOARD_CORE_DIRS in their board.mk: core/rx2 on a radio with two SoCs)
CORE_DIRS += $(BOARD_CORE_DIRS)
ifeq ($(CONFIG_SUPPORT_INFO),y)
CORE_DIRS += core/support
endif
# FOTA updates (core/fota, docs/spec/fota.md): the transfer engine, the delta applier and the plan; the install itself
# (fota_stage.c) runs in the BL2 (boot/<platform>, boot/boot.mk), not in the application
ifeq ($(CONFIG_FOTA),y)
CORE_DIRS += core/fota
endif
# The storage layer over SPI NAND, for the boards that list it (BOARD_NAND_DIRS in their board.mk)
ifeq ($(CONFIG_NAND_STORAGE),y)
BOARD_DIRS += $(BOARD_NAND_DIRS)
# drivers/flash/nand_store's ID database range, on the boards that build its layer
ifneq ($(filter drivers/flash/nand_blocks,$(BOARD_NAND_DIRS)),)
MCU_DEFS += -DNAND_STORE_BLOCKS=1
endif
endif
APP_DIRS := $(CORE_DIRS) $(PLATFORM_DIRS) $(BOARD_DIRS)
# Sorted: the link order steers LTO's code, and $(wildcard)'s order depends on the make (gotchas 13.10)
APP_SRC := $(foreach d,$(APP_DIRS),$(sort $(wildcard $(d)/*.c)))
APP_ASM := $(foreach d,$(APP_DIRS),$(sort $(wildcard $(d)/*.S)))
# A board's steps in its BL2 (boot/stage_board.h) build into the stage only
APP_SRC := $(filter-out $(BOOT_BOARD_SRC),$(APP_SRC))
ifeq ($(CONFIG_FOTA),y)
APP_SRC := $(filter-out core/fota/fota_stage.c,$(APP_SRC))
# Another key list than the project's (tools/fota/fota_sign.py pubkey)
ifneq ($(FOTA_KEYS),)
APP_SRC := $(filter-out core/fota/fota_keys.c,$(APP_SRC)) $(FOTA_KEYS)
endif
APP_SRC += $(filter-out $(APP_SRC),core/support/sha256.c core/support/rsa_verify.c core/cps/cps_lz4.c)
endif
# 64-bit division in place of the compiler library's, on every radio
APP_SRC += $(filter-out $(APP_SRC),core/support/div64.c)
# The stub entry without the debug link: its listener uses the debug link's framing (dl_frame.c, no RTOS or board)
ifeq ($(CONFIG_STUB_ENTRY)$(CONFIG_DEBUGLINK),yn)
APP_SRC += core/debuglink/dl_frame.c
endif
# Accept invalid CRC's repeat check, shared by the DMR call, Tier III and P25 trunking: core/fec is globbed with the air
# interface only
ifeq ($(CONFIG_DMR)$(CONFIG_AIR),yn)
APP_SRC += core/fec/rx_seen.c
endif
# The CRC-CCITT DMR, P25, YSF and a modem driver share (TS 102 361-1 B.3.7): in every build, --gc-sections drops it
# where nothing calls it
ifneq ($(CONFIG_AIR),y)
APP_SRC += core/fec/crc16.c
endif
# The 2400 bit/s MBE codec (core/mbe is globbed with the MBE core) only with its own switch; its frame's Golay code
# from core/fec, which is globbed with the air interface only
ifneq ($(CONFIG_MBE2400),y)
APP_SRC := $(filter-out core/mbe/mbe2400%.c,$(APP_SRC))
else ifneq ($(CONFIG_AIR),y)
APP_SRC += core/fec/golay.c
endif
# The fast codeplug protocol (core/cps is globbed with CPS_OPENFW): only with its own switch
ifneq ($(CONFIG_CPS_FAST),y)
APP_SRC := $(filter-out core/cps/cps_fast.c core/cps/cps_lz4.c,$(APP_SRC))
# Its LZ4 encoder also packs the debug link's screenshots
ifeq ($(CONFIG_DEBUGLINK),y)
APP_SRC += core/cps/cps_lz4.c
endif
endif
# The task table behind the debug link's tasks view (core/app is always globbed): only with its switch, which also
# turns on the kernel's trace hooks in the platforms' FreeRTOSConfig.h
ifneq ($(CONFIG_TASK_STACKS),y)
APP_SRC := $(filter-out core/app/task_stack.c,$(APP_SRC))
endif
# Bench profiling has its own view to detect support and is opt-in on every build.
ifneq ($(CONFIG_TASK_CPU),y)
APP_SRC := $(filter-out core/app/task_cpu.c,$(APP_SRC))
endif
# Single files of core/dmr, whose other files belong to other features
ifeq ($(CONFIG_DMR_PRIVACY),y)
APP_SRC += core/dmr/dmrPrivacy.c
endif
ifeq ($(CONFIG_DMR_AES),y)
APP_SRC += core/dmr/dmrAes.c
else
APP_SRC := $(filter-out core/radio/radio_aes.c,$(APP_SRC))
endif
# DMR data (SMS, ARS, LRRP, CSBK signaling)
ifeq ($(CONFIG_DMR_DATA_CORE),y)
APP_SRC += core/dmr/dmrData.c core/dmr/dmrDataService.c core/dmr/dmrLrrp.c
endif
# DMR emergency (the alarm goes through the data service above)
ifeq ($(CONFIG_DMR_EMERGENCY),y)
APP_SRC += core/dmr/dmr_emergency.c
endif
# The single frequency repeater: the generic logic and its runner on the DMR modem (the hotspot's SFR mode is in
# core/hotspot/hotspotSfr.c)
ifeq ($(CONFIG_SFR),y)
APP_SRC += core/dmr/sfr.c core/dmr/sfrRunner.c
endif
# The split duplex repeater: the continuous BS outbound and the RX half's slot labels (the hotspot's extension is in
# core/hotspot/hotspotSplit.c, the CACH coding in core/dmr/fec)
ifeq ($(CONFIG_HOTSPOT_SPLIT),y)
APP_SRC += core/dmr/bsOutbound.c core/dmr/slotEpoch.c
endif
# The fault trace line a fault handler prints before the restart (core/crash is globbed with CRASH_LOG): only with its
# own switch, with or without the crash log
APP_SRC := $(filter-out core/crash/crash_trace.c,$(APP_SRC))
ifeq ($(CONFIG_FAULT_TRACE),y)
APP_SRC += core/crash/crash_trace.c
endif
# Zone sharing over DMR data: the record, the sender and the offers (its codeplug side is core/codeplug/zone_import.c)
ifeq ($(CONFIG_ZONE_SHARE),y)
APP_SRC += core/dmr/zoneShare.c core/dmr/zoneShareSvc.c
endif
# The air queue: the packets the IP gateway and zone sharing hand to the air, in order, one at a time
ifneq ($(filter y,$(CONFIG_DMR_IP_GATEWAY) $(CONFIG_ZONE_SHARE)),)
APP_SRC += core/dmr/dmrAirQueue.c
endif
# The IP gateway (the data service above carries its packets: CONFIG_DMR_DATA_CORE follows it)
ifeq ($(CONFIG_DMR_IP_GATEWAY),y)
APP_SRC += core/dmr/ipGateway.c
endif
# PPP on the serial host port (its host link glue is core/hostlink/hostlink_ppp.c)
ifeq ($(CONFIG_NET_PPP),y)
APP_SRC += core/net/ppp.c
endif
# The radio's own services on the USB network link (core/net): net.c starts and polls them all, net_services.c is the
# UDP services' glue to the gateway; each service's file only with its switch
NET_SRC-$(CONFIG_NET_TCP) += core/net/net.c core/net/tcp.c core/net/http.c core/net/kiss_tcp.c core/net/rigctld.c \
	core/net/aprsis.c
NET_SRC-$(CONFIG_NET_WEBCTL) += core/net/ws.c core/net/webctl.c core/net/radio_ctl.c
NET_SRC-$(CONFIG_MDNS) += core/net/net.c core/net/net_services.c core/net/mdns.c
NET_SRC-$(CONFIG_TFTP) += core/net/net.c core/net/net_services.c core/net/tftp.c core/net/tftp_codeplug.c
NET_SRC-$(CONFIG_TFTP_IDDB) += core/net/tftp_iddb.c
NET_SRC-$(CONFIG_NET_USRP) += core/net/net.c core/usbaudio/usrp_net.c core/usbaudio/usrp.c
APP_SRC += $(sort $(NET_SRC-y))
# The PCM stream shared between the radio's users, a host audio session (USRP) and APRS receive
MUX_SRC-$(CONFIG_NET_USRP) += core/usbaudio/audio_mux.c core/usbaudio/pcm_slip.c
MUX_SRC-$(if $(filter y,$(BOARD_APRS_TAP)),$(CONFIG_APRS_RX)) += core/usbaudio/audio_mux.c core/usbaudio/pcm_slip.c
APP_SRC += $(sort $(MUX_SRC-y))
# Their text formatting (key=value views, JSON, protocol lines) is the debug link's dl_fmt.c, built here without it.
# The crash log's summary line uses it too
ifneq ($(NET_SRC-y)$(filter y,$(CONFIG_CRASH_LOG)),)
ifneq ($(CONFIG_DEBUGLINK),y)
APP_SRC += core/debuglink/dl_fmt.c
endif
endif
# Single core files a board takes without their whole directory (BOARD_CORE_FILES in its board.mk: the debug link's
# text, log and crash view files for a second SoC's server, which runs without the debug link)
APP_SRC += $(sort $(filter-out $(APP_SRC),$(BOARD_CORE_FILES)))	# after every other list: none twice

INCLUDES := $(call TP_INCLUDES,-Ihal -Icore -Idrivers -Iboards/$(BOARD) $(addprefix -I,$(BOARD_INC)) -Iplatform/$(PLATFORM) -I$(BUILD)/gen $(PLATFORM_INC))

# Firmware version: the commit, with -dirty when tracked files differ from it or untracked sources sit in the built
# directories (both end up in the image). Only the files that use RFOUNDRY_GIT or RFOUNDRY_RELEASE get it, through
# their own stamp, so a new commit or an edit rebuilds those few objects, not everything.
GITVERSION := $(shell git rev-parse --short=8 HEAD 2>/dev/null || echo unknown)
ifneq ($(GITVERSION),unknown)
GITDIRTY := $(shell git update-index -q --refresh >/dev/null 2>&1; git diff-index --quiet --ignore-submodules=all HEAD -- \
	2>/dev/null || echo -dirty)
ifeq ($(GITDIRTY),)
GITDIRTY := $(if $(shell git ls-files --others --exclude-standard -- $(APP_DIRS) config Makefile 2>/dev/null),-dirty)
endif
endif
RFOUNDRY_VERSION := $(GITVERSION)$(GITDIRTY)
# The same as the crash record's build number and dirty flag (core/crash/crash.c): the version's leading hex digits
# (at most 8, then its end or "-") as a number, 0 when it isn't a commit. Worked out here, not in the image
RFOUNDRY_GIT_HEAD := $(firstword $(subst -, ,$(RFOUNDRY_VERSION)))
RFOUNDRY_GIT_ID := $(if $(shell printf '%s' '$(RFOUNDRY_GIT_HEAD)' | grep -Eqx '[0-9a-fA-F]{1,8}' && echo y),0x$(RFOUNDRY_GIT_HEAD)u,0u)
RFOUNDRY_GIT_DIRTY := $(if $(findstring -dirty,$(RFOUNDRY_VERSION)),1,0)
# The commit's time (committer date, Unix seconds): the debug link's git_time=, which the web editor compares with a
# release's to offer an update to a build that isn't a release. A clean tree uses the commit's, so its builds stay
# reproducible; a dirty one the build's, since its code is newer than the commit (the version objects then rebuild on
# every make). Empty without git (a tree copied elsewhere: pass it as RFOUNDRY_GIT_TIME=), and then left out
RFOUNDRY_GIT_TIME := $(if $(filter unknown,$(GITVERSION)),,$(if $(GITDIRTY),$(shell date +%s),$(shell git log -1 --format=%ct HEAD \
	2>/dev/null)))
# Its UTC date, YYYY-MM-DD, for the About page, and date and time, YYYYMMDDhhmmss, for the CPS radio info
# (docs/spec/open-firmware-cps.md 4). Never __DATE__ or __TIME__ (-Werror=date-time): they'd make each build differ
RFOUNDRY_GIT_DATES := $(if $(RFOUNDRY_GIT_TIME),$(shell python3 -c 'import sys, time; t = time.gmtime(int(sys.argv[1])); \
	print(time.strftime("%Y-%m-%d %Y%m%d%H%M%S", t))' '$(RFOUNDRY_GIT_TIME)'))
RFOUNDRY_GIT_DATE := $(word 1,$(RFOUNDRY_GIT_DATES))
RFOUNDRY_GIT_STAMP := $(word 2,$(RFOUNDRY_GIT_DATES))
# The release name the radio shows (splash, About, the debug link's release=): the newest release tag on this commit
# (tools/release_version.py: vYY.M[.N][bN]), none for a dirty tree or an untagged commit. RELEASE= sets it
# (tools/release_build.sh passes the tag) and RELEASE= alone leaves it out. RFOUNDRY_GIT stays the commit: the crash
# record, the manifests and the CPS id read it
ifeq ($(origin RELEASE),undefined)
RELEASE_TAGS := $(if $(GITDIRTY),,$(shell git tag --points-at HEAD --list 'v[0-9]*' 2>/dev/null))
RFOUNDRY_RELEASE := $(if $(RELEASE_TAGS),$(shell python3 tools/release_version.py pick $(RELEASE_TAGS)))
else ifneq ($(RELEASE),)
RFOUNDRY_RELEASE := $(shell python3 tools/release_version.py check '$(RELEASE)' && echo '$(RELEASE)')
$(if $(RFOUNDRY_RELEASE),,$(error RELEASE=$(RELEASE) is not a release name: vYY.M, vYY.M.N, either with bN (docs/dev/release.md)))
endif
# Where the build came from (tools/build_source.py; docs/spec/support-info.md 1): official (our CI: the images the web
# site installs), service, pr, local, fork or unknown, and the repository it names. About and the debug link show them.
# BUILD_SOURCE= and BUILD_SOURCE_REPO= set them (the build service passes BUILD_SOURCE=service)
# (a partial copy of the tree without the tool, as the registry checks make: unknown)
RFOUNDRY_SOURCE_INFO := $(if $(wildcard tools/build_source.py),$(shell python3 tools/build_source.py \
	$(if $(BUILD_SOURCE),--source '$(BUILD_SOURCE)') $(if $(BUILD_SOURCE_REPO),--repo '$(BUILD_SOURCE_REPO)')),unknown)
RFOUNDRY_GIT_SOURCE := $(word 1,$(RFOUNDRY_SOURCE_INFO))
RFOUNDRY_GIT_REPO := $(word 2,$(RFOUNDRY_SOURCE_INFO))
$(if $(RFOUNDRY_GIT_SOURCE),,$(error tools/build_source.py failed (above)))
# RFOUNDRY_BOARD_ID: the board's id (boards/<id>), for platform code that names things after the board (the HR_C7000 codec
# host's profile ids, "<id>-<stock tag>"); core/ never uses it
DEFS := $(MCU_DEFS) $(FEATURE_DEFS) $(BOARD_VALUE_DEFS) -DRFOUNDRY_BOARD_ID=\"$(BOARD)\"
# FOTA: the staging area (board.mk BOARD_FOTA_AREA, BOARD_FOTA_SIZE) and the application's first byte, after the first
# stage. The stage gets them whenever the board has the area: it is built with or without CONFIG_FOTA, and the layout
# it starts the application from is the same either way. The application gets them with CONFIG_FOTA
ifneq ($(BOARD_FOTA_AREA),)
FOTA_DEFS := -DFOTA_AREA_ADDR=$(BOARD_FOTA_AREA)u -DFOTA_AREA_SIZE=$(BOARD_FOTA_SIZE)u \
	-DFOTA_APP_ADDR=$(shell printf '0x%08Xu' $$(($(APP_BASE)+$(BOOT_SIZE))))
BOOT_DEFS += $(FOTA_DEFS)
# BOARD_FOTA_IMAGE (board.mk): the image stages in the board's external flash (board_fota_image, hal_fota.h), the area
# holds the plan and the record only; the BL2 reads the image through the board's step (boot/stage_board.h)
ifeq ($(BOARD_FOTA_IMAGE),y)
BOOT_DEFS += -DFOTA_STAGE_SWAP=0
else
BOOT_DEFS += -DFOTA_STAGE_COPY=0
endif
ifeq ($(CONFIG_FOTA),y)
DEFS += $(FOTA_DEFS)
ifeq ($(BOARD_FOTA_IMAGE),y)
DEFS += -DFOTA_BOARD_IMAGE=1
endif
endif
endif
# BOOT_KEPT (board.mk): the BL2 reads the restart word in the kept RAM, so the application can restart into its
# loader (HAL_REBOOT_LOADER)
ifneq ($(BOOT_KEPT),)
DEFS += -DBOOT_LOADER_KEPT=1
endif
# BOARD_T_NAME (board.mk): board_t .name for boards that build one board_t between them (part_of), so each reports its
# own name over the debug link; the registry reads it from board.mk (tools/boards.py). No spaces: the flags pass through
# shell words (make stack-check)
ifneq ($(BOARD_T_NAME),)
$(if $(word 2,$(BOARD_T_NAME)),$(error BOARD_T_NAME '$(BOARD_T_NAME)' has a space: the build flags can't carry it))
DEFS += -DBOARD_T_NAME=\"$(BOARD_T_NAME)\"
endif

OPT ?= -Os
# Every function's frame size and calls, next to each object (or the LTO partition, next to the .elf), for the stack
# check (make stack-check, tools/stack_check.py). Output files only: the image is the same with or without it
STACK_INFO := -fcallgraph-info=su
# Keep bitwise CRC loops as written: GCC 15's -foptimize-crc makes each a 256-entry table, which costs flash. GCC 14 and
# older reject the option, so it goes only to a compiler that takes it
NO_CRC_OPT := $(shell $(CC) -fno-optimize-crc -E -x c /dev/null > /dev/null 2>&1 && echo -fno-optimize-crc)
COMMON := $(CPUFLAGS) $(OPT) $(NO_CRC_OPT) -g3 -ffunction-sections -fdata-sections -fno-common -MMD -MP \
	$(STACK_INFO) $(TP_PREFIX_MAP)
CFLAGS_APP := $(COMMON) -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wshadow -Wdouble-promotion -Werror=date-time \
	$(DEFS) $(INCLUDES)
# Each task's stack and its size from core/app/task_stacks.c (app/rtos_static.h; the host tests keep plain arrays)
CFLAGS_APP += -DRFOUNDRY_SIZED_STACKS
CFLAGS_3P := $(COMMON) -std=gnu11 -w $(DEFS) $(INCLUDES)
# The C library flavor and linker extras come from the platform (platform.mk); these are the arm-none-eabi ones
LDSPECS ?= --specs=nano.specs --specs=nosys.specs -Wl,--no-warn-rwx-segments
# The image address (board.mk APP_BASE) reaches the linker scripts as __app_base, and the application's first byte, after
# a BL2 when there is one, as __app_start. A board's memory.ld INCLUDEs the platform's common.ld (-L)
APP_START := $(APP_BASE)$(if $(BOOT_STAGE),+$(BOOT_SIZE))
LDFLAGS := $(CPUFLAGS) -T$(LDSCRIPT) -Lplatform/$(PLATFORM) -Lplatform/cortexm -Lcore/fota -Wl,--defsym=__app_base=$(APP_BASE) \
	-Wl,--defsym=__app_start=$(APP_START) -Wl,--gc-sections -Wl,-Map=$(TARGET).map -Wl,--print-memory-usage $(LDSPECS)
# The app header's place (core/fota/fota_app_hdr.ld, fota_format.h FOTA_APP_HDR_OFFSET); 0 places nothing
LDFLAGS += -Wl,--defsym=__fota_app_hdr=$(if $(filter y,$(CONFIG_FOTA)),0x400,0)
ifeq ($(CONFIG_FOTA),y)
LDFLAGS += core/fota/fota_app_hdr_check.ld
endif
# The FOTA staging area's start: the image must end below it (the platform's linker script checks), with or without
# CONFIG_FOTA, since the BL2 starts only an application that does
ifneq ($(BOARD_FOTA_AREA),)
LDFLAGS += -Wl,--defsym=__fota_area=$(BOARD_FOTA_AREA)
endif
# Where the BL2 reads the kept RAM (board.mk BOOT_KEPT): the platform's linker script checks it is KEPT's, and
# the application can restart into the stage's loader through it (HAL_REBOOT_LOADER)
ifneq ($(BOOT_KEPT),)
LDFLAGS += -Wl,--defsym=__boot_kept=$(BOOT_KEPT)
endif
# Link time optimization: LTO=1 compiles our sources to GCC's IR and optimizes them together at the link (inlining and
# dead code across files: about 17 KB smaller on the STM32 radios, 20 KB with LTO_3P). A platform's config.mk may
# default it, as the STM32F4's does. LTO_3P=1 takes the third-party code (HAL, CMSIS, FreeRTOS, TinyUSB) along:
# FreeRTOS marks what its port's inline assembly reaches portDONT_DISCARD, and the vectors and SystemInit are
# referenced from the assembly start-up, which the linker sees. LTO_EXCLUDE keeps files out, ours and third-party ones:
# those with file-scope assembly, the task stacks (core/app/task_stacks.c: a new size leaves the LTO code as it was),
# the C library's hooks (syscalls.c) and the 64-bit division the compiler calls. The link's code generation puts many
# functions in one .text, where --gc-sections can't drop the hooks nothing calls. The optimization flags go to the link too, where
# the code is generated, and -fdata-sections with them: each variable gets its own section, which the linker scripts sort
# by alignment, so no RAM goes to padding. One partition: 2.8 to 4.7 KB smaller than the default, which splits the
# program to generate code in parallel
LTO ?= 0
LTO_3P ?= 0
LTO_EXCLUDE ?= platform/cortexm/hrc/codec_call.c platform/%/syscalls.c core/app/task_stacks.c core/support/div64.c
# GCC 15 keeps the code LTO made in LTO_CACHE (-flto-incremental), for the relink after the stack sizes are written:
# its LTO input is the same, so the link takes the code from there instead of making it again. A link that has no such
# cache from the link before generates the partition again, so the call graph file is this code's
LTO_CACHE := $(if $(filter-out 1 2 3 4 5 6 7 8 9 10 11 12 13 14,$(firstword $(subst ., ,$(shell $(CC) -dumpversion 2>/dev/null)))),$(BUILD)/lto-cache)
ifeq ($(LTO),1)
CFLAGS_APP += -flto=auto
LDFLAGS += $(OPT) -flto=auto -flto-partition=one -fdata-sections $(STACK_INFO) $(LTO_LD_EXTRA) \
	$(if $(LTO_CACHE),-flto-incremental=$(abspath $(LTO_CACHE)))
ifeq ($(LTO_3P),1)
CFLAGS_3P += -flto=auto
endif
else
CFLAGS_APP += -DRFOUNDRY_NO_LTO=1
endif
# Sections copied into the .bin (one contiguous image from the start of the application)
BIN_SECTIONS ?= .isr_vector .text .rodata .ARM.extab .ARM .preinit_array .init_array .fini_array .data .ccmdata

APP_OBJ := $(APP_SRC:%.c=$(BUILD)/%.o) $(APP_ASM:%.S=$(BUILD)/%.o)
# c2fx, the M17 codec: its source lists come from the pin's c2fx.mk (names stable across 1.x). The decoder always, the
# encoder with the static codec, never its DSP kernels: core/mbe supplies them (-DC2FX_EXTERNAL_DSP, m17_codec_port.c).
# A query goal without submodules finds no c2fx.mk; a build stops at TP_CHECK first
ifeq ($(CONFIG_M17_VOICE),y)
-include $(if $(filter c2fx,$(TP_FROM_SHARED)),$(TP_SHARED),third_party)/c2fx/c2fx.mk
M17_CODEC_FLAGS := $(if $(filter y,$(CONFIG_M17_STATIC_CODEC)),,-DC2FX_NO_ENCODER) $(call TP_INCLUDES,-Ithird_party/c2fx/include)
M17_CODEC_SRC := $(addprefix third_party/c2fx/,$(C2FX_SRCS_DECODER) \
	$(if $(filter y,$(CONFIG_M17_STATIC_CODEC)),$(C2FX_SRCS_ENCODER)))
M17_CODEC_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(M17_CODEC_SRC))
endif
TP_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(filter %.c,$(PLATFORM_3P_SRC))) $(patsubst %.s,$(BUILD)/%.o,$(filter %.s,$(PLATFORM_3P_SRC))) $(M17_CODEC_OBJ)
OBJ := $(APP_OBJ) $(TP_OBJ)
# The text keys each source compiles in this configuration (tools/i18n.py --used): the language tables hold only those
# keys' strings, so a switch that is off leaves its text out. i18n.c includes the tables, so it is not scanned
# (tools/i18n.py keeps marks out of it), nor is core/app/task_stacks.c (no text; it changes with the stack sizes). A
# build without a language has no tables to fill
TR_USED := $(if $(strip $(foreach f,$(filter LANG_%,$(FEATURES)),$(call feature_on,$(f)))),\
	$(patsubst %.c,$(BUILD)/%.tr,$(filter-out core/ui/i18n.c core/app/task_stacks.c,$(APP_SRC))))

# No built-in suffix rules (the .S -> .s rule deletes sources on case-insensitive file systems, gotchas 13.3)
.SUFFIXES:
.PHONY: all codec clean size ram-report stack-check test print-config print-cc print-unsupported print-not-written print-required print-needs print-maximal-skip print-maximal-vars print-maximal-m17-vars
# Each build sizes its own task stacks (docs/dev/stack-check.md). $(SIZING_ELF) is the image without them: the stack
# check reads each task's fixed size from its creation site (RTOS_TASK, core/app/rtos_static.h) and writes each task's
# deepest chain, port overhead and margin into $(STACK_SIZES_H), core/app/task_stacks.c defines the stacks at those
# sizes, and the image is linked again with it. The code takes each stack and its size from there
# (RFOUNDRY_SIZED_STACKS), so it is the same in both links and only the data moves: the check of the image made that
# way is the check of the sizes too. The check's model of the sources needs only the objects, so it is made while the
# first image links. The stamps skip each step while its inputs are unchanged
STACK_SIZES_H := $(BUILD)/gen/stack_sizes.h
STACK_SIZES_STAMP := $(BUILD)/gen/stack_sizes.stamp
STACK_CHECK_STAMP := $(BUILD)/gen/stack_check.stamp
STACK_MODEL_STAMP := $(BUILD)/gen/stack_model.stamp
STACK_CHECK_DEPS := tools/stack_check.py tools/stack_check_edges.txt
SIZING_ELF := $(BUILD)/gen/sizing.elf
TASK_STACKS_OBJ := $(filter %/core/app/task_stacks.o,$(OBJ))
all: $(REGISTRY_JSON) $(TARGET).bin $(if $(BOOT_STAGE),$(TARGET)_install.bin) codec
$(STACK_MODEL_STAMP): $(filter-out $(TASK_STACKS_OBJ),$(OBJ)) $(STACK_CHECK_DEPS)
	@$(call stack_check) --model-only
	@touch $@
# The header is written only when a size changed, so task_stacks.o is rebuilt only then. The header is the stamp's
# product (the empty recipe): make reads its time again once the stamp is made, which it doesn't do for a file no rule
# makes
$(STACK_SIZES_STAMP): $(SIZING_ELF) $(STACK_MODEL_STAMP) $(STACK_CHECK_DEPS)
	@$(call stack_check,$(SIZING_ELF)) --write-sizes $(STACK_SIZES_H)
	@touch $@
$(STACK_SIZES_H): $(STACK_SIZES_STAMP) ;
$(TASK_STACKS_OBJ): $(STACK_SIZES_H)
$(STACK_CHECK_STAMP): $(TARGET).elf $(STACK_CHECK_DEPS)
	@$(call stack_check,$(TARGET).elf)
	@touch $@

# The codec: merged into $(TARGET)_codec.bin when the radio's stock firmware is in codecs/ (codecs/README.md)
# A board with a BL2 (BOOT_STAGE) merges the codec into the install image, so the merged file starts with the stage
codec: $(TARGET).bin $(if $(BOOT_STAGE),$(TARGET)_install.bin)
	@python3 tools/codec_auto.py --board $(BOARD) --image $(if $(BOOT_STAGE),$(TARGET)_install.bin,$(TARGET).bin) \
		$(if $(BOOT_STAGE),-o $(TARGET)_codec.bin)

# The switches this radio could have that the build left off (neither BOARD_UNSUPPORTED nor BOARD_NOT_WRITTEN): the
# VERSION off= (either listener), so an installer updating the radio knows its exact build (features= names only some). A
# change of either rebuilds build_info.o (the preset can change while the flags stay: a switch set to its default)
# TASK_CPU is a bench option kept out of VERSION off= to preserve the default images.
RFOUNDRY_EMPTY :=
RFOUNDRY_OFF := $(subst $(RFOUNDRY_EMPTY) ,$(strip ,),$(sort $(foreach f,$(filter-out $(BOARD_UNSUPPORTED) $(BOARD_NOT_WRITTEN) TASK_CPU,$(FEATURES)),\
	$(if $(call feature_on,$(f)),,$(f)))))
# The build's preset, VERSION preset=: the release variant (VARIANT, full without one), or custom when a
# switch is set on the command line. The build service sets every switch, and passes RFOUNDRY_PRESET=<variant> when
# they are a variant's (the start language aside), so an update keeps the radio on that variant
RFOUNDRY_PRESET := $(if $(strip $(foreach v,$(filter CONFIG_%,$(.VARIABLES)),$(filter command line,$(origin $(v))))),custom,$(or $(VARIANT),full))
$(if $(filter $(RFOUNDRY_PRESET),full custom $(basename $(notdir $(wildcard config/variants/*.mk)))),,\
	$(error unknown RFOUNDRY_PRESET=$(RFOUNDRY_PRESET): full, custom or a variant))

# Rebuild everything when the compiler or the compile flags change (feature switches and build values), and the
# objects that carry the version when it changes. Checked while the Makefile is read, before make looks at any
# object: the stale objects are removed outright, because make's 1 s timestamps can't order a stamp written in the same
# second as an object (and a file removed by a recipe would still be in make's cache)
VERSION_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(shell grep -lE 'RFOUNDRY_(GIT|RELEASE)' $(APP_SRC) 2>/dev/null))
# Their text-key scans (TR_USED) take the same extra defines: a mark under #ifdef RFOUNDRY_RELEASE counts
VERSION_TR := $(filter $(VERSION_OBJ:.o=.tr),$(TR_USED))
BUILD_INFO_TR := $(filter $(BUILD)/core/hostlink/build_info.tr,$(TR_USED))
ifeq ($(filter clean test print-config print-cc print-unsupported print-not-written print-required print-needs print-maximal-skip print-maximal-vars print-maximal-m17-vars \
	print-vars ram-report,$(MAKECMDGOALS)),)
$(shell mkdir -p $(BUILD); echo '$(CC) $(CFLAGS_APP) $(CFLAGS_3P) $(LDFLAGS) $(LTO_EXCLUDE) $(M17_CODEC_PLATFORM_FLAGS) $(C2FX_OPT)' | cmp -s - $(BUILD)/flags || \
	{ echo '$(CC) $(CFLAGS_APP) $(CFLAGS_3P) $(LDFLAGS) $(LTO_EXCLUDE) $(M17_CODEC_PLATFORM_FLAGS) $(C2FX_OPT)' > $(BUILD)/flags; \
	rm -f $(OBJ) $(TR_USED); find $(BUILD) -name '*.ci' -delete; })
VERSION_STAMP := $(RFOUNDRY_VERSION) $(RFOUNDRY_RELEASE) $(RFOUNDRY_GIT_TIME) $(RFOUNDRY_GIT_SOURCE) $(RFOUNDRY_GIT_REPO)
$(shell echo '$(VERSION_STAMP)' | cmp -s - $(BUILD)/version || { echo '$(VERSION_STAMP)' > $(BUILD)/version; \
	rm -f $(VERSION_OBJ) $(VERSION_TR); })
$(shell echo '$(RFOUNDRY_PRESET) $(RFOUNDRY_OFF)' | cmp -s - $(BUILD)/build_info || { echo '$(RFOUNDRY_PRESET) $(RFOUNDRY_OFF)' > $(BUILD)/build_info; \
	rm -f $(BUILD)/core/hostlink/build_info.o $(BUILD_INFO_TR); })
# The About page's authors and third-party list (tools/gen_about.py), and the objects that include it when it changed
ABOUT_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(shell grep -l rfoundry_about.h $(APP_SRC) 2>/dev/null))
# A feature built from third-party code adds its own list
ABOUT_MORE :=
ifeq ($(CONFIG_MBE),y)
ABOUT_MORE += core/mbe/THIRD_PARTY
endif
$(shell python3 tools/gen_about.py AUTHORS platform/$(PLATFORM)/THIRD_PARTY $(BUILD)/gen/rfoundry_about.h $(ABOUT_MORE) | grep -q changed \
	&& rm -f $(ABOUT_OBJ))
# The text keys every file that includes i18n.h needs (tools/i18n.py, tr_keys.h, rewritten only when a key changed:
# the dependency files rebuild those). A failure stops the build: the old keys would compile without a word. The
# language tables come after the compile (below)
ifneq ($(filter i18n-failed,$(shell python3 tools/i18n.py --keys $(BUILD)/gen || echo i18n-failed)),)
$(error tools/i18n.py --keys failed (above))
endif
# The HTTP status server's static files (core/net/http_assets/*, tools/gen_http_assets.py): a table in the gen
# directory, gzip compressed; http.o is rebuilt when it changed
ifeq ($(CONFIG_NET_HTTP),y)
HTTP_ASSETS := $(sort $(wildcard core/net/http_assets/*))
# With web control, its front panel page (core/net/webctl_assets) replaces the files of the same name, and the radio's
# key map and drawing go with it (tools/gen_webctl_assets.py)
ifeq ($(CONFIG_NET_WEBCTL),y)
WEBCTL_ASSETS := $(sort $(wildcard core/net/webctl_assets/*)) $(shell python3 tools/gen_webctl_assets.py $(BOARD) $(BUILD)/gen/webctl)
HTTP_ASSETS := $(filter-out $(addprefix core/net/http_assets/,$(notdir $(WEBCTL_ASSETS))),$(HTTP_ASSETS)) $(WEBCTL_ASSETS)
endif
$(shell python3 tools/gen_http_assets.py $(BUILD)/gen/http_assets_gen.h \
	$(HTTP_ASSETS) | grep -q changed && rm -f $(BUILD)/core/net/http.o)
endif
endif
$(APP_OBJ) $(TP_OBJ) $(TR_USED): $(BUILD)/flags
# Unlike the other third-party code, c2fx builds with firmware warnings enabled. M17_CODEC_PLATFORM_FLAGS is the
# platform's code generation for these objects alone (platform/<platform>/platform.mk); C2FX_OPT, a bench experiment,
# comes last. C2FX_INCLUDE_DIRS (c2fx.mk) are the directories c2fx's own files need
$(M17_CODEC_OBJ): CFLAGS_3P = $(CFLAGS_APP) $(M17_CODEC_FLAGS) -DC2FX_EXTERNAL_DSP \
	$(call TP_INCLUDES,$(addprefix -Ithird_party/c2fx/,$(C2FX_INCLUDE_DIRS))) $(M17_CODEC_PLATFORM_FLAGS) $(C2FX_OPT)
$(BUILD)/core/mbe/m17_codec_port.o $(BUILD)/core/mbe/mbe_dsp.o $(BUILD)/core/mbe/mbe_tab.o: CFLAGS_APP += $(C2FX_OPT)
# The sources that include the codec's header; their text-key scans need the same include directory and defines
M17_CODEC_USERS := $(addprefix $(BUILD)/core/,radio/radio_m17.o m17/m17_bench.o m17/m17Voice.o debuglink/debuglink_m17_bench.o \
	debuglink/debuglink_view_m17.o debuglink/debuglink_view_m17_rx.o)
$(M17_CODEC_USERS) $(filter $(M17_CODEC_USERS:.o=.tr),$(TR_USED)): CFLAGS_APP += $(M17_CODEC_FLAGS)
# The RTOS heap is the only file built with dynamic allocation (FreeRTOSConfig.h): everywhere else a dynamic create
# fails to compile, as every task, queue, lock and timer is static (core/app/rtos_static.h)
$(filter %/portable/MemMang/heap_4.o %/portable/MemMang/heap_5.o,$(TP_OBJ)): CFLAGS_3P += -DRFOUNDRY_RTOS_HEAP
$(BUILD)/core/hostlink/build_info.o $(BUILD_INFO_TR): CFLAGS_APP += -DRFOUNDRY_FEATURES_OFF=\"$(RFOUNDRY_OFF)\" -DRFOUNDRY_PRESET=\"$(RFOUNDRY_PRESET)\"
$(VERSION_OBJ) $(VERSION_TR): $(BUILD)/version
$(VERSION_OBJ) $(VERSION_TR): CFLAGS_APP += -DRFOUNDRY_GIT=\"$(RFOUNDRY_VERSION)\" -DRFOUNDRY_GIT_ID=$(RFOUNDRY_GIT_ID) -DRFOUNDRY_GIT_DIRTY=$(RFOUNDRY_GIT_DIRTY) \
	-DRFOUNDRY_RELEASE=\"$(RFOUNDRY_RELEASE)\" -DRFOUNDRY_GIT_TIME=$(or $(RFOUNDRY_GIT_TIME),0)u \
	-DRFOUNDRY_GIT_DATE=\"$(RFOUNDRY_GIT_DATE)\" -DRFOUNDRY_GIT_STAMP=\"$(RFOUNDRY_GIT_STAMP)\" \
	-DRFOUNDRY_GIT_SOURCE=\"$(RFOUNDRY_GIT_SOURCE)\" \
	-DRFOUNDRY_GIT_REPO=\"$(RFOUNDRY_GIT_REPO)\"
# LTO_EXCLUDE's objects without LTO. In the recipe, not a target-specific variable: make passes one of those on to
# everything built for that target, and task_stacks.o waits for the whole image without stacks
LTO_OFF = $(if $(filter 1,$(LTO)),$(if $(filter $(LTO_EXCLUDE:%.c=$(BUILD)/%.o),$@),-fno-lto))

# The image for the stack sizes, without the stacks: the symbols task_stacks.o defines are left at 0, as only the code
# is read from this one. No map or memory usage (the image's are the ones that count), and made even when it doesn't
# fit: the image after it fails then, with the stacks sized (ram-report reads its map). LTO's call graphs, one per
# partition: none left from a link with more partitions or from an image linked before, and none kept with the code in
# the cache, which this link empties
comma := ,
SIZING_LDFLAGS = $(filter-out -Wl$(comma)-Map=% -Wl$(comma)--print-memory-usage,$(LDFLAGS)) \
	-Wl,--unresolved-symbols=ignore-all -Wl,--noinhibit-exec
$(SIZING_ELF): $(filter-out $(TASK_STACKS_OBJ),$(OBJ)) $(LDSCRIPT) $(wildcard platform/$(PLATFORM)/*.ld)
	@rm -f $@.ltrans*.ci $(TARGET).elf.ltrans*.ci$(if $(LTO_CACHE),; rm -rf $(LTO_CACHE); mkdir -p $(LTO_CACHE))
	$(CC) $(SIZING_LDFLAGS) -o $@ $(filter-out $(TASK_STACKS_OBJ),$(OBJ)) -lm
# The image: the same LTO input, so the code comes from the cache, and the call graphs are $(SIZING_ELF)'s (any of
# its own, from a link without the cache, are the same and go)
$(TARGET).elf: $(OBJ) $(LDSCRIPT) $(wildcard platform/$(PLATFORM)/*.ld) | $(SIZING_ELF)
	@rm -f $@.ltrans*.ci
	$(CC) $(LDFLAGS) -o $@ $(OBJ) -lm
	$(if $(ELF_CHECK),@$(ELF_CHECK) || { rm -f $@; exit 1; })
	@rm -f $@.ltrans*.ci
$(TARGET).bin: $(TARGET).elf $(STACK_CHECK_STAMP)
	$(OBJCOPY) -O binary $(addprefix -j ,$(BIN_SECTIONS)) $< $@
	@echo "image $@: $$(wc -c < $@ | tr -d ' ') bytes, version $(RFOUNDRY_VERSION)$(if $(RFOUNDRY_RELEASE), ($(RFOUNDRY_RELEASE)))"

# A BL2 in front of the application (boot/), for a board that sets BOOT_STAGE
ifneq ($(BOOT_STAGE),)
include boot/boot.mk
endif

# Extra optimization for the c2fx decoder and its MBE glue (bench experiments; empty leaves default flags).
C2FX_OPT ?=
# The platform's flags for the c2fx objects and a check of the linked image (platform.mk); empty on most platforms. A
# failed ELF_CHECK removes the image
M17_CODEC_PLATFORM_FLAGS ?=
ELF_CHECK ?=

# Hot code builds $(OPT_HOT) where the rest is $(OPT): DSP and FEC kernels that run per sample or per burst, where
# unrolling and scheduling pay for their flash. LTO keeps each function's level
OPT_HOT ?= -O2
HOT_SRC := core/dmr/fec/dmrFec.c core/dmr/fec/dmrSoftBptc.c core/air/air_softmodem_tx.c core/air/air_softmodem.c
$(filter $(HOT_SRC:%.c=$(BUILD)/%.o),$(APP_OBJ)): CFLAGS_APP += $(OPT_HOT)

$(filter %.o,$(APP_SRC:%.c=$(BUILD)/%.o)): $(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_APP) $(LTO_OFF) -c $< -o $@
# The TR_<KEY> names a source holds once preprocessed with the build's flags, one a line: the marks its switches keep.
# -g0 leaves the macro definitions out of the output (only what the code expands counts), and the lines from
# tr_keys.h, which names every key, are skipped. Piped, not written to a file: the output is large. A failed
# preprocess leaves no file
$(TR_USED): $(BUILD)/%.tr: %.c
	@mkdir -p $(dir $@)
	@{ $(CC) $(CFLAGS_APP) -g0 -E -MF $(@:.tr=.tr.d) -MT $@ $< || echo '#failed'; } | \
		awk '$$0 == "#failed" { exit 1 } /^# [0-9]+ "/ { gen = ($$3 ~ /tr_keys\.h"$$/); next } \
		!gen { while (match($$0, /TR_[A-Za-z0-9_]+/)) { seen[substr($$0, RSTART, RLENGTH)] = 1; $$0 = substr($$0, RSTART + RLENGTH) } } \
		END { for (k in seen) print k }' > $@.tmp && mv $@.tmp $@ || { rm -f $@.tmp; exit 1; }
# The language tables (core/ui/lang/*.po) with the strings of the keys this build compiles. Written every time a source
# changed, so i18n.o, which includes them, follows. A failure stops the build
$(BUILD)/gen/lang_tables.h: $(TR_USED) $(wildcard core/ui/lang/*.po) tools/i18n.py
	@python3 tools/i18n.py --gen $@ --used $(TR_USED) > /dev/null && touch $@
$(BUILD)/core/ui/i18n.o: $(BUILD)/gen/lang_tables.h
# A third-party source missing here comes from RFOUNDRY_THIRD_PARTY through vpath (platform/third_party.mk)
$(BUILD)/third_party/%.o: third_party/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_3P) $(LTO_OFF) -c $< -o $@
$(BUILD)/third_party/%.o: third_party/%.s
	@mkdir -p $(dir $@)
	$(CC) $(CPUFLAGS) -c $< -o $@
# Platform assembly (start-up, RTOS port), preprocessed (.S)
$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(CPUFLAGS) $(DEFS) $(INCLUDES) -MMD -MP -c $< -o $@

size: $(TARGET).elf
	$(SIZE) -A $< | grep -E '^\.(isr_vector|text|rodata|data|bss|ccmram)'

test: $(REGISTRY_JSON)
	$(MAKE) -C tests/host

# Static RAM by owner (docs/dev/ram.md): an LTO=0 build of its own, so each object and symbol keeps its name. The
# parent builds nothing: the recipe's make does, with the same command line otherwise. Without LTO an image can be too
# big for its flash; ld still writes the map, with every RAM section placed and the task stacks sized, so the report
# goes on from it
RAM_BUILD ?= build/t-ram
RAM_TARGET = $(RAM_BUILD)/rfoundry_$(BOARD)$(OPTION_SUFFIX)
ram-report:
	@rm -f $(RAM_TARGET).elf $(RAM_TARGET).map
	@$(MAKE) BOARD=$(BOARD) BUILD=$(RAM_BUILD) LTO=0 $(RAM_TARGET).elf || { [ -f $(RAM_TARGET).map ] && \
		echo "ram-report: the LTO=0 image didn't link (above); the report is from its map" >&2; }
	@python3 tools/ram_report.py $(RAM_TARGET).map $(RAM_REPORT_ARGS)

# Static worst-case stack depth of every task against its stack (docs/dev/stack-check.md). The platform gives the bytes
# its RTOS port saves on a task stack (STACK_OVERHEAD) and, where interrupts have a stack of their own, its size and
# how handlers are installed (STACK_IRQ); STACK_MARGIN bytes must stay free; a board still bringing up its
# call graph may set STACK_CHECK_REPORT_ONLY=1 in its config.mk. The cache keeps the search for a run on the same
# inputs: the image with the sizes has the code of the one without
STACK_MARGIN ?= 128
STACK_CHECK_REPORT_ONLY ?= 0
stack_check = python3 tools/stack_check.py --build $(BUILD) --label $(BOARD) --cc '$(CC)' --cflags '$(CFLAGS_APP)' \
	--cache $(BUILD)/gen/stack_check.cache --model $(BUILD)/gen/stack_model.cache --objdump $(CROSS)objdump \
	$(if $(1),--elf $(1)) --overhead $(STACK_OVERHEAD) \
	$(if $(STACK_OVERHEAD_NOFPU),--overhead-nofpu $(STACK_OVERHEAD_NOFPU)) --margin $(STACK_MARGIN) $(STACK_IRQ) \
	$(if $(filter 1,$(STACK_CHECK_REPORT_ONLY)),--report-only) $(STACK_CHECK_ARGS)
# Other figures than the last run's (a platform's margin that changed, STACK_MARGIN=256): the stacks are sized and
# checked again. Checked while the Makefile is read, as the flags are
ifeq ($(filter clean test print-% ram-report,$(MAKECMDGOALS)),)
STACK_FIGURES := $(STACK_OVERHEAD) $(STACK_OVERHEAD_NOFPU) $(STACK_MARGIN) $(STACK_IRQ) $(STACK_CHECK_REPORT_ONLY) $(filter-out -v,$(STACK_CHECK_ARGS))
$(shell mkdir -p $(BUILD); echo '$(STACK_FIGURES)' | cmp -s - $(BUILD)/stack_figures || \
	{ echo '$(STACK_FIGURES)' > $(BUILD)/stack_figures; rm -f $(STACK_SIZES_STAMP) $(STACK_CHECK_STAMP); })
endif
# The build (all, above) sizes the stacks and checks the image made with them; stack-check runs that check again
# even when the image is unchanged
stack-check: $(REGISTRY_JSON) $(TARGET).elf
	@$(call stack_check,$(TARGET).elf)

# For tools/ci.sh: the resolved feature switches (NAME=y|n, one per line) and the compiler this board uses
print-config:
	@$(foreach f,$(FEATURES),echo '$(f)=$(CONFIG_$(f))';)
print-cc:
	@echo '$(CC)'
# Switches the radio's hardware can't do (boards/<board>/config.mk BOARD_UNSUPPORTED, one a line with its reason;
# strip drops the spaces before each comment) and those its hardware can do but whose driver or glue isn't written
# yet (BOARD_NOT_WRITTEN, the same form; docs/build-config.md): ci's maximal configuration leaves both off
print-unsupported:
	@echo '$(strip $(BOARD_UNSUPPORTED))'
print-not-written:
	@echo '$(strip $(BOARD_NOT_WRITTEN))'
# Switches the board can't build without (boards/<board>/config.mk BOARD_REQUIRED): ci builds no "no-" configuration
# for them
print-required:
	@echo '$(BOARD_REQUIRED)'
# What a switch needs on this board alone, SWITCH:NEED each (boards/<board>/config.mk BOARD_NEEDS): the web flasher
# turns them on and off together, as it does the needs in config/features.mk
print-needs:
	@echo '$(BOARD_NEEDS)'
# Switches the board supports but has no need of, which ci's maximal configuration also leaves off
# (boards/<board>/config.mk MAXIMAL_SKIP)
print-maximal-skip:
	@echo '$(MAXIMAL_SKIP)'
# Make variables ci's maximal configuration adds for this board (boards/<board>/config.mk MAXIMAL_VARS)
print-maximal-vars:
	@echo '$(MAXIMAL_VARS)'
print-maximal-m17-vars:
	@echo '$(MAXIMAL_M17_VARS)'
# NAME=value for each make variable in VARS, as this build resolves it (tools/boards.py reads board.mk through it, so
# conditionals and config.mk count)
print-build-options:
	@:$(foreach o,$(BUILD_OPTIONS),$(info $(o)=$($(o)_VALUES)))
print-vars:
	@:$(foreach v,$(VARS),$(info $(v)=$($(v))))

clean:
	rm -rf $(BUILD)

-include $(OBJ:.o=.d) $(TR_USED:.tr=.tr.d)
endif
