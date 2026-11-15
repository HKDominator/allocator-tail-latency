"""Expanding a campaign definition into runs, and executing them.

A campaign is a JSON file describing a factorial design: lists of allocators,
memory limits, fragmentation intensities, thread counts and cross-thread free
fractions, expanded into their cross product and repeated.

Two decisions here are methodological rather than practical.

**Factorial, not one-factor-at-a-time.** Sweeping one variable while holding
the others fixed cannot estimate an interaction, and one of the hypotheses is
explicitly about an interaction: that fragmentation is nearly free when memory
is plentiful and expensive when it is not. Only a crossed design can answer
that.

**Randomised execution order.** Runs are shuffled, deterministically from the
campaign seed. A campaign executed in nested-loop order confounds every factor
with time: the machine warms up, background work comes and goes, and the last
allocator measured is measured under different conditions from the first.
Shuffling converts that from a systematic bias into noise, which repetitions
can then average out.

The limit is expressed as a multiple of the live-set target rather than in
bytes, so one point on the pressure axis means the same thing for allocators
whose footprints differ.
"""

from __future__ import annotations

import itertools
import json
import random
import time
from dataclasses import dataclass, field
from pathlib import Path

from . import runner
from .calibrate import Calibration
from .runner import RunSpec


@dataclass
class Cell:
    """One configuration, before repetition."""

    experiment: str
    allocator: str
    mu: float | None  # limit as a multiple of the live-set target
    frag_intensity: float | None  # None means a clean heap
    threads: int
    cross_thread_free: float
    lifetime: str
    extra_args: list[str] = field(default_factory=list)
    env_name: str = ""
    env: dict = field(default_factory=dict)

    def key(self) -> str:
        parts = [
            self.experiment,
            self.allocator,
            "mu" + ("inf" if self.mu is None else f"{self.mu:g}"),
            "frag" + ("none" if self.frag_intensity is None else f"{self.frag_intensity:g}"),
            f"t{self.threads}",
            f"x{self.cross_thread_free:g}",
            self.lifetime,
        ]
        if self.env_name:
            parts.append(self.env_name)
        return "-".join(parts).replace(".", "_")

    def describe(self) -> str:
        limit = "unlimited" if self.mu is None else f"mu={self.mu:g}"
        frag = "clean" if self.frag_intensity is None else f"frag={self.frag_intensity:g}"
        return (
            f"{self.experiment} {self.allocator} {limit} {frag} "
            f"threads={self.threads} xfree={self.cross_thread_free:g}"
            + (f" tuning={self.env_name}" if self.env_name else "")
        )


