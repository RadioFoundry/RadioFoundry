<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# D-STAR on-radio test plan (branch feature/dstar-integration)

Working note for the bench sessions. It names radios and bench hosts, so it comes out of the branch (or moves to the
PR text and the bring-up records) before the pull request.

## What has never run on hardware

All of it. No image from this branch has been flashed, no radio keyed, no bench or hotspot touched. Verified so far
only by host tests (the engine against a second engine and against `tools/dstar_ref.py` vectors, the radio core with
a far engine on a fake air provider, the UI flows) and by clean firmware builds. Specifically unverified:

- Receive through the soft modem on a real discriminator copy (levels, low-frequency response, clock recovery).
- Transmit: deviation (target +-1200 Hz), polarity (a 1 must be the positive deviation), Gaussian pulse shape on a
  chip that shapes with its own filter (the provider reports the shape as approximate).
- Whether a gateway accepts our header timing (640-bit preamble, then frame sync).
- The 2400 bit/s voice codec's audio quality and CPU load on the MCU while the soft modem runs (underruns and
  dropped frames show in `dstar_rx` counters).
- Stack and heap headroom in real use (`tasks` view), though the static stack check passed for each image below.
- The HIL tests themselves (`tests/hil/test_dstar.py`) and the bench's handling of two-level symbols.
- The MD-380 image transmits only: its air interface has no receive for these modes
  (docs/spec/hardware-md380.md 4.11). `dstar.fit` will show transmit without receive.

`CALL` below is the licensed operator's callsign, the one given to the HIL run with `--callsign`. Nothing in the
firmware or the tests has a callsign built in.

## Images

Built from the committed head with `CONFIG_DSTAR=y`; kept in `build/dstar-test/<board>/` with `SHA256SUMS`.
See the table at the end of this file for commands, sizes and hashes (filled in from the builds).

