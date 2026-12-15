# 2. Background

This chapter covers what a reader needs in order to follow the experiment: the
allocation problem and its theoretical limits, how a modern general-purpose
allocator is built, what fragmentation means once resident memory is the scarce
resource, how Linux applies and signals memory pressure, and why the dependent
variable here is a distribution and not an average. Readers familiar with these
can skip to §2.5, which describes the mechanism the rest of the paper depends
on.

## 2.1 The problem, and the fact that it cannot be solved

Dynamic storage allocation is the problem of serving a stream of allocation
and deallocation requests, whose sizes and lifetimes are unknown in advance,
from a contiguous region while keeping the region small. Wilson et al. [25]
remains the reference account. They describe an allocator as a policy for
placing blocks, and any policy can be defeated by some request sequence.

Robson [21] made this precise with worst-case bounds: the store an allocator
may be forced to use grows with the logarithm of the ratio between the largest
and smallest block it must serve, so no policy is within a constant factor of
optimal in the worst case. Allocators have therefore been judged empirically,
on request sequences that resemble real programs. The choice of request
sequence then decides what a benchmark can find, which is why §4.1 treats the
workload generator as an independent variable and not as setup.

## 2.2 How a modern general-purpose allocator is built

The four allocators studied here share four structural ideas, and most of the
differences between them lie in how each idea is implemented.

The first is size-class segregation. Requests are rounded up to one of a fixed
set of size classes and served from storage dedicated to that class. The
rounding wastes space inside each block (internal fragmentation), and in
exchange allocation becomes a free-list pop instead of a search, and blocks of
one class stay together.

The second is thread-local or CPU-local caching. A central free list shared by
all threads is a contention point, so each thread (or each CPU) keeps a small
cache of blocks it can allocate from and free to without synchronisation. This
accounts for most of the throughput differences the literature reports, and
Hoard [2] established it for multithreaded workloads.

The third is a page-level backend. Above the size classes, a layer obtains
memory from the kernel in large units, through `brk` or `mmap`, and carves them
up. The units are large because system calls are expensive and because the
kernel's page tables are more efficient over large contiguous mappings. The
hugepage-aware backend of [9] goes furthest, managing memory in 2 MB hugepages
to reduce TLB pressure across a fleet.

The fourth is a page-return policy. When blocks are freed, the allocator can
return the underlying pages to the kernel or keep them for reuse. Returning
them reduces the resident footprint, at the cost of a system call now and a
page fault later; keeping them does the opposite. Every allocator here exposes
this policy as a tunable, and the policies differ enough that [17] is a whole
paper on making the decision adaptive. This is the point at which allocator
design meets memory pressure, and it is the mechanism behind H4.

## 2.3 The four allocators

glibc malloc (ptmalloc2) [6] is the default on Linux. It divides memory into
arenas to limit contention, puts a per-thread cache (`tcache`) in front of the
bins for small blocks, and serves large requests directly with `mmap` above a
threshold that adapts at runtime. Its behaviour can be adjusted through glibc
tunables. The defaults (arena count, mmap threshold, trim threshold) were
chosen for programs in general, not for a process running against a cgroup
limit.

jemalloc [5] organises memory into arenas assigned to threads, with bins per
size class and an extent-based page backend. Its page-return policy is the
most explicitly parameterised of the four: dirty pages decay to *muzzy* and
then to returned, under two independently settable time constants
(`dirty_decay_ms` and `muzzy_decay_ms`). Because these can be set without
recompiling, jemalloc is the allocator used to test H4.

tcmalloc [7] caches per thread and, in its current form, per CPU using
restartable sequences, over a page heap that is hugepage-aware in Google's
deployment [9]. The variant measured here is the gperftools `minimal` build,
which omits the heap profiler and sampling machinery. §5.1 records this choice
because it changes which page-return paths exist.

mimalloc [12] keeps free lists per page instead of one list per size class,
and separates the list a thread allocates from, the list it frees to locally,
and the list other threads free into. Frees from other threads are batched,
and reclaiming a page is deferred until it is cheap. The design is compact and
its published throughput results are strong. How it behaves when the memory it
holds is taken away is one of the things measured here.

## 2.4 Fragmentation, and which kind counts

