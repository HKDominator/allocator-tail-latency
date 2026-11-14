"""Tests for the histogram decoder.

The decoder reproduces the C bucket arithmetic in Python. That is the riskiest
duplication in the project: a subtly different index-to-value mapping would
shift every percentile in the report by a bucket or two, consistently, in a way
that would look completely plausible and that no other test would catch.

So the decisive test here is a cross-language one. It takes a run record
produced by the real harness, reads the percentiles the C code computed from
its own histogram, re-derives them in Python from the sparse bucket list in the
same record, and requires them to agree exactly. If the two implementations
ever diverge, that test fails.

Run with:  python3 -m unittest discover -s orchestrator
"""

import json
import math
import subprocess
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from atl.histogram import Histogram, merge_all, quantile_label  # noqa: E402


def synthetic(values, lowest=1, highest=60_000_000_000, sigfigs=3):
    """Build a Histogram the way the C side would, by recording values.

    The bucket parameters are computed here with the same formulas as
    atl_hist_create, so the fixture exercises the real layout rather than a
    convenient one.
    """
    unit_magnitude = int(math.floor(math.log2(lowest)))
    largest_single_unit = 2.0 * (10.0 ** sigfigs)
    sub_bucket_count_magnitude = max(1, int(math.ceil(math.log2(largest_single_unit))))
    sub_bucket_half_count_magnitude = sub_bucket_count_magnitude - 1
    sub_bucket_count = 1 << (sub_bucket_half_count_magnitude + 1)
    sub_bucket_half_count = sub_bucket_count // 2
    sub_bucket_mask = (sub_bucket_count - 1) << unit_magnitude

    bucket_count = 1
    smallest_untrackable = sub_bucket_count << unit_magnitude
    while smallest_untrackable <= highest:
        smallest_untrackable <<= 1
        bucket_count += 1
    counts_len = (bucket_count + 1) * sub_bucket_half_count

    hist = Histogram(
        lowest=lowest,
        highest=highest,
        sigfigs=sigfigs,
        unit_magnitude=unit_magnitude,
        sub_bucket_half_count_magnitude=sub_bucket_half_count_magnitude,
        sub_bucket_half_count=sub_bucket_half_count,
        counts_len=counts_len,
        total=0,
        overflow=0,
        minimum=min(values) if values else 0,
        maximum=max(values) if values else 0,
        total_sum=float(sum(values)),
    )

    for value in values:
        pow2ceiling = (value | sub_bucket_mask).bit_length()
        bucket_index = pow2ceiling - unit_magnitude - (sub_bucket_half_count_magnitude + 1)
        sub_bucket_index = value >> (bucket_index + unit_magnitude)
        index = ((bucket_index + 1) << sub_bucket_half_count_magnitude) + (
            sub_bucket_index - sub_bucket_half_count
        )
        hist.counts[index] = hist.counts.get(index, 0) + 1
        hist.total += 1

    return hist


def exact_quantile(sorted_values, q):
    """The same rank convention both implementations use."""
    rank = max(1, math.ceil(q * len(sorted_values)))
    return sorted_values[min(rank, len(sorted_values)) - 1]


class TestBucketAlgebra(unittest.TestCase):
    def setUp(self):
        self.h = synthetic([1])

    def test_value_is_inside_its_own_bucket(self):
        for value in (1, 2, 7, 99, 1000, 2047, 2048, 65535, 10 ** 6, 10 ** 9):
            lo = self.h.lowest_equivalent(value)
            hi = self.h.highest_equivalent(value)
            self.assertLessEqual(lo, value, f"value {value} below its bucket")
            self.assertLessEqual(value, hi, f"value {value} above its bucket")

    def test_resolution_contract(self):
        """Unit resolution below sub_bucket_count, relative resolution above.

        Stated in two pieces because a single relative claim is false at the
        bottom of the range: at value 1 the bucket is one unit wide and the
        relative error is 100%, which no fixed-unit scheme can improve on.
        """
        limit = self.h.sub_bucket_half_count * 2
        value = 1
        while value < 10 ** 9:
            width = self.h.equivalent_range(value)
            if value < limit:
                self.assertEqual(width, 1, f"value {value} should have unit resolution")
            else:
                self.assertLessEqual(
                    width / value, 10 ** -self.h.sigfigs,
                    f"value {value} resolved to {width}, worse than 3 significant figures",
                )
            value = int(value * 1.37) + 1

    def test_index_round_trip(self):
        for index in range(0, self.h.counts_len, 97):
            value = self.h.value_at_index(index)
            if value == 0 or value > self.h.highest:
                continue
            self.assertEqual(
                self.h.lowest_equivalent(value), value,
                f"index {index} maps to {value}, which is not a bucket floor",
            )


