# pilot-v1: measured with an oversized instrument

The first complete pilot campaign, 168 runs, kept for comparison.

These runs are valid measurements of what they measured, but the harness's
own slot table was sized at the configured ceiling rather than at what the
workload holds: 91.6 MB of the 104.8 MB the instrument used, against a
192 MB live-set target, when only about 38,000 objects are ever live.

That matters for the pressure axis specifically. Limits are a multiple of
each allocator's *measured* peak resident set, and the measured figure
included the instrument, so the heap was squeezed by considerably less
than the stated mu. The rank-stability (H2) and configuration (H4) results
do not depend on the axis being calibrated, and hold either way; the
divergence (H1) and interaction (H5) results do.

Superseded by `results/pilot`, run with the instrument at 15.4 MB. The
comparison between the two is reported in the case-study chapter.
