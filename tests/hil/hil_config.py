# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The test rig's own values: frequencies, color code, talkgroup, the operator's callsign and the frequencies
the rig may transmit on (README.md, "The rig's configuration"). None of them has a default in the repository: each
comes from the command line, else $RFOUNDRY_HIL_<NAME>, else the rig's TOML file (--hil-config, else
$RFOUNDRY_HIL_CONFIG, else ~/.config/rfoundry/hil.toml), whose keys are the option names with _ for -. A test that
needs a value no one gave skips (kind opt_in). With --allow-rf, every transmit frequency given must be in tx_mhz,
and the bench client refuses to key anywhere else.

The file's [board.<id>] table (the id in boards/) holds one radio's run: with --hil-board <id> (tools/bringup.py run
passes its --radio) its values come before the file's top level, and it may also give any other option that takes a
value (--bench-api, --split-tx-mhz, --sfr-freq ...), so every run of that radio gets the same ones. The command line
and the environment still come first. A flag (the --allow-* ones) stays on the command line: a file never grants a
transmission."""
import os

import pytest

DEFAULT_FILE = "~/.config/rfoundry/hil.toml"
TX_TOL_MHZ = 1e-6

# The digital modes' test frequencies that default to --dmr-freq
DMR_FREQ_DEFAULT = ("p25-mhz", "nxdn-mhz", "ysf-mhz")

# option name -> (type, help, the radio or the bench transmits on it)
RIG = {
    "dmr-freq": (float, "MHz: the DMR test channel (simplex, the radio's channel or VFO on it)", True),
    "dmr-cc": (int, "the DMR test channel's color code; the bench calls use the channel's own color code instead",
               False),
    "dmr-tg": (int, "the talkgroup the bench transmitter calls (in the radio channel's RX group list); the bench calls "
               "go to the channel's own group talk target instead, else a private call to the radio's ID", False),
    "emergency-peer-id": (int, "optional private DMR destination for the emergency key-hold bench test", False),
    "fm-mhz": (float, "MHz: the FM test frequency (the radio's VFO)", True),
    "p25-mhz": (float, "MHz: the P25 test frequency (the radio's VFO; test_p25_tx_off_air; default --dmr-freq)", True),
    "p25-trunk-channel": (str, "the name of a stored P25 trunked channel (kind 3) whose system's control channel is "
                               "heard at the rig (test_p25_trunk_follow; receive only)", False),
    "p25-cc-mhz": (float, "MHz: where the bench plays a P25 control channel for test_p25_trunk_tx", True),
    "p25-cc-in-mhz": (float, "MHz: that control channel's inbound frequency, where the radio sends its requests "
                             "(test_p25_trunk_tx)", True),
    "p25-voice-mhz": (float, "MHz: where the radio transmits on the voice channel the bench's control channel grants "
                             "(its inbound side; test_p25_trunk_tx)", True),
    "p25-site-mhz": (float, "MHz: the control channel of a P25 site one bench transmitter plays whole; Phase 1 voice "
                            "12.5 kHz above, two Phase 2 carriers 37.5 and 50 kHz above (test_p25_trunk_phase_mix, "
                            "test_p25_trunk_phase2_load)",
                     True),
    "p25-voice-out-mhz": (float, "MHz: where a second bench transmitter plays the call the bench's control channel "
                                 "grants (the voice channel's outbound side; test_p25_trunk_rx)", True),
    "nxdn-mhz": (float, "MHz: the NXDN test frequency (the radio's VFO; test_nxdn_tx_off_air; default --dmr-freq)", True),
    "ysf-mhz": (float, "MHz: the YSF test frequency (the radio's VFO; test_ysf_tx_off_air)", True),
    "tune-a-mhz": (float, "MHz: the channel the radio leaves mid-call (test_midcall; the bench transmits on it)", True),
    "tune-b-mhz": (float, "MHz: the channel the radio changes to mid-call (test_midcall; the bench transmits on it), "
                          "25 to 50 kHz from --tune-a-mhz: one bench transmitter sends both", True),
    "noaa-mhz": (float, "MHz: a NOAA weather radio station heard at the rig (test_fm; receive only)", False),
    "vhf-fm-mhz": (float, "MHz: a VHF FM frequency the bench transmits on (test_fm: receive in the VHF band)", True),
    "aprs-test-mhz": (float, "MHz: test_aprs's AFSK frequency, an amateur simplex frequency that is not an APRS "
                             "frequency", True),
    "aprs-dmr-dst": (int, "test_aprs DMR position: the destination ID", False),
    "callsign": (str, "the licensed operator's callsign: everything the tests send that carries one (APRS, CW ID, "
                      "talker alias), RAM only on the radio", False),
    "microphone": (str, "an ALSA capture device (arecord -D, e.g. plughw:1,0) whose microphone is at the radio's "
                        "speaker: the speaker tests (test_speaker.py)", False),
    "mic-processed": (int, "1: the microphone has processing of its own that alters a tone's length and the silences "
                           "(a headset's noise suppression): the speaker tests check each tone's start, and the "
                           "radio's stream counters for the rest", False),
    "wattmeter-mhz": (str, "MHz, comma separated: where the wattmeter check keys every power level (test_fm_tx "
                           "--manual; default 445,146, the middle of where hams transmit on 70 cm and 2 m); each "
                           "must be in tx_mhz", True),
    "t3-rx-mhz": (float, "MHz: a Tier III site's control channel as the radio receives it (test_t3_site; the site is "
                         "the rig's own, always on the air)", False),
    "t3-tx-mhz": (float, "MHz: that control channel's inbound frequency, where the radio transmits (test_t3_site)",
                  True),
    "t3-payload-tx-mhz": (str, "MHz, comma separated: the Tier III site's payload channels' inbound frequencies, "
                                "where the radio transmits once granted, when they aren't the control channel's "
                                "(test_t3_site); each must be in tx_mhz", True),
    "t3-lcn": (int, "the Tier III control channel's logical channel number", False),
    "t3-system": (str, "the Tier III site's identity MODEL,NET,SITE (model 0 tiny, 1 small, 2 large, 3 huge)", False),
    "t3-cc": (int, "the Tier III site's color code", False),
    "t3-tg": (int, "the talkgroup test_t3_site registers with and calls", False),
    "t3-own-id": (int, "the DMR ID the radio uses on the Tier III site (test_t3_site; default: its codeplug ID)",
                  False),
    "t3-peer": (int, "a second radio ID the Tier III site grants individual calls to (test_t3_private_call)", False),
    "t3-broadcast-tg": (int, "a talkgroup the Tier III site takes broadcast calls to (test_t3_broadcast)",
                        False),
    "t3-tg-list": (str, "talkgroups, comma separated, the radio subscribes to after --t3-tg as a list "
                        "(test_t3_reg_list)", False),
    "t3-bench-site": (str, "MHz OUT:IN pairs, comma separated, the first the control channel: the bench board "
                           "(--bench-api) runs this Tier III site for test_t3_site, one carrier a composite control "
                           "channel, with two simulated radios, and the --t3-* options left out follow from it; the "
                           "bench transmits on each OUT and the radio on each IN, so each must be in tx_mhz", False),
    "t3-call-cmd": (str, "a shell command that has another radio on the Tier III site make one group call to --t3-tg "
                         "carrying speech (test_t3_follow_speech); it returns once the call is asked for", False),
    "t3-cease-cmd": (str, "a shell command that has the Tier III site end the radio's over on --t3-tg with a reverse "
                          "channel cease, e.g. another radio's transmit interrupt (test_t3_cease); it returns once "
                          "that is asked for", False),
    "tx-mhz": (str, "MHz, comma separated: the frequencies this rig may transmit on (the radio and the bench); "
                    "--allow-rf needs it", False),
}
# the transmit frequencies among the other options (None when not given)
TX_OPTIONS = ("dmr-freq", "fm-mhz", "p25-mhz", "aprs-test-mhz", "sfr-freq", "roam-rx", "roam-tx", "split-out-mhz",
              "split-tx-mhz", "outbound-mhz", "am-mhz", "vhf-fm-mhz", "repeater-in-mhz", "t3-tx-mhz", "p25-cc-mhz",
              "p25-cc-in-mhz", "p25-voice-mhz", "p25-voice-out-mhz", "p25-site-mhz", "nxdn-mhz", "ysf-mhz",
              "tune-a-mhz", "tune-b-mhz")


def add_options(g):
    g.addoption("--hil-config", default=None, metavar="TOML",
                help=f"the rig's values (default $RFOUNDRY_HIL_CONFIG, else {DEFAULT_FILE} when it exists)")
    g.addoption("--hil-board", default=os.environ.get("RFOUNDRY_HIL_BOARD"), metavar="ID",
                help="the board whose [board.<id>] table in the rig's file applies (default $RFOUNDRY_HIL_BOARD; "
                     "tools/bringup.py run passes its --radio)")
    for name, (_, text, _) in RIG.items():
        g.addoption(f"--{name}", default=None, help=f"{text} (or ${env_name(name)}, or {key(name)} in the rig's file)")


def env_name(name):
    return "RFOUNDRY_HIL_" + name.upper().replace("-", "_")


def key(name):
    return name.replace("-", "_")


def _file(config):
    path = config.getoption("--hil-config") or os.environ.get("RFOUNDRY_HIL_CONFIG")
    if path == "none":          # no rig file (tools/ci.sh: the checks don't depend on the rig)
        return {}, None
    explicit = path is not None
    path = os.path.expanduser(path or DEFAULT_FILE)
    if not os.path.exists(path):
        if explicit:
            raise pytest.UsageError(f"the rig's file {path} doesn't exist")
        return {}, None
    try:
        import tomllib
    except ImportError:         # Python before 3.11
        raise pytest.UsageError(f"reading {path} needs Python 3.11 or later (tomllib)")
    with open(path, "rb") as f:
        try:
            return tomllib.load(f), path
        except tomllib.TOMLDecodeError as e:
            raise pytest.UsageError(f"the rig's file {path}: {e}")


def _parse(name, v, typ, where):
    if name == "tx-mhz":
        items = v if isinstance(v, (list, tuple)) else str(v).replace(",", " ").split()
        try:
            return [float(x) for x in items]
        except ValueError:
            raise pytest.UsageError(f"{name} from {where}: {v!r} is not a list of MHz")
    try:
        return typ(v)
    except (TypeError, ValueError):
        raise pytest.UsageError(f"{name} from {where}: {v!r} is not a {typ.__name__}")


CONFIG = None   # the run's pytest config, once configure() ran


def configure(config):
    """Fill every rig option from the environment or the file, then check the transmit frequencies."""
    global CONFIG
    CONFIG = config
    data, path = _file(config)
    boards = data.pop("board", {})
    for k in data:
        # exactly key(name): a hyphenated key would pass a looser test and then never be read
        if k not in {key(n) for n in RIG} | {key(n) for n in TX_OPTIONS}:
            raise pytest.UsageError(f"{path}: unknown key {k!r} (keys: {', '.join(key(n) for n in RIG)}, "
                                    f"{', '.join(key(n) for n in TX_OPTIONS if n not in RIG)}, [board.<id>])")
    board = config.getoption("--hil-board")
    own = dict(boards.get(board, {})) if board else {}
    for k, v in list(own.items()):
        if k in {key(n) for n in RIG} | {key(n) for n in TX_OPTIONS}:
            data[k] = v         # the board's value before the file's top level
            continue
        if k == "radio_port":
            raise pytest.UsageError(f"{path} [board.{board}]: radio_port: ports move when cables do, give it on the "
                                    "command line")
        cur = getattr(config.option, k, None) if hasattr(config.option, k) else KeyError
        if cur is KeyError or isinstance(cur, bool) or isinstance(v, bool):
            why = "a flag stays on the command line" if cur is not KeyError else "no such option"
            raise pytest.UsageError(f"{path} [board.{board}]: {k!r}: {why}")
        if cur is None:         # not given on the command line or by its environment variable
            setattr(config.option, k, v)
    for name in list(RIG) + [n for n in TX_OPTIONS if n not in RIG]:
        dest = key(name)
        typ = RIG[name][0] if name in RIG else float
        v = getattr(config.option, dest, None)
        where = f"--{name}"
        if v is None and os.environ.get(env_name(name)):
            v, where = os.environ[env_name(name)], f"${env_name(name)}"
        if v is None and dest in data:
            v, where = data[dest], f"{path}"
        setattr(config.option, dest, None if v is None else _parse(name, v, typ, where))
    bench_site_defaults(config)
    # Every digital voice mode runs on the DMR test channel unless the rig names a frequency of its own: one leased
    # simplex frequency serves them all, so no protocol's tests skip for want of one
    for name in DMR_FREQ_DEFAULT:
        if getattr(config.option, key(name)) is None:
            setattr(config.option, key(name), config.option.dmr_freq)
    if config.option.callsign is not None:
        config.option.callsign = config.option.callsign.strip().upper()
    if config.getoption("--allow-rf"):
        allowed = config.option.tx_mhz or []
        given = {n: getattr(config.option, key(n)) for n in TX_OPTIONS if getattr(config.option, key(n)) is not None}
        if given and not allowed:
            raise pytest.UsageError("--allow-rf: give the frequencies this rig may transmit on (--tx-mhz, "
                                    f"${env_name('tx-mhz')} or tx_mhz in the rig's file)")
        given.update({f"t3-payload-tx-mhz {mhz_text(f)}": f for f in t3_payload_tx_mhz(config)})
        given.update({f"t3-bench-site {mhz_text(f)}": f for pair in t3_bench_site(config) for f in pair})
        bad = {n: f for n, f in given.items() if not tx_allowed(config, f)}
        if bad:
            raise pytest.UsageError("transmit frequencies not in tx_mhz: "
                                    + ", ".join(f"--{n}" if " " in n else f"--{n} {mhz_text(f)}" for n, f in bad.items()))


def mhz_text(f):
    """MHz as given, to the Hz (:g keeps six digits: 439.2375 would read 439.238)"""
    return f"{f:.6f}".rstrip("0").rstrip(".")


def tx_allowed(config, mhz):
    """mhz is one of the rig's transmit frequencies (tx_mhz); config None: this run's"""
    config = config or CONFIG
    return config is not None and any(abs(mhz - a) < TX_TOL_MHZ for a in (config.option.tx_mhz or []))


WATTMETER_MHZ = (445.0, 146.0)     # the middle of where hams transmit on 70 cm and 2 m


def wattmeter_mhz(config=None):
    """The wattmeter check's frequencies (MHz): --wattmeter-mhz, else WATTMETER_MHZ"""
    config = config or CONFIG
    v = getattr(config.option, key("wattmeter-mhz"), None) if config is not None else None
    return [float(x) for x in str(v).replace(",", " ").split()] if v else list(WATTMETER_MHZ)


