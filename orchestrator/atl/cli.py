"""Command line for the orchestrator.

    python3 -m atl check                 what this machine can actually measure
    python3 -m atl run CONFIG            execute a campaign
    python3 -m atl analyse DIR           turn run records into tables

``check`` exists because the most expensive failure mode in this project is a
campaign that runs to completion having measured something other than what it
claims: no memory limit in force, or an allocator that silently fell back to
glibc. It is cheaper to find that out in two seconds than in an hour.
"""

from __future__ import annotations

import argparse
import statistics
import sys
from pathlib import Path

from . import analyze, calibrate as calibrate_mod
from . import campaign as campaign_mod, record as record_mod, runner


def cmd_check(args) -> int:
    print("Allocators")
    found = runner.available_allocators()
    for name in ("glibc", "jemalloc", "tcmalloc", "mimalloc"):
        path = found.get(name, "missing")
        if name == "glibc":
            print(f"  {name:10s} built in")
        elif name in found:
            print(f"  {name:10s} {path}")
        else:
            print(f"  {name:10s} NOT INSTALLED")

    print("\nMemory limit")
    supported, why = runner.memory_limit_supported()
    print(f"  {'available' if supported else 'UNAVAILABLE'}: {why}")

    print("\nHarness")
    harness = Path(args.harness)
    print(f"  {harness} {'found' if harness.exists() else 'NOT FOUND'}")
    interposer = Path(args.interposer) if args.interposer else None
    if interposer:
        print(f"  {interposer} {'found' if interposer.exists() else 'NOT FOUND'}")

    missing = [n for n in ("jemalloc", "tcmalloc", "mimalloc") if n not in found]
    if missing or not supported:
        print("\nThis machine cannot run the full campaign yet.")
        if missing:
            print(f"  missing allocators: {', '.join(missing)}")
        if not supported:
            print("  no enforceable memory limit")
        return 1

    print("\nReady.")
    return 0


def cmd_calibrate(args) -> int:
    """Measure each allocator's unconstrained footprint.

    Run before a pressure campaign. The limits are multiples of what each
    allocator actually used, not of what the application asked for, because
    those differ by nearly a factor of two and a limit set from the latter can
    be below what the process needs to exist at all.
    """
    camp = campaign_mod.Campaign.from_file(args.config, args.output)
    allocators = sorted({c.allocator for c in camp.cells()})

    print(f"calibrating {len(allocators)} allocators on the {camp.name} workload")
    cal = calibrate_mod.measure(
        allocators,
        harness=args.harness,
        interposer=args.interposer,
        workload=camp.workload,
        output_dir=Path(args.output) / camp.name / "calibration",
        repetitions=args.repetitions,
        on_event=lambda m: print(m, flush=True),
    )

    out = Path(args.calibration or Path(args.output) / camp.name / "calibration.json")
    cal.save(out)
    print()
    print(cal.describe())
    print()
    print(f"written to {out}")
    return 0 if cal.peak_rss else 1


def cmd_run(args) -> int:
    camp = campaign_mod.Campaign.from_file(args.config, args.output)

    # Limits relative to measured footprint where a calibration exists.
    cal_path = Path(args.calibration or Path(args.output) / camp.name / "calibration.json")
    needs_limit = any(c.mu is not None for c in camp.cells())
    if cal_path.exists():
        camp.calibration = calibrate_mod.Calibration.load(cal_path)
        print(f"using calibration from {cal_path}")
        for name in sorted(camp.calibration.peak_rss):
            print(f"  {name:10s} peak RSS "
                  f"{camp.calibration.peak_rss[name] / (1 << 20):.0f} MB "
                  f"({camp.calibration.footprint_ratio[name]:.2f}x live set)")
        print()
    elif needs_limit:
        print(f"warning: no calibration at {cal_path}; limits will be multiples "
              f"of the live-set target, which for this workload is roughly half "
              f"what an allocator actually needs. Run 'atl calibrate' first.")
        print()

    strategy, why = runner.memory_limit_strategy()
    supported = strategy is not None
    needs_limit = any(c.mu is not None for c in camp.cells())
    if needs_limit and not supported and not args.dry_run:
        # Refusing is the whole point. A campaign that ran every pressure cell
        # unlimited would produce a complete-looking table describing nothing,
        # and nothing downstream would notice.
        print(f"error: this campaign needs a memory limit but {why}", file=sys.stderr)
        print("       re-run with --allow-unlimited to measure anyway, "
              "knowing the pressure axis will be absent", file=sys.stderr)
        if not args.allow_unlimited:
            return 2

    print(f"campaign {camp.name}: {len(camp.cells())} cells "
          f"x {camp.repetitions} repetitions = {len(camp.specs())} runs")
    print(f"output   {camp.output_dir / camp.name}")
    print(f"limits   {why}\n")

    result = campaign_mod.execute(
        camp,
        harness=args.harness,
        interposer=args.interposer,
        strategy=strategy,
        resume=not args.no_resume,
        dry_run=args.dry_run,
        timeout=args.timeout,
        on_event=lambda m: print(m, flush=True),
    )

    print(f"\ncompleted {len(result.completed)}, failed {len(result.failed)}, "
          f"skipped {len(result.skipped)} in {result.elapsed_s / 60:.1f} min")
    return 1 if result.failed else 0


