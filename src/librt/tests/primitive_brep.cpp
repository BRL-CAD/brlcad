/*               P R I M I T I V E _ B R E P . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file primitive_brep.cpp
 *
 * Verify solid primitive-to-BRep conversions produce closed oriented
 * manifolds with genuinely shared topology.
 */

#include "common.h"

#include <vector>

#include "bu/app.h"
#include "bu/log.h"
#include "bg/trimesh.h"
#include "raytrace.h"
#include "rt/db4.h"
#include "rt/geom.h"
#include "rt/nmg_conv.h"
#include "rt/primitives/bot.h"
#include "nmg.h"
#include "rt/primitives/pipe.h"
#include "brep.h"
#include "wdb.h"


static int
check_brep(const char *name, struct rt_db_internal *intern, int expected_faces,
	const ON_3dPoint *convex_interior = nullptr)
{
    struct bn_tol tol = BN_TOL_INIT_TOL;
    ON_Brep *brep = ON_Brep::New();
    intern->idb_meth->ft_brep(&brep, intern, &tol);

    ON_wString messages;
    ON_TextLog log(messages);
    bool oriented = false;
    bool boundary = true;
    const bool valid = brep && brep->IsValid(&log);
    const bool solid = brep && brep->IsSolid();
    const bool manifold = brep && brep->IsManifold(&oriented, &boundary);
    bool paired_edges = brep && brep->m_E.Count() > 0;
    if (brep) {
	for (int i = 0; i < brep->m_E.Count(); ++i)
	    paired_edges = paired_edges && brep->m_E[i].m_ti.Count() == 2;
    }

    int result = 0;
    if (!valid || !solid || !manifold || !oriented || boundary ||
	!paired_edges || brep->m_F.Count() != expected_faces) {
	ON_String text(messages);
	bu_log("ERROR: %s BRep is not a closed oriented manifold "
	    "(valid=%d solid=%d manifold=%d oriented=%d boundary=%d "
	    "faces=%d edges=%d paired_edges=%d):\n%s",
	    name, valid, solid, manifold, oriented, boundary,
	    brep ? brep->m_F.Count() : 0, brep ? brep->m_E.Count() : 0,
	    paired_edges, text.Array());
	result = 1;
    }

    // A closed, consistently oriented shell can still be inside out.
    if (!result && convex_interior) {
	for (int i = 0; i < brep->m_F.Count(); ++i) {
	    const ON_BrepFace &face = brep->m_F[i];
	    ON_3dPoint point;
	    ON_3dVector normal;
	    if (!face.EvNormal(face.Domain(0).Mid(), face.Domain(1).Mid(), point, normal) ||
		(point - *convex_interior) * (face.m_bRev ? -normal : normal) <= 0.0) {
		bu_log("ERROR: %s face %d has no outward normal\n", name, i);
		result = 1;
	    }
	}
    }

    delete brep;
    return result;
}


static int
check_tessellation(const char *name, struct rt_db_internal *intern)
{
    struct bg_tess_tol tess_tol = BG_TESS_TOL_INIT_TOL;
    struct bn_tol tolerance = BN_TOL_INIT_TOL;
    struct model *model = nmg_mm();
    struct nmgregion *region = NULL;
    const int tess_result = intern->idb_meth->ft_tessellate(&region, model,
	intern, &tess_tol, &tolerance);
    const int closed_result = region ?
	nmg_ck_closed_region(region, &tolerance) : -1;
    const int result = tess_result || !region || closed_result;

    if (result)
	bu_log("ERROR: %s tessellation failed or is open "
	    "(tess=%d region=%d closed=%d)\n", name, tess_result,
	    region != NULL, closed_result);
    nmg_km(model);
    return result;
}


static int
check_tessellation_rejected(const char *name, struct rt_db_internal *intern)
{
    struct bg_tess_tol tess_tol = BG_TESS_TOL_INIT_TOL;
    struct bn_tol tolerance = BN_TOL_INIT_TOL;
    struct model *model = nmg_mm();
    struct nmgregion *region = NULL;
    const int tess_result = intern->idb_meth->ft_tessellate(&region, model,
	intern, &tess_tol, &tolerance);
    const int result = tess_result >= 0 || region != NULL;
    if (result)
	bu_log("ERROR: %s invalid tessellation was accepted "
	    "(tess=%d region=%d)\n", name, tess_result, region != NULL);
    nmg_km(model);
    return result;
}


static int
check_tessellation_volume(const char *name, struct rt_db_internal *intern,
    fastf_t expected_volume, fastf_t relative_tolerance)
{
    struct bg_tess_tol tess_tol = BG_TESS_TOL_INIT_TOL;
    struct bn_tol tolerance = BN_TOL_INIT_TOL;
    struct model *model = nmg_mm();
    struct nmgregion *region = NULL;
    int result = intern->idb_meth->ft_tessellate(&region, model, intern,
	&tess_tol, &tolerance) || !region;
    struct rt_bot_internal *bot = result ? NULL :
	nmg_mdl_to_bot(model, &rt_vlfree, &tolerance);
    const fastf_t volume = bot ? bg_trimesh_volume(bot->faces,
	bot->num_faces, (const point_t *)bot->vertices,
	bot->num_vertices) : 0.0;
    if (!bot || fabs(volume - expected_volume) >
	    relative_tolerance * expected_volume) {
	bu_log("ERROR: %s tessellation volume is %g, expected %g\n",
	    name, volume, expected_volume);
	result = 1;
    }
    if (bot) {
	rt_bot_internal_free(bot);
	bu_free(bot, "tessellation volume BoT");
    }
    nmg_km(model);
    return result;
}


static int
check_ehy(const char *name, const point_t vertex, const vect_t height,
	const vect_t major_axis, double major_radius, double minor_radius,
	double asymptote_distance)
{
    struct rt_ehy_internal ehy;
    ehy.ehy_magic = RT_EHY_INTERNAL_MAGIC;
    VMOVE(ehy.ehy_V, vertex);
    VMOVE(ehy.ehy_H, height);
    VMOVE(ehy.ehy_Au, major_axis);
    ehy.ehy_r1 = major_radius;
    ehy.ehy_r2 = minor_radius;
    ehy.ehy_c = asymptote_distance;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_EHY;
    intern.idb_ptr = &ehy;
    intern.idb_meth = &OBJ[ID_EHY];

    return check_brep(name, &intern, 2);
}


