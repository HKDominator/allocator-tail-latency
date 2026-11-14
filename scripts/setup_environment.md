# Setting up a machine to run the campaign

Two things need administrator rights, and neither can be done from inside the
harness. Everything else in this repository builds and runs unprivileged.

Run `python3 -m atl check` at any point to see what the machine can currently
measure.

---

## 1. Install the allocators

Three of the four allocators under test are separate shared libraries. glibc's
is built into the C library and needs nothing.

Ubuntu / Debian:

```sh
sudo apt-get update
sudo apt-get install -y libjemalloc2 libtcmalloc-minimal4t64 libmimalloc2.0
```

On releases before the 64-bit `time_t` transition the tcmalloc package is
called `libtcmalloc-minimal4` instead. Verified available on Ubuntu 24.04:
jemalloc 5.3.0, gperftools 2.15, mimalloc 2.1.2.

Fedora / RHEL:

```sh
sudo dnf install -y jemalloc gperftools-libs
```

mimalloc is not packaged there and has to be built from a pinned tag.

### Why the versions are recorded with every run

jemalloc's decay behaviour and tcmalloc's release policy have both changed
between releases in ways that move these results. The harness probes the
running process for the allocator and its version and writes both into every
run record, so a table in the report can always be traced to the exact build
that produced it.

---

## 2. Enable the cgroup v2 memory controller

The pressure axis is a cgroup memory limit. Without an enforceable limit the
campaign still runs, but every pressure cell silently measures an unconstrained
heap -- which is why `atl run` refuses to start such a campaign unless
`--allow-unlimited` is passed.

### On WSL2

The stock WSL2 kernel boots a **hybrid** cgroup layout: cgroup v2 is mounted,
but the memory controller is still attached to cgroup v1, so `memory.max` does
not exist and `systemd-run --user -p MemoryMax=...` has nothing to enforce.

Create or edit `%USERPROFILE%\.wslconfig` on the Windows side:

```ini
[wsl2]
kernelCommandLine = cgroup_no_v1=all
```

Then, from Windows:

```
wsl --shutdown
```

WSL restarts on next use with all controllers on the unified hierarchy, and
systemd delegates a subtree to the user session, so the campaign needs no root
at run time.

**This stops every running WSL distribution**, including the one Docker Desktop
uses. Save work first; Docker Desktop restarts its backend automatically.

Verify afterwards:

```sh
cat /sys/fs/cgroup/cgroup.controllers     # must list: memory
systemd-run --user --scope -p MemoryMax=512M -- true
```

### On a normal Linux distribution

Anything systemd-based since roughly 2021 already boots cgroup v2 unified. If
`/sys/fs/cgroup/cgroup.controllers` does not list `memory`, add
`systemd.unified_cgroup_hierarchy=1 cgroup_no_v1=all` to the kernel command
line.

---

## What is still missing on WSL2 afterwards, and what is done instead

Two things the research plan assumed are not available on this kernel at all,
and no configuration change fixes them. Both are substituted, and the report
states the substitution rather than quietly reporting what is left.

**Pressure Stall Information.** The WSL2 kernel is built without
`CONFIG_PSI`, so `/proc/pressure/memory` does not exist. Checked directly in
`/proc/config.gz`. Reclaim is instead observed through the cgroup's own
`memory.stat` counters -- `pgscan_direct` and `pgsteal_direct`, which are
scoped to the cgroup and so far less noisy than the system-wide ones -- and
through `memory.events`, which states authoritatively whether the limit bound.

**eBPF tracing.** `CONFIG_BPF_SYSCALL` is set, but there is no BTF and no
bpftrace, so attaching to kernel tracepoints is not practical. Allocator page
returns are counted by an `LD_PRELOAD` interposer in front of `mmap`, `munmap`
and `madvise` instead. That is exact and per thread for allocators that ship as
separate shared objects. It does not work for glibc, which calls `mmap` through
an internal alias that symbol interposition cannot reach -- verified: a 64 MB
allocation moves `mallinfo2().hblks` from 0 to 1 while the interposer records
nothing. The harness probes for this at start-up and records
`interposer.effective` per run, so a zero page-return share for glibc reads as
"not observable" rather than "did not happen".

---

## 3. Optional: a quieter machine

Not required, and the harness records the state either way so a campaign run
without them is still interpretable. Each reduces variance.

```sh
# Transparent hugepages are among the largest variance sources here.
echo madvise | sudo tee /sys/kernel/mm/transparent_hugepage/enabled

# Fix the CPU frequency governor, where the platform exposes one.
sudo cpupower frequency-set -g performance
```

On WSL2 there is no `cpufreq` interface; the governor field in the run record
is empty and the report says so.
