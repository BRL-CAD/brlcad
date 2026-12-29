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
import contextlib
import csv
import math
import os
import statistics
import subprocess
import sys

import brep_capture


def ray_axes(row, offset):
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
    return [(origin, [sign * x for x in unit], start)
            for sign, (origin, start) in zip((1, -1), starts)]


def lines(row, offset):
    for origin, vector, start in ray_axes(row, offset):
        yield " ".join(map(str, origin + vector)), start


def compare(expected, actual, tolerance):
    if len(actual) != len(expected):
        return "count"
    if any(abs(x - y) > tolerance for x, y in zip(expected, actual)):
        return "endpoint"
    return "match"


def run_replay(args, region, data, env, mode):
    command = [args.executable, f"--surface-tree-depth={args.depth}",
               mode, args.database, region]
    if args.model_tolerance is not None:
        command.append(str(args.model_tolerance))
    result = subprocess.run(command, input=data, stdout=subprocess.PIPE,
                            text=True, check=True, env=env)
    return result.stdout.splitlines()


def shoot(args, region, data, starts, env):
    outputs = run_replay(args, region, data, env, "--replay")
    if len(outputs) != len(starts):
        raise ValueError(f"Incomplete replay of {region}")
    for index, output in enumerate(outputs):
        yield endpoints(output.split(), starts[index], index, region)


def endpoints(fields, start, index, region):
    if not fields:
        raise ValueError(f"Missing partition list for {region}")
    count, *values = fields
    reverse = index % 2
    offset = start if reverse else -start
    actual = [float(v) - offset for v in values]
    if len(actual) != 2 * int(count) or not all(map(math.isfinite, actual)):
        raise ValueError(f"Invalid partition list for {region}")
    if reverse:
        actual = [-x for x in reversed(actual)]
    return actual


WORK = ("spans", "probes", "inclusions", "boxes", "newton", "regular",
        "corrector_boxes", "overflow", "refinements", "exhausted", "selected", "fallback")


def hybrid_shots(args, region, data, starts):
    count = len(args.trials)
    # Each complete rotation puts each trial first once. Keep the initial
    # shot for validation and exclude its cold costs from warm medians.
    repeats = 1 + args.warm_cycles * count
    if repeats > 1:
        data = "".join(line * repeats for line in data.splitlines(keepends=True))
    outputs = run_replay(args, region, data, solver_environments()["default"], args.experiment)
    if len(outputs) != count * repeats * len(starts):
        raise ValueError(f"Incomplete hybrid replay of {region}")
    lines_iter = iter(outputs)
    for index, start in enumerate(starts):
        times = collections.defaultdict(list)
        results = {}
        for repeat in range(repeats):
            for _ in args.trials:
                fields = next(lines_iter).split()
                if len(fields) < len(args.work) + 3:
                    raise ValueError("Incomplete trial output")
                prefix, elapsed, *result = fields
                if prefix not in args.trials or len(times[prefix]) != repeat:
                    raise ValueError("Invalid or duplicate trial")
                if results.setdefault(prefix, result) != result:
                    raise ValueError(f"Unstable {prefix} result on {region} shot {index}")
                times[prefix].append(int(elapsed))
        intervals = {}
        work = {}
        for prefix, result in results.items():
            samples = times[prefix]
            work[f"{prefix}_us"] = (statistics.median(samples[1:])
                                    if args.warm_cycles else samples[0])
            work.update((f"{prefix}_{key}", int(value))
                        for key, value in zip(args.work, result))
            intervals[prefix] = endpoints(result[len(args.work):], start, index, region)
        yield intervals, work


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


PlaneObservation = collections.namedtuple(
    "PlaneObservation",
    "face span p q effective_p effective_q nullity corrector_boxes solved "
    "candidates t_mm u v residual_mm trimmed certified in_corrector_boxes "
    "corrector_t_gap_mm")


def plane_shots(args, region, data, starts):
    """Keep observations separate from the renderer's partition stream."""
    shots, spans = [], []
    for line in run_replay(args, region, data, solver_environments()["default"],
                           "--moving-planes"):
        fields = line.split()
        if not fields or len(shots) >= len(starts):
            raise ValueError("malformed moving-plane output")
        if fields[0] == "end":
            _, overflow, unsupported = fields
            shots.append((spans, int(overflow), int(unsupported)))
            spans = []
            continue
        if fields[-1] == "-":
            root_fields = len(PlaneObservation._fields) - PlaneObservation._fields.index("t_mm")
            fields[-1:] = [""] * root_fields
        if len(fields) != len(PlaneObservation._fields):
            raise ValueError("invalid moving-plane observation")
        record = PlaneObservation(*fields)
        if record.t_mm:
            if not all(math.isfinite(float(x)) for x in
                       (record.t_mm, record.u, record.v, record.residual_mm)):
                raise ValueError("nonfinite moving-plane root")
            index = len(shots)
            t = starts[index] + (-1 if index % 2 else 1) * float(record.t_mm)
            gap = record.corrector_t_gap_mm if int(record.corrector_boxes) else ""
            record = record._replace(t_mm=t, corrector_t_gap_mm=gap)
        spans.append(record)
    if spans or len(shots) != len(starts):
        raise ValueError("incomplete moving-plane output")
    return shots


