# BRL-CAD
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License
# version 2.1 as published by the Free Software Foundation.

"""Check part-local replay references against single solids in a FreeCAD archive.

Requires the optional Open CASCADE Python bindings (cadquery-ocp-novtk).
This checks the saved source shapes independently of the converted .g file.
"""

import argparse
import collections
import csv
import io
import math
import zipfile

from OCP.BOPAlgo import BOPAlgo_ArgumentAnalyzer
from OCP.BRep import BRep_Builder
from OCP.BRepAdaptor import BRepAdaptor_Surface
from OCP.BRepBndLib import BRepBndLib
from OCP.BRepClass import BRepClass_FaceClassifier
from OCP.BRepCheck import BRepCheck_Analyzer
from OCP.BRepClass3d import BRepClass3d_SolidClassifier
from OCP.BRepTools import BRepTools
from OCP.Bnd import Bnd_Box
from OCP.IntCurveSurface import IntCurveSurface_In, IntCurveSurface_Out
from OCP.IntCurvesFace import IntCurvesFace_ShapeIntersector
from OCP.TopAbs import TopAbs_COMPOUND, TopAbs_FACE, TopAbs_IN, TopAbs_OUT, TopAbs_SOLID
from OCP.TopAbs import TopAbs_FORWARD, TopAbs_REVERSED
from OCP.TopExp import TopExp_Explorer
from OCP.TopoDS import TopoDS, TopoDS_Iterator, TopoDS_Shape
from OCP.gp import gp_Dir, gp_Lin, gp_Pnt, gp_Pnt2d, gp_Vec

import brep_replay


# Keep the kernel's geometric precision separate from the endpoint
# acceptance threshold used by brep_replay.py.
PRECISION = 1e-7
ENDPOINT_LIMIT = 5e-6


def read_solid(archive, component):
    name = component.removesuffix(".s") + ".Shape.brp"
    shape = TopoDS_Shape()
    BRepTools.Read_s(shape, io.BytesIO(archive.read(name)), BRep_Builder())
    # Unwrap only single-child containers, preserving placement and sense.
    while not shape.IsNull() and shape.ShapeType() == TopAbs_COMPOUND:
        children = TopoDS_Iterator(shape)
        if not children.More():
            raise ValueError("empty compound")
        shape = children.Value()
        children.Next()
        if children.More():
            raise ValueError("multiple components")
    if shape.IsNull() or shape.ShapeType() != TopAbs_SOLID:
        raise ValueError("expected one solid")
    if not BRepCheck_Analyzer(shape, True, False, True).IsValid():
        raise ValueError("invalid source solid")
    check = BOPAlgo_ArgumentAnalyzer()
    check.SetShape1(shape)
    check.SelfInterMode = True
    check.Perform()
    if check.HasErrors() or check.HasWarnings() or check.HasFaulty():
        raise ValueError("self-intersection check failed or inconclusive")
    return shape


def surface_cut(solid, index, uv, point, direction):
    """Resolve a transverse crossing independently on the original trimmed face."""
    face_index = int(index)
    if face_index < 0:
        raise ValueError("negative face index")
    faces = TopExp_Explorer(solid, TopAbs_FACE)
    while face_index and faces.More():
        faces.Next()
        face_index -= 1
    if not faces.More():
        raise ValueError("missing witness face")
    # The downcast lost its suffix in OCP 8.
    cast_face = TopoDS.Face_s if hasattr(TopoDS, "Face_s") else TopoDS.Face
    face = cast_face(faces.Current())
    surface = BRepAdaptor_Surface(face)
    ray = gp_Vec(*direction)
    u, v = map(float, uv)
    if not math.isfinite(u) or not math.isfinite(v):
        raise ValueError("invalid witness parameters")
    if BRepClass_FaceClassifier(face, gp_Pnt2d(u, v), PRECISION).State() != TopAbs_IN:
        raise ValueError("witness outside face interior")
    hit, du, dv = gp_Pnt(), gp_Vec(), gp_Vec()
    surface.D1(u, v, hit, du, dv)
    offset = gp_Vec(gp_Pnt(*point), hit)
    t = offset.Dot(ray)
    residual = offset.Subtracted(ray.Multiplied(t))
    normal = du.Crossed(dv)
    # Near tangency even a small perpendicular residual can move the
    # crossing appreciably along the ray. Bound the linear correction.
    slope = abs(normal.Dot(ray))
    if not (math.isfinite(t) and residual.Magnitude() <= PRECISION and
            slope > 0 and abs(residual.Dot(normal)) <= PRECISION * slope):
        raise ValueError("source witness does not resolve a transverse ray crossing")
    if face.Orientation() not in (TopAbs_FORWARD, TopAbs_REVERSED):
        raise ValueError("unoriented witness face")
    entering = (normal.Dot(ray) < 0) == (face.Orientation() == TopAbs_FORWARD)
    return t, entering


def check_chord(solid, point, direction, start, end, extent):
    """Cross-check a short chord when even solid classification can skip a face."""
    probes = IntCurvesFace_ShapeIntersector()
    probes.Load(solid, PRECISION)
    # Sample on both sides and at the three quartiles. Require complete
    # alternating lines on two independent axes through every sample.
    for fraction in (-0.25, 0.25, 0.5, 0.75, 1.25):
        t = start + fraction * (end - start)
        sample = gp_Pnt(*(p + t * d for p, d in zip(point, direction)))
        for axis in ((0, 1, 0), (1, 1, 1)):
            probes.Perform(gp_Lin(sample, gp_Dir(*axis)), -extent, extent)
            if not probes.IsDone() or probes.NbPnt() % 2:
                raise ValueError("incomplete transverse probe")
            inside = False
            previous = -extent
            for i in range(1, probes.NbPnt() + 1):
                distance = probes.WParameter(i)
                sense = IntCurveSurface_In if i % 2 else IntCurveSurface_Out
                if (not math.isfinite(distance) or distance - previous <= PRECISION or
                        abs(distance) <= PRECISION or probes.Transition(i) != sense):
                    raise ValueError("ambiguous transverse probe")
                if distance < 0:
                    inside = not inside
                previous = distance
            if inside != (0 < fraction < 1):
                raise ValueError("transverse probes disagree with the chord")


