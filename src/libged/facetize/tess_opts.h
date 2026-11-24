/*                  T E S S _ O P T S . H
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
/** @file tess_opts.h
 *
 * Logic for parsing tessellation options.  Used by both libged
 * command and subcommand, so contained in this header for easy
 * reuse.
 *
 */

#ifndef TESS_OPTS_H
#define TESS_OPTS_H

#include "common.h"

#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "vmath.h"
#include "bu/arg.h"
#include "bu/vls.h"
#include "bn/tol.h"
#include "bg/defines.h"
#include "bg/spsr.h"
#include "analyze/contour.h"
#include "raytrace.h"

class method_options_t {
    public:

	method_options_t();
	~method_options_t();

	std::vector<std::string> methods;
	std::map<std::string, std::map<std::string,std::string>> options_map;
	// Most of the method options need to be passed through to the subprocess,
	// but the time each method is allowed to process is ultimately managed by
	// the parent command.  Some methods may be able to respect a time limit,
	// but for those that cannot the subprocess may need to be killed.
	std::map<std::string, int> max_time;
	int plate_max_time;

	// Routine to assemble an argument from an option_map entry.
	// May supplement information found there with info from a
	// .g database instance, if supplied.  Info in options_map
	// will take precedence
	std::string method_optstr(std::string &method, struct db_i *dbip);
};

inline const std::vector<std::string> &
tess_default_methods()
{
    static const std::vector<std::string> methods = {"NMG", "MDC", "SPSR"};
    return methods;
}

