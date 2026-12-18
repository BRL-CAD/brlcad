/*          S H A P E _ R E C O G N I T I O N _ P L A N A R . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this file; see the file named COPYING for more information.
 */

#include "common.h"

#include "bu/app.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "shape_recognition/shape_recognition.h"


static int
expect_closed(const char *description, const int *faces, size_t face_count,
    bool expected, const ON_Brep *brep = NULL)
{
    const bool actual = brep_csg_closed_triangle_mesh(faces, face_count,
	brep);
    if (actual == expected)
	return 0;
    bu_log("%s: expected %s mesh, reported %s\n", description,
	expected ? "closed" : "open", actual ? "closed" : "open");
    return 1;
}


static ON_BrepTrim &
add_boundary_trim(ON_Brep &brep, ON_BrepLoop &loop, int start_vertex,
    int end_vertex, const ON_2dPoint &start, const ON_2dPoint &end)
{
    const int edge_curve = brep.AddEdgeCurve(new ON_LineCurve(
	brep.m_V[start_vertex].Point(), brep.m_V[end_vertex].Point()));
    ON_BrepEdge &edge = brep.NewEdge(brep.m_V[start_vertex],
	brep.m_V[end_vertex], edge_curve);
    const int trim_curve = brep.AddTrimCurve(new ON_LineCurve(start, end));
    ON_BrepTrim &trim = brep.NewTrim(edge, false, loop, trim_curve);
    trim.m_type = ON_BrepTrim::boundary;
    return trim;
}


static int
expect_singular_trim_triangulation()
{
    ON_Brep brep;
    ON_PlaneSurface *surface = new ON_PlaneSurface(ON_Plane::World_xy);
    surface->SetDomain(0, 0.0, 1.0);
    surface->SetDomain(1, 0.0, 1.0);
    ON_BrepFace &face = brep.NewFace(brep.AddSurface(surface));
    ON_BrepLoop &loop = brep.NewLoop(ON_BrepLoop::outer, face);

    const int first = brep.NewVertex(ON_3dPoint(0.0, 0.0, 0.0)).m_vertex_index;
    const int second = brep.NewVertex(ON_3dPoint(1.0, 0.0, 0.0)).m_vertex_index;
    const int third = brep.NewVertex(ON_3dPoint(0.0, 1.0, 0.0)).m_vertex_index;
    add_boundary_trim(brep, loop, first, second, ON_2dPoint(0.0, 0.0),
	ON_2dPoint(1.0, 0.0));
    const int singular_curve = brep.AddTrimCurve(new ON_LineCurve(
	ON_2dPoint(1.0, 0.0), ON_2dPoint(1.0, 0.0)));
    brep.NewSingularTrim(brep.m_V[second], loop, ON_Surface::not_iso,
	singular_curve);
    add_boundary_trim(brep, loop, second, third, ON_2dPoint(1.0, 0.0),
	ON_2dPoint(0.0, 1.0));
    add_boundary_trim(brep, loop, third, first, ON_2dPoint(0.0, 1.0),
	ON_2dPoint(0.0, 0.0));

    struct subbrep_island_data island = {};
    island.brep = &brep;
    int loop_index = loop.m_loop_index;
    int reverse_status = 0;
    int *triangles = NULL;
    const int triangle_count = subbrep_polygon_tri(NULL, &island,
	&loop_index, 1, &reverse_status, &triangles);
    std::set<int> vertices;
    if (triangle_count == 1 && triangles)
	vertices.insert(triangles, triangles + 3);
    if (triangles)
	bu_free(triangles, "singular trim test triangles");
    if (triangle_count == 1 && vertices.size() == 3 &&
	vertices.count(first) && vertices.count(second) && vertices.count(third))
	return 0;

    bu_log("singular trim: expected one triangle using all boundary vertices\n");
    return 1;
}


static ON_Brep
fan_brep(double split_position)
{
    ON_Brep brep;
    brep.NewVertex(ON_3dPoint(0.0, 0.0, 0.0));
    brep.NewVertex(ON_3dPoint(2.0, 0.0, 0.0));
    brep.NewVertex(ON_3dPoint(split_position, 0.0, 0.0));
    brep.NewVertex(ON_3dPoint(0.0, 1.0, 0.0));
    brep.NewVertex(ON_3dPoint(0.0, 0.0, 1.0));
    return brep;
}


