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

"""Check centroidal inertia, radii of gyration, and sampling intervals."""

import json
import math
import os
from contextlib import contextmanager
from pathlib import Path
import subprocess
import sys
import tempfile


INERTIA_COMPONENTS = ((0, 0, "xx"), (1, 1, "yy"), (2, 2, "zz"),
                      (0, 1, "xy"), (0, 2, "xz"), (1, 2, "yz"))
# Each 100 x 200 x 300 mm box weighs 6000 g.  Their centers are separated
# by (400, 600, 700) mm; the combined tensor is about their common centroid.
BOX_MASS = 6000
BOX_INERTIA = ((65000000, 0, 0), (0, 50000000, 0), (0, 0, 25000000))
COMBINED_INERTIA = ((2680000000, -720000000, -840000000),
                    (-720000000, 2050000000, -1260000000),
                    (-840000000, -1260000000, 1610000000))


@contextmanager
def temporary_working_directory(prefix):
    previous_directory = Path.cwd()
    with tempfile.TemporaryDirectory(prefix=prefix) as directory:
        os.chdir(directory)
        try:
            yield
        finally:
            os.chdir(previous_directory)


def run(command, *, input_text=None):
    result = subprocess.run(command, input=input_text, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if result.returncode:
        raise AssertionError(f"{command!r} failed:\n{result.stdout}")
    return result.stdout


def close(actual, expected):
    if not math.isclose(actual, expected, rel_tol=1e-9, abs_tol=1e-2):
        raise AssertionError(f"Expected {expected}, got {actual}")


def tensor_close(actual, expected):
    for row in range(3):
        for column in range(3):
            close(actual[row][column], expected[row][column])


def radii_close(actual, tensor, mass):
    assert len(actual) == 3
    for axis, radius in enumerate(actual):
        close(radius, math.sqrt(tensor[axis][axis] / mass))


def report(gqa, label, objects, options):
    filename = f"{label}.json"
    output = run([gqa, "--analyze", "--measure", "mass,centroid,moments", *options,
                  "--json", filename, "inertia.g", *objects])
    data = json.loads(Path(filename).read_text())
    assert data["schema_version"] == 3
    assert data["measurement_conventions"]["inertia_reference"] == "centroid"
    assert data["measurement_conventions"]["inertia_axes"] == "model axes"
    assert "Inertia tensor about centroid" in output
    return data, output


def check_translation(gqa, sampler, options, translated="translated.r"):
    first, _ = report(gqa, f"{sampler}-centered", ["centered.r"], options)
    moved, _ = report(gqa, f"{sampler}-translated", [translated], options)
    for scope in ("model", "object_results", "regions"):
        left = first[scope] if scope == "model" else first[scope][0]
        right = moved[scope] if scope == "model" else moved[scope][0]
        if translated == "translated.r":
            tensor_close(left["inertia_tensor_g_mm2"], right["inertia_tensor_g_mm2"])
        else:
            # At this offset a double has about 1e-7 mm spatial resolution.
            # Allow that ray-coordinate rounding, while rejecting cancellation
            # of the much larger moments about the database origin.
            scale = max(BOX_INERTIA[axis][axis] for axis in range(3))
            for row, column, _ in INERTIA_COMPONENTS:
                assert abs(left["inertia_tensor_g_mm2"][row][column] -
                           right["inertia_tensor_g_mm2"][row][column]) < scale * 1e-6
            for axis in range(3):
                assert math.isclose(right["centroid_mm"][axis] - 1e9,
                                    left["centroid_mm"][axis], abs_tol=1e-4)
    return first, moved


def main():
    gqa, mged = (str(Path(argument).resolve()) for argument in sys.argv[1:])
    with temporary_working_directory("gqa-inertia-"):
        Path("density.txt").write_text("5 1 solid\n")
        run([mged, "-c", "inertia.g"], input_text="""
units mm
bo -i u c _DENSITIES density.txt
in centered.s rpp -50 50 -100 100 -150 150
r centered.r u centered.s
adjust centered.r GIFTmater 5
in translated.s rpp 350 450 500 700 550 850
r translated.r u translated.s
adjust translated.r GIFTmater 5
in distant.s rpp 999999950 1000000050 999999900 1000000100 999999850 1000000150
r distant.r u distant.s
adjust distant.r GIFTmater 5
in separated.s rpp 999999999950 1000000000050 -100 100 -150 150
r separated.r u separated.s
adjust separated.r GIFTmater 5
in sliver.s rpp 0 1000000 0 1 0 1
r sliver.r u sliver.s
adjust sliver.r GIFTmater 5
q
""")

        grid = ["--sampler", "grid", "--spacing", "25", "--refine", "0"]
        combined, output = report(gqa, "combined", ["centered.r", "translated.r"], grid)
        tensor_close(combined["model"]["inertia_tensor_g_mm2"], COMBINED_INERTIA)
        radii_close(combined["model"]["radii_of_gyration_mm"], COMBINED_INERTIA, 2 * BOX_MASS)
        text_radii = next(line for line in output.splitlines()
                          if line.startswith("Radii of gyration about centroid (X Y Z, mm):"))
        radii_close(list(map(float, text_radii.split(":", 1)[1].split())),
                    COMBINED_INERTIA, 2 * BOX_MASS)
        for result in combined["object_results"] + combined["regions"]:
            tensor_close(result["inertia_tensor_g_mm2"], BOX_INERTIA)
            radii_close(result["radii_of_gyration_mm"], BOX_INERTIA, BOX_MASS)
        # A single common origin still loses each small object's tensor when
        # an assembly spans a much larger scale than its individual regions.
        for objects in (["centered.r", "separated.r"], ["separated.r", "centered.r"]):
            separated, _ = report(gqa, "separated", objects,
                                  ["--spacing", "1e12", "--refine", "0"])
            for result in separated["object_results"] + separated["regions"]:
                if result.get("object", result.get("path", "")).endswith("separated.r"):
                    close(result["mass_g"], BOX_MASS)
                    tensor_close(result["inertia_tensor_g_mm2"], BOX_INERTIA)
        check_translation(gqa, "grid", grid)
        check_translation(gqa, "rotated", ["--sampler", "grid-rotated",
                                           "--spacing", "25", "--refine", "0"])
        crofton = ["--sampler", "crofton", "--sequence", "random",
                   "--seed", "42", "--rays", "32000"]
        check_translation(gqa, "crofton", crofton)
        for sampler, options in (("grid-distant", grid),
                                 ("rotated-distant", ["--sampler", "grid-rotated",
                                                      "--spacing", "25", "--refine", "0"]),
                                 ("crofton-distant", crofton),
                                 ("uncertainty-distant", crofton + ["--uncertainty"])):
            first, moved = check_translation(gqa, sampler, options, "distant.r")
            if sampler == "uncertainty-distant":
                for left, right in zip(first["sampling_uncertainty"]["intervals"],
                                       moved["sampling_uncertainty"]["intervals"]):
                    assert left["metric"] == right["metric"]
                    assert math.isclose(left["half_width"], right["half_width"],
                                        rel_tol=1e-5, abs_tol=0.1)
                    if ".centroid_" in left["metric"]:
                        assert math.isclose(right["estimate"] - 1e9,
                                            left["estimate"], abs_tol=1e-4)
                left_region = first["sampling_uncertainty"]["centroid_regions"][0]
                right_region = moved["sampling_uncertainty"]["centroid_regions"][0]
                assert math.isclose(left_region["radius_mm"],
                                    right_region["radius_mm"], rel_tol=1e-5,
                                    abs_tol=0.1)
                for left, right in zip(left_region["estimate_mm"],
                                       right_region["estimate_mm"]):
                    assert math.isclose(right - 1e9, left, abs_tol=1e-4)
        first, moved = check_translation(gqa, "uncertainty", crofton +
                                         ["--uncertainty", "--accuracy-scope", "all"])
        first_intervals = {item["metric"]: item for item in
                           first["sampling_uncertainty"]["intervals"]}
        moved_intervals = {item["metric"]: item for item in
                           moved["sampling_uncertainty"]["intervals"]}
        for row, column, name in INERTIA_COMPONENTS:
            key = f"model.inertia_{name}_g_mm2"
            left, right = first_intervals[key], moved_intervals[key]
            assert left["estimate"] is not None and right["estimate"] is not None
            close(left["estimate"], first["model"]["inertia_tensor_g_mm2"][row][column])
            close(left["estimate"], right["estimate"])
            close(left["half_width"], right["half_width"])

        empty, output = report(gqa, "no-hits", ["sliver.r"],
                               ["--sampler", "crofton", "--sequence", "random",
                                "--line-domain", "sphere", "--seed", "42",
                                "--rays", "160", "--uncertainty"])
        assert empty["model"]["mass_g"] == 0
        assert empty["model"]["inertia_tensor_g_mm2"] is None
        assert empty["model"]["radii_of_gyration_mm"] is None
        assert "Radii of gyration about centroid: undefined (zero mass)" in output
        for interval in empty["sampling_uncertainty"]["intervals"]:
            if ".inertia_" in interval["metric"]:
                assert interval["estimate"] is None
    print("PASS: centroidal inertia reports and intervals")


if __name__ == "__main__":
    main()