@dataclass
class Campaign:
    name: str
    seed: int
    repetitions: int
    workload: dict
    experiments: list[dict]
    output_dir: Path
    #: Measured unconstrained footprints. When present, mu is a multiple of
    #: each allocator's own peak RSS rather than of the live-set target, which
    #: is what makes the degradation curves comparable across allocators whose
    #: appetites differ by a factor of two.
    calibration: Calibration | None = None

    @classmethod
    def from_file(cls, path: str | Path, output_dir: str | Path | None = None):
        path = Path(path)
        with path.open("r", encoding="utf-8") as fh:
            cfg = json.load(fh)

        return cls(
            name=cfg["name"],
            seed=cfg.get("seed", 20261114),
            repetitions=cfg.get("repetitions", 3),
            workload=cfg.get("workload", {}),
            experiments=cfg["experiments"],
            output_dir=Path(output_dir or cfg.get("output_dir", "results")),
        )

    # ------------------------------------------------------------ expansion

    def cells(self) -> list[Cell]:
        out: list[Cell] = []
        for exp in self.experiments:
            allocators = exp.get("allocators", ["glibc"])
            mus = exp.get("mu", [None])
            frags = exp.get("frag_intensity", [None])
            threads = exp.get("threads", [self.workload.get("threads", 4)])
            xfrees = exp.get("cross_thread_free", [0.0])
            lifetimes = exp.get("lifetime", ["random"])
            # Each tuning is a named set of environment variables. "default"
            # with no variables is what makes the shipped configuration an
            # explicit, recorded condition rather than an implicit one.
            tunings = exp.get("tunings", [{"name": "", "env": {}}])

            for a, mu, frag, t, x, lt, tuning in itertools.product(
                allocators, mus, frags, threads, xfrees, lifetimes, tunings
            ):
                if t == 1 and x > 0.0:
                    # Cross-thread frees are impossible on one thread. Dropping
                    # the cell is right, but it must be visible rather than
                    # silently producing a run that does not do what its name
                    # says.
                    continue
                out.append(
                    Cell(
                        experiment=exp["id"],
                        allocator=a,
                        mu=mu,
                        frag_intensity=frag,
                        threads=t,
                        cross_thread_free=x,
                        lifetime=lt,
                        extra_args=list(exp.get("extra_args", [])),
                        env_name=tuning.get("name", ""),
                        env=dict(tuning.get("env", {})),
                    )
                )
        return out

    def live_target_bytes(self) -> int:
        return int(self.workload.get("live_mb", 256)) << 20

    def limit_bytes_for(self, cell: Cell) -> int | None:
        """The absolute limit for one cell.

        Relative to the allocator's measured footprint when a calibration is
        available, and to the live-set target otherwise. The difference is not
        cosmetic: for the pilot workload glibc holds about 1.95x the live set,
        so a limit of 1.05x the live set is roughly half what the process needs
        and the cell dies before producing anything.
        """
        if cell.mu is None:
            return None
        if self.calibration is not None:
            limit = self.calibration.limit_for(cell.allocator, cell.mu)
            if limit is not None:
                return limit
        return int(self.live_target_bytes() * cell.mu)

    def specs(self) -> list[RunSpec]:
        """Every run, in randomised order."""
        specs: list[RunSpec] = []

        for cell in self.cells():
            for rep in range(self.repetitions):
                run_id = f"{cell.key()}-r{rep}"
                args = self._harness_args(cell, rep)
                specs.append(
                    RunSpec(
                        run_id=run_id,
                        allocator=cell.allocator,
                        out_path=self.output_dir / self.name / f"{run_id}.json",
                        limit_bytes=self.limit_bytes_for(cell),
                        limit_mode=self.workload.get("limit_mode", "max"),
                        swap_factor=float(self.workload.get("swap_factor", 1.0)),
                        label=cell.describe(),
                        harness_args=args,
                        env=dict(cell.env),
                    )
                )

        # Deterministic shuffle: the order is random with respect to the
        # factors but reproducible from the campaign seed, so a re-run executes
        # in the same order and a reviewer can check that it did.
        rng = random.Random(self.seed)
        rng.shuffle(specs)
        return specs

    def _harness_args(self, cell: Cell, rep: int) -> list[str]:
        w = self.workload
        args = [
            "--threads", str(cell.threads),
            "--duration", str(w.get("duration_ms", 20000)),
            "--warmup", str(w.get("warmup_ms", 5000)),
            "--live-mb", str(w.get("live_mb", 256)),
            "--max-objects", str(w.get("max_objects", 1 << 20)),
            "--lifetime", cell.lifetime,
            "--cross-thread-free", f"{cell.cross_thread_free:g}",
            "--touch", f"{w.get('touch', 1.0):g}",
            # Each repetition gets its own seed, so repetitions are genuinely
            # independent draws of the workload rather than the identical
            # workload timed repeatedly. Derived from the campaign seed, so the
            # whole set is still reproducible.
            "--seed", str(self.seed + rep * 7919),
            "--outlier-threshold", str(w.get("outlier_threshold_ns", 50000)),
            "--outlier-capacity", str(w.get("outlier_capacity", 20000)),
            "--fault-refresh", str(w.get("fault_refresh_ops", 256)),
        ]
        if w.get("sizes"):
            args += ["--sizes", w["sizes"]]
        if w.get("rate"):
            args += ["--rate", str(w["rate"])]
        if not w.get("pin_threads", True):
            args.append("--no-pin")
        if not w.get("capture_faults", True):
            args.append("--no-faults")

        if cell.mu is not None:
            basis = ("measured_footprint" if self.calibration is not None
                     and cell.allocator in self.calibration.peak_rss
                     else "live_set")
            args += ["--mu", f"{cell.mu:g}", "--limit-basis", basis]

        if cell.frag_intensity is not None:
            args += [
                "--frag-intensity", f"{cell.frag_intensity:g}",
                "--frag-retain", f"{w.get('frag_retain', 0.5):g}",
                "--frag-footprint-mb", str(w.get("frag_footprint_mb",
                                                 w.get("live_mb", 256))),
            ]

        args += cell.extra_args
        return args


