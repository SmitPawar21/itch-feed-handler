# FastBook optimisation log

How FastBook was profiled, what was tried, and what was kept. Every "kept" change
passed the unit tests (Debug with ASan/UBSan and Release) and a full-day
`itch_diff` against ReferenceBook before its numbers were recorded.

## Setup

| | |
|---|---|
| CPU | AMD Ryzen 7 5700U (Zen 2: 32 KB L1d, 512 KB L2 per core, 4 MB L3 per CCX) |
| OS | WSL2 (Ubuntu) on Windows 11. A VM: no CPU-governor control, perf counters are user-space only (`:u`) |
| Build | Release: `g++ -O2 -march=native -DNDEBUG` |
| Data | `12302019.NASDAQ_ITCH50` (NASDAQ, 30 Dec 2019), first 50,000,000 messages, file on ext4, fully in page cache |
| Benchmark | `bench_books --book fast --limit 50000000 --runs 5`, pinned with `taskset -c 15`. Median of 5 runs after a warm-up |
| Profile | `scripts/profile.sh --book fast --limit 50000000` (perf stat over 3 passes, perf record over 1). Counters are enabled only around the replay loop |

The raw results for each step are in `results/opt/<step>/` (CSV files plus
`bench_info.txt`), and the profiles are in `results/profile/<step>/`.

**About `max`:** the worst single message (a few ms up to 120 ms) varies widely
between runs and does not follow any code change. A diagnostic run showed that
the slowest calls do no re-centring and no unusual work, so they are VM and
page-fault noise. The comparisons below therefore use throughput, p50, p90, p99
and p99.9, not max.

## 1. Baseline profile

`perf stat`, FastBook, 3 passes × 50M messages:

| counter | total | per message |
|---|---|---|
| cycles | 127.5 G | 850 |
| instructions | 45.6 G | 304 |
| **IPC** | **0.36** | |
| cache misses / references | 1.16 G / 2.77 G (**42%**) | **7.8 misses** |
| branch misses | 3.50% of branches | 2.1 |
| frontend stall cycles | 6.1% | |

The CPU can retire about 4 instructions per cycle, but it averages 0.36. The
book does little work per message (about 300 instructions) and spends most of
its time **waiting for memory**. The branch-miss rate is not the problem, and
neither is the frontend (instruction fetch).

`perf record` (cycles), hottest functions:

| function | % of cycles | where inside (perf annotate) |
|---|---|---|
| `FastBook::add` | 30.0% | 95% on the instruction right after loading the order-table slot's `state`: a **cache miss in the hash table** (the probe for a new ref) |
| `FastBook::level_remove` | 25.0% | 48% on loading the price `Level` from the window, 26% on `mov 0x18(%rax)` = `std::map` node traversal (**overflow map**) |
| `FastBook::remove` | 23.1% | the order-table slot load (`find` for a D/U message) |
| `FastBook::level_add` | 5.8% | |
| `FastBook::on_order_replace` | 3.3% | |
| `decode(OrderDelete)`, `reduce`, `parse_message` | 1.5–1.7% each | |

The parser shows up at only a few percent. Almost all of the time goes to three
random memory accesses per message: the **order-table slot** (a 384 MB table:
2^24 slots × 24 B), the **price level** in a symbol's window, and occasionally
the **overflow map**.

FastBook counters over the 50M messages: peak of 1.73 M live orders, 40,663
re-centres, and 2.44 M overflow adds (9.1% of adds). The table was never
rebuilt.

## 2. Proposals, ranked by expected impact

1. **Prefetch the order-table slot a few messages ahead.** It targets the
   biggest stall (add + remove, about 53% of cycles). The parser knows the
   order ref of the next messages before the book needs them.
2. **Back the big arrays with 2 MB huge pages.** The order table and the window
   storage are hundreds of MB, accessed at random. With 4 KB pages that is
   about 98,000 pages for the table alone, while the second-level TLB holds about
   2,000 translations. So nearly every lookup also pays a page-table walk, which
   can miss the cache too. 2 MB pages cover 512 times more memory per TLB entry.
3. **Cut the overflow-map traffic** (26% of `level_remove`) by sizing the price
   window differently.

## 3. Results

| step | msgs/s (median) | p50 | p90 | p99 | p99.9 | verdict |
|---|---|---|---|---|---|---|
| 0. baseline | 1,912,262 | 445 ns | 901 ns | 2,619 ns | 7,999 ns | |
| 1. prefetch order slot (8 msgs ahead) | 1,845,023 | 456 ns | 933 ns | 2,789 ns | 33,399 ns | **rejected** |
| 2. huge pages (`MADV_HUGEPAGE`) | **2,309,265** | **325 ns** | **738 ns** | 2,659 ns | **6,969 ns** | **kept** |
| 3a. window size sweep | see below | | | | | **rejected** (1024 stays) |
| 3b. 16-byte hot symbol state | 2,284,238 | 325 ns | 705 ns | 2,779 ns | 6,599 ns | **rejected** (no measurable gain) |

**Net change: +20.8% throughput, p50 −27%, p90 −18%, p99.9 −13%. p99 is
unchanged (within noise).**

Throughput per run (M msg/s):

| step | run 1 | run 2 | run 3 | run 4 | run 5 |
|---|---|---|---|---|---|
| 0. baseline | 1.818 | 1.873 | 1.955 | 1.912 | 1.964 |
| 1. prefetch | 1.841 | 1.836 | 1.877 | 1.845 | 1.868 |
| 2. huge pages | 2.207 | 2.387 | 2.309 | 2.243 | 2.358 |
| 3b. hot symbol state | 2.237 | 2.284 | 2.360 | 2.316 | 1.761 |

