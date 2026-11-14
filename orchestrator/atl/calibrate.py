"""Measuring each allocator's unconstrained footprint, before limiting it.

The pressure axis is a multiple of a footprint, and which footprint is chosen
decides what the axis means. There are two defensible choices and the pilot
showed that the obvious one does not work.

**Relative to the application's live set.** The same absolute limit for every
allocator, so the axis is allocator-independent. This is what was tried first.
It fails in practice: glibc's actual resident footprint for the pilot workload
is about 1.95x the live set, so a limit of 1.05x the live set is roughly half
of what the process needs. The cell was SIGKILLed before producing any data,
and the tightest, most interesting part of the axis was simply missing.

**Relative to each allocator's own measured footprint.** The limit is set from
what that allocator actually used when nothing constrained it, so mu = 1.0
means "exactly as much memory as it asked for" and mu = 0.9 means "ten percent
less than it wanted". Every allocator is squeezed by the same proportion of its
own appetite, which is what makes the *degradation curves* comparable even
though the absolute limits differ.

This module performs the measurement. It is a separate pass rather than part of
the campaign because the footprint has to be known before the limits can be
computed, and because a calibration is worth keeping: it is itself a result,
and re-running the campaign should not silently re-measure it.

Absolute footprints are reported alongside the latency tables, so the reader
can see both how much memory each allocator wanted and how it behaved when
denied some of it. Neither question is answerable from the other.
"""

from __future__ import annotations

import json
import statistics
from dataclasses import dataclass, field
from pathlib import Path

from . import record as record_mod
from . import runner
from .runner import RunSpec


@dataclass
class Calibration:
    """Measured unconstrained footprint per allocator, in bytes."""

    live_target_bytes: int
    peak_rss: dict[str, int] = field(default_factory=dict)
    footprint_ratio: dict[str, float] = field(default_factory=dict)
    throughput: dict[str, float] = field(default_factory=dict)
    workload: dict = field(default_factory=dict)

    def limit_for(self, allocator: str, mu: float) -> int | None:
        """The limit for one cell, or None if this allocator was not measured."""
        peak = self.peak_rss.get(allocator)
        if not peak:
            return None
        return int(peak * mu)

    def to_json(self) -> dict:
        return {
            "live_target_bytes": self.live_target_bytes,
            "peak_rss": self.peak_rss,
            "footprint_ratio": self.footprint_ratio,
            "throughput": self.throughput,
            "workload": self.workload,
        }

    @classmethod
    def from_json(cls, obj: dict) -> "Calibration":
        return cls(
            live_target_bytes=obj["live_target_bytes"],
            peak_rss=obj.get("peak_rss", {}),
            footprint_ratio=obj.get("footprint_ratio", {}),
            throughput=obj.get("throughput", {}),
            workload=obj.get("workload", {}),
        )

    @classmethod
    def load(cls, path: str | Path) -> "Calibration":
        with Path(path).open(encoding="utf-8") as fh:
            return cls.from_json(json.load(fh))

    def save(self, path: str | Path) -> None:
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("w", encoding="utf-8") as fh:
            json.dump(self.to_json(), fh, indent=2)
            fh.write("\n")

    def describe(self) -> str:
        lines = [
            f"live-set target: {self.live_target_bytes / (1 << 20):.0f} MB",
            "",
            f"{'allocator':<12}{'peak RSS':>12}{'ratio':>9}{'ops/s':>14}",
            f"{'-' * 12}{'-' * 12}{'-' * 9}{'-' * 14}",
        ]
        for name in sorted(self.peak_rss):
            lines.append(
                f"{name:<12}"
                f"{self.peak_rss[name] / (1 << 20):>9.0f} MB"
                f"{self.footprint_ratio.get(name, 0):>9.2f}"
                f"{self.throughput.get(name, 0):>14,.0f}"
            )
        lines.append("")
        lines.append(
            "ratio is peak resident set over live-set target: how much memory "
            "the allocator actually held per byte the application asked for."
        )
        return "\n".join(lines)


def measure(
    allocators,
    harness: str | Path,
    interposer: str | Path | None,
    workload: dict,
    output_dir: Path,
    repetitions: int = 2,
    on_event=None,
) -> Calibration:
    """Run each allocator unconstrained and record what it used."""

    def emit(message: str) -> None:
        if on_event:
            on_event(message)

    live_mb = int(workload.get("live_mb", 192))
    live_bytes = live_mb << 20

    args = [
        "--threads", str(workload.get("threads", 4)),
        "--duration", str(workload.get("duration_ms", 15000)),
        "--warmup", str(workload.get("warmup_ms", 3000)),
        "--live-mb", str(live_mb),
        "--max-objects", str(workload.get("max_objects", 1 << 20)),
        "--touch", f"{workload.get('touch', 1.0):g}",
        # Attribution is off during calibration: the only outputs that matter
        # here are the footprint and the throughput, and the procfs reads would
        # cost time for nothing.
        "--no-faults",
        "--outlier-capacity", "0",
    ]
    if workload.get("sizes"):
        args += ["--sizes", workload["sizes"]]
    if not workload.get("pin_threads", True):
        args.append("--no-pin")

    cal = Calibration(live_target_bytes=live_bytes, workload=dict(workload))

    for allocator in allocators:
        peaks: list[int] = []
        rates: list[float] = []

        for rep in range(repetitions):
            run_id = f"calib-{allocator}-r{rep}"
            spec = RunSpec(
                run_id=run_id,
                allocator=allocator,
                out_path=output_dir / f"{run_id}.json",
                limit_bytes=None,
                label=f"calibration, {allocator}, unconstrained",
                harness_args=args + ["--seed", str(20261114 + rep * 7919)],
            )
            emit(f"  measuring {allocator} ({rep + 1}/{repetitions})")
            outcome = runner.run_one(harness, spec, interposer, None, timeout=600)
            if not outcome.ok:
                emit(f"  FAILED {allocator}: {outcome.stderr.strip().splitlines()[-1:]}")
                continue

            rec = record_mod.load(spec.out_path)
            peaks.append(rec.peak_rss_kb * 1024)
            rates.append(rec.throughput)

        if not peaks:
            emit(f"  {allocator}: no usable calibration runs")
            continue

        # The maximum rather than the median: the limit has to be expressed
        # against the worst case the allocator reached, or a cell at mu = 1.0
        # would still be constraining it some of the time.
        peak = max(peaks)
        cal.peak_rss[allocator] = peak
        cal.footprint_ratio[allocator] = peak / live_bytes
        cal.throughput[allocator] = statistics.median(rates)
        emit(
            f"  {allocator}: peak RSS {peak / (1 << 20):.0f} MB "
            f"({peak / live_bytes:.2f}x live set), "
            f"{statistics.median(rates):,.0f} ops/s"
        )

    return cal
