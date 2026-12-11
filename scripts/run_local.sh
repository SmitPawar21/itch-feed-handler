#!/usr/bin/env bash
# Run the replayer and the feed handler together on this machine over loopback
# multicast, then check the handler saw exactly what the replayer sent.
#
# Usage: scripts/run_local.sh [--file ITCH_FILE] [--drop-every N] [--rate MSGS_PER_SEC]
#                             [--limit N] [--symbol SYM]...
#   Without --file, a synthetic file is generated (tools/make_synthetic.py).
#   With --drop-every N, the replayer skips every Nth packet and the script
#   checks that the handler reports EXACTLY those gaps.
#
# Exit status 0 = PASS, 1 = FAIL. Uses build/release; BUILD=debug uses the
# sanitizer build instead (run at a lower --rate: it is much slower).
#
# Default rate is 200k msg/s: faster local runs can overflow the socket receive
# buffer, which Linux caps at net.core.rmem_max (only ~416 KB by default). Losses
# then show up as extra gaps and in /proc/net/snmp "Udp: RcvbufErrors".
# To allow the handler's requested 8 MiB:  sudo sysctl -w net.core.rmem_max=16777216
#
# HANDLER_CPU / REPLAYER_CPU: if set, pin that process to that core (taskset).
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
bin="$root/build/${BUILD:-release}"
file=""
drop_every=0
rate=200000
limit=0
symbols=()
group=239.1.1.1
port=30001
iface=127.0.0.1

while [[ $# -gt 0 ]]; do
  case "$1" in
    --file)       file="$2"; shift 2 ;;
    --drop-every) drop_every="$2"; shift 2 ;;
    --rate)       rate="$2"; shift 2 ;;
    --limit)      limit="$2"; shift 2 ;;
    --symbol)     symbols+=(--symbol "$2"); shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

for exe in itch_replayer itch_feed_handler; do
  [[ -x "$bin/$exe" ]] || { echo "missing $bin/$exe: run scripts/build.sh release" >&2; exit 1; }
done

work="$(mktemp -d)"
handler_pid=""
cleanup() {
  [[ -n "$handler_pid" ]] && kill "$handler_pid" 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

if [[ -z "$file" ]]; then
  file="$work/synthetic.itch"
  python3 "$root/tools/make_synthetic.py" "$file" 100000
fi

# 1. Start the feed handler in the background and wait until it has joined the
#    group: anything sent before the join would simply never reach it.
pin_handler=(); pin_replayer=()
[[ -n "${HANDLER_CPU:-}" ]] && pin_handler=(taskset -c "$HANDLER_CPU")
[[ -n "${REPLAYER_CPU:-}" ]] && pin_replayer=(taskset -c "$REPLAYER_CPU")
${pin_handler[@]+"${pin_handler[@]}"} "$bin/itch_feed_handler" --group "$group" --port "$port" --iface "$iface" \
    ${symbols[@]+"${symbols[@]}"} > "$work/handler.log" 2>&1 &
handler_pid=$!
for _ in $(seq 1 200); do
  grep -q '^READY' "$work/handler.log" && break
  kill -0 "$handler_pid" 2>/dev/null || { cat "$work/handler.log"; exit 1; }
  sleep 0.05
done
grep -q '^READY' "$work/handler.log" || { echo "feed handler never became ready" >&2; exit 1; }

# 2. Replay. The replayer ends with an end-of-session packet, which makes the
#    handler exit on its own.
${pin_replayer[@]+"${pin_replayer[@]}"} "$bin/itch_replayer" "$file" --group "$group" --port "$port" --iface "$iface" \
    --rate "$rate" --limit "$limit" --drop-every "$drop_every" | tee "$work/replayer.log"

wait "$handler_pid" || true
handler_pid=""
echo "---- feed handler ----"
cat "$work/handler.log"

# 3. Compare the machine-readable summary lines.
field() {  # field LOGFILE PREFIX NAME  ->  value of NAME=... on the line starting with PREFIX
  grep "^$2 " "$1" | tr ' ' '\n' | grep "^$3=" | cut -d= -f2
}
sent_msgs=$(field "$work/replayer.log" SENT messages)
dropped_pkts=$(field "$work/replayer.log" DROPPED packets)
dropped_msgs=$(field "$work/replayer.log" DROPPED messages)
recv_msgs=$(field "$work/handler.log" RECEIVED messages)
gaps=$(field "$work/handler.log" GAPS count)
missing=$(field "$work/handler.log" GAPS missing)

echo "---- check ----"
echo "replayer: sent $sent_msgs messages, dropped $dropped_pkts packets ($dropped_msgs messages)"
echo "handler:  received $recv_msgs messages, $gaps gaps ($missing messages missing)"
# Each dropped packet is one gap (with N >= 2 two drops are never adjacent).
if [[ "$recv_msgs" == "$sent_msgs" && "$gaps" == "$dropped_pkts" && "$missing" == "$dropped_msgs" ]]; then
  echo "PASS"
else
  echo "FAIL (if gaps exceed the deliberate drops, the kernel dropped packets too: lower --rate)"
  exit 1
fi
