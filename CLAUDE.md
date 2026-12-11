# CLAUDE.md

Guidance for Claude (and humans) working in this repository.

## Project

A low-latency **C++17 market data feed handler for NASDAQ TotalView-ITCH 5.0**.

Components:

1. **Replayer** (`itch_replayer`): reads a raw ITCH 5.0 file and publishes its
   messages over UDP multicast, wrapped in **MoldUDP64** packets.
2. **Feed handler** (`itch_feed_handler`): joins the multicast group, parses
   MoldUDP64 packets and the ITCH messages inside them, and **detects sequence gaps**.
3. **Order books**: builds a per-symbol **L3 (order-by-order) book** from the
   parsed Add / Execute / Cancel / Delete / Replace messages.

The owner of this repo is using it for interview preparation. **Every line must be
explainable in an interview.** Prefer the obvious solution over the clever one.

## Rules (non-negotiable)

### Language and build
- C++17 only. CMake is the only build system.
- Release: `g++ -O2 -march=native` (plus `-DNDEBUG`).
- Debug: `-O0 -g -fsanitize=address,undefined -fno-omit-frame-pointer`.
- Warnings: `-Wall -Wextra -Wpedantic -Wshadow`. Fix warnings; do not silence them.

### Hot path (receive → parse → book update)
- **No heap allocation**: no `new`, `make_unique`, growing `std::vector`,
  `std::string`, `std::map` or `std::unordered_map` inserts. Preallocate at startup
  (fixed-size arrays, pools, vectors that are `reserve`d once and never grow).
- **No exceptions**: don't throw, and don't call anything that can throw. Report errors
  with return values (`bool`, enum status codes).
- **No virtual calls** and **no `std::function`**: use plain functions, templates or
  a `switch` on the message type.
- Code outside the hot path (startup, config, CLI parsing, tools) may use normal C++.
- Exception: `ReferenceBook` (`reference_book.h`) is the slow, obviously-correct
  baseline built on `std::map`/`std::unordered_map`. It is a test oracle, never the
  production hot path; the fast book must produce identical results to it.
- `FastBook` is the production book. Any change to it must keep passing the typed
  tests (`tests/test_books.cpp`), the randomised differential test
  (`tests/test_fast_book.cpp`) and `itch_diff` on a real file.

### Wire format and endianness
- ITCH and MoldUDP64 are **big-endian**. Never assume host byte order.
  Convert every multi-byte field with the explicit helpers in
  `include/itch/endian.h` (`be16/32/64` for raw values, `load_be16/32/48/64` for
  reading straight from a buffer). Never `reinterpret_cast`
  a buffer to an integer pointer and dereference it.
- Message layouts may be described with packed structs (`__attribute__((packed))`)
  and checked with `static_assert(sizeof(...) == N)` against the spec.
- Read fields with `std::memcpy` (or through packed-struct member access) so there
  is **no unaligned-access or strict-aliasing UB**. Any such trick gets a comment
  explaining why it is safe.
- ITCH timestamps are 6-byte (48-bit) nanoseconds since midnight. Prices are
  4-byte fixed-point with 4 implied decimals: keep them as integers, never `double`.

### Testing
- Every module gets **GoogleTest** unit tests in `tests/`, fetched with CMake
  `FetchContent` (no system install needed).
- Tests build parsers' input from hand-written byte arrays so the expected
  big-endian layout is visible in the test.
- Run the Debug (sanitizer) build's tests before calling a task done.

### Style
- Simple and readable over clever. Short functions, descriptive names.
- Headers in `include/itch/*.h`, implementation in `src/*.cpp`. Namespace `itch`.
- Wire layouts live in `itch::wire` (packed, big-endian, parser-only); handlers get
  decoded host-order structs from `itch::`.
- Handlers are template parameters: derive from `itch::NullHandler` and redeclare
  only the `on_*` callbacks you need (static dispatch, no virtuals).
- Use `#pragma once`. Use fixed-width integer types (`std::uint32_t` etc.) for
  wire data.
- No new third-party dependencies without asking (GoogleTest is the exception).

### Workflow
- **After each task**, finish with:
  1. **What to test manually**: exact commands to run and what output to expect.
  2. **Concepts to understand**: the ideas behind the code the owner should be able
     to explain in an interview (e.g. why memcpy avoids UB, what a sequence gap is).

## Network path

- MoldUDP64 framing (`moldudp64.h`), sequence/gap tracking (`sequence_tracker.h`)
  and packet processing (`feed.h`) are pure functions of bytes: unit-test them
  without sockets. Socket setup lives only in `udp.h/.cpp` and the two mains.
- `scripts/run_local.sh --drop-every N` is the end-to-end gap test: the handler's
  `GAPS count/missing` must equal the replayer's `DROPPED packets/messages`.

## Benchmarks

- Only quote numbers produced by `scripts/bench.sh`, together with
  `results/system_info.txt` and `results/bench_info.txt`. Run on an idle machine.
- Never change what is timed without updating the methodology text in
  `bench/bench_books.cpp` (header comment and `bench_info.txt` output).

## Layout

```
include/itch/   public headers (namespace itch)
src/            implementation + the two executables' main() files
tests/          GoogleTest unit tests (one test_<module>.cpp per module)
tools/          Python helpers (generate sample ITCH files, inspect captures)
scripts/        Bash scripts: build, test, run
bench/          micro-benchmarks
data/           ITCH sample files (gitignored: large, never commit)
```

## Build and test

Development happens on **Linux (WSL Ubuntu here)**: the feed handler uses POSIX
sockets and multicast, and ASan/UBSan need a modern GCC. The native Windows MinGW
toolchain (GCC 6.3) is **not** supported.

```bash
./scripts/build.sh release      # -> build/release
./scripts/build.sh debug        # -> build/debug (ASan + UBSan)
./scripts/test.sh debug         # build + run all unit tests via ctest
```

Raw CMake equivalent:

```bash
cmake -S . -B build/debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build/debug -j
ctest --test-dir build/debug --output-on-failure
```

On this machine CMake lives at `~/.local/bin/cmake` inside WSL (user-local
install). From Windows, run commands through `wsl -e bash -lc '...'` with the
project at `/mnt/b/placement course/ITCH_feed_handler` (quote the path: it has a space).
