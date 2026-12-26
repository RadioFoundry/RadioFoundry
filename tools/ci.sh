#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# The release gate: everything CI runs, in one script (docs/testing/README.md).
#
#   tools/ci.sh                 host tests, Python checks, every board with its feature matrix, license checks
#   tools/ci.sh --quick         the same with only each board's default and maximal builds (no matrix)
#   tools/ci.sh --board dm1701  one board only (or a comma separated list: --board dm1701,md380); an unknown id fails
#   tools/ci.sh --toolchain arm every board whose platform builds with that toolchain (platform.toml [toolchain] id,
#                               or a comma separated list), from the registry; what each CI firmware job runs
#   tools/ci.sh --platform stm32f4   every board on that platform (or a comma separated list); with --toolchain,
#                               the boards both select
#   tools/ci.sh --matrix        only the feature matrix (no default builds; what the nightly CI adds per push)
#   tools/ci.sh --steps host,python   only these steps (registry, host, bench, python, firmware, licenses,
#                                     similarity; default all)
#   JOBS=8 tools/ci.sh          parallel make jobs (default: the CPU count)
#   RFOUNDRY_CI_SANITIZE=1 tools/ci.sh   the host step also runs the host tests under ASan and UBSan (make SANITIZE=1)
#   RFOUNDRY_CI_CCACHE=0 tools/ci.sh  build without ccache. By default the firmware step puts ccache in front of every
#                               compile when version 4.10 or later is installed (docs/dev/building.md); the output is the same, and a
#                               replayed compile reports its warnings again
#   RFOUNDRY_CI_PRUNE=0 tools/ci.sh  keep every build tree (about 65 MB per configuration). By default each tree is
#                               removed once its size is in the report and it built clean (the log and the .bin stay;
#                               a configuration that failed keeps its tree to debug)
#
# The CI workflows (docs/dev/ci.md) run pieces of it: per push `--steps registry,python,licenses`, the host tests and
# `--steps bench`, `--quick --steps firmware --toolchain <t>` for each toolchain; nightly `--matrix --steps firmware --toolchain <t>`.
#
# Every step but host and bench needs a Python 3.11 or later (tools/rfoundry_python.sh): the board registry is TOML. Steps, each
# reported as ok / FAIL / skip:
#   0. registry: boards/*/board.toml and platform/*/platform.toml (tools/boards.py) are well formed and agree
#      with board.mk, the linker scripts and board_t; tools/rfoundry/rfoundry/registry.json is current; the loader's
#      self-test
#   1. host tests (make -C tests/host -j, with each board's boards/<b>/tests/host.mk), and with RFOUNDRY_CI_SANITIZE=1 again
#      under ASan and UBSan
#   1b. bench: each bench tool under tools/bench/*/ (its Makefile builds it from core/ sources, e.g. the P25, NXDN and
#      YSF tools), with zero warnings, so a core change that breaks a bench tool fails here and not on the bench
#   2. Python: every tool and HIL test parses; pytest collects tests/hil and runs the HIL fail-fast plugin's tests
#      (when pytest is installed); rfoundry's tests
#      (tools/rfoundry/tests) and every tool's --self-test (the tools under tools/ and stub/ that have one); the stack
#      check's self-test
#      (tools/stack_check.py); every relative link, image and anchor in the Markdown resolves (tools/check_doc_links.py);
#      the codeplug settings area's keys agree in the spec, the firmware and the Codeplug Editor (tools/check_keys.py);
#      the channel-mode kinds and system types agree in the spec, the firmware and the Codeplug Editor
#      (tools/check_modes.py); host tools and tests name every debug link and MMDVM command and the names agree with
#      the firmware (tools/check_protocol_ids.py);
#      the glossary data is sound and its pages current (tools/glossary.py); the web site builds without a warning (site/build.py, needs markdown-it-py or uv) and the web flasher's tests
#      pass against rfoundry (site/tests/run.sh, needs Node 20.10+)
#   3. firmware, for every boards/<b>/board.mk whose compiler is installed (a board without one is skipped with a
#      notice naming what installs it, its platform.toml toolchain.build):
#        default            the board's defaults
#        no-<FEATURE>       each switch that is on by default, turned off alone (sub-features follow), except those
#                           the board can't build without (BOARD_REQUIRED: FM on the DB25-D while DMR isn't built).
#                           no-DEBUGLINK keeps STUB_ENTRY on, so it builds the stub entry's own listener
#        fm-minimal         FM only: no DMR, USB, VFO, diagnostics, sub-audio tones
#        maximal            every switch on, except those the board lists as unsupported (BOARD_UNSUPPORTED: the
#                           hardware can't), not written yet (BOARD_NOT_WRITTEN) or not needed (the board's MAXIMAL_SKIP: NET_PPP on the radios with the USB network adapter)
#                           and the bench diagnostics (MAXIMAL_SKIP here: BENCH_DIAG, DEBUGLINK_DMRIP), with the board's MAXIMAL_VARS
#                           (the DM-1701: LTO=1). A switch that needs one of those is off too (config/features.mk's
#                           checks: all of DMR's family where DMR isn't written)
#        <value>            each build option value but the first (board.toml [[build_options]], e.g. a band),
#                           default config; not with --matrix
#        <extra>            each board.toml [ci] extra configuration (e.g. a bench diagnostic with the variables it
#                           needs to fit)
#      and each platform.toml stubs entry (a flash stub: make -C <dir> all check) of a platform with a selected board,
#      with that platform's compiler.
#      Each must build with zero compiler and linker warnings. Sizes go to build/ci/size-report.md. The default and the
#      maximal configuration must pass the static stack check (make stack-check, docs/dev/stack-check.md): each task's
#      deepest call chain fits its stack with the margin. The default build's static RAM must not be over the board's
#      recorded figure (board.toml [ci] ram_static, docs/dev/ram.md); a whole 512 B step under it is a warning to lower
#      the figure.
#      The no-<FEATURE>, fm-minimal, option value and extra configurations build with DEBUG_INFO=-g0 (the image is the
#      same at every level); default and maximal keep -g3.
#   4. tools/license_grep.sh, and `reuse lint` (skipped with a notice when reuse isn't installed: pipx install reuse)
#   5. tools/similarity_scan.py against the trees in $RFOUNDRY_SIMILARITY_REFS (space separated), only when it is set:
#      the reference trees are never part of this repository or of public CI
#
# Build trees: build/ci/<board>-<config>/ (logs next to them). The exit status is 0 only when nothing failed.
set -u
# Switches the maximal configuration leaves off on every board: bench diagnostics, never in a release
MAXIMAL_SKIP="BENCH_DIAG DEBUGLINK_DMRIP"
cd "$(dirname "$0")/.." || exit 2

