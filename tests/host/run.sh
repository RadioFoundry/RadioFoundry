#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Host tests for the RT-4D protocol code (no target, no radio).
#   sh tests/host/run.sh
set -e
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
CFLAGS="-std=c11 -Wall -Wextra -DRT4D_HOST_TEST -I boards/rt4d"
$CC $CFLAGS tests/host/basebandTest.c boards/rt4d/baseband_rt4d.c -o /tmp/rt4d-basebandTest
$CC $CFLAGS tests/host/dmrFrameTest.c boards/rt4d/dmr_rt4d.c boards/rt4d/baseband_rt4d.c -o /tmp/rt4d-dmrFrameTest
$CC $CFLAGS tests/host/codeplugTest.c boards/rt4d/rt4d_codeplug.c boards/rt4d/dmr_rt4d.c boards/rt4d/baseband_rt4d.c -o /tmp/rt4d-codeplugTest
$CC $CFLAGS tests/host/kissTest.c boards/rt4d/host_link.c -o /tmp/rt4d-kissTest
$CC $CFLAGS tests/host/boardMathTest.c -o /tmp/rt4d-boardMathTest
/tmp/rt4d-basebandTest
/tmp/rt4d-dmrFrameTest
/tmp/rt4d-codeplugTest
/tmp/rt4d-kissTest
/tmp/rt4d-boardMathTest
