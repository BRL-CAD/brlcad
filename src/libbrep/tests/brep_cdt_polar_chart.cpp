/*               B R E P _ C D T _ P O L A R _ C H A R T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by the
 * U.S. Army Research Laboratory.
 *
 * Distributed under the terms of the GNU Lesser General Public License
 * (LGPL), version 2.1.
 */

#include "common.h"

#include "bu/app.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <set>
#include <vector>

#include "bg/trimesh.h"
#include "brep/cdt.h"
#include "cdt/test_api.h"
#include "../cdt/cdt.h"

static bool
check_cap_maps(const cdt_face_chart &source, const ON_Surface &surface)
{
    ON_2dPoint cut;
    std::vector<cdt_face_chart> caps;
    if (!source.sphere_caps(cut, caps) || caps.size() != 2) {
	std::cerr << "complete sphere did not admit a cap partition" << std::endl;
	return false;
    }
    const int open_direction = 1 - source.closed_direction();
    const ON_Interval open_domain = surface.Domain(open_direction);
    const ON_2dPoint samples[] = {
	ON_2dPoint(0.0, 0.0), ON_2dPoint(1.0e-3, 0.0),
	ON_2dPoint(0.0, 1.0e-3), ON_2dPoint(0.25, 0.125)
    };
    ON_Sphere sphere;
    if (!surface.IsSphere(&sphere, ON_ZERO_TOLERANCE))
	return false;
    const ON_3dPoint center = sphere.Center();
    const double coordinate_scale = std::max(sphere.radius, std::max(std::fabs(center.x),
	std::max(std::fabs(center.y), std::fabs(center.z))));
    const double roundoff = 4096.0 * std::numeric_limits<double>::epsilon() *
	std::max(1.0, coordinate_scale / sphere.radius);
    for (size_t component = 0; component < caps.size(); ++component) {
	cdt_face_chart &cap = caps[component];
	ON_2dPoint pole(cut);
	pole[open_direction] = component ? open_domain.Max() : open_domain.Min();
	ON_2dPoint projected_pole;
	if (!cap.native_to_chart(pole, projected_pole) ||
	    projected_pole.DistanceTo(ON_2dPoint::Origin) > roundoff ||
	    cap.add_refinement_point(0, pole, projected_pole) < 0)
	    return false;
	ON_3dPoint model_samples[3];
	for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
	    ON_2dPoint native, round_trip;
	    if (!cap.chart_to_native(samples[i], native) ||
		!cap.native_to_chart(native, round_trip) ||
		round_trip.DistanceTo(samples[i]) > std::max(1.0e-10, roundoff)) {
		std::cerr << "sphere cap mapping failed near its pole" << std::endl;
		return false;
	    }
	    if (i < 3)
		model_samples[i] = surface.PointAt(native.x, native.y);
	}
	const ON_3dVector normal = ON_CrossProduct(model_samples[1] - model_samples[0],
	    model_samples[2] - model_samples[0]);
	if (!(normal * (model_samples[0] - center) > 0.0)) {
	    std::cerr << "sphere cap mapping changed orientation at its pole" << std::endl;
	    return false;
	}
    }
    return true;
}

