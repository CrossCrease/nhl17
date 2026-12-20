"""Compare two local CrossCrease NHL 17 faceoff reports from one match."""
import argparse
import bisect
from collections import Counter, defaultdict
import math
import struct
import json
from pathlib import Path
from native_sync import compare_native
from drop_calls import compare_drops
from replay_cpu import load, evaluate


def inspect(path):
    if path.stat().st_size > 16_000_000:
        raise ValueError("Oversized capture")
    doc = json.loads(path.read_text(encoding="utf-8"))
    if doc.get("format") != "faceoff-1" or doc.get("game") != "nhl17":
        raise ValueError("Expected NHL 17 faceoff report")
    print("CPU", ascii(doc.get("model")), "start", ascii(doc.get("startedUtc")),
          "patches", ascii(doc.get("coverage"))[:180])
    for row in doc.get("gameStyleCandidates", []):
        match, mask = map(int, row.split())
        print("Match", match, "raw Game Style candidates", [i for i in range(8) if mask & 1 << i])
    clocks = [tuple(map(int, row.split())) for row in doc.get("clock", [])]
    rewinds = [(b[0], a[3], b[3]) for a, b in zip(clocks, clocks[1:])
               if a[1:3] == b[1:3] and b[3] > a[3]]
    print("Clock samples", len(clocks), "increases (ms, previous ticks, new ticks)",
          len(rewinds), rewinds[:6])
    windows = defaultdict(set)
    controls = set()
    for row in doc.get("math", []):
        count, key, site, control, sites, inputs, outputs = row.split()
        controls.add(control)
        if int(count) >= 32 and int(key):
            windows[site, sites, inputs].add(outputs)
    print("Distinct in-match windows", len(windows), "MXCSR/x87", ascii(sorted(controls))[:120])
    if not clocks or not windows:
        print("Incomplete match trace. Use F8 before Online Versus.")
    try:
        table = load(path)
    except ValueError as error:
        print("Replay disabled", error)
        table = None
    return doc, windows, table


def trajectories(doc):
    groups = defaultdict(list)
    previous = None
    attempt = 1
    calls = set()
    gaps = []
    last_us = None
    network = [(int(r.split()[0]), r.split()[2]) for r in doc.get("datagrams", [])]
    for line in doc.get("frames", []):
        us, frame, match, period, ticks, rng, math_id, mask, checksum, xyz = line.split()
        if last_us is not None and int(us) - last_us > 50000:
            gaps.append((int(frame), int(us) - last_us))
        last_us = int(us)
        key = (int(match), int(period))
        ticks = int(ticks)
        if previous is None or previous[:2] != key:
            attempt = 1
        elif ticks > previous[2]:
            attempt += 1
            if attempt <= 12:
                recent = Counter(side for stamp, side in network if 0 <= int(us) - stamp <= 250000)
                print("Clock reset at display frame", int(frame), "from", previous[2], "to", ticks,
                      "last math sample", int(math_id), "UDP sent/received in prior 250 ms",
                      recent["s"], recent["r"])
        previous = (*key, ticks)
        calls.add(int(rng))
        points = struct.unpack(">45f", bytes.fromhex(xyz))
        if not all(math.isfinite(x) and abs(x) <= 32 for x in points):
            raise ValueError("Invalid rink coordinates")
        groups[(*key, attempt, ticks)].append(
            (int(us), int(frame), int(mask), checksum, points, int(math_id)))
    print("Display frames", len(doc.get("frames", [])), "random API call count range",
          (min(calls), max(calls)) if calls else "unavailable")
    print("Display gaps over 50 ms (next frame, microseconds)", len(gaps), gaps[:6])
    return groups


def compare_motion(a, b):
    # Align to each observed clock change. A display frame is not a simulation step.
    first, second = trajectories(a), trajectories(b)
    if not first or not second:
        print("Paired motion unavailable")
        return
    for label, left, right in (("A to B", first, second), ("B to A", second, first)):
        print("Motion comparison", label)
        compare_direction(left, right)


