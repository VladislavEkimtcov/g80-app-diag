# Bluetooth

The launcher has the car's Bluetooth module, not this app. It pauses the phone, finds, pairs and connects the dongle, and gives the phone back when
Diagnostics leaves the screen, a call comes in, nobody does anything for a while, or anything crashes.

- What the launcher does and the lines it speaks: `specs/30_launcher.md` section 13 in g80-platform (launcher 1.18.1).
- The module, its commands and the phone app: `docs/62_bluetooth_module.md` there.

Here: `dg_bt.c` runs in the engine process and sends `bt` lines through the screen process (`diag.c`), which has the line to the launcher. A connected
dongle is a unix socket. The launcher's `bt log` lines go into `session_*.txt`; they have no names, numbers or PINs.

On an older launcher the app says that it needs a newer version of Apps. The demo car and a USB dongle work without Bluetooth.

**The search goes on** in rounds of 12 s until the person picks one or leaves, 10 minutes at most. The module pairs only with what its last search has found, so when
the picked dongle is not in the running round, the app looks until it is there again. A dongle talks to one device at a time and does not answer a search while a
phone app (Torque ...) holds it: the search screen says so.

**First tries on a car, 2026-12-28: no connection.** Three tries, before the dongle (an ELM327 clone, classic Bluetooth, serial port) was paired with any phone; an Android
phone paired and used it minutes later. Which step failed is not known: the only log was overwritten by the demo car. Since then every session has its own log.
Launcher 1.18.1 waits for names that come late, and tries again when the module is busy; whether one of these was the cause, the next log tells.

**Not yet connected on a car.** Tests: `tests/test_bt.py` runs the engine against the launcher's real helper (`tests/bridge.py`) and a stand-in module
(`emulator/bt_sim.py` in g80-platform); `tests/emulator_e2e.sh` runs the whole app from its tile.
