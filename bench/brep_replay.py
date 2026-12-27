# BRL-CAD
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License
# version 2.1 as published by the Free Software Foundation.

"""Replay reference intervals against the corresponding native .g file."""

import argparse
import collections
import csv
import math
import os
import subprocess
import sys


def lines(row, offset):
    """Return each oriented ray and its start on the survey's distance axis."""
    point = list(map(float, row["origin_mm"].split()))
    direction = list(map(float, row["direction"].split()))
    length = math.hypot(*direction)
    if (len(point) != 3 or len(direction) != 3 or
            not all(map(math.isfinite, point)) or
            not math.isfinite(length) or length == 0):
        raise ValueError(f"Malformed line for ray {row['ray']}")
    unit = [x / length for x in direction]
    if row.get("reverse_origin_mm"):
        # Preserve both endpoints of audit chords. Recentring a grazing
        # ray can change even the CSG reference at a shared edge.
        end = list(map(float, row["reverse_origin_mm"].split()))
        chord = math.dist(point, end)
        if not math.isfinite(chord) or chord <= 0:
            raise ValueError(f"Invalid chord for ray {row['ray']}")
        projected = [x + chord * u for x, u in zip(point, unit)]
        # Allow for rounding in the chord length, normalization, and
        # reconstruction of the endpoint in three coordinates.
        roundoff = 32 * sys.float_info.epsilon * max(map(abs, point + end + [chord]))
        if math.dist(projected, end) > roundoff:
            raise ValueError(f"Reverse origin off line for ray {row['ray']}")
        starts = ((point, 0), (end, chord))
    else:
        starts = [([x + t * u for x, u in zip(point, unit)], t)
                  for t in (-offset, offset)]
    for sign, (origin, start) in zip((1, -1), starts):
        yield " ".join(map(str, origin + [sign * x for x in unit])), start


def compare(expected, actual, tolerance):
    if len(actual) != len(expected):
        return "count"
    if any(abs(x - y) > tolerance for x, y in zip(expected, actual)):
        return "endpoint"
    return "match"


def shoot(args, region, data, starts, env):
    command = [args.executable, f"--surface-tree-depth={args.depth}",
               "--replay", args.database, region]
    if args.model_tolerance is not None:
        command.append(str(args.model_tolerance))
    result = subprocess.run(command, input=data, stdout=subprocess.PIPE,
                            text=True, check=True, env=env)
    outputs = result.stdout.splitlines()
    if len(outputs) != len(starts):
        raise ValueError(f"Incomplete replay of {region}")
    for index, output in enumerate(outputs):
        count, *values = output.split()
        reverse = index % 2
        offset = starts[index] if reverse else -starts[index]
        actual = [float(v) - offset for v in values]
        if len(actual) != 2 * int(count) or not all(map(math.isfinite, actual)):
            raise ValueError(f"Invalid partition list for {region}")
        if reverse:
            actual = [-x for x in reversed(actual)]
        yield actual


def solver_environments():
    # Each process reads its solver settings once. Inherit the same cache
    # policy for all three and isolate them from the caller's route flags.
    env = os.environ.copy()
    for name in ("SOLVER", "ROUTE_DIRECT", "ROUTE_PUBLISH", "ROUTE_PROFILE"):
        env.pop("LIBRT_BREP_" + name, None)
    return {
        "fast": dict(env, LIBRT_BREP_SOLVER="fast"),
        "default": env,
        "selective": dict(env, LIBRT_BREP_ROUTE_DIRECT="1",
                          LIBRT_BREP_ROUTE_PUBLISH="1"),
    }


