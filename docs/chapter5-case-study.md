# 5. Case study: a pilot campaign

This chapter reports what the harness measured. The campaign is a pilot of 51
cells with three repetitions each, 165 runs in about fifty minutes of machine
time. It is sized to show that the method works and that the effects are
visible; it cannot settle the question. Sections 5.3 to 5.9 report the campaign
as measured on the laptop under WSL2. Section 5.10 re-runs the pressure arm
without swap, and §5.11 re-runs the whole campaign on bare metal on the same
CPU model.

Every number here is generated from the committed run records by
`scripts/make_tables.py`, not typed in, so the prose and the tables cannot
drift apart. The records are in `results/pilot/`.

The chapter also reports the mistakes. Four measurement errors were found and
corrected during the campaign, three of them only because the apparatus checks
itself, and each had produced numbers that looked reasonable. Section 5.9
describes them and what they would have led me to report.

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

Every run calibrates the clock against itself before measuring anything, using
back-to-back reads with no work between them.

| Idle clock pair | Value |
|---|---|
| median | 28 ns |
| p99 | 39 ns |
| p99.9 | 41 ns |
| worst single sample, median run | 68.5 µs |
| worst single sample across runs | 726 µs |

The first three rows are medians across the 165 runs. Every run's worst pair
lies between 12.7 µs and 726 µs, and 45 runs saw a stall above 100 µs. The
median and the maximum differ by more than four orders of magnitude, and that
gap is the main constraint on this chapter. A stall of tens or hundreds of
microseconds occurs on an idle process, carries no page faults and no context
switches, and is invisible to every guest-side counter because it happens at
the hypervisor. A percentile is therefore compared with the same percentile of
this distribution. A p99.9 of 2 µs is roughly fifty times the idle p99.9 of
41 ns and is a real measurement, while the maximum of any run cannot be
distinguished from the platform; it is reported, but no argument rests on it.

The instrument's own memory is 15.5 MB against a 192 MB live-set target (8.1%).

## 5.2 The method on one small run, step by step

Every number in the rest of this chapter comes out of a pipeline: calibrate,
resolve the limit, run, record, pool, subtract a floor, attribute. A campaign of
168 runs is too large to check by hand that the pipeline does what §4
describes, so this section runs it on a configuration small enough to follow:
two allocators, one thread, a 32 MB live set, two-second runs, two points on
the pressure axis and two repetitions, for eight runs in 0.3 minutes. The
configuration is `orchestrator/configs/worked-example.json`, and the records
are in `results/worked-example/`.

None of the numbers in this section is a result. The live set is far too small
and the runs far too short for any percentile here to say anything about an
allocator; the section is about the arithmetic.

### Step 1: calibration turns an allocator into a number of bytes

The live-set target is 33,554,432 bytes (32 MiB), the amount the workload holds
live. How much memory each allocator occupies to hold it is measured:

| Allocator | peak RSS | ratio to live set | ops/s |
|---|---|---|---|
| glibc | 47,861,760 B (45.6 MiB) | 1.43 | 16.0M |
| mimalloc | 63,197,184 B (60.3 MiB) | 1.88 | 18.2M |

This already shows why §4.3 normalises the axis. mimalloc holds 32% more memory
than glibc for the same live set, so a limit expressed in megabytes would
squeeze the two allocators by different amounts, and the comparison would mix
up appetite with response.

### Step 2: µ resolves to a different limit for each allocator

µ = 1.2 means 1.2 times that allocator's own peak:

- glibc: 1.2 × 47,861,760 = 57,434,112 bytes
- mimalloc: 1.2 × 63,197,184 = 75,836,620 bytes

This can be checked in the other direction. The run record for
`W1-glibc-mu1_2-fragnone-t1-x0-random-r0` carries `cgroup.limit_bytes =
57434112`, read back from the cgroup the process ran in, not copied from the
configuration, together with `cgroup.swap_max_bytes = 57434112`, which is
`swap_factor: 1.0` applied to the same figure. A limit that failed to apply
would show up here as a mismatch, not as a silently unconstrained run. The
question of what the multiplier should multiply is the first error in §5.9.

### Step 3: the run measures its own clock first

The same record's `clock` block, from 200,000 calibration samples taken before
the workload starts:

| | |
|---|---|
| resolution | 1 ns |
| minimum delta between two reads | 30 ns |
| p50 / p99 / p99.9 | 30 / 41 / 60 ns |
| worst single pair | 219,630 ns |

The last line is the important one. On an idle process doing nothing but
reading the clock twice, one pair took 220 µs. An allocation sample at or below
that figure cannot be distinguished from a host-level stall, and §4.5.2 gives
the reason for subtracting the floor per run instead of campaign-wide.

### Step 4: one run produces one record

That run performed 10,782,440 operations in 2.500 s, of which 3,594,150 were
`malloc` calls. Its peak live set was 34,775,530 bytes against the 33,554,432
requested, its final fragmentation was 0.111, and 2,733,240 bytes were charged
to the instrument and reported separately, which is the quantity behind the
third error in §5.9.

Its `malloc` distribution:

| count | mean | p50 | p90 | p99 | p99.9 | p99.99 | min | max |
|---|---|---|---|---|---|---|---|---|
| 3,594,150 | 109.1 ns | 80 | 210 | 410 | 741 | 8,551 | 30 | 1,141,883 |

### Step 5: the histogram, and its actual error bound

The record keeps the histogram as well as the percentiles: 3 significant
figures, 1,024 sub-buckets per half, lowest trackable value 1 ns, highest
60 s, 27,648 counters, `overflow = 0`, `total = 3,594,150`, `sum =
392,247,310`.

