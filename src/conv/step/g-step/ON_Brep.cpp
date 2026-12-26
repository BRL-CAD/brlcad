/*                     O N _ B R E P . C P P
 * BRL-CAD
 *
 * Copyright (c) 2013-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file ON_Brep.cpp
 *
 * File for writing out an ON_Brep structure into the STEPcode containers
 *
 */


// Make entity arrays for each of the m_V, m_S, etc arrays and create
// step instances of them, starting with the basic ones.
//
// The array indices in the ON_Brep will correspond to the step entity
// array locations that hold the step version of each entity.
//
// then, need to map the ON_Brep hierarchy to the corresponding STEP
// hierarchy
//
// brep -> advanced_brep_shape_representation
//         manifold_solid_brep
// faces-> closed_shell
//         advanced_face
//
// surface-> plane or bspline_surface_with_knots
//           cartesian_point
//
// outer 3d trim loop ->  face_outer_bound    ->    SdaiFace_outer_bound -> SdaiFace_bound
//                        edge_loop           ->    SdaiEdge_loop
//                        oriented_edge       ->    SdaiOriented_edge
//                        edge_curve          ->    SdaiEdge_curve
//                        bspline_curve_with_knots
//                        vertex_point
//                        cartesian_point
//
// 2d trimming curves -> PCURVE associated with the 3D edge geometry
//
// Note that STEPentity is the same thing as
// SDAI_Application_instance... see src/clstepcore/sdai.h line 220
//
#include "AP_Common.h"
#include "Assembly_Product.h"
#include "ON_Brep.h"
#include "STEPGeneratedAPI.h"
#include "Shape_Definition_Representation.h"
#include "Default_Geometric_Context.h"
#include "brep/boolean.h"
#include "brep/defines.h"
#include "boolean_shell.h"
#include "curve_spans.h"

#include <algorithm>
#include <map>
#include <memory>
#include <numeric>
#include <queue>
#include <set>
#include <utility>

