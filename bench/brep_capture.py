# BRL-CAD
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License
# version 2.1 as published by the Free Software Foundation.

"""Capture BREP decisions in a production rt render and replay the sampled shots.

    brep_capture.py render rt model.g part.s run --policy refine --control
    brep_capture.py replay rt_brep_ray model.g run/capture.json

The archive describes primitive calls before Boolean evaluation. Each group
retains its lowest K random priorities. The lowest K across groups form a
uniform control, overlapping the stratified sample. Timing is observational.
"""

import argparse
from collections import Counter
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import time


FORMAT = "BREP_CAPTURE_V2"
LEGACY_FORMAT = "BREP_CAPTURE_V1"
EVENT_CLASS = 9  # RT_BREP_PREPARED_FALLBACK_EVENT_CLASS
STOP_INDICES = ("box", "root", "event", "source_kind", "face", "span", "nurb_form",
                "trim", "edge", "vertex", "adjacent_face", "certificate", "hit_class",
                "trim_status", "direction", "previous_face", "previous_span", "previous_direction",
                "next_face", "next_span", "next_direction")
STOP_VALUES = ("u", "v", "t", "trim_distance", "t_min", "t_max",
               "previous_t", "previous_t_min", "previous_t_max", "next_t", "next_t_min", "next_t_max")
MAX_SAMPLES = 4096  # LIBRT_BREP_CAPTURE worker bound
SELECTIVE = {"ROUTE_DIRECT": "1", "ROUTE_PUBLISH": "1", "DEFER_PREP": "1"}
SELECTIVE_TOPOLOGY = dict(SELECTIVE, DEFER_TOPOLOGY="1")
SELECTIVE_PROOF = dict(SELECTIVE_TOPOLOGY, DIRECTIONAL_PROOF_CACHE="1")
SELECTIVE_INTERVALS = dict(SELECTIVE_PROOF, DIRECTIONAL_INTERVAL_REUSE="1")
REFINE_CONTRACT = {"REFINEMENT_MIDPOINT": "1", "EVENT_CONTRACTION": "1"}
REFINE_CONTRACT_EARLY = dict(REFINE_CONTRACT, EARLY_CONTRACTION="1")
CANDIDATE = dict(SELECTIVE_INTERVALS, **REFINE_CONTRACT_EARLY)
GRAZING_SINGLETON = dict(CANDIDATE, EVENT_RECOVERY="local", UNMATCHED_GRAZING="singleton")
NEAR_HIT_UNIQUE = dict(GRAZING_SINGLETON, NEAR_HIT_RECOVERY="unique")
EXTERIOR_TRANSFER = dict(NEAR_HIT_UNIQUE, EXTERIOR_RECOVERY="transfer")
EXTERIOR_UNIQUE = dict(NEAR_HIT_UNIQUE, EXTERIOR_RECOVERY="unique")
EXTERIOR_PERIODIC = dict(NEAR_HIT_UNIQUE, EXTERIOR_RECOVERY="periodic")
EXTERIOR_PAIRS = dict(NEAR_HIT_UNIQUE, EXTERIOR_RECOVERY="pairs")
POLICIES = {
    "base": {},
    "fast": {"SOLVER": "fast"},
    "refine": {"REFINEMENT_MIDPOINT": "1"},
    "contract": {"EVENT_CONTRACTION": "1"},
    "refine-contract": REFINE_CONTRACT,
    "early": {"EARLY_CONTRACTION": "1"},
    "refine-contract-early": REFINE_CONTRACT_EARLY,
    "retry": {"REFINEMENT_MIDPOINT": "retry"},
    "selective": SELECTIVE,
    "selective-topology": SELECTIVE_TOPOLOGY,
    "selective-proof": SELECTIVE_PROOF,
    "selective-intervals": SELECTIVE_INTERVALS,
    "candidate": CANDIDATE,
    "candidate-whole": dict(CANDIDATE, EVENT_RECOVERY="whole"),
    "candidate-local": dict(CANDIDATE, EVENT_RECOVERY="local"),
    "grazing-local": dict(CANDIDATE, EVENT_RECOVERY="local", UNMATCHED_GRAZING="local"),
    "grazing-singleton": GRAZING_SINGLETON,
    "near-hit-unique": NEAR_HIT_UNIQUE,
    "exterior-guarded": dict(NEAR_HIT_UNIQUE, EXTERIOR_RECOVERY="1"),
    "exterior-transfer": EXTERIOR_TRANSFER,
    "exterior-unique": EXTERIOR_UNIQUE,
    "exterior-periodic": EXTERIOR_PERIODIC,
    "exterior-pairs": EXTERIOR_PAIRS,
    "exterior-fold": dict(NEAR_HIT_UNIQUE, EXTERIOR_RECOVERY="fold"),
    "exterior-conflict": dict(NEAR_HIT_UNIQUE, EXTERIOR_RECOVERY="conflict"),
    "exterior-void-audit": dict(EXTERIOR_PAIRS, EXTERIOR_AUDIT="voids"),
    "exterior-join-audit": dict(EXTERIOR_PERIODIC, EXTERIOR_AUDIT="join"),
    "exterior-periodic-audit": dict(EXTERIOR_UNIQUE, EXTERIOR_AUDIT="periodic"),
    "exterior-unique-audit": dict(EXTERIOR_TRANSFER, EXTERIOR_AUDIT="1"),
    "paired-discard-audit": dict(NEAR_HIT_UNIQUE, NEAR_HIT_AUDIT="pair"),
    "near-hit-local": dict(GRAZING_SINGLETON, NEAR_HIT_RECOVERY="local"),
    "near-hit-audit": dict(GRAZING_SINGLETON, NEAR_HIT_AUDIT="1"),
}
DECISIONS = ("routed", "risks", "refined", "optional_complete", "boxes",
             "box_overflow", "workspace_exhausted", "roots", "events",
             "stream_stage", "result")


