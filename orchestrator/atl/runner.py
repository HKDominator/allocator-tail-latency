"""Launching one measured run.

Three things happen here that the harness deliberately does not do itself.

**The allocator is selected.** Each allocator is injected with LD_PRELOAD. The
interposer is listed *first*, so that the allocator's own calls to mmap,
munmap and madvise resolve to it rather than straight to libc -- preload order
decides which definition wins, and getting it backwards would silently disable
page-return attribution for every allocator at once.

**The memory limit is applied.** ``systemd-run --user --scope`` puts the run in
its own cgroup with MemoryMax set. Doing it from outside means the harness
never writes to a cgroup file on a thread that is also timing allocations, and
means no part of the campaign needs root. Swap is pinned to zero as well: with
swap available, "the limit was reached" turns into "pages went to disk", which
is a different experiment with a much longer tail.

**The result is verified.** The harness is told what allocator and what limit
to expect and exits non-zero if the process it finds itself in does not match.
A preload that silently failed would otherwise produce a clean, reproducible
run of the wrong allocator.

Standard library only.
"""

from __future__ import annotations

import os
import shutil
import subprocess
from dataclasses import dataclass, field
from pathlib import Path

#: Where each allocator's shared library is looked for. Several names per
#: allocator because distributions disagree: Ubuntu ships gperftools as
#: libtcmalloc_minimal.so.4 and, since the 64-bit time_t transition, under a
#: t64 package name.
ALLOCATOR_LIBRARIES = {
    "glibc": [],  # the built-in allocator: nothing to preload
    "jemalloc": ["libjemalloc.so.2", "libjemalloc.so"],
    "tcmalloc": [
        "libtcmalloc_minimal.so.4",
        "libtcmalloc.so.4",
        "libtcmalloc_minimal.so",
        "libtcmalloc.so",
    ],
    "mimalloc": ["libmimalloc.so.2.0", "libmimalloc.so.2", "libmimalloc.so"],
}

SEARCH_PATHS = [
    "/usr/lib/x86_64-linux-gnu",
    "/usr/lib64",
    "/usr/lib",
    "/usr/local/lib/x86_64-linux-gnu",
    "/usr/local/lib",
    "/lib/x86_64-linux-gnu",
]


class RunnerError(RuntimeError):
    pass


def find_allocator_library(name: str) -> str | None:
    """Locate an allocator's shared object, or None for glibc."""
    candidates = ALLOCATOR_LIBRARIES.get(name)
    if candidates is None:
        raise RunnerError(f"unknown allocator {name!r}")
    for soname in candidates:
        for directory in SEARCH_PATHS:
            path = Path(directory) / soname
            if path.exists():
                return str(path)
    return None


def available_allocators() -> dict[str, str | None]:
    """Which allocators this machine can actually run, and from where."""
    found = {"glibc": None}
    for name in ("jemalloc", "tcmalloc", "mimalloc"):
        lib = find_allocator_library(name)
        if lib:
            found[name] = lib
    return found


def systemd_run_available() -> bool:
    if shutil.which("systemd-run") is None:
        return False
    # Being installed is not the same as being usable: a user session without a
    # delegated cgroup cannot create a scope, and discovering that at the start
    # of a campaign is far better than at the end.
    probe = subprocess.run(
        ["systemd-run", "--user", "--scope", "-q", "--", "true"],
        capture_output=True,
        text=True,
    )
    return probe.returncode == 0


def memory_limit_supported() -> tuple[bool, str]:
    """Whether a memory limit can actually be enforced here.

    Returns ``(supported, explanation)``. The explanation is carried into the
    campaign log, because a campaign that silently ran every cell unlimited
    would produce a complete-looking set of results describing nothing.
    """
    if not Path("/sys/fs/cgroup/cgroup.controllers").exists():
        return False, (
            "cgroup v2 is not the unified hierarchy here. On WSL add "
            "kernelCommandLine=cgroup_no_v1=all to .wslconfig and run "
            "wsl --shutdown. See scripts/setup_cgroup2.md."
        )

    controllers = Path("/sys/fs/cgroup/cgroup.controllers").read_text().split()
    if "memory" not in controllers:
        return False, (
            "the cgroup v2 memory controller is not available "
            f"(controllers: {' '.join(controllers) or 'none'})"
        )

    if not systemd_run_available():
        return False, "systemd-run --user --scope cannot create a scope here"

    return True, "cgroup v2 memory controller available via systemd-run --user"


