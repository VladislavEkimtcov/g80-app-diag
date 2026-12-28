# Bluetooth

The launcher has the car's Bluetooth module, not this app. It pauses the phone, finds, pairs and connects the dongle, and gives the phone back when
Diagnostics leaves the screen, a call comes in, nobody does anything for a while, or anything crashes.

- What the launcher does and the lines it speaks: `specs/30_launcher.md` section 13 in g80-platform (launcher 1.15.0).
- The module, its commands and the phone app: `docs/62_bluetooth_module.md` there.

Here: `dg_bt.c` runs in the engine process and sends `bt` lines through the screen process (`diag.c`), which has the line to the launcher. A connected
dongle is a unix socket. The launcher's `bt log` lines go into `last_session.txt`; they have no names, numbers or PINs.

On an older launcher the app says that it needs a newer version of Apps. The demo car and a USB dongle work without Bluetooth.

**Not yet tried on a car.** Tests: `tests/test_bt.py` runs the engine against the launcher's real helper (`tests/bridge.py`) and a stand-in module
(`emulator/bt_sim.py` in g80-platform); `tests/emulator_e2e.sh` runs the whole app from its tile.
