"""Loading and vetting run records.

Every number in the report comes through here, so this module's job is to
refuse data that should not be reported rather than to be permissive. A record
can be syntactically perfect and still be unusable: a histogram that overflowed
has a truncated tail, an outlier buffer that filled has a biased attribution
sample, and a run whose cgroup limit was not actually in force measured
something other than what it claims.

The harness already makes that judgement and records it. This module re-derives
it independently, because the two disagreeing is itself worth knowing, and
because a record written by an older build of the harness may not carry the
verdict at all.
"""

from __future__ import annotations

import json
from dataclasses import dataclass, field
from pathlib import Path

from .histogram import Histogram

SCHEMA = "atl-runrecord-1"

OPS = ("malloc", "calloc", "realloc", "free", "touch")


@dataclass
class Record:
    path: Path
    raw: dict
    histograms: dict[str, Histogram] = field(default_factory=dict)
    response: Histogram | None = None

    # ------------------------------------------------------------ accessors

    @property
    def run_id(self) -> str:
        return self.raw.get("run_id", "")

    @property
    def label(self) -> str:
        return self.raw.get("label", "")

    @property
    def allocator(self) -> str:
        return self.raw.get("allocator", {}).get("name", "unknown")

    @property
    def allocator_version(self) -> str:
        return self.raw.get("allocator", {}).get("version", "unknown")

    @property
    def threads(self) -> int:
        return self.raw.get("workload", {}).get("threads", 0)

    @property
    def cross_thread_free(self) -> float:
        return self.raw.get("workload", {}).get("cross_thread_free_fraction", 0.0)

    @property
    def live_target_bytes(self) -> int:
        return self.raw.get("workload", {}).get("live_target_bytes", 0)

    @property
    def frag_intensity(self) -> float:
        return self.raw.get("precondition", {}).get("intensity", 0.0)

    @property
    def frag_retain(self) -> float:
        return self.raw.get("precondition", {}).get("retain_fraction", 0.0)

    @property
    def preconditioned(self) -> bool:
        return self.frag_retain > 0.0

    @property
    def limit_bytes(self) -> int | None:
        """The memory limit actually in force, or None if there was none."""
        return self.raw.get("cgroup", {}).get("limit_bytes")

    @property
    def mu(self) -> float | None:
        """The pressure axis: the limit as a multiple of its basis.

        Taken from what the campaign recorded rather than recomputed. The
        limit is normally a multiple of the allocator's own measured
        footprint, so dividing the byte count by the live-set target here
        would give a different and misleading number -- 0.904 where the
        campaign meant 0.8.

        Recomputation against the live-set target is kept only as a fallback
        for records written before the axis was recorded explicitly.
        """
        recorded = self.raw.get("pressure", {}).get("mu")
        if recorded is not None:
            return float(recorded)

        limit = self.limit_bytes
        if limit is None or not self.live_target_bytes:
            return None
        return limit / self.live_target_bytes

    @property
    def limit_basis(self) -> str:
        """What the limit is a multiple of: measured_footprint or live_set."""
        return self.raw.get("pressure", {}).get("basis", "none")

    @property
    def cgroup_version(self) -> str:
        return self.raw.get("cgroup", {}).get("version", "none")

    @property
    def interposer_wired(self) -> bool:
        """Whether the interposition mechanism itself works in this run.

        Established by mapping and unmapping a page directly at start-up, so
        it is independent of what any allocator does.
        """
        return bool(self.raw.get("interposer", {}).get("wired", False))

    @property
    def page_events_observed(self) -> bool:
        """Whether this allocator was seen managing pages through libc."""
        interposer = self.raw.get("interposer", {})
        if "observed_events" in interposer:
            return bool(interposer["observed_events"])
        # Older records carried a single conflated flag.
        return bool(interposer.get("effective", False))

    @property
    def attribution_available(self) -> bool:
        """Whether a zero page-return share from this run means anything.

        It means "this allocator released nothing" only when the mechanism is
        wired up AND the allocator is one that routes page management through
        libc. glibc calls mmap through an internal alias that symbol
        interposition cannot reach, so its counters read zero regardless;
        treating that as a measurement would portray glibc as an allocator
        that never releases memory.
        """
        return self.interposer_wired and self.page_events_observed

    @property
    def ops_total(self) -> int:
        return self.raw.get("result", {}).get("ops_total", 0)

    @property
    def wall_clock_s(self) -> float:
        """Seconds between the run starting and finishing, by the wall clock.

        CLOCK_REALTIME, so unlike the monotonic elapsed time this *includes*
        any period the machine spent suspended.
        """
        started = self.raw.get("started_realtime_ns", 0)
        finished = self.raw.get("finished_realtime_ns", 0)
        return (finished - started) / 1e9 if finished > started else 0.0

    @property
    def accounted_s(self) -> float:
        """Seconds the run can account for: measurement plus preconditioning."""
        result = self.raw.get("result", {}).get("elapsed_ns", 0) / 1e9
        pre = self.raw.get("precondition", {}).get("result", {})
        return result + pre.get("elapsed_ns", 0) / 1e9

    @property
    def unaccounted_s(self) -> float:
        """Wall-clock time the run cannot explain.

        A large value means the process was stopped: the machine suspended, or
        it was descheduled for a very long time. Either invalidates the run.
        """
        gap = self.wall_clock_s - self.accounted_s
        return gap if gap > 0 else 0.0

    @property
    def elapsed_s(self) -> float:
        return self.raw.get("result", {}).get("elapsed_ns", 0) / 1e9

    @property
    def throughput(self) -> float:
        return self.ops_total / self.elapsed_s if self.elapsed_s else 0.0

    @property
    def peak_rss_kb(self) -> int:
        return self.raw.get("memory_after", {}).get("vm_hwm_kb", 0)

    @property
    def outliers(self) -> list[dict]:
        return self.raw.get("result", {}).get("outliers", {}).get("events", [])

    @property
    def outliers_dropped(self) -> int:
        return self.raw.get("result", {}).get("outliers", {}).get("dropped", 0)

    @property
    def allocation_failures(self) -> int:
        return self.raw.get("result", {}).get("allocation_failures", 0)

    @property
    def direct_reclaim(self) -> int:
        """Pages scanned in direct reclaim during the run.

        Prefers the cgroup-scoped counter, which only this cgroup contributes
        to, over the system-wide one, which everything on the machine does.
        """
        cg = self.raw.get("cgroup_delta", {})
        if cg.get("pgscan_direct"):
            return cg["pgscan_direct"]
        return self.raw.get("vmstat_delta", {}).get("pgscan_direct", 0)

    @property
    def tuning(self) -> str:
        """The allocator tuning in force, as a stable string.

        Part of a cell's identity. Two runs of the same allocator under
        different settings are not repetitions of each other, and pooling them
        averages distinct policies into one distribution -- which is precisely
        what the design-versus-configuration question needs kept apart.

        Read from the record where present. Older records predate the field,
        so the run id is used as a fallback: the campaign encodes the tuning
        name in it.
        """
        recorded = self.raw.get("allocator", {}).get("tuning")
        if recorded:
            return ";".join(f"{k}={v}" for k, v in sorted(recorded.items()))
        parts = self.run_id.rsplit("-r", 1)[0].split("-")
        for name in ("default", "eager", "lazy", "nomuzzy"):
            if name in parts:
                return name
        return ""

    def cell_key(self) -> tuple:
        """What makes two runs repetitions of the same configuration."""
        return (
            self.allocator,
            self.tuning,
            round(self.mu, 4) if self.mu is not None else None,
            round(self.frag_intensity, 4) if self.preconditioned else None,
            self.threads,
            round(self.cross_thread_free, 4),
        )

    # ------------------------------------------------------------- vetting

    def problems(self) -> list[str]:
        """Reasons this record should not contribute to a reported result."""
        found: list[str] = []

        if self.raw.get("schema") != SCHEMA:
            found.append(f"unknown schema {self.raw.get('schema')!r}")

        for op, hist in self.histograms.items():
            if hist.overflow:
                found.append(
                    f"{op} histogram overflowed {hist.overflow} times: "
                    "the tail is truncated"
                )

        if not self.ops_total:
            found.append("no operations were performed")

        # A run whose wall-clock span vastly exceeds the time it can account
        # for was stopped part-way through: the machine suspended, or the
        # process was descheduled for minutes.
        #
        # This is not hypothetical and it does not fail safely. During the
        # pilot the laptop slept twice. CLOCK_MONOTONIC does not advance across
        # a suspend, so the affected runs reported a perfectly ordinary 18
        # seconds of measurement and were marked usable -- while actually
        # producing a third of the throughput of their own repetition and a
        # maximum thirty times worse (78 ms against 2.6 ms). Nothing else in
        # the pipeline would have caught it; the numbers looked plausible.
        #
        # The threshold is deliberately loose. Normal overhead between the
        # timestamps is setup, teardown and writing the record, which is well
        # under a second; a minute of unexplained time means something stopped.
        if self.unaccounted_s > 60.0:
            found.append(
                f"{self.unaccounted_s / 60:.0f} minutes of wall-clock time are "
                f"unaccounted for ({self.accounted_s:.0f}s of work in "
                f"{self.wall_clock_s / 60:.0f} minutes): the process was "
                f"suspended or stalled during the run"
            )

        if self.allocator == "unknown":
            found.append("the allocator could not be identified")

        return found

    def attribution_problems(self) -> list[str]:
        """Reasons this run's *mechanism shares* should not be reported.

        Kept separate from problems() because the two are not the same
        judgement and conflating them throws away good data.

        A run that filled its outlier buffer has a biased attribution sample:
        the buffer fills in time order, so it kept the early events and
        dropped the late ones, which is backwards when pressure builds over
        the run. But its percentiles are computed from the histograms, which
        are complete and unaffected, so the latency results stand.

        This is not a corner case. jemalloc with dirty_decay_ms:0 releases
        pages so aggressively that it produced a quarter of a million
        above-threshold events in fifteen seconds and overflowed a buffer
        sized for twenty thousand. That is itself a result worth reporting,
        and discarding the run entirely would have hidden it.
        """
        found: list[str] = []
        if self.outliers_dropped:
            found.append(
                f"{self.outliers_dropped:,} outliers dropped: shares from this "
                "run would be biased toward the start of it"
            )
        return found

    @property
    def usable(self) -> bool:
        """Whether the latency distributions from this run can be reported."""
        return not self.problems()

    @property
    def attribution_usable(self) -> bool:
        """Whether the mechanism breakdown from this run can be reported."""
        return self.usable and not self.attribution_problems()

    @property
    def harness_verdict(self) -> bool:
        return bool(self.raw.get("usable", True))