def digest(path):
    checksum = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            checksum.update(block)
    return checksum.hexdigest()


def executable(value):
    path = shutil.which(value)
    if not path:
        raise argparse.ArgumentTypeError(f"cannot locate {value}")
    return Path(path).resolve()


def environment(policy, depth, limit):
    env = {k: v for k, v in os.environ.items() if not k.startswith("LIBRT_BREP_")}
    env["LIBRT_CACHE"] = "0"
    settings = dict(SHARE_INSTANCES="1", ROUTING_PACK_CACHE_BYTES="0",
                    SURFACE_TREE_DEPTH=str(depth), CAPTURE=str(limit), **POLICIES[policy])
    env.update({"LIBRT_BREP_" + key: value for key, value in settings.items()})
    return env


def parse_ray(fields, group):
    rank, worker, serial, ns, x, y, level = map(int, fields[:7])
    tolerance, depth, instance = fields[7:10]
    ray = list(map(float, fields[10:16]))
    end = 16 + len(DECISIONS)
    decision = dict(zip(DECISIONS, map(int, fields[16:end]), strict=True))
    stop = None
    if group["reason"]:
        mid = end + len(STOP_INDICES)
        stop = dict(zip(STOP_INDICES, map(int, fields[end:mid]), strict=True))
        end = mid + len(STOP_VALUES)
        for key, value in zip(STOP_VALUES, fields[mid:end], strict=True):
            stop[key] = None if value == "-" else float(value)
            if stop[key] is not None and not math.isfinite(stop[key]):
                raise ValueError("nonfinite event evidence")
    endpoints = list(map(float, fields[end:]))
    name, *matrix = instance.split(",")
    transform = list(map(float, matrix))
    if (len(ray) != 6 or len(transform) not in (0, 16) or len(endpoints) % 2 or
            not all(map(math.isfinite, ray + transform + endpoints + [float(tolerance)])) or
            bool(endpoints) != group["hit"] or (decision["result"] > 0) != group["hit"]):
        raise ValueError("malformed production shot")
    return dict(worker=worker, serial=serial, priority=rank, ns=ns, x=x, y=y, level=level,
                tolerance=float(tolerance), depth=int(depth), instance=instance,
                primitive=bytes.fromhex(name).decode("utf-8"), transform=transform,
                ray=ray, endpoints=endpoints, event_stop=stop, **decision)


def check_sample(groups, records, limit):
    counts = Counter(r["group"] for r in records)
    if not records or set(counts) != set(range(len(groups))):
        raise ValueError("missing or extra outcome groups")
    for i, group in enumerate(groups):
        if (counts[i] != group["kept"] or counts[i] != min(limit, group["count"]) or
                counts[i] + group["omitted"] != group["count"]):
            raise ValueError("incomplete outcome sample")
    if len({(r["worker"], r["serial"]) for r in records}) != len(records):
        raise ValueError("duplicate shot key")


