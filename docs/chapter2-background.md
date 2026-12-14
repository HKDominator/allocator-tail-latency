# 2. Background

This chapter covers what a reader needs in order to follow the experiment: the
allocation problem and its theoretical limits, how a modern general-purpose
allocator is built, what fragmentation means once resident memory rather than
address space is the scarce resource, how Linux applies and signals memory
pressure, and why the dependent variable here is a distribution rather than an
average. Readers familiar with any of these can skip to §2.5, which contains
the one mechanism the rest of the paper turns on.

## 2.1 The problem, and the fact that it cannot be solved

Dynamic storage allocation is the problem of servicing a stream of allocation
and deallocation requests, of sizes and lifetimes unknown in advance, from a
contiguous region, while keeping the region small. Wilson et al. [25] remains
the reference account, and their framing matters here: an allocator is a
*policy* for placing blocks, and any policy can be defeated by some request
sequence.

That is not rhetoric. Robson [21] established worst-case bounds showing that
the store an allocator may be forced to use grows with the logarithm of the
ratio between the largest and smallest block it must serve, so no policy is
within a constant factor of optimal in the worst case. The practical response to
this result has been empirical rather than theoretical: allocators are judged on
request sequences that resemble real programs, which is precisely why the
*choice* of request sequence decides what a benchmark can discover, and why
§4.1 treats the workload generator as the independent variable rather than as
setup.

## 2.2 How a modern general-purpose allocator is built

Four structural ideas are common to all four allocators studied here, and the
differences between them are largely differences in how each idea is realised.

**Size-class segregation.** Requests are rounded up to one of a fixed set of
size classes and served from storage dedicated to that class. Rounding wastes
the difference -- internal fragmentation -- in exchange for making allocation a
free-list pop rather than a search, and for keeping blocks of a class together.

**Thread-local or CPU-local caching.** A central free list shared by all
threads is a contention point, so each thread (or each CPU) keeps a small cache
of blocks that it can allocate from and free to without synchronisation. This
is the single largest source of the throughput differences the literature
reports, and it is what Hoard [2] established for multithreaded workloads.

**A page-level backend.** Above the size classes sits a layer that obtains
memory from the kernel in large units -- `brk` or `mmap` -- and carves them up.
The unit is large because syscalls are expensive and because the kernel's own
page tables are more efficient over large contiguous mappings; the hugepage-
aware backend of [9] takes this furthest, managing memory in 2 MB hugepages to
reduce TLB pressure across a fleet.

**A page-return policy.** When blocks are freed the allocator may return the
underlying pages to the kernel, or keep them for reuse. Returning reduces
resident footprint and costs a syscall now plus a page fault later; keeping does
the opposite. Every allocator here exposes this as a tunable, and the policies
differ enough that [17] devotes a paper to making the decision adaptive. **This
policy is where allocator design meets memory pressure, and it is the mechanism
behind H4.**

## 2.3 The four allocators

**glibc malloc (ptmalloc2)** [6] is the default on Linux. It divides memory
into arenas to limit contention, with a per-thread cache (`tcache`) in front of
the bins for small blocks, and serves large requests directly by `mmap` above a
threshold that adapts at runtime. Its behaviour is adjustable through glibc
tunables, which matters here because the defaults -- arena count, mmap
threshold, trim threshold -- were chosen for a general population of programs
and not for a process running against a cgroup limit.

**jemalloc** [5] organises memory into arenas assigned to threads, with bins per
size class and an extent-based page backend. Its page-return policy is the most
explicitly parameterised of the four: dirty pages decay to *muzzy* and then to
returned, under two independently settable time constants
(`dirty_decay_ms`, `muzzy_decay_ms`). That is why jemalloc is the allocator used
to test H4: the configuration axis is directly settable without recompilation.

**tcmalloc** [7] caches per thread and, in its current form, per CPU using
restartable sequences, over a page heap that in Google's deployment is
hugepage-aware [9]. The variant measured here is the gperftools `minimal`
build, which omits the heap profiler and sampling machinery; §5.1 records that
choice because it changes which page-return paths exist.

**mimalloc** [12] shards free lists per page rather than keeping one list per
size class, separating the list a thread allocates from, the list it frees to
locally, and the list other threads free into. Frees from other threads are
batched, and reclamation of a page is deferred to a point where it is cheap.
The design is unusually compact and its published results are strong on
throughput; how it behaves when the memory it is holding becomes unavailable is
one of the things measured here.

## 2.4 Fragmentation, and which kind counts

