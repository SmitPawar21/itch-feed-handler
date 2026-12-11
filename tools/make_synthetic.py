#!/usr/bin/env python3
"""Write a small, deterministic, VALID ITCH 5.0 file for local testing.

    python3 tools/make_synthetic.py OUT_FILE [NUM_ORDERS]

Contents: System Event 'O', Stock Directory for AAPL (locate 1) and MSFT
(locate 2), then NUM_ORDERS orders. Each order is added and later removed by a
partial execution + delete, a full execution, a cancel + delete, or a replace
(whose new order is later deleted), so every order reference is valid and the
book is empty at the end. Finishes with System Event 'C'.

Same arguments -> byte-identical file, so test results are reproducible.
Standard library only.
"""
import random
import struct
import sys

TIMESTAMP = 34_200_000_000_000  # 09:30:00 in nanoseconds since midnight


def header(msg_type: str, locate: int, ts: int) -> bytes:
    # type(1) locate(2) tracking(2) timestamp(6), all big-endian ('>').
    return msg_type.encode() + struct.pack(">HH", locate, 0) + ts.to_bytes(6, "big")


def main() -> int:
    if len(sys.argv) not in (2, 3):
        print(__doc__, file=sys.stderr)
        return 2
    out_path = sys.argv[1]
    num_orders = int(sys.argv[2]) if len(sys.argv) == 3 else 100_000

    rng = random.Random(42)
    msgs = []
    ts = TIMESTAMP

    def emit(m: bytes) -> None:
        nonlocal ts
        msgs.append(m)
        ts += 1000

    emit(header("S", 0, ts) + b"O")
    for locate, symbol in ((1, b"AAPL    "), (2, b"MSFT    ")):
        emit(header("R", locate, ts) + symbol + b"QN" + struct.pack(">I", 100) +
             b"NCZ PN 1N" + struct.pack(">I", 0) + b"N")

    mid = {1: 2_900_000, 2: 1_580_000}  # $290.00, $158.00
    pending = []  # orders added but not yet removed: (ref, locate, shares)
    next_ref = 1

    def add(locate: int) -> None:
        nonlocal next_ref
        side = rng.choice(b"BS")
        offset = rng.randint(1, 50) * 100
        price = mid[locate] - offset if side == ord("B") else mid[locate] + offset
        shares = rng.randint(1, 10) * 100
        emit(header("A", locate, ts) + struct.pack(">QcI8sI", next_ref, bytes([side]), shares,
                                                   b"AAPL    " if locate == 1 else b"MSFT    ", price))
        pending.append((next_ref, locate, shares))
        next_ref += 1

    def remove_one() -> None:
        nonlocal next_ref
        ref, locate, shares = pending.pop(rng.randrange(len(pending)))
        kind = rng.randrange(4)
        if kind == 0:    # partial execution, then delete the rest
            emit(header("E", locate, ts) + struct.pack(">QIQ", ref, shares // 2, ref))
            emit(header("D", locate, ts) + struct.pack(">Q", ref))
        elif kind == 1:  # full execution
            emit(header("E", locate, ts) + struct.pack(">QIQ", ref, shares, ref))
        elif kind == 2:  # partial cancel, then delete
            emit(header("X", locate, ts) + struct.pack(">QI", ref, shares // 2))
            emit(header("D", locate, ts) + struct.pack(">Q", ref))
        else:            # replace with a new reference; the new order stays pending
            new_ref = next_ref
            next_ref += 1
            emit(header("U", locate, ts) + struct.pack(">QQII", ref, new_ref, shares, mid[locate] - 100))
            pending.append((new_ref, locate, shares))

    for _ in range(num_orders):
        add(rng.choice((1, 2)))
        if len(pending) > 500:
            remove_one()
    while pending:
        remove_one()
    emit(header("S", 0, ts) + b"C")

    with open(out_path, "wb") as f:
        for m in msgs:
            f.write(struct.pack(">H", len(m)) + m)
    print(f"wrote {len(msgs)} messages to {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