static int
check_epa(const char *name, const point_t vertex, const vect_t height,
	const vect_t major_axis, double major_radius, double minor_radius)
{
    struct rt_epa_internal epa;
    epa.epa_magic = RT_EPA_INTERNAL_MAGIC;
    VMOVE(epa.epa_V, vertex);
    VMOVE(epa.epa_H, height);
    VMOVE(epa.epa_Au, major_axis);
    epa.epa_r1 = major_radius;
    epa.epa_r2 = minor_radius;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_EPA;
    intern.idb_ptr = &epa;
    intern.idb_meth = &OBJ[ID_EPA];
    return check_brep(name, &intern, 2);
}


static int
check_hyp(const char *name, const point_t vertex, const vect_t height,
	const vect_t major_axis, double minor_radius, double neck_ratio)
{
    struct rt_hyp_internal hyp;
    hyp.hyp_magic = RT_HYP_INTERNAL_MAGIC;
    VMOVE(hyp.hyp_Vi, vertex);
    VMOVE(hyp.hyp_Hi, height);
    VMOVE(hyp.hyp_A, major_axis);
    hyp.hyp_b = minor_radius;
    hyp.hyp_bnr = neck_ratio;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_HYP;
    intern.idb_ptr = &hyp;
    intern.idb_meth = &OBJ[ID_HYP];
    return check_brep(name, &intern, 3);
}


static int
check_part(const char *name, const point_t vertex, const vect_t height,
	double vertex_radius, double height_radius)
{
    struct rt_part_internal part;
    part.part_magic = RT_PART_INTERNAL_MAGIC;
    VMOVE(part.part_V, vertex);
    VMOVE(part.part_H, height);
    part.part_vrad = vertex_radius;
    part.part_hrad = height_radius;
    part.part_type = RT_PARTICLE_TYPE_CONE;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_PARTICLE;
    intern.idb_ptr = &part;
    intern.idb_meth = &OBJ[ID_PARTICLE];
    const ON_3dPoint interior(vertex);
    return check_brep(name, &intern, 3, &interior);
}


static void
init_test_sketch(struct rt_sketch_internal *sketch, point2d_t *vertices,
	struct line_seg *segments, void **segment_pointers, int *reverse)
{
    *sketch = {};
    sketch->magic = RT_SKETCH_INTERNAL_MAGIC;
    VSET(sketch->V, 0.0, 0.0, 0.0);
    VSET(sketch->u_vec, 2.0, 0.0, 0.0);
    VSET(sketch->v_vec, 0.0, 0.0, 3.0);
    sketch->vert_count = 9;
    sketch->verts = vertices;

    const double coordinates[9][2] = {
	{0.0, 0.0}, {10.0, 0.0}, {10.0, 8.0}, {0.0, 8.0},
	{3.0, 2.0}, {7.0, 2.0}, {7.0, 5.0}, {3.0, 5.0},
	{0.0, 0.0}
    };
    for (size_t i = 0; i < 9; ++i) {
	vertices[i][0] = coordinates[i][0];
	vertices[i][1] = coordinates[i][1];
    }

    /* Deliberately unordered, with one reversed inner-loop segment and one
     * zero-length segment, to exercise loop recovery and degenerate input. */
    const int endpoints[9][2] = {
	{1, 2}, {0, 1}, {3, 0}, {2, 3},
	{4, 5}, {6, 5}, {6, 7}, {7, 4}, {0, 8}
    };
    for (size_t i = 0; i < 9; ++i) {
	segments[i].magic = CURVE_LSEG_MAGIC;
	segments[i].start = endpoints[i][0];
	segments[i].end = endpoints[i][1];
	segment_pointers[i] = &segments[i];
	reverse[i] = 0;
    }
    sketch->curve.count = 9;
    sketch->curve.reverse = reverse;
    sketch->curve.segment = segment_pointers;
}


static int
check_extrude_sketch(const char *name, struct rt_sketch_internal *sketch,
	int expected_faces)
{
    struct rt_extrude_internal extrude = {};
    extrude.magic = RT_EXTRUDE_INTERNAL_MAGIC;
    VSET(extrude.V, 2.0, -3.0, 5.0);
    VSET(extrude.h, 2.0, 1.0, 12.0);
    VSET(extrude.u_vec, 2.0, 0.0, 0.0);
    VSET(extrude.v_vec, 0.0, 3.0, 0.0);
    extrude.skt = sketch;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_EXTRUDE;
    intern.idb_ptr = &extrude;
    intern.idb_meth = &OBJ[ID_EXTRUDE];
    return check_brep(name, &intern, expected_faces);
}


static int
check_extrude(void)
{
    point2d_t vertices[9];
    struct line_seg segments[9];
    void *segment_pointers[9];
    int reverse[9];
    struct rt_sketch_internal sketch;
    init_test_sketch(&sketch, vertices, segments, segment_pointers, reverse);

    return check_extrude_sketch("extrude with inner loop", &sketch, 10);
}


static int
check_arc_extrude(void)
{
    point2d_t vertices[2] = {{-5.0, 0.0}, {5.0, 0.0}};
    struct carc_seg arcs[2] = {};
    void *segment_pointers[2] = {&arcs[0], &arcs[1]};
    int reverse[2] = {1, 0};
    for (size_t i = 0; i < 2; ++i) {
	arcs[i].magic = CURVE_CARC_MAGIC;
	arcs[i].start = 0;
	arcs[i].end = 1;
	arcs[i].radius = 5.0;
	arcs[i].center_is_left = 1;
    }
    arcs[0].orientation = 0;
    arcs[1].orientation = 1;

    struct rt_sketch_internal sketch = {};
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 2;
    sketch.verts = vertices;
    sketch.curve.count = 2;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segment_pointers;
    return check_extrude_sketch("arc-segment EXTRUDE", &sketch, 4);
}


static int
check_full_circle_extrude(void)
{
    point2d_t vertices[2] = {{5.0, 0.0}, {0.0, 0.0}};
    struct carc_seg circle = {};
    circle.magic = CURVE_CARC_MAGIC;
    circle.start = 0;
    circle.end = 1;
    circle.radius = -1.0;
    void *segment_pointer = &circle;
    int reverse = 0;

    struct rt_sketch_internal sketch = {};
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 2;
    sketch.verts = vertices;
    sketch.curve.count = 1;
    sketch.curve.reverse = &reverse;
    sketch.curve.segment = &segment_pointer;
    return check_extrude_sketch("full-circle EXTRUDE", &sketch, 3);
}