@dataclass
class CampaignResult:
    completed: list[runner.RunOutcome] = field(default_factory=list)
    failed: list[runner.RunOutcome] = field(default_factory=list)
    skipped: list[RunSpec] = field(default_factory=list)
    elapsed_s: float = 0.0

    @property
    def total(self) -> int:
        return len(self.completed) + len(self.failed) + len(self.skipped)


def execute(
    campaign: Campaign,
    harness: str | Path,
    interposer: str | Path | None,
    strategy: str | None,
    resume: bool = True,
    dry_run: bool = False,
    timeout: float = 900.0,
    on_event=None,
) -> CampaignResult:
    """Run a campaign, optionally skipping runs whose records already exist."""

    def emit(message: str) -> None:
        if on_event:
            on_event(message)

    specs = campaign.specs()
    result = CampaignResult()
    started = time.monotonic()

    for index, spec in enumerate(specs, start=1):
        prefix = f"[{index}/{len(specs)}]"

        if resume and spec.out_path.exists():
            result.skipped.append(spec)
            emit(f"{prefix} skip   {spec.describe()} (record exists)")
            continue

        if dry_run:
            cmd = runner.build_command(harness, spec, strategy)
            result.skipped.append(spec)
            emit(f"{prefix} would run {spec.describe()}\n          {' '.join(cmd)}")
            continue

        emit(f"{prefix} run    {spec.describe()}")
        outcome = runner.run_one(harness, spec, interposer, strategy, timeout)

        if outcome.ok:
            result.completed.append(outcome)
        else:
            result.failed.append(outcome)
            # Failures are reported as they happen and the campaign continues.
            # Stopping would lose the runs already done; retrying would hide a
            # systematic problem behind an eventual success.
            detail = outcome.stderr.strip().splitlines()
            if outcome.killed_by_oom:
                emit(f"{prefix} KILLED {spec.describe()} -- the kernel could not "
                     f"fit this workload in this limit")
            else:
                emit(f"{prefix} FAILED {spec.describe()} (exit {outcome.returncode})")
            for line in detail[-4:]:
                emit(f"          {line}")

    result.elapsed_s = time.monotonic() - started

    # A run that died leaves no record, so without this the analysis cannot
    # tell "this cell was never run" from "this cell could not survive its
    # memory limit". In a study about memory limits the second is a result,
    # and the most interesting kind: it is the point at which an allocator
    # stops being able to do the job at all.
    _write_failures(campaign, result)
    return result


def _write_failures(campaign: Campaign, result: CampaignResult) -> None:
    path = campaign.output_dir / campaign.name / "failures.json"
    entries = []
    for outcome in result.failed:
        spec = outcome.spec
        entries.append({
            "run_id": spec.run_id,
            "allocator": spec.allocator,
            "label": spec.label,
            "limit_bytes": spec.limit_bytes,
            "limit_mode": spec.limit_mode,
            "returncode": outcome.returncode,
            "killed_by_oom": outcome.killed_by_oom,
            "reason": ("the kernel could not fit this workload in this limit"
                       if outcome.killed_by_oom
                       else outcome.stderr.strip().splitlines()[-1:] or ["unknown"]),
        })

    payload = {
        "schema": "atl-failures-1",
        "campaign": campaign.name,
        "attempted": result.total,
        "failed": len(entries),
        "runs": entries,
    }
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("w", encoding="utf-8") as fh:
            json.dump(payload, fh, indent=2)
            fh.write("\n")
    except OSError:
        pass
