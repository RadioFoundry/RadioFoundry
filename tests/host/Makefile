# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 Open25-DM32 Authors
## Host unit tests for the hardware independent parts of the firmware
##
##   make -C tests/host
##   make -C tests/host COVERAGE=1     instrumented for line coverage (tools/coverage.sh makes the report)
##   make -C tests/host SANITIZE=1     under AddressSanitizer and UndefinedBehaviorSanitizer (any report fails the test)

ROOT    := ../..
CORE    := $(ROOT)/core
TP_ROOT := $(ROOT)
include $(ROOT)/platform/third_party.mk

CC      ?= cc
PYTHON  ?= python3
# COVERAGE=1: gcov instrumentation (GCC and clang both take --coverage); each test writes its .gcda files here
COVFLAGS := $(if $(filter 1,$(COVERAGE)),--coverage -O0)
# SANITIZE=1: ASan + UBSan (Apple clang and GCC); UBSan stops at the first report instead of printing and going on.
# Build from clean when switching (make clean): the binaries don't depend on the flags. Not optimized, like the plain
# build: with __OPTIMIZE__ glibc's headers use extern inline and fortified functions, which don't build with
# __attribute__ defined away below.
SANITIZERS := address,undefined
SANFLAGS := $(if $(filter 1,$(SANITIZE)),-fsanitize=$(SANITIZERS) -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
export ASAN_OPTIONS ?= abort_on_error=0:detect_stack_use_after_return=1:strict_string_checks=1
export UBSAN_OPTIONS ?= print_stacktrace=1:halt_on_error=1
CFLAGS  := -std=gnu99 -Wall -Wextra -Wno-unused-parameter -g $(COVFLAGS) $(SANFLAGS) -I$(CORE) -I$(ROOT)/drivers -Iout/gen '-D__attribute__(x)='  # the firmware's linker section attributes are ARM ELF only;
# out/gen: the language tables and the text keys i18n.h includes (below)
# For the few tests that take minutes at -O0. Optimizing turns on _FORTIFY_SOURCE where the compiler defaults it (Ubuntu's
# GCC: the CI runners), and its printf wrappers rely on always_inline, which CFLAGS' -D__attribute__(x)= removes, so they
# fail to compile: hence no fortify
TESTOPT := -O1 -U_FORTIFY_SOURCE

DATA    := $(CORE)/dmr/dmrData.c
FRAME   := $(CORE)/hotspot/dmrDataFrame.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c
# Accept invalid CRC's repeat check (core/fec/rx_seen.c): every test of the DMR call, Tier III or P25 trunking
RXSEEN  := $(CORE)/fec/rx_seen.c
# The CRC-CCITT DMR shares with P25 and YSF (core/fec/crc16.c): every test with DMR's CRC users and without $(FEC)
CRC16   := $(CORE)/fec/crc16.c

TSHARK  ?= $(firstword $(wildcard /Applications/Wireshark*.app/Contents/MacOS/tshark) $(shell command -v tshark))

TESTS   := dmrFecTest dmrSoftBptcTest dmrSoftCombTest sfrTest dmrDataTest dmrDataServiceTest hotspotDataTest hotspotUplinkTest dmrPrivacyTest \
           ipGatewayTest ipGatewayTest16 ipGatewayTestShared ipGatewayTestAir440 spkAuxTest spkAuxTestMux

all: run

# The tests that link $(CRC16) in their recipe rebuild when it changes
CRC16_TESTS := airQueueTest sctTest debuglinkDmrDataTest dmrCallTest dmrDataChainTest dmrDataServiceTest dmrDataServiceTestNoTms dmrDataServiceTestZh \
               dmrDataServiceTestNoEmergency dmrDataTest dmrRxChainTest hostlinkNetTest hotspotDataTest hotspotSfrTest hotspotSfrTestSplit hrc5000Test \
               hrc6000AirTest hrc6000BsTest hrc6000DmrTest hrc6000DmrTestSplit hrc6000ToneTest hrc7000RxChainTest \
               ipGatewayTest ipGatewayTest16 ipGatewayTestAir440 ipGatewayTestShared lrrpTest mdnsTest mmdvmTest \
               mmdvmTestSplit netSvcTest netSvcAdpcmTest pppPeer pppTest radioCoreTest radioCoreTestAprs radioCoreTestAprsDmr \
               radioCoreTestModemVoice radioCoreTestNoAm radioCoreTestNoVfoDmr radioFeaturesTest radioFeaturesTestNoDual \
               radioListenBandsTest roamTest sfrTest snmpAgentTest splitDuplexTest splitSim t3AccessTest t3MsTest t3PduTest \
               t3ReplayTest t3SiteTest tftpTest zoneShareSvcTest
$(CRC16_TESTS): $(CRC16)

dmrFecTest: dmrFecTest.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrFec.h
	$(CC) $(CFLAGS) -o $@ dmrFecTest.c $(CORE)/dmr/fec/dmrFec.c

dmrSoftBptcTest: dmrSoftBptcTest.c $(CORE)/dmr/fec/dmrSoftBptc.c $(CORE)/dmr/fec/dmrSoftBptc.h $(CORE)/dmr/fec/dmrFec.c
	$(CC) $(CFLAGS) -o $@ dmrSoftBptcTest.c $(CORE)/dmr/fec/dmrSoftBptc.c $(CORE)/dmr/fec/dmrFec.c -lm

dmrSoftCombTest: dmrSoftCombTest.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/fec/dmrSoftComb.h $(CORE)/dmr/fec/dmrFec.c
	$(CC) $(CFLAGS) -o $@ dmrSoftCombTest.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/fec/dmrFec.c -lm

SOURCES := dmrDataTest.c $(DATA) $(FRAME)

dmrDataTest: $(SOURCES) $(CORE)/dmr/dmrData.h $(CORE)/hotspot/dmrDataFrame.h
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(CRC16)

# The same with a CJK catalog: the radio's text is UTF-8 there
TESTS   += dmrDataTestZh
dmrDataTestZh: $(SOURCES) $(CORE)/dmr/dmrData.h $(CORE)/hotspot/dmrDataFrame.h
	$(CC) $(CFLAGS) -DCONFIG_LANG_ZH=1 -o $@ $(SOURCES) $(CRC16)

HSDATA  := hotspotDataTest.c $(CORE)/hotspot/hotspotData.c $(DATA) $(FRAME)

hotspotDataTest: $(HSDATA) $(CORE)/hotspot/hotspotData.h
	$(CC) $(CFLAGS) -o $@ $(HSDATA) $(CRC16)

# The simplex hotspot's RF -> host call tracking, against a checker of the uplink stream
hotspotUplinkTest: hotspotUplinkTest.c $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotUplink.h
	$(CC) $(CFLAGS) -o $@ hotspotUplinkTest.c $(CORE)/hotspot/hotspotUplink.c

IPGW    := ipGatewayTest.c $(CORE)/dmr/ipGateway.c $(DATA)

# The speaker's second output (core/radio/spk_aux.c)
spkAuxTest: spkAuxTest.c $(CORE)/radio/spk_aux.c $(CORE)/radio/spk_aux.h $(ROOT)/hal/hal_audio.h
	$(CC) $(CFLAGS) $(CORE_HAL) -DCONFIG_NET_USRP=0 -DCONFIG_APRS_RX=0 -o $@ spkAuxTest.c \
	      $(CORE)/radio/spk_aux.c
# ... with the audio mux, whose wrapper runs the step instead of spk_aux's own
spkAuxTestMux: spkAuxTest.c $(CORE)/radio/spk_aux.c $(CORE)/radio/spk_aux.h $(CORE)/usbaudio/audio_mux.c $(ROOT)/hal/hal_audio.h
	$(CC) $(CFLAGS) $(CORE_HAL) -DCONFIG_NET_USRP=1 -DSPK_AUX_MUX -o $@ spkAuxTest.c \
	      $(CORE)/radio/spk_aux.c $(CORE)/usbaudio/audio_mux.c $(CORE)/usbaudio/pcm_slip.c

ipGatewayTest: $(IPGW) $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -DUSRP_ADPCM=1 -o $@ $(IPGW) $(CRC16)

# The same gateway test with a /16 plan on a shared /15 link: radios 10.250.0.0/16, their hosts (the peripheral range)
# 10.251.0.0/16, talkgroups 10.252.0.0/16, multicast 239.250.0.0/16
IPGW16  := -DIPGW_INDIVIDUAL_NET=0x0AFA0000u -DIPGW_INDIVIDUAL_PREFIX=16 -DIPGW_GROUP_NET=0x0AFC0000u -DIPGW_GROUP_PREFIX=16 \
           -DIPGW_MULTICAST_NET=0xEFFA0000u -DIPGW_MULTICAST_PREFIX=16 -DIPGW_LINK_PREFIX=15 '-DPCAP_NAME="ipGatewayTest16.pcap"'

ipGatewayTest16: $(IPGW) $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) $(IPGW16) -o $@ $(IPGW) $(CRC16)

# The default ranges on a shared /7 link (12.0.0.0/7: the radios and their hosts) instead of the /32
ipGatewayTestShared: $(IPGW) $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -DIPGW_LINK_PREFIX=7 '-DPCAP_NAME="ipGatewayTestShared.pcap"' -o $@ $(IPGW) $(CRC16)

# An air narrower than the link, which no radio has: runs the ICMP fragmentation needed path (usb-network.md 3.2)
ipGatewayTestAir440: $(IPGW) $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -DIPGW_AIR_MTU=440 '-DPCAP_NAME="ipGatewayTestAir440.pcap"' -o $@ $(IPGW) $(CRC16)

# The data service (replies, signaling, our SMS, ARS, LRRP, the API mailbox) on a fake host
SVC     := dmrDataServiceTest.c $(DATA) $(FRAME) $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/dmr_emergency.c $(CORE)/dmr/call/dmr_lc.c \
           $(CORE)/position/nmea.c

dmrDataServiceTest: $(SVC) $(CORE)/dmr/dmrDataService.c $(CORE)/dmr/dmrDataService.h $(CORE)/dmr/dmr_data_api.h
	$(CC) $(CFLAGS) -o $@ $(SVC) -lm $(CRC16)

# The same without Motorola TMS format support (CONFIG_DMR_TMS=0, docs/spec/dmr-data.md 5.1)
TESTS   += dmrDataServiceTestNoTms
dmrDataServiceTestNoTms: $(SVC) $(CORE)/dmr/dmrDataService.c $(CORE)/dmr/dmrDataService.h $(CORE)/dmr/dmr_data_api.h
	$(CC) $(CFLAGS) -DCONFIG_DMR_TMS=0 -o $@ $(SVC) -lm $(CRC16)

# The same with a CJK catalog: the radio's text is UTF-8 there
TESTS   += dmrDataServiceTestZh
dmrDataServiceTestZh: $(SVC) $(CORE)/dmr/dmrDataService.c $(CORE)/dmr/dmrDataService.h $(CORE)/dmr/dmr_data_api.h
	$(CC) $(CFLAGS) -DCONFIG_LANG_ZH=1 -o $@ $(SVC) -lm $(CRC16)

# The same with emergency support disabled: its alarm tests must compile out with the feature.
TESTS   += dmrDataServiceTestNoEmergency
dmrDataServiceTestNoEmergency: $(SVC) $(CORE)/dmr/dmrDataService.c $(CORE)/dmr/dmrDataService.h $(CORE)/dmr/dmr_data_api.h
	$(CC) $(CFLAGS) -DCONFIG_DMR_EMERGENCY=0 -o $@ $(SVC) -lm $(CRC16)

# LRRP on its own: request decoding (malformed and mutated too), the answers' bounds, the distance
TESTS   += lrrpTest
lrrpTest: lrrpTest.c fuzz.h $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/dmrLrrp.h $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c
	$(CC) $(CFLAGS) -Wshadow -o $@ lrrpTest.c $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c -lm $(CRC16)

# The air queue on a fake data service (docs/spec/dmr-data.md 12): byte ring, order, wrap, refusals, timing
# The shared FEC of the modes on the air interface (core/fec) against the standard's matrices, and the framer
# (core/air) on made-up symbol streams
FEC     := $(filter-out $(RXSEEN),$(wildcard $(CORE)/fec/*.c))
TESTS   += fecTest airFramerTest
fecTest: fecTest.c $(FEC) $(wildcard $(CORE)/fec/*.h)
	$(CC) $(CFLAGS) -Wshadow -o $@ fecTest.c $(FEC)

# P25 data units, their FEC and a call through the framer (core/p25)
P25     := $(CORE)/p25/p25_unit.c $(CORE)/p25/p25_rx.c $(CORE)/p25/p25_call.c
TESTS   += p25Test
p25Test: p25Test.c $(P25) $(CORE)/p25/p25.h $(CORE)/air/air_framer.c $(CORE)/air/air_framer.h $(FEC)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ p25Test.c $(P25) $(CORE)/air/air_framer.c $(FEC)

# The HR_C6000 as an air interface provider (its physical layer mode) on a simulated chip
HRCAIR  := $(ROOT)/drivers/modem/hrc_common/hrc6000_air.c $(ROOT)/drivers/modem/hrc_common/hrc6000_dmr.c $(CORE)/dmr/ambe/ambeFec.c \
           $(ROOT)/drivers/modem/hrc6000/hrc6000.c $(ROOT)/drivers/modem/hrc_common/hrc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c \
           $(CORE)/dmr/call/dmr_lc.c
TESTS   += hrc6000AirTest
hrc6000AirTest: hrc6000AirTest.c fuzz.h $(HRCAIR) $(ROOT)/drivers/modem/hrc_common/hrc6000_air.h $(ROOT)/hal/hal_air.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -o $@ hrc6000AirTest.c $(HRCAIR) $(CRC16)

# The P25 engine and the air interface session under it: two radios on made-up providers
TESTS   += p25EngineTest
p25EngineTest: p25EngineTest.c $(CORE)/p25/p25_engine.c $(CORE)/p25/p25_engine.h $(CORE)/air/air_session.c $(CORE)/air/air_session.h $(CORE)/air/air_framer.c $(P25) $(FEC)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ p25EngineTest.c $(CORE)/p25/p25_engine.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(P25) $(FEC)

# DTMF as PCM for boards that feed the FM modulator from MCU audio (tone_synth.h)
TESTS   += dtmfSynthTest
dtmfSynthTest: dtmfSynthTest.c $(ROOT)/drivers/audio/tone_synth/tone_synth.h $(ROOT)/hal/hal_dtmf.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ dtmfSynthTest.c -lm
run: run-dtmf-synth
run-dtmf-synth: dtmfSynthTest
	./dtmfSynthTest
.PHONY: run-dtmf-synth

# NXDN frames, their FEC and calls through the framer (core/nxdn); the engine on two made-up providers
NXDN    := $(CORE)/nxdn/nxdn_frame.c $(CORE)/nxdn/nxdn_rx.c $(CORE)/nxdn/nxdn_call.c
TESTS   += nxdnTest nxdnEngineTest
TESTS   += nxdnScrambleTest
nxdnScrambleTest: nxdnScrambleTest.c $(CORE)/nxdn/nxdn_scramble.c $(CORE)/nxdn/nxdn_scramble.h $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -Wshadow -o $@ nxdnScrambleTest.c $(CORE)/nxdn/nxdn_scramble.c $(CORE)/dmr/ambe/ambeFec.c
run: run-nxdn-scramble
run-nxdn-scramble: nxdnScrambleTest
	./nxdnScrambleTest
.PHONY: run-nxdn-scramble
nxdnTest: nxdnTest.c $(NXDN) $(CORE)/nxdn/nxdn_scramble.c $(wildcard $(CORE)/nxdn/*.h) $(CORE)/air/air_framer.c $(FEC) $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -DCONFIG_NXDN_SCRAMBLER=1 -I$(ROOT)/hal -Wshadow -o $@ nxdnTest.c $(NXDN) $(CORE)/nxdn/nxdn_scramble.c $(CORE)/air/air_framer.c $(FEC) $(CORE)/dmr/ambe/ambeFec.c

# M17 frame codec (core/m17): CRC, addresses, puncturing, interleaving, and frame round trips
M17FEC  := $(CORE)/m17/m17_frame.c $(CORE)/fec/conv.c $(CORE)/fec/golay.c
TESTS   += m17FrameTest
m17FrameTest: m17FrameTest.c $(M17FEC) $(wildcard $(CORE)/m17/*.h) $(CORE)/fec/conv.h $(CORE)/fec/golay.h
	$(CC) $(CFLAGS) -Wshadow -o $@ m17FrameTest.c $(M17FEC)

# M17 BERT receiver (G.2): sync, window and resync, from the conformance suite's robust/bert-receive cases
TESTS   += m17BertTest
m17BertTest: m17BertTest.c $(CORE)/m17/m17_bert.c $(wildcard $(CORE)/m17/*.h)
	$(CC) $(CFLAGS) -DCONFIG_M17=1 -Wshadow -o $@ m17BertTest.c $(CORE)/m17/m17_bert.c

# M17 through the soft modem's transmitter on a modeled 24 kHz tap: the fit, the outer symbols and the pulse
TESTS   += m17TapTxTest
m17TapTxTest: m17TapTxTest.c $(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_softmodem.c $(M17ENG) $(wildcard $(CORE)/m17/*.h) \
              $(CORE)/air/air_softmodem.h $(CORE)/dsp/fxp.h $(ROOT)/hal/hal_baseband.h
	$(CC) $(CFLAGS) -DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -I$(ROOT)/hal -Wshadow -o $@ m17TapTxTest.c \
		$(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_softmodem.c $(M17ENG) -lm

# M17 engine: sync confirmation, a call rebuilt from the LICH, and a transmission (core/m17)
M17ENG  := $(M17FEC) $(CORE)/m17/m17_air.c $(CORE)/m17/m17_rx.c $(CORE)/m17/m17_engine.c \
	$(CORE)/m17/m17_bert.c $(CORE)/m17/m17_packet.c $(CORE)/air/air_framer.c
TESTS   += m17EngineTest
m17EngineTest: m17EngineTest.c $(M17ENG) $(wildcard $(CORE)/m17/*.h) $(CORE)/air/air_framer.h \
               $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem.h
	$(CC) $(CFLAGS) -DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -I$(ROOT)/hal -Wshadow -o $@ m17EngineTest.c $(M17ENG) $(CORE)/air/air_softmodem.c -lm

TESTS   += m17PacketRxTest
m17PacketRxTest: m17PacketRxTest.c $(M17ENG) $(wildcard $(CORE)/m17/*.h) $(wildcard $(CORE)/air/*.h) \
                 $(CORE)/air/air_softmodem.c
	$(CC) $(CFLAGS) -DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -I$(ROOT)/hal -Wshadow -o $@ m17PacketRxTest.c $(M17ENG) $(CORE)/air/air_softmodem.c -lm

TESTS   += airRxWorkTest
airRxWorkTest: airRxWorkTest.c $(M17ENG) $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/m17/*.h) $(CORE)/air/air_softmodem.c
	$(CC) $(CFLAGS) $(if $(filter 1,$(COVERAGE) $(SANITIZE)),,-Os) -U_FORTIFY_SOURCE -DAIR_RX_WORK -DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 \
		-I$(ROOT)/hal -Wshadow -o $@ airRxWorkTest.c $(M17ENG) $(CORE)/air/air_softmodem.c -lm

M17DECODE := $(CORE)/radio/radio_m17_msg_decode.c
M17MSG  := $(M17DECODE) $(CORE)/radio/radio_m17_msg.c
M17MSG_HEADERS := $(CORE)/radio/radio_m17_msg.h $(CORE)/radio/radio_m17_msg_decode.h
M17MSG_FLAGS := -DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -I$(ROOT)/hal -Wshadow

# The radio module's lend, without the state machine: a fake vocoder block and a fake P25 block
TESTS   += m17RadioTest
m17RadioTest: m17RadioTest.c $(M17ENG) $(CORE)/radio/radio_m17.c $(CORE)/radio/radio_lend.c $(CORE)/air/air_session.c \
              $(wildcard $(CORE)/m17/*.h) $(wildcard $(CORE)/radio/radio_m17.h) $(CORE)/air/air_session.h $(M17MSG) $(M17MSG_HEADERS)
	$(CC) $(CFLAGS) -DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -DCONFIG_P25=1 -DCONFIG_AM_RX=0 -DCONFIG_BCAST_FM=0 \
		-I$(ROOT)/hal -Wshadow -o $@ m17RadioTest.c $(CORE)/radio/radio_m17.c $(CORE)/radio/radio_lend.c \
		$(M17ENG) $(CORE)/air/air_session.c $(M17MSG) -lm

TESTS   += m17MessageDecodeTest m17MessageStoreTest m17MessageRxTest m17MessageTxRequestTest m17MessageTxAdapterTest
m17MessageDecodeTest: m17MessageDecodeTest.c $(M17DECODE) $(M17FEC) $(M17MSG_HEADERS) $(wildcard $(CORE)/m17/*.h)
	$(CC) $(CFLAGS) $(M17MSG_FLAGS) -o $@ m17MessageDecodeTest.c $(M17DECODE) $(M17FEC)

m17MessageStoreTest: m17MessageStoreTest.c $(CORE)/radio/radio_m17_msg.c $(M17MSG_HEADERS)
	$(CC) $(CFLAGS) $(M17MSG_FLAGS) -o $@ m17MessageStoreTest.c $(CORE)/radio/radio_m17_msg.c

m17MessageTxRequestTest: m17MessageTxRequestTest.c $(CORE)/radio/radio_m17_msg_tx.c $(CORE)/radio/radio_m17_msg_tx.h $(CORE)/m17/m17_text.h $(M17MSG_HEADERS)
	$(CC) $(CFLAGS) $(M17MSG_FLAGS) -o $@ m17MessageTxRequestTest.c $(CORE)/radio/radio_m17_msg_tx.c

M17RX := $(CORE)/radio/radio_m17.c $(CORE)/radio/radio_lend.c $(CORE)/air/air_session.c $(M17ENG) $(M17MSG)
m17MessageRxTest: m17MessageRxTest.c $(M17RX) $(M17MSG_HEADERS) $(CORE)/radio/radio_m17.h \
                  $(wildcard $(CORE)/m17/*.h) $(CORE)/air/air_session.h
	$(CC) $(CFLAGS) $(M17MSG_FLAGS) -DCONFIG_P25=1 -DCONFIG_AM_RX=0 -DCONFIG_BCAST_FM=0 \
		-o $@ m17MessageRxTest.c $(M17RX) -lm

m17MessageTxAdapterTest: m17MessageTxAdapterTest.c $(M17RX) $(M17MSG_HEADERS) $(CORE)/radio/radio_m17.h \
                         $(wildcard $(CORE)/m17/*.h) $(CORE)/air/air_session.h
	$(CC) $(CFLAGS) $(M17MSG_FLAGS) -DCONFIG_P25=1 -DCONFIG_AM_RX=0 -DCONFIG_BCAST_FM=0 \
		-o $@ m17MessageTxAdapterTest.c $(M17RX) -lm

TESTS   += airSessionTxEndTest
airSessionTxEndTest: airSessionTxEndTest.c $(CORE)/air/air_session.c $(CORE)/air/air_session.h \
                     $(CORE)/air/air_framer.c $(CORE)/air/air_framer.h
	$(CC) $(CFLAGS) -Wshadow -o $@ airSessionTxEndTest.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c

nxdnEngineTest: nxdnEngineTest.c $(CORE)/nxdn/nxdn_engine.c $(CORE)/air/air_voice.c $(NXDN) $(CORE)/nxdn/nxdn_scramble.c $(CORE)/dmr/ambe/ambeFec.c $(wildcard $(CORE)/nxdn/*.h) $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(FEC)
	$(CC) $(CFLAGS) -DCONFIG_DMR=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -I$(ROOT)/hal -Wshadow -o $@ nxdnEngineTest.c $(CORE)/nxdn/nxdn_engine.c $(CORE)/air/air_voice.c $(NXDN) $(CORE)/nxdn/nxdn_scramble.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(FEC) -lm
# YSF frames, their FEC, calls through the framer and the engine on two made-up providers (core/ysf)
YSF     := $(CORE)/ysf/ysf_frame.c $(CORE)/ysf/ysf_rx.c $(CORE)/ysf/ysf_call.c $(CORE)/ysf/ysf_id.c $(CORE)/ysf/ysf_wx.c $(CORE)/ysf/ysf_pos.c
TESTS   += ysfTest
ysfTest: ysfTest.c $(YSF) $(CORE)/ysf/ysf_engine.c $(CORE)/air/air_voice.c $(wildcard $(CORE)/ysf/*.h) $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(FEC) $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ ysfTest.c $(YSF) $(CORE)/ysf/ysf_engine.c $(CORE)/air/air_voice.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(FEC) $(CORE)/dmr/ambe/ambeFec.c

# The MBE synthesis core and the full-rate voice decoder on it (core/mbe), against golden vectors
MBE2400 := $(wildcard $(CORE)/mbe/mbe2400*.c)
MBE     := $(filter-out $(MBE2400),$(wildcard $(CORE)/mbe/*.c))
TESTS   += mbeTest
mbeTest: mbeTest.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ mbeTest.c $(MBE) -lm

# The original FFT uses signed two's-complement wrapping. Keep that behavior in the reference.
MBE_FFT := mbeFftTest.c $(CORE)/mbe/mbe_dsp.c $(CORE)/mbe/mbe_tab.c
TESTS   += mbeFftTest mbeFftTestSplit16
mbeFftTest mbeFftTestSplit16: $(MBE_FFT) $(CORE)/mbe/mbe_dsp.h $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -fwrapv $(if $(filter mbeFftTestSplit16,$@),-DFXP_SPLIT16) -o $@ $(MBE_FFT)

run: run-mbe-fft
run-mbe-fft: mbeFftTest mbeFftTestSplit16
	./mbeFftTest
	./mbeFftTestSplit16
.PHONY: run-mbe-fft

# c2fx, the M17 codec, with our DSP kernels (-DC2FX_EXTERNAL_DSP) as in the firmware build. The source lists and the
# include directories c2fx's own files need come from the pin's c2fx.mk
M17_CODEC_H := $(firstword $(wildcard $(ROOT)/third_party/c2fx/include/c2fx.h) $(RFOUNDRY_THIRD_PARTY)/c2fx/include/c2fx.h)
M17_CODEC_DIR := $(patsubst %/include/c2fx.h,%,$(M17_CODEC_H))
-include $(M17_CODEC_DIR)/c2fx.mk
M17_CODEC_SRC := $(addprefix $(M17_CODEC_DIR)/,$(C2FX_SRCS_DECODER))
M17_CODEC_ENC_SRC := $(addprefix $(M17_CODEC_DIR)/,$(C2FX_SRCS_ENCODER))
M17_CODEC_INC := $(addprefix -I$(M17_CODEC_DIR)/,$(C2FX_INCLUDE_DIRS))
M17_CODEC_DSP := $(addprefix $(CORE)/mbe/,m17_codec_port.c mbe_dsp.c mbe_tab.c)
# The pin's own checks through our kernels: a decoded vector and an encoded speech file against the CRCs it ships
TESTS += c2fxSeamTest
c2fxSeamTest: c2fxSeamTest.c $(M17_CODEC_SRC) $(M17_CODEC_ENC_SRC) $(M17_CODEC_DSP) \
              $(wildcard $(M17_CODEC_DIR)/include/*.h $(M17_CODEC_DIR)/src/*.h $(M17_CODEC_DIR)/src/*/*.h) \
              $(CORE)/mbe/mbe_dsp.h $(CORE)/dsp/fxp.h $(wildcard $(M17_CODEC_DIR)/vectors/*.txt)
	$(CC) $(CFLAGS) -Wshadow -DC2FX_EXTERNAL_DSP -DSEAM_DIR=\"$(abspath $(M17_CODEC_DIR))\" $(M17_CODEC_INC) \
		-o $@ c2fxSeamTest.c $(M17_CODEC_DSP) $(M17_CODEC_SRC) $(M17_CODEC_ENC_SRC)

TESTS += m17BenchTest m17BenchEncoderTest
M17BENCH := $(CORE)/app/audio_job.c $(CORE)/m17/m17_bench.c $(CORE)/debuglink/debuglink_m17_bench.c $(CORE)/debuglink/dl_fmt.c
m17BenchTest: m17BenchTest.c $(M17BENCH) $(CORE)/m17/m17_bench.h $(CORE)/debuglink/debuglink_m17_bench.h \
              $(ROOT)/hal/hal_time.h $(CORE)/app/audio_job.h $(wildcard stubs/m17_bench_rtos/*.h) \
              $(M17_CODEC_SRC) $(M17_CODEC_DSP) $(wildcard $(M17_CODEC_DIR)/include/*.h $(M17_CODEC_DIR)/src/*/*.h)
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_M17=1 -DCONFIG_M17_VOICE=1 \
		-DC2FX_NO_ENCODER -DC2FX_EXTERNAL_DSP \
		-Istubs/m17_bench_rtos -I$(ROOT)/hal -I$(CORE)/mbe $(M17_CODEC_INC) \
		-o $@ m17BenchTest.c $(M17BENCH) $(M17_CODEC_DSP) $(M17_CODEC_SRC)

m17BenchEncoderTest: m17BenchTest.c $(M17BENCH) $(M17_CODEC_SRC) $(M17_CODEC_ENC_SRC) $(M17_CODEC_DSP)
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_M17=1 -DCONFIG_M17_VOICE=1 \
		-DC2FX_EXTERNAL_DSP \
		-Istubs/m17_bench_rtos -I$(ROOT)/hal -I$(CORE)/mbe $(M17_CODEC_INC) \
		-o $@ m17BenchTest.c $(M17BENCH) $(M17_CODEC_DSP) $(M17_CODEC_SRC) $(M17_CODEC_ENC_SRC)

# The 2400 bit/s front end (core/mbe/mbe2400*): its frame, FEC and quantizer, and the test voice set through it
TESTS   += mbe2400Test
mbe2400Test: mbe2400Test.c $(MBE) $(MBE2400) $(FEC) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_MBE2400=1 -o $@ mbe2400Test.c $(MBE) $(MBE2400) $(FEC) -lm

# The full-rate voice encoder (core/mbe): the quantizer against the dequantizer
TESTS   += imbeEncTest
imbeEncTest: imbeEncTest.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ imbeEncTest.c $(MBE) -lm

# The test voice set's full-rate frames (tests/data/voice): the speech through the encoder above. The run checks the
# committed .imbe still matches; make voice-data writes it again, and the decoded WAV beside it
VOICE   := $(ROOT)/tests/data/voice
VOICE_SETS := test_transmission ten_second_countdown
TESTS   += imbeVoiceGen
imbeVoiceGen: imbeVoiceGen.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ imbeVoiceGen.c $(MBE) -lm

voice-data: imbeVoiceGen
	for v in $(VOICE_SETS); do ./imbeVoiceGen $(VOICE)/$$v.pcm $(VOICE)/$$v.imbe $(VOICE)/$${v}_imbe_decoded.wav || exit 1; done
.PHONY: voice-data
# The receive-only P25 trunking follower (CONFIG_P25_TRUNK): its signaling, and whole systems through the soft modem
TESTS   += p25TrunkTest
P25TRUNK := $(CORE)/p25/p25_tsbk.c $(CORE)/p25/p25_follow.c $(CORE)/p25/p25_engine.c $(CORE)/air/air_session.c \
            $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(P25) $(FEC) $(RXSEEN)
p25TrunkTest: p25TrunkTest.c $(P25TRUNK) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h) $(ROOT)/hal/hal_air.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_P25_PHASE2=1 -DCONFIG_DMR=1 -o $@ p25TrunkTest.c $(P25TRUNK) -lm

