# 3. Related work

This chapter does three things. It describes the approaches I am comparing
against, it sets out where my work overlaps with them and where it differs, and
it names in advance the metrics on which I expect to match the literature and
the ones on which I expect to produce something new. I am writing the last part
before I have the full results on purpose: committing to it afterwards would
let me pick whichever comparison happened to flatter my numbers.

I have grouped the work into four strands. Each one has got something right
that I depend on, and each one stops somewhere short of the question I am
asking.

## 3.1 Allocator design and how allocators are evaluated

The allocators I measure descend from a common architecture. Hoard [2]
established the per-thread-heap design that avoids the central-lock bottleneck
while bounding the memory blowup that naive per-thread caching causes.
jemalloc [5] added arenas and an explicit decay policy for returning pages.
tcmalloc, in its modern hugepage-aware form [9], reorganised the page-level
backend around hugepages to improve what the authors call fleet efficiency.
mimalloc [12] reworked the free lists themselves, sharding them so that the
common path touches one cache line. snmalloc [14] is not in my comparison --
it is not packaged on my platform -- but it matters here because it is a design
whose explicit goal is the cross-thread free path, which is one of the slow
paths I expect to encounter.

What these papers have in common is their evaluation. Each reports throughput
and memory footprint, usually on a set of benchmark programs run on an
otherwise unloaded machine with a heap that starts empty. Where latency appears
at all it is an aggregate: mean time per operation, or operations per second
inverted. I could not find a per-allocation latency distribution reported in
any of them.

That is not a criticism of the papers. Throughput and footprint are the right
primary metrics for the claims those papers make. But it does mean that if the
tail behaves differently from the mean, the existing literature would not show
it, because nothing in it is measured in a way that could.

## 3.2 Fragmentation

Wilson et al. [25] is the reference account of the problem and its vocabulary,
and I take the internal/external distinction and most of the terminology from
it. Robson [21] gives the worst-case bounds, which are far worse than anything
observed in practice and are useful mainly as a reminder that good average
behaviour is not a guarantee.

The empirical claim that matters most to me is Johnstone and Wilson's [10]:
that for well-implemented allocators fragmentation is essentially a solved
problem. That paper is careful and its result has held up, but its measurements
are of programs that run to completion, and a process that terminates never
reaches the state a server occupies after a week.

Two more recent pieces of work push back in exactly that direction. Mesh [20]
shows that real applications do lose substantial resident memory to
fragmentation, and introduces compaction for C/C++ to recover it. More
directly relevant to my method, van Kempen and Berger [23] revisit the 2002
custom-allocation study [3] and show that benchmarking on a fresh heap puts
general-purpose allocators in artificially favourable conditions. They give a
profile-then-precondition procedure for producing a realistically aged heap,
which is the method I have adapted for my preconditioner.

Where [23] stops is the metric. It evaluates throughput and memory consumption
on the preconditioned heap. The latency distribution on a fragmented heap is
not measured, and that gap is most of my research question.

## 3.3 Tail latency

Dean and Barroso [4] is the paper that made tail latency a first-class concern,
and the argument it makes -- that in a fan-out system the slowest component
determines the user-visible latency, so the mean is close to meaningless -- is
the reason I report distributions rather than averages. Barroso et al. [1]
extend the same argument down to microsecond-scale events, which is the
timescale an allocation lives on.

The closest existing work to mine in spirit is Li et al. [13]. It attributes
tail latency to specific hardware, operating-system and application-level
sources, which is exactly the move I want to make: not merely observing that
the tail is bad but saying what produced it. The difference is the level. [13]
works at the request level, where one request is milliseconds of work spanning
many subsystems. Nobody, as far as I can tell from my bibliography, has drawn
that mapping down to the individual allocation call, where the candidate
mechanisms are different and much more specific.

## 3.4 Allocation under memory pressure

Pi et al. [19] is the most direct precedent for my central claim. It
establishes that the allocation path itself can dominate query latency under
memory pressure, and traces this to on-demand mapping and reactive reclaim.
That is the phenomenon I want to characterise.

But the comparison in [19] exists to justify a new allocator, Hermes. It is not
a systematic characterisation of the current allocator landscape: it does not
include mimalloc, it does not treat fragmentation as a variable it controls,
and it does not sweep the degree of memory pressure as an axis.

The kernel side of the interaction is covered by work from the datacenter
operators. TMO [24] describes memory offloading driven by pressure signals and
is where PSI as an observable comes from. Software-defined far memory [11]
covers reclaim-driven tiering. On the allocator side, adaptive hugepage
subrelease [17] studies exactly the page-return policy whose interaction with
reclaim I think is responsible for much of the tail -- but it evaluates that
policy for fragmentation and fleet efficiency, that is, for footprint. What a
release costs in latency at the moment it happens, under a limit, is not
characterised across allocators.

## 3.5 Benchmarking methodology

Mytkowicz et al. [18] is the paper I keep returning to while building the
harness. Its demonstration that link order and environment size can change
measured performance by more than the optimisation under study is the reason
the harness randomises run order, records its environment fingerprint with
every run, and pins what it can pin. I have taken its warnings as a checklist
rather than as background reading.

## 3.6 A comparison in one table

The columns are the properties that decide whether a piece of work could have
answered my question. "Controlled" means the variable was deliberately set and
swept, not merely present.

