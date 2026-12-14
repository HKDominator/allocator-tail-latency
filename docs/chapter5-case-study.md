# 5. Case study: a pilot campaign

This chapter reports what the harness measured. The campaign is a pilot: 51
cells, three repetitions each, 165 runs, about fifty minutes of machine time.
It is sized to show that the method works and that the effects are visible, not
to settle the question.

Every number here is generated from the committed run records by
`scripts/make_tables.py` rather than typed in, so the prose and the tables
cannot drift apart. The records are in `results/pilot/`.

I have included the mistakes. Four measurement errors were found and corrected
during this campaign, three of them only because the apparatus checks itself,
and each one had produced numbers that looked entirely reasonable. Section 5.7
sets out what they were and what they would have had me report. That section is
the most useful part of the chapter.

## 5.1 Platform

| Property | Value |
|---|---|
| Kernel | 5.15.167.4-microsoft-standard-WSL2 |
| Virtualised | yes (WSL2) |
| CPU | AMD Ryzen 7 8845HS, 16 cores |
| Transparent hugepages | `[always]` |
| Frequency governor | not exposed under WSL2 |
| cgroup | v2, limits applied through systemd-run |
| Allocators | glibc 2.39, jemalloc 5.3.0, gperftools tcmalloc 4.5.16, mimalloc 2.1.2 |

### The instrument's noise floor

Every run calibrates the clock against itself before measuring anything:
back-to-back reads with no work between them.

| Idle clock pair | Value |
|---|---|
| median | 20 ns |
| p99 | 40 ns |
| p99.9 | 42 ns |
| worst single sample across runs | 3.44 ms |

The median and the maximum differ by five orders of magnitude, and that gap is
the single most important constraint on this chapter. A stall of tens or
hundreds of microseconds happens on an idle process, carries no page faults and
no context switches, and is invisible to every guest-side counter because it
happens at the hypervisor. So a percentile is compared against the *same*
percentile of this distribution: a p99.9 of 2 µs sits roughly fifty times above
the idle p99.9 of 42 ns and is a real measurement, while the maximum of any run
is not distinguishable from the platform and is reported but never argued from.

The instrument's own memory is 15.5 MB against a 192 MB live-set target (8.1%).

## 5.2 The method on one small run, step by step

Every number in the rest of this chapter comes out of a pipeline -- calibrate,
resolve the limit, run, record, pool, subtract a floor, attribute -- and a
campaign of 168 runs is the wrong object on which to check that the pipeline
does what §4 says it does. This section runs the same pipeline on something
small enough to follow by hand: two allocators, one thread, a 32 MB live set,
two-second runs, two points on the pressure axis, two repetitions. Eight runs,
0.3 minutes. The configuration is `orchestrator/configs/worked-example.json`
and the records are in `results/worked-example/`.

**Nothing in this section is a result.** The live set is far too small and the
runs far too short for any percentile here to say anything about an allocator.
The point is the arithmetic.

### Step 1: calibration turns an allocator into a number of bytes

The live-set target is 33,554,432 bytes (32 MiB), which is what the workload
holds live. What each allocator *occupies* to hold it is measured, not assumed:

| Allocator | peak RSS | ratio to live set | ops/s |
|---|---|---|---|
| glibc | 47,861,760 B (45.6 MiB) | 1.43 | 16.0M |
| mimalloc | 63,197,184 B (60.3 MiB) | 1.88 | 18.2M |

Already the reason §4.3 normalises the axis is visible: mimalloc holds 32%
more memory than glibc for the same live set, so a limit expressed in megabytes
would squeeze the two allocators by different amounts and the comparison would
confound appetite with response.

### Step 2: µ resolves to a different limit for each allocator

µ = 1.2 means 1.2 times *that allocator's own* peak:

- glibc: 1.2 × 47,861,760 = **57,434,112 bytes**
- mimalloc: 1.2 × 63,197,184 = **75,836,620 bytes**

This is checkable in the other direction too. The run record for
`W1-glibc-mu1_2-fragnone-t1-x0-random-r0` carries `cgroup.limit_bytes =
57434112`, read back from the cgroup the process actually ran in rather than
copied from the configuration, together with `cgroup.swap_max_bytes =
57434112`, which is `swap_factor: 1.0` applied to the same figure. A limit that
failed to apply shows up here as a mismatch rather than as a quietly
unconstrained run; what the multiplier should be a multiple of in the first
place is §5.9's opening error.

