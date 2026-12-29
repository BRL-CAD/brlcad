# BRL-CAD
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License
# version 2.1 as published by the Free Software Foundation.

"""Render part-local chord length grids and record per-ray solver evidence.

Use the same component names and optional OCP bindings as brep_fcstd_check.
Only one .g primitive is prepared per run. Images are line integrals through
that primitive, before CSG or shading. The CSV keeps both policies per pixel.
"""

import argparse
from collections import Counter, defaultdict
import csv
import io
import itertools
import math
import os
from pathlib import Path
import subprocess
import zipfile

from OCP.BRepBndLib import BRepBndLib
from OCP.Bnd import Bnd_Box

from brep_fcstd_check import ENDPOINT_LIMIT, PRECISION, read_solid, source_partitions


def rays(solid, size):
    bounds = Bnd_Box()
    BRepBndLib.AddOptimal_s(solid, bounds)
    low, high = bounds.CornerMin().Coord(), bounds.CornerMax().Coord()
    center = [(a + b) / 2 for a, b in zip(low, high)]
    # Keep symmetric models on the coordinate plane for the axial control.
    center = [0.0 if abs(c) <= PRECISION else c for c in center]
    diameter = math.dist(low, high)
    step = diameter / size
    middle = size // 2
    for view, azimuth, elevation in (("oblique", 35, 25), ("axial", 0, 0)):
        a, e = map(math.radians, (azimuth, elevation))
        dx = (-math.sin(a), math.cos(a), 0.0)
        dy = (-math.cos(a) * math.sin(e), -math.sin(a) * math.sin(e), math.cos(e))
        direction = (-math.cos(a) * math.cos(e), -math.sin(a) * math.cos(e), -math.sin(e))
        for y in range(size):
            for x in range(size):
                origin = tuple(c - diameter * d + step * ((x - middle) * u + (middle - y) * v)
                               for c, d, u, v in zip(center, direction, dx, dy))
                yield view, x, y, origin, direction


def vector(values):
    return " ".join(map(str, values))


def render(args, solid):
    grid = list(rays(solid, args.size))
    lines = "".join(vector(p + d) + "\n" for _, _, _, p, d in grid)
    env = {k: v for k, v in os.environ.items() if not k.startswith("LIBRT_BREP_")}
    env["LIBRT_CACHE"] = "0"
    cmd = [args.executable, f"--surface-tree-depth={args.depth}", "--ray-census",
           args.database, args.component, str(args.tolerance)]
    replay = subprocess.run(cmd, input=lines, env=env, text=True, check=True,
                            stdout=subprocess.PIPE)
    records = csv.DictReader(io.StringIO(replay.stdout))
    for shot, (view, x, y, origin, direction) in enumerate(grid):
        pair = [next(records, None), next(records, None)]
        if (any(not row or int(row["shot"]) != shot for row in pair) or
                {row["policy"] for row in pair} != {"base", "refine"} or
                pair[0]["fast_mm"] != pair[1]["fast_mm"]):
            raise ValueError(f"incomplete replay at {view} {x} {y}")
        yield dict(component=args.component, depth=args.depth, tolerance_mm=args.tolerance,
                   view=view, x=x, y=y, origin_mm=vector(origin),
                   direction=vector(direction)), pair
    if next(records, None):
        raise ValueError("extra replay output")


def endpoints(field):
    values = list(map(float, field.split()))
    if len(values) % 2 or not all(map(math.isfinite, values)):
        raise ValueError("malformed intervals")
    return values


def agrees(a, b):
    return len(a) == len(b) and all(abs(u - v) <= ENDPOINT_LIMIT for u, v in zip(a, b))


def has_pair(row):
    return int(row["knots"]) + int(row["seams"]) > 0