| Work | What was varied | Primary metric | Memory pressure | Fragmentation | Latency distribution | Tail attribution |
|---|---|---|---|---|---|---|
| Hoard [2] | allocator, thread count | throughput, footprint | no | incidental | no | no |
| jemalloc [5] | allocator | throughput, fragmentation | no | measured, not controlled | no | no |
| tcmalloc / hugepage-aware [9] | backend policy | fleet efficiency, footprint | no | measured | no | no |
| mimalloc [12] | allocator | throughput, footprint | no | measured | no | no |
| snmalloc [14] | allocator, message pattern | throughput | no | no | no | no |
| Johnstone & Wilson [10] | allocator policy | fragmentation | no | outcome, not input | no | no |
| Mesh [20] | compaction on/off | resident footprint | no | outcome | no | no |
| Reconsidering Reconsidering [23] | heap age, allocator | throughput, footprint | no | **controlled** | no | no |
| Tales of the Tail [13] | system-level sources | request p99 | partially | no | **yes**, at request level | **yes**, at request level |
| Memory at Your Service [19] | pressure, allocator | query latency | **yes** | no | partly | partly, to two causes |
| Adaptive subrelease [17] | release policy | footprint, hugepage coverage | implicitly | **controlled** | no | no |
| TMO [24] | offloading policy | memory saved, PSI | **yes** | no | no | no |
| **This work** | allocator × limit × fragmentation × threads | **per-allocation latency distribution** | **controlled** | **controlled** | **yes, at the allocation call** | **yes, per mechanism** |

Reading down the columns: memory pressure has been controlled before, and
fragmentation has been controlled before, but not together and not with the
latency distribution as the outcome. The two rows that come closest each have a
specific gap. [23] controls the heap state but measures throughput. [19]
controls the pressure and measures latency, but only to motivate a new design,
and without fragmentation as a variable.

## 3.7 What is the same and what is different

**The same.** My workload generator is conventional: a multithreaded program
allocating from a declared size distribution, in the tradition of the synthetic
benchmarks used throughout this literature. My preconditioning procedure is
adapted from [23] rather than invented. My choice of allocators is simply the
set in mainstream use. The four candidate mechanisms I attribute to are all
described in the existing work; I am not proposing a new theory of why
allocation is sometimes slow.

**Different.** Four things.

The dependent variable is inverted. The existing work treats the memory
footprint as an outcome to be measured and reports latency, if at all, as an
aggregate. I make the memory footprint a *controlled input* -- it is the limit I
impose -- and the full latency distribution the outcome.

Fragmentation and pressure are crossed, not sequential. Both have been studied,
separately. Because one of my hypotheses is that they interact -- that
fragmentation is nearly free with memory to spare and expensive near the limit
-- they have to be swept as a factorial design, since an interaction cannot be
estimated from two marginal sweeps.

Tail events are attributed to mechanisms. This is the part I think survives the
specific allocator versions I measure. [13] does this at the request level; I am
doing it at the allocation call, where the candidate mechanisms are concrete
enough to instrument individually.

Design is separated from configuration. Each allocator is measured at its
shipped default and again with its page-return policy swept. I have not found
this reported anywhere, and it is the question an operator would ask first:
how much of the gap could I close by changing a setting rather than a library?

## 3.8 Where I expect to agree, and where I expect to add something

Stated before the results are in, so that they can be checked against it.

**Where my numbers should match the literature.** On the unconstrained
clean-heap baseline I expect to reproduce the broad throughput ordering these
papers report: the modern allocators ahead of glibc, with the gap depending on
thread count and the cross-thread free fraction. I expect peak resident set to
be within a reasonable factor of the published figures for comparable
workloads. These are not contributions; they are a check on the harness. If I
cannot reproduce them, the instrument is wrong and nothing downstream is worth
reading.

I also expect to agree with [10] in the regime it studied: with memory to
spare, fragmentation should cost little. My disagreement, if any, will be about
a regime that paper did not examine.

**Where I expect to produce something the literature does not have.**

- The per-allocation latency distribution out to p99.9 as a function of the
  memory limit, for four allocators under identical conditions. I have not
  found this reported anywhere.
- The fragmentation-by-limit interaction term, which requires the crossed
  design and so cannot be extracted from any existing study.
- A per-mechanism breakdown of above-threshold samples, including an explicit
  ambiguous class for events matching more than one mechanism and an
  unexplained class for events matching none. The honest handling of those two
  classes is as much a contribution as the attributed share, since a large
  unexplained share would mean the model is incomplete.
- The within-allocator spread across page-return settings, set against the
  between-allocator spread at defaults.

**Where I expect to be weaker than the literature.** My platform is a
virtualised kernel on a laptop, not the warehouse-scale fleets of [9], [17],
[11] and [24]. Those papers have access to real production workloads at a scale
I cannot approach, and their footprint results are more trustworthy than mine
will be for that reason. My contribution is a measurement regime and a method,
demonstrated at pilot scale, not a fleet-scale result.

I also cannot match the attribution precision of a tracing-based study. The
original plan was eBPF; the kernel available to me has no usable BTF, so I
attribute using syscall interposition and per-thread counters instead. That is
exact for allocator page returns and scoped to a window for page faults, and
the chapters that follow report which of the two every number rests on.

## 3.9 What the comparison cannot settle

One limitation deserves stating here rather than being left to the threats
section. None of the works in the table published their raw latency
distributions, and most did not measure latency at all, so I cannot compare my
tail numbers against theirs directly. The comparison is of *methods* and of
*what was controlled*, not of measured values. Where I claim the literature
would have missed something, the claim is that its measurement design could not
have detected it -- not that someone measured it and got a different answer.

That is also why I publish the raw histograms rather than only the percentile
tables. If the next person wants to compare against my numbers at a percentile
I did not report, they should not have to re-run anything.