### Step 3: the run measures its own clock before it measures anything else

The same record's `clock` block, from 200,000 calibration samples taken before
the workload starts:

| | |
|---|---|
| resolution | 1 ns |
| minimum delta between two reads | 30 ns |
| p50 / p99 / p99.9 | 30 / 41 / 60 ns |
| **worst single pair** | **219,630 ns** |

The last line is the one that matters. On an idle process doing nothing but
reading the clock twice, one pair took 220 µs. Any allocation sample at or
below that figure cannot be distinguished from a host-level stall, and §4.5.2
is the argument for subtracting it per run rather than campaign-wide.

### Step 4: one run produces one record

That run: 10,782,440 operations in 2.500 s, of which 3,594,150 were `malloc`
calls, with a peak live set of 34,775,530 bytes against the 33,554,432 asked
for, a final fragmentation figure of 0.111, and 2,733,240 bytes charged to the
instrument itself and reported separately -- the quantity §5.9's third error
was about.

Its `malloc` distribution:

| count | mean | p50 | p90 | p99 | p99.9 | p99.99 | min | max |
|---|---|---|---|---|---|---|---|---|
| 3,594,150 | 109.1 ns | 80 | 210 | 410 | 741 | 8,551 | 30 | 1,141,883 |

### Step 5: the histogram, and what its error bound actually is

The record keeps the histogram, not just the percentiles: 3 significant
figures, 1,024 sub-buckets per half, lowest trackable value 1 ns, highest
60 s, 27,648 counters, `overflow = 0`, `total = 3,594,150`, `sum =
392,247,310`.

Two checks a reader can do with a calculator:

- **The mean is the histogram's.** 392,247,310 ÷ 3,594,150 = 109.13 ns, which
  is the `mean` field above. The percentiles and the raw counts are not two
  independent reports that might disagree.
- **The quantile error is bounded and small.** With 1,024 sub-buckets per
  half, the bucket containing a value *v* has width 1 ns for *v* below 2,048,
  and 2^k ns for *v* in [1024·2^k, 2048·2^k). So p99.9 = 741 ns is **exact**;
  p99.99 = 8,551 ns sits in [8192, 16384) with width 8 ns, an error of 0.09%;
  the maximum, 1,141,883 ns, sits in a bucket of width 1,024 ns, again 0.09%.
  This is what §4.5.3 means by bounded relative error, in numbers.

### Step 6: repetitions pool by addition, not by averaging

The two repetitions of that cell merge into one distribution of 6,926,309
samples with p99.9 = 801 ns. Merging histograms is element-wise addition of
counters, which gives exactly the distribution one longer run would have
produced; averaging two p99.9 figures would not. The spread between the two
repetitions is reported beside it -- here 11.6% of the median across the four
cells, worst case 22.2% -- because with two or three repetitions that spread is
an observed range and not a confidence interval (§4.8).

Pooled, the whole example reads:

| Allocator | µ | samples | mean | p50 | p99.9 | ops/s |
|---|---|---|---|---|---|---|
| glibc | — | 6,262,187 | 125.5 ns | 87 | 961 ns | 3.76M |
| glibc | 1.20 | 6,926,309 | 111.7 ns | 80 | 801 ns | 4.16M |
| mimalloc | — | 8,110,845 | 89.3 ns | 60 | 651 ns | 4.86M |
| mimalloc | 1.20 | 7,620,605 | 103.4 ns | 70 | 668 ns | 4.57M |

At this size the constrained cell is no worse than the unconstrained one, which
is exactly what §2.5 predicts for a limit generous enough that no reclaim
happens: a limit that never binds costs nothing. It is also why a pilot needs
cells where the limit *does* bind, and why the campaign in §5.4 goes to
µ = 0.90.

### Step 7: one outlier, and why it is not attributed

Across the eight runs the harness captured 1,257 samples above the 50 µs
capture threshold and dropped none. Take the first one in the record above: a
`free` of a 4,096-byte block that took **200,322 ns**, with
`minflt = majflt = madvise = munmap = mmap = contended = preempted = blocked =
0` and `fwin = 75`.

Two things disqualify it, in the order §4.6 applies them.

1. **It is below this run's own floor.** The floor is 219,630 ns for this run,
   from Step 3. A 200 µs sample on a machine whose idle clock pair reached
   220 µs is not evidence of allocator behaviour. Across the example, 748 of
   the 1,257 events (59.5%) fall at or below their own run's floor.