QUICK=0
MATRIX=0
ONLY=""
PLATFORMS=""
TOOLCHAINS=""
STEPS="registry,host,bench,python,firmware,licenses,similarity"
while [ $# -gt 0 ]; do
	case "$1" in
	--quick) QUICK=1 ;;
	--matrix) MATRIX=1 ;;
	--board) ONLY="$2"; shift ;;
	--platform) PLATFORMS="$2"; shift ;;
	--toolchain) TOOLCHAINS="$2"; shift ;;
	--steps) STEPS="$2"; shift ;;
	-h|--help) sed -n '5,76p' "$0"; exit 0 ;;
	*) echo "ci: unknown option $1" >&2; exit 2 ;;
	esac
	shift
done
for s in $(echo "$STEPS" | tr ',' ' '); do
	case "$s" in registry|host|bench|python|firmware|licenses|similarity) ;; *) echo "ci: unknown step $s" >&2; exit 2 ;; esac
done
[ "$QUICK" = 1 ] && [ "$MATRIX" = 1 ] && { echo "ci: --quick and --matrix exclude each other" >&2; exit 2; }
[ -n "$ONLY" ] && [ -n "$PLATFORMS$TOOLCHAINS" ] && { echo "ci: --board excludes --platform and --toolchain" >&2; exit 2; }
step() { case ",$STEPS," in *",$1,"*) return 0 ;; *) return 1 ;; esac; }
JOBS=${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)}
OUT=build/ci
mkdir -p "$OUT"
REPORT="$OUT/size-report.md"
FAILED=""
SKIPPED=""

