# 6. Results and conclusions

## 6.1 What the results say, question by question

RQ1 asked whether the tail separates allocators that the mean does not. Under
WSL2 with swap it does, by a wide margin. At µ = 0.90 the spread between the
best and worst allocator is 63.6× at p99.9 against 5.3× at the mean, a ratio of
12.0, where the unconstrained baseline is at 1.01. An operator comparing these
allocators by mean allocation cost sees a factor of five, while one allocation
in a thousand is sixty-three times slower on the worst allocator than on the
best. Two qualifications change this answer. §5.10 shows that the ratio stays
between 0.98 and 1.54 in every swap-free cell that survives, so the divergence
needs reclaim. §5.11 shows that on bare metal, with the same mimalloc version
and heavier reclaim, the ratio at p99.9 never exceeds 1.02, so reclaim is not
enough on its own: the divergence came from reclaim under WSL2. On bare metal a
divergence of similar size appears one decade further out, at p99.99, in a
different allocator. It was found after the criterion was fixed, so it is a
hypothesis, not an answer.

RQ2 asked whether the clean-heap ranking survives. Under WSL2 it does not.
Every constrained cell reorders relative to the unconstrained clean-heap
ordering, and Kendall's tau-b reaches −0.333 at µ = 0.90, where the best
allocator on a clean heap becomes the worst. On bare metal it mostly survives:
tau-b is 1.000 at every µ ≥ 1.00 and 0.333 at µ = 0.90, where only glibc moves,
and the best allocator stays best. The criterion is met on both platforms, but
the inversion, which is what would mislead a practitioner, occurs only on the
first. The benchmark literature cannot detect either, because the reordering
happens in a regime it does not measure.

RQ3 asked whether tail events can be attributed to a mechanism. With this
instrumentation they cannot. Between 77% and 98% of above-floor samples remain
unexplained, and 98.6% of the available evidence was measured over a window
wider than a single call, so the attribution rule discards it. The cluster
deployment reproduced the failure, with 89.2% unexplained over 61,034 events,
so it is not an artefact of one kernel. The cause is known: `bpftrace` and
`perf` were unavailable on both platforms, so the design fell back to system
call interposition, which is exact for allocator page returns but only
windowed for page faults. On bare metal the picture improves without changing
the verdict. With the hypervisor's stalls gone, mimalloc's above-floor events
are 62% page return and only 37% unexplained, the other three allocators remain
83% to 97% unexplained, and at µ = 0.90, the most important limit, 47 of 48 runs
overflowed their capture buffer and contribute nothing. Pressure stall
information is now recorded per cgroup, and the kernel supports eBPF given
root.

RQ4 asked whether design or configuration has the larger effect. On both
platforms configuration does, by a wide margin. The spread within jemalloc
across its own page-return settings is 8.45× under WSL2, against 2.2–3.5×
between the four allocators at their defaults; on bare metal, with the same
jemalloc build, it is 10.44× against 1.65–2.15×. This is the only result that
held on every platform. For an operator, it means the first thing to check is
how the current allocator is tuned, before considering a different one.

RQ5 asked whether fragmentation and the limit interact. As a latency term,
this is unresolved. The interaction appeared instead as a survival threshold:
the fragmented cell at µ = 0.90 killed mimalloc in three repetitions of three.
That is an interaction in the sense that neither factor alone produced it, but
it cannot be expressed as the coefficient defined in §4.8. Answering RQ5 needs
cells that survive on both sides of the interaction, which means more µ points
between 0.90 and 1.20 and a live set small enough that fragmentation alone does
not exhaust the limit. The one survival threshold the pilot found also does not
carry over between platforms: the cell that killed mimalloc in every attempt
under WSL2 completes in every attempt on bare metal, at nearly full speed.

## 6.2 How the results compare with existing approaches

For the reason given in §3.9, the comparison is of methods, not of measured
values: none of the works compared published raw latency distributions, and
most did not measure allocation latency at all.

Against the clean-heap benchmark tradition [2], [5], [9], [12], [14], the
unconstrained baseline here reproduces the broad throughput ordering those
papers report. This checks that the instrument works and is not a contribution.
The difference is that, at least under WSL2, the ordering does not survive a
memory limit, which that tradition's measurement design cannot detect.

The results agree with Johnstone and Wilson [10] in the regime they studied,
where fragmentation costs little when memory is plentiful, and differ outside
it, in a regime they did not examine. With van Kempen and Berger [23], whose
preconditioning procedure this work adapts, the agreement is about method:
benchmarking on a blank heap favours general-purpose allocators. This work adds
a design in which the heap state and the memory limit are crossed instead of
swept separately.