static bool
check_cap_atlas(const ON_Brep_CDT_State &state)
{
    const auto face = state.fmeshes.find(0);
    if (face == state.fmeshes.end())
	return false;
    const cdt_mesh_t &mesh = face->second;
    if (mesh.m_face_charts.size() != 2)
	return false;
    std::set<const ON_3dPoint *> rings[2];
    for (size_t component = 0; component < mesh.m_face_charts.size(); ++component) {
	const cdt_face_chart &cap = mesh.m_face_charts[component];
	if (cap.type() != CDT_FACE_CHART_SPHERE_CAP)
	    return false;
	for (int point : cap.outer) {
	    const auto mapped = mesh.p2d3d.find(cap.native_point(point));
	    if (mapped == mesh.p2d3d.end() || mapped->second < 0 ||
		(size_t)mapped->second >= mesh.pnts.size())
		return false;
	    rings[component].insert(mesh.pnts[(size_t)mapped->second]);
	}
    }
    if (rings[0].size() < 3 || rings[0] != rings[1]) {
	std::cerr << "sphere cap boundary samples were not shared" << std::endl;
	return false;
    }
    const ON_Surface *surface = mesh.brep->m_F[mesh.f_id].SurfaceOf();
    ON_Sphere sphere;
    if (!surface || !surface->IsSphere(&sphere, ON_ZERO_TOLERANCE))
	return false;
    const cdt_face_chart &first_cap = mesh.m_face_charts.front();
    const auto ring_point = [&](size_t index) {
	const long native = first_cap.native_point(first_cap.outer[index]);
	return *mesh.pnts[(size_t)mesh.p2d3d.at(native)];
    };
    const size_t count = first_cap.outer.size();
    const ON_3dPoint first_point = ring_point(0);
    ON_3dVector axis = ON_CrossProduct(ring_point(count / 3) - first_point,
	ring_point(2 * count / 3) - first_point);
    if (!axis.Unitize())
	return false;
    const ON_3dPoint center = sphere.Center();
    const double height = (first_point - center) * axis;
    const double ring_radius = std::sqrt(std::max(0.0,
	sphere.radius * sphere.radius - height * height));
    const double rounding_units = 4096.0;
    const double roundoff = rounding_units * std::numeric_limits<double>::epsilon() *
	std::max(sphere.radius, std::max(std::fabs(center.x),
	    std::max(std::fabs(center.y), std::fabs(center.z))));
    for (size_t i = 0; i < first_cap.outer.size(); ++i) {
	const long a = first_cap.native_point(first_cap.outer[i]);
	const long b = first_cap.native_point(
	    first_cap.outer[(i + 1) % first_cap.outer.size()]);
	const double length = mesh.pnts[(size_t)mesh.p2d3d.at(a)]->DistanceTo(
	    *mesh.pnts[(size_t)mesh.p2d3d.at(b)]);
	const double sine = std::min(1.0, length / (2.0 * ring_radius));
	const double sagitta = ring_radius * sine * sine /
	    (1.0 + std::sqrt(1.0 - sine * sine));
	if (state.absmax > 0.0 && sagitta > state.absmax + roundoff) {
	    std::cerr << "sphere cap ring exceeded chord tolerance" << std::endl;
	    return false;
	}
	const double normal_half_angle = std::asin(std::min(1.0,
	    length / (2.0 * sphere.radius)));
	if (state.tol.norm > 0.0 && normal_half_angle > state.tol.norm +
	    roundoff / sphere.radius) {
	    std::cerr << "sphere cap ring exceeded normal tolerance" << std::endl;
	    return false;
	}
    }
    for (const chart_triangle_t &triangle : mesh.tris_2d) {
	if (triangle.chart_index >= mesh.m_face_charts.size())
	    return false;
	const cdt_face_chart &cap = mesh.m_face_charts[triangle.chart_index];
	for (int corner = 0; corner < 3; ++corner) {
	    if (cap.native_point(triangle.chart_vertices[corner]) != triangle.v[corner])
		return false;
	}
    }
    return true;
}

