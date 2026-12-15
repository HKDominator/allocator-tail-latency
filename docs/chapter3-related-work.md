# 3. Related work

This chapter describes the approaches I compare against, sets out where my
work overlaps with them and where it differs, and states in advance the
metrics on which I expect to match the literature and those on which I expect
to produce something new. I wrote the last part before I had the full
results, so that I could not afterwards pick whichever comparison happened to
favour my numbers.

I have grouped the work into four strands. I depend on each of them, and each
stops short of the question I am asking.

## 3.1 Allocator design and how allocators are evaluated

The allocators I measure descend from a common architecture. Hoard [2]
established the per-thread-heap design, which avoids the central-lock
bottleneck while bounding the memory blowup that naive per-thread caching
causes. jemalloc [5] added arenas and an explicit decay policy for returning
pages. tcmalloc, in its hugepage-aware form [9], reorganised the page-level
backend around hugepages to improve what its authors call fleet efficiency.
mimalloc [12] reworked the free lists, sharding them so that the common path
touches one cache line. snmalloc [14] is not in my comparison, because it is
not packaged on my platform, but its explicit design goal is the cross-thread
free path, which is one of the slow paths I expect to encounter.

These papers evaluate their allocators in the same way. Each reports
throughput and memory footprint, usually on a set of benchmark programs run on
an otherwise idle machine with a heap that starts empty. Where latency appears
at all, it is an aggregate: mean time per operation, or the inverse of
operations per second. I could not find a per-allocation latency distribution
in any of them.

Throughput and footprint are the right primary metrics for the claims those
papers make. It does follow, though, that if the tail behaves differently from
the mean, nothing in this literature is measured in a way that would show it.

## 3.2 Fragmentation

Wilson et al. [25] is the reference account of the problem, and I take the
internal/external distinction and most of my terminology from it. Robson [21]
gives the worst-case bounds. They are far worse than anything observed in
practice, and are useful mainly as a reminder that good average behaviour is
not a guarantee.

The empirical claim most relevant to me is Johnstone and Wilson's [10]: that
for well-implemented allocators fragmentation is essentially a solved problem.
The paper is careful and its result has held up, but it measures programs that
run to completion, and a process that terminates never reaches the state a
server is in after a week.

Two more recent studies point in that direction. Mesh [20] shows that real
applications lose substantial resident memory to fragmentation, and introduces
compaction for C and C++ to recover it. Closer to my method, van Kempen and
Berger [23] revisit the 2002 custom-allocation study [3] and show that
benchmarking on a fresh heap puts general-purpose allocators in artificially
favourable conditions. They give a profile-then-precondition procedure for
producing a realistically aged heap, which I adapted for my preconditioner.

[23] evaluates throughput and memory consumption on the preconditioned heap.
It does not measure the latency distribution on a fragmented heap, and that
gap is most of my research question.

## 3.3 Tail latency

Dean and Barroso [4] made tail latency a primary concern. Their argument is
that in a fan-out system the slowest component determines the latency the user
sees, so the mean says little; it is why I report distributions. Barroso et
al. [1] extend the argument to microsecond-scale events, the timescale of an
allocation.

In aim, the closest existing work to mine is Li et al. [13], which attributes
tail latency to specific hardware, operating-system and application sources.
I want to do the same for allocation: to say what produced a slow sample, in
addition to observing it. The difference is the level. [13] works at the
request level, where one request is milliseconds of work spanning many
subsystems. As far as I can tell from my bibliography, nobody has carried that
mapping down to the individual allocation call, where the candidate mechanisms
are different and much more specific.

## 3.4 Allocation under memory pressure

Pi et al. [19] is the most direct precedent for my central claim. It shows
that the allocation path itself can dominate query latency under memory
pressure, and traces this to on-demand mapping and reactive reclaim. That is
the phenomenon I want to characterise.

The comparison in [19], however, exists to justify a new allocator, Hermes,
and is not a systematic characterisation of current allocators. It does not
include mimalloc, does not control fragmentation, and does not sweep the
degree of memory pressure.

Work from datacentre operators covers the kernel side. TMO [24] describes
memory offloading driven by pressure signals, and is where PSI comes from as an
observable. Software-defined far memory [11] covers reclaim-driven tiering. On
the allocator side, adaptive hugepage subrelease [17] studies the page-return
policy whose interaction with reclaim I suspect is responsible for much of the
tail, but it evaluates that policy for fragmentation and fleet efficiency, that
is, for footprint. The latency cost of a release at the moment it happens,
under a limit, has not been characterised across allocators.

## 3.5 Benchmarking methodology

Mytkowicz et al. [18] is the paper I returned to most while building the
harness. It showed that link order and environment size can change measured
performance by more than the optimisation under study. Because of it, the
harness randomises run order, records an environment fingerprint with every
run, and pins what it can. I used its warnings as a checklist.

## 3.6 A comparison in one table

The columns are the properties that decide whether a study could have answered
my question. "Controlled" means the variable was deliberately set and swept,
not just present.

