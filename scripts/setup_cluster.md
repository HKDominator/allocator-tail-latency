# Moving the campaign to a Linux cluster

The pilot in `docs/chapter5-case-study.md` ran on WSL2 on a laptop, under a
hypervisor whose worst idle clock sample is 26 to 180 microseconds across runs
(§4.5.2; the 3.4 ms figure an earlier draft of this runbook quoted is a
different measurement and the chapter is the one with run records behind it).
A cluster can do better,
and may provide two things WSL2 could not — PSI and usable eBPF — which is
what H3 failed for. But a shared cluster also takes away the thing the pilot
depended on: an unprivileged, writable cgroup in which to set a memory limit.

**That is the whole question. Everything else here is routine.**

Work through the phases in order. Each ends in a check you can fail, and
failing one tells you what to do rather than leaving you guessing. Phase 3 is
the go/no-go; do not install or build anything beyond Phase 2 before you know
its answer.

`scripts/setup_environment.md` remains the reference for a machine you own.
This document is for one you do not.

---

## Phase 0 — Find out what the cluster is

Nothing here changes anything, and none of it needs privileges.

```sh
sh scripts/cluster_probe.sh 2>&1 | tee probe-login.txt
```

Then **run it again inside a job allocation**, because the cgroup answers are
the ones that differ and the compute node is where the campaign will run:

```sh
# Slurm
salloc --nodes=1 --exclusive --time=00:20:00
sh scripts/cluster_probe.sh 2>&1 | tee probe-compute.txt

# PBS / Torque
qsub -I -l nodes=1:ppn=16,walltime=00:20:00
sh scripts/cluster_probe.sh 2>&1 | tee probe-compute.txt

# no scheduler
sh scripts/cluster_probe.sh 2>&1 | tee probe-compute.txt
```

Keep both files. The sections that decide everything are **cgroup v2**,
**Memory and swap**, and **Allocators under test**.

Known-good reference: on the WSL2 machine the pilot ran on, the probe reports
mechanism 1 *unusable* (the shell starts in `/init.scope`, outside the
delegated subtree) and mechanism 2 *working*. A cluster that reports the same
pair is fine. A cluster that reports neither needs Phase 3.

### Never benchmark on a login node

Login nodes are shared with everyone's editors and compilers. Any latency
percentile measured there is a measurement of other people. Use them to build
and to submit, nothing else.

---

## Phase 1 — Get the code there

The repository carries `results/` — about 145 MB of committed run records.
You need those only to compare against the WSL2 pilot, and not on the first
pass.

```sh
# Lean clone: history and code, no results blobs
git clone --filter=blob:none https://github.com/HKDominator/allocator-tail-latency.git
cd allocator-tail-latency
git sparse-checkout set --no-cone '/*' '!/results'
```

If the cluster has no outbound network — common — push from your laptop
instead:

```sh
rsync -av --exclude results --exclude .git/modules \
      /c/Scoala/UBB/Research/allocator-tail-latency/ cluster:~/allocator-tail-latency/
```

### Toolchain

Required: C11 compiler, CMake ≥ 3.16, Python ≥ 3.10 (standard library only —
the orchestrator imports nothing else, deliberately, so there is no pip step
and no virtualenv).

Cluster defaults are often older than both. If the probe found a module
system:

```sh
module avail 2>&1 | tr ' ' '\n' | grep -iE 'gcc|cmake|python|jemalloc|gperf|mimalloc'
module load GCC CMake Python          # names vary per site
gcc --version && cmake --version && python3 --version
```

Record the exact module names you loaded. They belong in the platform table
of the chapter, and a run you cannot reproduce is not a result.

### The allocators

glibc needs nothing. The other three are shared libraries the harness loads
through `LD_PRELOAD`, and `python3 -m atl check` will say `NOT INSTALLED`
until it can find them.

If the probe found them in the loader cache, or a module provides them, you
are done. Otherwise build them into `$HOME` — no privileges needed. Pin these
versions: they are the ones in the pilot's platform table, and jemalloc's
decay behaviour and tcmalloc's release policy have both changed between
releases in ways that move these results.

