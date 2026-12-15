# 6. Results and conclusions

## 6.1 What the results say, question by question

**RQ1 — does the tail separate allocators that the mean cannot?** Under WSL2
with swap, yes, and the margin is not subtle. At µ = 0.90 the spread between the
best and worst allocator is 63.6× at p99.9 against 5.3× at the mean, a ratio of
12.0, where the unconstrained baseline sits at 1.01. An operator comparing these
allocators on mean allocation cost sees a factor of five; one allocation in a
thousand is sixty-three times worse on the slowest than on the fastest. Two
qualifications matter, and together they move the answer. §5.10 shows the ratio
stays between 0.98 and 1.54 in every swap-free cell that survives, so the
divergence needs reclaim. §5.11 shows that on bare metal, with the same
mimalloc version and heavier reclaim, the ratio at p99.9 never exceeds 1.02, so
reclaim is not enough: the divergence belonged to reclaim *under WSL2*. On bare
metal a divergence of similar size appears one decade further out, at p99.99,
in a different allocator; it was found after the criterion was fixed and is a
hypothesis rather than an answer.

**RQ2 — does the clean-heap ranking survive?** Under WSL2, no. Every
constrained cell measured reorders relative to the unconstrained clean-heap
ordering, with Kendall's tau-b reaching −0.333 at µ = 0.90, where the best
allocator on a clean heap becomes the worst. On bare metal, mostly: tau-b is
1.000 at every µ ≥ 1.00 and 0.333 at µ = 0.90, where only glibc moves, and the
best allocator stays best. The criterion is met on both platforms, but the
inversion -- the part with the practical consequence -- is a property of the
first. The benchmark literature still cannot see either, because the regime in
which the reordering happens is not the regime it measures.

**RQ3 — can tail events be attributed to a mechanism?** No, not with this
instrumentation. Between 77% and 98% of above-floor samples remain
unexplained, and 98.6% of the evidence that exists was measured over a window
rather than over a single call and is therefore discarded by the attribution
rule. The cluster deployment reproduced the failure at 89.2% unexplained over
61,034 events, which establishes that it is not an artefact of one kernel. The
cause is understood: `bpftrace` and `perf` were unavailable on both platforms,
so the design fell back to syscall interposition, which is exact for allocator
page returns and merely windowed for page faults. On bare metal the picture
improves without changing the verdict. With the hypervisor's stalls gone,
mimalloc's above-floor events are 62% page return and only 37% unexplained;
the other three remain 83% to 97% unexplained; and at µ = 0.90, the limit that
matters, 47 of 48 runs overflowed their capture buffer and contribute nothing.
Pressure stall information is now recorded per cgroup, and the kernel supports
eBPF given root.

**RQ4 — design or configuration?** Configuration, by a wide margin, and on
both platforms. The spread within jemalloc across its own page-return settings
is 8.45× under WSL2, against 2.2–3.5× between the four allocators at their
defaults; on bare metal, with the identical jemalloc build, it is 10.44× against
1.65–2.15×. This is the one result that survived every change of platform. The practical reading is that an
operator's first question should be how the allocator they already have is
tuned, not which one to switch to.

**RQ5 — do fragmentation and the limit interact?** Unresolved as a latency
term. The interaction appeared instead as a survival threshold: the fragmented
cell at µ = 0.90 killed mimalloc in three repetitions of three, which is an
interaction in the sense that neither factor alone produced it, but it cannot be
expressed as the coefficient §4.8 defines. A campaign that answers RQ5 needs
cells that survive on both sides of the interaction, which means more µ points
between 0.90 and 1.20 and a live set small enough that fragmentation does not
by itself exhaust the limit. The one survival threshold the pilot found does
not travel either: the cell that killed mimalloc in every attempt under WSL2
completes in every attempt on bare metal, at nearly full speed.

## 6.2 How the results compare with existing approaches

The comparison is of methods rather than of measured values, for the reason
§3.9 gives: none of the works compared published raw latency distributions, and
most did not measure allocation latency at all.

Against the clean-heap benchmark tradition [2], [5], [9], [12], [14], the
unconstrained baseline here reproduces the broad throughput ordering those
papers report, which is the check that the instrument works rather than a
contribution. The departure is that the ordering does not survive a memory
limit, which that tradition's measurement design cannot detect.

Against Johnstone and Wilson [10], the results agree in the regime they
studied — with memory to spare, fragmentation costs little — and disagree
outside it, in a regime they did not examine. Against van Kempen and
Berger [23], whose preconditioning procedure this work adapts, the agreement is
methodological: benchmarking on a blank heap flatters general-purpose
allocators. The addition is that the heap state and the memory limit were
crossed rather than swept separately.