def parse(log, limit):
    groups = []
    records = []
    finished = False
    remaining = 0
    for line in log.splitlines():
        if not line.startswith(FORMAT + " "):
            continue
        _, tag, *fields = line.split()
        if finished:
            raise ValueError("unexpected records after capture end")
        if tag == "group" and not remaining:
            path, fallback, detail, hit, reason, count, ns, kept = fields
            if (int(fallback) == EVENT_CLASS) != (reason != "-"):
                raise ValueError("event reason inconsistent with fallback")
            remaining = int(kept)
            if remaining != min(limit, int(count)) or remaining <= 0:
                raise ValueError("incorrect group size")
            groups.append(dict(published=path, fallback=int(fallback), detail=int(detail),
                               hit=bool(int(hit)), count=int(count), ns=int(ns),
                               reason=None if reason == "-" else reason,
                               kept=remaining, omitted=int(count) - remaining))
        elif tag == "ray" and remaining:
            records.append(dict(group=len(groups) - 1, **parse_ray(fields, groups[-1])))
            remaining -= 1
        elif tag == "end" and not remaining and fields == [str(len(groups))]:
            finished = True
        else:
            raise ValueError("invalid capture sequence")
    if not finished or not records:
        raise ValueError("empty or truncated capture")
    check_sample(groups, records, limit)
    records.sort(key=lambda r: (r["priority"], r["worker"]))
    for i, row in enumerate(records):
        row["control"] = i < limit
    return groups, records


def run(command, env, data=None):
    start = time.perf_counter()
    process = subprocess.run(command, env=env, input=data, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True, errors="replace")
    elapsed = time.perf_counter() - start
    if process.returncode:
        raise ValueError(f"exit {process.returncode}\n{process.stderr[-2000:]}")
    return process.stderr, elapsed


def render(args):
    if args.size <= 0 or args.workers <= 0 or not 1 <= args.limit <= MAX_SAMPLES:
        raise ValueError(f"positive size and workers and a sample limit of 1..{MAX_SAMPLES} required")
    args.output.mkdir(parents=True, exist_ok=False)
    view = ["-B", "-R", "-P", str(args.workers), "-s", str(args.size),
            "-a", str(args.azimuth), "-e", str(args.elevation), "-l", "2"]

    def image(name, limit):
        output = args.output / (name + ".pix")
        command = [args.executable, *view, "-o", output, args.database, args.object]
        log, elapsed = run(command, environment(args.policy, args.depth, limit))
        if output.stat().st_size != args.size * args.size * 3:
            raise ValueError("incomplete PIX render")
        return log, elapsed, digest(output)

    control_time = None
    if args.control:
        _, control_time, baseline = image("control", 0)
    log, elapsed, checksum = image("render", args.limit)
    groups, records = parse(log, args.limit)
    if args.control and baseline != checksum:
        raise ValueError("capture changed the rendered image")
    if any(row["depth"] != args.depth for row in records):
        raise ValueError("unexpected production tree depth")
    # The executable alone does not identify the solver in a shared build.
    build_lines = log.splitlines()
    for setting, prefix in (("NEAR_HIT_AUDIT", "BREP near audit "),
                            ("EXTERIOR_AUDIT", "BREP exterior audit ")):
        if setting in POLICIES[args.policy]:
            with (args.output / f"{args.policy}.log").open("w", encoding="utf-8") as stream:
                for line in build_lines:
                    if line.startswith(prefix):
                        print(line, file=stream)
    library = next((line for line in build_lines if "The BRL-CAD Ray-Tracing Library" in line), "")
    compilation = next((line.strip() for line in build_lines if "Compilation " in line), "")
    archive = dict(format=FORMAT, model_sha256=digest(args.database), library=library, compilation=compilation,
                   renderer_sha256=digest(args.executable), image_sha256=checksum,
                   object=args.object, view=view, policy=args.policy, depth=args.depth,
                   limit=args.limit, control_seconds=control_time, capture_seconds=elapsed,
                   groups=groups, shots=records)
    (args.output / "capture.json").write_text(json.dumps(archive, indent=2), encoding="utf-8")
    print(f"{args.object} {args.policy} {sum(g['count'] for g in groups)} calls, "
          f"{len(groups)} groups, {len(records)} samples, {elapsed:.3f}s")