A/B baseline (PR #809 as written, flat-FM path, merged onto main; DM-32UV only):
`/home/jab/src/RadioFoundry-dstar-baseline/build/baseline-dm32-dstar.bin` (version string `342c1464-dirty`,
built with the IP gateway off so it fits; no DMR codec in the file).

## 1. Flash

Battery first, every time, on a handheld: read `battery_mv` and write only above 7.0 V on the DM-32UV. One failed
loader entry or write means stop and find out why; no retry loop.

```
cd /home/jab/src/RadioFoundry-dstar
python3 tools/rfoundry_debug.py --port /dev/ttyUSB0 view | grep battery_mv
```

DM-32UV (about 3 minutes; the screen shows "PC Loader Connected"):

```
python3 stub/stubtool.py /dev/ttyUSB0 --board dm32 --rfoundry-enter --write-app build/dstar-test/dm32/rfoundry_dm32-dstar-<hash>.bin
python3 stub/stubtool.py /dev/ttyUSB0 --attach --board dm32 --boot reset
python3 tools/rfoundry_debug.py --port /dev/ttyUSB0 version        # git= must be <hash>, features= must list DSTAR
```

MD-380 (plain MD-380 on /dev/ttyACM0, about 7 s; the port can renumber after the write, list ports again before the
reset):

```
python3 stub/stubtool.py /dev/ttyACM0 --board md380 --rfoundry-enter --write-app build/dstar-test/md380/rfoundry_md380-dstar-<hash>.bin
python3 stub/stubtool.py /dev/ttyACM0 --board md380 --attach --boot reset
python3 tools/rfoundry_debug.py --port /dev/ttyACM0 version
```

DB25-D (vehicle supply, no battery check; use the install image if the build made one, else the application):

```
stub/db25d_update.sh ../build/dstar-test/db25d/rfoundry_db25d_install-dstar-<hash>.bin /dev/ttyUSB1
```

## 2. First look, nothing transmitted

```
P=/dev/ttyUSB0
python3 tools/rfoundry_debug.py --port $P version                    # features= has DSTAR
python3 tools/rfoundry_debug.py --port $P view --section dstar       # dstar.built=1, dstar.fit (1 rx, 2 tx, 32768 untested)
python3 tools/rfoundry_debug.py --port $P view --section tasks       # stack and heap headroom before and after
```

Regression check before anything else: one DMR call and one FM call on the usual channels (the DM-32UV on HS WCRA
with the parrot, as always). D-STAR must cost them nothing.

## 3. A D-STAR channel and the station without the UI

The station (MY, suffix, message) is the codeplug's D-STAR record; the debug link writes it. Needs the CPKV command,
which is in every default build.

```
python3 tools/rfoundry_debug.py --port $P dstar station my=$CALL suffix=RF msg="RadioFoundry test"
python3 tools/rfoundry_debug.py --port $P dstar station              # reads it back
```

A channel in D-STAR for now (no codeplug write): tune the VFO, or stand on any channel of the right frequency, and
change the mode. Undo with `radio clear`.

```
python3 tools/rfoundry_debug.py --port $P radio vfo 1
python3 tools/rfoundry_debug.py --port $P radio freq <MHz>
python3 tools/rfoundry_debug.py --port $P radio mode dstar
python3 tools/rfoundry_debug.py --port $P dstar view                  # dstar.on=1, tx_my=$CALL, tx_ur=CQCQCQ, no_call=0, no_voice=0
```

That sends CQCQCQ direct (RPT1/RPT2 "DIRECT"). UR for one transmission or for now:

```
python3 tools/rfoundry_debug.py --port $P dstar ur echo               # UR "       E", one transmission
python3 tools/rfoundry_debug.py --port $P dstar ur link REF001C       # UR "REF001CL", one transmission
python3 tools/rfoundry_debug.py --port $P dstar ur unlink
python3 tools/rfoundry_debug.py --port $P dstar ur info
python3 tools/rfoundry_debug.py --port $P dstar ur cq                 # for now
python3 tools/rfoundry_debug.py --port $P dstar ur channel            # back to the channel's own
```

A stored channel with RPT1/RPT2 (needed for a duplex hotspot or a repeater) is written by the Codeplug Editor
(channel mode DV: UR, RPT1, RPT2, via a repeater) or on the radio (Channels > edit > Mode DV). On the radio the
station is Settings > My radio (D-STAR callsign, suffix, message) and the D-STAR page opens from Home with the
context key. No debug link command writes a channel's routing; a simplex hotspot or the VFO needs none.

With no MY set, PTT is refused (`tx_deny=no_callsign`), by design. With `dstar.no_voice=1` PTT is refused too
(no memory for the codec): report that, it should not happen on these three boards.

After any test, put the DM-32UV straight back on HS WCRA (zone 5 pos 0).

## 4. HIL

No RF (safe with only the radio attached; the station test writes and restores the codeplug record):

```
python3 -m pytest tests/hil/test_dstar.py -v -rs
python3 -m pytest tests/hil/test_dstar.py -v -rs --allow-codeplug-write --callsign $CALL
```

With RF (the bench transmits for the receive tests; the radio transmits at its lowest power for the off-air tests;
`--dstar-mhz` defaults to `--dmr-freq`):

```
python3 -m pytest tests/hil/test_dstar.py -v -rs -s --allow-rf --allow-service-stop --allow-codeplug-write \
    --callsign $CALL --dstar-mhz <MHz> --bench-api pluto.local
python3 -m pytest tests/hil/test_view_sections.py tests/hil/test_task_stacks.py -v -rs     # sections whole, stacks
```

Expect on the MD-380: the receive tests skip (`no_hw`), the transmit ones run.

Then the usual full HIL for the board at this head, since the change touches the voice path and the air interface
that DMR, P25, NXDN and YSF share. Any nonzero loss counter is a bug.

Known weak points of the HIL tests as written: the bench sends two-level FSK with shape `nrz` (no Gaussian filter);
the deviation window is 80-120 % of 1200 Hz; the generator's voice frames are the codec's silence frame, so nothing
is heard.

## 5. Pluto bench by hand (when a HIL test fails or to look closer)

Generate a transmission and its discriminator signal, decode a capture:

```
python3 tools/bench/dstartool.py --self-test
python3 tools/bench/dstartool.py gen --my $CALL --suffix RF --msg "bench to radio" --frames 250 /tmp/dv.sym
python3 tools/bench/dstartool.py gen --my $CALL --late /tmp/dv-late.sym          # no header: slow data only
python3 tools/bench/dstartool.py gen --my $CALL --invert /tmp/dv-inv.sym
python3 tools/bench/dstartool.py decode --disc --rate <S/s> --full <Hz at full scale> capture.raw
```

- Radio receive: the bench plays the symbols at 4800 baud, +-1200 Hz on the radio's frequency (the `fsk4` op, dibit 01
  for a 1 and 11 for a 0, as `test_dstar_rx_from_bench` does). Watch `dstar view` and
  `view --section dstar_rx`: `headers`, `frames`, `sync_misses`, `losts`, `gaps`, `polarity`, `voice_underruns`.
  Step the level down to find where headers stop decoding, and compare with the same radio's NXDN 4800 sensitivity.