namespace {

ON_3dVector
outgoing(const ON_BrepEdge &edge, bool at_start)
{
    const ON_3dVector tangent = edge.TangentAt(edge.Domain()[at_start ? 0 : 1]);
    return at_start ? tangent : -tangent;
}


bool
analytic_circle(const ON_Curve *curve, ON_Arc &arc)
{
    const auto *spline = ON_NurbsCurve::Cast(curve);
    return (ON_ArcCurve::Cast(curve) || (spline && spline->IsRational() && spline->Degree() == 2)) &&
	curve->IsClosed() && curve->IsArc(nullptr, &arc, ON_ZERO_TOLERANCE) && arc.IsCircle();
}


// OpenNURBS needs separate vertices for the two edge fans at a bore
// tangent to a wall. STEP readers see intersecting wires unless both
// bounds refer to their common point. Only a subdivision of a straight
// side can take the circle's vertex without changing another feature.
std::vector<int>
step_vertices(const ON_Brep &brep)
{
    std::vector<int> vertices(brep.m_V.Count());
    std::iota(vertices.begin(), vertices.end(), 0);
    for (int i = 0; i < brep.m_L.Count(); ++i) {
	const auto &hole = brep.m_L[i];
	if (hole.m_type != ON_BrepLoop::inner || hole.TrimCount() != 1)
	    continue;
	const auto *rim = hole.Trim(0)->Edge();
	ON_Arc circle;
	if (!rim || !rim->IsClosed() || !analytic_circle(rim->EdgeCurveOf(), circle) ||
	    !hole.Face()->IsPlanar(nullptr, ON_ZERO_TOLERANCE))
	    continue;
	const auto *outer = hole.Face()->OuterLoop();
	if (!outer)
	    continue;
	const auto *seam = rim->Vertex(0);
	for (int k = 0; k < outer->TrimCount(); ++k) {
	    const auto *after = outer->Trim(k);
	    const auto *split = after->Vertex(0);
	    if (split == seam || split->EdgeCount() != 2)
		continue;
	    const auto *before = outer->Trim(k ? k - 1 : outer->TrimCount() - 1);
	    const auto *a = before->Edge(), *b = after->Edge();
	    if (!a || !b || a->Degree() != 1 || b->Degree() != 1 ||
		a->SpanCount() != 1 || b->SpanCount() != 1)
		continue;
	    const ON_Line side(before->Vertex(0)->Point(), after->Vertex(1)->Point());
	    if (!brlcad::step::tangent_contact(circle, seam->Point(), side, split->Point()))
		continue;
	    // A second hole on the adjacent face may claim the same
	    // split. Leave an ambiguous corner to the reader.
	    int &target = vertices[split->m_vertex_index];
	    if (target != seam->m_vertex_index)
		target = target == split->m_vertex_index ? seam->m_vertex_index : -1;
	}
    }
    for (int i = 0; i < brep.m_V.Count(); ++i)
	if (vertices[i] < 0)
	    vertices[i] = i;
    return vertices;
}


// At a cusp the two outgoing tangents are nearly parallel. Rebuilding
// the trims on an unbounded STEP plane can then introduce a crossing
// at the common vertex. Keep the exact finite patch for these loops.
bool
needs_bounded_plane(const ON_BrepLoop &loop)
{
    const int count = loop.TrimCount();
    for (int i = 0; i < count; ++i) {
	const ON_BrepTrim &a = *loop.Trim(i);
	const ON_BrepTrim &b = *loop.Trim((i + 1) % count);
	const ON_BrepEdge *first = a.Edge();
	const ON_BrepEdge *second = b.Edge();
	if (!first || !second || first == second)
	    continue;
	const ON_3dVector back = outgoing(*first, a.m_bRev3d);
	const ON_3dVector ahead = outgoing(*second, !b.m_bRev3d);
	if (back.IsParallelTo(ahead) == 1)
	    return true;
    }
    return false;
}


bool
trim_matches_edge(const ON_BrepTrim &trim, const ON_BrepEdge &edge, double fraction)
{
    const ON_3dPoint uv = trim.PointAt(trim.Domain().ParameterAt(fraction));
    const ON_3dPoint p = trim.Face()->PointAt(uv.x, uv.y);
    const ON_3dPoint q = edge.PointAt(edge.Domain().ParameterAt(trim.m_bRev3d ? 1.0 - fraction : fraction));
    return p.DistanceTo(q) <= BREP_SAME_POINT_TOLERANCE;
}


// Keep both surface descriptions only when they track the same
// master. Check the interior as well as the vertices since a linear
// trim and a rational edge can have different parameter speeds.
bool
matching_spline_trims(const ON_BrepEdge &edge)
{
    if (edge.TrimCount() != 2)
	return false;
    for (int i : {0, 1}) {
	const ON_BrepTrim &trim = *edge.Trim(i);
	if (!ON_NurbsSurface::Cast(trim.SurfaceOf()) ||
	    (trim.Degree() != 1 && trim.Degree() != edge.Degree()))
	    return false;
	const int spans = std::max(trim.SpanCount(), edge.SpanCount());
	if (spans < 1)
	    return false;
	const size_t samples = size_t(spans) * (edge.Degree() + 1);
	for (size_t j = 0; j <= samples; ++j)
	    if (!trim_matches_edge(trim, edge, double(j) / samples))
		return false;
    }
    return true;
}


// A short connector between nearly parallel curved sides distinguishes
// a thin strip from a pointed tip. Reprojecting just one side can cause
// the imported loop to cross, so preserve the two sides together.
void
mark_strip_sides(const ON_BrepLoop &loop, std::vector<bool> &sides, std::vector<double> &gaps)
{
    const int count = loop.TrimCount();
    const ON_Surface *surface = loop.Face() ? loop.Face()->SurfaceOf() : nullptr;
    const bool planar = ON_PlaneSurface::Cast(surface) != nullptr;
    if (count < 4 || (!planar && !ON_NurbsSurface::Cast(surface)))
	return;
    for (int i = 0; i < count; ++i) {
	const ON_BrepTrim &a = *loop.Trim(i);
	const ON_BrepTrim &b = *loop.Trim((i + 2) % count);
	const ON_BrepEdge *first = a.Edge(), *second = b.Edge();
	if (!first || !second || first == second || first->Degree() < 2 || second->Degree() < 2 ||
	    first->IsClosed() || second->IsClosed() ||
	    a.m_vi[0] == b.m_vi[1] || a.m_vi[1] == b.m_vi[0] ||
	    a.m_vi[0] == b.m_vi[0] || a.m_vi[1] == b.m_vi[1])
	    continue;
	const ON_BrepVertex *from = a.Vertex(1), *to = b.Vertex(0);
	if (!from || !to)
	    continue;
	const double gap = from->Point().DistanceTo(to->Point());
	if (outgoing(*first, a.m_bRev3d).IsParallelTo(outgoing(*second, !b.m_bRev3d)) != 1)
	    continue;
	if (planar) {
	    // Subdividing a 3D master at a sub-tolerance gap can
	    // make a projection ambiguous. Require a resolvable gap
	    // below half an angular sampling step on the shorter side.
	    const double length = std::min(first->PointAtStart().DistanceTo(first->PointAtEnd()),
		    second->PointAtStart().DistanceTo(second->PointAtEnd()));
	    if (gap < BN_TOL_DIST ||
		gap > length * std::sin(0.5 * ON_DEFAULT_ANGLE_TOLERANCE_RADIANS))
		continue;
	    for (const auto *edge : {first, second}) {
		double &width = gaps.at(edge->EdgeCurveIndexOf());
		width = width > 0.0 ? std::min(width, gap) : gap;
	    }
	} else if (gap <= BN_TOL_DIST && a.Degree() == first->Degree() && b.Degree() == second->Degree() &&
		matching_spline_trims(*first) && matching_spline_trims(*second)) {
	    sides[a.m_trim_index] = sides[b.m_trim_index] = true;
	}
    }
}


struct BrepShellPlan {
    bool solid = false;
    struct Volume {
	size_t outer;
	std::vector<size_t> voids;
    };
    std::vector<Volume> volumes;
    std::vector<std::vector<int> > components;
    std::vector<bool> component_closed;
};

std::vector<std::vector<int> >
brep_face_components(const ON_Brep &brep)
{
    std::vector<std::set<int> > adjacency(brep.m_F.Count());
    for (int edge_index = 0; edge_index < brep.m_E.Count(); ++edge_index) {
	const ON_BrepEdge &edge = brep.m_E[edge_index];
	std::vector<int> faces;
	for (int trim_index = 0; trim_index < edge.m_ti.Count(); ++trim_index) {
	    const int index = edge.m_ti[trim_index];
	    if (index < 0 || index >= brep.m_T.Count()) continue;
	    const int face_index = brep.m_T[index].FaceIndexOf();
	    if (face_index >= 0 && face_index < brep.m_F.Count() &&
		    std::find(faces.begin(), faces.end(), face_index) == faces.end())
		faces.push_back(face_index);
	}
	for (size_t first = 0; first < faces.size(); ++first) {
	    for (size_t second = first + 1; second < faces.size(); ++second) {
		adjacency[faces[first]].insert(faces[second]);
		adjacency[faces[second]].insert(faces[first]);
	    }
	}
    }

    std::vector<bool> visited(brep.m_F.Count(), false);
    std::vector<std::vector<int> > components;
    for (int seed = 0; seed < brep.m_F.Count(); ++seed) {
	if (visited[seed]) continue;
	components.push_back(std::vector<int>());
	std::queue<int> pending;
	pending.push(seed);
	visited[seed] = true;
	while (!pending.empty()) {
	    const int face = pending.front();
	    pending.pop();
	    components.back().push_back(face);
	    for (std::set<int>::const_iterator neighbor = adjacency[face].begin();
		    neighbor != adjacency[face].end(); ++neighbor) {
		if (visited[*neighbor]) continue;
		visited[*neighbor] = true;
		pending.push(*neighbor);
	    }
	}
    }
    return components;
}

bool
build_shell_plan(const ON_Brep &brep, BrepShellPlan &plan,
    std::string &diagnostic)
{
    ON_TextLog validation_log;
    if (!brep.IsValid(&validation_log)) {
	diagnostic = "OpenNURBS BRep is invalid and cannot be exported safely";
	return false;
    }
    plan.solid = brep.IsSolid();
    plan.components = brep_face_components(brep);
    if (plan.components.empty()) {
	diagnostic = "BRep has no connected face component";
	return false;
    }

    std::vector<std::unique_ptr<ON_Brep> > component_breps;
    component_breps.reserve(plan.components.size());
    plan.component_closed.reserve(plan.components.size());
    for (size_t component = 0; component < plan.components.size(); ++component) {
	ON_Brep *copy = brep.DuplicateFaces(
	    static_cast<int>(plan.components[component].size()),
	    plan.components[component].data(), false);
	if (!copy || !copy->IsValid()) {
	    delete copy;
	    diagnostic = "a connected BRep shell could not be isolated safely";
	    return false;
	}
	plan.component_closed.push_back(copy->IsSolid());
	component_breps.push_back(std::unique_ptr<ON_Brep>(copy));
    }
    if (!plan.solid) return true;

    // Nesting is local to a material volume. A cavity can contain an
    // island, and a different volume can have its own set of cavities.
    const size_t count = component_breps.size();
    std::vector<ON_BoundingBox> bounds;
    for (size_t i = 0; i < count; ++i) {
	if (!plan.component_closed[i]) {
	    diagnostic = "a solid BRep contains an open component";
	    return false;
	}
	bounds.push_back(component_breps[i]->BoundingBox());
    }

    std::vector<std::vector<size_t> > containers(count);
    for (size_t i = 0; i < count; ++i) {
	const ON_Brep *inner = component_breps[i].get();
	for (size_t j = 0; j < count; ++j) {
	    if (i == j || bounds[i].IsDisjoint(bounds[j]))
		continue;
	    // The supporting surface of a trimmed face can extend beyond
	    // the enclosing shell. Only actual geometry, such as a vertex
	    // outside the enclosing box, can rule out containment here.
	    const bool enclosed = bounds[j].Includes(bounds[i], true);
	    if (!enclosed) {
		int v = 0;
		while (v < inner->m_V.Count() && bounds[j].IsPointIn(inner->m_V[v].Point()))
		    ++v;
		if (v != inner->m_V.Count())
		    continue;
	    }
	    // A vertex within the boundary tolerance of a thin wall may
	    // not classify as interior. Shell ordering is arbitrary.
	    int vertex = 0;
	    while (vertex < inner->m_V.Count() &&
		    !ON_BrepPointInside(inner->m_V[vertex].Point(), component_breps[j].get()))
		++vertex;
	    if (vertex == inner->m_V.Count())
		continue;
	    // A connected boundary with an interior vertex lies entirely
	    // inside if the two boundaries cannot meet. Even a strictly
	    // nested box can contain intersecting untrimmed supports.
	    ON_Brep remainder;
	    if (!brep_boolean_boundaries_separated(*inner, *component_breps[j]) &&
		ON_Boolean(&remainder, inner, component_breps[j].get(),
		    BOOLEAN_DIFF) != BREP_BOOLEAN_EMPTY) {
		diagnostic = "could not verify containment of a nested BRep shell";
		return false;
	    }
	    containers[i].push_back(j);
	}
    }

    // Direct children of the same shell must have disjoint interiors.
    // Overlapping support boxes alone cannot decide this for trimmed faces.
    std::vector<size_t> parent(count, count);
    for (size_t i = 0; i < count; ++i) {
	const size_t depth = containers[i].size();
	for (size_t j : containers[i]) {
	    if (containers[j].size() + 1 != depth) continue;
	    // Both lists are in component order. Removing the immediate
	    // parent must leave exactly that parent's own ancestors.
	    if (std::includes(containers[i].begin(), containers[i].end(),
		    containers[j].begin(), containers[j].end())) {
		parent[i] = j;
		break;
	    }
	}
	if (depth && parent[i] == count) {
	    diagnostic = "BRep shell containment is inconsistent";
	    return false;
	}
	for (size_t j = 0; j < i; ++j) {
	    if (parent[i] != parent[j] || bounds[i].IsDisjoint(bounds[j]))
		continue;
	    ON_Brep common;
	    if (ON_Boolean(&common, component_breps[j].get(), component_breps[i].get(),
		    BOOLEAN_INTERSECT) != BREP_BOOLEAN_EMPTY) {
		diagnostic = "could not verify separation of sibling BRep shells";
		return false;
	    }
	}
    }

    for (size_t i = 0; i < count; ++i) {
	if (containers[i].size() % 2) continue;
	BrepShellPlan::Volume volume = {i, {}};
	for (size_t j = 0; j < count; ++j) {
	    if (parent[j] == i)
		volume.voids.push_back(j);
	}
	plan.volumes.push_back(std::move(volume));
    }
    return true;
}

STEPentity *
placed_geometry(ON_Brep_Info_AP203 *info, const char *type, const ON_Plane &frame)
{
    STEPentity *position = Create_AXIS2_PLACEMENT_3D(V3ARGS(frame.origin),
	V3ARGS(frame.zaxis), V3ARGS(frame.xaxis), info->registry, info->instance_list);
    STEPentity *geometry = info->registry->ObjCreate(type);
    if (!position || !geometry || isNilSTEPentity(geometry) ||
	!brlcad::step::SetString(geometry, "name", "") ||
	!brlcad::step::SetEntity(geometry, "position", position))
	return nullptr;
    return geometry;
}

// The parameter space of the STEP support can differ from that of the
// original face. Leave it unset for a non-affine reparameterization.
struct ParameterSpace {
    ON_Interval uv[2];
};

bool
export_surface(ON_Surface *surface, int index, bool bounded_plane,
	       ParameterSpace &space, ON_Brep_Info_AP203 *info)
{
    const ON_PlaneSurface *plane = ON_PlaneSurface::Cast(surface);
    if (plane && !bounded_plane) {
	// An unbounded PLANE uses distances in the local frame.
	for (int dir = 0; dir < 2; ++dir)
	    space.uv[dir] = plane->Extents(dir);
	info->surfaces.at(index) = placed_geometry(info, "PLANE", plane->m_plane);
	return info->surfaces.at(index) != nullptr;
    }

    ON_NurbsSurface converted;
    ON_NurbsSurface *spline = ON_NurbsSurface::Cast(surface);
    const int form = spline ? 1 : surface->GetNurbForm(converted);
    if (!form)
	return false;
    if (!spline)
	spline = &converted;
    if (!ON_NurbsSurface_to_STEP(spline, info, index))
	return false;

    // GetNurbForm == 2 preserves the locus but changes the parameterization.
    if (form == 1)
	for (int dir = 0; dir < 2; ++dir)
	    space.uv[dir] = STEP_surface_domain(*spline, dir);

    return !plane || brlcad::step::SetEnum(info->surfaces.at(index), "surface_form", "PLANE_SURF");
}

STEPentity *
parameter_context(ON_Brep_Info_AP203 *info)
{
    if (info->parameter_context)
	return info->parameter_context;

    const char *types[] = {"geometric_representation_context",
	"parametric_representation_context", "representation_context", "*"};
    auto *context = new STEPcomplex(info->registry, types, info->registry->GetEntityCnt() + 1);
    STEPentity *representation = context->EntityPart("representation_context");
    if (!brlcad::step::SetInteger(context->EntityPart("geometric_representation_context"),
	    "coordinate_space_dimension", 2) ||
	!brlcad::step::SetString(representation, "context_identifier", "") ||
	!brlcad::step::SetString(representation, "context_type", "2D")) {
	delete context;
	return nullptr;
    }
    info->instance_list->Append(context, completeSE);
    info->parameter_context = context;
    return context;
}

STEPentity *
emit_pcurve(const ON_NurbsCurve &curve, int surface, ON_Brep_Info_AP203 *info)
{
    using namespace brlcad::step;
    STEPentity *context = parameter_context(info);
    if (!context)
	return nullptr;
    STEPentity *spline = ON_NurbsCurve_to_STEP(curve, info);
    if (!spline)
	return nullptr;
    info->instance_list->Append(spline, completeSE);
    STEPentity *rep = CreateEntity(info->registry, info->instance_list, "DEFINITIONAL_REPRESENTATION");
    STEPentity *pcurve = CreateEntity(info->registry, info->instance_list, "PCURVE");
    if (!SetString(rep, "name", "") || !AddEntity(rep, "items", spline) ||
	!SetEntity(rep, "context_of_items", context) ||
	!SetString(pcurve, "name", "") ||
	!SetEntity(pcurve, "basis_surface", info->surfaces.at(surface)) ||
	!SetEntity(pcurve, "reference_to_curve", rep))
	return nullptr;
    return pcurve;
}

STEPentity *
export_pcurve(const ON_BrepTrim &trim, const ParameterSpace &space, bool conic_cusp, bool strip_side,
	      ON_Brep_Info_AP203 *info)
{
    ON_NurbsCurve curve;
    if (!brlcad::step::oriented_pcurve(trim, conic_cusp, curve))
	return nullptr;

    const ON_BrepFace *face = trim.Face();
    for (int dir = 0; dir < 2; ++dir) {
	const ON_Interval source = face->SurfaceOf()->Domain(dir);
	const ON_Interval &target = space.uv[dir];
	if (source == target)
	    continue;
	if (!source.IsIncreasing())
	    return nullptr;
	for (int i = 0; i < curve.CVCount(); ++i) {
	    ON_4dPoint cv;
	    if (!curve.GetCV(i, cv) || ZERO(cv.w))
		return nullptr;
	    const double t = source.NormalizedParameterAt(cv[dir] / cv.w);
	    cv[dir] = target.ParameterAt(t) * cv.w;
	    if (!curve.SetCV(i, cv))
		return nullptr;
	}
    }

    ON_NurbsCurve refined;
    const bool refine = (conic_cusp && curve.Degree() == 2 && ON_PlaneSurface::Cast(face->SurfaceOf())) ||
	(strip_side && curve.Degree() > 2);
    return emit_pcurve(refine ? brlcad::step::export_turning_spans(curve, refined) : curve,
	    face->m_si, info);
}

// A planar loop usually has an exact affine projection of each model
// edge. If the spatial curve lost degree during fitting, or the loop
// has a single closed edge, preserve its complete parameter boundary.
// On a bounded patch a gap at a vertex can project outside the
// patch. Retain the opposite face's UV data in that case.
enum class PlaneBoundary { Project, KeepMate, KeepLoop, ConicCusp };

PlaneBoundary
plane_boundary(const ON_BrepLoop &loop, bool bounded)
{
    // Preserve the complete loop. Reprojecting just one of two nearly
    // tangent arcs can displace it across its neighbor on import.
    if (bounded) {
	for (int i = 0; i < loop.TrimCount(); ++i) {
	    const ON_NurbsCurve *arc = ON_NurbsCurve::Cast(loop.Trim(i)->TrimCurveOf());
	    if (arc && arc->Degree() == 2 && arc->IsRational())
		return PlaneBoundary::ConicCusp;
	}
    }
    PlaneBoundary result = PlaneBoundary::Project;
    for (int i = 0; i < loop.TrimCount(); ++i) {
	const ON_BrepTrim &trim = *loop.Trim(i);
	const ON_BrepEdge *edge = trim.Edge();
	if (!edge)
	    continue;
	if (edge->IsClosed() || (bounded && trim.SpanCount() == 1 && edge->Degree() < trim.Degree()))
	    return PlaneBoundary::KeepLoop;
	if (!bounded || result == PlaneBoundary::KeepMate)
	    continue;

	for (int j = 0; j < edge->TrimCount(); ++j) {
	    const ON_BrepTrim &side = *edge->Trim(j);
	    for (int end = 0; end < 2; ++end) {
		if (!trim_matches_edge(side, *edge, end))
		    result = PlaneBoundary::KeepMate;
	    }
	}
    }
    return result;
}

// Near a pole, projecting a planar cut onto a revolved support can
// send the reader across the seam. Preserve the complete rim in the
// new parameter space, or leave the usual projection policy intact.
void
map_polar_rim(const ON_BrepLoop &loop, std::vector<PlaneBoundary> &boundaries,
	      std::map<int, ON_NurbsCurve> &mapped)
{
    if (loop.m_type != ON_BrepLoop::inner || loop.TrimCount() < 2)
	return;
    const auto *source = ON_RevSurface::Cast(loop.Face()->SurfaceOf());
    if (!source || !(source->IsSingular(0) || source->IsSingular(1) ||
		    source->IsSingular(2) || source->IsSingular(3)))
	return;

    const ON_BrepLoop *plane = nullptr;
    for (int i = 0; i < loop.TrimCount(); ++i) {
	const ON_BrepTrim *trim = loop.Trim(i);
	const ON_BrepEdge *edge = trim->Edge();
	if (!edge || edge->TrimCount() != 2)
	    return;
	const auto *model = ON_NurbsCurve::Cast(edge->EdgeCurveOf());
	// The checks on the trim spans must not skip knots in the
	// master. A full circle can also change parameterization.
	if (!model || model->Degree() < 2 || model->SpanCount() != 1 || model->IsClosed())
	    return;
	const ON_BrepLoop *mate = edge->Trim(edge->Trim(0) == trim ? 1 : 0)->Loop();
	if (!mate || (plane && mate != plane) || !ON_PlaneSurface::Cast(mate->Face()->SurfaceOf()))
	    return;
	plane = mate;
    }
    if (!plane || plane->TrimCount() != loop.TrimCount() ||
	boundaries.at(plane->m_loop_index) != PlaneBoundary::Project)
	return;

    ON_NurbsSurface target;
    if (source->GetNurbForm(target) != 2)
	return;
    for (int dir = 0; dir < 2; ++dir)
	if (STEP_surface_domain(target, dir) != target.Domain(dir))
	    return;

    std::map<int, ON_NurbsCurve> rim;
    for (int i = 0; i < loop.TrimCount(); ++i) {
	const ON_BrepTrim &trim = *loop.Trim(i);
	ON_NurbsCurve curve;
	if (!brlcad::step::oriented_pcurve(trim, false, curve) ||
	    !brlcad::step::remap_pcurve(*source, target, *trim.Edge()->EdgeCurveOf(),
		    curve, rim[trim.m_trim_index]))
	    return;
    }
    mapped.merge(rim);
    boundaries.at(plane->m_loop_index) = PlaneBoundary::KeepMate;
}

STEPentity *
edge_geometry(const ON_BrepEdge &edge, const std::vector<ParameterSpace> &spaces,
	      const std::vector<PlaneBoundary> &boundaries, const std::vector<bool> &strip_sides,
	      const std::map<int, ON_NurbsCurve> &mapped,
	      ON_Brep_Info_AP203 *info)
{
    STEPentity *model_curve = info->three_dimensional_curves.at(edge.EdgeCurveIndexOf());
    // STEP permits at most two associated pcurves. A redundant planar
    // trim at a cusp can make a reader introduce a crossing, even when
    // its 3D master would project exactly.
    if (edge.TrimCount() > 2)
	return model_curve;
    const bool paired = edge.TrimCount() == 2 &&
	(strip_sides[edge.m_ti[0]] || strip_sides[edge.m_ti[1]]);
    const ON_BrepTrim *trims[2];
    int count = 0;
    bool has_plane = false;
    bool conic_cusp = false;
    for (int i = 0; i < edge.TrimCount(); ++i) {
	const ON_BrepTrim *trim = edge.Trim(i);
	const ON_BrepFace *face = trim->Face();
	const ParameterSpace &space = spaces.at(face->m_si);
	if (!space.uv[0].IsIncreasing() || !space.uv[1].IsIncreasing()) {
	    if (mapped.count(trim->m_trim_index))
		trims[count++] = trim;
	    continue;
	}
	if (ON_PlaneSurface::Cast(face->SurfaceOf())) {
	    has_plane = true;
	    const PlaneBoundary policy = boundaries.at(trim->Loop()->m_loop_index);
	    if (policy == PlaneBoundary::Project)
		return model_curve;
	    if (policy == PlaneBoundary::KeepMate)
		continue;
	    if (policy == PlaneBoundary::ConicCusp)
		conic_cusp = true;
	} else if (!paired) {
	    // Sampled intersection curves can carry thousands of spans
	    // with knots unrelated to the 3D master's. Preserve compact
	    // linear and degree-changing trims on curved supports.
	    if (trim->SpanCount() != 1 ||
		(trim->Degree() > 1 && trim->Degree() == edge.Degree()))
		continue;
	}
	trims[count++] = trim;
    }
    // For two curved supports, avoid mixing an imported trim with
    // one reconstructed from a different parameterization.
    if (!count || (!has_plane && count != edge.TrimCount()))
	return model_curve;

    using namespace brlcad::step;
    const bool seam = count == 2 && trims[0]->Face() == trims[1]->Face();
    STEPentity *curve = CreateEntity(info->registry, info->instance_list,
	seam ? "SEAM_CURVE" : "SURFACE_CURVE");
    if (!SetString(curve, "name", "") || !SetEntity(curve, "curve_3d", model_curve) ||
	!SetEnum(curve, "master_representation", "CURVE_3D"))
	return nullptr;
    for (int i = 0; i < count; ++i) {
	const ON_BrepTrim &trim = *trims[i];
	const auto it = mapped.find(trim.m_trim_index);
	STEPentity *pc = it != mapped.end() ? emit_pcurve(it->second, trim.Face()->m_si, info) :
	    export_pcurve(trim, spaces.at(trim.Face()->m_si), conic_cusp, strip_sides[trim.m_trim_index], info);
	if (!pc || !AddEntity(curve, "associated_geometry", pc))
	    return nullptr;
    }
    return curve;
}

} // namespace