2. **What evidence it has is windowed.** Every exact counter is zero. `fwin`
   says the fault evidence covers a window of 75 operations rather than this
   call, and §4.6 discards windowed evidence rather than crediting it to one
   sample. In this example 1,253 of 1,257 events are in that position, and of
   the 509 events above the floor, **zero** are attributed to a single
   mechanism.

That is H3's failure reproduced on eight runs, which is the useful thing about
putting it here: the attribution problem is not a property of the pilot's
scale or of its workload. It is a property of what this instrument can see, and
§5.8 quantifies it on the full campaign.

## 5.3 The unconstrained baseline

Clean heap, no limit, four threads: the conditions the published literature
measures in. No hypothesis is tested here. This is the reference ranking that
H2 is judged against, and a check that the harness reproduces known behaviour.

| Allocator | samples | mean | p50 | p99 | p99.9 | p99.99 | ops/s | peak RSS |
|---|---|---|---|---|---|---|---|---|
| glibc | 521M | 155 ns | 48 ns | 1.06 µs | 2.23 µs | 23.36 µs | 13.9M | 316 MB |
| jemalloc | 568M | 99 ns | 40 ns | 863 ns | 1.92 µs | 13.92 µs | 15.3M | 353 MB |
| tcmalloc | 754M | 57 ns | 38 ns | 296 ns | 1.54 µs | 3.63 µs | 21.7M | 324 MB |
| mimalloc | 604M | 99 ns | 59 ns | 393 ns | **808 ns** | 16.82 µs | 16.3M | 357 MB |

This is the harness-validation check from section 3.8, and it passes: the three
modern allocators are 10% to 56% faster than glibc in throughput, and the
ordering is the one this literature reports. tcmalloc is fastest at 21.7M
operations per second; glibc is slowest and also has the smallest footprint, at
1.60 times the live set against 1.65 to 1.86 for the others.

Two things are already visible that a throughput-and-footprint study would not
report.

The ordering depends on which percentile is asked about. tcmalloc has the best
p99 at 296 ns; mimalloc has the best p99.9 at 808 ns, where tcmalloc is 1.9
times worse. An allocator can be the fastest at the 99th percentile and middling
at the 99.9th, and nothing in a mean or a throughput figure would show it.

The tail is where the allocators differ most. The spread between best and worst
is 1.6× at the median, 3.6× at p99, 2.8× at p99.9 and 6.4× at p99.99. The
median barely separates them.

## 5.4 The pressure sweep (H1)

The limit is a multiple of each allocator's own unconstrained peak resident
set, so every allocator is squeezed by the same proportion of its own appetite.

| Allocator | µ | mean | p50 | p99 | p99.9 | p99.99 | p99.9 range | ops/s |
|---|---|---|---|---|---|---|---|---|
| glibc | 1.20 | 170 ns | 49 ns | 1.17 µs | 2.54 µs | 25.87 µs | 15% | 13.0M |
| glibc | 1.00 | 130 ns | 40 ns | 868 ns | 1.70 µs | 17.81 µs | 30% | 19.0M |
| glibc | 0.90 | 174 ns | 40 ns | 1.22 µs | 3.67 µs | 37.41 µs | 38% | 10.5M |
| jemalloc | 1.20 | 85 ns | 38 ns | 767 ns | 1.69 µs | 10.24 µs | 34% | 17.3M |
| jemalloc | 1.00 | 98 ns | 40 ns | 846 ns | 1.93 µs | 21.01 µs | 12% | 15.1M |
| jemalloc | 0.90 | 107 ns | 39 ns | 1.03 µs | 2.75 µs | 33.28 µs | 14% | 10.1M |
| tcmalloc | 1.20 | 68 ns | 40 ns | 360 ns | 1.96 µs | 5.40 µs | 9% | 16.9M |
| tcmalloc | 1.00 | 65 ns | 40 ns | 308 ns | 1.71 µs | 3.95 µs | 26% | 17.2M |
| tcmalloc | 0.90 | 95 ns | 39 ns | 441 ns | 3.19 µs | 36.61 µs | 48% | 7.7M |
| mimalloc | 1.20 | 94 ns | 59 ns | 374 ns | 719 ns | 16.05 µs | 22% | 15.8M |
| mimalloc | 1.00 | 109 ns | 60 ns | 440 ns | 880 ns | 21.31 µs | 16% | 15.4M |
| mimalloc | 0.90 | 501 ns | 49 ns | 1.40 µs | **175.23 µs** | 293.63 µs | 96% | **0.1M** |

