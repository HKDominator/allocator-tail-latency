# 4. Modelling the experimental part

This chapter specifies the experiment: what the data is, how it is generated,
what is varied and what is held fixed, how a measurement is defined, what would
falsify each hypothesis, and which tools the whole thing is built from and why.

I have written it after building the harness rather than before, and several
sections say "this was the first design and it was wrong". That is deliberate.
Three of the errors described below produced numbers that looked entirely
plausible, and the only reason they were caught is that the apparatus was
instrumented to check itself. A modelling chapter that presented only the final
design would hide the part of the method that actually did the work.

## 4.1 What the data is

There is no external dataset. The data is generated, and the generator is the
experiment's independent variable.

That is a deliberate choice and it has a cost. A trace captured from a real
application would carry whatever structure that application has, including
structure I do not know to look for. But a captured trace cannot be *swept*: I
cannot ask what happens at twice the fragmentation, or with a third of the
cross-thread frees, because the trace is whatever it is. Since the hypotheses
are about how the latency distribution responds to fragmentation, to a memory
limit and to their interaction, the workload has to be something I can move
along those axes. Chapter 5 includes one check against an unsynthetic
comparison, and section 4.10 states what the synthetic model cannot speak to.

Each run produces one self-contained record: the configuration, the environment
it ran in, the raw latency histograms, every captured outlier, and the kernel
counters. Every number quoted in Chapter 5 comes from one of these files, and
they are committed to the repository. They are the dataset.

## 4.2 The workload model

A run is parameterised by

    W = (S, n, V*, L, chi, rho_c, rho_r, tau, T, seed)

| Symbol | Meaning |
|---|---|
| `S` | size distribution, a finite mixture (4.2.1) |
| `n` | worker threads |
| `V*` | live-set target in bytes, across all threads |
| `L` | lifetime policy: random, fifo or lifo |
| `chi` | fraction of frees performed by a thread other than the allocating one |
| `rho_c`, `rho_r` | fraction of allocations issued as calloc and realloc |
| `tau` | fraction of allocations written to after allocation |
| `T` | measured duration, after a discarded warm-up |
| `seed` | seeds every stochastic choice |

Each thread maintains a population of live objects. It allocates until its
share `V*/n` of the live-set target is reached, then holds that target by
shedding one object for each one it allocates. Writing `V(t)` for the live
bytes at time `t`, the generator targets `V(t) -> V*` during warm-up and
`V(t) ~ V*` thereafter; Chapter 5 reports the achieved value, which the tests
hold to within 10% of the target.

The seed matters more than it looks. Every size draw, every victim choice and
every cross-thread decision comes from a counter-based generator seeded from
`(seed, thread index)`, never from the clock, so a run is reproducible from its
record. Repetitions deliberately use *different* seeds, derived from the
campaign seed, so that repetitions are independent draws of the workload rather
than the identical workload timed several times. Those measure different
things: the second gives the machine's variability, the first gives the
variability of the whole experiment, and the second alone would understate the
error.

### 4.2.1 Size distribution

`S` is a finite mixture of three component types -- a fixed size, a uniform
range, and a log-normal body -- with relative weights normalised on parse:

    S = sum_i w_i * S_i,    sum_i w_i = 1

Log-normal components are parameterised by *median* `m` and shape `s`, so a
draw is `m * exp(s * Z)` with `Z` standard normal. Quoting the median rather
than the mean of the underlying normal makes a specification readable: a
component reads as "centred on 96 bytes, spreading about a factor of e^1.1
either way". The expectation, used to turn a byte target into an object count,
is `E[S_i] = m * exp(s^2 / 2)`.

The shape follows what the workload literature describes rather than any one
application: a body of small objects spread over about a decade, a spike at one
specific size standing in for a node-like object, and a minority of larger
blocks that reach the page-level backend. The pilot uses

    0.55 : lognormal(96, 1.1)
    0.25 : uniform(256, 4096)
    0.12 : fixed(64)
    0.08 : uniform(8192, 131072)

