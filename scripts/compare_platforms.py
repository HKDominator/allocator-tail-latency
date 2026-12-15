#!/usr/bin/env python3
"""Compare campaigns run on different platforms, straight from the run records.

make_tables.py describes one campaign. This script puts several side by side
on the quantities that belong to the platform rather than to the allocators:
the idle clock each run measured for itself, the reclaim the kernel did in the
cell where the limit binds hardest, whether pressure-stall information was
available, how many runs overflowed their outlier buffer, and H1 at two
percentiles. Every table in §5.11 is this script's output.

Each platform is given as a label followed by one or more record directories.
Later directories replace records of earlier ones that share a run id, as in
make_tables.py, which is how the bare-metal campaign is read with mimalloc's
cells taken from the version-matched rerun.

Usage:
    python scripts/compare_platforms.py \\
        --platform "WSL2" results/pilot \\
        --platform "bare metal" results/native-debian/pilot \\
            results/native-debian-mimalloc-2.1.2/pilot
"""

from __future__ import annotations

import argparse
import statistics
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from make_tables import ORDER, load_overlaid, table  # noqa: E402

from atl import analyze  # noqa: E402  (make_tables put orchestrator on the path)


def ns(value: float) -> str:
    if value >= 1_000_000:
        return f"{value / 1e6:.2f} ms"
    if value >= 1_000:
        return f"{value / 1e3:.1f} µs"
    return f"{value:.0f} ns"


def short_version(version: str) -> str:
    """jemalloc carries a git hash; tcmalloc has no version call and is known
    only by the soname the harness found."""
    if version.startswith("from soname"):
        return version.rsplit(".so.", 1)[-1] + " (soname)"
    return version.split("-")[0]


def versions(platforms) -> str:
    rows = []
    for name in ORDER:
        row = [name]
        for _, records in platforms:
            found = sorted({r.raw.get("allocator", {}).get("version", "?")
                            for r in records if r.allocator == name})
            row.append(", ".join(short_version(v) for v in found) or "-")
        rows.append(row)
    return "\n".join(["## Allocator versions", "",
                      table(["Allocator", *[p for p, _ in platforms]], rows)])


def noise_floor(platforms) -> str:
    rows = []
    for label, records in platforms:
        clocks = [r.raw["clock"] for r in records if r.raw.get("clock")]
        med = lambda k: statistics.median(c[k] for c in clocks)  # noqa: E731
        worst = [c["overhead_max_ns"] for c in clocks]
        rows.append([
            label, f"{len(clocks)}",
            ns(med("overhead_p50_ns")), ns(med("overhead_p99_ns")),
            ns(med("overhead_p999_ns")),
            ns(statistics.median(worst)), ns(max(worst)),
            f"{sum(w > 100_000 for w in worst)} of {len(worst)}",
        ])
    return "\n".join([
        "## The idle clock", "",
        "Per-run values from each run's own calibration, 200,000 back-to-back "
        "clock reads before the workload starts; the first three columns are "
        "medians across runs.", "",
        table(["Platform", "runs", "p50", "p99", "p99.9",
               "worst pair, median run", "worst pair, any run",
               "runs with a stall over 100 µs"], rows)])


