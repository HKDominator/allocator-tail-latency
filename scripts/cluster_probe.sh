#!/bin/sh
# What can this machine measure?  Read-only reconnaissance for a new cluster.
#
# Changes nothing, needs no privileges, no Python, no build. Run it twice --
# once on the login node, once INSIDE a job allocation on a compute node --
# because the two differ in exactly the way that decides this project:
# whether an unprivileged process can put itself in a cgroup with a memory
# limit.  See scripts/setup_cluster.md for what to do with the answers.
#
#   sh scripts/cluster_probe.sh 2>&1 | tee probe-$(hostname -s).txt

say()  { printf '\n== %s ==\n' "$1"; }
have() { command -v "$1" >/dev/null 2>&1; }
ok()   { printf '  [ok]   %s\n' "$1"; }
no()   { printf '  [NO]   %s\n' "$1"; }
info() { printf '         %s\n' "$1"; }

printf 'allocator-tail-latency cluster probe\n'
printf 'host=%s  user=%s  uid=%s  date=%s\n' \
    "$(hostname -f 2>/dev/null || hostname)" "$(id -un)" "$(id -u)" "$(date -Is 2>/dev/null || date)"

say "Am I on a compute node or a login node?"
if [ -n "$SLURM_JOB_ID" ]; then
    ok "inside Slurm job $SLURM_JOB_ID (step ${SLURM_STEP_ID:-none})"
    info "mem per node: ${SLURM_MEM_PER_NODE:-unset}  cpus: ${SLURM_CPUS_ON_NODE:-unset}"
elif [ -n "$PBS_JOBID" ]; then
    ok "inside PBS job $PBS_JOBID"
else
    no "not inside a job -- this looks like a login node"
    info "RE-RUN THIS INSIDE AN ALLOCATION; the cgroup answers below will differ"
fi

say "Scheduler"
for s in sbatch squeue sinfo scontrol qsub qstat bsub; do
    have "$s" && ok "$s -> $(command -v $s)"
done
have sbatch || have qsub || no "no batch scheduler found -- plain SSH?"
have sinfo && { info "partitions:"; sinfo -o '%20P %5D %14F %10m %11l' 2>/dev/null | head -12 | sed 's/^/         /'; }

say "Kernel and distribution"
info "$(uname -srm)"
[ -r /etc/os-release ] && info "$(. /etc/os-release 2>/dev/null; echo "$PRETTY_NAME")"

say "CPU"
if have lscpu; then
    lscpu 2>/dev/null | grep -Ei 'model name|^cpu\(s\)|socket|core\(s\) per|numa node\(s\)|thread\(s\) per' \
        | sed 's/^/         /'
else
    info "nproc=$(nproc 2>/dev/null || echo '?')"
fi
gov=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
if [ -r "$gov" ]; then ok "frequency governor: $(cat $gov)"; else no "no cpufreq interface (governor not observable)"; fi

say "Memory and swap  -- swap decides WHICH experiment runs"
have free && free -h 2>/dev/null | sed 's/^/         /'
if have swapon && [ -n "$(swapon --show 2>/dev/null)" ]; then
    ok "swap is configured:"; swapon --show 2>/dev/null | sed 's/^/         /'
else
    no "NO SWAP. memory.high can only throttle and memory.max is a cliff, not"
    info "a gradient. The pilot's primary regime needs swap; without it you are"
    info "running the swap-free condition (section 4.3.1 of the report)."
fi

say "cgroup v2  -- THE GO/NO-GO FOR THE PRESSURE AXIS"
fstype=$(stat -fc %T /sys/fs/cgroup 2>/dev/null || echo unknown)
info "/sys/fs/cgroup is $fstype"
case "$fstype" in
  cgroup2fs) ok "unified cgroup v2 hierarchy" ;;
  tmpfs)     no "hybrid or v1 layout -- v2 controllers may be unavailable" ;;
  *)         no "could not identify the cgroup filesystem" ;;
esac
if [ -r /sys/fs/cgroup/cgroup.controllers ]; then
    ctl=$(cat /sys/fs/cgroup/cgroup.controllers)
    info "root controllers: $ctl"
    case " $ctl " in *" memory "*) ok "memory controller present at the root" ;;
                     *)            no "memory controller NOT at the root" ;; esac
else
    no "/sys/fs/cgroup/cgroup.controllers does not exist"
fi

mycg=$(awk -F: '/^0::/{print $3}' /proc/self/cgroup 2>/dev/null)
info "this process is in cgroup: ${mycg:-unknown}"
mydir="/sys/fs/cgroup${mycg}"
[ -r "$mydir/memory.max" ] && info "its memory.max  = $(cat $mydir/memory.max 2>/dev/null)"
[ -r "$mydir/memory.high" ] && info "its memory.high = $(cat $mydir/memory.high 2>/dev/null)"