Two checks can be done with a calculator.

- The mean comes from the histogram: 392,247,310 ÷ 3,594,150 = 109.13 ns,
  which is the `mean` field above. The percentiles and the raw counts are not
  two independent reports that might disagree.
- The quantile error is bounded and small. With 1,024 sub-buckets per half,
  the bucket containing a value *v* is 1 ns wide for *v* below 2,048, and
  2^k ns wide for *v* in [1024·2^k, 2048·2^k). So p99.9 = 741 ns is exact;
  p99.99 = 8,551 ns lies in [8192, 16384), where buckets are 8 ns wide, an
  error of 0.09%; and the maximum, 1,141,883 ns, lies in a bucket 1,024 ns
  wide, again 0.09%. These are the numbers behind the bounded relative error
  of §4.5.3.

### Step 6: repetitions are pooled by addition, not by averaging

The two repetitions of that cell merge into one distribution of 6,926,309
samples with p99.9 = 801 ns. Merging histograms adds their counters, which
gives exactly the distribution one longer run would have produced; averaging
two p99.9 figures would not. The spread between the two repetitions is
reported beside it, here 11.6% of the median across the four cells and 22.2% at
worst. With two or three repetitions that spread is an observed range, not a
confidence interval (§4.8).

Pooled, the whole example reads:

| Allocator | µ | samples | mean | p50 | p99.9 | ops/s |
|---|---|---|---|---|---|---|
| glibc | — | 6,262,187 | 125.5 ns | 87 | 961 ns | 3.76M |
| glibc | 1.20 | 6,926,309 | 111.7 ns | 80 | 801 ns | 4.16M |
| mimalloc | — | 8,110,845 | 89.3 ns | 60 | 651 ns | 4.86M |
| mimalloc | 1.20 | 7,620,605 | 103.4 ns | 70 | 668 ns | 4.57M |

At this size the constrained cell is no worse than the unconstrained one. This
is what §2.5 predicts for a limit generous enough that no reclaim happens: a
limit that never binds costs nothing. A pilot therefore needs cells where the
limit does bind, which is why the campaign in §5.4 goes down to µ = 0.90.

### Step 7: one outlier, and why it is not attributed

Across the eight runs the harness captured 1,257 samples above the 50 µs
capture threshold and dropped none. The first one in the record above is a
`free` of a 4,096-byte block that took 200,322 ns, with
`minflt = majflt = madvise = munmap = mmap = contended = preempted = blocked =
0` and `fwin = 75`.

Two things disqualify it, in the order §4.6 applies them.

1. It is below this run's own floor of 219,630 ns, from Step 3. A 200 µs
   sample on a machine whose idle clock pair reached 220 µs is not evidence of
   allocator behaviour. Across the example, 748 of the 1,257 events (59.5%)
   fall at or below their own run's floor.
2. Its evidence is windowed. Every exact counter is zero, and `fwin` says the
   fault evidence covers a window of 75 operations, not this call alone. §4.6
   discards windowed evidence instead of crediting it to one sample. In this
   example 1,253 of the 1,257 events are in that position, and none of the 509
   events above the floor is attributed to a single mechanism.

This is H3's failure reproduced on eight runs. The attribution problem is
therefore not caused by the pilot's scale or its workload; it comes from what
this instrument can see, and §5.8 quantifies it on the full campaign.

## 5.3 The unconstrained baseline

These are the conditions the published literature measures in: a clean heap,
no limit, four threads. No hypothesis is tested here. The section gives the
reference ranking against which H2 is judged, and checks that the harness
reproduces known behaviour.

| Allocator | samples | mean | p50 | p99 | p99.9 | p99.99 | ops/s | peak RSS |
|---|---|---|---|---|---|---|---|---|
| glibc | 521M | 155 ns | 48 ns | 1.06 µs | 2.23 µs | 23.36 µs | 13.9M | 316 MB |
| jemalloc | 568M | 99 ns | 40 ns | 863 ns | 1.92 µs | 13.92 µs | 15.3M | 353 MB |
| tcmalloc | 754M | 57 ns | 38 ns | 296 ns | 1.54 µs | 3.63 µs | 21.7M | 324 MB |
| mimalloc | 604M | 99 ns | 59 ns | 393 ns | 808 ns | 16.82 µs | 16.3M | 357 MB |

The harness-validation check from §3.8 passes. The three modern allocators have
10% to 56% higher throughput than glibc, in the order this literature reports.
tcmalloc is fastest at 21.7M operations per second. glibc is slowest and also
has the smallest footprint, 1.60 times the live set against 1.65 to 1.86 for
the others.

Two things are visible already that a throughput-and-footprint study would not
report.

The ordering depends on the percentile. tcmalloc has the best p99, at 296 ns,
but mimalloc has the best p99.9, at 808 ns, where tcmalloc is 1.9 times worse.
An allocator can be the fastest at the 99th percentile and middling at the
99.9th, and no mean or throughput figure would show it.

The allocators differ most in the tail. The ratio of worst to best is 1.6× at
the median, 3.6× at p99, 2.8× at p99.9 and 6.4× at p99.99, so the median barely
separates them.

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
| mimalloc | 0.90 | 501 ns | 49 ns | 1.40 µs | 175.23 µs | 293.63 µs | 96% | 0.1M |

The run-to-run range is 9% to 48% of the median across these cells, so a
difference smaller than roughly half an order of magnitude should not be
argued from. The mimalloc row at µ = 0.90 is far outside that: its p99.9 is 199
times its value one step earlier. Its range there is 96%, the widest in the
campaign, which means the size of the collapse varies between repetitions; the
collapse itself occurs in all of them.