def plane_coverage(shot, expected, tolerance, details, identity):
    """Count distinct untrimmed candidates covering reference endpoints.

    Extra support roots can belong to overlapping faces. They cannot
    authorize a solid crossing, even when the local proof succeeds.
    """
    spans, overflow, unsupported = shot
    roots, certified = [], []
    failed, unresolved = set(), set()
    for record in spans:
        details.writerow((*identity, *record))
        if int(record.corrector_boxes):
            failed.add(record.span)
        if not int(record.solved):
            unresolved.add(record.span)
        if record.trimmed == "0":
            roots.append(record.t_mm)
            if record.certified == "1":
                certified.append(record.t_mm)

    def covered(values):
        # One candidate can cover at most one endpoint.
        remaining = iter(sorted(values))
        value = next(remaining, math.inf)
        count = 0
        for endpoint in expected:
            while value < endpoint - tolerance:
                value = next(remaining, math.inf)
            if value <= endpoint + tolerance:
                count += 1
                value = next(remaining, math.inf)
        return count

    return dict(endpoints=len(expected), plane_matches=covered(roots),
                plane_certified=covered(certified), plane_unsolved=len(unresolved),
                corrector_spans=" ".join(sorted(failed, key=int)),
                trace_overflow=overflow, unsupported_faces=unsupported)


EDGE_FIELDS = (
    "ownership", "edge", "owner_face", "fallback", "records", "unsupported",
    "record_boxes", "span_boxes", "keep_unproved", "measured_near",
    "evaluation_failures", "lost_near", "screened", "correspondence", "authorized",
    "prep_cells", "prep_exhausted", "tested", "spans", "monotone_spans",
    "unequal_joins", "max_join_gap_mm", "fresh_edge_cells", "source_increasing",
    "edge_projected", "trim0_projected", "trim1_projected", "fresh_exhausted",
    "prep_gap_cells", "prep_gap_exhausted", "source_bound", "conversion_bound_mm",
    "retry_cells", "retry_correspondence", "retry_exhausted", "endpoints",
    "gap_cells", "gap_class", "gap_upper_mm", "gap_exhausted", "frame_cells",
    "regular_frames", "tangent_bounds", "face_bounds", "retry_depth",
    "gap_lower_mm", "tolerance_mm", "solid_projection_cells", "solid_gap_cells",
    "crossed_cells", "surface_pieces", "regular_cells", "unsupported_cells",
    "ambiguous_cells", "frame_exhausted", "paired_spans", "local_spans",
    "local_paired_spans", "sector_status", "sector_cells", "closest_cells",
    "sector_pairs", "sector_turn", "offset_state", "sector_crossing",
    "offset_lower_mm", "offset_upper_mm", "closest_t_min", "closest_t_max",
    "sector_pair_status", "sector_face", "pair_margin_lower_mm", "pair_margin_upper_mm",
    "refined_pair_status", "order_proposal", "order_clearance_mm",
    "source_first_width_mm", "source_last_width_mm", "tight_first_min", "tight_first_max",
    "tight_last_min", "tight_last_max", "material_status", "material_cells",
    "material_turn", "material_state", "material_proposal", "midpoint_margin_mm",
    "lift_margin_mm", "interior_margin_mm", "brep_valid", "manifold", "oriented", "boundary",
    "solid", "closure_status", "section_width", "seam_x_min", "seam_x_max", "bevel_t_min",
    "bevel_t_max", "closure_radius_mm")


