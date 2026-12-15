"""Turning run records into the numbers the report quotes.

Four things are computed here, one per hypothesis the pilot can speak to.

**Divergence (H1).** Whether the spread between the best and worst allocator
grows faster at p99.9 than at the mean as the memory limit tightens. The
comparison is of *ratios*, not differences, because the two quantities live on
different scales and a difference would be dominated by the larger one.

**Rank stability (H2).** Whether the ordering of allocators obtained on a clean
unconstrained heap survives into the constrained fragmented regime. Measured
with Kendall's tau-b between the two orderings, which is the right statistic
because the claim is about order, not magnitude, and because it handles the
ties that bucketed percentiles produce.

**Attribution (H3).** What share of above-threshold samples coincide with each
candidate mechanism. Events matching more than one mechanism are reported as a
distinct ambiguous class rather than assigned to a winner, and events matching
none are reported as unexplained. Both of those numbers are part of the result:
a large unexplained share would mean there is a mechanism the model is missing.

**Spread across repetitions.** Reported as an observed range, not as a
confidence interval. Three repetitions do not support an interval estimate, and
quoting one from three points would be a more precise-looking claim than the
data can carry. A bootstrap interval is computed only when there are enough
repetitions to mean something, and otherwise the reason is stated.

Standard library only.
"""

from __future__ import annotations

import math
import random
import statistics
from collections import defaultdict
from dataclasses import dataclass, field

from .histogram import Histogram, merge_all
from .record import Record

#: Below this many repetitions an interval estimate is not reported.
MIN_REPS_FOR_INTERVAL = 5

DEFAULT_QUANTILES = (0.5, 0.9, 0.99, 0.999, 0.9999)


# --------------------------------------------------------------- grouping

@dataclass
class Cell:
    """All repetitions of one configuration."""

    key: tuple
    records: list[Record] = field(default_factory=list)

    @property
    def allocator(self) -> str:
        return self.records[0].allocator

    @property
    def mu(self) -> float | None:
        return self.records[0].mu

    @property
    def frag_intensity(self) -> float | None:
        r = self.records[0]
        return r.frag_intensity if r.preconditioned else None

    @property
    def threads(self) -> int:
        return self.records[0].threads

    @property
    def cross_thread_free(self) -> float:
        return self.records[0].cross_thread_free

    @property
    def tuning(self) -> str:
        return self.records[0].tuning

    @property
    def reps(self) -> int:
        return len(self.records)

    def pooled(self, op: str = "malloc") -> Histogram | None:
        """All repetitions merged into one distribution.

        Merging is lossless, so the pooled histogram is exactly what a single
        run of the combined duration would have produced. It is the point
        estimate; the per-repetition values below describe how much it moves.
        """
        return merge_all(r.histograms.get(op) for r in self.records)

    def per_rep_quantile(self, q: float, op: str = "malloc") -> list[int]:
        return [
            r.histograms[op].quantile(q) for r in self.records if op in r.histograms
        ]

    def throughput(self) -> list[float]:
        return [r.throughput for r in self.records]

    def peak_rss_kb(self) -> list[int]:
        return [r.peak_rss_kb for r in self.records]


def group_cells(records) -> dict[tuple, Cell]:
    cells: dict[tuple, Cell] = {}
    for rec in records:
        key = rec.cell_key()
        cells.setdefault(key, Cell(key=key)).records.append(rec)
    return cells


# ------------------------------------------------------------- dispersion

@dataclass
class Spread:
    """How much a statistic moved across repetitions."""

    n: int
    point: float
    minimum: float
    median: float
    maximum: float
    interval: tuple[float, float] | None
    interval_note: str

    @property
    def relative_range(self) -> float:
        """Observed range as a fraction of the median -- the honest summary of
        run-to-run variability when there are too few repetitions for an
        interval."""
        return (self.maximum - self.minimum) / self.median if self.median else 0.0


def summarise(values, point: float | None = None, seed: int = 1) -> Spread:
    values = [float(v) for v in values]
    if not values:
        return Spread(0, 0.0, 0.0, 0.0, 0.0, None, "no repetitions")

    med = statistics.median(values)
    interval = None
    if len(values) >= MIN_REPS_FOR_INTERVAL:
        interval = bootstrap_interval(values, seed=seed)
        note = f"95% bootstrap interval from {len(values)} repetitions"
    else:
        note = (
            f"only {len(values)} repetitions: the observed range is reported "
            f"instead of an interval, which {len(values)} points cannot support"
        )

    return Spread(
        n=len(values),
        point=float(point) if point is not None else med,
        minimum=min(values),
        median=med,
        maximum=max(values),
        interval=interval,
        interval_note=note,
    )