H1 asks whether the tail separates allocators that the mean does not. As the
ratio of spreads:

| µ | spread at p99.9 | spread at the mean | tail ÷ mean |
|---|---|---|---|
| unconstrained | 2.75× | 2.73× | 1.01 |
| 1.20 | 3.53× | 2.49× | 1.41 |
| 1.00 | 2.20× | 2.00× | 1.10 |
| 0.90 | 63.60× | 5.29× | 12.02 |

H1 is supported on this platform. On the unconstrained baseline the tail and
the mean separate the allocators equally, with a ratio of 1.01. At every
limited point the tail separates them more than the mean does, and once the
limit falls below what the allocator wants the gap is very large: a 63-fold
spread at p99.9 against a 5-fold spread at the mean. An operator comparing
these four allocators by mean allocation cost at µ = 0.90 would see a factor of
five between best and worst, while at one allocation in a thousand the slowest
is sixty-three times worse than the best.

![Figure 1. p99.9 allocation latency against the memory limit. mimalloc is the best allocator at every limit it can comfortably meet, and the worst by two orders of magnitude at the one it cannot. The shaded band is what an idle process produces at the same percentile.](figures/fig1-pressure-p999.png)

The effect comes from one allocator, mimalloc. It has the best p99.9 of the
four at µ ≥ 1.0 (719 ns, more than twice as good as the next) and by far the
worst at µ = 0.90, 175 µs, a 199-fold increase over its value one step
earlier. Its median falls over the same step, from 60 ns to 49 ns, so the
median does not just miss the collapse; it moves in the opposite direction.
Throughput falls from 15.4M to 0.1M operations per second, a factor of 150.
No mean, median or throughput figure measured one step earlier would have
predicted it.

The non-monotonic step between µ = 1.20 and µ = 1.00 is within the run-to-run
range, and I do not interpret it.

An earlier version of this table gave the unconstrained row as 5.07×, 2.41× and
2.10. Those figures compared arbitrary cells. The unconstrained point has
several cells per allocator (the baseline and the thread-count and
cross-thread-free variants of the threading experiment), and the function
computing the spread kept whichever one it met last. It now takes exactly one
cell per allocator and refuses to run otherwise. The limited rows were not
affected, because each allocator has one cell at each limit, and neither were
the figures or the H2 table of §5.5.

![Figure 2. The same comparison expressed as spreads. Once the limit falls below what the allocator wants, the distance between the best and worst allocator is twelve times larger, relative to its unconstrained value, at p99.9 than at the mean.](figures/fig3-divergence.png)

## 5.5 Does the clean-heap ranking survive? (H2)

The table gives Kendall's tau-b between the ordering by p99.9 at the
unconstrained clean baseline and the ordering in each constrained cell.

| µ | fragmentation | tau-b | pairs reversed |
|---|---|---|---|
| 1.20 | clean | 0.667 | jemalloc/tcmalloc |
| 1.20 | contiguous | 0.333 | glibc/tcmalloc, jemalloc/tcmalloc |
| 1.20 | interleaved | 0.667 | jemalloc/tcmalloc |
| 1.00 | clean | 0.333 | glibc/jemalloc, glibc/tcmalloc |
| 0.90 | clean | −0.333 | glibc/mimalloc, jemalloc/mimalloc, jemalloc/tcmalloc, mimalloc/tcmalloc |
| 0.90 | contiguous | 0.667 | jemalloc/tcmalloc |
| 0.90 | interleaved | 0.333 | jemalloc/tcmalloc |

H2 is supported on this platform, more strongly than I expected. All seven
constrained cells reorder the allocators. At µ = 0.90 on a clean heap tau is
negative: four of the six pairs exchange places, so the ranking is partly
inverted. The allocator that looks best on a clean unconstrained heap is the
worst once memory is tight.

For a practitioner this is the most consequential result on WSL2: choosing an
allocator from published clean-heap benchmarks and deploying it under a memory
limit can select the worst of the four.

## 5.6 Fragmentation, and a cell that did not survive

Intensity 0 leaves the surviving objects contiguous, and intensity 1
interleaves them one-for-one with the holes. Both hold the same volume live, so
any difference can be attributed to layout.

| Allocator | µ | fragmentation | p50 | p99.9 | p99.99 | peak RSS |
|---|---|---|---|---|---|---|
| glibc | 1.20 | contiguous | 38 ns | 1.73 µs | 28.99 µs | 369 MB |
| glibc | 1.20 | interleaved | 49 ns | 2.46 µs | 24.96 µs | 369 MB |
| glibc | 0.90 | contiguous | 40 ns | 3.33 µs | 36.13 µs | 277 MB |
| glibc | 0.90 | interleaved | 50 ns | 4.33 µs | 44.70 µs | 277 MB |
| mimalloc | 1.20 | contiguous | 68 ns | 876 ns | 17.73 µs | 418 MB |
| mimalloc | 1.20 | interleaved | 59 ns | 812 ns | 18.22 µs | 418 MB |
| mimalloc | 0.90 | contiguous | 60 ns | 1.87 µs | 36.32 µs | 314 MB |
| mimalloc | 0.90 | interleaved | — | — | — | OOM-killed |

The main result of this section is the cell with no numbers. At µ = 0.90 on a
maximally interleaved heap, the kernel killed mimalloc because reclaim could not
free enough for the allocation to proceed. This happened in 3 of 3 attempts.
The other three allocators survive the same cell.

The first campaign pass did not show it. That pass sized every limit from a
peak resident set inflated by the oversized instrument described in §5.9, so
this cell was given 419 MB instead of the 313 MB that 0.90 of mimalloc's true
footprint comes to, and it ran without difficulty. The kill was therefore found
only in the corrected campaign, and has three repetitions behind it, not six.
It also shows the value of the instrument fix: an instrument that inflates the
measured footprint loosens every limit derived from it, and hides the cells
where the limit binds.