Draws are clamped into `[s_min, s_max]`. Clamping distorts the declared
density, so clamp counts are recorded and reported; a configuration that clamps
more than a negligible fraction of its draws is not running the distribution it
claims to.

### 4.2.2 Lifetime policy and why it is a parameter

Which live object a thread sheds decides the hole structure the heap develops,
and therefore how much fragmentation there is to measure. Random victims
interleave holes throughout; FIFO frees in roughly allocation order and leaves
the heap compact; LIFO behaves like a stack. This is not a detail: in the
harness tests, LIFO held 59 MB of resident memory against random's 26 MB for
the same live-set target. A fixed, unstated choice here would have silently set
the scale of every fragmentation result.

## 4.3 The pressure axis

Pressure is a cgroup v2 [15] memory limit. The axis is normalised:

    mu = M_limit / F

so that one point means the same thing for allocators with different
appetites. The question is what `F` should be, and the first answer was wrong
in a way worth recording.

**First design: `F = V*`, the live-set target.** Allocator-independent, same
absolute limit for everyone. It fails. The allocators in this study hold
between 1.60 and 2.31 times the live set in resident memory even unconstrained
(measured: glibc 1.60, jemalloc 1.85, tcmalloc 2.13, mimalloc 2.31). A limit of
1.05 `V*` is therefore roughly half what the process needs to exist, and the
cell was killed by the kernel before producing a single sample. The tightest
and most interesting end of the axis was simply absent from the results.

**Adopted design: `F = R_a`, the allocator's own measured peak resident set**,
established by a calibration pass that runs each allocator unconstrained before
any limit is applied. Then `mu = 0.9` means "ten percent less than this
allocator asked for" for every allocator, and the *degradation curves* are
comparable even though the absolute limits are not. The absolute footprints are
reported alongside, because "how much did it want" and "how did it behave when
denied some" are different questions and neither answers the other.

The pilot sweeps `mu` in {1.2, 1.0, 0.9}, with 0.8 used in the harness
validation.

### 4.3.1 Which knob, and why swap is part of the experiment

cgroup v2 offers two limits and they produce different experiments.

`memory.max` is a hard wall: on reaching it the allocating task enters direct
reclaim, and if reclaim cannot free enough the process is killed.
`memory.high` is a throttle: the kernel reclaims and penalises the task with
proportional sleeps, but nothing is killed.

Both were measured. Under `memory.high` at `mu = 1.2`, throughput fell from 77
million operations to 8,264 and p99 reached 280 ms. Those are the kernel's
throttle penalties, not allocator behaviour, and they swamp everything the
study is about. `memory.max` is therefore the primary knob, with `memory.high`
retained as a separate condition rather than a substitute.

Swap turned out to be part of the same decision, which I had not expected. The
live set is *touched anonymous memory*. With swap at zero the kernel has
nowhere to put such pages, so they cannot be reclaimed at all: `memory.max`
becomes a cliff rather than a gradient, and there is no reclaim path for the
allocation to pay for. Allowing bounded swap restores the mechanism under
study -- pages are reclaimed, the allocating thread pays for that reclaim, and
touching a reclaimed page later costs a major fault. The swap-free regime is
what a container typically sees and is a legitimate second condition; it is
named as one rather than left implicit.

## 4.4 Fragmentation

The fragmentation metric is

    phi = 1 - V_live / R_anon

the share of resident anonymous memory not holding live data. `R_anon` comes
from `smaps_rollup`, which separates anonymous memory from file mappings and
the binary; `VmRSS` would include both and overstate the denominator, making
every heap look more fragmented than it is. The metric is computed from kernel
counters rather than from allocator statistics because the four allocators
report their internals in incompatible ways and a comparison needs one number
that means the same thing for all of them.

The preconditioner produces a controlled fragmented state in three steps:
grow the heap using the same size distribution the measured workload will use,
free a fixed share of the objects, and verify the result with `phi`.

