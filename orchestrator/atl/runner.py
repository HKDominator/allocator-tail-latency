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
import shlex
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


#: Where an unprivileged user may create cgroups of its own.
#:
#: systemd delegates this subtree to the logged-in user, which is what makes
#: the whole campaign runnable without root. ``systemd-run --user`` would be
#: the conventional way in, but it needs a session D-Bus, and a campaign
#: launched from a non-interactive shell -- which is how an unattended run
#: starts -- has none. Writing the cgroup files directly needs nothing but the
#: delegation itself, so it works from any shell.
def delegated_cgroup_root() -> Path | None:
    """The delegated subtree this user can create cgroups in, if any."""
    candidates = [
        Path(f"/sys/fs/cgroup/user.slice/user-{os.getuid()}.slice"
             f"/user@{os.getuid()}.service"),
        Path("/sys/fs/cgroup"),  # a container often runs as cgroup root
    ]
    for root in candidates:
        if root.is_dir() and os.access(root, os.W_OK):
            return root
    return None


#: How a run gets its memory limit. There are two mechanisms and they fail in
#: different circumstances, so both are supported and the usable one is chosen
#: at start-up rather than assumed.
DIRECT = "direct"       # create the cgroup ourselves and join it
SYSTEMD = "systemd"     # ask the user's systemd manager to create a scope


def own_cgroup_path() -> Path | None:
    """The cgroup this process is in, as a filesystem path."""
    try:
        for line in Path("/proc/self/cgroup").read_text().splitlines():
            if line.startswith("0::"):
                return Path("/sys/fs/cgroup") / line[3:].lstrip("/")
    except OSError:
        pass
    return None


def can_join_directly(root: Path) -> bool:
    """Whether this process could actually move itself into a cgroup under
    ``root``.

    Being able to *create* the cgroup is not enough. Moving a process between
    cgroups also requires write access to the **common ancestor** of the source
    and the destination, which is cgroup v2's delegation rule. A shell that
    starts outside the delegated subtree -- every WSL invocation lands in
    /init.scope, for instance -- fails that check even though the destination
    directory is writable, and the write comes back EIO with no explanation.

    Rather than discover that on the first limited run of a campaign, it is
    tested here by looking at where this process actually sits.
    """
    mine = own_cgroup_path()
    if mine is None:
        return False
    try:
        mine.relative_to(root)
        return True
    except ValueError:
        return False


def _user_bus_env() -> dict[str, str]:
    """Environment a non-interactive shell needs to reach the user's systemd.

    An unattended campaign starts without a login session, so these are not set
    and systemd-run reports 'Failed to connect to bus'. The socket still exists
    whenever the user manager is running.
    """
    uid = os.getuid()
    return {
        "XDG_RUNTIME_DIR": f"/run/user/{uid}",
        "DBUS_SESSION_BUS_ADDRESS": f"unix:path=/run/user/{uid}/bus",
    }


def systemd_run_available() -> bool:
    if shutil.which("systemd-run") is None:
        return False
    env = dict(os.environ)
    env.update(_user_bus_env())
    probe = subprocess.run(
        ["systemd-run", "--user", "--scope", "-q", "-p", "MemoryMax=64M", "--", "true"],
        capture_output=True,
        text=True,
        env=env,
    )
    return probe.returncode == 0


def memory_limit_strategy() -> tuple[str | None, str]:
    """Which mechanism, if any, can enforce a memory limit here.

    Returns ``(strategy, explanation)``. The explanation is carried into the
    campaign log, because a campaign that silently ran every cell unlimited
    would produce a complete-looking set of results describing nothing.
    """
    controllers_file = Path("/sys/fs/cgroup/cgroup.controllers")
    if not controllers_file.exists():
        return None, (
            "cgroup v2 is not the unified hierarchy here. On WSL add "
            "kernelCommandLine=cgroup_no_v1=all to .wslconfig and run "
            "wsl --shutdown. See scripts/setup_environment.md."
        )

    controllers = controllers_file.read_text().split()
    if "memory" not in controllers:
        return None, (
            "the cgroup v2 memory controller is not available "
            f"(controllers: {' '.join(controllers) or 'none'})"
        )

    root = delegated_cgroup_root()
    if root is not None and can_join_directly(root):
        # Enabling the controller in the parent is a separate permission from
        # creating the directory, and can fail on its own.
        subtree = root / "cgroup.subtree_control"
        try:
            if "memory" not in subtree.read_text().split():
                subtree.write_text("+memory")
            return DIRECT, f"cgroup v2 limits set directly under {root}"
        except OSError as exc:
            return None, f"cannot enable the memory controller under {root}: {exc}"

    # The delegated subtree exists but this process is outside it, so it cannot
    # migrate in. systemd can still place a new process there on our behalf,
    # because the manager does the placement itself rather than migrating an
    # existing process across a delegation boundary.
    if systemd_run_available():
        return SYSTEMD, "cgroup v2 limits via systemd-run --user"

    detail = "the user systemd manager is not running"
    if root is not None:
        detail = (
            f"this process is in {own_cgroup_path()}, outside the delegated "
            f"subtree {root}, so it cannot move itself into a limited cgroup; "
            "and the user systemd manager, which could place it there, is not "
            "running. Enable it once with: sudo loginctl enable-linger $USER"
        )
    return None, f"no way to enforce a memory limit: {detail}"


def memory_limit_supported() -> tuple[bool, str]:
    strategy, why = memory_limit_strategy()
    return strategy is not None, why