# Mechanism 1: can we create a child cgroup here and move ourselves in?
printf '\n  -- mechanism 1: write our own cgroup (what the runner prefers) --\n'
deleg="/sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service"
for root in "$mydir" "$deleg" /sys/fs/cgroup; do
    [ -d "$root" ] || continue
    if [ -w "$root" ]; then
        ok "writable: $root"
        probe="$root/atl-probe-$$"
        if mkdir "$probe" 2>/dev/null; then
            ok "  can mkdir a child cgroup"
            if [ -w "$root/cgroup.subtree_control" ] &&
               printf '+memory' > "$root/cgroup.subtree_control" 2>/dev/null; then
                ok "  can enable the memory controller in the subtree"
            else
                case " $(cat "$root/cgroup.controllers" 2>/dev/null) " in
                  *" memory "*) ok "  memory already delegated into the subtree" ;;
                  *)            no "  CANNOT enable the memory controller here" ;;
                esac
            fi
            [ -e "$probe/memory.max" ] && ok "  memory.max exists in the child" \
                                       || no "  no memory.max in the child -- controller not delegated"
            [ -e "$probe/memory.swap.max" ] && ok "  memory.swap.max exists" \
                                            || no "  no memory.swap.max (swap accounting off?)"
            # The decisive test: migration needs write access to the COMMON
            # ANCESTOR of source and destination, not just to the destination.
            if [ -w "$probe/cgroup.procs" ] && ( echo $$ > "$probe/cgroup.procs" ) 2>/dev/null; then
                ok "  CAN MOVE A PROCESS IN -- strategy 'direct' will work"
                echo $$ > "$mydir/cgroup.procs" 2>/dev/null   # move back out
            else
                no "  cannot move a process in (delegation boundary) -- 'direct' unusable"
            fi
            rmdir "$probe" 2>/dev/null
        else
            no "  cannot mkdir under it"
        fi
    else
        no "not writable: $root"
    fi
done

# Mechanism 2: let the user's systemd manager place the process for us.
printf '\n  -- mechanism 2: systemd-run --user (the fallback) --\n'
if have systemd-run; then
    ok "systemd-run present"
    if systemd-run --user --scope -q -p MemoryMax=64M -- true 2>/tmp/atl-sdr.$$; then
        ok "CAN CREATE A LIMITED USER SCOPE -- strategy 'systemd' will work"
    else
        no "cannot create a limited user scope:"
        sed 's/^/         /' /tmp/atl-sdr.$$ 2>/dev/null | head -4
    fi
    rm -f /tmp/atl-sdr.$$
    have loginctl && info "$(loginctl show-user "$(id -un)" -p Linger 2>/dev/null || echo 'Linger=unknown')"
    have systemctl && info "user manager: $(systemctl is-active "user@$(id -u).service" 2>/dev/null || echo 'not active')"
else
    no "no systemd-run -- this mechanism is unavailable"
fi

say "What this kernel offers that WSL2 did NOT  -- may rescue H3"
if [ -r /proc/pressure/memory ]; then
    ok "PSI available (CONFIG_PSI=y): $(head -1 /proc/pressure/memory)"
    info "-> reclaim pressure can be read directly, not inferred from memory.stat"
else
    no "no /proc/pressure/memory -- same PSI gap as WSL2"
fi
if [ -r /sys/kernel/btf/vmlinux ]; then
    ok "BTF present -> CO-RE eBPF is possible"
else
    no "no /sys/kernel/btf/vmlinux -- portable eBPF will not load"
fi
for t in bpftrace bpftool perf; do
    have "$t" && ok "$t -> $(command -v $t)" || no "$t not installed"
done
if have perf; then
    p=$(cat /proc/sys/kernel/perf_event_paranoid 2>/dev/null)
    info "perf_event_paranoid=$p  (<=2 lets an unprivileged user count events)"
fi
thp=/sys/kernel/mm/transparent_hugepage/enabled
[ -r $thp ] && info "transparent hugepages: $(cat $thp)"

say "Toolchain"
for t in gcc clang cmake ninja make python3 git rsync; do
    if have "$t"; then ok "$t  $($t --version 2>/dev/null | head -1)"; else no "$t MISSING"; fi
done
if have python3; then
    python3 -c 'import sys; print("         python %d.%d  (need >= 3.10)" % sys.version_info[:2])'
fi
printf '  module system: '
if command -v module >/dev/null 2>&1 || [ -n "$MODULESHOME" ] || [ -n "$LMOD_CMD" ]; then
    printf 'present (%s)\n' "${LMOD_CMD:-environment-modules}"
    info "look for newer toolchains and allocators with:"
    info "  module avail 2>&1 | tr ' ' '\\n' | grep -iE 'gcc|cmake|python|jemalloc|tcmalloc|gperf|mimalloc'"
else
    printf 'none\n'
fi

say "Allocators under test"
for a in jemalloc tcmalloc mimalloc; do
    hit=$(ldconfig -p 2>/dev/null | grep -i "lib$a" | head -2)
    if [ -n "$hit" ]; then ok "$a:"; printf '%s\n' "$hit" | sed 's/^/         /'
    else no "$a not in the loader cache -- must be built into \$HOME or module-loaded"; fi
done
# The orchestrator looks only in fixed system directories, so a $HOME build is
# invisible to it until the search path is made configurable.
for d in $(printf '%s' "${ATL_ALLOCATOR_PATH:-}:${LD_LIBRARY_PATH:-}" | tr : ' '); do
    [ -d "$d" ] && ls "$d" 2>/dev/null | grep -qiE 'lib(jemalloc|tcmalloc|mimalloc)' && \
        info "allocators also present in $d -- needs the SEARCH_PATHS change in setup_cluster.md"
done
info "glibc: $(getconf GNU_LIBC_VERSION 2>/dev/null || echo 'unknown') (built in, needs nothing)"

say "Containers  -- a possible route to a memory limit"
for c in podman docker apptainer singularity; do
    have "$c" && ok "$c  $($c --version 2>/dev/null | head -1)" || no "$c not available"
done

say "Space  -- results/ is ~145 MB of JSON and a pilot adds more"
have df && df -h "$HOME" 2>/dev/null | sed 's/^/         /'
[ -n "$SCRATCH" ] && info "\$SCRATCH=$SCRATCH"
have quota && quota -s 2>/dev/null | head -5 | sed 's/^/         /'

say "Verdict"
printf '  Read the two mechanism blocks above. The campaign can measure the\n'
printf '  pressure axis if EITHER said "will work". If neither did, the\n'
printf '  fallbacks are in scripts/setup_cluster.md, Phase 3.\n'
