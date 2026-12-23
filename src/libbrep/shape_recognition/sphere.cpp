/*                      S P H E R E . C P P
 * BRL-CAD
 *
 * Copyright (c) 2020-2026 United States Government as represented by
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
/** @file sphere.cpp
 *
 * Brief description
 *
 */

#include "common.h"

#include <set>
#include <map>

#include "bu/str.h"
#include "bu/malloc.h"
#include "shape_recognition.h"

int
sph_validate_face(const ON_BrepFace *forig, const ON_BrepFace *fcand)
{
    ON_Sphere sorig;
    ON_Surface *ssorig = forig->SurfaceOf()->Duplicate();
    ssorig->IsSphere(&sorig, BREP_SPHERICAL_TOL);
    delete ssorig;

    ON_Sphere scand;
    ON_Surface *sscand = fcand->SurfaceOf()->Duplicate();
    sscand->IsSphere(&scand, BREP_SPHERICAL_TOL);
    delete sscand;

    // Make sure the sphere centers match
    if (sorig.Center().DistanceTo(scand.Center()) > VUNITIZE_TOL) return 0;

    // Make sure the radii match
    if (!NEAR_ZERO(sorig.Radius() - scand.Radius(), VUNITIZE_TOL)) return 0;

    // TODO - make sure negative/positive status for both faces is the same.

    return 1;
}


/* Return -1 if the sphere face is pointing in toward the center,
 * 1 if it is pointing out, and 0 if there is some other problem */
int
negative_sphere(const ON_Brep *brep, int face_index, double sph_tol)
{
    int ret = 0;
    const ON_Surface *surf = brep->m_F[face_index].SurfaceOf();
    ON_Sphere sph;
    ON_Surface *cs = surf->Duplicate();
    cs->IsSphere(&sph, sph_tol);
    delete cs;

    ON_3dPoint pnt;
    ON_3dVector normal;
    double u = surf->Domain(0).Mid();
    double v = surf->Domain(1).Mid();
    if (!surf->EvNormal(u, v, pnt, normal)) return 0;

    ON_3dVector vect = pnt - sph.Center();
    double dotp = ON_DotProduct(vect, normal);

    if (NEAR_ZERO(dotp, VUNITIZE_TOL)) return 0;
    ret = (dotp < 0) ? -1 : 1;
    if (brep->m_F[face_index].m_bRev) ret = -1 * ret;
    return ret;
}

static void
append_unique_plane(ON_SimpleArray<ON_Plane> *planes, const ON_Plane &plane)
{
    for (int plane_index = 0; plane_index < planes->Count(); ++plane_index) {
	const ON_Plane &candidate = (*planes)[plane_index];
	if (candidate.Normal().IsParallelTo(plane.Normal(), VUNITIZE_TOL) &&
		fabs(candidate.DistanceTo(plane.Origin())) <= BREP_PLANAR_TOL)
	    return;
    }
    planes->Append(plane);
}

int
sph_clipping_planes(struct subbrep_shoal_data *data, ON_SimpleArray<ON_Plane> *planes)
{
    const std::set<int> shoal_loops(data->shoal_loops,
	data->shoal_loops + data->shoal_loops_cnt);

    for (int loop_index : shoal_loops) {
	const ON_BrepLoop *loop = &data->i->brep->m_L[loop_index];
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const ON_BrepTrim *trim = loop->Trim(trim_index);
	    const ON_BrepEdge *edge = trim->Edge();
	    if (trim->m_type == ON_BrepTrim::singular && !edge)
		continue;
	    if (!edge || edge->TrimCount() != 2)
		return 0;
	    const ON_BrepTrim *mate = edge->Trim(edge->Trim(0) == trim ? 1 : 0);
	    const ON_BrepFace *mate_face = mate ? mate->Face() : nullptr;
	    if (!mate_face || mate == trim || !mate->Loop())
		return 0;
	    if (shoal_loops.count(mate->Loop()->m_loop_index)) {
		const bool reversed = trim->m_bRev3d != loop->Face()->m_bRev;
		const bool mate_reversed = mate->m_bRev3d != mate_face->m_bRev;
		if (reversed == mate_reversed)
		    return 0;
		continue;
	    }

	    ON_Plane plane;
	    if (mate_face == loop->Face() ||
		    (!mate_face->SurfaceOf()->IsPlanar(&plane, BREP_PLANAR_TOL) &&
		    !edge->EdgeCurveOf()->IsPlanar(&plane, BREP_PLANAR_TOL)))
		return 0;
	    append_unique_plane(planes, plane);
	}
    }

    return 1;
}


