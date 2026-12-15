# 4. Modelling the experimental part

This chapter specifies the experiment: what the data is, how it is generated,
what is varied and what is held fixed, how a measurement is defined, what would
falsify each hypothesis, and which tools it is built from and why.

I wrote it after building the harness, and several sections describe a first
design that turned out to be wrong. Three of the errors described below
produced numbers that looked plausible, and they were caught only because the
apparatus was instrumented to check itself. Those checks are part of the
method, so the chapter describes the designs they ruled out as well as the
designs that replaced them.

## 4.1 What the data is

There is no external dataset. The data is generated, and the generator is the
experiment's independent variable.

This choice has a cost. A trace captured from a real application would carry
whatever structure that application has, including structure I would not know
to look for. A captured trace cannot be swept, though: I cannot ask what
happens at twice the fragmentation, or with a third of the cross-thread frees.
The hypotheses are about how the latency distribution responds to
fragmentation, to a memory limit and to their interaction, so the workload has
to be something I can move along those axes. Section 4.10 states what the
synthetic model cannot speak to, and Chapter 6 lists a comparison against a
real trace as future work.

Each run produces one self-contained record: the configuration, the
environment it ran in, the raw latency histograms, every captured outlier, and
the kernel counters. Every number quoted in Chapter 5 comes from one of these
files, and they are committed to the repository. They are the dataset.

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
freeing one object for each one it allocates. Writing `V(t)` for the live bytes
at time `t`, the generator targets `V(t) -> V*` during warm-up and `V(t) ~ V*`
afterwards; Chapter 5 reports the achieved value, which the tests hold to
within 10% of the target.

Every size draw, every choice of object to free and every cross-thread
decision comes from a counter-based generator seeded from `(seed, thread
index)`, never from the clock, so a run can be reproduced from its record.
Repetitions use different seeds, derived from the campaign seed, so that they
are independent draws of the workload. Timing one identical workload several
times would measure only the machine's variability; independent draws measure
the variability of the whole experiment, and using the first alone would
understate the error.

### 4.2.1 Size distribution

`S` is a finite mixture of three component types (a fixed size, a uniform
range, and a log-normal body), with weights normalised when the specification
is parsed:

    S = sum_i w_i * S_i,    sum_i w_i = 1

Log-normal components are parameterised by their median `m` and shape `s`, so
a draw is `m * exp(s * Z)` with `Z` standard normal. Using the median makes a
specification readable: a component reads as "centred on 96 bytes, spreading
about a factor of e^1.1 either way". The expectation, used to turn a byte
target into an object count, is `E[S_i] = m * exp(s^2 / 2)`.

The shape follows the workload literature, not any one application: a body of
small objects spread over about a decade, a spike at one size standing in for a
node-like object, and a minority of larger blocks that reach the page-level
backend. The pilot uses

    0.55 : lognormal(96, 1.1)
    0.25 : uniform(256, 4096)
    0.12 : fixed(64)
    0.08 : uniform(8192, 131072)

Draws are clamped into `[s_min, s_max]`. Clamping distorts the declared
density, so clamp counts are recorded and reported; a configuration that
clamps more than a negligible fraction of its draws is not running the
distribution it declares.

### 4.2.2 Lifetime policy and why it is a parameter

Which live object a thread frees decides the hole structure the heap develops,
and so how much fragmentation there is to measure. Random choice interleaves
holes throughout; FIFO frees in roughly allocation order and leaves the heap
compact; LIFO behaves like a stack. The effect is large: in the harness tests,
LIFO held 59 MB of resident memory against 26 MB for random, at the same
live-set target. A fixed, unstated choice would have set the scale of every
fragmentation result without anyone seeing it.

## 4.3 The pressure axis

Pressure is a cgroup v2 [15] memory limit. The axis is normalised,

    mu = M_limit / F

so that one point means the same thing for allocators with different
appetites. What `F` should be took two attempts.

The first design used `F = V*`, the live-set target. It is independent of the
allocator and gives everyone the same absolute limit, and it does not work. The
allocators in this study hold between 1.60 and 2.31 times the live set in
resident memory even unconstrained (measured: glibc 1.60, jemalloc 1.85,
tcmalloc 2.13, mimalloc 2.31). A limit of 1.05 `V*` is therefore roughly half
of what the process needs to exist, and the kernel killed that cell before it
produced a single sample. The tightest end of the axis, which is the most
interesting one, was missing from the results.

