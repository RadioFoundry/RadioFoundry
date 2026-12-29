#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Compile a host test and record the sources and headers it reads, so make rebuilds it when one of them changes:
#
#   cc_deps.sh COMPILER ARGS... -o NAME
#
# writes out/deps/NAME.d, which the Makefile includes. NAME depends on the stamp out/deps/NAME.in, and the stamp on the
# files: with the files as its own prerequisites, the recipes that compile $(filter %.c,$^) would get extra sources.
set -eu

record() {
	name='' n=$#
	while [ "$n" -gt 0 ]; do	# the same arguments without -o NAME: -MM takes no -o with several sources
		arg=$1; shift; n=$((n - 1))
		if [ "$arg" = -o ]; then name=$1; shift; n=$((n - 1)); else set -- "$@" "$arg"; fi
	done
	dep=out/deps/$name
	mkdir -p out/deps
	"$@" -w -MM -MP -MT "$dep.in" > "$dep.tmp"
	# -MP lets a header go away without stopping make; the same for the sources
	for arg in "$@"; do
		case $arg in *.c) echo "$arg:" ;; esac
	done >> "$dep.tmp"
	printf '%s: %s\n%s:\n\t@touch $@\n' "$name" "$dep.in" "$dep.in" >> "$dep.tmp"
	: > "$dep.in"	# before the compile, so an edit during it is newer
	mv "$dep.tmp" "$dep.d"	# only when complete: a failed run keeps the last record, so the test stays out of date
}

record "$@"
exec "$@"
