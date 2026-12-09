#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The agent (snmpPeer) against independent managers: tools/rfoundry_snmp.py always, and the system's SNMP command line
# tools (snmpget, snmpwalk, snmpbulkwalk, snmpset) when they are installed (used as external programs only).
set -e
cd "$(dirname "$0")"
PY="python3 -I ../../tools/rfoundry_snmp.py"
PORT=$((20000 + $$ % 20000))
TPORT=$((PORT + 1))

./snmpPeer $PORT > snmpPeer.out &
PEER=$!
LISTEN=
fail() {
	echo "snmp_peer_check: $*"
	[ -z "$PEER" ] || kill $PEER 2>/dev/null
	[ -z "$LISTEN" ] || kill $LISTEN 2>/dev/null
	exit 1
}
# Up when it answers (a loaded -j build can take seconds to start it), at most about 5 s
i=0
until $PY -p $PORT -t 0.2 get 127.0.0.1 sysName.0 > /dev/null 2>&1; do
	i=$((i + 1))
	[ $i -lt 25 ] || fail "snmpPeer didn't answer on port $PORT"
	kill -0 $PEER 2>/dev/null || fail "snmpPeer exited: $(cat snmpPeer.out)"
done

$PY -p $PORT get 127.0.0.1 sysName.0 rfoundryDmrId.0 rfoundryRssi.0 > snmpPeer.get || fail "rfoundry_snmp get"
grep -q "sysName.0 = Q0TEST" snmpPeer.get || fail "sysName: $(cat snmpPeer.get)"
grep -q "rfoundryDmrId.0 = 9990001" snmpPeer.get || fail "rfoundryDmrId: $(cat snmpPeer.get)"
grep -q "rfoundryRssi.0 = -101" snmpPeer.get || fail "rfoundryRssi: $(cat snmpPeer.get)"
$PY -p $PORT walk 127.0.0.1 > snmpPeer.walk || fail "rfoundry_snmp walk"
N=$(wc -l < snmpPeer.walk | tr -d ' ')
[ "$N" -ge 60 ] || fail "walk: only $N instances"
$PY -p $PORT -c private set 127.0.0.1 sysName.0 s:W1AW > /dev/null || fail "rfoundry_snmp set"
$PY -p $PORT get 127.0.0.1 sysName.0 | grep -q "= W1AW" || fail "set didn't take"
if $PY -p $PORT -t 0.5 set 127.0.0.1 sysName.0 s:X > /dev/null 2>snmpPeer.err; then fail "SET with public worked"; fi
grep -q noAccess snmpPeer.err || fail "SET with public: $(cat snmpPeer.err)"
echo "# rfoundry_snmp.py: get, walk ($N instances), set, noAccess"

