#!/usr/bin/env python3
"""Emit the case-study tables as Markdown, straight from the run records.

The chapter embeds the output of this script rather than numbers typed by
hand. That is the point: a figure quoted in prose and a figure in a table can
drift apart, and the one that gets noticed is whichever a marker happens to
check. Here there is one source.

Each table answers one hypothesis, and each prints what would falsify it
alongside what was measured, so a reader can see the test rather than take the
verdict.

Usage:
    python scripts/make_tables.py results/pilot > docs/tables.md

    # The bare-metal campaign, with mimalloc's cells replaced by the rerun
    # against the version the WSL2 pilot used:
    python scripts/make_tables.py results/native-debian/pilot \
        results/native-debian-mimalloc-2.1.2/pilot
"""

from __future__ import annotations

import argparse
import json
import statistics
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "orchestrator"))

from atl import analyze, record as record_mod  # noqa: E402

ORDER = ["glibc", "jemalloc", "tcmalloc", "mimalloc"]


def ns(value) -> str:
    """Latency in whichever unit keeps it readable."""
    if value is None:
        return "-"
    value = float(value)
    if value >= 1e9:
        return f"{value / 1e9:.2f} s"
    if value >= 1e6:
        return f"{value / 1e6:.2f} ms"
    if value >= 1e3:
        return f"{value / 1e3:.2f} µs"
    return f"{value:.0f} ns"


def table(headers, rows) -> str:
    out = ["| " + " | ".join(headers) + " |",
           "|" + "|".join("---" for _ in headers) + "|"]
    for row in rows:
        out.append("| " + " | ".join(str(c) for c in row) + " |")
    return "\n".join(out)


def sort_key(cell):
    return (ORDER.index(cell.allocator) if cell.allocator in ORDER else 99,
            -(cell.mu if cell.mu is not None else 9e9),
            cell.frag_intensity if cell.frag_intensity is not None else -1,
            cell.threads)


# ------------------------------------------------------------------ sections

def section_environment(records) -> str:
    rec = records[0]
    env = rec.raw.get("environment", {})
    floor = analyze.noise_floor(records)

    lines = ["## Platform", "", table(
        ["Property", "Value"],
        [
            ["Kernel", env.get("kernel_release", "?")],
            ["Virtualised", "yes (WSL2)" if env.get("is_wsl") else "no"],
            ["CPU", env.get("cpu_model", "?")],
            ["Cores", env.get("cpu_count", "?")],
            ["Transparent hugepages", env.get("thp_enabled", "?")],
            ["Frequency governor", env.get("scaling_governor") or "not exposed"],
            ["cgroup", rec.cgroup_version],
            ["Runs analysed", len(records)],
        ])]

    if floor.get("known"):
        lines += ["", "### Instrument noise floor", "",
                  "Back-to-back clock reads with no work between them, measured "
                  "at the start of every run. A percentile of the workload is "
                  "only meaningful against the same percentile here.", "",
                  table(["Idle clock-pair", "Value"],
                        [["median", ns(floor["median_ns"])],
                         ["p99", ns(floor.get("p99_ns"))],
                         ["p99.9", ns(floor["p999_ns"])],
                         ["worst single sample", ns(floor["worst_ns"])]])]
    return "\n".join(lines)


def section_baseline(cells) -> str:
    """P0: the reference ranking, and the harness-validation check."""
    rows = []
    for cell in sorted([c for c in cells
                        if c.mu is None and c.frag_intensity is None
                        and c.threads == 4 and c.cross_thread_free == 0],
                       key=sort_key):
        pooled = cell.pooled("malloc")
        if not pooled:
            continue
        rows.append([
            cell.allocator, cell.reps, f"{pooled.total:,}",
            ns(pooled.mean), ns(pooled.quantile(0.5)), ns(pooled.quantile(0.99)),
            ns(pooled.quantile(0.999)), ns(pooled.quantile(0.9999)),
            f"{statistics.median(cell.throughput()) / 1e6:.1f}M",
            f"{statistics.median(cell.peak_rss_kb()) / 1024:.0f} MB",
        ])
    if not rows:
        return ""
    return "\n".join([
        "## P0: unconstrained baseline, clean heap", "",
        "The conditions the published literature measures in. No hypothesis is "
        "tested here; this is the reference ranking the rank-stability test is "
        "judged against, and a check that the harness reproduces known "
        "behaviour.", "",
        table(["Allocator", "reps", "samples", "mean", "p50", "p99", "p99.9",
               "p99.99", "ops/s", "peak RSS"], rows)])


