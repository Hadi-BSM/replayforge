#!/usr/bin/env python3
"""Turn bench/results.csv (written by `rf bench`) into the README's markdown table."""
import csv, statistics, sys

path = sys.argv[1] if len(sys.argv) > 1 else "bench/results.csv"
rows = list(csv.DictReader(open(path)))
by = {}
for r in rows:
    by.setdefault((r["bug_id"], r["bug"]), {})[r["strategy"]] = r

def cell(r):
    if r["bug_id"] == "0":
        return f"0 violations in {int(r['seeds_budget']):,} seeds"
    if r["found"] != "1":
        return f"not found in {int(r['seeds_budget']):,}"
    return f"seed {int(r['first_failing_seed']):,}"

print("| # | Planted bug | Random: first failing seed | PCT: first failing seed | Caught by | Faults before → after minimising (random) |")
print("|---|---|---|---|---|---|")
for (bid, name), s in by.items():
    rnd, pct = s["random"], s["pct"]
    hit = rnd if rnd["found"] == "1" else pct
    inv = hit["invariant"] if hit["found"] == "1" else "—"
    shrink = f"{rnd['faults_before']} → {rnd['faults_after']}" if rnd["found"] == "1" else "—"
    print(f"| {bid} | {name} | {cell(rnd)} | {cell(pct)} | {inv} | {shrink} |")

found = [s["random"] for (b, _), s in by.items() if b not in ("0", "3b") and s["random"]["found"] == "1"]
after = [int(r["faults_after"]) for r in found]
before = [int(r["faults_before"]) for r in found]
print()
print(f"Default configuration: {len(found)} of {len([b for b, _ in by if b not in ('0', '3b')])} planted bugs found by random search; "
      f"fault plans shrank from a median of {statistics.median(before):g} faults to {statistics.median(after):g}.")
