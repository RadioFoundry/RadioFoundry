#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Test cc_deps.sh: a small program in a temporary directory is rebuilt when a file it reads changes, and only then.
#
#   cc_deps_check.sh COMPILER...
set -eu
dir=$(mktemp -d "${TMPDIR:-/tmp}/cc_deps.XXXXXX"); trap 'rm -rf "$dir"' EXIT
cp "$(dirname "$0")/cc_deps.sh" "$dir"
cd "$dir"
unset MAKEFLAGS MFLAGS MAKELEVEL || true

cat > Makefile <<EOF
override CC := ./cc_deps.sh ${*:-cc}
prog: main.c
	@echo x >> builds
	@\$(CC) '-DTEXT="a b"' -o \$@ main.c part.c
-include \$(wildcard out/deps/prog.d)
EOF
echo '#define VALUE 0' > value.h
printf '#include "value.h"\nint part(void) { return VALUE; }\n' > part.c
printf 'int part(void);\nint main(void) { return part() + (sizeof(TEXT) != 4); }\n' > main.c

# step NAME ok|fails BUILDS: runs make, which must succeed or fail after this many builds
step() {
	: > builds
	if make prog > log 2>&1; then got=ok; else got=fails; fi
	n=$(($(wc -l < builds)))
	[ "$got $n" = "$2 $3" ] || { echo "FAIL cc_deps: $1: $got, $n builds, not $2, $3"; cat log; exit 1; }
}
# Every file gets the same old time, so the next edit is newer even where make compares whole seconds
age() { find . -type f -exec touch -t 202001010000 {} +; }

step "first build" ok 1
age; step "nothing changed" ok 0
echo '#define VALUE (0)' > value.h; step "header edited" ok 1
age; echo >> part.c; step "source its rule doesn't list edited" ok 1
age; cp -p value.h saved.h; rm value.h; step "header missing" fails 1
cp -p saved.h value.h; step "header back with its old time" ok 1
age; echo broken > value.h; step "header broken" fails 1
step "header still broken" fails 1
cp -p saved.h value.h; step "header repaired" ok 1
age; mv value.h moved.h; sed 's/value\.h/moved.h/' part.c > part.new; mv part.new part.c; step "header renamed" ok 1
age; step "nothing changed after that" ok 0
age; mv part.c moved.c; sed 's/part\.c/moved.c/' Makefile > Makefile.new; mv Makefile.new Makefile; echo >> moved.c
step "source renamed" ok 1
./prog
echo "# PASSED cc_deps"