The run-to-run range is 9% to 48% of the median across these cells, so a
difference smaller than roughly half an order of magnitude should not be argued
from. The mimalloc row at µ = 0.90 is not such a difference: its p99.9 is 199
times its own value one step earlier. Its range there is 96%, the widest in the
campaign, which says the collapse itself varies between repetitions — not that
it is in doubt.

**H1 asks whether the tail separates allocators that the mean cannot.** Stated
as the ratio of spreads:

| µ | spread at p99.9 | spread at the mean | tail ÷ mean |
|---|---|---|---|
| unconstrained | 5.07× | 2.41× | 2.10 |
| 1.20 | 3.53× | 2.49× | 1.41 |
| 1.00 | 2.20× | 2.00× | 1.10 |
| 0.90 | **63.60×** | 5.29× | **12.02** |

**H1 is supported.** At every point the tail separates allocators more than the
mean does, and when the limit falls below what the allocator wants the
difference becomes enormous: a 63-fold spread at p99.9 against a 5-fold spread
at the mean. An operator comparing these four allocators on mean allocation cost
at µ = 0.90 would see a factor of five between best and worst; the slowest one in
one allocation in a thousand is sixty-three times worse than the best.

![Figure 1. p99.9 allocation latency against the memory limit. mimalloc is the best allocator at every limit it can comfortably meet, and the worst by two orders of magnitude at the one it cannot. The shaded band is what an idle process produces at the same percentile.](figures/fig1-pressure-p999.png)

The mechanism is specific, and it is mimalloc. It has the best p99.9 of all four
at µ ≥ 1.0 — 719 ns, more than twice as good as the next — and the worst by far
at µ = 0.90, at 175 µs, a 199-fold increase over its own value one step earlier.
Its median *falls* over the same step, from 60 ns to 49 ns, so the median does
not merely fail to show the collapse: it points the wrong way. Throughput falls
from 15.4M to 0.1M operations per second, a factor of 150. Nothing in a mean, a
median or a throughput figure measured one step earlier would locate that
cliff.

The non-monotonicity between µ = 1.20 and µ = 1.00 is within the run-to-run
range and I do not read anything into it.

![Figure 2. The same comparison expressed as spreads. The distance between the best and worst allocator grows twelvefold faster at p99.9 than at the mean once the limit falls below what the allocator wants.](figures/fig3-divergence.png)

## 5.5 Does the clean-heap ranking survive? (H2)

Kendall's tau-b between the ordering by p99.9 at the unconstrained clean
baseline and the ordering in each constrained cell.

| µ | fragmentation | tau-b | pairs reversed |
|---|---|---|---|
| 1.20 | clean | 0.667 | jemalloc/tcmalloc |
| 1.20 | contiguous | 0.333 | glibc/tcmalloc, jemalloc/tcmalloc |
| 1.20 | interleaved | 0.667 | jemalloc/tcmalloc |
| 1.00 | clean | 0.333 | glibc/jemalloc, glibc/tcmalloc |
| 0.90 | clean | **−0.333** | glibc/mimalloc, jemalloc/mimalloc, jemalloc/tcmalloc, mimalloc/tcmalloc |
| 0.90 | contiguous | 0.667 | jemalloc/tcmalloc |
| 0.90 | interleaved | 0.333 | jemalloc/tcmalloc |

**H2 is supported, and more strongly than I expected.** Every one of the seven
constrained cells reorders the allocators. At µ = 0.90 on a clean heap tau is
*negative*: the ranking is not merely disturbed but partially inverted, with
four of the six pairs exchanging places. The allocator that looks best on a
clean unconstrained heap is the worst one once memory is tight.

This is the result with the most practical consequence. Choosing an allocator
from published clean-heap benchmarks and deploying it under a memory limit can
select precisely the worst of the four.

## 5.6 Fragmentation, and a cell that did not survive

Intensity 0 leaves the surviving objects contiguous, intensity 1 interleaves
them one-for-one with the holes. Both hold the same volume live, so any
difference is attributable to layout alone.

