#!/usr/bin/env bash
# Host and join as two processes over real UDP on localhost (SPEC.md T3).
set -u
here="$(cd "$(dirname "$0")" && pwd)"
bin="$here/udp_harness"
frames="${1:-600}"
tmp="$(mktemp -d)"
mkdir -p "$tmp/host" "$tmp/join"

"$bin" host "$tmp/host" "$frames" > "$tmp/host.log" 2>&1 &
hp=$!
sleep 0.3
"$bin" join "$tmp/join" "$frames" > "$tmp/join.log" 2>&1 &
jp=$!
wait $hp; hr=$?
wait $jp; jr=$?

h=$(grep RESULT "$tmp/host.log"); j=$(grep RESULT "$tmp/join.log")
echo "host: $h"
echo "join: $j"
hd=${h##*digest=}; jd=${j##*digest=}
if [ $hr -eq 0 ] && [ $jr -eq 0 ] && [ -n "$hd" ] && [ "$hd" = "$jd" ]; then
	echo "PASS udp${NP_OSD:+ (OSD mode)}"
	rm -rf "$tmp"
	exit 0
fi
echo "FAIL udp${NP_OSD:+ (OSD mode)} (logs in $tmp)"
tail -20 "$tmp/host.log" "$tmp/join.log"
exit 1
