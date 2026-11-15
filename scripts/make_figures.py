#!/usr/bin/env python3
"""Render the figures for the case-study chapter from committed run records.

Design decisions, so they are not re-litigated by taste later:

**Form.** Each figure makes one claim. Latency against the pressure axis is a
line chart because the x-axis is ordered and the claim is about a trend;
attribution is a stacked bar because the claim is about composition; footprint
against tail latency is a scatter because the claim is about a trade-off
between two measures.

**Colour.** Four categorical hues taken in fixed order from a validated
palette -- blue, orange, aqua, yellow -- never cycled and never reassigned by
rank, so an allocator keeps its colour across every figure. The set was checked
with the palette validator rather than by eye: it passes the lightness band,
chroma floor, colourblind separation and normal-vision floor on the adjacent
pairlist that line and bar charts are judged against. Two of the four fall below
3:1 contrast on a white surface, which the validator flags as requiring relief,
so every series carries a direct label and a distinct marker shape. Identity is
therefore never carried by colour alone -- which also makes the figures readable
when printed in greyscale, as a submitted report may well be.

**Scale.** Latency axes are logarithmic. The quantity spans five orders of
magnitude and every claim about it is multiplicative; a linear axis would
compress the entire body of the distribution into the bottom pixel row.

**The noise floor is drawn, at the matching percentile.** Each latency figure
marks what an idle process produces *at the same percentile being plotted* --
not its maximum. Comparing a p99.9 against the worst of 200,000 idle clock
reads would declare the whole result unmeasurable; the honest comparison is
p99.9 against idle p99.9, which the pilot's figures clear by a factor of
thirty or more. For percentiles beyond those the calibration records, the idle
maximum is drawn as a bound and labelled as one.
"""

from __future__ import annotations

import argparse
import math
import statistics
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "orchestrator"))

try:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.ticker import FuncFormatter
except ImportError:
    sys.exit("matplotlib is required: python -m pip install matplotlib")

from atl import analyze, record as record_mod  # noqa: E402

# Fixed assignment, in palette order. An allocator keeps its colour and marker
# in every figure; a figure that omits one does not repaint the others.
SERIES = {
    "glibc":    ("#2a78d6", "o"),
    "jemalloc": ("#eb6834", "s"),
    "tcmalloc": ("#1baf7a", "^"),
    "mimalloc": ("#eda100", "D"),
}
ORDER = ["glibc", "jemalloc", "tcmalloc", "mimalloc"]

INK = "#0b0b0b"
INK_MUTED = "#52514e"
GRID = "#dcdcd8"
SURFACE = "#ffffff"


def style_axes(ax, xlabel: str, ylabel: str, title: str) -> None:
    ax.set_facecolor(SURFACE)
    ax.set_title(title, color=INK, fontsize=11, loc="left", pad=10)
    ax.set_xlabel(xlabel, color=INK_MUTED, fontsize=9.5)
    ax.set_ylabel(ylabel, color=INK_MUTED, fontsize=9.5)
    ax.tick_params(colors=INK_MUTED, labelsize=9)
    # Recessive grid and axes: the data should be the most prominent ink.
    ax.grid(True, which="major", color=GRID, linewidth=0.6, alpha=0.9)
    ax.grid(True, which="minor", color=GRID, linewidth=0.4, alpha=0.5)
    ax.set_axisbelow(True)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        ax.spines[side].set_color(GRID)


def ns_formatter(value, _pos) -> str:
    if value >= 1e9:
        return f"{value / 1e9:g} s"
    if value >= 1e6:
        return f"{value / 1e6:g} ms"
    if value >= 1e3:
        return f"{value / 1e3:g} µs"
    return f"{value:g} ns"


def draw_noise_floor(ax, floor_ns: float, label: str) -> None:
    """Shade what an idle process produces at the percentile being plotted."""
    if not floor_ns:
        return
    bottom = ax.get_ylim()[0]
    if floor_ns <= bottom:
        # The floor is off the bottom of the axis: the data clears it by more
        # than the plot shows. Extend the axis so the reader can see that.
        ax.set_ylim(floor_ns * 0.6, ax.get_ylim()[1])
        bottom = ax.get_ylim()[0]
    ax.axhspan(bottom, floor_ns, color="#f3f2ef", zorder=0)
    ax.axhline(floor_ns, color=INK_MUTED, linewidth=1.0, linestyle=(0, (4, 3)),
               zorder=1)
    ax.text(ax.get_xlim()[1], floor_ns, f"  {label}", va="center",
            ha="left", fontsize=8, color=INK_MUTED)