def bootstrap_interval(
    values, confidence: float = 0.95, resamples: int = 4000, seed: int = 1
) -> tuple[float, float]:
    """Percentile bootstrap of the median."""
    rng = random.Random(seed)
    n = len(values)
    medians = []
    for _ in range(resamples):
        sample = [values[rng.randrange(n)] for _ in range(n)]
        medians.append(statistics.median(sample))
    medians.sort()
    lo = (1.0 - confidence) / 2.0
    hi = 1.0 - lo
    return (
        medians[max(0, int(lo * resamples) - 1)],
        medians[min(resamples - 1, int(hi * resamples))],
    )


# ------------------------------------------------------------- rank stability

def kendall_tau_b(a: list[float], b: list[float]) -> float | None:
    """Kendall's tau-b between two orderings of the same items.

    tau-b rather than tau-a because bucketed percentiles produce ties, and
    tau-a would silently treat a tie as a disagreement. Returns None when
    there are fewer than two items, or when one ordering is entirely tied and
    the coefficient is undefined.
    """
    n = len(a)
    if n != len(b) or n < 2:
        return None

    concordant = discordant = tied_a_only = tied_b_only = 0
    for i in range(n):
        for j in range(i + 1, n):
            da = a[i] - a[j]
            db = b[i] - b[j]
            product = da * db
            if product > 0:
                concordant += 1
            elif product < 0:
                discordant += 1
            elif da == 0 and db == 0:
                # Tied on both sides. Such a pair carries no information about
                # agreement or disagreement and belongs in neither tie count:
                # counting it in both would inflate the denominator and drag a
                # perfectly stable ordering away from tau = 1.
                pass
            elif da == 0:
                tied_a_only += 1
            else:
                tied_b_only += 1

    # tau-b = (C - D) / sqrt((n0 - n1)(n0 - n2)), where n0 - n1 is the number
    # of pairs not tied in a, and n0 - n2 the number not tied in b.
    denominator = math.sqrt(
        (concordant + discordant + tied_b_only)
        * (concordant + discordant + tied_a_only)
    )
    if denominator == 0:
        return None
    return (concordant - discordant) / denominator


@dataclass
class RankComparison:
    allocators: list[str]
    baseline: list[float]
    constrained: list[float]
    tau: float | None
    swapped_pairs: list[tuple[str, str]]

    @property
    def order_changed(self) -> bool:
        return bool(self.swapped_pairs)

    def describe(self) -> str:
        if self.tau is None:
            return "not enough allocators to compare orderings"
        if not self.swapped_pairs:
            return f"ordering unchanged (tau = {self.tau:.3f})"
        pairs = ", ".join(f"{x} vs {y}" for x, y in self.swapped_pairs)
        return f"tau = {self.tau:.3f}; order reversed for: {pairs}"


def compare_rankings(baseline: dict[str, float],
                     constrained: dict[str, float]) -> RankComparison:
    """Whether the allocator ordering survives a change of regime (H2)."""
    names = sorted(set(baseline) & set(constrained))
    a = [baseline[n] for n in names]
    b = [constrained[n] for n in names]

    swapped = []
    for i in range(len(names)):
        for j in range(i + 1, len(names)):
            da = a[i] - a[j]
            db = b[i] - b[j]
            if da * db < 0:
                swapped.append((names[i], names[j]))

    return RankComparison(names, a, b, kendall_tau_b(a, b), swapped)


# ----------------------------------------------------------------- divergence

@dataclass
class Divergence:
    mu: float | None
    tail_spread: float          # worst/best at the tail percentile
    mean_spread: float          # worst/best at the mean
    throughput_spread: float
    best_allocator: str
    worst_allocator: str

    @property
    def ratio(self) -> float:
        """How much more the tail separates allocators than the mean does.

        Above 1 means the tail distinguishes allocators that the mean cannot,
        which is the substance of H1.
        """
        return self.tail_spread / self.mean_spread if self.mean_spread else 0.0


