# Bluetooth

The launcher has the car's Bluetooth module, not this app. It pauses the phone, finds, pairs and connects the dongle, and gives the phone back when
Diagnostics leaves the screen, a call comes in, nobody does anything for a while, or anything crashes.

- What the launcher does and the lines it speaks: `specs/30_launcher.md` section 13 in g80-platform (launcher 1.21.1).
- The module, its commands and the phone app: `docs/62_bluetooth_module.md` there.

Here: `dg_bt.c` runs in the engine process and sends `bt` lines through the screen process (`diag.c`), which has the line to the launcher. A connected
dongle is a unix socket.

On an older launcher the app says that it needs a newer version of Apps. The demo car and a USB dongle work without Bluetooth.

**The search goes on** in rounds of 12 s until the person picks one or leaves, 10 minutes at most. The module pairs only with what its last search has found, so when
the picked dongle is not in the running round, the app looks until it is there again. A dongle talks to one device at a time and does not answer a search while a
phone app (Torque ...) holds it.

**First tries on a car, 2026-12-28: nothing found.** The launcher asked the module for 30 devices, and the module's firmware refuses more than 20: no search ever
began, whatever the dongle or a phone did. It also did not know the module's error lines, so it saw silence. Both are fixed in launcher 1.19.1 (docs/62 in g80-platform);
the next evening the search found the dongle on the car.

**Second tries on a car, 2026-12-29: found, not paired.** Four times `AT&PAIRQ` got its `OK` and then nothing came. A phone was connected to the car each time, and then the module rejects every other
device and does not say so (g80-platform docs/62 §1a: the module's own code, and the car's logs say that the phone was connected). Since 0.1.3 with launcher 1.21.1 the app asks for the phone's Bluetooth to be
turned off, looks every 6 s, and goes on by itself.

**Third try on a car, 2026-12-30: works.** No phone was connected; the dongle was found, paired (the launcher answered the PIN by itself) and connected, 28 s after the app had started. The next start met the car calling
its two known phones in turn: 55 s of 1004 until the person gave up; the start after it connected in 4 s.

## What can stand in the way

| Where | What happens | What the app does |
|---|---|---|
| The car has just started | its phone app is not there yet, then the module connects the known phones and refuses a search (1004) | waits up to 90 s, then searches; goes on asking while refused |
| A phone holds the dongle (Torque and the like) | a dongle with a connection answers no search, and it keeps the connection with the ignition off: the OBD socket has power all the time | "Turn off Bluetooth on your phone", then "Unplug the dongle. Wait 5 seconds. Plug it in again." |
| The dongle has no light | no power | "Is the dongle's light on? If not, turn the ignition on." |
| It has not told its name | the module calls it `Unknown` | "No name (last digits of its address)", marked "Maybe" and on top |
| The dongle does not answer the pairing (tried twice) | out of reach, or a phone holds it; not a matter of the PIN | "The dongle does not answer. Turn off Bluetooth on every phone that uses it. ..." |
| A phone is connected to the car | the search works, but the module pairs and connects no second device (1011) | "Turn off Bluetooth on the phone that is connected to the car. This goes on by itself." for 3 minutes. The phone app runs meanwhile, so that it sees the phone go |
| The car connects something by itself | 1004, for some seconds after a phone has gone or a pairing | "The car is connecting to a phone. Please wait." |
| The dongle is Bluetooth LE only | the car's module cannot see it | nothing can be done: see the README |

**Without a search:** a dongle that the car has paired already, by this app or in the car's own Bluetooth settings, is in the list at once and connects without being found.
The module cannot pair with an address it has not found, so there is no typing one in.

**Logs:** `session_NNN.txt`, the last 20 tries, each line written through to the card at once until the dongle is connected (then every 2 s). They have every line to and from the
module with its time (`bt pair: ...` says why a pairing was not tried or how it ended), without names, numbers, PINs and the second half of addresses, and the name of a found device only when it is a likely dongle.
The demo car has its own file, `last_demo.txt`.

Tests: `tests/test_bt.py` runs the engine against the launcher's real helper (`tests/bridge.py`) and a stand-in module
(`emulator/bt_sim.py` in g80-platform); `tests/emulator_e2e.sh` runs the whole app from its tile, then kills it and cuts the unit's power in the middle of a search.
