/*                 G E D _ C O M M A N D . C P P
 * BRL-CAD
 *
 * Copyright (c) 2014-2026 United States Government as represented by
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
/** @file ged_command.cpp
 *
 * Simulate GED command.
 *
 */


#include "common.h"

#include "bu/arg.h"


struct simulate_args {
    const char *debug_mode;
    int steps;
    const char *plot_prefix;
    long resume;
    const char *output_file;
    int width;
    int height;
    int fps;
    const char *view_quat;
    const char *view_ae;
    const char *view_eye;
    const char *view_center;
    fastf_t view_size;
};

static const struct bu_arg_option simulate_options[] = {
    BU_ARG_VALUE(NULL, "debug", simulate_args, debug_mode, BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "mode",
	"Set debug mode (for example: aabb,contact,ray)"),
    BU_ARG_VALUE_VALIDATE(NULL, "steps", simulate_args, steps, BU_ARG_VALUE_INTEGER, bu_arg_positive_integer_validate, "count",
	"Run this many incremental steps"),
    BU_ARG_VALUE(NULL, "plot", simulate_args, plot_prefix, BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "prefix",
	"Write wireframe plot files with this prefix"),
    BU_ARG_COUNTING_FLAG(NULL, "resume", simulate_args, resume, BU_ARG_VALUE_LONG,
	"Resume from previously saved simulation state"),
    BU_ARG_VALUE("o", "output", simulate_args, output_file, BU_ARG_VALUE_FILE, BU_ARG_REQUIRED, "file",
	"Write an APNG, MJPEG AVI, or GIF animation based on the extension"),
    BU_ARG_VALUE_VALIDATE(NULL, "width", simulate_args, width, BU_ARG_VALUE_INTEGER, bu_arg_positive_integer_validate, "pixels",
	"Animation frame width"),
    BU_ARG_VALUE_VALIDATE(NULL, "height", simulate_args, height, BU_ARG_VALUE_INTEGER, bu_arg_positive_integer_validate, "pixels",
	"Animation frame height"),
    BU_ARG_VALUE_VALIDATE(NULL, "fps", simulate_args, fps, BU_ARG_VALUE_INTEGER, bu_arg_positive_integer_validate, "count",
	"Animation frames per second"),
    BU_ARG_VALUE(NULL, "view-quat", simulate_args, view_quat, BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "x,y,z,w",
	"Fixed camera quaternion"),
    BU_ARG_VALUE(NULL, "view-ae", simulate_args, view_ae, BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "az,el",
	"Fixed camera azimuth and elevation"),
    BU_ARG_VALUE(NULL, "view-eye", simulate_args, view_eye, BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "x,y,z",
	"Fixed eye position in model coordinates"),
    BU_ARG_VALUE(NULL, "view-center", simulate_args, view_center, BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "x,y,z",
	"Override view center in model coordinates"),
    BU_ARG_VALUE_VALIDATE(NULL, "view-size", simulate_args, view_size, BU_ARG_VALUE_NUMBER, bu_arg_nonnegative_number_validate, "size",
	"View size in mm"),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand simulate_operands[] = {
    BU_ARG_OPERAND("path", BU_ARG_VALUE_DB_PATH, 1, 1,
	"Root object path for the simulation", "ged.db_path"),
    BU_ARG_OPERAND_VALIDATE("duration", BU_ARG_VALUE_NUMBER, 1, 1,
	bu_arg_nonnegative_number_validate, "Simulation duration in seconds", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_schema simulate_schema = {
    "simulate", "Run a rigid-body simulation", simulate_options, simulate_operands,
    BU_ARG_PARSE_INTERSPERSED, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};


#ifndef HAVE_BULLET


#include "ged.h"


extern "C" int
ged_simulate_core(ged * const gedp, const int argc, const char ** const argv)
{
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    bu_vls_sprintf(gedp->ged_result_str,
		   "%s: This build of BRL-CAD was not compiled with Bullet support", argv[0]);

    return BRLCAD_ERROR;
}


#else


#include "simulation.hpp"
#include "sim_animate.hpp"
#include "utility.hpp"

#include "ged.h"

#include <iomanip>
#include <memory>
#include <sstream>
#include <vector>


namespace
{


static simulate::Simulation::DebugMode
get_debug_mode(const std::string &debug_mode_string)
{
    simulate::Simulation::DebugMode result = simulate::Simulation::debug_none;

    if (debug_mode_string.empty())
	return result;

    std::istringstream stream(debug_mode_string);

    while (!stream.eof()) {
	std::string value;
	std::getline(stream, value, ',');

	if (value == "aabb")
	    result = result | simulate::Simulation::debug_aabb;
	else if (value == "contact")
	    result = result | simulate::Simulation::debug_contact;
	else if (value == "ray")
	    result = result | simulate::Simulation::debug_ray;
	else
	    throw simulate::InvalidSimulationError("invalid debug mode");
    }

    return result;
}


/** Parse a whitespace- or comma-separated list of N doubles from @p s.
 *  Returns true on success. */
static bool
parse_doubles(const char *s, double *vals, int n)
{
    if (!s) return false;
    std::istringstream iss(s);
    /* Replace commas with spaces for uniform parsing */
    std::string tmp(s);
    for (size_t i = 0; i < tmp.size(); ++i)
	if (tmp[i] == ',') tmp[i] = ' ';
    iss.str(tmp);

    for (int i = 0; i < n; ++i) {
	if (!(iss >> vals[i]))
	    return false;
    }
    return true;
}


}


extern "C" int
ged_simulate_core(ged * const gedp, const int argc, const char ** const argv)
{
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_READ_ONLY(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    struct simulate_args args = {
	"", 1, "", 0, "", 1280, 720, 24, "", "", "", "", 0.0
    };
    std::vector<const char *> av(argv + 1, argv + argc);
    int opt_ret = bu_arg_schema_parse(&simulate_schema, &args,
	gedp->ged_result_str, (int)av.size(), av.data());
    if (opt_ret < 0 || av.size() - (size_t)opt_ret != 2) {
	char *help = bu_arg_schema_help(&simulate_schema, argv[0]);
	if (help) {
	    bu_vls_strcat(gedp->ged_result_str, help);
	    bu_free(help, "simulate native schema help");
	}
	return BRLCAD_ERROR;
    }
    const char *path_arg = av[(size_t)opt_ret];
    const char *duration_arg = av[(size_t)opt_ret + 1];

    /* ---------------------------------------------------------------- */
    /* Build animation options struct                                    */
    /* ---------------------------------------------------------------- */
    simulate::SimAnimOptions anim_opts;

    if (*args.output_file) {
	anim_opts.output_file = std::string(args.output_file);
	anim_opts.format = icv_anim_format_from_path(anim_opts.output_file.c_str());
	if (anim_opts.format == ICV_ANIM_UNKNOWN) {
	    bu_vls_sprintf(gedp->ged_result_str,
		    "simulate: animation output must use .png, .apng, .avi, .mjpg, or .gif\n");
	    return BRLCAD_ERROR;
	}
    }

    anim_opts.width = args.width;
    anim_opts.height = args.height;
    anim_opts.fps = args.fps;

    if (*args.view_quat) {
	double vals[4] = {0, 0, 0, 1};
	if (!parse_doubles(args.view_quat, vals, 4)) {
	    bu_vls_sprintf(gedp->ged_result_str,
			  "simulate: invalid --view-quat value '%s'; "
			  "expected x,y,z,w\n", args.view_quat);
	    return BRLCAD_ERROR;
	}
	anim_opts.has_view_quat = true;
	for (int i = 0; i < 4; ++i) anim_opts.view_quat[i] = vals[i];
    }

    if (*args.view_ae) {
	double vals[2] = {225.0, 35.0};
	if (!parse_doubles(args.view_ae, vals, 2)) {
	    bu_vls_sprintf(gedp->ged_result_str,
			  "simulate: invalid --view-ae value '%s'; "
			  "expected az,el\n", args.view_ae);
	    return BRLCAD_ERROR;
	}
	anim_opts.has_view_ae = true;
	anim_opts.view_ae[0] = vals[0];
	anim_opts.view_ae[1] = vals[1];
    }

    if (*args.view_eye) {
	double vals[3] = {0, 0, 0};
	if (!parse_doubles(args.view_eye, vals, 3)) {
	    bu_vls_sprintf(gedp->ged_result_str,
			  "simulate: invalid --view-eye value '%s'; "
			  "expected x,y,z\n", args.view_eye);
	    return BRLCAD_ERROR;
	}
	anim_opts.has_view_eye = true;
	for (int i = 0; i < 3; ++i) anim_opts.view_eye[i] = vals[i];
    }

    if (*args.view_center) {
	double vals[3] = {0, 0, 0};
	if (!parse_doubles(args.view_center, vals, 3)) {
	    bu_vls_sprintf(gedp->ged_result_str,
			  "simulate: invalid --view-center value '%s'; "
			  "expected x,y,z\n", args.view_center);
	    return BRLCAD_ERROR;
	}
	anim_opts.has_view_center = true;
	for (int i = 0; i < 3; ++i) anim_opts.view_center[i] = vals[i];
    }

    if (args.view_size > 0.0) {
	anim_opts.has_view_size = true;
	anim_opts.view_size = args.view_size;
    }

    /* ---------------------------------------------------------------- */
    /* Simulation loop                                                   */
    /* ---------------------------------------------------------------- */

    try {
	const simulate::Simulation::DebugMode debug_mode =
	get_debug_mode(args.debug_mode);

	fastf_t seconds = 0.0;
	if (!bu_arg_number_from_str(NULL, &seconds, duration_arg))
	    throw simulate::InvalidSimulationError("invalid value for 'seconds'");

	db_full_path path;
	const simulate::AutoPtr<db_full_path, db_free_full_path> autofree_path(&path);
	db_full_path_init(&path);

	if (db_string_to_path(&path, gedp->dbip, path_arg))
	    throw simulate::InvalidSimulationError("invalid path");

	/* Set up animation state if an output file was requested */
	std::unique_ptr<simulate::SimAnimState> anim_state;
	if (!anim_opts.output_file.empty()) {
	    anim_state.reset(new simulate::SimAnimState(anim_opts, gedp,
					       std::string(path_arg)));
	}

	simulate::Simulation simulation(*gedp->dbip, path, args.resume != 0);

	const fastf_t step_seconds = seconds / args.steps;

	for (int i = 0; i < args.steps; ++i) {
	    simulation.step(step_seconds, debug_mode);
	    simulation.saveState();

	    if (*args.plot_prefix) {
		std::ostringstream fname;
		fname << args.plot_prefix << "_"
		      << std::setfill('0') << std::setw(4) << (i + 1)
		      << ".pl";
		simulation.writePlotFile(fname.str());
	    }

	    if (anim_state) {
		if (anim_state->renderFrame(i + 1) != BRLCAD_OK) {
		    bu_vls_sprintf(gedp->ged_result_str,
			    "simulate: frame %d render failed\n", i + 1);
		    return BRLCAD_ERROR;
		}
	    }
	}

	if (anim_state) {
	    if (anim_state->encodeAnimation() != BRLCAD_OK) {
		bu_vls_sprintf(gedp->ged_result_str,
			"simulate: failed to encode animation '%s'\n",
			anim_opts.output_file.c_str());
		return BRLCAD_ERROR;
	    }
	}

    } catch (const simulate::InvalidSimulationError &exception) {
	bu_vls_sprintf(gedp->ged_result_str, "%s", exception.what());
	return BRLCAD_ERROR;
    }

    return BRLCAD_OK;
}

#endif

#include "../include/plugin.h"

#define GED_SIMULATE_COMMANDS(N, NID) \
    N(simulate, ged_simulate_core, GED_CMD_DEFAULT, &simulate_schema)

GED_DECLARE_COMMAND_SET_WITH_NATIVE_SCHEMA(GED_SIMULATE_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST_WITH_NATIVE_SCHEMA("libged_simulate", 1, GED_SIMULATE_COMMANDS)

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