The adopted design uses `F = R_a`, the allocator's own peak resident set,
measured by a calibration pass that runs each allocator unconstrained before
any limit is applied. Then `mu = 0.9` means ten percent less than this
allocator asked for, for every allocator, and the degradation curves are
comparable even though the absolute limits are not. The absolute footprints
are reported alongside: how much an allocator wanted and how it behaved when
denied some of it are separate questions.

The pilot sweeps `mu` over {1.2, 1.0, 0.9}, with 0.8 used in the harness
validation.

### 4.3.1 Which limit, and why swap is part of the experiment

cgroup v2 offers two limits, and they produce different experiments.

`memory.max` is a hard wall: on reaching it, the allocating task enters direct
reclaim, and if reclaim cannot free enough the process is killed.
`memory.high` is a throttle: the kernel reclaims and penalises the task with
proportional sleeps, but nothing is killed.

Both were measured. Under `memory.high` at `mu = 1.2`, throughput fell from 77
million operations to 8,264 and p99 reached 280 ms. Those figures are the
kernel's throttling penalties, not allocator behaviour, and they swamp
everything the study is about. `memory.max` is therefore the primary limit,
and `memory.high` is kept as a separate condition.

I had not expected swap to be part of the same decision. The live set is
touched anonymous memory, and with swap at zero the kernel has nowhere to put
such pages, so it cannot reclaim them at all. `memory.max` then becomes a
cliff, and there is no reclaim for the allocation to pay for. Allowing bounded
swap restores the mechanism under study: pages are reclaimed, the allocating
thread pays for the reclaim, and touching a reclaimed page later costs a major
fault. The swap-free regime is what a container typically sees, and it is
treated as a second condition in its own right (§5.10).

## 4.4 Fragmentation

The fragmentation metric is

    phi = 1 - V_live / R_anon

the share of resident anonymous memory that does not hold live data. `R_anon`
comes from `smaps_rollup`, which separates anonymous memory from file mappings
and the binary; `VmRSS` would include both, overstate the denominator, and make
every heap look more fragmented than it is. The metric is computed from kernel
counters because the four allocators report their internals in incompatible
ways, and a comparison needs one number that means the same thing for all of
them.

The preconditioner produces a controlled fragmented state in three steps: it
grows the heap using the same size distribution the measured workload will
use, frees a fixed share of the objects, and checks the result with `phi`.

The important decision is in the second step, and the first version got it
wrong. Intensity originally controlled how much was freed. That makes `phi`
incomparable across intensities: a sparse carve retained 7 MB and a dense one
51 MB, so the metric mostly reported a difference in volume and said little
about layout. Two conditions that differ in how much memory is live do not
form a fragmentation axis.

In the adopted design, `retain_fraction` fixes the retained volume, and
intensity changes only the layout. Objects are walked in groups of `g`, the
first `b` of each group survive, and intensity sets `b`:

    b = round( (N * retain_fraction) ^ (1 - intensity) ),   g = round(b / retain_fraction)

At intensity 1, `b = 1`: survivors are interleaved one-for-one with holes, the
state an allocator can least easily undo. At intensity 0 the survivors form one
contiguous run, and the freed remainder is a single reclaimable block. Both ends
hold the same bytes live, measured to within 4%, so any difference in residency
can be attributed to layout. The interpolation is geometric because what
affects an allocator is the order of magnitude of a freed run relative to its
page and span sizes, more than its absolute length.

The retained objects are held for the whole measured run. They are the
fragmentation; releasing them would let the allocator coalesce the holes, and
the state would disappear before anything was measured.

## 4.5 The measurement model

### 4.5.1 What one sample is

One sample is one timed call. `malloc`, `calloc`, `realloc` and `free` are
recorded in separate distributions because their costs differ: `malloc` may map
new pages, `free` may return them, and `realloc` may do both and copy as well.

A fifth distribution records first touch separately from allocation. An
allocator that returns freshly mapped address space has not yet paid for the
pages. The cost arrives at the first write, as a page fault in the application,
not inside `malloc`. Folding it into the `malloc` figure would credit lazy
allocators with speed they do not have, and leaving it out would miss a real
cost. Recording both keeps a slow allocator call and slow materialisation of
memory separate.

### 4.5.2 Clock, and the noise floor

Time comes from `CLOCK_MONOTONIC` through the vDSO. `RDTSC` needs an
invariant-TSC guarantee and may be trapped under a hypervisor;
`CLOCK_MONOTONIC_RAW` is often not in the vDSO, so reading it is a real system
call; and `CLOCK_THREAD_CPUTIME_ID` excludes time spent off the CPU, which is
the time this study is looking for.