This result says more than a latency figure would. It locates a limit below
which this allocator cannot run this workload, and the limit depends on the
layout of the free memory, not its quantity: with the same volume live and the
survivors contiguous, the run completes without difficulty.

A run that dies writes no record, so at first this cell appeared in the tables
as a blank, indistinguishable from a cell that had never been scheduled. The
campaign now records runs that did not survive. When the independent variable
is a memory limit, the point at which an allocator stops working is a result,
and it should not be displayed as missing data.

H5, the fragmentation-by-limit interaction, is not resolved by this pilot. For
glibc, interleaving costs 42% at µ = 1.20 (1.73 to 2.46 µs) and 30% at µ = 0.90
(3.33 to 4.33 µs). Both lie within the 15–38% run-to-run range glibc shows in
these cells, and neither is larger under pressure, which is what H5 predicts.
For mimalloc the effect is −7% at µ = 1.20 and unbounded at µ = 0.90, since the
run does not complete.

In this data the interaction appears as a survival threshold, not as a term in
a model fitted to latencies, and a model fitted only to the cells that
completed would miss it by construction. Testing H5 as stated needs a finer
sweep around the threshold than three limit points provide, and a treatment of
non-completing cells that the current statistical model does not have.

## 5.7 Design against configuration (H4)

This arm uses jemalloc only, at µ = 0.90 on an interleaved heap, with its
page-return policy swept through `MALLOC_CONF`.

| Decay setting | p50 | p99.9 | p99.99 | peak RSS | outliers dropped |
|---|---|---|---|---|---|
| `dirty_decay_ms:0,muzzy_decay_ms:0` | 30 ns | 19.34 µs | 52.29 µs | 279 MB | 399,579 |
| `dirty_decay_ms:10000,muzzy_decay_ms:0` | 39 ns | 2.52 µs | 30.96 µs | 317 MB | 0 |
| `dirty_decay_ms:30000,muzzy_decay_ms:30000` | 29 ns | 2.29 µs | 26.24 µs | 317 MB | 0 |
| default (shipped) | 39 ns | 2.96 µs | 34.05 µs | 317 MB | 0 |

H4 is supported. The spread within jemalloc across its own settings is 8.45×
at p99.9, while the spread between the four allocators at their defaults in the
same regime is 2.20× to 3.53×. Changing one allocator's configuration moves the
tail further than changing the allocator.

The eager setting saves 38 MB of footprint, 12%, at the price of 8.4 times the
tail latency. At this working point that is a clear loss, and it is a setting a
reasonable person might choose when trying to reduce memory use.

The dropped-outlier column is also a measurement. Eager decay produced roughly
400,000 above-threshold events in fifteen seconds, against zero for every other
setting. It releases pages so often that the capture buffer, sized for 20,000
events per thread, overflowed. The release system calls are the slow events.

## 5.8 What the slow allocations were doing (H3)

| Allocator | captured | platform | above floor | page return | page fault | other | unexplained | page returns observable |
|---|---|---|---|---|---|---|---|---|
| glibc | 613,203 | 23% | 472,720 | 0% | 0% | 5% | 95% | no |
| jemalloc | 667,057 | 24% | 504,526 | 2% | 0% | 0% | 98% | yes |
| tcmalloc | 478,913 | 14% | 411,014 | 1% | 0% | 3% | 96% | yes |
| mimalloc | 506,737 | 40% | 305,755 | 17% | 1% | 6% | 77% | yes |

![Figure 3. Mechanism breakdown of above-floor outliers. The unexplained share is large because fault evidence is scoped to a single call for only 1.4% of events, so only the mechanisms measured exactly can attribute anything.](figures/fig4-attribution.png)

H3 is not supported at pilot scale. Between 77% and 98% of above-floor events
are unexplained, and the criterion in §4.8 says H3 fails if most such samples
cannot be attributed.

The cause lies in the instrument, not in the model, and it can be quantified.
Fault and context-switch counters cost a system call to read, so their
baseline is refreshed every 256 operations, and 98.6% of captured events carry
a window wider than a single call. Evidence spread over 256 operations says
nothing reliable about one of them, so it is discarded, and only the mechanisms
measured exactly (the interposed system-call counters) can attribute anything.

Where exact evidence exists, it does attribute events. Page return accounts for
17% of the above-floor outliers of mimalloc, the allocator whose tail collapses
under pressure. That is consistent with the project's central claim, but 17% of
one allocator does not demonstrate it.

The zeros need two caveats. glibc's 0% carries no information, because glibc
routes `mmap` through an internal alias that symbol interposition cannot reach
(verified against `mallinfo2`). tcmalloc's 1% reflects the allocator itself:
gperftools prefers `sbrk` and does not release memory unless asked.

The fix is the eBPF attribution the plan originally specified, which this
kernel cannot provide. A cheaper partial fix is to raise the capture threshold,
so that fewer and slower events are captured and the baseline can be refreshed
around each of them.

## 5.9 Four measurement errors

Each of these errors produced plausible numbers. Three were caught by the
apparatus, not by my reading the output.

The first was that the limit was a multiple of the wrong quantity. Expressed
against the live-set target, µ = 1.05 was about half of what the process needs,
because these allocators hold 1.6 to 1.9 times the live set before anything is
constrained. The cell was killed before producing data, and the tightest end of
the axis was missing. Limits are now multiples of each allocator's own
calibrated footprint.