static int
check_rational_nurb_extrude(void)
{
    const double root_half = 0.7071067811865475244;
    point2d_t vertices[4] = {
	{10.0, 0.0}, {10.0 * root_half, 10.0 * root_half},
	{0.0, 10.0}, {0.0, 0.0}
    };
    int control_points[3] = {0, 1, 2};
    fastf_t knots[6] = {0.0, 0.0, 0.0, 1.0, 1.0, 1.0};
    fastf_t weights[3] = {1.0, root_half, 1.0};
    struct nurb_seg nurb = {};
    nurb.magic = CURVE_NURB_MAGIC;
    nurb.order = 3;
    nurb.pt_type = RT_NURB_MAKE_PT_TYPE(3, 2, 1);
    nurb.k.k_size = 6;
    nurb.k.knots = knots;
    nurb.c_size = 3;
    nurb.ctl_points = control_points;
    nurb.weights = weights;
    struct line_seg lines[2] = {};
    lines[0].magic = CURVE_LSEG_MAGIC;
    lines[0].start = 2;
    lines[0].end = 3;
    lines[1].magic = CURVE_LSEG_MAGIC;
    lines[1].start = 3;
    lines[1].end = 0;
    void *segment_pointers[3] = {&nurb, &lines[0], &lines[1]};
    int reverse[3] = {0, 0, 0};

    struct rt_sketch_internal sketch = {};
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 4;
    sketch.verts = vertices;
    sketch.curve.count = 3;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segment_pointers;
    return check_extrude_sketch("rational NURB EXTRUDE", &sketch, 5);
}


static int
check_revolve_sketch(const char *name, struct rt_sketch_internal *sketch,
    double angle, int expected_faces, fastf_t expected_volume = 0.0)
{
    struct rt_revolve_internal revolve = {};
    revolve.magic = RT_REVOLVE_INTERNAL_MAGIC;
    VSET(revolve.v3d, 3.0, -2.0, 1.0);
    VSET(revolve.axis3d, 1.0, 0.0, 0.0);
    VSET(revolve.r, 0.0, 0.0, 20.0);
    revolve.ang = angle;
    BU_VLS_INIT(&revolve.sketch_name);
    revolve.skt = sketch;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_REVOLVE;
    intern.idb_ptr = &revolve;
    intern.idb_meth = &OBJ[ID_REVOLVE];
    int result = expected_faces >= 0 ?
	check_brep(name, &intern, expected_faces) : 0;
    result |= check_tessellation(name, &intern);
    if (expected_volume > 0.0)
	result |= check_tessellation_volume(name, &intern, expected_volume,
	    0.02);
    bu_vls_free(&revolve.sketch_name);
    return result;
}


static int
check_revolve(const char *name, double angle, int expected_faces)
{
    point2d_t vertices[9];
    struct line_seg segments[9];
    void *segment_pointers[9];
    int reverse[9];
    struct rt_sketch_internal sketch;
    init_test_sketch(&sketch, vertices, segments, segment_pointers, reverse);

    const fastf_t expected_volume = EQUAL(fabs(angle), 2.0 * ON_PI) ?
	680.0 * ON_PI : 0.0;
    return check_revolve_sketch(name, &sketch, angle, expected_faces,
	expected_volume);
}


static int
check_open_profile_revolve(void)
{
    point2d_t vertices[3] = {
	{10.0, 0.0}, {12.0, 4.0}, {10.0, 8.0}
    };
    struct line_seg lines[2] = {
	{CURVE_LSEG_MAGIC, 1, 2},
	{CURVE_LSEG_MAGIC, 1, 0}
    };
    void *segments[2] = {&lines[0], &lines[1]};
    int reverse[2] = {0, 0};
    struct rt_sketch_internal sketch = {};
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 3;
    sketch.verts = vertices;
    sketch.curve.count = 2;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    int result = check_revolve_sketch("open-profile REVOLVE", &sketch,
	1.75, 3);
    result |= check_revolve_sketch("full open-profile REVOLVE", &sketch,
	2.0 * ON_PI, 1);
    return result;
}


static int
check_bezier_revolve(void)
{
    point2d_t vertices[6] = {
	{8.0, 0.0}, {11.0, 2.0}, {11.0, 6.0},
	{8.0, 8.0}, {2.0, 8.0}, {2.0, 0.0}
    };
    int controls[4] = {0, 1, 2, 3};
    struct bezier_seg bezier = {};
    bezier.magic = CURVE_BEZIER_MAGIC;
    bezier.degree = 3;
    bezier.ctl_points = controls;
    struct line_seg lines[3] = {};
    const int endpoints[3][2] = {{3, 4}, {4, 5}, {5, 0}};
    void *segments[4] = {&bezier, &lines[0], &lines[1], &lines[2]};
    int reverse[4] = {0, 0, 0, 0};
    for (size_t i = 0; i < 3; ++i) {
	lines[i].magic = CURVE_LSEG_MAGIC;
	lines[i].start = endpoints[i][0];
	lines[i].end = endpoints[i][1];
    }
    struct rt_sketch_internal sketch = {};
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 6;
    sketch.verts = vertices;
    sketch.curve.count = 4;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    int result = check_revolve_sketch("Bezier-profile REVOLVE", &sketch,
	1.75, 3);
    result |= check_revolve_sketch("full Bezier-profile REVOLVE", &sketch,
	2.0 * ON_PI, 1);
    return result;
}


static int
check_rational_nurb_revolve(void)
{
    const double root_half = 0.7071067811865475244;
    point2d_t vertices[4] = {
	{10.0, 0.0}, {10.0 * root_half, 10.0 * root_half},
	{0.0, 10.0}, {0.0, 0.0}
    };
    int controls[3] = {0, 1, 2};
    fastf_t knots[6] = {0.0, 0.0, 0.0, 1.0, 1.0, 1.0};
    fastf_t weights[3] = {1.0, root_half, 1.0};
    struct nurb_seg nurb = {};
    nurb.magic = CURVE_NURB_MAGIC;
    nurb.order = 3;
    nurb.pt_type = RT_NURB_MAKE_PT_TYPE(3, 2, 1);
    nurb.k.k_size = 6;
    nurb.k.knots = knots;
    nurb.c_size = 3;
    nurb.ctl_points = controls;
    nurb.weights = weights;
    struct line_seg lines[2] = {};
    lines[0].magic = CURVE_LSEG_MAGIC;
    lines[0].start = 2;
    lines[0].end = 3;
    lines[1].magic = CURVE_LSEG_MAGIC;
    lines[1].start = 3;
    lines[1].end = 0;
    void *segments[3] = {&nurb, &lines[0], &lines[1]};
    int reverse[3] = {0, 0, 0};
    struct rt_sketch_internal sketch = {};
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 4;
    sketch.verts = vertices;
    sketch.curve.count = 3;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;
    return check_revolve_sketch("rational NURB-profile REVOLVE", &sketch,
	1.75, 3);
}