#: The configuration every point on the pressure axis shares. The comparisons
#: between allocators -- H1's spreads and H2's rankings -- are only meaningful
#: between cells that differ in nothing but the allocator and the limit.
HEADLINE_THREADS = 4
HEADLINE_CROSS_THREAD_FREE = 0.0


def is_headline(cell: Cell, threads: int = HEADLINE_THREADS,
                cross_thread_free: float = HEADLINE_CROSS_THREAD_FREE) -> bool:
    """Whether a cell belongs to the like-for-like pressure comparison.

    A clean heap, the baseline thread count, no cross-thread frees and the
    allocator's shipped defaults. Everything else is a different experiment
    (P2 fragmentation, P3 threading, P4 tuning) and has its own table.
    """
    return (cell.frag_intensity is None
            and cell.threads == threads
            and abs(cell.cross_thread_free - cross_thread_free) < 1e-9
            and not cell.tuning)


def headline_by_mu(cells, **kwargs) -> dict[float | None, list[Cell]]:
    """The like-for-like cells, one per allocator, grouped by limit.

    Unconstrained runs from P0 and the matching P3 cell share a cell key and
    so are already one pooled cell by the time they get here.
    """
    by_mu: dict[float | None, list[Cell]] = {}
    for cell in cells:
        if is_headline(cell, **kwargs):
            by_mu.setdefault(cell.mu, []).append(cell)
    return by_mu


def divergence_at(cells: list[Cell], quantile: float = 0.999,
                  op: str = "malloc") -> Divergence | None:
    """Spread between allocators at one point on the pressure axis.

    Takes exactly one cell per allocator. Given two, there is no right answer
    to which one represents the allocator, and keeping whichever came last --
    which is what an earlier version did -- compares arbitrary configurations.
    Select with ``headline_by_mu`` first.
    """
    seen: set[str] = set()
    for cell in cells:
        if cell.allocator in seen:
            raise ValueError(
                f"divergence_at needs one cell per allocator; got more than one "
                f"for {cell.allocator}. Select like-for-like cells first "
                f"(analyze.headline_by_mu)."
            )
        seen.add(cell.allocator)

    tail: dict[str, float] = {}
    mean: dict[str, float] = {}
    throughput: dict[str, float] = {}

    for cell in cells:
        pooled = cell.pooled(op)
        if pooled is None or not pooled.total:
            continue
        tail[cell.allocator] = pooled.quantile(quantile)
        mean[cell.allocator] = pooled.mean
        throughput[cell.allocator] = statistics.median(cell.throughput())

    if len(tail) < 2:
        return None

    def spread(d: dict[str, float]) -> float:
        lo, hi = min(d.values()), max(d.values())
        return hi / lo if lo else 0.0

    best = min(tail, key=tail.get)
    worst = max(tail, key=tail.get)

    return Divergence(
        mu=cells[0].mu,
        tail_spread=spread(tail),
        mean_spread=spread(mean),
        throughput_spread=spread(throughput),
        best_allocator=best,
        worst_allocator=worst,
    )


# ---------------------------------------------------------------- attribution

#: The mechanisms a slow sample can be attributed to.
#:
#: The first four come from the research plan. ``preemption`` was added after
#: the pilot smoke run attributed 99% of captured outliers to none of them: on
#: an unconstrained heap there is no reclaim to blame and glibc's page returns
#: are not observable, leaving the thread simply losing the CPU as the only
#: remaining candidate. An involuntary context switch during a timed call
#: explains a slow sample with no allocator at fault, and omitting it made the
#: model look far weaker than it is.
#:
#: ``blocking`` is kept apart from ``preemption`` because the two mean opposite
#: things: a thread that is preempted was interrupted by the scheduler, while a
#: thread that blocks voluntarily has usually hit contention, which is a
#: property of the allocator rather than of the machine.
MECHANISMS = (
    "page_fault",
    "page_return",
    "new_mapping",
    "contention",
    "preemption",
    "blocking",
)


