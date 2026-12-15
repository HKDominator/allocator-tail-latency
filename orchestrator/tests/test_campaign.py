"""Tests for campaign expansion and run construction.

The properties that matter here are methodological rather than mechanical.

A campaign must expand to a *crossed* design, because one of the hypotheses is
about an interaction between fragmentation and the memory limit, and a
one-factor-at-a-time sweep cannot estimate an interaction at all.

Execution order must be randomised but reproducible. Running in nested-loop
order confounds every factor with time -- the machine warms up, background work
comes and goes -- so the last allocator measured is measured under different
conditions from the first.

And the LD_PRELOAD order must put the interposer in front of the allocator.
Reversed, every allocator binds mmap straight to libc and page-return
attribution is silently empty for the whole campaign.
"""

import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from atl import runner  # noqa: E402
from atl.campaign import Campaign  # noqa: E402

CONFIG = {
    "name": "unit",
    "seed": 99,
    "repetitions": 2,
    "workload": {"live_mb": 128, "duration_ms": 1000, "warmup_ms": 200},
    "experiments": [
        {
            "id": "E0",
            "allocators": ["glibc", "jemalloc"],
            "mu": [None],
            "frag_intensity": [None],
            "threads": [4],
        },
        {
            "id": "E2",
            "allocators": ["glibc", "jemalloc"],
            "mu": [1.5, 1.1],
            "frag_intensity": [0.0, 1.0],
            "threads": [4],
        },
    ],
}


def make_campaign(cfg=None, output="out"):
    cfg = cfg or CONFIG
    tmp = tempfile.mkdtemp()
    path = Path(tmp) / "campaign.json"
    path.write_text(json.dumps(cfg), encoding="utf-8")
    return Campaign.from_file(path, Path(tmp) / output)


class TestExpansion(unittest.TestCase):
    def test_cells_are_the_full_cross_product(self):
        camp = make_campaign()
        cells = camp.cells()
        # E0: 2 allocators. E2: 2 allocators x 2 limits x 2 intensities = 8.
        self.assertEqual(len(cells), 2 + 8)

    def test_the_design_is_crossed_not_one_factor_at_a_time(self):
        """Every (limit, fragmentation) combination must be present.

        If any cell of the grid were missing, the fragmentation-by-limit
        interaction could not be estimated, and that interaction is the whole
        content of one of the hypotheses.
        """
        camp = make_campaign()
        combos = {
            (c.mu, c.frag_intensity)
            for c in camp.cells()
            if c.experiment == "E2" and c.allocator == "glibc"
        }
        self.assertEqual(combos, {(1.5, 0.0), (1.5, 1.0), (1.1, 0.0), (1.1, 1.0)})

    def test_repetitions_multiply_the_cells(self):
        camp = make_campaign()
        self.assertEqual(len(camp.specs()), len(camp.cells()) * camp.repetitions)

    def test_impossible_cells_are_dropped(self):
        """One thread cannot free across threads."""
        cfg = json.loads(json.dumps(CONFIG))
        cfg["experiments"] = [
            {
                "id": "E3",
                "allocators": ["glibc"],
                "threads": [1, 4],
                "cross_thread_free": [0.0, 0.5],
            }
        ]
        camp = make_campaign(cfg)
        cells = camp.cells()
        self.assertEqual(len(cells), 3)
        self.assertFalse(any(c.threads == 1 and c.cross_thread_free > 0 for c in cells))


