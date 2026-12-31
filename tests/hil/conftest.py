# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""pytest set-up for the hardware-in-the-loop tests (README.md): the options, the markers, and the boards' own
tests (boards/<id>/hil) added to a run of this directory. The hooks and fixtures (the radio, the SDR bench, the
restore after every test, the opt-in skips) are in hil_plugin.py."""
import argparse
import glob
import os

import bringup_plugin
import hil_config
import hil_plugin
import hil_run

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))


def _times(text):
    """An option's count of runs, 0 or more"""
    if not text.isdigit():
        raise argparse.ArgumentTypeError(f"{text!r} isn't a number of times")
    return int(text)


def pytest_addoption(parser):
    g = parser.getgroup("rfoundry-hil", "RadioFoundry hardware-in-the-loop")
    g.addoption("--radio-port", default=os.environ.get("RFOUNDRY_PORT"),
                help="the radio's serial port or udp:ADDR (default: $RFOUNDRY_PORT, the only USB 1FC9:0094 device, else the "
                     "one radio in USB network mode)")
    g.addoption("--allow-rf", action="store_true",
                help="tests may transmit (the SDR bench's transmitter; the radio only in tests marked radio_tx)")
    g.addoption("--m17-bench", action="store_true",
                help="run the receive-only codec bench on the selected M17 channel")
    g.addoption("--allow-service-stop", action="store_true",
                help="accepted and ignored: a bench board stops nothing (bench_service tests need only --bench-api)")
    g.addoption("--allow-usb-switch", action="store_true",
                help="tests may switch the radio's USB personality to the network adapter (it re-enumerates; the "
                     "test switches it back over UDP), or on a radio without one run pppd on its serial port")
    g.addoption("--radio-tx-watts", type=float, default=None,
                help="W: on-air tests key the radio at its lowest power level named at least this (a bench that can't "
                     "hear the lowest level through a dummy load); default the lowest level. Ham APRS keeps the lowest")
    g.addoption("--sfr-freq", type=float, default=None,
                help="MHz: the SFR test channels' frequency (test_sfr_standalone); default --dmr-freq")
    g.addoption("--ambe", default=os.environ.get("RFOUNDRY_HIL_AMBE"),
                help="AMBE+2 speech, 9-byte frames ($RFOUNDRY_HIL_AMBE), in place of the test voice set "
                     "(tests/data/voice) in test_dmr_voice, test_dmr_audio_smoke, test_nxdn_rx_speech, "
                     "test_ysf_rx_speech and test_speaker_ear; test_usrp sends speech only with it. Never commit "
                     "recordings")
    g.addoption("--imbe", default=os.environ.get("RFOUNDRY_HIL_IMBE"),
                help="full-rate speech, 11-byte frames ($RFOUNDRY_HIL_IMBE), in place of the test voice set's "
                     "(tests/data/voice/test_transmission.imbe) in test_p25_rx_speech")
    g.addoption("--usrp-seconds", type=float, default=60.0,
                help="s: the length of test_usrp's long transmit and receive soaks (up to 175: the radio unkeys a host "
                     "transmission at 180 s)")
    g.addoption("--shots", default=None, help="directory for screenshots taken by the tests")
    g.addoption("--bench-wait-max", type=float, default=float(os.environ.get("RFOUNDRY_SDR_BENCH_WAIT_MAX", "900")),
                help="s: a test that would wait longer for a shared SDR bench (rfoundry-benchd) is skipped")
    g.addoption("--bench-api", default=os.environ.get("RFOUNDRY_BENCH_API"), metavar="HOST[:PORT]",
                help="a bench board (the bench line protocol, TCP 7373): it runs the "
                     "bench's jobs and receives (tests/hil/README.md)")
    g.addoption("--bench-api-rx", default=os.environ.get("RFOUNDRY_BENCH_API_RX"), metavar="HOST[:PORT]",
                help="a second bench board for bursts and captures (default: --bench-api's): a half-duplex board "
                     "can't hear while it transmits")
    g.addoption("--bench-api-level", type=int, default=(int(os.environ["RFOUNDRY_BENCH_API_LEVEL"])
                                                        if os.environ.get("RFOUNDRY_BENCH_API_LEVEL") else None),
                metavar="0-255", help="the bench board's transmit level for its jobs and FM (default: the board's own)")
    g.addoption("--bench-api-tx-port", type=int, choices=(1, 2),
                default=(int(os.environ["RFOUNDRY_BENCH_API_TX_PORT"])
                         if os.environ.get("RFOUNDRY_BENCH_API_TX_PORT") else None),
                metavar="1|2", help="the bench board's transmit port for its jobs and signals, on a board with two "
                                    "(bench-api.md 14.11): 2 when the radio is cabled to the second; a job that keys "
                                    "on port 1 only (a repeater, the data responder) then skips")
    g.addoption("--continue-on-bench-error", action="store_true",
                help="a bench transmit fault (the bench board sent zeros or fell behind) is a warning; without it the "
                     "run stops there, as for any rig fault")
    g.addoption("--max-foff", type=float, default=500.0, help="Hz: largest carrier offset the TX tests accept")
    g.addoption("--allow-codeplug-write", action="store_true",
                help="tests may write the radio's codeplug (marker codeplug_write): only the HIL zone's entries "
                     "and the scratch entries hil_zone.py names, taken back afterwards; the ID database tests replace "
                     "the radio's DMR ID database with the test ID list and leave it (nothing is backed up)")
    g.addoption("--keep-codeplug", action="store_true",
                help="don't add or update the HIL zone (README.md, The HIL zone), which a run writes by default and "
                     "leaves in the codeplug: the tests that need its channels skip")
    g.addoption("--iddb-users", default=os.environ.get("RFOUNDRY_HIL_IDDB_USERS"), metavar="CSV",
                help="RadioID's user list (user.csv, env RFOUNDRY_HIL_IDDB_USERS): test_iddb_whole_room writes it, "
                     "each text as the editor's default (callsign, first name, city, state), instead of a synthetic one")
    g.addoption("--full-transfer", action="store_true",
                help="run the slow protocols' whole-image tests (test_cps_full_image, test_tftp_write): the codeplug "
                     "read and written whole over CPS or TFTP; the default tests move one sector")
    g.addoption("--midcall", nargs="?", type=_times, const=1, default=0, metavar="TIMES",
                help="run test_midcall, tuning during calls (README.md, Mid-call tuning); TIMES over for a fault that "
                     "comes and goes (default once)")
    g.addoption("--iddb-whole-room", action="store_true",
                help="run test_iddb_whole_room: the ID database's whole room written and read back (long: about 40 "
                     "minutes on a radio with a NAND range); with --allow-codeplug-write")
    g.addoption("--firmware-image", default=os.environ.get("RFOUNDRY_HIL_FIRMWARE_IMAGE"),
                help="the .bin the radio was flashed with (env RFOUNDRY_HIL_FIRMWARE_IMAGE; _install.bin for a board with a "
                     "BL2): test_support_info checks the radio's image hash against its SHA-256")
    g.addoption("--fota-from", default=os.environ.get("RFOUNDRY_HIL_FOTA_FROM"), metavar="OLD.bin",
                help="test_fota: the application image the radio runs (rfoundry_<board>.bin, not _install.bin; env "
                     "RFOUNDRY_HIL_FOTA_FROM); with --fota-image and --allow-reboot")
    g.addoption("--fota-image", default=os.environ.get("RFOUNDRY_HIL_FOTA_IMAGE"), metavar="NEW.bin",
                help="test_fota: a rebuild of the same board with another build time, sent as a delta from --fota-from, "
                     "then back (env RFOUNDRY_HIL_FOTA_IMAGE)")
    g.addoption("--fota-key", default=os.environ.get("RFOUNDRY_HIL_FOTA_KEY"), metavar="KEY.pem",
                help="test_fota: sign every push with this private key, the one in the radio's key slot 0 (env "
                     "RFOUNDRY_HIL_FOTA_KEY)")
    g.addoption("--manual", action="store_true",
                help="a person is at the radio: run the tests that ask for something done by hand (marker manual)")
    g.addoption("--mic-inject", action="store_true",
                help="test_mic_uart_inject (with --allow-rf) and test_line_noise_no_ptt may send test tones on the "
                     "radio's serial line at a low baud rate (its programming cable's line reaches the mic input and "
                     "the PTT pin on some radios)")
    g.addoption("--mic-inject-any", action="store_true",
                help="test_mic_uart_inject on a board without a measured cable-to-mic path")
    g.addoption("--allow-reboot", action="store_true",
                help="tests may restart the radio (marker reboot: the settings persistence check)")
    g.addoption("--roam-rx", type=float, default=None,
                help="MHz: test_roaming's bench repeater site as the radio sees it, the radio's receive frequency "
                     "(the bench_repeater job's --tx); no default: a pair you are licensed for")
    g.addoption("--roam-tx", type=float, default=None,
                help="MHz: the radio's transmit frequency of that site (the bench_repeater job's --rx)")
    g.addoption("--split-rx-port", default=os.environ.get("RFOUNDRY_SPLIT_RX_PORT"),
                help="test_split_pair: the second radio's port, the RX half (the --radio-port radio is the TX half)")
    g.addoption("--split-ms-port", default=os.environ.get("RFOUNDRY_SPLIT_MS_PORT"),
                help="test_split_pair_handheld: a third radio, the subscriber calling into the pair (its current "
                     "DMR channel is edited for the run and put back)")
    g.addoption("--split-ms-ts", default="1,2", help="test_split_pair_handheld: the subscriber's slots, in turn")
    g.addoption("--sfr-talker-port", default=os.environ.get("RFOUNDRY_SFR_TALKER_PORT"),
                help="test_sfr_chain_rfoundry_user: a RadioFoundry radio as the SFR user that talks (a user-role channel on "
                     "--sfr-freq); the --radio-port radio is the repeater")
    g.addoption("--sfr-listener-port", default=os.environ.get("RFOUNDRY_SFR_LISTENER_PORT"),
                help="test_sfr_chain_rfoundry_user: a RadioFoundry radio as the SFR user that listens (a user-role channel on "
                     "--sfr-freq)")
    g.addoption("--sfr-listen-modes", default="0,1",
                help="test_sfr_chain_rfoundry_user: the listener's receive modes (setting sfr_rx), one call each")
    g.addoption("--strong-peer-port", default=os.environ.get("RFOUNDRY_STRONG_PEER_PORT"),
                help="test_dmr_audio_rx_strong_peer: a second RadioFoundry radio a few meters from the --radio-port "
                     "radio that sends one DMR call at its lowest power on --dmr-freq (it must read -40 dBm or more)")
    g.addoption("--peer-port", default=os.environ.get("RFOUNDRY_PEER_PORT"),
                help="a second RadioFoundry radio that receives from the --radio-port radio (test_zone_share's "
                     "receiver; the HIL entries it imports are taken back)")
    g.addoption("--split-out-mhz", type=float, default=None,
                help="MHz: test_split_pair, the repeater output the TX half sends on (its input is --dmr-freq, where "
                     "the bench calls); no default: one you may transmit on, inside the SDR's shared window")
    g.addoption("--split-tx-mhz", type=float, default=None,
                help="MHz: test_dmr_tx_split_repeater, the radio's TX frequency on its DMR test channel made split "
                     "(the bench repeater's input; its output is --dmr-freq); no default: one you may transmit on")
    g.addoption("--repeater-out-mhz", type=float, default=None,
                help="MHz: test_dmr_repeater_keyup, a real duplex DMR repeater's output, which answers a wake-up "
                     "(the radio's RX on its DMR test channel made duplex); no default")
    g.addoption("--repeater-in-mhz", type=float, default=None,
                help="MHz: test_dmr_repeater_keyup, that repeater's input (the radio's TX); no default: one you may "
                     "transmit on")
    g.addoption("--repeater-cc", type=int, default=None,
                help="test_dmr_repeater_keyup: that repeater's color code (default --dmr-cc)")
    g.addoption("--repeater-keyups", type=int, default=14,
                help="test_dmr_repeater_keyup: key-ups timed around the repeater's hang end, after the two that wake "
                     "it and measure the hang")
    g.addoption("--outbound-mhz", type=float, default=None,
                help="MHz: test_dmr_outbound_voice, a repeater's output the bench board sends BS bursts on; the radio "
                     "needs a duplex DMR channel receiving it (TX differs from RX); no default: one you may transmit on")
    g.addoption("--am-mhz", type=float, default=None,
                help="MHz: test_am_rx, the AM test frequency in the air band (108-137) the bench board sends full-carrier "
                     "AM on and the radio's VFO receives; the bench transmits on it: a cabled setup unless the frequency "
                     "is approved for the air; no default")
    g.addoption("--no-gps", action="store_true",
                help="the radio has no GPS module fitted (a board that takes one, such as a variant without it): "
                     "test_gps_nmea skips instead of failing")
    g.addoption("--split-calls", type=int, default=1,
                help="test_dmr_tx_split_repeater: key up this many times in one run (the split is written and "
                     "restored once; every call needs a fresh repeater start)")
    g.addoption("--roam-beacon", type=float, default=20.0,
                help="s: test_roaming's beacon tests, the bench repeater's beacon interval (set on the radio too)")
    g.addoption("--roam-beacon-len", type=int, default=3,
                help="s: their beacon duration (the bench_repeater job's --beacon-len, the radio's roam_beacon_len_s)")
    g.addoption("--aprs-ssid", type=int, default=15, help="test_aprs on air: the SSID sent (restored afterwards)")
    g.addoption("--mic-gain-steps", default="3,5,7",
                help="test_mic_gain: the Mic gain steps (0-10, 2 dB a step, 5 = the board's level) keyed at each "
                     "bandwidth, one over per step")
    g.addoption("--mic-gain-window", type=float, default=30.0,
                help="test_mic_gain: seconds the SDR bench records per over (unplug, key, talk, release in it)")
    g.addoption("--dmrip-relay", default=os.environ.get("RFOUNDRY_DMRIP_RELAY"), metavar="route|HOST[:PORT]",
                help="test_debuglink_dmrip over the air: the IP gateway's way to the radio (route: this host's route "
                     "to 12.0.0.0/8; HOST[:PORT]: a relay)")
    hil_config.add_options(g)
    hil_run.add_options(g)
    bringup_plugin.add_options(parser)