ok()   { echo "ci: ok    $*"; }
bad()  { echo "ci: FAIL  $*"; FAILED="$FAILED
  $*"; }
skip() { echo "ci: skip  $*"; SKIPPED="$SKIPPED
  $*"; }
WARNED=""
warn() { echo "ci: warn  $*"; WARNED="$WARNED
  $*"; }
# The registry tools (tools/boards.py) read TOML: Python 3.11 or later. Empty when there is none (the steps that need it
# fail with the reason)
REG_PY=$(tools/rfoundry_python.sh 2> "$OUT/rfoundry-python.log") || REG_PY=""
reg() { [ -n "$REG_PY" ] && $REG_PY tools/boards.py "$@"; }
# --toolchain, --platform: their boards from the registry. A selection with no board builds none (not every board);
# an unknown toolchain or platform fails, as does an unknown --board id, so a typo in a workflow never passes with
# nothing built
if [ -n "$PLATFORMS$TOOLCHAINS" ]; then
	[ -n "$REG_PY" ] || { echo "ci: --toolchain and --platform need the registry: $(cat "$OUT/rfoundry-python.log")" >&2; exit 2; }
	ONLY=$(reg list ${PLATFORMS:+--platform "$PLATFORMS"} ${TOOLCHAINS:+--toolchain "$TOOLCHAINS"} --comma) || exit 2
	sel="${TOOLCHAINS:+toolchain $TOOLCHAINS}"
	sel="$sel${PLATFORMS:+${sel:+, }platform $PLATFORMS}"
	echo "ci: $sel: ${ONLY:-no boards}"
	[ -n "$ONLY" ] || ONLY=","
fi
for b in $(echo "$ONLY" | tr ',' ' '); do
	[ -f "boards/$b/board.mk" ] || { echo "ci: unknown board $b (no boards/$b/board.mk)" >&2; exit 2; }
done

# ── 0. board registry ────────────────────────────────────────────────────────
if step registry; then
echo "== registry"
if [ -z "$REG_PY" ]; then
	bad "board registry: $(cat "$OUT/rfoundry-python.log")"
elif reg check > "$OUT/registry.log" 2>&1 &&
     reg self-test >> "$OUT/registry.log" 2>&1; then
	ok "board registry: $(grep '^boards: ' "$OUT/registry.log" | sed 's/^boards: //') and self-test"
else
	tail -20 "$OUT/registry.log"
	bad "board registry (see $OUT/registry.log)"
fi
# the docs blocks generated from the registry are current, and no radio reads lower than on the base branch
# (RFOUNDRY_FLOOR_REF, default origin/main; skipped when this checkout doesn't have it)
if [ -n "$REG_PY" ]; then
	FLOOR_REF="${RFOUNDRY_FLOOR_REF:-origin/main}"
	if git rev-parse -q --verify "$FLOOR_REF^{commit}" > /dev/null; then
		FLOOR_ARGS="--floor $FLOOR_REF"
	else
		FLOOR_ARGS=
		skip "radio floor: no $FLOOR_REF in this checkout (RFOUNDRY_FLOOR_REF)"
	fi
	if reg docs --check $FLOOR_ARGS > "$OUT/registry-docs.log" 2>&1; then
		ok "$(tail -1 "$OUT/registry-docs.log" | sed 's/^boards: //')"
	else
		cat "$OUT/registry-docs.log"
		bad "generated docs (run tools/boards.py docs; see $OUT/registry-docs.log)"
	fi
	# every board's defaults resolve with DMR or FM off (unless the board requires it), as the nightly's fm-minimal and
	# no-<F> builds turn them off: a default that needs a backend the radio lacks stops print-config, and pull requests
	# build only one board per platform
	cfg_bad=
	for b in $(reg list); do
		required=" $(make -s BOARD="$b" print-required 2>/dev/null) "
		for f in DMR FM; do
			case "$required" in *" $f "*) continue ;; esac
			make -s BOARD="$b" CONFIG_$f=n print-config > /dev/null 2> "$OUT/config-$b-$f.log" || cfg_bad="$cfg_bad $b:$f=n"
		done
	done
	if [ -z "$cfg_bad" ]; then
		ok "switch defaults resolve on every board with DMR or FM off"
	else
		bad "switch defaults stop with:$cfg_bad (see $OUT/config-<board>-<switch>.log)"
	fi
fi
fi

# ── 1. host tests ────────────────────────────────────────────────────────────
if step host; then
echo "== host tests"
if make -C tests/host -j"$JOBS" > "$OUT/host-tests.log" 2>&1; then
	ok "host tests ($(grep -cE 'PASS|passed' "$OUT/host-tests.log") suites reported passing)"
else
	tail -30 "$OUT/host-tests.log"
	bad "host tests (see $OUT/host-tests.log)"
fi
if grep -q 'warning:' "$OUT/host-tests.log"; then
	grep 'warning:' "$OUT/host-tests.log" | sort -u | head -20
	bad "host tests built with warnings"
fi
if [ "${RFOUNDRY_CI_SANITIZE:-0}" = 1 ]; then
	# the binaries don't depend on the flags: clean before and after, so later steps get normal builds
	make -s -C tests/host clean > /dev/null
	if make -C tests/host -j"$JOBS" SANITIZE=1 > "$OUT/host-sanitize.log" 2>&1; then
		ok "host tests under ASan and UBSan"
	else
		grep -E -A12 'ERROR: AddressSanitizer|runtime error:' "$OUT/host-sanitize.log" | head -40
		tail -15 "$OUT/host-sanitize.log"
		bad "host tests under ASan and UBSan (see $OUT/host-sanitize.log)"
	fi
	make -s -C tests/host clean > /dev/null
fi

fi

# ── 1b. bench tools ──────────────────────────────────────────────────────────
# Found by their Makefiles, so a new bench tool needs no change here. Each is built from scratch into build/ci/bench:
# the warning check reads the compiler's output
if step bench; then
echo "== bench tools"
for mk in tools/bench/*/Makefile; do
	[ -f "$mk" ] || continue
	d=$(dirname "$mk")
	name=$(basename "$d")
	log="$OUT/bench-$name.log"
	rm -rf "$OUT/bench-$name"
	if make -C "$d" OUT="$PWD/$OUT/bench-$name" > "$log" 2>&1; then
		if grep -qi 'warning:' "$log"; then
			grep -i 'warning:' "$log" | sort -u | head -10
			bad "bench tool $name: warnings (see $log)"
		else
			ok "bench tool $name"
		fi
	else
		grep -iE 'error|warning:' "$log" | sort -u | head -20
		bad "bench tool $name (see $log)"
	fi
	rm -rf "$OUT/bench-$name"
done
fi

# ── 2. Python ────────────────────────────────────────────────────────────────
if step python; then
echo "== python"
PY_FILES=$(git ls-files 'tools/*.py' 'tools/**/*.py' 'tests/hil/*.py' 'boards/*/hil/*.py' 2>/dev/null)
# The HIL checks below read no rig file: the result doesn't depend on the rig, and it needs no tomllib
export RFOUNDRY_HIL_CONFIG=none
if command -v python3 > /dev/null; then
	if python3 -c 'import ast, sys
for f in sys.argv[1:]:
    ast.parse(open(f, encoding="utf-8").read(), f)' $PY_FILES; then
		ok "python: $(echo "$PY_FILES" | wc -w | tr -d ' ') files parse"
	else
		bad "python: syntax errors"
	fi
	if python3 -c 'import pytest' 2>/dev/null; then
		if python3 -m pytest tests/hil --collect-only -q -p no:cacheprovider > "$OUT/hil-collect.log" 2>&1; then
			ok "HIL tests collect ($(grep -cE '::' "$OUT/hil-collect.log") tests; run them with the radio, tests/hil/README.md)"
		else
			tail -20 "$OUT/hil-collect.log"
			bad "HIL test collection (see $OUT/hil-collect.log)"
		fi
	else
		skip "HIL test collection: pytest not installed (pip install pytest pyserial)"
	fi
	# every HIL skip names its kind (tests/hil/README.md, "Skip kinds"), and the skip helper's own tests (no radio)
	if python3 tools/check_hil_skips.py > "$OUT/hil-skips.log" 2>&1; then
		ok "HIL skips: $(tail -1 "$OUT/hil-skips.log" | sed 's/^check_hil_skips: //')"
	else
		head -20 "$OUT/hil-skips.log"
		bad "HIL skips without a kind (see $OUT/hil-skips.log)"
	fi
	# a HIL run stops at a rig error and resumes where it stopped (hil_run.py; no radio)
	if python3 -c 'import pytest' 2>/dev/null; then
		if python3 -m pytest -q -p no:cacheprovider tests/hil/test_hil_run.py > "$OUT/hil-run.log" 2>&1; then
			ok "HIL fail fast and resume ($(grep -oE '[0-9]+ passed' "$OUT/hil-run.log"))"
		else
			tail -20 "$OUT/hil-run.log"
			bad "HIL fail fast and resume (see $OUT/hil-run.log)"
		fi
	else
		skip "HIL fail fast and resume: pytest not installed"
	fi
	# the HIL zone's plan: added after the user's zones, idempotent (hil_zone.py; no radio)
	if python3 -c 'import pytest' 2>/dev/null; then
		if python3 -m pytest -q -p no:cacheprovider tests/hil/test_hil_zone.py > "$OUT/hil-zone.log" 2>&1; then
			ok "HIL zone plan ($(grep -oE '[0-9]+ passed' "$OUT/hil-zone.log"))"
		else
			tail -20 "$OUT/hil-zone.log"
			bad "HIL zone plan (see $OUT/hil-zone.log)"
		fi
	else
		skip "HIL zone plan: pytest not installed"
	fi
	# the speaker tests' and the carrier floor analysis on synthetic data, the bench board's APRS and FM records
	# parsed, the ID database encoders against iddb_read.py (no radio, needs numpy)
	if python3 -c 'import pytest, numpy' 2>/dev/null; then
		if python3 -m pytest -q -p no:cacheprovider tests/hil/test_audio_check.py tests/hil/test_sdrmon_floor.py \
			tests/hil/test_aprs_board.py tests/hil/test_fm_measure.py tests/hil/test_iddb_write.py \
			> "$OUT/hil-audio-check.log" 2>&1; then
			ok "HIL speaker, SDR floor, APRS, FM record and ID database tests ($(grep -oE '[0-9]+ passed' "$OUT/hil-audio-check.log"))"
		else
			tail -20 "$OUT/hil-audio-check.log"
			bad "HIL speaker, SDR floor, APRS, FM record and ID database tests (see $OUT/hil-audio-check.log)"
		fi
	else
		skip "HIL speaker, SDR floor, APRS, FM record and ID database tests: pytest or numpy not installed"
	fi
	if python3 -c 'import pytest' 2>/dev/null; then
		if python3 -m pytest -q -p no:cacheprovider tests/hil/test_skip_kinds.py tests/hil/test_radio_reconnect.py tests/hil/test_bench_line.py \
			tests/hil/test_bench_envelope.py tests/hil/test_pa_cal.py tests/hil/test_pa_shape.py \
			tests/hil/test_tx_guard.py tests/hil/test_rig_state.py tests/hil/test_dmr_packets.py tests/hil/test_gps_nmea.py tests/hil/test_debug_cli.py \
			tests/hil/test_view_sections.py tests/hil/test_ysftool.py tests/hil/test_ppp_stop.py \
			> "$OUT/hil-skip-test.log" 2>&1; then
			ok "HIL skip, reconnect, TX guard, rig state, bench line, DMR packet, GPS NMEA, debug CLI and view section helper tests ($(grep -oE '[0-9]+ passed' "$OUT/hil-skip-test.log"))"
		else
			tail -20 "$OUT/hil-skip-test.log"
			bad "HIL skip, reconnect, TX guard, rig state, bench line, DMR packet, GPS NMEA, debug CLI and view section helper tests (see $OUT/hil-skip-test.log)"
		fi
	fi
	# the feature checklist (tests/hil/README.md, "Bring-up mode"): tools/bringup.py check, and the bring-up
	# plugin's tests with a fake radio. bringup.py needs Python 3.11+ (tomllib): the shared lookup's ($REG_PY)
	BRINGUP_PY=$REG_PY
	if [ -n "$BRINGUP_PY" ]; then
		if env -u RFOUNDRY_PORT "$BRINGUP_PY" tools/bringup.py check --pytest-python python3 > "$OUT/bringup-check.log" 2>&1
		then
			ok "feature checklist: $(tail -1 "$OUT/bringup-check.log" | sed 's/^bringup check: //')"
		else
			grep '^error' "$OUT/bringup-check.log" | head -20
			bad "feature checklist (see $OUT/bringup-check.log)"
		fi
	else
		skip "feature checklist: no Python 3.11 or later (set RFOUNDRY_PYTHON)"
	fi
	if python3 -c 'import pytest' 2>/dev/null; then
		if RFOUNDRY_PYTHON=$BRINGUP_PY python3 -m pytest -q -p no:cacheprovider tests/hil/test_bringup.py \
			> "$OUT/bringup-test.log" 2>&1; then
			ok "bring-up mode tests ($(grep -oE '[0-9]+ (passed|skipped)' "$OUT/bringup-test.log" | paste -sd, -))"
		else
			tail -20 "$OUT/bringup-test.log"
			bad "bring-up mode tests (see $OUT/bringup-test.log)"
		fi
	fi
	# the flashing tools: rfoundry's host tests (sector planning, manifests, codec merge, fake bootloader runs), and
	# the self-test of every tool that has one (no USB, synthetic keys and stock files). The APRS decoder and the
	# stack check have their own steps below (a WAV from the host tests, numpy)
	selftests=""
	python3 -W ignore -m unittest discover -s tools/rfoundry/tests > "$OUT/rfoundry-tests.log" 2>&1 && st_ok=1 || st_ok=""
	for t in $(grep -l -e '"--self-test"' tools/*.py tools/*/*.py stub/*.py | grep -v -e aprs_afsk_check -e stack_check); do
		[ -n "$st_ok" ] || break
		echo "== $t --self-test" >> "$OUT/rfoundry-tests.log"
		python3 "$t" --self-test >> "$OUT/rfoundry-tests.log" 2>&1 || { st_ok=""; echo "FAILED: $t" >> "$OUT/rfoundry-tests.log"; }
		selftests="$selftests${selftests:+, }$(basename "$t" .py)"
	done
	if [ -n "$st_ok" ]; then
		ok "flashing tools: $(grep -E '^Ran [0-9]+ tests' "$OUT/rfoundry-tests.log") (rfoundry); self-tests of $selftests"
	else
		tail -30 "$OUT/rfoundry-tests.log"
		bad "flashing tool tests (see $OUT/rfoundry-tests.log)"
	fi
	# the APRS AFSK decoder the HIL tests run on the SDR bench: frames, synthesized I/Q and the firmware's own WAV
	if python3 -c 'import numpy' 2>/dev/null; then
		if make -s -C tests/host aprsTest > "$OUT/aprs-afsk.log" 2>&1 &&	# built by the host step, unless skipped
		   tests/host/aprsTest --wav "$OUT" > /dev/null 2>&1 &&
		   python3 tools/aprs_afsk_check.py --self-test --wav "$OUT/aprs_test_44k1.wav" >> "$OUT/aprs-afsk.log" 2>&1; then
			ok "APRS AFSK decoder self-test ($(grep -c '^ok' "$OUT/aprs-afsk.log") checks)"
		else
			tail -20 "$OUT/aprs-afsk.log"
			bad "APRS AFSK decoder self-test (see $OUT/aprs-afsk.log)"
		fi
	else
		skip "APRS AFSK decoder self-test: numpy not installed"
	fi
	# the stack check's parsers and search on a fixture (the check itself runs with each firmware build)
	if python3 tools/stack_check.py --self-test > "$OUT/stack-check-test.log" 2>&1; then
		ok "stack check self-test ($(grep -c '^ok' "$OUT/stack-check-test.log") checks)"
	else
		grep -v '^ok' "$OUT/stack-check-test.log" | head -20
		bad "stack check self-test (see $OUT/stack-check-test.log)"
	fi
	if python3 tools/check_doc_links.py > "$OUT/doc-links.log" 2>&1; then
		ok "doc links: $(tail -1 "$OUT/doc-links.log" | sed 's/^check_doc_links: //')"
	else
		head -20 "$OUT/doc-links.log"
		bad "doc links (see $OUT/doc-links.log)"
	fi
	if python3 tools/check_keys.py > "$OUT/keys.log" 2>&1; then
		ok "settings area keys: $(tail -1 "$OUT/keys.log" | sed 's/^check_keys: //')"
	else
		head -20 "$OUT/keys.log"
		bad "settings area keys (see $OUT/keys.log)"
	fi
	if python3 tools/check_modes.py > "$OUT/modes.log" 2>&1; then
		ok "channel-mode registry: $(tail -1 "$OUT/modes.log" | sed 's/^check_modes: //')"
	else
		head -20 "$OUT/modes.log"
		bad "channel-mode registry (see $OUT/modes.log)"
	fi
	if python3 tools/check_protocol_ids.py > "$OUT/protocol-ids.log" 2>&1; then
		ok "protocol command numbers: $(tail -1 "$OUT/protocol-ids.log" | sed 's/^check_protocol_ids: //')"
	else
		head -20 "$OUT/protocol-ids.log"
		bad "protocol command numbers (see $OUT/protocol-ids.log)"
	fi
	if python3 tools/glossary.py --check > "$OUT/glossary.log" 2>&1; then
		ok "glossary: $(tail -1 "$OUT/glossary.log" | sed 's/^glossary: //')"
	else
		head -20 "$OUT/glossary.log"
		bad "glossary (see $OUT/glossary.log)"
	fi
	if python3 tools/boot_glyphs.py --check > "$OUT/boot-glyphs.log" 2>&1; then
		ok "BL2 icons: boot/boot_glyphs.inc up to date"
	else
		head -20 "$OUT/boot-glyphs.log"
		bad "BL2 icons (see $OUT/boot-glyphs.log)"
	fi
	# translations (docs/dev/translating.md): the radio's catalogs in step with the source, every translation drawable,
	# none missing or fuzzy, on the radio or the site
	if python3 tools/i18n.py --check > "$OUT/i18n.log" 2>&1 && python3 tools/i18n_test.py >> "$OUT/i18n.log" 2>&1 &&
		(cd site && python3 -m rfoundrysite.i18n) >> "$OUT/i18n.log" 2>&1; then
		ok "translations: $(grep '^i18n: [0-9]' "$OUT/i18n.log" | sed 's/^i18n: //'); $(python3 tools/i18n.py --stats |
			sed -E 's/^([a-z]+) .* \(([0-9]+%)\)$/\1 \2/' | paste -sd ' ' -)"
	else
		grep -v '^changed$' "$OUT/i18n.log" | head -30
		bad "translations (see $OUT/i18n.log)"
	fi
	# English this branch changed while a translation didn't: often right, so a warning (a pull request annotation in
	# GitHub Actions) for the reviewer, never a failure
	python3 tools/i18n_changes.py > "$OUT/i18n-changes.log" 2>&1 || true
	grep -v '^i18n changes: ' "$OUT/i18n-changes.log" || true
	ok "$(grep '^i18n changes: ' "$OUT/i18n-changes.log" || echo "i18n changes: not run")"
	# the web site (docs/dev/website.md): its generator with site/requirements.txt, from the environment or through uv
	if python3 -c "import markdown_it, resvg_py" 2> /dev/null; then SITE_PY="python3"
	elif command -v uv > /dev/null; then SITE_PY="uv run --no-project -q --with-requirements site/requirements.txt python3"
	else SITE_PY=""; fi
	if [ -n "$SITE_PY" ]; then
		if $SITE_PY site/build.py --strict --out "$OUT/site" > "$OUT/site.log" 2>&1; then
			ok "web site: $(tail -1 "$OUT/site.log" | sed 's/^site: //')"
		else
			tail -20 "$OUT/site.log"
			bad "web site build (see $OUT/site.log)"
		fi
		if $SITE_PY site/tests/glossary_test.py > "$OUT/glossary-site.log" 2>&1; then
			ok "glossary markup tests: $(tail -3 "$OUT/glossary-site.log" | head -1)"
		else
			tail -20 "$OUT/glossary-site.log"
			bad "glossary markup tests (see $OUT/glossary-site.log)"
		fi
		if $SITE_PY site/tests/release_test.py > "$OUT/release-site.log" 2>&1; then
			ok "site release and beta tests: $(tail -3 "$OUT/release-site.log" | head -1)"
		else
			tail -20 "$OUT/release-site.log"
			bad "site release and beta tests (see $OUT/release-site.log)"
		fi
		if $SITE_PY site/tests/i18n_test.py > "$OUT/i18n-site.log" 2>&1; then
			ok "site catalogs and second language: $(tail -3 "$OUT/i18n-site.log" | head -1)"
		else
			tail -20 "$OUT/i18n-site.log"
			bad "site catalogs and second language (see $OUT/i18n-site.log)"
		fi
	else
		skip "web site build: site/requirements.txt not installed (pip install -r site/requirements.txt, or install uv)"
	fi
	if command -v node > /dev/null; then
		if RFOUNDRY_SITE_FIXTURES="$OUT/site-tests" site/tests/run.sh > "$OUT/site-tests.log" 2>&1; then
			ok "web flasher tests: $(grep -E '^. pass' "$OUT/site-tests.log" | sed 's/^. //') against rfoundry"
		else
			tail -30 "$OUT/site-tests.log"
			bad "web flasher tests (see $OUT/site-tests.log)"
		fi
	else
		skip "web flasher tests: node not installed"
	fi
	if command -v bash > /dev/null; then
		if tools/ci-runner/job-gate-test.sh > "$OUT/job-gate.log" 2>&1; then
			ok "runner job gate: $(tail -1 "$OUT/job-gate.log" | sed 's/^job-gate: //')"
		else
			cat "$OUT/job-gate.log"
			bad "runner job gate (see $OUT/job-gate.log)"
		fi
	else
		skip "runner job gate: bash not installed"
	fi
else
	skip "python checks: no python3"
fi
fi

# ── 3. firmware: every board, the feature matrix, sizes ──────────────────────
# build BOARD NAME [make variables...]: one configuration; appends a row to the size report
# "205744" "B" / "880" "KB" / "1" "MB" (the linker's --print-memory-usage units) to bytes; empty when unknown
tobytes() {
	case "$2" in
	B) echo "$1" ;;
	KB) echo $(($1 * 1024)) ;;
	MB) echo $(($1 * 1048576)) ;;
	*) echo "" ;;
	esac
}

# The configurations nobody debugs or stack-checks (no-<FEATURE>, fm-minimal, the build option values and extras) build
# without debug info: the image is the same, and the compile is cheaper (Makefile DEBUG_INFO). default and maximal keep -g3.
DBG0="DEBUG_INFO=-g0"

build() {
	b=$1; name=$2; shift 2
	dir="$OUT/$b-$name"
	log="$dir.log"
	failed_before=$FAILED
	target=$(make -s BOARD="$b" BUILD="$dir" "$@" print-vars VARS=TARGET | sed 's/^TARGET=//')	# build options name it
	rm -f "$target.elf"		# always relink: the size report reads the linker's memory-usage lines
	if ! make BOARD="$b" BUILD="$dir" -j"$JOBS" "$@" > "$log" 2>&1; then
		grep -E 'error|undefined' "$log" | head -10
		bad "$b $name: build failed ($*; see $log)"
		echo "| $b | $name | build failed | | | | |" >> "$REPORT"
		return
	fi
	if grep -qi 'warning:' "$log"; then
		grep -i 'warning:' "$log" | sort -u | head -10
		bad "$b $name: warnings ($*; see $log)"
	fi
	# the static stack check (docs/dev/stack-check.md) on the default and the maximal configuration
	if [ "$name" = default ] || [ "$name" = maximal ]; then
		if make -s BOARD="$b" BUILD="$dir" "$@" stack-check > "$dir.stack.log" 2>&1; then
			ok "$b $name: $(grep -E '^stack check .*: every task fits' "$dir.stack.log" | sed 's/^stack check [^:]*: //')"
		else
			grep -E '^  [^ ]+ +(OVER|\?) ' "$dir.stack.log"
			bad "$b $name: stack check (see $dir.stack.log)"
		fi
	fi
	# double and libm in a release image: a warning, not a failure (docs/spec/gotchas.md 13.12)
	if [ "$name" = default ] || [ "$name" = maximal ]; then
		cross=$(make -s BOARD="$b" BUILD="$dir" "$@" print-vars VARS=CROSS | sed 's/^CROSS=//')
		soft=$("${cross}nm" "$target.elf" 2>/dev/null | awk '$2 ~ /^[TtWw]$/ { print $3 }' |
			grep -E '^(__aeabi_(d[a-z]+|[iu]?l?2d|f2d|d2[a-z]+)|__(add|sub|mul|div|extendsf|truncdf|float[a-z]*|fix[a-z]*)df[0-9]?|(sin|cos|tan|asin|acos|atan2?|sqrt|pow|exp|log|log10|floor|ceil|fmod|round|hypot)f?)$' |
			sort -u | tr '\n' ' ')
		if [ -n "$soft" ]; then warn "$b $name: links double or libm code: $soft(docs/spec/gotchas.md 13.12)"; fi
	fi
	bin=$target.bin
	bytes=$(wc -c < "$bin" | tr -d ' ')
	# --print-memory-usage: "FLASH:  123024 B  336 KB  35.76%" (the app region, codec sectors excluded)
	set -- $(grep -E '^ *FLASH:' "$log" | head -1)
	used=$(tobytes "${2:-}" "${3:-}"); size=$(tobytes "${4:-}" "${5:-}")
	if [ -n "$size" ] && [ "$used" -le "$size" ] 2>/dev/null; then
		free=$((size - used))
		pct=$(awk "BEGIN { printf \"%.1f\", 100 * $used / $size }")
	else
		free="?"; pct="?"
		# the app region's fit: the linker fails on an overflow; this catches a log it couldn't be read from
		[ -n "$size" ] && [ -n "$used" ] && bad "$b $name: $used bytes used in a $size byte app region"
	fi
	delta=""
	if [ "$name" = default ]; then
		default_bytes=$bytes
	elif [ -n "${default_bytes:-}" ]; then
		delta=$((bytes - default_bytes))
	fi
	echo "| $b | $name | $bytes | $delta | $free | $pct % |" >> "$REPORT"
	ok "$b $name: $bytes bytes, $free bytes free in the app region"
	# the RAM ratchet (docs/dev/ram.md): the default build's static RAM against the board's recorded figure. The
	# figures hold for the pinned toolchain (platform.toml [toolchain] version, major.minor against the compiler's)
	if [ "$name" = default ]; then
		limit=$(reg get "$b" ci.ram_static 2>/dev/null) || limit=""
		pin=$(reg platform "$(reg get "$b" platform 2>/dev/null)" toolchain.version 2>/dev/null) || pin=""
		have=$("$cc" -dumpfullversion 2>/dev/null) || have=""
		if [ -z "$REG_PY" ]; then
			skip "$b $name: static RAM not checked: the board registry can't be read ($(cat "$OUT/rfoundry-python.log"))"
		elif [ "$(echo "$have" | cut -d. -f1-2)" != "$(echo "$pin" | cut -d. -f1-2)" ]; then
			skip "$b $name: static RAM not checked: $(basename "$cc") ${have:-?}, the recorded figure is for ${pin:-?} ($(python3 tools/ram_report.py --check 0 "$target.map" | sed 's/, .*//'))"
		elif [ -z "$limit" ]; then
			bad "$b $name: no recorded static RAM (boards/$b/board.toml [ci] ram_static, docs/dev/ram.md): $(python3 tools/ram_report.py --check 0 "$target.map")"
		elif ! ram=$(python3 tools/ram_report.py --check "$limit" "$target.map" 2>&1); then
			bad "$b $name: $ram (docs/dev/ram.md)"
		else
			case "$ram" in
			*"lower it"*) warn "$b $name: $ram (boards/$b/board.toml [ci] ram_static)" ;;
			*) ok "$b $name: $ram" ;;
			esac
		fi
	fi
	# a tree that failed (warnings, stack check, RAM) stays for debugging
	if [ "${RFOUNDRY_CI_PRUNE:-1}" != 0 ] && [ "$FAILED" = "$failed_before" ]; then
		cp "$bin" "$dir.bin" && rm -rf "$dir"
	fi
}