Fragmentation is usually divided into two kinds. Internal fragmentation is
space lost inside an allocated block, mostly to size-class rounding. External
fragmentation is free space that exists but cannot serve a request, because it
is not contiguous where it is needed.

For this paper a second, less common distinction is more important: virtual
against resident fragmentation. An allocator that holds a large, sparsely used
address space costs nothing on a machine with free memory, since untouched
pages are not resident. A cgroup limit counts resident pages, so what counts is
how many pages an allocator holds that the kernel cannot take back, whatever
address space it has reserved. Mesh [20] targets this gap by compacting
physical memory while preserving virtual addresses.

The literature disagrees about how much fragmentation costs in practice.
Johnstone and Wilson [10] concluded that for good allocators the problem was
essentially solved, with fragmentation under a few percent. van Kempen and
Berger [23] showed that a measurement on a blank heap gives general-purpose
allocators an advantage that a long-running process does not have, and that
preconditioning the heap changes the conclusions. The two positions are
compatible: the first describes a regime, and the second points out which
regime had been measured. The preconditioning procedure in §4.4 is adapted
from the second.

## 2.5 Memory pressure in Linux

The whole experiment rests on this mechanism, so it is described in some
detail.

cgroup v2 [15] gives each control group a memory controller with several
settings, two of which are used here. `memory.high` is a throttling limit:
when usage exceeds it, the kernel reclaims in the context of the allocating
task and slows it down, but the allocation succeeds. `memory.max` is a hard
limit: when usage reaches it, the kernel reclaims synchronously, and if it
cannot reclaim enough it invokes the OOM killer on the group. One is a
gradient and the other a wall. §4.3.1 explains why `memory.max` is the primary
setting here, with `memory.high` kept as a separate condition.

Reclaim comes in two forms [8]. `kswapd` reclaims in the background, off the
allocating thread's critical path. Direct reclaim happens synchronously in the
allocating thread when the background path has not kept up. Only direct
reclaim adds to an allocation's latency, which is why attribution (§4.6) tries
to tell the two apart, using the direct/background split in `memory.stat`
where the kernel provides it.

Pressure stall information (PSI) [16] reports the share of time tasks spent
stalled waiting for memory. Where it is available it is a much better signal
than a count of scanned pages. §4.6.1 records that the pilot platform's kernel
was built without it and what was used in its place.

The pages of a workload's live set are anonymous, meaning they are not backed
by a file, and once touched the only place the kernel can move them to is
swap. With swap configured, tightening a limit produces a gradient: the kernel
reclaims progressively, the workload pays for it in direct reclaim and in
major faults when it touches the pages again, and that cost appears in the
latency distribution, where it can be measured. With no swap, touched
anonymous memory cannot be reclaimed at all, and when a hard limit is reached
the kernel can only kill the process. The pressure variable then becomes a
step. This is a property of the experiment itself, and §5.10 reports what
happened when it was tested on a machine with no swap device.

Two production systems show the same mechanism from the other side.
Software-defined far memory [11] and TMO [24] both move cold anonymous pages
to compressed memory or slower media, because reclaiming anonymous memory
needs somewhere to put it.

## 2.6 Latency distributions

The last piece of background concerns the dependent variable.

When one user request fans out to many servers, its latency is the maximum
over their responses, so the tail of the per-server distribution becomes the
latency users typically see [4]. The same argument applies inside a single
request at the scale of individual allocations: a request that performs
thousands of allocations sees close to the maximum of thousands of draws, and
the average allocation cost says little about it. Barroso et al. [1] argue
that this reasoning now extends to microsecond-scale events, which is the
scale of interest here.

Percentiles out to p99.9 need either every sample or a structure with bounded
relative error. A High Dynamic Range histogram [22] provides the second. Its
buckets are powers of two subdivided linearly, so recording takes constant
time, the relative error is bounded at every magnitude, and two histograms
merge by adding their counters. §4.5.3 states the properties this experiment
needs from it, and each one is tested.

A measurement loop that waits for a slow operation before issuing the next one
under-samples the period in which the system was slow, so the recorded
distribution looks better than the real one. This is coordinated omission,
well known in load generators. §4.5.4 discusses where it can and cannot occur
in an allocation benchmark, which has no external arrival process to fall
behind.
