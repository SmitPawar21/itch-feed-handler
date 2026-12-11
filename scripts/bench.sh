#!/usr/bin/env bash
# Reproducible benchmark run: build, pin, measure both books, measure the
# network path separately, record the machine, plot.
#
# Usage: scripts/bench.sh [--file ITCH_FILE] [--limit N] [--runs R] [--cpu C]
#                         [--net-limit N] [--skip-network] [--out DIR]
#   --file       default data/12302019.NASDAQ_ITCH50
#   --limit      messages measured by bench_books (default 50,000,000). The
#                range must fit in RAM next to the books; bench_books verifies
#                residency with mincore() and warns if it doesn't.
#   --runs       measured runs per book (default 5; median reported)
#   --cpu        core to pin bench_books / the feed handler to (default: last)
#   --net-limit  messages replayed per network-mode run (default 5,000,000)
#
# Writes DIR (default results/): system_info.txt, bench_info.txt, *.csv,
# bench_books.log, network.csv, *.png
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
file="$root/data/12302019.NASDAQ_ITCH50"
limit=50000000
runs=5
cpu=$(( $(nproc) - 1 ))
net_limit=5000000
network=1
out="$root/results"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --file)         file="$2"; shift 2 ;;
    --limit)        limit="$2"; shift 2 ;;
    --runs)         runs="$2"; shift 2 ;;
    --cpu)          cpu="$2"; shift 2 ;;
    --net-limit)    net_limit="$2"; shift 2 ;;
    --skip-network) network=0; shift ;;
    --out)          out="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[[ -f "$file" ]] || { echo "no data file: $file (run scripts/download_sample.sh)" >&2; exit 1; }
mkdir -p "$out"

echo "== build (release)"
"$root/scripts/build.sh" release > "$out/build.log" 2>&1 || { tail -20 "$out/build.log"; exit 1; }

echo "== CPU frequency governor"
gov="/sys/devices/system/cpu/cpu$cpu/cpufreq/scaling_governor"
if [[ -f "$gov" ]]; then
  before="$(cat "$gov")"
  if [[ "$before" == performance ]]; then
    governor="performance"
  elif echo performance | sudo -n tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor \
         > /dev/null 2>&1; then
    governor="performance (set by bench.sh; was $before)"
  else
    governor="$before (could NOT set performance: needs passwordless sudo)"
  fi
else
  governor="unavailable: no cpufreq in this kernel (VM/WSL2); the host's power settings control clocks"
fi
echo "   $governor"

echo "== system info"
{
  echo "date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "cpu: $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ *//')"
  echo "logical cpus: $(nproc)"
  echo "pinned: bench_books and feed handler on cpu $cpu, replayer on cpu $(( cpu - 2 )) (taskset)"
  echo "governor: $governor"
  echo "tsc: $(grep -m1 -o -w -E 'constant_tsc|nonstop_tsc' /proc/cpuinfo | sort -u | tr '\n' ' ')"
  echo "kernel: $(uname -sr)"
  if grep -qi microsoft /proc/version; then
    echo "virtualization: WSL2 (Hyper-V VM). taskset pins to a virtual CPU; the host scheduler can still move it."
  fi
  echo "memory: $(free -h | awk '/^Mem:/ {print $2}')"
  echo "compiler: $(g++ --version | head -1)"
  echo "cmake: $(cmake --version | head -1)"
  echo "build flags: $(grep -o '".*"' "$root/build/release/bench/build_flags.h" | tr -d '"')"
  echo "data file: $file ($(stat -c %s "$file") bytes)"
} > "$out/system_info.txt"
cat "$out/system_info.txt"

echo "== book benchmark (pinned to cpu $cpu)"
taskset -c "$cpu" "$root/build/release/bench/bench_books" "$file" \
    --limit "$limit" --runs "$runs" --out "$out" | tee "$out/bench_books.log"

if [[ "$network" == 1 ]]; then
  echo "== network mode (loopback multicast, $net_limit messages per run)"
  echo "target_rate,sent_messages,received_messages,gaps,missing_messages,handler_msgs_per_sec" \
      > "$out/network.csv"
  for rate in 250000 500000 1000000 2000000 0; do
    log="$(HANDLER_CPU="$cpu" REPLAYER_CPU=$(( cpu - 2 )) "$root/scripts/run_local.sh" \
             --file "$file" --limit "$net_limit" --rate "$rate" 2>&1 || true)"
    sent=$(sed -n 's/^replayer: sent \([0-9]*\) messages.*/\1/p' <<< "$log")
    recv=$(sed -n 's/^handler:  received \([0-9]*\) messages.*/\1/p' <<< "$log")
    gaps=$(sed -n 's/^handler:  received [0-9]* messages, \([0-9]*\) gaps.*/\1/p' <<< "$log")
    missing=$(sed -n 's/^handler: .*gaps (\([0-9]*\) messages missing).*/\1/p' <<< "$log")
    mps=$(sed -n 's/^messages: .* \([0-9]*\) msg\/s$/\1/p' <<< "$log")
    echo "$rate,$sent,$recv,$gaps,$missing,$mps" >> "$out/network.csv"
    echo "   target ${rate} msg/s: received $recv of $sent, gaps $gaps, handler rate $mps msg/s"
  done
fi

echo "== plots"
plot="$root/tools/plot_latency.py"
if python3 -c "import matplotlib" 2>/dev/null; then
  python3 "$plot" "$out"
elif command -v python.exe > /dev/null && python.exe -c "import matplotlib" 2>/dev/null; then
  # WSL: fall back to the Windows Python, which needs Windows-style paths.
  python.exe "$(wslpath -w "$plot")" "$(wslpath -w "$out")"
else
  echo "   matplotlib not found: pip install matplotlib, then: python3 tools/plot_latency.py $out"
fi
echo "== done: $out"
