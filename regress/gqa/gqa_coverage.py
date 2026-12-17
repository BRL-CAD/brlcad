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

"""Calibrate pointwise intervals and joint centroid regions on analytic geometry."""

import argparse
import collections
import json
import math
import os
from contextlib import contextmanager
from pathlib import Path
import tempfile

from gqa_crofton_box import run


@contextmanager
def temporary_working_directory(prefix):
    previous_directory = Path.cwd()
    with tempfile.TemporaryDirectory(prefix=prefix) as directory:
        os.chdir(directory)
        try:
            yield
        finally:
            os.chdir(previous_directory)

MINIMUM_TRIALS = 32
MINIMUM_RAYS = 32  # Two samples for each of the sixteen replications.
MINIMUM_COVERAGE_FRACTION = 0.8
ADAPTIVE_VOLUME_FRACTION = 0.02


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gqa", type=Path)
    parser.add_argument("mged", type=Path)
    parser.add_argument("--qmc", action="store_true")
    parser.add_argument("--adaptive", action="store_true",
                        help="use pilot planning with a two percent volume target")
    parser.add_argument("--trials", type=int, default=64)
    parser.add_argument("--rays", type=int, default=32768)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.trials < MINIMUM_TRIALS or args.rays < MINIMUM_RAYS:
        parser.error("use at least 32 trials and 32 rays")
    gqa, mged = str(args.gqa.resolve()), str(args.mged.resolve())
    output = args.output.resolve() if args.output else None
    sequences = ["random", "qmc"] if args.qmc else ["random"]
    results = []
    failures = []
    with temporary_working_directory("gqa-coverage-"):
        Path("density.txt").write_text("5 1 solid\n")
        sine, cosine = 0.5, math.sqrt(3) / 2
        corners = []
        for z in (-150, 150):
            for x, y in ((-50, -100), (50, -100), (50, 100), (-50, 100)):
                corners.extend((100 + cosine*x - sine*y,
                                200 + sine*x + cosine*y, 300 + z))
        points = " ".join(str(value) for value in corners)
        run([mged, "-c", "coverage.g"], input_text=f"""
units mm
in outer.s sph 120 -40 30 100
in inner.s sph 120 -40 30 50
in rotated.s arb8 {points}
r sphere.r u outer.s
r shell.r u outer.s - inner.s
r rotated.r u rotated.s
adjust sphere.r GIFTmater 5
adjust shell.r GIFTmater 5
adjust rotated.r GIFTmater 5
q
""")
        sphere_volume = 4 * math.pi * 100**3 / 3
        shell_volume = 4 * math.pi * (100**3 - 50**3) / 3
        sphere_inertia = 0.4 * sphere_volume / 1000 * 100**2
        shell_inertia = 8 * math.pi * (100**5 - 50**5) / 15000

        def truth(volume, area, centroid, diagonal, xy=0):
            return dict(zip(
                ("volume_mm3", "mass_g", "area_mm2", "centroid_x_mm",
                 "centroid_y_mm", "centroid_z_mm", "volume_centroid_x_mm",
                 "volume_centroid_y_mm", "volume_centroid_z_mm",
                 "inertia_xx_g_mm2",
                 "inertia_yy_g_mm2", "inertia_zz_g_mm2", "inertia_xy_g_mm2",
                 "inertia_xz_g_mm2", "inertia_yz_g_mm2"),
                (volume, volume/1000, area, *centroid, *centroid,
                 *diagonal, xy, 0, 0)))

        fixtures = {
            "sphere.r": truth(sphere_volume, 4*math.pi*100**2, (120, -40, 30),
                              (sphere_inertia,)*3),
            "shell.r": truth(shell_volume, 4*math.pi*(100**2 + 50**2),
                             (120, -40, 30), (shell_inertia,)*3),
            "rotated.r": truth(6000000, 220000, (100, 200, 300),
                               (61250000, 53750000, 25000000), sine*cosine*15000000),
        }
        for sequence in sequences:
            for region, expected in fixtures.items():
                covered = collections.Counter()
                available = collections.Counter()
                worst_scaled_error = collections.defaultdict(float)
                target = (["--absolute-error",
                           f"volume={ADAPTIVE_VOLUME_FRACTION * expected['volume_mm3']}"]
                          if args.adaptive else [])
                for seed in range(args.trials):
                    run([gqa, "--analyze", "--measure",
                         "volume,mass,area,centroid,volume-centroid,moments",
                         "--sampler", "crofton", "--sequence", sequence, "--seed", str(seed),
                         "--rays", str(args.rays), "--uncertainty", "--accuracy-scope", "all",
                         *target, "--density", "density.txt", "--json", "report.json", "coverage.g", region])
                    report = json.loads(Path("report.json").read_text())
                    model = report["model"]
                    uncertainty = report["sampling_uncertainty"]
                    if args.adaptive:
                        targets = [interval for interval in uncertainty["intervals"]
                                   if interval["target_met"] is not None]
                        assert bool(uncertainty["pilot_rays"]) and len(targets) == 3
                        assert (uncertainty["pilot_rays"] + uncertainty["production_rays"] +
                                uncertainty["unused_rays"]) == args.rays
                        assert ((uncertainty["accuracy_status"] == "target_met") ==
                                all(interval["target_met"] for interval in targets))
                    for interval in uncertainty["intervals"]:
                        name = interval["metric"]
                        metric = name.rsplit(".", 1)[1]
                        scope = name.split(":", 1)[0].split(".", 1)[0]
                        key = f"{scope}.{metric}"
                        estimate, width = interval["estimate"], interval["half_width"]
                        if estimate is None or width is None:
                            continue
                        assert math.isfinite(estimate) and math.isfinite(width) and width >= 0
                        available[key] += 1
                        error = abs(estimate - expected[metric])
                        # Allow only floating-point rounding at an interval boundary.
                        rounding = 1e-10 * max(1, abs(expected[metric]))
                        covered[key] += error <= width + rounding
                        if metric.startswith("centroid_"):
                            value = model["centroid_mm"]["xyz".index(metric[9])]
                        elif metric.startswith("volume_centroid_"):
                            value = model["volume_centroid_mm"][
                                "xyz".index(metric[16])]
                        elif metric.startswith("inertia_"):
                            row, column = ("xyz".index(axis) for axis in metric[8:10])
                            value = model["inertia_tensor_g_mm2"][row][column]
                        else:
                            value = model[metric]
                        assert math.isclose(estimate, value, rel_tol=1e-9, abs_tol=1e-6)
                        if width > 0:
                            worst_scaled_error[key] = max(worst_scaled_error[key], error/width)
                    for collection, prefix in (("centroid_regions", "centroid"),
                                               ("volume_centroid_regions",
                                                "volume_centroid")):
                        for region_result in uncertainty[collection]:
                            name = region_result["metric"]
                            scope = name.split(":", 1)[0].split(".", 1)[0]
                            key = f"{scope}.{prefix}_vector_mm"
                            estimate = region_result["estimate_mm"]
                            radius = region_result["radius_mm"]
                            if estimate is None or radius is None:
                                continue
                            assert all(math.isfinite(value) for value in estimate)
                            assert math.isfinite(radius) and radius >= 0
                            available[key] += 1
                            truth_centroid = tuple(
                                expected[f"{prefix}_{axis}_mm"] for axis in "xyz")
                            error = math.dist(estimate, truth_centroid)
                            rounding = 1e-10 * max(
                                1, *(abs(value) for value in estimate))
                            covered[key] += error <= radius + rounding
                            if radius > 0:
                                worst_scaled_error[key] = max(
                                    worst_scaled_error[key], error/radius)
                # This deliberately broad smoke threshold detects major interval
                # failures.  It is not evidence of universal 95 percent coverage.
                minimum_covered = math.ceil(MINIMUM_COVERAGE_FRACTION * args.trials)
                assert len(available) == 3 * (len(expected) + 2)
                for key in sorted(available):
                    result = {"sequence": sequence, "fixture": region, "metric": key,
                              "available": available[key], "covered": covered[key],
                              "trials": args.trials, "worst_error_over_half_width": worst_scaled_error[key]}
                    results.append(result)
                    print(f"{sequence} {region} {key}: {covered[key]}/{args.trials}", flush=True)
                    if available[key] != args.trials or covered[key] < minimum_covered:
                        failures.append(result)
    if output:
        output.write_text(json.dumps({"rays": args.rays, "adaptive": args.adaptive,
                                      "results": results}, indent=2) + "\n")
    assert not failures, failures


if __name__ == "__main__":
    main()