The second was that swap decided which experiment was running. The live set is
touched anonymous memory, and with swap at zero the kernel cannot reclaim it at
all, so a hard limit becomes a cliff. Under `memory.high` instead, the same cell
fell from 77 million operations to 5,662, with a p99 of 430 ms, which is the
kernel's throttling penalty and not allocator behaviour.

The third was that the instrument biased the footprint comparison. Its slot
table was sized at a configured ceiling, not at what the workload holds: 91.6 MB
of the 104.8 MB the instrument allocated, when only about 38,000 objects are
ever live. I expected this to inflate all four allocators equally and planned
to report it as a uniform caveat, but it does not. A large `calloc` of a fresh
mapping is zeroed lazily, so under an allocator that maps lazily the untouched
remainder never becomes resident, while an allocator that commits eagerly pays
for every page.

Calibrated peak resident set, before and after the correction:

| Allocator | with oversized table | corrected | ratio before | ratio after |
|---|---|---|---|---|
| glibc | 307 MB | 307 MB | 1.60 | 1.60 |
| jemalloc | 355 MB | 349 MB | 1.85 | 1.82 |
| tcmalloc | 409 MB | 317 MB | 2.13 | 1.65 |
| mimalloc | 444 MB | 348 MB | 2.31 | 1.81 |

The uncorrected campaign would have reported mimalloc holding 2.31 times the
live set when it holds 1.81, on the footprint axis itself, in favour of the
allocators that map lazily. Because limits are multiples of measured footprint,
it also diluted the pressure axis: after the correction, H1's ratio at µ = 0.90
went from 1.72 to 12.02. The first campaign is kept in
`results/pilot-v1-bloated-instrument/` for comparison.

The fourth was that a machine suspend silently corrupted runs. The laptop slept
twice during the first campaign. `CLOCK_MONOTONIC` does not advance across a
suspend, so the two runs in progress reported an ordinary 18 seconds of
measurement and were marked usable, although their throughput was a third of
that of their own repetitions and their maximum thirty times worse. A run now
compares its wall-clock duration with the time it can account for, and rejects
itself if more than a minute is unexplained. This check caught one more
suspended run in the second campaign.

## 5.10 The swap-free regime, and a second platform

Everything above was measured with swap configured, which §2.5 identified as
the condition the pressure axis depends on. This section tests that claim on
two machines.

### Why the question arose

The campaign was moved to a research cluster node, `GPUGTX1080-N13` (Debian 12,
Linux 6.1, a 16-core Xeon E5-2620 v4 with 110 GB of memory, itself a KVM guest),
to replicate the pilot on larger and less virtualised hardware. Two things were
found there. The calibration reproduced the laptop's allocator footprints to
within 2%, with every ratio inside the 1.60 to 1.82 band of §5.9, which shows
that the instrument transfers between machines. And the node has no swap
device, so the pressure sweep could not be run on it as designed. In a gate
campaign every cell at µ ≤ 1.0 was killed, every cell at µ ≥ 1.1 survived
except for a single mimalloc repetition at µ = 1.2, and p99.9 across the
surviving cells did not change with µ.

On its own that result describes one machine, because machine and condition are
confounded: the cluster differs from the laptop both in hardware and in having
no swap, and the noise-floor comparison in §5.1 shows the hardware difference to
be smaller than expected. The arm was therefore re-run on the laptop with
`swap_factor: 0` and everything else identical: the same seed, workload block
and three repetitions, and the pilot's own calibration file, so that each µ
resolves to the same limit in bytes as it did with swap. The configuration is
`orchestrator/configs/swapfree-pressure.json`, and the records are in
`results/swapfree-pressure/`.

### Survival

Of sixty runs, 37 completed and 23 were killed, in 12.4 minutes.

| µ | glibc | jemalloc | tcmalloc | mimalloc |
|---|---|---|---|---|
| 0.90 | 0/3 | 0/3 | 0/3 | 0/3 |
| 1.00 | 0/3 | 2/3 | 1/3 | 0/3 |
| 1.10 | 3/3 | 3/3 | 3/3 | 1/3 |
| 1.20 | 3/3 | 3/3 | 3/3 | 3/3 |
| 1.40 | 3/3 | 3/3 | 3/3 | 3/3 |

Every one of these cells completed with swap. Twelve of the runs make up the
µ = 0.90 and µ = 1.00 rows of §5.4, which supplied the evidence for H1 and H2;
without swap, nine of those twelve produce no latency distribution, because the
process is dead.

Before this arm was run, I predicted that the laptop would also lose every cell
at µ ≤ 1.0 and that its surviving cells would be flat in µ. The second part is
confirmed below. The first part is confirmed at µ = 0.90 and falsified at
µ = 1.00, where three runs of twelve survived. The boundary is not a step at a
fixed µ but a stochastic threshold, and at µ = 1.00, a limit set exactly at the
allocator's measured peak, survival is close to a coin flip. A single
repetition per cell could not have shown this.

It also answers a question the cluster left open. There, mimalloc survived
µ = 1.1, died at µ = 1.2 and survived µ = 1.4, with one repetition each, which
could have been fragility or noise. Here, with three repetitions, mimalloc dies
in two of three runs at µ = 1.1 and survives all three at µ = 1.2 and µ = 1.4.
Its survival threshold is higher than the other three allocators', since it is
the only one that needs µ ≥ 1.2 to run reliably, and the cluster's non-monotonic
ordering was noise.

### Latency in the cells that survived

p99.9 of `malloc`, pooled per cell. The mimalloc value at µ = 1.10 rests on the
single repetition that survived and is marked accordingly.

