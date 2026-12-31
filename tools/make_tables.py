#!/usr/bin/env python3
"""Make dg_signals.h (decoders), dg_sim_data.h (the demo car's answers) and data/dtc.txt from vendor/ and tests/captures/.

    python3 tools/make_tables.py            write the files
    python3 tools/make_tables.py --check    fail if they are not up to date (test.sh)

Manufacturer signals: only those that tests/captures shows answered on a real 2018 G80 (DH). Nothing here is guessed.
"""
import json
import sys
from pathlib import Path

D = Path(__file__).resolve().parent.parent
PAGES = ["Engine", "Fuel and air", "Knock and misfire", "Turbo (3.3T)", "Transmission", "Battery", "Wheels and brakes",
         "All-wheel drive", "Tires", "Doors and belts", "Instrument cluster"]
UNIT = {"celsius": "C", "kilometersPerHour": "KMH", "bars": "BAR", "percent": "PCT", "volts": "V", "rpm": "RPM", "degrees": "DEG",
        "milliseconds": "MS", "newtonMeters": "NM", "kilopascal": "KPA", "kilometers": "KM", "miles": "MI", "liters": "L", "scalar": "NUM",
        "noyes": "YESNO", "offon": "ONOFF", "psi": "PSI"}
# page, id in the OBDb set, name on the screen
PICK = [
    (0, "G80_EOT", "Engine oil temperature"), (0, "G80_IAT", "Intake air temperature"), (0, "G80_CLT_FAN_PWM", "Cooling fan"),
    (0, "G80_AC_P", "A/C pressure"), (0, "G80_INT_CAM_POS", "Intake cam position"), (0, "G80_EXH_CAM_POS", "Exhaust cam position"),
    *[(1, f"G80_INJ_DUR_{i}", f"Injection time, cyl {i}") for i in range(1, 7)],
    *[(2, f"G80_KNOCK_RETARD_{i}", f"Knock retard, cyl {i}") for i in range(1, 5)],
    *[(2, f"G80_EMIS_MIS_TOT_{i}", f"Misfires, cyl {i}") for i in range(1, 5)],
    *[(2, f"G80_CATDMG_MIS_TOT_{i}", f"Heavy misfires, cyl {i}") for i in range(1, 5)],
    (3, "G80_TURBO_BOOST", "Boost pressure"), (3, "G80_WG_DUTY", "Wastegate duty"), (3, "G80_WG_POSITION", "Wastegate position"),
    (3, "G80_WG_SETPOINT", "Wastegate target"), (3, "G80_WG_VOLTAGE", "Wastegate voltage"),
    (4, "G80_ATF_T_7E1", "Fluid temperature"), (4, "G80_GEAR_7E1", "Selector"), (4, "G80_CURRENT_GEAR", "Gear now"),
    (4, "G80_COMMANDED_GEAR", "Gear commanded"), (4, "G80_TURBINE_SPEED", "Turbine speed"), (4, "G80_OUTPUT_SPEED", "Output speed"),
    (4, "G80_TORQUE_CONVERTER_SLIP", "Converter slip"),
    (5, "G80_BATTERY_V", "Battery voltage"), (5, "G80_BATTERY_SOC", "Battery charge"),
    (5, "G80_BATTERY_V_AFTER_IGNITION", "Voltage after ignition"), (5, "G80_CLUSTER_VOLTAGE", "Voltage at the cluster"),
    (6, "G80_FL_VSS", "Front left wheel"), (6, "G80_FR_VSS", "Front right wheel"), (6, "G80_RL_VSS", "Rear left wheel"),
    (6, "G80_RR_VSS", "Rear right wheel"), (6, "G80_BRAKE_P", "Brake pressure"), (6, "G80_STEER_ANGLE", "Steering angle (ESC)"),
    (6, "G80_STEER_ANGLE_V3", "Steering angle (MDPS)"),
    (7, "G80_AWD_CLU_TQ", "Clutch torque"), (7, "G80_AWD_AXLE_SPD_DIFF", "Axle speed difference"),
    (8, "G80_FL_TP", "Front left pressure"), (8, "G80_FR_TP", "Front right pressure"), (8, "G80_RL_TP", "Rear left pressure"),
    (8, "G80_RR_TP", "Rear right pressure"), (8, "G80_FL_TT", "Front left temperature"), (8, "G80_FR_TT", "Front right temperature"),
    (8, "G80_RL_TT", "Rear left temperature"), (8, "G80_RR_TT", "Rear right temperature"),
    (9, "G80_DOOR_FL", "Front left door open"), (9, "G80_DOOR_FR", "Front right door open"), (9, "G80_DOOR_RL", "Rear left door open"),
    (9, "G80_DOOR_RR", "Rear right door open"), (9, "G80_TRUNK", "Trunk open"), (9, "G80_BELT_DRIVER", "Driver belt fastened"),
    (9, "G80_BELT_PASSENGER", "Passenger belt fastened"), (9, "G80_HANDBRAKE", "Parking brake on"),
    (10, "G80_ODO_MI", "Odometer, miles"), (10, "G80_ODO_KM", "Odometer, km"), (10, "G80_FLI_VOL", "Fuel in the tank"),
]
# what the car sends for "no value" is outside of these (2017 car, 2026-12-30, ignition off: fuel FF, and 0 km beside the miles)
LIMIT = {"G80_FLI_VOL": (0, 127), "G80_ODO_KM": (1, 16777215)}
# SAE J1979 mode 01: page, pid, name, bytes offset (bits), bits, signed, mul, div, add, unit
STD = [
    (0, "0C", "Engine speed", 0, 16, 0, 1, 4, 0, "RPM"), (0, "0D", "Vehicle speed", 0, 8, 0, 1, 1, 0, "KMH"),
    (0, "05", "Coolant temperature", 0, 8, 0, 1, 1, -40, "C"), (0, "04", "Engine load", 0, 8, 0, 100, 255, 0, "PCT"),
    (0, "11", "Throttle", 0, 8, 0, 100, 255, 0, "PCT"), (0, "0E", "Ignition timing", 0, 8, 0, 1, 2, -64, "DEG"),
    (1, "06", "Short fuel trim, bank 1", 0, 8, 0, 100, 128, -100, "PCT"), (1, "07", "Long fuel trim, bank 1", 0, 8, 0, 100, 128, -100, "PCT"),
    (1, "08", "Short fuel trim, bank 2", 0, 8, 0, 100, 128, -100, "PCT"), (1, "09", "Long fuel trim, bank 2", 0, 8, 0, 100, 128, -100, "PCT"),
    (1, "10", "Air flow", 0, 16, 0, 1, 100, 0, "GS"), (1, "0B", "Manifold pressure", 0, 8, 0, 1, 1, 0, "KPA"),
    (1, "23", "Fuel rail pressure", 0, 16, 0, 10, 1, 0, "KPA"), (1, "44", "Commanded lambda", 0, 16, 0, 2, 65536, 0, "NUM2"),
    (1, "2F", "Fuel level", 0, 8, 0, 100, 255, 0, "PCT"), (1, "33", "Air pressure outside", 0, 8, 0, 1, 1, 0, "KPA"),
    (5, "42", "Engine computer voltage", 0, 16, 0, 1, 1000, 0, "V"),
]


