# BRL-CAD
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License
# version 2.1 as published by the Free Software Foundation.

"""Run with rt and rt_brep_ray from the same build on PATH."""

from collections import Counter
import csv
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import brep_capture


class CaptureTest(unittest.TestCase):
    def test_incomplete_log(self):
        with self.assertRaisesRegex(ValueError, "truncated"):
            brep_capture.parse("BREP_CAPTURE_V2 group fast 6 5 0 - 15 275 1\n", 1)

    db = Path(__file__).resolve().parents[1] / "src/libbrep/tests/nurbs_csg.g"
    replay = os.environ.get("BREP_CAPTURE_REPLAY", "rt_brep_ray")
    rt = os.environ.get("BREP_CAPTURE_RT", "rt")
    component = "recursive_child_linkage_complex_subtractions.s"

    def capture(self, policy, limit):
        driver = [sys.executable, str(Path(brep_capture.__file__))]
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        output = Path(work.name) / "run"
        subprocess.run([*driver, "render", self.rt, self.db, self.component, output,
                        "--size", "16", "--workers", "2", "--limit", str(limit),
                        "--policy", policy, "--control"], check=True)
        path = output / "capture.json"
        command = [*driver, "replay", self.replay, self.db, path]
        subprocess.run(command, check=True)
        return json.loads(path.read_text(encoding="utf-8")), path, command

    def index_shots(self, groups, shots):
        # This single-instance fixture has at most one shot per pixel.
        self.assertFalse(any(g["omitted"] for g in groups))
        result = {}
        for shot in shots:
            key = shot["x"], shot["y"], tuple(shot["ray"])
            self.assertNotIn(key, result)
            result[key] = shot, groups[shot["group"]]
        return result

    def assert_close_endpoints(self, left, right):
        self.assertEqual(len(left), len(right))
        for a, b in zip(left, right):
            self.assertAlmostEqual(a, b, delta=5e-6)  # brep_replay.py threshold in mm

    def assert_same_shots(self, base, actual):
        self.assertEqual(base.keys(), actual.keys())
        for key, (before, group) in base.items():
            after, outcome = actual[key]
            for field in ("published", "fallback", "detail", "hit", "reason"):
                self.assertEqual(group[field], outcome[field], (key, field))
            for field in (*brep_capture.DECISIONS, "event_stop", "endpoints"):
                self.assertEqual(before[field], after[field], (key, field))

    def render_shots(self, component, size, policy, profile=None, budget=None):
        limit = size * size
        env = brep_capture.environment(policy, 2, limit)
        if profile:
            env["LIBRT_BREP_PROFILE"] = profile
        if budget is not None:
            env["LIBRT_BREP_DIRECTIONAL_GRAZING_BOX_BUDGET"] = str(budget)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "render.pix"
            log, _ = brep_capture.run([self.rt, "-B", "-R", "-P", "2", "-s", str(size),
                                       "-l", "2", "-o", path, self.db, component], env)
            return self.index_shots(*brep_capture.parse(log, limit)), path.read_bytes(), log

    @staticmethod
    def counts_by_stage(output):
        return {k: int(v) for k, v in re.findall(r"BREP selective stage=(\S+) calls=(\d+)", output)}

    def test_selective_profile(self):
        size = 16
        base, control, quiet = self.render_shots(self.component, size, "selective")
        actual, profiled, log = self.render_shots(self.component, size, "selective", "selective")
        staged, lazy, stages = self.render_shots(self.component, size, "selective-topology", "cells")
        self.assertEqual(control, profiled)
        self.assertEqual(control, lazy)
        self.assert_same_shots(base, staged)
        cells = self.counts_by_stage(stages)
        self.assertEqual(cells["build"], 1)
        self.assertEqual(cells["topology-build"], 0)
        self.assertEqual(cells["edges"], 0)
        self.assertGreater(cells["cell"], 0)
        self.assertLessEqual(cells["walk"], cells["probe"])
        self.assertLessEqual(cells["probe"] + cells["cache-shortcut"], cells["decision"])
        self.assertLessEqual(cells["repeat-binding"], cells["binding"])
        self.assertLessEqual(cells["reproject"], cells["project"])
        self.assertLessEqual(cells["project"], cells["refine"])
        self.assertEqual(cells["hull-bound"], cells["hull-clear"] + cells["jacobian"])
        self.assertLessEqual(cells["probe-trigger"], cells["route-trigger"])
        self.assert_same_shots(base, actual)
        self.assertNotIn("BREP selective stage=", quiet)
        counts = self.counts_by_stage(log)
        self.assertNotIn("probe", counts)
        for name in ("shot", "pin", "decision", "requested", "published"):
            self.assertEqual(cells[name], counts[name], name)
        self.assertEqual(counts["shot"], len(base))
        # A routing audit would pin every shot, even empty rays.
        self.assertLess(counts["pin"], counts["shot"])
        self.assertEqual(counts["build"], 1)
        self.assertEqual(counts["pin"], counts["build"] + counts["wait"] + counts["ready"])
        self.assertEqual(counts["pin"], counts["release"])
        self.assertEqual(counts["decision"], sum(s["routed"] for s, _ in base.values()))
        self.assertEqual(counts["published"], sum(g["published"] != "fast" for _, g in base.values()))

    def check_directional_profile(self, log, stages):
        steps = Counter()
        for name, count in re.findall(r"BREP directional order=\d+x\d+ step=(\S+) calls=(\d+)", log):
            steps[name] += int(count)
        self.assertEqual(steps["first"], stages["restrict-pair"])
        self.assertEqual(steps["second"] + steps["first-failed"], steps["first"])
        self.assertEqual(steps["tight"], stages["tighten"])
        self.assertEqual(steps["hull"], stages["hull-bound"])
        self.assertEqual(steps["first-clear"] + steps["second-clear"], stages["hull-clear"])
        self.assertLessEqual(steps["eligible"], steps["first-clear"])
        self.assertLessEqual(steps["both-clear"], steps["first-clear"])
        self.assertLessEqual(steps["masked-failure"], steps["second-failed"])
        self.assertEqual(steps["derivatives"], stages["jacobian"])
        self.assertEqual(steps["rotated"] + steps["derivative-failed"], steps["derivatives"])
        self.assertEqual(steps["determinant"] + steps["rotated-clear"], steps["rotated"])
        self.assertLessEqual(steps["transverse"], steps["determinant"])
        return steps

    def test_directional_proof_cache(self):
        # This sphere revisits spans in both identical and distinct UV boxes.
        # Exercise exhaustion and the first box past the continuation threshold.
        component = "sphere_001.s"
        size = 32
        for budget in (None, 1, 257):
            with self.subTest(budget=budget):
                base, control, before = self.render_shots(
                    component, size, "selective-topology", "cells", budget)
                actual, cached, after = self.render_shots(
                    component, size, "selective-proof", "directional", budget)
                self.assertNotIn("BREP directional order=", before)
                self.assertEqual(control, cached)
                self.assert_same_shots(base, actual)
                old = self.counts_by_stage(before)
                new = self.counts_by_stage(after)
                steps = self.check_directional_profile(after, new)
                self.assertEqual(steps.pop("shared-intervals"), 0)
                reused, image, log = self.render_shots(
                    component, size, "selective-intervals", "directional", budget)
                self.assertEqual(cached, image)
                self.assert_same_shots(actual, reused)
                shared = self.check_directional_profile(log, self.counts_by_stage(log))
                self.assertEqual(shared.pop("shared-intervals"), new["jacobian"])
                self.assertEqual(steps, shared)
                self.assertEqual(old["proof-hit"], 0)
                self.assertEqual(old["refine"], new["refine"] + new["proof-hit"])
                self.assertEqual(old["hull-bound"], new["hull-bound"] + new["proof-boxes"])
                # A reused subtree can contain tight terminal restrictions.
                self.assertLessEqual(new["tighten"], old["tighten"])
                self.assertLessEqual(old["tighten"] - new["tighten"], new["proof-boxes"])
                for name in ("cell", "binding", "probe-trigger", "route-trigger",
                             "requested", "published"):
                    self.assertEqual(old[name], new[name], name)
                if budget is None:
                    self.assertGreater(new["jacobian"], 0)
                    self.assertGreater(steps["eligible"], 0)
                    self.assertGreater(new["proof-boxes"], 0)
                    self.assertGreater(new["proof-budget"], 0)
                    self.assertLess(new["restrict-pair"], old["restrict-pair"])

    def test_deferred_topology(self):
        for evict in (False, True):
            with self.subTest(evict=evict):
                env = brep_capture.environment("selective-topology", 2, 0)
                if evict:
                    env["LIBRT_BREP_CERT_CACHE_BYTES"] = "0"
                subprocess.run([self.replay, "--deferred-recovery-only", "--surface-tree-depth=2"],
                               env=env, check=True)

    def test_event_contraction(self):
        def by_ray(policy):
            archive, _, _ = self.capture(policy, 16 * 16)
            return self.index_shots(archive["groups"], archive["shots"]), archive

        base, archive = by_ray("base")
        # The early proof replaces expansion work on regular streams.
        # With the late retry off, even the original stops must survive.
        early, _ = by_ray("early")
        self.assert_same_shots(base, early)

        trial, _ = by_ray("contract")
        self.assertEqual(base.keys(), trial.keys())
        recovered = set()
        for key, (before, group) in base.items():
            after, outcome = trial[key]
            left, right = before["endpoints"], after["endpoints"]
            self.assert_close_endpoints(left, right)
            if group["published"] != outcome["published"]:
                self.assertEqual(group["fallback"], brep_capture.EVENT_CLASS)
                self.assertEqual(outcome["published"], "prepared")
                self.assertIsNone(after["event_stop"])
                recovered.add(group["reason"])
            else:
                self.assertEqual(before["event_stop"], after["event_stop"])
                self.assertEqual(group["fallback"], outcome["fallback"])
                self.assertEqual(left, right)
        self.assertIn("ambiguous-material-gap", recovered)
        self.assertIn("expected-entry", recovered)

        # Raise the model tolerance to the measured chord length. Even a
        # tighter enclosure must not promote an unresolved contact.
        shortest, key = min((exit_t - entry, key) for key, (shot, _) in base.items()
                            for entry, exit_t in zip(shot["endpoints"][::2], shot["endpoints"][1::2]))
        thin_shot = base[key][0]
        self.assertGreater(shortest, 0)
        self.assertLessEqual(shortest, 2 * thin_shot["tolerance"])

        def at_threshold(policy):
            groups, (record,), _ = brep_capture.observe(
                self.replay, self.db, archive, [thin_shot], policy, shortest)
            group = groups[record["group"]]
            self.assertEqual(group["reason"], "ambiguous-material-gap")
            self.assertEqual(group["published"], "fast")
            return record["event_stop"], record["endpoints"]

        original = at_threshold("base")
        for policy in ("contract", "early"):
            self.assertEqual(original, at_threshold(policy))

    def test_candidate_replay(self):
        # Compare whole partitions even when the two policies choose
        # different publication paths. Include empty rays in the sample.
        data, _, _ = self.capture("candidate", 16 * 16)
        self.assertFalse(any(group["omitted"] for group in data["groups"]))
        self.assertTrue(any(shot["routed"] for shot in data["shots"]))
        self.assertTrue(any(not shot["endpoints"] for shot in data["shots"]))
        _, prepared, _ = brep_capture.observe(
            self.replay, self.db, data, data["shots"], "refine-contract-early",
            data["shots"][0]["tolerance"])
        for shot, control in zip(data["shots"], prepared, strict=True):
            self.assertEqual(shot["ray"], control["ray"])
            self.assert_close_endpoints(shot["endpoints"], control["endpoints"])

    def test_recovery_controls(self):
        # Ordinary rays, misses and event-class stops must take the same
        # paths with each retry method, including the original diagnostics.
        control, image, _ = self.render_shots(self.component, 16, "candidate")
        for policy in ("candidate-local", "candidate-whole", "grazing-local",
                       "grazing-singleton", "near-hit-local", "near-hit-unique",
                       "exterior-guarded", "exterior-transfer", "exterior-unique",
                       "exterior-periodic", "exterior-pairs", "exterior-fold",
                       "exterior-conflict", "exterior-unique-audit",
                       "exterior-periodic-audit", "exterior-join-audit", "near-hit-audit",
                       "paired-discard-audit", "exterior-void-audit"):
            actual, pixels, _ = self.render_shots(self.component, 16, policy)
            self.assertEqual(image, pixels)
            self.assert_same_shots(control, actual)

    def test_crossing_study(self):
        shots, _, _ = self.render_shots(self.component, 8, "fast")
        hits = [shots[key][0] for key in sorted(shots) if shots[key][0]["endpoints"]]
        # Follow the production hits with a ray pointing away from the fixture.
        data = "".join(" ".join(map(str, hit["ray"])) + "\n" for hit in hits)
        data += "100000 100000 100000 1 0 0\n"
        command = [self.replay, "--surface-tree-depth=2", "--crossing-study",
                   self.db, self.component, "0.0005"]
        result = subprocess.run(command, env=brep_capture.environment("exterior-guarded", 2, 64),
                                input=data, text=True, capture_output=True, check=True)
        rows = list(csv.DictReader(result.stdout.splitlines()))
        self.assertEqual({int(r["shot"]) for r in rows}, set(range(len(hits) + 1)))
        self.assertEqual([r["stage"] for r in rows if int(r["shot"]) == len(hits)], ["empty"])
        raw = [r for r in rows if r["stage"] == "raw"]
        self.assertTrue(raw)
        for row in rows:
            self.assertNotIn(None, row)
            self.assertNotIn(None, row.values())
            self.assertEqual(row["truncated"], "0")
            shot = int(row["shot"])
            expected = hits[shot]["endpoints"] if shot < len(hits) else []
            self.assert_close_endpoints(expected, list(map(float, row["fast_mm"].split())))
            if row["stage"] != "prepared":
                self.assertFalse(row["chart"] or row["cell_status"] or row["trim_u_min"])
        for row in raw:
            self.assertTrue(row["parity"])
            self.assertLessEqual(float(row["residual_mm"]), 5e-6)
        prepared = [r for r in rows if r["stage"] == "prepared"]
        self.assertTrue(any(r["chart"] == "identity" and r["trim_u_min"] for r in prepared))
        self.assertTrue(any(r["chart"] == "periodic" for r in prepared))
        for row in prepared:
            self.assertTrue(row["chart"] and row["cell_status"])
            if not row["trim_u_min"]:
                self.assertIn(row["cell_status"], ("unavailable", "support", "bracket", "boundary", "parameter"))
                continue
            for axis in ("u", "v"):
                for chart in ("nurbs", "trim"):
                    prefix = f"{chart}_{axis}"
                    self.assertLess(float(row[prefix + "_min"]), float(row[prefix + "_max"]))
                if row["chart"] == "identity":
                    for end in ("min", "max"):
                        self.assertEqual(row[f"trim_{axis}_{end}"], row[f"nurbs_{axis}_{end}"])

    def test_near_hit_audit(self):
        for policy in ("near-hit-audit", "paired-discard-audit"):
            archive, path, _ = self.capture(policy, 4)
            self.assertEqual(archive["policy"], policy)
            report = path.with_name(f"{policy}.log").read_text(encoding="utf-8")
            for line in report.splitlines():
                self.assertTrue(line.startswith("BREP near audit "))
                self.assertIn(" lost=", line)
                self.assertIn(" fallback=", line)
                if policy == "paired-discard-audit":
                    self.assertEqual(line.count(" discard="), 2)
                    self.assertIn(" prior=", line)

    def test_production_replay(self):
        data, path, command = self.capture("base", 4)
        self.assertTrue(any(g["omitted"] for g in data["groups"]))
        self.assertEqual(sum(s["control"] for s in data["shots"]), data["limit"])

        def reject(why):
            path.write_text(json.dumps(data), encoding="utf-8")
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(why, result.stdout + result.stderr)

        # A chord enclosure straddles tolerance on this fixture.
        # Its blocker is the exit in the sorted certification stream.
        blocked = next(s for s in data["shots"]
                       if data["groups"][s["group"]]["reason"] == "ambiguous-material-gap")
        stop = blocked["event_stop"]
        self.assertGreater(stop["event"], 0)
        self.assertGreaterEqual(min(stop[k] for k in ("face", "span", "root", "box")), 0)
        self.assertLessEqual(stop["t_min"] - stop["previous_t_max"], blocked["tolerance"])
        self.assertGreaterEqual(stop["t_max"] - stop["previous_t_min"], blocked["tolerance"])
        self.assertTrue(all((r["event_stop"] is not None) ==
                            (data["groups"][r["group"]]["fallback"] == brep_capture.EVENT_CLASS)
                            for r in data["shots"]))
        stop["span"] += 1
        reject("event_stop")
        stop["span"] -= 1
        bucket = data["groups"][blocked["group"]]
        reason = bucket["reason"]
        bucket["reason"] = "expected-entry"
        reject("reason")
        bucket["reason"] = reason

        # Earlier archives provide no evidence to compare. The separate
        # report must use the captured workers, even on serial replay.
        legacy = json.loads(json.dumps(data))
        legacy["format"] = brep_capture.LEGACY_FORMAT
        for group in legacy["groups"]:
            del group["reason"]
        for sample in legacy["shots"]:
            del sample["event_stop"]
        path.write_text(json.dumps(legacy), encoding="utf-8")
        evidence = path.parent / "evidence.json"
        subprocess.run([*command, "--evidence", evidence], check=True)
        report = json.loads(evidence.read_text(encoding="utf-8"))
        self.assertEqual(report["capture_sha256"], brep_capture.digest(path))
        expected = [dict(worker=r["worker"], serial=r["serial"],
                         reason=data["groups"][r["group"]]["reason"], **r["event_stop"])
                    for r in data["shots"] if r["event_stop"]]
        self.assertEqual(report["event_stops"], expected)

        shot = next(s for s in data["shots"] if s["endpoints"])
        entry = shot["endpoints"][0]
        shot["endpoints"][0] = entry + 1.0
        reject("endpoints")
        shot["endpoints"][0] = entry
        group = data["groups"][shot["group"]]
        group["fallback"] += 1
        reject("fallback")
        repeated = next(s for s in data["shots"] if data["groups"][s["group"]]["kept"] > 1)
        data["shots"].remove(repeated)
        reject("incomplete outcome sample")


if __name__ == "__main__":
    unittest.main()