static bool
exercise_coincident_seams()
{
    const ON_Sphere sphere(ON_3dPoint(4.0, -3.0, 2.0), 2.5);
    std::unique_ptr<ON_Brep> source(ON_BrepSphere(sphere));
    if (!source || !source->IsValid() || source->m_S.Count() != 1)
	return false;
    ON_Surface *surface = source->m_S[0]->DuplicateSurface();
    if (!surface)
	return false;

    std::unique_ptr<ON_Brep> brep(new ON_Brep);
    ON_BrepFace &face = brep->NewFace(brep->AddSurface(surface));
    face.m_bRev = source->m_F[0].m_bRev;
    ON_BrepLoop &loop = brep->NewLoop(ON_BrepLoop::outer, face);
    int open_dir = -1;
    for (int side = 0; side < 4; ++side) {
	if (surface->IsSingular(side)) {
	    open_dir = (side == 0 || side == 2) ? 1 : 0;
	    break;
	}
    }
    if (open_dir < 0)
	return false;
    const int angular_dir = 1 - open_dir;
    const ON_Interval open_domain = surface->Domain(open_dir);
    const ON_Interval angular_domain = surface->Domain(angular_dir);
    const double seam = angular_domain.Mid();
    ON_2dPoint low_uv;
    ON_2dPoint high_uv;
    low_uv[angular_dir] = high_uv[angular_dir] = seam;
    low_uv[open_dir] = open_domain.Min();
    high_uv[open_dir] = open_domain.Max();
    const int low_vertex = brep->NewVertex(surface->PointAt(low_uv.x,
	low_uv.y), 1.0e-8).m_vertex_index;
    const int high_vertex = brep->NewVertex(surface->PointAt(high_uv.x,
	high_uv.y), 1.0e-8).m_vertex_index;
    ON_Curve *edge_curve = surface->IsoCurve(open_dir, seam);
    if (!edge_curve)
	return false;
    if (edge_curve->PointAtStart().DistanceTo(
	    brep->m_V[low_vertex].Point()) >
		edge_curve->PointAtEnd().DistanceTo(
		brep->m_V[low_vertex].Point()))
	edge_curve->Reverse();
    ON_BrepEdge &edge = brep->NewEdge(brep->m_V[low_vertex],
	brep->m_V[high_vertex], brep->AddEdgeCurve(edge_curve));
    edge.m_tolerance = 1.0e-8;
    const auto add_seam = [&](bool reversed) {
	const ON_2dPoint start = reversed ? high_uv : low_uv;
	const ON_2dPoint end = reversed ? low_uv : high_uv;
	ON_LineCurve *trim_curve = new ON_LineCurve(start, end);
	trim_curve->SetDomain(0.0, 1.0);
	ON_BrepTrim &trim = brep->NewTrim(edge, reversed, loop,
	    brep->AddTrimCurve(trim_curve));
	trim.m_type = ON_BrepTrim::seam;
	trim.m_iso = surface->IsIsoparametric(*trim_curve);
	trim.m_tolerance[0] = trim.m_tolerance[1] = 1.0e-8;
    };
    add_seam(false);
    add_seam(true);

    ON_TextLog validation_log(stderr);
    const bool valid_brep = brep->IsValid(&validation_log);
    const bool solid_brep = brep->IsSolid();
    const bool polar_face = cdt_face_uses_polar_chart(face);
    if (!valid_brep || !solid_brep || !polar_face) {
	std::cerr << "invalid coincident-seam sphere fixture: valid="
	    << valid_brep << " solid=" << solid_brep << " polar="
	    << polar_face << std::endl;
	return false;
    }

    /* Keep the paired-seam recovery independent of unrelated inner loops.
     * Imported spherical faces can put both seam p-curves on the same
     * periodic image while also carrying a hole elsewhere on the face. */
    std::vector<std::pair<double, double>> native_points;
    std::vector<const ON_3dPoint *> points_3d;
    std::vector<cdt_topo_vertex_id> topology_vertices;
    std::vector<ON_3dPoint> stored_points;
    stored_points.reserve(9);
    const auto add_chart_point = [&](const ON_2dPoint &uv,
	    const ON_3dPoint *point, cdt_topo_vertex_id topology) {
	const int index = (int)native_points.size();
	native_points.push_back(std::make_pair(uv.x, uv.y));
	points_3d.push_back(point);
	topology_vertices.push_back(topology);
	return index;
    };
    std::vector<int> outer;
    stored_points.push_back(brep->m_V[low_vertex].Point());
    outer.push_back(add_chart_point(low_uv, &stored_points.back(),
	low_vertex));
    std::vector<int> first_seam;
    for (int sample = 1; sample < 4; ++sample) {
	ON_2dPoint uv;
	uv[angular_dir] = seam;
	uv[open_dir] = open_domain.ParameterAt(0.25 * sample);
	stored_points.push_back(surface->PointAt(uv.x, uv.y));
	first_seam.push_back(add_chart_point(uv, &stored_points.back(),
	    CDT_TOPOLOGY_ID_NONE));
	outer.push_back(first_seam.back());
    }
    stored_points.push_back(brep->m_V[high_vertex].Point());
    outer.push_back(add_chart_point(high_uv, &stored_points.back(),
	high_vertex));
    for (auto sample = first_seam.rbegin(); sample != first_seam.rend();
	    ++sample) {
	const int native_source = *sample;
	const ON_2dPoint uv(native_points[(size_t)native_source].first,
	    native_points[(size_t)native_source].second);
	outer.push_back(add_chart_point(uv, points_3d[(size_t)native_source],
	    CDT_TOPOLOGY_ID_NONE));
    }
    outer.push_back(outer.front());

    std::vector<int> hole;
    for (int corner = 0; corner < 4; ++corner) {
	ON_2dPoint uv;
	const double angular_fraction = corner == 0 || corner == 3 ?
	    0.20 : 0.30;
	const double open_fraction = corner < 2 ? 0.45 : 0.55;
	uv[angular_dir] = angular_domain.ParameterAt(angular_fraction);
	uv[open_dir] = open_domain.ParameterAt(open_fraction);
	stored_points.push_back(surface->PointAt(uv.x, uv.y));
	hole.push_back(add_chart_point(uv, &stored_points.back(),
	    CDT_TOPOLOGY_ID_NONE));
    }
    hole.push_back(hole.front());
    cdt_face_chart holed_chart;
    const std::vector<std::vector<int>> holes = {hole};
    if (!holed_chart.build(face, native_points, outer, holes,
	    std::vector<int>(), std::vector<int>(), points_3d,
	    topology_vertices) || holed_chart.type() != CDT_FACE_CHART_POLAR ||
	    holed_chart.holes.size() != 1) {
	std::cerr << "polar seam recovery with a hole failed: "
	    << holed_chart.failure() << std::endl;
	return false;
    }
    const std::set<std::pair<double, double>> unique_chart_points(
	holed_chart.points.begin(), holed_chart.points.end());
    if (unique_chart_points.size() != holed_chart.points.size()) {
	std::cerr << "polar seam recovery with a hole retained duplicate "
	    "chart coordinates" << std::endl;
	return false;
    }
    ON_2dPoint unused_cut;
    std::vector<cdt_face_chart> unused_caps;
    if (holed_chart.sphere_caps(unused_cut, unused_caps)) {
	std::cerr << "trimmed sphere incorrectly selected a full cap atlas" << std::endl;
	return false;
    }
    cdt_face_chart full_chart;
    if (!full_chart.build(face, native_points, outer,
	    std::vector<std::vector<int>>(), std::vector<int>(), std::vector<int>(),
	    points_3d, topology_vertices) || !check_cap_maps(full_chart, *surface))
	return false;
    struct ON_Brep_CDT_State *state = ON_Brep_CDT_Create(brep.get(),
	"coincident polar seam fixture");
    struct bg_tess_tol tolerance = BG_TESS_TOL_INIT_ZERO;
    tolerance.rel = 0.01;
    ON_Brep_CDT_Tol_Set(state, &tolerance);
    if (ON_Brep_CDT_Tessellate(state, 0, NULL) != 0) {
	struct brep_cdt_diagnostic diagnostic;
	ON_Brep_CDT_Diagnostic(&diagnostic, state);
	std::cerr << "coincident-seam sphere tessellation failed at stage "
	    << diagnostic.stage << ": " << diagnostic.message << std::endl;
	ON_Brep_CDT_Destroy(state);
	return false;
    }
    if (!check_cap_atlas(*state)) {
	std::cerr << "sphere tessellation did not retain its regular cap atlas" << std::endl;
	ON_Brep_CDT_Destroy(state);
	return false;
    }
    int *mesh_faces = NULL;
    fastf_t *mesh_vertices = NULL;
    int mesh_face_count = 0;
    int mesh_vertex_count = 0;
    const int mesh_status = ON_Brep_CDT_Mesh(&mesh_faces,
	&mesh_face_count, &mesh_vertices, &mesh_vertex_count, NULL, NULL,
	NULL, NULL, state, 0, NULL);
    const bool solid = mesh_status >= 0 && mesh_face_count > 0 &&
	mesh_vertex_count > 0 && bg_trimesh_solid2(mesh_vertex_count,
	    mesh_face_count, mesh_vertices, mesh_faces, NULL) == 0;
    bu_free(mesh_faces, "coincident polar seam faces");
    bu_free(mesh_vertices, "coincident polar seam vertices");
    ON_Brep_CDT_Destroy(state);
    if (!solid)
	std::cerr << "coincident-seam sphere output was not solid"
	    << std::endl;
    return solid;
}