def pytest_configure(config):
    hil_config.configure(config)        # the rig's values: none has a default here
    # The hooks and fixtures are a plugin, not this conftest, so they also reach the boards' own tests
    # (boards/<id>/hil), which lie outside this directory
    config.pluginmanager.register(hil_plugin, "rfoundry-hil")
    config.pluginmanager.register(hil_run.Plugin(config), "rfoundry-hil-run")
    config.pluginmanager.register(bringup_plugin.Plugin(config), "rfoundry-bringup")
    # A run of this whole directory also runs every board's own HIL tests; each skips other_board on other radios
    if any(os.path.abspath(str(a).split("::")[0]) == HERE for a in config.args):
        config.args += sorted(d for d in glob.glob(os.path.join(ROOT, "boards", "*", "hil"))
                              if glob.glob(os.path.join(d, "test_*.py")))
    config.addinivalue_line("markers", "rf: transmits (needs --allow-rf)")
    config.addinivalue_line("markers", "rf_fallback: the test checks --allow-rf itself if its fallback needs to transmit")
    config.addinivalue_line("markers", "bench_service: uses the bench board's transmitter or receiver through a "
                            "session (needs --bench-api, skips without one)")
    config.addinivalue_line("markers", "sdr_rx: uses the bench board's receiver and no transmitter. With bench_modem "
                            "on the same test: both")
    config.addinivalue_line("markers", "bench_modem: uses the bench board's transmitter (it transmits to the radio, "
                            "listens to it or acts as a repeater); no SDR receiver. With sdr_rx on the same test: both")
    config.addinivalue_line("markers", "sdr_or_modem: the receiver or the transmitter, either will do (the test "
                            "accepts what one of them heard)")
    config.addinivalue_line("markers", "radio_tx: the radio under test transmits (needs --allow-rf)")
    config.addinivalue_line("markers", "codeplug_write: writes the radio's codeplug, only the harness's own entries, "
                            "taken back afterwards (needs --allow-codeplug-write)")
    config.addinivalue_line("markers", "reboot: restarts the radio (needs --allow-reboot)")
    config.addinivalue_line("markers", "hil_channels(*keys): the HIL zone channels the test selects "
                            "(Radio.hil_channel; hil_zone.specs names them)")
    # pyserial's rfc2217 client warns on every port open, which buries the real summary
    config.addinivalue_line("filterwarnings", "ignore:set(Daemon|Name)\\(\\) is deprecated:DeprecationWarning")
    config.addinivalue_line("markers", "usb_switch: switches the USB personality (needs --allow-usb-switch)")
    config.addinivalue_line("markers", "manual: asks a person at the radio to do something (needs --manual and -s)")
    config.addinivalue_line("markers", "by_ear: a manual test that asks whether the speaker plays a sound; without "
                            "--manual the microphone (--microphone) listens instead")
    config.addinivalue_line("markers", "midcall: tunes the radio during calls (needs --midcall)")
    config.addinivalue_line("markers", "audio_smoke: the DMR audio smoke tests (test_dmr_audio_smoke.py), part of every "
                            "bench pass")
