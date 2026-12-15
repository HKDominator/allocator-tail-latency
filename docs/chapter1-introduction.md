# 1. Introduction

## 1.1 A dependency nobody configures

Every C and C++ program that calls `malloc` depends on an allocator, and almost
no program chooses one. The allocator arrives with the libc, or with a
container image, or with whatever `LD_PRELOAD` a deployment inherited, and it
stays there for the life of the service. For a shared dependency on the hot
path of every data structure, that is a remarkable amount of defaulting.

When the choice is made deliberately, it is usually made from a benchmark.
Those benchmarks are the subject of a mature literature -- Hoard [2], jemalloc
[5], tcmalloc's hugepage-aware backend [9], mimalloc [12], snmalloc [14] -- and
they agree on what to report: throughput, usually in operations per second or
in whole-application runtime, and peak resident set size. They also largely
agree on the conditions in which to report it, which is a freshly initialised
heap with as much memory as the process cares to ask for.

## 1.2 How long-running processes actually run

A service that has been up for a week does not run in those conditions. Two
things are different, and both are ordinary rather than exotic.

It runs under a **hard memory limit**. On Linux that limit is a cgroup v2
control [15], and every container orchestrator sets one. The limit is not
advisory: `memory.max` is a wall, and the kernel's response to hitting it is to
reclaim synchronously in the allocating thread, or, when there is nothing left
to reclaim, to kill the process.

It runs on a **heap that has been in use**. Allocation and deallocation over
days leave the heap interleaved rather than contiguous, and that state is
exactly what the clean-heap benchmark removes. Johnstone and Wilson [10] argued
that fragmentation was a solved problem for good allocators, and in the regime
they studied they were right; van Kempen and Berger [23] showed recently that
benchmarking on a blank heap puts general-purpose allocators in artificially
ideal conditions, and built a preconditioning procedure to take that advantage
away.

Those two conditions interact with a third fact, which is that for a growing
class of services the mean is not the quantity anyone cares about. Dean and
Barroso [4] made the case that when one request fans out to hundreds of
servers, the latency the user sees is governed by the tail of the per-server
distribution, not its centre; Barroso et al. [1] extended the argument down to
microsecond-scale events, which is the scale an allocation occupies. Li et
al. [13] traced request-level tails to specific hardware, OS and
application-level sources. Pi et al. [19] went further and showed that under
memory pressure the allocation path itself can dominate query latency for
latency-critical services, which is the single closest result to the question
asked here.

## 1.3 Problem statement

Put the three together and a question falls out that the literature does not
answer. **How does the per-allocation latency distribution of a general-purpose
allocator behave as a memory limit tightens around a fragmented heap, and does
the ordering between allocators measured on a clean unconstrained heap survive
into that regime?**

The scope is deliberately narrow:

- Four general-purpose allocators, used as a deployment would use them: glibc
  malloc [6], tcmalloc [7], jemalloc [5] and mimalloc [12], at their shipped
  defaults, with one exception in which an allocator's own tuning is swept
  deliberately.
- One synthetic, parameterised workload, because the hypotheses are about
  responses to swept variables and a captured trace cannot be swept.
- Latency measured per allocation call, recorded as a distribution rather than
  as a summary statistic, out to p99.9.
- Pressure applied as a cgroup v2 memory limit, normalised against each
  allocator's own measured footprint so that one point on the axis means the
  same thing for allocators whose appetites differ.

Out of scope: garbage-collected runtimes, custom and region allocators, kernel
allocators, and any claim about fleet-scale behaviour. The platform here is a
laptop under a hypervisor and a bare-metal laptop with the same CPU model, and
§5.1, §5.11 and §4.10 say plainly what each costs.

## 1.4 Why the question matters

If the clean-heap ordering transfers to the constrained regime, then the
existing benchmark practice is adequate and this paper is a negative result
that strengthens it. If it does not transfer, then a published comparison can
actively mislead an operator: the allocator that wins the benchmark is selected
for a deployment whose conditions invert the result. That is not a hypothetical
failure mode. It is the decision an operator makes when they read an allocator
paper, and it is made on evidence gathered in conditions the deployment will
never see.

