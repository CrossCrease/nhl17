"""Verify NHL 17 1.00 F8 projection samples against the recorded VRSQRTPS input."""
from collections import defaultdict
import math
import struct

from native_sync import as_float, round32

SITES = (0x80566d98, 0x805a544b, 0x805bec0e)
TICKS = (35940, 35910)


def reconstruct(values, control):
    """Match CVTDQ2PS, MULPS, ADDPS, SUBPS, MULPS and two HADDPS steps."""
    mxcsr = control >> 16
    if mxcsr & 0x6000:
        return None

    def f32(value):
        if not math.isfinite(value):
            raise ValueError("Non-finite component")
        value = as_float(round32(value))
        if mxcsr & 0x8000 and abs(value) < 2**-126:
            return math.copysign(0., value)
        return value

    def operand(bits):
        value = as_float(bits)
        if mxcsr & 0x40 and abs(value) < 2**-126:
            return math.copysign(0., value)
        return value

    scale = f32(values[0])
    squares = []
    for axis in range(3):
        target, origin, motion = map(operand, values[axis+1::3])
        projected = f32(origin + f32(scale * motion))
        delta = f32(target - projected)
        squares.append(f32(delta * delta))
    return round32(f32(f32(squares[0] + squares[1]) + squares[2]))


def read_projections(doc, windows, label):
    chunks = doc.get("projections", [])
    if len(chunks) > 1640:
        raise ValueError("Oversized projection capture")
    groups = defaultdict(dict)
    sizes = {}
    for chunk in chunks:
        attempt, count, data = chunk.split()
        attempt, count = int(attempt), int(count)
        if (attempt not in (1, 2) or not 1 <= count <= 8192 or
                sizes.setdefault(attempt, count) != count or len(data) > 960 or len(data) % 96):
            raise ValueError("Invalid projection chunk")
        for ordinal, slot, scale, *xyz in struct.iter_unpack(">IIi9I", bytes.fromhex(data)):
            if slot > 7 or ordinal in groups[attempt] or not ordinal:
                raise ValueError("Invalid projection sample")
            groups[attempt][ordinal] = (slot, (scale, *xyz))
    result = {}
    for attempt, (evicted, _, calls) in windows.items():
        samples = groups[attempt]
        if len(samples) != sizes.get(attempt):
            print(label, "missing or incomplete projections for attempt", attempt)
            continue
        by_site = defaultdict(list)
        for ordinal, call in enumerate(calls, evicted+1):
            site, control, tick = call[:3]
            if site not in SITES or tick not in TICKS:
                continue
            by_site[tick, site].append((ordinal, control, call[3:7]))
        for (tick, site), rows in by_site.items():
            verified = []
            for ordinal, control, inputs in rows:
                if ordinal not in samples:
                    continue
                slot, values = samples[ordinal]
                if (slot == 7) != (site != SITES[0]):
                    continue
                try:
                    distance = reconstruct(values, control)
                except (ValueError, OverflowError):
                    continue
                if inputs == (distance,)*4:
                    verified.append((slot, values, distance))
            print(label, "projection attempt", attempt, "tick", tick, hex(site & 0x7fffffff),
                  "verified", len(verified), "of", len(rows))
            if len(verified) == len(rows):
                result[attempt, tick, site] = verified
    return result


def compare_projections(a, b, left, right):
    x = read_projections(a, left, "A")
    y = read_projections(b, right, "B")
    if not x.keys() & y.keys():
        print("No paired verified projections.")
    for key in sorted(x.keys() | y.keys(), key=lambda k: (k[0], -k[1], k[2])):
        first, second = x.get(key, []), y.get(key, [])
        print("Projection attempt, tick, site", *key[:2], hex(key[2] & 0x7fffffff))
        if [r[0] for r in first] != [r[0] for r in second]:
            print("Missing group or different slot order. Skipping attribution.")
            continue
        changed = defaultdict(list)
        for ordinal, ((slot, p, u), (_, q, v)) in enumerate(zip(first, second), 1):
            if p != q:
                changed[slot].append((ordinal, p, q, u, v))
        if not changed:
            print("All", len(first), "projection inputs agree.")
        for slot, rows in sorted(changed.items()):
            ordinal, p, q, u, v = rows[0]
            print("Slot", slot, "changed", len(rows), "first site visit", ordinal,
                  "squared distance", as_float(u), as_float(v))
            if p[0] != q[0]:
                print("Multiplier", p[0], q[0])
            for i, (m, n) in enumerate(zip(p[1:], q[1:])):
                if m != n:
                    print(("Target", "Origin", "Motion")[i//3], "XYZ"[i%3],
                          as_float(m), as_float(n), f"{m:08x}/{n:08x}")