Every run calibrates the clock against itself before measuring, with
back-to-back reads that have nothing between them. In the smoke campaign run
under WSL2 before the pilot, that distribution had a median of 30 ns and a
p99.9 of about 60 ns, and a maximum between 26 and 180 microseconds across
runs, on a process doing nothing at all.

That maximum limits what can be claimed. A stall of that size carries no page
faults and no context switches, because it happens at the hypervisor: the host
deschedules the whole virtual CPU, the guest kernel never observes it, and no
guest-side counter can record it. In the smoke campaign, 88% of samples above
the capture threshold fell at or below this floor. A percentile whose value
lies below the floor says nothing about an allocator, and Chapter 5 marks which
percentiles clear it. On bare metal the floor is far lower (§5.11).

### 4.5.3 Recording the distribution

Latencies go into per-thread HDR histograms [22]. Their buckets are powers of
two subdivided linearly, which gives constant-time recording, bounded relative
error, and merging by adding counters. The experiment needs three properties
from them, and each one is tested.

Recording must not allocate, or the instrument perturbs what it measures.

Merging must be lossless, because the tail lives in rare samples and a lossy
merge attenuates exactly those.

The error bound must be known. For `sigfigs = 3` the guarantee has two
regimes. Below the sub-bucket count every value has its own unit-wide bucket,
so resolution is absolute; above it, the containing bucket is never wider than
`2v / 2048 < v / 1000`. A single relative claim would be false at the bottom
of the range, where the bucket at `v = 1` is one unit wide and the relative
error is 100%.

The bucket arithmetic is implemented twice, in C for recording and in Python
for analysis. This is the project's most dangerous duplication, since a
divergence would shift every reported percentile consistently and plausibly. A
test therefore takes percentiles computed by the C code, re-derives them in
Python from the same sparse bucket list, and requires exact agreement.

Reported minima and maxima come from exactly tracked values, not from the
bucket arithmetic. The histogram's value at quantile 1.0 is the top of the
containing bucket, which overstates the maximum by up to one bucket width:
correct as a percentile, wrong as a maximum.

### 4.5.4 Coordinated omission

In a closed loop, where each operation is issued only after the previous one
completes, a slow operation delays all its successors, and those delayed
operations are never recorded as slow. The tail disappears from the record
that is meant to show it.

The generator can therefore run open-loop against a schedule fixed in advance:
operation `k` is intended to start at `t_0 + k/r`, and both the service time
and the response time (from intended start to completion) are recorded. The
difference between them is the correction, and it can be large: in a harness
test the service p99 was 962 ns and the response p99 was 203 microseconds.

### 4.5.5 The instrument's own footprint

The harness runs inside the same memory limit as the heap it measures, so its
own memory competes with the workload. The first version sized the outlier
buffers at capacity times thread count up front and touched every page, which
cost 158.7 MB against a 192 MB live set: the limit under test was mostly
constraining the measuring apparatus.

The merged buffer is now allocated after the run, sized to the number of
events captured, and the per-thread capacity is 20,000 slots of 104 bytes
each. The remaining cost is computed and recorded per run, so that Chapter 5
can state how much of the measured footprint was the instrument.

## 4.6 The attribution model

For each sample above a threshold, the harness records which mechanisms were
active during the call. A sample matching exactly one mechanism is attributed
to it. A sample matching several is placed in an explicit ambiguous class,
instead of being given to whichever mechanism was checked first. A sample
matching none is unexplained, and a large unexplained share is a finding in
itself: it means the model is missing a mechanism.

The plan named four mechanisms. The pilot added two and reclassified one
source of delay.

| Mechanism | Observable | Exact or windowed |
|---|---|---|
| page fault | per-thread minor/major fault delta | windowed |
| page return | interposed `madvise`, `munmap` | exact |
| new mapping | interposed `mmap` | exact |
| contention | cross-thread handoff lock contended | exact |
| preemption | involuntary context switches | windowed |
| blocking | voluntary context switches | windowed |
| platform stall | latency at or below the measured noise floor | — |

Preemption and blocking were added because the four-mechanism model explained
almost nothing on an unconstrained heap. They are kept apart because they
point in opposite directions. A preempted thread was interrupted by the
scheduler, and no allocator is at fault; a thread that blocks voluntarily has
usually hit contention, which is a property of the allocator. Both come from
`getrusage(RUSAGE_THREAD)`, which returns fault and context-switch counters in
one system call. That is cheaper than the procfs read it replaced and gives
more information.