void
ON_3dPoint_to_Cartesian_point(ON_3dPoint *inpnt, STEPentity *step_pnt) {
    XYZ_to_Cartesian_point(inpnt->x, inpnt->y, inpnt->z, step_pnt);
}

void
ON_3dVector_to_Direction(ON_3dVector *invect, STEPentity *step_direction) {
    invect->Unitize();
    XYZ_to_Direction(invect->x, invect->y, invect->z, step_direction);
}

/* STEP needs explicit edges corresponding to what in OpenNURBS are
 * the UV space trimming curves
 */
void
Add_Edge(ON_BrepTrim *trim, STEPentity *edge_loop, ON_Brep_Info_AP203 *info)
{
    ON_BrepEdge *edge = trim->Edge();
    if (!edge)
	return; // A singular trim has no model-space edge.

    // Several edges can reference a single m_C3 curve. The loop refers
    // to the topological edge, which carries its own vertices and trims.
    STEPentity *oriented = info->registry->ObjCreate("ORIENTED_EDGE");
    brlcad::step::SetString(oriented, "name", "");
    brlcad::step::SetEntity(oriented, "edge_element", info->edge_curves.at(edge->m_edge_index));
    brlcad::step::SetBoolean(oriented, "orientation", trim->m_bRev3d ? BFalse : BTrue);
    info->oriented_edges.push_back(oriented);
    brlcad::step::AddEntity(edge_loop, "edge_list", oriented);
}