@dataclass
class RunSpec:
    """One cell of the campaign."""

    run_id: str
    allocator: str
    out_path: Path
    limit_bytes: int | None = None
    label: str = ""
    harness_args: list[str] = field(default_factory=list)
    #: Allocator tuning for this cell, e.g. {"MALLOC_CONF": "dirty_decay_ms:0"}.
    #: Separating design from configuration means being able to change one
    #: allocator's policy without changing anything else about the run.
    env: dict[str, str] = field(default_factory=dict)

    def describe(self) -> str:
        limit = (
            f"{self.limit_bytes / (1 << 20):.0f} MB"
            if self.limit_bytes
            else "no limit"
        )
        return f"{self.run_id} [{self.allocator}, {limit}]"


@dataclass
class RunOutcome:
    spec: RunSpec
    returncode: int
    stdout: str
    stderr: str
    command: list[str]

    @property
    def ok(self) -> bool:
        return self.returncode == 0

    @property
    def record_written(self) -> bool:
        return self.spec.out_path.exists()


def build_environment(
    allocator: str,
    interposer: str | Path | None,
    extra_env: dict[str, str] | None = None,
) -> dict[str, str]:
    env = dict(os.environ)

    preloads: list[str] = []
    # The interposer goes first so that the allocator's own mmap, munmap and
    # madvise calls resolve to it. Reversed, the allocator would bind straight
    # to libc and page-return attribution would be silently empty.
    if interposer:
        preloads.append(str(interposer))

    lib = find_allocator_library(allocator)
    if lib:
        preloads.append(lib)
    elif allocator != "glibc":
        raise RunnerError(
            f"{allocator} is not installed. See scripts/setup_environment.md."
        )

    if preloads:
        env["LD_PRELOAD"] = ":".join(preloads)
    else:
        env.pop("LD_PRELOAD", None)

    # Keep the allocators at their shipped defaults unless a cell says
    # otherwise: separating design from configuration is one of the questions,
    # and that requires knowing the defaults were in force.
    for var in ("MALLOC_ARENA_MAX", "MALLOC_TRIM_THRESHOLD_", "MALLOC_MMAP_THRESHOLD_"):
        env.pop(var, None)

    # Applied last, so a cell that deliberately tunes an allocator overrides
    # the defaults cleared above rather than being overridden by them.
    if extra_env:
        env.update(extra_env)
    return env


def build_command(
    harness: str | Path,
    spec: RunSpec,
    use_systemd: bool,
) -> list[str]:
    cmd: list[str] = []

    if spec.limit_bytes is not None:
        if not use_systemd:
            raise RunnerError(
                "a memory limit was requested but no mechanism is available "
                "to apply it"
            )
        cmd += [
            "systemd-run",
            "--user",
            "--scope",
            "-q",
            "-p",
            f"MemoryMax={spec.limit_bytes}",
            # Without this the limit turns into "pages go to swap", which is a
            # different experiment with a much longer tail.
            "-p",
            "MemorySwapMax=0",
            "--",
        ]

    cmd += [
        str(harness),
        "--out",
        str(spec.out_path),
        "--run-id",
        spec.run_id,
        "--label",
        spec.label,
        "--expect-allocator",
        spec.allocator,
    ]
    if spec.limit_bytes is not None:
        cmd += ["--expect-limit", str(spec.limit_bytes)]
    cmd += spec.harness_args
    return cmd


def run_one(
    harness: str | Path,
    spec: RunSpec,
    interposer: str | Path | None,
    use_systemd: bool,
    timeout: float = 900.0,
) -> RunOutcome:
    spec.out_path.parent.mkdir(parents=True, exist_ok=True)

    cmd = build_command(harness, spec, use_systemd)
    env = build_environment(spec.allocator, interposer, spec.env)

    try:
        proc = subprocess.run(
            cmd,
            env=env,
            capture_output=True,
            text=True,
            timeout=timeout,
        )
        return RunOutcome(spec, proc.returncode, proc.stdout, proc.stderr, cmd)
    except subprocess.TimeoutExpired as exc:
        # A timeout under a tight limit usually means the run is thrashing,
        # which is informative. It is reported as a distinct failure rather
        # than being retried.
        return RunOutcome(
            spec,
            -1,
            exc.stdout.decode() if isinstance(exc.stdout, bytes) else (exc.stdout or ""),
            f"timed out after {timeout:.0f}s",
            cmd,
        )