def section_pressure(cells) -> str:
    """P1: latency against the pressure axis (H1)."""
    rows = []
    for cell in sorted([c for c in cells
                        if c.mu is not None and c.frag_intensity is None],
                       key=sort_key):
        pooled = cell.pooled("malloc")
        if not pooled:
            continue
        p999 = cell.per_rep_quantile(0.999, "malloc")
        spread = analyze.summarise(p999) if p999 else None
        rows.append([
            cell.allocator, f"{cell.mu:.2f}", cell.reps,
            ns(pooled.mean), ns(pooled.quantile(0.5)), ns(pooled.quantile(0.99)),
            ns(pooled.quantile(0.999)), ns(pooled.quantile(0.9999)),
            f"{spread.relative_range * 100:.0f}%" if spread else "-",
            f"{statistics.median(cell.throughput()) / 1e6:.1f}M",
        ])
    if not rows:
        return ""
    return "\n".join([
        "## P1: the pressure sweep (H1)", "",
        "`mu` is the memory limit as a multiple of that allocator's own "
        "unconstrained peak resident set, so every allocator is squeezed by the "
        "same proportion of its own appetite. The range column is the observed "
        "spread of p99.9 across repetitions, as a fraction of their median: it "
        "bounds how large a difference between cells can be taken seriously.",
        "", table(["Allocator", "mu", "reps", "mean", "p50", "p99", "p99.9",
                   "p99.99", "p99.9 range", "ops/s"], rows)])


def section_divergence(cells) -> str:
    """H1 stated as the ratio it is about."""
    by_mu = analyze.headline_by_mu(cells)

    rows = []
    for mu in sorted(by_mu, key=lambda m: -(m if m is not None else 9e9)):
        d = analyze.divergence_at(by_mu[mu], quantile=0.999)
        if not d:
            continue
        rows.append([
            "unconstrained" if mu is None else f"{mu:.2f}",
            f"{d.tail_spread:.2f}x", f"{d.mean_spread:.2f}x",
            f"{d.ratio:.2f}", d.best_allocator, d.worst_allocator,
        ])
    if len(rows) < 2:
        return ""
    return "\n".join([
        "## H1: does the tail separate allocators that the mean cannot?", "",
        "Each spread is the worst allocator divided by the best, at that point "
        "on the pressure axis. Ratios rather than differences, because the two "
        "quantities live on different scales. Every point compares the same "
        f"configuration: a clean heap, {analyze.HEADLINE_THREADS} threads, no "
        "cross-thread frees, default tuning, so the allocators differ in "
        "nothing but themselves. **H1 fails if the tail spread "
        "does not grow faster than the mean spread as the limit tightens.**",
        "", table(["mu", "spread at p99.9", "spread at the mean",
                   "tail / mean", "best", "worst"], rows)])