A platform stall belongs to the host, not to the allocator. Classifying it
separately moved the unexplained share from 98.6% to 11.6%, and made the rest
of the attribution interpretable.

Exactness differs by mechanism and is recorded per event. The interposed
system-call counters are thread-local integers that can be read in
nanoseconds, so they are sampled on either side of every call and their
deltas are exact. Fault and context-switch counters cost a system call, which
cannot be paid on every operation. Their baseline is refreshed every `k`
operations and again immediately after each captured outlier, and each event
carries the number of operations its window spans; a window of 1 means the
delta covers that call alone.

### 4.6.1 What is and is not observable under WSL2

The plan called for eBPF. The WSL2 kernel has `CONFIG_BPF_SYSCALL` but no BTF
and no bpftrace, so page returns are counted by an `LD_PRELOAD` interposer in
front of `mmap`, `munmap` and `madvise` instead. The interposer sees only what
an allocator routes through libc, and that has consequences.

Measured directly, over one 1.5-second run at a 48 MB live set:

| Allocator | mmap | munmap | madvise | MADV_DONTNEED | page management visible |
|---|---|---|---|---|---|
| glibc | 0 | 0 | 0 | 0 | no |
| jemalloc | 23 | 3 | 459 | 459 | yes |
| tcmalloc | 0 | 0 | 0 | 0 | no |
| mimalloc | 2 | 0 | 85 | 85 | yes |

The two zeros have different causes. glibc calls `mmap` through an internal
alias that symbol interposition cannot reach. This was verified independently:
a 64 MB allocation moves `mallinfo2().hblks` from 0 to 1 and `hblkhd` to
67,112,960 bytes while the interposer records nothing. tcmalloc's zero is a
property of the allocator, since gperftools prefers `sbrk` and does not
release memory unless asked. The run record stores "the mechanism is wired up"
and "this allocator was seen releasing pages" as separate fields, so a zero is
never read as "it released nothing".

PSI [16] is also unavailable, because the WSL2 kernel is built without
`CONFIG_PSI` (confirmed in `/proc/config.gz`). Reclaim is observed through the
cgroup's own `memory.stat` and `memory.events`; the latter states
authoritatively whether the limit bound. This kernel also predates the
per-cgroup direct/kswapd split in `memory.stat`, added in 5.19, so it reports
aggregate `pgscan` and `pgsteal`, and the direct share falls back to the
system-wide `/proc/vmstat`. The bare-metal kernel of §5.11 provides both PSI
and the split.

## 4.7 Experimental design

The design is crossed factorial. H5 is a claim about an interaction, that
fragmentation is nearly free with memory to spare and expensive near the
limit, and an interaction cannot be estimated from two separate sweeps.

| ID | Varied | Tests |
|---|---|---|
| P0 | allocator; clean heap, no limit | reference ranking; harness validation |
| P1 | allocator x mu | H1 |
| P2 | allocator x mu x fragmentation intensity | H2, H5 |
| P3 | allocator x threads x cross-thread free fraction | separates contention from pressure |
| P4 | jemalloc x page-return policy, at a tight limit | H4 |

There are 56 cells, 3 repetitions each, 168 runs. The order of execution is
shuffled deterministically from the campaign seed. In nested-loop order, every
factor would be confounded with time, since the machine warms up and background
work comes and goes, and the last allocator would be measured under different
conditions from the first. Shuffling turns that systematic bias into noise
that the repetitions can average out.

Each configuration runs in its own process. Allocator state carries over
within a process (retained spans, grown arenas, warm thread caches), so a
second cell in the same process would be contaminated by the first. In the
preconditioner tests this happened: with two conditions in one process, the
second reused pages the first had not returned, and the residency difference
under study disappeared.

## 4.8 Statistical treatment and falsification criteria

Repetitions of a cell are pooled by merging their histograms. Merging is
lossless and gives the distribution a single longer run would have produced.
The pooled value is the point estimate, and the per-repetition values give the
spread.

With three repetitions, the spread is reported as an observed range, not as a
confidence interval. Three points cannot support an interval estimate, and
quoting one would claim more precision than the data has. An interval is
computed only at five repetitions or more, and either way the reason is
attached to the figure.

Writing `Q_p(a, mu, f)` for the pooled p-th percentile, the hypotheses and
their falsification criteria are as follows.

H1 (divergence). As `mu` falls, the spread between allocators grows faster at
the tail than at the mean:

    [max_a Q_.999 / min_a Q_.999]  grows faster than  [max_a mean / min_a mean]

