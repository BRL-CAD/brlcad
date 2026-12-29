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
            brep_capture.parse("BREP_CAPTURE_V1 group fast 6 5 0 15 275 1\n", 1)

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