def section_rank_stability(cells) -> str:
    """H2: does the baseline ordering survive?"""
    # The baseline and every constrained cell must share threads, cross-thread
    # frees and tuning, or a "rank change" may be a change of experiment. Each
    # allocator appears once per key; a second cell would silently replace the
    # first, so it is an error instead.
    def put(target: dict, cell) -> None:
        if cell.allocator in target:
            raise ValueError(f"two cells for {cell.allocator} at the same point")
        pooled = cell.pooled("malloc")
        if pooled:
            target[cell.allocator] = pooled.quantile(0.999)

    baseline: dict = {}
    for cell in analyze.headline_by_mu(cells).get(None, []):
        put(baseline, cell)
    if len(baseline) < 2:
        return ""

    rows = []
    constrained: dict = {}
    for cell in cells:
        if (cell.mu is None or cell.tuning
                or cell.threads != analyze.HEADLINE_THREADS
                or cell.cross_thread_free != analyze.HEADLINE_CROSS_THREAD_FREE):
            continue
        put(constrained.setdefault((cell.mu, cell.frag_intensity), {}), cell)

    for key in sorted(constrained, key=lambda k: (-k[0], k[1] or -1)):
        mu, frag = key
        cmp = analyze.compare_rankings(baseline, constrained[key])
        if cmp.tau is None:
            continue
        rows.append([
            f"{mu:.2f}",
            "clean" if frag is None else f"{frag:g}",
            f"{cmp.tau:.3f}",
            "yes" if cmp.order_changed else "no",
            ", ".join(f"{a}/{b}" for a, b in cmp.swapped_pairs) or "-",
        ])
    if not rows:
        return ""
    return "\n".join([
        "## H2: does the clean-heap ranking survive?", "",
        "Kendall's tau-b between the ordering by p99.9 at the unconstrained "
        "clean baseline and the ordering in each constrained cell. tau = 1 "
        "means the order is unchanged. **H2 fails if no pair of allocators "
        "ever exchanges places.**", "",
        table(["mu", "fragmentation", "tau-b", "order changed", "pairs reversed"],
              rows)])


def section_fragmentation(cells) -> str:
    """P2: fragmentation crossed with pressure (H5)."""
    rows = []
    for cell in sorted([c for c in cells
                        if c.mu is not None and c.frag_intensity is not None],
                       key=sort_key):
        pooled = cell.pooled("malloc")
        if not pooled:
            continue
        rows.append([
            cell.allocator, f"{cell.mu:.2f}", f"{cell.frag_intensity:g}",
            ns(pooled.quantile(0.5)), ns(pooled.quantile(0.999)),
            ns(pooled.quantile(0.9999)),
            f"{statistics.median(cell.peak_rss_kb()) / 1024:.0f} MB",
        ])
    if not rows:
        return ""
    return "\n".join([
        "## P2: fragmentation crossed with pressure (H2, H5)", "",
        "Intensity 0 leaves the surviving objects contiguous; intensity 1 "
        "interleaves them one-for-one with the holes. Both hold the same "
        "volume live, so any difference is attributable to layout alone. "
        "**H5 fails if the effect of fragmentation is the same at both "
        "limits.**", "",
        table(["Allocator", "mu", "frag", "p50", "p99.9", "p99.99", "peak RSS"],
              rows)])


def section_threads(cells) -> str:
    """P3: thread scaling and cross-thread frees."""
    rows = []
    for cell in sorted([c for c in cells if c.mu is None and c.threads],
                       key=sort_key):
        if cell.frag_intensity is not None:
            continue
        pooled = cell.pooled("malloc")
        if not pooled:
            continue
        rows.append([
            cell.allocator, cell.threads, f"{cell.cross_thread_free:g}",
            ns(pooled.quantile(0.5)), ns(pooled.quantile(0.99)),
            ns(pooled.quantile(0.999)),
            f"{statistics.median(cell.throughput()) / 1e6:.1f}M",
        ])
    if not rows:
        return ""
    return "\n".join([
        "## P3: threads and cross-thread frees", "",
        "Unconstrained, so this separates contention from pressure: an "
        "allocator whose tail is bad here too is not being hurt by the memory "
        "limit.", "",
        table(["Allocator", "threads", "cross-thread free", "p50", "p99",
               "p99.9", "ops/s"], rows)])


