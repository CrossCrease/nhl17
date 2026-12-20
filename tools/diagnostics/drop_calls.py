"""Pair the two bounded F8 SimThread traces by game clock and call order."""
import struct
from projections import compare_projections
from goal_changes import compare_goals
from collections import defaultdict


def windows(doc):
    rows = doc.get("dropCalls", [])
    if len(rows) > 5462:
        raise ValueError("Oversized puck-drop trace")
    chunks = defaultdict(dict)
    for row in rows:
        match, attempt, frame, total, start, data = row.split()
        key = tuple(map(int, (match, attempt, frame, total)))
        start = int(start)
        if (key[0] != 1 or key[1] not in (1, 2) or not 1 <= key[2] <= 7200 or
                not 0 < key[3] <= 0xffffffff or not 0 <= start < min(key[3], 32768) or
                start in chunks[key] or len(data) > 1056 or len(data) % 88):
            raise ValueError("Invalid puck-drop chunk")
        chunks[key][start] = list(struct.iter_unpack(">11I", bytes.fromhex(data)))
    result = {}
    for (_, attempt, frame, total), parts in chunks.items():
        calls = []
        for start in sorted(parts):
            if start != len(calls):
                break
            calls.extend(parts[start])
        if len(calls) != min(total, 32768):
            print("Incomplete puck-drop trace, skipping attempt", attempt)
            continue
        if attempt in result:
            raise ValueError("Duplicate puck-drop window")
        result[attempt] = (total - len(calls), frame, calls)
    return result


def site(word):
    return ("RSQRTPS" if word >> 31 else "RCPPS") + f" +0x{word & 0x7fffffff:x}"


def anchors(rows):
    # Only unique exact contexts are safe candidates for restarting alignment.
    found = {}
    for i in range(32, len(rows)):
        key = tuple(rows[i-32:i])
        found[key] = None if key in found else i
    return found


def differences(x, y):
    """Yield the first differing call following each matched run."""
    a, b = anchors(x), anchors(y)
    i = j = 0
    for context, start in a.items():
        other = b.get(context)
        if start is None or other is None or start-32 < i or other-32 < j:
            continue
        i, j = start, other
        while i < len(x) and j < len(y) and x[i] == y[j]:
            i += 1
            j += 1
        if i < len(x) and j < len(y):
            yield i, j


def compare_tick(tick, x, y):
    if x == y:
        print("Tick", tick, len(x), "identical calls")
        return
    print("Tick", tick, "calls", len(x), len(y))
    # Restrict a second comparison to sites with equal invocation counts.
    # This can expose a stable subsequence despite unrelated extra calls.
    groups = []
    for calls in (x, y):
        by_site = defaultdict(list)
        for ordinal, row in enumerate(calls, 1):
            by_site[row[0]].append((ordinal, row))
        groups.append(by_site)
    first, second = groups
    stable = 0
    candidates = []
    for address, rows in first.items():
        other = second.get(address, [])
        if len(rows) < 8 or len(rows) != len(other):
            continue
        for n, ((i, p), (j, q)) in enumerate(zip(rows, other)):
            if p != q:
                if n >= 8:
                    candidates.append((i, j, address, n, p, q))
                break
        else:
            stable += len(rows)
    print("Identical per-site streams of at least eight calls cover", stable, "calls")
    if candidates:
        i, j, address, n, p, q = min(candidates)
        print("First equal-count site candidate", site(address), "after", n,
              "matching visits, tick ordinals", i, j)
        print("Input/output words A", *(f"{v:08x}" for v in p[3:]))
        print("Input/output words B", *(f"{v:08x}" for v in q[3:]))
    # Moving ticks start at a known boundary. The 36000 ring can begin mid-tick.
    pairs = list(differences(x, y))
    if tick != 36000 and min(len(x), len(y)) >= 32:
        for i in range(min(len(x), len(y))):
            if x[i] != y[i]:
                if all(p[0] == q[0] for p, q in zip(x[:max(i+1, 32)], y[:max(i+1, 32)])):
                    pairs.insert(0, (i, i))
                break
    if not pairs:
        print("No aligned divergence. Check window limits and call order.")
        return
    for i, j in dict.fromkeys(pairs):
        p, q = x[i], y[j]
        if p[0] != q[0]:
            continue
        print("First candidate in aligned runs at tick ordinals", i+1, j+1,
              site(p[0]), "controls", hex(p[1]), hex(q[1]))
        for lane in range(4):
            u, v = p[3+lane], q[3+lane]
            r, s = p[7+lane], q[7+lane]
            if u != v or r != s:
                print("Lane", lane, "inputs already differ" if u != v else
                      "different result for identical input",
                      f"{u:08x}/{v:08x} -> {r:08x}/{s:08x}")
        return
    print("Call order diverges after shared runs. No aligned operand difference.")


def compare_drops(a, b, native=None):
    fields = ("runtimeSha256", "selectedEbootSha256", "gameVersion", "version")
    if any(not a.get(k) or a[k] != b.get(k) for k in fields):
        print("Different or missing build IDs. Skipping puck-drop trace.")
        return
    left, right = windows(a), windows(b)
    if "goalChanges" in a or "goalChanges" in b:
        compare_goals(a, b, left, right, native)
    if "projections" in a or "projections" in b:
        compare_projections(a, b, left, right)
    if left.keys() != right.keys() or not left:
        print("Missing or unpaired puck-drop windows", sorted(left), sorted(right))
    for attempt in sorted(left.keys() & right.keys()):
        ax, af, x = left[attempt]
        by, bf, y = right[attempt]
        print("Puck drop", attempt, "end frames", af, bf, "calls", len(x), len(y),
              "earlier calls evicted", ax, by)
        # A differing result for the same site, controls and operands is useful
        # even when the two peers execute other work in a different order.
        outputs = {p[:2] + p[3:7]: p[7:] for p in x}
        for q in y:
            key = q[:2] + q[3:7]
            if key in outputs and outputs[key] != q[7:]:
                print("Identical operands and controls, different output at", site(q[0]),
                      "B tick", q[2], "inputs", key[2:], "A", outputs[key], "B", q[7:])
                break
        else:
            print("No conflicting output for shared estimate inputs.")
        for tick in (36000, 35970, 35940, 35910):
            u, v = ([p for p in calls if p[2] == tick] for calls in (x, y))
            if u and v:
                compare_tick(tick, u, v)
            else:
                print("Missing paired calls for tick", tick)
        print("Call order may differ even in sync. Candidates need confirmation.")
