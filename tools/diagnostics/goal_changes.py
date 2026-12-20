"""Compare NHL 17 1.00 slot-zero source histories from paired Windows F8 reports."""
from collections import defaultdict
import math
import struct
from typing import NamedTuple

from movement import compare_movement
from native_sync import as_float, round32


class Event(NamedTuple):
    ordinal: int
    site: int
    previous: int
    previous_site: int
    tick: int
    counter: int
    countdown: int
    sides: tuple
    direction: tuple = ()


def history(doc, windows, label):
    rows = doc.get("goalChanges", [])
    if len(rows) > 2048:
        raise ValueError("Oversized goal-area trace")
    events = defaultdict(dict)
    headers = {}
    for row in rows:
        a, total, index, skipped, n, site, prev, before, tick, counter, countdown, data = row.split()
        a, total, index, skipped = map(int, (a, total, index, skipped))
        if len(data) not in (112, 176):
            raise ValueError("Invalid movement record length")
        raw = struct.unpack(">14I", bytes.fromhex(data[:112]))
        direction = ()
        if len(data) == 176:
            words = struct.unpack(">8I", bytes.fromhex(data[112:]))
            direction = (words[:4], words[4:])
            if any(not abs(as_float(v)) <= (32 if i == 3 else 16)
                   for side in direction for i, v in enumerate(side)):
                raise ValueError("Invalid angle or speed")
        e = Event(int(n), int(site, 16), int(prev), int(before, 16), int(tick),
                  int(counter), int(countdown), (raw[:7], raw[7:]), direction)
        if (a not in (1, 2) or not 1 <= total <= 0xffffffff or
                not max(0, total-1024) <= index < total or index in events[a] or
                headers.setdefault(a, (total, skipped)) != (total, skipped) or
                e.tick not in (36000, 35970, 35940, 35910) or not 0 <= e.previous < e.ordinal or
                any(not 1 <= s[0] <= 40 or any(not abs(as_float(v)) <= 32 for v in s[1:])
                    for s in e.sides) or raw[0] == raw[7]):
            raise ValueError("Invalid goal-area record")
        events[a][index] = e
    result = {}
    for a, (total, skipped) in headers.items():
        items = [events[a][i] for i in sorted(events[a])]
        print(label, "goal-area attempt", a, "records", len(items), "of", total,
              "unavailable reads", skipped)
        if a not in windows or len(items) != min(total, 1024):
            print("Missing math window or incomplete goal-area trace.")
            continue
        evicted, _, calls = windows[a]
        last = 0
        for e in items:
            if e.previous < last or e.ordinal > evicted + len(calls):
                raise ValueError("Invalid source observation order")
            if e.ordinal > evicted:
                row = calls[e.ordinal-evicted-1]
                if row[0] != e.site or row[2] != e.tick:
                    raise ValueError("Source event does not match estimate call")
            if e.previous > evicted and calls[e.previous-evicted-1][0] != e.previous_site:
                raise ValueError("Source interval does not match estimate calls")
            last = e.ordinal
        result[a] = items
    return result

def show_change(side, p, q):
    a, b = p.sides[side], q.sides[side]
    print("Side", side, "sync vector", a[0], "first observed source difference")
    for label, e in (("A", p), ("B", q)):
        print(label, "tick", e.tick, "counter", e.counter, "countdown", e.countdown,
              "estimate interval", e.previous, e.ordinal,
              f"+{e.previous_site & 0x7fffffff:x} to +{e.site & 0x7fffffff:x}")
    for i, (x, y) in enumerate(zip(a[1:], b[1:])):
        if x != y:
            print("Position" if i < 3 else "Motion", "XYZ"[i%3],
                  f"{x:08x}/{y:08x}", as_float(x), as_float(y))


def link_native(attempt, events, queue, label):
    entries = [(k[2], row[1]) for k, row in sorted(queue.items())
               if k[:2] == (1, attempt) and row[1] is not None]
    for side in range(2):
        matches = {}
        for e in events:
            s = e.sides[side]
            i = s[0]*3
            for index, words in entries:
                if words[i:i+3] == s[1:4]:
                    matches.setdefault(index, (s[0], e.ordinal))
        if matches:
            index = max(matches)
            vector, ordinal = matches[index]
            print(label, "side", side, "latest exact XYZ match to native entry", index,
                  "vector", vector, "first seen at estimate", ordinal)
        else:
            print(label, "side", side, "no exact native XYZ match")

def steps(events):
    # The first moving tick can be preceded by motion at 20:00.
    anchor = next((e.counter for e in events if e.tick == 35970), None)
    if anchor is None:
        return {}
    result = {}
    for e in events:
        # The timer advances by 33 per update. It can span a clock transition.
        # Keep the last reading before the next timer value.
        k = e.counter - anchor
        result[k] = e
    result.pop(events[-1].counter - anchor, None)
    return result