static int
check_revolve_limits(void)
{
    point2d_t vertices[4];
    struct line_seg lines[4] = {};
    void *segments[4] = {&lines[0], &lines[1], &lines[2], &lines[3]};
    int reverse[4] = {0, 0, 0, 0};
    for (size_t i = 0; i < 4; ++i) {
	lines[i].magic = CURVE_LSEG_MAGIC;
	lines[i].start = (int)i;
	lines[i].end = (int)((i + 1) % 4);
    }
    struct rt_sketch_internal sketch = {};
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 4;
    sketch.verts = vertices;
    sketch.curve.count = 4;
    sketch.curve.reverse = reverse;
    sketch.curve.segment = segments;

    V2SET(vertices[0], 1.0e9, 0.0);
    V2SET(vertices[1], 1.0e9 + 1.0, 0.0);
    V2SET(vertices[2], 1.0e9 + 1.0, 1.0);
    V2SET(vertices[3], 1.0e9, 1.0);
    int result = check_revolve_sketch("huge-radius shallow REVOLVE", &sketch,
	1.0e-6, -1);

    struct rt_revolve_internal revolve = {};
    revolve.magic = RT_REVOLVE_INTERNAL_MAGIC;
    VSET(revolve.v3d, 0.0, 0.0, 0.0);
    VSET(revolve.axis3d, 0.0, 0.0, 1.0);
    VSET(revolve.r, 1.0, 0.0, 0.0);
    BU_VLS_INIT(&revolve.sketch_name);
    revolve.skt = &sketch;
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_REVOLVE;
    intern.idb_ptr = &revolve;
    intern.idb_meth = &OBJ[ID_REVOLVE];

    V2SET(vertices[0], 0.0, 0.0);
    V2SET(vertices[1], 1.0e-8, 0.0);
    V2SET(vertices[2], 1.0e-8, 1.0);
    V2SET(vertices[3], 0.0, 1.0);
    revolve.ang = 1.0;
    result |= check_tessellation_rejected("near-zero-radius REVOLVE", &intern);

    V2SET(vertices[0], 0.0, 0.0);
    V2SET(vertices[1], 10.0, 0.0);
    V2SET(vertices[2], 10.0, 1.0);
    V2SET(vertices[3], 0.0, 1.0);
    revolve.ang = 1.0e-8;
    result |= check_tessellation_rejected("near-zero-sweep REVOLVE", &intern);

    revolve.ang = 1.0;
    vertices[1][X] = INFINITY;
    result |= check_tessellation_rejected("non-finite REVOLVE profile", &intern);
    vertices[1][X] = 10.0;
    VSET(revolve.axis3d, 0.0, 0.0, 0.0);
    result |= check_tessellation_rejected("zero-axis REVOLVE", &intern);
    VSET(revolve.axis3d, 0.0, 0.0, 1.0);
    VSET(revolve.r, 0.0, 0.0, 2.0);
    result |= check_tessellation_rejected("parallel-frame REVOLVE", &intern);
    bu_vls_free(&revolve.sketch_name);
    return result;
}


static int
check_ars(void)
{
    const size_t point_count = 8;
    fastf_t curve_data[3][(point_count + 1) * 3] = {};
    fastf_t *curves[3] = {curve_data[0], curve_data[1], curve_data[2]};
    const double ring[point_count][2] = {
	{10.0, 0.0}, {7.071067811865, 7.071067811865},
	{0.0, 10.0}, {-7.071067811865, 7.071067811865},
	{-10.0, 0.0}, {-7.071067811865, -7.071067811865},
	{0.0, -10.0}, {7.071067811865, -7.071067811865}
    };
    for (size_t i = 0; i < point_count; ++i) {
	curve_data[1][3 * i] = ring[i][0];
	curve_data[1][3 * i + 1] = ring[i][1];
	curve_data[1][3 * i + 2] = 5.0;
	curve_data[2][3 * i + 2] = 10.0;
    }
    for (size_t curve = 0; curve < 3; ++curve)
	VMOVE(&curve_data[curve][3 * point_count], curve_data[curve]);

    struct rt_ars_internal ars = {};
    ars.magic = RT_ARS_INTERNAL_MAGIC;
    ars.ncurves = 3;
    ars.pts_per_curve = point_count;
    ars.curves = curves;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_ARS;
    intern.idb_ptr = &ars;
    intern.idb_meth = &OBJ[ID_ARS];
    return check_brep("closed ARS bicone", &intern, 16);
}


static int
check_bot_case(const char *name, fastf_t *vertices)
{
    int faces[] = {0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3};
    struct rt_bot_internal bot = {};
    bot.magic = RT_BOT_INTERNAL_MAGIC;
    bot.mode = RT_BOT_SOLID;
    bot.orientation = RT_BOT_CCW;
    bot.num_faces = 4;
    bot.faces = faces;
    bot.num_vertices = 4;
    bot.vertices = vertices;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_BOT;
    intern.idb_ptr = &bot;
    intern.idb_meth = &OBJ[ID_BOT];
    return check_brep(name, &intern, 4);
}


static int
check_bot(void)
{
    fastf_t vertices[] = {
	0.0, 0.0, 0.0,
	10.0, 0.0, 0.0,
	0.0, 10.0, 0.0,
	0.0, 0.0, 10.0
    };
    /* The 0-1-2 face has a 0.0001 mm minimum altitude.  It is nonzero and
     * explicitly part of this closed BoT, despite being below BN_TOL_DIST.
     * BoT-to-BRep conversion must preserve it rather than applying the
     * general NMG tessellator's coarse collinearity test and opening the
     * shell. */
    fastf_t sliver_vertices[] = {
	0.0, 0.0, 0.0,
	10.0, 0.0, 0.0,
	5.0, 0.0001, 0.0,
	0.0, 0.0, 10.0
    };

    int result = check_bot_case("solid BOT tetrahedron", vertices);
    result |= check_bot_case("solid BOT tetrahedron with explicit sliver face",
	sliver_vertices);
    return result;
}