# builds BOARD [--extra]: each "name VAR=value..." line tools/boards.py builds prints, built. Read from a file, not a
# pipe: a pipe's loop runs in a subshell, and build's ok / bad would be lost with it
builds() {
	reg builds "$@" > "$OUT/$1.builds" || bad "$1: tools/boards.py builds $*"
	while read -r bname bargs <&3; do
		# shellcheck disable=SC2086
		build "$1" "$bname" $bargs $DBG0
	done 3< "$OUT/$1.builds"
	rm -f "$OUT/$1.builds"
}

if step firmware; then
# ccache is optional: used when installed, unless RFOUNDRY_CI_CCACHE=0. Under CI ($CI is set by the runners) a cache
# directory of its own in $OUT, so a runner that keeps its home between jobs restores nothing (docs/dev/ci.md). The
# stats are the difference between before and after, so a shared cache dir and a concurrent run don't distort them
ccache_stat() { ccache --print-stats 2> /dev/null | awk -v k="$1" '$1 == k { v = $2 } END { print v + 0 }'; }
# From 4.10 ccache stores the -fcallgraph-info output (the .ci files the stack check reads); an older one restores the
# object on a hit and not its .ci, which weakens the check without failing it. Gets "major minor" of "ccache version X.Y[.Z]"
cc_ver="$(command -v ccache > /dev/null 2>&1 && ccache --version 2> /dev/null | head -1 | sed -n 's/^[^0-9]*\([0-9][0-9]*\)\.\([0-9][0-9]*\).*/\1 \2/p')"
cc_old=0
if [ -n "$cc_ver" ]; then
	set -- $cc_ver
	{ [ "$1" -lt 4 ] || { [ "$1" -eq 4 ] && [ "$2" -lt 10 ]; }; } && cc_old=1