| Allocator | µ = 1.10 | µ = 1.20 | µ = 1.40 |
|---|---|---|---|
| glibc | 4.08 µs | 4.02 µs | 3.31 µs |
| jemalloc | 2.42 µs | 2.45 µs | 2.42 µs |
| tcmalloc | 3.10 µs | 3.38 µs | 3.34 µs |
| mimalloc | 1.04 µs *(n = 1)* | 1.11 µs | 1.09 µs |

The run-to-run range over this arm is 6.8% of the median, 64% at worst.
Against that, nothing in the table changes with µ. Lowering the limit has no
effect until it kills the process, which is the shape the cluster reported,
now reproduced on different hardware under the same condition.

The spread between allocators shows the same thing:

| µ | spread at p99.9 | spread at the mean | tail ÷ mean |
|---|---|---|---|
| 1.40 | 3.07× | 2.19× | 1.40 |
| 1.20 | 3.63× | 2.36× | 1.54 |
| 1.10 | 3.91× | 2.56× | 1.53 |
| 1.00 | 1.30× | 1.33× | 0.98 |

With swap, §5.4 gave 1.01 unconstrained, 1.41 at µ = 1.20, 1.10 at µ = 1.00 and
12.02 at µ = 0.90. Without swap the ratio stays between 0.98 and 1.54, the
range the with-swap sweep covers at limits where reclaim is light, and never
comes near 12.02. The divergence H1 measures does not appear at any limit this
workload survives.

### What this shows, and what it does not

The 2×2 comparison the cluster raised now has three of its four cells:

| | with swap | swap-free |
|---|---|---|
| laptop, WSL2 | §5.3 to §5.9 | this section |
| cluster, KVM | impossible, no swap device | gate campaign, above |

Comparing the laptop with and without swap, on fixed hardware and with
byte-identical limits, isolates the mechanism: the H1 divergence and the
mimalloc collapse at µ = 0.90 are produced by reclaim, not by the memory limit
itself. When the kernel has somewhere to put anonymous pages it reclaims them,
the workload pays for that in its tail, and the allocators differ greatly in how
much they pay. When it has nowhere to put them, there is no gradient to measure,
and the only possible outcome is that the process is killed. A memory limit
alone does not make allocation slow; a memory limit that forces reclaim does.

§5.11 qualifies this. On bare metal the kernel reclaims more at the same limits,
and the divergence at p99.9 does not appear. Swap is necessary for the WSL2
result, but not sufficient.

The comparison has two limitations.

- The two arms were measured three weeks apart on the same machine. At
  µ = 1.20 the swap-free p99.9 is 1.4 to 1.7 times the with-swap value for all
  four allocators. A uniform shift across all allocators fits a noisier host
  better than an effect of the condition, although this arm's idle floor
  supports that reading only weakly: its median run's worst pair is 78 µs,
  against 68 µs in §5.1. Absolute levels should therefore not be compared
  across the two conditions. The shape in µ and the survival pattern can be,
  since each is measured within a single arm.
- The cluster's records are not in this repository. Its numbers are quoted
  from the deployment report written on that machine, not recomputed here. The
  fourth cell of the 2×2 cannot be obtained, since a machine with no swap
  device cannot be run with swap.

## 5.11 The same campaign without the hypervisor

Everything above was measured inside WSL2, and §5.1 attributed the instrument's
noise floor to the hypervisor. This section re-runs the whole pilot on bare
metal, with Debian 13 booted natively on a laptop with the same CPU model, to
separate what belongs to the allocators from what belonged to the platform. The
configuration is `pilot.json`, unchanged: the same seed, workload, cells and
three repetitions. The records are in `results/native-debian/`, and the tables
in this section are generated from them by `scripts/compare_platforms.py` and
`scripts/make_tables.py`.

### What changed and what did not

| Property | WSL2 (§5.1) | bare metal |
|---|---|---|
| Kernel | 5.15.167.4-microsoft-standard-WSL2 | 6.12.121+deb13-amd64 |
| Virtualised | yes | no |
| CPU | AMD Ryzen 7 8845HS, 16 threads | AMD Ryzen 7 8845HS, 16 threads |
| Transparent hugepages | `[always]` | `[always]` |
| Frequency governor | not exposed | `performance` (amd-pstate-epp), on mains power |
| cgroup | v2, through systemd-run | v2, written directly in the delegated subtree |
| Swap | as WSL2 provides it, not recorded | 60 GB NVMe partition, swappiness 60, no zswap |
| Reclaim split direct / kswapd | no (added to `memory.stat` in 5.19) | yes |
| Pressure stall information | not built | system-wide and per cgroup |
| BTF for eBPF | no | yes; no tracer installed, unprivileged BPF disabled |
| Allocators | glibc 2.39, jemalloc 5.3.0, tcmalloc 4.5.16, mimalloc 2.1.2 | glibc 2.41, jemalloc 5.3.0, tcmalloc 4.5.18, mimalloc 3.0.1 and 2.1.2 |

All 168 runs completed, none was killed, and the campaign took 50.8 minutes. No
run shows the wall-clock gap described by the fourth error in §5.9.

### A version confound, and how it was removed

Debian ships mimalloc 3.0.1, a major version later than the 2.1.2 the pilot
used, and for this study it behaves as a different allocator. Its calibrated
footprint is 411 MB, 2.14 times the live set, against 348 MB for 2.1.2. It has
the worst p99.9 of the four at every point on the pressure axis. With
cross-thread frees and no limit, its resident set grows to 15.5 to 15.8 GB with
four threads and 8.8 to 10.9 GB with eight, where 2.1.2 holds 0.4 to 0.5 GB on
the same workload. A platform comparison using it would really be a comparison
of allocator versions.