if command -v snmpwalk > /dev/null 2>&1; then
	snmpget -v2c -c public -t 1 -r 1 -On -m '' -Ln 127.0.0.1:$PORT 1.3.6.1.2.1.1.5.0 | grep -q 'STRING: "W1AW"' \
		|| fail "snmpget sysName"
	# (both walks end with a "No more variables" line for the endOfMibView; values that tick are left out)
	snmpwalk -v2c -c public -t 1 -r 1 -On -m '' -Ln 127.0.0.1:$PORT 1.3 | grep -v 'No more variables' \
		| cut -d' ' -f1 > snmpPeer.nwalk || fail "snmpwalk"
	M=$(wc -l < snmpPeer.nwalk | tr -d ' ')
	[ "$M" = "$N" ] || fail "snmpwalk saw $M instances, rfoundry_snmp.py $N"
	snmpbulkwalk -v2c -c public -t 1 -r 1 -On -m '' -Ln -Cr7 127.0.0.1:$PORT 1.3 | grep -v 'No more variables' \
		| cut -d' ' -f1 > snmpPeer.bwalk || fail "snmpbulkwalk"
	cmp -s snmpPeer.nwalk snmpPeer.bwalk || fail "snmpbulkwalk differs from snmpwalk"
	snmpset -v2c -c private -t 1 -r 1 -On -m '' -Ln 127.0.0.1:$PORT 1.3.6.1.2.1.1.5.0 s Q0TEST > /dev/null \
		|| fail "snmpset"
	snmpget -v2c -c public -t 1 -r 1 -On -m '' -Ln 127.0.0.1:$PORT 1.3.6.1.2.1.1.3.0 1.3.6.1.4.1.32473.2.1.3.7.0 \
		> snmpPeer.nget || fail "snmpget 2"
	grep -q "Timeticks" snmpPeer.nget && grep -q "Gauge32: 439412500" snmpPeer.nget || fail "$(cat snmpPeer.nget)"
	echo "# system tools: snmpget, snmpwalk ($M), snmpbulkwalk, snmpset agree"
	# docs/spec/RFOUNDRY-MIB.txt names every enterprise instance the agent has. It imports the standard SMI MIBs, which
	# Debian and Ubuntu leave out of net-snmp (snmp-mibs-downloader): without them the check is skipped
	if ! snmptranslate -m SNMPv2-SMI:SNMPv2-TC .1.3.6.1.4.1 2>/dev/null | grep -q '^SNMPv2-SMI::enterprises'; then
		echo "# RFOUNDRY-MIB.txt check skipped (standard MIBs SNMPv2-SMI/SNMPv2-TC not installed)"
	else
	snmpwalk -v2c -c public -t 1 -r 1 -OS -M "+$PWD/../../docs/spec" -m +RFOUNDRY-MIB -Ln 127.0.0.1:$PORT \
		.1.3.6.1.4.1.32473 > snmpPeer.mwalk 2> snmpPeer.merr || fail "snmpwalk with RFOUNDRY-MIB"
	U=$(grep -v -c '^RFOUNDRY-MIB::rfoundry[A-Za-z]*\.[0-9][0-9]* = ' snmpPeer.mwalk || true)
	E=$(wc -l < snmpPeer.mwalk | tr -d ' ')
	[ "$U" = "0" ] && [ "$E" -ge 40 ] || fail "RFOUNDRY-MIB doesn't name ($E instances): $(grep -v '^RFOUNDRY-MIB::' snmpPeer.mwalk | head -3)"
	grep -q -i -E "error|unlinked|cannot" snmpPeer.merr && fail "RFOUNDRY-MIB.txt: $(head -3 snmpPeer.merr)"
	echo "# RFOUNDRY-MIB.txt parses and names all $E enterprise instances"
	fi
else
	echo "# system SNMP tools not installed: skipped"
fi
kill -TERM $PEER 2>/dev/null || true	# (an exited peer: wait reports it)
wait $PEER || fail "the agent reported parse errors: $(cat snmpPeer.out)"
PEER=	# reaped: a later fail() must not signal its PID

# Notifications: two traps to the listener, sent once it says its port is bound. A loaded -j build can take seconds
# to start Python, and a trap sent before then is lost; -t ends the listener rather than leave the build waiting
rm -f snmpPeer.listen	# a failed run leaves its "listening" line: the wait below must not see it
$PY -p $TPORT -t 10 traps -n 2 > snmpPeer.traps 2> snmpPeer.listen &
LISTEN=$!
i=0
until grep -q "^listening" snmpPeer.listen 2>/dev/null; do
	i=$((i + 1))
	[ $i -lt 100 ] || fail "the trap listener didn't start"
	kill -0 $LISTEN 2>/dev/null || fail "the trap listener exited: $(cat snmpPeer.listen)"
	sleep 0.1
done
./snmpPeer --trap $TPORT
wait $LISTEN || { LISTEN=; fail "no traps: $(cat snmpPeer.listen)"; }
LISTEN=
grep -q "snmpTrapOID.0 = 1.3.6.1.4.1.32473.2.0.1" snmpPeer.traps || fail "traps: $(cat snmpPeer.traps)"
grep -q "rfoundryEventSource.0 = 9990002" snmpPeer.traps || fail "trap bindings: $(cat snmpPeer.traps)"
grep -q "snmpTrapOID.0 = 1.3.6.1.6.3.1.1.5.1" snmpPeer.traps || fail "coldStart: $(cat snmpPeer.traps)"
echo "# notifications: rfoundryCallStart and coldStart decoded"
rm -f snmpPeer.mwalk snmpPeer.merr snmpPeer.out snmpPeer.get snmpPeer.walk snmpPeer.err snmpPeer.nwalk snmpPeer.bwalk snmpPeer.nget snmpPeer.traps snmpPeer.listen