def sector_reversal(forward, reverse, starts):
    """Require the same geometric decision in the two ray coordinates."""
    if forward["sector_status"] != "classified" and reverse["sector_status"] != "classified":
        return "unavailable"
    for key in ("edge", "sector_status", "sector_turn", "offset_state", "sector_face",
                "order_proposal", "material_turn", "material_state", "material_proposal"):
        if forward[key] != reverse[key]:
            return "disagree"
    if int(forward["sector_crossing"]) != -int(reverse["sector_crossing"]):
        return "disagree"
    if (float(forward["offset_upper_mm"]) < float(reverse["offset_lower_mm"]) or
            float(reverse["offset_upper_mm"]) < float(forward["offset_lower_mm"])):
        return "disagree"

    def overlaps(first, second):
        # Express both intervals in the original chord coordinate.
        lower = max(starts[0] + float(forward[first + "_min"]),
                    starts[1] - float(reverse[second + "_max"]))
        upper = min(starts[0] + float(forward[first + "_max"]),
                    starts[1] - float(reverse[second + "_min"]))
        return math.nextafter(lower, -math.inf) <= math.nextafter(upper, math.inf)

    if not overlaps("closest_t", "closest_t"):
        return "disagree"
    if int(forward["order_proposal"]) >= 0 or int(forward["material_proposal"]) >= 0:
        if not (overlaps("tight_first", "tight_last") and overlaps("tight_last", "tight_first")):
            return "disagree"
    if "distinct" in (forward["closure_status"], reverse["closure_status"]):
        if forward["closure_status"] != reverse["closure_status"] or not overlaps("bevel_t", "bevel_t"):
            return "disagree"
    return "agree"


SHARED_FIELDS = ("shared_status", "shared_knots", "shared_seams", "max_width_mm")


def diagnostic_shots(args, region, data, starts):
    mode, names = (("--edge-study", EDGE_FIELDS) if args.edge_study else
                   ("--shared-boundary-study", SHARED_FIELDS))
    outputs = run_replay(args, region, data, None, mode)
    if len(outputs) != len(starts):
        raise ValueError(f"Incomplete {mode} replay of {region}")
    for index, (line, start) in enumerate(zip(outputs, starts)):
        fields = line.split()
        metrics = dict(zip(names, fields))
        actual = endpoints(fields[len(names):], start, index, region)
        yield actual, metrics


def replay(args, region, rows, details=None):
    rays, starts = zip(*(ray for row in rows for ray in lines(row, args.offset)))
    data = "\n".join(rays) + "\n"
    if args.edge_study or args.shared_boundary_study:
        actuals, metrics = zip(*diagnostic_shots(args, region, data, starts))
    elif args.experiment:
        trials, metrics = zip(*hybrid_shots(args, region, data, starts))
        actuals = [trial[args.primary] for trial in trials]
    else:
        # Unspecified policies continue to inherit the caller's environment.
        if args.compare_solvers:
            modes = solver_environments()
        else:
            env = brep_capture.environment(args.policy, args.depth, 0) if args.policy else None
            modes = {"current": env}
        shots = {mode: list(shoot(args, region, data, starts, env))
                 for mode, env in modes.items()}
        actuals = shots["selective" if args.compare_solvers else "current"]
    if args.edge_study:
        for i in range(0, len(metrics), 2):
            pair = metrics[i:i + 2]
            reversal = sector_reversal(*pair, starts[i:i + 2])
            for observation in pair:
                observation["sector_reversal"] = reversal
                if reversal == "disagree":
                    observation["sector_face"] = "-1"
                    observation["sector_pair_status"] = "reversal"
                    observation["order_proposal"] = "-1"
                    observation["refined_pair_status"] = "reversal"
                    observation["material_proposal"] = "-1"
                    observation["material_status"] = "reversal"
                    observation["closure_status"] = "reversal"
    if details:
        planes = plane_shots(args, region, data, starts)
    for index, actual in enumerate(actuals):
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
        if args.edge_study or args.shared_boundary_study or args.experiment:
            result.update(metrics[index])
        if args.experiment:
            base = trials[index]["base"]
            result.update(base_mm=" ".join(map(str, base)),
                          base_status=compare(expected, base, args.tolerance),
                          vs_base=compare(base, actual, args.tolerance))
            for mode in args.controls:
                values = trials[index][mode]
                result[f"{mode}_mm"] = " ".join(map(str, values))
                result[f"{mode}_status"] = compare(expected, values, args.tolerance)
                result[f"{mode}_vs_base"] = compare(base, values, args.tolerance)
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
        if details:
            result.update(plane_coverage(planes[index], expected, args.tolerance,
                                         details, (region, row["ray"], direction)))
        yield result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", help="rt_brep_ray test executable")
    parser.add_argument("database")
    parser.add_argument("survey", help="CSV with csg_mm or expected_mm intervals")
    parser.add_argument("--depth", type=int, default=3)
    trials = parser.add_mutually_exclusive_group()
    trials.add_argument("--policy", choices=sorted(brep_capture.POLICIES),
                        help="use a capture policy in isolation for ordinary partition replay")
    trials.add_argument("--shared-boundary-study", action="store_true",
                        help="audit unassisted shared knot and seam proofs alongside normal replay")
    trials.add_argument("--edge-study", action="store_true",
                        help="audit shared edges, projection proofs and line-box filtering "
                             "on one B-Rep per component without replacing intervals")
    trials.add_argument("--hybrid", action="store_const", dest="experiment", const="--hybrid",
                        help="compare ordinary, Eigen and midpoint prepared traces "
                             "on a single B-Rep per component")
    trials.add_argument("--midpoint-study", action="store_const", dest="experiment",
                        const="--midpoint-study",
                        help="compare refinement-only probes with ordinary tracing, "
                             "unconditional probes, corrected image reuse and corrector retry")
    parser.add_argument("--warm-cycles", type=int, default=0,
                        help="report median times over N complete trial rotations "
                             "after a warm-up for --hybrid or --midpoint-study")
    parser.add_argument("--moving-planes", metavar="CSV",
                        help="audit one B-Rep solid per component, writing span "
                             "and root observations to a new CSV file")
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
    if args.policy and (args.compare_solvers or args.moving_planes):
        parser.error("--policy requires ordinary partition replay")
    if (args.edge_study or args.shared_boundary_study) and (args.compare_solvers or args.moving_planes):
        parser.error("Boundary and edge studies run their own prepared trace")
    if args.warm_cycles < 0 or (args.warm_cycles and not args.experiment):
        parser.error("--warm-cycles requires a nonnegative count and a trial comparison")
    if args.experiment:
        if args.compare_solvers or args.moving_planes:
            parser.error(f"{args.experiment} runs its own solver comparison")
        study = args.experiment == "--midpoint-study"
        args.primary = "refine" if study else "guided"
        args.controls = ("midpoint", "reuse", "retry") if study else ("midpoint",)
        args.trials = ("base", args.primary, *args.controls)
        args.work = WORK + ("contractions",) if study else WORK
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
    try:
        output = (open(args.moving_planes, "x", newline="", encoding="utf-8")
                  if args.moving_planes else contextlib.nullcontext())
    except OSError as error:
        parser.error(str(error))
    with output as stream:
        return report(parser, args, groups, csv.writer(stream) if stream else None)


