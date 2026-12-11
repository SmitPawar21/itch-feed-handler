# ITCH Feed Handler

A low-latency C++17 market data feed handler for **NASDAQ TotalView-ITCH 5.0**:

- **Replayer** (`itch_replayer`): reads a raw ITCH file and publishes it over UDP
  multicast in **MoldUDP64** packets, at a fixed rate or as fast as possible. It
  can drop every Nth packet on purpose.
- **Feed handler** (`itch_feed_handler`): joins the multicast group, receives
  packets in batches with `recvmmsg`, **detects sequence gaps and duplicates**,
  parses the ITCH messages, and keeps the order books up to date.
- **Order books**: a per-symbol **L3 (order-by-order) book**.
  - `FastBook` is the production book: flat price arrays, an open-addressing
    order table, huge pages, and no allocation while replaying.
  - `ReferenceBook` is a slow, obviously correct `std::map` book. It serves as a
    test oracle.

FastBook is checked against ReferenceBook over a full trading day (268.7 M
messages): the top-5 depth of every symbol is compared every 1 M messages, and
the two books are **identical**.

<!-- RESULTS-HEADLINE -->

## Contents

- [Architecture](#architecture)
- [How ITCH 5.0 works](#how-itch-50-works)
- [How MoldUDP64 works](#how-moldudp64-works)
- [Design decisions and trade-offs](#design-decisions-and-trade-offs)
- [Build and test](#build-and-test)
- [Run](#run)
- [Benchmarks](#benchmarks)
- [Results](#results)
- [Layout](#layout)
- [Limitations](#limitations)

## Architecture

```
            ITCH 5.0 file (8.2 GB, one trading day)
                         │  mmap (read-only, MADV_SEQUENTIAL)
                         ▼
 ┌──────────────── itch_replayer ─────────────────┐
 │ split [len][msg] stream ─► MoldPacketBuilder   │  ≤1400 B packets
 │ rate pacing (sleep_until)    --drop-every N    │  seq = first msg number
 └────────────────────────┬───────────────────────┘
                          │ UDP multicast 239.1.1.1:30001
                          │ (IP_MULTICAST_IF=127.0.0.1, LOOP=1, TTL=1)
                          ▼
 ┌──────────────── itch_feed_handler ─────────────────────────────────┐
 │ socket: SO_REUSEADDR, bind, IP_ADD_MEMBERSHIP, SO_RCVBUF 8 MB      │
 │                                                                     │
 │ recvmmsg (up to 64 datagrams per system call)                       │
 │    │                                                                │
 │    ▼  process_packet()                       [pure, unit-tested]    │
 │ parse_mold_header ─► SequenceTracker ─► parse_buffer<FastBook>      │
 │  (validate framing)   gap / duplicate /       │ switch on type      │
 │                       partial overlap         ▼ (static dispatch)   │
 │                                       FastBook::on_add_order(...)   │
 └─────────────────────────────────────────────────┬───────────────────┘
                                                   ▼
 ┌──────────────────────────── FastBook ──────────────────────────────┐
 │ OrderTable  (order ref ─► {locate, side, price, qty})              │
 │   open addressing, linear probing, tombstones, 2^24 slots,         │
 │   2 MB huge pages, prefaulted                                      │
 │                                                                     │
 │ per symbol (stock locate), per side:                                │
 │   window: Level[1024], index = (price - base) / tick, best index    │
 │   overflow: std::pmr::map for prices outside the window             │
 │   re-centre the window when the touch moves outside it              │
 └─────────────────────────────────────────────────────────────────────┘

 Offline path (no network): itch_stats / itch_book / itch_diff / bench_books
   mmap ─► parse_buffer<Handler> ─► FastBook and/or ReferenceBook
```

The whole hot path (receive → parse → book update) uses no heap allocation,
exceptions, virtual calls or `std::function`. Handlers are template
parameters, so `parse_message<FastBook>` compiles to a `switch` that calls the
book's methods directly, and they can be inlined.

## How ITCH 5.0 works

TotalView-ITCH is NASDAQ's full-depth, order-by-order market data feed. It
reports **every order event**, not prices summarised per level.

- **Framing in a file:** a sequence of `[2-byte big-endian length][message]`.
  The first byte of each message is its **type**. The length prefix lets a
  parser skip any type it doesn't know.
- **Common header** (11 bytes):
  - message type (1 byte)
  - **stock locate** (2 bytes): a small per-day integer ID for the symbol, used
    to index arrays directly
  - tracking number (2 bytes)
  - **timestamp** (6 bytes, nanoseconds since midnight)
- **Everything is big-endian.** Multi-byte fields are converted with explicit
  `be16/32/64` and `load_be48` helpers. Prices are **4-byte fixed-point with 4
  implied decimals**, so $150.25 is `1502500`. Prices stay integers end to end;
  `double` can't represent prices like 0.10 exactly, and a book compares prices
  for equality.

The message types that change the book:

| type | name | effect on the L3 book |
|---|---|---|
| `R` | Stock Directory | maps stock locate → symbol name (sent before trading) |
| `A` / `F` | Add Order (F = with market-maker ID) | new order: ref, side, shares, price |
| `E` | Order Executed | reduce the order by the executed shares |
| `C` | Executed with Price | as `E`; the print price may differ from the resting price |
| `X` | Order Cancel | reduce the order by the cancelled shares |
| `D` | Order Delete | remove the whole order |
| `U` | Order Replace | delete the old ref, then add a new ref with new price and shares (same symbol and side; time priority is lost) |
| `P` | Trade (non-cross) | execution against a hidden order: **no** book change |
| `S` | System Event | start and end of messages and of market hours |

Every share that is added later leaves through E, C, X, D or U, or is still
live at the end of the day. `itch_stats --validate` checks that share balance
for the whole day.

## How MoldUDP64 works

MoldUDP64 is NASDAQ's framing for sending a message stream over UDP:

```
 0           10                  18      20
 ┌───────────┬───────────────────┬───────┬─────────┬──────┬─────────┬───
 │ session   │ sequence number   │ count │ len(2)  │ msg  │ len(2)  │ msg ...
 │ 10 bytes  │ 8 bytes, BE       │ 2, BE │         │      │         │
 └───────────┴───────────────────┴───────┴─────────┴──────┴─────────┴───
```

- **Sequence number** = the number of the packet's *first* message. Message k
  in the packet has number `seq + k`, so every message is numbered.
- **count = 0** is a heartbeat: it carries the *next* expected sequence number,
  so a lost final packet is still detected. **count = 0xFFFF** is end of
  session.
- **Gap detection** (`SequenceTracker`):
  - `seq == expected`: deliver the messages.
  - `seq > expected`: a **gap** of `seq - expected` messages. Log it, count it,
    and continue from `seq`.
  - `seq + count <= expected`: a **duplicate**. Drop it.
  - The packet straddles `expected`: deliver only the new tail (partial
    overlap).
- The framing is validated **before** the expected sequence number moves, so a
  malformed packet can't make the handler skip messages it never processed.
- A production handler would request the missing range from a retransmission
  server, MoldUDP64's re-request protocol, and mark the affected books stale
  until it arrives. Here, gaps are logged and counted. `scripts/run_local.sh
  --drop-every N` checks that the handler's gap count matches exactly what the
  replayer dropped.
- Packets stay at **1400 bytes or less**, below the Ethernet MTU (1500 minus
  the IP and UDP headers), so they are never split into IP fragments. Losing one
  fragment would lose the whole datagram.

## Design decisions and trade-offs

### Parsing: packed structs + `memcpy`, static dispatch

- Each message layout is a `__attribute__((packed))` struct in `itch::wire`,
  with a `static_assert(sizeof == N)` checked against the spec, so a layout
  mistake fails to compile.
- Bytes are copied into the struct with `std::memcpy`, never with
  `reinterpret_cast<const uint64_t*>(buf)`. Reading through a cast pointer
  would break **strict aliasing** and could be a **misaligned load**, both
  undefined behaviour. A fixed-size `memcpy` compiles to the same plain loads.
- Decoded, host-order structs (`itch::AddOrder` and so on) go to the handler.
  The wire layer says *where the bytes are*; the decoded layer says *what they
  mean*.
- Handlers derive from `NullHandler` and redeclare only the `on_*` callbacks
  they need. Name hiding plus a template parameter gives compile-time dispatch:
  no vtable, no indirect branch, and inlining is possible.

### File input: `mmap`

- The file is mapped read-only with `MADV_SEQUENTIAL`, so the kernel reads
  ahead. Parsing works directly on the page-cache pages: zero copies, no
  `read()` buffer management, and messages that cross a buffer boundary can't
  happen.
- The trade-off: a page fault on first touch, which the benchmarks avoid by
  prefaulting the file and checking residency with `mincore`. Also, an 8 GB
  mapping needs a 64-bit address space.

### Price levels: a flat array window vs `std::map`

| | `std::map<Price, Level>` (ReferenceBook) | flat window (FastBook) |
|---|---|---|
| update a level | O(log n) tree walk, pointer chasing | one index computation, one memory access |
| new price | `malloc` a node | nothing (the slot exists) |
| best price | `begin()` | a tracked index, O(1) to read |
| level empties at the best | O(1) | walk to the next non-empty slot (usually a few steps) |
| prices far away | fine | don't fit, so they need a fallback |

- Each symbol and side has a window of **1024 levels** at the symbol's tick:
  $0.01 for prices ≥ $1, $0.0001 below.
- Prices outside the window, or off the tick grid, go to an **overflow
  `std::pmr::map`**. Its nodes come from a pool on a pre-allocated buffer, so
  there is no `malloc`.
- When an order outside the window **would become the new best price**, the
  window **re-centres** on the market: O(window), but rare. Using the overflow
  map alone would quietly push the touch onto the slow path once the price
  drifts. Re-centring alone can't handle a $0.01 stub quote.
- Invariant: a price lives in the window **if and only if**
  `window_index(price) >= 0`, so every lookup knows where to look.
- Window size is a measured trade-off. A bigger window means fewer overflow
  lookups but more memory per symbol and costlier re-centres. On the real
  file, 1024 levels was fastest; 256 and 4096 were both slower. See
  [results/optimizations.md](results/optimizations.md).

### Order table: open addressing

- The table maps order ref → `{locate, side, price, qty}`. It has a
  power-of-two capacity (2^24 slots, at most half full of live orders), **linear
  probing**, and **Fibonacci hashing**. Order refs are nearly sequential, so the
  hash multiplies by 2^64/φ and keeps the top bits.
- Probing is linear because it reads neighbouring slots in the same cache line;
  `std::unordered_map` chains through separately allocated nodes.
- A delete leaves a **tombstone**, because a lookup stops at the first empty
  slot and an emptied slot would break probe chains for keys stored after it.
  If the next slot is already empty, the slot can be marked empty instead.
- Tombstones lengthen probes, so once live entries plus tombstones reach 3/4 of
  capacity the table is rebuilt into a pre-allocated spare array, and the two
  arrays swap pointers. There are no allocations at any point. On the real day
  the table was never rebuilt.

### Memory: pre-allocate, then huge pages

- Everything is allocated in the constructor from `FastBookConfig`. Window
  pages are committed lazily per symbol on first use; the order table is
  prefaulted, so no page faults happen in the measured loop.
- The order table (384 MB) and the windows are backed by **2 MB transparent
  huge pages** (`HugeBuffer`: an `mmap` aligned to 2 MB plus
  `madvise(MADV_HUGEPAGE)`).
- With 4 KB pages, a random lookup in a 384 MB table almost always misses the
  TLB and pays a page-table walk. Huge pages cut cycles by 26% and raised
  throughput by 21%. perf profiles and rejected experiments (software prefetch,
  a smaller per-symbol struct, window sizes) are in
  [results/optimizations.md](results/optimizations.md).

### Network: `recvmmsg`, receive buffer, gap tracking

- **`recvmmsg`** fills up to 64 datagrams in **one system call**, which cuts
  the per-packet kernel entry cost. With `MSG_WAITFORONE`, it blocks for the
  first datagram and then returns whatever else is already queued, so batching
  never adds delay. The buffers are allocated once.
- **`SO_RCVBUF`** (8 MB requested) is the slack that absorbs bursts while the
  handler is busy. Linux caps it at `net.core.rmem_max` and reports twice the
  value set, because the reported size includes bookkeeping. Overflows show up
  as `RcvbufErrors` in `/proc/net/snmp`. That is how real losses are told apart
  from deliberate drops.
- `SO_REUSEADDR` lets several receivers bind the same group and port. Binding
  to the group address, rather than `INADDR_ANY`, filters out other groups on
  the same port.
- The replayer paces sends on a schedule (`sleep_until(start + n / rate)`), so
  timing errors don't accumulate. It sets `IP_MULTICAST_IF`, `IP_MULTICAST_LOOP`
  and `IP_MULTICAST_TTL` so that the test traffic stays on the machine.

### Correctness: an oracle plus differential testing

- `ReferenceBook` uses `std::map` and `std::unordered_map`: slow, but simple
  enough to check by reading it.
- FastBook must match it everywhere:
  - **typed GoogleTest suites** run the same scenarios against both books;
  - a **randomised differential test** runs thousands of generated messages per
    seed, including re-centres and overflow;
  - **`itch_diff`** replays the full trading day through both books and
    compares best bid/ask and top-5 depth for all 65,536 locates every 1 M
    messages.
- During development, a deliberately injected bug in `recenter` was caught by
  the randomised test at step 137.

## Build and test

Linux or WSL2, GCC with C++17 (tested with GCC 13), CMake 3.16 or newer, and
Python 3 for `tools/`. GoogleTest is fetched by CMake on first configure.

```bash
./scripts/build.sh release      # -O2 -march=native -DNDEBUG     -> build/release
./scripts/build.sh debug        # -O0 -g -fsanitize=address,undefined -> build/debug
./scripts/test.sh debug         # build + 99 unit tests under ASan/UBSan
./scripts/test.sh release
```

## Run

### Data and offline tools

NASDAQ publishes sample TotalView-ITCH 5.0 files at
<https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/>. They are not committed:
`data/` is gitignored.

```bash
./scripts/download_sample.sh                          # 12302019.NASDAQ_ITCH50 into data/ (resumable)
F=data/12302019.NASDAQ_ITCH50                         # tip: copy to ext4 on WSL, /mnt is slow
./build/release/itch_stats $F                         # count by type + parse throughput
./build/release/itch_stats $F --validate              # + order life-cycle and share balance checks
diff <(./build/release/itch_stats $F --counts) <(python3 tools/itch_count.py $F)   # independent cross-check
./build/release/itch_book $F AAPL MSFT                # final top-5 book (FastBook)
./build/release/itch_book $F AAPL MSFT --book reference
./build/release/itch_diff $F                          # FastBook == ReferenceBook over the whole day
```

### Network path on one machine

```bash
./scripts/run_local.sh                       # synthetic data, expect PASS
./scripts/run_local.sh --drop-every 7        # deliberate loss: handler GAPS must equal replayer DROPPED
./scripts/run_local.sh --file $F --limit 2000000 --symbol AAPL
```

Or by hand, in two terminals. Start the handler first: anything sent before it
joins the group is lost.

```bash
./build/release/itch_feed_handler --iface 127.0.0.1 --symbol AAPL
./build/release/itch_replayer $F --iface 127.0.0.1 --rate 200000 [--drop-every N]
```

How the traffic stays on loopback:

- **`IP_MULTICAST_IF`** (used here; no root needed): the replayer sends
  multicast out of `127.0.0.1`, and the handler joins the group on
  `127.0.0.1`. `IP_MULTICAST_LOOP=1` delivers the packets to local members.
  This works on WSL2 even though `lo` lacks the MULTICAST flag.
- **Alternative (root):**
  `sudo ip link set lo multicast on && sudo ip route add 239.0.0.0/8 dev lo`.

Above about 300k msg/s on loopback, the default `rmem_max` (about 208 KB) can
overflow the receive buffer, and the handler then reports gaps the replayer
didn't cause. Raise the limit with `sudo sysctl -w net.core.rmem_max=16777216`.

## Benchmarks

```bash
./scripts/bench.sh --file $F       # both books, first 50M messages, 5 runs, + network sweep, + plots
./scripts/profile.sh --file $F     # perf stat (IPC, cache and branch misses) + perf record hot functions
```

Methodology (recorded in `results/bench_info.txt` on every run):

- **Throughput:** parse plus book update from memory, no network. The input
  range is prefaulted and checked 100% resident with `mincore`. The result is
  messages divided by wall time.
- **Latency:** each book-update callback (A F E C X D U) is timed individually
  with `rdtsc`.
  - `lfence` and `rdtscp` keep the timed work between the two timestamps.
  - The TSC is calibrated against `steady_clock`.
  - The timer's own median overhead (about 54 ns) is subtracted.
  - Times go into a fixed-bucket log-linear histogram (about 1% relative
    error, no allocation in the loop).
  - Percentiles are reported as bucket upper edges, so they are never
    understated.
- A warm-up pass runs first. Then **5 runs** take place, with the two books
  interleaved so that drift affects both, and the **median** run is reported.
  The process is pinned to one core with `taskset`. The CPU governor is set to
  `performance` where possible; WSL2 doesn't expose it, and the script records
  that.
- **Network:** measured separately, end to end (replayer → loopback multicast
  → handler) at several target rates. The headline figure is the highest rate
  with zero gaps.

## Results

<!-- RESULTS-BODY -->

## Layout

| Path | Contents |
|---|---|
| `include/itch/` | headers: `endian.h`, `messages.h` (wire + decoded structs), `parser.h`, `mapped_file.h`, `book_types.h`, `reference_book.h`, `fast_book.h`, `order_table.h`, `huge_buffer.h`, `moldudp64.h`, `sequence_tracker.h`, `feed.h`, `udp.h`, `latency_histogram.h`, `book_compare.h` |
| `src/` | implementation, plus the `main()` of `itch_replayer`, `itch_feed_handler`, `itch_stats`, `itch_book`, `itch_diff` |
| `tests/` | GoogleTest, one `test_<module>.cpp` per module (99 tests) |
| `bench/` | `bench_books` (throughput + latency), `profile_book` (perf driver) |
| `scripts/` | `build.sh`, `test.sh`, `run_local.sh`, `bench.sh`, `profile.sh`, `download_sample.sh` |
| `tools/` | `itch_count.py` (independent counter), `make_synthetic.py`, `plot_latency.py` |
| `results/` | benchmark output, plots, `optimizations.md` |
| `data/` | ITCH files (gitignored) |

## Limitations

- **No gap recovery:** gaps are detected and counted, but there is no
  retransmission request and books aren't marked stale.
- **Single-threaded, one feed:**
  - one process handles one multicast group;
  - there is no A/B line arbitration;
  - there is no kernel bypass: no DPDK or ef_vi, and no busy-polling.
- Benchmarks run in a WSL2 VM on a laptop CPU, which adds noise to the tail
  and the max. Absolute numbers will differ on a tuned Linux server; the
  methodology and relative comparisons carry over.
- The book tracks levels and orders. It doesn't model auctions (cross
  messages), halts or MPID attribution.