def noise_floor(records) -> dict:
    """What the platform does to a process that is doing nothing.

    Every run calibrates the clock against itself before measuring anything:
    back-to-back reads with no work in between. The resulting distribution is
    the floor below which no measured latency can be attributed to an
    allocator, because a sample that size occurs on an idle process.

    On a virtualised host this floor is not small. The pilot measured a median
    clock-pair cost of 30 ns and a p99.9 of about 60 ns -- and a *maximum*
    between 26 and 180 microseconds across runs, on a process doing nothing but
    reading the clock. Stalls that size show no page faults and no context
    switches. Where the host is virtualised that is the signature of the
    hypervisor descheduling the whole virtual CPU, which the guest kernel never
    sees and no guest-side counter can record. Where it is not, the stall is
    measured just the same but its cause is not established here, and the
    returned ``virtualised`` flag says which of the two the caller may claim.

    The consequence is reported rather than worked around: samples below this
    floor cannot be attributed to allocator behaviour, no matter how carefully
    everything else is instrumented.
    """
    maxima = []
    p999s = []
    p99s = []
    medians = []
    # Whether the *cause* of a large floor can be named, as opposed to the
    # floor being measured. A guest-invisible stall is the signature of a
    # hypervisor descheduling the virtual CPU, but that explanation is only
    # available where the records say the host is virtualised; asserting it
    # unconditionally would be false on bare metal, and the explanation would
    # then be the one thing in the output with no evidence behind it.
    virtualised = False
    for rec in records:
        env = rec.raw.get("environment") or {}
        if env.get("is_wsl"):
            virtualised = True
        clock = rec.raw.get("clock")
        if not clock:
            continue
        maxima.append(clock.get("overhead_max_ns", 0))
        p999s.append(clock.get("overhead_p999_ns", 0))
        p99s.append(clock.get("overhead_p99_ns", 0))
        medians.append(clock.get("overhead_p50_ns", 0))

    if not maxima:
        return {"known": False}

    # Medians, not maxima, for the percentile floors.
    #
    # One unusually noisy run otherwise sets the floor for the whole campaign:
    # across the pilot the per-run idle p99.9 spans a factor of several
    # hundred. A floor drawn from the worst of 165 runs describes that run's
    # conditions, not the campaign's. The spread is reported separately so the
    # variation stays visible.
    return {
        "known": True,
        "median_ns": statistics.median(medians),
        "p99_ns": statistics.median(p99s),
        "p999_ns": statistics.median(p999s),
        "p999_worst_ns": max(p999s),
        "worst_ns": max(maxima),
        "typical_worst_ns": statistics.median(maxima),
        "runs": len(maxima),
        "virtualised": virtualised,
    }


def floor_for_quantile(floor: dict, quantile: float) -> tuple[float, str]:
    """The idle-distribution value a workload percentile must be compared with.

    A percentile has to be compared against the *same* percentile of the idle
    distribution, not against its maximum. The maximum says "one sample in
    200,000 idle clock reads was delayed by 180 microseconds"; it does not say
    that every value below 180 microseconds is noise. Platform stalls that rare
    contaminate p99.99 and the maximum, and leave p99.9 alone.

    Comparing a p99.9 of 2 microseconds against an idle *maximum* of 180 would
    have declared the entire result unmeasurable, when in fact it sits 30 to 80
    times above the idle p99.9 of about 60 nanoseconds.

    Returns the comparison value and a short description of what it is. For
    percentiles beyond those the calibration records, the idle maximum is
    returned as the only available bound and the caller is told so.
    """
    if not floor.get("known"):
        return 0.0, "unknown"

    if quantile <= 0.5:
        return floor["median_ns"], "idle p50"
    if quantile <= 0.99:
        return floor.get("p99_ns", floor["median_ns"]), "idle p99"
    if quantile <= 0.999:
        return floor["p999_ns"], "idle p99.9"
    # The calibration records no percentile beyond p99.9, so anything further
    # out can only be bounded by the worst idle reading observed. That is a
    # loose bound and is labelled as one.
    return floor["worst_ns"], "worst idle sample (a bound, not a percentile)"


@dataclass
class Attribution:
    total_events: int
    counts: dict[str, int]
    ambiguous: int
    unexplained: int
    #: Events matching no mechanism whose latency is at or below the measured
    #: idle noise floor. These are not unexplained -- they are explained by the
    #: platform, and counting them as unexplained would overstate how much of
    #: the tail the model fails to account for.
    platform_stall: int
    windowed_fault_events: int
    attribution_available: bool
    floor_ns: int
    note: str

    def shares(self) -> dict[str, float]:
        if not self.total_events:
            return {m: 0.0 for m in MECHANISMS}
        return {m: self.counts.get(m, 0) / self.total_events for m in MECHANISMS}

    @property
    def ambiguous_share(self) -> float:
        return self.ambiguous / self.total_events if self.total_events else 0.0

    @property
    def unexplained_share(self) -> float:
        return self.unexplained / self.total_events if self.total_events else 0.0

    @property
    def platform_share(self) -> float:
        return self.platform_stall / self.total_events if self.total_events else 0.0

    @property
    def attributable_events(self) -> int:
        """Events the model could in principle explain: everything the
        platform did not already account for."""
        return self.total_events - self.platform_stall


