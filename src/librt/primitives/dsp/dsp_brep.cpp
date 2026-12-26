/*                    D S P _ B R E P . C P P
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
/** @file dsp_brep.cpp
 *
 * Convert a Displacement Map to b-rep form
 *
 */

#include "common.h"

#include <cmath>
#include <vector>

#include "bn/mat.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "brep.h"

#include "../../librt_private.h"
#include "primitives/brep/primitive_brep.h"
#include "./dsp.h"


// The DSP samples are vertices, not control points. A bilinear patch
// through four corners also misses the crease along the chosen diagonal.
// Use the same two planes as the solid raytracer, even in smooth mode
// (smoothing affects shading normals only).
bool
_rt_dsp_boundary_mesh(ON_Mesh &mesh, const rt_dsp_internal *dsp)
{
    const double det = bn_mat_determinant(dsp->dsp_stom);
    if (!std::isfinite(det) || ZERO(det) || ZERO(dsp->dsp_stom[MSA]))
	return false;

    const int nx = dsp->dsp_xcnt, ny = dsp->dsp_ycnt;
    const int samples = nx * ny;
    const int perimeter = 2 * (nx + ny - 2);
    mesh.m_dV.Reserve(samples + perimeter + 1);
    const auto point = [&](double x, double y, double z) {
	point_t p = {x, y, z}, model;
	MAT4X3PNT(model, dsp->dsp_stom, p);
	mesh.m_dV.Append(ON_3dPoint(model));
	return mesh.m_dV.Count() - 1;
    };

    bool touches_base = false;
    std::vector<int> base(samples, -1);
    for (int y = 0; y < ny; ++y) {
	for (int x = 0; x < nx; ++x) {
	    const int h = DSP(dsp, x, y);
	    const int i = point(x, y, h);
	    if (!h) {
		base[i] = i;
		touches_base = true;
	    }
	}
    }
    const auto bottom = [&](int i) {
	if (base[i] < 0)
	    base[i] = point(i % nx, i / nx, 0);
	return base[i];
    };
    mesh.m_F.Reserve((touches_base ? 4 : 2) * (nx - 1) * (ny - 1) + 3 * perimeter);
    const auto triangle = [&](int a, int b, int c) {
	ON_MeshFace &face = mesh.m_F.AppendNew();
	face.vi[0] = a;
	face.vi[1] = det < 0.0 ? c : b;
	face.vi[2] = face.vi[3] = det < 0.0 ? b : c;
    };

    // At a zero sample the top and bottom must meet along a single
    // boundary, with two incident boundary edges. An isolated contact
    // or several disjoint fans at one vertex cannot bound a manifold.
    std::vector<int> boundary_degree(samples, -1);
    const auto top = [&](int a, int b, int c) {
	if (base[a] == a && base[b] == b && base[c] == c)
	    return;
	triangle(a, b, c);
	if (!touches_base)
	    return;
	// Mirror only the occupied triangles so holes stay open.
	triangle(bottom(c), bottom(b), bottom(a));
	const int corners[] = {a, b, c};
	for (int i : corners) {
	    if (base[i] != i)
		continue;
	    if (boundary_degree[i] < 0)
		boundary_degree[i] = 0;
	    for (int j : corners)
		if (i != j && base[j] == j)
		    ++boundary_degree[i];
	}
    };
    for (int y = 0; y < ny - 1; ++y) {
	for (int x = 0; x < nx - 1; ++x) {
	    const int a = y * nx + x, b = a + 1, c = a + nx, d = c + 1;
	    if (rt_dsp_cell_cut(dsp, x, y, nx - 1, ny - 1) == DSP_CUT_DIR_llUR) {
		top(a, b, d);
		top(a, d, c);
	    } else {
		top(a, b, c);
		top(b, d, c);
	    }
	}
    }

    // Traverse the rim counterclockwise. A strictly positive map only
    // needs a fan on the base, with one edge per wall panel.
    const int center = touches_base ? -1 : point(0.5 * (nx - 1), 0.5 * (ny - 1), 0);
    const auto wall = [&](int i, int j) {
	const int a = bottom(i), b = bottom(j);
	if (a != i)
	    triangle(j, i, a);
	if (b != j)
	    triangle(j, a, b);
	if ((a == i) != (b == j))
	    ++boundary_degree[a == i ? i : j];
	if (!touches_base)
	    triangle(center, b, a);
    };
    for (int x = 0; x < nx - 1; ++x) {
	wall(x, x + 1);
	wall(samples - 1 - x, samples - 2 - x);
    }
    for (int y = 0; y < ny - 1; ++y) {
	wall((y + 1) * nx - 1, (y + 2) * nx - 1);
	wall((y + 1) * nx, y * nx);
    }

    if (!mesh.m_F.Count())
	return false;
    mesh.UpdateSinglePrecisionVertices();
    if (touches_base) {
	for (int degree : boundary_degree)
	    if (degree >= 0 && degree != 2)
		return false;
	mesh.CullUnusedVertices();
	if (!mesh.IsManifold() || !mesh.IsClosed() || !mesh.IsOriented())
	    return false;
    }
    return true;
}


extern "C" void
rt_dsp_brep(ON_Brep **b, const struct rt_db_internal *ip, const struct bn_tol *)
{
    if (!b || !*b)
	return;
    const auto *dsp = rt_dsp_internal_from_ip(ip);
    ON_Mesh mesh;
    if (!dsp || dsp->dsp_xcnt > RT_DSP_BREP_MAX_SAMPLES / dsp->dsp_ycnt ||
	!_rt_dsp_boundary_mesh(mesh, dsp) || !rt_brep_from_triangles(**b, mesh) ||
	(*b)->m_F.Count() != mesh.m_F.Count() || !(*b)->IsSolid()) {
	bu_log("Cannot construct a closed DSP boundary within the sample budget.\n");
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