static bool
exercise_truncated_sphere(double lower_latitude)
{
    const ON_Sphere sphere(ON_3dPoint::Origin, 25.0);
    ON_RevSurface *surface = sphere.RevSurfaceForm(false);
    if (!surface)
	return false;
    const ON_Interval latitude(lower_latitude, 0.5 * ON_PI);
    if (!surface->Trim(1, latitude)) {
	delete surface;
	return false;
    }
    std::unique_ptr<ON_Brep> brep(ON_BrepRevSurface(surface, true, false, NULL));
    delete surface;
    if (!brep || !brep->IsValid() || !brep->IsSolid() ||
	    brep->m_F.Count() != 2 || !cdt_face_uses_polar_chart(brep->m_F[0])) {
	std::cerr << "invalid truncated sphere fixture" << std::endl;
	return false;
    }

    std::unique_ptr<ON_Brep_CDT_State, decltype(&ON_Brep_CDT_Destroy)> state(
	ON_Brep_CDT_Create(brep.get(), "truncated sphere"), ON_Brep_CDT_Destroy);
    struct bg_tess_tol tolerance = BG_TESS_TOL_INIT_ZERO;
    tolerance.rel = 0.01;
    ON_Brep_CDT_Tol_Set(state.get(), &tolerance);
    if (ON_Brep_CDT_Tessellate(state.get(), 0, NULL) != 0) {
	std::cerr << "truncated sphere did not certify" << std::endl;
	return false;
    }
    const cdt_mesh_t &mesh = state->fmeshes.at(0);
    if (mesh.m_face_charts.size() != 1 ||
	    mesh.m_face_charts.front().type() != CDT_FACE_CHART_POLAR ||
	    !mesh.m_face_charts.front().constraints.empty()) {
	std::cerr << "unexpected pole constraints on a truncated sphere at latitude "
	    << lower_latitude << std::endl;
	return false;
    }
    return true;
}

