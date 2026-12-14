/*                    I N T E R I O R . C P P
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
/** @file libged/interior/interior.cpp
 *
 * The interior command: build a BoT of the empty space that encloses a
 * point within an object, such as the air in a vehicle compartment.
 */

#include "common.h"

#include "bu/opt.h"
#include "bu/units.h"
#include "bu/vls.h"
#include "analyze/interior.h"
#include "rt/geom.h"
#include "wdb.h"

#include "../ged_private.h"


static const char *USAGE = "Usage: interior [options] object x y z output";
static const char *PURPOSE =
    "Create a BoT solid named output from the enclosed empty space of object "
    "around the point (x, y, z).  Windows and other openings are capped where "
    "they are narrowest, and the space does not grow through gaps narrower "
    "than the gap size.  Lengths and the point are in local units.";


static void
print_help(struct bu_vls *out, const struct bu_opt_desc *descs)
{
    bu_vls_printf(out, "%s\n\n%s\n", USAGE, PURPOSE);
    char *option_help = bu_opt_describe(descs, NULL);
    if (option_help) {
	bu_vls_printf(out, "\nOptions:\n%s", option_help);
	bu_free(option_help, "interior option help");
    }
}


/* Explain a failed analysis in local units. */
static void
report_failure(struct bu_vls *out, enum analyze_interior_status status,
	const struct analyze_interior_result &result, const char *object,
	double base2local, const char *unit_name)
{
    switch (status) {
	case ANALYZE_INTERIOR_INVALID_INPUT:
	    bu_vls_printf(out, "invalid option values\n");
	    break;
	case ANALYZE_INTERIOR_PREP_FAILED:
	    bu_vls_printf(out, "unable to prepare %s for raytracing\n", object);
	    break;
	case ANALYZE_INTERIOR_SEED_OUTSIDE:
	    bu_vls_printf(out, "the point lies outside the bounds of %s\n",
		    object);
	    break;
	case ANALYZE_INTERIOR_SEED_SOLID:
	    if (result.seed_region)
		bu_vls_printf(out, "the point lies within the material of %s\n",
			result.seed_region);
	    else
		bu_vls_printf(out, "the point lies in a gap narrower than the "
			"%g %s voxels; try a smaller voxel size (-s)\n",
			result.voxel_size * base2local, unit_name);
	    break;
	case ANALYZE_INTERIOR_ESCAPED:
	    bu_vls_printf(out, "the space around the point is not enclosed: "
		    "%.0f%% of the rays from it escape %s; move the point "
		    "further inside or raise the escape limit (-e)\n",
		    100.0 * result.escape, object);
	    break;
	case ANALYZE_INTERIOR_MEMORY_LIMIT:
	    bu_vls_printf(out, "the voxel grid would be too large or could "
		    "not be allocated; try a larger voxel size (-s) or raise the "
		    "voxel limit (-n)\n");
	    break;
	case ANALYZE_INTERIOR_NO_VOLUME:
	    bu_vls_printf(out, "no enclosed space around the point is wider than "
		    "the %g %s gap size or wide enough to represent with %g %s "
		    "voxels; try a smaller gap (-g) or voxel size (-s)\n",
		    result.gap_size * base2local, unit_name,
		    result.voxel_size * base2local, unit_name);
	    break;
	case ANALYZE_INTERIOR_OK:
	    break;
    }
}


