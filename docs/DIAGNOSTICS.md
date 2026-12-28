# How the car is asked

500 kbit/s CAN, 11-bit ids, ISO-TP; the answer id is the request id + 8. `dg_engine.c` (`DG_MODULES`) has the modules, and how sure
each id is. "Silent" on a car only means that nobody answered at that id.

- **Fault codes**: UDS `19 02 0D` (engine, transmission) or `19 02 0C` (others). A module that refuses is asked in KWP2000:
  `18 00 FF 00`, answer `58 n (high low status)...`. The engine is also asked by OBD-II `03`, `07`, `0A`. No session change.
- **Active now**: UDS status bit 0; KWP status from 0x80 for the powertrain, from 0xE0 for the chassis.
- **Clearing**: `14 FF FF FF`, KWP `14 FF 00`, engine also OBD-II `04`; then everything is read again.
- **Live values**: OBD-II `01`, and Hyundai `21 xx` / `22 xx xx` with the OBDb definitions (`tools/make_tables.py`).
- **Versions**: `22 F1 00`, `1A 80`; engine `09 02`, `09 04`, `09 06`.

All decoders are checked against answers recorded on a 2018 G80 (OBDb). Codes without a public text are shown as such.

Not public anywhere we found: requests for actuator tests and service routines. Do not guess them.
