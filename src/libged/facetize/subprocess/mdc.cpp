/*                         M D C . C P P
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
/** @file mdc.cpp
 *
 * Facetize adapter for libanalyze's ray-driven manifold dual contourer.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_map>

#include "analyze/contour.h"
#include "bg/tri_pt.h"
#include "bg/trimesh.h"
#include "brep/cdt.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "raytrace.h"
#include "rt/primitives/bot.h"

#include "./tessellate.h"
#include "../validation.h"


/* Fast O(F) check for sharp dihedral creases (> 30 deg).  Smooth/organic
 * meshes without sharp features gain no fidelity advantage from QEF dual
 * contouring over OpenVDB, so MDC_MESH skips them and hands off to VDB. */
static bool
soup_has_sharp_features(const int *sfaces, size_t sfcnt,
	const point_t *spnts, size_t spcnt)
{
    static const double SHARP_COS_THRESHOLD = 0.8660254037844386; /* cos(30 deg) */
    std::unordered_map<uint64_t, std::array<double, 3>> edge_normals;
    edge_normals.reserve(sfcnt * 2);

    for (size_t fi = 0; fi < sfcnt; fi++) {
	const int i0 = sfaces[fi * 3 + 0];
	const int i1 = sfaces[fi * 3 + 1];
	const int i2 = sfaces[fi * 3 + 2];
	if (i0 < 0 || i1 < 0 || i2 < 0 ||
		static_cast<size_t>(i0) >= spcnt ||
		static_cast<size_t>(i1) >= spcnt ||
		static_cast<size_t>(i2) >= spcnt)
	    continue;

	vect_t e1, e2, n;
	VSUB2(e1, spnts[i1], spnts[i0]);
	VSUB2(e2, spnts[i2], spnts[i0]);
	VCROSS(n, e1, e2);
	const double nlen = MAGNITUDE(n);
	if (nlen <= SMALL_FASTF)
	    continue;
	VSCALE(n, n, 1.0 / nlen);

	const int verts[3] = {i0, i1, i2};
	for (int k = 0; k < 3; k++) {
	    const uint32_t a = static_cast<uint32_t>(std::min(verts[k], verts[(k + 1) % 3]));
	    const uint32_t b = static_cast<uint32_t>(std::max(verts[k], verts[(k + 1) % 3]));
	    const uint64_t key = (static_cast<uint64_t>(a) << 32) | static_cast<uint64_t>(b);
	    auto it = edge_normals.find(key);
	    if (it == edge_normals.end()) {
		edge_normals.emplace(key, std::array<double, 3>{n[0], n[1], n[2]});
	    } else {
		const double d = it->second[0] * n[0] + it->second[1] * n[1] + it->second[2] * n[2];
		if (std::fabs(d) < SHARP_COS_THRESHOLD)
		    return true;
	    }
	}
    }
    return false;
}

