#!/usr/bin/env python3
# BRL-CAD
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions are met:
# 1. Redistributions of source code must retain the above copyright notice,
#    this list of conditions and the following disclaimer.
# 2. Redistributions in binary form must reproduce the above copyright notice,
#    this list of conditions and the following disclaimer in the documentation
#    and/or other materials provided with the distribution.
#
# THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR IMPLIED
# WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
# MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
# IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
# SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
# PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
# OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
# WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
# OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
# ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

"""Check weighted Crofton integrals against independent analytic geometry."""

import json
import math
import os
from contextlib import contextmanager
from pathlib import Path
import subprocess
import sys
import tempfile


@contextmanager
def temporary_working_directory(prefix):
    previous_directory = Path.cwd()
    with tempfile.TemporaryDirectory(prefix=prefix) as directory:
        os.chdir(directory)
        try:
            yield
        finally:
            os.chdir(previous_directory)


def run(command, *, input_text=None, success=True):
    result = subprocess.run(command, input=input_text, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            timeout=120)
    if (result.returncode == 0) != success:
        raise AssertionError(f"Unexpected exit {result.returncode}: {command!r}\n"
                             f"{result.stdout}")
    return result.stdout


def check(actual, expected, scale=None):
    # Fixed seeds and a generous accuracy tolerance test normalization and
    # attribution, not a promise that every 95% interval covers its target.
    if abs(actual - expected) > 0.05 * (abs(expected) if scale is None else scale):
        raise AssertionError(f"Expected {expected}, got {actual}")