class CgroupLimit:
    """A cgroup created for one run and removed afterwards.

    Scoped to a single run on purpose. A cgroup reused across runs would carry
    its predecessor's ``memory.events`` counters and high-water marks, and the
    record would then report that a limit bound during a run in which it did
    not.
    """

    def __init__(self, name: str, limit_bytes: int):
        root = delegated_cgroup_root()
        if root is None:
            raise RunnerError("no delegated cgroup subtree available")
        self.path = root / f"atl-{name}"
        self.limit_bytes = limit_bytes

    def __enter__(self) -> "CgroupLimit":
        self.path.mkdir(parents=True, exist_ok=True)
        try:
            (self.path / "memory.max").write_text(str(self.limit_bytes))
            # Without this the limit turns into "pages go to swap", which is a
            # different experiment with a far longer tail.
            swap = self.path / "memory.swap.max"
            if swap.exists():
                swap.write_text("0")
        except OSError as exc:
            self._remove()
            raise RunnerError(f"cannot apply a memory limit at {self.path}: {exc}")
        return self

    def __exit__(self, *exc_info) -> None:
        self._remove()

    def _remove(self) -> None:
        # rmdir only succeeds once the cgroup is empty, which it is after the
        # child has exited. A failure here is not worth aborting a campaign
        # over; the directory is harmless and the next run uses a new name.
        try:
            self.path.rmdir()
        except OSError:
            pass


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


def harness_argv(harness: str | Path, spec: RunSpec) -> list[str]:
    argv = [
        str(harness),
        "--out", str(spec.out_path),
        "--run-id", spec.run_id,
        "--label", spec.label,
        # The harness refuses to record a run whose process is not actually
        # running the allocator that was asked for, or whose cgroup does not
        # report the limit that was asked for.
        "--expect-allocator", spec.allocator,
    ]
    if spec.limit_bytes is not None:
        argv += ["--expect-limit", str(spec.limit_bytes)]
    return argv + spec.harness_args


def build_command(
    harness: str | Path,
    spec: RunSpec,
    strategy: str | None,
    cgroup_path: Path | None = None,
) -> list[str]:
    """The command line for one run.

    An unlimited run executes the harness directly.

    A limited run under the ``direct`` strategy goes through a one-line shell
    that puts itself into the prepared cgroup and then execs the harness, so
    the harness is inside the limit from its first instruction -- including its
    own start-up allocations, which would otherwise be charged to the parent
    and leave the limit constraining a slightly different process than the one
    the record describes. ``exec`` matters too: without it the shell stays
    resident in the cgroup and its memory counts against the limit.

    Under the ``systemd`` strategy the user's systemd manager creates the scope
    and starts the process in it, so no migration happens at all. That is what
    makes it work from outside the delegated subtree, where the direct strategy
    cannot.
    """
    argv = harness_argv(harness, spec)

    if spec.limit_bytes is None:
        return argv

    if strategy == SYSTEMD:
        return [
            "systemd-run", "--user", "--scope", "-q",
            "-p", f"MemoryMax={spec.limit_bytes}",
            # Without this the limit turns into "pages go to swap", which is a
            # different experiment with a far longer tail.
            "-p", "MemorySwapMax=0",
            "--",
        ] + argv

    if strategy != DIRECT:
        raise RunnerError(
            "a memory limit was requested but no mechanism is available to "
            "apply it"
        )

    if cgroup_path is None:
        # Resolved lazily so dry runs and tests can render a command without
        # creating anything.
        root = delegated_cgroup_root()
        if root is None:
            raise RunnerError(
                "a memory limit was requested but no delegated cgroup subtree "
                "is available"
            )
        cgroup_path = root / f"atl-{spec.run_id}"

    quoted = " ".join(shlex.quote(a) for a in argv)
    return [
        "sh",
        "-c",
        f'echo $$ > {shlex.quote(str(cgroup_path / "cgroup.procs"))} && exec {quoted}',
    ]


def run_one(
    harness: str | Path,
    spec: RunSpec,
    interposer: str | Path | None,
    strategy: str | None,
    timeout: float = 900.0,
) -> RunOutcome:
    spec.out_path.parent.mkdir(parents=True, exist_ok=True)
    env = build_environment(spec.allocator, interposer, spec.env)
    if strategy == SYSTEMD:
        # An unattended campaign has no login session, so these are unset and
        # systemd-run reports only "Failed to connect to bus".
        env.update(_user_bus_env())

    def execute(cmd: list[str]) -> RunOutcome:
        try:
            proc = subprocess.run(
                cmd, env=env, capture_output=True, text=True, timeout=timeout
            )
            return RunOutcome(spec, proc.returncode, proc.stdout, proc.stderr, cmd)
        except subprocess.TimeoutExpired as exc:
            # A timeout under a tight limit usually means the run is
            # thrashing, which is informative. Reported as a distinct failure
            # rather than retried, because a retry would hide it.
            stdout = exc.stdout
            if isinstance(stdout, bytes):
                stdout = stdout.decode(errors="replace")
            return RunOutcome(
                spec, -1, stdout or "", f"timed out after {timeout:.0f}s", cmd
            )

    if spec.limit_bytes is None or strategy == SYSTEMD:
        return execute(build_command(harness, spec, strategy))

    # The cgroup exists only for the duration of this run, so its
    # memory.events counters describe this run and nothing else. A cgroup
    # reused across runs would carry its predecessor's counters and the record
    # would report that a limit bound during a run in which it did not.
    with CgroupLimit(spec.run_id, spec.limit_bytes) as limit:
        return execute(build_command(harness, spec, strategy, limit.path))