```sh
mkdir -p ~/opt/src && cd ~/opt/src

# jemalloc 5.3.0
curl -LO https://github.com/jemalloc/jemalloc/releases/download/5.3.0/jemalloc-5.3.0.tar.bz2
tar xf jemalloc-5.3.0.tar.bz2 && cd jemalloc-5.3.0
./configure --prefix=$HOME/opt && make -j8 && make install && cd ..

# gperftools tcmalloc 2.15  (the pilot used the minimal variant)
curl -LO https://github.com/gperftools/gperftools/releases/download/gperftools-2.15/gperftools-2.15.tar.gz
tar xf gperftools-2.15.tar.gz && cd gperftools-2.15
./configure --prefix=$HOME/opt --enable-minimal && make -j8 && make install && cd ..

# mimalloc 2.1.2
git clone --branch v2.1.2 --depth 1 https://github.com/microsoft/mimalloc.git
cd mimalloc && cmake -S . -B out -DCMAKE_INSTALL_PREFIX=$HOME/opt -DMI_BUILD_STATIC=OFF
cmake --build out -j8 && cmake --install out && cd ..

export LD_LIBRARY_PATH=$HOME/opt/lib:$LD_LIBRARY_PATH
echo 'export LD_LIBRARY_PATH=$HOME/opt/lib:$LD_LIBRARY_PATH' >> ~/.bashrc
```

### A change you will need if you build them into `$HOME`

**`atl check` will still say `NOT INSTALLED`.** `SEARCH_PATHS` in
`orchestrator/atl/runner.py` is a fixed list of system directories —
`/usr/lib/x86_64-linux-gnu`, `/usr/lib64`, `/usr/lib`, `/usr/local/lib*`,
`/lib/x86_64-linux-gnu`. It does not consult the loader cache and it has no
notion of `$HOME` or `LD_LIBRARY_PATH`, because every machine the harness has
run on so far had the allocators packaged. A no-sudo cluster is the first that
will not.

This is the one code change a cluster move needs up front. Make the search
path configurable rather than adding another hard-coded directory:

```python
# orchestrator/atl/runner.py, replacing the SEARCH_PATHS literal

#: Where to look for the allocator shared objects.
#:
#: A cluster user cannot install packages, so the allocators get built into a
#: prefix under $HOME. ATL_ALLOCATOR_PATH names such a prefix's lib directory;
#: LD_LIBRARY_PATH is honoured too, since that is already set to load them.
#: Both come first: an explicitly chosen build should win over a system copy
#: of a different version.
def _search_paths() -> list[str]:
    extra: list[str] = []
    for var in ("ATL_ALLOCATOR_PATH", "LD_LIBRARY_PATH"):
        extra += [p for p in os.environ.get(var, "").split(os.pathsep) if p]
    return extra + _SYSTEM_SEARCH_PATHS
```

and call `_search_paths()` in `find_allocator_library` in place of
`SEARCH_PATHS`. Then:

```sh
export ATL_ALLOCATOR_PATH=$HOME/opt/lib
```

Two things to keep when you do it. The resolved absolute path of each library
is what goes into `LD_PRELOAD` and into the run record, so a record still says
exactly which file was loaded — do not replace that with a bare soname. And
`ALLOCATOR_LIBRARIES` lists `libmimalloc.so.2.0` before `libmimalloc.so.2`;
a source build may produce only the latter, which is fine, but check `atl
check` names the file you expect rather than an older system copy that
happened to match first.

Add a unit test next to the existing ones in `orchestrator/tests/` — a prefix
in `ATL_ALLOCATOR_PATH` is found, and system paths still resolve when it is
unset.

The version actually loaded is probed at run time and written into every run
record, so a mismatch shows up in the data rather than silently.

---

## Phase 2 — Build and test

```sh
ATL_BUILD_DIR=$HOME/.cache/atl-build bash scripts/build.sh
```

