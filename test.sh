#!/usr/bin/env bash
# test.sh: every host test, those that do not depend on each other at the same time, then the target build. Exit 0 = all pass.
# The scripts in tests/ui have a virtual clock that runs up to four times faster than the engine process (G80_DIAG_PACE): a wait for its answers needs plenty of it.
# One that is not done after G80_TEST_LIMIT seconds (240) fails and says where it stood.
#   t_proto      what may be sent, ISO-TP, fault codes, every decoder against answers of a real car
#   test_bt.py   the engine against the launcher's Bluetooth helper on a stand-in module: pairing, faults, what the person is told
#   run_ui.sh    the screens, by dial: the demo car, its car check, the pairing wizard, a silent module. Screenshots: build/host/diag/ui_*/run
set -uo pipefail
D="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export G80_PLATFORM="${G80_PLATFORM:-$D/../g80-platform}"
B="$D/build/host/diag"
exec 3<&-   # never hand an inherited fd 3 (the launcher protocol) to the app under test
cd "$D" || exit 1
"$D/build.sh" tests >/dev/null || exit 1
L="$B/logs"; rm -rf "$L"; mkdir -p "$L"
names=(); pids=()
job() { local n="$1"; shift; { SECONDS=0; python3 tests/limit.py "${G80_TEST_LIMIT:-240}" "$@"; r=$?; echo "$SECONDS s" >"$L/$n.time"; exit $r; } >"$L/$n" 2>&1 & names+=("$n"); pids+=($!); }
job proto "$B/t_proto"
job tables python3 tools/make_tables.py --check
job bluetooth python3 tests/test_bt.py "$B"
job ui_demo tests/run_ui.sh demo "$B/ui_demo"
job ui_check tests/run_ui.sh check "$B/ui_check"
job ui_pair tests/run_ui.sh pair "$B/ui_pair" pin
job ui_broken tests/run_ui.sh broken "$B/ui_broken" dead
job ui_second tests/run_ui.sh second "$B/ui_second" -
job ui_nothing tests/run_ui.sh nothing "$B/ui_nothing" boot away
job ui_phone tests/run_ui.sh phone "$B/ui_phone" other leaves=9
job ui_deaf tests/run_ui.sh deaf "$B/ui_deaf" mute
job target "$D/build.sh" target
rc=0
for i in "${!pids[@]}"; do
    if wait "${pids[$i]}"; then echo "ok    ${names[$i]} ($(cat "$L/${names[$i]}.time"))"; else echo "FAIL  ${names[$i]}"; cat "$L/${names[$i]}"; rc=1; fi
done
[ $rc = 0 ] && echo "test.sh: all passed"
exit $rc
