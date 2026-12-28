#!/bin/bash
# Emulator E2E, instance 1. Needs overlay gopro with the launcher installed and a card with the launcher's files, both left by
#   (cd ../g80-platform; G80_E2E_APPS=surround tests/emulator_e2e.sh --keep E3)
# Boots with a copy of that card plus Diagnostics, then: tests/emulator_guest.py (Bluetooth on the unit's own Linux, with its own
# phone app), and the app from its tile in the real launcher with the demo car. Pictures and logs: build/e2e/.
# Stops the emulator at the end (--keep: does not).
set -u
D=$(cd "$(dirname "$0")/.." && pwd); P="${G80_PLATFORM:-$D/../g80-platform}"; export G80_PLATFORM="$P" G80_INSTANCE=1
KEEP="${1:-}"
emu="$P/emulator/g80emu"; W=http://127.0.0.1:8080; EV="$D/build/e2e"; mkdir -p "$EV"; CARD="$EV/card.img"; I="$CARD@@1M"; export MTOOLS_SKIP_CHECK=1
BAD=0; ok() { echo "  PASS $*"; }; bad() { echo "  FAIL $*"; BAD=$((BAD + 1)); }
pgrep -f qemu-system-i386 >/dev/null && { echo "an emulator is running already (only one at a time)" >&2; exit 2; }
curl -s -o /dev/null -m 2 "$W/" && { echo "port 8080 is taken" >&2; exit 2; }
gx() { "$emu" exec "$1" "${2:-30}" 2>/dev/null | tr -d '\r'; }
until_guest() { local end=$((SECONDS + $1)); while [ $SECONDS -lt $end ]; do gx "$2 && echo GOT" 12 | grep -q '^GOT' && return 0; sleep 0.5; done; return 1; }
key() { curl -s -XPOST "$W/api/key" -d "{\"id\":\"$1\",\"action\":\"tap\"}" >/dev/null; sleep "${2:-1}"; }
jog() { curl -s -XPOST "$W/api/jog" -d "{\"dial\":\"ccp\",\"steps\":$1}" >/dev/null; sleep "${2:-1.5}"; }
tap() { curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"down\"}" >/dev/null; sleep 0.12; curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"up\"}" >/dev/null; }
shot() { sleep 0.5; "$emu" shot "$EV/$1.png" >/dev/null 2>&1; }
lines() { gx "wc -l < $1" | tr -dc 0-9; }
L=/log_data/log/log.log; LL=/usr_data/g80/log/launcher.log; WEB=
"$D/build.sh" target >/dev/null && "$D/build.sh" guest >/dev/null || exit 1
cp "$P/build/e2e/kept_card.img" "$CARD" || exit 1
mmd -D s -i "$I" ::/g80apps/diag ::/diagtest 2>/dev/null
mcopy -s -o -i "$I" "$D"/build/diag/* ::/g80apps/diag/ && mcopy -o -i "$I" "$D"/build/guest/*.py "$D"/build/guest/t_elm "$D"/build/guest/t_engine ::/diagtest/ || exit 1
STARTED=0
bye() { [ -n "$WEB" ] && kill "$WEB" 2>/dev/null; [ "$KEEP" = --keep ] || [ $STARTED = 0 ] || "$emu" stop >/dev/null 2>&1; }
trap bye EXIT
for try in 1 2 3; do
    echo "== boot, try $try"; STARTED=1; "$emu" run gopro --sd "$CARD" >/dev/null || exit 1
    "$emu" wait 600 >/dev/null 2>&1
    # the emulator has no Bluetooth UART and the phone app ends without one: the stand-in is there before the phone app starts (about 30 s)
    "$emu" push "$D/tests/fake_module.py" /tmp/fake_module.py >/dev/null
    gx "mkdir -p /tmp/fakebt; chmod 777 /tmp/fakebt; python /tmp/fake_module.py /tmp/fakebt /tmp/diagtest/t_elm unit </dev/null >/tmp/fakebt/err 2>&1 & sleep 4; ls -lL /dev/ttyPCH0; cut -d' ' -f1 /proc/uptime"
    gx "test -e /dev/ttyPCH0" || { echo "the stand-in module did not start: $(gx "cat /tmp/fakebt/err")"; exit 1; }
    "$emu" micom >/dev/null 2>&1
    until_guest 240 "pidof AppSettings >/dev/null && pidof AppBtPhone >/dev/null" && break
    "$emu" stop >/dev/null 2>&1; [ $try = 3 ] && { echo "no boot"; exit 1; }
done
echo "       up after $SECONDS s"
"$emu" web --port 8080 >"$EV/web.txt" 2>&1 & WEB=$!
until_guest 60 "grep -q 'scan:.*diag' $LL" && ok "the launcher lists diag" || bad "not listed: $(gx "tail -3 $LL")"
gx "cat /tmp/fakebt/err; ps -eo pid,user,args | grep [A]ppBtPhone; id meego; uname -r"
u0=$(gx "cut -d' ' -f1 /proc/uptime"); n0=$(lines $L)

echo "== Bluetooth on the unit"
gx "cp -r /navi/diagtest /tmp/diagtest; chmod 644 /tmp/fakebt/log; chown -R meego /tmp/diagtest; chmod 755 /tmp/diagtest/t_*; su meego -c 'python /tmp/diagtest/emulator_guest.py 45' 2>&1" 300 | tee "$EV/guest.txt"
grep -q '^RESULT 0 failed' "$EV/guest.txt" || bad "guest test"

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
gx "tail -n +$((n0 + 1)) $L | grep -aiE 'btphone|watchdog|kick|not respond|deadlock' | tail -25" >"$EV/unit_log.txt"
gx "grep -a diag $LL | tail -8"
echo "RESULT $BAD failed, $SECONDS s"; [ $BAD = 0 ]
