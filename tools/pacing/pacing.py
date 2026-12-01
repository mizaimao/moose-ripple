#!/usr/bin/env python3
"""Frame pacing from host-timestamped frame marks (issue 353).

    pacing.py RUN.marks [--hz 60] [--swaps FILE] WINDOW...
    pacing.py RUN.marks --3dmark03 RUN.stamped

RUN.marks is stamp.pl's output: "time byte" lines, F for a program's flip, U for a display
update sent to the host. A WINDOW is LABEL:START:END in host seconds; only marks inside it are
counted, so that loading screens stay out. --3dmark03 takes the windows from the guest's
timestamped debug log instead: the fixed central seconds of each of the eleven tests, counted
on the guest's once-a-second RFRAMES lines (the same windows as the per-scene rate tables).
--swaps names a file with one host time per line for every picture the host really put on its
screen; without it the display updates the guest sent stand in for them.

Per window, in milliseconds: the median, 95th and 99th percentile time between flips; how many
were over twice the median, over 50 and over 100; the median change between one frame time and
the next (the micro stutter figure). For the screen: updates a second, the same change figure
for the time between updates, flips that no update showed, and refreshes of a --hz display in
which the picture was the one before (the average over where in a refresh the updates fall).
"""
import argparse
import re
from bisect import bisect_left, bisect_right
from statistics import median

SCENES_3DMARK03 = ["GT1 Wings of Fury", "GT2 Battle of Proxycon", "GT3 Troll's Lair",
                   "GT4 Mother Nature", "CPU test 1", "CPU test 2", "Fill rate single",
                   "Fill rate multi", "Vertex shader", "Pixel shader 2.0", "Ragtroll"]
CENTRAL = {1: (18, 38), 5: (18, 38), 2: (25, 65), 3: (25, 65), 4: (25, 65), 6: (25, 65),
           7: (4, 8), 8: (4, 8), 9: (5, 10), 10: (9, 22), 11: (9, 22)}


LAG = 0.001


def read_marks(path):
    marks = {}
    with open(path, errors="replace") as f:
        for line in f:
            parts = line.split()
            if len(parts) == 2:
                marks.setdefault(parts[1], []).append(float(parts[0]))
    return marks


def windows_3dmark03(path):
    scenes = []
    with open(path, errors="replace") as f:
        for line in f:
            if "rd3d: context " in line and " on virgl" in line:
                scenes.append([])
            m = re.match(r"(\d+\.\d+) RFRAMES ms=(\d+)", line)
            if m and scenes:
                scenes[-1].append((int(m[2]) / 1000, float(m[1])))
    out = []
    for i, ticks in enumerate(scenes[:11], 1):
        lo, hi = CENTRAL[i]
        guest = [g for g, _ in ticks]

        def host(t):
            k = min(max(bisect_left(guest, t), 1), len(ticks) - 1)
            (g0, h0), (g1, h1) = ticks[k - 1], ticks[k]
            return h0 + (t - g0) / (g1 - g0) * (h1 - h0)
        if ticks and guest[0] + hi < guest[-1]:
            out.append((SCENES_3DMARK03[i - 1], host(guest[0] + lo), host(guest[0] + hi)))
    return out


def pct(sorted_values, p):
    return sorted_values[min(len(sorted_values) - 1, int(p / 100 * len(sorted_values)))]


def inside(times, a, b):
    return times[bisect_left(times, a):bisect_right(times, b)]


def jitter(deltas):
    return median(abs(y - x) for x, y in zip(deltas, deltas[1:])) if len(deltas) > 1 else 0.0


def report(label, a, b, flips, updates, hz):
    f = inside(flips, a, b)
    u = inside(updates, a, b)
    if len(f) < 3:
        print(f"| {label} | too few flips |")
        return
    dt = [(y - x) * 1000 for x, y in zip(f, f[1:])]
    s = sorted(dt)
    med = median(dt)
    # A picture is new when a flip arrived since the update before it.
    # (The mark's time is taken when its byte has crossed a pipe, a swap's inside QEMU: a flip
    # shown at once can carry the later time. LAG allows for that.)
    new = [y for x, y in zip([a] + u, u) if bisect_right(f, y + LAG) > bisect_right(f, x + LAG)]
    shown = len(new)
    # A refresh repeats the picture before it when no new one came since the last refresh. Where
    # in a refresh an update falls is not known, so count what a gap between two new pictures
    # costs on average over that: its length in refreshes less one, when longer than one.
    repeats = sum(max(0.0, (y - x) * hz - 1) for x, y in zip([a] + new, new + [b]))
    du = [(y - x) * 1000 for x, y in zip(u, u[1:])]
    slots = (b - a) * hz
    print(f"| {label} | {len(f)} | {med:.2f} | {pct(s, 95):.2f} | {pct(s, 99):.2f} | "
          f"{sum(d > 2 * med for d in dt)} | {sum(d > 50 for d in dt)} | {sum(d > 100 for d in dt)} | "
          f"{jitter(dt):.2f} | {len(u) / (b - a):.1f} | {jitter(du):.2f} | "
          f"{len(f) - shown} ({100 * (len(f) - shown) / len(f):.0f}%) | "
          f"{round(repeats)} of {round(slots)} |")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("marks")
    ap.add_argument("--hz", type=float, default=60.0)
    ap.add_argument("--swaps")
    ap.add_argument("--3dmark03", dest="stamped")
    ap.add_argument("window", nargs="*")
    args = ap.parse_args()
    marks = read_marks(args.marks)
    flips = marks.get("F", [])
    updates = marks.get("U", [])
    if args.swaps:
        with open(args.swaps) as f:
            updates = sorted(float(line.split()[0]) for line in f if line.strip())
    wins = windows_3dmark03(args.stamped) if args.stamped else []
    for w in args.window:
        label, a, b = w.rsplit(":", 2)
        wins.append((label, float(a), float(b)))
    kind = "host pictures" if args.swaps else "updates sent"
    print(f"| Scene | Flips | Median ms | 95th | 99th | Over 2x median | Over 50 ms | Over 100 ms | "
          f"Median change ms | {kind} per s | Median change between them, ms | "
          f"Flips never shown | Repeated refreshes at {args.hz:g} Hz |")
    print("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
    for label, a, b in wins:
        report(label, a, b, flips, updates, args.hz)


if __name__ == "__main__":
    main()