def t3_payload_tx_mhz(config=None):
    """The Tier III payload channels' transmit frequencies (MHz): --t3-payload-tx-mhz, else none"""
    config = config or CONFIG
    v = getattr(config.option, key("t3-payload-tx-mhz"), None) if config is not None else None
    try:
        return [float(x) for x in str(v).replace(",", " ").split()] if v else []
    except ValueError:
        raise pytest.UsageError(f"--t3-payload-tx-mhz {v!r}: MHz, comma separated")


# The site the bench runs (--t3-bench-site): what the other --t3-* options are when the rig gives none
BENCH_SITE_SYSTEM = "1,5,1"         # small, net 5, site 1
BENCH_SITE_AIR_ID = 1000001         # the first simulated radio; the second is the next ID
BENCH_SITE_TG = 1


def t3_bench_site(config=None):
    """The carriers of the Tier III site the bench runs, [(out, in) MHz], the first the control channel; [] none"""
    config = config or CONFIG
    v = getattr(config.option, key("t3-bench-site"), None) if config is not None else None
    if not v:
        return []
    try:
        cars = [tuple(float(f) for f in pair.split(":")) for pair in str(v).replace(",", " ").split()]
    except ValueError:
        cars = []
    if not cars or len(cars) > 4 or any(len(c) != 2 for c in cars):
        raise pytest.UsageError(f"--t3-bench-site {v!r}: 1 to 4 OUT:IN pairs in MHz, comma separated")
    return cars


