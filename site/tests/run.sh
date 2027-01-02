#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The web flasher's tests: fixtures from rfoundry (Python), every radio's picture (radio_images_test.py), the scaled screenshots (shots_test.py), the serve
# and rebuild loop (devserver_test.py), the rfoundry tool zip of the manual install kit (toolzip_test.py), the firmware download links (firmware_links_test.py; the network check only with RFOUNDRY_LINK_CHECK=1),
# the list of files the editor keeps for use offline (offline_test.py), then the JavaScript modules against them (Node 20.10+).
#   site/tests/run.sh
set -eu
cd "$(dirname "$0")/../.."
OUT=${RFOUNDRY_SITE_FIXTURES:-build/site-tests}
python3 site/tests/fixtures.py "$OUT"
python3 site/tests/radio_images_test.py
python3 site/tests/shots_test.py
python3 site/tests/devserver_test.py
python3 site/tests/features_test.py
python3 site/tests/toolzip_test.py
python3 site/tests/firmware_links_test.py
python3 site/tests/offline_test.py
RFOUNDRY_SITE_FIXTURES="$OUT" python3 site/tests/flash_cta_test.py
# more files at once than cores: most of the time they wait for simulated cables
RFOUNDRY_SITE_FIXTURES="$OUT" node --test --test-concurrency=8 site/tests/*.test.mjs