def classify_event(event: dict) -> list[str]:
    """Which mechanisms were active during one captured outlier.

    Evidence is only counted where it is scoped to the call.

    The syscall counters -- madvise, munmap, mmap -- are thread-local integers
    read immediately either side of the timed call, so their deltas always
    describe that call and nothing else. Lock contention is likewise recorded
    per call. Those are counted unconditionally.

    Fault and context-switch counters cost a syscall to read, which cannot be
    paid per operation, so their baseline is refreshed every N operations and
    a delta may span the whole window. Counting that as evidence about one
    call is wrong, and measurably so: 98.6% of captured events in the pilot
    carry a window of more than one operation, and a window of up to 256
    operations almost always contains a context switch somewhere. Admitting
    that evidence produced an unexplained share of exactly 0% across every
    allocator -- not a strong result but an artefact, with the model appearing
    to explain everything because the window guaranteed a match.

    So windowed fault and switch evidence is discarded. The consequence is a
    larger honest unexplained share drawn from the ~1.4% of events whose
    window is a single call, rather than a complete-looking attribution built
    on coincidence.
    """
    active = []
    tight = event.get("fwin", 1) <= 1

    # Exact for every event.
    if event.get("madvise", 0) or event.get("munmap", 0):
        active.append("page_return")
    if event.get("mmap", 0):
        active.append("new_mapping")
    if event.get("contended", 0):
        active.append("contention")

    # Only when the counter window covers this call alone.
    if tight:
        if event.get("minflt", 0) or event.get("majflt", 0):
            active.append("page_fault")
        if event.get("preempted", 0):
            active.append("preemption")
        if event.get("blocked", 0):
            active.append("blocking")

    return active


def attribute(records, floor_ns: int | None = None) -> Attribution:
    """Per-mechanism breakdown of above-threshold samples (H3).

    ``floor_ns`` is the idle noise floor; samples at or below it that match no
    mechanism are counted as platform stalls rather than as unexplained. When
    it is not given it is derived from the records' own clock calibration.
    """
    # Each run is judged against its OWN calibration unless a floor is forced.
    #
    # A single global threshold lets the noisiest run in the campaign define
    # what counts as a platform stall everywhere. In the pilot the per-run idle
    # maximum ranges from 491 ns to 3.44 ms, a factor of seven thousand, with a
    # median of 73 microseconds -- so taking the maximum across runs absorbed
    # almost every captured event into "platform" on the strength of one bad
    # run. A run that saw a 3.44 ms idle stall really was in a noisy
    # environment; a run that saw 491 ns was not, and its events should not
    # inherit the other's excuse.
    global_floor = floor_ns

    counts: dict[str, int] = defaultdict(int)
    total = ambiguous = unexplained = windowed = platform = 0
    any_attribution = False
    dropped_any = False

    excluded = 0
    for rec in records:
        if global_floor is None:
            clock = rec.raw.get("clock") or {}
            run_floor = clock.get("overhead_max_ns", 0)
        else:
            run_floor = global_floor

        if rec.outliers_dropped:
            # Excluded rather than merged in: a run that kept its early
            # outliers and dropped its late ones would skew every share
            # toward whatever happens at the start of a run.
            dropped_any = True
            excluded += 1
            continue
        if rec.attribution_available:
            any_attribution = True

        for event in rec.outliers:
            total += 1
            # A fault or switch delta spread over many operations is
            # evidence about a window, not about this call, and is discarded
            # by classify_event. The count is reported so the reader can see
            # how much of the capture carried only windowed evidence.
            if event.get("fwin", 1) > 1:
                windowed += 1

            active = classify_event(event)
            if not active:
                # A sample that matches no mechanism and is no larger than
                # what an idle process sees is explained by the platform, not
                # missing from the model.
                if run_floor and event.get("lat", 0) <= run_floor:
                    platform += 1
                else:
                    unexplained += 1
            elif len(active) == 1:
                counts[active[0]] += 1
            else:
                ambiguous += 1
                for mechanism in active:
                    counts[mechanism] += 0  # keep the key present

    floors = [ (r.raw.get("clock") or {}).get("overhead_max_ns", 0)
               for r in records ]
    floors = [f for f in floors if f]
    floor_ns = (global_floor if global_floor is not None
                else (statistics.median(floors) if floors else 0))

    notes = []
    if floor_ns and platform:
        notes.append(
            f"{platform:,} of {total:,} events are at or below the idle floor "
            f"each run measured for itself (median {floor_ns:,.0f} ns), so "
            "they are host-level stalls rather than allocator behaviour"
        )
    if not any_attribution:
        notes.append(
            "no run in this group had observable page returns, so a zero "
            "page_return share here means 'not observable', not 'did not "
            "happen'. Either the allocator bypasses libc -- glibc calls mmap "
            "through an internal alias that symbol interposition cannot reach "
            "-- or it managed no pages during the run"
        )
    if dropped_any:
        notes.append(
            f"{excluded} run(s) overflowed their outlier buffer and are "
            "excluded from these shares; their latency percentiles are "
            "unaffected and still reported"
        )
    if windowed:
        notes.append(
            f"{windowed:,} of {total:,} events ({windowed / max(total, 1) * 100:.0f}%) "
            "carry fault and context-switch evidence measured over a window "
            "rather than a single call; that evidence is discarded, so those "
            "events are attributed only by their exact syscall counters"
        )

    return Attribution(
        total_events=total,
        counts=dict(counts),
        ambiguous=ambiguous,
        unexplained=unexplained,
        platform_stall=platform,
        windowed_fault_events=windowed,
        attribution_available=any_attribution,
        floor_ns=floor_ns,
        note="; ".join(notes) if notes else "",
    )