static int
check_dsp()
{
    struct rt_dsp_internal dsp = {};
    dsp.magic = RT_DSP_INTERNAL_MAGIC;
    dsp.dsp_xcnt = dsp.dsp_ycnt = 2;
    dsp.dsp_smooth = 1;
    // A reflection changes the winding. The large translation makes
    // distinct adjacent samples coincide if stored in single precision.
    MAT_IDN(dsp.dsp_stom);
    dsp.dsp_stom[0] = -2.0;
    dsp.dsp_stom[5] = 3.0;
    dsp.dsp_stom[MDX] = 1.0e9;
    struct rt_db_internal ip;
    RT_DB_INTERNAL_INIT(&ip);
    ip.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip.idb_minor_type = ID_DSP;
    ip.idb_ptr = &dsp;
    ip.idb_meth = &OBJ[ID_DSP];
    const auto check = [&](unsigned short *heights, unsigned char cut, double volume) {
	dsp.dsp_cuttype = cut;
	dsp.dsp_buf = heights;
	struct bn_tol tol = BN_TOL_INIT_TOL;
	ON_Brep result;
	ON_Brep *brep = &result;
	ip.idb_meth->ft_brep(&brep, &ip, &tol);
	if (ZERO(volume))
	    return result.m_F.Count() == 0;
	if (!result.IsValid() || !result.IsSolid())
	    return false;

	// Integrate the oriented triangles independently of the DSP.
	const ON_3dPoint origin = result.m_V[0].point;
	double sum = 0.0;
	for (int i = 0; i < result.m_F.Count(); ++i) {
	    const auto &face = result.m_F[i];
	    const auto *loop = face.OuterLoop();
	    if (!loop || loop->TrimCount() != 3)
		return false;
	    ON_3dVector v[3];
	    for (int j = 0; j < 3; ++j)
		v[j] = result.m_V[loop->Trim(j)->m_vi[0]].point - origin;
	    const double triple = ON_DotProduct(v[0], ON_CrossProduct(v[1], v[2]));
	    sum += face.m_bRev ? -triple : triple;
	}
	return NEAR_EQUAL(sum / 6.0, volume, ON_ZERO_TOLERANCE);
    };

    // Each projected half-cell has area 3, so its volume is the sum
    // of the heights at its three corners.
    unsigned short saddle[] = {1, 2, 4, 8};
    unsigned short slope[] = {0, 0, 20, 2};
    unsigned short corner[] = {0, 7, 9, 20};
    unsigned short peak[] = {0, 0, 0, 5};
    if (!check(saddle, DSP_CUT_DIR_llUR, 24) ||
	!check(saddle, DSP_CUT_DIR_ULlr, 21) ||
	!check(slope, DSP_CUT_DIR_ADAPT, 24) ||
	!check(corner, DSP_CUT_DIR_ADAPT, 52) ||
	!check(peak, DSP_CUT_DIR_ULlr, 5)) {
	bu_log("ERROR: DSP cell cut, orientation or boundary mismatch\n");
	return 1;
    }
    dsp.dsp_xcnt = dsp.dsp_ycnt = 3;
    unsigned short pinch[] = {1, 1, 1, 1, 0, 1, 1, 1, 1};
    if (!check(pinch, DSP_CUT_DIR_ADAPT, 0)) {
	bu_log("ERROR: DSP accepted an isolated point contact with the base\n");
	return 1;
    }
    return 0;
}


static int
check_vol(void)
{
    const size_t dimension = 2;
    const size_t padded_dimension = dimension + 4;
    std::vector<unsigned char> map(padded_dimension * padded_dimension *
	padded_dimension, 0);
    struct rt_vol_internal vol = {};
    vol.magic = RT_VOL_INTERNAL_MAGIC;
    vol.xdim = dimension;
    vol.ydim = dimension;
    vol.zdim = dimension;
    vol.lo = 10;
    vol.hi = 20;
    VSET(vol.cellsize, 2.0, 3.0, 4.0);
    MAT_IDN(vol.mat);
    vol.mat[0] = -1.0;
    vol.mat[MDX] = 100.0;
    vol.mat[MSA] = 0.5;
    vol.map = map.data();

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_VOL;
    intern.idb_ptr = &vol;
    intern.idb_meth = &OBJ[ID_VOL];
    // Exercise every local arrangement at a lattice corner, including
    // contacts that split into distinct edges or disconnected vertex fans.
    constexpr unsigned cells = dimension * dimension * dimension;
    const double dx = vol.cellsize[X] / vol.mat[MSA];
    const double dy = vol.cellsize[Y] / vol.mat[MSA];
    const double dz = vol.cellsize[Z] / vol.mat[MSA];
    const double origin_x = vol.mat[MDX] / vol.mat[MSA];
    const double areas[] = {dy * dz, dx * dz, dx * dy};
    struct bn_tol tol = BN_TOL_INIT_TOL;
    for (unsigned mask = 0; mask < (1u << cells); ++mask) {
	unsigned occupied = 0;
	double area = 0;
	ON_BoundingBox bounds;
	for (unsigned i = 0; i < cells; ++i) {
	    const unsigned x = i & 1, y = (i >> 1) & 1, z = i >> 2;
	    const size_t index = ((z + 2) * padded_dimension + y + 2) *
		padded_dimension + x + 2;
	    if (!(mask & (1u << i))) {
		map[index] = x ? vol.lo - 1 : vol.hi + 1;
		continue;
	    }
	    map[index] = x ? vol.lo : vol.hi;
	    ++occupied;
	    bounds.Set(ON_3dPoint(origin_x - x*dx, y*dy, z*dz), true);
	    bounds.Set(ON_3dPoint(origin_x - (x+1)*dx, (y+1)*dy, (z+1)*dz), true);
	    for (int axis = X; axis <= Z; ++axis) {
		const unsigned neighbor = i ^ (1u << axis);
		area += areas[axis] * ((mask & (1u << neighbor)) ? 1 : 2);
	    }
	}
	ON_Brep result;
	ON_Brep *brep = &result;
	intern.idb_meth->ft_brep(&brep, &intern, &tol);
	if (!occupied && !result.m_F.Count())
	    continue;
	if (!occupied || !result.IsValid() || !result.IsSolid() ||
	    result.BoundingBox().m_min.DistanceTo(bounds.m_min) > ON_ZERO_TOLERANCE ||
	    result.BoundingBox().m_max.DistanceTo(bounds.m_max) > ON_ZERO_TOLERANCE) {
	    bu_log("ERROR: VOL mask %u has invalid topology or bounds\n", mask);
	    return 1;
	}

	// For two isolated cubes the shared coordinate must be present
	// in both shells, even when they meet along a complete edge.
	if ((mask == 0x09 || mask == 0x81) &&
	    (result.m_V.Count() != 16 || result.m_E.Count() != 24)) {
	    bu_log("ERROR: VOL mask %u joined distinct shells\n", mask);
	    return 1;
	}
	double surface = 0, volume = 0;
	for (int i = 0; i < result.m_F.Count(); ++i) {
	    const auto &face = result.m_F[i];
	    const auto *loop = face.OuterLoop();
	    if (!loop || loop->TrimCount() < 4)
		return 1;
	    const auto point = [&](int j) {
		return result.m_V[loop->Trim(j)->m_vi[0]].point;
	    };
	    const auto a = point(0);
	    for (int j = 2; j < loop->TrimCount(); ++j) {
		const auto normal = ON_CrossProduct(point(j-1) - a, point(j) - a);
		surface += normal.Length() / 2.0;
		volume += ON_DotProduct(a - bounds.m_min, normal) *
		    (face.m_bRev ? -1.0 : 1.0) / 6.0;
	    }
	}
	if (!NEAR_EQUAL(surface, area, ON_ZERO_TOLERANCE) ||
	    !NEAR_EQUAL(volume, occupied * dx * dy * dz, ON_ZERO_TOLERANCE)) {
	    bu_log("ERROR: VOL mask %u has area %g and volume %g\n", mask, surface, volume);
	    return 1;
	}
    }
    if (check_brep("solid 2x2x2 VOL", &intern, 6))
	return 1;

    // Nearly parallel long sides can give an apparently valid solid
    // whose projected trims miss the corresponding edges by millimeters.
    VSET(vol.cellsize, 1.0e7, 0.01, 1.0e7);
    bn_mat_angles(vol.mat, 30.0, 20.0, 35.0);
    vol.mat[MDX] = 4.5e9;
    vol.mat[MDY] = -1.0e8;
    vol.mat[MDZ] = 4.0e9;
    ON_Brep slab;
    ON_Brep *brep = &slab;
    intern.idb_meth->ft_brep(&brep, &intern, &tol);
    if (!slab.IsSolid() || !slab.IsValid() || slab.m_F.Count() != 6) {
	bu_log("ERROR: Rotated thin VOL did not produce a solid slab\n");
	return 1;
    }
    for (int i = 0; i < slab.m_T.Count(); ++i) {
	const auto &trim = slab.m_T[i];
	const auto uv = trim.PointAtStart();
	const auto lifted = trim.Face()->PointAt(uv.x, uv.y);
	if (lifted.DistanceTo(slab.m_V[trim.m_vi[0]].point) > tol.dist) {
	    bu_log("ERROR: Rotated thin VOL trim %d leaves its vertex\n", i);
	    return 1;
	}
    }
    return 0;
}


