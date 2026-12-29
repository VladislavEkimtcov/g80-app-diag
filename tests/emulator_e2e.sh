#!/bin/bash
# Emulator E2E, instance 1: the app from its tile in the real launcher, with a dongle found, paired and used over the launcher's Bluetooth, beside the
# unit's real phone app. g80-platform's tests/emulator_bt.sh boots the unit, puts the stand-in module there and tests the Bluetooth part itself
# (its first lines say what it needs once before); this goes on where it stops. Pictures: build/e2e/. The last part
# kills the app and then the unit (its power is cut) in the middle of a search and looks for the logs on the card.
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
LL=/usr_data/g80/log/launcher.log; DOC=/navi/Documents/diag
from_tile() {       # and past the first question: push = I'm a passenger
    local i s n
    for i in 1 2 3; do key ccp_home 4; s=$(lines $LL); tap 365 240; until_guest 45 "tail -n +$((s + 1)) $LL | grep -q ' scan: '" && break; done
    sleep 1; shot 1_grid
    n=$(gx "grep scan: $LL | tail -1" | sed 's/.*apps (\(.*\) ).*/\1/' | tr ' ' '\n' | grep -v '^$' | grep -n -x diag | cut -d: -f1)
    jog -12 3; [ "${n:-1}" -gt 1 ] && jog $((n - 1)); key ccp_push 1; until_guest 15 "pidof diag >/dev/null"
    sleep 2; key ccp_push 1
}
search_on() {       # a search is running and has ended two rounds; NEW = its log
    local old; old=$(gx "ls $DOC/session_*.txt | tail -1"); from_tile; jog 6; key ccp_push 1; jog 1; key ccp_push 1
    until_guest 40 "f=\$(ls $DOC/session_*.txt | tail -1); [ \$f != $old ] && [ \$(grep -c BDIN:END \$f) -ge 2 ]" || { bad "no search: $(gx "tail -5 $LL")"; shot 9_no_search; }
    NEW=$(gx "ls $DOC/session_*.txt | tail -1")
}
"$D/build.sh" target >/dev/null && "$D/build.sh" guest >/dev/null || exit 1
rm -rf "$EV/diag"; cp -R "$D/build/diag" "$EV/diag"
[ -n "${E2E_STAY:-}" ] || trap 'kill "$(cat "$P/build/e2e/bt/web.pid")" 2>/dev/null; "$emu" stop >/dev/null 2>&1' EXIT     # E2E_STAY=1: leaves the unit up
BT_DEVICE="$D/build/guest/t_elm" BT_APP="$EV/diag" "$P/tests/emulator_bt.sh" --keep || exit 1
u0=$(gx "cut -d' ' -f1 /proc/uptime")

echo "== from its tile"
from_tile
shot 2_home; until_guest 5 "pidof diag >/dev/null" && ok "it runs" || bad "it does not run: $(gx "tail -5 $LL")"      # push: I'm a passenger
p0=$(gx "pidof AppBtPhone")
jog 6; key ccp_push 1; shot 3_dongle; key ccp_push 5; shot 4_found; key ccp_push 6; shot 5_connected
jog -8; key ccp_push 8; shot 6_scan; key ccp_push 2; shot 7_module
gx "ps -eo pid,user,stat,rss,args | grep -E '[g]80apps/diag|[A]ppBtPhone' | cut -c1-60"
key ccp_home 4; shot 8_away; sleep 8
p1=$(gx "pidof AppBtPhone; ps -eo stat,args | grep '[A]ppBtPhone' | cut -c1"); [ "$(echo $p1)" = "$(echo $p0) S" ] && ok "HOME: the phone app runs again, the same process" || bad "the phone app: $p0, then $p1"
gx "ls -lR /navi/Documents/diag; tail -3 /navi/Documents/diag/session_*.txt" | head -16
u1=$(gx "cut -d' ' -f1 /proc/uptime")
python3 -c "import sys; sys.exit(not float(sys.argv[2]) > float(sys.argv[1]))" "$u0" "$u1" && ok "no restart ($u0 -> $u1 s)" || bad "the unit restarted ($u0 -> $u1)"
gx "grep -a diag $LL | tail -8"

echo "== a failed try leaves its log"
gx "kill -9 \$(pidof diag)"; sleep 2       # it was only out of sight: from its start screen
search_on; gx "kill -9 \$(pidof diag)"; sleep 3
[ "$(gx "grep -c 'BDIN:END' $NEW" | tr -dc 0-9)" -ge 2 ] && ok "the app is killed: $NEW is there" || bad "after the kill: $(gx "ls -l $DOC; tail -3 $NEW")"
first=$NEW; search_on; [ "$first" != "$NEW" ] && ok "the next try has a log of its own" || bad "the same log again: $NEW"
seen=$(gx "tail -1 $NEW"); kill -9 "$(cat "${G80_EMU_DIR:-$HOME/Downloads/NaU/g80_emu}/run/qemu.pid")"       # the power goes, nothing is written any more
rm -rf "$EV/cut"; mkdir -p "$EV/cut"; MTOOLS_SKIP_CHECK=1 mcopy -s -n -i "$P/build/e2e/bt/card.img@@1M" ::/Documents/diag "$EV/cut/" 
f="$EV/cut/diag/$(basename "$NEW")"
grep -qF -- "$seen" "$f" && ok "the power is cut: the log is on the card up to its last line ($(wc -l < "$f" | tr -d ' ') lines)" || bad "after the power cut: wanted '$seen', $(ls -l "$EV/cut/diag"; tail -2 "$f")"
grep -q BDIN:END "$EV/cut/diag/$(basename "$first")" && ok "and the one before it" || bad "the first one is gone"
echo "RESULT $BAD failed, $SECONDS s"; [ $BAD = 0 ]