static bool
mdc_try_soup_mesh(struct rt_bot_internal **output, const char *object,
	const int *sfaces, size_t sfcnt, const point_t *spnts, size_t spcnt,
	const struct analyze_mdc_params &base_params)
{
    const char *label = object ? object : "(unknown)";
    if (!output || !sfaces || !spnts || sfcnt == 0 || spcnt == 0)
	return false;
    if (sfcnt > 25000) {
	bu_log("MDC_MESH: %s skipped (soup faces=%zu > 25000)\n", label, sfcnt);
	return false;
    }

    if (!soup_has_sharp_features(sfaces, sfcnt, spnts, spcnt)) {
	bu_log("MDC_MESH: %s skipped (no shared-edge sharp features in %zu faces)\n",
		label, sfcnt);
	return false;
    }

    point_t smin = VINIT_ZERO;
    point_t smax = VINIT_ZERO;
    if (bg_trimesh_aabb(&smin, &smax, sfaces, sfcnt, spnts, spcnt))
	return false;
    vect_t sspan;
    VSUB2(sspan, smax, smin);
    const double diag = MAGNITUDE(sspan);
    const double soup_area = bg_trimesh_area(sfaces, sfcnt, spnts, spcnt);

    struct analyze_mdc_params mparams = base_params;
    mparams.max_depth = std::min(base_params.max_depth, 8);
    if (mparams.max_depth < mparams.min_depth)
	mparams.max_depth = mparams.min_depth;
    mparams.max_time = (base_params.max_time > 0) ?
	std::min(base_params.max_time, 6) : 6;

    int *mfaces = NULL;
    point_t *mverts = NULL;
    size_t mnfaces = 0;
    size_t mnverts = 0;
    enum analyze_mdc_status status = analyze_mdc_mesh(&mfaces, &mnfaces,
	    &mverts, &mnverts, sfaces, sfcnt, spnts, spcnt, &mparams);

    if (status != ANALYZE_MDC_OK || !mfaces || !mverts || !mnfaces || !mnverts) {
	bu_log("MDC_MESH: %s analyze_mdc_mesh failed (status=%d, faces=%zu)\n",
		label, static_cast<int>(status), mnfaces);
	if (mfaces) bu_free(mfaces, "mdc_soup_mesh mfaces");
	if (mverts) bu_free(mverts, "mdc_soup_mesh mverts");
	return false;
    }

    point_t rmin = VINIT_ZERO;
    point_t rmax = VINIT_ZERO;
    if (bg_trimesh_aabb(&rmin, &rmax, mfaces, mnfaces, mverts, mnverts)) {
	bu_free(mfaces, "mdc_soup_mesh mfaces");
	bu_free(mverts, "mdc_soup_mesh mverts");
	return false;
    }
    double bdelta = 0.0;
    for (int k = 0; k < 3; k++) {
	bdelta = std::max(bdelta, std::fabs(rmin[k] - smin[k]));
	bdelta = std::max(bdelta, std::fabs(rmax[k] - smax[k]));
    }
    const double res_area = bg_trimesh_area(mfaces, mnfaces, mverts, mnverts);
    const double area_ratio = (soup_area > SMALL_FASTF) ? (res_area / soup_area) : 1.0;
    if ((diag > SMALL_FASTF && bdelta > diag * 0.05) ||
	    (soup_area > SMALL_FASTF && res_area < soup_area * 0.5)) {
	bu_log("MDC_MESH: %s rejected geometry check (bdelta=%.4gmm, diag=%.4gmm, area_ratio=%.2f)\n",
		label, bdelta, diag, area_ratio);
	bu_free(mfaces, "mdc_soup_mesh mfaces");
	bu_free(mverts, "mdc_soup_mesh mverts");
	return false;
    }

    /* Sampled surface deviation check against the input soup: reject if
     * octree DC drifted significantly so VDB can handle the primitive. */
    if (diag > SMALL_FASTF) {
	static const size_t MAX_SAMPLES = 256;
	const size_t stride = std::max<size_t>(1, mnverts / MAX_SAMPLES);
	double max_dev = 0.0;
	for (size_t vi = 0; vi < mnverts; vi += stride) {
	    double best_d = std::numeric_limits<double>::max();
	    for (size_t fi = 0; fi < sfcnt; fi++) {
		const int i0 = sfaces[fi * 3 + 0];
		const int i1 = sfaces[fi * 3 + 1];
		const int i2 = sfaces[fi * 3 + 2];
		if (i0 < 0 || i1 < 0 || i2 < 0 ||
			static_cast<size_t>(i0) >= spcnt ||
			static_cast<size_t>(i1) >= spcnt ||
			static_cast<size_t>(i2) >= spcnt)
		    continue;
		const double d = bg_tri_closest_pt(NULL, mverts[vi],
			spnts[i0], spnts[i1], spnts[i2]);
		if (d < best_d)
		    best_d = d;
	    }
	    if (best_d < std::numeric_limits<double>::max())
		max_dev = std::max(max_dev, best_d);
	}
	if (max_dev > diag * 0.02) {
	    bu_log("MDC_MESH: %s rejected surface deviation (max_dev=%.4gmm > %.4gmm)\n",
		    label, max_dev, diag * 0.02);
	    bu_free(mfaces, "mdc_soup_mesh mfaces");
	    bu_free(mverts, "mdc_soup_mesh mverts");
	    return false;
	}
    }

    struct rt_bot_internal *bot = NULL;
    BU_ALLOC(bot, struct rt_bot_internal);
    bot->magic = RT_BOT_INTERNAL_MAGIC;
    bot->mode = RT_BOT_SOLID;
    bot->orientation = RT_BOT_CCW;
    bot->num_faces = mnfaces;
    bot->num_vertices = mnverts;
    bot->faces = mfaces;
    bot->vertices = reinterpret_cast<fastf_t *>(mverts);
    if (!bot_is_manifold(bot)) {
	_tess_facetize_free_bot(bot);
	return false;
    }

    *output = bot;
    return true;
}


