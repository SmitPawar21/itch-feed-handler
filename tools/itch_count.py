#!/usr/bin/env python3
"""Count ITCH 5.0 messages by type, independently of the C++ code.

Used to cross-check `itch_stats --counts`: both print "<type> <count>" lines
sorted by type byte, so their outputs can be diffed directly:

    diff <(build/release/itch_stats data/FILE --counts) <(python3 tools/itch_count.py data/FILE)

Pure Python, standard library only. Slow (a few minutes for a full day), which
is fine: its job is to be obviously correct, not fast.
"""
import mmap
import sys


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: itch_count.py <file>", file=sys.stderr)
        return 2

    counts = [0] * 256
    with open(sys.argv[1], "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as mm:
        size = len(mm)
        pos = 0
        while pos + 2 <= size:
            length = (mm[pos] << 8) | mm[pos + 1]  # 2-byte big-endian length prefix
            if pos + 2 + length > size:
                break  # incomplete trailing message
            if length > 0:
                counts[mm[pos + 2]] += 1  # first byte of the message is its type
            pos += 2 + length

    for t in range(256):
        if counts[t]:
            print(f"{chr(t)} {counts[t]}")

    if pos != size:
        print(f"warning: {size - pos} trailing bytes not parsed", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
