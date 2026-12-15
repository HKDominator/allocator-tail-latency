"""Tests for the analysis.

These check the statistics that the report's claims rest on, against cases
where the right answer is known by construction: an ordering that is preserved,
an ordering that is reversed, a tail that separates allocators the mean cannot,
and an outlier set whose mechanism breakdown is known in advance.

The cases that get the most attention are the ones where a plausible-looking
implementation would quietly produce a wrong number that nobody could catch by
reading the output: a rank correlation that treats ties as disagreements, an
attribution that assigns multi-mechanism events to whichever mechanism is
checked first, and an interval estimate quoted from three data points.
"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from atl import analyze  # noqa: E402
from atl.record import Record  # noqa: E402
from tests.test_histogram import synthetic  # noqa: E402


def make_record(
    allocator="glibc",
    values=(100,) * 1000,
    mu=None,
    live_mb=256,
    frag=None,
    threads=4,
    outliers=(),
    dropped=0,
    interposer_effective=True,
    ops_total=1000,
    elapsed_ns=1_000_000_000,
    rss_kb=100_000,
    wall_s=None,
):
    """A Record with just enough structure for the analysis to work on."""
    live_bytes = live_mb << 20
    started = 1_700_000_000_000_000_000
    wall_ns = int((wall_s if wall_s is not None else elapsed_ns / 1e9 + 0.5) * 1e9)
    raw = {
        "schema": "atl-runrecord-1",
        "run_id": f"{allocator}-test",
        "usable": True,
        "started_realtime_ns": started,
        "finished_realtime_ns": started + wall_ns,
        "allocator": {"name": allocator, "version": "1.0"},
        "interposer": {"available": True, "effective": interposer_effective},
        "cgroup": {
            "version": "v2",
            "limit_bytes": None if mu is None else int(live_bytes * mu),
        },
        "workload": {
            "threads": threads,
            "live_target_bytes": live_bytes,
            "cross_thread_free_fraction": 0.0,
        },
        "precondition": {
            "intensity": frag if frag is not None else 0.0,
            "retain_fraction": 0.5 if frag is not None else 0.0,
        },
        "memory_after": {"vm_hwm_kb": rss_kb},
        "result": {
            "ops_total": ops_total,
            "elapsed_ns": elapsed_ns,
            "allocation_failures": 0,
            "outliers": {"events": list(outliers), "dropped": dropped},
        },
        "cgroup_delta": {},
        "vmstat_delta": {},
    }
    rec = Record(path=Path("memory"), raw=raw)
    rec.histograms["malloc"] = synthetic(list(values))
    return rec


class TestKendallTau(unittest.TestCase):
    def test_identical_orderings(self):
        self.assertAlmostEqual(analyze.kendall_tau_b([1, 2, 3, 4], [1, 2, 3, 4]), 1.0)

    def test_reversed_orderings(self):
        self.assertAlmostEqual(analyze.kendall_tau_b([1, 2, 3, 4], [4, 3, 2, 1]), -1.0)

    def test_scale_does_not_matter_only_order(self):
        # tau is about order, which is exactly why it is the right statistic
        # for the rank-stability claim.
        self.assertAlmostEqual(
            analyze.kendall_tau_b([1, 2, 3], [10, 2000, 300000]), 1.0
        )

    def test_ties_are_not_counted_as_disagreement(self):
        """tau-b, not tau-a.

        Bucketed percentiles produce ties. Under tau-a a tie is neither
        concordant nor discordant but still inflates the denominator, which
        drags the coefficient toward zero and would make a perfectly stable
        ordering look unstable.
        """
        tau = analyze.kendall_tau_b([1, 1, 2], [5, 5, 9])
        self.assertAlmostEqual(tau, 1.0)

    def test_undefined_cases_return_none(self):
        self.assertIsNone(analyze.kendall_tau_b([1], [1]))
        self.assertIsNone(analyze.kendall_tau_b([1, 2], [1, 2, 3]))
        # Every value tied on one side: the coefficient has no meaning.
        self.assertIsNone(analyze.kendall_tau_b([1, 1, 1], [1, 2, 3]))


class TestRankComparison(unittest.TestCase):
    def test_stable_ordering_reports_no_swaps(self):
        baseline = {"a": 10, "b": 20, "c": 30}
        constrained = {"a": 100, "b": 300, "c": 900}
        cmp = analyze.compare_rankings(baseline, constrained)
        self.assertFalse(cmp.order_changed)
        self.assertAlmostEqual(cmp.tau, 1.0)

    def test_swapped_pair_is_identified_by_name(self):
        baseline = {"jemalloc": 10, "tcmalloc": 20, "mimalloc": 30}
        # tcmalloc and mimalloc trade places under pressure.
        constrained = {"jemalloc": 100, "tcmalloc": 900, "mimalloc": 300}
        cmp = analyze.compare_rankings(baseline, constrained)
        self.assertTrue(cmp.order_changed)
        self.assertIn(("mimalloc", "tcmalloc"), [tuple(sorted(p)) for p in cmp.swapped_pairs])
        self.assertIn("order reversed", cmp.describe())

    def test_only_shared_allocators_are_compared(self):
        cmp = analyze.compare_rankings({"a": 1, "b": 2}, {"b": 2, "c": 3})
        self.assertEqual(cmp.allocators, ["b"])
        self.assertIsNone(cmp.tau)


class TestSpread(unittest.TestCase):
    def test_three_repetitions_get_a_range_not_an_interval(self):
        """Three points cannot support an interval estimate.

        Quoting one would be a more precise-looking claim than the data can
        carry, so the observed range is reported instead and the reason is
        attached to it.
        """
        s = analyze.summarise([100, 120, 110])
        self.assertIsNone(s.interval)
        self.assertIn("3 repetitions", s.interval_note)
        self.assertEqual(s.minimum, 100)
        self.assertEqual(s.maximum, 120)
        self.assertEqual(s.median, 110)
        self.assertAlmostEqual(s.relative_range, 20 / 110)

    def test_enough_repetitions_get_an_interval(self):
        s = analyze.summarise([100, 110, 105, 115, 108, 102])
        self.assertIsNotNone(s.interval)
        lo, hi = s.interval
        self.assertLessEqual(lo, s.median)
        self.assertGreaterEqual(hi, s.median)
        self.assertIn("bootstrap", s.interval_note)

    def test_no_repetitions(self):
        s = analyze.summarise([])
        self.assertEqual(s.n, 0)
        self.assertIsNone(s.interval)

    def test_bootstrap_is_deterministic(self):
        values = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0]
        a = analyze.bootstrap_interval(values, seed=42)
        b = analyze.bootstrap_interval(values, seed=42)
        self.assertEqual(a, b)


class TestDivergence(unittest.TestCase):
    def test_tail_separates_where_the_mean_does_not(self):
        """The shape H1 predicts.

        Two allocators with near-identical bodies and very different tails. The
        mean barely separates them; the tail separates them by an order of
        magnitude. The ratio of those two spreads is the quantity H1 is about.
        """
        # The slow samples have to be more than 0.1% of the run, or p99.9 lands
        # in the body for both allocators and the two look identical. 0.2% at
        # 20 us is enough to separate them at the tail while leaving the means
        # within a factor of 1.4 -- which is exactly the regime H1 describes.
        good = [100] * 9980 + [200] * 20
        bad = [100] * 9980 + [20_000] * 20

        cells = [
            analyze.Cell(key=("a",), records=[make_record("good", good)]),
            analyze.Cell(key=("b",), records=[make_record("bad", bad)]),
        ]
        d = analyze.divergence_at(cells, quantile=0.999)
        self.assertIsNotNone(d)
        self.assertEqual(d.best_allocator, "good")
        self.assertEqual(d.worst_allocator, "bad")
        self.assertGreater(d.tail_spread, 100)
        self.assertLess(d.mean_spread, 1.5)
        self.assertGreater(d.ratio, 50)

    def test_identical_allocators_do_not_diverge(self):
        same = [100] * 1000
        cells = [
            analyze.Cell(key=("a",), records=[make_record("a", same)]),
            analyze.Cell(key=("b",), records=[make_record("b", same)]),
        ]
        d = analyze.divergence_at(cells)
        self.assertAlmostEqual(d.tail_spread, 1.0)
        self.assertAlmostEqual(d.mean_spread, 1.0)

    def test_one_allocator_cannot_diverge(self):
        cells = [analyze.Cell(key=("a",), records=[make_record("a")])]
        self.assertIsNone(analyze.divergence_at(cells))

    def test_two_cells_for_one_allocator_are_refused(self):
        """Keeping whichever came last compares arbitrary configurations."""
        cells = [
            analyze.Cell(key=("a", 1), records=[make_record("a")]),
            analyze.Cell(key=("a", 2), records=[make_record("a", threads=8)]),
            analyze.Cell(key=("b",), records=[make_record("b")]),
        ]
        with self.assertRaises(ValueError):
            analyze.divergence_at(cells)


class TestHeadlineSelection(unittest.TestCase):
    @staticmethod
    def cells_of(*records):
        return list(analyze.group_cells(records).values())

    def test_only_the_like_for_like_cell_is_kept(self):
        xfree = make_record("a", threads=4)
        xfree.raw["workload"]["cross_thread_free_fraction"] = 0.3
        tuned = make_record("a", mu=0.9)
        tuned.raw["allocator"]["tuning"] = {"MALLOC_CONF": "dirty_decay_ms:0"}
        cells = self.cells_of(
            make_record("a"),                   # the baseline
            make_record("a", threads=8),        # P3: threads
            xfree,                              # P3: cross-thread frees
            make_record("a", mu=0.9),           # P1
            make_record("a", mu=0.9, frag=1.0), # P2
            tuned,                              # P4
        )
        by_mu = analyze.headline_by_mu(cells)
        self.assertEqual(len(by_mu), 2)
        (limited,) = [m for m in by_mu if m is not None]
        self.assertAlmostEqual(limited, 0.9, places=6)
        self.assertEqual(len(by_mu[None]), 1)
        self.assertEqual(by_mu[None][0].threads, 4)
        self.assertEqual(by_mu[None][0].cross_thread_free, 0.0)
        self.assertEqual(len(by_mu[limited]), 1)
        self.assertIsNone(by_mu[limited][0].frag_intensity)
        self.assertFalse(by_mu[limited][0].tuning)

    def test_an_unrelated_variant_cannot_decide_the_spread(self):
        """The regression: at the unconstrained point, a P3 variant whose tail
        is far worse used to stand in for the allocator if it came last."""
        fast = [100] * 9990 + [200] * 10
        slow_variant = make_record("b", values=[100] * 9990 + [50_000] * 10,
                                   threads=8)
        cells = self.cells_of(
            make_record("a", values=fast),
            make_record("b", values=fast),
            slow_variant,
        )
        d = analyze.divergence_at(analyze.headline_by_mu(cells)[None])
        self.assertAlmostEqual(d.tail_spread, 1.0)


class TestAttribution(unittest.TestCase):
    def test_single_mechanism_events_are_attributed(self):
        """One event per mechanism, each matching exactly one.

        Written as a loop over MECHANISMS so that adding a mechanism to the
        model forces a corresponding event here, rather than silently leaving
        the new one untested. That is how preemption got here: the pilot found
        the four-mechanism model explained almost nothing on an unconstrained
        heap, and the fifth and sixth were added in response.
        """
        signal_for = {
            "page_fault": "minflt",
            "page_return": "madvise",
            "new_mapping": "mmap",
            "contention": "contended",
            "preemption": "preempted",
            "blocking": "blocked",
        }
        self.assertEqual(
            set(signal_for), set(analyze.MECHANISMS),
            "a mechanism was added to the model without a case in this test",
        )

        events = []
        for key in signal_for.values():
            event = {k: 0 for k in signal_for.values()}
            event.update({"munmap": 0, "fwin": 1, key: 1})
            events.append(event)

        att = analyze.attribute([make_record(outliers=events)])
        self.assertEqual(att.total_events, len(analyze.MECHANISMS))
        shares = att.shares()
        expected = 1.0 / len(analyze.MECHANISMS)
        for mechanism in analyze.MECHANISMS:
            self.assertAlmostEqual(shares[mechanism], expected, msg=mechanism)
        self.assertEqual(att.ambiguous, 0)
        self.assertEqual(att.unexplained, 0)

    def test_preemption_and_blocking_are_distinguished(self):
        """They mean opposite things and must not be merged.

        A preempted thread was interrupted by the scheduler and no allocator is
        at fault. A thread that blocks voluntarily has usually hit contention,
        which is a property of the allocator.
        """
        events = [
            {"preempted": 1, "blocked": 0, "minflt": 0, "madvise": 0,
             "munmap": 0, "mmap": 0, "contended": 0, "fwin": 1},
            {"preempted": 0, "blocked": 1, "minflt": 0, "madvise": 0,
             "munmap": 0, "mmap": 0, "contended": 0, "fwin": 1},
        ]
        att = analyze.attribute([make_record(outliers=events)])
        shares = att.shares()
        self.assertAlmostEqual(shares["preemption"], 0.5)
        self.assertAlmostEqual(shares["blocking"], 0.5)
        self.assertEqual(att.ambiguous, 0)

    def test_multi_mechanism_events_are_ambiguous_not_assigned(self):
        """An event with two mechanisms active is not evidence for either.

        Assigning it to whichever is checked first would manufacture a clean
        breakdown out of genuinely ambiguous data, and the bias would be
        invisible in the output.
        """
        events = [
            {"minflt": 5, "madvise": 1, "munmap": 0, "mmap": 0, "contended": 0, "fwin": 1},
        ]
        att = analyze.attribute([make_record(outliers=events)])
        self.assertEqual(att.ambiguous, 1)
        self.assertAlmostEqual(att.ambiguous_share, 1.0)
        self.assertEqual(sum(att.shares().values()), 0.0)

    def test_events_matching_nothing_are_unexplained(self):
        """A large unexplained share is a finding, not a gap to be hidden.

        It would mean the tail has a cause the four-mechanism model does not
        contain.
        """
        events = [
            {"minflt": 0, "madvise": 0, "munmap": 0, "mmap": 0, "contended": 0, "fwin": 1}
        ] * 3
        att = analyze.attribute([make_record(outliers=events)])
        self.assertEqual(att.unexplained, 3)
        self.assertAlmostEqual(att.unexplained_share, 1.0)

    def test_windowed_fault_evidence_is_counted_and_flagged(self):
        events = [
            {"minflt": 2, "madvise": 0, "munmap": 0, "mmap": 0, "contended": 0, "fwin": 200},
            {"minflt": 2, "madvise": 0, "munmap": 0, "mmap": 0, "contended": 0, "fwin": 1},
        ]
        att = analyze.attribute([make_record(outliers=events)])
        self.assertEqual(att.windowed_fault_events, 1)
        self.assertIn("window", att.note)

    def test_unavailable_attribution_is_stated_not_reported_as_zero(self):
        """Zero observed page returns under glibc means 'not observable'.

        glibc routes mmap through an internal alias that symbol interposition
        cannot reach. Reporting a 0% page-return share without saying so would
        be a false measurement rather than a missing one.
        """
        events = [
            {"minflt": 1, "madvise": 0, "munmap": 0, "mmap": 0, "contended": 0, "fwin": 1}
        ]
        att = analyze.attribute(
            [make_record(outliers=events, interposer_effective=False)]
        )
        self.assertFalse(att.attribution_available)
        self.assertIn("not observable", att.note)

    def test_runs_that_dropped_outliers_are_excluded_from_shares(self):
        good = {"minflt": 1, "madvise": 0, "munmap": 0, "mmap": 0,
                "contended": 0, "preempted": 0, "blocked": 0, "fwin": 1,
                "lat": 10}
        att = analyze.attribute([
            make_record(outliers=[good]),
            make_record(outliers=[good] * 50, dropped=17),
        ])
        # Only the clean run contributes.
        self.assertEqual(att.total_events, 1)
        self.assertIn("excluded from these shares", att.note)
        self.assertIn("percentiles are unaffected", att.note)


class TestNoiseFloor(unittest.TestCase):
    """The platform's own contribution to the tail.

    The pilot measured a median clock-pair cost of 30 ns and a maximum between
    26 and 180 microseconds across runs, on a process doing nothing but reading
    the clock twice. Those stalls show no page faults and no context switches
    because they happen at the hypervisor, where no guest counter can see them.

    Counting such samples as unexplained would overstate how much of the tail
    the four-mechanism model fails to account for: in the pilot smoke run it
    was the difference between 98.6% unexplained and 11.6%.
    """

    @staticmethod
    def record_with_clock(max_ns, outliers=()):
        rec = make_record(outliers=outliers)
        rec.raw["clock"] = {
            "overhead_p50_ns": 30,
            "overhead_p999_ns": 61,
            "overhead_max_ns": max_ns,
        }
        return rec

    def test_floor_is_taken_from_the_worst_calibration(self):
        floor = analyze.noise_floor(
            [self.record_with_clock(20_000), self.record_with_clock(180_000)]
        )
        self.assertTrue(floor["known"])
        self.assertEqual(floor["worst_ns"], 180_000)
        self.assertEqual(floor["median_ns"], 30)
        self.assertEqual(floor["runs"], 2)

    def test_absent_calibration_is_reported_not_assumed(self):
        self.assertFalse(analyze.noise_floor([make_record()])["known"])

    def test_sub_floor_events_are_platform_not_unexplained(self):
        events = [
            # No mechanism, below the floor: the platform did this.
            {"lat": 90_000, "minflt": 0, "madvise": 0, "munmap": 0, "mmap": 0,
             "contended": 0, "preempted": 0, "blocked": 0, "fwin": 1},
            # No mechanism, above the floor: genuinely unexplained, and that is
            # a finding rather than something to be absorbed.
            {"lat": 500_000, "minflt": 0, "madvise": 0, "munmap": 0, "mmap": 0,
             "contended": 0, "preempted": 0, "blocked": 0, "fwin": 1},
        ]
        att = analyze.attribute([self.record_with_clock(180_000, events)])
        self.assertEqual(att.platform_stall, 1)
        self.assertEqual(att.unexplained, 1)
        self.assertEqual(att.attributable_events, 1)
        self.assertIn("host-level stalls", att.note)

    def test_an_attributed_event_below_the_floor_keeps_its_mechanism(self):
        """The floor only reclassifies events that match nothing.

        A slow sample with a page fault on it is explained by the page fault
        whether or not the platform could also have produced a stall that size.
        """
        events = [
            {"lat": 90_000, "minflt": 4, "madvise": 0, "munmap": 0, "mmap": 0,
             "contended": 0, "preempted": 0, "blocked": 0, "fwin": 1},
        ]
        att = analyze.attribute([self.record_with_clock(180_000, events)])
        self.assertEqual(att.platform_stall, 0)
        self.assertAlmostEqual(att.shares()["page_fault"], 1.0)

    def test_floor_can_be_overridden(self):
        events = [
            {"lat": 90_000, "minflt": 0, "madvise": 0, "munmap": 0, "mmap": 0,
             "contended": 0, "preempted": 0, "blocked": 0, "fwin": 1},
        ]
        att = analyze.attribute([self.record_with_clock(180_000, events)],
                                floor_ns=1_000)
        self.assertEqual(att.platform_stall, 0)
        self.assertEqual(att.unexplained, 1)


class TestRecordVetting(unittest.TestCase):
    def test_a_clean_record_is_usable(self):
        rec = make_record()
        self.assertTrue(rec.usable, rec.problems())

    def test_dropped_outliers_invalidate_attribution_but_not_latency(self):
        """Two different judgements, and conflating them throws away data.

        A full outlier buffer biases the mechanism shares -- it kept the early
        events and dropped the late ones. The histograms are untouched, so the
        percentiles stand. jemalloc with dirty_decay_ms:0 overflowed a buffer
        sized for 20,000 with a quarter of a million events in fifteen
        seconds; discarding those runs outright would have hidden that.
        """
        rec = make_record(dropped=250_000)
        self.assertTrue(rec.usable, rec.problems())
        self.assertFalse(rec.attribution_usable)
        self.assertTrue(any("dropped" in p for p in rec.attribution_problems()))

    def test_a_suspended_run_is_rejected(self):
        """The failure mode that nearly got into the results.

        CLOCK_MONOTONIC does not advance across a machine suspend, so a run
        interrupted by one reports an ordinary measured duration and looks
        entirely healthy. In the pilot two such runs produced a third of the
        throughput of their own repetitions and a maximum thirty times worse,
        and were marked usable. The wall clock is the only thing that shows it.
        """
        rec = make_record(elapsed_ns=18_000_000_000, wall_s=6.6 * 3600)
        self.assertFalse(rec.usable)
        self.assertTrue(any("unaccounted" in p for p in rec.problems()),
                        rec.problems())
        self.assertGreater(rec.unaccounted_s, 6 * 3600)

    def test_normal_overhead_is_not_flagged(self):
        """Setup, teardown and writing the record cost well under a second."""
        rec = make_record(elapsed_ns=18_000_000_000, wall_s=18.6)
        self.assertTrue(rec.usable, rec.problems())
        self.assertLess(rec.unaccounted_s, 60)

    def test_no_operations_is_unusable(self):
        rec = make_record(ops_total=0)
        self.assertFalse(rec.usable)

    def test_unidentified_allocator_is_unusable(self):
        rec = make_record(allocator="unknown")
        self.assertFalse(rec.usable)

    def test_mu_is_the_limit_over_the_live_target(self):
        rec = make_record(mu=1.25, live_mb=100)
        self.assertAlmostEqual(rec.mu, 1.25)
        self.assertEqual(rec.limit_bytes, int(1.25 * (100 << 20)))

    def test_no_limit_means_no_mu(self):
        self.assertIsNone(make_record(mu=None).mu)

    def test_cell_key_groups_repetitions_together(self):
        a = make_record(allocator="jemalloc", mu=1.1, frag=0.5)
        b = make_record(allocator="jemalloc", mu=1.1, frag=0.5)
        c = make_record(allocator="jemalloc", mu=1.5, frag=0.5)
        self.assertEqual(a.cell_key(), b.cell_key())
        self.assertNotEqual(a.cell_key(), c.cell_key())


class TestGrouping(unittest.TestCase):
    def test_repetitions_pool_losslessly(self):
        values = [100] * 500 + [900] * 5
        cells = analyze.group_cells(
            [make_record("glibc", values), make_record("glibc", values)]
        )
        self.assertEqual(len(cells), 1)
        cell = next(iter(cells.values()))
        self.assertEqual(cell.reps, 2)
        self.assertEqual(cell.pooled("malloc").total, 2 * len(values))

    def test_percentile_table_carries_the_observed_range(self):
        cells = analyze.group_cells(
            [
                make_record("glibc", [100] * 1000),
                make_record("glibc", [120] * 1000),
                make_record("glibc", [110] * 1000),
            ]
        )
        rows = analyze.percentile_table(list(cells.values()))
        self.assertEqual(len(rows), 1)
        row = rows[0]
        self.assertEqual(row["reps"], 3)
        self.assertIn("p999_min", row)
        self.assertIn("p999_max", row)
        self.assertLess(row["p999_min"], row["p999_max"])


class TestTableFormatting(unittest.TestCase):
    def test_empty_table(self):
        self.assertEqual(analyze.format_table([], [("a", "A")]), "(no data)")

    def test_missing_values_render_as_a_dash(self):
        text = analyze.format_table([{"a": 1}], [("a", "A"), ("b", "B")])
        self.assertIn("-", text)

    def test_columns_align(self):
        rows = [{"a": 1, "b": 1000000}, {"a": 22, "b": 2}]
        text = analyze.format_table(rows, [("a", "A"), ("b", "B")])
        lines = text.splitlines()
        self.assertEqual(len(set(len(line) for line in lines)), 1)


if __name__ == "__main__":
    unittest.main()