def g(x):
    return repr(float(x))


def signals():
    J = json.loads((D / "vendor/obdb_g80_v3.json").read_text())
    cap = json.loads((D / "tests/captures/g80_2018.json").read_text())["commands"]
    by = {}
    for c in J["commands"]:
        sid, pid = list(c["cmd"].items())[0]
        for s in c["signals"]:
            by.setdefault(s["id"], []).append((c["hdr"], sid + pid, s["fmt"]))
    seen = {(k.split(".")[0], k.split(".")[-1]) for k in cap}
    rows = []
    for page, pid, name, bix, ln, sg, mul, div, add, unit in STD:
        lo, hi = (0, 0)
        rows.append((page, "7E0", "01" + pid, "", name, bix, ln, sg, 0, mul, div, add, unit, lo, hi))
    for page, sid, name in PICK:
        c = [x for x in by[sid] if (x[0], x[1]) in seen]
        if len(c) != 1:
            raise SystemExit(f"make_tables: {sid}: {len(c)} captured definitions")
        hdr, req, f = c[0]
        u = "GEARSEL" if "map" in f else UNIT[f["unit"]]
        rows.append((page, hdr, req, sid, name, f.get("bix", 0), f["len"], int(f.get("sign", False)), int(f.get("blsb", False)),
                     f.get("mul", 1), f.get("div", 1), f.get("add", 0), u, *LIMIT.get(sid, (f.get("min", min(0, f.get("add", 0))), f.get("max", 0)))))
    rows.sort(key=lambda r: r[0])   # stable: the order above inside a page
    o = ["/* Made by tools/make_tables.py; do not edit. The manufacturer signals (those with an id) come from OBDb/Genesis-G80,",
         " * https://github.com/OBDb/Genesis-G80, licensed CC BY-SA 4.0; this table is under the same licence. Names shortened. */",
         "#ifndef DG_SIGNALS_H", "#define DG_SIGNALS_H", '#include "dg_proto.h"', f"#define DG_PAGES {len(PAGES)}",
         "static const char *const DG_PAGE_NAME[DG_PAGES] = {", *[f'    "{p}",' for p in PAGES], "};",
         "/* page, module, request, id, name, first bit, bits, signed, low byte first, mul, div, add, unit, min, max */",
         "static const dg_signal DG_SIGNALS[] = {"]
    for r in rows:
        o.append(f'    {{{r[0]}, 0x{r[1]}, "{r[2]}", "{r[3]}", "{r[4]}", {r[5]}, {r[6]}, {r[7]}, {r[8]}, {g(r[9])}, {g(r[10])}, {g(r[11])}, DG_U_{r[12]}, {g(r[13])}, {g(r[14])}}},')
    o += ["};", "#define DG_NSIG ((int)(sizeof DG_SIGNALS / sizeof DG_SIGNALS[0]))", "#endif", ""]
    return "\n".join(o)


