#!/usr/bin/env bash
# Host and join as two processes over real UDP on localhost (SPEC.md T3).
set -u
here="$(cd "$(dirname "$0")" && pwd)"
bin="$here/udp_harness"
frames="${1:-600}"
tmp="$(mktemp -d)"
mkdir -p "$tmp/host" "$tmp/join"
# NP_SYSTEM=snes: the SNES core (game in roms/SNES on the server, .sfc)
# NP_SYSTEM=gb2p: Game Boy 2P (roms/GB, .gb), NP_TWO=1 with two games
case "${NP_SYSTEM:-}" in
	snes) sysdir=SNES; ext=sfc ;;
	gb2p) sysdir=GB; ext=gb ;;
	arcade) sysdir=; ext=nes ;;   # nothing from the server: the games are MRA files
	gba) sysdir=GBA; ext=gba ;;   # wireless adapter (SPEC.md 13): each side its own game
	ao486) sysdir=; ext=nes ;;    # network card (SPEC.md 15.4): a LAN room, no game
	*)    sysdir=; ext=nes ;;
esac

# NP_SERVER_BIN: meet through a real netplay-server, which also hands out the game
if [ -n "${NP_SERVER_BIN:-}" ]; then
	mkdir -p "$tmp/srv/roms/$sysdir"
	"$bin" makerom "$tmp/srv/roms/$sysdir/game.$ext"
	[ -n "${NP_TWO:-}" ] && "$bin" makerom "$tmp/srv/roms/$sysdir/game2.$ext" 1
	printf 'port=47846\nkey=testkey\nroms=roms\n' > "$tmp/srv/netplay-server.ini"
	"$NP_SERVER_BIN" -config "$tmp/srv/netplay-server.ini" > "$tmp/server.log" 2>&1 &
	sp=$!
	trap 'kill $sp 2>/dev/null' EXIT
	sleep 0.5
	export NP_SERVER=127.0.0.1:47846 NP_KEY=testkey
fi

"$bin" host "$tmp/host" "$frames" > "$tmp/host.log" 2>&1 &
hp=$!
# NP_DECOY: a second host waits with the same game (nobody joins it)
dp=
if [ -n "${NP_DECOY:-}" ]; then
	mkdir -p "$tmp/decoy"
	NP_NAME=Decoy "$bin" host "$tmp/decoy" "$frames" > "$tmp/decoy.log" 2>&1 &
	dp=$!
fi
sleep 0.3
${NP_NEO_SPLIT_JOIN:+env NP_NEO_SPLIT=1} "$bin" join "$tmp/join" "$frames" > "$tmp/join.log" 2>&1 &
jp=$!
# NP_AO486_PLAYERS=3: a third MiSTer joins the ao486 room (through the server, SPEC.md 15.6)
tp=
if [ "${NP_AO486_PLAYERS:-2}" -ge 3 ]; then
	mkdir -p "$tmp/third"
	sleep 0.3
	NP_NAME=Third NP_AO486_TAG=CC "$bin" join "$tmp/third" "$frames" > "$tmp/third.log" 2>&1 &
	tp=$!
fi
wait $hp; hr=$?
wait $jp; jr=$?
tr=0
[ -n "$tp" ] && { wait $tp; tr=$?; }
[ -n "$dp" ] && kill $dp 2>/dev/null