# P25 Phase 2 outbound receive (CONFIG_P25_PHASE2): its codes against the standard, whole channels into the engine
TESTS   += p25p2Test
P25P2   := $(wildcard $(CORE)/p25/p25p2*.c) $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/p25/p25_tsbk.c \
           $(P25) $(FEC) $(RXSEEN)
p25p2Test: p25p2Test.c $(P25P2) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h) $(ROOT)/hal/hal_air.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_P25_PHASE2=1 -DCONFIG_DMR=1 -o $@ p25p2Test.c $(P25P2) -lm

# The full-rate voice path: engine frames through the full-rate decoder to PCM blocks (core/imbe/imbeVoice.c)
TESTS   += imbeVoiceTest
imbeVoiceTest: imbeVoiceTest.c $(CORE)/imbe/imbeVoice.c $(CORE)/imbe/imbeVoice.h $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/miclimit.h \
               voiceLevel.h $(VOICE)/test_transmission.pcm
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_IMBE=1 -DVOICE_PCM=\"$(VOICE)/test_transmission.pcm\" -o $@ \
		imbeVoiceTest.c $(CORE)/imbe/imbeVoice.c $(MBE) -lm

# M17 voice through the RX and TX PCM callbacks, with fake codecs
TESTS   += m17VoiceTest m17VoiceTxTest
M17VOICE_TEST_SRC := m17VoiceTest.c $(CORE)/m17/m17Voice.c $(CORE)/m17/m17_rx.c $(M17FEC) $(CORE)/m17/m17_air.c \
                     $(CORE)/m17/m17_bert.c $(CORE)/air/air_framer.c $(CORE)/debuglink/debuglink_view_m17_rx.c \
                     $(CORE)/debuglink/dl_fmt.c $(CORE)/app/watchdog.c
m17VoiceTest: M17VOICE_TEST_FLAGS = -DC2FX_NO_ENCODER
m17VoiceTxTest: M17VOICE_TEST_FLAGS = -DCONFIG_M17_STATIC_CODEC=1
m17VoiceTxTest: M17VOICE_TEST_GAIN = $(CORE)/radio/mic_gain.c $(CORE)/m17/m17_engine.c
m17VoiceTxTest: $(CORE)/radio/mic_gain.c $(CORE)/m17/m17_engine.c $(CORE)/radio/mic_gain.h $(CORE)/dsp/miclimit.h \
                $(CORE)/dsp/hpf1.h
m17VoiceTest m17VoiceTxTest: $(M17VOICE_TEST_SRC) $(wildcard $(CORE)/m17/*.h) $(M17_CODEC_DIR)/include/c2fx.h \
                            $(CORE)/air/air_framer.h $(CORE)/debuglink/debuglink_view_m17_rx.h $(CORE)/app/watchdog.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(M17_CODEC_DIR)/include -Wshadow -DCONFIG_M17=1 -DCONFIG_M17_VOICE=1 \
		-DCONFIG_M17_PACKET=0 $(M17VOICE_TEST_FLAGS) -o $@ $(M17VOICE_TEST_SRC) $(M17VOICE_TEST_GAIN) -lm

# M17 TX with the real c2fx encoder: speech on a large DC offset through the TX high-pass (core/m17/m17Voice.c)
TESTS   += m17VoiceHpfTest
M17HPF_TEST_SRC := m17VoiceHpfTest.c $(CORE)/m17/m17Voice.c $(CORE)/m17/m17_rx.c $(M17FEC) $(CORE)/radio/mic_gain.c
m17VoiceHpfTest: $(M17HPF_TEST_SRC) $(wildcard $(CORE)/m17/*.h) $(CORE)/dsp/hpf1.h $(CORE)/radio/mic_gain.h \
                 $(CORE)/dsp/miclimit.h $(M17_CODEC_SRC) $(M17_CODEC_ENC_SRC) $(M17_CODEC_DSP) \
                 $(VOICE)/test_transmission.pcm voiceLevel.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_M17=1 -DCONFIG_M17_VOICE=1 -DCONFIG_M17_PACKET=0 \
		-DCONFIG_M17_STATIC_CODEC=1 -DC2FX_EXTERNAL_DSP \
		-DVOICE_PCM=\"$(VOICE)/test_transmission.pcm\" -I$(CORE)/mbe $(M17_CODEC_INC) \
		-o $@ $(M17HPF_TEST_SRC) $(M17_CODEC_DSP) $(M17_CODEC_SRC) $(M17_CODEC_ENC_SRC) -lm

# A beep while M17 voice owns the PCM stream: mixed in, and the stream stays M17's (core/radio/beep.c)
TESTS   += m17VoiceBeepTest
M17BEEP_TEST_SRC := m17VoiceBeepTest.c $(CORE)/m17/m17Voice.c $(CORE)/m17/m17_rx.c $(M17FEC) $(CORE)/radio/beep.c \
                    $(CORE)/radio/mic_gain.c
m17VoiceBeepTest: $(M17BEEP_TEST_SRC) $(wildcard $(CORE)/m17/*.h) $(CORE)/radio/beep.h $(CORE)/radio/mic_gain.h \
                  $(CORE)/dsp/miclimit.h $(M17_CODEC_DIR)/include/c2fx.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(M17_CODEC_DIR)/include -Wshadow -DCONFIG_M17=1 -DCONFIG_M17_VOICE=1 \
		-DCONFIG_M17_PACKET=0 -DCONFIG_M17_STATIC_CODEC=1 -o $@ $(M17BEEP_TEST_SRC) -lm

# Flattened peaks put back (core/dsp/flatfill.h)
TESTS   += flatfillTest
flatfillTest: flatfillTest.c $(CORE)/dsp/flatfill.h
	$(CC) $(CFLAGS) -Wshadow -o $@ flatfillTest.c -lm

# The fixed-point kernels the signal code shares (core/dsp/fxp.h)
TESTS   += fxpTest
fxpTest: fxpTest.c $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ fxpTest.c

# The soft modem's receiver on a modeled tap, alone and under the framer and the P25 receive hooks
TESTS   += airSoftmodemTest
# The modes whose receive hooks and sync patterns the test runs through the soft modem
SOFTMODEM_MODES := $(sort $(CORE)/air/air_framer.c $(CORE)/radio/tones.c $(P25) $(NXDN) $(M17ENG) $(FEC))
airSoftmodemTest: airSoftmodemTest.c $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem.h $(CORE)/dsp/fxp.h $(SOFTMODEM_MODES) $(ROOT)/hal/hal_baseband.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_AIR=1 -DCONFIG_AIR_RX_ADAPT=1 -DCONFIG_NXDN=1 -DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -DAIR_RX_WORK -o $@ airSoftmodemTest.c $(CORE)/air/air_softmodem.c $(SOFTMODEM_MODES) -lm
TESTS   += airRxChannelTest
# -O2 (not for coverage): 8 s instead of 18; -U_FORTIFY_SOURCE as TESTOPT (above). -ffp-contract=off: steadier frame counts
airRxChannelTest: airRxChannelTest.c $(CORE)/air/air_softmodem.c $(CORE)/radio/tones.c $(CORE)/air/air_softmodem.h $(CORE)/dsp/fxp.h $(CORE)/air/air_framer.c $(P25) $(NXDN) $(YSF) $(FEC) $(CORE)/dmr/ambe/ambeFec.c $(ROOT)/hal/hal_baseband.h
	$(CC) $(CFLAGS) $(if $(filter 1,$(COVERAGE)),,-O2) -U_FORTIFY_SOURCE -ffp-contract=off -I$(ROOT)/hal -Wshadow -DCONFIG_AIR=1 -DCONFIG_AIR_RX_ADAPT=1 -o $@ airRxChannelTest.c $(CORE)/air/air_softmodem.c $(CORE)/radio/tones.c $(CORE)/air/air_framer.c $(P25) $(NXDN) $(YSF) $(FEC) $(CORE)/dmr/ambe/ambeFec.c -lm

# The same with M17: its own frames, and the other modes as an M17 build gates their syncs
TESTS   += airRxChannelTestM17
airRxChannelTestM17: airRxChannelTest.c $(CORE)/air/air_softmodem.c $(CORE)/radio/tones.c $(CORE)/air/air_softmodem.h $(CORE)/dsp/fxp.h $(M17ENG) $(wildcard $(CORE)/m17/*.h) $(P25) $(NXDN) $(YSF) $(FEC) $(CORE)/dmr/ambe/ambeFec.c $(ROOT)/hal/hal_baseband.h
	$(CC) $(CFLAGS) $(if $(filter 1,$(COVERAGE)),,-O2) -U_FORTIFY_SOURCE -ffp-contract=off -I$(ROOT)/hal -Wshadow -DCONFIG_AIR=1 -DCONFIG_AIR_RX_ADAPT=1 -DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -o $@ airRxChannelTest.c $(sort $(CORE)/air/air_softmodem.c $(CORE)/radio/tones.c $(M17ENG) $(P25) $(NXDN) $(YSF) $(FEC) $(CORE)/dmr/ambe/ambeFec.c) -lm

# The soft modem's transmitter against floating point pulses, and sent through it to its receiver
TESTS   += airSoftmodemTxTest
airSoftmodemTxTest: airSoftmodemTxTest.c $(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem.h $(CORE)/dsp/fxp.h $(CORE)/air/air_framer.c $(P25) $(NXDN) $(YSF) $(FEC) $(CORE)/dmr/ambe/ambeFec.c $(ROOT)/hal/hal_baseband.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_DMR=1 -DCONFIG_NXDN=1 -o $@ airSoftmodemTxTest.c $(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_softmodem.c $(CORE)/air/air_framer.c $(P25) $(NXDN) $(YSF) $(FEC) $(CORE)/dmr/ambe/ambeFec.c -lm
TESTS   += airTapTest
airTapTest: airTapTest.c $(CORE)/air/air_tap.c $(CORE)/air/air_tap.h $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_softmodem.h $(CORE)/air/air_framer.c $(CORE)/air/air_session.c $(P25) $(NXDN) $(FEC) $(ROOT)/hal/hal_baseband.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_DMR=1 -DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_AIR_RAW=1 -o $@ airTapTest.c $(CORE)/air/air_tap.c $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_framer.c $(CORE)/air/air_session.c $(P25) $(NXDN) $(FEC) -lm
# The soft modem's level tracking with no level published, at 8, 16 and 48 kHz (built with NXDN, and so its receive
# filter)
TESTS   += airSoftmodemLevelTest
airSoftmodemLevelTest: airSoftmodemLevelTest.c $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem.h $(CORE)/dsp/fxp.h $(ROOT)/hal/hal_baseband.h
	$(CC) $(CFLAGS) -DCONFIG_NXDN=1 -I$(ROOT)/hal -Wshadow -o $@ airSoftmodemLevelTest.c $(CORE)/air/air_softmodem.c $(NXDN) $(P25) $(FEC) -lm

airFramerTest: airFramerTest.c $(CORE)/air/air_framer.c $(CORE)/air/air_framer.h $(CORE)/air/air_syms.h $(ROOT)/hal/hal_air.h
	$(CC) $(CFLAGS) -Wshadow -o $@ airFramerTest.c $(CORE)/air/air_framer.c

TESTS   += airQueueTest
airQueueTest: airQueueTest.c fuzz.h $(CORE)/dmr/dmrAirQueue.c $(CORE)/dmr/dmrAirQueue.h $(DATA) $(FRAME)
	$(CC) $(CFLAGS) -Wshadow -o $@ airQueueTest.c $(CORE)/dmr/dmrAirQueue.c $(DATA) $(FRAME) $(CRC16)

# Signaling tones: which outputs sound where, the presets and the sample generator
TESTS   += sigToneTest
sigToneTest: sigToneTest.c $(CORE)/radio/sigtone.c $(CORE)/radio/sigtone.h $(CORE)/radio/beep.c $(CORE)/radio/beep.h
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/hal -o $@ sigToneTest.c $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c

# Tables of settings-area keys (core/codeplug/codeplug_keys.c) and the radio core's (core/radio/radio_keys.h): lookup,
# the types and ranges, apply, write-back
TESTS   += radioKeysTest
radioKeysTest: radioKeysTest.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/codeplug/codeplug_keys.h $(CORE)/radio/radio_keys.h \
               $(CORE)/codeplug/codeplug_kv.h $(CORE)/dmr/dmrDataService.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ radioKeysTest.c $(CORE)/codeplug/codeplug_keys.c

# The zone share record and messages (docs/spec/zone-share.md): round trip, malformed input, fragments, fuzzing
TESTS   += zoneShareSvcTest
zoneShareSvcTest: zoneShareSvcTest.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/zone_share_api.h $(CORE)/dmr/zoneShare.c \
		$(CORE)/dmr/zoneShare.h $(CORE)/dmr/dmrAirQueue.c $(CORE)/dmr/dmrAirQueue.h $(DATA) $(FRAME)
	$(CC) $(CFLAGS) -Wshadow -o $@ zoneShareSvcTest.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/zoneShare.c \
		$(CORE)/dmr/dmrAirQueue.c $(DATA) $(FRAME) $(CRC16)

TESTS   += zoneShareTest zoneShareModesTest
# (without a mode that has systems: a share then carries no modes part)
zoneShareTest: zoneShareTest.c fuzz.h $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_DMR_TRUNK=0 -o $@ zoneShareTest.c $(CORE)/dmr/zoneShare.c
# The same with the modes part (CONFIG_ZONE_SHARE_MODES: channels of a kind and their systems)
zoneShareModesTest: zoneShareTest.c fuzz.h $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -o $@ zoneShareTest.c $(CORE)/dmr/zoneShare.c

dmrPrivacyTest: dmrPrivacyTest.c $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/dmrPrivacy.h $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -o $@ dmrPrivacyTest.c $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/ambe/ambeFec.c

# The single frequency repeater's generic logic (with BPTC for the idle message)
SFRSRC  := sfrTest.c $(CORE)/dmr/sfr.c $(CORE)/dmr/call/dmr_lc.c $(DATA) $(FRAME)

sfrTest: $(SFRSRC) $(CORE)/dmr/sfr.h
	$(CC) $(CFLAGS) -DHAS_SFR -o $@ $(SFRSRC) $(CRC16)

# APRS protocol layers (AX.25, HDLC, AFSK, KISS, formats, NMEA and its satellites, beacon triggers, iGate rules)
TESTS   += aprsTest
NMEALIB := $(CORE)/position/nmea.c $(CORE)/position/nmea_sky.c
POSLIB  := $(CORE)/position/position.c $(NMEALIB)
APRSLIB := $(CORE)/aprs/ax25.c $(CORE)/aprs/hdlc.c $(CORE)/aprs/afsk.c $(CORE)/aprs/kiss.c $(CORE)/aprs/aprs_fmt.c \
           $(CORE)/aprs/aprs_beacon.c $(CORE)/aprs/aprs_igate.c

aprsTest: aprsTest.c $(APRSLIB) $(NMEALIB) $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) -o $@ aprsTest.c $(APRSLIB) $(NMEALIB) -lm

run: $(TESTS)
	./spkAuxTest
	./spkAuxTestMux
	./dmrFecTest
	./dmrSoftBptcTest
	./dmrSoftCombTest
	./dmrDataTest > dmrDataTest.out; status=$$?; grep -E "^(FAIL|# (PASSED|FAILED))" dmrDataTest.out; exit $$status
	./dmrDataTestZh > dmrDataTest.out; status=$$?; grep -E "^(FAIL|# (PASSED|FAILED))" dmrDataTest.out; exit $$status
	./dmrDataServiceTest
	./dmrDataServiceTestNoTms
	./dmrDataServiceTestZh
	./dmrDataServiceTestNoEmergency
	./hotspotDataTest
	./hotspotUplinkTest
	./dmrPrivacyTest
	./lrrpTest
	./airQueueTest
	./fecTest > fecTest.out || { cat fecTest.out; exit 1; }; tail -1 fecTest.out
	./airFramerTest
	./p25Test
	$(PYTHON) -I p25PatternTest.py
	./flatfillTest
	./fxpTest
	./mbeTest > mbeTest.out || { cat mbeTest.out; exit 1; }; tail -1 mbeTest.out
	./c2fxSeamTest
	./m17BenchTest
	./m17BenchEncoderTest
	./imbeEncTest > imbeEncTest.out || { cat imbeEncTest.out; exit 1; }; tail -1 imbeEncTest.out
	./mbe2400Test > mbe2400Test.out || { cat mbe2400Test.out; exit 1; }; tail -1 mbe2400Test.out
	for v in $(VOICE_SETS); do ./imbeVoiceGen --check $(VOICE)/$$v.pcm $(VOICE)/$$v.imbe || exit 1; done
	./airSoftmodemTest > airSoftmodemTest.out || { cat airSoftmodemTest.out; exit 1; }; tail -1 airSoftmodemTest.out
	./airRxChannelTest > airRxChannelTest.out || { cat airRxChannelTest.out; exit 1; }; tail -1 airRxChannelTest.out
	./airRxChannelTestM17 > airRxChannelTestM17.out || { cat airRxChannelTestM17.out; exit 1; }; tail -1 airRxChannelTestM17.out
	./airSoftmodemTxTest > airSoftmodemTxTest.out || { cat airSoftmodemTxTest.out; exit 1; }; tail -1 airSoftmodemTxTest.out
	./airTapTest > airTapTest.out || { cat airTapTest.out; exit 1; }; tail -1 airTapTest.out
	./airSoftmodemLevelTest > airSoftmodemLevelTest.out || { cat airSoftmodemLevelTest.out; exit 1; }; tail -1 airSoftmodemLevelTest.out
	./p25EngineTest
	./nxdnTest > nxdnTest.out || { cat nxdnTest.out; exit 1; }; tail -1 nxdnTest.out
	./nxdnEngineTest > nxdnEngineTest.out || { cat nxdnEngineTest.out; exit 1; }; tail -1 nxdnEngineTest.out
	./ysfTest > ysfTest.out || { cat ysfTest.out; exit 1; }; tail -1 ysfTest.out
	./m17FrameTest
	./m17BertTest
	./m17EngineTest
	./m17TapTxTest
	./m17PacketRxTest
	./airRxWorkTest
	./m17RadioTest
	./m17MessageDecodeTest
	./m17MessageStoreTest
	./m17MessageRxTest
	./m17MessageTxRequestTest
	./m17MessageTxAdapterTest
	./airSessionTxEndTest
	./p25TrunkTest
	./p25p2Test
	./imbeVoiceTest
	./m17VoiceTest
	./m17VoiceTxTest
	./m17VoiceHpfTest
	./m17VoiceBeepTest
	./hrc6000AirTest
	./radioKeysTest
	./zoneShareTest
	./zoneShareModesTest
	./zoneShareSvcTest
	./ipGatewayTest
	./ipGatewayTest16
	./ipGatewayTestShared
	./ipGatewayTestAir440
	./sfrTest
	./aprsTest
	$(PYTHON) satelliteTleTest.py
	$(PYTHON) -B m17BenchMessageTest.py
	@# Its log lines only on a failure; the exit status stays the test's
	@$(PYTHON) bleBridgeTest.py > bleBridgeTest.out 2>&1 || { cat bleBridgeTest.out; exit 1; }; tail -1 bleBridgeTest.out
ifneq ($(TSHARK),)
	@# Independent check of the frames the gateway sent: no malformed packets or bad checksums
	@for f in ipGatewayTest.pcap ipGatewayTest16.pcap ipGatewayTestShared.pcap ipGatewayTestAir440.pcap; do "$(TSHARK)" -r $$f -o ip.check_checksum:TRUE -o udp.check_checksum:TRUE -z expert,note -q; done > ipGatewayTest.expert
	@# The fragmentation needed replies are ICMP errors by type (tshark's note "Type indicates an error"): expected
	@if grep -v -E "ICMP +Type indicates an error" ipGatewayTest.expert | grep -q -i -E "malformed|bad|incorrect|error"; then echo "# tshark found problems"; cat ipGatewayTest.expert; exit 1; else echo "# tshark: no malformed packets or bad checksums"; fi
endif

clean:
	rm -f mdnsTest.pcap tftpTest.pcap netTest.expert hrc7000_test_slot.bin codec_desc_test.bin codec_desc_md380.bin \
		codec_desc_md9600.bin codec_desc_md9600own.bin
	rm -rf gen
	rm -f $(TESTS) dmrDataTest.out fecTest.out mbeTest.out imbeEncTest.out mbe2400Test.out airSoftmodemTest.out airSoftmodemTxTest.out airTapTest.out airSoftmodemLevelTest.out airRxChannelTest.out airRxChannelTestM17.out nxdnTest.out nxdnEngineTest.out ysfTest.out bleBridgeTest.out fxpHalvesTest.out fxpHalvesSplitTest.out mbeExactTest.out mbeExactSplitTest.out mbeExactOptsTest.out mbeExactOptsSplitTest.out ipGatewayTest.pcap ipGatewayTest16.pcap ipGatewayTestShared.pcap ipGatewayTestAir440.pcap \
		ipGatewayTest.expert
	rm -rf *.dSYM out
	rm -f *.gcda *.gcno

.PHONY: all run clean

# The radio core's state machine and the input gesture engine, against a fake board and codeplug (no RTOS)
CORE_HAL := -I$(ROOT)/hal -Wshadow
TESTS   += radioCoreTest inputTest switchFollowTest quadratureTest serialmicTest anytoneMicTest btAtTest btDevTest bt01Test

# A Tier III trunked system on the radio (radio_sm.c's trunk block): the engine and what it reads PDUs with
T3RADIO := $(CORE)/radio/radio_trunk.c $(CORE)/radio/radio_trunk_cp.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c \
           $(CORE)/dmr/trunk/t3_ms.c $(CORE)/dmr/trunk/t3_pdu.c $(CORE)/dmr/trunk/t3_sys.c \
           $(CORE)/dmr/trunk/t3_plan.c sim/codeplug_copy_stub.c $(RXSEEN)
# With the DMR call stack, the AMBE voice glue and the simulated modem behind board.dmr
RFEAT   := $(CORE)/radio/scan.c $(CORE)/radio/volume_pot.c $(CORE)/radio/beep.c $(CORE)/radio/spk_aux.c $(CORE)/radio/sigtone.c $(CORE)/radio/battery.c $(CORE)/radio/thermal.c $(CORE)/app/temp.c $(CORE)/radio/roam.c $(CORE)/radio/radio_am.c $(CORE)/radio/radio_bcast.c \
           $(CORE)/radio/vibe.c $(CORE)/radio/mic_gain.c $(CORE)/radio/ref_trim.c $(CORE)/radio/speaker_out.c $(CORE)/radio/pa_keyup.c $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/zone_shift.c \
           $(CORE)/codeplug/zone_settle.c \
           $(CORE)/radio/radio_sfr.c $(CORE)/radio/radio_cwid.c $(CORE)/radio/tx_limit.c $(T3RADIO)
RCORE   := radioCoreTest.c $(CORE)/radio/radio_sm.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/radio/tones.c $(RFEAT) $(CORE)/dmr/call/dmr_call.c $(CORE)/dmr/fec/dmrCach.c \
           $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeFec.c \
           $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/dmrAes.c $(CORE)/radio/radio_aes.c sim/dmr_sim_modem.c $(CORE)/dmr/dmrData.c $(CORE)/dmr/dmrDataService.c \
           $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/dmr_emergency.c $(CORE)/radio/morse.c $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/dmrAirQueue.c \
           $(CORE)/settings/settings.c $(CORE)/storage/storage.c \
           $(CORE)/radio/radio_hotspot.c $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c \
           $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c $(CORE)/hotspot/dmrDataFrame.c \
           $(CORE)/hotspot/hotspotSfr.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c \
           $(CORE)/ui/ui_svc_radio.c $(CORE)/ui/ui_svc_storage.c $(CORE)/ui/ui_svc_data.c \
           $(CORE)/ui/ui_svc_emergency.c $(CORE)/input/keyassign.c sim/sim_flash.c \
           $(CORE)/debuglink/debuglink_view_radio.c $(CORE)/debuglink/dl_fmt.c $(CORE)/codeplug/zone_edit.c \
           $(CORE)/radio/pa_sweep.c $(CORE)/radio/pa_keyrun.c \
           $(POSLIB) $(CORE)/ui/ui_svc_position.c $(CORE)/ui/i18n.c

radioCoreTest: $(RCORE) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
               $(CORE)/ui/ui_svc.h
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_SATELLITE_TLE=1 -o $@ $(RCORE) -lm $(CRC16)

# The radio core's task around the state machine: settings and requests from other tasks, also with a full queue (the RTOS
# and the state machine stubbed)
TESTS   += radioTaskTest
radioTaskTest: radioTaskTest.c $(CORE)/radio/radio_task.c $(wildcard $(CORE)/radio/*.h) $(wildcard stubs/radio_task/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -Istubs/radio_task -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 -DCONFIG_SATELLITE_TLE=0 -o $@ radioTaskTest.c
# the same with the modes whose settings and keys travel beside the queue
TESTS   += radioTaskTestModes
radioTaskTestModes: radioTaskTest.c $(CORE)/radio/radio_task.c $(wildcard $(CORE)/radio/*.h) $(wildcard stubs/radio_task/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -Istubs/radio_task -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 -DCONFIG_SATELLITE_TLE=0 \
		-DCONFIG_DMR=1 -DCONFIG_DMR_PRIVACY=1 -DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_YSF=1 \
		-DCONFIG_M17=1 -DCONFIG_M17_PACKET=0 -o $@ radioTaskTest.c

# The same with a modem that plays the voice itself (CAP_MODEM_VOICE, so no MCU voice): the speaker path during a call,
# and no voice test signal or capture over the debug link, though capture is built
TESTS   += radioCoreTestModemVoice
radioCoreTestModemVoice: $(RCORE) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                         $(CORE)/ui/ui_svc.h
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 -DFAKE_MODEM_VOICE=1 -DRFOUNDRY_MCU_VOICE=0 \
		-DCONFIG_VOICE_CAPTURE=1 -o $@ $(RCORE) -lm $(CRC16)
# The same with air band receive off (CONFIG_AM_RX=0) and without the volume knob's filter (BOARD_KNOB_FILTER)
TESTS   += radioCoreTestNoAm
radioCoreTestNoAm: $(RCORE) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                   $(CORE)/ui/ui_svc.h
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_SATELLITE_TLE=1 -DCONFIG_AM_RX=0 -DRFOUNDRY_KNOB_FILTER=0 -o $@ $(RCORE) -lm $(CRC16)

# The same with P25 conventional (CONFIG_P25) and the air interface bench (CONFIG_AIR_RAW): a fake board.air whose far
# end is a second P25 engine, and a vocoder that lends its memory as the HR_C7000 platform's does
TESTS   += radioCoreTestP25
RCP25   := $(RCORE) $(CORE)/radio/radio_p25.c $(CORE)/radio/voice_play.c $(CORE)/p25/p25_engine.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c \
           $(P25) $(FEC) $(CORE)/imbe/imbeVoice.c $(CORE)/radio/radio_imbe.c $(MBE) $(CORE)/debuglink/debuglink_view_p25.c $(CORE)/hostlink/build_info.c
radioCoreTestP25: $(RCP25) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                  $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_AIR_RAW=1 -DCONFIG_SATELLITE_TLE=1 -DHAL_VOCODER_LEND_BYTES=0x4000 -o $@ $(RCP25) -lm

# The same without the voice codec (a board with BOARD_NO_PCM): P25 PTT refused; only that test runs
TESTS   += radioCoreTestP25NoCodec
radioCoreTestP25NoCodec: $(RCP25) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) \
                         $(CORE)/dmr/dmrDataService.h $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_IMBE=0 -DCONFIG_AIR_RAW=1 -DHAL_VOCODER_LEND_BYTES=0x4000 -o $@ $(RCP25) -lm

# The same with P25 trunking (CONFIG_P25_TRUNK): a trunked site on the fake air, the follower in the radio core
TESTS   += radioCoreTestP25T
RCP25T  := $(RCP25) $(CORE)/p25/p25_pattern.c $(CORE)/p25/p25_tsbk.c $(CORE)/p25/p25_follow.c
radioCoreTestP25T: $(RCP25T) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                   $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_AIR_RAW=1 -DCONFIG_BENCH_DIAG=1 -DHAL_VOCODER_LEND_BYTES=0x4000 -o $@ $(RCP25T) -lm

# The same with P25 Phase 2 (CONFIG_P25_PHASE2): the site's TDMA grants are followed on a board whose air receives them.
# No vocoder lends memory
TESTS   += radioCoreTestP25T2
RCP25T2 := $(RCP25T) $(sort $(wildcard $(CORE)/p25/p25p2*.c))
radioCoreTestP25T2: $(RCP25T2) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                    $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_P25_PHASE2=1 -DCONFIG_AIR_RAW=1 -o $@ $(RCP25T2) -lm

# The same on a board whose vocoder lends P25 its memory: each decode overwrites the decoder's part of it, so the
# follower and the slot's receiver must sit above
TESTS   += radioCoreTestP25T2Lend
radioCoreTestP25T2Lend: $(RCP25T2) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                        $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_P25_PHASE2=1 -DCONFIG_AIR_RAW=1 \
		-DHAL_VOCODER_LEND_BYTES=0x4000 -DHAL_VOCODER_DECODE_BYTES=0x2400 -o $@ $(RCP25T2) -lm

# The same with NXDN conventional (CONFIG_NXDN): the far end is an NXDN engine on the fake board.air; the voice goes
# through the DMR side's vocoder path. No vocoder lends memory (as on the STM32 platform)
TESTS   += radioCoreTestNxdn radioCoreTestP25Nxdn
RCNXDN  := $(RCORE) $(CORE)/radio/radio_nxdn.c $(CORE)/radio/radio_air_mem.c $(CORE)/radio/radio_air_voice.c $(CORE)/radio/voice_play.c $(CORE)/nxdn/nxdn_engine.c $(CORE)/air/air_voice.c $(CORE)/nxdn/nxdn_scramble.c $(NXDN) $(CORE)/air/air_session.c \
           $(CORE)/air/air_framer.c $(FEC) $(CORE)/debuglink/debuglink_view_nxdn.c $(CORE)/hostlink/build_info.c
radioCoreTestNxdn: $(RCNXDN) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                   $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/dmr/ambe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_AIR_RAW=1 -o $@ $(RCNXDN) -lm

# NXDN with a modem that plays the voice itself and takes frames from the MCU (play hooks): the call's frames go to it
TESTS   += radioCoreTestNxdnModemVoice
radioCoreTestNxdnModemVoice: $(RCNXDN) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) \
                             $(CORE)/dmr/dmrDataService.h $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) \
                             $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/dmr/ambe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_AIR_RAW=1 -DFAKE_MODEM_VOICE=1 -DRFOUNDRY_MCU_VOICE=0 -o $@ $(RCNXDN) -lm

# P25 and NXDN together, no lending vocoder: one engine at a time, NXDN in the memory P25 keeps for itself. With the
# detour (CONFIG_RADIO_DETOUR, docs/spec/debuglink.md 7.4), whose return covers the P25 and NXDN settings too
RCP25NX := $(RCNXDN) $(CORE)/radio/radio_p25.c $(CORE)/p25/p25_engine.c $(P25) $(CORE)/imbe/imbeVoice.c $(CORE)/radio/radio_imbe.c $(MBE) \
           $(CORE)/debuglink/debuglink_view_p25.c
radioCoreTestP25Nxdn: $(RCP25NX) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                      $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h) \
                      $(wildcard $(CORE)/dmr/ambe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_AIR_RAW=1 -DCONFIG_RADIO_DETOUR=1 -o $@ $(RCP25NX) -lm

# M17 only (no P25, no NXDN): the air-mode table has one row, and PTT does not ask for the DMR vocoder. With the detour,
# whose return covers the M17 settings
TESTS   += radioCoreTestM17
RCM17   := $(RCORE) $(CORE)/radio/radio_m17.c $(CORE)/radio/radio_lend.c $(M17ENG) $(CORE)/air/air_session.c $(M17MSG) \
           $(CORE)/radio/radio_m17_msg_tx.c $(CORE)/hostlink/build_info.c $(CORE)/debuglink/debuglink_view_m17.c $(CRC16)
radioCoreTestM17: $(RCM17) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                  $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/m17/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -DHAL_VOCODER_LEND_BYTES=0x1C00 -DCONFIG_RADIO_DETOUR=1 -o $@ $(RCM17) -lm

TESTS   += m17LendTestDecoder4504 m17LendTestEncoder5392 m17LendTestStatic
M17_CODEC_HEADERS := $(patsubst -I%,%,$(call TP_INCLUDES,-I$(ROOT)/third_party/c2fx/include))
m17LendTestDecoder4504: M17_LEND_FLAGS = -DC2FX_NO_ENCODER
m17LendTestStatic: M17_LEND_FLAGS = -DCONFIG_M17_STATIC_CODEC=1
m17LendTestDecoder4504 m17LendTestEncoder5392 m17LendTestStatic: m17LendTest.c m17RadioTest.c $(M17RX) \
                       $(CORE)/m17/m17Voice.c $(wildcard $(CORE)/radio/*.h) \
                       $(wildcard $(CORE)/m17/*.h) $(wildcard $(CORE)/air/*.h) $(CORE)/nxdn/nxdn_engine.h \
                       $(M17_CODEC_HEADERS)/c2fx.h $(M17_CODEC_HEADERS)/c2fx_types.h $(CORE)/debuglink/debuglink_m17_bench.h
	$(CC) $(CFLAGS) $(M17MSG_FLAGS) -I$(M17_CODEC_HEADERS) $(M17_LEND_FLAGS) -DCONFIG_AM_RX=0 -DCONFIG_BCAST_FM=0 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_M17_VOICE=1 \
		-o $@ m17LendTest.c $(M17RX) $(CORE)/m17/m17Voice.c -lm

# M17 message state tests include the radio core test harness.
TESTS   += m17MessageRadioTest
m17MessageRadioTest: m17MessageRadioTest.c $(RCM17) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                     $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/m17/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -DHAL_VOCODER_LEND_BYTES=0x1C00 -o $@ m17MessageRadioTest.c $(filter-out radioCoreTest.c,$(RCM17)) -lm

TESTS   += m17MessageDebugTest m17MessageDebugTestNoPacket
M17DBG  := $(filter-out radioCoreTest.c,$(RCM17))
m17MessageDebugTest: m17MessageDebugTest.c $(M17DBG) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/m17/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -DHAL_VOCODER_LEND_BYTES=0x1C00 -o $@ m17MessageDebugTest.c $(M17DBG) -lm
m17MessageDebugTestNoPacket: m17MessageDebugTestNoPacket.c $(CORE)/debuglink/debuglink_view_m17.c $(CORE)/debuglink/dl_fmt.c
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DCONFIG_M17=1 -DCONFIG_M17_PACKET=0 -o $@ m17MessageDebugTestNoPacket.c \
		$(CORE)/debuglink/debuglink_view_m17.c $(CORE)/debuglink/dl_fmt.c

# The M17 view sections at their widest values, voice and packets built, against a debug link reply's room
TESTS   += m17ViewTest
M17VIEW := $(CORE)/debuglink/debuglink_view_m17.c $(CORE)/debuglink/debuglink_view_m17_rx.c $(CORE)/debuglink/dl_fmt.c
m17ViewTest: m17ViewTest.c $(M17VIEW) $(wildcard $(CORE)/m17/*.h) $(CORE)/radio/radio_m17.h $(CORE)/debuglink/debuglink.h \
             $(CORE)/debuglink/dl_fmt.h $(CORE)/debuglink/dl_frame.h $(M17_CODEC_HEADERS)/c2fx.h
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -I$(M17_CODEC_HEADERS) -Wshadow -DCONFIG_M17=1 -DCONFIG_M17_PACKET=1 -DCONFIG_M17_VOICE=1 \
		-o $@ m17ViewTest.c $(M17VIEW)

# Every air mode together (P25, NXDN, YSF), no lending vocoder: dual watch between YSF and each other mode, DMR
# included, and the air modes with DMR. With the detour, whose return covers the YSF settings too
TESTS   += radioCoreTestAir
RCAIR   := $(RCP25NX) $(CORE)/radio/radio_ysf.c $(CORE)/ysf/ysf_engine.c $(YSF) $(CORE)/air/air_softmodem.c \
           $(CORE)/debuglink/debuglink_view_ysf.c
radioCoreTestAir: $(RCAIR) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                  $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/ysf/*.h) \
                  $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/dmr/ambe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_YSF=1 -DCONFIG_AIR_RAW=1 -DCONFIG_RADIO_DETOUR=1 \
		-o $@ $(RCAIR) -lm
# The same with a modem that plays the voice itself (play hooks): an NXDN and a YSF call's frames go to it, and the
# board's speaker path opens for the call
TESTS   += radioCoreTestAirModemVoice
radioCoreTestAirModemVoice: $(RCAIR) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                            $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/ysf/*.h) \
                            $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/dmr/ambe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_YSF=1 -DCONFIG_AIR_RAW=1 -DFAKE_MODEM_VOICE=1 -DRFOUNDRY_MCU_VOICE=0 \
		-o $@ $(RCAIR) -lm

# YSF with APRS (a caller's position goes into the station list) and a vocoder that lends all its memory, as the HR_C7000
# platform's: P25 and VW borrow it, the engine has a block of its own
TESTS   += radioCoreTestYsfAprs
RCYSFA  := $(RCAIR) $(CORE)/aprs/aprs.c $(CORE)/aprs/aprs_ax25.c $(CORE)/aprs/aprs_dmr.c $(CORE)/aprs/aprs_host.c $(APRSLIB) \
           $(CORE)/usbaudio/audio_mux.c $(CORE)/usbaudio/pcm_slip.c $(CORE)/ui/ui_svc_aprs.c
radioCoreTestYsfAprs: $(RCYSFA) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                  $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/ysf/*.h) \
                  $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/dmr/ambe/*.h) $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DHAL_VOCODER_LEND_BYTES=0x4000 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_YSF=1 -DCONFIG_AIR_RAW=1 -DCONFIG_RADIO_DETOUR=1 \
		-o $@ $(RCYSFA) -lm

# The same with APRS: what the data service hears goes into the station list (a DMR APRS position, docs/spec/aprs.md 8.2)
TESTS   += radioCoreTestAprs
RCAPRS  := $(RCORE) $(CORE)/aprs/aprs.c $(CORE)/aprs/aprs_ax25.c $(CORE)/aprs/aprs_dmr.c $(CORE)/aprs/aprs_host.c $(APRSLIB) \
           $(CORE)/usbaudio/audio_mux.c $(CORE)/usbaudio/pcm_slip.c $(CORE)/ui/ui_svc_aprs.c
radioCoreTestAprs: $(RCAPRS) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                   $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -o $@ $(RCAPRS) -lm $(CRC16)

# The same with APRS over DMR only (CONFIG_APRS_AFSK=0): the engine and the DMR backend, nothing of AX.25 compiled
TESTS   += radioCoreTestAprsDmr
RCAPRSD := $(RCORE) $(CORE)/aprs/aprs.c $(CORE)/aprs/aprs_dmr.c $(CORE)/aprs/aprs_host.c $(CORE)/aprs/aprs_fmt.c \
           $(CORE)/aprs/aprs_beacon.c
radioCoreTestAprsDmr: $(RCAPRSD) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                      $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS_AFSK=0 -o $@ $(RCAPRSD) -lm $(CRC16)

# The everyday features (scan, beeps, battery, TOT warning, BCL, roger beep, 1750 Hz burst, VOX, battery saving)
TESTS   += radioFeaturesTest
RFTEST  := radioFeaturesTest.c $(CORE)/radio/radio_sm.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/radio/tones.c $(RFEAT) $(CORE)/dmr/call/dmr_call.c $(CORE)/dmr/fec/dmrCach.c \
           $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeFec.c \
           $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/dmrAes.c $(CORE)/radio/radio_aes.c sim/dmr_sim_modem.c $(CORE)/dmr/dmrData.c $(CORE)/dmr/dmrDataService.c \
           $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/dmr_emergency.c $(CORE)/radio/morse.c $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/dmrAirQueue.c \
           $(CORE)/settings/settings.c $(CORE)/storage/storage.c $(CORE)/usbaudio/audio_mux.c \
           $(CORE)/usbaudio/pcm_slip.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c $(POSLIB)

# CONFIG_NET_USRP without the gateway: only the radio core's half (host audio PTT, the shared stream) is tested here;
# the network half is usrpNetTest
radioFeaturesTest: $(RFTEST) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(wildcard $(CORE)/usbaudio/*.h) $(wildcard $(CORE)/codeplug/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 \
		-DCONFIG_NET_USRP=1 -o $@ $(RFTEST) -lm $(CRC16)

# The same without CONFIG_DUAL_WATCH: only the debug link's dual watch, two channels of one zone, ended by PTT
TESTS   += radioFeaturesTestNoDual
radioFeaturesTestNoDual: $(RFTEST) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 \
		-DCONFIG_NET_USRP=1 -DCONFIG_DUAL_WATCH=0 -o $@ $(RFTEST) -lm $(CRC16)

# A volume potentiometer read on an ADC, as a position
TESTS   += volumePotTest volumePotTestTuned

volumePotTest: volumePotTest.c $(CORE)/radio/volume_pot.c $(CORE)/radio/volume_pot.h $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -o $@ volumePotTest.c $(CORE)/radio/volume_pot.c
# The knob filter with a board's own settings (board.mk MCU_DEFS)
volumePotTestTuned: volumePotTest.c $(CORE)/radio/volume_pot.c $(CORE)/radio/volume_pot.h $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -DTUNED -DVOLUME_KNOB_SLACK=2 -DVOLUME_KNOB_LIMIT=60 -DVOLUME_KNOB_END=6 -o $@ volumePotTest.c $(CORE)/radio/volume_pot.c

# The power switch, a knob or a button, and switching off with it at start-up and later
TESTS   += powerSwitchTest

powerSwitchTest: powerSwitchTest.c $(CORE)/radio/power_switch.h
	$(CC) $(CFLAGS) -Wshadow -o $@ $<

TESTS   += powerOffTest powerOffTestButton
powerOffTest powerOffTestButton: powerOffTest.c $(CORE)/app/power_off.c $(CORE)/app/power_off.h $(CORE)/radio/power_switch.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -DCONFIG_CRASH_LOG=1 -DRFOUNDRY_POWER_BUTTON=$(if $(filter %Button,$@),1,0) -Wshadow -o $@ $(filter %.c,$^)

# DMR repeater roaming: the engine, and through the radio core against fake repeaters on the simulated modem
TESTS   += roamTest
ROAMT   := roamTest.c $(filter-out radioFeaturesTest.c,$(RFTEST))

roamTest: $(ROAMT) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(wildcard $(CORE)/codeplug/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 -o $@ \
		$(ROAMT) -lm $(CRC16)

# APRS through the radio core, FM only (the engine, radio_sm.c's APRS block, a fake AFSK transmitter, the UI's APRS service)
TESTS   += aprsRadioTest
FMONLY  := -DCONFIG_DMR=0 -DCONFIG_DMR_PRIVACY=0 -DCONFIG_DMR_TALKER_ALIAS=0 -DCONFIG_DMR_SMS=0 -DCONFIG_DMR_ARS=0 \
           -DCONFIG_DMR_LRRP=0 -DCONFIG_DMR_SIGNALING=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=0 -DCONFIG_HOTSPOT=0
APRSRT  := aprsRadioTest.c $(CORE)/radio/radio_sm.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/radio/tones.c $(CORE)/radio/tx_limit.c $(CORE)/radio/volume_pot.c $(CORE)/radio/scan.c $(CORE)/radio/beep.c $(CORE)/radio/spk_aux.c $(CORE)/radio/sigtone.c \
           $(CORE)/radio/vibe.c $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/zone_shift.c $(CORE)/codeplug/zone_settle.c \
           $(CORE)/radio/battery.c $(CORE)/radio/thermal.c $(CORE)/app/temp.c $(CORE)/radio/morse.c $(CORE)/settings/settings.c \
           $(CORE)/storage/storage.c $(CORE)/radio/radio_am.c $(CORE)/radio/radio_bcast.c $(CORE)/aprs/aprs.c $(CORE)/aprs/aprs_ax25.c $(CORE)/aprs/aprs_dmr.c $(CORE)/aprs/aprs_host.c $(APRSLIB) \
           $(CORE)/usbaudio/audio_mux.c $(CORE)/usbaudio/pcm_slip.c $(CORE)/ui/ui_svc_aprs.c \
           $(POSLIB) $(CORE)/ui/ui_svc_position.c

aprsRadioTest: $(APRSRT) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. $(FMONLY) -o $@ $(APRSRT) -lm

# Air band AM receive through the radio core (docs/spec/airband-and-broadcast.md 3), a fake board with CAP_AM_RX
TESTS   += radioListenBandsTest
AMTEST  := radioListenBandsTest.c $(filter-out radioFeaturesTest.c,$(RFTEST))

radioListenBandsTest: $(AMTEST) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 -o $@ $(AMTEST) -lm $(CRC16)

inputTest: inputTest.c $(CORE)/input/input_engine.c $(CORE)/input/input_engine.h $(CORE)/input/input.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ inputTest.c $(CORE)/input/input_engine.c

# The input task's following of a channel switch (core/input/switch_follow.h)
switchFollowTest: switchFollowTest.c $(CORE)/input/switch_follow.h
	$(CC) $(CFLAGS) -I$(CORE) -Wshadow -o $@ switchFollowTest.c

# Side key assignment (core/input/keyassign.c) and its key map in the gesture engine
TESTS   += keyassignTest
# It reads every board's board.c key map: BOARD_IDS lists them, from boards/ (a new board is checked with no edit here)
KEYASSIGN_BOARDS := $(wildcard $(ROOT)/boards/*/board.c)
keyassignTest: $(CORE)/input/input_forward.c $(CORE)/input/input_forward.h keyassignTest.c $(CORE)/input/keyassign.c $(CORE)/input/keyassign.h $(CORE)/input/input_engine.c $(KEYASSIGN_BOARDS)
	$(CC) $(CFLAGS) $(CORE_HAL) '-DBOARD_IDS=$(foreach f,$(KEYASSIGN_BOARDS),"$(notdir $(patsubst %/,%,$(dir $(f))))",)' \
		-o $@ keyassignTest.c $(CORE)/input/keyassign.c $(CORE)/input/input_engine.c $(CORE)/input/input_forward.c

