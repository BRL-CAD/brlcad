# BRL-CAD
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License
# version 2.1 as published by the Free Software Foundation.

"""Run with rt and rt_brep_ray from the same build on PATH."""

import json
import os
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

    def capture(self, policy, limit):
        rt = os.environ.get("BREP_CAPTURE_RT", "rt")
        driver = [sys.executable, str(Path(brep_capture.__file__))]
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        output = Path(work.name) / "run"
        subprocess.run([*driver, "render", rt, self.db,
                        "recursive_child_linkage_complex_subtractions.s", output,
                        "--size", "16", "--workers", "2", "--limit", str(limit),
                        "--policy", policy, "--control"], check=True)
        path = output / "capture.json"
        command = [*driver, "replay", self.replay, self.db, path]
        subprocess.run(command, check=True)
        return json.loads(path.read_text(encoding="utf-8")), path, command

    def test_event_contraction(self):
        def by_ray(policy):
            # This single-instance fixture has at most one shot per pixel.
            archive, _, _ = self.capture(policy, 16 * 16)
            self.assertFalse(any(g["omitted"] for g in archive["groups"]))
            result = {}
            for shot in archive["shots"]:
                key = shot["x"], shot["y"], tuple(shot["ray"])
                self.assertNotIn(key, result)
                result[key] = shot, archive["groups"][shot["group"]]
            return result, archive

        base, archive = by_ray("base")
        # The early proof replaces expansion work on regular streams.
        # With the late retry off, even the original stops must survive.
        early, _ = by_ray("early")
        self.assertEqual(base.keys(), early.keys())
        for key, (before, group) in base.items():
            after, outcome = early[key]
            for field in ("published", "fallback", "detail", "hit", "reason"):
                self.assertEqual(group[field], outcome[field], (key, field))
            for field in (*brep_capture.DECISIONS, "event_stop", "endpoints"):
                self.assertEqual(before[field], after[field], (key, field))

        trial, _ = by_ray("contract")
        self.assertEqual(base.keys(), trial.keys())
        recovered = set()
        for key, (before, group) in base.items():
            after, outcome = trial[key]
            left, right = before["endpoints"], after["endpoints"]
            self.assertEqual(len(left), len(right))
            for a, b in zip(left, right):
                self.assertAlmostEqual(a, b, delta=5e-6)  # brep_replay.py threshold in mm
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
