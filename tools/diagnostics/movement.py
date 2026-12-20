"""NHL 17 CUSA04326 01.00 movement operands, in execution order."""
from collections import Counter, defaultdict
import operator
import struct
from native_sync import as_float, round32

STAGES = {
    0x1c7d81: "projection scale and vector", 0x1c7d86: "projected delta and origin",
    0x1c7fc8: "destination candidate", 0x1c8020: "alternate projection scale and vector",
    0x1c8025: "alternate projected delta and origin", 0x1c89e5: "destination subtraction",
    0x1c8b23: "destination and origin", 0x1c8b40: "correction and scale",
    0x1c8b67: "squared distance and limit", 0x4f925e: "initial X subtraction",
    0x4f9285: "initial target",
    0x1ca069: "target before subtraction", 0x1ca13d: "delta and reciprocal time",
    0x1ca141: "desired velocity", 0x1ca14a: "velocity correction",
    0x1ca246: "limited correction", 0x1ca253: "adjusted motion",
    0x1ca31c: "motion before speed clamp", 0x401a59: "heading input",
    0x401b6e: "motion store", 0x401bd6: "heading store (radians)",
    0x401bee: "speed store", 0x401d48: "motion from heading",
    0x401e41: "motion from heading", 0x40b6dd: "position store",
    0x40b720: "heading increment", 0x40b7e4: "heading from facing",
    0x40b854: "heading adjustment",
}
FIELDS = [f"{group}.{axis}" for group in ("position", "motion", "destination", "value", "operand")
          for axis in "XYZ"] + ["heading", "speed"]


def read(doc, label):
    result = defaultdict(dict)
    for name in ("destinationWrites", "headingWrites"):
        rows = doc.get(name, [])
        if len(rows) > 2048:
            raise ValueError("Too many movement events")
        for row in rows:
            *fields, site, data = row.split()
            attempt, side, total, index, ordinal, tick, countdown = map(int, fields)
            site = int(site, 16)
            key = attempt, side
            if (attempt not in (1, 2) or side not in (0, 1) or index in result[key] or
                    not max(0, total - 512) <= index < total or len(data) != 136):
                raise ValueError("Invalid movement event")
            result[key][index] = tick, countdown, site, struct.unpack(">17I", bytes.fromhex(data)), ordinal
    for key, events in result.items():
        print(label, "attempt/side", key, "movement events", len(events),
              "earlier events omitted", min(events))
    return result


def validate(rows, label, key):
    """Replay only adjacent stages with verified operands, rounding each lane to f32."""
    checks = defaultdict(list)
    previous = None
    for i in sorted(rows):
        tick, countdown, site, v, ordinal = rows[i]
        if previous is not None and i == previous + 1:
            _, _, last, u, _ = rows[previous]
            stage = (last, site)
            if stage in ((0x1c7d81, 0x1c7d86), (0x1c8020, 0x1c8025), (0x1ca13d, 0x1ca141)):
                op, x, y = "multiply", u[9:12], u[12:15]
            elif stage == (0x1ca069, 0x1ca13d):
                op, x, y = "subtract", u[9:12], u[0:3]
            elif stage == (0x1ca141, 0x1ca14a):
                op, x, y = "subtract", u[9:12], u[3:6]
            elif stage == (0x1ca246, 0x1ca253):
                op, x, y = "add", u[9:12], u[3:6]
            elif site == 0x40b6dd:
                op, x, y = "add", v[0:3], v[3:6]
            else:
                previous = i
                continue
            fn = {"add": operator.add, "multiply": operator.mul, "subtract": operator.sub}[op]
            ok = all(round32(fn(as_float(x[j]), as_float(y[j]))) == v[9+j] for j in (0, 2))
            checks[site].append(ok)
        previous = i
    for site, results in checks.items():
        print(label, "attempt/side", key, STAGES[site], "replayed X/Z", sum(results), "of", len(results))


def compare_movement(a, b):
    left, right = read(a, "A"), read(b, "B")
    for key in sorted(left.keys() & right.keys()):
        validate(left[key], "A", key)
        validate(right[key], "B", key)

        def align(rows):
            # The rolling buffers start at different pre-drop visits. Count those
            # backwards from the transition and later visits forwards from it.
            counts = Counter(row[:3] for row in rows.values())
            seen = defaultdict(int)
            for i in sorted(rows):
                tick, countdown, site, values, n = rows[i]
                base = tick, countdown, site
                seen[base] += 1
                visit = seen[base] - counts[base] if tick == 36000 else seen[base]
                yield (*base, visit), (values, n)
        x, y = dict(align(left[key])), dict(align(right[key]))
        common = [k for k in x if k in y]
        print("Attempt/side", key, "paired writes and inputs", len(common),
              "unpaired", len(x.keys() ^ y.keys()))
        shown = set()
        for k in common:
            u, n = x[k]
            v, m = y[k]
            stage = STAGES.get(k[2], "destination store")
            if stage in shown or u == v:
                continue
            shown.add(stage)
            print("First observed difference at", stage, hex(k[2]), "ticks/countdown", k[:2],
                  "math ordinals", n, m)
            for field, p, q in zip(FIELDS, u, v):
                if p != q:
                    print(f"  {field} {as_float(p):.9g} / {as_float(q):.9g} ({p:08x}/{q:08x})")