else
	cc_old=1
fi
if [ "${RFOUNDRY_CI_CCACHE:-1}" != 0 ] && command -v ccache > /dev/null 2>&1 && [ "$cc_old" = 0 ]; then
	[ -n "${CI:-}" ] && [ -z "${CCACHE_DIR:-}" ] && export CCACHE_DIR="$PWD/$OUT/ccache"
	export CCACHE=ccache
	cc_before="$(ccache_stat direct_cache_hit) $(ccache_stat preprocessed_cache_hit) $(ccache_stat cache_miss)"
	echo "ci: ccache on ($(ccache --version | head -1), cache $(ccache --get-config cache_dir))"
else
	unset CCACHE
	cc_before=""
	if [ "${RFOUNDRY_CI_CCACHE:-1}" = 0 ]; then cc_why='RFOUNDRY_CI_CCACHE=0'
	elif ! command -v ccache > /dev/null 2>&1; then cc_why='not installed'
	else cc_why="$(ccache --version 2> /dev/null | head -1) is older than 4.10: it doesn't cache -fcallgraph-info output"; fi
	echo "ci: ccache off ($cc_why)"
fi
[ -n "$REG_PY" ] || bad "firmware: $(cat "$OUT/rfoundry-python.log") (the build options, extras and stubs come from it)"
{
	echo "# Image sizes ($(git rev-parse --short=8 HEAD 2>/dev/null), $(date '+%Y-%m-%d %H:%M'))"
	echo
	echo "Bytes of the .bin; delta against the board's default; free = the linker's app FLASH region minus used (the"
	echo "codec windows are outside that region)."
	echo
	echo "| Board | Config | Image bytes | Delta | Free | Used |"
	echo "|---|---|---|---|---|---|"
} > "$REPORT"