`bash scripts/build.sh` rather than `scripts/build.sh`: the file is committed
without the executable bit, so invoking it directly fails with permission
denied. Running it through `bash` works whatever the mode is.

That configures, builds and runs the CTest suite. It must be green before
anything else. It includes a cross-language check that the C histogram and the
Python reader agree, which is the one failure that would corrupt every number
downstream without looking wrong.

Build artefacts, needed by every command below:

```sh
export ATL_HARNESS=$HOME/.cache/atl-build/atl-harness
export ATL_PRELOAD=$HOME/.cache/atl-build/libatl_preload.so
```

Then:

```sh
cd orchestrator
python3 -m atl --harness "$ATL_HARNESS" --interposer "$ATL_PRELOAD" check
```

Read its **Memory limit** line. That is Phase 3's answer, in the orchestrator's
own words.

---

## Phase 3 — The go/no-go: can a memory limit be enforced?

The pressure axis is a cgroup v2 memory limit, and the orchestrator supports
two mechanisms because they fail in different circumstances
(`orchestrator/atl/runner.py`, `memory_limit_strategy`):

- **`direct`** — create a child cgroup and move into it. Needs a writable
  cgroup subtree *and* write access to the common ancestor of the current and
  target cgroups, which is cgroup v2's delegation rule.
- **`systemd`** — ask the user's systemd manager for a scope with `MemoryMax`.
  Works across a delegation boundary because the manager creates the process
  inside the scope rather than migrating one in. Needs a session D-Bus and a
  live `user@UID.service`.

`atl check` reports which, if either, works. `atl run` **refuses to start** a
campaign that needs a limit when neither does, rather than quietly measuring
an unconstrained heap and producing a complete-looking set of results
describing nothing. Do not reach for `--allow-unlimited` to get past that
message; see 3.4 for what it actually leaves you with.

### If either mechanism works

Go to Phase 4. Also confirm from the probe that **swap exists** and
`memory.swap.max` is writable. Swap is not a tuning knob here — it decides
which experiment is running. The live set is touched anonymous memory; with
swap at zero the kernel cannot reclaim it at all, so the limit is a cliff
rather than a gradient and there is no reclaim path for an allocation to pay
for. HPC nodes very often run with swap off. If this one does, you are
measuring the swap-free condition — which is legitimate and is what a
Kubernetes container sees, but it is a *different* condition from the pilot's
and the chapter must say so rather than compare the two as though they match.

### If neither works

Expected on a Slurm compute node: the step runs in a cgroup owned by
`slurmstepd`, there is no user systemd session, and the directory is not
writable. Four options, best first.

#### 3.1 Ask the administrators — two specific, small requests

Both are standard, neither grants privilege, and either one alone is enough.
Wording to send is in Appendix A.

1. `loginctl enable-linger $USER`, so the user systemd manager stays alive and
   `systemd-run --user --scope -p MemoryMax=...` works. This is the mechanism
   the pilot used.
2. cgroup delegation for the job step — on Slurm, `ConstrainRAMSpace` with a
   delegated subtree, or any configuration where the step's own cgroup
   directory is writable by the job owner. Containerised CI does this routinely.

#### 3.2 Rootless Podman

If the probe found `podman`, a rootless container gets a memory limit through
the user's own cgroup delegation, and `Dockerfile` / `docker-compose.yml`
already pin the environment:

```sh
podman build -t atl .
podman run --rm --memory=400m --memory-swap=800m \
           -v "$PWD/results:/work/results:Z" atl \
           python3 -m atl check
```

The container usually runs as cgroup root, which the runner handles — that is
the second candidate in `delegated_cgroup_root()`. Check `atl check` inside
the container before trusting it. Note that `--memory` is `memory.max`, a hard
wall; see 3.3 on what that changes. Apptainer and Singularity do **not** help:
they apply cgroup limits only with privilege.

#### 3.3 One scheduler job per cell, limit set by the scheduler

Slurm's `--mem` is itself a cgroup memory limit, so the scheduler can apply
what the orchestrator cannot. This needs a code change and it changes the
semantics, so read both parts.