def sim():
    cap = json.loads((D / "tests/captures/g80_2018.json").read_text())["commands"]
    want = {"7D6.7DE.2106": -1, "7C6.7CE.22B002": 0}
    o = ["/* Made by tools/make_tables.py; do not edit. Answers of a real 2018 G80 (OBDb/Genesis-G80 test cases, CC BY-SA 4.0) for the",
         " * demo car. The odometer is replaced. */", "#ifndef DG_SIM_DATA_H", "#define DG_SIM_DATA_H",
         "static const struct { int hdr; const char *req, *frames; } DG_SIM[] = {"]
    for k, cases in sorted(cap.items()):
        p = k.split(".")
        if p[-1].startswith("01"):
            continue
        c = cases[want.get(k, len(cases) // 2)]
        if p[-1] == "2106":
            c = max(cases, key=lambda x: min(v for n, v in x["v"].items() if n.endswith("_TP")))
        fr = list(c["r"])
        if p[-1] == "22B002":   # odometer bytes: 48..95 after 62 B0 02 -> made up (12,345 km / 7,671 mi)
            data = bytearray(bytes.fromhex(fr[0][3 + 4:] + "".join(x[3 + 2:] for x in fr[1:])))
            data[3 + 6:3 + 12] = (12345).to_bytes(3, "big") + (7671).to_bytes(3, "big")
            h = data.hex().upper()
            fr = [fr[0][:7] + h[:12]] + [x[:5] + h[12 + 14 * i:26 + 14 * i] for i, x in enumerate(fr[1:])]
        o.append(f'    {{0x{p[0]}, "{p[-1]}", "{" ".join(fr)}"}},')
    o += ["};", "#endif", ""]
    return "\n".join(o)


def main():
    files = {"dg_signals.h": signals(), "dg_sim_data.h": sim()}
    bad = 0
    for n, t in files.items():
        p = D / n
        if "--check" in sys.argv:
            if not p.exists() or p.read_text() != t:
                print(f"make_tables: {n} is out of date", file=sys.stderr)
                bad = 1
        else:
            p.write_text(t)
            print(n, len(t.splitlines()), "lines")
    return bad


if __name__ == "__main__":
    sys.exit(main())