def bench_site_defaults(config):
    """The --t3-* options the bench's site gives, where the rig gave none"""
    cars = t3_bench_site(config)
    if not cars:
        return
    out = {"t3-rx-mhz": cars[0][0], "t3-tx-mhz": cars[0][1], "t3-lcn": 1, "t3-system": BENCH_SITE_SYSTEM, "t3-cc": 1,
           "t3-tg": BENCH_SITE_TG, "t3-peer": BENCH_SITE_AIR_ID, "t3-broadcast-tg": BENCH_SITE_TG + 1,
           "t3-tg-list": f"{BENCH_SITE_TG + 2},{BENCH_SITE_TG + 3}"}
    if len(cars) > 1:
        out["t3-payload-tx-mhz"] = ",".join(mhz_text(i) for _, i in cars[1:])
    for name, v in out.items():
        if getattr(config.option, key(name), None) is None:
            setattr(config.option, key(name), v)


def run_tx_mhz(config=None):
    """The run's own transmit frequencies (MHz, sorted, each once): the TX_OPTIONS given, with --allow-rf (they are
    in tx_mhz, configure() checked), the Tier III payload channels', and with --manual the wattmeter check's that are in tx_mhz; none without
    --allow-rf. The firmware's test TX limit allows only these (Radio.tx_gate)"""
    config = config or CONFIG
    if config is None or not config.getoption("--allow-rf"):
        return []
    out = {round(float(f), 6) for f in (getattr(config.option, key(n), None) for n in TX_OPTIONS) if f is not None}
    out |= {round(f, 6) for f in t3_payload_tx_mhz(config)}
    if config.getoption("--manual"):
        out |= {round(f, 6) for f in wattmeter_mhz(config) if tx_allowed(config, f)}
    return sorted(out)


def rig(config, name, what=None):
    """A rig option's value, or skip (opt_in) naming the three ways to give it"""
    v = config.getoption(f"--{name}")
    if v is None:
        from rfoundry_hil import skip
        skip("opt_in", f"{what or 'needs'} --{name} (or ${env_name(name)}, or {key(name)} in the rig's file: "
                       "tests/hil/README.md, \"The rig's configuration\")")
    return v