The change, in `orchestrator/atl/runner.py`:

- add a strategy `EXTERNAL` alongside `DIRECT` and `SYSTEMD`, returned by
  `memory_limit_strategy()` when `ATL_EXTERNAL_LIMIT_BYTES` is set;
- on that strategy, skip `CgroupLimit` entirely — the limit is already on the
  process's own cgroup — but still read `memory.events` and `memory.stat` from
  `own_cgroup_path()`, because the attribution model depends on knowing
  whether the limit bound;
- record the mechanism and the knob in the run record. Do not let an
  externally-limited run claim the same `pressure` provenance as a
  self-limited one.

The semantics, which matter more than the code: Slurm's `--mem` sets
`memory.max`, a hard wall, and so does the pilot — `pilot.json` sets
`limit_mode: "max"` and `campaign.py` defaults to it. `memory.high` is retained
as a separate condition rather than as the primary knob, which is what §4.3.1
specifies. The hazard a hard wall carries is real and was measured, not
assumed: `memory.max` kills the process when reclaim cannot free enough, a cell
that dies yields no latency distribution, and a cell at 1.05× the live-set
target was SIGKILLed before producing data. What changed after that was the
*basis* of the multiplier, not the knob: limits became multiples of each
allocator's own calibrated footprint. See the `LIMIT_HIGH` and
`DEFAULT_SWAP_FACTOR` commentary in `runner.py`.

So this route reproduces the *cliff* regime, not the gradient. It can
establish survival thresholds — which is how H5 is already expressed in
section 5.5, and how the mimalloc OOM-kill was found — but it cannot produce
the µ = 0.90 latency rows that H1 and H2 rest on. Treat it as a complement to
the WSL2 pilot, not a replacement.

Driving it, once the change is in:

```sh
python3 -m atl run configs/pilot.json --dry-run     # enumerate the cells
# then submit one job per cell, each with --mem set from the cell's limit
```

Resume is built in: a run whose record already exists is skipped
(`campaign.py`, the `resume` branch), so a job that dies or hits its walltime
can be resubmitted and will pick up where it stopped. That makes a Slurm array
job over cells safe to retry.

#### 3.4 Measure what is measurable, and say so

With no limit at all, one part of the study still works and is still worth
having: the **unconstrained clean-heap baseline** of section 5.2, which is the
reference ranking H2 is judged against. On bare metal with a quiet node that
baseline would be far better than the laptop's, and the comparison "the same
baseline measured without a hypervisor" is a real contribution to the
validity discussion in 4.10.

```sh
python3 -m atl run configs/pilot.json --allow-unlimited ...
```

What you may **not** do is report pressure cells from such a run. There are
none — every cell measured an unconstrained heap. Also re-measure the clock
noise floor (Phase 6, step 4) even if you do nothing else: on bare metal the
26-to-180-microsecond worst sample should shrink, and that number currently
constrains every claim in the chapter. Measured outcome, December 2026: on the
cluster it did not shrink much -- p99.9 improved by about a fifth and the worst
single sample stayed inside the laptop's band -- because that box is a KVM
guest rather than bare metal.

---

## Phase 4 — Smoke test the pipeline

Two minutes, measures nothing, and exercises expansion, execution, record
writing, loading, pooling and the tables. Its job is to fail when the pipeline
is broken, which is a different job from producing results.

```sh
cd orchestrator
python3 -m atl --harness "$ATL_HARNESS" --interposer "$ATL_PRELOAD" \
        run configs/smoke.json --output ~/atl-results
python3 -m atl analyse ~/atl-results/smoke
```

Do not read any percentile from this. The runs are too short and the live set
too small for one to mean anything.

---

## Phase 5 — Calibrate. This must come first

```sh
python3 -m atl --harness "$ATL_HARNESS" --interposer "$ATL_PRELOAD" \
        calibrate configs/pilot.json --output ~/atl-results
```