- Radio transmit: the bench records its FM discriminator while the radio keys; `decode --disc` reports the header,
  frame count, deviation, carrier offset and polarity. Polarity inverted or deviation far off 1200 Hz is the first
  thing to fix before any hotspot test.
- The Pluto keys only inside `--allow-rf` runs, small antenna, lowest power.

## 6. Hotspot (km4ba-hs, Pi-Star)

Setup, once: in the Pi-Star configuration turn D-Star Mode on (MMDVMHost `[D-Star] Enable=1`, `[D-Star Network]
Enable=1`; the D-STAR gateway service starts with it). Note the RPT1 and RPT2 callsigns the page shows (the hotspot's
callsign with its module letter in the eighth place, and with G). For the cleanest first test turn DMR and YSF off
on the hotspot while testing: with several modes on, an idle hotspot scanning modes can miss a header (seen with YSF).
Back up `/etc/mmdvmhost` first and restore it after.

The hotspot is duplex (448.700 / 443.700): a stored channel with the hotspot's RPT1 and RPT2 and "via a repeater"
is the proper setup. For a first look the VFO on the hotspot's receive frequency sending CQCQCQ direct shows whether
the hotspot decodes our header at all, even if it does not route it.

Radio close to the hotspot (it hears nothing from a dummy load at 40 ft).

1. Key 3 s with UR CQCQCQ. Log on the hotspot, `/var/log/pi-star/MMDVM-<UTC date>.log`: a line for the received RF
   header naming `$CALL` and the UR, then an end-of-transmission line with seconds and BER. Success for step 1 is the
   header line with our callsign, a duration near the key time, and BER of a few percent or less. No line at all:
   preamble/deviation/polarity (go back to section 5). A header line but "late entry" or lost data: timing.
2. Echo test: `dstar ur echo`, key 5 s, talk, release. The gateway plays the transmission back: the radio shows the
   caller and plays the audio (`dstar.played=1`, `voice_frames` counting, `voice_underruns` 0). This is the first
   real test of both directions and of the voice codec against another implementation.
