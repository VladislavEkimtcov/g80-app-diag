# Diagnostics for G80 Apps

A dealer-style scan tool on the car's own screen (2017-2020 Genesis G80), for the jog dial. It talks to the car through a Bluetooth
OBD dongle in the socket under the dash, over the head unit's own Bluetooth.

![Start](docs/00_home.png)

| | |
|---|---|
| ![Pairing](docs/31_found.png) | ![Scan](docs/05_scan.png) |
| ![Live data](docs/11_page.png) | ![Tires](docs/13_tires.png) |

- **Health scan**: fault codes of 17 modules, not only the engine; what each code means, and whether it is there now.
- **Clear codes**: all or one module. Only in Park, ignition on, engine off, asked twice; a report is saved first.
- **Live data**: 11 pages, with a graph for each value. **Tires**: pressure and temperature of each wheel.
- **Emissions**: is the car ready for a test? Self-tests, lamp, the values when the first code was stored.
- **Vehicle**: VIN and module versions. **Reports**: every scan is a text file in `Documents/diag` on the card.
- **Demo car**: all of it without a dongle.

## What you need

A dongle with an ELM327-compatible chip and **classic Bluetooth** (serial port, SPP), the kind sold "for Android". One with only
Bluetooth LE ("for iPhone") does not work: the car's module speaks classic Bluetooth only.

## Install

The [G80 Apps installer](https://github.com/VladislavEkimtcov/g80-installer) puts it on your SD card or USB stick. It needs Apps 1.21.1 or newer.

**The first time, turn off Bluetooth on every phone the car knows**, plug the dongle in, switch the ignition on, and pick the dongle in the app. The car's module pairs nothing new while a
phone is connected ([docs/BLUETOOTH.md](docs/BLUETOOTH.md)). While Diagnostics uses the dongle, the phone's calls and music by Bluetooth pause; they come back when you leave the app.

## Tested

**On one car** (2017 G80, December 2026, version 0.1.3) with one dongle that calls itself "ELM327 v1.5": pairing, health scan, live engine values, emissions check and VIN worked. What
to expect there:

- Airbag codes cannot be read: the airbag computer wants a kind of session that this app never opens. "Codes cannot be read" does not mean "no codes".
- Pages made from a 2018 car's answers (oil temperature, knock, misfires, injection time, turbo) say "Not here": that engine computer refuses them.
- Tire pressures come only after some driving.

Not tried on a car: clearing codes, and what 0.1.4 changed (the wait for the ignition in the car check, the codes of the two body computers).

## What it does not do

No actuator tests, service routines (parking brake pad mode, steering angle calibration, tire sensor registration), coding,
key learning or module programming. The requests for these are not public, and a wrong guess can hurt the car. The app has one gate
(`dg_allowed` in `dg_proto.c`) that refuses every service except reading and clearing codes, and a test that tries all others.

Reports and the logs `session_*.txt` contain your VIN. Look at them before you share them.

Build: `./test.sh && ./package.sh` (see [AGENTS.md](AGENTS.md)). Code: MIT. Vehicle data: OBDb, CC BY-SA 4.0; code texts: MIT
([data/NOTICE.txt](data/NOTICE.txt)). Not made or approved by Hyundai, Genesis or Mobis.