The design decision that matters is in the second step, and the first version
got it wrong. Intensity originally controlled *how much* was freed. That makes
`phi` incomparable across intensities: a sparse carve retained 7 MB and a dense
one 51 MB, so the metric was mostly reporting the difference in volume rather
than any difference in layout. Two conditions that differ in how much memory is
live are not a fragmentation axis.

In the adopted design the retained *volume* is fixed by `retain_fraction` and
intensity moves only the *layout*. Objects are walked in groups of `g`, the
first `b` of each group survive, and intensity sets `b`:

    b = round( (N * retain_fraction) ^ (1 - intensity) ),   g = round(b / retain_fraction)

At intensity 1, `b = 1`: survivors are interleaved one-for-one with holes, the
state an allocator can least easily undo. At intensity 0 the survivors form one
contiguous run and the freed remainder is a single reclaimable block. Both ends
hold the same bytes live -- measured to within 4% -- so any difference in
residency is attributable to layout alone. The interpolation is geometric
because what matters to an allocator is the order of magnitude of a freed run
relative to its page and span sizes, not its absolute length.

The retained objects are held for the entire measured run. They *are* the
fragmentation; releasing them would let the allocator coalesce and the state
would evaporate before anything was measured.

## 4.5 The measurement model

### 4.5.1 What one sample is

One sample is one timed call. `malloc`, `calloc`, `realloc` and `free` are
recorded in separate distributions because their cost structures genuinely
differ: `malloc` may map new pages, `free` may return them, `realloc` may do
both and copy as well.

A fifth distribution records **first touch** separately from allocation. An
allocator that returns freshly mapped address space has not yet paid for the
pages; the cost arrives on the first write, as a page fault, in the application
rather than in `malloc`. Folding it into the `malloc` figure would credit lazy
allocators with speed they do not have, and omitting it would miss a real cost.
Recording both keeps "the allocator call was slow" and "materialising the
memory was slow" separable.

### 4.5.2 Clock, and the noise floor

Time comes from `CLOCK_MONOTONIC` through the vDSO. Not `RDTSC` (needs an
invariant-TSC guarantee and may be trapped under a hypervisor), not
`CLOCK_MONOTONIC_RAW` (often not in the vDSO, so a real syscall), and not
`CLOCK_THREAD_CPUTIME_ID`, which excludes time spent off-CPU -- precisely the
time this study is hunting.

Every run calibrates the clock against itself before measuring: back-to-back
reads with nothing between them. On this platform that distribution has a
median of 30 ns and a p99.9 of about 60 ns, and a **maximum between 26 and 180
microseconds** across runs, on a process doing nothing at all.

That number governs what can be claimed. A stall of that size carries no page
faults and no context switches, because it happens at the hypervisor: the host
deschedules the whole virtual CPU and the guest kernel never observes it, so no
guest-side counter can record it. In the pilot smoke campaign, 88% of samples
above the capture threshold fell at or below this floor. Any percentile whose
value sits below it is not a statement about an allocator, and Chapter 5 marks
which percentiles clear it.

### 4.5.3 Recording the distribution

Latencies go into per-thread HDR histograms [22]: power-of-two buckets subdivided
linearly, giving constant-time recording, bounded relative error, and merging
as element-wise addition. Three properties are required and each is tested.

*Recording must not allocate*, or the instrument perturbs what it measures.

*Merging must be lossless*, because the tail lives in rare samples and any
lossy merge attenuates exactly those.

*The error bound must be known.* For `sigfigs = 3` the guarantee has two
regimes: below the sub-bucket count every value has its own unit-wide bucket,
so resolution is absolute; above it the containing bucket is never wider than
`2v / 2048 < v / 1000`. Stating this as a single relative claim would be false
at the bottom of the range, where the bucket at `v = 1` is one unit wide and
the relative error is 100%.

The bucket arithmetic is implemented twice, in C for recording and in Python
for analysis, which is the project's most dangerous duplication: a divergence
would shift every reported percentile consistently and plausibly. A test
therefore takes percentiles the C code computed, re-derives them in Python from
the same sparse bucket list, and requires exact agreement.