for bm in boards/*/board.mk boards/*/; do
	case "$bm" in
	*/board.mk) ;;
	*) [ -f "$bm/board.mk" ] || skip "$(basename "$bm"): no boards/$(basename "$bm")/board.mk yet (its platform hasn't landed)"
	   continue ;;
	esac
	b=$(basename "$(dirname "$bm")")
	[ -n "$ONLY" ] && case ",$ONLY," in *",$b,"*) false ;; *) true ;; esac && continue
	echo "== firmware: $b"
	cc=$(make -s BOARD="$b" print-cc 2>/dev/null)
	if [ -z "$cc" ] || ! command -v "$cc" > /dev/null 2>&1; then
		skip "$b: compiler ${cc:-?} not installed ($(reg platform "$(reg get "$b" platform)" toolchain.build 2>/dev/null))"
		continue
	fi
	SELECTED_PLATFORMS="${SELECTED_PLATFORMS:-} $(reg get "$b" platform)"
	default_bytes=""
	if [ "$MATRIX" = 0 ]; then
		build "$b" default
		# Each build option value besides the default (a band): its image, default config
		builds "$b"
	fi
	features=$(make -s BOARD="$b" print-config 2>/dev/null)
	all_on=""
	unsupported=" $(make -s BOARD="$b" print-unsupported 2>/dev/null) $(make -s BOARD="$b" print-not-written 2>/dev/null)"
	unsupported="$unsupported $(make -s BOARD="$b" print-maximal-skip 2>/dev/null) $MAXIMAL_SKIP "
	required=" $(make -s BOARD="$b" print-required 2>/dev/null) "
	for kv in $features; do
		f=${kv%%=*}
		case "$unsupported" in *" $f "*) ;; *) all_on="$all_on CONFIG_$f=y" ;; esac
		[ "$QUICK" = 1 ] && continue
		case "$required" in *" $f "*) continue ;; esac
		[ "${kv#*=}" = y ] && build "$b" "no-$f" "CONFIG_$f=n" $DBG0
	done
	if [ "$QUICK" = 0 ]; then
		# The board's [ci] extra configurations (a diagnostic only one board carries, with what it needs to fit)
		builds "$b" --extra
		build "$b" fm-minimal CONFIG_DMR=n CONFIG_USB=n CONFIG_VFO=n CONFIG_DIAG=n CONFIG_SUBTONE=n CONFIG_FONT_XL=n $DBG0
	fi
	# A switch whose parent is left out (everything that needs DMR on a board where DMR isn't written) is left out too:
	# config/features.mk's checks name one such switch per pass, until the set passes them
	maximal_vars=$(make -s BOARD="$b" print-maximal-vars 2>/dev/null)
	dropped=""
	# shellcheck disable=SC2086
	while err=$(make -s BOARD="$b" $all_on $maximal_vars print-config 2>&1 >/dev/null); [ -n "$err" ]; do
		f=$(printf '%s\n' "$err" | sed -n 's/.*CONFIG_\([A-Z0-9_]*\)=y needs .*/\1/p' | head -1)
		case "$all_on " in *" CONFIG_$f=y "*) ;; *) break ;; esac	# not a dependency: the build reports it
		# the leading space stays, or the first switch could never match the test above once one was dropped
		all_on=" $(printf '%s ' $all_on | sed "s/ CONFIG_$f=y / /;s/^CONFIG_$f=y //")"
		dropped="$dropped $f"
	done
	[ -n "$dropped" ] && echo "ci: $b maximal: off, their parent left out:$dropped"
	# Maximal with --quick too: its flash and the stack check's deepest chains are where a pull request runs out first
	# shellcheck disable=SC2086
	build "$b" maximal $all_on $maximal_vars
