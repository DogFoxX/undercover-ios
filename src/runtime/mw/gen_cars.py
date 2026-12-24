#!/usr/bin/env python3
"""Makes cars.inc, the cars' values, from the CarDataDump folder of UndercoverMWPhysics (README.md).

  python src/runtime/mw/gen_cars.py <CarDataDump>
"""
import glob, os, sys, tomllib

# (section, key, how many, what is taken for one that isn't there), as LoadCarTuningFromFile does it
KEYS = [("brakes", "BRAKE_LOCK", 2, 0), ("brakes", "BRAKES", 2, 0), ("brakes", "EBRAKE", 1, 0),
        ("chassis", "AERO_CG", 1, 50), ("chassis", "AERO_COEFFICIENT", 1, 0), ("chassis", "DRAG_COEFFICIENT", 1, 0),
        ("chassis", "FRONT_WEIGHT_BIAS", 1, 50), ("chassis", "RENDER_MOTION", 1, 1), ("chassis", "RIDE_HEIGHT", 2, 10),
        ("chassis", "ROLL_CENTER", 1, 0), ("chassis", "SHOCK_BLOWOUT", 1, 0), ("chassis", "SHOCK_DIGRESSION", 2, 0),
        ("chassis", "SHOCK_EXT_STIFFNESS", 2, 0), ("chassis", "SHOCK_STIFFNESS", 2, 0), ("chassis", "SHOCK_VALVING", 2, 0),
        ("chassis", "SPRING_PROGRESSION", 2, 0), ("chassis", "SPRING_STIFFNESS", 2, 0), ("chassis", "SWAYBAR_STIFFNESS", 2, 0),
        ("chassis", "TRAVEL", 2, 5), ("tires", "DYNAMIC_GRIP", 2, 1), ("tires", "GRIP_SCALE", 2, 1), ("tires", "STATIC_GRIP", 2, 2),
        ("tires", "STEERING", 1, 1), ("tires", "YAW_SPEED", 1, 1), ("transmission", "DIFFERENTIAL", 3, 1),
        ("transmission", "GEAR_EFFICIENCY", 9, 1), ("transmission", "TORQUE_CONVERTER", 1, .5), ("transmission", "TORQUE_SPLIT", 1, .5),
        ("transmission", "CLUTCH_SLIP", 1, .5), ("transmission", "OPTIMAL_SHIFT", 1, .5), ("transmission", "SHIFT_SPEED", 1, .5),
        ("transmission", "FINAL_GEAR", 1, .5), ("engine", "SPEED_LIMITER", 2, 0), ("engine", "FLYWHEEL_MASS", 1, 0),
        ("engine", "MAX_RPM", 1, 0), ("engine", "RED_LINE", 1, 0), ("engine", "IDLE", 1, 0), ("induction", "LOW_BOOST", 1, 0),
        ("induction", "SPOOL_TIME_DOWN", 1, 0), ("induction", "VACUUM", 1, 0), ("induction", "SPOOL", 1, 0),
        ("induction", "SPOOL_TIME_UP", 1, 0), ("induction", "PSI", 1, 0), ("induction", "HIGH_BOOST", 1, 0),
        ("pvehicle", "TENSOR_SCALE", 3, (1, 3.5, 1))]
LISTS = [("tires", "YAW_CONTROL"), ("transmission", "GEAR_RATIO"), ("engine", "TORQUE"), ("engine", "ENGINE_BRAKING")]


def num(v):
    s = repr(float(f"{v:.9g}"))
    return (s[:-2] if s.endswith(".0") else s) + ("" if "." in s or "e" in s else ".")


def main():
    out = ["// Made by gen_cars.py from UndercoverMWPhysics' CarDataDump. Mozilla Public License 2.0 (LICENSE).",
           "// " + ", ".join(k for _, k, _, _ in KEYS), "// then lists: " + ", ".join(k for _, k in LISTS)]
    for path in sorted(glob.glob(os.path.join(sys.argv[1], "*.conf"))):
        with open(path, "rb") as f:
            conf = tomllib.load(f)
        values = []
        for section, key, n, default in KEYS:
            got = conf.get(section, {}).get(key, [])
            got = got if isinstance(got, list) else [got]
            for i in range(n):
                values.append(got[i] if i < len(got) else default[i] if isinstance(default, tuple) else default)
        lists = []
        for section, key in LISTS:
            lists.append("{" + ", ".join(num(v) for v in conf.get(section, {}).get(key, [])) + "}")
        out.append('{"%s", {%s}, {%s}},' % (os.path.basename(path)[:-5], ", ".join(num(v) for v in values), ", ".join(lists)))
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "cars.inc"), "w", newline="\n") as f:
        f.write("\n".join(out) + "\n")
    print(len(out) - 3, "cars,", sum(k[2] for k in KEYS), "values each")


main()