Reported minima and maxima come from exactly tracked values, not from the
bucket arithmetic. Asking the histogram for the value at quantile 1.0 returns
the top of the containing bucket, which overstates the maximum by up to one
bucket width -- correct as a percentile, wrong as a maximum.

### 4.5.4 Coordinated omission

In a closed loop -- issue, wait, issue the next -- a slow operation delays all
its successors, and those delayed operations are never themselves recorded as
slow. The tail disappears from exactly the record meant to show it.

The generator can therefore run open-loop against a schedule fixed in advance:
operation `k` is *intended* to start at `t_0 + k/r`, and both the service time
and the response time (intended start to completion) are recorded. The gap
between them is the correction. It is not small: in a harness test the service
p99 was 962 ns while the response p99 was 203 microseconds.

### 4.5.5 The instrument's own footprint

The harness runs inside the same memory limit as the heap it measures, so its
own memory competes with the workload. The first version sized the outlier
buffers at capacity times thread count up front and touched every page, costing
**158.7 MB against a 192 MB live set** -- the limit under test was mostly
constraining the measuring apparatus.

The merged buffer is now allocated after the run at exactly the number of
events captured, the per-thread capacity is 20,000 slots (104 bytes each), and
the remaining cost is computed and recorded per run so Chapter 5 can state it
rather than leave a reader to wonder how much of the measured footprint was the
measuring.

## 4.6 The attribution model

For each sample above a threshold, the harness records which mechanisms were
active during the call. A sample matching exactly one mechanism is attributed
to it; a sample matching several is reported in an explicit **ambiguous** class
rather than assigned to whichever is checked first; a sample matching none is
**unexplained**, and a large unexplained share is a finding -- it means the
model is missing a mechanism.

The plan named four mechanisms. The pilot forced two additions and one
reclassification.

| Mechanism | Observable | Exact or windowed |
|---|---|---|
| page fault | per-thread minor/major fault delta | windowed |
| page return | interposed `madvise`, `munmap` | exact |
| new mapping | interposed `mmap` | exact |
| contention | cross-thread handoff lock contended | exact |
| **preemption** | involuntary context switches | windowed |
| **blocking** | voluntary context switches | windowed |
| **platform stall** | latency at or below the measured noise floor | — |

**Preemption and blocking** were added because the four-mechanism model
explained almost nothing on an unconstrained heap. They are kept apart because
they mean opposite things: a preempted thread was interrupted by the scheduler
and no allocator is at fault, while a thread that blocks voluntarily has
usually hit contention, which is a property of the allocator. Both come from
`getrusage(RUSAGE_THREAD)`, which returns fault and context-switch counters in
a single syscall -- cheaper than the procfs read it replaced and strictly more
informative.

**Platform stall** is not a mechanism of the allocator but of the host, and
classifying it separately is what made the rest of the attribution meaningful:
it moved the unexplained share from 98.6% to 11.6%.

Exactness differs by mechanism and is recorded per event. The interposed
syscall counters are thread-local integers, readable in nanoseconds, so they
are sampled either side of every call and their deltas are exact. Fault and
context-switch counters cost a syscall, which cannot be paid per operation, so
a baseline is refreshed every `k` operations and again immediately after each
captured outlier; each event carries the number of operations its window spans,
and a window of 1 means the delta is scoped to that call alone.

### 4.6.1 What is and is not observable here

The plan called for eBPF. This kernel has `CONFIG_BPF_SYSCALL` but no BTF and
no bpftrace, so page returns are counted by an `LD_PRELOAD` interposer in front
of `mmap`, `munmap` and `madvise` instead. That substitution has a consequence
that must not be glossed: it sees only what an allocator routes through libc.

Measured directly, over one 1.5-second run at a 48 MB live set:

