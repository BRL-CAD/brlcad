/*                    R E V O L V E _ B R E P . C P P
 * BRL-CAD
 *
 * Copyright (c) 2008-2026 United States Government as represented by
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
/** @file revolve_brep.cpp
 *
 * Convert a Revolved Sketch to b-rep form
 *
 */

#include "common.h"

#include <utility>
#include <vector>

#include "raytrace.h"
#include "rt/geom.h"
#include "nmg.h"
#include "brep.h"
#include "primitives/brep/primitive_brep.h"
#include "primitives/sketch/sketch_brep.h"

static bool
FindLoops(ON_Brep **b, const ON_Line *revaxis, fastf_t ang,
	const struct bn_tol *tol, int *profile_loop_count)
{
    std::vector<ON_SimpleArray<ON_Curve *> > loops;
    std::vector<bool> closed;
    if (!rt_sketch_brep_order_chains(**b, tol, &loops, &closed)) {
	bu_log("rt_revolve_brep: sketch segments do not form profile chains\n");
	return false;
    }

    const double tolerance = (tol && tol->dist > 0.0) ?
	tol->dist : RT_LEN_TOL;
    const ON_3dVector axis_direction = revaxis->Direction();
    const double axis_squared = axis_direction * axis_direction;
    if (axis_squared <= ON_ZERO_TOLERANCE)
	return false;
    const auto axis_projection = [&](const ON_3dPoint &point) {
	const double parameter = ((point - revaxis->from) * axis_direction) /
	    axis_squared;
	return revaxis->from + parameter * axis_direction;
    };

    size_t outer_index = 0;
    double largest_diagonal = -1.0;
    for (size_t i = 0; i < loops.size(); ++i) {
	ON_BoundingBox bounds;
	for (int j = 0; j < loops[i].Count(); ++j)
	    loops[i][j]->GetBoundingBox(bounds, true);
	if (!closed[i]) {
	    bounds.Set(axis_projection(loops[i][0]->PointAtStart()), true);
	    bounds.Set(axis_projection(
		loops[i][loops[i].Count() - 1]->PointAtEnd()), true);
	}
	const double diagonal = bounds.Diagonal().Length();
	if (diagonal > largest_diagonal) {
	    largest_diagonal = diagonal;
	    outer_index = i;
	}
    }

    for (size_t i = 0; i < loops.size(); ++i) {
	ON_PolyCurve *poly_curve = new ON_PolyCurve();
	// Sweeping an edge on the axis gives a zero-area strip. Leave the
	// wall open at its poles and use this edge between the caps.
	int first = 0;
	int count = loops[i].Count();
	if (closed[i]) {
	    for (int j = 0; j < count; ++j) {
		const ON_Curve &curve = *loops[i][j];
		const ON_3dPoint a = curve.PointAtStart(), tip = curve.PointAtEnd();
		const bool start_on_axis = a.DistanceTo(axis_projection(a)) <= ON_ZERO_TOLERANCE;
		const bool end_on_axis = tip.DistanceTo(axis_projection(tip)) <= ON_ZERO_TOLERANCE;
		if (start_on_axis && end_on_axis && curve.IsLinear(ON_ZERO_TOLERANCE)) {
		    first = j + 1;
		    --count;
		    break;
		}
		// Keep a closed profile's angular seam away from a pole.
		if (start_on_axis && !end_on_axis)
		    first = j + 1;
	    }
	}
	for (int j = 0; j < count; ++j) {
	    const int index = (first + j) % loops[i].Count();
	    ON_Curve *segment = loops[i][index]->DuplicateCurve();
	    if (!segment || !poly_curve->Append(segment)) {
		delete segment;
		delete poly_curve;
		return false;
	    }
	}
	if (!closed[i]) {
	    const ON_3dPoint start = poly_curve->PointAtStart();
	    const ON_3dPoint end = poly_curve->PointAtEnd();
	    const ON_3dPoint end_axis = axis_projection(end);
	    const ON_3dPoint start_axis = axis_projection(start);
	    // Keep the implicit closure in the same pole-to-pole form.
	    const auto radial = [&](const ON_3dPoint &from, const ON_3dPoint &to,
		    bool prepend) {
		if (from.DistanceTo(to) <= tolerance)
		    return true;
		ON_Curve *line = new ON_LineCurve(from, to);
		if (prepend ? poly_curve->Prepend(line) : poly_curve->Append(line))
		    return true;
		delete line;
		return false;
	    };
	    if (!radial(start_axis, start, true) || !radial(end, end_axis, false)) {
		delete poly_curve;
		return false;
	    }
	}
	poly_curve->SynchronizeSegmentDomains();
	ON_NurbsCurve *revcurve = ON_NurbsCurve::New();
	if (poly_curve->GetNurbForm(*revcurve) <= 0) {
	    delete revcurve;
	    delete poly_curve;
	    return false;
	}
	delete poly_curve;
	ON_RevSurface *revsurf = ON_RevSurface::New();
	revsurf->m_curve = revcurve;
	revsurf->m_axis = *revaxis;
	revsurf->m_angle = ON_Interval(0, ang);
	revsurf->m_t = revsurf->m_angle;
	revsurf->m_bTransposed = false;
	revsurf->BoundingBox();
	ON_BrepFace *face = (*b)->NewFace(*revsurf);
	delete revsurf;
	if (!face)
	    return false;
	if (i == outer_index)
	    (*b)->FlipFace(*face);
    }
    if (profile_loop_count)
	*profile_loop_count = static_cast<int>(loops.size());
    return true;
}