The spreads are ratios because the two quantities are on different scales. H1
fails if the tail ratio does not outgrow the mean ratio.

H2 (rank instability). Kendall's tau-b between the ordering at the
unconstrained clean baseline and the ordering in each constrained cell. Tau-b
is used because bucketed percentiles produce ties, and tau-a would count a tie
as a disagreement and make a stable ordering look unstable. H2 fails if no
pair of allocators exchanges places in any cell.

H3 (attribution). The share of outliers above the noise floor that are
attributed to a single mechanism. H3 fails if most of them remain unexplained,
which would mean the model is missing a mechanism, as it already had twice.

H4 (design against configuration). The spread within jemalloc across its decay
settings, compared with the spread between allocators at their defaults. H4
fails if the within-allocator spread is smaller.

H5 (interaction). The fragmentation-by-limit interaction term in

    log Q_p = mu_0 + alpha_a + beta_mu + gamma_f + (beta*gamma)_{mu,f} + epsilon

H5 fails if that term cannot be distinguished from the run-to-run variation
measured in the harness validation.

Everything is on a log scale, because latency spans five orders of magnitude
and the claims are multiplicative.

## 4.9 Languages, tools, and what was rejected

The harness is written in C11. The measured path must contain nothing but the
allocator call, with no runtime allocating behind the measurement, and it must
work with direct `LD_PRELOAD` interposition. C++ with its standard library was
rejected because the containers allocate on paths that would end up inside
timed regions. Rust was rejected because its global-allocator plumbing works
against the interposition model the experiment depends on; performance was not
the reason. Go and Java each bring a runtime and a garbage collector, which
interfere with the very thing being measured.

Orchestration and analysis use Python 3 with the standard library only, with
no numpy, pandas or pytest. Installing packages on the original machine needed
a password, and a reader checking these numbers should need nothing but an
interpreter and the committed records. The cost was implementing the bootstrap
and Kendall's tau by hand, about eighty lines, which are unit tested. R and
Julia would both have suited the statistics, but they are worse at process
orchestration, which is most of the work.

The build uses CMake with CTest. Meson is less widespread, and plain Make has
no test runner. Tests run under AddressSanitizer and UndefinedBehaviorSanitizer
on every push, because a use-after-free in the harness would corrupt
measurements long before it crashed anything.

The HDR histogram is my own implementation; HdrHistogram_c [22] was not
vendored. The quantile error bound is part of the measurement model, so the
bucket arithmetic is mine and tested against a brute-force sorted-array
reference out to p99.99.

The test assertions are also my own. Criterion, cmocka and Unity were rejected
because a test framework that allocates links more heap machinery into the
very tests that check heap state.

Run records are JSON, not Parquet or SQLite. JSON diffs cleanly in git, can be
read by a marker, parses without negotiating a schema, and can be written by a
streaming writer that never builds a document in memory, so writing a record
does not add allocation pressure at the end of a run.

Docker and GitHub Actions provide a reproducible build and test environment.
They are not used to produce measurements: a container shares the host kernel,
so the numbers would still be that kernel's, with an extra level of cgroup
nesting between the harness and the counters it reads.

## 4.10 Validity

Construct validity. The synthetic workload is a model of heap behaviour, not a
sample of it. Where the model is wrong, the results are wrong in the same way;
in particular, the size distribution decides which size classes are
exercised.

Internal validity. Run order is randomised, each configuration runs in its own
process with a fresh cgroup, and a verification step rejects any run whose
process is not running the intended allocator or whose cgroup does not report
the intended limit. Without that step, two cells could silently measure the
same allocator and still produce clean, reproducible numbers.

External validity. The measurements come from a laptop under WSL2 and from a
bare-metal laptop with the same CPU model. Under WSL2 the platform injects
stalls of tens to hundreds of microseconds that no guest counter can see, which
limits tail claims to roughly p99.9; percentiles beyond that are reported but
marked as contaminated. WSL2 has no `cpufreq` interface, so the governor field
is empty and the frequency could not be pinned. On bare metal the median run's
worst idle stall is 4.3 µs, the governor is pinned to `performance`, and
pressure stall information is available (§5.11). Transparent hugepages are
`[always]` on both platforms, a large source of variance, and recorded with
every run. Allocator versions follow the distribution unless pinned, and §5.11
shows that a major-version difference alone can change the result.

Statistical validity. Three repetitions per cell are enough to show a range,
not enough for an interval estimate, and the analysis refuses to compute one.

Scale. This is a pilot, sized to show that the method works and that the
effects are visible. It does not settle the question.