| Allocator | µ | fragmentation | p50 | p99.9 | p99.99 | peak RSS |
|---|---|---|---|---|---|---|
| glibc | 1.20 | contiguous | 38 ns | 1.73 µs | 28.99 µs | 369 MB |
| glibc | 1.20 | interleaved | 49 ns | 2.46 µs | 24.96 µs | 369 MB |
| glibc | 0.90 | contiguous | 40 ns | 3.33 µs | 36.13 µs | 277 MB |
| glibc | 0.90 | interleaved | 50 ns | 4.33 µs | 44.70 µs | 277 MB |
| mimalloc | 1.20 | contiguous | 68 ns | 876 ns | 17.73 µs | 418 MB |
| mimalloc | 1.20 | interleaved | 59 ns | 812 ns | 18.22 µs | 418 MB |
| mimalloc | 0.90 | contiguous | 60 ns | 1.87 µs | 36.32 µs | 314 MB |
| mimalloc | 0.90 | interleaved | — | — | — | **OOM-killed** |

**The headline result of this section is a cell with no numbers in it.** At µ =
0.90 on a maximally interleaved heap, mimalloc was killed by the kernel: reclaim
could not free enough for the allocation to proceed. This reproduced in 3 of 3
attempts. The other three allocators survive the same cell.

The first campaign pass did not show it, and the reason is worth stating. That
pass sized every limit from a peak resident set inflated by the oversized
instrument of section 5.8, so this cell was given 419 MB rather than the 313 MB
that 0.90 of mimalloc's true footprint comes to, and it ran without difficulty.
The kill is therefore a finding of the corrected campaign alone, with three
repetitions behind it rather than six. It also shows what the instrument fix was
worth: an instrument that inflates the measured footprint loosens every limit
derived from it, and hides exactly the cells where the limit binds.

That is a sharper statement than any latency figure. It locates a limit below
which this allocator cannot run this workload at all, and it depends on the
*layout* of the free memory rather than its quantity: the same volume live, with
the survivors contiguous rather than interleaved, runs without difficulty.

A run that dies writes no record, so this cell initially appeared in the tables
as a blank — indistinguishable from a cell that had not been scheduled. The
campaign now records non-surviving runs explicitly. For a study whose
independent variable is a memory limit, the point at which an allocator stops
working is a first-class result and cannot be allowed to render as absence.

**H5, the fragmentation-by-limit interaction, is not resolved by this pilot.**
For glibc, interleaving costs 42% at µ = 1.20 (1.73 to 2.46 µs) and 30% at
µ = 0.90 (3.33 to 4.33 µs) — both real-looking but both within the 15–38%
run-to-run range glibc shows in these cells, and in any case not *larger* under
pressure, which is what H5 predicts. For mimalloc the effect is −7% at µ = 1.20
and unbounded at µ = 0.90, since the run does not complete.

So the interaction appears in this data as a survival threshold rather than as a
term in a model fitted to latencies, and a model fitted to the cells that *did*
complete would miss it entirely by construction. Testing H5 as stated needs a
finer sweep around the threshold than three limit points can provide, and a
treatment of non-completing cells that the current statistical model does not
have.

## 5.7 Design against configuration (H4)

jemalloc only, at µ = 0.90 on an interleaved heap, with its page-return policy
swept through `MALLOC_CONF`.

| Decay setting | p50 | p99.9 | p99.99 | peak RSS | outliers dropped |
|---|---|---|---|---|---|
| `dirty_decay_ms:0,muzzy_decay_ms:0` | 30 ns | **19.34 µs** | 52.29 µs | 279 MB | 399,579 |
| `dirty_decay_ms:10000,muzzy_decay_ms:0` | 39 ns | 2.52 µs | 30.96 µs | 317 MB | 0 |
| `dirty_decay_ms:30000,muzzy_decay_ms:30000` | 29 ns | 2.29 µs | 26.24 µs | 317 MB | 0 |
| default (shipped) | 39 ns | 2.96 µs | 34.05 µs | 317 MB | 0 |

**H4 is supported.** The spread within jemalloc across its own settings is
**8.45×** at p99.9. The spread between the four allocators at their defaults in
the same regime is 2.20× to 5.07×. Changing one allocator's configuration moves
the tail further than changing the allocator does.

The eager setting buys 38 MB of footprint — 12% — for 8.4 times the tail
latency. It is a clear loss at this working point, and it is a setting a
reasonable person might choose while trying to reduce memory use.

The dropped-outlier column is itself a measurement. Eager decay produced roughly
400,000 above-threshold events in fifteen seconds against zero for every other
setting; it releases pages so aggressively that the capture buffer, sized for
20,000 per thread, overflowed. The release syscalls are the slow events.

## 5.8 What the slow allocations were doing (H3)

