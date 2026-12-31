# How the car is asked

500 kbit/s CAN, 11-bit ids, ISO-TP; the answer id is the request id + 8. `dg_engine.c` (`DG_MODULES`) has the modules, and how sure
each id is. "Silent" on a car only means that nobody answered at that id.

- **Fault codes**: UDS `19 02 0D` (engine, transmission) or `19 02 0C` (others). A module that refuses is asked in KWP2000:
  `18 00 FF 00`, answer `58 n (high low status)...`. The engine is also asked by OBD-II `03`, `07`, `0A`. No session change.
  A module that answers `7F 19 31` (out of range) does not take the mask: it is asked again with `09` and `08`.
- **Active now**: UDS status bit 0; KWP status from 0x80 for the powertrain, from 0xE0 for the chassis.
- **Clearing**: `14 FF FF FF`, KWP `14 FF 00`, engine also OBD-II `04`; then everything is read again.
- **Live values**: OBD-II `01`, and Hyundai `21 xx` / `22 xx xx` with the OBDb definitions (`tools/make_tables.py`).
- **Versions**: `22 F1 00`, `1A 80`; engine `09 02`, `09 04`, `09 06`.

## What a 2017 car answered (2026-12-30)

- Engine: OBD-II `01`, `03`, `07`, `0A`, `09`; every `22` is refused (`7F 22 11`), also `22 E0 xx` of the 2018 car. Transmission: `22 F1 xx` refused, too.
- Airbags (7D2): `19` -> `7F` (not in this session), `18` -> `11`. No codes without a session change, which this app does not do.
- Body computers 770 and 7A0: `19 02 0C` -> `31`. The masks `09` and `08` are not yet tried there; the cluster (7C6) offers `09`.
- KWP: ABS, power steering, parking brake, tire pressure, radar, climate (7B3). UDS: lane camera, cluster, 7B7. Nobody at 7D3, 740, 7B1.
- Cluster `22 B0 02` with the ignition off: fuel `FF`, km 0 = no value.
- **0 rpm is not "ignition on, engine off".** START stops the engine and the ignition together; the engine computer answers for some seconds more, then nobody does. The car check
  waits until 0 rpm has lasted 15 s, and looks again later; a report from a car that went to sleep says so.

All decoders are checked against answers recorded on a 2018 G80 (OBDb). Codes without a public text are shown as such.

Not public anywhere we found: requests for actuator tests and service routines. Do not guess them.