static bool
exercise_trimmed_sphere()
{
    const ON_Sphere sphere(ON_3dPoint::Origin, 20.0);
    std::unique_ptr<ON_Brep> brep(ON_BrepSphere(sphere));
    if (!brep)
	return false;
    /* An isoparametric patch replaces part of the sphere. Its shared
     * edges span the equator but stay between the two meridians. */
    const ON_Surface *surface = brep->m_F[0].SurfaceOf();
    const int angular = surface->IsClosed(0) ? 0 : 1;
    const int open = 1 - angular;
    constexpr int corner_count = 4;
    ON_2dPoint corners[corner_count];
    const ON_Interval longitude = surface->Domain(angular);
    const ON_Interval latitude = surface->Domain(open);
    corners[0][angular] = corners[3][angular] = longitude.ParameterAt(0.125);
    corners[1][angular] = corners[2][angular] = longitude.ParameterAt(0.375);
    corners[0][open] = corners[1][open] = latitude.ParameterAt(0.25);
    corners[2][open] = corners[3][open] = latitude.ParameterAt(0.75);
    if (angular)
	std::swap(corners[1], corners[3]);
    const int patch_face = brep->NewFace(brep->m_F[0].m_si).m_face_index;
    brep->m_F[patch_face].m_bRev = brep->m_F[0].m_bRev;
    const int outside = brep->NewLoop(ON_BrepLoop::outer,
	brep->m_F[patch_face]).m_loop_index;
    const int inside = brep->NewLoop(ON_BrepLoop::inner,
	brep->m_F[0]).m_loop_index;
    int vertices[corner_count], edges[corner_count];
    for (int i = 0; i < corner_count; ++i)
	vertices[i] = brep->NewVertex(surface->PointAt(corners[i].x,
	    corners[i].y), 0.0).m_vertex_index;
    for (int i = 0; i < corner_count; ++i) {
	const int next = (i + 1) % corner_count;
	const int varying = EQUAL(corners[i].x, corners[next].x) ? 1 : 0;
	std::unique_ptr<ON_Curve> curve(surface->IsoCurve(varying,
	    corners[i][1 - varying]));
	ON_Interval span(corners[i][varying], corners[next][varying]);
	if (span.IsDecreasing())
	    span.Swap();
	if (!curve || !curve->Trim(span))
	    return false;
	if (corners[i][varying] > corners[next][varying] && !curve->Reverse())
	    return false;
	edges[i] = brep->NewEdge(brep->m_V[vertices[i]],
	    brep->m_V[vertices[next]], brep->AddEdgeCurve(curve.release()),
	    NULL, 0.0).m_edge_index;
    }
    for (int i = 0; i < corner_count; ++i) {
	const int next = (i + 1) % corner_count;
	brep->NewTrim(brep->m_E[edges[i]], false, brep->m_L[outside],
	    brep->AddTrimCurve(new ON_LineCurve(corners[i], corners[next])));
	const int reverse = corner_count - 1 - i;
	const int last = (reverse + 1) % corner_count;
	brep->NewTrim(brep->m_E[edges[reverse]], true, brep->m_L[inside],
	    brep->AddTrimCurve(new ON_LineCurve(corners[last], corners[reverse])));
    }
    for (int loop : {outside, inside}) {
	brep->SetTrimIsoFlags(brep->m_L[loop]);
	brep->SetTrimTypeFlags(brep->m_L[loop]);
	brep->SetTrimBoundingBoxes(brep->m_L[loop]);
	for (int i = 0; i < brep->m_L[loop].TrimCount(); ++i) {
	    ON_BrepTrim *trim = brep->m_L[loop].Trim(i);
	    trim->m_tolerance[0] = trim->m_tolerance[1] = 0.0;
	}
    }
    ON_TextLog log(stderr);
    if (!brep->IsSolid() || !brep->IsValid(&log))
	return false;

    std::unique_ptr<ON_Brep_CDT_State, decltype(&ON_Brep_CDT_Destroy)> state(
	ON_Brep_CDT_Create(brep.get(), "sphere with a trim patch"), ON_Brep_CDT_Destroy);
    struct bg_tess_tol tolerance = BG_TESS_TOL_INIT_ZERO;
    tolerance.rel = 0.01;
    ON_Brep_CDT_Tol_Set(state.get(), &tolerance);
    if (ON_Brep_CDT_Tessellate(state.get(), 0, NULL) != 0 || !check_cap_atlas(*state)) {
	std::cerr << "sphere with a trim patch did not certify its meridian atlas" << std::endl;
	return false;
    }
    const auto &caps = state->fmeshes.at(0).m_face_charts;
    if (caps[0].holes.size() + caps[1].holes.size() != 1) {
	std::cerr << "meridian atlas did not preserve the sphere trim" << std::endl;
	return false;
    }
    return true;
}

enum class sphere_fixture {
    regular,
    reversed,
    nurbs_fallback
};

