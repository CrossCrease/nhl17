"""Compare NHL 17 1.00 native records exported by CrossCrease F8."""
import math
import struct
from typing import NamedTuple

REASONS = {2: "packet number", 3: "checksum", 4: "animation timer"}


class Record(NamedTuple):
    packet: int
    checksum: int
    timer: int

    def __str__(self):
        return f"packet {self.packet} checksum {self.checksum:08x} timer {self.timer}"


def record(fields):
    packet, checksum, timer = fields
    return Record(int(packet), int(checksum, 16), int(timer))


def reason(a, b):
    return next((code for code, x, y in zip(REASONS, a, b) if x != y), None)


def as_float(bits):
    return struct.unpack("<f", struct.pack("<I", bits))[0]


def round32(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def contributions(raw, countdown):
    """Match the two ordered single-precision additions, then integer wrap."""
    x, y, z = map(as_float, raw[:3])
    puck = round32(as_float(round32(x + y)) + z)
    return (puck, countdown, *[math.floor(as_float(raw[i])) + math.floor(as_float(raw[i+2])) for i in range(3, 123, 3)])


def read_native(doc, label):
    rows = doc.get("nativeSync", [])
    failures = doc.get("syncFailures", [])
    if len(rows) > 512 or len(failures) > 32:
        raise ValueError("Too many native records")
    samples = {}
    verified = gaps = 0
    last = {}
    for line in rows:
        fields = line.split()
        frame, match, attempt, ticks, index = map(int, fields[:5])
        key = match, attempt, index
        if key in samples or not 0 <= index < 1280:
            raise ValueError("Invalid native queue index")
        gaps += max(0, index - last.get(key[:2], 0) - 1)
        last[key[:2]] = index
        item = record(fields[5:8])
        countdown = int(fields[8], 16)
        raw = None
        if fields[9] != "-":
            bits = struct.unpack(">123I", bytes.fromhex(fields[9]))
            if all(math.isfinite(as_float(x)) and abs(as_float(x)) < 10000 for x in bits):
                if sum(contributions(bits, countdown)) & 0xffffffff == item.checksum:
                    raw = bits
                    verified += 1
        samples[key] = (item, raw, countdown, frame, ticks)
    print(label, "native records", len(rows), "recomputed", verified,
          "missing queue entries", gaps, "saved failures", len(failures))
    if len(rows) == 512:
        print(label, "native capture limit reached")
    for line in failures:
        fields = line.split()
        frame, match, count, limit, ticks, code = map(int, fields[:6])
        a, b = record(fields[6:9]), record(fields[9:])
        print(label, "game reason", code, REASONS[code], "at display frame", frame,
              "match", match, "ticks", ticks, "observed failure", count)
        print("  reference", a, "peer", b)
        if reason(a, b) != code:
            print("  Warning: saved pair does not reproduce this reason")
    for row in doc.get("resetCounters", [])[:32]:
        frame, match, ticks, count, limit = map(int, row.split())
        print(label, "reset counter", count, "limit", limit, "at frame", frame,
              "match", match, "ticks", ticks, "threshold reached", count >= limit)
    return samples


def compare_native(a, b):
    first, second = read_native(a, "A"), read_native(b, "B")
    if not first or not second:
        print("Incomplete paired native capture. Use F8 at the main menu on both PCs.")
        return
    if any(not a.get(k) or a[k] != b.get(k) for k in ("gameVersion", "selectedEbootSha256", "runtimeSha256")):
        print("Different builds. Skipping native input attribution.")
        return
    common = sorted(first.keys() & second.keys())
    print("Paired queue entries", len(common), "unpaired", len(first.keys() ^ second.keys()))
    found = set()
    for key in common:
        left, x, cx, fx, tx = first[key]
        right, y, cy, fy, ty = second[key]
        code = reason(left, right)
        if not code or key[:2] in found:
            continue
        found.add(key[:2])
        if len(found) > 10:
            continue
        print("First observed native difference by match/attempt/index", key, REASONS[code])
        print("  A", left, "frame", fx, "ticks", tx)
        print("  B", right, "frame", fy, "ticks", ty)
        if left.packet != right.packet or left.timer != right.timer:
            print("  Packet or timer differs. Cannot align position inputs.")
            continue
        if x is None or y is None:
            print("  Missing or unverified inputs. Cannot attribute checksum.")
            continue
        ca, cb = contributions(x, cx), contributions(y, cy)
        if cx != cy:
            print("  Countdown", cx, cy)
        for slot in range(41):
            term = 0 if slot == 0 else slot + 1
            delta = (ca[term] - cb[term]) & 0xffffffff
            if not delta:
                continue
            print("  Puck" if not slot else f"  Vector {slot}", f"checksum delta A-B {delta:08x}")
            for axis in ((0, 1, 2) if slot == 0 else (0, 2)):
                i = slot * 3 + axis
                if x[i] != y[i]:
                    print("   ", "XYZ"[axis], f"{x[i]:08x} / {y[i]:08x}",
                          f"({as_float(x[i]):.9g} / {as_float(y[i]):.9g})")
    if common and not found:
        print("All paired native records agree. Unobserved records remain unknown.")
    return first, second