def label_minor_decades(ax) -> None:
    """Label intermediate log ticks only when there is room for them.

    A log axis writes its intermediate ticks as bare exponents, so they get a
    unit formatter. But across four decades there are thirty-odd of them and
    the labels collide into an unreadable stripe. Over a narrow range they are
    genuinely useful, so they are enabled by span rather than always or never.
    """
    lo, hi = ax.get_ylim()
    if lo <= 0:
        return
    decades = math.log10(hi / lo)
    if decades <= 2.2:
        ax.yaxis.set_minor_formatter(FuncFormatter(ns_formatter))
        ax.tick_params(axis="y", which="minor", labelsize=7.5)
    else:
        ax.yaxis.set_minor_formatter(plt.NullFormatter())


def place_labels(ax, labels) -> None:
    """Direct-label each series, pushed apart where lines converge.

    Lines that end close together produce labels that overlap, and an
    unreadable label is worse than none: the palette's contrast warning is
    relieved by these labels, so they have to stay legible. Positions are
    nudged in display space, where "overlapping" is actually defined, rather
    than in data space where a log axis makes the gap meaningless.
    """
    if not labels:
        return

    # Convert to display coordinates, separate, convert back.
    placed = []
    for y, x, name, colour in sorted(labels, key=lambda item: item[0]):
        _, py = ax.transData.transform((x, y))
        placed.append([py, x, y, name, colour])

    min_gap = 15.0  # points: one line of 9pt text plus breathing room
    for i in range(1, len(placed)):
        if placed[i][0] - placed[i - 1][0] < min_gap:
            placed[i][0] = placed[i - 1][0] + min_gap

    for py, x, y, name, colour in placed:
        _, data_y = ax.transData.inverted().transform((0, py))
        ax.annotate(name, (x, y), xytext=(x, data_y), textcoords="data",
                    ha="left", va="center", fontsize=9, color=colour,
                    fontweight="bold", zorder=4, annotation_clip=False,
                    xycoords="data")
        # Nudge the text clear of the final marker.
        ax.texts[-1].set_position((x - (ax.get_xlim()[0] - ax.get_xlim()[1]) * 0.015,
                                   data_y))


def cells_by_allocator(cells, predicate):
    out: dict[str, list] = {}
    for cell in cells:
        if predicate(cell):
            out.setdefault(cell.allocator, []).append(cell)
    return out


# ------------------------------------------------------------------ figures

def figure_pressure(cells, floor: dict, out: Path, quantile=0.999,
                    label="p99.9") -> bool:
    """Latency against the pressure axis, one line per allocator."""
    groups = cells_by_allocator(
        cells, lambda c: c.mu is not None and c.frag_intensity is None
    )
    if not groups:
        return False

    fig, ax = plt.subplots(figsize=(7.0, 4.2), dpi=200)
    fig.patch.set_facecolor(SURFACE)
    labels: list[tuple] = []

    for name in ORDER:
        group = groups.get(name)
        if not group:
            continue
        colour, marker = SERIES[name]
        points = []
        for cell in sorted(group, key=lambda c: c.mu, reverse=True):
            pooled = cell.pooled("malloc")
            if pooled and pooled.total:
                points.append((cell.mu, pooled.quantile(quantile)))
        if not points:
            continue
        xs = [p[0] for p in points]
        ys = [p[1] for p in points]
        ax.plot(xs, ys, color=colour, marker=marker, markersize=6,
                linewidth=2.0, markeredgecolor=SURFACE, markeredgewidth=1.2,
                label=name, zorder=3)
        labels.append((ys[-1], xs[-1], name, colour))

    ax.set_yscale("log")
    ax.yaxis.set_major_formatter(FuncFormatter(ns_formatter))
    ax.invert_xaxis()  # pressure increases to the right

    # Room on the right for the direct labels.
    lo, hi = ax.get_xlim()
    ax.set_xlim(lo, hi - (lo - hi) * 0.12)
    style_axes(
        ax,
        "memory limit as a multiple of the allocator's own unconstrained peak "
        "RSS  →  tighter",
        f"malloc latency, {label}",
        f"{label} allocation latency as the memory limit tightens",
    )
    floor_ns, floor_label = analyze.floor_for_quantile(floor, quantile)
    draw_noise_floor(ax, floor_ns, floor_label)
    label_minor_decades(ax)
    place_labels(ax, labels)
    ax.legend(frameon=False, fontsize=9, labelcolor=INK_MUTED, ncol=4,
              loc="upper left", bbox_to_anchor=(0, -0.18))
    fig.tight_layout()
    fig.savefig(out, bbox_inches="tight", facecolor=SURFACE)
    plt.close(fig)
    return True