static bool
mdc_try_mesh_fast(struct rt_bot_internal **output, struct db_i *dbip,
	const char *object, const struct analyze_mdc_params &base_params,
	tess_opts *settings, const struct rt_bot_internal *fallback_soup)
{
    if (fallback_soup && fallback_soup->faces && fallback_soup->vertices &&
	    fallback_soup->num_faces > 0 && fallback_soup->num_vertices > 0) {
	return mdc_try_soup_mesh(output, object, fallback_soup->faces,
		fallback_soup->num_faces,
		reinterpret_cast<const point_t *>(fallback_soup->vertices),
		fallback_soup->num_vertices, base_params);
    }

    struct directory *dp = db_lookup(dbip, object, LOOKUP_QUIET);
    if (!dp)
	return false;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, dbip, NULL) < 0)
	return false;

    if (intern.idb_minor_type == ID_BREP && intern.idb_ptr) {
	const struct rt_brep_internal *bi =
	    static_cast<const struct rt_brep_internal *>(intern.idb_ptr);
	if (!bi->brep) {
	    rt_db_free_internal(&intern);
	    return false;
	}

	struct brep_cdt_fast_options fast_opts;
	brep_cdt_fast_options_default(&fast_opts);
	fast_opts.adaptive_quality = 0;
	fast_opts.allow_partial = 0;
	if (base_params.max_time > 0)
	    fast_opts.max_time_ms = static_cast<long>(std::min(base_params.max_time, 10)) * 1000L;

	int *sfaces = NULL;
	int sfcnt = 0;
	vect_t *snorms = NULL;
	point_t *spnts = NULL;
	int spcnt = 0;
	struct brep_cdt_fast_report report;
	memset(&report, 0, sizeof(report));

	const int cdt_ret = brep_cdt_fast_ex(&sfaces, &sfcnt, &snorms, &spnts,
		&spcnt, bi->brep, -1, &settings->nmg_options.ttol,
		&settings->nmg_options.tol, &fast_opts, &report);
	if (snorms)
	    bu_free(snorms, "mdc_brep_mesh snorms");
	rt_db_free_internal(&intern);

	bool ok = false;
	if (cdt_ret == BREP_CDT_FAST_OK && report.failed_faces == 0 &&
		sfaces && spnts && sfcnt > 0 && spcnt > 0) {
	    ok = mdc_try_soup_mesh(output, object, sfaces,
		    static_cast<size_t>(sfcnt), spnts,
		    static_cast<size_t>(spcnt), base_params);
	} else {
	    bu_log("MDC_MESH: %s skipped (fast CDT ret=%d, faces=%d, failed_faces=%d)\n",
		    object ? object : "(unknown)", cdt_ret, sfcnt,
		    report.failed_faces);
	}
	if (sfaces) bu_free(sfaces, "mdc_brep_mesh sfaces");
	if (spnts) bu_free(spnts, "mdc_brep_mesh spnts");
	return ok;
    }

    if (intern.idb_minor_type == ID_BOT && intern.idb_ptr) {
	const struct rt_bot_internal *bot =
	    static_cast<const struct rt_bot_internal *>(intern.idb_ptr);
	bool ok = false;
	if (bot->mode != RT_BOT_SURFACE && bot->mode != RT_BOT_PLATE &&
		bot->mode != RT_BOT_PLATE_NOCOS &&
		bot->faces && bot->vertices &&
		bot->num_faces > 0 && bot->num_vertices > 0) {
	    ok = mdc_try_soup_mesh(output, object, bot->faces, bot->num_faces,
		    reinterpret_cast<const point_t *>(bot->vertices),
		    bot->num_vertices, base_params);
	}
	rt_db_free_internal(&intern);
	return ok;
    }

    if (intern.idb_meth && intern.idb_meth->ft_tessellate) {
	struct rt_bot_internal *raw_bot = NULL;
	bool ok = false;
	if (_nmg_tessellate_raw(&raw_bot, &intern, settings) == BRLCAD_OK &&
		raw_bot && raw_bot->num_faces > 0 && raw_bot->num_vertices > 0) {
	    ok = mdc_try_soup_mesh(output, object, raw_bot->faces,
		    raw_bot->num_faces,
		    reinterpret_cast<const point_t *>(raw_bot->vertices),
		    raw_bot->num_vertices, base_params);
	}
	if (raw_bot)
	    _tess_facetize_free_bot(raw_bot);
	rt_db_free_internal(&intern);
	return ok;
    }

    rt_db_free_internal(&intern);
    return false;
}