# -------------------------------------------------------------------- tables

def percentile_table(cells: list[Cell], op: str = "malloc",
                     quantiles=DEFAULT_QUANTILES) -> list[dict]:
    """One row per cell: pooled percentiles plus the observed spread."""
    rows = []
    for cell in sorted(
        cells,
        key=lambda c: (c.allocator, c.mu if c.mu is not None else float("inf"),
                       c.frag_intensity or 0.0, c.threads),
    ):
        pooled = cell.pooled(op)
        if pooled is None or not pooled.total:
            continue

        row = {
            "allocator": cell.allocator,
            "mu": cell.mu,
            "frag_intensity": cell.frag_intensity,
            "threads": cell.threads,
            "cross_thread_free": cell.cross_thread_free,
            "reps": cell.reps,
            "samples": pooled.total,
            "mean_ns": pooled.mean,
            "throughput": statistics.median(cell.throughput()),
            "peak_rss_kb": statistics.median(cell.peak_rss_kb()),
        }
        for q in quantiles:
            from .histogram import quantile_label

            label = quantile_label(q)
            row[label] = pooled.quantile(q)
            per_rep = cell.per_rep_quantile(q, op)
            if per_rep:
                spread = summarise(per_rep, point=row[label])
                row[label + "_min"] = spread.minimum
                row[label + "_max"] = spread.maximum
                row[label + "_rel_range"] = spread.relative_range
        row["max_ns"] = pooled.maximum
        rows.append(row)
    return rows


def format_table(rows: list[dict], columns: list[tuple[str, str]]) -> str:
    """Render rows as a fixed-width text table for the terminal and the log."""
    if not rows:
        return "(no data)"

    headers = [title for _, title in columns]
    body = []
    for row in rows:
        body.append([_format_cell(row.get(key)) for key, _ in columns])

    widths = [len(h) for h in headers]
    for line in body:
        for i, cell in enumerate(line):
            widths[i] = max(widths[i], len(cell))

    out = ["  ".join(h.rjust(w) for h, w in zip(headers, widths))]
    out.append("  ".join("-" * w for w in widths))
    for line in body:
        out.append("  ".join(c.rjust(w) for c, w in zip(line, widths)))
    return "\n".join(out)


def _format_cell(value) -> str:
    if value is None:
        return "-"
    if isinstance(value, float):
        if value != value:  # NaN
            return "-"
        if abs(value) >= 1000:
            return f"{value:,.0f}"
        if abs(value) >= 10:
            return f"{value:.1f}"
        return f"{value:.3f}"
    if isinstance(value, int):
        return f"{value:,}"
    return str(value)