def integrates(before, after):
    if before[0] != after[0]:
        return False
    return all(round32(as_float(before[i]) + as_float(after[i+3])) == after[i]
               for i in (1, 3))


def motion_error(e, side):
    # Reference only. Native game trig may round differently.
    angle, speed = map(as_float, e.direction[side][2:])
    errors = []
    for i, fn in ((4, math.sin), (6, math.cos)):
        component = as_float(round32(speed * as_float(round32(fn(angle)))))
        if abs(component) < 2**-16:
            component = 0.0
        errors.append(as_float(e.sides[side][i]) - component)
    return max(map(abs, errors))


def compare_direction(first, second, common, side):
    aligned = []
    for k in common:
        a, b = first[k], second[k]
        if (a.tick, a.countdown, a.sides[side][0]) != (b.tick, b.countdown, b.sides[side][0]):
            break
        if a.direction and b.direction:
            aligned.append(k)
    print("Side", side, "paired direction samples", len(aligned), "of", len(common))
    if not aligned:
        return
    for label, series in (("A", first), ("B", second)):
        moving = [k for k in aligned if any(as_float(i) for i in series[k].sides[side][4::2])]
        if moving:
            k = moving[0]
            e = series[k]
            angle, speed = map(as_float, e.direction[side][2:])
            x, z = map(as_float, e.sides[side][4::2])
            print(label, "first moving step", k, "heading degrees", math.degrees(angle),
                  "speed", speed, "observed degrees", math.degrees(math.atan2(x, z)),
                  "max absolute X/Z reference error", motion_error(e, side))
            if k-33 in series and series[k-33].direction:
                print(label, "prior angles and speed", *map(as_float, series[k-33].direction[side]))
    for i, name in enumerate(("angle +80", "angle +84", "heading", "speed")):
        for k in aligned:
            x, y = (s[k].direction[side][i] for s in (first, second))
            if x != y:
                delta = as_float(x) - as_float(y)
                print("First", name, "difference at step", k, f"{x:08x}/{y:08x}",
                      as_float(x), as_float(y), "delta A-B" if i == 3 else "degrees A-B",
                      delta if i == 3 else math.degrees(math.remainder(delta, math.tau)))
                break


def compare_goals(a, b, left, right, native):
    compare_movement(a, b)
    x, y = history(a, left, "A"), history(b, right, "B")
    if not x.keys() & y.keys():
        print("No paired goal-area histories.")
    for attempt in sorted(x.keys() & y.keys()):
        print("Goal-area attempt", attempt, "step 0 = first 35970 tick sample")
        if native:
            link_native(attempt, x[attempt], native[0], "A")
            link_native(attempt, y[attempt], native[1], "B")
        first, second = steps(x[attempt]), steps(y[attempt])
        common = sorted(first.keys() & second.keys())
        if not common or common[0] >= 0:
            print("No common pre-drop baseline. Skipping source comparison.")
            continue
        for side in range(2):
            compare_direction(first, second, common, side)
            last = None
            for label, series in (("A", first), ("B", second)):
                moves = [k for k in common if k-33 in series and
                         series[k].sides[side][1:4] != series[k-33].sides[side][1:4] and
                         any(as_float(v) for v in series[k].sides[side][4::2])]
                if moves:
                    ok = sum(integrates(series[k-33].sides[side], series[k].sides[side])
                             for k in moves)
                    print(label, "side", side, "first position change with X/Z motion at step", moves[0],
                          "position additions reproduced", ok, "of", len(moves))
            for k in common:
                p, q = first[k], second[k]
                u, v = p.sides[side], q.sides[side]
                if (p.tick, p.countdown, u[0]) != (q.tick, q.countdown, v[0]):
                    print("Unaligned clock or slot on side", side, "step", k)
                    break
                if u != v:
                    print("Relative step", k, "previous matching step", last)
                    show_change(side, p, q)
                    if p.direction and q.direction:
                        for label, e in (("A", p), ("B", q)):
                            print(label, "angles and speed at difference",
                                  *map(as_float, e.direction[side]),
                                  "max absolute X/Z reference error", motion_error(e, side))
                    if last == k-33 and first[last].sides[side][0] == u[0]:
                        for label, series in (("A", first), ("B", second)):
                            prior = series[last].sides[side]
                            now = series[k].sides[side]
                            print(label, "previous X/Z plus motion reproduces position",
                                  integrates(prior, now))
                    break
                last = k
            else:
                print("Side", side, "agrees at", len(common), "shared step ends",
                      common[0], "through", common[-1])
        print("Sampled changes can miss intermediate writes. Sites are observation points.")