def report(parser, args, groups, details):
    header = ("component", "ray", "comparison", "direction", "status",
              "expected_mm", "actual_mm")
    if args.edge_study:
        header += EDGE_FIELDS + ("sector_reversal",)
    if args.shared_boundary_study:
        header += SHARED_FIELDS
    if args.experiment:
        references = ("base", *args.controls)
        header += tuple(f"{mode}_mm" for mode in references)
        checks = (tuple(f"{mode}_status" for mode in references) + ("vs_base",)
                  + tuple(f"{mode}_vs_base" for mode in args.controls))
        header += checks
        header += tuple(f"{mode}_{key}" for mode in args.trials
                        for key in ("us", *args.work))
    if details:
        header += ("endpoints", "plane_matches", "plane_certified", "plane_unsolved",
                   "corrector_spans", "trace_overflow", "unsupported_faces")
        details.writerow(("component", "ray", "direction", *PlaneObservation._fields))
    if args.compare_solvers:
        header += ("fast_status", "default_status", "vs_fast", "vs_default",
                   "reversal_mismatches", "fast_mm", "default_mm")
    # stdout already translates newlines on Windows. A second CR would
    # insert an empty record between consecutive trials in redirected CSV.
    writer = csv.DictWriter(sys.stdout, fieldnames=header, lineterminator="\n")
    writer.writeheader()
    differences = collections.Counter()
    reversals = collections.Counter()
    for region, rows in groups.items():
        try:
            for result in replay(args, region, rows, details):
                writer.writerow(result)
                differences[result["status"]] += 1
                if args.edge_study and result["sector_reversal"] == "disagree":
                    differences["sector_reversal"] += 1
                if args.edge_study and int(result["lost_near"]):
                    differences["lost_near"] += 1
                if args.experiment:
                    for key in checks:
                        if result[key] != "match":
                            differences[key] += 1
                if args.compare_solvers and result["direction"] == "forward":
                    reversals.update(result["reversal_mismatches"].split())
        except (ValueError, subprocess.CalledProcessError) as error:
            parser.error(f"{region} replay failed: {error}")
    print(dict(differences), file=sys.stderr)
    if reversals:
        print("Reversal mismatches", dict(reversals), file=sys.stderr)
    return int(bool(reversals or any(key != "match" for key in differences)))


if __name__ == "__main__":
    sys.exit(main())