static bool
exercise_sphere(const ON_3dPoint &center, double radius,
	const ON_3dVector &axis = ON_3dVector::ZAxis,
	sphere_fixture fixture = sphere_fixture::regular)
{
    const bool reversed = fixture == sphere_fixture::reversed;
    const bool nurbs = fixture == sphere_fixture::nurbs_fallback;
    ON_Sphere sphere(center, radius);
    sphere.plane = ON_Plane(center, axis);
    if (!sphere.IsValid())
	return false;
    std::unique_ptr<ON_Brep> brep;
    if (nurbs) {
	ON_NurbsSurface *nurbs_surface = new ON_NurbsSurface;
	if (!sphere.GetNurbForm(*nurbs_surface)) {
	    delete nurbs_surface;
	    return false;
	}
	brep.reset(new ON_Brep);
	if (!brep->Create(nurbs_surface)) {
	    delete nurbs_surface;
	    return false;
	}
    } else {
	brep.reset(ON_BrepSphere(sphere));
    }
    if (brep && reversed)
	brep->Flip();
    if (!brep || !brep->IsValid() || !brep->IsSolid() ||
	    brep->m_F.Count() != 1) {
	std::cerr << "invalid sphere B-Rep" << std::endl;
	return false;
    }
    const ON_BrepFace &face = brep->m_F[0];
    if (!cdt_face_uses_polar_chart(face)) {
	std::cerr << "sphere face was not classified as polar" << std::endl;
	return false;
    }

    const ON_Surface *surface = face.SurfaceOf();
    const ON_BrepLoop *loop = face.OuterLoop();
    if (!surface || !loop)
	return false;
    int open_dir = -1;
    for (int side = 0; side < 4; ++side) {
	if (surface->IsSingular(side)) {
	    open_dir = (side == 0 || side == 2) ? 1 : 0;
	    break;
	}
    }
    if (open_dir < 0)
	return false;
    const int angular_dir = 1 - open_dir;
    const ON_Interval open_domain = surface->Domain(open_dir);
    const ON_Interval angular_domain = surface->Domain(angular_dir);

    std::vector<std::pair<double, double>> native_points;
    std::vector<int> outer;
    std::vector<int> steiner;
    std::vector<const ON_3dPoint *> points_3d;
    std::vector<cdt_topo_vertex_id> topology_vertices;
    std::vector<ON_3dPoint> topology_points((size_t)brep->m_V.Count());
    for (int vi = 0; vi < brep->m_V.Count(); ++vi)
	topology_points[(size_t)vi] = brep->m_V[vi].Point();
    const auto add_point = [&](const ON_2dPoint &uv,
	    cdt_topo_vertex_id topology, const ON_3dPoint *point_3d) {
	const int index = (int)native_points.size();
	native_points.push_back(std::make_pair(uv.x, uv.y));
	points_3d.push_back(point_3d);
	topology_vertices.push_back(topology);
	return index;
    };
    for (int ti = 0; ti < loop->TrimCount(); ++ti) {
	const ON_BrepTrim *trim = loop->Trim(ti);
	if (!trim || trim->m_vi[0] < 0)
	    return false;
	const ON_3dPoint uv3 = trim->PointAtStart();
	outer.push_back(add_point(ON_2dPoint(uv3.x, uv3.y),
	    trim->m_vi[0], &topology_points[(size_t)trim->m_vi[0]]));
	if (trim->m_type != ON_BrepTrim::singular) {
	    const ON_3dPoint midpoint = trim->PointAt(trim->Domain().Mid());
	    outer.push_back(add_point(ON_2dPoint(midpoint.x, midpoint.y),
		CDT_TOPOLOGY_ID_NONE, NULL));
	}
    }
    outer.push_back(outer[0]);

    for (int angular_sample = 1; angular_sample <= 3;
	    ++angular_sample) {
	for (int open_sample = 1; open_sample <= 3; ++open_sample) {
	    ON_2dPoint uv;
	    uv[angular_dir] = angular_domain.ParameterAt(
		0.2 * angular_sample);
	    uv[open_dir] = open_domain.ParameterAt(0.25 * open_sample);
	    steiner.push_back(add_point(uv, CDT_TOPOLOGY_ID_NONE, NULL));
	}
    }

    cdt_face_chart chart;
    if (!chart.build(face, native_points, outer,
	    std::vector<std::vector<int>>(), steiner, std::vector<int>(),
	    points_3d, topology_vertices) ||
	    chart.type() != CDT_FACE_CHART_POLAR ||
	    chart.pole_topology_vertex() < 0 ||
	    chart.second_pole_topology_vertex() < 0 ||
	    chart.constraints.empty()) {
	std::cerr << "polar chart build failed: " << chart.failure()
	    << std::endl;
	return false;
    }

    if (nurbs) {
	/* General sphere recognition has an unsafe span scan.  The cap
	 * selector must leave this representation on its existing chart path. */
	ON_2dPoint cut;
	std::vector<cdt_face_chart> caps;
	if (chart.sphere_caps(cut, caps)) {
	    std::cerr << "general NURBS surface selected analytic sphere caps" << std::endl;
	    return false;
	}
	return true;
    }

    /* A physical spherical lune needs no interior meridian samples: its two
     * distinct sides already form a nonzero-area disk in the polar chart. */
    std::vector<std::pair<double, double>> lune_native;
    std::vector<int> lune_outer;
    std::vector<const ON_3dPoint *> lune_points_3d;
    std::vector<cdt_topo_vertex_id> lune_topology;
    const auto add_lune_point = [&](double angular_fraction,
	    double open_fraction, cdt_topo_vertex_id topology) {
	ON_2dPoint uv;
	uv[angular_dir] = angular_domain.ParameterAt(angular_fraction);
	uv[open_dir] = open_domain.ParameterAt(open_fraction);
	const int index = (int)lune_native.size();
	lune_native.push_back(std::make_pair(uv.x, uv.y));
	lune_points_3d.push_back(NULL);
	lune_topology.push_back(topology);
	lune_outer.push_back(index);
    };
    add_lune_point(0.2, 0.0, chart.pole_topology_vertex());
    add_lune_point(0.2, 0.25, CDT_TOPOLOGY_ID_NONE);
    add_lune_point(0.2, 0.5, CDT_TOPOLOGY_ID_NONE);
    add_lune_point(0.2, 0.75, CDT_TOPOLOGY_ID_NONE);
    add_lune_point(0.4, 1.0, chart.second_pole_topology_vertex());
    add_lune_point(0.4, 0.75, CDT_TOPOLOGY_ID_NONE);
    add_lune_point(0.4, 0.5, CDT_TOPOLOGY_ID_NONE);
    add_lune_point(0.4, 0.25, CDT_TOPOLOGY_ID_NONE);
    lune_outer.push_back(lune_outer.front());
    cdt_face_chart lune_chart;
    if (!lune_chart.build(face, lune_native, lune_outer,
	    std::vector<std::vector<int>>(), std::vector<int>(),
	    std::vector<int>(), lune_points_3d, lune_topology) ||
	    lune_chart.type() != CDT_FACE_CHART_POLAR) {
	std::cerr << "zero-interior-sample sphere lune failed: "
	    << lune_chart.failure() << std::endl;
	return false;
    }

    ON_2dPoint unused_cut;
    std::vector<cdt_face_chart> unused_caps;
    if (lune_chart.sphere_caps(unused_cut, unused_caps) || !check_cap_maps(chart, *surface)) {
	std::cerr << "sphere cap partition eligibility failed" << std::endl;
	return false;
    }

    int pole_count = 0;
    for (const cdt_chart_vertex &vertex : chart.vertices)
	pole_count += vertex.singular ? 1 : 0;
    if (pole_count != 2) {
	std::cerr << "polar chart did not preserve both poles" << std::endl;
	return false;
    }

    int sample_triangle[3] = {-1, -1, -1};
    for (int corner = 0; corner < 3; ++corner) {
	for (const cdt_chart_vertex &vertex : chart.vertices) {
	    if (vertex.native_point == steiner[4 * corner]) {
		sample_triangle[corner] = (int)vertex.id;
		break;
	    }
	}
    }
    const int sample_orientation =
	chart.triangle_orientation(sample_triangle);
    const int reversed_triangle[3] = {
	sample_triangle[0], sample_triangle[2], sample_triangle[1]
    };
    ON_2dPoint interior_native;
    if (!sample_orientation ||
	    chart.triangle_orientation(reversed_triangle) !=
	    -sample_orientation ||
	    !chart.triangle_interior_sample(sample_triangle,
		interior_native)) {
	std::cerr << "polar chart triangle sampling failed" << std::endl;
	return false;
    }
    ON_2dPoint interior_chart;
    if (!chart.native_to_chart(interior_native, interior_chart))
	return false;
    const auto chart_coordinate = [&](int chart_point, ON_2dPoint &point) {
	if (chart_point < 0 || (size_t)chart_point >= chart.points.size())
	    return false;
	point = ON_2dPoint(chart.points[(size_t)chart_point].first,
	    chart.points[(size_t)chart_point].second);
	return true;
    };
    ON_2dPoint sample_chart[3];
    for (int corner = 0; corner < 3; ++corner) {
	if (!chart_coordinate(sample_triangle[corner],
		sample_chart[corner]))
	    return false;
    }
    for (int corner = 0; corner < 3; ++corner) {
	const int next = (corner + 1) % 3;
	const long double edge_x =
	    (long double)sample_chart[next].x - sample_chart[corner].x;
	const long double edge_y =
	    (long double)sample_chart[next].y - sample_chart[corner].y;
	const long double point_x =
	    (long double)interior_chart.x - sample_chart[corner].x;
	const long double point_y =
	    (long double)interior_chart.y - sample_chart[corner].y;
	const long double side = edge_x * point_y - edge_y * point_x;
	if ((side > 0.0L) - (side < 0.0L) != sample_orientation) {
	    std::cerr << "polar chart sample left its triangle" << std::endl;
	    return false;
	}
    }

    const std::pair<int, int> split_constraint = chart.constraints.front();
    const int split_edge[2] = {split_constraint.first, split_constraint.second};
    ON_2dPoint edge_native;
    ON_2dPoint edge_chart;
    ON_2dPoint edge_chart_endpoints[2];
    const size_t old_point_count = chart.points.size();
    const size_t old_constraint_count = chart.constraints.size();
    if (split_edge[0] < 0 || split_edge[1] < 0 ||
	    !chart_coordinate(split_edge[0], edge_chart_endpoints[0]) ||
	    !chart_coordinate(split_edge[1], edge_chart_endpoints[1]) ||
	    !chart.edge_midpoint_sample(split_edge, edge_native,
		edge_chart)) {
	std::cerr << "polar chart edge sampling failed" << std::endl;
	return false;
    }
    const ON_2dPoint expected_edge_chart(
	0.5 * (edge_chart_endpoints[0].x + edge_chart_endpoints[1].x),
	0.5 * (edge_chart_endpoints[0].y + edge_chart_endpoints[1].y));
    if (edge_chart.DistanceTo(expected_edge_chart) > 1.0e-12)
	return false;
    if (chart.add_refinement_point((long)native_points.size(), edge_native,
	    edge_chart, split_edge) != (int)old_point_count)
	return false;
    bool retained_constraint = false;
    int replacement_constraints = 0;
    for (const auto &constraint : chart.constraints) {
	retained_constraint = retained_constraint ||
	    ((constraint.first == split_constraint.first &&
	      constraint.second == split_constraint.second) ||
	     (constraint.first == split_constraint.second &&
	      constraint.second == split_constraint.first));
	replacement_constraints +=
	    constraint.first == (int)old_point_count ||
	    constraint.second == (int)old_point_count;
    }
    if (chart.points.size() != old_point_count + 1 ||
	    chart.vertices.size() != old_point_count + 1 ||
	    chart.constraints.size() != old_constraint_count + 1 ||
	    retained_constraint || replacement_constraints != 2) {
	std::cerr << "polar chart constraint split failed" << std::endl;
	return false;
    }

    for (size_t i = 0; i < native_points.size(); ++i) {
	const ON_2dPoint native_uv(native_points[i].first,
	    native_points[i].second);
	ON_2dPoint chart_uv;
	ON_2dPoint round_trip;
	if (!chart.native_to_chart(native_uv, chart_uv) ||
		!chart.chart_to_native(chart_uv, round_trip)) {
	    std::cerr << "polar chart mapping failed" << std::endl;
	    return false;
	}
	const ON_3dPoint expected = surface->PointAt(native_uv.x,
	    native_uv.y);
	const ON_3dPoint actual = surface->PointAt(round_trip.x,
	    round_trip.y);
	if (actual.DistanceTo(expected) > 1.0e-10 * radius) {
	    std::cerr << "polar chart round trip exceeded tolerance"
		<< std::endl;
	    return false;
	}
    }

    struct ON_Brep_CDT_State *state = ON_Brep_CDT_Create(brep.get(),
	"polar chart fixture");
    struct bg_tess_tol tolerance = BG_TESS_TOL_INIT_ZERO;
    // A tighter reversed case exercises distance and normal ring tolerances.
    tolerance.rel = reversed ? 0.001 : 0.05;
    tolerance.norm = reversed ? 0.04 : 0.0;
    ON_Brep_CDT_Tol_Set(state, &tolerance);
    if (ON_Brep_CDT_Tessellate(state, 0, NULL) != 0) {
	struct brep_cdt_diagnostic diagnostic;
	ON_Brep_CDT_Diagnostic(&diagnostic, state);
	std::cerr << "sphere tessellation failed at stage "
	    << diagnostic.stage << ": " << diagnostic.message << std::endl;
	ON_Brep_CDT_Destroy(state);
	return false;
    }
    if (!check_cap_atlas(*state)) {
	std::cerr << "sphere tessellation did not retain its regular cap atlas" << std::endl;
	ON_Brep_CDT_Destroy(state);
	return false;
    }
    int *mesh_faces = NULL;
    fastf_t *mesh_vertices = NULL;
    int mesh_face_count = 0;
    int mesh_vertex_count = 0;
    const int mesh_status = ON_Brep_CDT_Mesh(&mesh_faces,
	&mesh_face_count, &mesh_vertices, &mesh_vertex_count, NULL, NULL,
	NULL, NULL, state, 0, NULL);
    const bool solid = mesh_status >= 0 && mesh_face_count > 0 &&
	mesh_vertex_count > 0 && bg_trimesh_solid2(mesh_vertex_count,
	    mesh_face_count, mesh_vertices, mesh_faces, NULL) == 0;
    bu_free(mesh_faces, "polar chart fixture faces");
    bu_free(mesh_vertices, "polar chart fixture vertices");
    ON_Brep_CDT_Destroy(state);
    if (!solid) {
	std::cerr << "polar chart output was not solid" << std::endl;
	return false;
    }
    return true;
}