Against Pi et al. [19], the closest result in the literature, the agreement is
on the central claim — under memory pressure the allocation path itself can
dominate latency — and the addition is the per-allocation distribution as a
function of the limit, for several allocators at once, rather than for one
allocator as motivation for a new design.

Against the warehouse-scale work [9], [11], [17], [24], this study is weaker in
exactly the way §3.8 said it would be. Those papers have production workloads at
a scale unavailable here, and their footprint results are more trustworthy for
that reason. What this work adds is a regime and a method demonstrated at pilot
scale, not a fleet-scale result.

## 6.3 Conclusions, and what they rest on

1. **A memory limit does not make allocation slow; a memory limit that forces
   reclaim does -- by how much depends on the platform doing the reclaim.**
   The first half rests on the same machine, the same limits in bytes, one
   variable changed (§5.10). The second rests on the bare-metal re-run (§5.11):
   heavier reclaim, a 13% to 22% memory stall, throughput down by 28% to 49%,
   and no collapse.
2. **Clean-heap allocator comparisons need not transfer to constrained
   deployments.** Under WSL2 every constrained cell reorders and a published
   benchmark would have selected the worst allocator; on bare metal the
   ordering mostly holds. A comparison has to be made on the platform it is
   meant for.
3. **Configuration dominates design**, so the operator question "which
   allocator?" is less consequential than "configured how?".
4. **Mechanism attribution needs kernel tracing, and nothing less will do.**
   The negative result on RQ3 is reported as a result because the alternative —
   quietly reporting the 2% that was attributable — is the error this paper is
   about.
5. **Survival thresholds are stochastic, and single-repetition campaigns read
   them wrongly.** At a limit set exactly at an allocator's measured peak,
   survival was close to a coin flip, and the cluster's apparently non-monotone
   mimalloc result dissolved into noise once three repetitions were run.
6. **An allocator's version is part of the experiment.** The distribution that
   ran the bare-metal campaign shipped a major version of mimalloc the pilot
   did not use; left unpinned, it would have turned a platform comparison into
   a version comparison, and that version grows to 15 GB on a workload the
   older one runs in half a gigabyte.

**Validity.** The arguments for taking these conclusions seriously are: every
number comes from a committed run record rather than from a log; the noise floor
is derived per run from that run's own clock calibration, so samples below it
are never attributed; three of the five hypotheses were tested against criteria
written before the data existed, in §4.8 and §3.8; four measurement errors were
found and are reported in §5.9 with the corrected numbers; and the footprint
calibration reproduces to within 2% on different hardware. The arguments
against: one synthetic workload, two virtualised platforms and one bare-metal
one, three repetitions per cell, no node exclusivity on the cluster, glibc and
tcmalloc versions that differ between the laptop's two platforms, and a
pilot-scale design that §4.10 states cannot speak to real application
behaviour.

## 6.4 Future work

The campaign that follows from this one has six items, in priority order.

1. **Kernel tracing for RQ3, on bare metal.** The kernel supports eBPF; what is
   missing is root and a tracer. Together with a capture buffer large enough
   that the runs at µ = 0.90 are not all excluded, this is what can take the
   unexplained share down where it matters.
2. **The WSL2 collapse, isolated.** mimalloc 2.1.2 re-run on bare metal at the
   pilot's limits in bytes, which §5.11 could not yet do, and a measurement of
   the cost per swap-in on each platform, which is the obvious candidate for
   what WSL2 adds.
3. **A finer pressure axis between µ = 0.90 and µ = 1.20 with swap**, which is
   where both the divergence and the survival threshold live, with five or more
   repetitions so that an interval estimate becomes legitimate and RQ5 can be
   tested as the interaction term it is defined to be. On bare metal the
   criterion for RQ1 should also be stated at p99.99 before that campaign
   runs, so that §5.11's exploratory divergence is tested rather than found.
4. **The swap-free regime as a reported condition rather than an obstacle.**
   Container deployments routinely run without swap, so the binary outcome
   measured in §5.10 is the regime many readers are actually in. What it needs is
   a survival study — the threshold per allocator, with enough repetitions to
   place it — rather than a latency sweep that has nothing to sweep.
5. **A non-synthetic comparison.** One real allocation trace, replayed, to
   check that the synthetic size distribution has not produced an effect no real
   program would see. §4.1 states why the generator is the right independent
   variable; it does not state that the generator is realistic, and that gap is
   the largest remaining threat to the external validity of everything above.
6. **Every allocator pinned.** tcmalloc built from a fixed version and selected
   per run as mimalloc now is, and glibc -- which is the C library itself and
   cannot be swapped per run -- fixed by running every platform from the same
   container image, so that no comparison between platforms is also a
   comparison between versions.