# The rotary encoder's quadrature decoder (drivers/input/quadrature), shared by the boards
quadratureTest: quadratureTest.c $(ROOT)/drivers/input/quadrature/quadrature.c $(ROOT)/drivers/input/quadrature/quadrature.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ quadratureTest.c $(ROOT)/drivers/input/quadrature/quadrature.c

# The hand mic key decoder on a UART shared with the PC link (drivers/input/serialmic)
serialmicTest: serialmicTest.c $(ROOT)/drivers/input/serialmic/serialmic.c $(ROOT)/drivers/input/serialmic/serialmic.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ serialmicTest.c $(ROOT)/drivers/input/serialmic/serialmic.c

# A serial keypad hand mic's frames (drivers/input/anytone_mic, header only)
anytoneMicTest: anytoneMicTest.c $(ROOT)/drivers/input/anytone_mic/anytone_mic.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ anytoneMicTest.c

btAtTest: btAtTest.c $(wildcard $(ROOT)/drivers/bluetooth/*.h $(ROOT)/drivers/bluetooth/cmd_at/*.h) $(ROOT)/hal/hal_bt.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -I$(ROOT)/hal -Wshadow -o $@ btAtTest.c

# The device layer over each command set (drivers/bluetooth/bt_dev.c), with the host stream and the BT01
BTDEV := $(ROOT)/drivers/bluetooth/bt_dev.c $(ROOT)/drivers/bluetooth/bt_spkmic_bt01.c
BTDEV_FLAGS := -I$(ROOT)/hal -Wshadow -DCONFIG_BT=1 -DCONFIG_HOSTLINK=1 -DCONFIG_BT_HOSTLINK=1
btDevTest: btDevTest.c $(BTDEV) $(ROOT)/drivers/bluetooth/cmd_at/bt_cmd_at.c $(wildcard $(ROOT)/drivers/bluetooth/*.h $(ROOT)/drivers/bluetooth/cmd_at/*.h) $(ROOT)/hal/hal_bt.h
	$(CC) $(CFLAGS) $(BTDEV_FLAGS) -o $@ btDevTest.c $(BTDEV) $(ROOT)/drivers/bluetooth/cmd_at/bt_cmd_at.c

bt01Test: bt01Test.c $(ROOT)/drivers/accessory/bt01.h $(ROOT)/hal/hal_bt.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -I$(ROOT)/hal -Wshadow -o $@ bt01Test.c

# The VOX mic level (drivers/audio/miclevel): the boards' analog-tap scale and the level from PCM blocks
# The second receiver's link (core/rx2): frames and both ends back to back
TESTS   += rx2LinkTest
rx2LinkTest: rx2LinkTest.c $(CORE)/rx2/rx2_link.c $(CORE)/rx2/rx2_link.h $(ROOT)/hal/hal_rx2.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ rx2LinkTest.c $(CORE)/rx2/rx2_link.c
# The second receiver's SoC as the main SoC's second DMR transmitter (core/rx2/rx2_dmr.c) over the link
TESTS   += rx2DmrTest
rx2DmrTest: rx2DmrTest.c $(CORE)/rx2/rx2_dmr.c $(CORE)/rx2/rx2_dmr.h $(CORE)/rx2/rx2_link.c $(CORE)/rx2/rx2_link.h \
            $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ rx2DmrTest.c $(CORE)/rx2/rx2_dmr.c $(CORE)/rx2/rx2_link.c
# The debug link's peek and poke (core/debuglink/dl_mem.c): widths, the arming key, pins
TESTS   += dlMemTest
dlMemTest: dlMemTest.c $(CORE)/debuglink/dl_mem.c $(CORE)/debuglink/dl_mem.h $(CORE)/debuglink/debuglink_proto.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ dlMemTest.c $(CORE)/debuglink/dl_mem.c
TESTS   += miclevelTest
miclevelTest: miclevelTest.c $(ROOT)/drivers/audio/miclevel/miclevel.h
	$(CC) $(CFLAGS) -Wshadow -o $@ miclevelTest.c -lm
# ADC audio as PCM for the APRS demodulator (drivers/audio/adc_pcm): the ring, the bias, a packet through the demodulator
TESTS   += adcPcmTest
ADCPCM  := adcPcmTest.c $(CORE)/aprs/ax25.c $(CORE)/aprs/hdlc.c $(CORE)/aprs/afsk.c
adcPcmTest: $(ADCPCM) $(ROOT)/drivers/audio/adc_pcm/adc_pcm.h $(CORE)/aprs/afsk.h
	$(CC) $(CFLAGS) -Wshadow -o $@ $(ADCPCM) -lm
# The sample tap's codes (drivers/audio/sample_tap): the same levels as the boards' own formulas before it was shared
# The receive tap's lending and the transmit line's air side and PA timing (drivers/audio/sample_tap/tap_lend.c,
# drivers/audio/line_tap)
TESTS   += lineTapTest
lineTapTest: lineTapTest.c $(ROOT)/drivers/audio/sample_tap/tap_lend.c $(ROOT)/drivers/audio/sample_tap/tap_lend.h \
	     $(ROOT)/drivers/audio/line_tap/line_tap.c $(ROOT)/drivers/audio/line_tap/line_tap.h stubs/mcu_io/mcu_io.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Istubs/mcu_io -DCONFIG_AIR=1 -DCONFIG_APRS=1 -DCONFIG_DTMF=1 -DCONFIG_FM_TX_TONES=1 \
	      -DCONFIG_NET_USRP=1 -Wshadow -o $@ lineTapTest.c
TESTS   += sampleTapTest
sampleTapTest: sampleTapTest.c $(ROOT)/drivers/audio/sample_tap/sample_tap.h $(ROOT)/drivers/audio/tone_synth/tone_synth.h $(ROOT)/drivers/audio/adc_pcm/adc_pcm.h
	$(CC) $(CFLAGS) -Wshadow -o $@ sampleTapTest.c
# FM transmit's tones through a line input (drivers/audio/line_tones)
TESTS   += lineTonesTest
lineTonesTest: lineTonesTest.c $(ROOT)/drivers/audio/line_tones/line_tones.c $(ROOT)/drivers/audio/line_tones/line_tones.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ lineTonesTest.c $(ROOT)/drivers/audio/line_tones/line_tones.c
# The ring-to-block rate converter for ADC audio on the PCM stream (drivers/audio/resample)
TESTS   += resampleTest
resampleTest: resampleTest.c $(ROOT)/drivers/audio/resample/resample.h
	$(CC) $(CFLAGS) -Wshadow -o $@ resampleTest.c -lm
# The receive tap's audio onto the 8 kHz stream for a host session (drivers/audio/tap_stream)
TESTS   += tapStreamTest
tapStreamTest: tapStreamTest.c $(ROOT)/drivers/audio/tap_stream/tap_stream_dsp.c $(ROOT)/drivers/audio/tap_stream/tap_stream_dsp.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ tapStreamTest.c $(ROOT)/drivers/audio/tap_stream/tap_stream_dsp.c -lm
# The mic gain and peak limiter before a vocoder's encoder (core/dsp/miclimit.h): DMR's
TESTS   += miclimitTest
miclimitTest: miclimitTest.c $(CORE)/dsp/miclimit.h
	$(CC) $(CFLAGS) -Wshadow -o $@ miclimitTest.c -lm

# The battery average and charge estimate the radios share (drivers/power/battery)
TESTS   += batteryTest
TESTS   += imageStampTest imageStampTestKept
imageStampTest: imageStampTest.c $(CORE)/app/image_stamp.c $(CORE)/app/image_stamp.h $(ROOT)/hal/board.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ imageStampTest.c $(CORE)/app/image_stamp.c
imageStampTestKept: imageStampTest.c $(CORE)/app/image_stamp.c $(CORE)/app/image_stamp.h $(ROOT)/hal/board.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DKEPT -o $@ imageStampTest.c $(CORE)/app/image_stamp.c
batteryTest: batteryTest.c $(ROOT)/drivers/power/battery/battery.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ batteryTest.c
# The over-temperature monitor's decisions (core/radio/thermal.c): levels, the 3 s hold, hysteresis, the start-up halt
TESTS   += thermalTest
thermalTest: thermalTest.c $(CORE)/radio/thermal.c $(CORE)/radio/thermal.h
	$(CC) $(CFLAGS) -I$(CORE) -Wshadow -o $@ thermalTest.c $(CORE)/radio/thermal.c
# The band check of hal/board.h, which the core and the radios share
TESTS   += boardBandTest
boardBandTest: boardBandTest.c $(ROOT)/hal/board.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ boardBandTest.c

run: run-core
run: run-m17-lend
.PHONY: run-m17-lend
run-m17-lend: m17LendTestDecoder4504 m17LendTestEncoder5392 m17LendTestStatic
	./m17LendTestDecoder4504
	./m17LendTestEncoder5392
	./m17LendTestStatic

run-core: radioCoreTest radioTaskTest radioTaskTestModes radioCoreTestNoVfoDmr radioCoreTestModemVoice radioCoreTestNoAm radioCoreTestP25 radioCoreTestP25NoCodec radioCoreTestP25T radioCoreTestP25T2 radioCoreTestP25T2Lend radioCoreTestNxdn radioCoreTestNxdnModemVoice radioCoreTestP25Nxdn radioCoreTestAprs radioCoreTestAprsDmr radioFeaturesTest radioFeaturesTestNoDual roamTest radioListenBandsTest inputTest switchFollowTest aprsRadioTest quadratureTest serialmicTest anytoneMicTest btAtTest miclevelTest resampleTest tapStreamTest radioCoreTestAir radioCoreTestAirModemVoice \
          adcPcmTest sampleTapTest lineTapTest lineTonesTest rx2LinkTest rx2DmrTest dlMemTest keyassignTest volumePotTest volumePotTestTuned powerSwitchTest powerOffTest powerOffTestButton startUpTest boardBandTest batteryTest afskTonegenTest imageStampTest imageStampTestKept bt01Test btDevTest radioCoreTestYsfAprs radioCoreTestM17 m17MessageRadioTest m17MessageDebugTest m17MessageDebugTestNoPacket m17ViewTest thermalTest
	./aprsRadioTest
	./afskTonegenTest
	./radioCoreTest
	./radioTaskTest
	./radioTaskTestModes
	./radioCoreTestModemVoice
	./radioCoreTestNoAm
	./radioCoreTestP25
	./radioCoreTestP25NoCodec
	./radioCoreTestNxdn
	./radioCoreTestNxdnModemVoice
	./radioCoreTestP25Nxdn
	./radioCoreTestAir
	./radioCoreTestAirModemVoice
	./radioCoreTestYsfAprs
	./radioCoreTestM17
	./m17MessageRadioTest
	./m17MessageDebugTest
	./m17MessageDebugTestNoPacket
	./m17ViewTest
	./radioCoreTestP25T
	./radioCoreTestP25T2
	./radioCoreTestP25T2Lend
	./radioCoreTestAprs
	./radioCoreTestAprsDmr
	./radioFeaturesTest
	./radioFeaturesTestNoDual
	./roamTest
	./radioListenBandsTest
	./inputTest
	./switchFollowTest
	./quadratureTest
	./serialmicTest
	./anytoneMicTest
	./btAtTest
	./btDevTest
	./bt01Test
	./miclevelTest
	./adcPcmTest
	./sampleTapTest
	./lineTapTest
	./lineTonesTest
	./resampleTest
	./tapStreamTest
	./rx2LinkTest
	./rx2DmrTest
	./dlMemTest
	./keyassignTest
	./volumePotTest
	./volumePotTestTuned
	./powerSwitchTest
	./powerOffTest
	./powerOffTestButton
	./startUpTest
	./boardBandTest
	./batteryTest
	./thermalTest
	./imageStampTest
	./imageStampTestKept
.PHONY: run-core

# The read-only codeplug (open-firmware layout and built-in channels), on fake flash images
FLASH_HAL := -I$(ROOT)/hal -Wshadow
TESTS   += codeplugTest

codeplugTest: codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug.h $(CORE)/codeplug/dmr_iddb.c $(CORE)/codeplug/dmr_iddb.h $(CORE)/storage/storage.c
	$(CC) $(CFLAGS) $(FLASH_HAL) -o $@ codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c -lm

# The text editor's Back: one character per press, a Chinese name by its three UTF-8 bytes (core/ui/text_edit.h)
TESTS += textEditTest
textEditTest: textEditTest.c $(CORE)/ui/text_edit.h
	$(CC) $(CFLAGS) -o $@ textEditTest.c

run: run-text
run-text: textEditTest
	./textEditTest
.PHONY: run-text

# The same without format C (CONFIG_IDDB_COMPACT=0): a format C database is no database (iddb-compact.md 3.1)
TESTS   += codeplugNoCompactTest

codeplugNoCompactTest: codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug.h $(CORE)/codeplug/dmr_iddb.c $(CORE)/codeplug/dmr_iddb.h $(CORE)/storage/storage.c
	$(CC) $(CFLAGS) $(FLASH_HAL) -DCONFIG_IDDB_COMPACT=0 -o $@ codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c -lm

# The power byte on 2-, 3- and 9-level radios
TESTS   += codeplugPower2Test codeplugPower3Test codeplugPower7Test codeplugPower8Test codeplugPower9Test

codeplugPower%Test: codeplugPowerTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug.h $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c
	$(CC) $(CFLAGS) $(FLASH_HAL) -DPOWER_COUNT=$* -o $@ codeplugPowerTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c

# The calibration curve every board's reader shares
TESTS   += calCurveTest sqlRssiTest

calCurveTest: calCurveTest.c $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -Wshadow -o $@ calCurveTest.c
sqlRssiTest: sqlRssiTest.c $(CORE)/radio/sql_rssi.c $(CORE)/radio/sql_rssi.h $(CORE)/radio/radio_sm.h
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/hal -o $@ sqlRssiTest.c $(CORE)/radio/sql_rssi.c

run: run-flash
run-flash: codeplugTest codeplugNoCompactTest calCurveTest sqlRssiTest codeplugPower2Test codeplugPower3Test codeplugPower7Test codeplugPower8Test codeplugPower9Test
	./codeplugPower2Test
	./codeplugPower3Test
	./codeplugPower7Test
	./codeplugPower8Test
	./codeplugPower9Test
	./codeplugTest
	./codeplugNoCompactTest
	./calCurveTest
	./sqlRssiTest
.PHONY: run-flash

# The AT1846S driver: frequency word, register cache and write sequences, on a fake bus
TESTS   += at1846sTest subaudioTest

SUBAUDIO := $(ROOT)/drivers/rf/subaudio/subaudio.c
# The RF chips' register bus (drivers/rf/rfbus): every RF chip driver test links it
RFBUS    := $(ROOT)/drivers/rf/rfbus/rfbus.c

at1846sTest: at1846sTest.c $(ROOT)/drivers/rf/at1846s/at1846s.c $(ROOT)/drivers/rf/at1846s/at1846s.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ at1846sTest.c $(ROOT)/drivers/rf/at1846s/at1846s.c $(SUBAUDIO)

# The sub-audio math the RF drivers share: the DCS Golay word
subaudioTest: subaudioTest.c $(SUBAUDIO) $(ROOT)/drivers/rf/subaudio/subaudio.h
	$(CC) $(CFLAGS) -Wshadow -o $@ subaudioTest.c $(SUBAUDIO)

# The QA4818-class transceiver: pure helpers and register sequences on a fake bus
TESTS   += qa4818Test

qa4818Test: qa4818Test.c $(ROOT)/drivers/rf/qa4818/qa4818.c $(ROOT)/drivers/rf/qa4818/qa4818.h \
            $(ROOT)/drivers/rf/superhet/superhet.h $(RFBUS) $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ qa4818Test.c $(ROOT)/drivers/rf/qa4818/qa4818.c $(RFBUS) $(SUBAUDIO)

# The WX4818N-class transceiver: the bus's two address formats, the probe beside the QA4818N's, pure helpers and
# register sequences on a fake bus
TESTS   += wx4818nTest rssiCalTest
rssiCalTest: rssiCalTest.c $(ROOT)/drivers/rf/rssi_cal/rssi_cal.c $(ROOT)/drivers/rf/rssi_cal/rssi_cal.h
	$(CC) $(CFLAGS) -Wshadow -o $@ rssiCalTest.c $(ROOT)/drivers/rf/rssi_cal/rssi_cal.c

wx4818nTest: wx4818nTest.c $(ROOT)/drivers/rf/wx4818n/wx4818n.c $(ROOT)/drivers/rf/wx4818n/wx4818n.h \
             $(ROOT)/drivers/rf/superhet/superhet.h \
             $(ROOT)/drivers/rf/qa4818/qa4818.c $(RFBUS) $(ROOT)/drivers/rf/rfbus/rfbus.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ wx4818nTest.c $(ROOT)/drivers/rf/wx4818n/wx4818n.c $(ROOT)/drivers/rf/qa4818/qa4818.c \
		$(RFBUS) $(SUBAUDIO)

run: run-rf
run-rf: at1846sTest subaudioTest qa4818Test wx4818nTest rssiCalTest
	./at1846sTest
	./subaudioTest
	./qa4818Test
	./wx4818nTest
	./rssiCalTest
.PHONY: run-rf

# The SKY72310 synthesizer's divider words against the data sheet and a register model, the HR_C5000 variant of the
# HR_C6000 driver, and the GPS NMEA line framing and receive ring the GPS drivers share
TESTS   += sky72310Test hrc5000Test nmeaLineTest gpsRxTest

sky72310Test: sky72310Test.c $(ROOT)/drivers/rf/sky72310/sky72310.c $(ROOT)/drivers/rf/sky72310/sky72310.h
	$(CC) $(CFLAGS) -Wshadow -o $@ sky72310Test.c $(ROOT)/drivers/rf/sky72310/sky72310.c

# The HR_C5000 driver with the shared code only: the HR_C6000 driver is not linked
HRC5K := $(ROOT)/drivers/modem/hrc5000/hrc5000.c $(ROOT)/drivers/modem/hrc_common/hrc.c $(ROOT)/drivers/modem/hrc_common/hrc6000_dmr.c \
         $(ROOT)/core/dmr/ambe/ambeFec.c $(ROOT)/core/dmr/fec/dmrFec.c $(ROOT)/core/dmr/fec/dmrSoftComb.c $(ROOT)/core/dmr/call/dmr_lc.c
hrc5000Test: hrc5000Test.c $(HRC5K) $(wildcard $(ROOT)/drivers/modem/hrc5000/*.h $(ROOT)/drivers/modem/hrc_common/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ hrc5000Test.c $(HRC5K) $(CRC16)

# The SCT baseband driver (drivers/modem/sct): packets, both chips' boot and voice set-up, the DMR engine on a fake chip
TESTS   += sctTest
SCT := $(ROOT)/drivers/modem/sct/sct_pkt.c $(ROOT)/drivers/modem/sct/sct_host.c $(ROOT)/drivers/modem/sct/sct_dmr.c \
	$(ROOT)/drivers/modem/sct/sct_spi.c $(ROOT)/drivers/modem/sct/sct_health.c $(ROOT)/drivers/modem/sct/sct_tap.c \
	$(ROOT)/drivers/modem/sct/sct_ring.c $(ROOT)/drivers/modem/sct/sct_air.c \
	$(ROOT)/drivers/modem/sct/sct_link.c $(ROOT)/drivers/modem/sct/sct_ident.c \
	$(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c
sctTest: sctTest.c $(SCT) $(wildcard $(ROOT)/drivers/modem/sct/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DSCT_LINK_READERS=1 -o $@ sctTest.c $(SCT) -lm $(CRC16)

# The SCT3288 NXDN image driver on a fake chip: bring-up, reports, the paced transmit
TESTS   += sctNxdnTest
sctNxdnTest: sctNxdnTest.c $(ROOT)/drivers/modem/sct/sct_nxdn.c $(ROOT)/drivers/modem/sct/sct_pkt.c $(wildcard $(ROOT)/drivers/modem/sct/*.h) $(ROOT)/hal/hal_nxdn_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_NXDN=1 -o $@ sctNxdnTest.c $(ROOT)/drivers/modem/sct/sct_nxdn.c $(ROOT)/drivers/modem/sct/sct_pkt.c

nmeaLineTest: nmeaLineTest.c $(ROOT)/drivers/gps/nmea_line/nmea_line.c $(ROOT)/drivers/gps/nmea_line/nmea_line.h
	$(CC) $(CFLAGS) -Wshadow -o $@ nmeaLineTest.c $(ROOT)/drivers/gps/nmea_line/nmea_line.c

gpsRxTest: gpsRxTest.c $(ROOT)/drivers/gps/gps_rx/gps_rx.c $(ROOT)/drivers/gps/gps_rx/gps_rx.h \
           $(ROOT)/drivers/gps/nmea_line/nmea_line.c $(ROOT)/drivers/gps/nmea_line/nmea_line.h
	$(CC) $(CFLAGS) -Wshadow -o $@ gpsRxTest.c $(ROOT)/drivers/gps/gps_rx/gps_rx.c \
		$(ROOT)/drivers/gps/nmea_line/nmea_line.c

# The GPS rate hunt (drivers/gps/gps_rx/gps_baud.c) with canned NMEA
TESTS   += gpsBaudTest
gpsBaudTest: gpsBaudTest.c $(ROOT)/drivers/gps/gps_rx/gps_baud.c $(ROOT)/drivers/gps/gps_rx/gps_baud.h \
             $(ROOT)/drivers/gps/gps_rx/gps_rx.c $(ROOT)/drivers/gps/gps_rx/gps_rx.h $(ROOT)/drivers/gps/nmea_line/nmea_line.c
	$(CC) $(CFLAGS) -Wshadow -o $@ gpsBaudTest.c $(ROOT)/drivers/gps/gps_rx/gps_baud.c \
		$(ROOT)/drivers/gps/gps_rx/gps_rx.c $(ROOT)/drivers/gps/nmea_line/nmea_line.c

# A GPS module's set-up sentences (drivers/gps/gps_rx/gps_setup.c): the module by its sentence, the framing
TESTS   += gpsSetupTest
gpsSetupTest: gpsSetupTest.c $(ROOT)/drivers/gps/gps_rx/gps_setup.c $(ROOT)/drivers/gps/gps_rx/gps_setup.h \
              $(ROOT)/drivers/gps/nmea_line/nmea_line.c
	$(CC) $(CFLAGS) -Wshadow -o $@ gpsSetupTest.c $(ROOT)/drivers/gps/gps_rx/gps_setup.c \
		$(ROOT)/drivers/gps/nmea_line/nmea_line.c

# When a GPS module is powered: the start-up probe, then Settings > Location > GPS (drivers/gps/gps_rx/gps_power.c)
TESTS   += gpsPowerTest
gpsPowerTest: gpsPowerTest.c $(ROOT)/drivers/gps/gps_rx/gps_power.c $(ROOT)/drivers/gps/gps_rx/gps_power.h
	$(CC) $(CFLAGS) -Wshadow -o $@ gpsPowerTest.c $(ROOT)/drivers/gps/gps_rx/gps_power.c

# The STM32 codec descriptor (platform/cortexm/codec_desc.h): its checks, and codec sectors 10 and 11 as
# tools/codec_extract.py merges them (docs/spec/codec-placement.md)
TESTS   += codecDescTest

codecDescTest: codecDescTest.c $(ROOT)/platform/cortexm/codec_desc.h
	$(CC) $(CFLAGS) -Wshadow -o $@ codecDescTest.c

# The two-level analog keypad (drivers/input/adckeys) a hand microphone may use
TESTS   += adckeysTest

adckeysTest: adckeysTest.c $(ROOT)/drivers/input/adckeys/adckeys.c $(ROOT)/drivers/input/adckeys/adckeys.h
	$(CC) $(CFLAGS) -Wshadow -o $@ adckeysTest.c $(ROOT)/drivers/input/adckeys/adckeys.c

run: run-chips
run-chips: sky72310Test hrc5000Test sctTest sctNxdnTest nmeaLineTest gpsRxTest gpsBaudTest gpsSetupTest gpsPowerTest adckeysTest codecDescTest
	./sky72310Test
	./hrc5000Test
	./sctTest
	./sctNxdnTest
	./nmeaLineTest
	./gpsRxTest
	./gpsBaudTest
	./gpsSetupTest
	./gpsPowerTest
	./adckeysTest
	python3 -I $(ROOT)/tools/codec_extract.py --test-desc codec_desc_test.bin --board dm1701
	python3 -I $(ROOT)/tools/codec_extract.py --test-desc codec_desc_md380.bin --board md380
	python3 -I $(ROOT)/tools/codec_extract.py --test-desc codec_desc_md9600.bin --board dm1701 \
		--test-profile de368437de05307d3e217f049bb5e30b1a8ec201e50b8e81aa5c506089c53532
	python3 -I $(ROOT)/tools/codec_extract.py --test-desc codec_desc_md9600own.bin --board md9600
	./codecDescTest codec_desc_test.bin codec_desc_md380.bin codec_desc_md9600.bin codec_desc_md9600own.bin
.PHONY: run-chips

# Sub-audio: the DCS Golay word, and the software CTCSS / DCS detector and tone generators for radios without a sub-audio chip
# (docs/spec/hardware-md380.md 6.4), on synthetic signals
TESTS   += subaudioDspTest
SUBAUDIO_ALL := $(wildcard $(ROOT)/drivers/rf/subaudio/*.c)

subaudioDspTest: subaudioDspTest.c $(SUBAUDIO_ALL) $(wildcard $(ROOT)/drivers/rf/subaudio/*.h) $(CORE)/radio/tones.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ subaudioDspTest.c $(SUBAUDIO_ALL) $(CORE)/radio/tones.c -lm

run: run-subaudio
run-subaudio: subaudioTest subaudioDspTest
	./subaudioTest
	./subaudioDspTest
.PHONY: run-subaudio

# The language tables and the text keys (tr_keys.h), as the firmware build makes them (tools/i18n.py)
LANG_H := out/gen/lang_tables.h
ifneq ($(filter i18n-failed,$(shell python3 $(ROOT)/tools/i18n.py --gen $(LANG_H) || echo i18n-failed)),)
$(error tools/i18n.py --gen failed (above))
endif
# The start-up task itself, its steps stand-ins, with the knob turned off in each
TESTS   += startUpTest
startUpTest: startUpTest.c $(CORE)/app/app.c $(CORE)/app/power_off.c $(CORE)/app/power_off.h $(CORE)/radio/power_switch.h $(LANG_H)
	$(CC) $(CFLAGS) -Istubs/radio_task -I$(ROOT)/hal -DCONFIG_USB=0 -DCONFIG_USB_NETWORK=0 -DCONFIG_HOSTLINK=0 -DCONFIG_HOTSPOT=0 \
		-DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_CRASH_LOG=1 -DRFOUNDRY_POWER_BUTTON=0 -Wshadow -o $@ startUpTest.c $(CORE)/app/power_off.c

# UI drawing: text helpers, changed-row flushing, Home and quick settings at each display class (out/*.ppm to look at)
UI      := $(CORE)/app/image_stamp.c $(CORE)/ui/gfx.c $(CORE)/ui/fonts.c $(CORE)/ui/fmt.c $(CORE)/ui/i18n.c $(CORE)/ui/ui_screens.c $(CORE)/ui/ui_svc_stub.c \
           $(CORE)/dmr/trunk/t3_sys.c
TESTS   += gfxTest

gfxTest: gfxTest.c $(UI) $(LANG_H) $(CORE)/support/name_utf8.h $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Iout/gen -Wshadow -DGFX_INDEXED=1 -DGFX_MAX_ROWS=240u -DCONFIG_NET_WEBCTL=1 -o $@ gfxTest.c $(UI)

# The same with a CJK catalog (CONFIG_LANG_ZH): text is UTF-8, a character of it is a 16 px glyph of the CJK face, widths
# add up in pixels, and a cut keeps whole characters (core/ui/cjk_font.h, docs/spec/ui.md 2.5)
CJK     := $(CORE)/ui/cjk_font.c $(CORE)/ui/cjk_font_data.c
TESTS   += gfxTestZh
gfxTestZh: gfxTest.c $(UI) $(CJK) $(LANG_H) $(CORE)/support/name_utf8.h $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Iout/gen -Wshadow -DGFX_INDEXED=1 -DGFX_MAX_ROWS=240u -DCONFIG_NET_WEBCTL=1 -DCONFIG_LANG_ZH=1 -o $@ gfxTest.c $(UI) $(CJK)

# The frame buffer's last bytes with a GFX_FB_BYTES that is not a multiple of 4 (the DM-32UV's, sized from its insets):
# a safe area of exactly that size, drawn to its bottom right corner. Always under AddressSanitizer, which is what sees
# a write past the buffer: without it the bytes land in the next variable and nothing fails
TESTS   += gfxFbEdgeTest
gfxFbEdgeTest: gfxFbEdgeTest.c $(CORE)/ui/gfx.c $(CORE)/ui/fonts.c $(CORE)/support/name_utf8.h $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -fsanitize=address -fno-omit-frame-pointer -I$(ROOT)/hal -Wshadow -DGFX_INDEXED=1 -DGFX_FB_BYTES=34410u \
	      -DGFX_MAX_ROWS=320u -o $@ gfxFbEdgeTest.c $(CORE)/ui/gfx.c $(CORE)/ui/fonts.c

# The language lookup and the fonts' Latin-1 glyphs, with Spanish, without, and with Spanish the default (core/ui/i18n.c,
# docs/spec/ui.md 2.5)
TESTS   += i18nTest i18nTestNoLang i18nTestDefault
I18N    := $(CORE)/ui/i18n.c $(CORE)/ui/fonts.c
i18nTest: i18nTest.c $(I18N) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -Iout/gen -Wshadow -DCONFIG_FONT_XL=1 -DFONT_BOTH -o $@ i18nTest.c $(I18N)
i18nTestNoLang: i18nTest.c $(I18N) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -Iout/gen -Wshadow -DCONFIG_FONT_XL=1 -DFONT_BOTH -DCONFIG_LANG_ES=0 -o $@ i18nTest.c $(I18N)
i18nTestDefault: i18nTest.c $(I18N) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -Iout/gen -Wshadow -DCONFIG_FONT_XL=1 -DFONT_BOTH -DCONFIG_LANG_DEFAULT_ES=1 -o $@ i18nTest.c $(I18N)

# The UI host simulator (tests/host/sim/ui_sim.c): the whole of core/ui against a simulated radio, codeplug and
# board at any display geometry and key map. uiFlowTest runs the task flows of docs/ux/task-flows.md against their
# press budgets, crawls every screen (BACK leaves it, long BACK reaches Home, the status strip is drawn) and checks
# the long-press rules; uiSim renders screens to PNG (make ui-gallery: docs/ux/screens/, contact sheets in
# docs/ux/screens/sheets/). Built without the __attribute__ override above so the weak service stubs
# (ui_svc_stub.c) give way to the simulator's.
UIAPP   := $(UI) $(CORE)/ui/ui_app.c $(CORE)/ui/ui_menus.c $(CORE)/ui/ui_rooms.c $(CORE)/ui/ui_find.c $(CORE)/ui/ui_aprs.c $(CORE)/ui/ui_position.c $(CORE)/ui/ui_gps.c $(CORE)/ui/ui_satellite.c $(CORE)/ui/ui_dual.c $(CORE)/ui/ui_bt.c $(CORE)/bt/bt_kind.c $(CORE)/radio/tones.c \
           $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/zone_edit.c $(CORE)/codeplug/zone_shift.c $(CORE)/radio/radio_am.c \
           $(CORE)/radio/radio_bcast.c $(CORE)/support/sha256.c $(CORE)/support/image_hash.c \
           $(CORE)/support/support_info.c $(CORE)/m17/m17_contact.c sim/ui_sim.c sim/ui_png.c
# The About page's data header, as the firmware build makes it (tools/gen_about.py; the STM32F4 list stands in)
ABOUT_H := out/gen/rfoundry_about.h
$(shell python3 $(ROOT)/tools/gen_about.py $(ROOT)/AUTHORS $(ROOT)/platform/stm32f4/THIRD_PARTY $(ABOUT_H) >/dev/null)
UIFLAGS := -std=gnu99 -Wall -Wextra -Wno-unused-parameter -Wshadow -g $(COVFLAGS) $(SANFLAGS) -I$(CORE) -I$(ROOT)/hal -I. -Iout/gen \
           '-DGFX_FB_BYTES=(320u*320u*2u)' -DGFX_MAX_ROWS=320 -DCONFIG_FONT_XL=1 -DFONT_BOTH -DGFX_INDEXED=1 -DGFX_FIT_TRACE \
           -DCONFIG_BT=1 -DCONFIG_FOTA=1
UIDEPS  := $(UIAPP) $(ABOUT_H) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc sim/ui_sim.h)
TESTS   += uiFlowTest uiFlowTestNoColor uiSim
TESTS   += uiFlowTestSatellite uiSimLangs

uiFlowTest: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_NXDN=1 -DCONFIG_YSF=1 -DCONFIG_M17=1 -DCONFIG_M17_VOICE=1 -DCONFIG_BENCH_DIAG=1 \
		-o $@ uiFlowTest.c $(UIAPP) -lz

# The same flows built as a radio with only a monochrome screen builds them (CONFIG_UI_COLOR=n): no color rows;
# without a translation (CONFIG_LANG_ES=n): the Language screen dims Spanish; and with the backlight tests
# (CONFIG_BACKLIGHT_TEST=y): their screen and the Advanced rows below it; and
# without privacy (CONFIG_DMR_PRIVACY=n): Settings > Privacy dimmed; and without air band receive
# (CONFIG_AM_RX=n): no 8.33 kHz VFO step. Without GPS (CONFIG_GPS=n), keep host and fixed positions.
# uiFlowTest has P25, NXDN and YSF (CONFIG_P25, CONFIG_NXDN, CONFIG_YSF) and this one not: their home screen flows run
# in the first
uiFlowTestNoColor: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_UI_COLOR=0 -DCONFIG_LANG_ES=0 -DCONFIG_BACKLIGHT_TEST=1 -DCONFIG_DMR_PRIVACY=0 \
		-DCONFIG_AM_RX=0 -DCONFIG_GPS=0 -o $@ \
		uiFlowTest.c $(UIAPP) -lz

# With the Computer link over Bluetooth too: its pairing question has a row more
uiFlowTestSatellite: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_SATELLITE_TLE=1 -DCONFIG_HOSTLINK=1 -DCONFIG_BT_HOSTLINK=1 -o $@ uiFlowTest.c $(UIAPP) -lz

# UI_LANG=<code> also builds that language in (CONFIG_LANG_<CODE>=1), so a gallery can render in a language that is
# off by default: make -B uiSim UI_LANG=fr (docs/dev/translating.md). The CJK face compiles to nothing without Chinese
UI_LANG_FLAG := $(if $(UI_LANG),-DCONFIG_LANG_$(shell echo '$(UI_LANG)' | tr a-z A-Z)=1)
uiSim: uiSim.c $(UIDEPS) $(CJK)
	$(CC) $(UIFLAGS) $(UI_LANG_FLAG) -DCONFIG_SATELLITE_TLE=1 -DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_M17=1 -DCONFIG_M17_VOICE=1 -o $@ uiSim.c $(UIAPP) $(CJK) -lz

# With every Latin language, for the questions that no language may have cut (uiSim --asks)
uiSimLangs: uiSim.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_LANG_ES=1 -DCONFIG_LANG_IT=1 -DCONFIG_LANG_FR=1 -DCONFIG_LANG_PT=1 -o $@ uiSim.c $(UIAPP) -lz

# The beep reel (tools/beep_reel.py). BEEP_DIR picks the beep.c and beep.h to build with, so CI can build the base
# commit's beeps for a before and after comparison. We copy that beep.h into out/beep/radio/ and put out/beep first on
# the include path, so beep.c and beepReel.c both use it instead of core/radio/beep.h, and beep_names.awk makes the
# list of beep names from it. The beep_dir file holds the last BEEP_DIR built and only changes when BEEP_DIR does, so
# switching to another directory forces a rebuild.
BEEP_DIR ?= $(CORE)/radio
BEEPINC := out/beep
TESTS   += beepReel

$(BEEPINC)/beep_dir: FORCE
	@mkdir -p $(BEEPINC)
	@echo '$(BEEP_DIR)' | cmp -s - $@ || echo '$(BEEP_DIR)' > $@
FORCE:
.PHONY: FORCE

beepReel: beepReel.c beep_names.awk $(UIDEPS) $(BEEP_DIR)/beep.c $(BEEP_DIR)/beep.h $(BEEPINC)/beep_dir
	mkdir -p $(BEEPINC)/radio
	cp $(BEEP_DIR)/beep.h $(BEEPINC)/radio/beep.h
	awk -f beep_names.awk $(BEEP_DIR)/beep.h > $(BEEPINC)/beep_names.h
	$(CC) -I$(BEEPINC) $(UIFLAGS) -o $@ beepReel.c $(UIAPP) $(BEEP_DIR)/beep.c -lz

# The highlight colors the gallery shows its color pages in: the list in .github/workflows/ui-gallery.yml, so the
# committed gallery and a pull request's before / after pictures show the same colors
UI_GALLERY_COLORS ?= $(shell sed -n 's/^ *UI_GALLERY_COLORS: *"\([^"]*\)".*/\1/p' $(ROOT)/.github/workflows/ui-gallery.yml)

ui-gallery: uiSim
	rm -rf $(ROOT)/docs/ux/screens/*/
	UI_GALLERY_COLORS="$(UI_GALLERY_COLORS)" ./uiSim --gallery $(ROOT)/docs/ux/screens

# Contact sheets only (every screen of a display class on one page, to audit layouts), outside docs/: GEOM=128x64
ui-sheets: uiSim
	UI_GALLERY_COLORS="$(UI_GALLERY_COLORS)" ./uiSim --sheets out/sheets $(GEOM)

run: run-ui
run-ui: gfxTest gfxTestZh gfxFbEdgeTest i18nTest i18nTestNoLang i18nTestDefault uiFlowTest uiFlowTestNoColor uiFlowTestSatellite uiSim uiSimLangs beepReel
	./gfxTest
	./gfxTestZh
	./gfxFbEdgeTest
	./i18nTest
	./i18nTestNoLang
	./i18nTestDefault
	./uiFlowTest
	./uiFlowTestNoColor
	./uiFlowTestSatellite
	./uiSim --layout
	./uiSimLangs --asks
	./beepReel --out out/beep-reel --no-frames > /dev/null	# checks every beep has a scene and the scenes still run
.PHONY: run-ui ui-gallery ui-sheets

# AMBE+2 3600x2450 air frame FEC and interleaving (core/dmr/ambe), with vectors from the stock DM-1701 codec's FEC
# and the DMR voice glue between the call stack, the FEC, the vocoder and the audio driver (fakes)
TESTS   += ambeFecTest ambeVoiceTest ambeVoiceCaptureTest ambeVoiceNoneTest ambeVoiceNoneNoPmTest

ambeFecTest: ambeFecTest.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/dmr/ambe/ambeFec.h
	$(CC) $(CFLAGS) -Wshadow -o $@ ambeFecTest.c $(CORE)/dmr/ambe/ambeFec.c

ambeVoiceTest: ambeVoiceTest.c $(CORE)/dsp/hpf1.h $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dmr/ambe/ambeFec.c \
	       $(ROOT)/drivers/vocoder/ambe2_flags.h $(ROOT)/hal/hal_vocoder.h $(CORE)/dsp/miclimit.h voiceLevel.h \
	       $(VOICE)/test_transmission.pcm
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DVOICE_PCM=\"$(VOICE)/test_transmission.pcm\" -o $@ ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c $(CORE)/dmr/ambe/ambeFec.c -lm
# The same with the voice capture built (CONFIG_VOICE_CAPTURE)
ambeVoiceCaptureTest: ambeVoiceTest.c $(CORE)/dsp/hpf1.h $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dmr/ambe/ambeFec.c \
	       $(ROOT)/drivers/vocoder/ambe2_flags.h $(ROOT)/hal/hal_vocoder.h $(CORE)/dsp/miclimit.h voiceLevel.h \
	       $(VOICE)/test_transmission.pcm
	$(CC) $(CFLAGS) -DCONFIG_VOICE_CAPTURE=1 -I$(ROOT)/hal -Wshadow -DVOICE_PCM=\"$(VOICE)/test_transmission.pcm\" -o $@ ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c \
	      $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c $(CORE)/dmr/ambe/ambeFec.c -lm
# The same interface on a board whose modem plays the voice
ambeVoiceNoneTest: ambeVoiceNoneTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dmr/ambe/ambeFec.c $(ROOT)/hal/hal_traits.h
	$(CC) $(CFLAGS) -DRFOUNDRY_MCU_VOICE=0 -DCONFIG_VOICE_CAPTURE=1 -DCONFIG_NET_USRP=1 -DCONFIG_SIG_TONES=1 -I$(ROOT)/hal -Wshadow -o $@ ambeVoiceNoneTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeFec.c
# and on one without the packet modem, which has no voice frames to count
ambeVoiceNoneNoPmTest: ambeVoiceNoneTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeVoice.h $(ROOT)/hal/hal_traits.h
	$(CC) $(CFLAGS) -DRFOUNDRY_MCU_VOICE=0 -DRFOUNDRY_PACKET_MODEM=0 -DCONFIG_VOICE_CAPTURE=1 -DCONFIG_NET_USRP=1 -DCONFIG_SIG_TONES=1 -I$(ROOT)/hal -Wshadow -o $@ ambeVoiceNoneTest.c $(CORE)/dmr/ambe/ambeVoice.c

# DMR AES-256 voice decryption (core/dmr/dmrAes.c): FIPS-197, the MI words, a captured test call, the hook
TESTS   += dmrAesTest
dmrAesTest: dmrAesTest.c $(CORE)/dmr/dmrAes.c $(CORE)/dmr/dmrAes.h $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ dmrAesTest.c $(CORE)/dmr/dmrAes.c $(CORE)/dmr/dmrPrivacy.c \
		$(CORE)/dmr/ambe/ambeFec.c
run: run-aes
run-aes: dmrAesTest
	./dmrAesTest

# The mic gain setting (core/radio/mic_gain.c): to the board's hook or to DMR's and P25's sample scaling, never both
TESTS   += micGainTest
micGainTest: micGainTest.c $(CORE)/radio/mic_gain.c $(CORE)/radio/mic_gain.h $(ROOT)/hal/hal_radio.h \
             $(CORE)/dsp/miclimit.h $(CORE)/imbe/imbeVoice.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_IMBE=1 -o $@ micGainTest.c $(CORE)/radio/mic_gain.c

# The debug link's Tier III view sections (core/debuglink/debuglink_t3.c): each fits a reply at its widest
TESTS   += t3ViewTest
t3ViewTest: t3ViewTest.c $(CORE)/debuglink/debuglink_t3.c $(CORE)/debuglink/dl_fmt.c $(wildcard $(CORE)/debuglink/*.h) \
	    $(CORE)/radio/radio.h $(CORE)/radio/radio_trunk.h $(CORE)/ui/ui_svc_trunk.c $(CORE)/ui/ui_svc.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ t3ViewTest.c $(CORE)/debuglink/debuglink_t3.c $(CORE)/debuglink/dl_fmt.c \
		$(CORE)/ui/ui_svc_trunk.c

run: run-t3view
run-t3view: t3ViewTest
	./t3ViewTest
.PHONY: run-t3view

# The debug link's hardware options command (core/debuglink/debuglink_hwopt.c), with options and without
TESTS   += hwoptTest hwoptTestNone
HWOPTT  := hwoptTest.c $(CORE)/debuglink/debuglink_hwopt.c $(CORE)/debuglink/dl_fmt.c
HWOPTT_H := $(ROOT)/hal/hal_hwopt.h $(ROOT)/hal/board.h $(CORE)/debuglink/debuglink.h $(CORE)/debuglink/debuglink_proto.h
hwoptTest: $(HWOPTT) $(HWOPTT_H)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(HWOPTT)
hwoptTestNone: $(HWOPTT) $(HWOPTT_H)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DHWOPT_NONE_BOARD -o $@ $(HWOPTT)

run: run-hwopt
run-hwopt: hwoptTest hwoptTestNone
	./hwoptTest
	./hwoptTestNone
.PHONY: run-hwopt
# The support info (core/support, docs/spec/support-info.md): SHA-256, the image hash, the hardware lines and the debug
# link's SUPPORT command, English only (no catalogs linked)
TESTS   += supportInfoTest
SUPPORTT := supportInfoTest.c $(CORE)/support/sha256.c $(CORE)/support/image_hash.c $(CORE)/support/support_info.c \
            $(CORE)/debuglink/debuglink_support.c $(CORE)/debuglink/dl_fmt.c $(CORE)/ui/fmt.c
supportInfoTest: $(SUPPORTT) $(wildcard $(CORE)/support/*.h) $(ROOT)/hal/board.h $(ROOT)/hal/hal_system.h $(ROOT)/hal/hal_flash.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_LANG_ES=0 -DCONFIG_LANG_IT=0 -DCONFIG_LANG_FR=0 -DCONFIG_LANG_ZH=0 \
		-o $@ $(SUPPORTT)
run: run-support
run-support: supportInfoTest
	./supportInfoTest
.PHONY: run-support
# The reference trim setting (core/radio/ref_trim.c): clamped, rounded to 100 ppb, to the board's hook
TESTS   += refTrimTest
refTrimTest: refTrimTest.c $(CORE)/radio/ref_trim.c $(CORE)/radio/ref_trim.h $(ROOT)/hal/hal_radio.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ refTrimTest.c $(CORE)/radio/ref_trim.c

# A speaker besides the body one (core/radio/speaker_out.c): the set masked to the board's outputs, to its hook
TESTS   += speakerOutTest
speakerOutTest: speakerOutTest.c $(CORE)/radio/speaker_out.c $(CORE)/radio/speaker_out.h $(ROOT)/hal/hal_radio.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ speakerOutTest.c $(CORE)/radio/speaker_out.c

# The crash log's record, its start-up side on a fake store, the packed report (core/crash/crash.c), and the UI's side
# of it with the report (core/ui/ui_svc_crash.c), the debug link's (core/debuglink/debuglink_crash.c)
TESTS   += crashTest
CRASHT  := crashTest.c $(CORE)/crash/crash.c $(CORE)/crash/crash_trace.c $(CORE)/ui/ui_svc_crash.c $(CORE)/debuglink/debuglink_crash.c \
	   $(CORE)/debuglink/dl_crash_view.c $(CORE)/debuglink/dl_fmt.c
crashTest: $(CRASHT) $(CORE)/crash/crash.h $(ROOT)/hal/hal_crash.h $(CORE)/ui/ui_svc.h $(CORE)/debuglink/debuglink.h \
	   $(CORE)/debuglink/debuglink_proto.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(CRASHT)

# The crash capture (core/crash/crash_capture.c) on a stand-in RTOS (stubs/crash_rtos/): the transmitter off first, with
# interrupts off, on every way in, before the store and the restart (docs/spec/crash-log.md 8); the task snapshot
TESTS   += crashCaptureTest
CRASHC  := crashCaptureTest.c $(CORE)/crash/crash_capture.c $(CORE)/crash/crash.c $(CORE)/debuglink/dl_fmt.c
crashCaptureTest: $(CRASHC) $(CORE)/crash/crash.h $(ROOT)/hal/hal_crash.h $(ROOT)/hal/board.h $(wildcard stubs/crash_rtos/*.h)
	$(CC) $(CFLAGS) -Istubs/crash_rtos -I$(ROOT)/hal -DCONFIG_TASK_STACKS=1 -Wshadow -o $@ $(CRASHC)

run: run-crash
run-crash: crashTest crashCaptureTest cmYieldTest
	./crashTest
	./crashCaptureTest
	./cmYieldTest
	@if command -v python3 > /dev/null; then python3 $(ROOT)/tools/rfoundry_fault_trace.py --selftest; \
	else echo "# rfoundry_fault_trace selftest: skipped (no python3)"; fi
.PHONY: run-crash

# The Cortex-M crash log's kernel-wait check on a task's saved pc (platform/cortexm/cm_yield.h)
TESTS   += cmYieldTest
cmYieldTest: cmYieldTest.c $(ROOT)/platform/cortexm/cm_yield.h
	$(CC) $(CFLAGS) -I$(ROOT)/platform/cortexm -Wshadow -o $@ cmYieldTest.c

# The DMR PA key-up (core/radio/pa_keyup.c): the boost and hold from the cal table's drives, the constants' checks
TESTS   += paKeyupTest
paKeyupTest: paKeyupTest.c $(CORE)/radio/pa_keyup.c $(CORE)/radio/pa_keyup.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_DMR=1 -o $@ paKeyupTest.c $(CORE)/radio/pa_keyup.c

# The PA drive sweep (core/radio/pa_sweep.c): the grid's limits and what a run writes when
TESTS   += paSweepTest
paSweepTest: paSweepTest.c $(CORE)/radio/pa_sweep.c $(CORE)/radio/pa_sweep.h
	$(CC) $(CFLAGS) -Wshadow -o $@ paSweepTest.c $(CORE)/radio/pa_sweep.c

# The PA key run (core/radio/pa_keyrun.c): the request's limits and what a run writes when
TESTS   += paKeyrunTest
paKeyrunTest: paKeyrunTest.c $(CORE)/radio/pa_keyrun.c $(CORE)/radio/pa_keyrun.h
	$(CC) $(CFLAGS) -Wshadow -o $@ paKeyrunTest.c $(CORE)/radio/pa_keyrun.c

run: run-ambe
run-ambe: ambeFecTest ambeVoiceTest ambeVoiceCaptureTest ambeVoiceNoneTest ambeVoiceNoneNoPmTest sigToneTest micGainTest miclimitTest refTrimTest speakerOutTest paKeyupTest paSweepTest paKeyrunTest
	./ambeFecTest
	./ambeVoiceTest
	./ambeVoiceCaptureTest
	./ambeVoiceNoneTest
	./ambeVoiceNoneNoPmTest
	./sigToneTest
	./micGainTest
	./miclimitTest
	./refTrimTest
	./speakerOutTest
	./paKeyupTest
	./paSweepTest
	./paKeyrunTest
.PHONY: run-ambe

# The DMR voice call stack (core/dmr/call) against a simulated modem; LC coding cross-checked with dmrData.c
CALL    := dmrCallTest.c sim/dmr_sim_modem.c $(CORE)/dmr/call/dmr_call.c $(RXSEEN) $(CORE)/dmr/fec/dmrCach.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/sfr.c $(DATA) $(FRAME) \
           $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/dmrAes.c $(CORE)/dmr/ambe/ambeFec.c
TESTS   += dmrCallTest

dmrCallTest: $(CALL) $(wildcard $(CORE)/dmr/call/*.h sim/*.h) $(ROOT)/drivers/modem/sct/sct_key_listen.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DHAS_SFR -DDMR_RX_TRACE=0 -o $@ $(CALL) $(CRC16)

run: run-call
run-call: dmrCallTest
	./dmrCallTest
.PHONY: run-call

# The HR_C6000 DMR modem: register sequences, burst status decode, RX de-duplication, TX queue and slot scheduling
TESTS   += hrc6000DmrTest
HRCDMR  := $(ROOT)/drivers/modem/hrc_common
HRC6K   := $(ROOT)/drivers/modem/hrc6000

hrc6000DmrTest: hrc6000DmrTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(HRCDMR)/hrc6000_dmr.h $(HRCDMR)/hrc_voice_seq.h $(HRCDMR)/hrc.h $(HRC6K)/hrc6000.h $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ hrc6000DmrTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c \
		$(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/dmr/call/dmr_lc.c $(CRC16)

# The HR_C6000's FM TX tone generator: the 1750 Hz burst, roger beep and DTMF pairs, and what it gives back
TESTS   += hrc6000ToneTest
hrc6000ToneTest: hrc6000ToneTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(HRCDMR)/hrc.h $(HRC6K)/hrc6000.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ hrc6000ToneTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c \
		$(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/dmr/call/dmr_lc.c $(CRC16)

# The speaker path through the HR_C6000's prompt FIFO in the FM copy (#673): the sample ring and the chip's FIFO writes
TESTS   += promptFifoTest
promptFifoTest: promptFifoTest.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(HRCDMR)/hrc.h $(ROOT)/platform/cortexm/hrc/pcm_ring.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ promptFifoTest.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c

run: run-modem
run-modem: hrc6000DmrTest hrc6000ToneTest promptFifoTest
	./hrc6000DmrTest
	./hrc6000ToneTest
	./promptFifoTest
.PHONY: run-modem

# The DMR receive chain: a model of the HR_C6000's reports through the slot engine, a batching board task and the call
# stack to the voice sink (every burst on air out once, in order, nothing concealed)
TESTS   += dmrRxChainTest
RXCHAIN := dmrRxChainTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(CORE)/dmr/call/dmr_call.c $(RXSEEN) $(CORE)/dmr/fec/dmrCach.c \
           $(CORE)/dmr/sfr.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeFec.c

dmrRxChainTest: $(RXCHAIN) $(HRCDMR)/hrc6000_dmr.h $(HRCDMR)/hrc.h $(HRC6K)/hrc6000.h $(ROOT)/hal/hal_dmr_modem.h $(wildcard $(CORE)/dmr/call/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DDMR_RX_TRACE=1 -o $@ $(RXCHAIN) $(CRC16)

# DMR data end to end: chip model -> slot engine -> call stack -> data service, and its answers back out the engine
TESTS   += dmrDataChainTest
DCHAIN  := dmrDataChainTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(CORE)/dmr/call/dmr_call.c $(RXSEEN) $(CORE)/dmr/fec/dmrCach.c \
           $(CORE)/dmr/sfr.c \
           $(CORE)/dmr/call/dmr_lc.c $(DATA) $(FRAME) $(CORE)/dmr/dmrDataService.c $(CORE)/dmr/dmrLrrp.c \
           $(CORE)/dmr/dmr_emergency.c $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/dmrAirQueue.c $(CORE)/dmr/ambe/ambeFec.c

dmrDataChainTest: $(DCHAIN) $(HRCDMR)/hrc6000_dmr.h $(ROOT)/hal/hal_dmr_modem.h $(wildcard $(CORE)/dmr/call/*.h) \
                  $(CORE)/dmr/dmrDataService.h $(CORE)/dmr/dmr_data_api.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DDMR_RX_TRACE=0 -o $@ $(DCHAIN) -lm $(CRC16)

run: run-rxchain
run-rxchain: dmrRxChainTest dmrDataChainTest hrc7000RxChainTest
	./hrc7000RxChainTest
	./dmrRxChainTest
	./dmrDataChainTest
.PHONY: run-rxchain

# The MMDVM protocol and the simplex hotspot engine (core/hotspot), against a fake DMR modem and radio core, and the
# host link's rule for leaving hotspot mode (core/hostlink/hostlink_policy.c)
MMDVM   := mmdvmTest.c $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c $(CORE)/hotspot/hotspotUplink.c \
           $(CORE)/hotspot/hotspotData.c $(FRAME) $(CORE)/dmr/call/dmr_lc.c $(CORE)/hostlink/hostlink_policy.c \
           $(CORE)/radio/morse.c
TESTS   += mmdvmTest

mmdvmTest: $(MMDVM) $(wildcard $(CORE)/hotspot/*.h $(CORE)/hostlink/*.h $(CORE)/dmr/call/dmr_lc.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(MMDVM) $(CRC16)

run: run-mmdvm
run-mmdvm: mmdvmTest
	./mmdvmTest

# The hotspot's SFR mode (core/hotspot/hotspotSfr.c on core/dmr/sfrRunner.c and sfr.c) through mmdvm.c and hotspot.c,
# against the simulated modem
HSFR    := hotspotSfrTest.c $(CORE)/hotspot/hotspotSfr.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c \
           $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c \
           $(FRAME) $(CORE)/dmr/call/dmr_lc.c sim/dmr_sim_modem.c $(CORE)/dmr/ambe/ambeFec.c
TESTS   += hotspotSfrTest

hotspotSfrTest: $(HSFR) $(wildcard $(CORE)/hotspot/*.h $(CORE)/dmr/sfr*.h sim/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_SFR=1 -o $@ $(HSFR) $(CRC16)

run: run-hsfr
run-hsfr: hotspotSfrTest
	./hotspotSfrTest
.PHONY: run-mmdvm

# The split duplex extension (CONFIG_HOTSPOT_SPLIT, docs/spec/split-duplex.md): the CACH / short LC coding against
# the standard's tables, the continuous outbound, the RX half's labels, the roles through mmdvm.c and hotspot.c on the
# simulated split modem; and the standard-host suites again with the extension built in and registered (nothing a
# host that never sends 0xD6 can see changes but the version suffix)
SPLITF  := -DCONFIG_HOTSPOT_SPLIT=1
SPLIT   := $(CORE)/hotspot/hotspotSplit.c $(CORE)/dmr/bsOutbound.c $(CORE)/dmr/slotEpoch.c $(CORE)/dmr/fec/dmrCach.c
SPLITT  := splitDuplexTest.c $(SPLIT) sim/split_sim_modem.c $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c \
           $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c $(FRAME) $(CORE)/dmr/call/dmr_lc.c \
           $(CORE)/debuglink/debuglink_split.c $(CORE)/debuglink/dl_fmt.c
TESTS   += splitDuplexTest mmdvmTestSplit hotspotSfrTestSplit hrc6000BsTest hrc6000DmrTestSplit
SPLITH  := $(wildcard $(CORE)/hotspot/*.h $(CORE)/dmr/bsOutbound.h $(CORE)/dmr/slotEpoch.h $(CORE)/dmr/fec/*.h sim/*.h) \
           $(ROOT)/hal/hal_dmr_modem.h

splitDuplexTest: $(SPLITT) $(SPLITH)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow $(SPLITF) -o $@ $(SPLITT) $(CRC16)

mmdvmTestSplit: $(MMDVM) $(SPLIT) $(SPLITH)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(SPLITF) -o $@ $(MMDVM) $(SPLIT) $(CRC16)

hotspotSfrTestSplit: $(HSFR) $(SPLIT) $(SPLITH)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_SFR=1 $(SPLITF) -o $@ $(HSFR) $(SPLIT) $(CRC16)

# The simulated pair (tests/host/splitPairTest.py): one radio per splitSim process, two in lockstep virtual time with
# tools/split_duplex_host.py as the host; run when python3 is there
SPLITSIM := sim/splitSim.c $(SPLIT) sim/split_sim_modem.c $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c \
            $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c $(FRAME) $(CORE)/dmr/call/dmr_lc.c
TESTS   += splitSim
splitSim: $(SPLITSIM) $(SPLITH)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Isim -Wshadow $(SPLITF) -o $@ $(SPLITSIM) $(CRC16)

# The HR_C6000 BS outbound (drivers/modem/hrc_common/hrc6000_bs.c), and the slot engine's suite again with its hooks built in
HRCBS   := $(HRCDMR)/hrc6000_bs.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeFec.c \
           $(CORE)/dmr/call/dmr_lc.c
hrc6000BsTest: hrc6000BsTest.c $(HRCBS) $(wildcard $(HRCDMR)/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(SPLITF) -o $@ hrc6000BsTest.c $(HRCBS) $(CRC16)

hrc6000DmrTestSplit: hrc6000DmrTest.c $(HRCBS) $(wildcard $(HRCDMR)/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(SPLITF) -o $@ hrc6000DmrTest.c $(HRCBS) $(CRC16)

run: run-split
run-split: splitDuplexTest mmdvmTestSplit hotspotSfrTestSplit hrc6000BsTest hrc6000DmrTestSplit splitSim
	./splitDuplexTest
	./mmdvmTestSplit
	./hotspotSfrTestSplit
	./hrc6000BsTest
	./hrc6000DmrTestSplit
	@if command -v python3 > /dev/null; then python3 sim/splitPairTest.py ./splitSim && \
		python3 $(ROOT)/tools/bench/dmr_cach.py selftest; \
	else echo "# splitPairTest, dmr_cach selftest: skipped (no python3)"; fi
.PHONY: run-split

# The debug link's portable parts: printf subset, CRC, frame parser / dispatcher, dlog ring, packed screenshots
# (core/debuglink)
DLINK   := debuglinkTest.c $(CORE)/debuglink/dl_frame.c $(CORE)/debuglink/dl_fmt.c $(CORE)/debuglink/dlog.c \
	$(CORE)/debuglink/dl_chip.c $(CORE)/debuglink/dl_shot.c $(CORE)/cps/cps_lz4.c
TESTS   += debuglinkTest

debuglinkTest: $(DLINK) $(CORE)/support/name_utf8.h $(wildcard $(CORE)/debuglink/*.h) $(ROOT)/platform/stm32f4/mem_window.h \
		$(ROOT)/platform/hrc7000/mem_window.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DDLOG_NO_RTOS -o $@ $(DLINK)

run: run-debuglink
run-debuglink: debuglinkTest dlDmripTest
	./debuglinkTest
	./dlDmripTest
.PHONY: run-debuglink

# The debug link over the air, its pure parts: SipHash, the datagram and addressing, replay, the air policy, the
# detour's items and runner (core/debuglink/dl_dmrip.c), GET_VIEW's page (dl_fmt.c)
TESTS   += dlDmripTest
dlDmripTest: dlDmripTest.c $(CORE)/debuglink/dl_dmrip.c $(CORE)/debuglink/dl_dmrip.h $(CORE)/debuglink/dl_frame.c \
		$(CORE)/debuglink/dl_fmt.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ dlDmripTest.c $(CORE)/debuglink/dl_dmrip.c $(CORE)/debuglink/dl_frame.c \
		$(CORE)/debuglink/dl_fmt.c

# The runtime RAM-monitor loader's portable state machine (core/stubentry/stub_load.c, CONFIG_STUB_ENTRY)
TESTS   += stubEntryTest
stubEntryTest: stubEntryTest.c $(CORE)/stubentry/stub_load.c $(CORE)/stubentry/stub_load.h $(CORE)/debuglink/dl_frame.h \
		$(ROOT)/stub/stm32f4/f4stub_header.h
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/stub/stm32f4 -o $@ stubEntryTest.c $(CORE)/stubentry/stub_load.c

run: run-stubEntry
run-stubEntry: stubEntryTest
	./stubEntryTest
.PHONY: run-stubEntry

# The stub entry on the wire: golden replies through the debug link's dispatch and the stub entry's own listener
# (core/stubentry/stub_link.c, the build without the debug link), framing from core/debuglink/dl_frame.c
SLINK   := stubLinkTest.c $(CORE)/stubentry/stub_load.c $(CORE)/stubentry/stub_link.c $(CORE)/debuglink/dl_frame.c
TESTS   += stubLinkTest
stubLinkTest: $(SLINK) $(wildcard $(CORE)/stubentry/*.h) $(CORE)/debuglink/dl_frame.h
	$(CC) $(CFLAGS) -Wshadow -o $@ $(SLINK)

run: run-stubLink
run-stubLink: stubLinkTest
	./stubLinkTest
.PHONY: run-stubLink

# The debug link's tasks view section: each task's least free stack (core/debuglink/debuglink_view_tasks.c; the
# kernel's task table is faked)
TSTACK  := taskStackTest.c $(CORE)/debuglink/debuglink_view_tasks.c $(CORE)/debuglink/dl_fmt.c
TESTS   += taskStackTest
taskStackTest: $(TSTACK) $(CORE)/debuglink/debuglink.h $(CORE)/app/task_stack.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_TASK_STACKS=1 -o $@ $(TSTACK)

run: run-taskStack
run-taskStack: taskStackTest
	./taskStackTest
.PHONY: run-taskStack

# Task run-time stats and debug link formatting, with a fake RTOS and hardware clock.
TCPU    := taskCpuTest.c $(CORE)/app/task_cpu.c $(CORE)/debuglink/debuglink_view_tasks.c $(CORE)/debuglink/dl_fmt.c
TESTS   += taskCpuTest
taskCpuTest: $(TCPU) $(CORE)/app/task_cpu.h $(CORE)/app/task_stack.h $(CORE)/debuglink/debuglink.h \
             $(wildcard stubs/task_cpu/*.h)
	$(CC) $(CFLAGS) -Istubs/task_cpu -I$(ROOT)/hal -Wshadow -DCONFIG_TASK_CPU=1 -DCONFIG_TASK_STACKS=0 -o $@ $(TCPU)

run: run-taskCpu
run-taskCpu: taskCpuTest
	./taskCpuTest
.PHONY: run-taskCpu

# The RTOS heap's size (core/app/rtos_heap.h): every order of taking and freeing the blocks fits
TESTS   += rtosHeapTest
rtosHeapTest: rtosHeapTest.c $(CORE)/app/rtos_heap.h
	$(CC) $(CFLAGS) -Wshadow -o $@ rtosHeapTest.c

run: run-rtosHeap
run-rtosHeap: rtosHeapTest
	./rtosHeapTest
.PHONY: run-rtosHeap

# The temperature sensors' framework: curves, the board's sensors read (core/app/temp.c, hal_temp.h)
TEMPT   := tempTest.c $(CORE)/app/temp.c $(CORE)/radio/thermal.c
TESTS   += tempTest
tempTest: $(TEMPT) $(CORE)/app/temp.h $(ROOT)/hal/hal_temp.h $(ROOT)/platform/stm32f4/temp_math.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(TEMPT)

run: run-temp
run-temp: tempTest
	./tempTest
.PHONY: run-temp

# The hardware watchdog's portable side: the idle task's feed, the longest idle gap, the bench starve (core/app/
# watchdog.c), the debug link's watchdog section and DL_CMD_WATCHDOG (core/debuglink/debuglink_watchdog.c). The
# platform, the clock, the radio's view and the log are faked; watchdog_stub/ holds the stand-in FreeRTOS headers
WDOG    := watchdogTest.c $(CORE)/app/watchdog.c $(CORE)/debuglink/debuglink_watchdog.c $(CORE)/debuglink/dl_fmt.c
TESTS   += watchdogTest
watchdogTest: $(WDOG) $(CORE)/app/watchdog.h $(ROOT)/hal/hal_watchdog.h $(CORE)/debuglink/debuglink.h \
              $(CORE)/debuglink/debuglink_proto.h $(wildcard watchdog_stub/*.h)
	$(CC) $(CFLAGS) -Iwatchdog_stub -I$(ROOT)/hal -Wshadow -o $@ $(WDOG)

run: run-watchdog
run-watchdog: watchdogTest
	./watchdogTest
.PHONY: run-watchdog

# DL_CMD_RX2, the second receiver's SoC on the debug link (core/debuglink/debuglink_rx2.c): the board, clock, radio
# view and log are faked; watchdog_stub/ holds the stand-in FreeRTOS headers
RX2DL   := debuglinkRx2Test.c $(CORE)/debuglink/debuglink_rx2.c
TESTS   += debuglinkRx2Test
debuglinkRx2Test: $(RX2DL) $(ROOT)/hal/hal_rx2.h $(CORE)/debuglink/debuglink.h $(CORE)/debuglink/debuglink_proto.h
	$(CC) $(CFLAGS) -Iwatchdog_stub -I$(ROOT)/hal -Wshadow -o $@ $(RX2DL)

run: run-debuglinkRx2
run-debuglinkRx2: debuglinkRx2Test
	./debuglinkRx2Test
.PHONY: run-debuglinkRx2

# A second SoC's own debug link server (core/rx2/rx2_dl.c, rx2-link.md 2.3): the main SoC's reply layouts, READ_MEM's
# windows, the restart's token, the restart and crash tests only after the reply, the log ring, CHIP_REG. Board and
# clock faked
RX2SRV  := rx2DlTest.c $(CORE)/rx2/rx2_dl.c $(CORE)/debuglink/dl_fmt.c $(CORE)/debuglink/dlog.c $(CORE)/debuglink/dl_chip.c \
	   $(CORE)/debuglink/dl_crash_view.c $(CORE)/debuglink/dl_mem.c $(CORE)/debuglink/dl_mem_target.c \
	   $(CORE)/debuglink/debuglink_chipreg.c
TESTS   += rx2DlTest
rx2DlTest: $(RX2SRV) $(CORE)/rx2/rx2_dl.h $(CORE)/rx2/rx2_link.h $(CORE)/debuglink/debuglink_proto.h $(ROOT)/hal/hal_system.h
	$(CC) $(CFLAGS) -Iwatchdog_stub -I$(ROOT)/hal -Wshadow -DDLOG_NO_RTOS -DCONFIG_RX2_DL_SERVER=1 -DCONFIG_CRASH_LOG=0 \
		-o $@ $(RX2SRV)

run: run-rx2Dl
run-rx2Dl: rx2DlTest
	./rx2DlTest
.PHONY: run-rx2Dl
# DL_CMD_CHIP_REG, RF chip and SoC registers and peek and poke on the debug link (core/debuglink/debuglink_chipreg.c): the board's hooks
# and the transmit check are faked
CHIPREG := debuglinkChipRegTest.c $(CORE)/debuglink/debuglink_chipreg.c
TESTS   += debuglinkChipRegTest
debuglinkChipRegTest: $(CHIPREG) $(ROOT)/hal/board.h $(ROOT)/hal/hal_system.h $(CORE)/debuglink/debuglink.h \
		$(CORE)/debuglink/debuglink_proto.h
	$(CC) $(CFLAGS) -Iwatchdog_stub -I$(ROOT)/hal -Wshadow -DCONFIG_DEBUG_MEM=1 -o $@ $(CHIPREG)

run: run-debuglinkChipReg
run-debuglinkChipReg: debuglinkChipRegTest
	./debuglinkChipRegTest
.PHONY: run-debuglinkChipReg

# DL_CMD_DMR_DATA's IP operations (core/debuglink/debuglink_dmr_data.c): the settings' gateway ID and IP_SEND's parsing
DLDATA  := debuglinkDmrDataTest.c $(CORE)/debuglink/debuglink_dmr_data.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/debuglink/dl_fmt.c $(DATA)
TESTS   += debuglinkDmrDataTest
debuglinkDmrDataTest: $(DLDATA) $(CORE)/debuglink/debuglink.h $(CORE)/debuglink/debuglink_proto.h $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_DMR_IP_GATEWAY=1 -DCONFIG_DMR_EMERGENCY=0 -o $@ $(DLDATA) $(CRC16)

run: run-debuglinkDmrData
run-debuglinkDmrData: debuglinkDmrDataTest
	./debuglinkDmrDataTest
.PHONY: run-debuglinkDmrData

# Every host build of the stub engine maps target addresses into its own memory (stubeng_target.c)
STUBENG_HOST := -DSTUBENG_HOST -I.
# The flash stubs' shared protocol engine (stub/common/stubeng.c) with the STM32F4 target's board record check
# (stub/stm32f4/f4stub_board.c, docs/spec/stub-stm32f4.md)
F4STUB_SRC := $(ROOT)/stub/common/stubeng.c stubeng_target.c $(ROOT)/stub/stm32f4/f4stub_board.c
F4STUB_H   := $(ROOT)/stub/common/stubeng.h $(ROOT)/stub/stm32f4/f4stub.h $(ROOT)/stub/stm32f4/f4stub_header.h
F4STUB_INC := -I$(ROOT)/stub/common -I$(ROOT)/stub/stm32f4
TESTS   += f4stubTest
f4stubTest: f4stubTest.c $(F4STUB_SRC) $(F4STUB_H)
	$(CC) $(CFLAGS) $(STUBENG_HOST) -Wshadow $(F4STUB_INC) -o $@ f4stubTest.c $(F4STUB_SRC)

TESTS   += f4stubSim
f4stubSim: f4stubSim.c $(F4STUB_SRC) $(F4STUB_H)
	$(CC) $(CFLAGS) $(STUBENG_HOST) -Wshadow $(F4STUB_INC) -o $@ f4stubSim.c $(F4STUB_SRC)

run: run-f4stub
run-f4stub: f4stubTest f4stubSim
	./f4stubTest
	python3 f4stub_wire_check.py ./f4stubSim
.PHONY: run-f4stub

# The GD32F30x stub's portable parts with the same engine (stub/gd32f30x/gd32stub_board.c, docs/spec/stub-gd32f30x.md)
# The engine switches of stub/gd32f30x/Makefile (ENGINE_OPTS)
GD32STUB_OPTS := -DSTUBENG_NO_NOR -DSTUBENG_LZ4
GD32STUB_SRC := $(ROOT)/stub/common/stubeng.c $(ROOT)/core/cps/cps_lz4.c stubeng_target.c $(ROOT)/stub/gd32f30x/gd32stub_board.c \
	$(ROOT)/stub/common/stubnand.c stubnand_sim.c
GD32STUB_H   := $(ROOT)/stub/common/stubeng.h $(ROOT)/stub/common/stubnand.h stubnand_sim.h $(ROOT)/stub/gd32f30x/gd32stub.h \
	$(ROOT)/stub/gd32f30x/gd32stub_header.h $(ROOT)/stub/stm32f4/f4stub_header.h $(ROOT)/platform/gd32f30x/fmc.h
TESTS   += gd32stubTest
gd32stubTest: gd32stubTest.c $(GD32STUB_SRC) $(GD32STUB_H)
	$(CC) $(CFLAGS) $(GD32STUB_OPTS) $(STUBENG_HOST) -Wshadow -I$(ROOT)/stub/common -I$(ROOT)/stub/gd32f30x -I$(ROOT)/stub/stm32f4 -I$(ROOT)/platform/gd32f30x -o $@ gd32stubTest.c \
		$(GD32STUB_SRC)

TESTS   += gd32stubSim
gd32stubSim: gd32stubSim.c $(GD32STUB_SRC) $(GD32STUB_H)
	$(CC) $(CFLAGS) $(GD32STUB_OPTS) $(STUBENG_HOST) -Wshadow -I$(ROOT)/stub/common -I$(ROOT)/stub/gd32f30x -I$(ROOT)/platform/gd32f30x -o $@ gd32stubSim.c $(GD32STUB_SRC)

run: run-gd32stub
# The stubs' shared SPI NAND reader against a simulated chip: 2 and 4 KB pages, single and dual SPI, GigaDevice's
# cache read, the ID
TESTS   += stubnandTest
stubnandTest: stubnandTest.c stubnand_sim.c stubnand_sim.h $(ROOT)/stub/common/stubnand.c $(ROOT)/stub/common/stubnand.h
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/stub/common -o $@ stubnandTest.c stubnand_sim.c $(ROOT)/stub/common/stubnand.c

run: run-stubnand
run-stubnand: stubnandTest
	./stubnandTest
.PHONY: run-stubnand
run-gd32stub: gd32stubTest gd32stubSim
	./gd32stubTest
	python3 f4stub_wire_check.py --gd32 ./gd32stubSim
.PHONY: run-gd32stub

# The AT32F43x stub's portable parts with the same engine (stub/at32f43x/at32stub_board.c, docs/spec/stub-at32f43x.md)
# The engine switches of stub/at32f43x/Makefile (ENGINE_OPTS)
AT32STUB_OPTS := -DSTUBENG_NO_NOR -DSTUBENG_LZ4
AT32STUB_SRC := $(ROOT)/stub/common/stubeng.c $(ROOT)/core/cps/cps_lz4.c stubeng_target.c $(ROOT)/stub/at32f43x/at32stub_board.c \
	$(ROOT)/stub/common/stubnand.c stubnand_sim.c
AT32STUB_H   := $(ROOT)/stub/common/stubeng.h $(ROOT)/stub/common/stubnand.h stubnand_sim.h $(ROOT)/stub/at32f43x/at32stub.h \
	$(ROOT)/stub/at32f43x/at32stub_header.h $(ROOT)/stub/stm32f4/f4stub_header.h $(ROOT)/stub/gd32f30x/gd32stub_header.h
TESTS   += at32stubTest
at32stubTest: at32stubTest.c $(AT32STUB_SRC) $(AT32STUB_H)
	$(CC) $(CFLAGS) $(AT32STUB_OPTS) $(STUBENG_HOST) -Wshadow -I$(ROOT)/stub/common -I$(ROOT)/stub/at32f43x -I$(ROOT)/stub/stm32f4 -I$(ROOT)/stub/gd32f30x \
		-o $@ at32stubTest.c $(AT32STUB_SRC)

TESTS   += at32stubSim
at32stubSim: at32stubSim.c $(AT32STUB_SRC) $(AT32STUB_H)
	$(CC) $(CFLAGS) $(AT32STUB_OPTS) $(STUBENG_HOST) -Wshadow -I$(ROOT)/stub/common -I$(ROOT)/stub/at32f43x -o $@ at32stubSim.c $(AT32STUB_SRC)

run: run-at32stub
run-at32stub: at32stubTest at32stubSim
	./at32stubTest
	python3 f4stub_wire_check.py --at32 ./at32stubSim
.PHONY: run-at32stub

# FOTA: the BL2's swap install, rollback and record log under power cuts at every flash write
# (core/fota, docs/spec/fota.md)
FOTA     := $(CORE)/fota/fota_record.c $(CORE)/fota/fota_plan.c $(CORE)/support/sha256.c
FOTA_H   := $(wildcard $(CORE)/fota/*.h) $(ROOT)/hal/hal_fota.h
TESTS   += fotaStageTest
fotaStageTest: fotaStageTest.c $(CORE)/fota/fota_stage.c $(FOTA) $(FOTA_H)
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/hal -o $@ fotaStageTest.c $(CORE)/fota/fota_stage.c $(FOTA)

# The BL2's screen (boot/boot_gfx.c) on a fake panel: icons, text, bar, the command parser
TESTS   += bootGfxTest
bootGfxTest: bootGfxTest.c $(ROOT)/boot/boot_gfx.c $(ROOT)/boot/boot_gfx.h $(ROOT)/boot/boot_glyphs.inc $(ROOT)/boot/stage_board.h
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/hal -I$(ROOT)/boot -o $@ bootGfxTest.c
# The first stage's decisions at a start (boot/stage.c): the application, the loader, the LEDs
TESTS   += stageFlowTest
stageFlowTest: stageFlowTest.c $(ROOT)/boot/stage.c $(wildcard $(ROOT)/boot/*.h stubs/stage/*.h) $(FOTA_H) $(ROOT)/hal/hal_crash.h
	$(CC) $(CFLAGS) -Wno-address -Wno-unused-variable -DBOOT_BATTERY=0 -Istubs/stage -I$(ROOT)/hal -I$(ROOT)/boot -o $@ stageFlowTest.c
TESTS   += appNeedTest
appNeedTest: appNeedTest.c $(ROOT)/platform/cortexm/app_need.h
	$(CC) $(CFLAGS) -o $@ appNeedTest.c
# bootGfxTest on a 240 x 320 panel: the icon 4 times its size and the text 3 times
TESTS   += bootGfxLargeTest
bootGfxLargeTest: bootGfxTest.c $(ROOT)/boot/boot_gfx.c $(ROOT)/boot/boot_gfx.h $(ROOT)/boot/boot_glyphs.inc $(ROOT)/boot/stage_board.h
	$(CC) $(CFLAGS) -Wshadow -DPW=240u -DPH=320u -DICON_S=4u -DTEXT_S=3u -I$(ROOT)/hal -I$(ROOT)/boot -o $@ bootGfxTest.c

TESTS   += bootGfxNoBatteryTest
bootGfxNoBatteryTest: bootGfxTest.c $(ROOT)/boot/boot_gfx.c $(ROOT)/boot/boot_gfx.h $(ROOT)/boot/boot_glyphs.inc $(ROOT)/boot/stage_board.h
	$(CC) $(CFLAGS) -Wshadow -DBOOT_BATTERY=0 -I$(ROOT)/hal -I$(ROOT)/boot -o $@ bootGfxTest.c

# The delta applier, from patches tools/fota/fota_delta.py makes (fota_delta_check.py)
TESTS   += fotaDeltaSim
fotaDeltaSim: fotaDeltaSim.c $(CORE)/fota/fota_delta.c $(CORE)/fota/fota_record.c $(CORE)/cps/cps_lz4.c $(FOTA_H)
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/hal -o $@ fotaDeltaSim.c $(CORE)/fota/fota_delta.c $(CORE)/fota/fota_record.c \
		$(CORE)/cps/cps_lz4.c

# The RSA-2048 signature check against a signature from tools/fota/fota_sign.py
TESTS   += rsaVerifyTest
rsaVerifyTest: rsaVerifyTest.c $(CORE)/support/rsa_verify.c $(CORE)/support/rsa_verify.h
	$(CC) $(CFLAGS) -Wshadow -o $@ rsaVerifyTest.c $(CORE)/support/rsa_verify.c

# The transfer engine as a carrier drives it, through the stage's install
TESTS   += fotaXferTest
fotaXferTest: fotaXferTest.c $(CORE)/fota/fota_xfer.c $(CORE)/fota/fota_stage.c $(CORE)/fota/fota_delta.c $(FOTA) \
		$(CORE)/cps/cps_lz4.c $(CORE)/fota/fota_keys.c $(CORE)/support/rsa_verify.c $(FOTA_H)
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/hal -DFOTA_XFER_PROG_MAX=4096u -o $@ fotaXferTest.c $(CORE)/fota/fota_xfer.c $(CORE)/fota/fota_stage.c \
		$(CORE)/fota/fota_delta.c $(FOTA) $(CORE)/cps/cps_lz4.c $(CORE)/fota/fota_keys.c $(CORE)/support/rsa_verify.c

# The engine and the stage behind debug link frames, for tools/fota/fota_push.py (fota_push_check.py)
TESTS   += fotaXferSim
fotaXferSim: fotaXferSim.c $(CORE)/fota/fota_xfer.c $(CORE)/fota/fota_stage.c $(CORE)/fota/fota_delta.c $(FOTA) \
		$(CORE)/cps/cps_lz4.c fotaTestKeys.c $(CORE)/support/rsa_verify.c $(FOTA_H)
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/hal -DFOTA_XFER_PROG_MAX=4096u -o $@ fotaXferSim.c $(CORE)/fota/fota_xfer.c $(CORE)/fota/fota_stage.c \
		$(CORE)/fota/fota_delta.c $(FOTA) $(CORE)/cps/cps_lz4.c fotaTestKeys.c $(CORE)/support/rsa_verify.c

run: run-fota
run-fota: fotaStageTest stageFlowTest bootGfxTest bootGfxLargeTest bootGfxNoBatteryTest appNeedTest fotaDeltaSim fotaXferTest fotaXferSim rsaVerifyTest
	./rsaVerifyTest
	./fotaStageTest
	./stageFlowTest
	./bootGfxTest
	./bootGfxLargeTest
	./bootGfxNoBatteryTest
	./appNeedTest
	./fotaXferTest
	$(PYTHON) -B fota_delta_check.py ./fotaDeltaSim
	$(PYTHON) -B fota_push_check.py ./fotaXferSim
.PHONY: run-fota

# FD6818 frames on a fake three-wire chip, ST7567 and ST7789 init streams and 2x scaling, key matrix decode with the
# column-to-ground side keys, the HR_C7000 DMR engine on plain register arrays, the Baofeng factory calibration decoder
# (modem-hrc7000.md)
HRC7    := $(ROOT)/drivers/modem/hrc7000
TESTS   += fd6818Test st7567Test st7735Test st7789Test keymatrixTest sharedPttTest plugPttTest hrc7000DmrTest baofengCalTest chswitchTest

fd6818Test: fd6818Test.c $(ROOT)/drivers/rf/fd6818/fd6818.c $(RFBUS) $(ROOT)/drivers/rf/fd6818/fd6818_setup_b.c $(ROOT)/drivers/rf/fd6818/fd6818.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -DCONFIG_P25=1 -Wshadow -o $@ fd6818Test.c $(ROOT)/drivers/rf/fd6818/fd6818.c $(RFBUS) $(ROOT)/drivers/rf/fd6818/fd6818_setup_b.c $(SUBAUDIO)

st7567Test: st7567Test.c $(ROOT)/drivers/display/st7567/st7567.c $(ROOT)/drivers/display/st7567/st7567.h
	$(CC) $(CFLAGS) -Wshadow -o $@ st7567Test.c $(ROOT)/drivers/display/st7567/st7567.c

st7735Test: st7735Test.c $(ROOT)/drivers/display/st7735/st7735.c $(ROOT)/drivers/display/st7735/st7735.h
	$(CC) $(CFLAGS) -Wshadow -o $@ st7735Test.c $(ROOT)/drivers/display/st7735/st7735.c

st7789Test: st7789Test.c $(ROOT)/drivers/display/st7789/st7789.c $(ROOT)/drivers/display/st7789/st7789.h
	$(CC) $(CFLAGS) -Wshadow -o $@ st7789Test.c $(ROOT)/drivers/display/st7789/st7789.c

# A channel switch's position from its code lines (drivers/input/chswitch)
chswitchTest: chswitchTest.c $(ROOT)/drivers/input/chswitch/chswitch.c $(ROOT)/drivers/input/chswitch/chswitch.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ chswitchTest.c $(ROOT)/drivers/input/chswitch/chswitch.c

sharedPttTest: sharedPttTest.c $(ROOT)/drivers/input/sharedptt/shared_ptt.c $(ROOT)/drivers/input/sharedptt/shared_ptt.h $(ROOT)/drivers/input/plugptt/plug_ptt.c
	$(CC) $(CFLAGS) -Wshadow -o $@ sharedPttTest.c $(ROOT)/drivers/input/sharedptt/shared_ptt.c $(ROOT)/drivers/input/plugptt/plug_ptt.c
plugPttTest: plugPttTest.c $(ROOT)/drivers/input/plugptt/plug_ptt.c $(ROOT)/drivers/input/plugptt/plug_ptt.h
	$(CC) $(CFLAGS) -Wshadow -o $@ plugPttTest.c $(ROOT)/drivers/input/plugptt/plug_ptt.c
keymatrixTest: keymatrixTest.c $(ROOT)/drivers/input/keymatrix/keymatrix.c $(ROOT)/drivers/input/keymatrix/keymatrix.h
	$(CC) $(CFLAGS) -Wshadow -o $@ keymatrixTest.c $(ROOT)/drivers/input/keymatrix/keymatrix.c

# C7000 receive reports through the same call stack to the vocoder input.
TESTS += hrc7000RxChainTest
C7RXCHAIN = hrc7000RxChainTest.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000_cach.c $(HRC7)/hrc7000.c $(CORE)/dmr/call/dmr_call.c $(RXSEEN) \
            $(CORE)/dmr/sfr.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/fec/dmrCach.c $(CORE)/dmr/ambe/ambeFec.c
hrc7000RxChainTest: $(C7RXCHAIN) $(wildcard $(HRC7)/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(C7RXCHAIN) $(CRC16)
hrc7000DmrTest: hrc7000DmrTest.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000_cach.c $(HRC7)/hrc7000.c $(HRC7)/hrc7000_dmr.h $(HRCDMR)/hrc_voice_seq.h $(HRC7)/hrc7000.h $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ hrc7000DmrTest.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000_cach.c $(HRC7)/hrc7000.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/fec/crc16.c

# The HR_C7000 as an air interface provider and receive tap (drivers/modem/hrc7000/hrc7000_air.c) on a simulated
# chip (the soft modem is the test's own stand-in: airSoftmodemTest covers the real one)
TESTS   += hrc7000AirTest hrc7000AirPcmTest
# The shaped transmit of 10.3 (BOARD_AIR_PCM_TX) off, then on with the real pulse filter
hrc7000AirTest: CFLAGS += -DRFOUNDRY_AIR_PCM_TX=0
hrc7000AirPcmTest: CFLAGS += -DRFOUNDRY_AIR_PCM_TX=1
hrc7000AirPcmTest: $(CORE)/air/air_softmodem_tx.c
hrc7000AirTest hrc7000AirPcmTest: hrc7000AirTest.c fuzz.h $(HRC7)/hrc7000_air.c $(HRC7)/hrc7000_air.h $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000.c $(ROOT)/hal/hal_air.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -o $@ $(filter %/air_softmodem_tx.c,$^) hrc7000AirTest.c $(HRC7)/hrc7000_air.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000.c \
		$(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/fec/crc16.c

# The HR_C7000 BS outbound (drivers/modem/hrc7000/hrc7000_bs.c, split duplex TX half), and the slot engine's suite again
# with its hooks built in
HRC7BS  := $(HRC7)/hrc7000_bs.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000_cach.c $(HRC7)/hrc7000.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/fec/crc16.c
TESTS   += hrc7000BsTest hrc7000DmrTestSplit
hrc7000BsTest: hrc7000BsTest.c $(HRC7BS) $(wildcard $(HRC7)/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_HOTSPOT_SPLIT=1 -o $@ hrc7000BsTest.c $(HRC7BS)

hrc7000DmrTestSplit: hrc7000DmrTest.c $(HRC7BS) $(wildcard $(HRC7)/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_HOTSPOT_SPLIT=1 -o $@ hrc7000DmrTest.c $(HRC7BS)

# The RDA5807M broadcast receiver driver and the bit-banged I2C master, on a simulated chip (airband-and-broadcast.md 4)
TESTS   += rda5807mTest
RDA     := $(ROOT)/drivers/bcast/rda5807m
I2CG    := $(ROOT)/drivers/bus/i2c_gpio

rda5807mTest: rda5807mTest.c $(RDA)/rda5807m.c $(RDA)/rda5807m.h $(RDA)/rda5807m_hal.c $(RDA)/rda5807m_hal.h \
		$(I2CG)/i2c_gpio.c $(I2CG)/i2c_gpio.h $(ROOT)/hal/hal_bcast.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ rda5807mTest.c $(RDA)/rda5807m.c $(RDA)/rda5807m_hal.c $(I2CG)/i2c_gpio.c

# The KTMicro AM/FM receiver driver on a register file (airband-and-broadcast.md 2)
TESTS   += ktamfmTest
KTAMFM  := $(ROOT)/drivers/bcast/ktamfm
ktamfmTest: ktamfmTest.c $(KTAMFM)/ktamfm.c $(KTAMFM)/ktamfm.h
	$(CC) $(CFLAGS) -Wshadow -o $@ ktamfmTest.c $(KTAMFM)/ktamfm.c

# The LIS3DH accelerometer driver on a register model
TESTS   += lis3dhTest
lis3dhTest: lis3dhTest.c $(ROOT)/drivers/sensor/lis3dh/lis3dh.c $(ROOT)/drivers/sensor/lis3dh/lis3dh.h
	$(CC) $(CFLAGS) -Wshadow -o $@ lis3dhTest.c $(ROOT)/drivers/sensor/lis3dh/lis3dh.c

# The ILI9341-class panel driver: its init streams and windows (drivers/display/ili9341)
TESTS   += ili9341Test
ili9341Test: ili9341Test.c $(ROOT)/drivers/display/ili9341/ili9341.c $(ROOT)/drivers/display/ili9341/ili9341.h
	$(CC) $(CFLAGS) -Wshadow -o $@ ili9341Test.c $(ROOT)/drivers/display/ili9341/ili9341.c

baofengCalTest: baofengCalTest.c $(ROOT)/drivers/cal/baofeng/baofeng_cal.c $(ROOT)/drivers/cal/baofeng/baofeng_cal.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ baofengCalTest.c $(ROOT)/drivers/cal/baofeng/baofeng_cal.c

run: run-drivers
run-drivers: fd6818Test st7567Test st7735Test st7789Test keymatrixTest sharedPttTest chswitchTest plugPttTest hrc7000DmrTest hrc7000AirTest baofengCalTest rda5807mTest \
             lis3dhTest hrc7000BsTest hrc7000DmrTestSplit ktamfmTest ili9341Test hrc7000AirPcmTest
	./ili9341Test
	./hrc7000BsTest
	./ktamfmTest
	./hrc7000DmrTestSplit
	./lis3dhTest
	./rda5807mTest
	./fd6818Test
	./st7567Test
	./st7735Test
	./st7789Test
	./keymatrixTest
	./sharedPttTest
	./chswitchTest
	./plugPttTest
	./hrc7000DmrTest
	./hrc7000AirTest
	./hrc7000AirPcmTest
	./baofengCalTest
	python3 -I $(ROOT)/tools/hrc7000_codec.py --self-test
.PHONY: run-drivers

# The BK4819 driver: main and LO chips on one shared three-wire bus (docs/spec/hardware-db25d.md 4)
TESTS   += bk4819Test

# The AT1141 LO (a superhet's local oscillator on the same bus kind): divider plan, PLL word, init and tune order
TESTS   += at1141Test

# The FD6818 in a superhet (main transceiver and LO, also the 0x7813 LO): words and write orders
TESTS   += fd6818shTest

# The superhet chip ops each of those drivers provides: filled in, and the same writes as the driver's own calls
TESTS   += superhetTest

# Superhet chip detection: every main / LO pair found and bound, parts not driven left alone, the sub-audio source
TESTS   += superhetChipsTest

# The RF register bus on a bit-banged I2C bus: frames, byte order, no acknowledge, the critical section
TESTS   += rfbusI2cTest

rfbusI2cTest: rfbusI2cTest.c $(ROOT)/drivers/rf/rfbus/rfbus_i2c.c $(RFBUS) $(ROOT)/drivers/rf/rfbus/rfbus_i2c.h
	$(CC) $(CFLAGS) -Wshadow -o $@ rfbusI2cTest.c $(ROOT)/drivers/rf/rfbus/rfbus_i2c.c $(RFBUS)

fd6818shTest: fd6818shTest.c $(ROOT)/drivers/rf/fd6818/fd6818sh.c $(RFBUS) $(ROOT)/drivers/rf/fd6818/fd6818sh.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ fd6818shTest.c $(ROOT)/drivers/rf/fd6818/fd6818sh.c $(RFBUS) $(SUBAUDIO)

at1141Test: at1141Test.c $(ROOT)/drivers/rf/at1141/at1141.c $(RFBUS) $(ROOT)/drivers/rf/at1141/at1141.h
	$(CC) $(CFLAGS) -Wshadow -o $@ at1141Test.c $(ROOT)/drivers/rf/at1141/at1141.c $(RFBUS) -lm

SUPERHET_SRC := $(ROOT)/drivers/rf/bk4819/bk4819.c $(ROOT)/drivers/rf/bk4819/bk4819_superhet.c \
	$(ROOT)/drivers/rf/fd6818/fd6818sh.c $(ROOT)/drivers/rf/fd6818/fd6818sh_superhet.c \
	$(ROOT)/drivers/rf/at1141/at1141.c $(ROOT)/drivers/rf/at1141/at1141_superhet.c $(RFBUS) $(SUBAUDIO)
superhetTest: superhetTest.c $(SUPERHET_SRC) $(ROOT)/drivers/rf/superhet/superhet.h
	$(CC) $(CFLAGS) -Wshadow -o $@ superhetTest.c $(SUPERHET_SRC) -lm

superhetChipsTest: superhetChipsTest.c $(SUPERHET_SRC) $(ROOT)/drivers/rf/superhet/superhet_chips.c \
		$(ROOT)/drivers/rf/superhet/superhet_chips.h $(ROOT)/drivers/rf/superhet/superhet.h
	$(CC) $(CFLAGS) -Wshadow -o $@ superhetChipsTest.c $(ROOT)/drivers/rf/superhet/superhet_chips.c $(SUPERHET_SRC) -lm

bk4819Test: bk4819Test.c $(ROOT)/drivers/rf/bk4819/bk4819.c $(RFBUS) $(ROOT)/drivers/rf/bk4819/bk4819.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ bk4819Test.c $(ROOT)/drivers/rf/bk4819/bk4819.c $(RFBUS) $(SUBAUDIO)

# The HR_C7000 clock arithmetic (platform/hrc7000/clock_math.h): the PLL words, UART divisor, bit-bang phase length
TESTS   += hrc7000ClockTest

hrc7000ClockTest: hrc7000ClockTest.c $(ROOT)/platform/hrc7000/clock_math.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000ClockTest.c

# Its UART set-up (platform/hrc7000/uart_format.h) on a model UART that drops writes while busy (gotchas.md 2.8)
TESTS   += hrc7000UartFormatTest

hrc7000UartFormatTest: hrc7000UartFormatTest.c $(ROOT)/platform/hrc7000/uart_format.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000UartFormatTest.c

# The host port's wait for a quiet line before a write (platform/hrc7000/uart_idle.h, gotchas.md 16.5)
TESTS   += hrc7000UartIdleTest

hrc7000UartIdleTest: hrc7000UartIdleTest.c $(ROOT)/platform/hrc7000/uart_idle.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000UartIdleTest.c

# The host port's batching of a stream's characters before a host link pass (platform/hrc7000/uart_batch.h)
TESTS   += hrc7000UartBatchTest

hrc7000UartBatchTest: hrc7000UartBatchTest.c $(ROOT)/platform/hrc7000/uart_batch.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000UartBatchTest.c

# The per-burst RF task's first-burst timing (platform/hrc7000/dmr_rfburst_timing.h)
TESTS   += hrc7000RfburstTest

hrc7000RfburstTest: hrc7000RfburstTest.c $(ROOT)/platform/hrc7000/dmr_rfburst_timing.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000RfburstTest.c

# The GPIO interrupt watch's lost-interrupt test (platform/hrc7000/irq_stall.h)
TESTS   += hrc7000IrqStallTest

hrc7000IrqStallTest: hrc7000IrqStallTest.c $(ROOT)/platform/hrc7000/irq_stall.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000IrqStallTest.c

# The 3-wire bit-banged bus (drivers/rf/rfbus): frames on a model chip, normal and fast timing, both address formats
TESTS   += rfbus3wTest

rfbus3wTest: rfbus3wTest.c $(RFBUS) $(ROOT)/drivers/rf/rfbus/rfbus.h
	$(CC) $(CFLAGS) -Wshadow -o $@ rfbus3wTest.c $(RFBUS)

# The 64-bit division the firmware links in place of the compiler library's
TESTS   += div64Test

div64Test: div64Test.c $(CORE)/support/div64.c
	$(CC) $(CFLAGS) -Wshadow -o $@ div64Test.c

# The Cortex-M clock's fold (platform/cortexm/time_fold.h): 32-bit running counts against a 64-bit reference
TESTS   += timeFoldTest

timeFoldTest: timeFoldTest.c $(ROOT)/platform/cortexm/time_fold.h
	$(CC) $(CFLAGS) -Wshadow -o $@ timeFoldTest.c

# The HR_C7000's small text search (platform/hrc7000/strstr.c) against the computer's own
TESTS   += hrc7000StrstrTest

hrc7000StrstrTest: hrc7000StrstrTest.c $(ROOT)/platform/hrc7000/strstr.c
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000StrstrTest.c

# The HR_C7000 codec slot (platform/hrc7000/codec_slot.h): versions 1 and 2, the move, the refusals, and the slot
# tools/hrc7000_codec.py writes (docs/spec/codec-placement.md)
TESTS   += hrc7000CodecSlotTest

hrc7000CodecSlotTest: hrc7000CodecSlotTest.c $(ROOT)/platform/hrc7000/codec_slot.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000CodecSlotTest.c

# STM32F4 clock arithmetic (platform/stm32f4/clock_math.h): the clock profiles, timer clocks and prescalers, the
# registers read back, cycle counts for a time and the FSMC write timing
TESTS   += stm32f4ClockTest

stm32f4ClockTest: stm32f4ClockTest.c $(ROOT)/platform/stm32f4/clock_math.h
	$(CC) $(CFLAGS) -Wshadow -o $@ stm32f4ClockTest.c

# STM32F4 temperature sensor (platform/stm32f4/temp_math.h): the factory calibration and the typical-slope fallback
TESTS   += stm32f4TempTest

stm32f4TempTest: stm32f4TempTest.c $(ROOT)/platform/stm32f4/temp_math.h
	$(CC) $(CFLAGS) -Wshadow -o $@ stm32f4TempTest.c

run: run-platform
run-platform: bk4819Test at1141Test fd6818shTest superhetTest superhetChipsTest rfbusI2cTest hrc7000ClockTest hrc7000UartFormatTest hrc7000CodecSlotTest \
		hrc7000IrqStallTest hrc7000UartIdleTest hrc7000UartBatchTest hrc7000RfburstTest hrc7000StrstrTest timeFoldTest \
		div64Test rfbus3wTest stm32f4ClockTest stm32f4TempTest
	./stm32f4ClockTest
	./stm32f4TempTest
	./bk4819Test
	./at1141Test
	./fd6818shTest
	./superhetTest
	./superhetChipsTest
	./rfbusI2cTest
	./hrc7000ClockTest
	./hrc7000UartFormatTest
	./hrc7000UartIdleTest
	./hrc7000UartBatchTest
	./hrc7000IrqStallTest
	./hrc7000RfburstTest
	./hrc7000StrstrTest
	./timeFoldTest
	./div64Test
	./rfbus3wTest
	python3 -I $(ROOT)/tools/hrc7000_codec.py --test-slot hrc7000_test_slot.bin
	./hrc7000CodecSlotTest hrc7000_test_slot.bin
.PHONY: run-platform

# The HR_C7000 interrupt stack's fill, canary and high-water count (platform/hrc7000/irq_stack.h)
TESTS   += hrc7000IrqStackTest

hrc7000IrqStackTest: hrc7000IrqStackTest.c $(ROOT)/platform/hrc7000/irq_stack.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000IrqStackTest.c

run: run-irqstack
run-irqstack: hrc7000IrqStackTest
	./hrc7000IrqStackTest
.PHONY: run-irqstack

# The host link's network personality: the IP gateway between a fake USB network interface and fake air ops (the
# radio's own services are mdnsTest's and tftpTest's)
HLNET   := hostlinkNetTest.c $(CORE)/hostlink/hostlink_net.c $(CORE)/hostlink/hostlink_net_air.c $(CORE)/dmr/ipGateway.c \
           $(CORE)/dmr/dmrAirQueue.c \
           $(CORE)/net/net.c $(CORE)/hostlink/hostlink_view.c $(CORE)/net/tcp.c $(CORE)/debuglink/dl_fmt.c $(DATA) $(FRAME)
HLNET_OFF := -DCONFIG_NET_KISS=0 -DCONFIG_NET_HTTP=0 -DCONFIG_NET_RIGCTL=0 -DCONFIG_NET_APRSIS=0 -DCONFIG_MDNS=0 -DCONFIG_TFTP=0 \
             -DCONFIG_NET_USRP=0
TESTS   += hostlinkNetTest

hostlinkNetTest: $(HLNET) $(CORE)/hostlink/hostlink_net.h $(CORE)/hostlink/hostlink_net_air.h $(CORE)/dmr/ipGateway.h $(ROOT)/hal/hal_netif.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HLNET_OFF) -o $@ $(HLNET) $(CRC16)

run: run-hlnet
run-hlnet: hostlinkNetTest
	./hostlinkNetTest
	python3 -I $(ROOT)/tools/bench/dmr_packet.py --self-test
.PHONY: run-hlnet

# PPP on the serial host link (core/net/ppp.c) and its glue to the real gateway (core/hostlink/hostlink_ppp.c), against
# a scripted peer, with a seeded fuzz loop (RFOUNDRY_FUZZ_ITERS); pppPeer runs the same on a pseudo-terminal for pppd
# (tools/rfoundry_ppp_interop.sh)
PPPT    := $(CORE)/net/ppp.c $(CORE)/hostlink/hostlink_ppp.c $(CORE)/dmr/ipGateway.c $(DATA)
TESTS   += pppTest

pppTest: pppTest.c fuzz.h $(PPPT) $(CORE)/net/ppp.h $(CORE)/hostlink/hostlink_ppp.h $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_NET_PPP=1 -o $@ pppTest.c $(PPPT) $(CRC16)

PPPPEER := pppPeer.c $(PPPT) $(CORE)/net/tcp.c $(CORE)/debuglink/dl_frame.c $(CORE)/snmp/snmp.c \
           $(CORE)/snmp/snmpBer.c $(CORE)/snmp/snmpMib.c
TESTS   += pppPeer

pppPeer: $(PPPPEER) $(CORE)/net/ppp.h $(CORE)/net/tcp.h $(CORE)/hostlink/hostlink_ppp.h $(wildcard $(CORE)/snmp/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_NET_PPP=1 -o $@ $(PPPPEER) $(CRC16)

run: run-ppp
run-ppp: pppTest pppPeer
	./pppTest
.PHONY: run-ppp

# The radio's own services on the USB network link, behind the real gateway (core/net): the mDNS responder, and the
# TFTP server with codeplug.bin on a simulated flash. Their frames go to pcaps that tshark checks when it's there
MDNST   := mdnsTest.c $(CORE)/net/mdns.c $(CORE)/dmr/ipGateway.c $(DATA)
TFTPT   := tftpTest.c $(CORE)/net/tftp.c $(CORE)/net/tftp_codeplug.c $(CORE)/net/tftp_iddb.c $(CORE)/dmr/ipGateway.c $(DATA) \
           $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c \
           sim/sim_flash.c
TESTS   += mdnsTest tftpTest

mdnsTest: $(MDNST) $(CORE)/net/mdns.h $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -Wshadow -o $@ $(MDNST) $(CRC16)

# (the fast codeplug protocol's share of the staging area is cpsFastTest's)
tftpTest: $(TFTPT) $(CORE)/net/tftp.h $(CORE)/net/tftp_codeplug.h $(CORE)/net/tftp_iddb.h $(CORE)/codeplug/dmr_iddb.h $(CORE)/dmr/ipGateway.h $(ROOT)/hal/hal_flash.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_CPS_FAST=0 -o $@ $(TFTPT) $(CRC16)

run: run-net
run-net: mdnsTest tftpTest
	./mdnsTest
	./tftpTest
ifneq ($(TSHARK),)
	@"$(TSHARK)" -r mdnsTest.pcap -o ip.check_checksum:TRUE -o udp.check_checksum:TRUE -z expert,note -q > netTest.expert
	@"$(TSHARK)" -r tftpTest.pcap -o ip.check_checksum:TRUE -o udp.check_checksum:TRUE -z expert,note -q >> netTest.expert
	@# the TFTP ERROR packets and the gateway's ICMP port unreachables the tests ask for are expected; anything else
	@# malformed or bad is not
	@if grep -i -E "malformed|bad|incorrect|error" netTest.expert | grep -v -E "TFTP ERROR packet|ICMP +Type indicates an error|^Errors" | grep -q .; then \
		echo "# tshark found problems"; cat netTest.expert; exit 1; else echo "# tshark: mDNS and TFTP frames well formed"; fi
endif
.PHONY: run-net

# The sector journal and the settings store on a simulated NOR flash, with power cuts at every point of a write
STORE   := $(CORE)/storage/storage.c $(CORE)/settings/settings.c sim/sim_flash.c
TESTS   += settingsTest

settingsTest: settingsTest.c $(STORE) $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_RADIO_DETOUR=1 -o $@ settingsTest.c $(STORE)

run: run-settings
run-settings: settingsTest spiNorTest dataFlashStm32Test dataFlashHrc7000Test spiNandTest spiNandLutTest spiNandBbtTest nandSectorsTest nandBlocksTest nandStoreTest
	./settingsTest
	./spiNorTest
	./dataFlashStm32Test
	./dataFlashHrc7000Test
	./spiNandTest
	./spiNandLutTest
	./spiNandBbtTest
	@# its two page sizes at once; fails if either does
	./nandSectorsTest 2048 & p=$$!; ./nandSectorsTest 4096; r=$$?; wait $$p && exit $$r
	./nandBlocksTest
	./nandStoreTest
.PHONY: run-settings

TESTS   += satelliteStoreTest
SAT_STORE := $(CORE)/debuglink/debuglink_satellite.c $(CORE)/satellite/store.c $(CORE)/satellite/orbit.c \
	$(CORE)/satellite/frequency.c $(CORE)/storage/storage.c sim/sim_flash.c
TESTS   += satelliteChannelsTest
TESTS   += satelliteOrbitTest
TESTS   += satelliteServiceTest
SAT_ORBIT := $(CORE)/satellite/orbit.c $(CORE)/satellite/pass.c $(CORE)/satellite/doppler.c \
	$(CORE)/satellite/tracking.c
SAT_SERVICE := $(CORE)/satellite/service.c $(SAT_ORBIT)

satelliteStoreTest: satelliteStoreTest.c $(SAT_STORE) \
		$(wildcard $(CORE)/debuglink/*.h $(CORE)/satellite/*.h $(CORE)/storage/*.h) sim/sim_flash.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_SATELLITE_TLE=1 -o $@ satelliteStoreTest.c $(SAT_STORE)

run: run-satellite
run-satellite: satelliteStoreTest satelliteChannelsTest satelliteOrbitTest satelliteServiceTest
	./satelliteStoreTest
	./satelliteChannelsTest
	./satelliteOrbitTest
	./satelliteServiceTest
.PHONY: run-satellite

satelliteChannelsTest: satelliteChannelsTest.c $(CORE)/satellite/channels.c $(CORE)/satellite/frequency.c \
		$(wildcard $(CORE)/satellite/*.h $(CORE)/codeplug/*.h $(CORE)/radio/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ satelliteChannelsTest.c $(CORE)/satellite/channels.c $(CORE)/satellite/frequency.c

satelliteOrbitTest: satelliteOrbitTest.c $(SAT_ORBIT) $(wildcard $(CORE)/satellite/*.h)
	$(CC) $(CFLAGS) -DCONFIG_POSITION=0 -I$(ROOT)/hal -I. -Wshadow -o $@ satelliteOrbitTest.c $(SAT_ORBIT) -lm

satelliteServiceTest: satelliteServiceTest.c $(SAT_SERVICE) $(wildcard $(CORE)/satellite/*.h $(ROOT)/core/position/*.h)
	$(CC) $(CFLAGS) -DCONFIG_SATELLITE_TLE=1 -DCONFIG_POSITION=1 -I$(ROOT)/hal -I. -Wshadow \
		-o $@ satelliteServiceTest.c $(SAT_SERVICE)

# The SPI NOR driver against a model of the chip at the bus, and the journal and settings store on it (16 MB and
# 1 MB parts, power cuts tearing page programs and erases)
TESTS   += spiNorTest

spiNorTest: spiNorTest.c $(ROOT)/drivers/flash/spi_nor/spi_nor.c $(ROOT)/drivers/flash/spi_nor/spi_nor.h $(ROOT)/drivers/flash/flash_parts.h \
            $(ROOT)/drivers/bus/spi_bus.h $(STORE) $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ spiNorTest.c $(ROOT)/drivers/flash/spi_nor/spi_nor.c \
		$(CORE)/storage/storage.c $(CORE)/settings/settings.c

# The same model under each platform's data flash file, as a radio starts: settings, codeplug and factory calibration on
# parts of every maker, and nothing written to a chip that isn't accepted
TESTS   += dataFlashStm32Test dataFlashHrc7000Test
DATA_FLASH := dataFlashTest.c $(ROOT)/drivers/flash/spi_nor/spi_nor.c $(CORE)/storage/storage.c $(CORE)/settings/settings.c
DATA_FLASH_DEPS := spiNorTest.c $(ROOT)/drivers/flash/spi_nor/spi_nor.h $(ROOT)/drivers/flash/flash_parts.h \
                   $(wildcard stubs/data_flash/*.h $(CORE)/storage/*.h $(CORE)/settings/*.h)

dataFlashStm32Test: $(DATA_FLASH) $(ROOT)/platform/stm32f4/spi_flash/spi_flash.c \
                    $(ROOT)/boards/uv380_family/calibration_uvf.c $(DATA_FLASH_DEPS)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Istubs/data_flash -I$(ROOT)/platform/stm32f4 -I$(ROOT)/boards/uv380_family -I. \
		-Wshadow -o $@ $(filter-out spiNorTest.c,$(filter %.c,$^))

dataFlashHrc7000Test: $(DATA_FLASH) $(ROOT)/platform/hrc7000/flash_spi0.c \
                      $(ROOT)/drivers/cal/baofeng/baofeng_cal.c $(DATA_FLASH_DEPS)
	$(CC) $(CFLAGS) -DTEST_HRC7000=1 -I$(ROOT)/hal -Istubs/data_flash -include stubs/data_flash/platform.h -I. \
		-Wshadow -o $@ $(filter-out spiNorTest.c,$(filter %.c,$^))

# The SPI NAND driver against a model of the chip at the bus: ID, page reads through the cache, ECC status, bad-block
# marks, a chip that stays busy or doesn't answer; program loads, internal data moves, erase, the block lock, the write
# window, reported failures
TESTS   += spiNandTest

spiNandTest: spiNandTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand.c $(ROOT)/drivers/flash/spi_nand/spi_nand.h $(ROOT)/drivers/flash/flash_parts.h \
             $(ROOT)/drivers/bus/spi_bus.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ spiNandTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand.c

# APRS AFSK through an RF chip's tone generator: one tone write per change, the timer at the baud rate, refusals
TESTS   += afskTonegenTest

afskTonegenTest: afskTonegenTest.c $(ROOT)/drivers/audio/afsk_tonegen/afsk_tonegen.c \
                 $(ROOT)/drivers/audio/afsk_tonegen/afsk_tonegen.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ afskTonegenTest.c $(ROOT)/drivers/audio/afsk_tonegen/afsk_tonegen.c

# The factory block map over an SPI NAND: the shift block 0 gives, bad blocks, the reserved pool, no table
TESTS   += spiNandLutTest

spiNandLutTest: spiNandLutTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand_lut.c $(ROOT)/drivers/flash/spi_nand/spi_nand_lut.h
	$(CC) $(CFLAGS) -Wshadow -o $@ spiNandLutTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand_lut.c

# A per-block bad-block substitution table over an SPI NAND: no entries, a listed block, the offset within it, no table
TESTS   += spiNandBbtTest

spiNandBbtTest: spiNandBbtTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand_bbt.c $(ROOT)/drivers/flash/spi_nand/spi_nand_bbt.h
	$(CC) $(CFLAGS) -Wshadow -o $@ spiNandBbtTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand_bbt.c

# NOR-like 4 KB sectors over NAND (drivers/flash/nand_sectors) on a simulated NAND: bad and worn blocks, garbage
# collection, wear leveling, a power cut at every operation of a write, an erase and a garbage collection (torn pages
# of several kinds), then core/storage and core/settings on top across reboots and cuts
# and the open-firmware CPS writing a whole codeplug through the DB25-D's sector replace, with cuts
# Optimized: most of its time is the CRC of every page the layer programs and checks
NSECT   := $(ROOT)/drivers/flash/nand_sectors/nand_sectors.c $(CORE)/storage/storage.c $(CORE)/settings/settings.c \
           $(CORE)/cps/cps_openfw.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c
TESTS   += nandSectorsTest

nandSectorsTest: nandSectorsTest.c $(NSECT) $(ROOT)/drivers/flash/nand_sectors/nand_sectors.h \
                 $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h $(CORE)/cps/*.h $(CORE)/codeplug/*.h)
	$(CC) $(CFLAGS) $(TESTOPT) -I$(ROOT)/hal -Wshadow -o $@ nandSectorsTest.c $(NSECT)

# The block-mapped NAND device (drivers/flash/nand_blocks) on the same simulated NAND: copies in address order, NOR
# writes, bad and worn blocks, foreign data, a power cut at every operation of a script (torn pages of several kinds)
NBLK    := $(ROOT)/drivers/flash/nand_blocks/nand_blocks.c
TESTS   += nandBlocksTest

nandBlocksTest: nandBlocksTest.c $(NBLK) $(ROOT)/drivers/flash/nand_blocks/nand_blocks.h \
                $(ROOT)/drivers/flash/nand_sectors/nand_sectors.h
	$(CC) $(CFLAGS) -Wshadow -o $@ nandBlocksTest.c $(NBLK) $(ROOT)/drivers/flash/nand_sectors/nand_sectors.c

# The shared SPI NAND and the core's data flash on it (drivers/flash/nand_store) over a simulated chip: ranges across
# the ID database's edges, erase and replace routed by owner, the range refusing foreign data while the sectors keep
# working, the late mount, sector_blocks, a board's own range, the mutex around every chip access
NSTORE  := $(ROOT)/drivers/flash/nand_store/nand_store.c $(ROOT)/drivers/flash/nand_sectors/nand_sectors.c $(NBLK) \
           $(ROOT)/drivers/flash/spi_nand/spi_nand_bbt.c $(ROOT)/drivers/flash/spi_nand/spi_nand_lut.c
TESTS   += nandStoreTest
nandStoreTest: nandStoreTest.c $(NSTORE) $(ROOT)/drivers/flash/nand_store/nand_store.h \
               $(ROOT)/drivers/flash/nand_sectors/nand_sectors.h $(ROOT)/drivers/flash/nand_blocks/nand_blocks.h \
               $(wildcard stubs/nand_store/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Istubs/nand_store -Wshadow -DCONFIG_NAND_STORAGE=1 -DNAND_STORE_BLOCKS=1 \
		-DCONFIG_WATCHDOG=1 -o $@ nandStoreTest.c $(NSTORE)

# The USB personality switch against a host that misses it (drivers/usb, TinyUSB and the RTOS stubbed)
TESTS   += usbSwitchTest
usbSwitchTest: usbSwitchTest.c $(wildcard $(ROOT)/drivers/usb/*.[ch]) $(wildcard stubs/usb/*.h stubs/usb/device/*.h)
	$(CC) $(CFLAGS) -Istubs/usb -I$(ROOT)/hal -I$(ROOT)/core -I$(ROOT)/drivers -DCONFIG_USB_NETWORK=1 -o $@ usbSwitchTest.c

run: run-usb
run-usb: usbSwitchTest
	./usbSwitchTest
.PHONY: run-usb

# Codeplug editing: the open-firmware record encoder, the built-in set made a stored codeplug, zones / contacts / lists,
# the round trip read -> write -> read, power cuts during an edit
CPEDIT  := $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/storage/storage.c sim/sim_flash.c
TESTS   += codeplugEditTest

codeplugEditTest: codeplugEditTest.c $(CPEDIT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_BT01=1 -o $@ codeplugEditTest.c $(CPEDIT)

# The channels' power bytes after the board's level count changed (codeplug_power_migrate)
TESTS   += codeplugPowerMigrateTest

codeplugPowerMigrateTest: codeplugPowerMigrateTest.c $(CPEDIT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ codeplugPowerMigrateTest.c $(CPEDIT)

run: run-cpedit
run-cpedit: codeplugEditTest codeplugPowerMigrateTest
	./codeplugEditTest
	./codeplugPowerMigrateTest
.PHONY: run-cpedit

# The codeplug settings area: keyed values, unknown keys kept, invalid and newer areas, power cuts during a write
TESTS   += codeplugKvTest btServiceTest btServiceTestHostLink

codeplugKvTest: codeplugKvTest.c $(CPEDIT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ codeplugKvTest.c $(CPEDIT)

BTSVC := $(CORE)/bt/bt.c $(CORE)/bt/bt_kind.c $(CPEDIT)
btServiceTest: btServiceTest.c $(BTSVC) $(wildcard $(CORE)/bt/*.h) $(ROOT)/hal/hal_bt.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_BT=1 -o $@ btServiceTest.c $(BTSVC)
btServiceTestHostLink: btServiceTest.c $(BTSVC) $(wildcard $(CORE)/bt/*.h) $(ROOT)/hal/hal_bt.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_BT=1 -DCONFIG_HOSTLINK=1 -DCONFIG_BT_HOSTLINK=1 -o $@ btServiceTest.c $(BTSVC)

run: run-cpkv
run-cpkv: codeplugKvTest btServiceTest btServiceTestHostLink
	./codeplugKvTest
	./btServiceTest
	./btServiceTestHostLink
.PHONY: run-cpkv

# The generic channel-mode layer (core/codeplug/codeplug_tag.c, codeplug_records.c) with a synthetic kind: tags, the
# live rule, writes that rename, make plain or meet a stale tag, unknown kinds, a full area, the mode record families
TESTS   += codeplugTagTest
CPTAG   := $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/storage/storage.c sim/sim_flash.c

codeplugTagTest: codeplugTagTest.c $(CPTAG) $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c \
                 $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ codeplugTagTest.c $(CPTAG)

run: run-cptag
run-cptag: codeplugTagTest
	./codeplugTagTest
.PHONY: run-cptag

# P25 in the codeplug (core/p25/p25_codeplug.c): the shared vectors, conventional and trunked set-ups; built with the
# trunked part off as well
TESTS   += p25CodeplugTest p25CodeplugConvTest
P25CP   := $(CPTAG) $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c $(CORE)/p25/p25_codeplug.c

p25CodeplugTest: p25CodeplugTest.c $(P25CP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/p25/*.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -o $@ p25CodeplugTest.c $(P25CP)

p25CodeplugConvTest: p25CodeplugTest.c $(P25CP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/p25/*.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=0 -o $@ p25CodeplugTest.c $(P25CP)

run: run-p25cp
run-p25cp: p25CodeplugTest p25CodeplugConvTest
	./p25CodeplugTest
	./p25CodeplugConvTest
.PHONY: run-p25cp

# NXDN in the codeplug (core/nxdn/nxdn_codeplug.c): the shared vectors, a channel's set-up, a channel saved from the radio
TESTS   += nxdnCodeplugTest
NXDNCP  := $(CPTAG) $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c $(CORE)/nxdn/nxdn_codeplug.c

nxdnCodeplugTest: nxdnCodeplugTest.c $(NXDNCP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/nxdn/*.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -o $@ nxdnCodeplugTest.c $(NXDNCP)

run: run-nxdncp
run-nxdncp: nxdnCodeplugTest
	./nxdnCodeplugTest
.PHONY: run-nxdncp

TESTS   += ysfCodeplugTest
YSFCP   := $(CPTAG) $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c $(CORE)/ysf/ysf_codeplug.c

ysfCodeplugTest: ysfCodeplugTest.c $(YSFCP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/ysf/*.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_YSF=1 -o $@ ysfCodeplugTest.c $(YSFCP)

run: run-ysfcp
run-ysfcp: ysfCodeplugTest
	./ysfCodeplugTest
.PHONY: run-ysfcp

# M17 in the codeplug (core/m17/m17_codeplug.c): the shared vectors, a channel's parameters, and the callsign
TESTS   += m17CodeplugTest
M17CP   := $(CPTAG) $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c $(CORE)/m17/m17_codeplug.c $(M17FEC)

m17CodeplugTest: m17CodeplugTest.c $(M17CP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/m17/*.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_M17=1 -o $@ m17CodeplugTest.c $(M17CP)

run: run-m17cp
run-m17cp: m17CodeplugTest
	./m17CodeplugTest
.PHONY: run-m17cp

# M17 contacts (core/m17/m17_contact.c): the shared vectors, a contact stored, found by address and deleted
M17CT   := $(CPEDIT) $(CORE)/m17/m17_contact.c $(CORE)/m17/m17_codeplug.c $(CORE)/codeplug/codeplug_records.c $(M17FEC)
TESTS   += m17ContactTest

m17ContactTest: m17ContactTest.c $(M17CT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/m17/*.h $(CORE)/storage/*.h sim/sim_flash.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_M17=1 -o $@ m17ContactTest.c $(M17CT)

run: run-m17ct
run-m17ct: m17ContactTest
	./m17ContactTest
.PHONY: run-m17ct

# Zone editing (core/codeplug/zone_edit.c) on the real codeplug over a simulated flash: add, move, remove, copy,
# rename, delete, a new channel added in one step, the limits
ZEDIT   := $(CORE)/codeplug/zone_edit.c $(CORE)/codeplug/zone_shift.c $(CORE)/codeplug/zone_settle.c $(CPEDIT) \
           $(CORE)/settings/settings.c
TESTS   += zoneEditTest

zoneEditTest: zoneEditTest.c $(ZEDIT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_RADIO_DETOUR=1 -o $@ zoneEditTest.c $(ZEDIT)

run: run-zedit
run-zedit: zoneEditTest
	./zoneEditTest
.PHONY: run-zedit

# Zone sharing's codeplug side: import (band limits, receive only, contacts by ID, update, undo; new zones through the
# zone write layer) and export
ZIMPORT := $(CORE)/codeplug/zone_import.c $(CORE)/codeplug/codeplug_talk.c $(CORE)/dmr/zoneShare.c $(ZEDIT)
TESTS   += zoneImportTest

# (without a mode that has systems: no modes part)
zoneImportTest: zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/zone_import.h $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_DMR_TRUNK=0 -o $@ zoneImportTest.c $(ZIMPORT)
# The same with the modes part: channels of a kind and their systems sent and taken (CONFIG_ZONE_SHARE_MODES)
TESTS   += zoneImportModesTest
zoneImportModesTest: zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/codeplug_records.c $(CORE)/codeplug/zone_import.h $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -o $@ zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/codeplug_records.c

# The modes part with NXDN alone on (CONFIG_ZONE_SHARE_MODES follows either mode)
TESTS   += zoneImportNxdnTest
zoneImportNxdnTest: zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/codeplug_records.c $(CORE)/codeplug/zone_import.h $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_NXDN=1 -o $@ zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/codeplug_records.c

run: run-zimport
run-zimport: zoneImportTest zoneImportModesTest zoneImportNxdnTest
	./zoneImportTest
	./zoneImportModesTest
	./zoneImportNxdnTest
.PHONY: run-zimport

# The open-firmware CPS shim against a simulated flash, driven like qdmr's UV380 driver (core/cps)
CPS     := $(CORE)/cps/cps_openfw.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/settings/settings.c \
           $(CORE)/storage/storage.c sim/sim_flash.c
TESTS   += cpsTest

cpsTest: cpsTest.c $(CPS) $(wildcard $(CORE)/cps/*.h $(CORE)/codeplug/*.h $(CORE)/settings/*.h $(CORE)/storage/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DRFOUNDRY_GIT_STAMP='"20261125093007"' -o $@ cpsTest.c $(CPS)

run: run-cps
run-cps: cpsTest
	./cpsTest
.PHONY: run-cps

# The fast codeplug protocol (core/cps/cps_fast.c, docs/spec/cps-fast.md): LZ4 both ways, blank blocks, CRC compare,
# range refusals, direct and staged writes, power cuts all through a commit, the staging area shared with TFTP
CPSF    := $(CORE)/cps/cps_fast.c $(CORE)/cps/cps_lz4.c
TESTS   += cpsFastTest

cpsFastTest: cpsFastTest.c $(CPS) $(CPSF) $(CORE)/net/tftp_codeplug.c $(wildcard $(CORE)/cps/*.h $(CORE)/net/tftp*.h $(CORE)/storage/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_TFTP_IDDB=0 -o $@ cpsFastTest.c $(CPS) $(CPSF) $(CORE)/net/tftp_codeplug.c

run: run-cpsfast
run-cpsfast: cpsFastTest
	./cpsFastTest
.PHONY: run-cpsfast

# tools/cps_client.py against the shim on stdin / stdout (cpsSim), when python3 is there; the sim also answers the
# debug link's VERSION, CODEPLUG and IDDB, for tools/cps_fast.py (cpsFastClientTest.py)
PYTHON  ?= $(shell command -v python3)
TESTS   += cpsSim
SIMDL   := $(CPSF) $(CORE)/debuglink/dl_frame.c $(CORE)/debuglink/debuglink_iddb.c

cpsSim: cpsSim.c $(CPS) $(SIMDL) $(CORE)/codeplug/dmr_iddb.c $(wildcard $(CORE)/cps/*.h $(CORE)/codeplug/*.h $(CORE)/settings/*.h $(CORE)/storage/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_TFTP=0 -o $@ cpsSim.c $(CPS) $(SIMDL) $(CORE)/codeplug/dmr_iddb.c

run: run-cpsclient
run-cpsclient: cpsSim
ifneq ($(PYTHON),)
	$(PYTHON) -B cpsClientTest.py
	$(PYTHON) -B cpsFastClientTest.py
	$(PYTHON) -B iddbLookupClientTest.py
else
	@echo "# cpsClientTest, cpsFastClientTest, iddbLookupClientTest skipped (no python3)"
endif
.PHONY: run-cpsclient

# DMR Tier III PDUs, system identity and channel plans (core/dmr/trunk): the shared vectors, then the rules
T3PDU   := $(CORE)/dmr/trunk/t3_pdu.c $(CORE)/dmr/trunk/t3_sys.c $(CORE)/dmr/trunk/t3_plan.c $(CORE)/dmr/call/dmr_lc.c \
           $(CORE)/dmr/fec/dmrCach.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(RXSEEN)
TESTS   += t3PduTest

t3PduTest: t3PduTest.c $(T3PDU) $(wildcard $(CORE)/dmr/trunk/*.h) data/t3_vectors.jsonl
	$(CC) $(CFLAGS) -o $@ t3PduTest.c $(T3PDU) $(CRC16)

run: run-t3pdu
run-t3pdu: t3PduTest
	./t3PduTest
.PHONY: run-t3pdu
TESTS   += t3MsTest
# Tier III systems from the codeplug (core/radio/radio_trunk_cp.c) and DL_CMD_CPKV, on a simulated flash
T3CP    := t3CodeplugTest.c $(CORE)/radio/radio_trunk.c $(CORE)/radio/radio_trunk_cp.c $(CORE)/codeplug/codeplug_records.c \
	   $(CORE)/debuglink/debuglink_cpkv.c $(CPEDIT)
TESTS   += t3CodeplugTest

t3CodeplugTest: $(T3CP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/radio/radio_trunk.h $(CORE)/debuglink/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ $(T3CP)
run: run-t3cp
run-t3cp: t3CodeplugTest
	./t3CodeplugTest
.PHONY: run-t3cp

t3MsTest: t3MsTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(wildcard $(CORE)/dmr/trunk/*.h)
	$(CC) $(CFLAGS) -o $@ t3MsTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(CRC16)
run: run-t3ms
run-t3ms: t3MsTest
	./t3MsTest
.PHONY: run-t3ms
TESTS   += t3AccessTest
t3AccessTest: t3AccessTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(wildcard $(CORE)/dmr/trunk/*.h)
	$(CC) $(CFLAGS) -o $@ t3AccessTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(CRC16)
run: run-t3access
run-t3access: t3AccessTest
	./t3AccessTest
.PHONY: run-t3access
# The same without telephone calls (CONFIG_DMR_TRUNK_GW off, as on a radio whose default leaves them out)
TESTS   += t3AccessNoGwTest
t3AccessNoGwTest: t3AccessTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(wildcard $(CORE)/dmr/trunk/*.h)
	$(CC) $(CFLAGS) -DCONFIG_DMR_TRUNK_GW=0 -o $@ t3AccessTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(CRC16)
run: run-t3access-nogw
run-t3access-nogw: t3AccessNoGwTest
	./t3AccessNoGwTest
.PHONY: run-t3access-nogw
# The engine with the radio's receive chain (CACH, short LC, slot type, BPTC) on raw control channel bursts
TESTS   += t3SiteTest
t3SiteTest: t3SiteTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(wildcard $(CORE)/dmr/trunk/*.h) data/t3_site_tscc.jsonl
	$(CC) $(CFLAGS) -o $@ t3SiteTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(CRC16)
run: run-t3site
run-t3site: t3SiteTest
	./t3SiteTest
.PHONY: run-t3site
# The same engine on off-air recordings (not in the repository): skips unless RFOUNDRY_T3_RECORDINGS names a manifest,
# so CI never runs it; the skip prints a "# t3ReplayTest skipped" line
TESTS   += t3ReplayTest
t3ReplayTest: t3ReplayTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(wildcard $(CORE)/dmr/trunk/*.h)
	$(CC) $(CFLAGS) -o $@ t3ReplayTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(CRC16)
run: run-t3replay
run-t3replay: t3ReplayTest
	./t3ReplayTest
.PHONY: run-t3replay

# USB / network audio building blocks (docs/spec/usb-audio.md): USRP framing, G.711 mu-law, the link's PTT watchdogs,
# the PCM jitter buffer between drifting clocks (core/usbaudio, not in the firmware yet)
UAUDIO  := usrpTest.c $(CORE)/usbaudio/usrp.c $(CORE)/usbaudio/pcm_slip.c
TESTS   += usrpTest

usrpTest: $(UAUDIO) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) -Wshadow -DUSRP_ADPCM=1 -o $@ $(UAUDIO) -lm

# The shared PCM stream and USRP on the network address (core/usbaudio/audio_mux.c, usrp_net.c) against fake
# gateway, radio core and board
UNET    := usrpNetTest.c $(CORE)/usbaudio/usrp_net.c $(CORE)/hostlink/hostlink_view.c $(CORE)/usbaudio/usrp.c $(CORE)/usbaudio/pcm_slip.c \
           $(CORE)/usbaudio/audio_mux.c $(CORE)/debuglink/dl_fmt.c
TESTS   += usrpNetTest usrpPcmTest usrpNetPcmTest

usrpNetTest: $(UNET) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -DCONFIG_NET_USRP=1 -DUSRP_ADPCM=1 -o $@ $(UNET) -lm

# The same two as a radio with USB networking builds them (USRP_ADPCM 0, config.h): USRP in 16-bit PCM
usrpPcmTest: $(UAUDIO) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) -Wshadow -DUSRP_ADPCM=0 -o $@ $(UAUDIO) -lm

usrpNetPcmTest: $(UNET) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -DCONFIG_NET_USRP=1 -DUSRP_ADPCM=0 -o $@ $(UNET) -lm

run: run-usbaudio
run-usbaudio: usrpTest usrpNetTest usrpPcmTest usrpNetPcmTest
	./usrpTest
	./usrpNetTest
	./usrpPcmTest
	./usrpNetPcmTest
.PHONY: run-usbaudio

# The minimal TCP (core/net/tcp.c) against a scripted peer; tshark checks the segments it wrote to tcpTest.pcap
TESTS   += tcpTest

tcpTest: tcpTest.c $(CORE)/net/tcp.c $(CORE)/net/tcp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ tcpTest.c $(CORE)/net/tcp.c

run: run-tcp
run-tcp: tcpTest
	./tcpTest
ifneq ($(TSHARK),)
	@"$(TSHARK)" -r tcpTest.pcap -o ip.check_checksum:TRUE -o tcp.check_checksum:TRUE -T fields -e _ws.malformed -e _ws.expert.message 2>&1 \
		| grep -i -E "malformed|bad checksum|checksum.*incorrect" > tcpTest.expert || true
	@if [ -s tcpTest.expert ]; then echo "# tshark found problems in tcpTest.pcap"; cat tcpTest.expert; exit 1; else echo "# tshark: tcpTest.pcap has no malformed segments or bad checksums"; fi
endif
.PHONY: run-tcp

# The TCP services (core/net) through the real gateway and TCP, against a scripted TCP peer and fakes of the APRS
# engine and the radio core; tshark checks netSvcTest.pcap and netSvcAdpcmTest.pcap
NETSVC  := netSvcTest.c netSvcCases.c $(CORE)/net/net.c $(CORE)/hostlink/hostlink_view.c $(CORE)/net/tcp.c $(CORE)/net/kiss_tcp.c $(CORE)/aprs/kiss.c \
           $(CORE)/net/http.c $(CORE)/net/radio_ctl.c $(CORE)/net/rigctld.c $(CORE)/net/aprsis.c $(CORE)/net/webctl.c $(CORE)/net/ws.c \
           $(CORE)/dmr/ipGateway.c $(CORE)/debuglink/dl_fmt.c $(CORE)/ui/fmt.c $(CORE)/ui/i18n.c $(DATA)
NETSVC_DEPS  := $(NETSVC) netSvcFakes.h $(wildcard $(CORE)/net/*.h) $(CORE)/dmr/ipGateway.h gen/gz/http_assets_gen.h
NETSVC_FLAGS := -I$(ROOT)/hal -Igen/gz -Wshadow -DCONFIG_MDNS=0 -DCONFIG_TFTP=0 -DCONFIG_NET_USRP=1 -DCONFIG_NET_PPP=1 -DCONFIG_DEBUGLINK=1 \
                -DCONFIG_FOTA=1 -DGFX_INDEXED=1
TESTS   += netSvcTest

netSvcTest: $(NETSVC_DEPS)
	$(CC) $(CFLAGS) $(NETSVC_FLAGS) -o $@ $(NETSVC) $(CRC16)

# The same as a radio without USB networking builds it (USRP_ADPCM 1): GPS fixes slow down while USRP voice is on
TESTS   += netSvcAdpcmTest
netSvcAdpcmTest: $(NETSVC_DEPS)
	$(CC) $(CFLAGS) $(NETSVC_FLAGS) -DUSRP_ADPCM=1 -o $@ $(NETSVC) $(CRC16)

run: run-netsvc
run-netsvc: netSvcTest netSvcAdpcmTest
	./netSvcTest
	./netSvcAdpcmTest
ifneq ($(TSHARK),)
	@for t in netSvcTest netSvcAdpcmTest; do \
		"$(TSHARK)" -r $$t.pcap -o ip.check_checksum:TRUE -o tcp.check_checksum:TRUE -T fields -e _ws.malformed -e _ws.expert.message 2>&1 \
			| grep -i -E "malformed|bad checksum|checksum.*incorrect" > $$t.expert || true; \
		if [ -s $$t.expert ]; then echo "# tshark found problems in $$t.pcap"; cat $$t.expert; exit 1; else echo "# tshark: $$t.pcap has no malformed segments or bad checksums"; fi; \
	done
endif
.PHONY: run-netsvc

# WebSocket pieces for the HTTP server's /ws (core/net/ws.c): SHA-1, base64, the handshake, frame headers
TESTS   += wsTest
wsTest: wsTest.c $(CORE)/net/ws.c $(CORE)/net/ws.h
	$(CC) $(CFLAGS) -Wshadow -o $@ wsTest.c $(CORE)/net/ws.c

run: run-ws
run-ws: wsTest
	./wsTest
.PHONY: run-ws

# The SNMP agent (docs/spec/snmp.md): the BER codec against hand-worked X.690 encodings, SNMPv2c processing, the MIB and
# the notifications (snmpTest); then the agent on a loopback UDP socket against tools/rfoundry_snmp.py and, when installed,
# the system's SNMP command line tools (snmp_peer_check.sh)
SNMPLIB := $(CORE)/snmp/snmp.c $(CORE)/snmp/snmpBer.c $(CORE)/snmp/snmpMib.c
TESTS   += snmpTest snmpPeer

snmpTest: snmpTest.c $(SNMPLIB) $(wildcard $(CORE)/snmp/*.h)
	$(CC) $(CFLAGS) -Wshadow -o $@ snmpTest.c $(SNMPLIB)

snmpPeer: snmpPeer.c $(SNMPLIB) $(wildcard $(CORE)/snmp/*.h)
	$(CC) $(CFLAGS) -Wshadow -o $@ snmpPeer.c $(SNMPLIB)

# The agent's firmware glue (snmp_agent.c: the USB and RF request paths, the RF mailbox and limits, settings, traps)
# on fakes of the radio, the settings and the gateway
TESTS   += snmpAgentTest
snmpAgentTest: snmpAgentTest.c fuzz.h $(CORE)/snmp/snmp_agent.c $(CORE)/app/temp.c $(CORE)/hostlink/hostlink_view.c $(SNMPLIB) $(DATA) $(wildcard $(CORE)/snmp/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_SNMP=1 -DCONFIG_DMR_IP_GATEWAY=1 -DCONFIG_HOTSPOT=0 -o $@ \
		snmpAgentTest.c $(CORE)/snmp/snmp_agent.c $(CORE)/app/temp.c $(CORE)/hostlink/hostlink_view.c $(SNMPLIB) $(DATA) $(CRC16)

run: run-snmp
run-snmp: snmpTest snmpPeer snmpAgentTest
	./snmpTest
	./snmpAgentTest
ifneq ($(PYTHON),)
	./snmp_peer_check.sh
else
	@echo "# snmp_peer_check skipped (no python3)"
endif
.PHONY: run-snmp

# The HTTP status server's asset table (tools/gen_http_assets.py), as the firmware compiles it: every entry decompresses (or is) its file in core/net/http_assets, at its path, with its type
HTTP_ASSETS := $(sort $(wildcard $(ROOT)/core/net/http_assets/*))
TESTS   += httpAssetsTest

gen/gz/http_assets_gen.h: $(HTTP_ASSETS) $(ROOT)/tools/gen_http_assets.py
	@python3 -I $(ROOT)/tools/gen_http_assets.py $@ $(HTTP_ASSETS) > /dev/null
	@touch $@
httpAssetsTest: httpAssetsTest.c $(CORE)/net/http_assets.h gen/gz/http_assets_gen.h
	$(CC) $(CFLAGS) -Igen/gz -o $@ httpAssetsTest.c

run: run-httpassets
run-httpassets: httpAssetsTest
	@mkdir -p out/http_gz
	./httpAssetsTest out/http_gz
	python3 -I $(ROOT)/tools/gen_http_assets.py --check out/http_gz $(HTTP_ASSETS)
.PHONY: run-httpassets

# core/dsp/fxp.h's products from 16-bit halves (what a C-SKY build without HI/LO runs) against the 64-bit ones, as the
# host builds it and as that core does (-DFXP_SPLIT16); and the full-rate codec's output the same either way
# Optimized because its 137 million checks take minutes at -O0
TESTS   += fxpHalvesTest fxpHalvesSplitTest mbeExactTest mbeExactSplitTest mbeExactOptsTest mbeExactOptsSplitTest
fxpHalvesTest: fxpHalvesTest.c $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow $(TESTOPT) -o $@ fxpHalvesTest.c

fxpHalvesSplitTest: fxpHalvesTest.c $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow $(TESTOPT) -DFXP_SPLIT16 -o $@ fxpHalvesTest.c

mbeExactTest: mbeExactTest.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ mbeExactTest.c $(MBE) -lm

mbeExactSplitTest: mbeExactTest.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -DFXP_SPLIT16 -o $@ mbeExactTest.c $(MBE) -lm

# The same with the MBE core's per-frame options built in (CONFIG_MBE_OPTS, on with the 2400 bit/s front end): the
# full-rate CRCs must not move, and the 2400 bit/s codec's own hold with either kind of product
mbeExactOptsTest: mbeExactTest.c $(MBE) $(MBE2400) $(FEC) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_MBE2400=1 -o $@ mbeExactTest.c $(MBE) $(MBE2400) $(FEC) -lm

mbeExactOptsSplitTest: mbeExactTest.c $(MBE) $(MBE2400) $(FEC) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_MBE2400=1 -DFXP_SPLIT16 -o $@ mbeExactTest.c $(MBE) $(MBE2400) $(FEC) -lm

run: run-mbe-halves
run-mbe-halves: fxpHalvesTest fxpHalvesSplitTest mbeExactTest mbeExactSplitTest mbeExactOptsTest mbeExactOptsSplitTest
	./fxpHalvesTest > fxpHalvesTest.out || { cat fxpHalvesTest.out; exit 1; }; tail -1 fxpHalvesTest.out
	./fxpHalvesSplitTest > fxpHalvesSplitTest.out || { cat fxpHalvesSplitTest.out; exit 1; }; tail -1 fxpHalvesSplitTest.out
	./mbeExactTest > mbeExactTest.out || { cat mbeExactTest.out; exit 1; }; tail -1 mbeExactTest.out
	./mbeExactSplitTest > mbeExactSplitTest.out || { cat mbeExactSplitTest.out; exit 1; }; tail -1 mbeExactSplitTest.out
	./mbeExactOptsTest > mbeExactOptsTest.out || { cat mbeExactOptsTest.out; exit 1; }; tail -1 mbeExactOptsTest.out
	./mbeExactOptsSplitTest > mbeExactOptsSplitTest.out || { cat mbeExactOptsSplitTest.out; exit 1; }; tail -1 mbeExactOptsSplitTest.out
.PHONY: run-mbe-halves

# Each board's own host tests (boards/<id>/tests/host.mk): a fragment adds its tests to TESTS and a run-boards:: rule
# that builds and runs them. Sources stay in the board directory; the binaries are built here like the rest
run: run-boards
run-boards::
.PHONY: run-boards
-include $(wildcard $(ROOT)/boards/*/tests/host.mk)