h=$(grep RESULT "$tmp/host.log"); j=$(grep RESULT "$tmp/join.log")
echo "host: $h"
echo "join: $j"
hd=${h##*digest=}; jd=${j##*digest=}
repair_what="turns Netplay off and on"; [ -n "${NP_AO486_RELOAD:-}" ] && repair_what="loads the core again"
label="udp${NP_SYSTEM:+ $NP_SYSTEM}${NP_AO486_NET_OFF:+ (Network Off at the start)}${NP_AO486_PLAYERS:+ ($NP_AO486_PLAYERS players)}${NP_TWO:+ (two games)}${NP_NEO_RAN:+ (host played first: core reload)}${NP_NEO_SPLIT_JOIN:+ (the join has the program in two files)}${NP_OSD:+ (OSD mode${NP_OSD_STEPS:+, stepping})}${NP_SERVER_BIN:+ (server${NP_MENU:+, room from the menu}${NP_INCORE:+, Join room in the core}${NP_DECOY:+, two rooms}${NP_AUTOJOIN:+, Join same game}${NP_DIRECT:+, direct=$NP_DIRECT}${NP_SAV:+, .sav})}${NP_GBA_RELOAD:+ ($NP_GBA_RELOAD loads the game again)}${NP_AO486_REPAIR:+ ($NP_AO486_REPAIR $repair_what)}"
ok=0
[ $hr -eq 0 ] && [ $jr -eq 0 ] && [ $tr -eq 0 ] && [ -n "$hd" ] && [ "$hd" = "$jd" ] && ok=1
# GBA wireless adapter: both linked (and through the server: with the other's name)
if [ $ok -eq 1 ] && [ "${NP_SYSTEM:-}" = gba ]; then
	for side in host join; do
		grep -q "wireless adapter linked" "$tmp/$side.log" || { echo "$side: not linked"; ok=0; }
	done
	if [ -n "${NP_SERVER_BIN:-}" ]; then
		grep -q "linked with Joinor" "$tmp/host.log" || { echo "host: name of join missing"; ok=0; }
		grep -q "linked with Par..Host" "$tmp/join.log" || { echo "join: name of host missing"; ok=0; }
	fi
fi
# ao486's network card: all linked; through the server the room is a switch
# (SPEC.md 15.6): linked with the room, never direct, the room's names
if [ $ok -eq 1 ] && [ "${NP_SYSTEM:-}" = ao486 ]; then
	sides="host join"; [ -n "$tp" ] && sides="host join third"
	for side in $sides; do
		grep -q "network linked" "$tmp/$side.log" || { echo "$side: not linked"; ok=0; }
		grep "\[harness\] ao486" "$tmp/$side.log"
		# NP_AO486_NET_OFF: Network was Off; Host/Join turns the card on (SPEC.md 15.4)
		if [ -n "${NP_AO486_NET_OFF:-}" ]; then
			grep -q "Network turned On by netplay" "$tmp/$side.log" || { echo "$side: Network not turned on"; ok=0; }
		fi
		if [ -n "${NP_SERVER_BIN:-}" ]; then
			grep -q "network linked with the room (through the server)" "$tmp/$side.log" || { echo "$side: not linked with the room"; ok=0; }
			grep -q "direct connection" "$tmp/$side.log" && { echo "$side: went direct in a switch room"; ok=0; }
		fi
	done
	if [ -n "${NP_SERVER_BIN:-}" ]; then
		grep -q "in the room: .*Joinor" "$tmp/host.log" || { echo "host: name of join missing"; ok=0; }
		grep -q "in the room: Par..Host" "$tmp/join.log" || { echo "join: name of host missing"; ok=0; }
		if [ -n "$tp" ]; then
			grep -q "3 in the room: Par..Host, Joinor, Third" "$tmp/host.log" || { echo "host: the third player not in the room's names"; ok=0; }
		fi
	fi
fi
# through a server: the path the session took, and the names
if [ $ok -eq 1 ] && [ -n "${NP_SERVER_BIN:-}" ] && [ "${NP_SYSTEM:-}" != gba ] && [ "${NP_SYSTEM:-}" != ao486 ]; then
	for side in host join; do
		if [ "${NP_DIRECT:-yes}" = no ]; then
			grep -q "playing with .*through the server" "$tmp/$side.log" || { echo "$side: not through the server"; ok=0; }
			grep -q "direct connection" "$tmp/$side.log" && { echo "$side: went direct with direct=no"; ok=0; }
		else
			grep -q "playing with .*direct" "$tmp/$side.log" || { echo "$side: no direct connection"; ok=0; }
		fi
	done
	grep -q "playing with Joinor" "$tmp/host.log" || { echo "host: name of join missing"; ok=0; }
	grep -q "playing with Par..Host" "$tmp/join.log" || { echo "join: name of host missing"; ok=0; }
	if [ -z "${NP_AUTOJOIN:-}" ]; then
		# Game Boy 2P room names keep the extension (it picks GBC or DMG mode)
		if [ "${NP_SYSTEM:-}" = gb2p ]; then g1=game.$ext g2=game2.$ext; else g1=game g2=game2; fi
		if [ "${NP_SYSTEM:-}" = arcade ]; then
			grep -q "room file: Par..Host - Bubble Bobble (Japan, Ver 0.1).mra" "$tmp/join.log" || { echo "join: room file name"; ok=0; }
			grep -q "room file" "$tmp/host.log" && { echo "host: listed its own room"; ok=0; }
		elif [ -n "${NP_TWO:-}" ]; then
			grep -qE "room file: Par..Host - $g1 \+ $g2/game2?\.$ext" "$tmp/join.log" || { echo "join: room file name"; ok=0; }
		else
			grep -q "room file: Par..Host - $g1/game.$ext" "$tmp/join.log" || { echo "join: room file name"; ok=0; }
		fi
	fi
fi
# NP_OSD_STEPS: stepping past the other choice must not have started a session
if [ $ok -eq 1 ] && [ -n "${NP_OSD_STEPS:-}" ]; then
	grep -q "connecting to host\|joining\|peer=" "$tmp/host.log" && { echo "host: a join session started while stepping through the OSD"; ok=0; }
	grep -q "waiting for player 2" "$tmp/join.log" && { echo "join: a host session started while stepping through the OSD"; ok=0; }
fi
# NP_EXPECT=text: the session must not start, and the host must say why
if [ -n "${NP_EXPECT:-}" ]; then
	label="$label (refused: $NP_EXPECT)"
	ok=1
	grep -q "playing" "$tmp/host.log" "$tmp/join.log" && { echo "a session started"; ok=0; }
	grep -q "$NP_EXPECT" "$tmp/host.log" || { echo "host: no \"$NP_EXPECT\""; ok=0; }
fi
if [ $ok -eq 1 ]; then
	echo "PASS $label"
	rm -rf "$tmp"
	exit 0
fi
echo "FAIL $label (logs in $tmp)"
tail -n 20 "$tmp/host.log" "$tmp/join.log" ${tp:+"$tmp/third.log"} ${NP_SERVER_BIN:+"$tmp/server.log"}
exit 1