static int
expect_degenerate_fan_normalization()
{
    ON_Brep brep = fan_brep(1.0);
    std::vector<int> faces = {
	0, 3, 1,
	0, 2, 4,
	2, 1, 4,
	1, 3, 4,
	3, 0, 4,
	0, 1, 2
    };
    const size_t face_count = faces.size() / 3;

    if (!brep_csg_normalize_triangle_mesh(&faces, &brep)) {
	bu_log("degenerate fan: exact normalization failed\n");
	return 1;
    }
    if (faces.size() / 3 != face_count ||
	    !brep_csg_closed_triangle_mesh(faces.data(), face_count, &brep)) {
	bu_log("degenerate fan: normalized mesh is not a closed shell\n");
	return 1;
    }

    double signed_volume = 0.0;
    for (size_t face_index = 0; face_index < face_count; ++face_index) {
	const ON_3dPoint first = brep.m_V[faces[3 * face_index]].Point();
	const ON_3dPoint second =
	    brep.m_V[faces[3 * face_index + 1]].Point();
	const ON_3dPoint third =
	    brep.m_V[faces[3 * face_index + 2]].Point();
	const ON_3dVector first_vector(first.x, first.y, first.z);
	const ON_3dVector second_vector(second.x, second.y, second.z);
	const ON_3dVector third_vector(third.x, third.y, third.z);
	signed_volume += ON_DotProduct(first_vector,
	    ON_CrossProduct(second_vector, third_vector));
    }
    if (!(signed_volume > 0.0)) {
	bu_log("degenerate fan: normalization produced inward winding\n");
	return 1;
    }
    return 0;
}


static int
expect_unsafe_fan_rejected()
{
    ON_Brep brep = fan_brep(3.0);
    std::vector<int> faces = {
	0, 3, 1,
	0, 2, 4,
	2, 1, 4,
	1, 3, 4,
	3, 0, 4,
	0, 1, 2
    };
    const std::vector<int> original(faces);

    if (brep_csg_normalize_triangle_mesh(&faces, &brep) ||
	    faces != original)
	return 1;
    return 0;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    const int tetrahedron[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3,
	2, 0, 3
    };
    const int open_tetrahedron[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3
    };
    const int degenerate[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3,
	2, 2, 3
    };
    const int nonmanifold[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3,
	2, 0, 3,
	0, 2, 1
    };
    const int disconnected[] = {
	0, 2, 1,
	0, 1, 3,
	1, 2, 3,
	2, 0, 3,
	4, 6, 5,
	4, 5, 7,
	5, 6, 7,
	6, 4, 7
    };
    ON_Brep flat_tetrahedron;
    flat_tetrahedron.NewVertex(ON_3dPoint(0.0, 0.0, 0.0));
    flat_tetrahedron.NewVertex(ON_3dPoint(1.0, 0.0, 0.0));
    flat_tetrahedron.NewVertex(ON_3dPoint(2.0, 0.0, 0.0));
    flat_tetrahedron.NewVertex(ON_3dPoint(0.0, 1.0, 0.0));

    int failures = 0;
    failures += expect_closed("tetrahedron", tetrahedron, 4, true);
    failures += expect_closed("open tetrahedron", open_tetrahedron, 3,
	false);
    failures += expect_closed("degenerate triangle", degenerate, 4, false);
    failures += expect_closed("non-manifold edge", nonmanifold, 5, false);
    failures += expect_closed("disconnected closed shells", disconnected, 8,
	true);
    failures += expect_closed("closed mesh with a zero-area face",
	tetrahedron, 4, false, &flat_tetrahedron);
    failures += expect_closed("empty mesh", NULL, 0, false);
    failures += expect_singular_trim_triangulation();
    failures += expect_degenerate_fan_normalization();
    failures += expect_unsafe_fan_rejected();
    return failures ? 1 : 0;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
