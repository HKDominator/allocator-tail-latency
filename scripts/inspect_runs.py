#!/usr/bin/env python3
"""Print the key fields of a set of run records.

A small reading aid, separate from the analysis proper. `atl analyse` answers
"what do these runs say"; this answers "did these runs do what they were told
to do" -- did the limit bind, did reclaim happen, was the allocator the
intended one. Used while bringing the environment up, and whenever a cell
produces a number that looks wrong.
"""

from __future__ import annotations

import argparse
import glob
import json
import os
import sys


def mb(value: int | None) -> str:
    return "unlimited" if value is None else f"{value / (1 << 20):.0f} MB"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="+", help="run records or directories")
    args = parser.parse_args()

    files: list[str] = []
    for path in args.paths:
        if os.path.isdir(path):
            files.extend(sorted(glob.glob(os.path.join(path, "**", "*.json"),
                                          recursive=True)))
        elif os.path.isfile(path):
            files.append(path)
        else:
            # Naming a path that does not exist usually means a campaign
            # failed before writing anything. Saying so beats a traceback.
            print(f"no such run record or directory: {path}", file=sys.stderr)
            return 1

    if not files:
        print("no run records found", file=sys.stderr)
        return 1

    shown = 0
    for path in files:
        with open(path, encoding="utf-8") as fh:
            rec = json.load(fh)

        # A results tree also holds calibration summaries and other JSON that
        # is not a run record. Printing those as if they were produces rows of
        # zeroes that look like failed runs.
        if not isinstance(rec, dict) or rec.get("schema") != "atl-runrecord-1":
            continue
        shown += 1

        cg = rec.get("cgroup", {})
        delta = rec.get("cgroup_delta", {})
        vm = rec.get("vmstat_delta", {})
        result = rec.get("result", {})
        pct = result.get("percentiles", {}).get("malloc", {})
        alloc = rec.get("allocator", {})

        print(f"{rec.get('run_id', os.path.basename(path))}")
        print(f"  allocator    {alloc.get('name')} {alloc.get('version')}"
              f"   interposer wired: {rec.get('interposer', {}).get('wired')}"
              f", page events seen: "
              f"{rec.get('interposer', {}).get('observed_events')}")
        print(f"  cgroup       {cg.get('version')}  limit {mb(cg.get('limit_bytes'))}"
              f"   usable: {rec.get('usable')}"
              + (f"  ({rec.get('unusable_reason')})" if not rec.get("usable") else ""))

        # Did the limit actually bind? memory.events is the authoritative
        # answer: ev_max counts the times allocation was forced into reclaim
        # because the hard limit was reached.
        print(f"  limit bound  max={delta.get('ev_max', 0)}"
              f"  high={delta.get('ev_high', 0)}"
              f"  oom={delta.get('ev_oom', 0)}"
              f"  oom_kill={delta.get('ev_oom_kill', 0)}")
        print(f"  reclaim      cgroup pgscan={delta.get('pgscan', 0):,}"
              f"  pgsteal={delta.get('pgsteal', 0):,}"
              f"   system direct={vm.get('pgscan_direct', 0):,}")
        print(f"  faults       {vm.get('pgfault', 0):,} minor,"
              f" {vm.get('pgmajfault', 0):,} major")

        if pct.get("count"):
            print(f"  malloc ns    p50={pct['p50']}  p99={pct['p99']}"
                  f"  p99.9={pct['p999']}  p99.99={pct['p9999']}"
                  f"  max={pct['max']:,}")
        print(f"  footprint    peak RSS "
              f"{rec.get('memory_after', {}).get('vm_hwm_kb', 0) / 1024:.0f} MB"
              f"   live target "
              f"{rec.get('workload', {}).get('live_target_bytes', 0) / (1 << 20):.0f} MB")
        print(f"  outcome      {result.get('ops_total', 0):,} ops,"
              f" {result.get('allocation_failures', 0)} allocation failures,"
              f" {result.get('outliers', {}).get('captured', 0)} outliers captured")
        instr = result.get("instrumentation_bytes")
        if instr:
            print(f"  instrument   {instr / (1 << 20):.1f} MB of buffers, charged "
                  f"against the same limit as the heap")
        print()

    if not shown:
        print("none of those files is a run record", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