Fragmentation is usually split two ways. **Internal** fragmentation is the
space lost inside an allocated block, mostly to size-class rounding.
**External** fragmentation is free space that exists but cannot serve a request
because it is not contiguous where it is needed.

A second distinction matters more for this paper, and is less often drawn:
**virtual against resident** fragmentation. An allocator that holds a large,
sparsely used address space costs nothing on a machine with free memory, since
untouched pages are not resident. Under a cgroup limit the accounting is on
*resident* pages, so the question is not how much address space an allocator
has reserved but how many pages it is holding that the kernel cannot take back.
Mesh [20] attacks exactly this gap by compacting physically while preserving
virtual addresses.

On how much this costs in practice, the literature disagrees in an instructive
way. Johnstone and Wilson [10] concluded that for good allocators the problem
was essentially solved, with fragmentation under a few percent. Van Kempen and
Berger [23] showed that a measurement taken on a blank heap gives
general-purpose allocators an advantage that a long-running process does not
grant them, and that preconditioning the heap changes the conclusions. The
positions are compatible: the first is a statement about a regime, and the
second is a statement about which regime was measured. This paper's
preconditioning procedure (§4.4) is adapted from the second.

## 2.5 Memory pressure in Linux

This is the mechanism the whole experiment rests on, so it is worth stating
precisely.

**cgroup v2** [15] exposes a memory controller per control group with several
knobs. Two are used here. `memory.high` is a throttling limit: when usage
exceeds it the kernel reclaims in the context of the allocating task and
throttles it, but the allocation succeeds. `memory.max` is a hard limit: on
hitting it the kernel reclaims synchronously, and if it cannot reclaim enough it
invokes the OOM killer on the group. The difference is a gradient against a
wall, and §4.3.1 explains why `memory.max` is the primary knob here with
`memory.high` retained as a separate condition.

**Reclaim comes in two forms** [8]. `kswapd` reclaims in the background, off
the allocating thread's critical path. **Direct reclaim** happens in the
allocating thread, synchronously, when the background path has not kept up.
Only the second shows up in an allocation's latency, which is why attribution
(§4.6) tries to distinguish them and why the direct/background split in
`memory.stat` matters.

**Pressure Stall Information** [16] reports the share of time tasks were
stalled waiting on memory, as a first-class kernel observable. Where PSI is
available it is a far better signal than counting scanned pages; §4.6.1 records
that the pilot platform's kernel was built without it and what was used
instead.

**Anonymous memory and swap.** The pages a workload's live set occupies are
anonymous -- not backed by a file -- and once touched, the only place the
kernel can put them to reclaim them is swap. With swap configured, tightening a
limit produces a gradient: the kernel reclaims progressively, the workload pays
in direct reclaim and in major faults when it touches the pages again, and that
cost lands in the latency distribution where it can be measured. **With no swap
configured, touched anonymous memory cannot be reclaimed at all, and a hard
limit has only one move available: kill the process.** The pressure variable
collapses from an axis into a step. This is a correctness property of the
experiment rather than a detail of its platform, and §5.10 and Chapter 6 report
what happened when it was tested on a machine with no swap device.

Two production systems make the same mechanism visible from the other side.
Software-defined far memory [11] and TMO [24] both offload cold anonymous
pages, to compressed memory or to slower media, precisely because reclaiming
anonymous memory requires somewhere to put it.

## 2.6 Latency distributions

The final piece of background is about the dependent variable.

**Why not the average.** When one user request fans out to many servers, its
latency is the maximum over the responses, so a per-server distribution's tail
becomes the user-visible mean [4]. At the scale of individual allocations the
same argument applies within a single request: a request performing thousands
of allocations sees close to the maximum of thousands of draws, and the
average allocation cost says little about it. Barroso et al. [1] make the case
that this reasoning now extends down to microsecond-scale events, which is the
scale at issue here.

**Recording a tail without losing it.** Percentiles out to p99.9 require either
every sample or a structure with bounded relative error. A High Dynamic Range
histogram [22] gives the second: power-of-two buckets subdivided linearly, so
recording is constant time, the relative error is bounded at every magnitude,
and two histograms merge by element-wise addition. §4.5.3 states the three
properties this experiment requires of it, each of which is tested rather than
assumed.

**Coordinated omission.** A measurement loop that waits for a slow operation
before issuing the next one under-samples exactly the period in which the
system was slow, so the recorded distribution is better than the real one. The
effect is well known in load generators; §4.5.4 states where it can and cannot
arise in an allocation benchmark, in which there is no external arrival process
to fall behind.