static const char *
mdc_status_message(enum analyze_mdc_status status)
{
    switch (status) {
	case ANALYZE_MDC_OK:
	    return "success";
	case ANALYZE_MDC_INVALID_INPUT:
	    return "invalid settings or input";
	case ANALYZE_MDC_PREP_FAILED:
	    return "raytrace preparation failed";
	case ANALYZE_MDC_NO_SURFACE:
	    return "no closed surface was sampled";
	case ANALYZE_MDC_RAY_LIMIT:
	    return "ray limit reached";
	case ANALYZE_MDC_TIMEOUT:
	    return "time limit reached";
	case ANALYZE_MDC_MEMORY_LIMIT:
	    return "free-memory limit reached";
	case ANALYZE_MDC_AMBIGUOUS:
	    return "surface remained ambiguous at the maximum depth";
	case ANALYZE_MDC_NOT_MANIFOLD:
	    return "generated mesh was not a closed oriented manifold";
    }

    return "unknown error";
}


int
mdc_soup_mesh(struct rt_bot_internal **output, struct db_i *dbip,
	const char *object, tess_opts *settings,
	const struct rt_bot_internal *fallback_soup)
{
    if (!output || !dbip || !object || !settings)
	return BRLCAD_ERROR;
    *output = NULL;

    const mdc_opts &options = settings->mdc_mesh_options;
    if (!options.invalid_option.empty()) {
	bu_log("MDC_MESH: invalid option for %s: %s\n", object,
		options.invalid_option.c_str());
	return BRLCAD_ERROR;
    }

    struct analyze_mdc_params params = ANALYZE_MDC_PARAMS_DEFAULT;
    params.feature_size = options.feature_size;
    params.max_rays = static_cast<size_t>(options.max_rays);
    params.minimum_free_mem =
	static_cast<size_t>(options.minimum_free_mem);
    params.min_depth = options.min_depth;
    params.max_depth = options.max_depth;
    params.max_time = options.max_time;
    params.verbosity = options.verbosity;

    struct bu_hook_list saved_hooks = BU_HOOK_LIST_INIT_ZERO;
    bool silence_logs = (options.verbosity == 0);
    if (silence_logs)
	facetize_log_hooks_silence(&saved_hooks);
    const bool ok = mdc_try_mesh_fast(output, dbip, object, params, settings,
	    fallback_soup);
    if (silence_logs)
	facetize_log_hooks_restore(&saved_hooks);

    return ok ? BRLCAD_OK : BRLCAD_ERROR;
}


int
mdc_mesh(struct rt_bot_internal **output, struct db_i *dbip,
	const char *object, tess_opts *settings)
{
    if (!output || !dbip || !object || !settings)
	return BRLCAD_ERROR;
    *output = NULL;

    const mdc_opts &options = settings->mdc_options;
    if (!options.invalid_option.empty()) {
	bu_log("MDC: invalid option for %s: %s\n", object,
		options.invalid_option.c_str());
	return BRLCAD_ERROR;
    }

    struct analyze_mdc_params params = ANALYZE_MDC_PARAMS_DEFAULT;
    params.feature_size = options.feature_size;
    params.max_rays = static_cast<size_t>(options.max_rays);
    params.minimum_free_mem =
	static_cast<size_t>(options.minimum_free_mem);
    params.min_depth = options.min_depth;
    params.max_depth = options.max_depth;
    params.max_time = options.max_time;
    params.verbosity = options.verbosity;

    int *faces = NULL;
    point_t *vertices = NULL;
    size_t face_count = 0;
    size_t vertex_count = 0;
    struct bu_hook_list saved_hooks = BU_HOOK_LIST_INIT_ZERO;
    bool silence_logs = (options.verbosity == 0);
    if (silence_logs)
	facetize_log_hooks_silence(&saved_hooks);
    enum analyze_mdc_status status = analyze_mdc(&faces, &face_count,
	    &vertices, &vertex_count, object, dbip, &params);
    if (silence_logs)
	facetize_log_hooks_restore(&saved_hooks);

    if (status != ANALYZE_MDC_OK) {
	bu_log("MDC: failed to tessellate %s: %s\n", object,
		mdc_status_message(status));
	return BRLCAD_ERROR;
    }

    struct rt_bot_internal *bot;
    BU_ALLOC(bot, struct rt_bot_internal);
    bot->magic = RT_BOT_INTERNAL_MAGIC;
    bot->mode = RT_BOT_SOLID;
    bot->orientation = RT_BOT_CCW;
    bot->num_faces = face_count;
    bot->num_vertices = vertex_count;
    bot->faces = faces;
    bot->vertices = reinterpret_cast<fastf_t *>(vertices);

    if (!bot_is_manifold(bot)) {
	bu_log("MDC: generated mesh for %s is not accepted by Manifold\n",
		object);
	_tess_facetize_free_bot(bot);
	return BRLCAD_ERROR;
    }

    *output = bot;
    return BRLCAD_OK;
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
