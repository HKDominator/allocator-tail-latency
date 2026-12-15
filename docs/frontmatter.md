# Front matter

Everything a manuscript needs before §1, in the order the `acmart` class wants
it. The abstract is written last, after Chapter 6, because an abstract written
before the conclusions is a statement of intent rather than a summary.

## Title

**Allocator Tail Latency Under Memory Pressure: a measurement regime for
general-purpose allocators on constrained, fragmented heaps**

## Author

Bodrogean Andrei-Darius. Babeș-Bolyai University, Faculty of Mathematics and
Computer Science, Cluj-Napoca, Romania.

## Abstract

General-purpose memory allocators are compared on throughput and peak resident
set, measured on a freshly initialised heap with memory to spare. Long-running
services do not run in those conditions: they run under a hard cgroup memory
limit, on a heap that has been in use for days, and for an increasing class of
them the quantity that matters is the tail of the latency distribution rather
than its mean. Whether the published ordering of allocators survives that
transition has not, as far as I have been able to establish, been measured.

This paper contributes a measurement regime for the question and a pilot
campaign that applies it. The regime normalises the memory limit against each
allocator's own calibrated footprint, so that one point on the pressure axis
squeezes every allocator by the same proportion of its own appetite; crosses
that axis with a reproducible heap-preconditioning procedure rather than
sweeping the two separately; records per-allocation latency as a bounded-error
distribution out to p99.9 instead of a summary statistic; subtracts a noise
floor derived from each run's own clock calibration; and attributes
above-threshold samples to kernel reclaim, allocator page return or
cross-thread contention, reporting the unattributed share as a first-class
number. The harness, the campaign configurations and every run record are
published.

Four allocators -- glibc malloc, jemalloc, tcmalloc and mimalloc -- were
measured across 168 runs on a constrained, fragmented heap under WSL2. There the
tail separates allocators that the mean cannot: at a limit of 0.90 times the
measured footprint the spread between best and worst is 63.6x at p99.9 against
5.3x at the mean. The clean-heap ordering does not transfer -- every
constrained cell reorders, and the allocator with the best unconstrained tail
becomes the worst by two orders of magnitude at the tightest limit, in one cell
ceasing to run at all. An allocator's own page-return configuration moves its
tail further, 8.45x within one allocator, than the choice of allocator does,
2.2x to 3.5x between allocators at their defaults. Mechanism attribution
failed: 77% to 98% of above-floor samples remain unexplained, for an
instrumental reason that is quantified rather than excused, and that reproduced
on a second machine. A swap-free re-run on fixed hardware with byte-identical
limits shows that the divergence needs the reclaim a limit forces: with no swap
the pressure variable collapses into a survival threshold.

A bare-metal re-run on the same CPU model, with the allocator versions matched,
separates the allocators from the platform. The configuration result
reproduces on an identical jemalloc build, more strongly (10.4x against 1.7x
to 2.2x). The divergence and the inversion do not: with heavier reclaim and no
hypervisor, the tail-to-mean ratio at p99.9 stays at or below 1.02, the best
clean-heap allocator stays best, and the cell that killed mimalloc runs at
nearly full speed. Reclaim is necessary for the divergence and, on bare metal,
not sufficient. A divergence of similar size appears instead at p99.99, in a
different allocator, and is reported as a hypothesis rather than a result.

## CCS concepts

Generated from ACM's CCS tool, with importance set as ACM requires: one primary
concept at 500, the rest at 300 and 100.

- **Software and its engineering → Allocation / deallocation strategies**
  (primary, 500)
- **General and reference → Measurement** (300)
- **General and reference → Performance** (300)
- **General and reference → Experimentation** (100)

The primary concept is the allocation one rather than a measurement one, which
is a judgement call worth stating: the paper's method is a measurement method,
but its subject and its audience are allocators.

## Additional key words and phrases

memory allocators, tail latency, memory pressure, cgroup v2, fragmentation,
heap preconditioning, latency distributions, performance measurement,
reproducibility

## AMS classification

**MSC2020: 68M20** -- Performance evaluation, queueing, scheduling in the
context of computer systems. Secondary: **68N99** (software, other), for the
harness and its instrumentation.

## ACM Reference Format

The submitted manuscript carries the `acmart` class's generated reference block.
Until the paper has a volume, issue and DOI, the placeholder form is the one
the template produces for a manuscript under review, with the year and the
journal name filled in and the remaining fields left to production.