def section_configuration(records, cells) -> str:
    """P4: design against configuration (H4)."""
    tuned = [r for r in records if r.run_id.startswith("P4")]
    if not tuned:
        return ""

    # Grouped by the tuning the record itself carries, not by parsing the run
    # id: the record is the authority on what was in force.
    groups: dict[str, list] = {}
    for rec in tuned:
        groups.setdefault(rec.tuning or "default", []).append(rec)

    rows = []
    values = []
    for name, recs in sorted(groups.items()):
        pooled = analyze.merge_all(r.histograms.get("malloc") for r in recs)
        if not pooled:
            continue
        q = pooled.quantile(0.999)
        values.append(q)
        label = name.replace("MALLOC_CONF=", "") if name != "default" else "default (shipped)"
        rows.append([label, len(recs), ns(pooled.quantile(0.5)), ns(q),
                     ns(pooled.quantile(0.9999)),
                     f"{statistics.median([r.peak_rss_kb / 1024 for r in recs]):.0f} MB",
                     f"{sum(r.outliers_dropped for r in recs):,}"])
    if len(rows) < 2:
        return ""

    within = max(values) / min(values)
    return "\n".join([
        "## P4: design against configuration (H4)", "",
        "jemalloc only, at a tight limit on a fragmented heap, with its "
        "page-return policy swept through MALLOC_CONF. **H4 fails if this "
        "within-allocator spread is smaller than the between-allocator spread "
        "at defaults.**", "",
        table(["Decay setting", "runs", "p50", "p99.9", "p99.99", "peak RSS",
               "outliers dropped"], rows),
        "", f"Spread within jemalloc across its own settings: "
            f"**{within:.2f}x** at p99.9."])


def section_attribution(records) -> str:
    """H3: what the slow allocations were doing."""
    # floor_ns is left unset so each run is judged against its own clock
    # calibration: the per-run idle maximum spans 491 ns to 3.44 ms across the
    # campaign, and one noisy run must not set the threshold for all of them.
    by_alloc: dict[str, list] = {}
    for rec in records:
        by_alloc.setdefault(rec.allocator, []).append(rec)

    rows = []
    for name in ORDER:
        if name not in by_alloc:
            continue
        att = analyze.attribute(by_alloc[name])
        if not att.total_events:
            continue
        shares = att.shares()
        attributable = max(att.attributable_events, 1)
        rows.append([
            name, f"{att.total_events:,}",
            f"{att.platform_share * 100:.0f}%",
            f"{attributable:,}",
            *[f"{att.counts.get(m, 0) / attributable * 100:.0f}%"
              for m in analyze.MECHANISMS],
            f"{att.ambiguous / attributable * 100:.0f}%",
            f"{att.unexplained / attributable * 100:.0f}%",
            "yes" if att.attribution_available else "no",
        ])
    if not rows:
        return ""

    return "\n".join([
        "## H3: what the slow allocations were doing", "",
        "Captured events are first split into those at or below the idle noise "
        "floor -- host-level stalls, not allocator behaviour -- and the rest. "
        "The mechanism shares are percentages of that remainder. An event "
        "matching more than one mechanism is counted as ambiguous rather than "
        "assigned to whichever is checked first. **H3 fails if most "
        "above-floor events remain unexplained.**", "",
        table(["Allocator", "captured", "platform", "above floor",
               *[m.replace("_", " ") for m in analyze.MECHANISMS],
               "ambiguous", "unexplained", "page returns visible"], rows),
        "", "A 'no' in the last column means a zero page-return share says "
            "nothing: glibc routes mmap through an internal alias that symbol "
            "interposition cannot reach, and tcmalloc prefers sbrk and does not "
            "release unless asked."])


def load_overlaid(directories) -> list:
    """Usable records from several directories, later ones replacing earlier.

    A record in a later directory replaces any earlier record with the same run
    id. That is how a cell set is rerun against a different build of one
    allocator -- the run ids, seeds and limits are the same, only the library
    differs -- and analysed together with the rest of its campaign without
    copying records between directories.
    """
    by_id: dict = {}
    for directory in directories:
        for rec in record_mod.load_all(directory):
            by_id[rec.run_id] = rec
    return [r for r in by_id.values() if r.usable]