def inspect(solid, pixel, pair, paths, thin):
    reference = dict(source="unchecked", source_mm="", fast_ok="", base_ok="", refine_ok="")
    # A shared fallback may give identical outputs on all paths. Include it
    # even if there is neither a difference nor a short interval.
    if (all(agrees(a, b) for a, b in itertools.combinations(paths.values(), 2))
            and not any(map(has_pair, pair))
            and not any(b - a <= thin for cuts in paths.values()
                        for a, b in zip(cuts[::2], cuts[1::2]))):
        return reference
    try:
        forward, reverse = source_partitions(solid, pixel)
    except ValueError as error:
        reference["source"] = str(error)
        return reference
    if not agrees(forward, reverse):
        reference["source"] = "reversal disagreement"
        return reference
    reference.update(source="checked", source_mm=vector(forward))
    for policy, cuts in paths.items():
        reference[policy + "_ok"] = int(agrees(cuts, forward) and agrees(cuts, reverse))
    return reference


def summarize(counts, row, paths):
    actual = paths[row["policy"]]
    counts.update(rays=1, hits=bool(actual), multiple=len(actual) > 2,
                  fallback=int(row["fallback"]) != 0, shared=has_pair(row),
                  mixed=has_pair(row) and int(row["other_roots"]) > 0,
                  certified=row["shared_status"] == "certified",
                  fast_difference=not agrees(actual, paths["fast"]))
    for key in ("knots", "seams", "ambiguous_roots", "box_overflow", "root_overflow",
                "solve_us", "screen_us", "proof_us"):
        counts[key] += int(row[key])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    parser.add_argument("database")
    parser.add_argument("archive")
    parser.add_argument("component")
    parser.add_argument("output", type=Path)
    parser.add_argument("--size", default=65, type=int)
    parser.add_argument("--depth", default=2, type=int)
    parser.add_argument("--tolerance", default=0.0005, type=float)
    parser.add_argument("--check-thin", type=float, metavar="MM",
                        help="source-check disagreements, shared rays and chords up to MM")
    args = parser.parse_args()
    if args.check_thin is not None and not (0 <= args.check_thin < math.inf):
        parser.error("invalid chord limit")
    if args.size < 1 or args.size % 2 == 0:
        parser.error("use a positive odd grid size for a center sample")
    with zipfile.ZipFile(args.archive) as archive:
        solid = read_solid(archive, args.component)
    args.output.mkdir(parents=True, exist_ok=True)
    images = {}
    totals = defaultdict(Counter)
    writer = None
    with (args.output / "rays.csv").open("w", newline="", encoding="utf-8") as stream:
        for pixel, pair in render(args, solid):
            paths = {"fast": endpoints(pair[0]["fast_mm"])}
            paths.update({row["policy"]: endpoints(row["actual_mm"]) for row in pair})
            if args.check_thin is not None:
                pixel.update(inspect(solid, pixel, pair, paths, args.check_thin))
            for row in pair:
                summarize(totals[pixel["view"], row["policy"]], row, paths)
                if writer is None:
                    writer = csv.DictWriter(stream, list(pixel) + list(row))
                    writer.writeheader()
                writer.writerow({**pixel, **row})
            for policy, cuts in paths.items():
                thickness = sum(b - a for a, b in zip(cuts[::2], cuts[1::2]))
                images.setdefault((pixel["view"], policy), []).append(thickness)
    with (args.output / "summary.csv").open("w", newline="", encoding="utf-8") as stream:
        fields = ["component", "view", "policy", *next(iter(totals.values()))]
        summary = csv.DictWriter(stream, fields)
        summary.writeheader()
        for (view, policy), counts in sorted(totals.items()):
            summary.writerow(dict(component=args.component, view=view, policy=policy, **counts))
    scale = max(map(max, images.values()))
    if scale <= 0:
        raise ValueError("empty views")
    header = f"P5\n{args.size} {args.size}\n255\n".encode()
    for (view, policy), samples in images.items():
        pixels = bytes(round(255 * max(0, t) / scale) for t in samples)
        (args.output / f"{view}-{policy}.pgm").write_bytes(header + pixels)


if __name__ == "__main__":
    main()