class TestLimits(unittest.TestCase):
    def test_the_limit_is_a_multiple_of_the_live_target(self):
        """The pressure axis is normalised, not absolute.

        One point on the axis has to mean the same thing for allocators whose
        footprints differ, which an absolute byte limit would not.
        """
        camp = make_campaign()
        live = 128 << 20
        for spec in camp.specs():
            if "mu1_5" in spec.run_id:
                self.assertEqual(spec.limit_bytes, int(live * 1.5))
            elif "mu1_1" in spec.run_id:
                self.assertEqual(spec.limit_bytes, int(live * 1.1))
            elif "muinf" in spec.run_id:
                self.assertIsNone(spec.limit_bytes)

    def test_every_run_is_told_what_to_expect(self):
        """A preload that silently failed must not produce a recorded run."""
        camp = make_campaign()
        for spec in camp.specs():
            argv = runner.harness_argv("atl-harness", spec)
            self.assertIn("--expect-allocator", argv)
            self.assertEqual(argv[argv.index("--expect-allocator") + 1], spec.allocator)
            if spec.limit_bytes is not None:
                self.assertIn("--expect-limit", argv)
                self.assertEqual(
                    argv[argv.index("--expect-limit") + 1], str(spec.limit_bytes)
                )


class TestOrdering(unittest.TestCase):
    def test_order_is_randomised(self):
        """Nested-loop order would confound every factor with time."""
        camp = make_campaign()
        specs = camp.specs()
        allocators = [s.allocator for s in specs]
        # A nested-loop expansion would put all of one allocator first.
        first_half = set(allocators[: len(allocators) // 2])
        self.assertGreater(len(first_half), 1, "execution order looks sequential")

    def test_order_is_reproducible_from_the_seed(self):
        a = [s.run_id for s in make_campaign().specs()]
        b = [s.run_id for s in make_campaign().specs()]
        self.assertEqual(a, b)

    def test_a_different_seed_gives_a_different_order(self):
        cfg = json.loads(json.dumps(CONFIG))
        cfg["seed"] = 12345
        a = [s.run_id for s in make_campaign().specs()]
        b = [s.run_id for s in make_campaign(cfg).specs()]
        self.assertNotEqual(a, b)
        self.assertEqual(sorted(a), sorted(b), "the set of runs changed, not just the order")

    def test_repetitions_use_different_seeds(self):
        """Repetitions are independent draws of the workload, not the same
        workload timed twice."""
        camp = make_campaign()
        seeds = {}
        for spec in camp.specs():
            seed = spec.harness_args[spec.harness_args.index("--seed") + 1]
            seeds.setdefault(spec.run_id.rsplit("-r", 1)[0], set()).add(seed)
        for cell, values in seeds.items():
            self.assertEqual(len(values), camp.repetitions, cell)


class TestEnvironment(unittest.TestCase):
    def test_interposer_precedes_the_allocator_in_ld_preload(self):
        """Order decides which definition of mmap wins.

        With the allocator first, its own mmap calls bind straight to libc and
        page-return attribution is silently empty for every run.
        """
        lib = runner.find_allocator_library("jemalloc")
        if lib is None:
            self.skipTest("jemalloc is not installed on this machine")

        env = runner.build_environment("jemalloc", "/tmp/libatl_preload.so")
        preload = env["LD_PRELOAD"].split(":")
        self.assertEqual(preload[0], "/tmp/libatl_preload.so")
        self.assertEqual(preload[1], lib)

    def test_glibc_preloads_only_the_interposer(self):
        env = runner.build_environment("glibc", "/tmp/libatl_preload.so")
        self.assertEqual(env["LD_PRELOAD"], "/tmp/libatl_preload.so")

    def test_no_interposer_means_no_preload_for_glibc(self):
        env = runner.build_environment("glibc", None)
        self.assertNotIn("LD_PRELOAD", env)

    def test_a_missing_allocator_is_refused_not_silently_skipped(self):
        if runner.find_allocator_library("jemalloc") is not None:
            self.skipTest("jemalloc is installed, so this path cannot be exercised")
        with self.assertRaises(runner.RunnerError):
            runner.build_environment("jemalloc", None)

    def test_tuning_variables_are_cleared(self):
        """Allocators must run at their shipped defaults unless a cell says
        otherwise, since separating design from configuration depends on
        knowing the defaults were in force."""
        import os

        os.environ["MALLOC_ARENA_MAX"] = "1"
        try:
            env = runner.build_environment("glibc", None)
            self.assertNotIn("MALLOC_ARENA_MAX", env)
        finally:
            os.environ.pop("MALLOC_ARENA_MAX", None)

    def test_a_library_override_takes_precedence(self):
        import os

        with tempfile.TemporaryDirectory() as tmp:
            lib = Path(tmp) / "libmimalloc.so.2"
            lib.write_bytes(b"")
            os.environ["ATL_MIMALLOC_LIB"] = str(lib)
            try:
                self.assertEqual(runner.find_allocator_library("mimalloc"),
                                 str(lib.resolve()))
                env = runner.build_environment("mimalloc", None)
                self.assertEqual(env["LD_PRELOAD"], str(lib.resolve()))
            finally:
                os.environ.pop("ATL_MIMALLOC_LIB", None)

    def test_a_missing_override_is_refused_not_ignored(self):
        """Falling back to the system copy would record the wrong version
        under the right name."""
        import os

        os.environ["ATL_MIMALLOC_LIB"] = "/nonexistent/libmimalloc.so.2"
        try:
            with self.assertRaises(runner.RunnerError):
                runner.find_allocator_library("mimalloc")
        finally:
            os.environ.pop("ATL_MIMALLOC_LIB", None)

    def test_unknown_allocator_is_rejected(self):
        with self.assertRaises(runner.RunnerError):
            runner.find_allocator_library("nonesuch")


class TestCommandConstruction(unittest.TestCase):
    def test_limit_requires_a_mechanism(self):
        camp = make_campaign()
        limited = next(s for s in camp.specs() if s.limit_bytes is not None)
        with self.assertRaises(runner.RunnerError):
            runner.build_command("atl-harness", limited, None)

    def test_limited_runs_join_the_cgroup_before_exec(self):
        """The harness must be inside the cgroup from its first instruction.

        Joining after start-up would charge the harness's own initial
        allocations to the parent, so the limit would be constraining a
        slightly different process than the one the record describes. `exec`
        matters too: without it the shell stays resident in the cgroup and its
        memory counts against the limit.
        """
        camp = make_campaign()
        limited = next(s for s in camp.specs() if s.limit_bytes is not None)
        cmd = runner.build_command(
            "atl-harness", limited, runner.DIRECT, cgroup_path=Path("/cg/atl-x")
        )
        self.assertEqual(cmd[:2], ["sh", "-c"])
        script = cmd[2]
        self.assertIn("/cg/atl-x/cgroup.procs", script)
        self.assertIn("exec atl-harness", script)
        # The pid is written before the harness starts, not after.
        self.assertLess(script.index("cgroup.procs"), script.index("exec"))

    def test_unlimited_runs_execute_the_harness_directly(self):
        camp = make_campaign()
        free = next(s for s in camp.specs() if s.limit_bytes is None)
        cmd = runner.build_command("atl-harness", free, runner.DIRECT)
        self.assertEqual(cmd[0], "atl-harness")
        self.assertNotIn("sh", cmd)

    def test_arguments_are_quoted_for_the_shell(self):
        """Labels contain spaces and '=', and must survive the shell wrapper."""
        spec = runner.RunSpec(
            run_id="x",
            allocator="glibc",
            out_path=Path("/tmp/x.json"),
            limit_bytes=1024,
            label="E2 glibc mu=1.1 frag=0; rm -rf /",
        )
        cmd = runner.build_command(
            "atl-harness", spec, runner.DIRECT, cgroup_path=Path("/cg/atl-x")
        )
        script = cmd[2]
        # The label is a single quoted argument, not several words and not a
        # second command.
        self.assertIn("'E2 glibc mu=1.1 frag=0; rm -rf /'", script)


if __name__ == "__main__":
    unittest.main()
