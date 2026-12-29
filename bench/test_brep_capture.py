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

    def test_production_replay(self):
        root = Path(__file__).resolve().parents[1]
        db = root / "src/libbrep/tests/nurbs_csg.g"
        rt = os.environ.get("BREP_CAPTURE_RT", "rt")
        replay = os.environ.get("BREP_CAPTURE_REPLAY", "rt_brep_ray")
        driver = [sys.executable, str(Path(brep_capture.__file__))]
        with tempfile.TemporaryDirectory() as work:
            output = Path(work) / "run"
            subprocess.run([*driver, "render", rt, db,
                            "recursive_child_linkage_complex_subtractions.s", output,
                            "--size", "16", "--workers", "2", "--limit", "4",
                            "--control"], check=True)
            path = output / "capture.json"
            data = json.loads(path.read_text(encoding="utf-8"))
            self.assertTrue(any(g["omitted"] for g in data["groups"]))
            self.assertEqual(sum(s["control"] for s in data["shots"]), data["limit"])
            command = [*driver, "replay", replay, db, path]
            subprocess.run(command, check=True)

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
            evidence = output / "evidence.json"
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
