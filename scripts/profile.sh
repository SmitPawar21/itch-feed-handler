#!/usr/bin/env bash
# Profile one book with perf: counters (perf stat) and hot functions (perf record).
#
# Usage: scripts/profile.sh [--book fast|reference] [--file F] [--limit N] [--out DIR]
# Counters are gated to the replay loop via perf's control FIFO (see
# bench/profile_book.cpp). Needs perf on PATH and kernel.perf_event_paranoid <= 2
# (user-space events of your own process).
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
book=fast
file="$HOME/itch_data/12302019.NASDAQ_ITCH50"
limit=50000000
out="$root/results/profile"
cpu=$(( $(nproc) - 1 ))
while [[ $# -gt 0 ]]; do
  case "$1" in
    --book)  book="$2"; shift 2 ;;
    --file)  file="$2"; shift 2 ;;
    --limit) limit="$2"; shift 2 ;;
    --out)   out="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
mkdir -p "$out"
exe="$root/build/release/bench/profile_book"
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
mkfifo "$work/ctl"

# :u = user space only (all an unprivileged user may count at paranoid=2).
events=cycles:u,instructions:u,branch-instructions:u,branch-misses:u,cache-references:u,cache-misses:u,stalled-cycles-frontend:u
echo "== perf stat ($book, $limit messages, 3 passes, pinned to cpu $cpu)"
PERF_CTL_FIFO="$work/ctl" taskset -c "$cpu" perf stat -D -1 --control "fifo:$work/ctl" \
    -e "$events" -- "$exe" "$file" --book "$book" --limit "$limit" --passes 3 \
    2> "$out/stat_$book.txt"
cat "$out/stat_$book.txt"

echo "== perf record ($book): hottest functions"
PERF_CTL_FIFO="$work/ctl" taskset -c "$cpu" perf record -D -1 --control "fifo:$work/ctl" \
    -e cycles:u -F 2000 -o "$out/perf_$book.data" -- \
    "$exe" "$file" --book "$book" --limit "$limit" --passes 1 > /dev/null 2>&1
perf report -i "$out/perf_$book.data" --no-children --stdio --percent-limit 1.5 \
    --sort symbol 2> /dev/null | grep -v "^$" | grep -v "^#" | head -40 | tee "$out/hot_$book.txt"