extern "C" void
rt_revolve_brep(ON_Brep **b, const struct rt_db_internal *ip, const struct bn_tol *tol)
{
    struct rt_revolve_internal *rip;
    struct rt_sketch_internal *eip;

    rip = (struct rt_revolve_internal *)ip->idb_ptr;
    RT_REVOLVE_CK_MAGIC(rip);
    eip = rip->skt;
    RT_SKETCH_CK_MAGIC(eip);

    ON_3dVector plane_y_dir(rip->axis3d);
    ON_3dVector plane_x_dir(rip->r);
    if (!plane_y_dir.Unitize()) {
	(*b)->Destroy();
	return;
    }
    plane_x_dir -= (plane_x_dir * plane_y_dir) * plane_y_dir;
    if (!plane_x_dir.Unitize()) {
	(*b)->Destroy();
	return;
    }
    const ON_3dPoint plane_origin(rip->v3d);
    const bool full_revolve = fabs(rip->ang) >= 2.0 * ON_PI;
    const fastf_t revolution_angle = full_revolve ?
	2.0 * ON_PI : fabs(rip->ang);

    // REVOLVE profile coordinates are radial distance and axis height.
    // The referenced SKETCH placement vectors do not participate in the
    // primitive definition and must not affect the generated BRep.
    const ON_Plane sketch_plane = ON_Plane(plane_origin, plane_x_dir, plane_y_dir);
    ON_Xform embedding;
    if (!rt_sketch_brep_embedding(&embedding, plane_origin, plane_x_dir,
	    plane_y_dir)) {
	(*b)->Destroy();
	return;
    }

    for (size_t i = 0; i < eip->curve.count; ++i) {
	enum rt_sketch_brep_curve_status status;
	ON_Curve *curve = rt_sketch_brep_curve(eip, i, embedding, tol,
	    &status);
	if (status == RT_SKETCH_BREP_CURVE_DEGENERATE)
	    continue;
	if (!curve) {
	    bu_log("rt_revolve_brep: sketch segment %zu is invalid or unsupported\n",
		i);
	    (*b)->Destroy();
	    return;
	}
	(*b)->m_C3.Append(curve);
    }

    vect_t endpoint;
    if (rip->ang < 0.0)
	VSUB2(endpoint, rip->v3d, rip->axis3d);
    else
	VADD2(endpoint, rip->v3d, rip->axis3d);
    const ON_Line& revaxis = ON_Line(ON_3dPoint(rip->v3d), ON_3dPoint(endpoint));

    int profile_loop_count = 0;
    if (!FindLoops(b, &revaxis, revolution_angle, tol,
	    &profile_loop_count)) {
	(*b)->Destroy();
	return;
    }

    // Create the two boundary surfaces, if it's not a full revolution
    if (!full_revolve) {
	ON_3dVector axis_direction(rip->axis3d);
	if (!axis_direction.Unitize()) {
	    (*b)->Destroy();
	    return;
	}
	ON_Xform rotation;
	rotation.Rotation(rip->ang, axis_direction, ON_3dPoint(rip->v3d));
	ON_Plane end_plane(sketch_plane);
	if (!end_plane.Transform(rotation)) {
	    (*b)->Destroy();
	    return;
	}

	const double tolerance = (tol && tol->dist > 0.0) ?
	    tol->dist : RT_LEN_TOL;
	(*b)->SetTrimIsoFlags();
	ON_SimpleArray<int> start_edges;
	ON_SimpleArray<int> end_edges;
	for (int i = 0; i < (*b)->m_E.Count(); ++i) {
	    const ON_BrepEdge &edge = (*b)->m_E[i];
	    if (edge.m_ti.Count() != 1)
		continue;
	    if (!edge.IsClosed() &&
		(revaxis.DistanceTo(edge.PointAtStart()) > tolerance ||
		 revaxis.DistanceTo(edge.PointAtEnd()) > tolerance))
		continue;
	    // The untransposed revolution parameter runs west to east.
	    // These trims distinguish the caps even when both occupy
	    // the same plane at a half turn or the profile has negative radii.
	    const ON_BrepTrim &trim = (*b)->m_T[edge.m_ti[0]];
	    if (trim.m_iso == ON_Surface::W_iso)
		start_edges.Append(i);
	    else if (trim.m_iso == ON_Surface::E_iso)
		end_edges.Append(i);
	}
	if (start_edges.Count() != profile_loop_count ||
	    end_edges.Count() != profile_loop_count) {
	    bu_log("rt_revolve_brep: could not identify exact cap boundaries\n");
	    (*b)->Destroy();
	    return;
	}

	// Face normals follow the sweep direction and the signed radius.
	bool flip_start = rip->ang < 0.0;
	for (int i = 0; i < start_edges.Count(); ++i) {
	    const auto &edge = (*b)->m_E[start_edges[i]];
	    const double radius = (edge.PointAt(edge.Domain().Mid()) - plane_origin) * plane_x_dir;
	    if (fabs(radius) > tolerance) {
		flip_start = (radius < 0.0) != (rip->ang < 0.0);
		break;
	    }
	}
	int start_face = -1, end_face = -1;
	if (!rt_brep_mate_planar_cap_loops(**b, start_edges, sketch_plane,
		flip_start, tol, &start_face, false) ||
	    !rt_brep_mate_planar_cap_loops(**b, end_edges, end_plane,
		!flip_start, tol, &end_face, true)) {
	    (*b)->Destroy();
	    return;
	}

	// Each profile wall must traverse its shared edge opposite the
	// start cap. Sketch chains can have either winding, independently.
	for (int i = 0; i < (*b)->m_E.Count(); ++i) {
	    const ON_BrepEdge &edge = (*b)->m_E[i];
	    if (edge.m_ti.Count() != 2)
		continue;
	    const ON_BrepTrim *cap = edge.Trim(0);
	    const ON_BrepTrim *wall = edge.Trim(1);
	    if (wall->Face()->m_face_index == start_face)
		std::swap(cap, wall);
	    if (cap->Face()->m_face_index != start_face ||
		wall->Face()->m_face_index == end_face)
		continue;
	    if ((cap->m_bRev3d != cap->Face()->m_bRev) ==
		(wall->m_bRev3d != wall->Face()->m_bRev))
		(*b)->FlipFace(*wall->Face());
	}
    }

    (*b)->Compact();
    (*b)->SetTolerancesBoxesAndFlags(false);
    const double final_tolerance = (tol && tol->dist > 0.0) ?
	tol->dist : RT_LEN_TOL;
    for (int i = 0; i < (*b)->m_E.Count(); ++i)
	if ((*b)->m_E[i].m_tolerance < 0.0)
	    (*b)->m_E[i].m_tolerance = final_tolerance;
    ON_wString messages;
    ON_TextLog log(messages);
    if (!(*b)->IsValid(&log) || !(*b)->IsSolid()) {
	ON_String text(messages);
	bu_log("rt_revolve_brep: failed to construct a valid solid BRep:\n%s",
	    text.Array());
	(*b)->Destroy();
    }
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
