#!/usr/bin/env python3
"""Plot bench_books / bench.sh results as PNGs.

    python3 tools/plot_latency.py [RESULTS_DIR]        (default: results)

Reads   summary.csv, throughput_runs.csv, latency_hist_<book>.csv,
        network.csv (optional), system_info.txt (optional)
Writes  latency_percentiles.png  latency by percentile (CDF view, tail visible)
        latency_hist.png         distribution of per-update latency
        throughput.png           book throughput, median + every run
        network.png              end-to-end network-mode throughput (if measured)

Requires matplotlib (pip install matplotlib).
"""
import csv
import math
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")  # render to files, no display needed
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.ticker import FuncFormatter  # noqa: E402

# Colour follows the entity, never its rank (validated: tools/../dataviz palette check).
STYLE = {
    "fast": {"label": "Flat array (FastBook)", "color": "#257de0"},
    "reference": {"label": "std::map (ReferenceBook)", "color": "#f47230"},
}
INK, INK2, GRID, AXIS = "#191919", "#666666", "#e7e7e7", "#c2c2c2"

plt.rcParams.update({
    "figure.facecolor": "white", "axes.facecolor": "white",
    "axes.edgecolor": AXIS, "axes.labelcolor": INK2, "text.color": INK,
    "xtick.color": INK2, "ytick.color": INK2, "axes.grid": True,
    "grid.color": GRID, "grid.linewidth": 0.8, "font.size": 10,
    "axes.spines.top": False, "axes.spines.right": False, "legend.frameon": False,
})