def reclaim(platforms) -> str:
    rows = []
    for label, records in platforms:
        cells = analyze.group_cells(records).values()
        by_mu = analyze.headline_by_mu(cells)
        limited = [m for m in by_mu if m is not None]
        if not limited:
            continue
        mu = min(limited)
        for cell in sorted(by_mu[mu], key=lambda c: ORDER.index(c.allocator)):
            deltas = [r.raw.get("cgroup_delta", {}) for r in cell.records]
            med = lambda k: statistics.median(d.get(k, 0) or 0 for d in deltas)  # noqa: E731
            swapped = statistics.median(
                r.raw.get("vmstat_delta", {}).get("pswpout", 0) for r in cell.records)
            if all(d.get("pressure_available") for d in deltas):
                shares = [
                    d["pressure_full_total_us"] * 1e3
                    / (r.raw["finished_realtime_ns"] - r.raw["started_realtime_ns"])
                    for d, r in zip(deltas, cell.records)]
                psi = f"{statistics.median(shares) * 100:.1f}%"
            else:
                psi = "not available"
            scanned = med("pgscan")
            direct = med("pgscan_direct")
            rows.append([
                label, f"{mu:.2f}", cell.allocator,
                f"{scanned:,.0f}", f"{med('pgsteal'):,.0f}", f"{swapped:,.0f}",
                f"{med('pgmajfault'):,.0f}", f"{med('ev_max'):,.0f}",
                f"{direct / scanned * 100:.0f}%" if scanned and direct else "not split",
                psi,
            ])
    return "\n".join([
        "## Reclaim where the limit binds hardest", "",
        "The like-for-like cell (clean heap, 4 threads, no cross-thread frees, "
        "default tuning) at the tightest limit. Medians over repetitions of the "
        "cgroup's own counters; PSI is the share of the run's wall time in "
        "which every task in the cgroup was stalled on memory.", "",
        table(["Platform", "mu", "Allocator", "pages scanned", "reclaimed",
               "swapped out", "major faults", "limit hits", "direct scan",
               "PSI full"], rows)])


def divergence(platforms, quantiles=(0.999, 0.9999)) -> str:
    rows = []
    for label, records in platforms:
        by_mu = analyze.headline_by_mu(analyze.group_cells(records).values())
        for mu in sorted(by_mu, key=lambda m: -(m if m is not None else 9e9)):
            row = [label, "unconstrained" if mu is None else f"{mu:.2f}"]
            for q in quantiles:
                d = analyze.divergence_at(by_mu[mu], quantile=q)
                row += [f"{d.tail_spread:.2f}x", f"{d.ratio:.2f}",
                        d.worst_allocator]
            row.insert(2, f"{d.mean_spread:.2f}x")
            rows.append(row)
    headers = ["Platform", "mu", "mean spread"]
    for q in quantiles:
        p = f"p{q * 100:g}"
        headers += [f"{p} spread", f"{p} / mean", f"worst at {p}"]
    return "\n".join([
        "## H1 at two percentiles", "",
        "H1 is stated at p99.9 (§4.8). The p99.99 columns are exploratory: they "
        "were not part of the criterion written before the data existed.", "",
        table(headers, rows)])


def overflow(platforms) -> str:
    rows = []
    for label, records in platforms:
        by_mu: dict = {}
        for r in records:
            total, over = by_mu.get(r.mu, (0, 0))
            by_mu[r.mu] = (total + 1, over + (1 if r.outliers_dropped else 0))
        for mu in sorted(by_mu, key=lambda m: -(m if m is not None else 9e9)):
            total, over = by_mu[mu]
            rows.append([label, "unconstrained" if mu is None else f"{mu:.2f}",
                         f"{over} of {total}"])
    return "\n".join([
        "## Runs whose outlier buffer overflowed", "",
        "Such runs are excluded from the H3 attribution shares, so a platform "
        "on which most runs at one limit overflow has no attribution result at "
        "that limit.", "",
        table(["Platform", "mu", "runs overflowed"], rows)])


def main() -> int:
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except (AttributeError, OSError):
        pass

    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--platform", nargs="+", action="append", required=True,
                        metavar=("LABEL", "DIR"),
                        help="a label and one or more record directories")
    args = parser.parse_args()

    platforms = []
    for spec in args.platform:
        if len(spec) < 2:
            parser.error("--platform needs a label and at least one directory")
        records = load_overlaid(spec[1:])
        if not records:
            print(f"no usable records for {spec[0]}", file=sys.stderr)
            return 1
        platforms.append((spec[0], records))

    print("\n\n".join([versions(platforms), noise_floor(platforms),
                       reclaim(platforms), divergence(platforms),
                       overflow(platforms)]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