static int
check_pipe_case(const char *name, const double (*coordinates)[3],
	size_t point_count, int expected_faces,
	const double *outer_diameters = NULL, double inner_diameter = 4.0,
	double bend_radius = 5.0)
{
    struct rt_pipe_internal pipe = {};
    pipe.pipe_magic = RT_PIPE_INTERNAL_MAGIC;
    BU_LIST_INIT(&pipe.pipe_segs_head);
    pipe.pipe_count = static_cast<int>(point_count);
    std::vector<struct wdb_pipe_pnt> points(point_count);
    for (size_t i = 0; i < point_count; ++i) {
	BU_LIST_INIT(&points[i].l);
	VSET(points[i].pp_coord, coordinates[i][0], coordinates[i][1],
	    coordinates[i][2]);
	points[i].pp_id = inner_diameter;
	points[i].pp_od = outer_diameters ? outer_diameters[i] : 8.0;
	points[i].pp_bendradius = bend_radius;
	BU_LIST_INSERT(&pipe.pipe_segs_head, &points[i].l);
    }

    if (rt_pipe_validate(NULL, &pipe, 0) != 0) {
	bu_log("ERROR: %s input PIPE is invalid\n", name);
	return 1;
    }

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_PIPE;
    intern.idb_ptr = &pipe;
    intern.idb_meth = &OBJ[ID_PIPE];
    const int result = check_brep(name, &intern, expected_faces);
    size_t retained_points = 0;
    struct wdb_pipe_pnt *point;
    for (BU_LIST_FOR(point, wdb_pipe_pnt, &pipe.pipe_segs_head))
	++retained_points;
    if (retained_points != point_count) {
	bu_log("ERROR: PIPE BRep conversion mutated its source point list\n");
	return 1;
    }
    return result;
}


static int
check_pipe(void)
{
    const double straight_run[3][3] = {
	{0.0, 0.0, 0.0}, {0.0, 0.0, 10.0}, {0.0, 0.0, 30.0}
    };
    const double right_bend[4][3] = {
	{0.0, 0.0, 0.0}, {0.0, 0.0, 30.0},
	{0.0, 0.0, 30.0}, {20.0, 0.0, 30.0}
    };
    const double left_bend[3][3] = {
	{0.0, 0.0, 0.0}, {0.0, 0.0, 30.0},
	{-20.0, 0.0, 30.0}
    };
    const double compound_bend[4][3] = {
	{0.0, 0.0, 0.0}, {0.0, 0.0, 30.0},
	{20.0, 0.0, 30.0}, {20.0, 20.0, 30.0}
    };
    /* Real-world coordinates often acquire a few ulps of transverse drift
     * while an otherwise straight PIPE is transformed.  The first interior
     * point below consequently has a genuine nonzero turn even though its
     * direction dot product rounds to -1.  Its swept bend boundaries are
     * coincident at modeling tolerance and must not become a zero-area B-Rep
     * face. */
    const double sub_tolerance_bend[5][3] = {
	{21.851590595207873946, 3.839178032743594038,
	    34.568928140429669327},
	{21.851590595207877499, 3.839178032743594038,
	    34.813777536181625294},
	{21.851590595207877499, 3.839178032743594038,
	    35.071513742236312794},
	{21.851590595207873946, 3.848843140470644464,
	    39.341880506304910625},
	{0.0, 192.992871093749926104, 72.840867668204083429}
    };
    const double sub_tolerance_diameters[5] = {
	1.778, 3.311175825425637154, 1.778, 1.778, 1.778
    };
    int result = check_pipe_case("multi-segment straight hollow PIPE",
	straight_run, 3, 6);
    result |= check_pipe_case("bent hollow PIPE with duplicate point",
	right_bend, 4, 8);
    result |= check_pipe_case("oppositely oriented hollow PIPE bend",
	left_bend, 3, 8);
    result |= check_pipe_case("compound hollow PIPE bends", compound_bend,
	4, 12);
    result |= check_pipe_case("PIPE with sub-tolerance roundoff bend",
	sub_tolerance_bend, 5, 8, sub_tolerance_diameters, 0.0, 1.778);
    return result;
}