# Every test in TESTS must be run by a group: run: $(TESTS) above expands before the later TESTS += lines, so a test
# missing from its group's run lines is built by no rule and run by none (two were, unnoticed). HELPERS are programs
# a test script drives, not tests of their own
HELPERS := pppPeer cpsSim snmpPeer
run: check-run
check-run:
	@for t in $(filter-out $(HELPERS),$(TESTS)); do \
		grep -qE "(^|[[:space:];&|(])\./$$t([[:space:];>|)]|$$)" $(MAKEFILE_LIST) || \
			{ echo "tests/host: no run group runs $$t (add it to one, or to HELPERS)"; exit 1; }; done
.PHONY: check-run

# The web control page's set (CONFIG_NET_WEBCTL) in its own table: its index.html replaces the plain one, so the two
# can't share a table. A radio with a drawing, and a hand mic's if one has it, gives it its keys.json, radio.svg and
# mic.svg
WEBCTL_SVGS   := $(wildcard $(ROOT)/site/static/img/radios/src/*.svg)
WEBCTL_MIC    := $(firstword $(filter %-mic.svg,$(WEBCTL_SVGS)))
WEBCTL_BOARD  := $(if $(WEBCTL_MIC),$(notdir $(WEBCTL_MIC:-mic.svg=)),$(notdir $(basename $(firstword $(WEBCTL_SVGS)))))
WEBCTL_ASSETS := $(sort $(wildcard $(ROOT)/core/net/webctl_assets/*)) gen/webctl/keys.json gen/webctl/radio.svg \
	$(if $(WEBCTL_MIC),gen/webctl/mic.svg)
TESTS   += httpAssetsTestWebctl

gen/webctl/keys.json: $(ROOT)/tools/gen_webctl_assets.py $(WEBCTL_SVGS) $(ROOT)/boards/$(WEBCTL_BOARD)/$(WEBCTL_BOARD).h
	@python3 -I $(ROOT)/tools/gen_webctl_assets.py $(WEBCTL_BOARD) gen/webctl > /dev/null
gen/webctl/radio.svg gen/webctl/mic.svg: gen/webctl/keys.json
gen/webctl/http_assets_gen.h: $(WEBCTL_ASSETS) $(ROOT)/tools/gen_http_assets.py
	@python3 -I $(ROOT)/tools/gen_http_assets.py $@ $(WEBCTL_ASSETS) > /dev/null
	@touch $@
httpAssetsTestWebctl: httpAssetsTest.c $(CORE)/net/http_assets.h gen/webctl/http_assets_gen.h
	$(CC) $(CFLAGS) -Igen/webctl -o $@ httpAssetsTest.c

run: run-webctlassets
run-webctlassets: httpAssetsTestWebctl
	@mkdir -p out/http_webctl
	./httpAssetsTestWebctl out/http_webctl
	python3 -I $(ROOT)/tools/gen_http_assets.py --check out/http_webctl $(WEBCTL_ASSETS)
.PHONY: run-webctlassets

TESTS += hrc7000LcdcTest
# The LCD controller's byte loops, with its register writes recorded (the test includes lcdc.c)
hrc7000LcdcTest: hrc7000LcdcTest.c $(ROOT)/platform/hrc7000/lcdc.c
	$(CC) $(CFLAGS) -Wshadow -o $@ $<
run: run-hrc-lcdc
run-hrc-lcdc: hrc7000LcdcTest
	./hrc7000LcdcTest
.PHONY: run-hrc-lcdc

TESTS += hrc7000PcmTest
# The harness supplies the RTOS calls; existing empty headers keep it independent of target submodules.
hrc7000PcmTest: hrc7000PcmTest.c $(ROOT)/platform/hrc7000/audio_pcm.c $(ROOT)/platform/hrc7000/audio_pcm.h \
	       $(ROOT)/platform/hrc7000/prompt_fifo.h $(ROOT)/drivers/modem/hrc7000/hrc7000.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Iwatchdog_stub -Wshadow -DCONFIG_VOX=0 -o $@ $<
run: run-hrc-pcm
run-hrc-pcm: hrc7000PcmTest
	./hrc7000PcmTest
.PHONY: run-hrc-pcm