int
sph_corner_plane(const struct subbrep_shoal_data *data,
    const std::set<int> &boundary_edges, const ON_3dPointArray &interior,
    ON_SimpleArray<ON_Plane> *planes)
{
    if (data->shoal_loops_cnt != 1 || boundary_edges.size() != 3 ||
	    !interior.Count())
	return -1;

    const ON_Brep *brep = data->i->brep;
    const ON_BrepLoop &loop = brep->m_L[data->shoal_loops[0]];
    const ON_BrepFace *face = loop.Face();
    ON_Sphere sphere;
    if (loop.m_type != ON_BrepLoop::outer || face->LoopCount() != 1 ||
	    !face->SurfaceOf()->IsSphere(&sphere, BREP_SPHERICAL_TOL) ||
	    !sphere.Center().IsValid() || sphere.Radius() <= ON_ZERO_TOLERANCE)
	return -1;

    const double angular_tol = ON_SQRT_EPSILON;
    const double distance_tol = angular_tol * sphere.Radius();
    if (!face->SurfaceOf()->IsSphere(&sphere, distance_tol))
	return -1;

    std::map<int, int> vertex_uses;
    std::map<int, ON_Plane> arc_planes;
    for (int edge_index : boundary_edges) {
	const ON_BrepEdge &edge = brep->m_E[edge_index];
	ON_Arc arc;
	if (edge.TrimCount() != 2 || edge.m_vi[0] == edge.m_vi[1] ||
		!edge.IsArc(NULL, &arc, distance_tol) ||
		arc.AngleRadians() >= ON_PI - angular_tol ||
		arc.Center().DistanceTo(sphere.Center()) > distance_tol ||
		!NEAR_EQUAL(arc.Radius(), sphere.Radius(), distance_tol))
	    return -1;

	const ON_BrepFace *mate = edge.Trim(0)->Face();
	if (mate == face)
	    mate = edge.Trim(1)->Face();
	ON_Cylinder cylinder;
	const ON_Plane plane = arc.Plane();
	if (!mate || mate == face ||
		!mate->SurfaceOf()->IsCylinder(&cylinder, distance_tol) ||
		!NEAR_EQUAL(cylinder.circle.Radius(), sphere.Radius(), distance_tol) ||
		ON_CrossProduct(plane.Normal(), cylinder.Axis()).Length() > angular_tol ||
		ON_Line(cylinder.circle.Center(), cylinder.circle.Center() +
		    cylinder.Axis()).DistanceTo(sphere.Center()) > distance_tol)
	    return -1;

	arc_planes.emplace(edge_index, plane);
	++vertex_uses[edge.m_vi[0]];
	++vertex_uses[edge.m_vi[1]];
    }
    if (vertex_uses.size() != 3)
	return -1;

    ON_3dPointArray corners;
    for (const auto &entry : vertex_uses) {
	if (entry.second != 2)
	    return -1;
	corners.Append(brep->m_V[entry.first].Point());
    }

    ON_SimpleArray<ON_Plane> corner_planes;
    for (const auto &entry : arc_planes) {
	const ON_BrepEdge &edge = brep->m_E[entry.first];
	ON_Plane plane = entry.second;
	for (const auto &vertex : vertex_uses) {
	    if (vertex.first == edge.m_vi[0] || vertex.first == edge.m_vi[1])
		continue;
	    const double distance = plane.DistanceTo(brep->m_V[vertex.first].Point());
	    if (NEAR_ZERO(distance, distance_tol))
		return -1;
	    if (distance > 0)
		plane.Flip();
	}
	for (int sample = 0; sample < interior.Count(); ++sample)
	    if (plane.DistanceTo(interior[sample]) > distance_tol)
		return -1;
	corner_planes.Append(plane);
    }

    /* The chord triangle closes the planar nucleus. The parallel outer
     * plane bounds the clipping polyhedron without intersecting the sphere. */
    ON_Plane chord(corners[0], corners[1], corners[2]);
    if (!chord.IsValid())
	return -1;
    if (chord.DistanceTo(sphere.Center()) < 0)
	chord.Flip();
    *planes = corner_planes;
    const int chord_index = planes->Count();
    planes->Append(chord);
    const ON_3dVector outward = -chord.Normal();
    planes->Append(ON_Plane(sphere.Center() + 2 * sphere.Radius() * outward,
	outward));
    return chord_index;
}


int
sph_implicit_params(struct subbrep_shoal_data *data,
    ON_SimpleArray<ON_Plane> *sph_planes, int shoal_nonplanar_face,
    bool add_bounds)
{
    ON_Sphere sph;
    ON_Surface *cs = data->i->brep->m_L[data->shoal_loops[0]].Face()->SurfaceOf()->Duplicate();
    cs->IsSphere(&sph, BREP_SPHERICAL_TOL);
    delete cs;

    int need_arbn = ((*sph_planes).Count() == 0) ? 0 : 1;

    // Populate the CSG implicit primitive data
    data->params->csg_type = SPHERE;
    // Flag the sphere according to the negative or positive status of the
    // sphere surface.
    data->params->negative = negative_sphere(data->i->brep, shoal_nonplanar_face, BREP_SPHERICAL_TOL);
    data->params->bool_op = (data->params->negative == -1) ? '-' : 'u';

    ON_3dPoint origin = sph.Center();
    BN_VMOVE(data->params->origin, origin);
    data->params->radius = sph.Radius();

    if (need_arbn && add_bounds) {
	ON_3dVector xplus = sph.PointAt(0, 0) - sph.Center();
	ON_3dVector yplus = sph.PointAt(M_PI/2, 0) - sph.Center();
	ON_3dVector zplus = sph.NorthPole() - sph.Center();
	ON_3dPoint xmax = sph.Center() + 1.01*xplus;
	ON_3dPoint xmin = sph.Center() - 1.01*xplus;
	ON_3dPoint ymax = sph.Center() + 1.01*yplus;
	ON_3dPoint ymin = sph.Center() - 1.01*yplus;
	ON_3dPoint zmax = sph.Center() + 1.01*zplus;
	ON_3dPoint zmin = sph.Center() - 1.01*zplus;
	xplus.Unitize();
	yplus.Unitize();
	zplus.Unitize();
	(*sph_planes).Append(ON_Plane(xmin, -1 * xplus));
	(*sph_planes).Append(ON_Plane(xmax, xplus));
	(*sph_planes).Append(ON_Plane(ymin, -1 * yplus));
	(*sph_planes).Append(ON_Plane(ymax, yplus));
	(*sph_planes).Append(ON_Plane(zmin, -1 * zplus));
	(*sph_planes).Append(ON_Plane(zmax, zplus));
    }

    return need_arbn;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