def main():
    gqa, mged = (str(Path(argument).resolve()) for argument in sys.argv[1:3])
    sequences = ["random", "qmc"] if "--qmc" in sys.argv[3:] else ["random"]
    with temporary_working_directory("gqa-crofton-box-"):
        Path("density.txt").write_text("5 1 solid\n6 2 heavy\n")
        sine, cosine = 0.5, math.sqrt(3) / 2
        points = []
        for z in (-150, 150):
            for x, y in ((-50, -100), (50, -100), (50, 100), (-50, 100)):
                points.extend((cosine * x - sine * y, sine * x + cosine * y, z))
        rotated = " ".join(str(value) for value in points)
        run([mged, "-c", "box.g"], input_text=f"""
units mm
bo -i u c _DENSITIES density.txt
in box.s rpp -50 50 -100 100 -150 150
r box.r u box.s
adjust box.r GIFTmater 5
in rotated.s arb8 {rotated}
r rotated.r u rotated.s
adjust rotated.r GIFTmater 5
in outer.s sph 0 0 0 100
in inner.s sph 0 0 0 50
r sphere.r u outer.s
adjust sphere.r GIFTmater 5
r shell.r u outer.s - inner.s
adjust shell.r GIFTmater 5
in left.s rpp -300 -200 -100 100 -150 150
in right.s rpp 200 300 -100 100 -150 150
r pieces.r u left.s u right.s
adjust pieces.r GIFTmater 5
r left.r u left.s
adjust left.r GIFTmater 5
r right.r u right.s
adjust right.r GIFTmater 6
in long.s rpp 0 1000000 0 1 0 1
r long.r u long.s
adjust long.r GIFTmater 5
in covering.s rpp -200 200 -200 200 -200 200
r covering.r u covering.s
adjust covering.r GIFTmater 5
g nested_overlap.g box.r covering.r
in resolver_a.s rpp 0 30 40 100 30 50
in resolver_b.s rpp 0 50 10 70 40 90
in resolver_c.s rpp 40 70 40 60 20 40
r resolver_a.r u resolver_a.s
r resolver_b.r u resolver_b.s
r resolver_c.r u resolver_c.s
g resolver.g resolver_a.r resolver_b.r resolver_c.r
r empty.r u box.s - covering.s
adjust empty.r GIFTmater 5
q
""")
        sphere_v = 4 * math.pi * 100**3 / 3
        shell_v = 4 * math.pi * (100**3 - 50**3) / 3
        shell_i = 0.4 * shell_v / 1000 * (100**5 - 50**5) / (100**3 - 50**3)
        fixtures = (
            ("box.r", 6000000, 220000, (65000000, 50000000, 25000000), 0),
            ("rotated.r", 6000000, 220000, (61250000, 53750000, 25000000),
             sine * cosine * 15000000),
            ("sphere.r", sphere_v, 4 * math.pi * 100**2,
             (0.4 * sphere_v * 10,) * 3, 0),
            ("shell.r", shell_v, 4 * math.pi * (100**2 + 50**2), (shell_i,) * 3, 0),
            ("pieces.r", 12000000, 440000, (130000000, 850000000, 800000000), 0),
            ("long.r", 1000000, 4000002,
             (1000 / 6, 1000 * (1000000**2 + 1) / 12,
              1000 * (1000000**2 + 1) / 12), 0),
        )

        def report(region, sequence, domain=None, measures="volume,mass,area,centroid,moments"):
            command = [gqa, "--analyze", "--measure", measures, "--sampler", "crofton",
                       "--sequence", sequence, "--seed", "42", "--rays", "64000",
                       "--uncertainty", "--json", "report.json"]
            if domain:
                command += ["--line-domain", domain]
            run(command + ["box.g"] + ([region] if isinstance(region, str) else region))
            return json.loads(Path("report.json").read_text())

        def grid_report(region, sampler, spacing):
            run([gqa, "--analyze", "--measure", "volume,area", "--sampler", sampler,
                 "--spacing", spacing, "--refine", "0", "--json", "report.json",
                 "box.g", region])
            return json.loads(Path("report.json").read_text())

        # The corner cut out of the middle box removes and adds equal face
        # areas.  Resolve the overlap consistently with ordinary librt tracing;
        # always choosing the callback's first region loses 600 square mm.
        resolved = grid_report("resolver.g", "grid", "10")["model"]
        assert math.isclose(resolved["volume_mm3"], 189000, rel_tol=1e-9)
        assert math.isclose(resolved["area_mm2"], 7200 + 17000 + 3200, rel_tol=1e-9)

        # Area counts both sides of an internal region interface in addition
        # to the outer boundary, rather than only the assembly's silhouette.
        nested_area = 960000 + 2 * 220000
        for sampler in ("grid", "grid-rotated"):
            nested = grid_report("nested_overlap.g", sampler, "7")
            check(nested["model"]["volume_mm3"], 64000000)
            check(nested["model"]["area_mm2"], nested_area)

        for sequence in sequences:
            nested = report("nested_overlap.g", sequence, measures="volume,area")
            check(nested["model"]["volume_mm3"], 64000000)
            check(nested["model"]["area_mm2"], nested_area)
            for region, volume, area, diagonal, xy in fixtures:
                data = report(region, sequence)
                assert data["settings"]["line_domain"] == "box"
                model = data["model"]
                check(model["volume_mm3"], volume)
                check(model["mass_g"], volume / 1000)
                check(model["area_mm2"], area)
                tensor = model["inertia_tensor_g_mm2"]
                for axis in range(3):
                    check(tensor[axis][axis], diagonal[axis])
                check(tensor[0][1], xy, max(diagonal))
                intervals = {item["metric"]: item for item in
                             data["sampling_uncertainty"]["intervals"]}
                for key in ("volume_mm3", "mass_g", "area_mm2"):
                    assert math.isclose(intervals[f"model.{key}"]["estimate"],
                                        model[key], rel_tol=1e-9)
                for axis, name in enumerate(("xx", "yy", "zz")):
                    assert math.isclose(intervals[f"model.inertia_{name}_g_mm2"]["estimate"],
                                        tensor[axis][axis], rel_tol=1e-9)
                volume_error = abs(model["volume_mm3"] / volume - 1)
                area_error = abs(model["area_mm2"] / area - 1)
                inertia_error = max(abs(tensor[axis][axis] / diagonal[axis] - 1)
                                    for axis in range(3))
                print(f"PASS: {sequence} {region}: volume error {volume_error:.3%}, "
                      f"area error {area_error:.3%}, diagonal inertia error {inertia_error:.3%}")

            # Independent proposals should estimate the same quantities.
            sphere = report("box.r", sequence, "sphere")
            check(sphere["model"]["volume_mm3"], 6000000)
            check(sphere["model"]["area_mm2"], 220000)
            assert sphere["settings"]["line_domain"] == "sphere"
            empty = report("empty.r", sequence, measures="volume,area")
            assert empty["model"]["volume_mm3"] == 0
            assert all(item["half_width"] is None for item in
                       empty["sampling_uncertainty"]["intervals"])
            assembly = report(["left.r", "right.r"], sequence)
            check(assembly["model"]["mass_g"], 18000)
            check(assembly["model"]["centroid_mm"][0], 250 / 3)
            for axis, exact in enumerate((195000000, 1150000000, 1075000000)):
                check(assembly["model"]["inertia_tensor_g_mm2"][axis][axis], exact)
            for result in assembly["object_results"]:
                mass = 6000 if result["object"] == "left.r" else 12000
                check(result["mass_g"], mass)
                check(result["inertia_tensor_g_mm2"][0][0], mass * 130000 / 12)
        run([gqa, "--analyze", "--line-domain", "box", "box.g", "box.r"], success=False)
        run([gqa, "--analyze", "--sampler", "crofton", "--line-domain", "unknown",
             "box.g", "box.r"], success=False)


if __name__ == "__main__":
    main()