class TestQuantiles(unittest.TestCase):
    def test_against_sorted_reference(self):
        # Shaped like the thing being measured: a tight body with a deliberate
        # heavy tail, so the sparse high buckets where p99.99 lives are
        # exercised rather than interpolated.
        import random

        rng = random.Random(20261114)
        values = []
        for _ in range(200_000):
            u = rng.random()
            if u < 0.99:
                values.append(40 + rng.randrange(200))
            elif u < 0.9995:
                values.append(1000 + rng.randrange(50_000))
            else:
                values.append(100_000 + rng.randrange(20_000_000))

        hist = synthetic(values)
        ordered = sorted(values)

        for q in (0.0, 0.5, 0.9, 0.99, 0.999, 0.9999, 1.0):
            want = exact_quantile(ordered, q)
            got = hist.quantile(q)
            self.assertEqual(
                hist.lowest_equivalent(want), hist.lowest_equivalent(got),
                f"q={q}: exact {want}, decoded {got} -- different buckets",
            )
            # A reported tail percentile must never be an under-estimate.
            self.assertGreaterEqual(got, want, f"q={q} under-reported")

    def test_empty_histogram(self):
        hist = synthetic([])
        self.assertEqual(hist.quantile(0.999), 0)
        self.assertEqual(hist.mean, 0.0)

    def test_mean_is_exact_not_bucketed(self):
        values = [41, 97, 1500, 3, 999_999]
        hist = synthetic(values)
        self.assertAlmostEqual(hist.mean, sum(values) / len(values), places=6)


class TestMerging(unittest.TestCase):
    def test_merge_is_lossless(self):
        import random

        rng = random.Random(7)
        a_values = [50 + rng.randrange(100_000) for _ in range(50_000)]
        b_values = [50 + rng.randrange(100_000) for _ in range(50_000)]

        merged = synthetic(a_values).merged_with(synthetic(b_values))
        direct = synthetic(a_values + b_values)

        self.assertEqual(merged.total, direct.total)
        self.assertEqual(merged.counts, direct.counts)
        self.assertEqual(merged.maximum, direct.maximum)
        for q in (0.5, 0.99, 0.999):
            self.assertEqual(merged.quantile(q), direct.quantile(q))

    def test_merge_refuses_mismatched_parameters(self):
        a = synthetic([100])
        b = synthetic([100], highest=1_000_000)
        with self.assertRaises(ValueError):
            a.merged_with(b)

    def test_merge_all_handles_empty_and_none(self):
        self.assertIsNone(merge_all([]))
        self.assertIsNone(merge_all([None, None]))
        single = synthetic([5])
        self.assertEqual(merge_all([None, single]).total, 1)


class TestQuantileLabels(unittest.TestCase):
    def test_labels_are_stable(self):
        self.assertEqual(quantile_label(0.5), "p50")
        self.assertEqual(quantile_label(0.99), "p99")
        self.assertEqual(quantile_label(0.999), "p999")
        self.assertEqual(quantile_label(0.9999), "p9999")
        self.assertEqual(quantile_label(0.0), "min")
        self.assertEqual(quantile_label(1.0), "max")


class TestAgainstHarnessOutput(unittest.TestCase):
    """The cross-language check.

    The harness computes percentiles in C and writes both them and the raw
    buckets into the record. This decodes the buckets in Python and requires
    the two to agree exactly. It is the only test that can catch the two bucket
    implementations drifting apart.
    """

    @staticmethod
    def find_harness():
        candidates = [
            Path.home() / ".cache/atl-build/atl-harness",
            Path(__file__).resolve().parents[2] / "build/atl-harness",
        ]
        for path in candidates:
            if path.exists():
                return path
        return None

    def test_python_percentiles_match_c_percentiles(self):
        harness = self.find_harness()
        if harness is None:
            self.skipTest("harness binary not built; build it with scripts/build.sh")

        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "record.json"
            proc = subprocess.run(
                [
                    str(harness),
                    "--threads", "2",
                    "--duration", "1500",
                    "--warmup", "300",
                    "--live-mb", "32",
                    "--no-pin",
                    "--quiet",
                    "--out", str(out),
                ],
                capture_output=True,
                text=True,
                timeout=180,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr[-2000:])
            record = json.loads(out.read_text())

        checked = 0
        for op, reported in record["result"]["percentiles"].items():
            raw = record["result"]["histograms"].get(op)
            if raw is None or not reported.get("count"):
                continue

            hist = Histogram.from_json(raw)
            self.assertEqual(hist.total, reported["count"], f"{op}: sample count")
            self.assertAlmostEqual(hist.mean, reported["mean"], places=3,
                                   msg=f"{op}: mean")

            for label, q in (("p50", 0.5), ("p90", 0.9), ("p99", 0.99),
                             ("p999", 0.999), ("p9999", 0.9999)):
                self.assertEqual(
                    hist.quantile(q), reported[label],
                    f"{op} {label}: C said {reported[label]}, Python decoded "
                    f"{hist.quantile(q)} -- the two bucket implementations "
                    f"have diverged",
                )
            # The extremes are reported from the exactly tracked values rather
            # than from the bucket arithmetic, so they must match exactly too.
            # Asking the histogram for quantile 1.0 instead would give the top
            # of the containing bucket, which is up to one bucket width above
            # the true maximum -- correct as a percentile, wrong as a maximum.
            self.assertEqual(hist.maximum, reported["max"], f"{op}: max")
            self.assertEqual(hist.minimum, reported["min"], f"{op}: min")
            self.assertGreaterEqual(
                hist.quantile(1.0), hist.maximum,
                f"{op}: the bucketed top is below the exact maximum",
            )
            checked += 1

        self.assertGreater(checked, 0, "no populated histograms in the record")


if __name__ == "__main__":
    unittest.main()