def replay(args, region, rows):
    rays, starts = zip(*(ray for row in rows for ray in lines(row, args.offset)))
    data = "\n".join(rays) + "\n"
    modes = solver_environments() if args.compare_solvers else {"current": None}
    shots = {mode: list(shoot(args, region, data, starts, env))
             for mode, env in modes.items()}
    primary = "selective" if args.compare_solvers else "current"
    for index, actual in enumerate(shots[primary]):
        row = rows[index // 2]
        # Boolean surveys use csg_mm. A depth comparison of native BREP
        # parts has no implicit CSG oracle.
        reference = row.get("expected_mm", row.get("csg_mm"))
        if reference is None:
            raise ValueError(f"Missing reference for ray {row['ray']}")
        expected = list(map(float, reference.split()))
        if len(expected) % 2 or not all(map(math.isfinite, expected)):
            raise ValueError(f"Invalid reference partitions for ray {row['ray']}")
        status = compare(expected, actual, args.tolerance)
        direction = "reverse" if index % 2 else "forward"
        result = dict(component=region, ray=row["ray"], comparison=row["comparison"],
                      direction=direction, status=status, expected_mm=reference,
                      actual_mm=" ".join(map(str, actual)))
        if args.compare_solvers:
            fast = shots["fast"][index]
            default = shots["default"][index]
            opposite = index - 1 if index % 2 else index + 1
            reversals = [mode for mode, pairs in shots.items()
                         if compare(pairs[index], pairs[opposite], args.tolerance) != "match"]
            result.update(
                fast_status=compare(expected, fast, args.tolerance),
                default_status=compare(expected, default, args.tolerance),
                vs_fast=compare(fast, actual, args.tolerance),
                vs_default=compare(default, actual, args.tolerance),
                reversal_mismatches=" ".join(reversals),
                fast_mm=" ".join(map(str, fast)),
                default_mm=" ".join(map(str, default)))
        yield result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", help="rt_brep_ray test executable")
    parser.add_argument("database")
    parser.add_argument("survey", help="CSV with csg_mm or expected_mm intervals")
    parser.add_argument("--depth", type=int, default=3)
    parser.add_argument("--compare-solvers", action="store_true",
                        help="replay fast, default and selective in isolation, "
                             "report selective in status and actual_mm")
    parser.add_argument("--offset", type=float, default=20000,
                        help="distance to start outside the assembly in mm")
    parser.add_argument("--tolerance", type=float, default=5e-6,
                        help="along-ray endpoint comparison tolerance in mm")
    parser.add_argument("--model-tolerance", type=float,
                        help="override the raytracer's model tolerance in mm "
                             "without changing the comparison threshold")
    args = parser.parse_args()
    for name in ("offset", "tolerance", "model_tolerance"):
        value = getattr(args, name)
        if value is not None and not (math.isfinite(value) and value > 0):
            parser.error(f"--{name.replace('_', '-')} must be finite and positive")
    groups = collections.defaultdict(list)
    with open(args.survey, newline="", encoding="utf-8") as stream:
        for row in csv.DictReader(stream):
            groups[row["component"]].append(row)
    if not groups:
        parser.error("empty survey")
    header = ("component", "ray", "comparison", "direction", "status",
              "expected_mm", "actual_mm")
    if args.compare_solvers:
        header += ("fast_status", "default_status", "vs_fast", "vs_default",
                   "reversal_mismatches", "fast_mm", "default_mm")
    writer = csv.DictWriter(sys.stdout, fieldnames=header)
    writer.writeheader()
    differences = collections.Counter()
    reversals = collections.Counter()
    for region, rows in groups.items():
        try:
            for result in replay(args, region, rows):
                writer.writerow(result)
                differences[result["status"]] += 1
                if args.compare_solvers and result["direction"] == "forward":
                    reversals.update(result["reversal_mismatches"].split())
        except (ValueError, subprocess.CalledProcessError) as error:
            parser.error(f"{region} replay failed: {error}")
    print(dict(differences), file=sys.stderr)
    if reversals:
        print("Reversal mismatches", dict(reversals), file=sys.stderr)
    return int(bool(differences["count"] or differences["endpoint"] or reversals))


if __name__ == "__main__":
    sys.exit(main())