def observe(executable, database, archive, shots, policy, tolerance):
    """Run production calls without claiming equivalence to a reference."""
    depth = archive["depth"]
    lines = [" ".join(map(str, [*r["ray"], r["x"], r["y"], r["level"], r["instance"]]))
             for r in shots]
    command = [executable, f"--surface-tree-depth={depth}", "--production-replay",
               database, archive["object"], str(tolerance)]
    # Preserve observations even if a decision changes groups. Validate
    # coverage below in case any group exceeds the worker storage bound.
    limit = min(len(shots), MAX_SAMPLES)
    log, elapsed = run(command, environment(policy, depth, limit),
                       "\n".join(lines) + "\n")
    groups, records = parse(log, limit)
    records.sort(key=lambda r: r["serial"])
    if (len(records) != len(shots) or sum(g["count"] for g in groups) != len(shots)
            or any(r["worker"] or r["serial"] != i for i, r in enumerate(records))):
        raise ValueError("missing or extra replay observations")
    return groups, records, elapsed


def replay(args):
    archive = json.loads(args.capture.read_text(encoding="utf-8"))
    legacy = archive["format"] == LEGACY_FORMAT
    if (not legacy and archive["format"] != FORMAT) or digest(args.database) != archive["model_sha256"]:
        raise ValueError("capture version or database mismatch")
    shots = archive["shots"]
    check_sample(archive["groups"], shots, archive["limit"])
    tolerance, = {row["tolerance"] for row in shots}
    groups, records, elapsed = observe(args.executable, args.database, archive, shots,
                                       archive["policy"], tolerance)
    mismatches = 0
    evidence = []
    for expected, actual in zip(shots, records):
        before = archive["groups"][expected["group"]]
        after = groups[actual["group"]]
        changes = [key for key in ("published", "fallback", "detail", "hit")
                   if before[key] != after[key]]
        changes.extend(key for key in ("x", "y", "level", "instance", "depth", "tolerance",
                                       "ray", *DECISIONS, "endpoints")
                       if expected[key] != actual[key])
        if not legacy:
            if before["reason"] != after["reason"]:
                changes.append("reason")
            if expected["event_stop"] != actual["event_stop"]:
                changes.append("event_stop")
        if actual["event_stop"]:
            evidence.append(dict(worker=expected["worker"], serial=expected["serial"],
                                 reason=after["reason"], **actual["event_stop"]))
        if changes:
            mismatches += 1
            print(f"worker {expected['worker']} shot {expected['serial']} differs in {changes}")
    if mismatches:
        raise ValueError(f"{mismatches} of {len(shots)} production replays differ")
    if args.evidence:
        # Retain the original archive keys even when the replay uses one worker.
        report = dict(capture_sha256=digest(args.capture), event_stops=evidence)
        with args.evidence.open("x", encoding="utf-8") as stream:
            json.dump(report, stream, indent=2)
    print(f"{archive['object']} {archive['policy']} matched {len(shots)} shots in {elapsed:.3f}s")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True)
    capture = commands.add_parser("render")
    capture.set_defaults(action=render)
    capture.add_argument("executable", type=executable)
    capture.add_argument("database", type=Path)
    capture.add_argument("object")
    capture.add_argument("output", type=Path)
    capture.add_argument("--policy", choices=POLICIES, default="base")
    capture.add_argument("--limit", type=int, default=32, help="samples per outcome")
    capture.add_argument("--depth", type=int, default=2)
    capture.add_argument("--workers", type=int, default=4)
    capture.add_argument("--size", type=int, default=128)
    capture.add_argument("--azimuth", type=float, default=35)
    capture.add_argument("--elevation", type=float, default=25)
    capture.add_argument("--control", action="store_true", help="compare a capture-disabled render")
    check = commands.add_parser("replay")
    check.set_defaults(action=replay)
    check.add_argument("executable", type=executable)
    check.add_argument("database", type=Path)
    check.add_argument("capture", type=Path)
    check.add_argument("--evidence", type=Path, help="save event stops after a matching V1 or V2 replay")
    args = parser.parse_args()
    try:
        args.action(args)
    except (ValueError, OSError, KeyError, IndexError, TypeError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