The pressure axis is a multiple of each allocator's **own measured peak
resident set**, not of the live-set target. These allocators hold 1.6 to 1.8
times the live set even unconstrained, so a limit expressed against the target
is below what the process needs to exist and the cell is killed before
producing data.

Calibration is per machine. Reusing the laptop's numbers on the cluster would
set every limit from the wrong footprint — which is exactly the error that
section 5.8 documents, where an inflated footprint loosened every derived
limit and hid the cells where the limit binds.

**Check these numbers before going on.** They should land near the corrected
column of the table in 5.8: glibc 307 MB, jemalloc 349 MB, tcmalloc 317 MB,
mimalloc 348 MB, at ratios of 1.60–1.82 to the 192 MB live-set target. A ratio
above about 2.0 means something is inflating the footprint; find it before
spending machine time, because every limit downstream is derived from it.

---

## Phase 6 — Run the pilot

Same config as the laptop pilot, so the two are comparable: 51 cells × 3
repetitions = 168 runs, about fifty minutes, plus calibration.

Write the results somewhere other than `results/pilot/`. Keep the laptop
campaign intact.

```sh
python3 -m atl --harness "$ATL_HARNESS" --interposer "$ATL_PRELOAD" \
        run configs/pilot.json --output ~/atl-results
python3 -m atl analyse ~/atl-results/pilot
```

Before a run that will be reported, in this order:

1. **One node, exclusively.** `--exclusive` on Slurm. A node shared with
   another job makes every percentile a measurement of that job.
2. **Pin threads.** `pin_threads` is in the workload config; on a multi-socket
   node also keep the process on one socket (`numactl --cpunodebind=0
   --membind=0`) so a tail event is not a NUMA artefact.
3. **Record THP and the governor.** The harness writes both into the run
   record. Do not change them silently between campaigns — the laptop ran with
   THP `[always]`, and hugepages are among the largest variance sources here.
4. **Keep the noise floor.** Every run calibrates the clock against itself and
   records it. A percentile is compared against the *same* percentile of that
   idle distribution, never against its maximum. If the cluster's p99.9 idle
   pair comes out far below the laptop's 42 ns, say so: it widens what can be
   argued from.
5. **Walltime.** Ask for at least 90 minutes for the pilot. If a job is killed
   mid-campaign, resubmit — resume skips the runs already recorded.

A batch script, to adapt:

```sh
#!/bin/sh
#SBATCH --job-name=atl-pilot
#SBATCH --nodes=1
#SBATCH --exclusive
#SBATCH --time=02:00:00
#SBATCH --output=atl-pilot-%j.out

module load GCC CMake Python          # the modules you recorded in Phase 1
export LD_LIBRARY_PATH=$HOME/opt/lib:$LD_LIBRARY_PATH
export ATL_HARNESS=$HOME/.cache/atl-build/atl-harness
export ATL_PRELOAD=$HOME/.cache/atl-build/libatl_preload.so

cd "$HOME/allocator-tail-latency/orchestrator" || exit 1

python3 -m atl --harness "$ATL_HARNESS" --interposer "$ATL_PRELOAD" check || exit 1

python3 -m atl --harness "$ATL_HARNESS" --interposer "$ATL_PRELOAD" \
        calibrate configs/pilot.json --output "$HOME/atl-results" || exit 1

python3 -m atl --harness "$ATL_HARNESS" --interposer "$ATL_PRELOAD" \
        run configs/pilot.json --output "$HOME/atl-results" || exit 1

python3 -m atl analyse "$HOME/atl-results/pilot"
```

The `atl check` line is load-bearing: it fails the job before it spends an
hour, if the node turns out not to provide what the login node did.

---

## Phase 7 — What the cluster might unlock

Check these from the probe output. The first is the most valuable thing a
cluster can offer this project.