def cmd_analyse(args) -> int:
    records = record_mod.load_all(args.directory)
    if not records:
        print(f"no run records under {args.directory}", file=sys.stderr)
        return 1

    unusable = [(r, r.problems()) for r in records if not r.usable]
    usable = [r for r in records if r.usable]

    print(f"{len(records)} records, {len(usable)} usable\n")
    if unusable:
        print("Excluded:")
        for rec, problems in unusable:
            print(f"  {rec.run_id}: {'; '.join(problems)}")
        print()

    if not usable:
        return 1

    cells = analyze.group_cells(usable)
    rows = analyze.percentile_table(list(cells.values()), op=args.op)

    columns = [
        ("allocator", "allocator"),
        ("mu", "mu"),
        ("frag_intensity", "frag"),
        ("threads", "thr"),
        ("reps", "n"),
        ("samples", "samples"),
        ("mean_ns", "mean"),
        ("p50", "p50"),
        ("p99", "p99"),
        ("p999", "p99.9"),
        ("p9999", "p99.99"),
        ("max_ns", "max"),
        ("throughput", "ops/s"),
        ("peak_rss_kb", "rss kB"),
    ]
    print(f"Latency of {args.op}, nanoseconds, pooled over repetitions")
    print(analyze.format_table(rows, columns))

    # Run-to-run variability, which bounds what any difference between cells
    # can be claimed to mean.
    ranges = [r.get("p999_rel_range", 0.0) for r in rows if "p999_rel_range" in r]
    if ranges:
        print(f"\np99.9 run-to-run range: median {statistics.median(ranges) * 100:.1f}%, "
              f"worst {max(ranges) * 100:.1f}% of the median")

    # Divergence, per point on the pressure axis, between cells that differ
    # only in allocator and limit.
    by_mu = analyze.headline_by_mu(cells.values())

    if len(by_mu) > 0:
        print("\nTail versus mean separation between allocators "
              f"(clean heap, {analyze.HEADLINE_THREADS} threads, "
              "no cross-thread frees, default tuning)")
        print(f"{'mu':>8}  {'tail x':>8}  {'mean x':>8}  {'ratio':>8}  best / worst")
        for mu in sorted(by_mu, key=lambda m: float("inf") if m is None else m,
                         reverse=True):
            d = analyze.divergence_at(by_mu[mu])
            if d is None:
                continue
            label = "inf" if mu is None else f"{mu:.2f}"
            print(f"{label:>8}  {d.tail_spread:8.2f}  {d.mean_spread:8.2f}  "
                  f"{d.ratio:8.2f}  {d.best_allocator} / {d.worst_allocator}")

    # The noise floor, which bounds every tail claim that sits below it.
    floor = analyze.noise_floor(usable)
    if floor.get("known"):
        print("\nIdle noise floor, from each run's own clock calibration")
        print(f"  median clock pair      {floor['median_ns']:>10,.0f} ns")
        print(f"  p99.9                  {floor['p999_ns']:>10,.0f} ns")
        print(f"  worst over {floor['runs']:>3} runs     {floor['worst_ns']:>10,.0f} ns")
        if floor["worst_ns"] > 10_000:
            print("  A process doing nothing but reading the clock twice saw stalls")
            print("  this large, carrying no page faults and no context switches.")
            if floor.get("virtualised"):
                print("  This host is virtualised, where that is the signature of the")
                print("  hypervisor descheduling the virtual CPU: the guest kernel")
                print("  never observes it and no guest counter can record it.")
            else:
                print("  Nothing in these records identifies the host as virtualised,")
                print("  so the cause is not established here -- only the size.")
            print("  Either way, samples below this floor cannot be attributed to")
            print("  an allocator.")

    # Attribution.
    att = analyze.attribute(usable)
    print(f"\nTail attribution over {att.total_events} captured events")
    if att.total_events:
        for mechanism, share in att.shares().items():
            print(f"  {mechanism:14s} {share * 100:5.1f}%")
        print(f"  {'ambiguous':14s} {att.ambiguous_share * 100:5.1f}%")
        print(f"  {'platform':14s} {att.platform_share * 100:5.1f}%"
              f"   (at or below the {att.floor_ns:,} ns floor)")
        print(f"  {'unexplained':14s} {att.unexplained_share * 100:5.1f}%")
        if att.attributable_events:
            explained = att.attributable_events - att.unexplained - att.ambiguous
            print(f"\n  {att.attributable_events:,} events sit above the floor; "
                  f"{explained:,} of them were attributed to a single mechanism")
    if att.note:
        print(f"  note: {att.note}")

    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(prog="atl", description=__doc__)
    parser.add_argument("--harness", default="atl-harness",
                        help="path to the harness binary")
    parser.add_argument("--interposer", default=None,
                        help="path to libatl_preload.so")

    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("check", help="report what this machine can measure")
    p.set_defaults(func=cmd_check)

    p = sub.add_parser("calibrate",
                       help="measure unconstrained footprint per allocator")
    p.add_argument("config")
    p.add_argument("--output", default="results")
    p.add_argument("--calibration", default=None)
    p.add_argument("--repetitions", type=int, default=2)
    p.set_defaults(func=cmd_calibrate)

    p = sub.add_parser("run", help="execute a campaign")
    p.add_argument("config")
    p.add_argument("--output", default="results")
    p.add_argument("--calibration", default=None)
    p.add_argument("--no-resume", action="store_true",
                   help="re-run cells whose records already exist")
    p.add_argument("--dry-run", action="store_true",
                   help="print the commands without running them")
    p.add_argument("--allow-unlimited", action="store_true",
                   help="proceed even though no memory limit can be enforced")
    p.add_argument("--timeout", type=float, default=900.0)
    p.set_defaults(func=cmd_run)

    p = sub.add_parser("analyse", help="summarise run records")
    p.add_argument("directory")
    p.add_argument("--op", default="malloc",
                   choices=["malloc", "calloc", "realloc", "free", "touch"])
    p.set_defaults(func=cmd_analyse)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