Pi et al. [19] is the closest result in the literature. This work agrees with
its central claim, that under memory pressure the allocation path itself can
dominate latency, and adds the per-allocation distribution as a function of the
limit for several allocators at once, where [19] measured one allocator to
motivate a new design.

Compared with the warehouse-scale work [9], [11], [17], [24], this study is
weaker in the way §3.8 predicted. Those papers have production workloads at a
scale unavailable here, and their footprint results are more trustworthy for
that reason. This work contributes a regime and a method, demonstrated at pilot
scale.

## 6.3 Conclusions, and what they rest on

1. A memory limit alone does not make allocation slow; a memory limit that
   forces reclaim does, and by how much depends on the platform doing the
   reclaim. The first part rests on a comparison on the same machine, with the
   same limits in bytes and one variable changed (§5.10). The second rests on
   the bare-metal re-run (§5.11), which showed heavier reclaim, a 13% to 22%
   memory stall and throughput 28% to 49% lower, but no collapse.
2. Clean-heap allocator comparisons need not carry over to constrained
   deployments. Under WSL2 every constrained cell reorders, and a published
   benchmark would have selected the worst allocator; on bare metal the
   ordering mostly holds. A comparison has to be made on the platform it is
   meant for.
3. Configuration has a larger effect than design, so how an allocator is
   configured counts for more than which allocator is chosen.
4. Attributing slow allocations to mechanisms needs kernel tracing. The
   negative result on RQ3 is reported as a result, since reporting only the 2%
   that could be attributed would repeat the kind of selective measurement this
   paper argues against.
5. Survival thresholds are stochastic, and campaigns with one repetition per
   cell misread them. At a limit set exactly at an allocator's measured peak,
   survival was close to a coin flip, and the cluster's apparently
   non-monotonic mimalloc result turned out to be noise once three repetitions
   were run.
6. An allocator's version is part of the experiment. The distribution used for
   the bare-metal campaign shipped a major version of mimalloc that the pilot
   did not use. Left unpinned, it would have turned a platform comparison into a
   version comparison, and that version grows to 15 GB on a workload the older
   one runs in half a gigabyte.

Several things support these conclusions. Every number comes from a committed
run record, not from a log. The noise floor is derived per run from that run's
own clock calibration, so samples below it are never attributed. Three of the
five hypotheses were tested against criteria written before the data existed,
in §4.8 and §3.8. Four measurement errors were found and are reported in §5.9
with the corrected numbers. The footprint calibration reproduces to within 2% on
different hardware. Against them stand one synthetic workload, two virtualised
platforms and one bare-metal platform, three repetitions per cell, no exclusive
use of the cluster node, glibc and tcmalloc versions that differ between the
laptop's two platforms, and a pilot-scale design that, as §4.10 states, cannot
speak to the behaviour of real applications.

## 6.4 Future work

The next campaign has six items, in order of priority.

1. Kernel tracing for RQ3, on bare metal. The kernel supports eBPF; what is
   missing is root access and a tracer. Combined with a capture buffer large
   enough that the runs at µ = 0.90 are not all excluded, this is what can
   reduce the unexplained share at the limit where it is largest.
2. Isolating the WSL2 collapse. mimalloc 2.1.2 should be re-run on bare metal at
   the pilot's limits in bytes, which §5.11 could not yet do, and the cost of a
   swap-in should be measured on each platform, since it is the obvious
   candidate for what WSL2 adds.
3. A finer pressure axis between µ = 0.90 and µ = 1.20 with swap, where both
   the divergence and the survival threshold lie, with five or more repetitions
   so that an interval estimate becomes legitimate and RQ5 can be tested as the
   interaction term it is defined as. The criterion for RQ1 should also be
   stated at p99.99 before that campaign runs, so that the exploratory
   divergence of §5.11 is tested in advance and not found afterwards.
4. The swap-free regime as a reported condition. Container deployments
   routinely run without swap, so the binary outcome measured in §5.10 is the
   regime many readers are in. It needs a survival study, locating the
   threshold for each allocator with enough repetitions, not a latency sweep
   that has nothing to sweep.
5. A non-synthetic comparison: one real allocation trace, replayed, to check
   that the synthetic size distribution has not produced an effect no real
   program would show. §4.1 explains why the generator is the right independent
   variable, but not that it is realistic, and that gap is the largest
   remaining threat to the external validity of these results.
6. Pinning every allocator. tcmalloc should be built from a fixed version and
   selected per run, as mimalloc now is. glibc is the C library itself and
   cannot be swapped per run, so it should be fixed by running every platform
   from the same container image. Then no comparison between platforms is also a
   comparison between versions.