mimalloc 2.1.2 was therefore built from its upstream tag (`v2.1.2`, commit
`43ce4bd`, default build options) and its 13 cells were re-run, 39 runs in 11.9
minutes. The build was selected through `ATL_MIMALLOC_LIB`, and its version was
read back from the running process into every record. The configuration is
`pilot-mimalloc.json`, which is `pilot.json` restricted to one allocator. Seeds
depend only on the campaign seed and the repetition, so every run reproduces the
workload of its counterpart exactly. The records are in
`results/native-debian-mimalloc-2.1.2/`. In what follows, "bare metal" means the
Debian campaign with mimalloc's cells taken from this re-run.

Its calibration matched the pilot's, at 362 MB and 1.88 times the live set
against 348 MB and 1.81 on WSL2. jemalloc is the same build on both platforms.
glibc and tcmalloc differ by a minor version each, so any conclusion below that
depends on the positions of those two allocators is not version-matched.

### The noise floor was the hypervisor

| Platform | p50 | p99 | p99.9 | worst pair, median run | worst pair, any run | runs with a stall over 100 µs |
|---|---|---|---|---|---|---|
| WSL2 | 28 ns | 39 ns | 41 ns | 68.5 µs | 726 µs | 45 of 165 |
| bare metal | 20 ns | 21 ns | 21 ns | 4.3 µs | 54.4 µs | 0 of 168 |

With the same CPU model and the same instrument but no hypervisor, the median
run's worst idle pair falls sixteen-fold and no pair exceeds 100 µs. This
confirms §5.1's attribution of the floor to the hypervisor, and it changes §5.8
directly: on bare metal 53 of 119,236 captured events fall at or below their
run's floor, where 14% to 40% did on WSL2. The floor is no longer what limits
the claims.

### Reclaim is heavier, and nothing collapses

The table compares the like-for-like cell at µ = 0.90, using the cgroup's own
counters, as medians over three repetitions. "PSI full" is the share of the run
during which every task in the cgroup was stalled on memory.

| Platform | Allocator | pages scanned | reclaimed | swapped out | major faults | limit hits | PSI full |
|---|---|---|---|---|---|---|---|
| WSL2 | glibc | 2,571,266 | 216,007 | 195,898 | 59,320 | 4,479 | — |
| WSL2 | jemalloc | 3,949,593 | 189,481 | 184,215 | 57,861 | 3,799 | — |
| WSL2 | tcmalloc | 4,423,646 | 268,134 | 252,039 | 89,751 | 5,582 | — |
| WSL2 | mimalloc | 7,168,189 | 495,834 | 427,531 | 282,207 | 11,591 | — |
| bare metal | glibc | 2,341,632 | 572,452 | 608,244 | 126,469 | 9,583 | 13.5% |
| bare metal | jemalloc | 3,206,009 | 644,096 | 666,226 | 150,797 | 11,702 | 13.3% |
| bare metal | tcmalloc | 3,286,449 | 578,184 | 730,314 | 193,437 | 10,570 | 22.3% |
| bare metal | mimalloc | 3,668,866 | 633,025 | 633,936 | 155,776 | 11,557 | 15.2% |

On WSL2 mimalloc stands out on every counter, with twice the reclaim of the
others and three to five times their major faults. On bare metal every
allocator reclaims and swaps more than on WSL2 (2.2 to 3.6 times more for
glibc, jemalloc and tcmalloc), mimalloc no more than the others, and every page
was scanned by direct reclaim, in the allocating thread. The cost is now
measured directly: the cgroup spends 13% to 22% of each run fully stalled, and
throughput falls between µ = 1.20 and µ = 0.90 by 28% for glibc, 29% for
jemalloc, 49% for tcmalloc and 40% for mimalloc. No allocator collapses,
however. mimalloc runs the cell at 17.9M operations per second with a p99.9 of
681 ns, where on WSL2 it ran at 0.15M with a p99.9 of 175 µs.

| mimalloc 2.1.2 | WSL2: p99.9 | WSL2: ops/s | bare metal: p99.9 | bare metal: ops/s |
|---|---|---|---|---|
| unconstrained | 808 ns | 16.3M | 470 ns | 29.7M |
| µ = 1.20 | 719 ns | 15.8M | 420 ns | 29.9M |
| µ = 1.00 | 880 ns | 15.4M | 420 ns | 29.7M |
| µ = 0.90 | 175.23 µs | 0.15M | 681 ns | 17.9M |
| µ = 0.90, interleaved | OOM-killed, 3 of 3 | — | 701 ns | 17.6M |

The fragmented cell of §5.6, which killed mimalloc in every attempt on WSL2,
completes in every attempt on bare metal at nearly full speed. The survival
threshold reported in §5.6 depends on the platform as well as on the allocator.
mimalloc 3.0.1 also survives this cell, but at 0.66M operations per second and
a p99.9 of 84 µs: the newer version shows on bare metal the collapse that 2.1.2
showed only on WSL2.

There is one caveat about the limit. Because mimalloc 2.1.2's calibration came
out 4% higher on bare metal, its limit at µ = 0.90 is 326 MB, against 313 MB on
WSL2; the other three allocators' limits match to within 2%. The counters
suggest it was squeezed at least as hard, with 11,557 limit hits against 11,591
and more pages reclaimed, but the decisive test is a re-run at the pilot's
limits in bytes, as §5.10 did for swap, and that has not yet been done.

### What reproduced and what did not

H1, as stated in §4.8, does not reproduce. At p99.9 the tail-to-mean ratio on
bare metal is 0.87 unconstrained, 0.96 at µ = 1.20, 1.01 at µ = 1.00 and 1.02 at
µ = 0.90, so the tail never separates the allocators more than the mean does.
The 63.6× spread of §5.4 came from mimalloc's collapse, and the collapse came
from the platform.

