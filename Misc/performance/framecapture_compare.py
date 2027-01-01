#!/usr/bin/env python3
"""Compare framecapture files from two builds or settings.

  framecapture_compare.py --old a1.csv a2.csv a3.csv --new b1.csv b2.csv b3.csv
  framecapture_compare.py --old a1.csv              (just its numbers)

Record each file with `framecapture timedemo <demo>`. One run proves little, so
take at least five of each, alternating between the two. Values are the median
run. A change is marked when the two sides' runs don't overlap at all, which
chance alone does about once in 126 rows with five runs a side.

Every file has to hold the same frames, so runs of different demos, or ones cut
short, are refused. Runs of the same timedemo are also compared scene by scene,
which finds the places a change helped or hurt. Live captures never hold the same
frames, so their numbers are shown but no change is marked.
"""
import argparse
import csv
import math
import statistics

LOADING, HIDDEN = 1, 8
MIN_RUNS = 5        # fewer separate by chance too often
SCENE = 2           # seconds of demo time
# columns between "interval" and "cltime" are stages, whatever this build calls them


def load(path):
    with open(path, newline="") as f:
        first = f.readline().split()
        if first[:3] != ["#", "framecapture", "1"]:
            raise SystemExit(f"{path}: not a framecapture file")
        header = {}
        for line in f:
            if not line.startswith("#"):
                break
            name, colon, value = line[1:].partition(":")
            if colon:
                header[name.strip()] = value.strip()
        reader = csv.DictReader(f, fieldnames=line.strip().split(","))
        rows = [{k: float(v) for k, v in row.items()} for row in reader]
    names = reader.fieldnames
    stages = names[names.index("interval") + 1:names.index("cltime")]
    timedemo = first[3] == "timedemo"
    skip = LOADING | HIDDEN if timedemo else 0xff
    rows = [r for r in rows if not int(r["flags"]) & skip]
    if not rows:
        raise SystemExit(f"{path}: no frames in the game")
    return {"path": path, "timedemo": timedemo, "stages": stages, "rows": rows, "header": header}


def check(old, new):
    """Refuse files that didn't measure the same thing. True if changes can be told."""
    runs = old + new
    if len({r["timedemo"] for r in runs}) > 1:
        raise SystemExit("can't compare a timedemo with live play")
    if not runs[0]["timedemo"]:
        if new:
            print("live captures: no two hold the same frames, so no change is marked\n")
        return False
    first = [row["cltime"] for row in runs[0]["rows"]]
    for run in runs[1:]:
        clock = [row["cltime"] for row in run["rows"]]
        if clock != first:
            raise SystemExit(
                f"not the same frames:\n"
                f"  {runs[0]['path']}: {len(first)}, demo {runs[0]['header'].get('demo', '?')}\n"
                f"  {run['path']}: {len(clock)}, demo {run['header'].get('demo', '?')}\n"
                "Use runs of one demo that all reached its end, with the window never hidden.")
    return True


def settings(old, new):
    """Anything that differs is either what's being tested or a mistake."""
    for name in old[0]["header"]:
        if name in ("demo", "map", "flags"):
            continue
        sides = [sorted({r["header"].get(name, "?") for r in side}) for side in (old, new)]
        if len(sides[0]) > 1 or new and sides[0] != sides[1]:
            print(f"{name}: " + " -> ".join(" and ".join(side) for side in sides if side))
            if any(len(side) > 1 for side in sides):
                print("  (differs within one side)")
    print()


def percentile(values, p):
    values = sorted(values)
    return values[max(0, math.ceil(p * len(values)) - 1)]    # as the engine does


def metrics(run):
    times = [r["interval"] for r in run["rows"]]
    out = {"fps": 1000 * len(times) / sum(times)}
    for name, p in (("p50", .5), ("p95", .95), ("p99", .99), ("p99.9", .999), ("max", 1)):
        out[name] = percentile(times, p)
    for stage in run["stages"]:
        out[stage] = statistics.fmean(r[stage] for r in run["rows"])
    return out


def apart(a, b):
    """Every run of one side beats every run of the other."""
    return min(len(a), len(b)) >= MIN_RUNS and (min(b) > max(a) or max(b) < min(a))


def table(old, new, comparable):
    first_stage = old[0]["stages"][0]
    old = [metrics(r) for r in old]
    new = [metrics(r) for r in new]
    print(f"{'':10}{'old':>10}{'new':>10}{'change':>10}" if new else f"{'':10}{'median':>10}")
    names = list(old[0]) + [n for n in (new[0] if new else ()) if n not in old[0]]
    for name in names:
        # a stage that only one side's build knows about has no values on the other
        a, b = ([m[name] for m in side if name in m] for side in (old, new))
        if name == first_stage:
            print("average ms per frame")
        if max(a + b) < 0.0005:    # prints as zero
            continue
        digits = 1 if name == "fps" else 3
        line = f"{name:10}" + (f"{statistics.median(a):10.{digits}f}" if a else f"{'-':>10}")
        if new:
            line += f"{statistics.median(b):10.{digits}f}" if b else f"{'-':>10}"
        if a and b and statistics.median(a):
            line += f"{100 * (statistics.median(b) / statistics.median(a) - 1):+9.1f}%"
            if comparable and apart(a, b):
                line += "  *"
        print(line)
    if not new or not comparable:
        return
    if min(len(old), len(new)) < MIN_RUNS:
        print(f"fewer than {MIN_RUNS} runs on a side: too few to tell a change from noise")
    else:
        print("* = no overlap between the old and the new runs")


def scenes(old, new, count):
    if min(len(old), len(new)) < MIN_RUNS:
        return
    groups = {}
    for i, t in enumerate(r["cltime"] for r in old[0]["rows"]):
        groups.setdefault(int(t // SCENE), []).append(i)
    found = []
    for members in groups.values():
        a, b = ([statistics.fmean(run["rows"][i]["interval"] for i in members) for run in side] for side in (old, new))
        if apart(a, b):
            before, after = statistics.median(a), statistics.median(b)
            found.append((after - before, before, after, old[0]["rows"][members[0]]))
    found.sort(key=lambda f: -abs(f[0]))
    print(f"\n{len(found)} of {len(groups)} scenes changed ({SCENE} seconds each)")
    if found:
        print(f"{'demo time':>10}{'old ms':>10}{'new ms':>10}  position")
    for _, before, after, row in found[:count]:
        print(f"{row['cltime']:10.2f}{before:10.3f}{after:10.3f}  {row['x']:g} {row['y']:g} {row['z']:g}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--old", nargs="+", required=True, metavar="CSV")
    parser.add_argument("--new", nargs="+", default=[], metavar="CSV")
    parser.add_argument("--scenes", type=int, default=5, help="changed scenes to list (default 5)")
    args = parser.parse_args()
    old, new = [load(p) for p in args.old], [load(p) for p in args.new]
    comparable = check(old, new)
    settings(old, new)
    table(old, new, comparable)
    if new and comparable and args.scenes > 0:
        scenes(old, new, args.scenes)


if __name__ == "__main__":
    main()
