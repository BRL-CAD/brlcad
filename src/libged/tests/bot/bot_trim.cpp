/*                      B O T _ T R I M . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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
/** @file bot_trim.cpp
 * Exercise the BoT plugin and verify the result after reopening the database.
 */

#include "common.h"

#include <cmath>
#include <cstdlib>
#include <limits>
#include <initializer_list>

#include "bu.h"
#include "ged.h"
#include "rt/geom.h"
#include "rt/search.h"
#include "wdb.h"


static void
write_plate(rt_wdb *wdbp, const char *name, unsigned char mode, double z, bool padded = false)
{
    // Prepend a repeated-index face and three distinct collinear
    // vertices. Their attributes must never reach a surviving piece.
    fastf_t vertices[] = {0,0,z, 2,0,z, 2,2,z, 0,2,z, 1,0,z};
    int faces[] = {0,0,1, 0,4,1, 0,1,2, 0,2,3};
    fastf_t thickness[] = {8, 9, 0.25, 1.5};
    fastf_t normals[] = {0,0,1, 0,0,-1};
    int indices[] = {1,1,1, 1,1,1, 0,0,0, 0,0,0};
    fastf_t uvs[] = {0,0,0, 1,0,0, 1,1,0, 0,1,0, 0.5,0,0};
    size_t first = padded ? 0 : 2;
    size_t count = sizeof(thickness)/sizeof(thickness[0]) - first;
    size_t vertex_count = padded ? 5 : 4;
    bu_bitv *bits = bu_bitv_new(count);
    BU_BITSET(bits, count-1);
    unsigned char flags = RT_BOT_HAS_SURFACE_NORMALS | RT_BOT_USE_NORMALS | RT_BOT_HAS_TEXTURE_UVS;
    int status = mk_bot_w_normals_and_uvs(wdbp, name, mode, RT_BOT_CCW, flags,
	    vertex_count, count, vertices, faces + 3*first, thickness + first, bits,
	    2, normals, indices + 3*first, vertex_count, uvs, faces + 3*first);
    bu_bitv_free(bits);
    if (status)
	bu_exit(EXIT_FAILURE, "Cannot write %s\n", name);
}


static void
write_cutter(rt_wdb *wdbp, const char *name, double x, bool reverse, bool open,
	double left_y = 3, double right_y = 3)
{
    fastf_t vertices[] = {
	x,-1,-1, 3,-1,-1, 3,right_y,-1, x,left_y,-1,
	x,-1, 1, 3,-1, 1, 3,right_y, 1, x,left_y, 1
    };
    int faces[] = {
	0,2,1, 0,3,2, 4,5,6, 4,6,7, 0,1,5, 0,5,4,
	1,2,6, 1,6,5, 2,3,7, 2,7,6, 3,0,4, 3,4,7
    };
    if (reverse) {
	for (size_t i = 0; i < 12; ++i) {
	    int tmp = faces[3*i];
	    faces[3*i] = faces[3*i+1];
	    faces[3*i+1] = tmp;
	}
    }
    if (mk_bot(wdbp, name, RT_BOT_SOLID, reverse ? RT_BOT_CW : RT_BOT_CCW,
		0, 8, open ? 11 : 12, vertices, faces, NULL, NULL))
	bu_exit(EXIT_FAILURE, "Cannot write %s\n", name);
}


// Use the opposite diagonal and winding from the source, with unrelated
// thicknesses. Only the reference triangles may affect the mask.
static void
write_mask(rt_wdb *wdbp, const char *name, double xmin, double zmin, double zmax)
{
    fastf_t vertices[] = {xmin,0,zmin, 3,0,zmax, 3,2,zmax, xmin,2,zmin};
    int faces[] = {0,3,1, 1,3,2};
    fastf_t thickness[] = {4, 5};
    auto *bits = bu_bitv_new(2);
    int ret = mk_bot(wdbp, name, RT_BOT_PLATE, RT_BOT_CW, 0, 4, 2, vertices, faces, thickness, bits);
    bu_bitv_free(bits);
    if (ret)
	bu_exit(EXIT_FAILURE, "Cannot write mask %s\n", name);
}


static void
combination(rt_wdb *wdbp, const char *name, const char *left, int op, const char *right,
	bool region = false)
{
    bu_list members;
    BU_LIST_INIT(&members);
    if (!mk_addmember(left, &members, NULL, WMOP_UNION) ||
	!mk_addmember(right, &members, NULL, op) ||
	mk_comb(wdbp, name, &members, region, NULL, NULL, NULL, 0, 0, 0, 0, 0, 0, 0) < 0)
	bu_exit(EXIT_FAILURE, "Cannot create %s\n", name);
}