| Allocator | captured | platform | above floor | page return | page fault | other | unexplained | page returns observable |
|---|---|---|---|---|---|---|---|---|
| glibc | 613,203 | 23% | 472,720 | 0% | 0% | 5% | 95% | no |
| jemalloc | 667,057 | 24% | 504,526 | 2% | 0% | 0% | 98% | yes |
| tcmalloc | 478,913 | 14% | 411,014 | 1% | 0% | 3% | 96% | yes |
| mimalloc | 506,737 | 40% | 305,755 | **17%** | 1% | 6% | 77% | yes |

![Figure 3. Mechanism breakdown of above-floor outliers. The unexplained share is large and honest: fault evidence is call-scoped for only 1.4% of events, so only the exactly measurable mechanisms can attribute anything.](figures/fig4-attribution.png)

**H3 is not supported at pilot scale.** Between 77% and 98% of above-floor
events are unexplained, and the falsification criterion in section 4.8 says H3
fails if most such samples cannot be attributed.

The reason is instrumental, not conceptual, and it is quantified. Fault and
context-switch counters cost a syscall to read, so their baseline is refreshed
every 256 operations; **98.6% of captured events carry a window wider than a
single call**, and evidence spread over 256 operations is not evidence about one
of them. That evidence is discarded, leaving only the mechanisms measurable
exactly — the interposed syscall counters — to attribute anything.

Where exact evidence exists it does attribute events, and informatively:
page return accounts for 17% of mimalloc's above-floor outliers, the allocator
whose tail collapses under pressure. That is consistent with the project's
central claim, but 17% of one allocator is not a demonstration of it.

Two caveats on the zeros. glibc's 0% means nothing at all: it routes `mmap`
through an internal alias that symbol interposition cannot reach, verified
against `mallinfo2`. tcmalloc's 1% is a property of the allocator — gperftools
prefers `sbrk` and does not release unless asked.

The fix is the eBPF attribution the plan originally specified, which this kernel
cannot provide. A cheaper partial fix is to raise the capture threshold so that
fewer, slower events are captured and the baseline can be refreshed around each.

## 5.9 Four measurement errors

Each of these produced plausible numbers. Three were caught by the apparatus
rather than by me reading output.

**The limit was a multiple of the wrong thing.** Expressed against the live-set
target, µ = 1.05 was about half what the process needs, because these allocators
hold 1.6 to 1.9 times the live set before anything is constrained. The cell was
killed before producing data and the most interesting end of the axis was simply
missing. Limits are now multiples of each allocator's own calibrated footprint.

**Swap decided which experiment was running.** The live set is touched anonymous
memory; with swap at zero the kernel cannot reclaim it at all, so a hard limit is
a cliff rather than a gradient. Under `memory.high` instead, the same cell fell
from 77 million operations to 5,662 with a p99 of 430 ms — the kernel's throttle
penalty, not allocator behaviour.

**The instrument was biasing the footprint comparison.** The slot table was sized
at a configured ceiling rather than at what the workload holds: 91.6 MB of the
104.8 MB the instrument allocated, when only about 38,000 objects are ever live.
I expected this to inflate all four allocators equally and planned to report it
as a uniform caveat. It does not. A large `calloc` of a fresh mapping is lazily
zeroed, so the untouched remainder never becomes resident under an allocator that
maps lazily, while one that commits eagerly pays for every page:

Calibrated peak resident set, before and after:

| Allocator | with oversized table | corrected | ratio before | ratio after |
|---|---|---|---|---|
| glibc | 307 MB | 307 MB | 1.60 | 1.60 |
| jemalloc | 355 MB | 349 MB | 1.85 | 1.82 |
| tcmalloc | 409 MB | 317 MB | 2.13 | 1.65 |
| mimalloc | 444 MB | 348 MB | 2.31 | 1.81 |

The uncorrected campaign would have reported mimalloc holding 2.31 times the
live set when it holds 1.81, and would have done so on the footprint axis
itself, favouring the allocators that map lazily. Because limits are multiples
of measured footprint, it also diluted the pressure axis: with it corrected,
H1's ratio at µ = 0.90 went from 1.72 to 12.02. The first campaign is kept in
`results/pilot-v1-bloated-instrument/` for comparison.