def load(path: str | Path) -> Record:
    path = Path(path)
    with path.open("r", encoding="utf-8") as fh:
        raw = json.load(fh)

    rec = Record(path=path, raw=raw)
    hists = raw.get("result", {}).get("histograms", {})
    for op in OPS:
        h = Histogram.from_json(hists.get(op))
        if h is not None and h.total:
            rec.histograms[op] = h
    rec.response = Histogram.from_json(hists.get("response"))
    return rec


def load_all(
    directory: str | Path,
    pattern: str = "*.json",
    skip_dirs: tuple[str, ...] = ("calibration",),
) -> list[Record]:
    """Load every run record under ``directory``.

    Files that are JSON but are not run records -- a calibration summary, a
    campaign definition someone left in the results tree -- are skipped by
    looking at the schema field. A file that *is* a run record and cannot be
    parsed is raised, never skipped: a campaign quietly missing cells would
    produce a table that looks complete.

    Calibration runs are excluded by default. They are legitimate unconstrained
    runs, but they are made with attribution switched off and a different
    outlier configuration, so pooling them with the baseline cells would mix
    two different measurement setups into one distribution.
    """
    directory = Path(directory)
    records = []

    for path in sorted(directory.rglob(pattern)):
        if any(part in skip_dirs for part in path.parts):
            continue
        try:
            with path.open("r", encoding="utf-8") as fh:
                raw = json.load(fh)
        except json.JSONDecodeError as exc:
            raise ValueError(f"{path}: not valid JSON ({exc})") from exc

        if not isinstance(raw, dict) or raw.get("schema") != SCHEMA:
            continue  # not a run record

        try:
            records.append(load(path))
        except KeyError as exc:
            raise ValueError(
                f"{path}: claims to be a run record but is missing {exc}"
            ) from exc

    return records