def figure_divergence(cells, out: Path) -> bool:
    """How much more the tail separates allocators than the mean does."""
    by_mu: dict[float, list] = {}
    for cell in cells:
        if cell.frag_intensity is None:
            by_mu.setdefault(cell.mu, []).append(cell)

    points = []
    for mu, group in by_mu.items():
        d = analyze.divergence_at(group, quantile=0.999)
        if d and d.mean_spread:
            points.append((mu if mu is not None else None, d))
    points = [(mu, d) for mu, d in points if mu is not None]
    if len(points) < 2:
        return False
    points.sort(key=lambda p: -p[0])

    fig, ax = plt.subplots(figsize=(7.0, 3.8), dpi=200)
    fig.patch.set_facecolor(SURFACE)

    xs = [p[0] for p in points]
    ax.plot(xs, [p[1].tail_spread for p in points], color="#2a78d6",
            marker="o", linewidth=2.0, markersize=6,
            markeredgecolor=SURFACE, markeredgewidth=1.2, label="at p99.9")
    ax.plot(xs, [p[1].mean_spread for p in points], color="#eb6834",
            marker="s", linewidth=2.0, markersize=6,
            markeredgecolor=SURFACE, markeredgewidth=1.2, label="at the mean")
    ax.axhline(1.0, color=INK_MUTED, linewidth=1.0, linestyle=(0, (4, 3)))
    # Anchored to the axes, not to a data point: at the left it sat on top of
    # the very marks it was explaining.
    ax.annotate("1.0 = allocators indistinguishable", xy=(0.5, 1.0),
                xycoords=("axes fraction", "data"), xytext=(0, -14),
                textcoords="offset points", ha="center", va="top",
                fontsize=8, color=INK_MUTED)

    ax.annotate("at p99.9", (xs[-1], points[-1][1].tail_spread),
                textcoords="offset points", xytext=(-6, 9), ha="right",
                fontsize=9, color="#2a78d6", fontweight="bold")
    ax.annotate("at the mean", (xs[-1], points[-1][1].mean_spread),
                textcoords="offset points", xytext=(-8, 12), ha="right",
                fontsize=9, color="#eb6834", fontweight="bold")

    ax.invert_xaxis()
    style_axes(
        ax,
        "memory limit as a multiple of unconstrained peak RSS  →  tighter",
        "worst allocator ÷ best allocator",
        "The tail separates allocators that the mean cannot (H1)",
    )
    fig.tight_layout()
    fig.savefig(out, bbox_inches="tight", facecolor=SURFACE)
    plt.close(fig)
    return True