static int
check_arb_face_planes(int type)
{
    // The first vertex is the fourth point checked on the bottom
    // face.  Ray prep uses the other three to define the plane z=0.
    struct bn_tol tol = BN_TOL_INIT_TOL;
    // On the box the three independent offsets are each in tolerance,
    // but their combined displacement exceeds one distance tolerance.
    const double offset = 0.75 * tol.dist;
    struct rt_arb_internal arb = {};
    arb.magic = RT_ARB_INTERNAL_MAGIC;
    VSET(arb.pt[0], 0, 0, offset);
    VSET(arb.pt[1], 1, 0, 0);
    VSET(arb.pt[2], 1, 1, 0);
    VSET(arb.pt[3], 0, 1, 0);
    VSET(arb.pt[4], 0, 0, 1);
    VSET(arb.pt[5], 1, 0, 1);
    VSET(arb.pt[6], 1, 1, 1);
    VSET(arb.pt[7], 0, 1, 1);

    // Collapse the top into a point, a ridge or a triangular roof.
    // Each shape keeps the same three supporting planes at the origin.
    if (type == ARB5) {
	for (int i = 5; i < 8; ++i)
	    VMOVE(arb.pt[i], arb.pt[4]);
    } else if (type == ARB6) {
	VMOVE(arb.pt[5], arb.pt[4]);
	VMOVE(arb.pt[6], arb.pt[7]);
    } else if (type == ARB7) {
	VSET(arb.pt[5], 1, 0, 0.5);
	VSET(arb.pt[6], 1, 0.5, 0.5);
	VMOVE(arb.pt[7], arb.pt[4]);
    } else if (type == ARB8) {
	VSETALL(arb.pt[0], offset);
    }

    int issues = 0;
    (void)rt_arb_validate(NULL, &arb, &tol, &issues);
    if (issues) {
	bu_log("ERROR: invalid ARB%d plane test input (issues=%d)\n", type, issues);
	return 1;
    }

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_ARB8;
    intern.idb_ptr = &arb;
    intern.idb_meth = &OBJ[ID_ARB8];
    ON_Brep *brep = ON_Brep::New();
    intern.idb_meth->ft_brep(&brep, &intern, &tol);
    bool origin = false;
    if (brep && brep->IsValid() && brep->IsSolid() && brep->m_V.Count() == type) {
	for (int i = 0; i < brep->m_V.Count(); ++i)
	    if (brep->m_V[i].point.DistanceTo(ON_3dPoint::Origin) <= ON_ZERO_TOLERANCE)
		origin = true;
    }
    delete brep;
    const double side = type == ARB8 ? offset : 0.0;
    if (!origin || !EQUAL(arb.pt[0][X], side) || !EQUAL(arb.pt[0][Y], side) ||
	!EQUAL(arb.pt[0][Z], offset)) {
	bu_log("ERROR: ARB%d conversion must intersect the ray planes without changing the input\n", type);
	return 1;
    }
    return 0;
}


static int
check_reordered_arb_planes()
{
    // Two inverse permutations have the same displacement score.
    // The tapered wall doubles the fourth corner's distance from
    // the ray plane in one ordering, putting it outside tolerance.
    struct bn_tol tol = BN_TOL_INIT_TOL;
    const double offset = 0.8 * tol.dist;
    struct rt_arb_internal legacy = {};
    legacy.magic = RT_ARB_INTERNAL_MAGIC;
    VSET(legacy.pt[0], 8, 0, 0);
    VSET(legacy.pt[1], 8, -11, 0);
    VSET(legacy.pt[2], 7 + offset, -11, 9);
    VSET(legacy.pt[3], 6, 0, 18);
    VSET(legacy.pt[4], 0, 0, 1);
    VSET(legacy.pt[5], 0, -11, 1);
    VSET(legacy.pt[6], -1, -11, 10);
    VSET(legacy.pt[7], -2, 0, 19);

    struct rt_arb_internal repaired = {};
    if (rt_arb_repair(&repaired, &legacy, &tol, 0) != ARB8) {
	bu_log("ERROR: unable to reorder the tapered ARB8\n");
	return 1;
    }
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_ARB8;
    intern.idb_ptr = &repaired;
    intern.idb_meth = &OBJ[ID_ARB8];
    return check_brep("reordered tapered ARB8", &intern, 6);
}


static int
check_perturbed_thin_arb()
{
    struct rt_arb_internal arb = {};
    arb.magic = RT_ARB_INTERNAL_MAGIC;
    VSET(arb.pt[0], 0.0, 0.0, 0.0);
    VSET(arb.pt[1], 10.0, -20.0, 0.0);
    VSET(arb.pt[2], 10.0, -20.0, 4.0);
    VSET(arb.pt[3], 0.0, 0.0, 4.0);
    VSET(arb.pt[4], -0.1, 0.0, 0.0);
    VSET(arb.pt[5], 9.9, -20.0, 0.0);
    VSET(arb.pt[6], 9.9, -20.0, 4.0);
    VSET(arb.pt[7], -0.1, 0.0, 4.0);

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_ARB8;
    intern.idb_ptr = &arb;
    intern.idb_meth = &OBJ[ID_ARB8];

    struct rt_db_internal *perturbed = NULL;
    if (intern.idb_meth->ft_perturb(&perturbed, &intern, 0,
	-BN_TOL_DIST) != BRLCAD_OK || perturbed == NULL)
    {
	bu_log("ERROR: thin ARB perturbation failed\n");
	return 1;
    }

    const int result = check_brep("perturbed thin ARB", perturbed, 6);
    rt_db_free_internal(perturbed);
    BU_PUT(perturbed, struct rt_db_internal);
    return result;
}


