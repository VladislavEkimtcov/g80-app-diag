#!/bin/bash
# Emulator E2E, instance 1: the app from its tile in the real launcher, with a dongle found, paired and used over the launcher's Bluetooth, beside the
# unit's real phone app. g80-platform's tests/emulator_bt.sh boots the unit, puts the stand-in module there and tests the Bluetooth part itself
# (its first lines say what it needs once before); this goes on where it stops. Pictures: build/e2e/. Stops the emulator at the end.
set -u
D=$(cd "$(dirname "$0")/.." && pwd); P="${G80_PLATFORM:-$D/../g80-platform}"; export G80_PLATFORM="$P" G80_INSTANCE=1
emu="$P/emulator/g80emu"; W=http://127.0.0.1:8080; EV="$D/build/e2e"; mkdir -p "$EV"
BAD=0; ok() { echo "  PASS $*"; }; bad() { echo "  FAIL $*"; BAD=$((BAD + 1)); }
gx() { "$emu" exec "$1" "${2:-30}" 2>/dev/null | tr -d '\r'; }
until_guest() { local end=$((SECONDS + $1)); while [ $SECONDS -lt $end ]; do gx "$2 && echo GOT" 12 | grep -q '^GOT' && return 0; sleep 0.5; done; return 1; }
key() { curl -s -XPOST "$W/api/key" -d "{\"id\":\"$1\",\"action\":\"tap\"}" >/dev/null; sleep "${2:-1}"; }
jog() { curl -s -XPOST "$W/api/jog" -d "{\"dial\":\"ccp\",\"steps\":$1}" >/dev/null; sleep "${2:-1.5}"; }
tap() { curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"down\"}" >/dev/null; sleep 0.12; curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"up\"}" >/dev/null; }
shot() { sleep 0.5; "$emu" shot "$EV/$1.png" >/dev/null 2>&1; }
lines() { gx "wc -l < $1" | tr -dc 0-9; }
LL=/usr_data/g80/log/launcher.log
"$D/build.sh" target >/dev/null && "$D/build.sh" guest >/dev/null || exit 1
rm -rf "$EV/diag"; cp -R "$D/build/diag" "$EV/diag"
BT_DEVICE="$D/build/guest/t_elm" BT_APP="$EV/diag" "$P/tests/emulator_bt.sh" --keep || exit 1
trap 'kill "$(cat "$P/build/e2e/bt/web.pid")" 2>/dev/null; "$emu" stop >/dev/null 2>&1' EXIT
u0=$(gx "cut -d' ' -f1 /proc/uptime")

echo "== from its tile"
for i in 1 2 3; do key ccp_home 3; s=$(lines /usr_data/g80/log/shell.log); tap 365 240; until_guest 6 "tail -n +$((s + 1)) /usr_data/g80/log/shell.log | grep -q 'FG response sent'" && break; done
shot 1_grid
n=$(gx "grep scan: $LL | tail -1" | sed 's/.*apps (\(.*\) ).*/\1/' | tr ' ' '\n' | grep -v '^$' | grep -n -x diag | cut -d: -f1)
for i in 1 2 3; do jog -12 3; [ "${n:-1}" -gt 1 ] && jog $((n - 1)); key ccp_push 1; until_guest 8 "pidof diag >/dev/null" && break; key ccp_back 1; done
sleep 2; key ccp_push 1; shot 2_home; until_guest 5 "pidof diag >/dev/null" && ok "it runs" || bad "it does not run: $(gx "tail -5 $LL")"      # push: I'm a passenger
p0=$(gx "pidof AppBtPhone")
jog 6; key ccp_push 1; shot 3_dongle; key ccp_push 5; shot 4_found; key ccp_push 6; shot 5_connected
jog -8; key ccp_push 8; shot 6_scan; key ccp_push 2; shot 7_module
gx "ps -eo pid,user,stat,rss,args | grep -E '[g]80apps/diag|[A]ppBtPhone' | cut -c1-60"
key ccp_home 4; shot 8_away; sleep 8
p1=$(gx "pidof AppBtPhone; ps -eo stat,args | grep '[A]ppBtPhone' | cut -c1"); [ "$(echo $p1)" = "$(echo $p0) S" ] && ok "HOME: the phone app runs again, the same process" || bad "the phone app: $p0, then $p1"
gx "ls -lR /navi/Documents/diag; tail -3 /navi/Documents/diag/last_session.txt" | head -16
u1=$(gx "cut -d' ' -f1 /proc/uptime")
python3 -c "import sys; sys.exit(not float(sys.argv[2]) > float(sys.argv[1]))" "$u0" "$u1" && ok "no restart ($u0 -> $u1 s)" || bad "the unit restarted ($u0 -> $u1)"
gx "grep -a diag $LL | tail -8"
echo "RESULT $BAD failed, $SECONDS s"; [ $BAD = 0 ]