**A machine suspend silently corrupted runs.** The laptop slept twice during the
first campaign. `CLOCK_MONOTONIC` does not advance across a suspend, so the two
runs in flight reported an ordinary 18 seconds of measurement and were marked
usable — while producing a third of the throughput of their own repetitions and
a maximum thirty times worse. A run now compares its wall-clock span against the
time it can account for and rejects itself if more than a minute is unexplained.
The check caught one further suspended run in the second campaign.

## 5.10 The swap-free regime, and a second platform

Everything above was measured with swap configured, which §2.5 identified as the
condition the pressure axis depends on. This section tests that identification
rather than assuming it, on two machines.

### Why the question arose

The campaign was moved to a research cluster -- `GPUGTX1080-N13`, Debian 12,
Linux 6.1, a 16-core Xeon E5-2620 v4 with 110 GB of memory, itself a KVM guest
-- to replicate the pilot on larger and less virtualised hardware. Two things
were found there. The calibration reproduced the laptop's allocator footprints
to within 2%, every ratio landing inside the 1.60 to 1.82 band §5.9 predicts,
which is a clean statement that the instrument transfers between machines. And
the box has **no swap device at all**, so the pressure sweep could not be run
on it as designed: in a gate campaign every cell at µ ≤ 1.0 was killed, every
cell at µ ≥ 1.1 survived apart from a single mimalloc repetition at µ = 1.2,
and p99.9 across the surviving cells did not move with µ.

That result on its own is an anecdote about one machine, because machine and
condition are confounded: the cluster differs from the laptop in hardware *and*
in having no swap, and §5.1's noise-floor comparison shows the hardware
difference to be smaller than expected. So the arm was re-run here, on the
laptop, with `swap_factor: 0` and everything else identical -- same seed, same
workload block, same three repetitions, and the pilot's own calibration file so
that each µ resolves to the same limit **in bytes** as it did with swap. The
configuration is `orchestrator/configs/swapfree-pressure.json`; the records are
in `results/swapfree-pressure/`.

### Survival

Sixty runs, of which 37 completed and 23 were killed, in 12.4 minutes.

| µ | glibc | jemalloc | tcmalloc | mimalloc |
|---|---|---|---|---|
| 0.90 | 0/3 | 0/3 | 0/3 | 0/3 |
| 1.00 | 0/3 | **2/3** | **1/3** | 0/3 |
| 1.10 | 3/3 | 3/3 | 3/3 | **1/3** |
| 1.20 | 3/3 | 3/3 | 3/3 | 3/3 |
| 1.40 | 3/3 | 3/3 | 3/3 | 3/3 |

Every one of those cells ran to completion with swap. Twelve of them are the µ
= 0.90 and µ = 1.00 rows of §5.4, which produced the evidence for H1 and H2;
without swap, nine of those twelve runs do not produce a latency distribution at
all, because the process is dead.

The prediction stated before this arm was run was that the laptop would also
lose every cell at µ ≤ 1.0 and that its surviving cells would be flat in µ. The
second half is confirmed below. **The first half is confirmed at µ = 0.90 and
falsified at µ = 1.00**, where three runs of twelve survived. The boundary is
not a step at a fixed µ: it is a stochastic threshold, and at µ = 1.00 -- a
limit set exactly at the allocator's own measured peak -- survival is close to a
coin flip. That is the more informative answer, and it is the kind of detail a
single repetition per cell cannot see.

It also settles a question the cluster left open. There, mimalloc survived µ =
1.1, died at µ = 1.2 and survived µ = 1.4, on one repetition each, which looked
either like fragility or like noise. Here, with three repetitions, mimalloc dies
in two runs of three at µ = 1.1 and survives all three at µ = 1.2 and µ = 1.4.
Its survival threshold is simply higher than the other three allocators' -- it
is the only one that needs µ ≥ 1.2 to run reliably -- and the cluster's
non-monotone ordering was the noise, not a fragility ranking.

### Latency, among the cells that lived

p99.9 of `malloc`, pooled per cell. The mimalloc row at µ = 1.10 rests on the
single repetition that survived and is marked accordingly.

| Allocator | µ = 1.10 | µ = 1.20 | µ = 1.40 |
|---|---|---|---|
| glibc | 4.08 µs | 4.02 µs | 3.31 µs |
| jemalloc | 2.42 µs | 2.45 µs | 2.42 µs |
| tcmalloc | 3.10 µs | 3.38 µs | 3.34 µs |
| mimalloc | 1.04 µs *(n = 1)* | 1.11 µs | 1.09 µs |