| Allocator | mmap | munmap | madvise | MADV_DONTNEED | page management visible |
|---|---|---|---|---|---|
| glibc | 0 | 0 | 0 | 0 | no |
| jemalloc | 23 | 3 | 459 | 459 | yes |
| tcmalloc | 0 | 0 | 0 | 0 | no |
| mimalloc | 2 | 0 | 85 | 85 | yes |

The two zeros are not the same fact. glibc calls `mmap` through an internal
alias that symbol interposition cannot reach -- verified independently, since a
64 MB allocation moves `mallinfo2().hblks` from 0 to 1 and `hblkhd` to
67,112,960 bytes while the interposer records nothing. tcmalloc's zero is a
property of the allocator: gperftools prefers `sbrk` and does not release
memory unless asked. The run record carries "the mechanism is wired up" and
"this allocator was seen releasing pages" as separate fields, so a zero is
never read as "it released nothing".

PSI [16] is also unavailable: this kernel is built without `CONFIG_PSI`, confirmed
in `/proc/config.gz`. Reclaim is observed instead through the cgroup's own
`memory.stat` and `memory.events`, the latter being the authoritative statement
that the limit bound. This kernel predates the per-cgroup direct/kswapd split
in `memory.stat` (added in 5.19), so it reports aggregate `pgscan`/`pgsteal`
and the direct share falls back to system-wide `/proc/vmstat`.

## 4.7 Experimental design

A crossed factorial design, not one factor at a time. H5 is a claim about an
*interaction* -- that fragmentation is nearly free with memory to spare and
expensive near the limit -- and an interaction cannot be estimated from two
marginal sweeps.

| ID | Varied | Tests |
|---|---|---|
| P0 | allocator; clean heap, no limit | reference ranking; harness validation |
| P1 | allocator x mu | H1 |
| P2 | allocator x mu x fragmentation intensity | H2, H5 |
| P3 | allocator x threads x cross-thread free fraction | separates contention from pressure |
| P4 | jemalloc x page-return policy, at a tight limit | H4 |

56 cells, 3 repetitions, 168 runs. Execution order is shuffled deterministically
from the campaign seed. Nested-loop order would confound every factor with
time -- the machine warms, background work comes and goes -- so the last
allocator measured would be measured under different conditions from the first.
Shuffling converts that systematic bias into noise that repetitions can average.

One configuration per process. Allocator state carries over within a process --
retained spans, grown arenas, warm thread caches -- so two cells in one process
would let the first contaminate the second. This is not hypothetical: in the
preconditioner tests, running two conditions in one process left the second
reusing pages the first had not returned, and the residency difference under
study vanished entirely.

## 4.8 Statistical treatment and falsification criteria

Repetitions of a cell are pooled by merging their histograms, which is lossless
and gives the same distribution a single longer run would have produced. The
pooled value is the point estimate; the per-repetition values give the spread.

With three repetitions the spread is reported as an observed range, **not** as
a confidence interval. Three points cannot support an interval estimate, and
quoting one would claim more precision than the data carries. An interval is
computed only at five repetitions or more, and the reason is attached to the
figure either way.

Writing `Q_p(a, mu, f)` for the pooled p-th percentile:

**H1, divergence.** As `mu` falls, the spread between allocators grows faster
at the tail than at the mean:

    [max_a Q_.999 / min_a Q_.999]  grows faster than  [max_a mean / min_a mean]

Ratios rather than differences, because the two quantities live on different
scales. H1 fails if the tail ratio does not outgrow the mean ratio.

**H2, rank instability.** Kendall's tau-b between the ordering at the
unconstrained clean baseline and the ordering in the constrained fragmented
cell. tau-b rather than tau-a because bucketed percentiles produce ties, and
tau-a would count a tie as a disagreement and make a stable ordering look
unstable. H2 fails if no pair of allocators exchanges places in any cell.

**H3, attribution.** The share of above-floor outliers attributed to a single
mechanism. H3 fails if most such samples remain unexplained -- which would mean
a mechanism is missing from the model, exactly as happened twice already.

