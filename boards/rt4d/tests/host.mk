# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The RT-4D's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< and $^, which keep the paths they were given.
HERE := $(dir $(lastword $(MAKEFILE_LIST)))
RT4D_TEST_CFLAGS := -DRT4D_HOST_TEST -I$(HERE)..

# The HF6853 framing and checksum (baseband_rt4d.c)
TESTS   += rt4dBasebandTest
rt4dBasebandTest: $(HERE)basebandTest.c $(HERE)../baseband_rt4d.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dBasebandTest
	./rt4dBasebandTest

# The 0x68 command builders (dmr_rt4d.c, baseband_rt4d.c)
TESTS   += rt4dDmrFrameTest
rt4dDmrFrameTest: $(HERE)dmrFrameTest.c $(HERE)../dmr_rt4d.c $(HERE)../audio_bridge.c $(HERE)../baseband_rt4d.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dDmrFrameTest
	./rt4dDmrFrameTest

# The codeplug records and key table (rt4d_codeplug.c)
TESTS   += rt4dCodeplugTest
rt4dCodeplugTest: $(HERE)codeplugRt4dTest.c $(HERE)../rt4d_codeplug.c $(HERE)../dmr_rt4d.c $(HERE)../audio_bridge.c $(HERE)../baseband_rt4d.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dCodeplugTest
	./rt4dCodeplugTest

# KISS framing and the AX.25 helpers (host_link.c)
TESTS   += rt4dKissTest
rt4dKissTest: $(HERE)kissTest.c $(HERE)../host_link.c $(HERE)../host_link.h $(HERE)../rt4d_data.c $(HERE)../rt4d_data.h $(HERE)../rt4d_tlv.c $(HERE)../rt4d_tlv.h $(HERE)../baseband_rt4d.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dKissTest
	./rt4dKissTest

# The board's own arithmetic (boardMathTest.c)
TESTS   += rt4dBoardMathTest
rt4dBoardMathTest: $(HERE)boardMathTest.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dBoardMathTest
	./rt4dBoardMathTest

# AES-256-CTR + CMAC round trip, tamper and key rejection (dmr_data_crypto.c, core/dmr/dmrAes.c)
TESTS   += rt4dDataCryptoTest
rt4dDataCryptoTest: $(HERE)dataCryptoTest.c $(HERE)../dmr_data_crypto.c $(CORE)/dmr/dmrAes.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/dmr/dmrPrivacy.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -I$(CORE) -I$(CORE)/../hal -o $@ $(filter %.c,$^)

run-boards:: rt4dDataCryptoTest
	./rt4dDataCryptoTest

# VFO auto-detect: DMR sync confirmation, false-lock rejection and re-arm hold (vfo_detect.c)
TESTS   += rt4dVfoDetectTest
rt4dVfoDetectTest: $(HERE)vfoDetectTest.c $(HERE)../vfo_detect.c $(HERE)../vfo_detect.h
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dVfoDetectTest
	./rt4dVfoDetectTest

# HF6853 0x68 contract mock (Python model-derived responses over byte stream/pty/stdio).
# Expand HERE now: a later board's host.mk fragment redefines HERE before recipes run.
RT4D_MOCK_DIR := $(HERE)../mock
TESTS   += rt4dHf6853MockTest
rt4dHf6853MockTest: $(RT4D_MOCK_DIR)/test_hf6853_mock.py $(RT4D_MOCK_DIR)/hf6853_mock.py \
		   $(RT4D_MOCK_DIR)/hf6853_frame.py $(RT4D_MOCK_DIR)/rt4d_v52.py $(RT4D_MOCK_DIR)/hf6853_demod_tap.py
	@true

run-boards:: rt4dHf6853MockTest
	python3 $(RT4D_MOCK_DIR)/test_hf6853_mock.py

# HF6853 G.711 mu-law audio bridge helpers and D1 08/B5 opt 7 payloads
TESTS   += rt4dAudioBridgeTest
rt4dAudioBridgeTest: $(HERE)audioBridgeTest.c $(HERE)../audio_bridge.c $(HERE)../audio_bridge.h $(HERE)../baseband_rt4d.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dAudioBridgeTest
	./rt4dAudioBridgeTest