def figure_attribution(records, out: Path) -> bool:
    """What the above-floor outliers were doing, per allocator."""
    by_alloc: dict[str, list] = {}
    for rec in records:
        by_alloc.setdefault(rec.allocator, []).append(rec)

    names = [n for n in ORDER if n in by_alloc]
    if not names:
        return False

    # Mechanisms in a fixed order so a reader comparing two figures sees the
    # same band in the same place.
    mechanisms = list(analyze.MECHANISMS) + ["ambiguous", "unexplained"]
    band_colours = ["#2a78d6", "#eb6834", "#1baf7a", "#eda100",
                    "#e87ba4", "#6250d6", "#b9b8b2", "#7d7c77"]

    shares: dict[str, list[float]] = {m: [] for m in mechanisms}
    totals = []
    for name in names:
        att = analyze.attribute(by_alloc[name])
        attributable = max(att.attributable_events, 1)
        for m in analyze.MECHANISMS:
            shares[m].append(att.counts.get(m, 0) / attributable * 100)
        shares["ambiguous"].append(att.ambiguous / attributable * 100)
        shares["unexplained"].append(att.unexplained / attributable * 100)
        totals.append(att.attributable_events)

    fig, ax = plt.subplots(figsize=(7.0, 4.0), dpi=200)
    fig.patch.set_facecolor(SURFACE)

    bottoms = [0.0] * len(names)
    for mech, colour in zip(mechanisms, band_colours):
        values = shares[mech]
        if not any(values):
            continue
        ax.barh(names, values, left=bottoms, color=colour, height=0.6,
                label=mech.replace("_", " "),
                edgecolor=SURFACE, linewidth=2.0)  # 2px surface gap between fills
        for i, value in enumerate(values):
            if value >= 7:
                ax.text(bottoms[i] + value / 2, i, f"{value:.0f}%",
                        ha="center", va="center", fontsize=8.5, color="#ffffff",
                        fontweight="bold")
        bottoms = [b + v for b, v in zip(bottoms, values)]

    for i, total in enumerate(totals):
        ax.text(101, i, f"  n={total:,}", va="center", ha="left",
                fontsize=8.5, color=INK_MUTED)

    ax.set_xlim(0, 100)
    ax.invert_yaxis()
    style_axes(ax, "share of above-floor outliers", "",
               "What the slow allocations were doing (H3)")
    ax.grid(False, axis="y")
    ax.legend(frameon=False, fontsize=8.5, labelcolor=INK_MUTED, ncol=4,
              loc="upper left", bbox_to_anchor=(0, -0.12))
    fig.tight_layout()
    fig.savefig(out, bbox_inches="tight", facecolor=SURFACE)
    plt.close(fig)
    return True


def figure_tradeoff(cells, out: Path) -> bool:
    """Footprint against tail latency, unconstrained."""
    points = []
    for cell in cells:
        if cell.mu is not None or cell.frag_intensity is not None:
            continue
        pooled = cell.pooled("malloc")
        if not pooled or not pooled.total:
            continue
        rss = statistics.median(cell.peak_rss_kb()) / 1024
        points.append((cell.allocator, rss, pooled.quantile(0.999),
                       statistics.median(cell.throughput())))
    if len(points) < 2:
        return False

    fig, ax = plt.subplots(figsize=(6.4, 4.2), dpi=200)
    fig.patch.set_facecolor(SURFACE)

    for name, rss, tail, _rate in points:
        colour, marker = SERIES.get(name, ("#52514e", "o"))
        ax.scatter([rss], [tail], s=130, color=colour, marker=marker,
                   edgecolor=SURFACE, linewidth=2.0, zorder=3)
        # Every point is labelled, so identity never rests on colour -- which
        # is also what the palette validator's contrast warning requires.
        ax.annotate(name, (rss, tail), textcoords="offset points",
                    xytext=(10, 6), fontsize=9.5, color=INK, zorder=4)

    ax.set_yscale("log")
    ax.yaxis.set_major_formatter(FuncFormatter(ns_formatter))
    style_axes(ax, "peak resident set, MB", "malloc p99.9",
               "Footprint against tail latency, unconstrained")
    xs = [p[1] for p in points]
    ax.set_xlim(min(xs) * 0.9, max(xs) * 1.18)
    fig.tight_layout()
    fig.savefig(out, bbox_inches="tight", facecolor=SURFACE)
    plt.close(fig)
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", help="directory of run records")
    parser.add_argument("--out", default="docs/figures")
    args = parser.parse_args()

    records = [r for r in record_mod.load_all(args.results) if r.usable]
    if not records:
        print("no usable run records", file=sys.stderr)
        return 1

    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    cells = list(analyze.group_cells(records).values())
    floor = analyze.noise_floor(records)
    floor_ns = floor["worst_ns"] if floor.get("known") else 0

    made = []
    if figure_pressure(cells, floor, out_dir / "fig1-pressure-p999.png"):
        made.append("fig1-pressure-p999.png")
    if figure_pressure(cells, floor, out_dir / "fig2-pressure-p50.png",
                       quantile=0.5, label="p50"):
        made.append("fig2-pressure-p50.png")
    if figure_divergence(cells, out_dir / "fig3-divergence.png"):
        made.append("fig3-divergence.png")
    if figure_attribution(records, out_dir / "fig4-attribution.png"):
        made.append("fig4-attribution.png")
    if figure_tradeoff(cells, out_dir / "fig5-tradeoff.png"):
        made.append("fig5-tradeoff.png")

    print(f"{len(records)} usable records, {len(cells)} cells")
    for name in made:
        print(f"  wrote {out_dir / name}")
    if not made:
        print("  no figure had enough data", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