**H4, design versus configuration.** The spread within jemalloc across its
decay settings, against the spread between allocators at their defaults. H4
fails if the within-allocator spread is the smaller.

**H5, interaction.** The fragmentation-by-limit interaction term in

    log Q_p = mu_0 + alpha_a + beta_mu + gamma_f + (beta*gamma)_{mu,f} + epsilon

H5 fails if that term is not distinguishable from the run-to-run variation
measured in the harness validation.

Everything is on a log scale because latency spans five orders of magnitude and
the claims are multiplicative.

## 4.9 Languages, tools, and what was rejected

**C11 for the harness.** The measured path must contain nothing but the
allocator call: no runtime allocating behind the measurement, and direct
`LD_PRELOAD` interposition. *C++ with the standard library* was rejected
because its containers allocate on paths that would end up inside timed
regions. *Rust* was rejected because the global-allocator plumbing works
against the interposition model the experiment depends on, not for any
performance reason. *Go and Java* were rejected because each brings a runtime
and a garbage collector, which is the thing being measured.

**Python 3 for orchestration and analysis**, standard library only -- no numpy,
no pandas, no pytest. Installing packages on this machine needs a password, and
more importantly a reader checking these numbers should need nothing but an
interpreter and the committed records. The cost is implementing the bootstrap
and Kendall's tau by hand, which is about eighty lines and is unit tested. *R*
and *Julia* would both have been reasonable for the statistics and worse for
the process orchestration, which is most of the work.

**CMake with CTest** over *Meson* (less ubiquitous) and plain *Make* (no test
runner). Tests run under AddressSanitizer and UndefinedBehaviorSanitizer on
every push, because a use-after-free in the harness would corrupt measurements
long before it crashed anything.

**Own HDR histogram** rather than vendoring *HdrHistogram_c* [22]. The quantile
error bound is part of the measurement model, so the bucket arithmetic is mine
and tested against a brute-force sorted-array reference out to p99.99.

**Own test assertions** rather than *Criterion*, *cmocka* or *Unity*. A test
framework that allocates links more heap machinery into exactly the tests that
assert things about heap state.

**JSON run records** over *Parquet* or *SQLite*: diffable in git, readable by a
marker, parseable without a schema negotiation, and writable by a streaming
writer that never builds a document in memory -- so emitting a record cannot
itself become a source of allocation pressure at the end of a run.

**Docker and GitHub Actions** for a reproducible build and test environment.
Deliberately *not* for producing measurements: a container shares the host
kernel, so the numbers would still be this kernel's numbers, while the extra
cgroup nesting sits between the harness and the counters it reads.

## 4.10 Validity

**Construct.** The synthetic workload is a model of heap behaviour, not a
sample of it. Where the model is wrong the results are wrong in the same way,
and the size distribution in particular sets which size classes are exercised.

**Internal.** Randomised order, one configuration per process, fresh cgroup per
run, and a verification step that refuses any run whose process is not actually
running the intended allocator or whose cgroup does not report the intended
limit. A campaign where two cells were secretly the same allocator would be
clean, reproducible and entirely wrong.

**External.** A laptop under WSL2, and a bare-metal laptop with the same CPU
model. Under WSL2 the
platform injects stalls of tens to hundreds of microseconds that no guest
counter can see, which bounds tail claims to roughly p99.9; percentiles beyond
that are reported but marked as contaminated. There is no `cpufreq` interface
under WSL2, so the governor field is empty and no frequency pinning was
possible. On bare metal the median run's worst idle stall is 4.3 µs, the
governor is pinned to `performance`, and pressure stall information is
available (§5.11). Transparent hugepages are `[always]` on both, a large
variance source, recorded with every run. Allocator versions follow the
distribution unless pinned, and §5.11 shows that a major-version difference
alone can change the answer.

**Statistical.** Three repetitions per cell. Enough to show a range, not enough
for an interval estimate, and the analysis refuses to compute one.

**Scale.** This is a pilot. It is sized to demonstrate that the method works
and that the effects are visible, not to settle the question.
