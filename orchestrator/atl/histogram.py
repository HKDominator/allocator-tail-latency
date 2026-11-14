"""Decoding the harness's HDR histograms.

The run record stores each latency distribution as its construction parameters
plus a sparse list of ``[bucket_index, count]`` pairs. That is lossless and
compact -- a typical run touches a couple of thousand of the buckets -- and it
means two records can be merged after the fact, or re-analysed at percentiles
nobody thought of at the time, without re-running anything.

The cost is that this module has to reproduce the C bucket arithmetic exactly.
That is a real risk: a subtly different index-to-value mapping here would shift
every percentile in the report by a bucket or two, consistently, in a way that
would look entirely plausible. So the mapping is implemented once, from the
same definitions as ``harness/src/hdrhist.c``, and the test suite checks it
against percentiles the C code computed itself from the same data.

No third-party dependencies anywhere in this package. The analysis has to run
on a machine where installing packages needs a password, and a dependency-free
pipeline is also one fewer thing between a reader and reproducing the numbers.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field


@dataclass
class Histogram:
    """A decoded latency distribution."""

    lowest: int
    highest: int
    sigfigs: int
    unit_magnitude: int
    sub_bucket_half_count_magnitude: int
    sub_bucket_half_count: int
    counts_len: int
    total: int
    overflow: int
    minimum: int
    maximum: int
    total_sum: float
    counts: dict[int, int] = field(default_factory=dict)

    # ---------------------------------------------------------------- loading

    @classmethod
    def from_json(cls, obj: dict | None) -> "Histogram | None":
        if obj is None:
            return None
        hist = cls(
            lowest=obj["lowest"],
            highest=obj["highest"],
            sigfigs=obj["sigfigs"],
            unit_magnitude=obj["unit_magnitude"],
            sub_bucket_half_count_magnitude=obj["sub_bucket_half_count_magnitude"],
            sub_bucket_half_count=obj["sub_bucket_half_count"],
            counts_len=obj["counts_len"],
            total=obj["total"],
            overflow=obj["overflow"],
            minimum=obj["min"],
            maximum=obj["max"],
            total_sum=obj.get("sum", 0.0),
            counts={int(i): int(c) for i, c in obj["buckets"]},
        )
        return hist

    @property
    def parameters(self) -> tuple:
        """What two histograms must share to be mergeable."""
        return (
            self.lowest,
            self.highest,
            self.sigfigs,
            self.unit_magnitude,
            self.sub_bucket_half_count_magnitude,
            self.counts_len,
        )

    # ------------------------------------------------------- bucket algebra
    #
    # These four functions mirror hdrhist.c exactly. Read them together with
    # that file; a divergence here is invisible in the output and would move
    # every reported percentile.

    def value_at_index(self, index: int) -> int:
        bucket_index = (index >> self.sub_bucket_half_count_magnitude) - 1
        sub_bucket_index = (
            index & (self.sub_bucket_half_count - 1)
        ) + self.sub_bucket_half_count
        if bucket_index < 0:
            sub_bucket_index -= self.sub_bucket_half_count
            bucket_index = 0
        return sub_bucket_index << (bucket_index + self.unit_magnitude)

    def _bucket_index_of(self, value: int) -> int:
        sub_bucket_count = self.sub_bucket_half_count * 2
        sub_bucket_mask = (sub_bucket_count - 1) << self.unit_magnitude
        combined = value | sub_bucket_mask
        # Position of the most significant set bit, matching 64 - clz(x).
        pow2ceiling = combined.bit_length()
        return (
            pow2ceiling
            - self.unit_magnitude
            - (self.sub_bucket_half_count_magnitude + 1)
        )

    def equivalent_range(self, value: int) -> int:
        bucket_index = self._bucket_index_of(value)
        sub_bucket_index = value >> (bucket_index + self.unit_magnitude)
        adjusted = (
            bucket_index + 1
            if sub_bucket_index >= self.sub_bucket_half_count * 2
            else bucket_index
        )
        return 1 << (self.unit_magnitude + adjusted)

    def lowest_equivalent(self, value: int) -> int:
        bucket_index = self._bucket_index_of(value)
        sub_bucket_index = value >> (bucket_index + self.unit_magnitude)
        return sub_bucket_index << (bucket_index + self.unit_magnitude)

    def highest_equivalent(self, value: int) -> int:
        return self.lowest_equivalent(value) + self.equivalent_range(value) - 1

    # ------------------------------------------------------------ statistics

    def quantile(self, q: float) -> int:
        """The value at quantile ``q``.

        Same rank convention as the C side: ``rank = ceil(q * total)``, 1-based,
        and the top of the containing bucket is returned, so a reported tail
        percentile is never an under-estimate.
        """
        if self.total == 0:
            return 0
        q = min(max(q, 0.0), 1.0)
        target = max(1, math.ceil(q * self.total))

        cumulative = 0
        for index in sorted(self.counts):
            cumulative += self.counts[index]
            if cumulative >= target:
                return self.highest_equivalent(self.value_at_index(index))
        # Only reachable when the requested rank lies inside the overflow
        # count, i.e. in the part of the distribution that had no bucket.
        return self.maximum

    @property
    def mean(self) -> float:
        """The exact mean, carried alongside the buckets rather than derived
        from them, so it does not inherit bucket error."""
        return self.total_sum / self.total if self.total else 0.0

    def percentiles(self, qs=(0.5, 0.9, 0.99, 0.999, 0.9999)) -> dict[str, int]:
        out = {}
        for q in qs:
            out[quantile_label(q)] = self.quantile(q)
        return out

    # ---------------------------------------------------------------- merging

    def merged_with(self, other: "Histogram") -> "Histogram":
        """Element-wise addition of counts, which is what makes the merge
        lossless. Refuses histograms built with different parameters, because
        their bucket indices mean different things."""
        if self.parameters != other.parameters:
            raise ValueError(
                "cannot merge histograms with different parameters: "
                f"{self.parameters} vs {other.parameters}"
            )

        counts = dict(self.counts)
        for index, count in other.counts.items():
            counts[index] = counts.get(index, 0) + count

        return Histogram(
            lowest=self.lowest,
            highest=self.highest,
            sigfigs=self.sigfigs,
            unit_magnitude=self.unit_magnitude,
            sub_bucket_half_count_magnitude=self.sub_bucket_half_count_magnitude,
            sub_bucket_half_count=self.sub_bucket_half_count,
            counts_len=self.counts_len,
            total=self.total + other.total,
            overflow=self.overflow + other.overflow,
            minimum=min(self.minimum, other.minimum)
            if self.total and other.total
            else (self.minimum or other.minimum),
            maximum=max(self.maximum, other.maximum),
            total_sum=self.total_sum + other.total_sum,
            counts=counts,
        )

    def samples(self):
        """Yield ``(value, count)`` for every non-empty bucket, lowest first.

        Used by the bootstrap, which resamples whole buckets rather than
        reconstructing individual samples: a run holds millions of samples and
        at most a couple of thousand distinct buckets.
        """
        for index in sorted(self.counts):
            yield self.highest_equivalent(self.value_at_index(index)), self.counts[index]


def quantile_label(q: float) -> str:
    """A stable, readable name for a quantile, used as a table column and as a
    key in the analysis output."""
    if q <= 0.0:
        return "min"
    if q >= 1.0:
        return "max"
    if q == 0.5:
        return "p50"
    text = f"{q * 100:.4f}".rstrip("0").rstrip(".")
    return "p" + text.replace(".", "")


def merge_all(histograms) -> "Histogram | None":
    """Merge an iterable of histograms, or return None if it is empty."""
    merged = None
    for h in histograms:
        if h is None:
            continue
        merged = h if merged is None else merged.merged_with(h)
    return merged