int
main(int, const char **argv)
{
    bu_setprogname(argv[0]);

    if (!exercise_coincident_seams())
	return 1;
    if (cdt_test_periodic_path_orientation())
	return 2;
    if (cdt_test_pole_wedge_seam_orientation())
	return 3;
    const ON_3dPoint centers[6] = {
	ON_3dPoint::Origin,
	ON_3dPoint(10.0, -20.0, 30.0),
	ON_3dPoint(-1.0e6, 2.0e6, -3.0e6),
	ON_3dPoint(1.0e-6, -2.0e-6, 3.0e-6),
	ON_3dPoint(-7.0, 8.0, -9.0),
	ON_3dPoint(9.0e4, -8.0e4, 7.0e4)
    };
    const double radii[6] = {
	1.0e-6, 1.0e-3, 1.0, 1.0e3, 1.0e6, 64.0
    };
    for (int i = 0; i < 6; ++i) {
	if (!exercise_sphere(centers[i], radii[i]))
	    return i + 4;
    }
    ON_3dVector tilted_axis(1.0, 2.0, 3.0);
    if (!tilted_axis.Unitize() ||
	!exercise_sphere(ON_3dPoint(4.0, -3.0, 2.0), 2.5, tilted_axis) ||
	!exercise_sphere(ON_3dPoint(4.0, -3.0, 2.0), 2.5, tilted_axis,
	    sphere_fixture::reversed) ||
	!exercise_sphere(ON_3dPoint(4.0, -3.0, 2.0), 2.5, tilted_axis,
	    sphere_fixture::nurbs_fallback))
	return 10;
    // A short cap used to force chords from the pole to every rim sample
    // even though its interior had already been sampled for curvature.
    const double south_clearance = ON_PI / 50.0;
    const double north_cap_latitude = ON_PI / 6.0;
    if (!exercise_truncated_sphere(-0.5 * ON_PI + south_clearance) ||
	    !exercise_truncated_sphere(north_cap_latitude))
	return 11;
    if (!exercise_trimmed_sphere())
	return 12;
    return 0;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