# Compact TLV data container for DMR/P25/NXDN KISS/ATAK payloads (rt4d_tlv.c)
TESTS   += rt4dTlvTest
rt4dTlvTest: $(HERE)tlvTest.c $(HERE)../rt4d_tlv.c $(HERE)../rt4d_tlv.h
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dTlvTest
	./rt4dTlvTest

# VFO auto-detect controller: handoff/re-arm/FM-fallback state machine (vfo_auto.c)
TESTS   += rt4dVfoAutoTest
rt4dVfoAutoTest: $(HERE)vfoAutoTest.c $(HERE)../vfo_auto.c $(HERE)../vfo_auto.h $(HERE)../vfo_detect.c $(HERE)../vfo_detect.h \
		 $(CORE)/mode/mode_profile.c $(CORE)/mode/mode_profile.h
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dVfoAutoTest
	./rt4dVfoAutoTest

# Compact data bridge helpers: TLV MTU fragmentation/reassembly and ACK (rt4d_data.c)
TESTS   += rt4dDataBridgeTest
rt4dDataBridgeTest: $(HERE)dataBridgeTest.c $(HERE)../rt4d_data.c $(HERE)../rt4d_data.h $(HERE)../rt4d_tlv.c $(HERE)../rt4d_tlv.h
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dDataBridgeTest
	./rt4dDataBridgeTest

# HF6853 audio stream framing: D1 08 capture -> 20 ms block -> paced B5 opt 7 playback (audio_stream.c)
TESTS   += rt4dAudioStreamTest
rt4dAudioStreamTest: $(HERE)audioStreamTest.c $(HERE)../audio_stream.c $(HERE)../audio_stream.h $(HERE)../audio_bridge.c $(HERE)../audio_bridge.h $(HERE)../baseband_rt4d.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dAudioStreamTest
	./rt4dAudioStreamTest

# HF6853 audio service glue: D1 08 queue -> 20 ms stream -> paced B5 opt 7 + FIFO free query (audio_service.c)
TESTS   += rt4dAudioServiceTest
rt4dAudioServiceTest: $(HERE)audioServiceTest.c $(HERE)../audio_service.c $(HERE)../audio_service.h $(HERE)../audio_stream.c $(HERE)../audio_stream.h $(HERE)../audio_bridge.c $(HERE)../audio_bridge.h $(HERE)../baseband_rt4d.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dAudioServiceTest
	./rt4dAudioServiceTest

# Voice-memory overlay state: storage buffer lend, power-off drain and release (voice_overlay.c)
TESTS   += rt4dOverlayTest
rt4dOverlayTest: $(HERE)overlayTest.c $(HERE)../voice_overlay.c $(HERE)../voice_overlay.h
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -o $@ $(filter %.c,$^)

run-boards:: rt4dOverlayTest
	./rt4dOverlayTest

# PCM audio HAL over the HF6853 bridge: hal_audio_t start/stop, speaker route, paced B5 opt 7 (audio_hal.c)
TESTS   += rt4dAudioHalTest
rt4dAudioHalTest: $(HERE)audioHalTest.c $(HERE)../audio_hal.c $(HERE)../audio_hal.h $(HERE)../audio_service.c $(HERE)../audio_service.h $(HERE)../audio_stream.c $(HERE)../audio_stream.h $(HERE)../audio_bridge.c $(HERE)../audio_bridge.h $(HERE)../baseband_rt4d.c
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -I$(ROOT)/hal -o $@ $(filter %.c,$^)

run-boards:: rt4dAudioHalTest
	./rt4dAudioHalTest

# On-chip receive simulator generator: P25/NXDN/DMR/noise frames, audio, stress and burst modes (sim_rt4d.c)
TESTS   += rt4dSimTest
rt4dSimTest: $(HERE)simTest.c $(HERE)../sim_rt4d.c $(HERE)../sim_rt4d.h $(HERE)../sim_vectors.h
	$(CC) $(CFLAGS) $(RT4D_TEST_CFLAGS) -DRT4D_K1_UPDATE -o $@ $(filter %.c,$^)

run-boards:: rt4dSimTest
	./rt4dSimTest