extern "C" int
ged_interior_core(struct ged *gedp, int argc, const char *argv[])
{
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);
    bu_vls_trunc(gedp->ged_result_str, 0);

    struct analyze_interior_params params = ANALYZE_INTERIOR_PARAMS_DEFAULT;
    int help = 0;
    fastf_t gap = 0.0;
    fastf_t voxel = 0.0;
    long max_voxels = long(params.max_voxels);

    struct bu_opt_desc descs[10];
    BU_OPT(descs[0], "h", "help", "", NULL, &help, "Print help");
    BU_OPT(descs[1], "g", "gap", "size", &bu_opt_fastf_t, &gap,
	    "Widest gap, hole, or seam to close (default: two voxels)");
    BU_OPT(descs[2], "e", "escape", "fraction", &bu_opt_fastf_t,
	    &params.max_escape,
	    "Largest fraction of rays escaping from enclosed space (default: "
	    CPP_XSTR(ANALYZE_INTERIOR_DEFAULT_MAX_ESCAPE) ")");
    BU_OPT(descs[3], "s", "voxel-size", "size", &bu_opt_fastf_t, &voxel,
	    "Voxel edge length (default: smallest within the voxel limit)");
    BU_OPT(descs[4], "n", "max-voxels", "count", &bu_opt_long,
	    &max_voxels, "Voxel limit (default: "
	    CPP_XSTR(ANALYZE_INTERIOR_DEFAULT_MAX_VOXELS) ")");
    BU_OPT(descs[5], "S", "samples", "n", &bu_opt_int, &params.samples,
	    "Rays per voxel edge along each axis (default: "
	    CPP_XSTR(ANALYZE_INTERIOR_DEFAULT_SAMPLES) ")");
    BU_OPT(descs[6], "m", "smooth", "passes", &bu_opt_int,
	    &params.smoothing, "Smoothing passes, 0 for voxel faces (default: "
	    CPP_XSTR(ANALYZE_INTERIOR_DEFAULT_SMOOTHING) ")");
    BU_OPT(descs[7], "a", "air", "", NULL, &params.use_air,
	    "Treat air regions as obstacles");
    BU_OPT(descs[8], "v", "verbose", "", NULL, &params.verbosity,
	    "Report progress");
    BU_OPT_NULL(descs[9]);

    const int positional = bu_opt_parse(gedp->ged_result_str, size_t(argc - 1),
	    argv + 1, descs);
    if (positional < 0)
	return BRLCAD_ERROR;
    if (help || positional != 5) {
	print_help(gedp->ged_result_str, descs);
	return help ? GED_HELP : BRLCAD_ERROR;
    }
    const char *object = argv[1];
    const char *output = argv[5];

    point_t seed;
    for (int axis = 0; axis < 3; axis++) {
	double coordinate = 0.0;
	if (!bu_opt_scan_double(argv[2 + axis], &coordinate, NULL)) {
	    bu_vls_printf(gedp->ged_result_str, "invalid coordinate: %s\n",
		    argv[2 + axis]);
	    return BRLCAD_ERROR;
	}
	seed[axis] = coordinate * gedp->dbip->dbi_local2base;
    }
    if (max_voxels <= 0) {
	bu_vls_printf(gedp->ged_result_str, "invalid voxel limit: %ld\n",
		max_voxels);
	return BRLCAD_ERROR;
    }
    params.max_voxels = size_t(max_voxels);
    params.gap_size = gap * gedp->dbip->dbi_local2base;
    params.voxel_size = voxel * gedp->dbip->dbi_local2base;

    if (db_lookup(gedp->dbip, object, LOOKUP_QUIET) == RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s does not exist\n", object);
	return BRLCAD_ERROR;
    }
    if (db_lookup(gedp->dbip, output, LOOKUP_QUIET) != RT_DIR_NULL) {
	bu_vls_printf(gedp->ged_result_str, "%s already exists\n", output);
	return BRLCAD_ERROR;
    }

    /* Report in local units, or in millimeters when they have no name. */
    double base2local = gedp->dbip->dbi_base2local;
    const char *unit_name = bu_units_string(gedp->dbip->dbi_local2base);
    if (!unit_name) {
	unit_name = "mm";
	base2local = 1.0;
    }

    struct analyze_interior_result result = ANALYZE_INTERIOR_RESULT_INIT;
    const enum analyze_interior_status status = analyze_interior(&result,
	    object, gedp->dbip, seed, &params);
    if (status != ANALYZE_INTERIOR_OK) {
	report_failure(gedp->ged_result_str, status, result, object,
		base2local, unit_name);
	analyze_interior_result_free(&result);
	return BRLCAD_ERROR;
    }

    struct rt_wdb *wdbp = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    if (mk_bot(wdbp, output, RT_BOT_SOLID, RT_BOT_CCW, 0, result.num_vertices,
		result.num_faces, reinterpret_cast<fastf_t *>(result.vertices),
		result.faces, NULL, NULL)) {
	bu_vls_printf(gedp->ged_result_str, "unable to write %s\n", output);
	analyze_interior_result_free(&result);
	return BRLCAD_ERROR;
    }

    bu_vls_printf(gedp->ged_result_str, "%s: %g %s^3 in %zu triangles from "
	    "%g %s voxels", output,
	    result.volume * base2local * base2local * base2local, unit_name,
	    result.num_faces, result.voxel_size * base2local, unit_name);
    if (result.opening > 0.0)
	bu_vls_printf(gedp->ged_result_str, "; widest opening capped is about "
		"%g %s wide near (%g %g %g)\n", result.opening * base2local,
		unit_name, result.opening_point[X] * base2local,
		result.opening_point[Y] * base2local,
		result.opening_point[Z] * base2local);
    else
	bu_vls_printf(gedp->ged_result_str, "; the space is sealed\n");

    analyze_interior_result_free(&result);
    return BRLCAD_OK;
}


#include "../include/plugin.h"

#define GED_INTERIOR_COMMANDS(X, XID) \
    X(interior, ged_interior_core, GED_CMD_DEFAULT) \

GED_DECLARE_COMMAND_SET(GED_INTERIOR_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST("libged_interior", 1, GED_INTERIOR_COMMANDS)

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