done
# Each platform's flash stubs (platform.toml stubs), once, when any board on the platform was built: one image serves
# every board on it. Built with that platform's compiler (the first board's print-cc), then the stub's own check target
for p in $(for x in ${SELECTED_PLATFORMS:-}; do echo "$x"; done | sort -u); do
	pb=$(reg list --platform "$p" | head -1)
	cc=$(make -s BOARD="$pb" print-cc 2>/dev/null)
	for st in $(reg platform "$p" stubs); do
		sdir="$OUT/$(echo "$st" | tr '/' '-')"
		log="$sdir.log"
		rm -rf "$sdir"		# always rebuild: the warning check reads the compiler's output
		# the stub's Makefile takes the tool prefix (CROSS): the compiler's path without "gcc"
		if make -C "$st" CROSS="${cc%gcc}" BUILD="$(pwd)/$sdir" all check > "$log" 2>&1; then
			if grep -qi 'warning:' "$log"; then
				grep -i 'warning:' "$log" | sort -u | head -10
				bad "$st: warnings (see $log)"
			else
				ok "$st: $(grep -E '^stub image ' "$log" | sed 's/^stub image [^:]*: //'), the check passed"
			fi
		else
			grep -E 'error|ASSERT|differs' "$log" | head -10
			bad "$st: build or check failed (see $log)"
		fi
	done
