"""Inspect a CrossCrease AVX profile offline. Never edits the game's reference tables."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import struct

def load(path):
    if path.stat().st_size > 16_000_000:
        raise ValueError("Oversized profile")
    doc = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(doc, dict) or doc.get("kind") != "avx-reciprocal-v1" or doc.get("game") != "nhl17":
        raise ValueError("Expected an NHL 17 AVX profile")
    if type(doc.get("mismatches")) is not int or doc["mismatches"] != 0:
        raise ValueError("The capture did not reproduce every input. Do not replay this model.")
    table = base64.b64decode(doc["table"], validate=True)
    if len(table) != 49152 or hashlib.sha256(table).hexdigest() != doc["sha256"]:
        raise ValueError("Invalid table size or checksum")
    for i, (value,) in enumerate(struct.iter_unpack("<f", table)):
        x = (1 + (i % 4096) / 4096) * (2 if i >= 8192 else 1)
        if not (0.9996 <= value * (x if i < 4096 else x ** 0.5) <= 1.0004):
            raise ValueError("Invalid estimate")
    return struct.unpack("<12288I", table)


def evaluate(table, bits):
    """Native VRCPPS and VRSQRTPS for one input lane, including quieting NaNs."""
    if not 0 <= bits < 2**32:
        raise ValueError("Expected 32-bit input")
    sign = bits & 0x80000000
    exponent = bits >> 23 & 255
    if not exponent:
        return (sign | 0x7f800000,) * 2
    if exponent == 255:
        if bits & 0x7fffff:
            return (bits | 0x400000,) * 2
        return sign, 0xffc00000 if sign else 0
    index = bits >> 11 & 4095
    r = table[index] - ((exponent - 127) << 23)
    r = sign | (r if r >= 0x800000 else 0)
    k, odd = divmod(exponent - 127, 2)
    s = table[4096 + odd * 4096 + index] - (k << 23)
    return r, 0xffc00000 if sign else s


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", type=Path)
    parser.add_argument("--against", type=Path, required=True, help="another NHL 17 capture")
    parser.add_argument("--bits", type=lambda x: int(x, 16), nargs="+", help="hex float32 input lanes")
    args = parser.parse_args()
    measured = load(args.profile)
    reference = load(args.against)
    if len(reference) != len(measured):
        raise ValueError("Unexpected reference table")
    first = []
    for name, start, end in (("VRCPPS", 0, 4096), ("VRSQRTPS", 4096, 12288)):
        changed = [i - start for i in range(start, end) if measured[i] != reference[i]]
        print(f"{name}: {len(changed)} of {end-start} reference entries differ")
        if changed:
            first.append(0x3f800000 + (changed[0] << 11))
    if not first:
        print("Identical modeled results. Investigate other causes of divergence.")
    for bits in args.bits or first:
        r, s = evaluate(measured, bits)
        a, b = evaluate(reference, bits)
        print(f"{bits:08x}  capture {r:08x} {s:08x}  reference {a:08x} {b:08x}")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, TypeError, OSError) as exc:
        raise SystemExit(f"Cannot replay profile ({type(exc).__name__}): {exc}")