def compare_direction(first, second):
    names = ["puck"] + [f"team {n//7} slot {n%7}" for n in range(14)]
    seen = set()
    aligned = exact = 0
    for key, rows in first.items():
        other = second.get(key)
        if not other or key[-1] == 36000:
            continue
        times = [row[0] - other[0][0] for row in other]
        streak = [[] for _ in range(15)]
        for i, (us, frame, mask, checksum, points, math_id) in enumerate(rows):
            elapsed = us - rows[0][0]
            idx = bisect.bisect_left(times, elapsed)
            nearby = [r for r in other[max(0, idx-7):idx+8]
                      if abs(r[0] - other[0][0] - elapsed) <= 50000]
            gap = (0 < idx < len(times) and times[idx] - times[idx-1] > 50000
                   and min(times[idx] - elapsed, elapsed - times[idx-1]) > 16000)
            if not nearby or gap or (i and us - rows[i-1][0] > 50000):
                streak = [[] for _ in range(15)]
                continue
            aligned += 1
            exact += any(r[2:4] == (mask, checksum) for r in nearby)
            for slot in range(15):
                bit = 1 << slot
                j = slot * 3
                candidates = [(math.dist(points[j:j+3], r[4][j:j+3]), r[1])
                              for r in nearby if r[2] & mask & bit]
                if not candidates or min(candidates)[0] < 0.05:
                    streak[slot].clear()
                    continue
                run = streak[slot]
                if not run or rows[run[-1]][4][j:j+3] != points[j:j+3]:
                    run.append(i)
                sustained = len(run) >= 3 or us - rows[run[0]][0] >= 100000
                if sustained and key[:3] not in seen and len(seen) < 10:
                    seen.add(key[:3])
                    row = rows[run[0]]
                    print("Display-only position difference (>=5 cm for 3 distinct samples or 100 ms)",
                          "match/period/attempt/ticks", key, names[slot],
                          "left display frame", row[1], "last math sample", row[5],
                          "right display frame range", other[0][1], other[-1][1])
    print("Moving-clock frames with nearby peer samples", aligned,
          "with exact position checksum and mask", exact)
    print("Timing tolerance 50 ms. Display sampling can miss or suggest differences.")


def packets(doc, direction):
    data = Counter()
    for row in doc.get("datagrams", []):
        us, frame, side, size, checksum = row.split()
        if side == direction:
            data[int(size), checksum] += 1
    return data


def compare_packets(a, b):
    for name, sender, receiver in (("A to B", a, b), ("B to A", b, a)):
        sent = packets(sender, "s")
        received = packets(receiver, "r")
        print(name, "sent", sum(sent.values()), "received", sum(received.values()),
              "common datagram checksums", sum((sent & received).values()))
    print("Unmatched packets can include other traffic and capture boundaries.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reports", type=Path, nargs=2)
    (a, left, x), (b, right, y) = map(inspect, parser.parse_args().reports)
    for field in ("version", "titleId", "gameVersion", "baseOnly", "selectedEbootSha256",
                  "runtimeSha256", "coverage", "VblankFrequency", "FastShaderMath",
                  "PatchEnabled", "GpuReadbacksMode"):
        if a.get(field) != b.get(field):
            print("Different", field, ascii(a.get(field))[:180], ascii(b.get(field))[:180])
    one, two = a["features"], b["features"]
    for field in sorted(one.keys() | two.keys()):
        if one.get(field) != two.get(field):
            print("CPU difference", ascii(field)[:32], ascii(one.get(field))[:24],
                  ascii(two.get(field))[:24])
    if x and y:
        for index, (op, lo, hi) in enumerate((("RCP", 0, 4096), ("RSQRT", 4096, 12288))):
            diff = [i - lo for i in range(lo, hi) if x[i] != y[i]]
            print(op, len(diff), "different native bins of", hi - lo)
            if diff:
                bits = 0x3f800000 + (diff[0] << 11)
                print(f"Input {bits:08x} gives {evaluate(x, bits)[index]:08x} / "
                      f"{evaluate(y, bits)[index]:08x}")
    native = None
    if "nativeSync" in a or "nativeSync" in b:
        native = compare_native(a, b)
    if "dropCalls" in a or "dropCalls" in b:
        compare_drops(a, b, native)
    if "frames" in a or "frames" in b:
        compare_motion(a, b)
        compare_packets(a, b)
    common = left.keys() & right.keys()
    different = [k for k in common if left[k] != right[k]]
    print(len(common), "shared site/input fingerprints,", len(different), "output differences")
    for k in sorted(different)[:8]:
        print("Check site, site hash and input hash", ascii(k)[:100])
    print("Samples are asynchronous. Clock increases and hash differences are leads only.")


if __name__ == "__main__":
    main()