There is also one observation outside the criterion, which I was not looking
for. One decade further out, at p99.99, a divergence of similar size appears at
µ = 0.90: a spread of 29.7× against 1.6× at the mean, a ratio of 18.3, compared
with 1.07 to 1.42 at every other point. It comes from a different allocator,
tcmalloc, at 59 to 67 µs in each of its three runs, against 2.1 to 3.0 µs for
glibc and jemalloc. On WSL2 the same column reads 1.67 at µ = 0.90, because
there the other three allocators' p99.99 was already 33 to 37 µs. Since it was
found after the criterion was fixed, it is a hypothesis for the full campaign,
not a result of this one.

H2 reproduces only weakly. Kendall's tau-b is 1.000 in every cell at µ ≥ 1.00
and 0.333 in all three cells at µ = 0.90, where glibc falls from second to last.
The criterion, that some pair exchanges places, is met, but nothing like the
inversion of §5.5 occurs. mimalloc, which has the best clean-heap tail, keeps the
best tail at every limit. glibc and tcmalloc are the allocators whose versions
differ, so the one reordering observed is also the one least safely attributed
to the platform.

H3 is still not supported, and at µ = 0.90 it cannot be tested. On bare metal
the slow events at the tightest limit are so numerous that 47 of 48 runs at
µ = 0.90 overflowed the capture buffer of 20,000 events per thread, and an
overflowed run is excluded from the attribution shares. In the remaining runs
the unexplained share is 97% for glibc, 90% for jemalloc and 83% for tcmalloc,
and 37% for mimalloc, whose above-floor events are 62% page return. This is the
first time any allocator's tail is mostly explained. Pressure stall
information is now available per cgroup and recorded in every run. The kernel
supports eBPF, but using it needs root, and it has not been used yet.

H4 reproduces, more strongly, with an identical build. jemalloc 5.3.0 is the
same library on both platforms, which makes this the cleanest comparison in the
section. Its spread across its own decay settings at µ = 0.90 on an interleaved
heap is 10.44× at p99.9 (11.40 µs for the eager setting against 1.09 to 1.11 µs
for the other three), against 1.65× to 2.15× between the four allocators at
their defaults at every point on the axis. Configuration outweighs design on
both platforms, and by more on the quieter one.

### What this shows, and what it does not

This section shows four things: that the instrument's noise floor on WSL2 was
the hypervisor; that the footprint calibration transfers to a third platform;
that H4 holds with the same jemalloc build on two platforms; and that the
mimalloc collapse at µ = 0.90, and with it the H1 result and most of the H2
inversion, does not reproduce on bare metal with the same mimalloc version at
the same µ. Together with §5.10, this means the WSL2 result needs both reclaim
and something about the way WSL2 performs it. Removing swap removes the effect,
and bare metal, which reclaims more, does not produce it.

It does not show what that something is. The obvious candidate is the cost of
each swap-in through WSL2's virtual disk, since mimalloc took 282,207 major
faults there at a hundredth of its normal throughput, but nothing here measures
the cost per fault. Nor does this section match the glibc and tcmalloc versions,
test mimalloc at a byte-identical limit, or go beyond one machine of each kind.

## 5.12 Summary

| Hypothesis | WSL2 (§5.3 to §5.10) | bare metal (§5.11) |
|---|---|---|
| H1: the tail diverges where the mean does not | supported, with swap: 63.6× at p99.9 against 5.3× at the mean, µ = 0.90; absent without swap | not supported at p99.9 (ratio ≤ 1.02); an exploratory p99.99 divergence, ratio 18.3 at µ = 0.90 |
| H2: the clean-heap ranking does not transfer | supported: all 7 constrained cells reorder; tau = −0.333 at µ = 0.90 | weakly: 3 of 7 cells reorder, tau = 0.333, only glibc moves |
| H3: tail events can be attributed to mechanisms | not supported: 77–98% unexplained; 98.6% of evidence windowed | not supported; untestable at µ = 0.90 (47 of 48 runs overflowed); mimalloc 62% page return elsewhere |
| H4: configuration matters as much as design | supported: 8.45× within jemalloc against 2.2–3.5× between allocators | supported: 10.44× against 1.65–2.15×, same jemalloc build |
| H5: fragmentation and the limit interact | unresolved: expressed as a survival threshold | unresolved: the WSL2 survival threshold does not reproduce |

H4 is the only result that holds on every platform. An allocator's page-return
setting moves its tail further than the choice of allocator does, on WSL2 and
on bare metal, with the same jemalloc build. How an allocator is configured
therefore has more effect than which allocator is chosen.

The largest effects do not hold. On WSL2, a published clean-heap comparison
would have selected the worst allocator at µ = 0.90, and in one cell an
allocator that could not run at all. On bare metal, at the same limits and with
the same mimalloc, the clean-heap ordering mostly holds and the best allocator
stays best. The divergence of §5.4 is real: it appeared in all three
repetitions, with p99.9 between 25 µs and 272 µs, and on fixed hardware it
needs swap. It is, however, a property of reclaim on that platform. The two
platforms differ in a way that bears directly on deployment, since containers
on bare metal and containers under a hypervisor are not in the same regime.

The pilot does not identify the mechanism at the level H3 asked for. On bare
metal the noise floor no longer hides anything, and mimalloc's tail is for the
first time mostly attributed, to page return, but at the one limit where this
counts the capture buffer overflows. The full campaign has to start by raising
the buffer's capacity, tracing with eBPF, and re-running mimalloc at the
pilot's limits in bytes.
