# Allocator Tail Latency Under Memory Pressure

Measurement harness and experiment orchestration for the MSc research project
*Allocator Tail Latency Under Memory Pressure* (Babeș-Bolyai University).

The research question, in one line: **does the ranking of general-purpose memory
allocators by tail allocation latency survive being moved from a clean heap on an
unconstrained machine to a fragmented heap under a hard memory limit?**

Four allocators are compared — glibc `malloc` (ptmalloc2), jemalloc, tcmalloc and
mimalloc — with the memory limit and the fragmentation level treated as controlled,
orthogonal, swept variables, and the **full per-allocation latency distribution** as
the dependent variable rather than throughput or peak RSS.

This repository holds the applied part (Lab5-8): the harness, the orchestrator, the
analysis pipeline, the pilot campaign results, and the report chapters that cite them.

## What is here

| Path | What it is |
|---|---|
| `harness/` | The C11 measurement harness: workload generator, timing, histograms, preconditioner, cgroup control |
| `harness/preload/` | `LD_PRELOAD` interposer that counts allocator page-return syscalls (`madvise`, `munmap`, `mmap`) |
| `tests/` | CTest unit and integration tests for the harness |
| `orchestrator/` | Python campaign runner and analysis pipeline (percentiles, bootstrap CIs, rank stability, attribution) |
| `orchestrator/configs/` | Experiment definitions (P0–P4 of the pilot campaign) |
| `results/` | Committed run records — every number in the report traces back to one of these |
| `docs/` | The report chapters in Markdown; `Lab5_8-Applied-Part.docx` is generated from these |
| `scripts/` | Environment setup, allocator builds, campaign entry points |

## Requirements

- Linux with cgroup v2 (the harness falls back to cgroup v1 and records which it used)
- gcc or clang with C11 support, CMake ≥ 3.16
- Python 3.10+ for the orchestrator
- jemalloc, tcmalloc (gperftools) and mimalloc shared libraries

On Windows this runs inside WSL2. See `scripts/setup_cgroup2.md` for enabling cgroup v2
there, and `docs/environment.md` for what the WSL2 kernel does and does not provide.

## Quick start

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

A two-minute smoke campaign, to check the whole pipeline end to end:

```sh
scripts/run_pilot.sh --smoke
```

Or in the pinned environment, which needs nothing installed on the host but Docker:

```sh
docker compose run --rm atl ctest --test-dir build --output-on-failure
```

## Status

Applied part in progress. See `docs/` for the written chapters and
`results/` for the run records behind them.