def surface_cuts(solid, witness, point, direction, extent):
    """Two UV pairs on one face, or two explicit face/U/V triples."""
    fields = witness.split()
    if len(fields) == 5:
        fields.insert(3, fields[0])
    if len(fields) != 6:
        raise ValueError("expected two UV witnesses with one or two face indices")
    a, b = sorted(surface_cut(solid, fields[i], fields[i + 1:i + 3], point, direction)
                  for i in (0, 3))
    if b[0] - a[0] <= PRECISION:
        raise ValueError("indistinguishable source witnesses")
    chord = int(fields[0]) != int(fields[3])
    if chord:
        if not a[1] or b[1]:
            raise ValueError("witnesses do not enter then leave material")
        check_chord(solid, point, direction, a[0], b[0], extent)
    return (a[0], b[0]), chord


def partition(solid, point, direction, witness=None):
    bounds = Bnd_Box()
    BRepBndLib.AddOptimal_s(solid, bounds)
    # At both ends the line must be clear of the complete solid.
    extent = max(math.dist(point, corner.Coord()) for corner in
                 (bounds.CornerMin(), bounds.CornerMax())) + bounds.CornerMin().Distance(bounds.CornerMax())
    hits = IntCurvesFace_ShapeIntersector()
    hits.Load(solid, PRECISION)
    hits.Perform(gp_Lin(gp_Pnt(*point), gp_Dir(*direction)), -extent, extent)
    if not hits.IsDone():
        raise ValueError("incomplete source intersections")
    cuts = [-extent]
    candidates = [hits.WParameter(i + 1) for i in range(hits.NbPnt())]
    chord = None
    if witness:
        cuts_uv, verified = surface_cuts(solid, witness, point, direction, extent)
        candidates.extend(cuts_uv)
        if verified:
            chord = cuts_uv
    for t in sorted(candidates):
        if not math.isfinite(t):
            raise ValueError("nonfinite intersection")
        if t - cuts[-1] > PRECISION:
            cuts.append(t)
    cuts.append(extent)
    # Multiple faces can report the same edge. Publish an endpoint
    # only when the open intervals on its two sides differ in material.
    classifier = BRepClass3d_SolidClassifier(solid)
    classifier.PerformInfinitePoint(PRECISION)
    if classifier.State() != TopAbs_OUT:
        raise ValueError("infinite point is not exterior")
    previous = TopAbs_OUT
    result = []
    for left, right in zip(cuts, cuts[1:]):
        middle = (left + right) / 2
        sample = gp_Pnt(*(p + middle * d for p, d in zip(point, direction)))
        classifier.Perform(sample, PRECISION)
        state = classifier.State()
        if chord and chord[0] < middle < chord[1]:
            if abs(left - chord[0]) > PRECISION or abs(right - chord[1]) > PRECISION:
                raise ValueError("additional cut between source witnesses")
            state = TopAbs_IN
        if state not in (TopAbs_IN, TopAbs_OUT):
            raise ValueError("ambiguous interval")
        if previous != state:
            result.append(left)
        previous = state
    if previous != TopAbs_OUT or (result and result[0] == -extent):
        raise ValueError("unbounded partition")
    return result


def source_partitions(solid, row):
    # Use the same opposing origins as production replay. Reversing at
    # a common origin can conceal origin-sensitive intersection failures.
    (point, direction, _), (end, opposite, length) = brep_replay.ray_axes(row, 0.0)
    witness = row.get("surface_uv")
    forward = partition(solid, point, direction, witness)
    backward = partition(solid, end, opposite, witness)
    reverse = [length - t for t in reversed(backward)]
    return forward, reverse


def check_ray(solid, row):
    expected = list(map(float, row["expected_mm"].split()))
    if len(expected) % 2 or not all(map(math.isfinite, expected)):
        raise ValueError("invalid reference")
    forward, reverse = source_partitions(solid, row)
    if len(forward) != len(expected) or len(reverse) != len(expected):
        raise ValueError(f"partition counts differ: {expected}, {forward}, {reverse}")
    errors = [abs(a - b) for a, b in zip(forward, reverse)]
    errors.extend(abs(a - b) for result in (forward, reverse) for a, b in zip(expected, result))
    return max(errors, default=0.0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive")
    parser.add_argument("surveys", nargs="+")
    args = parser.parse_args()
    groups = collections.defaultdict(list)
    for survey in args.surveys:
        with open(survey, newline="", encoding="utf-8") as stream:
            for row in csv.DictReader(stream):
                groups[row["component"]].append(row)
    if not groups:
        parser.error("empty survey")
    with zipfile.ZipFile(args.archive) as archive:
        for component, rows in groups.items():
            try:
                solid = read_solid(archive, component)
                for row in rows:
                    error = check_ray(solid, row)
                    print(component, row["ray"], f"maximum error {error:.9g} mm", flush=True)
                    if error > ENDPOINT_LIMIT:
                        raise ValueError("endpoint mismatch")
            except (KeyError, ValueError) as exc:
                parser.error(f"{component}: {exc}")


if __name__ == "__main__":
    main()