inline const struct bu_arg_parameter_group *
tess_method_parameter_groups()
{
    static const struct bu_arg_parameter nmg_parameters[] = {
	BU_ARG_PARAMETER("max_time", "seconds",
	    "Maximum overall object-conversion time", BU_ARG_VALUE_INTEGER,
	    "30", BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("plate_max_time", "seconds",
	    "Maximum plate-mode-to-volume conversion time", BU_ARG_VALUE_INTEGER,
	    "1200", BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("nmg_debug", "flags", "NMG hexadecimal debug flags",
	    BU_ARG_VALUE_HEX_LONG, "0", BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("tol_abs", "length", "Absolute distance tolerance",
	    BU_ARG_VALUE_NUMBER, "0", BU_ARG_NUMBER_RANGE_INIT(1, 0.0, 0, 0.0)),
	BU_ARG_PARAMETER("tol_norm", "value", "Normal tolerance",
	    BU_ARG_VALUE_NUMBER, "0", BU_ARG_NUMBER_RANGE_INIT(1, 0.0, 0, 0.0)),
	BU_ARG_PARAMETER("tol_rel", "fraction", "Relative distance tolerance",
	    BU_ARG_VALUE_NUMBER, "0.01", BU_ARG_NUMBER_RANGE_INIT(1, 0.0, 0, 0.0)),
	BU_ARG_PARAMETER_NULL
    };
    static const struct bu_arg_parameter mdc_parameters[] = {
	BU_ARG_PARAMETER("feature_size", "length",
	    "Maximum finest-cell edge length; zero selects an automatic size",
	    BU_ARG_VALUE_NUMBER, "0",
	    BU_ARG_NUMBER_RANGE_INIT(1, 0.0, 0, 0.0)),
	BU_ARG_PARAMETER("max_rays", "count",
	    "Ray-budget ceiling; zero selects automatic resource limits",
	    BU_ARG_VALUE_LONG, "0", BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("minimum_free_mem", "bytes",
	    "Stop before free memory falls below this amount", BU_ARG_VALUE_LONG,
	    "system default", BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("min_depth", "depth", "Minimum power-of-two grid depth",
	    BU_ARG_VALUE_INTEGER, "library default",
	    BU_ARG_INTEGER_RANGE_INIT(1, 1, 1, ANALYZE_MDC_MAX_DEPTH)),
	BU_ARG_PARAMETER("max_depth", "depth", "Maximum power-of-two grid depth",
	    BU_ARG_VALUE_INTEGER, "library default",
	    BU_ARG_INTEGER_RANGE_INIT(1, 1, 1, ANALYZE_MDC_MAX_DEPTH)),
	BU_ARG_PARAMETER("max_time", "seconds",
	    "Maximum run time; zero is unlimited", BU_ARG_VALUE_INTEGER,
	    "library default", BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("verbosity", "level",
	    "Emit diagnostics when non-zero", BU_ARG_VALUE_INTEGER, "0",
	    BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER_NULL
    };
    static const struct bu_arg_parameter spsr_parameters[] = {
	BU_ARG_PARAMETER("feature_scale", "fraction",
	    "Fraction of average thickness used as the target feature size",
	    BU_ARG_VALUE_NUMBER, "0.15",
	    BU_ARG_NUMBER_RANGE_INIT(1, 0.0, 0, 0.0)),
	BU_ARG_PARAMETER("feature_size", "length",
	    "Explicit sampling feature length; overrides feature_scale",
	    BU_ARG_VALUE_NUMBER, "0",
	    BU_ARG_NUMBER_RANGE_INIT(1, 0.0, 0, 0.0)),
	BU_ARG_PARAMETER("d_feature_size", "length",
	    "Initial decimation feature length", BU_ARG_VALUE_NUMBER,
	    "1.5 times feature_size", BU_ARG_NUMBER_RANGE_INIT(1, 0.0, 0, 0.0)),
	BU_ARG_PARAMETER("max_sample_time", "seconds",
	    "Maximum point-sampling time", BU_ARG_VALUE_INTEGER, "30",
	    BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("max_pnts", "count", "Maximum sampled point count",
	    BU_ARG_VALUE_INTEGER, "200000",
	    BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("depth", "depth", "Maximum reconstruction depth",
	    BU_ARG_VALUE_INTEGER, "8", BU_ARG_INTEGER_RANGE_INIT(1, 1, 0, 0)),
	BU_ARG_PARAMETER("interpolate", "weight",
	    "Interpolation weight; lower values produce smoother meshes",
	    BU_ARG_VALUE_NUMBER, "2.0",
	    BU_ARG_NUMBER_RANGE_INIT(1, 0.0, 0, 0.0)),
	BU_ARG_PARAMETER("max_time", "seconds",
	    "Maximum overall object-conversion time", BU_ARG_VALUE_INTEGER,
	    "600", BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("refinement_passes", "count",
	    "Maximum adaptive source-refinement passes", BU_ARG_VALUE_INTEGER,
	    "library default", BU_ARG_INTEGER_RANGE_INIT(1, 0, 0, 0)),
	BU_ARG_PARAMETER("samples_per_node", "count",
	    "Samples assigned to a cell before refinement", BU_ARG_VALUE_NUMBER,
	    "1.5", BU_ARG_NUMBER_RANGE_INIT(1, 0.0, 0, 0.0)),
	BU_ARG_PARAMETER_NULL
    };
    static const struct bu_arg_parameter_group groups[] = {
	BU_ARG_PARAMETER_GROUP("method-opts", "NMG",
	    "N-Manifold Geometry tessellation", nmg_parameters),
	BU_ARG_PARAMETER_GROUP("method-opts", "MDC",
	    "Ray-driven Manifold Dual Contouring", mdc_parameters),
	BU_ARG_PARAMETER_GROUP("method-opts", "SPSR",
	    "Screened Poisson Surface Reconstruction", spsr_parameters),
	BU_ARG_PARAMETER_GROUP_NULL
    };

    return groups;
}

inline std::string
tess_method_parameter_help(const char *name, size_t limit, bool heading)
{
    const struct bu_arg_parameter_group *groups = tess_method_parameter_groups();

    for (size_t gi = 0; groups[gi].option; gi++) {
	if (!BU_STR_EQUAL(groups[gi].name, name))
	    continue;
	std::string help;
	if (heading) {
	    help.append(groups[gi].name);
	    help.append(" method settings:\n");
	}
	for (size_t pi = 0; groups[gi].parameters[pi].name && pi < limit; pi++) {
	    const struct bu_arg_parameter &parameter = groups[gi].parameters[pi];
	    help.append(parameter.name);
	    help.append(" - ");
	    help.append(parameter.help ? parameter.help : "");
	    if (!BU_STR_EMPTY(parameter.default_value)) {
		help.append(" (default: ");
		help.append(parameter.default_value);
		help.append(")");
	    }
	    help.append("\n");
	}
	return help;
    }
    return std::string();
}


int tess_active_methods_from_str(struct bu_vls *msg, const char *arg, void *storage);
int tess_method_opts_from_str(struct bu_vls *msg, const char *arg, void *storage);

class method_opts {
    public:
	virtual std::string about_method() = 0;
	virtual std::string print_options_help() = 0;
	virtual int set_var(const std::string &key, const std::string &val) = 0;
	virtual void sync(method_options_t &mopts) = 0;
};

class sample_opts : public method_opts {
    public:
	std::string about_method() override { return std::string(""); }
	std::string print_options_help() override;
	int set_var(const std::string &key, const std::string &val) override;
	void sync(method_options_t &) override {};
	void sync(sample_opts &o);
	bool equals(sample_opts &other);

	fastf_t feature_scale = 0.15; // Percentage of the average thickness observed by the raytracer to use for a targeted feature size with sampling based methods.
	fastf_t feature_size = 0.0; // Explicit feature length to try for sampling based methods - overrides feature-scale.
	fastf_t d_feature_size = 0.0; // Initial feature length to try for decimation in sampling based methods.  By default, this value is set to 1.5x the feature size.
	int max_sample_time = 30;
	int max_pnts = 200000;

	// Implementation variables
	double obj_bbox_vol;
	double pnts_bbox_vol;
	fastf_t target_feature_size;
	fastf_t avg_thickness;
};

class nmg_opts : public method_opts {
    public:
	std::string about_method() override;
	std::string print_options_help() override;
	int set_var(const std::string &key, const std::string &val) override;
	void sync(method_options_t &mopts) override;

	struct bn_tol tol = BN_TOL_INIT_TOL;
	struct bg_tess_tol ttol = BG_TESS_TOL_INIT_TOL;
	long nmg_debug = 0;
	int max_time = 30;
	int plate_max_time = 1200;
};

class mdc_opts : public method_opts {
    public:
	std::string about_method() override;
	std::string print_options_help() override;
	int set_var(const std::string &key, const std::string &val) override;
	void sync(method_options_t &mopts) override;

	fastf_t feature_size = 0.0;
	long max_rays = ANALYZE_MDC_DEFAULT_MAX_RAYS;
	long minimum_free_mem = ANALYZE_MDC_DEFAULT_MINIMUM_FREE_MEM;
	int min_depth = ANALYZE_MDC_DEFAULT_MIN_DEPTH;
	int max_depth = ANALYZE_MDC_DEFAULT_MAX_DEPTH;
	int max_time = ANALYZE_MDC_DEFAULT_MAX_TIME;
	int verbosity = 0;
	std::string invalid_option;
};


class spsr_opts : public sample_opts {
    public:
	std::string about_method() override;
	std::string print_options_help() override;
	int set_var(const std::string &key, const std::string &val) override;
	void sync(method_options_t &mopts) override;
	void sync(sample_opts &sopts);

	struct bg_3d_spsr_opts s_opts = BG_3D_SPSR_OPTS_DEFAULT;
	int refinement_passes = BG_3D_SPSR_DEFAULT_REFINEMENT_PASSES;
	int max_time = 600;
};


#if defined(TESS_OPTS_IMPLEMENTATION)

#include "bu/arg.h"

method_options_t::method_options_t()
{
    nmg_opts n;
    mdc_opts mdc;
    spsr_opts s;

    max_time[std::string("NMG")] = n.max_time;
    max_time[std::string("MDC")] = mdc.max_time;
    max_time[std::string("SPSR")] = s.max_time;
    plate_max_time = n.plate_max_time;
}

method_options_t::~method_options_t()
{
}

std::string
method_options_t::method_optstr(std::string &method, struct db_i *dbip)
{
    if (!method.length())
	return std::string("");
    if (options_map.find(method) == options_map.end() || options_map[method].size() == 0)
	if (method != std::string("NMG"))
	    return method;

    std::string moptstr = method;
    std::map<std::string,std::string>::iterator m_it;
    for (m_it = options_map[method].begin(); m_it != options_map[method].end(); m_it++) {
	std::string kvalstr = std::string(" ") + m_it->first + std::string("=") + m_it->second;
	moptstr.append(kvalstr);
    }

    if (method == std::string("NMG")) {
	// There are a few settings we want to make sure are passed to automatically
	// generated NMG method options if the user hasn't specifically overridden them
	if (options_map[method].find(std::string("nmg_debug")) == options_map[method].end()) {
	    struct bu_vls debug_str = BU_VLS_INIT_ZERO;
	    bu_vls_sprintf(&debug_str, "0x%08lx", (unsigned long)nmg_debug);
	    std::string kvalstr = std::string(" nmg_debug=") + std::string(bu_vls_cstr(&debug_str));
	    moptstr.append(kvalstr);
	}
	if (dbip) {
	    struct rt_wdb *wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_DEFAULT);
	    if (options_map[method].find(std::string("tol_abs")) == options_map[method].end()) {
		struct bu_vls val_str = BU_VLS_INIT_ZERO;
		bu_vls_sprintf(&val_str, "%0.17f", wdbp->wdb_ttol.abs);
		std::string kvalstr = std::string(" tol_abs=") + std::string(bu_vls_cstr(&val_str));
		moptstr.append(kvalstr);
	    }
	    if (options_map[method].find(std::string("tol_rel")) == options_map[method].end()) {
		struct bu_vls val_str = BU_VLS_INIT_ZERO;
		bu_vls_sprintf(&val_str, "%0.17f", wdbp->wdb_ttol.rel);
		std::string kvalstr = std::string(" tol_rel=") + std::string(bu_vls_cstr(&val_str));
		moptstr.append(kvalstr);
	    }
	    if (options_map[method].find(std::string("tol_norm")) == options_map[method].end()) {
		struct bu_vls val_str = BU_VLS_INIT_ZERO;
		bu_vls_sprintf(&val_str, "%0.17f", wdbp->wdb_ttol.norm);
		std::string kvalstr = std::string(" tol_norm=") + std::string(bu_vls_cstr(&val_str));
		moptstr.append(kvalstr);
	    }
	}
    }

    return moptstr;
}

int
tess_active_methods_from_str(struct bu_vls *msg, const char *arg, void *storage)
{
    std::vector<std::string> methods;
    std::stringstream astream(arg ? arg : "");
    std::string method;

    if (!arg || !arg[0]) {
	if (msg)
	    bu_vls_strcat(msg, "--methods requires one or more comma-separated methods\n");
	return -1;
    }
    while (std::getline(astream, method, ',')) {
	if (method.empty()) {
	    if (msg)
		bu_vls_strcat(msg, "--methods does not allow an empty method name\n");
	    return -1;
	}
	methods.push_back(method);
    }
    if (storage) {
	method_options_t *m = *((method_options_t **)storage);
	if (!m)
	    return -1;
	m->methods.insert(m->methods.end(), methods.begin(), methods.end());
    }
    return 0;
}

int
tess_method_opts_from_str(struct bu_vls *msg, const char *arg, void *storage)
{
    std::stringstream astream(arg ? arg : "");
    std::vector<std::string> words;
    std::vector<std::pair<std::string, std::string>> settings;
    std::string word;

    while (astream >> word)
	words.push_back(word);
    if (words.size() < 2) {
	if (msg)
	    bu_vls_strcat(msg, "--method-opts requires METHOD followed by one or more key=value settings\n");
	return -1;
    }
    for (size_t i = 1; i < words.size(); i++) {
	const std::string &setting = words[i];
	std::string::size_type equal = setting.find('=');
	if (equal == std::string::npos || equal == 0 || setting.find('=', equal + 1) != std::string::npos) {
	    if (msg)
		bu_vls_printf(msg, "invalid --method-opts setting: %s\n", setting.c_str());
	    return -1;
	}
	settings.push_back(std::make_pair(setting.substr(0, equal), setting.substr(equal + 1)));
    }
    nmg_opts nmg;
    mdc_opts mdc;
    spsr_opts spsr;
    method_opts *validator = NULL;
    if (words[0] == "NMG")
	validator = &nmg;
    else if (words[0] == "MDC")
	validator = &mdc;
    else if (words[0] == "SPSR")
	validator = &spsr;
    if (!validator) {
	if (msg)
	    bu_vls_printf(msg, "unknown facetize method: %s\n", words[0].c_str());
	return -1;
    }
    for (const auto &setting : settings) {
	if (validator->set_var(setting.first, setting.second) != BRLCAD_OK) {
	    if (msg)
		bu_vls_printf(msg, "invalid %s parameter: %s=%s\n",
		    words[0].c_str(), setting.first.c_str(),
		    setting.second.c_str());
	    return -1;
	}
    }
    if (storage) {
	method_options_t *m = *((method_options_t **)storage);
	if (!m)
	    return -1;
	for (const auto &setting : settings) {
	    m->options_map[words[0]][setting.first] = setting.second;
	    if (setting.first == "max_time") {
		int max_time = 0;
		if (bu_arg_integer_from_str(NULL, &max_time, setting.second.c_str(), 0))
		    m->max_time[words[0]] = max_time;
	    }
	    if (setting.first == "plate_max_time") {
		int max_time = 0;
		if (bu_arg_integer_from_str(NULL, &max_time, setting.second.c_str(), 0))
		    m->plate_max_time = max_time;
	    }
	}
    }
    return 0;
}

std::string
sample_opts::print_options_help()
{
    return tess_method_parameter_help("SPSR", 5, false);
}

int
sample_opts::set_var(const std::string &key, const std::string &val)
{
    if (key.empty())
	return BRLCAD_ERROR;

    if (key == "feature_scale" || key == "feature_size" ||
	key == "d_feature_size") {
	fastf_t parsed = 0.0;
	if ((!val.empty() &&
		!bu_arg_number_from_str(NULL, &parsed, val.c_str())) ||
		parsed < 0.0)
	    return BRLCAD_ERROR;
	if (key == "feature_scale")
	    feature_scale = parsed;
	else if (key == "feature_size")
	    feature_size = parsed;
	else
	    d_feature_size = parsed;
	return BRLCAD_OK;
    }

    if (key == "max_sample_time" || key == "max_pnts") {
	int parsed = 0;
	if ((!val.empty() &&
		!bu_arg_integer_from_str(NULL, &parsed, val.c_str(), 0)) ||
		parsed < 0)
	    return BRLCAD_ERROR;
	if (key == "max_sample_time")
	    max_sample_time = parsed;
	else
	    max_pnts = parsed;
	return BRLCAD_OK;
    }

    return BRLCAD_ERROR;
}

void
sample_opts::sync(sample_opts &o)
{
    feature_scale = o.feature_scale;
    feature_size = o.feature_size;
    d_feature_size = o.d_feature_size;
    max_sample_time = o.max_sample_time;
    max_pnts = o.max_pnts;
    obj_bbox_vol = o.obj_bbox_vol;
    pnts_bbox_vol = o.pnts_bbox_vol;
    target_feature_size = o.target_feature_size;
    avg_thickness = o.avg_thickness;
}

bool
sample_opts::equals(sample_opts &o)
{
    if (!NEAR_EQUAL(feature_scale, o.feature_scale, VUNITIZE_TOL))
	return false;
    if (!NEAR_EQUAL(feature_size, o.feature_size, VUNITIZE_TOL))
	return false;
    if (!NEAR_EQUAL(d_feature_size, o.d_feature_size, VUNITIZE_TOL))
	return false;
    if (max_sample_time != o.max_sample_time)
	return false;
    if (max_pnts != o.max_pnts)
	return false;

    return true;
}

std::string
mdc_opts::about_method()
{
    return std::string("Ray-driven Manifold Dual Contouring\n");
}

std::string
mdc_opts::print_options_help()
{
    return tess_method_parameter_help("MDC", SIZE_MAX, true);
}

int
mdc_opts::set_var(const std::string &key, const std::string &val)
{
    if (key.empty())
	return BRLCAD_ERROR;

    if (key == "feature_size") {
	fastf_t parsed = 0.0;
	if ((!val.empty() &&
		!bu_arg_number_from_str(NULL, &parsed, val.c_str())) ||
		parsed < 0.0)
	    return BRLCAD_ERROR;
	feature_size = parsed;
	return BRLCAD_OK;
    }

    if (key == "max_rays" || key == "minimum_free_mem") {
	long parsed = 0;
	if ((!val.empty() &&
		!bu_arg_long_from_str(NULL, &parsed, val.c_str(), 0)) ||
		parsed < 0)
	    return BRLCAD_ERROR;
	if (key == "max_rays")
	    max_rays = parsed;
	else
	    minimum_free_mem = parsed;
	return BRLCAD_OK;
    }

    int parsed = 0;
    if (!val.empty() && !bu_arg_integer_from_str(NULL, &parsed, val.c_str(), 0))
	return BRLCAD_ERROR;
    if (key == "min_depth") {
	if (parsed < 1 || parsed > ANALYZE_MDC_MAX_DEPTH)
	    return BRLCAD_ERROR;
	min_depth = parsed;
	return BRLCAD_OK;
    }
    if (key == "max_depth") {
	if (parsed < 1 || parsed > ANALYZE_MDC_MAX_DEPTH)
	    return BRLCAD_ERROR;
	max_depth = parsed;
	return BRLCAD_OK;
    }
    if (key == "max_time") {
	if (parsed < 0)
	    return BRLCAD_ERROR;
	max_time = parsed;
	return BRLCAD_OK;
    }
    if (key == "verbosity") {
	if (parsed < 0)
	    return BRLCAD_ERROR;
	verbosity = parsed;
	return BRLCAD_OK;
    }

    return BRLCAD_ERROR;
}

void
mdc_opts::sync(method_options_t &options)
{
    invalid_option.clear();
    auto method = options.options_map.find("MDC");
    if (method == options.options_map.end())
	return;

    for (const auto &option : method->second) {
	if (set_var(option.first, option.second) != BRLCAD_OK) {
	    invalid_option = option.first + "=" + option.second;
	    return;
	}
    }
}

std::string
nmg_opts::about_method()
{
    std::string msg = "N-Manifold Geometry (NMG) Method\n";
    return msg;
}

std::string
nmg_opts::print_options_help()
{
    return tess_method_parameter_help("NMG", SIZE_MAX, true);
}

int
nmg_opts::set_var(const std::string &key, const std::string &val)
{
    if (key.length() == 0)
	return BRLCAD_ERROR;

    if (key == std::string("tol_rel")) {
	if (!val.length()) {
	    ttol.rel = 0.0;
	    return BRLCAD_OK;
	}
	if (!bu_arg_number_from_str(NULL, &ttol.rel, val.c_str()))
	    return BRLCAD_ERROR;
	if (ttol.rel < 0.0)
	    return BRLCAD_ERROR;
	return BRLCAD_OK;
    }
    if (key == std::string("tol_abs")) {
	if (!val.length()) {
	    ttol.abs = 0.0;
	    return BRLCAD_OK;
	}
	if (!bu_arg_number_from_str(NULL, &ttol.abs, val.c_str()))
	    return BRLCAD_ERROR;
	if (ttol.abs < 0.0)
	    return BRLCAD_ERROR;
	return BRLCAD_OK;
    }
    if (key == std::string("tol_norm")) {
	if (!val.length()) {
	    ttol.norm = 0.0;
	    return BRLCAD_OK;
	}
	if (!bu_arg_number_from_str(NULL, &ttol.norm, val.c_str()))
	    return BRLCAD_ERROR;
	if (ttol.norm < 0.0)
	    return BRLCAD_ERROR;
	return BRLCAD_OK;
    }
    if (key == std::string("nmg_debug")) {
	if (!val.length()) {
	    nmg_debug = 0;
	    return BRLCAD_OK;
	}
	long ndebug = 0;
	if (!bu_arg_long_from_str(NULL, &ndebug, val.c_str(), 0))
	    return BRLCAD_ERROR;
	if (ndebug < 0)
	    return BRLCAD_ERROR;
	nmg_debug = ndebug;
	return BRLCAD_OK;
    }

    if (key == std::string("max_time")) {
	if (!val.length()) {
	    max_time = 0;
	    return BRLCAD_OK;
	}
	if (!bu_arg_integer_from_str(NULL, &max_time, val.c_str(), 0))
	    return BRLCAD_ERROR;
	if (max_time < 0)
	    return BRLCAD_ERROR;
	return BRLCAD_OK;
    }

    if (key == std::string("plate_max_time")) {
	if (!val.length()) {
	    plate_max_time = 0;
	    return BRLCAD_OK;
	}
	if (!bu_arg_integer_from_str(NULL, &plate_max_time, val.c_str(), 0))
	    return BRLCAD_ERROR;
	if (plate_max_time < 0)
	    return BRLCAD_ERROR;
	return BRLCAD_OK;
    }

    return BRLCAD_ERROR;
}

void
nmg_opts::sync(method_options_t &o)
{
    std::map<std::string, std::map<std::string,std::string>>::iterator o_it;
    o_it = o.options_map.find(std::string("NMG"));
    if (o_it == o.options_map.end())
	return;

    std::map<std::string,std::string>::iterator m_it;
    for (m_it = o_it->second.begin(); m_it != o_it->second.end(); m_it++) {
	set_var(m_it->first, m_it->second);
    }
}

std::string
spsr_opts::about_method()
{
    std::string msg = "Screened Poisson Surface Reconstruction\n";
    return msg;
}

std::string
spsr_opts::print_options_help()
{
    return tess_method_parameter_help("SPSR", SIZE_MAX, true);
}

int
spsr_opts::set_var(const std::string &key, const std::string &val)
{
    if (key.empty())
	return BRLCAD_ERROR;

    if (key == "depth") {
	int parsed = BG_3D_SPSR_DEFAULT_DEPTH;
	if ((!val.empty() &&
		!bu_arg_integer_from_str(NULL, &parsed, val.c_str(), 0)) ||
		parsed < 1)
	    return BRLCAD_ERROR;
	s_opts.depth = parsed;
	return BRLCAD_OK;
    }
    if (key == "interpolate") {
	fastf_t parsed = BG_3D_SPSR_DEFAULT_POINT_WEIGHT;
	if ((!val.empty() &&
		!bu_arg_number_from_str(NULL, &parsed, val.c_str())) ||
		parsed < 0.0)
	    return BRLCAD_ERROR;
	s_opts.point_weight = parsed;
	return BRLCAD_OK;
    }
    if (key == "samples_per_node") {
	fastf_t parsed = BG_3D_SPSR_DEFAULT_SAMPLES_PER_NODE;
	if ((!val.empty() &&
		!bu_arg_number_from_str(NULL, &parsed, val.c_str())) ||
		parsed <= 0.0)
	    return BRLCAD_ERROR;
	s_opts.samples_per_node = parsed;
	return BRLCAD_OK;
    }
    if (key == "refinement_passes") {
	int parsed = BG_3D_SPSR_DEFAULT_REFINEMENT_PASSES;
	if ((!val.empty() &&
		!bu_arg_integer_from_str(NULL, &parsed, val.c_str(), 0)) ||
		parsed < 0)
	    return BRLCAD_ERROR;
	refinement_passes = parsed;
	return BRLCAD_OK;
    }
    if (key == "max_time") {
	int parsed = 600;
	if ((!val.empty() &&
		!bu_arg_integer_from_str(NULL, &parsed, val.c_str(), 0)) ||
		parsed < 0)
	    return BRLCAD_ERROR;
	max_time = parsed;
	return BRLCAD_OK;
    }

    // If it's not a SPSR setting directly, it may be for sampling
    return sample_opts::set_var(key, val);
}

void
spsr_opts::sync(method_options_t &o)
{
    std::map<std::string, std::map<std::string,std::string>>::iterator o_it;
    o_it = o.options_map.find(std::string("SPSR"));
    if (o_it == o.options_map.end())
	return;

    std::map<std::string,std::string>::iterator m_it;
    for (m_it = o_it->second.begin(); m_it != o_it->second.end(); m_it++) {
	set_var(m_it->first, m_it->second);
    }
}

void
spsr_opts::sync(sample_opts &opts)
{
    sample_opts::sync(opts);
}



#endif // TESS_OPTS_IMPLEMENTATION

#endif // TESS_OPTS_H

/** @} */
/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
