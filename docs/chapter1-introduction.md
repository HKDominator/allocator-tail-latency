# 1. Introduction

## 1.1 A dependency nobody configures

Every C and C++ program that calls `malloc` depends on an allocator, and almost
no program chooses one. The allocator arrives with the libc, with a container
image, or with whatever `LD_PRELOAD` a deployment inherited, and it stays for
the life of the service. It sits on the hot path of every data structure, and
it is almost always the default.

When the choice is made deliberately, it is usually made from a benchmark.
There is a mature literature of these, covering Hoard [2], jemalloc [5],
tcmalloc's hugepage-aware backend [9], mimalloc [12] and snmalloc [14], and it
agrees on what to report: throughput, in operations per second or in
whole-application runtime, and peak resident set size. It also largely agrees
on the conditions: a freshly initialised heap with as much memory as the
process asks for.

## 1.2 How long-running processes actually run

A service that has been up for a week does not run in those conditions. Two
things are different, and neither is unusual.

First, it runs under a hard memory limit. On Linux that limit is a cgroup v2
control [15], and every container orchestrator sets one. `memory.max` is not
advisory. When the cgroup reaches it, the kernel reclaims synchronously in the
allocating thread, and if there is nothing left to reclaim it kills the
process.

Second, it runs on a heap that has been in use. Days of allocation and
deallocation leave the heap interleaved, and that state is exactly what a
clean-heap benchmark removes. Johnstone and Wilson [10] argued that
fragmentation was a solved problem for good allocators, and in the regime they
studied they were right. van Kempen and Berger [23] showed recently that
benchmarking on a blank heap puts general-purpose allocators in artificially
ideal conditions, and built a preconditioning procedure to remove that
advantage.

For a growing class of services, the mean is also not the quantity anyone
cares about. Dean and Barroso [4] showed that when one request fans out to
hundreds of servers, the latency the user sees is governed by the tail of the
per-server distribution. Barroso et al. [1] extended the argument to
microsecond-scale events, which is the scale of an allocation. Li et al. [13]
traced request-level tails to specific hardware, OS and application sources,
and Pi et al. [19] showed that under memory pressure the allocation path itself
can dominate query latency for latency-critical services. Pi et al. is the
closest existing result to the question asked here.

## 1.3 Problem statement

Taken together, these raise a question the literature does not answer: how
does the per-allocation latency distribution of a general-purpose allocator
behave as a memory limit tightens around a fragmented heap, and does the
ordering between allocators measured on a clean, unconstrained heap still hold
in that regime?

The scope is narrow on purpose:

- Four general-purpose allocators, used as a deployment would use them: glibc
  malloc [6], tcmalloc [7], jemalloc [5] and mimalloc [12], at their shipped
  defaults, except in one experiment that sweeps an allocator's own tuning.
- One synthetic, parameterised workload. The hypotheses are about responses to
  swept variables, and a captured trace cannot be swept.
- Latency measured per allocation call and recorded as a full distribution,
  reported out to p99.9.
- Pressure applied as a cgroup v2 memory limit, normalised against each
  allocator's own measured footprint so that one point on the axis means the
  same thing for allocators with different appetites.

Out of scope: garbage-collected runtimes, custom and region allocators, kernel
allocators, and any claim about fleet-scale behaviour. The measurements come
from a laptop under a hypervisor and from a bare-metal laptop with the same CPU
model; §5.1, §5.11 and §4.10 describe what each platform costs.

## 1.4 Why the question is worth asking

If the clean-heap ordering carries over to the constrained regime, existing
benchmark practice is adequate, and this paper is a negative result in its
favour. If it does not, a published comparison can mislead an operator into
choosing, for a memory-limited deployment, the allocator that does worst
there. Operators make that choice when they read an allocator paper, and the
evidence they read was gathered in conditions their deployment will not see.

There is a second stake. If an allocator's own page-return configuration moves
its tail further than switching allocators does, then tuning the allocator
already in use is a better use of an operator's time than choosing a new one.

## 1.5 Research questions

Each question is paired with the hypothesis that makes it testable in §4.8,
and with the falsification criterion stated there.

- RQ1 (H1). As the memory limit tightens, does the spread between allocators
  grow faster at the tail than at the mean? In other words, does the tail
  separate allocators that the mean cannot?
- RQ2 (H2). Does the ordering of allocators measured on an unconstrained,
  clean heap hold in the constrained, fragmented regime?
- RQ3 (H3). Can individual slow allocations be attributed to a specific
  mechanism (kernel reclaim, allocator page return, or cross-thread
  contention)?
- RQ4 (H4). Is the spread within one allocator across its own page-return
  settings larger or smaller than the spread between allocators at their
  defaults?
- RQ5 (H5). Do fragmentation and the memory limit interact, or does each act
  independently?

## 1.6 Contributions

1. A measurement regime, specified in Chapter 4. Its pressure axis is
   normalised by measured footprint and crossed with a reproducible
   fragmentation procedure; its dependent variable is the per-allocation
   latency distribution; and each run derives its own noise floor from a clock
   calibration.
2. A harness that implements it. An interposer records allocator page returns
   exactly, per-thread counters scope page faults to a window, and every run
   record states which of the two kinds of evidence it holds.
3. A pilot campaign under WSL2 that answers RQ1, RQ2 and RQ4 in the
   affirmative. There, the clean-heap ranking reorders in every constrained
   cell, and the spread within one allocator's configurations is larger than
   the spread between allocators.
4. A negative result on RQ3. Most slow samples above the noise floor remain
   unattributed, and the instrumental cause is measured and reported.
5. A replication on a research cluster, which reproduces the footprint
   calibration to within 2% and led to identifying swap as a condition the
   pressure axis depends on.
6. A bare-metal re-run with the allocator versions matched, which separates
   results that belong to the allocators from results that belong to the
   platform. The configuration result (RQ4) reproduces on an identical
   jemalloc build. The divergence and the ranking inversion (RQ1, RQ2) do not,
   and the hypervisor is confirmed as the source of the instrument's noise
   floor.

## 1.7 What is new

The individual ingredients are not new. Memory pressure has been controlled
before [19], [24], fragmentation has been controlled before [23], and tail
latency has been attributed to mechanisms at the request level [13]. As far as
I have been able to establish, the literature does not contain the
per-allocation latency distribution reported as a function of the memory limit
for several allocators under identical conditions, with fragmentation crossed
against that limit, and with the unexplained share of the tail reported
alongside the explained one. §3.6 sets this out as a table of the properties
that decide whether a given study could have answered RQ1 to RQ5.

## 1.8 Structure

Chapter 2 gives the background needed for the rest: how a modern allocator is
built, what fragmentation is, how Linux applies and signals memory pressure,
and why latency is reported as a distribution. Chapter 3 covers related work
and states in advance where I expect to agree with the literature and where I
expect to add to it. Chapter 4 specifies the experiment, the measurement model
and the falsification criteria, and records the design errors the apparatus
caught by checking itself. Chapter 5 reports the pilot campaign and its
re-runs: the platform and its noise floor, the hypotheses the data can speak
to, the four measurement errors found along the way, and the comparison with
bare metal. Chapter 6 states the conclusions, what they rest on, and what the
next campaign has to fix.