/* Rather than have the organization of elements in the step file be
 * dictated by the order in which they are built up from ON_Brep,
 * define a function that iterates over the structures to populate the
 * list in a way that puts the more complex/high-level structures at
 * the beginning of the file.
 */
void
Populate_Instance_List(ON_Brep_Info_AP203 *info)
{
    std::vector<STEPentity *>::iterator v_it;

    /* Topology */

    // High level structures
    info->instance_list->Append((STEPentity *)(info->advanced_brep), completeSE);
    for (STEPentity *item : info->items)
	info->instance_list->Append(item, completeSE);
    for (v_it = info->oriented_shells.begin();
	    v_it != info->oriented_shells.end(); ++v_it)
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    for (v_it = info->shells.begin(); v_it != info->shells.end(); ++v_it)
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);

    // Faces
    for (v_it = info->faces.begin(); v_it != info->faces.end(); ++v_it) {
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // inner_bounds
    for (v_it = info->inner_bounds.begin(); v_it != info->inner_bounds.end(); ++v_it) {
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // outer_bounds
    for (v_it = info->outer_bounds.begin(); v_it != info->outer_bounds.end(); ++v_it) {
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // edge_loops
    for (v_it = info->edge_loops.begin(); v_it != info->edge_loops.end(); ++v_it) {
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // oriented_edges
    for (v_it = info->oriented_edges.begin(); v_it != info->oriented_edges.end(); ++v_it) {
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // edge_curves
    for (v_it = info->edge_curves.begin(); v_it != info->edge_curves.end(); ++v_it) {
	if (*v_it) info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // vertex_pnts
    for (v_it = info->vertex_pnts.begin(); v_it != info->vertex_pnts.end(); ++v_it) {
	if (*v_it) info->instance_list->Append(*v_it, completeSE);
    }

    /* Geometry */

    // surfaces
    for (v_it = info->surfaces.begin(); v_it != info->surfaces.end(); ++v_it) {
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // three_dimensional_curves
    for (v_it = info->three_dimensional_curves.begin(); v_it != info->three_dimensional_curves.end(); ++v_it) {
	if (*v_it) info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // directions
    for (v_it = info->directions.begin(); v_it != info->directions.end(); ++v_it) {
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // vectors
    for (v_it = info->vectors.begin(); v_it != info->vectors.end(); ++v_it) {
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // cartesian_pnts
    for (v_it = info->cartesian_pnts.begin(); v_it != info->cartesian_pnts.end(); ++v_it) {
	info->instance_list->Append((STEPentity *)(*v_it), completeSE);
    }

    // Now that we know the ids for all the points, we can finalize the surface definitions
    ON_NurbsSurfaceCV_Finalize_GenericAggregates(info);
}

bool
ON_BRep_to_STEP(struct directory *dp, ON_Brep *brep, AP203_Contents *sc,
    STEPentity **brep_shape, STEPentity **brep_product, std::vector<STEPentity *> &items,
    bool create_product, std::string *diagnostic)
{
    //ON_wString wstr;
    //ON_TextLog dump(wstr);
    //brep->Dump(dump);
    //ON_String ssw = wstr;
    //bu_log("Brep:\n %s\n", ssw.Array());
    if (brep_shape) *brep_shape = NULL;
    if (brep_product) *brep_product = NULL;
    items.clear();
    if (!brep || !brep->m_F.Count()) {
	if (diagnostic) *diagnostic = "BRep has no exportable faces";
	return false;
    }

    BrepShellPlan shell_plan;
    std::string shell_diagnostic;
    if (!build_shell_plan(*brep, shell_plan, shell_diagnostic)) {
	if (diagnostic) *diagnostic = shell_diagnostic;
	return false;
    }

    ON_Brep_Info_AP203 *info = new ON_Brep_Info_AP203();
    info->registry = sc->registry;
    info->instance_list = sc->instance_list;
    info->split_closed = 0; /* For now, don't try splitting things - need some libbrep functionality before that can work */

    info->cartesian_pnts.reserve(brep->m_V.Count());
    info->vertex_pnts.assign(brep->m_V.Count(), (STEPentity *)0);
    info->three_dimensional_curves.assign(brep->m_C3.Count(), (STEPentity *)0);
    info->edge_curves.assign(brep->m_E.Count(), (STEPentity *)0);
    info->edge_loops.assign(brep->m_L.Count(), (STEPentity *)0);
    info->surfaces.assign(brep->m_S.Count(), (STEPentity *)0);
    info->faces.assign(brep->m_F.Count(), (STEPentity *)0);
    info->advanced_brep = NULL;

    STEPentity *context = sc->default_context;

    // Set up vertices and associated cartesian points
    const auto vertices = step_vertices(*brep);
    for (int i = 0; i < brep->m_V.Count(); ++i) {
	if (vertices[i] != i)
	    continue;
	// Cartesian points (actual 3D geometry)
	STEPentity *point = info->registry->ObjCreate("CARTESIAN_POINT");
	info->cartesian_pnts.push_back(point);
	brlcad::step::SetString(point, "name", "");
	ON_3dPoint v_pnt = brep->m_V[i].Point();
	ON_3dPoint_to_Cartesian_point(&v_pnt, point);

	// Vertex points (topological, references actual 3D geometry)
	info->vertex_pnts.at(i) = info->registry->ObjCreate("VERTEX_POINT");
	brlcad::step::SetString(info->vertex_pnts.at(i), "name", "");
	brlcad::step::SetEntity(info->vertex_pnts.at(i), "vertex_geometry", point);
    }

    std::vector<bool> strip_sides(brep->m_T.Count(), false);
    std::vector<double> gaps(brep->m_C3.Count(), 0.0);
    for (int i = 0; i < brep->m_L.Count(); ++i)
	mark_strip_sides(brep->m_L[i], strip_sides, gaps);

    // 3D curves
    for (int i = 0; i < brep->m_C3.Count(); ++i) {
	STEPentity *&geometry = info->three_dimensional_curves.at(i);
	ON_Curve* curve = brep->m_C3[i];

	/* Supported curve types */
	ON_LineCurve *l_curve = ON_LineCurve::Cast(curve);
	ON_NurbsCurve *n_curve = ON_NurbsCurve::Cast(curve);

	// Reconstructing a circular trim from spline samples can make
	// two distinct rims of a thin annulus cross. Keep complete
	// circles analytic. The edge vertices specify the seam.
	// Partial arcs still need their finite spline domains.
	ON_Arc arc;
	if (analytic_circle(curve, arc)) {
	    STEPentity *circle = placed_geometry(info, "CIRCLE", arc.Plane());
	    if (!circle || !brlcad::step::SetReal(circle, "radius", arc.Radius())) {
		if (diagnostic) *diagnostic = "could not construct a STEP circle";
		delete info;
		return false;
	    }
	    geometry = circle;
	    continue;
	}

	if (l_curve) {
	    ON_Line *m_line = &(l_curve->m_line);

	    /* In STEP, a line consists of a cartesian point and a 3D
	     * vector.  Since it does not appear that OpenNURBS data
	     * structures reference m_V points for these constructs,
	     * create our own
	     */

	    geometry = info->registry->ObjCreate("LINE");
	    STEPentity *point = info->registry->ObjCreate("CARTESIAN_POINT");
	    STEPentity *curr_dir = info->registry->ObjCreate("VECTOR");
	    STEPentity *orientation = info->registry->ObjCreate("DIRECTION");
	    brlcad::step::SetEntity(geometry, "pnt", point);
	    ON_3dPoint_to_Cartesian_point(&(m_line->from), point);
	    brlcad::step::SetEntity(geometry, "dir", curr_dir);
	    brlcad::step::SetEntity(curr_dir, "orientation", orientation);
	    ON_3dVector on_dir = m_line->Direction();
	    ON_3dVector_to_Direction(&(on_dir), orientation);
	    // EDGE_CURVE vertices bound the segment. A direction scaled
	    // by a short edge length can fall below the reader's vector
	    // resolution and disconnect the two incident faces.
	    brlcad::step::SetReal(curr_dir, "magnitude", 1.0);
	    brlcad::step::SetString(point, "name", "");
	    brlcad::step::SetString(orientation, "name", "");
	    brlcad::step::SetString(curr_dir, "name", "");
	    brlcad::step::SetString(geometry, "name", "");

	    info->cartesian_pnts.push_back(point);
	    info->directions.push_back(orientation);
	    info->vectors.push_back(curr_dir);
	    continue;
	}

	ON_NurbsCurve converted;
	if (!n_curve && curve->GetNurbForm(converted))
	    n_curve = &converted;
	if (n_curve) {
	    ON_NurbsCurve refined;
	    geometry = ON_NurbsCurve_to_STEP(brlcad::step::export_strip_spans(*n_curve, refined, gaps[i]), info);
	}
	if (!geometry) {
	    if (diagnostic) *diagnostic = "could not export STEP edge spline";
	    delete info;
	    return false;
	}
    }

    // edge topology - ON_BrepEdge -> edge curve
    for (int i = 0; i < brep->m_E.Count(); ++i) {
	ON_BrepEdge *edge = &(brep->m_E[i]);
	info->edge_curves.at(i) = info->registry->ObjCreate("EDGE_CURVE");

	STEPentity *e_curve = info->edge_curves.at(i);
	brlcad::step::SetString(e_curve, "name", "");
	/* ON_BrepEdge is a proxy over m_C3.  Its topological start/end can run
	 * opposite the stored curve, particularly after STEP import.  STEP's
	 * same_sense records precisely that relationship. */
	brlcad::step::SetBoolean(e_curve, "same_sense",
	    edge->ProxyCurveIsReversed() ? BFalse : BTrue);
	brlcad::step::SetEntity(e_curve, "edge_start",
	    info->vertex_pnts.at(vertices.at(edge->m_vi[0])));
	brlcad::step::SetEntity(e_curve, "edge_end",
	    info->vertex_pnts.at(vertices.at(edge->m_vi[1])));
    }

    // loop topology.  STEP defines loops with 3D edge curves, but
    // OpenNURBS describes ON_BrepLoops with 2d trim curves.  So for a
    // given loop, we need to iterate over the trims, for each trim
    // get the index of its corresponding edge, and add that edge to
    // the _edge_list for the loop.
    std::set<int> bounded_planes;
    std::vector<PlaneBoundary> boundaries(brep->m_L.Count(), PlaneBoundary::Project);
    for (int i = 0; i < brep->m_L.Count(); ++i) {
	ON_BrepLoop *loop= &(brep->m_L[i]);
	const ON_BrepFace *face = loop->Face();
	if (face && ON_PlaneSurface::Cast(face->SurfaceOf())) {
	    const bool bounded = needs_bounded_plane(*loop);
	    if (bounded)
		bounded_planes.insert(face->m_si);
	    boundaries[i] = plane_boundary(*loop, bounded);
	}
	info->edge_loops.at(i) = info->registry->ObjCreate("EDGE_LOOP");
	brlcad::step::SetString(info->edge_loops.at(i), "name", "");
	for (int l = 0; l < loop->TrimCount(); ++l) {
	    Add_Edge(loop->Trim(l), info->edge_loops.at(i), info);
	}
    }

    std::vector<ParameterSpace> spaces(brep->m_S.Count());
    for (int i = 0; i < brep->m_S.Count(); ++i) {
	if (!export_surface(brep->m_S[i], i, bounded_planes.count(i), spaces[i], info)) {
	    if (diagnostic) *diagnostic = "could not export STEP face support";
	    delete info;
	    return false;
	}
    }

    std::map<int, ON_NurbsCurve> mapped;
    for (int i = 0; i < brep->m_L.Count(); ++i)
	map_polar_rim(brep->m_L[i], boundaries, mapped);

    // Build curve-on-surface references once both supports are available.
    for (int i = 0; i < brep->m_E.Count(); ++i) {
	STEPentity *geometry = edge_geometry(brep->m_E[i], spaces, boundaries, strip_sides, mapped, info);
	if (!geometry || !brlcad::step::SetEntity(info->edge_curves.at(i), "edge_geometry", geometry)) {
	    if (diagnostic) *diagnostic = "could not export STEP edge geometry";
	    delete info;
	    return false;
	}
    }

    /* A BRL-CAD BRep stores a cavity shell with its faces already directed
     * toward the material.  STEP's BREP_WITH_VOIDS instead gives the base
     * CLOSED_SHELL a solid-shell orientation and reverses that shell through
     * ORIENTED_CLOSED_SHELL.  Invert only the base ADVANCED_FACE senses here;
     * the false-oriented wrapper then reconstructs the source face direction
     * exactly rather than reversing the cavity twice. */
    std::vector<bool> reverse_void_base_face(brep->m_F.Count(), false);
    for (const auto &volume : shell_plan.volumes) {
	for (size_t component : volume.voids) {
	    for (int face : shell_plan.components[component])
		reverse_void_base_face[face] = true;
	}
    }

    // faces
    for (int i = 0; i < brep->m_F.Count(); ++i) {
	ON_BrepFace* face = &(brep->m_F[i]);
	info->faces.at(i) = info->registry->ObjCreate("ADVANCED_FACE");
	STEPentity *step_face = info->faces.at(i);
	brlcad::step::SetString(step_face, "name", "");
	if (!brlcad::step::SetEntity(step_face, "face_geometry",
		info->surfaces.at(face->SurfaceIndexOf()))) {
	    bu_log("Unable to assign advanced face geometry for %s\n", dp->d_namep);
	    if (diagnostic) *diagnostic = "could not assign STEP advanced-face geometry";
	    delete info;
	    return false;
	}
	bool same_sense = !face->m_bRev;
	if (reverse_void_base_face[i]) same_sense = !same_sense;
	brlcad::step::SetBoolean(step_face, "same_sense",
	    same_sense ? BTrue : BFalse);

	for (int j = 0; j < face->LoopCount(); ++j) {
	    ON_BrepLoop *curr_loop = face->Loop(j);
	    if (curr_loop == face->OuterLoop()) {
		STEPentity *outer_bound = info->registry->ObjCreate("FACE_OUTER_BOUND");
		brlcad::step::SetString(outer_bound, "name", "");
		brlcad::step::SetEntity(outer_bound, "bound",
		    info->edge_loops.at(curr_loop->m_loop_index));
		brlcad::step::SetBoolean(outer_bound, "orientation",
		    face->m_bRev ? BFalse : BTrue);
		brlcad::step::AddEntity(step_face, "bounds", outer_bound);
		info->outer_bounds.push_back(outer_bound);
	    } else {
		STEPentity *inner_bound = info->registry->ObjCreate("FACE_BOUND");
		brlcad::step::SetString(inner_bound, "name", "");
		brlcad::step::SetEntity(inner_bound, "bound",
		    info->edge_loops.at(curr_loop->m_loop_index));
		brlcad::step::SetBoolean(inner_bound, "orientation",
		    face->m_bRev ? BFalse : BTrue);
		brlcad::step::AddEntity(step_face, "bounds", inner_bound);
		info->inner_bounds.push_back(inner_bound);
	    }
	}
    }

    // Keep each connected component in its own STEP shell.
    for (size_t component = 0; component < shell_plan.components.size(); ++component) {
	const char *shell_type = shell_plan.solid ||
	    shell_plan.component_closed[component] ? "CLOSED_SHELL" : "OPEN_SHELL";
	STEPentity *shell = info->registry->ObjCreate(shell_type);
	if (!shell) {
	    if (diagnostic) *diagnostic = "schema cannot represent the required BRep shell";
	    delete info;
	    return false;
	}
	brlcad::step::SetString(shell, "name", "");
	for (std::vector<int>::const_iterator face =
		shell_plan.components[component].begin();
		face != shell_plan.components[component].end(); ++face) {
	    if (!brlcad::step::AddEntity(shell, "cfs_faces", info->faces.at(*face))) {
		if (diagnostic) *diagnostic = "could not assign a face to its STEP shell";
		delete info;
		return false;
	    }
	}
	info->shells.push_back(shell);
    }

    const char *representation_type = NULL;
    if (shell_plan.solid) {
	for (const auto &volume : shell_plan.volumes) {
	    STEPentity *solid = info->registry->ObjCreate(
		volume.voids.empty() ? "MANIFOLD_SOLID_BREP" : "BREP_WITH_VOIDS");
	    if (!solid || !brlcad::step::SetEntity(solid, "outer", info->shells[volume.outer])) {
		if (diagnostic) *diagnostic = "could not construct a STEP manifold BRep";
		delete info;
		return false;
	    }
	    brlcad::step::SetString(solid, "name", "");
	    info->items.push_back(solid);
	    for (size_t component : volume.voids) {
		STEPentity *oriented = info->registry->ObjCreate("ORIENTED_CLOSED_SHELL");
		if (!oriented ||
			!brlcad::step::SetEntity(oriented, "closed_shell_element",
			    info->shells[component]) ||
			!brlcad::step::AddEntity(solid, "voids", oriented)) {
		    if (diagnostic) *diagnostic = "could not construct a STEP oriented void shell";
		    delete info;
		    return false;
		}
		brlcad::step::SetString(oriented, "name", "");
		brlcad::step::SetBoolean(oriented, "orientation", BFalse);
		info->oriented_shells.push_back(oriented);
	    }
	}
	representation_type = "ADVANCED_BREP_SHAPE_REPRESENTATION";
    } else {
	STEPentity *model = info->registry->ObjCreate("SHELL_BASED_SURFACE_MODEL");
	if (!model) {
	    if (diagnostic) *diagnostic = "schema cannot represent a shell-based surface model";
	    delete info;
	    return false;
	}
	brlcad::step::SetString(model, "name", "");
	info->items.push_back(model);
	for (std::vector<STEPentity *>::const_iterator shell = info->shells.begin();
		shell != info->shells.end(); ++shell) {
	    if (!brlcad::step::AddEntity(model,
		    "sbsm_boundary", *shell)) {
		if (diagnostic) *diagnostic = "could not assign a surface-model boundary";
		delete info;
		return false;
	    }
	}
	representation_type = "MANIFOLD_SURFACE_SHAPE_REPRESENTATION";
    }

    info->advanced_brep = info->registry->ObjCreate(representation_type);
    std::ostringstream ss;
    ss << "'" << dp->d_namep << "'";
    std::string str = ss.str();
    brlcad::step::SetString(info->advanced_brep, "name", str.c_str());
    for (STEPentity *item : info->items) {
	if (!brlcad::step::AddEntity(info->advanced_brep, "items", item)) {
	    if (diagnostic) *diagnostic = "could not add geometry to its STEP shape representation";
	    delete info;
	    return false;
	}
    }
    brlcad::step::SetEntity(info->advanced_brep, "context_of_items", context);

    (*brep_product) = create_product ?
	Add_Shape_Definition_Representation(dp, sc, info->advanced_brep) : NULL;
    (*brep_shape) = info->advanced_brep;

    Populate_Instance_List(info);
    items.swap(info->items);

    delete info;
    return (!create_product || *brep_product) && *brep_shape && !items.empty();
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
