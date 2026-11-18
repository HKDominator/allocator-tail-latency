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

## 5.2 The unconstrained baseline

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

## 5.3 The pressure sweep (H1)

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

## 5.4 Does the clean-heap ranking survive? (H2)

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

## 5.5 Fragmentation, and a cell that did not survive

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

## 5.6 Design against configuration (H4)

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

## 5.7 What the slow allocations were doing (H3)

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

## 5.8 Four measurement errors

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

## 5.9 Summary

| Hypothesis | Verdict | Evidence |
|---|---|---|
| H1 — the tail diverges where the mean does not | **supported** | tail spread 63.6× against mean spread 5.3× at µ = 0.90 |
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

What this pilot does not establish is the mechanism. H3 failed for an
instrumental reason that is understood and quantified, and until it is fixed the
account of *why* mimalloc collapses at µ = 0.90 rests on 17% of its outliers
rather than on most of them. That is the first thing the full campaign has to
address.