There is a second practical stake. If an allocator's own page-return
configuration moves its tail further than the choice of allocator does, then
"which allocator?" is the less consequential question, and the effort an
operator spends choosing one would be better spent tuning the one they have.

## 1.5 Research questions

Each question is paired with the hypothesis that operationalises it in §4.8 and
with the falsification criterion stated there. The questions are the readable
form; the hypotheses are the testable one.

- **RQ1 (H1).** As the memory limit tightens, does the spread between
  allocators grow faster at the tail than at the mean? That is, does the tail
  separate allocators that the mean cannot?
- **RQ2 (H2).** Does the ordering of allocators measured on an unconstrained
  clean heap survive into the constrained, fragmented regime?
- **RQ3 (H3).** Can individual above-threshold allocation latencies be
  attributed to a specific mechanism -- kernel reclaim, allocator page return,
  or cross-thread contention -- rather than merely observed?
- **RQ4 (H4).** Is the spread within one allocator across its own page-return
  settings larger or smaller than the spread between allocators at their
  defaults?
- **RQ5 (H5).** Do fragmentation and the memory limit interact, or does each
  act independently of the other?

## 1.6 Contributions

1. **A measurement regime**, specified in Chapter 4: a pressure axis normalised
   by measured footprint, crossed with a reproducible fragmentation procedure,
   with the per-allocation latency distribution as the dependent variable and
   an explicit noise floor derived from each run's own clock calibration.
2. **A harness that implements it**, including an interposer that records
   allocator page returns exactly and per-thread counters that scope page
   faults to a window, with the distinction between the two carried in every
   run record rather than asserted in prose.
3. **A pilot campaign** that answers RQ1, RQ2 and RQ4 in the affirmative under
   WSL2, finds that the clean-heap ranking reorders in every constrained cell
   measured there, and finds the within-allocator configuration spread to be
   larger than the between-allocator design spread.
4. **A negative result on RQ3, reported as one.** Most above-floor samples
   remain unattributed, and the instrumental reason is quantified rather than
   excused. A measurement paper that reported only its successful
   instrumentation would be making exactly the error this paper is about.
5. **A replication on a second platform**, which reproduces the footprint
   calibration to within 2% -- and, in doing so, isolates swap as a condition
   the pressure axis depends on.
6. **A bare-metal re-run with the allocator versions matched**, which shows
   which results belong to the allocators and which to the platform. The
   configuration result (RQ4) reproduces on an identical jemalloc build; the
   divergence and the ranking inversion (RQ1, RQ2) do not, and the hypervisor
   is confirmed as the source of the instrument's noise floor.

## 1.7 What is new, in one paragraph

The individual ingredients are not new. Memory pressure has been controlled
before [19], [24]; fragmentation has been controlled before [23]; tail
latency has been attributed to mechanisms before, at the request level [13].
What the literature does not contain, as far as I have been able to establish,
is the per-allocation latency distribution reported *as a function of the
memory limit* for several allocators under identical conditions, with
fragmentation crossed against that limit rather than swept beside it, and with
the unexplained share of the tail reported as a first-class number. §3.6
sets this out as a table over the properties that decide whether a given piece
of work could have answered RQ1 to RQ5 at all.

## 1.8 Structure

Chapter 2 gives the background a reader needs to follow the rest: how a modern
allocator is built, what fragmentation is, how Linux applies and signals memory
pressure, and why latency distributions rather than averages. Chapter 3 is the
related work, and ends by committing in advance to where I expect to agree with
the literature and where I expect to add to it. Chapter 4 specifies the
experiment, the measurement model and the falsification criteria, and records
the design errors that were caught by instrumenting the apparatus to check
itself. Chapter 5 is the pilot campaign: platform, noise floor, the four
hypotheses it can speak to, and the four measurement errors it found. Chapter 6
states the conclusions, what they rest on, and what the next campaign has to
fix.
