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

"""Check GQA semantics, output preservation, and NIRT replay compatibility."""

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


def run(command, *, input_text=None, success=True, env=None):
    result = subprocess.run(command, input=input_text, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            timeout=90, env=env)
    if result.returncode < 0 or (result.returncode == 0) != success:
        raise AssertionError(f"Unexpected exit {result.returncode}: {command!r}\n"
                             f"{result.stdout}")
    return result.stdout


def main():
    gqa, mged, nirt = (str(Path(argument).resolve()) for argument in sys.argv[1:])
    with temporary_working_directory("gqa-semantics-"):
        Path("density.txt").write_text("5 1 solid\n6 3 other\n7 0 massless\n124 1 obsolete\n")
        run([mged, "-c", "semantics.g"], input_text="""
units mm
in sliver.s rpp 0 1000000 0 1 0 1
r sliver.r u sliver.s
adjust sliver.r GIFTmater 5
r invalid.r u sliver.s
adjust invalid.r GIFTmater 123
r bad_los.r u sliver.s
adjust bad_los.r GIFTmater 5 los 0
r air.r u sliver.s
adjust air.r air 1 GIFTmater 123
in solid.s rpp 0 100 0 200 0 300
r named.r u solid.s
adjust named.r GIFTmater 123
material create named.material solid
attr set named.r material_name named.material
r conflict.r u solid.s
adjust conflict.r GIFTmater 6 los 50
attr set conflict.r material_name named.material
r massless.r u solid.s
adjust massless.r GIFTmater 7
r bad_reference.r u solid.s
adjust bad_reference.r GIFTmater 5
attr set bad_reference.r material_name nonexistent.material
r bad_name.r u solid.s
adjust bad_name.r GIFTmater 5
material create unknown.material absent
attr set bad_name.r material_name unknown.material
r ambiguous.r u solid.s
adjust ambiguous.r GIFTmater 5
material create duplicate.material duplicate
attr set ambiguous.r material_name duplicate.material
g nested.g named.r
g transformed.g nested.g
in sparse_a.s sph -3 -3 -3 1
in sparse_b.s sph 3 3 3 1
r sparse_a.r u sparse_a.s
r sparse_b.r u sparse_b.s
g sparse.g sparse_a.r sparse_b.r
in tiny.s sph 0 0 0 1
r tiny.r u tiny.s
in near_a.s sph 0 0 0 1
in near_b.s sph 1.5 1.5 0 1
r near_a.r u near_a.s
r near_b.r u near_b.s
g disjoint.g near_a.r near_b.r
in rare_hit.s rpp 0 100 0 1 0 1
r rare_hit.r u rare_hit.s
adjust rare_hit.r GIFTmater 5
r physical.r u solid.s
adjust physical.r GIFTmater 124
material create physical.material physical-solid
material set physical.material physical density 2
material set physical.material physical id 124
attr set physical.r material_name physical.material
r numeric.r u solid.s
adjust numeric.r GIFTmater 124
r implicit.r u solid.s
material create implicit.material implicit-solid
material set implicit.material physical density 3
attr set implicit.r material_name implicit.material
r invalid_physical.r u solid.s
material create invalid.material invalid-solid
material set invalid.material physical density nan
attr set invalid_physical.r material_name invalid.material
in void.s rpp 0 10 0 10 0 10
r void.r u void.s
adjust void.r air 1
in chamber.s rpp -1 21 -1 11 -1 11
in corridor.s rpp 10 20 0 10 0 10
r open_walls.r u chamber.s - void.s - corridor.s
r closed_walls.r u chamber.s - void.s
g exposed.g void.r open_walls.r
g enclosed.g void.r closed_walls.r
r isolated_air.r u solid.s
adjust isolated_air.r air 1
g mixed.g named.r isolated_air.r
q
""")

        def analyze(label, objects, options, *, success=True, density_file="density.txt"):
            filename = f"{label}.json"
            density = ["--density", density_file] if density_file else []
            output = run([gqa, "--analyze", *options, *density,
                          "--json", filename, "semantics.g", *objects], success=success)
            if not success:
                assert not Path(filename).exists(), "Invalid mass report was published"
                assert "gqa analysis (" not in output, "Failed analysis produced a successful summary"
                return output
            return json.loads(Path(filename).read_text())

        random = ["--sampler", "crofton", "--sequence", "random", "--seed", "42",
                  "--rays", "3200"]
        missed = analyze("missed", ["sliver.r"], random +
                         ["--line-domain", "sphere", "--measure", "volume,mass,area", "--uncertainty",
                          "--accuracy-scope", "all", "--absolute-error", "volume=0.000001"])
        assert missed["model"]["volume_mm3"] == 0
        uncertainty = missed["sampling_uncertainty"]
        assert uncertainty["accuracy_status"] == "insufficient_evidence"
        scopes = set()
        for interval in uncertainty["intervals"]:
            scopes.add(interval["metric"].split(".")[0].split(":")[0])
            assert interval["estimate"] is None
            assert interval["half_width"] is None
            assert interval["target_met"] is not True
        assert scopes == {"model", "object", "region"}

        for label, region, message in (("missing", "invalid.r", "Density 123"),
                                       ("los", "bad_los.r", "Invalid LOS 0")):
            output = analyze(label, [region], random + ["--measure", "mass"], success=False)
            assert message in output and region in output

        grid = ["--sampler", "grid", "--spacing", "25", "--refine", "0"]

        mass_properties = ["--measure", "mass,centroid,moments",
                           "--stability", "1e9"]
        stable_crofton = analyze("stable-mass-crofton", ["named.r"],
                                  mass_properties + ["--sampler", "crofton",
                                  "--sequence", "random", "--seed", "42",
                                  "--rays", "100000"])
        assert stable_crofton["settings"]["stopping_condition"] == "stable"
        assert stable_crofton["ray_count"] == 80000
        stable_grid = analyze("stable-mass-grid", ["named.r"],
                              mass_properties + ["--sampler", "grid",
                              "--spacing", "25", "--refine", "4"])
        assert stable_grid["settings"]["stopping_condition"] == "stable"
        assert stable_grid["grid_refinement"][-1]["stable_intervals"] == 2

        centroid_accuracy = analyze("centroid-accuracy", ["named.r"], random +
                                    ["--measure", "mass,centroid",
                                     "--absolute-error", "centroid=100"])
        centroid_uncertainty = centroid_accuracy["sampling_uncertainty"]
        assert centroid_uncertainty["accuracy_status"] == "target_met"
        assert centroid_uncertainty["centroid_coverage"] == \
            "joint_hotelling_t2_enclosing_sphere"
        centroid_regions = centroid_uncertainty["centroid_regions"]
        assert len(centroid_regions) == 1
        assert centroid_regions[0]["metric"] == "model.centroid_mm"
        assert centroid_regions[0]["radius_mm"] >= 0
        assert centroid_regions[0]["target_tolerance"] == 100
        assert centroid_regions[0]["target_met"] is True
        assert all(interval["target_tolerance"] is None for interval in
                   centroid_uncertainty["intervals"]
                   if ".centroid_" in interval["metric"])

        volume_centroid_grid = analyze(
            "volume-centroid-grid", ["bad_los.r"],
            grid + ["--measure", "volume,volume-centroid"], density_file=None)
        assert "centroid_mm" not in volume_centroid_grid["model"]
        assert all(math.isclose(actual, expected, abs_tol=1e-12)
                   for actual, expected in zip(
                       volume_centroid_grid["model"]["volume_centroid_mm"],
                       (500000, 0.5, 0.5)))
        volume_centroid_accuracy = analyze(
            "volume-centroid-accuracy", ["named.r"], random +
            ["--measure", "volume,volume-centroid", "--uncertainty",
             "--absolute-error", "volume-centroid=100"],
            density_file=None)
        volume_centroid_uncertainty = (
            volume_centroid_accuracy["sampling_uncertainty"])
        assert volume_centroid_uncertainty["accuracy_status"] == "target_met"
        assert volume_centroid_uncertainty["volume_centroid_coverage"] == (
            "joint_hotelling_t2_enclosing_sphere")
        assert volume_centroid_uncertainty["centroid_regions"] == []
        volume_centroid_regions = (
            volume_centroid_uncertainty["volume_centroid_regions"])
        assert len(volume_centroid_regions) == 1
        assert volume_centroid_regions[0]["metric"] == (
            "model.volume_centroid_mm")
        assert volume_centroid_regions[0]["radius_mm"] >= 0
        assert volume_centroid_regions[0]["target_tolerance"] == 100
        assert volume_centroid_regions[0]["target_met"] is True

        # Clipping a coarse cell to the model must also keep its ray nearby.
        for spacing in ("1e18", "1e20"):
            data = analyze(f"coarse-{spacing}", ["named.r"],
                           ["--measure", "volume", "--spacing", spacing, "--refine", "0"])
            assert math.isclose(data["model"]["volume_mm3"], 6000000, rel_tol=1e-12)

        sentinel = b"preserve existing plot and report\n"
        for mode in ("all", "representative"):
            prefix = f"staged-{mode}-"
            volume_plot = Path(prefix + "volume.plot3")
            volume_plot.write_bytes(sentinel)
            Path(prefix + "overlaps.plot3").mkdir()
            output = run([gqa, "--analyze", "--measure", "volume", "--check", "overlaps",
                          *grid, "--plot-mode", mode, "--plot-prefix", prefix,
                          "semantics.g", "named.r"], success=False)
            assert "Cannot open plot output" in output
            assert volume_plot.read_bytes() == sentinel
            assert not list(Path().glob(prefix + "*.gqa-tmp-*"))

            prefix = f"replace-{mode}-"
            volume_plot = Path(prefix + "volume.plot3")
            volume_plot.write_bytes(sentinel)
            Path("replace.json").write_bytes(sentinel)
            for _ in range(2):
                run([gqa, "--analyze", "--measure", "volume", *grid,
                     "--plot-mode", mode, "--plot-prefix", prefix, "--json", "replace.json",
                     "semantics.g", "named.r"])
                assert volume_plot.stat().st_size > 0
                assert volume_plot.read_bytes() != sentinel
                data = json.loads(Path("replace.json").read_text())
                assert math.isclose(data["model"]["volume_mm3"], 6000000, rel_tol=1e-12)

        Path("report-failure-volume.plot3").write_bytes(sentinel)
        run([gqa, "--analyze", "--measure", "volume", *grid,
             "--plot-prefix", "report-failure-", "--json", "missing/report.json",
             "semantics.g", "named.r"], success=False)
        assert Path("report-failure-volume.plot3").read_bytes() == sentinel
        assert not list(Path().glob("report-failure-*.gqa-tmp-*"))

        # Finite input can overflow during accumulation or tensor rollup.
        for sampler in (grid, random, random + ["--uncertainty"]):
            for measures, plot_mode in (("mass", "all"),
                                        ("mass,centroid,moments", "representative")):
                Path("overflow.txt").write_text("5 1e308 solid\n")
                Path("overflow.json").write_bytes(sentinel)
                Path("overflow-volume.plot3").write_bytes(sentinel)
                output = run([gqa, "--analyze", "--measure", "volume," + measures,
                              *sampler, "--density", "overflow.txt", "--json", "overflow.json",
                              "--plot-prefix", "overflow-", "--plot-mode", plot_mode,
                              "semantics.g", "named.r"],
                             success=False)
                assert "finite numerical range" in output
                assert Path("overflow.json").read_bytes() == sentinel
                assert Path("overflow-volume.plot3").read_bytes() == sentinel
                assert not list(Path().glob("overflow-*.gqa-tmp-*"))

        Path("overflow.txt").write_text("5 1e302 solid\n")
        data = analyze("finite-mass", ["named.r"], grid + ["--measure", "mass"],
                       density_file="overflow.txt")
        assert math.isclose(data["model"]["mass_g"], 6e305, rel_tol=1e-12)
        output = analyze("overflow-inertia", ["named.r"],
                         grid + ["--measure", "mass,centroid,moments"],
                         density_file="overflow.txt", success=False)
        assert "finite numerical range" in output

        overlap = [gqa, "--analyze", "--check", "overlaps", "--sampler", "crofton",
                   "--rays", "1000", "--json", "overlap.json", "semantics.g", "disjoint.g"]
        prng_env = dict(os.environ, LIBRT_CROFTON_USE_PRNG="1")
        run(overlap, env=prng_env)
        default = json.loads(Path("overlap.json").read_text())
        run(overlap + ["--sequence", "random"])
        explicit = json.loads(Path("overlap.json").read_text())
        assert default["sequence"] == explicit["sequence"] == "random"
        assert default["overlap_candidates"] == explicit["overlap_candidates"]
        assert len(default["overlap_candidates"]) == 1
        candidate = default["overlap_candidates"][0]
        assert candidate["overlap_events"] == 0 and candidate["fired_rays"] == 1000
        assert math.isclose(candidate["event_probability_upper_bound_95"],
                            -math.expm1(math.log(0.05) / 1000), rel_tol=1e-12)
        run(overlap + ["--time", "1000", "--sequence", "random"])
        timed = json.loads(Path("overlap.json").read_text())
        assert not timed["settings"]["targeted_overlap"]
        assert timed["settings"]["line_domain"] == "box"
        assert not timed["overlap_candidates"]

        replay = {"schema_version": 2, "rays": [
            {"ray_id": 7, "origin_mm": [150, 100, 150], "direction": [-1, 0, 0]}]}
        Path("replay.json").write_text(json.dumps(replay))
        for controls in ([], ["--replay", "replay.json", "--ray-id", "7"]):
            output = run([nirt, *controls], success=False)
            assert "database file is required" in output
        for controls in (["--replay", "replay.json", "--ray-id", "7"],
                         ["--replay=replay.json", "--ray-id=7"]):
            output = run([nirt, *controls, "semantics.g", "named.r"])
            assert "named.r" in output
        Path("--replay").write_text('fmt r ""\n')
        run([nirt, "-f", "--replay", "-e", "q", "semantics.g", "named.r"])
        for controls in (["--replay", "replay.json"], ["--ray-id", "7"]):
            run([nirt, *controls, "semantics.g", "named.r"], success=False)
        for ray_id in ("-1", " -1", "18446744073709551616"):
            output = run([nirt, "--replay", "replay.json", "--ray-id", ray_id,
                          "semantics.g", "named.r"], success=False)
            assert "--ray-id requires a nonnegative integer" in output

        Path("reports").mkdir()
        try:
            Path("report-alias").symlink_to("reports", target_is_directory=True)
        except OSError:
            print("SKIP: directory symlinks unavailable")
        else:
            # Both destinations are absent, so identity must come from their parents.
            output = run([gqa, "--analyze", "--measure", "volume", *grid,
                          "--json", "reports/result.json", "--invalid-rays",
                          "report-alias/result.json", "semantics.g", "named.r"], success=False)
            assert "distinct" in output
            assert not Path("reports/result.json").exists()
            output = run([gqa, "--analyze", "--measure", "volume", *grid,
                          "--plot-prefix", "reports/", "--json",
                          "report-alias/volume.plot3", "semantics.g", "named.r"], success=False)
            assert "distinct" in output
            assert not Path("reports/volume.plot3").exists()
            Path("reports/volume.plot3").write_text("preserve existing output")
            try:
                os.link("reports/volume.plot3", "reports/overlaps.plot3")
            except OSError:
                print("SKIP: hard links unavailable")
            else:
                output = run([gqa, "--analyze", "--measure", "volume", *grid,
                              "--check", "overlaps", "--plot-prefix", "reports/",
                              "semantics.g", "named.r"], success=False)
                assert "distinct" in output
                assert Path("reports/volume.plot3").read_text() == "preserve existing output"

        accuracy = ["--air", "exclude", "--accuracy-scope", "all",
                    "--absolute-error", "volume=1e20"]
        for label, objects in (("mixed", ["mixed.g"]),
                               ("separate", ["named.r", "isolated_air.r"]),
                               ("only-air", ["isolated_air.r"])):
            data = analyze(f"accuracy-{label}", objects, random +
                           ["--measure", "volume", *accuracy])
            uncertainty = data["sampling_uncertainty"]
            assert uncertainty["accuracy_status"] == "target_met"
            assert all("/isolated_air.r#" not in interval["metric"]
                       for interval in uncertainty["intervals"])

        plans = []
        for measures in ("volume", "volume,area"):
            data = analyze(f"target-{measures}", ["named.r"], random +
                           ["--measure", measures, "--absolute-error", "volume=1e20"])
            uncertainty = data["sampling_uncertainty"]
            assert uncertainty["accuracy_status"] == "target_met"
            plans.append(uncertainty["forecast_production_rays"])
        assert plans[0] == plans[1] and plans[0] <= 3200

        run([mged, "-c", "semantics.g"], input_text="""
draw named.r
gqa --analyze --measure=volume --spacing 25 --refine 0 --json {displayed report.json}
gqa --analyze --measure volume --spacing 25 --refine 0 --json explicit.json physical.r
q
""")
        displayed = json.loads(Path("displayed report.json").read_text())
        explicit = json.loads(Path("explicit.json").read_text())
        assert displayed["objects"] == ["named.r"]
        assert explicit["objects"] == ["physical.r"]
        assert math.isclose(displayed["model"]["volume_mm3"], 6000000, rel_tol=1e-9)
        for label, objects, expected in (("named", ["named.r"], 6000),
                                         ("nested", ["transformed.g"], 6000),
                                         ("conflict", ["conflict.r"], 3000)):
            report = analyze(label, objects, grid + ["--measure", "mass"])
            assert math.isclose(report["model"]["mass_g"], expected, rel_tol=1e-9)

        # Sampling must also use the resolved material, not just validate it.
        report = analyze("named-random", ["named.r"], random + ["--measure", "mass"])
        assert math.isclose(report["model"]["mass_g"], 6000, rel_tol=0.1)
        report = analyze("massless", ["massless.r"], random +
                         ["--measure", "mass", "--absolute-error", "mass=1"])
        assert report["model"]["mass_g"] == 0
        assert report["sampling_uncertainty"]["accuracy_status"] == "target_met"
        assert report["sampling_uncertainty"]["intervals"][0]["half_width"] == 0
        report = analyze("massless-untargeted-moments", ["massless.r"], random +
                         ["--measure", "mass,centroid,moments", "--absolute-error", "mass=1"])
        assert report["sampling_uncertainty"]["accuracy_status"] == "target_met"
        assert report["model"]["inertia_tensor_g_mm2"] is None

        # An observed constant zero can meet a zero relative tolerance.  It
        # must neither disappear from status nor force an unlimited forecast.
        for measures in ("mass", "volume,mass"):
            report = analyze(f"massless-relative-{measures}", ["massless.r"], random +
                             ["--measure", measures, "--relative-error", "0.5",
                              "--accuracy-scope", "all"])
            uncertainty = report["sampling_uncertainty"]
            assert uncertainty["accuracy_status"] == "target_met"
            assert uncertainty["forecast_production_rays"] <= 3200
            assert all(interval["target_met"] for interval in uncertainty["intervals"])
            for interval in uncertainty["intervals"]:
                if interval["metric"].endswith(".mass_g"):
                    assert interval["estimate"] == interval["half_width"] == 0
                    assert interval["target_tolerance"] == 0
        report = analyze("excluded-air-relative", ["isolated_air.r"], random +
                         ["--measure", "volume,mass,area", "--air", "exclude",
                          "--relative-error", "0.5", "--accuracy-scope", "all"])
        uncertainty = report["sampling_uncertainty"]
        assert uncertainty["accuracy_status"] == "target_met"
        assert uncertainty["forecast_production_rays"] <= 3200
        assert all(interval["target_met"] for interval in uncertainty["intervals"])
        report = analyze("massless-relative-centroid", ["massless.r"], random +
                         ["--measure", "volume,mass,centroid", "--relative-error", "0.5"])
        assert report["sampling_uncertainty"]["accuracy_status"] == "insufficient_evidence"

        # A handful of positive chords can leave the mass interval spanning
        # zero.  A precise conditional centroid is not evidence of a precise
        # centroid or centroidal tensor for the selected geometry.
        sparse_denominator_checked = False
        for seed in range(32):
            report = analyze(f"rare-hit-{seed}", ["rare_hit.r"],
                             ["--sampler", "crofton", "--sequence", "random",
                              "--line-domain", "sphere", "--seed", str(seed),
                              "--rays", "64", "--uncertainty",
                              "--measure", "mass,centroid,moments"])
            intervals = report["sampling_uncertainty"]["intervals"]
            mass = next(item for item in intervals if item["metric"] == "model.mass_g")
            if mass["estimate"] is None or mass["estimate"] <= 0:
                continue
            if mass["half_width"] < mass["estimate"]:
                continue
            assert all(item["half_width"] is None for item in intervals
                       if ".centroid_" in item["metric"] or ".inertia_" in item["metric"])
            sparse_denominator_checked = True
            break
        assert sparse_denominator_checked, "Sparse denominator fixture did not receive a rare hit"

        database = Path("semantics.g").read_bytes()
        for region, expected in (("physical.r", 12000), ("numeric.r", 12000),
                                 ("implicit.r", 18000)):
            for density_file in ("density.txt", None):
                label = f"physical-{region}-{bool(density_file)}"
                report = analyze(label, [region], grid + ["--measure", "mass"],
                                 density_file=density_file)
                assert math.isclose(report["model"]["mass_g"], expected, rel_tol=1e-9)
        assert Path("semantics.g").read_bytes() == database
        output = analyze("invalid-physical", ["invalid_physical.r"],
                         grid + ["--measure", "mass"], success=False)
        assert "Invalid physical density" in output
        analyze("physical-missing-file", ["physical.r"], grid + ["--measure", "mass"],
                density_file="missing.txt", success=False)
        Path("empty.txt").write_text("")
        analyze("physical-empty-file", ["physical.r"], grid + ["--measure", "mass"],
                density_file="empty.txt", success=False)

        # Identical all-miss lattices are not evidence of convergence.
        report = analyze("sparse", ["sparse.g"],
                         ["--measure", "volume", "--spacing", "50", "--refine", "6"])
        assert report["model"]["volume_mm3"] > 0
        assert all(item["stable_intervals"] == 0
                   for item in report["grid_refinement"][:3])
        fine = analyze("sparse-fine", ["sparse.g"],
                       ["--measure", "volume", "--spacing", "0.1", "--refine", "0"])
        assert math.isclose(fine["model"]["volume_mm3"], 8 * math.pi / 3, rel_tol=0.01)
        tiny = analyze("tiny-coarse", ["tiny.r"],
                       ["--measure", "volume", "--spacing", "50", "--refine", "3",
                        "--stability", "0.00005"])
        assert tiny["settings"]["stopping_condition"] == "refinement_limit"
        assert all(item["stable_intervals"] == 0 for item in tiny["grid_refinement"])

        for sampler, options in (("grid", ["--spacing", "1", "--refine", "0"]),
                                 ("crofton", random)):
            check = ["--check", "exposed-air", *options]
            exposed = analyze(f"exposed-{sampler}", ["exposed.g"], check)
            enclosed = analyze(f"enclosed-{sampler}", ["enclosed.g"], check)
            tolerated = analyze(f"tolerated-{sampler}", ["exposed.g"],
                                check + ["--tolerance", "100"])
            assert exposed["observations"]
            assert not enclosed["observations"]
            assert not tolerated["observations"]
            isolated_options = grid if sampler == "grid" else random
            isolated = analyze(f"isolated-{sampler}", ["isolated_air.r"],
                               ["--check", "exposed-air", *isolated_options])
            assert len(isolated["observations"]) == isolated["ray_count"]

        # Only regions contributing to mass need material validation.
        report = analyze("excluded-air", ["air.r"], random +
                         ["--measure", "mass", "--air", "exclude"])
        assert report["model"]["mass_g"] == 0
        analyze("volume-only", ["invalid.r"], random + ["--measure", "volume"])
        for label, region in (("reference", "bad_reference.r"), ("name", "bad_name.r")):
            output = analyze(label, [region], grid + ["--measure", "mass"], success=False)
            assert region in output
        Path("density.txt").write_text("5 1 solid\n8 1 duplicate\n9 2 duplicate\n")
        output = analyze("ambiguous", ["ambiguous.r"], grid + ["--measure", "mass"],
                         success=False)
        assert "exactly one density-table entry" in output
        run([mged, "-c", "semantics.g"], input_text="""
material create conflicting.material conflicting-solid
material set conflicting.material physical id 124
material set conflicting.material physical density 3
q
""")
        output = analyze("conflicting-physical", ["numeric.r"],
                         grid + ["--measure", "mass"], success=False)
        assert "Conflicting material densities" in output
        # Numeric codes on named regions do not select unrelated definitions.
        analyze("named-conflict-ignored", ["physical.r"], grid + ["--measure", "mass"])
    print("PASS: GQA measurements, diagnostics, output preservation, and NIRT replay")


if __name__ == "__main__":
    main()
