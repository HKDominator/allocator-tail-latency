# Allocator Tail Latency Under Memory Pressure

Measurement harness, experiment orchestration and analysis for the MSc research
project *Allocator Tail Latency Under Memory Pressure* (Babeș-Bolyai
University, Lab5-8, applied part).

The question, in one line: **does the ranking of general-purpose memory
allocators by tail allocation latency survive being moved from a clean heap on
an unconstrained machine to a fragmented heap under a hard memory limit?**

Four allocators are compared — glibc `malloc`, jemalloc, tcmalloc and
mimalloc — with the memory limit and the fragmentation level as controlled,
orthogonal, swept variables, and the **full per-allocation latency
distribution** as the dependent variable rather than throughput or peak RSS.

## What is here

| Path | What it is |
|---|---|
| `harness/` | The C11 measurement harness: workload generator, timing, histograms, preconditioner, cgroup reader |
| `harness/preload/` | `LD_PRELOAD` interposer counting allocator page returns (`madvise`, `munmap`, `mmap`) |
| `tests/` | CTest unit and integration tests for the harness |
| `orchestrator/atl/` | Campaign runner, calibration and analysis — Python standard library only |
| `orchestrator/configs/` | Experiment definitions (`pilot.json`, `smoke.json`) |
| `orchestrator/tests/` | `unittest` suites, including the cross-language histogram check |
| `results/` | Committed run records — every number in the report traces to one of these |
| `docs/` | The report chapters in Markdown; the .docx is generated from them |
| `scripts/` | Build, setup notes, figure and table generation, document generation |

## Requirements

- Linux with cgroup v2 and an enforceable memory limit
- gcc or clang with C11, CMake ≥ 3.16
- Python 3.10+ (no third-party packages for the orchestrator)
- jemalloc, tcmalloc and mimalloc shared libraries
- `python-docx` and `matplotlib`, for the document and figures only

On Windows this runs inside WSL2. **`scripts/setup_environment.md` is the
setup guide**, including the two steps that need root and what this kernel
does and does not provide.

## Running it

```sh
# Build and test
scripts/build.sh

# What can this machine actually measure?
cd orchestrator && python3 -m atl check

# Measure each allocator's unconstrained footprint. Must come first: the
# pressure axis is a multiple of this, not of the live-set target.
python3 -m atl calibrate configs/pilot.json --output ../results

# Run the campaign (56 cells x 3 repetitions)
python3 -m atl run configs/pilot.json --output ../results

# Summarise
python3 -m atl analyse ../results/pilot
```

If the harness is not on `PATH`, pass its location before the subcommand:
`python3 -m atl --harness ~/.cache/atl-build/atl-harness --interposer
~/.cache/atl-build/libatl_preload.so run ...`. Without `--interposer`, page
returns are not counted. A campaign writes to `<output>/<campaign name>/`, so a
re-run on another machine needs its own `--output` root or it will resume into
the existing records.

`atl check` reports which allocators are installed and whether a memory limit
can be enforced. A campaign that needs a limit **refuses to start** when one
cannot be applied, rather than quietly measuring an unconstrained heap and
producing a complete-looking set of results describing nothing.

Then, for the report:

```sh
python scripts/make_tables.py results/pilot > docs/tables.md
python scripts/make_figures.py results/pilot --out docs/figures
python scripts/build_document.py --out ../Lab5_8-Applied-Part.docx
```

In the pinned environment, which needs nothing installed but Docker:

```sh
docker compose run --rm test
```

## Things worth knowing before reading the numbers

These were all measured rather than assumed, and each one changes what the
results can be taken to mean. They are stated at greater length in the
modelling chapter.

**The platform has its own tail.** Every run calibrates the clock against
itself first: back-to-back reads with nothing in between. Under WSL2 the median
pair costs 28 ns and p99.9 41 ns, but the worst single sample of a run is
68 µs in the median run and up to 726 µs. Those stalls carry no page faults and
no context switches, because they happen at the hypervisor where no guest
counter can see them; on bare metal, on the same CPU model, the median run's
worst pair is 4.3 µs. A percentile is therefore compared against the *same*
percentile of that idle distribution, never against its maximum — p99.9 against
idle p99.9.

**The pressure axis is relative to measured footprint.** These allocators hold
between 1.6 and 2.3 times the live set even unconstrained, so a limit set as a
multiple of the live-set target is below what the process needs to exist, and
the cell is killed before producing data. Limits are multiples of each
allocator's own calibrated peak RSS.

**Swap is part of the experiment, not a detail.** The live set is touched
anonymous memory. With swap at zero the kernel cannot reclaim it at all, so a
hard limit is a cliff rather than a gradient and there is no reclaim path for an
allocation to pay for.

**Page-return attribution is not available for every allocator.** The
interposer sees only what an allocator routes through libc. jemalloc and
mimalloc are visible; glibc calls `mmap` through an internal alias that symbol
interposition cannot reach, and tcmalloc prefers `sbrk` and does not release
unless asked. The run record carries "the mechanism is wired up" and "this
allocator was seen releasing pages" as separate fields, so a zero is never read
as "it released nothing".

**The instrument costs memory, and that memory is inside the limit.** The
figure is computed and recorded per run.

**The allocator version is part of the experiment.** Distributions ship
different versions, and mimalloc 3.0.1 behaves very differently from the 2.1.2
the pilot used. The harness records the version it actually loaded in every
run. To run against a specific build instead of the system copy, point
`ATL_<NAME>_LIB` at it (e.g. `ATL_MIMALLOC_LIB=/path/to/libmimalloc.so.2`); a
path that does not exist is an error, not a fallback.

## Reproducing a single run

Every run record is self-contained: the configuration that produced it, the
environment it ran in, the raw histograms, the captured outliers and the kernel
counters. To repeat one, read its `workload` and `pressure` blocks and pass the
same arguments to `atl-harness`; the seed is recorded, so the workload is
identical.

```sh
python scripts/inspect_runs.py results/pilot | less
```