static void
facetize(ged *gedp, const char *input, const char *output, int expected,
	const char *option = NULL)
{
    const char *args[6] = {"facetize", "--jobs", "2"};
    int argc = 3;
    if (option)
	args[argc++] = option;
    args[argc++] = input;
    args[argc++] = output;
    int status = ged_exec_facetize(gedp, argc, args);
    bool created = db_lookup(gedp->dbip, output, LOOKUP_QUIET) != RT_DIR_NULL;
    bool want_output = expected == BRLCAD_OK && (!option || !BU_STR_EQUAL(option, "--no-empty"));
    if (status != expected || created != want_output)
	bu_exit(EXIT_FAILURE, "Unexpected facetize result for %s (%d, created %d): %s\n",
		input, status, created, bu_vls_cstr(gedp->ged_result_str));
}


static void
run_trim(ged *gedp, const char *plate, const char *solid, const char *output, int expected, bool inside = false)
{
    bool exists = db_lookup(gedp->dbip, output, LOOKUP_QUIET) != RT_DIR_NULL;
    const char *args[6] = {"bot", "trim"};
    int argc = 2;
    if (inside)
	args[argc++] = "--inside";
    args[argc++] = plate;
    args[argc++] = solid;
    args[argc++] = output;
    if (ged_exec_bot(gedp, argc, args) != expected ||
	(!exists && expected == BRLCAD_ERROR && db_lookup(gedp->dbip, output, LOOKUP_QUIET)))
	bu_exit(EXIT_FAILURE, "Unexpected result for %s %s %s: %s\n",
		plate, solid, output, bu_vls_cstr(gedp->ged_result_str));
}