def load_failures(directories) -> list[dict]:
    """Failed runs across overlaid directories, dropping any a later one reran."""
    per_dir = []
    for directory in directories:
        path = Path(directory) / "failures.json"
        runs: list = []
        if path.exists():
            try:
                with path.open(encoding="utf-8") as fh:
                    runs = json.load(fh).get("runs", [])
            except (OSError, json.JSONDecodeError):
                runs = []
        rerun = {r.run_id for r in record_mod.load_all(directory)}
        rerun |= {r["run_id"] for r in runs}
        per_dir.append((runs, rerun))

    failures = []
    for i, (runs, _) in enumerate(per_dir):
        later = set().union(*(ids for _, ids in per_dir[i + 1:]))
        failures += [r for r in runs if r["run_id"] not in later]
    return failures


def section_survival(failures: list[dict]) -> str:
    """Cells that could not survive their memory limit.

    A run killed by the kernel writes no record, so without reading the
    campaign's failure log the analysis cannot distinguish "never run" from
    "could not run". For a study whose independent variable is a memory limit,
    the point at which an allocator stops being able to do the job is the most
    consequential result there is, and it would otherwise appear as a blank in
    the tables.
    """
    killed = [r for r in failures if r.get("killed_by_oom")]
    other = [r for r in failures if not r.get("killed_by_oom")]
    if not killed and not other:
        return ""

    lines = ["## Cells that did not survive their limit", ""]
    if killed:
        groups: dict[str, list] = {}
        for run in killed:
            groups.setdefault(run["label"], []).append(run)
        rows = [[label,
                 runs[0]["allocator"],
                 f"{runs[0]['limit_bytes'] / (1 << 20):.0f} MB",
                 f"{len(runs)} of 3",
                 "OOM-killed"]
                for label, runs in sorted(groups.items())]
        lines += [
            "These runs were killed by the kernel: reclaim could not free "
            "enough for the allocation to proceed. This is a measurement, not "
            "a failure of the campaign -- it locates the limit below which an "
            "allocator cannot run this workload at all, and it is why these "
            "cells are absent from the latency tables above.", "",
            table(["Cell", "Allocator", "Limit", "Repetitions killed",
                   "Outcome"], rows)]
    if other:
        lines += ["", f"{len(other)} further run(s) failed for other reasons; "
                      "see failures.json."]
    return "\n".join(lines)


def section_instrument(records) -> str:
    costs = [r.raw.get("result", {}).get("instrumentation_bytes", 0)
             for r in records]
    costs = [c for c in costs if c]
    if not costs:
        return ""
    live = records[0].live_target_bytes
    return "\n".join([
        "## What the instrument itself cost", "",
        f"Buffers, histograms and slot tables are charged to the same memory "
        f"limit as the heap under test, so their size is part of the result "
        f"rather than an implementation detail. Median allocated across runs: "
        f"**{statistics.median(costs) / (1 << 20):.1f} MB**, against a live-set "
        f"target of {live / (1 << 20):.0f} MB "
        f"({statistics.median(costs) / live * 100:.1f}%).", "",
        "Allocated, not resident. A large calloc of a fresh mapping is lazily "
        "zeroed, so an oversized buffer never becomes resident under an "
        "allocator that maps lazily while one that commits eagerly pays for "
        "every page. That is a bias on the footprint axis itself, not a "
        "uniform overhead, which is why the tables are sized from the "
        "workload rather than from a ceiling.", ""])


def main() -> int:
    # The tables carry micro signs and multiplication signs. Without this the
    # Windows console codepage mangles them, and the mangled form is what ends
    # up pasted into the chapter.
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except (AttributeError, OSError):
        pass

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "results", nargs="+",
        help="directories of run records; a later directory replaces records "
             "of an earlier one that share a run id")
    args = parser.parse_args()

    records = load_overlaid(args.results)
    if not records:
        print("no usable run records", file=sys.stderr)
        return 1
    cells = list(analyze.group_cells(records).values())

    sections = [
        section_environment(records),
        section_baseline(cells),
        section_pressure(cells),
        section_divergence(cells),
        section_rank_stability(cells),
        section_fragmentation(cells),
        section_threads(cells),
        section_configuration(records, cells),
        section_attribution(records),
        section_survival(load_failures(args.results)),
        section_instrument(records),
    ]
    print("\n\n".join(s for s in sections if s))
    return 0


if __name__ == "__main__":
    sys.exit(main())
