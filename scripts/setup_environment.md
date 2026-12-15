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

### Keep the user systemd manager running

With cgroup v2 in place there is still one obstacle, and it is not obvious.

Every WSL shell starts in `/init.scope`, outside the subtree systemd delegates
to the user. Cgroup v2's delegation rule requires write access to the *common
ancestor* of the source and destination cgroups to migrate a process, and the
common ancestor of `/init.scope` and the user slice is the root cgroup. So a
process started this way cannot move itself into a limited cgroup; the write to
`cgroup.procs` fails with a bare `I/O error`.

`systemd-run --user` works around this, because the user's systemd manager
*creates* the process inside the scope rather than migrating an existing one
across the boundary. But that manager is socket-activated and stops again when
idle, which makes a long campaign fail intermittently: the mechanism is
available when the campaign starts and gone two cells later.

Enabling lingering keeps it running:

```sh
sudo loginctl enable-linger "$USER"
```

Verify:

```sh
loginctl show-user "$USER" -p Linger     # Linger=yes
systemctl is-active "user@$(id -u).service"
```

The orchestrator detects which of the two mechanisms works and says so in
`python3 -m atl check`; it refuses to start a campaign that needs a limit when
neither does, rather than quietly measuring an unconstrained heap.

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
`memory.stat` counters, which are scoped to the cgroup and so far less noisy
than the system-wide ones, and through `memory.events`, which states
authoritatively whether the limit bound. This kernel (5.15) reports only the
aggregate `pgscan` and `pgsteal`: the direct/kswapd split arrived in 5.19, so
the `pgscan_direct` fields of WSL2 records read zero and mean "not reported".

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

## On native Linux

A bare-metal Debian 13 machine (kernel 6.12) needs none of the WSL2 steps:
cgroup v2 is unified, the user's systemd subtree is delegated, and the
orchestrator writes limits directly into it. What it adds:

- **Pressure stall information** is built in, both in `/proc/pressure/memory`
  and per cgroup in `memory.pressure`; the harness records it in every run.
- **The direct/kswapd reclaim split** is in `memory.stat`.
- **BTF** is present (`/sys/kernel/btf/vmlinux`), so eBPF tracing is possible,
  but Debian disables unprivileged BPF and ships no tracer: it needs root and
  `sudo apt-get install bpftrace`.
- **Allocator versions differ** from Ubuntu 24.04's. Debian 13 ships mimalloc
  3.0.1; to reproduce the pilot's 2.1.2, build it from the upstream tag and
  select it per run:

  ```sh
  git clone --depth 1 --branch v2.1.2 https://github.com/microsoft/mimalloc ~/src/mimalloc-2.1.2
  cmake -S ~/src/mimalloc-2.1.2 -B ~/src/mimalloc-2.1.2/build \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=~/.local/opt/mimalloc-2.1.2 \
        -DMI_BUILD_TESTS=OFF -DMI_BUILD_STATIC=OFF -DMI_BUILD_OBJECT=OFF
  cmake --build ~/src/mimalloc-2.1.2/build && cmake --install ~/src/mimalloc-2.1.2/build
  export ATL_MIMALLOC_LIB=~/.local/opt/mimalloc-2.1.2/lib/libmimalloc.so.2
  ```

- **On a laptop, power state is a variable.** Run on mains power with the power
  profile set to Performance (`powerprofilesctl set performance`), which sets
  the CPU's energy-performance preference to `performance`; on battery with the
  power-saver profile the preference is `power` and clock speed varies with
  load. Turn off automatic suspend for the length of a campaign.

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