done
# A worktree that reads third_party/ from another checkout (platform/third_party.mk, tools/worktree.sh): a scratch
# worktree of HEAD without submodules of its own must parse a build against this tree's copies, stop without them and
# on a moved pin, answer the query targets, and stay clean through a checkout with submodule.recurse. make -n is
# enough: the checks run while make reads the Makefile
tp_dir=$PWD/third_party
[ -n "$(ls -A "$tp_dir/FreeRTOS-Kernel" 2>/dev/null)" ] || tp_dir=${RFOUNDRY_THIRD_PARTY:-}
tb=$(for x in ${SELECTED_PLATFORMS:-}; do reg list --platform "$x" | head -1; done | head -1)
if [ -z "$tb" ] || [ -z "$tp_dir" ]; then
	skip "shared third_party: no board built, or no checked-out third_party/ to share"
else
	tp_wt=$PWD/$OUT/tp-worktree
	tp_log=$PWD/$OUT/tp-worktree.log
	tp_fail=
	# tpm DIR: make -n in the scratch worktree with RFOUNDRY_THIRD_PARTY=DIR (empty: unset)
	tpm() { (cd "$tp_wt" && RFOUNDRY_THIRD_PARTY=$1 make -n BOARD="$tb" BUILD="$tp_wt/build") >> "$tp_log" 2>&1; }
	git worktree remove --force "$tp_wt" 2> /dev/null || true
	if ! tools/worktree.sh add "$tp_wt" --detach HEAD > "$tp_log" 2>&1; then tp_fail="tools/worktree.sh add failed"
	elif ! tpm "$tp_dir"; then tp_fail="a build with RFOUNDRY_THIRD_PARTY stopped"
	elif tpm ""; then tp_fail="a build without third_party/ went on"
	elif ! (cd "$tp_wt" && RFOUNDRY_THIRD_PARTY="" make -s BOARD="$tb" print-vars VARS=TARGET) >> "$tp_log" 2>&1; then
		tp_fail="print-vars needs third_party/"
	elif ! git -C "$tp_wt" -c submodule.recurse=true checkout -q --detach HEAD >> "$tp_log" 2>&1 ||
		[ -n "$(git -C "$tp_wt" status --porcelain 2>> "$tp_log")" ]; then
		tp_fail="git status not clean after a checkout with submodule.recurse"
	else
		# a commit that moves the first submodule: the pin check must stop the build
		m=$(git -C "$tp_wt" ls-tree HEAD third_party/ | awk 'NR == 1 { print $4 }')
		git -C "$tp_wt" update-index --cacheinfo "160000,0000000000000000000000000000000000000001,$m" &&
			git -C "$tp_wt" -c user.name=ci -c user.email=ci@localhost commit -q --no-verify -m "pin test" >> "$tp_log" 2>&1
		if tpm "$tp_dir"; then tp_fail="a build went on with $m at another commit"
		elif ! grep -q "\*\*\* .*${m#third_party/}" "$tp_log"; then tp_fail="the pin check did not name ${m#third_party/}"
		fi
	fi
	git worktree remove --force "$tp_wt" 2>> "$tp_log" || true
	if [ -z "$tp_fail" ]; then ok "shared third_party: a worktree without submodules builds $tb from $tp_dir"
	else bad "shared third_party: $tp_fail (see $tp_log)"; fi
fi
if [ -n "$cc_before" ]; then
	set -- $cc_before
	cc_hit=$(( $(ccache_stat direct_cache_hit) - ${1:-0} + $(ccache_stat preprocessed_cache_hit) - ${2:-0} ))
	cc_miss=$(( $(ccache_stat cache_miss) - ${3:-0} ))
	echo "ci: ccache: $cc_hit hits, $cc_miss misses ($(awk "BEGIN { t = $cc_hit + $cc_miss; printf \"%.1f\", t ? 100 * $cc_hit / t : 0 }") % hit rate)"
fi
echo
cat "$REPORT"
echo
fi

# ── 4. license checks ────────────────────────────────────────────────────────
if step licenses; then
echo "== licenses"
if tools/license_grep.sh; then ok "license_grep"; else bad "license_grep: markers of foreign code found"; fi
# third_party must stay submodule links (mode 160000) in HEAD: a worktree that symlinks them must never commit the
# symlinks (a merge would then replace the submodules in every checkout)
if git ls-tree HEAD third_party/ | awk '$1 != "160000" {bad=1} END {exit bad}'; then ok "third_party: submodule links"
else bad "third_party: entries in HEAD are not submodule links (git ls-tree HEAD third_party/)"; fi
if command -v reuse > /dev/null; then
	if reuse lint > "$OUT/reuse.log" 2>&1; then ok "reuse lint"; else tail -30 "$OUT/reuse.log"; bad "reuse lint (see $OUT/reuse.log)"; fi
else
	skip "reuse lint: reuse not installed (pipx install reuse, or pip install --user reuse)"
fi
fi

# ── 5. similarity scan (author's machine only) ──────────────────────────────
REFS=${RFOUNDRY_SIMILARITY_REFS:-}
if ! step similarity; then
	:
elif [ -n "$REFS" ]; then
	echo "== similarity scan"
	# shellcheck disable=SC2086
	if python3 tools/similarity_scan.py --report "$OUT/similarity.txt" $REFS; then
		ok "similarity scan: no shared token runs"
	else
		bad "similarity scan: shared token runs, review $OUT/similarity.txt by hand"
	fi
else
	skip "similarity scan: set RFOUNDRY_SIMILARITY_REFS to the reference trees to run it"
fi

echo
if [ -n "$WARNED" ]; then
	echo "ci: warnings:$WARNED"
fi
if [ -n "$SKIPPED" ]; then
	echo "ci: skipped:$SKIPPED"
fi
if [ -n "$FAILED" ]; then
	echo "ci: FAILED:$FAILED"
	exit 1
fi
echo "ci: all checks passed"