The run-to-run range over this arm is 6.8% of the median, worst case 64%.
Against that, **nothing in this table moves with µ.** Changing the limit changes
nothing until it kills the process, which is the shape the cluster reported and
is now reproduced on different hardware under the same condition.

The spread between allocators tells the same story from the other side:

| µ | spread at p99.9 | spread at the mean | tail ÷ mean |
|---|---|---|---|
| 1.40 | 3.07× | 2.19× | 1.40 |
| 1.20 | 3.63× | 2.36× | 1.54 |
| 1.10 | 3.91× | 2.56× | 1.53 |
| 1.00 | 1.30× | 1.33× | 0.98 |

Compare §5.4's with-swap figures: 2.10 unconstrained, 1.41 at µ = 1.20, 1.10 at
µ = 1.00, and **12.02 at µ = 0.90**. Without swap the ratio never leaves the
band the unconstrained baseline already occupies. **The divergence H1 measures
does not appear at any limit this workload survives.**

### What this establishes, and what it does not

The 2×2 the cluster asked for is now three-quarters filled:

| | with swap | swap-free |
|---|---|---|
| laptop, WSL2 | §5.3 to §5.9 | this section |
| cluster, KVM | impossible, no swap device | gate campaign, above |

Laptop-with-swap against laptop-without, on fixed hardware and byte-identical
limits, isolates the mechanism: **the H1 divergence and the mimalloc collapse at
µ = 0.90 are produced by reclaim, not by the memory limit as such.** Where the
kernel has somewhere to put anonymous pages it reclaims them, the workload pays
for that in its tail, and the allocators differ enormously in what they pay.
Where it has nowhere to put them, there is no gradient to measure and the only
available outcome is death. A memory limit by itself does not make allocation
slow. A memory limit that forces reclaim does.

Two limits on this comparison, both stated rather than buried:

- **The two arms were measured three weeks apart on the same machine.** At µ =
  1.20 the swap-free p99.9 is 1.4 to 1.7 times the with-swap value for all four
  allocators, uniformly. A uniform shift across every allocator is more
  consistent with a noisier host than with a condition effect, and this arm's
  idle floor is worse -- a worst single sample of 448 µs against the 26 to 180
  µs of §5.1. The *absolute* levels across conditions should therefore not be
  compared; the shape in µ and the survival pattern should, and both are
  measured within a single arm.
- **The cluster's records are not in this repository.** Its numbers are quoted
  from the deployment report written on that machine, not recomputed here, and
  the fourth cell of the 2×2 is unobtainable by construction: a machine with no
  swap device cannot be run with swap.

## 5.11 Summary

| Hypothesis | Verdict | Evidence |
|---|---|---|
| H1 — the tail diverges where the mean does not | **supported, with swap** | tail spread 63.6× against mean spread 5.3× at µ = 0.90; the divergence is absent in every swap-free cell that survives (§5.10) |
| H2 — the clean-heap ranking does not transfer | **supported** | all 7 constrained cells reorder; tau = −0.333 at µ = 0.90 |
| H3 — tail events can be attributed to mechanisms | **not supported** | 77–98% unexplained; 98.6% of evidence is windowed |
| H4 — configuration matters as much as design | **supported** | 8.45× within jemalloc against 2.2–5.1× between allocators |
| H5 — fragmentation and the limit interact | **unresolved** | expressed as a survival threshold, not a latency term |

The two results that would change what someone does are H2 and H4. Published
clean-heap comparisons can select the worst allocator for a memory-constrained
deployment — at µ = 0.90 the best allocator on a clean heap becomes the worst,
and in one cell stops running at all. And an allocator's page-return setting
moves its tail further than the choice of allocator does, which means the
question "which allocator?" is less consequential than "configured how?"

H1's verdict carries a condition that §5.10 established and the earlier sections
could not: the divergence is a property of the *reclaim* a limit forces, not of
the limit. On the same machine with the same limits in bytes and no swap, the
tail-to-mean ratio stays inside the band the unconstrained baseline already
occupies at every µ the workload survives, and the cells that produced the
H1 evidence do not run at all. Any deployment reasoning from these numbers has
to know which of the two regimes it is in, and container deployments are
routinely in the second.

What this pilot does not establish is the mechanism at the level H3 asked for.
H3 failed for an instrumental reason that is understood and quantified, and
until it is fixed the account of *why* mimalloc collapses at µ = 0.90 rests on
17% of its outliers rather than on most of them. That is the first thing the
full campaign has to address.