3. `dstar ur info`, key 1 s: the gateway answers with its status announcement.
4. Link: `dstar ur link REF001C` (the echo-free check is a busy reflector's traffic being heard), then `dstar ur
   unlink`. Each is one short transmission; the gateway log shows the link and unlink.
5. Receive a real station through the reflector: callsign, suffix, message on the screen and in `dstar view`.
6. Late entry: start listening in the middle of a transmission (change to the channel while someone talks):
   audio starts within about half a second to a second, the callsign appears when the slow data brings it
   (`dstar.late=1`).

Record for each: the hotspot log lines, `dstar view`, `view --section dstar_rx` before and after.

## 7. A/B against the baseline image (DM-32UV)

Same radio, same hotspot, same distance, same steps 1, 2 and 5 of section 6 with
`baseline-dm32-dstar.bin` and then with this branch's image. The baseline keeps the station in settings and has its
own debug link command and UI (PR #809's): set MY there through its D-STAR page. Compare: hotspot BER for our
transmission, whether the echo plays, receive sensitivity (step the bench level down in section 5 with each image),
and DMR on HS WCRA still working with each. The baseline does not include the DMR codec in the file or the IP
gateway; that is its build, not a fault.

## Image table

(filled in below after the builds)

Firmware commit 3eb719d00 (the branch head bc7d946c6 differs only in host test rules). Zero warnings in all three
builds; the static stack check (`make stack-check`) passed for each. No other switch had to go off on any of them.

| Board | Command | Image (under build/dstar-test/) | Flash main / off / on (B) | RAM main / off / on (B) |
|---|---|---|---|---|
| dm32 | `make BOARD=dm32 CONFIG_DSTAR=y` | `dm32/rfoundry_dm32-dstar-3eb719d00.bin` | 850004 / 850228 / 874048 of 901120 | 192696 / 192696 / 193824 of 211456 |
| md380 | `make BOARD=md380 CONFIG_DSTAR=y` | `md380/rfoundry_md380-dstar-3eb719d00.bin` | 583696 / 583840 / 634548 of 868352 | 104800 / 104800 / 107264 of 131068 |
| db25d | `make BOARD=db25d CONFIG_DSTAR=y` | `db25d/rfoundry_db25d_install-dstar-3eb719d00.bin` (and the application alone) | 819520 / 819744 / 843468 of 897024 | 182472 / 182472 / 183592 of 216576 |

sha256:

```
9675190c7e97e761117a6f973f07ac5db380266f8d9a382a092c26c801dce078  rfoundry_dm32-dstar-3eb719d00.bin
c182c22c9e506349be58de7b8b1954535893c9b52076ec650f48d5de044d297a  rfoundry_md380-dstar-3eb719d00.bin
454de15d0c3f8fa25cb9117ef2188f434ee57009bbe52998f7667392f0ffb044  rfoundry_db25d-dstar-3eb719d00.bin
d447c19194f5d913d739fc23133f6d783f521b4c7022ffb601d65b3afd9b2d20  rfoundry_db25d_install-dstar-3eb719d00.bin
```

MD-380: D-STAR is off by default there (`BOARD_NOT_WRITTEN`: no receive on its air interface); the command above
forces it on for a transmit-only test. It is the only air mode in that image, which is why it costs 50 KB there
(the air framework and the voice path come in with it).

These files have no DMR codec merged in (the worktree has no `codecs/`): written with `--write-app` the radio keeps
the codec it has.

## Results

### 2026-12-23, DB25-D on pipod4 (/dev/ttyUSB1), image 3eb719d00, dummy load, power L--

Hotspot km4ba-hs set up for the session: `[D-Star]` and `[D-Star Network]` on, the gateway's reflector link at start
off, DMR and YSF off (backups `/etc/mmdvmhost.pre-dstar`, `/etc/ircddbgateway.pre-dstar`).

- Flash: `stub/db25d_update.sh`, 207 sectors, verified by CRC, 52 s. Boots, `git=3eb719d0`, DSTAR listed, the
  radio's DMR codec kept, no crash record.
- D-STAR for now on the VFO, no transmit: `dstar.on=1`, `fit=32783`, `begin_fails=0`, `rx_chunks` counting. Free
  stack (words): radio 1688, dmr 1356, ui 812, dmrrf 868. `heap_min_free` 18880.
- HIL, `--radio-port /dev/ttyUSB1`: feature_listed, view_keys, mode_switch pass. test_dstar_ur failed at "echo
  again": clear temporary drops a mode held for now on a stored channel, the test assumed it stayed (the test's
  fault; fixed in 6e12dc553 with a host case).
- HIL with `--allow-rf --tx-mhz 448.7 --allow-codeplug-write --callsign KM4BA --dstar-mhz 448.7`: test_dstar_station
  and test_dstar_tx_refused_no_callsign pass. `--allow-rf` needs `--tx-mhz`.
- First transmission: station MY KM4BA, suffix RF; VFO 443.700 receive, 448.700 transmit; UR CQCQCQ, direct; PTT 3 s.
  Radio: `tx_calls=1 tx_syms=14491 tx_underruns=0 tx_failed=0`, dmr task 924 words free, `heap_min_free` 12640, no
  crash. Hotspot (22:21:48 UTC): `D-Star, non repeater RF header received from KM4BA`, mode set to D-Star, RSSI
  -47 dBm through the transmission. No end line or BER: a duplex hotspot drops a header that does not name it.
- Not yet run: BER, echo, info, link, receive, late entry, the bench (Pluto) tests, the DM-32UV (battery flat).
- Left on the radio: the station record (MY KM4BA, RF, "RadioFoundry test"); it was empty before.

### 2026-12-24 01:30-01:42 UTC, DB25-D on pipod4, image b8cb27d08 (install sha256 a61c0d65...f0be), dummy load, L--

- Flash: `stub/db25d_update.sh`, 207 sectors written, verified by CRC, 53 s; `git=b8cb27d0`.
- HIL without the bench, `--radio-port /dev/ttyUSB1`: 4 passed, 7 skipped (opt-in). The first run failed 2 on a
  test-file mistake (the context manager decorator moved off `dstar_for_now`), fixed in the next commit.
- md380 builds with D-STAR on (YSF off there): flash 635196, RAM 106696, no warnings. Not flashed.
- Echo keys, VFO 443.700 / 448.700, `dstar rpt "KM4BA  B" "KM4BA  G"`, `dstar ur echo`, hotspot unlinked; 3, 4, 5,
  6, 8, 10 s, each twice. Hotspot: 12 of 12 `received RF end of transmission from KM4BA /RF to E`, BER 0.0 %,
  RSSI -47 dBm, durations 2.8 to 9.8 s; no "lost" line. `tx_syms mod 144` per key: 91, 139, 91, 139, 43, 139, then
  43, 139, 91, 43, 91, 139 (139 was the remainder that lost its end before the padding, 5 of 5 clean now).
  `tx_syms` equals a whole transmission of the frames sent in all 12.
- Radio over the 12 keys: `headers_bad` 0, `sync_misses` 0, `losts` 0, `gaps` 0, `tx_underruns` 0, `tx_failed` 0,
  `voice_tx_dropped` 0, `voice_underruns` 0. Each echo came back whole (frames received = frames sent + the
  hotspot's 20-frame acknowledgment).
- `voice_tx_encoded - voice_tx_frames` is 11 to 13 per key. That includes the frames skipped at the start, which the
  view does not show yet, so the backlog left at release is not measured.
- Seen: `late_entries` +1 and a third end on both 5 s keys and both 10 s keys, and on one 3 s key (with one header
  fewer): a few frames taken as a late entry between the key and the acknowledgment. Not explained yet (the
  radio's own tail from the duplex hotspot, or the acknowledgment's header missed).
- `voice_bad` and `voice_bit_errors` are not counted in this image (2400 mode), so their zeros mean nothing.
- Left: radio back on its stored channel (`radio vfo off`, 446.075, DMR). Hotspot untouched, nothing restarted.

### 2026-12-24 02:00-02:40 UTC, DB25-D on pipod4, image 644e90fef (install sha256 3c734d6a...331b), dummy load, L--

- Flash: 207 sectors, verified by CRC; `git=644e90fe`.
- One 5 s echo key with the counters watched after the release: `voice_tx_encoded` 249, `voice_tx_skipped` 11,
  `voice_tx_frames` 237, `voice_tx_dropped` 0: one frame left queued at the release (13 before the trim).
  `voice_bad` 0, `voice_bit_errors` 0 over the 263 frames received, now counted from the codec's FEC.
- The late entry after a key is the radio's own transmission still coming from the duplex hotspot: confirmed
  0.87 s after the release (`late_entries` 1, `syncs` 1, no header), 6 voice frames handed to the speaker path,
  ended by pattern at about 1.1 s; the acknowledgment's header at 1.5 s, the echo's at 3.1 s. It happens when two
  resync patterns are left in the tail the radio hears (voice frames mod 21 of 5 or 6 in the 12 keys above: both
  5 s keys and both 10 s keys). Fixed after this image: no late entry for 480 ms after a transmission of ours.
- Bench HIL, Pluto at `pluto.local` with its gateway left running (the bench API answers beside it; nothing
  stopped or restarted), `--allow-rf --tx-mhz 448.7 --dstar-mhz 448.7 --callsign KM4BA --bench-api pluto.local`:
  - `test_dstar_tx_off_air` [cq] and [echo]: 2 passed. Off air: header and routing as the view says, polarity 1,
    deviation 1276 and 1275 Hz, carrier offset -87 and -85 Hz, ended by the pattern, `tx_syms` 14635 as a whole
    transmission of 138 frames. The Pluto's receiver on its default input heard the radio; RX1 against RX2 was not
    compared.
  - `test_dstar_rx_from_bench`, `--bench-api-level 0` (the Pluto's lowest), run 3 times: [header] passed 3 of 3
    (63 frames, message, 0 bits corrected). [late] failed 2 of 2 on the message alone (frames, slow header and
    late entry right): the message is in the first superframe, before the entry is confirmed, and was dropped;
    fixed after this image. [inverted] passed 2 of 2 run after [header] and failed 2 of 2 run after [late]
    (header decoded with 4 bits corrected, no slow header, no message): not explained.
- Left: radio on its stored channel (`radio vfo off`). Pluto gateway running as found (`rfg status`: running, mode
  wcra-tx). Hotspot untouched.

### 2026-12-24 02:10-02:20 UTC, DB25-D on pipod4, image bf9a321ce (install sha256 b2b1cced...), dummy load, L--

- Six echo keys (3 to 10 s): the hotspot logged each `received RF end of transmission`, BER 0.0 %. On the radio
  `headers_bad` +1 on four keys and a late entry on two: with the late hold the receiver was searching when the
  hotspot's end pattern came, and its 1010 run read as a preamble before an inverted frame sync. Fixed after this
  image (no start of the other polarity for 1.2 s after a transmission of ours).
- Bench HIL: receive [header] and [inverted] passed, transmit [cq] and [echo] passed. Receive [late] failed (21
  frames, no header shown): the holds were set whenever a reception ended and counted bits only. Fixed after this
  image (the holds start where our transmission ends and end by the clock). Not run again on the bench: see Pending.

### 2026-12-24 02:25-02:32 UTC, DB25-D on pipod4, image 4aa68011a (install sha256 9c5858dc...0a86), dummy load, L--

- Twelve echo keys: 12 of 12 ended cleanly at the hotspot, BER 0.0 %; `tx_syms` whole in all; `headers_bad` 0,
  `sync_misses` 0, `voice_tx_dropped` 0. `late_held` stayed 0 and `late_entries` rose by 6: the holds were dropped
  at once, because the first chunk after a transmission carries a time before the moment the transmission was
  cleared and the difference was taken unsigned. Fixed in c2e005d9b with a host test.

### 2026-12-24 02:36-02:52 UTC, DB25-D on pipod4, image c2e005d9b (install sha256 7d15ef25...547f), dummy load, L--

- Flash: 208 sectors, verified by CRC; `git=c2e005d9`. (The update script changes into `stub/`: give the image by
  its full path.)
- HIL without the bench: 3 passed, 8 skipped with the radio on the D-STAR VFO (the mode switch test skips there;
  4 passed on the stored channel). One run of six printed "1 failed" and the test was not captured; five other
  runs were clean.
- Twelve echo keys (3, 4, 5, 6, 8, 10 s, each twice): 12 of 12 `received RF end of transmission`, BER 0.0 %,
  RSSI -47 dBm. `tx_syms` whole in all (remainders 91 x4, 139 x5, 43 x3). `headers_bad` 0, `sync_misses` 0, `losts`
  0, `voice_bad` 0, `voice_bit_errors` 0, `voice_underruns` 0, `voice_tx_dropped` 0, `late_held` 15: the radio's
  own tail was held off on every key.
- Not explained, 3 of these 12 keys: the first 3 s key heard no acknowledgment (1 header, 1 end, the echo whole);
  one 8 s key had 2 headers, 3 ends, a late entry and 35 frames fewer than sent; one 5 s key had 1 header, 2 ends,
  a late entry and 21 frames fewer. Either a header from the hotspot was missed or a reception ended early and was
  entered again. The first image's notes have the same on one key, so the holds did not bring it.
- Eight more echo keys (3, 8, 5, 8, 5, 8, 3, 8 s) with the receive state read all the time: 8 of 8 with 2 headers,
  2 ends, no late entry, the echo whole (frames sent + 20), `late_held` 1 or 2 per key.
- Left: radio on its stored channel (446.075, DMR). Hotspot untouched, nothing restarted. The bench was not used.

### 2026-12-24 02:53-04:50 UTC, DB25-D on pipod4: the missed headers, found and fixed (images c2e005d9b to 26dd6a448)

- HIL without the bench, 10 runs on the stored channel and 10 on the D-STAR VFO, output kept per run: 10 + 10
  clean (4 passed, 7 skipped; 3 passed, 8 skipped). The "1 failed" came back once a key session had left a routing
  for now: `test_dstar_ur` compared RPT1 after clear temporary with that routing (`clear temporary left RPT1
  'DIRECT'`). The test now compares only with a channel's own routing; passes after a key session too.
- 30 echo keys of mixed length on c2e005d9b, the receive view read every 100 to 220 ms (`echolog.py`, one file per
  key): 8 odd. In 6 the acknowledgment was heard and the echo's header was not: carrier there (rssi -62 from 2.45 s
  after the release, header due at 2.9 s), no header, a late entry at 3.34 s confirmed at 3.8 s, 21 frames short.
  In 2 the acknowledgment was not heard at all, carrier there from 1.13 to 1.80 s. No hole in the stream in any
  (`gaps` 0, `overruns` 0, no restart), `headers_bad` 0. The hotspot's log has the network header of every echo;
  its acknowledgment (AckTime 750 ms) is not logged. The holds were not in it: the late hold ends 480 ms after
  our transmission and holds back resync patterns only (`late_held`).
- A first guess was wrong: that a late entry not yet confirmed kept the header out (d42d26ee2). Its own counter
  said so on the next 30 keys: `late_dropped` 0, 5 headers missed. It did count once on the bench, so the change
  stays.
- The bench then showed the same: `test_dstar_rx_from_bench[header]` failed 2 of 4 as the first test of a session
  (no header, late entry, 42 of 63 frames), with a diagnostic image counting no cut header and no hole.
- Cause: the deframer wanted 24 bits of preamble before the frame sync, and the soft modem takes its bit clock from
  the profile's sync patterns: the frame sync's own bits are right, the preamble before it came out on the clock
  the modem had. Fix (4637410d3): the engine passes on the provider's mark for the frame sync and the deframer
  takes the sync on it. Bench [header] 6 of 6 after it.
- [inverted] on the bench failed now and then (once nothing received, once a character of the message wrong, and
  on 644e90fef a header with 4 bits corrected and no slow data): a station received inverted matched neither of
  the profile's patterns, so the modem's clock ran free. Fix (ea69909c6): the profile lists both patterns inverted
  too. Bench receive after it: 24 of 24 in 8 sessions, header-late-inverted and late-inverted-header.
- [late] wanted 59 of 63 frames; a late entry hands frames on from its second resync pattern, 42. The test's
  expectation was wrong and is fixed.
- 30 echo keys on ea69909c6: 60 of 60 headers, every echo whole, no late entry; `headers_bad` 1, at 0.33 s after
  the release: the modem marked the 15-bit frame sync in the voice data of our own tail. Fix (26dd6a448): the
  profile's frame sync pattern is the sync behind the preamble's last 9 bits.
- 26dd6a448 (install sha256 35130285...2200): bench receive 24 of 24 in 8 sessions; the whole D-STAR HIL with the
  bench 9 passed, 2 skipped (the two that write the codeplug); transmit off air [cq] and [echo] passed. Echo keys:
  18 of 18 clean (2 headers, 2 ends, no late entry, `headers_bad` 0), then the run stopped because a second program
  opened the radio's port (my own check, not the radio). To be run whole on the next image.
- Left each time: radio on its stored channel (446.075, DMR). The Pluto's gateway was running before and after
  (`rfg status`: running, mode wcra-tx); nothing was restarted on the Pluto or the hotspot.

### Pending

- 30 echo keys in one piece and the bench set on the image of the final head.
- The bring-up record (`tools/bringup.py run --radio db25d --feature dstar`) needs a git clone on the test host;
  the snapshot there is an archive.
- A second radio: nothing but the DB25-D has run D-STAR on air.