static int
check_perturbed_arb6()
{
    struct rt_arb_internal arb = {};
    arb.magic = RT_ARB_INTERNAL_MAGIC;
    VSET(arb.pt[0], 0.0, 0.0, 0.0);
    VSET(arb.pt[1], 10.0, 0.0, 0.0);
    VSET(arb.pt[2], 10.0, 10.0, 0.0);
    VSET(arb.pt[3], 0.0, 10.0, 0.0);
    VSET(arb.pt[4], 5.0, 0.0, 10.0);
    VMOVE(arb.pt[5], arb.pt[4]);
    VSET(arb.pt[6], 5.0, 10.0, 10.0);
    VMOVE(arb.pt[7], arb.pt[6]);

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_ARB8;
    intern.idb_ptr = &arb;
    intern.idb_meth = &OBJ[ID_ARB8];

    struct bn_tol tol = BN_TOL_INIT_TOL;
    int validation_issues = 0;
    (void)rt_arb_validate(NULL, &arb, &tol, &validation_issues);
    if (validation_issues != 0) {
	bu_log("ERROR: ARB6 perturbation test input is invalid (issues=%d)\n",
	    validation_issues);
	return 1;
    }

    struct rt_db_internal *perturbed = NULL;
    if (intern.idb_meth->ft_perturb(&perturbed, &intern, 0,
	-0.2 * BN_TOL_DIST) != BRLCAD_OK || perturbed == NULL)
    {
	bu_log("ERROR: ARB6 perturbation failed\n");
	return 1;
    }

    int result = check_brep("perturbed ARB6", perturbed, 5);
    rt_db_free_internal(perturbed);
    BU_PUT(perturbed, struct rt_db_internal);

    /* Legacy databases also contain geometrically valid ARB6 wedges whose
     * duplicate vertices occupy a non-canonical pair of slots.  Perturbation
     * must canonicalize that encoding before offsetting its face planes. */
    VSET(arb.pt[0], -1.2, -0.5, 2.0);
    VSET(arb.pt[1], 1.2, -0.5, 2.0);
    VSET(arb.pt[2], 1.2, 0.5, 2.0);
    VSET(arb.pt[3], -1.2, 0.5, 2.0);
    VSET(arb.pt[4], -1.2, 0.0, -1.2);
    VSET(arb.pt[5], 1.2, 0.0, -1.2);
    VMOVE(arb.pt[6], arb.pt[5]);
    VMOVE(arb.pt[7], arb.pt[4]);
    validation_issues = 0;
    (void)rt_arb_validate(NULL, &arb, &tol, &validation_issues);
    if (validation_issues != RT_ARB_VALIDATE_NONSTANDARD) {
	bu_log("ERROR: legacy ARB6 perturbation test has unexpected issues=%d\n",
	    validation_issues);
	return 1;
    }

    perturbed = NULL;
    if (intern.idb_meth->ft_perturb(&perturbed, &intern, 0,
	-0.2 * BN_TOL_DIST) != BRLCAD_OK || perturbed == NULL)
    {
	bu_log("ERROR: legacy ARB6 perturbation failed\n");
	return 1;
    }
    result |= check_brep("perturbed legacy ARB6", perturbed, 5);
    rt_db_free_internal(perturbed);
    BU_PUT(perturbed, struct rt_db_internal);
    return result;
}


static int
check_concave_arb_case(const char *name, const point_t vertices[8])
{
    struct rt_arb_internal arb = {};
    arb.magic = RT_ARB_INTERNAL_MAGIC;
    for (size_t i = 0; i < 8; ++i)
	VMOVE(arb.pt[i], vertices[i]);

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_minor_type = ID_ARB8;
    intern.idb_ptr = &arb;
    intern.idb_meth = &OBJ[ID_ARB8];

    return check_brep(name, &intern, 6);
}


static int
check_concave_arb()
{
    const point_t first_diagonal_concave[8] = {
	{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0},
	{0.3, 0.3, 0.0}, {0.0, 1.0, 0.0},
	{0.0, 0.0, 1.0}, {1.0, 0.0, 1.0},
	{0.3, 0.3, 1.0}, {0.0, 1.0, 1.0}
    };
    const point_t second_diagonal_concave[8] = {
	{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0},
	{1.0, 1.0, 0.0}, {0.6, 0.4, 0.0},
	{0.0, 0.0, 1.0}, {1.0, 0.0, 1.0},
	{1.0, 1.0, 1.0}, {0.6, 0.4, 1.0}
    };
    const point_t mirrored_first_diagonal_concave[8] = {
	{0.0, 0.0, 0.0}, {-1.0, 0.0, 0.0},
	{-0.3, 0.3, 0.0}, {0.0, 1.0, 0.0},
	{0.0, 0.0, 1.0}, {-1.0, 0.0, 1.0},
	{-0.3, 0.3, 1.0}, {0.0, 1.0, 1.0}
    };

    int result = check_concave_arb_case("planar concave ARB using first diagonal",
	first_diagonal_concave);
    result |= check_concave_arb_case("planar concave ARB using second diagonal",
	second_diagonal_concave);
    result |= check_concave_arb_case("mirrored planar concave ARB",
	mirrored_first_diagonal_concave);
    return result;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    int result = 0;
    point_t vertex;
    vect_t height;
    vect_t major_axis;

    VSET(vertex, 10.0, 20.0, 30.0);
    VSET(height, 0.0, 0.0, 40.0);
    VSET(major_axis, 1.0, 0.0, 0.0);
    result |= check_ehy("elliptical", vertex, height, major_axis,
	8.0, 3.0, 5.0);

    VSET(vertex, 0.0, 0.0, -500.0);
    VSET(height, 0.0, 0.0, 1500.0);
    VSET(major_axis, 0.0, 1.0, 0.0);
    result |= check_ehy("circular", vertex, height, major_axis,
	1000.0, 1000.0, 1.0);

    VSET(vertex, -4.0, 7.0, 11.0);
    VSET(height, 0.0, 30.0, 40.0);
    VSET(major_axis, 1.0, 0.0, 0.0);
    result |= check_ehy("oblique", vertex, height, major_axis,
	12.0, 4.0, 250.0);

    VSET(vertex, 3.0, -7.0, 2.0);
    VSET(height, 0.0, 24.0, 32.0);
    VSET(major_axis, 1.0, 0.0, 0.0);
    result |= check_epa("oblique EPA", vertex, height, major_axis,
	9.0, 2.5);

    VSET(vertex, -10.0, 5.0, 4.0);
    VSET(height, 0.0, 30.0, 40.0);
    VSET(major_axis, 7.0, 0.0, 0.0);
    result |= check_hyp("oblique HYP", vertex, height, major_axis,
	3.0, 0.4);

    VSET(vertex, 2.0, 3.0, 5.0);
    VSET(height, 0.0, 30.0, 40.0);
    result |= check_part("conical PART", vertex, height, 12.0, 5.0);

    VSET(height, 20.0, 0.0, 0.0);
    result |= check_part("cylindrical PART", vertex, height, 4.0, 4.0);

    result |= check_pipe();
    result |= check_extrude();
    result |= check_arc_extrude();
    result |= check_full_circle_extrude();
    result |= check_rational_nurb_extrude();
    result |= check_revolve("partial REVOLVE with inner loop", 1.75, 4);
    result |= check_revolve("negative partial REVOLVE with inner loop",
	-1.75, 4);
    result |= check_revolve("full REVOLVE with inner loop", 2.0 * ON_PI, 2);
    result |= check_revolve("negative full REVOLVE with inner loop",
	-2.0 * ON_PI, 2);
    result |= check_revolve("over-rotation REVOLVE with inner loop",
	4.0 * ON_PI, 2);
    result |= check_open_profile_revolve();
    result |= check_bezier_revolve();
    result |= check_rational_nurb_revolve();
    result |= check_revolve_limits();
    result |= check_ars();
    result |= check_bot();
    result |= check_vol();
    result |= check_dsp();
    for (int type = ARB5; type <= ARB8; ++type)
	result |= check_arb_face_planes(type);
    result |= check_reordered_arb_planes();
    result |= check_perturbed_thin_arb();
    result |= check_perturbed_arb6();
    result |= check_concave_arb();

    return result;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