def read_csv(path: Path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def caption(results: Path) -> str:
    info = results / "system_info.txt"
    if not info.exists():
        return ""
    fields = dict(line.split(": ", 1) for line in info.read_text().splitlines() if ": " in line)
    parts = [fields.get("cpu", "").strip(), fields.get("compiler", "").split(" (")[0]]
    if "virtualization" in fields:
        parts.append("WSL2 VM")
    return " · ".join(p for p in parts if p)


def ns_label(v, _pos=None) -> str:
    if v >= 1e6:
        return f"{v / 1e6:g} ms"
    if v >= 1e3:
        return f"{v / 1e3:g} µs"
    return f"{v:g} ns"


def load_hist(results: Path, book: str):
    """[(lower_ns, upper_ns, count)] for one book, or None."""
    path = results / f"latency_hist_{book}.csv"
    if not path.exists():
        return None
    return [(int(r["lower_ns"]), int(r["upper_ns"]), int(r["count"])) for r in read_csv(path)]


def finish(fig, ax, title: str, subtitle: str, cap: str, out: Path) -> None:
    ax.set_title(title, loc="left", fontsize=12, fontweight="bold", color=INK, pad=22)
    ax.text(0, 1.02, subtitle, transform=ax.transAxes, color=INK2, fontsize=9)
    if cap:
        fig.text(0.01, 0.01, cap, color=INK2, fontsize=8)
    fig.tight_layout(rect=(0, 0.03, 1, 1))
    fig.savefig(out, dpi=150)
    plt.close(fig)
    print(f"wrote {out}")


def plot_percentiles(results: Path, books, cap: str, n_msgs: str) -> None:
    # x = -log10(1 - p): 50% -> 0.3, 90% -> 1, 99% -> 2, 99.9% -> 3 ...
    # This stretches the tail, where the interesting differences are.
    fig, ax = plt.subplots(figsize=(7.5, 4.5))
    for book in books:
        hist = load_hist(results, book)
        if not hist:
            continue
        total = sum(c for _, _, c in hist)
        xs, ys, seen = [], [], 0
        for _, upper, count in hist:
            seen += count
            p = seen / total
            if p >= 1.0:
                p = 1 - 0.5 / total  # place the max just past the last finite percentile
            xs.append(-math.log10(1 - p))
            ys.append(max(upper, 1))
        style = STYLE[book]
        ax.step(xs, ys, where="post", color=style["color"], linewidth=2, label=style["label"])
        ax.annotate(style["label"], (xs[-1], ys[-1]), xytext=(4, 0), textcoords="offset points",
                    color=INK, fontsize=9, va="center")
    ticks = [50, 90, 99, 99.9, 99.99, 99.999, 99.9999]
    ax.set_xticks([-math.log10(1 - t / 100) for t in ticks])
    ax.set_xticklabels([f"{t:g}" for t in ticks])
    ax.set_xlim(left=0)
    ax.set_yscale("log")
    ax.yaxis.set_major_formatter(FuncFormatter(ns_label))
    ax.set_xlabel("percentile")
    ax.set_ylabel("latency per book update")
    ax.legend(loc="upper left")
    finish(fig, ax, "Book-update latency by percentile",
           f"Every A/F/E/C/X/D/U update over {n_msgs} messages, all runs merged; timer overhead subtracted",
           cap, results / "latency_percentiles.png")


def plot_histogram(results: Path, books, cap: str, n_msgs: str) -> None:
    # Re-bin the fine histogram into log-spaced bins so both peak and tail show.
    fig, ax = plt.subplots(figsize=(7.5, 4.5))
    edges = [10 ** (k / 20) for k in range(0, 20 * 7 + 1)]  # 1 ns .. 10 ms, 20 bins/decade
    for book in books:
        hist = load_hist(results, book)
        if not hist:
            continue
        total = sum(c for _, _, c in hist)
        share = [0.0] * (len(edges) - 1)
        for lower, upper, count in hist:
            mid = max((lower + upper) / 2, 1)
            k = min(int(math.log10(mid) * 20), len(share) - 1)
            share[k] += 100.0 * count / total
        style = STYLE[book]
        ax.stairs(share, edges, color=style["color"], linewidth=2, label=style["label"])
        peak = max(range(len(share)), key=share.__getitem__)
        ax.annotate(style["label"], (math.sqrt(edges[peak] * edges[peak + 1]), share[peak]),
                    xytext=(6, 4), textcoords="offset points", color=INK, fontsize=9)
    ax.set_xscale("log")
    ax.set_xlim(10, 1e5)
    ax.set_ylim(bottom=0)
    ax.xaxis.set_major_formatter(FuncFormatter(ns_label))
    ax.set_xlabel("latency per book update (log scale; tail beyond 100 µs not shown)")
    ax.set_ylabel("share of updates (%)")
    ax.legend(loc="upper right")
    finish(fig, ax, "Distribution of book-update latency",
           f"{n_msgs} messages, all runs merged, 20 bins per decade", cap,
           results / "latency_hist.png")


def plot_throughput(results: Path, books, cap: str, n_msgs: str, runs: str) -> None:
    rows = read_csv(results / "throughput_runs.csv")
    summary = {r["book"]: float(r["msgs_per_sec"]) for r in read_csv(results / "summary.csv")}
    fig, ax = plt.subplots(figsize=(7.5, 2.8))
    for i, book in enumerate(books):
        style = STYLE[book]
        median = summary[book] / 1e6
        ax.barh(i, median, height=0.55, color=style["color"])
        per_run = [float(r["msgs_per_sec"]) / 1e6 for r in rows if r["book"] == book]
        ax.scatter(per_run, [i] * len(per_run), s=18, color=INK, zorder=3)
        ax.text(max(per_run + [median]) * 1.02, i, f"{median:.2f} M msg/s", va="center",
                color=INK, fontsize=10)
    ax.set_yticks(range(len(books)))
    ax.set_yticklabels([STYLE[b]["label"] for b in books])
    ax.invert_yaxis()
    ax.set_xlim(0, max(summary.values()) / 1e6 * 1.3)
    ax.set_xlabel("million messages per second (parse + book update, no network)")
    ax.grid(axis="y", visible=False)
    finish(fig, ax, "Replay throughput by book",
           f"Bars: median of {runs} runs over {n_msgs} messages; dots: each run", cap,
           results / "throughput.png")


def plot_network(results: Path, cap: str) -> None:
    path = results / "network.csv"
    if not path.exists():
        return
    rows = read_csv(path)
    fig, ax = plt.subplots(figsize=(7.5, 3.2))
    labels = [("max" if r["target_rate"] == "0" else f"{int(r['target_rate']) / 1e6:g} M")
              for r in rows]
    values = [float(r["handler_msgs_per_sec"]) / 1e6 for r in rows]
    ax.bar(range(len(rows)), values, width=0.6, color=STYLE["fast"]["color"])
    for i, r in enumerate(rows):
        gaps = int(r["gaps"])
        note = "no loss" if gaps == 0 else f"{gaps} gaps, {int(r['missing_messages']):,} lost"
        ax.text(i, values[i], f"{values[i]:.2f}\n{note}", ha="center", va="bottom",
                color=INK, fontsize=8)
    ax.set_xticks(range(len(rows)))
    ax.set_xticklabels(labels)
    ax.set_ylim(0, max(values) * 1.35)
    ax.set_xlabel("replayer target rate (messages/s)")
    ax.set_ylabel("M msg/s received")
    ax.grid(axis="x", visible=False)
    finish(fig, ax, "End-to-end network mode: replayer -> multicast -> feed handler",
           "Loopback on one machine; handler's received rate, first to last packet", cap,
           results / "network.png")


def main() -> int:
    results = Path(sys.argv[1] if len(sys.argv) > 1 else "results")
    summary = read_csv(results / "summary.csv")
    books = [r["book"] for r in summary]
    n_msgs = f"{int(summary[0]['messages']):,}"
    runs = str(len([r for r in read_csv(results / "throughput_runs.csv") if r["book"] == books[0]]))
    cap = caption(results)
    plot_percentiles(results, books, cap, n_msgs)
    plot_histogram(results, books, cap, n_msgs)
    plot_throughput(results, books, cap, n_msgs, runs)
    plot_network(results, cap)
    return 0


if __name__ == "__main__":
    sys.exit(main())