| Work | What was varied | Primary metric | Memory pressure | Fragmentation | Latency distribution | Tail attribution |
|---|---|---|---|---|---|---|
| Hoard [2] | allocator, thread count | throughput, footprint | no | incidental | no | no |
| jemalloc [5] | allocator | throughput, fragmentation | no | measured, not controlled | no | no |
| tcmalloc / hugepage-aware [9] | backend policy | fleet efficiency, footprint | no | measured | no | no |
| mimalloc [12] | allocator | throughput, footprint | no | measured | no | no |
| snmalloc [14] | allocator, message pattern | throughput | no | no | no | no |
| Johnstone & Wilson [10] | allocator policy | fragmentation | no | outcome, not input | no | no |
| Mesh [20] | compaction on/off | resident footprint | no | outcome | no | no |
| Reconsidering Reconsidering [23] | heap age, allocator | throughput, footprint | no | controlled | no | no |
| Tales of the Tail [13] | system-level sources | request p99 | partially | no | yes, at request level | yes, at request level |
| Memory at Your Service [19] | pressure, allocator | query latency | yes | no | partly | partly, to two causes |
| Adaptive subrelease [17] | release policy | footprint, hugepage coverage | implicitly | controlled | no | no |
| TMO [24] | offloading policy | memory saved, PSI | yes | no | no | no |
| This work | allocator × limit × fragmentation × threads | per-allocation latency distribution | controlled | controlled | yes, at the allocation call | yes, per mechanism |

Reading down the columns, memory pressure has been controlled before and
fragmentation has been controlled before, but not together and not with the
latency distribution as the outcome. The two closest rows each have a specific
gap. [23] controls the heap state but measures throughput. [19] controls the
pressure and measures latency, but to motivate a new design, and without
fragmentation as a variable.

## 3.7 What is the same and what is different

Much of my approach is conventional. The workload generator is a multithreaded
program allocating from a declared size distribution, like the synthetic
benchmarks used throughout this literature. The preconditioning procedure is
adapted from [23]. The allocators are the ones in mainstream use. The four
candidate mechanisms I attribute slow samples to are all described in existing
work, and I am not proposing a new theory of why allocation is sometimes slow.

Four things differ.

The roles of the variables are swapped. Existing work treats the memory
footprint as an outcome and reports latency, if at all, as an aggregate. I
make the memory footprint a controlled input, the limit I impose, and the full
latency distribution the outcome.

Fragmentation and pressure are crossed. Both have been studied, separately.
One of my hypotheses is that they interact: that fragmentation is nearly free
with memory to spare and expensive near the limit. An interaction cannot be
estimated from two separate sweeps, so they are swept as a factorial design.

Slow samples are attributed to mechanisms. I expect this part of the method to
outlast the specific allocator versions I measure. [13] does this at the
request level; I do it at the allocation call, where the candidate mechanisms
are concrete enough to instrument one by one.

Design is separated from configuration. One allocator is measured at its
shipped default and again with its page-return policy swept. I have not found
this reported elsewhere, and it is the first question an operator would ask:
how much of the gap could be closed by changing a setting instead of a
library?

## 3.8 Where I expect to agree, and where I expect to add something

This section was written before the results, so that they can be checked
against it.

On the unconstrained clean-heap baseline, I expect to reproduce the broad
throughput ordering these papers report: the modern allocators ahead of glibc,
with the gap depending on thread count and on the fraction of cross-thread
frees. I expect peak resident set to be within a reasonable factor of
published figures for comparable workloads. These are checks on the harness,
not contributions. If I cannot reproduce them, the instrument is wrong and
nothing downstream is worth reading.

I also expect to agree with [10] in the regime it studied: with memory to
spare, fragmentation should cost little. Any disagreement will be about a
regime that paper did not examine.

I expect to produce four things the literature does not have:

- the per-allocation latency distribution out to p99.9 as a function of the
  memory limit, for four allocators under identical conditions;
- the fragmentation-by-limit interaction term, which needs the crossed design
  and so cannot be extracted from any existing study;
- a per-mechanism breakdown of slow samples, with an explicit ambiguous class
  for events that match more than one mechanism and an unexplained class for
  events that match none. A large unexplained share would mean the model is
  incomplete, so those two classes are reported with the same weight as the
  attributed share;
- the spread within one allocator across its page-return settings, set against
  the spread between allocators at their defaults.

I expect to be weaker than the literature in two respects. My platform is a
virtualised kernel on a laptop, not the warehouse-scale fleets of [9], [17],
[11] and [24]. Those papers have real production workloads at a scale I cannot
approach, and their footprint results are more trustworthy than mine for that
reason. What I offer is a measurement regime and a method, demonstrated at
pilot scale.

I also cannot match the attribution precision of a tracing-based study. The
original plan was eBPF, but the kernel available to me has no usable BTF, so I
attribute using syscall interposition and per-thread counters. That is exact
for allocator page returns and scoped to a window for page faults, and the
following chapters state which of the two every number rests on.

## 3.9 What the comparison cannot settle

None of the works in the table published raw latency distributions, and most
did not measure latency at all, so I cannot compare my tail numbers with
theirs directly. The comparison is of methods and of what was controlled.
Where I say the literature would have missed something, I mean that its
measurement design could not have detected it; nobody has measured it and
found a different answer.

For the same reason I publish the raw histograms as well as the percentile
tables, so that anyone who wants to compare at a percentile I did not report
can do so without re-running anything.
