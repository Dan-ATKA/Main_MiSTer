#!/usr/bin/env bash
# Host and join as two processes over real UDP on localhost (SPEC.md T3).
set -u
here="$(cd "$(dirname "$0")" && pwd)"
bin="$here/udp_harness"
frames="${1:-600}"
tmp="$(mktemp -d)"
mkdir -p "$tmp/host" "$tmp/join"

# NP_SERVER_BIN: meet through a real netplay-server, which also hands out the game
if [ -n "${NP_SERVER_BIN:-}" ]; then
	mkdir -p "$tmp/srv/roms"
	"$bin" makerom "$tmp/srv/roms/game.nes"
	printf 'port=47846\nkey=testkey\nroms=roms\n' > "$tmp/srv/netplay-server.ini"
	"$NP_SERVER_BIN" -config "$tmp/srv/netplay-server.ini" > "$tmp/server.log" 2>&1 &
	sp=$!
	trap 'kill $sp 2>/dev/null' EXIT
	sleep 0.5
	export NP_SERVER=127.0.0.1:47846 NP_KEY=testkey
fi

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
	echo "PASS udp${NP_OSD:+ (OSD mode)}${NP_SERVER_BIN:+ (server)}"
	rm -rf "$tmp"
	exit 0
fi
echo "FAIL udp${NP_OSD:+ (OSD mode)}${NP_SERVER_BIN:+ (server)} (logs in $tmp)"
tail -20 "$tmp/host.log" "$tmp/join.log" ${NP_SERVER_BIN:+"$tmp/server.log"}
exit 1
