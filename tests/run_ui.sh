#!/bin/bash
# run_ui.sh <script> <out> [module scenario ...]: one headless run with a clean data folder, with a stand-in module (tests/bridge.py) when a
# scenario is given ("-" = a plain one). Prints what failed.
set -u
D="$(cd "$(dirname "$0")/.." && pwd)"; B="$D/build/host/diag"; T="$2"; N="$1"; shift 2
rm -rf "$T"; mkdir -p "$T/app" "$T/data" "$T/mod"; cp -R "$D/data" "$T/app/"
[ -f "$D/tests/ui/$N.json" ] && cp "$D/tests/ui/$N.json" "$T/data/diag.json"      # what it has saved before
M=; RUN=(); export G80_PLATFORM="${G80_PLATFORM:-$D/../g80-platform}"
if [ $# -gt 0 ]; then
    python3 "$G80_PLATFORM/emulator/bt_sim.py" "$T/mod" "$B/t_elm" "$@" & M=$!
    for _ in $(seq 100); do [ -f "$T/mod/uart" ] && break; sleep 0.05; done
    read -r u p < "$T/mod/uart"
    RUN=(python3 "$D/tests/bridge.py" "$T/mod")
fi
F=; [ -n "$M" ] || [ ! -f "$B/free3.dylib" ] || F="$B/free3.dylib"      # with a stand-in module, bridge.py holds number 3
DYLD_INSERT_LIBRARIES="$F" G80_DIAG_FAST=1 G80_DIAG_PACE="${G80_TEST_PACE:-12}" G80_LOG_DIR="$T/log" G80_HEADLESS="$T/run" G80_SCRIPT="$D/tests/ui/$N.txt" G80_APP_DIR="$T/app" G80_DATA_DIR="$T/data" ${RUN[@]+"${RUN[@]}"} "$B/diag" >"$T/out" 2>&1
rc=$?
if grep -q "fd3: unknown" "$T/log/app-diag.log"; then echo "ui $N: the SDK read the engine's lines"; rc=1; fi
if [ -n "$M" ]; then
    sleep 1; case "$(ps -o state= -p "$p")" in T*) echo "ui $N: the phone app was left paused"; rc=1 ;; esac
    kill $M; wait $M 2>/dev/null
fi
if [ -f "$T/data/diag.json" ] && ! python3 -c 'import json, sys; d = json.load(open(sys.argv[1]))["dongles"]; assert all(len(x["addr"]) == 12 for x in d), d; print("saved:", *[x["name"] for x in d])' "$T/data/diag.json"; then echo "ui $N: diag.json is broken"; cat "$T/data/diag.json"; rc=1; fi
echo "ui $N: exit $rc"; [ $rc = 0 ] || { tail -3 "$T/out"; tail -5 "$T/run/proto.txt"; echo "the engine, with its seconds:"; tail -n 12 "$T"/data/last_demo.txt "$T"/data/session_*.txt 2>/dev/null | cut -c1-120; uptime; }
exit $rc