How to judge "measurably helps": the slowest huge-pages run (2.207) is faster
than the fastest baseline run (1.964). By contrast, the hot-symbol-state runs
overlap the huge-pages runs almost completely.

### Step 1: software prefetch (rejected)

`parse_buffer` ran a second cursor 8 messages ahead and called
`handler.prefetch(msg)`. FastBook read the order ref from the raw bytes and ran
`__builtin_prefetch(&slots_[home_slot(ref)])`.

- Throughput fell 3.5% and p99.9 got much worse.
- Re-profiling showed that the IPC rose a little (0.36 → 0.45) and the miss
  rate fell (42% → 37%). But `add` still spent 96.5% of its samples on the same
  instruction after the slot load, so the prefetch did not hide the stall it was
  aimed at.
- Likely reasons:
  - With 4 KB pages, a prefetch that misses the TLB still has to do the page
    walk, which competes with the demand loads.
  - The look-ahead cursor adds work to every message: a second length read and a
    second message-type switch.
  - The 24-byte slots sometimes cross a cache line, and linear probing reads
    past the first slot.
- It was reverted completely, because a change that only makes code harder to
  explain doesn't belong here. A saved copy of the code exists, and it would be
  worth retrying on top of huge pages.

### Step 2: transparent huge pages (kept)

- New `include/itch/huge_buffer.h`: `HugeBuffer<T>` maps anonymous memory with
  `mmap`, aligns the start to 2 MB, and calls `madvise(MADV_HUGEPAGE)`. This
  machine's THP mode is `madvise`, so only memory that asks gets huge pages.
- `OrderTable` (both the live array and the spare array) and the FastBook window
  storage use it.
- The order table is prefaulted in its constructor, as `vector::resize` did
  before, so page faults stay out of the measured loop. The windows are still
  committed lazily per symbol.
- Check that it took effect: `AnonHugePages` in `/proc/meminfo` rose from 0 to
  about 680 MB during the benchmark.
- Correctness: `itch_diff` on the full day returned **IDENTICAL** for 268,744,780
  messages (269 checkpoints × 65,536 locates × top 5). Unit tests: 99/99 in
  Debug and Release.

perf after the change (same workload):

| counter | baseline | huge pages |
|---|---|---|
| cycles | 127.5 G | **94.4 G (−26%)** |
| instructions | 45.6 G | 45.9 G |
| IPC | 0.36 | **0.49** |
| cache misses | 1.16 G (42%) | 0.97 G (40%) |
| branch misses | 3.50% | 3.38% |

The program executes the same instructions but waits less: the stalls that went
away were TLB misses and page walks. The hot-function profile is now
`level_remove` 27.2%, `add` 26.8%, `remove` 20.9%, `level_add` 6.2%.

### Step 3a: window size (rejected, a config experiment)

The 26% of `level_remove` spent in `std::map` suggested a wider window, so that
fewer prices land in the overflow map. The sweep used
`profile_book --levels L --passes 2` on the huge-pages build:

| levels per side | overflow adds (% of adds) | re-centres | M msg/s |
|---|---|---|---|
| 256 | 16.3% | 108,221 | 2.08 |
| 512 | 12.9% | 60,312 | 2.04 |
| **1024** (default) | 9.1% | 40,663 | **2.27–2.35** |
| 2048 | 5.7% | 29,107 | 2.27 |
| 4096 | 2.7% | 17,207 | 1.81 |

A wider window cuts the overflow traffic but spreads each symbol's levels over
more memory. Re-centring also costs O(window). Past 1024 the extra cache and TLB
misses outweigh the map lookups saved. The trade-off has a sweet spot, and the
existing default sits on it, so nothing changed. `profile_book --levels` was
kept as a tool.

### Step 3b: 16-byte hot symbol state (rejected)

- `SymbolState` was about 150 bytes (two inline `pmr::map`s), so the array was
  2.5 MB, which doesn't fit in the 512 KB L2.
- The change: split it into a 16-byte hot part (`base`, `tick`, `best_bid`,
  `best_ask`), compute the window pointers from the locate, and move the
  overflow maps into a parallel cold array.
- It passed all tests, but measured 2.284 M msg/s against 2.309 M msg/s, with
  the same p50 and overlapping run ranges. So it was reverted.
- Why it didn't help: only about 8,900 symbols are active, and the hot fields
  already sat in the first 40 bytes of each entry, so the working set was small
  and stayed warm.
- The 18.5% that perf charged to the `s.base` load is most likely the
  dependency on the order-table miss: `&symbols_[order->locate]` can't be
  computed until the order slot arrives, so the stall shows up there.

## 4. What still dominates (after step 2), and next ideas

About 70% of cycles still wait on two dependent random loads per message: the
order-table slot, then the price level. Ideas not tried yet:

- **Retry the prefetch on top of huge pages.** The page-walk cost that likely
  defeated it is now gone.
- **Smaller order slot:** make it 16 B, or align it to 32 B so it never
  crosses a cache line.
- **A sorted vector or a second flat tier** in place of `std::map` for overflow
  levels.

## Caveats

- Single machine, WSL2 VM, laptop CPU without frequency control. Absolute
  numbers will differ elsewhere; the relative changes are what this log shows.
- These are optimisation-step numbers. Numbers for a resume come from
  `scripts/bench.sh` (both books, with `system_info.txt` and `bench_info.txt`),
  run on an idle machine.
- The host went to sleep during one run of the first huge-pages benchmark (a
  42 s run). That set was thrown away and the benchmark rerun. The numbers
  above are from the clean rerun.