static void
check_plate(ged *gedp, const char *name, int mode, double z, double xmax,
	double lower_cut = 0, double xmin = 0)
{
    directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    rt_db_internal internal = RT_DB_INTERNAL_INIT_ZERO;
    if (!dp || rt_db_get_internal(&internal, dp, gedp->dbip, NULL) != ID_BOT)
	bu_exit(EXIT_FAILURE, "Cannot read %s\n", name);

    auto *bot = static_cast<rt_bot_internal *>(internal.idb_ptr);
    const char *attr = bu_avs_get(&internal.idb_avs, "trim_test");
    const char *facetized = bu_avs_get(&internal.idb_avs, "facetized");
    if (bot->mode != mode || bot->orientation != RT_BOT_CCW || !bot->thickness ||
	!bot->face_mode || !bot->face_normals || !bot->face_uvs ||
	bot->num_face_normals != bot->num_faces || bot->num_face_uvs != bot->num_faces ||
	(!(attr && BU_STR_EQUAL(attr, "preserved")) && !(facetized && BU_STR_EQUAL(facetized, "1"))))
	bu_exit(EXIT_FAILURE, "Missing plate data on %s\n", name);

    // The diagonal divides the square into two source faces. Measure
    // each independently so swapping the parent data cannot pass.
    // One representable step at the largest test coordinate.
    const double tol = 2 * std::numeric_limits<double>::epsilon();
    double areas[2] = {};
    bool short_edge = false;
    for (size_t i = 0; i < bot->num_faces; ++i) {
	const fastf_t *v[3];
	for (size_t j = 0; j < 3; ++j) {
	    size_t k = 3*i+j;
	    v[j] = bot->vertices + 3*bot->faces[k];
	    const fastf_t *uv = bot->uvs + 3*bot->face_uvs[k];
	    const fastf_t *n = bot->normals + 3*bot->face_normals[k];
	    if (v[j][X] < xmin || v[j][X] > xmax || !EQUAL(v[j][Z], z) ||
		!NEAR_EQUAL(2*uv[X], v[j][X], tol) || !NEAR_EQUAL(2*uv[Y], v[j][Y], tol) ||
		!EQUAL(n[Z], 1.0))
		bu_exit(EXIT_FAILURE, "Incorrect trimmed corner on %s\n", name);
	}
	for (size_t j = 0; j < 3; ++j) {
	    auto p = v[j];
	    auto q = v[(j+1)%3];
	    if (EQUAL(p[X], 1.0) && EQUAL(q[X], std::nextafter(1.0, 2.0)) &&
		NEAR_EQUAL(p[Y], 0.5, tol) && NEAR_EQUAL(q[Y], 0.5, tol))
		short_edge = true;
	}
	vect_t a, b, cross;
	VSUB2(a, v[1], v[0]);
	VSUB2(b, v[2], v[0]);
	VCROSS(cross, a, b);
	int parent = (v[0][Y]+v[1][Y]+v[2][Y] > v[0][X]+v[1][X]+v[2][X]) ? 1 : 0;
	if (cross[Z] <= 0 || !EQUAL(bot->thickness[i], parent ? 1.5 : 0.25) ||
	    !!BU_BITTEST(bot->face_mode, i) != parent)
	    bu_exit(EXIT_FAILURE, "Incorrect face or parent on %s\n", name);
	areas[parent] += cross[Z]/2;
    }
    if (lower_cut > 0 && !short_edge)
	bu_exit(EXIT_FAILURE, "Lost the short boundary edge on %s\n", name);
    double width = xmax - xmin;
    double lower = (xmax*xmax - xmin*xmin)/2;
    if (!NEAR_EQUAL(areas[0], lower-lower_cut, tol) || !NEAR_EQUAL(areas[1], 2*width-lower, tol))
	bu_exit(EXIT_FAILURE, "Incorrect plate area on %s\n", name);
    rt_db_free_internal(&internal);
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 2)
	bu_exit(EXIT_FAILURE, "%s output.g\n", argv[0]);
    rt_wdb *wdbp = wdb_fopen(argv[1]);
    if (!wdbp)
	bu_exit(EXIT_FAILURE, "Cannot create %s\n", argv[1]);
    write_plate(wdbp, "plate", RT_BOT_PLATE, 0);
    write_plate(wdbp, "nocos", RT_BOT_PLATE_NOCOS, 0, true);
    fastf_t line[] = {0,0,0, 1,0,0, 2,0,0};
    int face[] = {0,1,2};
    fastf_t thickness = 1;
    bu_bitv *bits = bu_bitv_new(1);
    if (mk_bot(wdbp, "line", RT_BOT_PLATE, RT_BOT_CCW, 0, 3, 1, line, face, &thickness, bits))
	bu_exit(EXIT_FAILURE, "Cannot write degenerate plate\n");
    bu_bitv_free(bits);
    write_plate(wdbp, "contact", RT_BOT_PLATE, 1);
    write_cutter(wdbp, "box", 1, false, false);
    write_cutter(wdbp, "reverse", 1, true, false);
    write_cutter(wdbp, "open", 1, false, true);
    write_cutter(wdbp, "all", -1, false, false);
    write_cutter(wdbp, "flat", 3, false, false);
    write_cutter(wdbp, "away", 2.5, false, false);
    write_cutter(wdbp, "edge", 2, false, false);
    // The diagonal on the y=0.5 box wall meets this plate halfway
    // between 1 and the next double. Rounding both cut points to 1
    // collapses the short edge at the corner of the notch.
    double near_top = std::nextafter(1.0, 0.0);
    write_plate(wdbp, "near", RT_BOT_PLATE, near_top, true);
    write_cutter(wdbp, "notch", 1, false, false, 0.5, 0.5);

    // On a sloping wall the same tie in x and an upward rounding
    // in y reverse the sliver instead of flattening it.
    write_cutter(wdbp, "slope", 1, false, false, std::nextafter(0.5, 1.0), 1.25);
    point_t min_pt = {1, -1, -1}, max_pt = {3, 3, 1};
    if (mk_rpp(wdbp, "implicit", min_pt, max_pt))
	bu_exit(EXIT_FAILURE, "Cannot write implicit cutter\n");
    combination(wdbp, "cut", "plate", WMOP_SUBTRACT, "implicit", true);
    combination(wdbp, "patch", "nocos", WMOP_INTERSECT, "reverse", true);
    combination(wdbp, "swapped", "implicit", WMOP_INTERSECT, "plate");
    combination(wdbp, "nested", "swapped", WMOP_INTERSECT, "all");
    combination(wdbp, "solid_tree", "implicit", WMOP_INTERSECT, "all");
    combination(wdbp, "tree_cut", "plate", WMOP_SUBTRACT, "solid_tree");
    combination(wdbp, "mixed", "plate", WMOP_UNION, "box");
    combination(wdbp, "wrong", "box", WMOP_SUBTRACT, "plate");
    write_mask(wdbp, "mask", 1, 0, 0);
    write_mask(wdbp, "crossing", 0, -1, 2);
    write_mask(wdbp, "touching", 2, 0, 0);
    write_mask(wdbp, "second_mask", 1.5, 0, 0);
    combination(wdbp, "mask_union", "mask", WMOP_UNION, "second_mask");
    combination(wdbp, "layers", "plate", WMOP_UNION, "contact");
    combination(wdbp, "invalid_modes", "plate", WMOP_UNION, "nocos");
    combination(wdbp, "shared", "plate", WMOP_INTERSECT, "mask_union");
    combination(wdbp, "unshared", "nocos", WMOP_SUBTRACT, "mask");
    combination(wdbp, "transverse", "plate", WMOP_INTERSECT, "crossing");
    combination(wdbp, "cross_sub", "plate", WMOP_SUBTRACT, "crossing");
    combination(wdbp, "edge_contact", "plate", WMOP_INTERSECT, "touching");
    combination(wdbp, "parallel", "plate", WMOP_INTERSECT, "contact");
    combination(wdbp, "empty_plate", "plate", WMOP_SUBTRACT, "nocos");
    combination(wdbp, "restored", "empty_plate", WMOP_UNION, "plate");
    combination(wdbp, "sheets", "plate", WMOP_INTERSECT, "nocos");
    combination(wdbp, "bad_tree", "mixed", WMOP_SUBTRACT, "box");
    combination(wdbp, "removed", "plate", WMOP_SUBTRACT, "all");
    combination(wdbp, "regions", "cut", WMOP_UNION, "patch");
    wdb_close(wdbp);

    ged *gedp = ged_open("db", argv[1], 1);
    if (!gedp)
	bu_exit(EXIT_FAILURE, "Cannot open %s\n", argv[1]);
    const char *plates[] = {"plate", "nocos", "contact", "near"};
    for (auto name : plates) {
	if (db5_update_attribute(name, "trim_test", "preserved", gedp->dbip))
	    bu_exit(EXIT_FAILURE, "Cannot set plate attribute\n");
    }
    run_trim(gedp, "near", "slope", "angled", BRLCAD_OK);
    run_trim(gedp, "near", "notch", "sliver", BRLCAD_OK);
    run_trim(gedp, "plate", "box", "half", BRLCAD_OK);
    run_trim(gedp, "nocos", "reverse", "reversed", BRLCAD_OK);
    run_trim(gedp, "contact", "box", "boundary", BRLCAD_OK);
    run_trim(gedp, "plate", "box", "right", BRLCAD_OK, true);
    run_trim(gedp, "nocos", "reverse", "right_rev", BRLCAD_OK, true);
    run_trim(gedp, "contact", "box", "overlap", BRLCAD_OK, true);
    run_trim(gedp, "plate", "all", "whole", BRLCAD_OK, true);
    run_trim(gedp, "plate", "edge", "touch", BRLCAD_ERROR, true);
    run_trim(gedp, "plate", "away", "disjoint", BRLCAD_ERROR, true);
    run_trim(gedp, "plate", "open", "bad", BRLCAD_ERROR, true);
    run_trim(gedp, "plate", "box", "plate", BRLCAD_ERROR);
    run_trim(gedp, "line", "box", "bad", BRLCAD_ERROR);
    run_trim(gedp, "plate", "open", "bad", BRLCAD_ERROR);
    run_trim(gedp, "plate", "flat", "bad", BRLCAD_ERROR);
    run_trim(gedp, "plate", "nocos", "bad", BRLCAD_ERROR);
    run_trim(gedp, "box", "reverse", "bad", BRLCAD_ERROR);
    run_trim(gedp, "plate", "all", "empty", BRLCAD_ERROR);
    facetize(gedp, "cut", "cut_result", BRLCAD_OK);
    facetize(gedp, "patch", "patch_result", BRLCAD_OK);
    facetize(gedp, "nested", "nested_result", BRLCAD_OK);
    facetize(gedp, "tree_cut", "tree_result", BRLCAD_OK);
    facetize(gedp, "cut", "nmg_rejected", BRLCAD_ERROR, "--nmg-booleval");
    facetize(gedp, "removed", "no_result", BRLCAD_OK, "--no-empty");
    facetize(gedp, "mixed", "invalid_union", BRLCAD_ERROR);
    facetize(gedp, "wrong", "invalid_difference", BRLCAD_ERROR);
    facetize(gedp, "invalid_modes", "bad_modes", BRLCAD_ERROR);
    facetize(gedp, "layers", "merged_layers", BRLCAD_OK);
    facetize(gedp, "shared", "shared_result", BRLCAD_OK);
    facetize(gedp, "unshared", "unshared_result", BRLCAD_OK);
    facetize(gedp, "sheets", "coincident_result", BRLCAD_OK);
    facetize(gedp, "restored", "restored_result", BRLCAD_OK);
    facetize(gedp, "cross_sub", "cross_result", BRLCAD_OK);
    for (auto input : {"transverse", "edge_contact", "parallel", "empty_plate"})
	facetize(gedp, input, "no_patch", BRLCAD_OK, "--no-empty");
    facetize(gedp, "bad_tree", "invalid_tree", BRLCAD_ERROR, "--tolerate-failures");
    facetize(gedp, "regions", "region_result", BRLCAD_OK, "--regions");
    ged_close(gedp);

    gedp = ged_open("db", argv[1], 1);
    if (!gedp)
	bu_exit(EXIT_FAILURE, "Cannot reopen %s\n", argv[1]);
    // The sloped notch is a unit-wide trapezoid with heights 1/2
    // and 7/8. Both notches must retain the short boundary edge.
    check_plate(gedp, "angled", RT_BOT_PLATE, near_top, 2, (0.5+0.875)/2);
    check_plate(gedp, "sliver", RT_BOT_PLATE, near_top, 2, 0.5);
    check_plate(gedp, "half", RT_BOT_PLATE, 0, 1);
    check_plate(gedp, "reversed", RT_BOT_PLATE_NOCOS, 0, 1);
    check_plate(gedp, "boundary", RT_BOT_PLATE, 1, 2);
    check_plate(gedp, "right", RT_BOT_PLATE, 0, 2, 0, 1);
    check_plate(gedp, "right_rev", RT_BOT_PLATE_NOCOS, 0, 2, 0, 1);
    check_plate(gedp, "overlap", RT_BOT_PLATE, 1, 2, 0, 1);
    check_plate(gedp, "whole", RT_BOT_PLATE, 0, 2);
    check_plate(gedp, "plate", RT_BOT_PLATE, 0, 2);
    check_plate(gedp, "cut_result", RT_BOT_PLATE, 0, 1);
    check_plate(gedp, "patch_result", RT_BOT_PLATE_NOCOS, 0, 2, 0, 1);
    check_plate(gedp, "tree_result", RT_BOT_PLATE, 0, 1);
    check_plate(gedp, "shared_result", RT_BOT_PLATE, 0, 2, 0, 1);
    check_plate(gedp, "unshared_result", RT_BOT_PLATE_NOCOS, 0, 1);
    check_plate(gedp, "coincident_result", RT_BOT_PLATE, 0, 2);
    check_plate(gedp, "restored_result", RT_BOT_PLATE, 0, 2);
    check_plate(gedp, "cross_result", RT_BOT_PLATE, 0, 2);
    rt_db_internal merged = RT_DB_INTERNAL_INIT_ZERO;
    auto *layers = db_lookup(gedp->dbip, "merged_layers", LOOKUP_QUIET);
    if (!layers || rt_db_get_internal(&merged, layers, gedp->dbip, NULL) != ID_BOT)
	bu_exit(EXIT_FAILURE, "Cannot read merged plates\n");
    auto *bot = static_cast<rt_bot_internal *>(merged.idb_ptr);
    if (bot->mode != RT_BOT_PLATE || bot->orientation != RT_BOT_CCW ||
	    bot->num_faces != 4 || bot->num_vertices != 8 ||
	    bot->num_face_uvs != 4 || bot->num_face_normals != 4 ||
	    !EQUAL(bot->thickness[2], 0.25) || !BU_BITTEST(bot->face_mode, 3))
	bu_exit(EXIT_FAILURE, "Plate union lost geometry or face data\n");
    rt_db_free_internal(&merged);
    auto *group = db_lookup(gedp->dbip, "region_result", LOOKUP_QUIET);
    if (!group || db_search(NULL, DB_SEARCH_QUIET, "-type bot -type plate",
		1, &group, gedp->dbip, NULL, NULL, NULL) != 2)
	bu_exit(EXIT_FAILURE, "Expected both output regions to contain plate BoTs\n");
    check_plate(gedp, "nested_result", RT_BOT_PLATE, 0, 2, 0, 1);
    ged_close(gedp);
    return EXIT_SUCCESS;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