**H3 — the one failed hypothesis.** It failed for an instrumental reason, not
a conceptual one: fault and context-switch counters cost a syscall, so their
baseline is refreshed every 256 operations, and 98.6% of captured events carry
a window wider than a single call. Evidence spread over 256 operations is not
evidence about one of them, so it is discarded, leaving 77–98% of above-floor
events unexplained. The fix the plan originally specified is eBPF, which the
WSL2 kernel could not provide. If the probe found `/sys/kernel/btf/vmlinux`
*and* `bpftrace` *and* `perf_event_paranoid ≤ 2`, that fix is available here,
and H3 becomes answerable. This is the strongest reason to move to the
cluster.

Worth knowing before you plan around it: the probe reports BTF *present* on
the WSL2 laptop too, which is narrower than `setup_environment.md` claims —
what is missing there is `bpftrace`, not BTF. So re-test the premise rather
than inheriting it, on both machines. BTF alone does not prove a probe will
attach.

**PSI.** If `/proc/pressure/memory` exists, reclaim pressure can be read
directly instead of inferred from `memory.stat`'s `pgscan_direct` and
`pgsteal_direct`. Section 4.6.1 states the substitution; with PSI it can state
the real thing.

**A bigger machine.** The 192 MB live-set target was chosen to fit a 13.8 GB
laptop with room to attempt several runs. With more RAM the live set can grow
toward something service-shaped, and the thread axis past 4. Changing it makes
the campaigns incomparable, so if you do, run the 192 MB configuration too.

---

## Phase 8 — Bring the results back

```sh
rsync -av cluster:~/atl-results/pilot/ results/cluster-pilot/
```

Then, on either machine:

```sh
python scripts/make_tables.py results/cluster-pilot > docs/tables-cluster.md
python scripts/make_figures.py results/cluster-pilot --out docs/figures-cluster
python scripts/inspect_runs.py results/cluster-pilot | less
```

Every table in the report is generated from run records rather than typed in,
so a second campaign is a second directory and a second table — not an edit to
the first. Keep `results/pilot/` as it is. The pilot's own history already
shows why: `results/pilot-v1-bloated-instrument/` is what made it possible to
prove the instrument fix changed the conclusion.

---

## Appendix A — What to ask the administrators

Either request alone unblocks the full pressure axis.

> I am running a memory-allocator benchmark for an MSc research project. It
> needs to apply a cgroup v2 memory limit (`memory.high`, with `memory.max`
> set well above it as a guard) to its own short-lived processes — about 170
> runs of 18 seconds on one node. It needs no privileges and no system-wide
> changes; everything stays inside my own job's cgroup subtree.
>
> Either of these would be enough:
>
> 1. `loginctl enable-linger <user>`, so my user systemd manager stays running
>    and `systemd-run --user --scope -p MemoryMax=...` works; or
> 2. cgroup delegation for the job step, so my job's own cgroup directory is
>    writable by me and I can create a child cgroup under it.
>
> If neither is possible, I can instead set the limit per job through
> `--mem`, but that gives hard-kill semantics rather than the reclaim
> gradient the study measures, so I would want to confirm that is the only
> route before changing the design.

---

## Appendix B — Things that will silently invalidate a cluster run

Each of these produces plausible numbers. That is what makes them dangerous;
section 5.8 is four such errors that were caught, three of them by the
apparatus rather than by reading output.

- **A shared node.** Without `--exclusive`, the tail is other people's work.
  Nothing in the record will tell you.
- **No swap.** A different experiment, not a noisier one. Section 4.3.1.
- **Reused calibration.** Limits derived from the laptop's footprints are
  wrong on different hardware, and wrong in the direction that hides the cells
  where the limit binds.
- **A limit that is not actually applied.** `atl run` refuses rather than
  guessing; `--allow-unlimited` removes that protection. Do not pass it to
  make an error message go away.
- **Scheduler preemption or walltime kills.** A run interrupted mid-measurement
  is the suspend failure of 5.8 in another costume. The harness already
  compares its wall-clock span against the time it can account for and rejects
  itself if more than a minute is unexplained, so such a run should be
  rejected rather than reported — but check the failure list after a campaign,
  and resubmit rather than analysing a partial directory.
- **A different toolchain than you recorded.** Module defaults change under
  you between logins. Pin the names and put them in the platform table.
