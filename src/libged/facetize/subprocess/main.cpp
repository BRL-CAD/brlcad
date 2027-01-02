/*                        M A I N . C P P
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
/** @file libged/facetize/tessellate/main.cpp
 *
 * Because the process of turning implicit solids into manifold meshes
 * has a wide variety of difficulties associated with it, we run the
 * actual per-primitive conversion as a sub-process managed by the
 * facetize command.
 */

#include "common.h"

#include <algorithm>
#include <climits>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include <stdlib.h>

#include "bu/app.h"
#include "bu/env.h"
#include "bu/file.h"
#include "bu/opt.h"
#include "bu/datetime.h"
#include "bg/pca.h"
#include "bg/tri_pt.h"
#include "bg/trimesh.h"
#include "brep/cdt.h"
#include "rt/primitives/bot.h"
#include "ged.h"
#define TESS_OPTS_IMPLEMENTATION
#include "../ged_facetize.h"
#include "../tess_opts.h"
#include "../transfer.h"
#include "../validation.h"
#include "../worker.h"
#include "./nmg_boolean.h"
#include "./tessellate.h"

static const char FACETIZE_TEST_FAULT_ENV[] =
    "LIBGED_FACETIZE_TEST_FAULT";
static const char FACETIZE_TEST_FAULT_FILE_ENV[] =
    "LIBGED_FACETIZE_TEST_FAULT_FILE";
static const char FACETIZE_TEST_FAULT_TESS_READY[] = "tess-before-ready";
static const char FACETIZE_TEST_FAULT_STAGE_DONE[] = "stage-before-done";
static const char FACETIZE_TEST_FAULT_WRITER_PROCEED[] =
    "writer-before-proceed";
static const char FACETIZE_TEST_FAULT_WRITER_DONE[] = "writer-before-done";
static const char FACETIZE_TEST_FAULT_NMG_READY[] = "nmg-before-ready";

/**
 * Terminate at a named protocol boundary when explicitly armed by a test.
 * Requiring both an exact stage/object selector and a writable one-shot claim
 * file keeps this inaccessible during normal operation and prevents restarted
 * workers from repeatedly taking the same fault.
 */
static void
facetize_test_fault(const char *stage, const char *object_name)
{
    const char *fault = getenv(FACETIZE_TEST_FAULT_ENV);
    const char *claim_file = getenv(FACETIZE_TEST_FAULT_FILE_ENV);
    if (!fault || !fault[0] || !claim_file || !claim_file[0] ||
	    !stage || !object_name)
	return;

    std::string expected = std::string(stage) + ":" + object_name;
    if (expected != fault || bu_file_exists(claim_file, NULL))
	return;

    FILE *claim = fopen(claim_file, "wb");
    if (!claim)
	return;
    bool written = fwrite(expected.data(), 1, expected.size(), claim) ==
	expected.size();
    bool closed = fclose(claim) == 0;
    if (!written || !closed)
	return;

    bu_exit(BRLCAD_ERROR, "FACETIZE: injected test fault at %s for %s\n",
	    stage, object_name);
}

static void
facetize_payload_add(size_t *payload_size, size_t count, size_t item_size)
{
    if (!payload_size || !item_size)
	return;

    const size_t max_size = std::numeric_limits<size_t>::max();
    if (*payload_size == max_size)
	return;
    if (count > (max_size - *payload_size) / item_size) {
	*payload_size = max_size;
	return;
    }
    *payload_size += count * item_size;
}

static size_t
facetize_bot_payload_size(const struct rt_bot_internal *bot)
{
    if (!bot)
	return 0;

    size_t payload_size = sizeof(struct rt_bot_internal);
    facetize_payload_add(&payload_size, bot->num_faces,
	    3 * sizeof(*bot->faces));
    facetize_payload_add(&payload_size, bot->num_vertices,
	    3 * sizeof(*bot->vertices));
    if (bot->thickness)
	facetize_payload_add(&payload_size, bot->num_faces,
		sizeof(*bot->thickness));
    if (bot->face_mode) {
	size_t face_mode_bytes = bot->num_faces / CHAR_BIT;
	if (bot->num_faces % CHAR_BIT)
	    face_mode_bytes++;
	facetize_payload_add(&payload_size, face_mode_bytes, 1);
    }
    if (bot->normals)
	facetize_payload_add(&payload_size, bot->num_normals,
		3 * sizeof(*bot->normals));
    if (bot->face_normals)
	facetize_payload_add(&payload_size, bot->num_face_normals,
		3 * sizeof(*bot->face_normals));
    if (bot->uvs)
	facetize_payload_add(&payload_size, bot->num_uvs,
		3 * sizeof(*bot->uvs));
    if (bot->face_uvs)
	facetize_payload_add(&payload_size, bot->num_face_uvs,
		3 * sizeof(*bot->face_uvs));
    return payload_size;
}

static size_t
facetize_resident_size()
{
    ssize_t resident_size = bu_mem(BU_MEM_PROCESS_RESIDENT, NULL);
    return (resident_size > 0) ? (size_t)resident_size : 0;
}

static void
method_setup(tess_opts *s)
{
    if (!s)
	return;

    std::vector<std::string> *methods = &s->method_opts.methods;
    if (!methods->size())
	*methods = tess_default_methods();

    // Now that we've set any default overrides for multiple types, get the
    // method specific options for each method set up
    s->nmg_options.sync(s->method_opts);
    s->mdc_mesh_options.max_depth = 8;
    s->mdc_mesh_options.max_time = 6;
    s->mdc_mesh_options.sync_method(s->method_opts, "MDC_MESH");
    s->vdb_options.sync(s->method_opts);
    s->mdc_options.sync(s->method_opts);
    s->spsr_options.sync(s->method_opts);
}

static int
brep_tessellate(struct rt_bot_internal **obot, const struct rt_db_internal *intern,
	const char *name, const struct bg_tess_tol *ttol)
{
    struct bu_vls diagnostic = BU_VLS_INIT_ZERO;
    const int result = rt_brep_tessellate_bot(obot, intern, ttol, name, 0,
	&diagnostic);
    if (result)
	bu_log("%s: %s", name, bu_vls_cstr(&diagnostic));
    bu_vls_free(&diagnostic);
    if (result)
	return BRLCAD_ERROR;

    if (bot_is_manifold(*obot))
	return BRLCAD_OK;

    bu_log("%s: direct B-Rep mesh rejected by Manifold\n", name);
    _tess_facetize_free_bot(*obot);
    *obot = NULL;
    return BRLCAD_ERROR;
}

static ON_3dPoint
closest_point_on_triangle(const ON_3dPoint &p, const ON_3dPoint &a,
	const ON_3dPoint &b, const ON_3dPoint &c)
{
    point_t cp;
    point_t tp = {p.x, p.y, p.z};
    point_t v0 = {a.x, a.y, a.z};
    point_t v1 = {b.x, b.y, b.z};
    point_t v2 = {c.x, c.y, c.z};
    bg_tri_closest_pt(&cp, tp, v0, v1, v2);
    return ON_3dPoint(cp[0], cp[1], cp[2]);
}

static double
point_to_triangle_dist_sq(const ON_3dPoint &p, const ON_3dPoint &a,
	const ON_3dPoint &b, const ON_3dPoint &c)
{
    point_t tp = {p.x, p.y, p.z};
    point_t v0 = {a.x, a.y, a.z};
    point_t v1 = {b.x, b.y, b.z};
    point_t v2 = {c.x, c.y, c.z};
    const double d = bg_tri_closest_pt(NULL, tp, v0, v1, v2);
    return d * d;
}

static void
build_bot_tri_rtree(const struct rt_bot_internal *bot, ON_RTree &tri_tree)
{
    if (!bot || !bot->faces || !bot->vertices)
	return;
    for (size_t f = 0; f < bot->num_faces; f++) {
	const int i0 = bot->faces[f * 3 + 0];
	const int i1 = bot->faces[f * 3 + 1];
	const int i2 = bot->faces[f * 3 + 2];
	if (i0 < 0 || i1 < 0 || i2 < 0 ||
		static_cast<size_t>(i0) >= bot->num_vertices ||
		static_cast<size_t>(i1) >= bot->num_vertices ||
		static_cast<size_t>(i2) >= bot->num_vertices)
	    continue;
	double tmin[3], tmax[3];
	for (int axis = 0; axis < 3; axis++) {
	    const double c0 = bot->vertices[i0 * 3 + axis];
	    const double c1 = bot->vertices[i1 * 3 + axis];
	    const double c2 = bot->vertices[i2 * 3 + axis];
	    tmin[axis] = std::min(c0, std::min(c1, c2));
	    tmax[axis] = std::max(c0, std::max(c1, c2));
	}
	tri_tree.Insert(tmin, tmax, static_cast<ON__INT_PTR>(f));
    }
}

struct VdbPcaFrame {
    ON_3dPoint center = ON_3dPoint::Origin;
    ON_3dVector axes[3] = {
	ON_3dVector(1.0, 0.0, 0.0),
	ON_3dVector(0.0, 1.0, 0.0),
	ON_3dVector(0.0, 0.0, 1.0)
    };
    double scale[3] = {1.0, 1.0, 1.0};
    double max_scale = 1.0;
    bool anisotropic = false;
};

static VdbPcaFrame
compute_vdb_pca_frame(const struct rt_bot_internal *bot)
{
    VdbPcaFrame frame;
    if (!bot || !bot->vertices || bot->num_vertices < 4)
	return frame;

    point_t c;
    vect_t ax0, ax1, ax2;
    if (bg_pca(&c, &ax0, &ax1, &ax2, bot->num_vertices,
	    reinterpret_cast<const point_t *>(bot->vertices)) != BRLCAD_OK)
	return frame;

    frame.center = ON_3dPoint(c[0], c[1], c[2]);
    frame.axes[0] = ON_3dVector(ax0[0], ax0[1], ax0[2]);
    frame.axes[1] = ON_3dVector(ax1[0], ax1[1], ax1[2]);
    frame.axes[2] = ON_3dVector(ax2[0], ax2[1], ax2[2]);
    /* Ensure right-handed basis (det = +1) so triangle orientation is preserved. */
    if (ON_DotProduct(ON_CrossProduct(frame.axes[0], frame.axes[1]), frame.axes[2]) < 0.0)
	frame.axes[2] = -frame.axes[2];

    double emin[3] = {INFINITY, INFINITY, INFINITY};
    double emax[3] = {-INFINITY, -INFINITY, -INFINITY};
    for (size_t i = 0; i < bot->num_vertices; i++) {
	const ON_3dVector d(
	    bot->vertices[i * 3 + 0] - frame.center.x,
	    bot->vertices[i * 3 + 1] - frame.center.y,
	    bot->vertices[i * 3 + 2] - frame.center.z);
	for (int k = 0; k < 3; k++) {
	    const double proj = ON_DotProduct(d, frame.axes[k]);
	    if (proj < emin[k]) emin[k] = proj;
	    if (proj > emax[k]) emax[k] = proj;
	}
    }

    double ext[3] = {emax[0] - emin[0], emax[1] - emin[1], emax[2] - emin[2]};
    const double max_ext = std::max(ext[0], std::max(ext[1], ext[2]));
    if (max_ext <= SMALL_FASTF)
	return frame;

    /* Scale thin principal axes up for high-aspect-ratio shapes (rods, plates,
     * tubes) so OpenVDB resolves thin cross-sections without needing millions
     * of voxels along the long axis. */
    static const double ANISO_TRIGGER_RATIO = 4.0;
    static const double MAX_ANISO_SCALE = 16.0;
    for (int k = 0; k < 3; k++) {
	if (ext[k] > SMALL_FASTF && (max_ext / ext[k]) > ANISO_TRIGGER_RATIO) {
	    frame.scale[k] = std::min(max_ext / ext[k], MAX_ANISO_SCALE);
	    frame.anisotropic = true;
	}
	if (frame.scale[k] > frame.max_scale)
	    frame.max_scale = frame.scale[k];
    }
    return frame;
}

static void
apply_vdb_pca_transform(std::vector<fastf_t> &dst_verts,
	const struct rt_bot_internal *src, const VdbPcaFrame &frame)
{
    dst_verts.resize(src->num_vertices * 3);
    for (size_t i = 0; i < src->num_vertices; i++) {
	const ON_3dVector d(
	    src->vertices[i * 3 + 0] - frame.center.x,
	    src->vertices[i * 3 + 1] - frame.center.y,
	    src->vertices[i * 3 + 2] - frame.center.z);
	for (int k = 0; k < 3; k++)
	    dst_verts[i * 3 + k] = static_cast<fastf_t>(ON_DotProduct(d, frame.axes[k]) * frame.scale[k]);
    }
}

static void
invert_vdb_pca_transform(struct rt_bot_internal *bot, const VdbPcaFrame &frame)
{
    if (!bot || !bot->vertices || !frame.anisotropic)
	return;
    for (size_t i = 0; i < bot->num_vertices; i++) {
	const double p0 = bot->vertices[i * 3 + 0] / frame.scale[0];
	const double p1 = bot->vertices[i * 3 + 1] / frame.scale[1];
	const double p2 = bot->vertices[i * 3 + 2] / frame.scale[2];
	const ON_3dPoint w = frame.center + frame.axes[0] * p0 +
	    frame.axes[1] * p1 + frame.axes[2] * p2;
	bot->vertices[i * 3 + 0] = static_cast<fastf_t>(w.x);
	bot->vertices[i * 3 + 1] = static_cast<fastf_t>(w.y);
	bot->vertices[i * 3 + 2] = static_cast<fastf_t>(w.z);
    }
}

/* Estimate local wall thickness of a triangle soup by sampling faces and
 * measuring nearest distance to opposing-normal faces across the wall. */
static double
estimate_local_thickness(const struct rt_bot_internal *bot, double diag)
{
    if (!bot || !bot->faces || !bot->vertices || bot->num_faces < 8 || diag <= SMALL_FASTF)
	return 0.0;

    std::vector<ON_3dVector> fnormals(bot->num_faces, ON_3dVector::ZeroVector);
    for (size_t f = 0; f < bot->num_faces; f++) {
	const int i0 = bot->faces[f * 3 + 0];
	const int i1 = bot->faces[f * 3 + 1];
	const int i2 = bot->faces[f * 3 + 2];
	if (i0 < 0 || i1 < 0 || i2 < 0 ||
		static_cast<size_t>(i0) >= bot->num_vertices ||
		static_cast<size_t>(i1) >= bot->num_vertices ||
		static_cast<size_t>(i2) >= bot->num_vertices)
	    continue;
	const ON_3dPoint a(&bot->vertices[i0 * 3]);
	const ON_3dPoint b(&bot->vertices[i1 * 3]);
	const ON_3dPoint c(&bot->vertices[i2 * 3]);
	ON_3dVector n = ON_CrossProduct(b - a, c - a);
	if (n.Unitize())
	    fnormals[f] = n;
    }

    ON_RTree tri_tree;
    build_bot_tri_rtree(bot, tri_tree);

    struct ThickCtx {
	const struct rt_bot_internal *bot;
	const std::vector<ON_3dVector> *fnormals;
	size_t src_face;
	ON_3dPoint centroid;
	ON_3dVector normal;
	double min_d2;
	double best_d2;
    };
    const auto search_cb = [](void *a_context, ON__INT_PTR a_id) -> bool {
	ThickCtx *ctx = static_cast<ThickCtx *>(a_context);
	const size_t g = static_cast<size_t>(a_id);
	if (g == ctx->src_face)
	    return true;
	const ON_3dVector &gn = (*ctx->fnormals)[g];
	if (gn.IsZero() || ON_DotProduct(ctx->normal, gn) > -0.5)
	    return true;
	const int i0 = ctx->bot->faces[g * 3 + 0];
	const int i1 = ctx->bot->faces[g * 3 + 1];
	const int i2 = ctx->bot->faces[g * 3 + 2];
	const ON_3dPoint q = closest_point_on_triangle(
	    ctx->centroid,
	    ON_3dPoint(&ctx->bot->vertices[i0 * 3]),
	    ON_3dPoint(&ctx->bot->vertices[i1 * 3]),
	    ON_3dPoint(&ctx->bot->vertices[i2 * 3]));
	const ON_3dVector v = q - ctx->centroid;
	const double d2 = v.LengthSquared();
	if (d2 <= ctx->min_d2 || d2 >= ctx->best_d2)
	    return true;
	/* Require opposite face to lie across the wall along the normal axis
	 * (works regardless of whether input normals point inward or outward). */
	const double d = std::sqrt(d2);
	if (std::fabs(ON_DotProduct(v, ctx->normal)) > 0.5 * d)
	    ctx->best_d2 = d2;
	return true;
    };

    const size_t max_samples = 256;
    const size_t step = (bot->num_faces > max_samples) ? (bot->num_faces / max_samples) : 1;
    const double min_d = diag * 1.0e-4;
    const double min_d2 = min_d * min_d;

    std::vector<double> samples;
    samples.reserve(max_samples);
    for (size_t f = 0; f < bot->num_faces; f += step) {
	if (fnormals[f].IsZero())
	    continue;
	const int i0 = bot->faces[f * 3 + 0];
	const int i1 = bot->faces[f * 3 + 1];
	const int i2 = bot->faces[f * 3 + 2];
	ThickCtx ctx;
	ctx.bot = bot;
	ctx.fnormals = &fnormals;
	ctx.src_face = f;
	ctx.centroid = (ON_3dPoint(&bot->vertices[i0 * 3]) +
	    ON_3dPoint(&bot->vertices[i1 * 3]) +
	    ON_3dPoint(&bot->vertices[i2 * 3])) / 3.0;
	ctx.normal = fnormals[f];
	ctx.min_d2 = min_d2;
	ctx.best_d2 = std::numeric_limits<double>::infinity();

	double radius = diag * 0.02;
	while (!std::isfinite(ctx.best_d2) && radius <= diag * 0.25) {
	    const double qmin[3] = {
		ctx.centroid.x - radius, ctx.centroid.y - radius, ctx.centroid.z - radius
	    };
	    const double qmax[3] = {
		ctx.centroid.x + radius, ctx.centroid.y + radius, ctx.centroid.z + radius
	    };
	    tri_tree.Search(qmin, qmax, search_cb, &ctx);
	    radius *= 2.0;
	}
	if (std::isfinite(ctx.best_d2))
	    samples.push_back(std::sqrt(ctx.best_d2));
    }

    if (samples.size() < 8)
	return 0.0;

    std::sort(samples.begin(), samples.end());
    return samples[(samples.size() * 15) / 100];
}

static void
bot_bbox(const struct rt_bot_internal *bot, point_t bmin, point_t bmax)
{
    VSETALL(bmin, INFINITY);
    VSETALL(bmax, -INFINITY);
    if (!bot || !bot->faces || !bot->vertices || !bot->num_faces || !bot->num_vertices)
	return;
    point_t lo = VINIT_ZERO;
    point_t hi = VINIT_ZERO;
    if (!bg_trimesh_aabb(&lo, &hi, bot->faces, bot->num_faces,
	    reinterpret_cast<const point_t *>(bot->vertices), bot->num_vertices)) {
	VMOVE(bmin, lo);
	VMOVE(bmax, hi);
    }
}

struct MeshQualityMetrics {
    double max_dev = 0.0;
    double rms_dev = 0.0;
    double area_err_pct = 0.0;
    double bbox_delta = 0.0;
};

static MeshQualityMetrics
compute_mesh_quality_metrics(const struct rt_bot_internal *soup,
	const struct rt_bot_internal *result, double ref_scale, double diag)
{
    MeshQualityMetrics m;
    if (!soup || !result || !soup->num_faces || !result->num_vertices)
	return m;

    point_t smin, smax, rmin, rmax;
    bot_bbox(soup, smin, smax);
    bot_bbox(result, rmin, rmax);
    for (int axis = 0; axis < 3; axis++) {
	m.bbox_delta = std::max(m.bbox_delta, std::fabs(rmin[axis] - smin[axis]));
	m.bbox_delta = std::max(m.bbox_delta, std::fabs(rmax[axis] - smax[axis]));
    }

    const double soup_area = bg_trimesh_area(soup->faces, soup->num_faces,
	reinterpret_cast<const point_t *>(soup->vertices), soup->num_vertices);
    const double res_area = bg_trimesh_area(result->faces, result->num_faces,
	reinterpret_cast<const point_t *>(result->vertices), result->num_vertices);
    m.area_err_pct = (soup_area > SMALL_FASTF) ?
	((res_area - soup_area) / soup_area) * 100.0 : 0.0;

    ON_RTree tri_tree;
    build_bot_tri_rtree(soup, tri_tree);

    struct QueryCtx {
	const struct rt_bot_internal *soup;
	ON_3dPoint query;
	double best_d2;
    };
    const auto search_cb = [](void *a_context, ON__INT_PTR a_id) -> bool {
	QueryCtx *ctx = static_cast<QueryCtx *>(a_context);
	const size_t f = static_cast<size_t>(a_id);
	const int i0 = ctx->soup->faces[f * 3 + 0];
	const int i1 = ctx->soup->faces[f * 3 + 1];
	const int i2 = ctx->soup->faces[f * 3 + 2];
	const ON_3dPoint a(&ctx->soup->vertices[i0 * 3]);
	const ON_3dPoint b(&ctx->soup->vertices[i1 * 3]);
	const ON_3dPoint c(&ctx->soup->vertices[i2 * 3]);
	const double d2 = point_to_triangle_dist_sq(ctx->query, a, b, c);
	if (d2 < ctx->best_d2)
	    ctx->best_d2 = d2;
	return true;
    };

    const size_t max_samples = 2048;
    const size_t step = (result->num_vertices > max_samples) ?
	(result->num_vertices / max_samples) : 1;
    double sum_d2 = 0.0;
    size_t sample_count = 0;
    const double initial_radius = std::max(ref_scale * 4.0, diag * 0.02);

    for (size_t vi = 0; vi < result->num_vertices; vi += step) {
	QueryCtx qctx;
	qctx.soup = soup;
	qctx.query = ON_3dPoint(&result->vertices[vi * 3]);
	qctx.best_d2 = std::numeric_limits<double>::infinity();

	double radius = initial_radius;
	while (!std::isfinite(qctx.best_d2) && radius <= diag * 2.0) {
	    const double qmin[3] = {
		qctx.query.x - radius, qctx.query.y - radius, qctx.query.z - radius
	    };
	    const double qmax[3] = {
		qctx.query.x + radius, qctx.query.y + radius, qctx.query.z + radius
	    };
	    tri_tree.Search(qmin, qmax, search_cb, &qctx);
	    radius *= 2.0;
	}
	if (std::isfinite(qctx.best_d2)) {
	    const double d = std::sqrt(qctx.best_d2);
	    if (d > m.max_dev)
		m.max_dev = d;
	    sum_d2 += qctx.best_d2;
	    sample_count++;
	}
    }

    m.rms_dev = sample_count ? std::sqrt(sum_d2 / static_cast<double>(sample_count)) : 0.0;
    return m;
}

static void
log_vdb_quality_metrics(const char *name, const struct rt_bot_internal *soup,
	const struct rt_bot_internal *result, size_t raw_faces,
	double active_voxel_size, double diag)
{
    if (!soup || !result || !soup->num_faces || !result->num_vertices)
	return;

    const MeshQualityMetrics m = compute_mesh_quality_metrics(
	soup, result, active_voxel_size, diag);
    const double max_dev_pct = (diag > SMALL_FASTF) ? (m.max_dev / diag) * 100.0 : 0.0;
    const double diag_ratio = (active_voxel_size > SMALL_FASTF) ? (diag / active_voxel_size) : 0.0;
    bu_log("VDB: %s voxel=%.4gmm (diag/%.0f) faces=%zu->%zu max_dev=%.4gmm (%.2f%% diag) rms_dev=%.4gmm area_err=%+.2f%% bbox_delta=%.4gmm\n",
	name ? name : "(unknown)", active_voxel_size, diag_ratio,
	raw_faces, result->num_faces, m.max_dev, max_dev_pct, m.rms_dev,
	m.area_err_pct, m.bbox_delta);
}

static bool
bot_geometry_preserved(const struct rt_bot_internal *cand,
	const point_t smin, const point_t smax, double diag, double soup_area,
	double max_bbox_delta, double min_area_ratio,
	double *out_bbox_delta, double *out_area_ratio)
{
    point_t cmin, cmax;
    bot_bbox(cand, cmin, cmax);
    double c_bbox_delta = 0.0;
    for (int axis = 0; axis < 3; axis++) {
	c_bbox_delta = std::max(c_bbox_delta, std::fabs(cmin[axis] - smin[axis]));
	c_bbox_delta = std::max(c_bbox_delta, std::fabs(cmax[axis] - smax[axis]));
    }
    const double cand_area = bg_trimesh_area(cand->faces, cand->num_faces,
	reinterpret_cast<const point_t *>(cand->vertices), cand->num_vertices);
    const double area_ratio = (soup_area > SMALL_FASTF) ? (cand_area / soup_area) : 1.0;
    if (out_bbox_delta)
	*out_bbox_delta = c_bbox_delta;
    if (out_area_ratio)
	*out_area_ratio = area_ratio;

    const bool bbox_collapsed = c_bbox_delta > diag * max_bbox_delta;
    const bool area_collapsed = (soup_area > SMALL_FASTF) && (cand_area < soup_area * min_area_ratio);
    return !bbox_collapsed && !area_collapsed;
}

static bool
try_exact_soup_repair(struct rt_bot_internal **obot,
	struct rt_bot_internal *soup, const char *name,
	const vdb_opts &vopts)
{
    if (!obot || !soup || !soup->faces || !soup->vertices ||
	    soup->num_faces == 0 || soup->num_vertices == 0)
	return false;

    point_t smin, smax;
    bot_bbox(soup, smin, smax);
    vect_t sspan;
    VSUB2(sspan, smax, smin);
    const double diag = MAGNITUDE(sspan);
    if (diag <= SMALL_FASTF)
	return false;

    const double soup_area = bg_trimesh_area(soup->faces, soup->num_faces,
	reinterpret_cast<const point_t *>(soup->vertices), soup->num_vertices);

    struct rt_bot_repair_info def_rinfo = RT_BOT_REPAIR_INFO_INIT;
    def_rinfo.method = RT_BOT_REPAIR_DEFAULT;
    def_rinfo.strict = 1;
    struct rt_bot_internal *exact = NULL;
    const int def_ret = rt_bot_repair(&exact, soup, &def_rinfo);
    if (def_ret == 1)
	exact = rt_bot_dup(soup);
    if ((def_ret == 0 || def_ret == 1) && !def_rinfo.output_lint_fail &&
	    exact && exact->num_faces > 0 && bot_is_manifold(exact)) {
	double c_bbox_delta = 0.0;
	double c_area_ratio = 0.0;
	if (bot_geometry_preserved(exact, smin, smax, diag, soup_area,
		vopts.max_bbox_delta, vopts.min_area_ratio,
		&c_bbox_delta, &c_area_ratio)) {
	    bu_log("REPAIR: %s repaired directly via rt_bot_repair (faces=%zu->%zu, area_ratio=%.3f, bbox_delta=%.4gmm)\n",
		name ? name : "(unknown)", soup->num_faces, exact->num_faces,
		c_area_ratio, c_bbox_delta);
	    *obot = exact;
	    return true;
	}
	bu_log("REPAIR: %s direct rt_bot_repair collapsed geometry (bbox_delta=%.4gmm, area_ratio=%.2f); deferring to fallback\n",
	    name ? name : "(unknown)", c_bbox_delta, c_area_ratio);
    }
    if (exact)
	_tess_facetize_free_bot(exact);
    return false;
}

static bool
brep_fast_cdt_soup(struct rt_bot_internal *soup,
	const struct rt_db_internal *intern, const char *name,
	const struct bg_tess_tol *ttol, const struct bn_tol *tol,
	int max_time_sec)
{
    if (!soup || !intern || intern->idb_minor_type != ID_BREP || !intern->idb_ptr)
	return false;

    const struct rt_brep_internal *bi =
	static_cast<const struct rt_brep_internal *>(intern->idb_ptr);
    if (!bi->brep)
	return false;

    struct brep_cdt_fast_options fast_opts;
    brep_cdt_fast_options_default(&fast_opts);
    fast_opts.adaptive_quality = 0;
    fast_opts.allow_partial = 1;
    if (max_time_sec > 0)
	fast_opts.max_time_ms = static_cast<long>(max_time_sec) * 1000L;

    int *faces = NULL;
    int face_cnt = 0;
    vect_t *pnt_norms = NULL;
    point_t *pnts = NULL;
    int pntcnt = 0;
    struct brep_cdt_fast_report report;
    memset(&report, 0, sizeof(report));

    const int cdt_ret = brep_cdt_fast_ex(&faces, &face_cnt, &pnt_norms,
	&pnts, &pntcnt, bi->brep, -1, ttol, tol, &fast_opts, &report);
    if (pnt_norms) {
	bu_free(pnt_norms, "brep_fast_cdt pnt_norms");
	pnt_norms = NULL;
    }
    if ((cdt_ret != BREP_CDT_FAST_OK && cdt_ret != BREP_CDT_FAST_PARTIAL) ||
	    !faces || !pnts || face_cnt <= 0 || pntcnt <= 0) {
	bu_log("CDT: fast B-Rep CDT produced no mesh for %s (ret=%d, faces=%d, failed=%d)\n",
	    name ? name : "(unknown)", cdt_ret, face_cnt, report.failed_faces);
	if (faces)
	    bu_free(faces, "brep_fast_cdt faces");
	if (pnts)
	    bu_free(pnts, "brep_fast_cdt pnts");
	return false;
    }

    memset(soup, 0, sizeof(*soup));
    soup->magic = RT_BOT_INTERNAL_MAGIC;
    soup->mode = RT_BOT_SOLID;
    soup->orientation = RT_BOT_CCW;
    soup->num_vertices = static_cast<size_t>(pntcnt);
    soup->num_faces = static_cast<size_t>(face_cnt);
    soup->vertices = reinterpret_cast<fastf_t *>(pnts);
    soup->faces = faces;
    return true;
}

static int
vdb_reconstruct_soup(struct rt_bot_internal **obot,
	struct rt_bot_internal *soup, const char *name,
	const vdb_opts &vopts)
{
    if (!obot || !soup || !soup->faces || !soup->vertices ||
	    soup->num_faces == 0 || soup->num_vertices == 0)
	return BRLCAD_ERROR;

    const int64_t start_us = bu_gettime();
    const int64_t limit_us = (vopts.max_time > 0) ?
	static_cast<int64_t>(vopts.max_time) * 1000000LL : 0;

    point_t smin, smax;
    bot_bbox(soup, smin, smax);
    vect_t sspan;
    VSUB2(sspan, smax, smin);
    const double diag = MAGNITUDE(sspan);
    if (diag <= SMALL_FASTF)
	return BRLCAD_ERROR;

    const double soup_area = bg_trimesh_area(soup->faces, soup->num_faces,
	reinterpret_cast<const point_t *>(soup->vertices), soup->num_vertices);

    /* For high-aspect-ratio shapes in auto mode, transform into PCA frame with
     * anisotropic scaling so thin cross-sections get fine voxel resolution
     * without blowing up memory along the long axis. */
    VdbPcaFrame pca_frame;
    struct rt_bot_internal vdb_input = *soup;
    std::vector<fastf_t> scaled_verts;
    double vdb_diag = diag;
    double vdb_area = soup_area;
    if (vopts.voxel_size <= 0.0) {
	pca_frame = compute_vdb_pca_frame(soup);
	if (pca_frame.anisotropic) {
	    apply_vdb_pca_transform(scaled_verts, soup, pca_frame);
	    vdb_input.vertices = scaled_verts.data();
	    point_t vmin, vmax;
	    bot_bbox(&vdb_input, vmin, vmax);
	    vect_t vspan;
	    VSUB2(vspan, vmax, vmin);
	    vdb_diag = MAGNITUDE(vspan);
	    vdb_area = bg_trimesh_area(vdb_input.faces, vdb_input.num_faces,
		reinterpret_cast<const point_t *>(vdb_input.vertices), vdb_input.num_vertices);
	    bu_log("VDB: %s applying PCA anisotropic scale (%.2f, %.2f, %.2f)\n",
		name ? name : "(unknown)",
		pca_frame.scale[0], pca_frame.scale[1], pca_frame.scale[2]);
	}
    }

    const double est_thickness = (vopts.voxel_size <= 0.0) ?
	estimate_local_thickness(&vdb_input, vdb_diag) : 0.0;

    std::vector<double> candidate_voxels;
    if (vopts.voxel_size > 0.0) {
	candidate_voxels.push_back(vopts.voxel_size);
    } else {
	/* Cap narrow-band surface voxels (~6 voxels thick) at ~2M (~300-500k raw
	 * triangles) so OpenVDB, Manifold validation, and decimation finish well
	 * within the per-primitive time budget. */
	static const double MAX_BAND_VOXELS = 2000000.0;
	const double min_safe_vs = (vdb_area > SMALL_FASTF) ?
	    std::sqrt((vdb_area * 6.0) / MAX_BAND_VOXELS) : (vdb_diag / 1000.0);

	static const double auto_divisors[] = {100.0, 250.0, 500.0, 1000.0};
	for (size_t di = 0; di < sizeof(auto_divisors) / sizeof(auto_divisors[0]); di++) {
	    const double vs = vdb_diag / auto_divisors[di];
	    if (vs <= SMALL_FASTF || vs < min_safe_vs * 0.5)
		continue;
	    /* Always retain diag/100 as the first attempt so its narrow band can
	     * bridge tiny per-face CDT seam gaps; skip intermediate coarser
	     * divisors only when a thin wall is detected. */
	    if (di > 0 && est_thickness > SMALL_FASTF &&
		    vs > est_thickness * 1.5 && vs > min_safe_vs * 1.5)
		continue;
	    candidate_voxels.push_back(vs);
	}
	if (est_thickness > SMALL_FASTF) {
	    const double target_vs = std::max(est_thickness / 2.5, min_safe_vs);
	    if (candidate_voxels.empty() || target_vs < candidate_voxels.back() * 0.85) {
		candidate_voxels.push_back(target_vs);
		bu_log("VDB: %s detected thin wall ~%.4gmm (scaled); adding target voxel=%.4gmm\n",
		    name ? name : "(unknown)", est_thickness, target_vs);
	    }
	}
	if (candidate_voxels.empty() && min_safe_vs > SMALL_FASTF)
	    candidate_voxels.push_back(min_safe_vs);
    }

    struct rt_bot_internal *repaired = NULL;
    double active_voxel_size = 0.0;
    bool have_prev_low_area = false;
    double prev_low_area_voxel = 0.0;
    double prev_low_area_ratio = 0.0;
    static const double CONVERGED_MIN_AREA_RATIO = 0.15;
    static const double CONVERGED_AREA_DELTA = 0.10;
    static const double CONVERGED_NEAR_THRESHOLD_FRAC = 0.90;
    static const double CONVERGED_VOXEL_STEP = 0.65;
    static const double CONVERGED_MAX_DEV_FRAC = 0.05;
    static const double CONVERGED_RMS_DEV_FRAC = 0.015;
    for (size_t attempt = 0; attempt < candidate_voxels.size(); attempt++) {
	if (attempt > 0 && limit_us > 0 && (bu_gettime() - start_us) >= limit_us) {
	    bu_log("VDB: time limit reached before finer voxel retry for %s\n",
		name ? name : "(unknown)");
	    break;
	}
	struct rt_bot_repair_info rinfo = RT_BOT_REPAIR_INFO_INIT;
	rinfo.method = RT_BOT_REPAIR_OPENVDB;
	rinfo.strict = 0;
	rinfo.voxel_size = candidate_voxels[attempt];

	struct rt_bot_internal *cand = NULL;
	const int repair_ret = rt_bot_repair(&cand, &vdb_input, &rinfo);
	if (repair_ret == 0 && cand && cand->num_faces > 0) {
	    if (pca_frame.anisotropic)
		invert_vdb_pca_transform(cand, pca_frame);
	    if (bot_is_manifold(cand)) {
		/* In auto mode, reject coarse voxelizations that collapse thin
		 * features into a tiny stub; retry at a finer voxel size or reject
		 * rather than emitting a severely truncated approximation.
		 * However, solids with internal/overlapping faces or fine helical
		 * threads have an intrinsic outer-hull area ratio below 0.5: when
		 * the bounding box is preserved, area_ratio converges across a
		 * significant voxel refinement, and surface deviation stays tight,
		 * the reconstruction has not collapsed and is safe to accept. */
		if (vopts.voxel_size <= 0.0) {
		    double c_bbox_delta = 0.0;
		    double c_area_ratio = 0.0;
		    if (!bot_geometry_preserved(cand, smin, smax, diag, soup_area,
			    vopts.max_bbox_delta, vopts.min_area_ratio,
			    &c_bbox_delta, &c_area_ratio)) {
			const bool bbox_ok = (c_bbox_delta <= diag * vopts.max_bbox_delta);
			bool converged_accept = false;
			if (bbox_ok && c_area_ratio >= CONVERGED_MIN_AREA_RATIO) {
			    const bool refined_step = have_prev_low_area &&
				candidate_voxels[attempt] <= prev_low_area_voxel * CONVERGED_VOXEL_STEP;
			    const bool area_converged = refined_step &&
				(std::fabs(c_area_ratio - prev_low_area_ratio) <= CONVERGED_AREA_DELTA ||
				 c_area_ratio >= vopts.min_area_ratio * CONVERGED_NEAR_THRESHOLD_FRAC);
			    if (area_converged) {
				const MeshQualityMetrics m = compute_mesh_quality_metrics(
				    soup, cand, candidate_voxels[attempt], diag);
				if (m.max_dev <= diag * CONVERGED_MAX_DEV_FRAC &&
					m.rms_dev <= diag * CONVERGED_RMS_DEV_FRAC) {
				    bu_log("VDB: %s voxel=%.4gmm converged with low area_ratio=%.2f (prev=%.2f, bbox_delta=%.4gmm, max_dev=%.4gmm, rms_dev=%.4gmm); accepting\n",
					name ? name : "(unknown)", candidate_voxels[attempt],
					c_area_ratio, prev_low_area_ratio,
					c_bbox_delta, m.max_dev, m.rms_dev);
				    converged_accept = true;
				}
			    }
			    have_prev_low_area = true;
			    prev_low_area_voxel = candidate_voxels[attempt];
			    prev_low_area_ratio = c_area_ratio;
			}
			if (!converged_accept) {
			    bu_log("VDB: %s voxel=%.4gmm collapsed geometry (bbox_delta=%.4gmm, area_ratio=%.2f)%s\n",
				name ? name : "(unknown)", candidate_voxels[attempt],
				c_bbox_delta, c_area_ratio,
				(attempt + 1 < candidate_voxels.size()) ? "; retrying finer" : "; rejecting");
			    _tess_facetize_free_bot(cand);
			    continue;
			}
		    }
		}
		repaired = cand;
		active_voxel_size = candidate_voxels[attempt];
		break;
	    }
	}
	if (cand)
	    _tess_facetize_free_bot(cand);
    }

    /* If PCA anisotropic scaling stretched a seam gap causing all scaled
     * attempts to leak, fall back to unscaled diag/100 where the wider
     * isotropic narrow band can bridge the seam cleanly. */
    bool used_pca_scale = pca_frame.anisotropic;
    if (!repaired && pca_frame.anisotropic && vopts.voxel_size <= 0.0 &&
	    (limit_us <= 0 || (bu_gettime() - start_us) < limit_us)) {
	const double unscaled_vs = diag / 100.0;
	if (unscaled_vs > SMALL_FASTF) {
	    struct rt_bot_repair_info rinfo = RT_BOT_REPAIR_INFO_INIT;
	    rinfo.method = RT_BOT_REPAIR_OPENVDB;
	    rinfo.strict = 0;
	    rinfo.voxel_size = unscaled_vs;
	    struct rt_bot_internal *cand = NULL;
	    const int repair_ret = rt_bot_repair(&cand, soup, &rinfo);
	    if (repair_ret == 0 && cand && cand->num_faces > 0 && bot_is_manifold(cand)) {
		double c_bbox_delta = 0.0, c_area_ratio = 0.0;
		if (bot_geometry_preserved(cand, smin, smax, diag, soup_area,
			vopts.max_bbox_delta, vopts.min_area_ratio,
			&c_bbox_delta, &c_area_ratio)) {
		    repaired = cand;
		    active_voxel_size = unscaled_vs;
		    used_pca_scale = false;
		} else {
		    _tess_facetize_free_bot(cand);
		}
	    } else if (cand) {
		_tess_facetize_free_bot(cand);
	    }
	}
    }

    if (!repaired) {
	bu_log("VDB: OpenVDB reconstruction failed for %s\n",
	    name ? name : "(unknown)");
	return BRLCAD_ERROR;
    }

    const size_t raw_faces = repaired->num_faces;
    const double eff_world_voxel = used_pca_scale ?
	(active_voxel_size / pca_frame.max_scale) : active_voxel_size;
    const bool time_for_decimate = (limit_us <= 0) ||
	((bu_gettime() - start_us) < (limit_us * 7) / 10);
    if (vopts.decimate && time_for_decimate) {
	const fastf_t dec_feature = (vopts.decimate_feature_size > 0.0) ?
	    vopts.decimate_feature_size : static_cast<fastf_t>(eff_world_voxel);
	struct rt_bot_internal *dec_copy = rt_bot_dup(repaired);
	struct rt_bot_internal *decimated = dec_copy ?
	    _tess_facetize_decimate(dec_copy, dec_feature) : NULL;
	if (decimated && decimated->num_faces > 0 &&
		decimated->num_faces < repaired->num_faces &&
		bot_is_manifold(decimated)) {
	    _tess_facetize_free_bot(repaired);
	    repaired = decimated;
	} else if (decimated) {
	    _tess_facetize_free_bot(decimated);
	}
    }

    log_vdb_quality_metrics(name, soup, repaired, raw_faces,
	eff_world_voxel, diag);

    *obot = repaired;
    return BRLCAD_OK;
}

static int
brep_fast_vdb_tessellate(struct rt_bot_internal **obot,
	const struct rt_db_internal *intern, const char *name,
	const struct bg_tess_tol *ttol, const struct bn_tol *tol,
	const vdb_opts &vopts)
{
    struct rt_bot_internal soup;
    if (!brep_fast_cdt_soup(&soup, intern, name, ttol, tol, vopts.max_time))
	return BRLCAD_ERROR;

    const int ret = vdb_reconstruct_soup(obot, &soup, name, vopts);
    bu_free(soup.faces, "brep_fast_cdt faces");
    bu_free(soup.vertices, "brep_fast_cdt pnts");
    return ret;
}

static int
brep_plate_to_vol(struct rt_bot_internal **obot,
	const struct rt_db_internal *intern, const char *name,
	double thickness, int nocos, const struct bg_tess_tol *ttol,
	const struct bn_tol *tol)
{
    struct rt_bot_internal pbot;
    if (!brep_fast_cdt_soup(&pbot, intern, name, ttol, tol, 0))
	return BRLCAD_ERROR;

    std::vector<fastf_t> thicknesses(pbot.num_faces,
	static_cast<fastf_t>(thickness));
    pbot.mode = nocos ? RT_BOT_PLATE_NOCOS : RT_BOT_PLATE;
    pbot.orientation = RT_BOT_UNORIENTED;
    pbot.thickness = thicknesses.data();

    const fastf_t bot_area = bg_trimesh_area(pbot.faces, pbot.num_faces,
	reinterpret_cast<const point_t *>(pbot.vertices), pbot.num_vertices);
    const int ret = rt_bot_plate_to_vol(obot, &pbot, 0, 1, 0.1 * bot_area, 0.2);

    bu_free(pbot.faces, "brep_fast_cdt faces");
    bu_free(pbot.vertices, "brep_fast_cdt pnts");
    return (ret == 0) ? BRLCAD_OK : BRLCAD_ERROR;
}

static int
dp_tessellate(struct rt_bot_internal **obot, struct bu_vls *method_flag, struct ged *gedp, struct directory *dp, tess_opts *s, FacetizeBotParts *parts = nullptr)
{
    if (!s || !obot || !method_flag || !gedp || !dp)
	return BRLCAD_ERROR;

    struct db_i *dbip = gedp->dbip;

    std::set<std::string> mset;
    for (size_t i = 0; i < s->method_opts.methods.size(); i++) {
	mset.insert(s->method_opts.methods[i]);
    }

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, dbip, NULL) < 0) {
	bu_log("rt_db_get_internal failed for %s\n", dp->d_namep);
	return BRLCAD_ERROR;
    }

    struct rt_pnts_internal *pnts = NULL;
    struct rt_bot_internal *bot = NULL;
    struct rt_bot_internal *nmg_raw_soup = NULL;
    bool best_effort_source = false;
    int propVal;
    int ret = BRLCAD_OK;

    switch (intern.idb_minor_type) {
	// If we've got no-volume objects, they get an empty Manifold -
	// they can be safely treated as a no-op in any of the booleans
	case ID_ANNOT:
	case ID_BINUNIF:
	case ID_CONSTRAINT:
	case ID_DATUM:
	case ID_GRIP:
	case ID_JOINT:
	case ID_MATERIAL:
	case ID_SCRIPT:
	case ID_SKETCH:
	    ret = BRLCAD_OK;
	    goto dp_tessellate_cleanup;
	case ID_PNTS:
	    // At this low level, allow point processing methods to have a
	    // crack at a point primitive to wrap it in a mesh.  If we don't
	    // want facetize generating a mesh from a pnts object during a
	    // general tree walk, we should skip point objects at the higher
	    // level.  Even if we don't want to have facetize turn pnts objects
	    // into meshes (which we probably don't), that is a capability we
	    // will most likely want to expose through the pnts command - which
	    // will make this executable useful to more than just facetize.
	    if (mset.find(std::string("SPSR")) == mset.end()) {
		ret = BRLCAD_OK;
		goto dp_tessellate_cleanup;
	    }

	    // If we are going to try a pnts wrapping, there are only a few
	    // candidates in the fallback methods list that we can use.
	    mset.erase(std::string("NMG"));
	    mset.erase(std::string("MDC_MESH"));
	    mset.erase(std::string("VDB"));
	    mset.erase(std::string("MDC"));

	    // point the pnts arguments to the internal point data
	    pnts = (struct rt_pnts_internal *)intern.idb_ptr;

	    goto pnt_sampling_methods;
	case ID_HALF:
	    // Halfspace objects are handled specially by BRL-CAD.
	    ret = BRLCAD_OK;
	    goto dp_tessellate_cleanup;
	case ID_BOT:
	    bot = (struct rt_bot_internal *)(intern.idb_ptr);
	    propVal = (int)rt_bot_propget(bot, "type");
	    // Surface meshes are zero volume, and thus no-op
	    if (propVal == RT_BOT_SURFACE) {
		ret = BRLCAD_OK;
		goto dp_tessellate_cleanup;
	    }
	    // Plate mode BoTs need an explicit volume representation
	    if (propVal == RT_BOT_PLATE || propVal == RT_BOT_PLATE_NOCOS) {
		bu_vls_sprintf(method_flag, "PLATE");
		fastf_t bot_area = bg_trimesh_area(bot->faces, bot->num_faces, (const point_t *)bot->vertices, bot->num_vertices);
		ret = rt_bot_plate_to_vol(obot, bot, 0, 1, 0.1*bot_area, 0.2);
		goto dp_tessellate_cleanup;
	    }
	    // Volumetric bot - if it can be manifold we're good, but if
	    // not we need to try and repair it.
	    if (!bot_is_manifold(bot)) {
		best_effort_source = true;
		if (mset.find("NMG") != mset.end()) {
		    // Try exact topological repair first during the initial pass.
		    struct rt_bot_repair_info settings = RT_BOT_REPAIR_INFO_INIT;
		    // We're aggressive preparing facetize inputs, since non-lint-passing
		    // "repairs" may still be enough to allow booleans to succeed.
		    settings.strict = 0;
		    bu_vls_sprintf(method_flag, "REPAIR");
		    ret = rt_bot_repair(obot, bot, &settings);
		}
	    } else {
		// Already a valid BoT - tessellate is a no-op.
		*obot = NULL;
		ret = BRLCAD_OK;
		goto dp_tessellate_cleanup;
	    }
	    break;
	case ID_BREP:
	    if (rt_brep_plate_mode(&intern)) {
		double pthickness = 0.0;
		int nocos = 0;
		rt_brep_plate_mode_getvals(&pthickness, &nocos, &intern);
		if (pthickness <= VUNITIZE_TOL) {
		    // Zero-thickness plate-mode B-Rep (open surface): no-op like RT_BOT_SURFACE.
		    *obot = NULL;
		    ret = BRLCAD_OK;
		    goto dp_tessellate_cleanup;
		}
		bu_vls_sprintf(method_flag, "PLATE");
		ret = brep_plate_to_vol(obot, &intern, dp->d_namep,
		    pthickness, nocos, &s->nmg_options.ttol, &s->nmg_options.tol);
		goto dp_tessellate_cleanup;
	    }
	    break;
	default:
	    break;
    }

    if (ret == BRLCAD_OK && *obot) {
	// If we already have the output bot, return
	goto dp_tessellate_cleanup;
    }

    if (mset.find("NMG") != mset.end() && intern.idb_minor_type != ID_BOT) {
	if (intern.idb_minor_type == ID_BREP) {
	    /* CDT already produces an indexed mesh. Keep its vertices and
	     * incidence intact for the Boolean backend. */
	    ret = brep_tessellate(obot, &intern, dp->d_namep, &s->nmg_options.ttol);
	} else {
	    ret = _nmg_tessellate(obot, &nmg_raw_soup, &intern, s);
	}
	if (ret == BRLCAD_OK) {
	    bu_vls_sprintf(method_flag, "NMG");
	    goto dp_tessellate_cleanup;
	}
	if (intern.idb_minor_type == ID_BREP && parts &&
		brep_contact_partition(*parts, &intern, dp->d_namep, &s->nmg_options.ttol)) {
	    ret = BRLCAD_OK;
	    goto dp_tessellate_cleanup;
	}
	if (intern.idb_minor_type == ID_BREP &&
		_brep_csg_tessellate(obot, gedp, dp, s) == BRLCAD_OK) {
	    bu_vls_sprintf(method_flag, "NMG_BREP_CSG");
	    ret = BRLCAD_OK;
	    goto dp_tessellate_cleanup;
	}
	/* Try exact topological repair on the soup before handing off to
	 * approximating methods (MDC_MESH / VDB), matching ID_BOT REPAIR. */
	if (intern.idb_minor_type == ID_BREP) {
	    struct rt_bot_internal brep_soup;
	    if (brep_fast_cdt_soup(&brep_soup, &intern, dp->d_namep,
		    &s->nmg_options.ttol, &s->nmg_options.tol,
		    s->nmg_options.max_time)) {
		const bool repaired = try_exact_soup_repair(obot, &brep_soup,
		    dp->d_namep, s->vdb_options);
		bu_free(brep_soup.faces, "brep_fast_cdt faces");
		bu_free(brep_soup.vertices, "brep_fast_cdt pnts");
		if (repaired) {
		    bu_vls_sprintf(method_flag, "REPAIR");
		    ret = BRLCAD_OK;
		    goto dp_tessellate_cleanup;
		}
	    }
	} else if (nmg_raw_soup &&
		try_exact_soup_repair(obot, nmg_raw_soup, dp->d_namep, s->vdb_options)) {
	    bu_vls_sprintf(method_flag, "REPAIR");
	    ret = BRLCAD_OK;
	    goto dp_tessellate_cleanup;
	}
    }

    if (mset.find(std::string("MDC_MESH")) != mset.end()) {
	const struct rt_bot_internal *mdc_soup =
	    (intern.idb_minor_type == ID_BOT) ? bot : nmg_raw_soup;
	ret = mdc_soup_mesh(obot, dbip, dp->d_namep, s, mdc_soup);
	if (ret == BRLCAD_OK) {
	    bu_vls_sprintf(method_flag, "MDC_MESH");
	    goto dp_tessellate_cleanup;
	}
    }

    if (mset.find(std::string("VDB")) != mset.end()) {
	if (intern.idb_minor_type == ID_BREP) {
	    ret = brep_fast_vdb_tessellate(obot, &intern, dp->d_namep,
		&s->nmg_options.ttol, &s->nmg_options.tol, s->vdb_options);
	} else if (intern.idb_minor_type == ID_BOT && bot) {
	    ret = vdb_reconstruct_soup(obot, bot, dp->d_namep, s->vdb_options);
	} else if (intern.idb_meth && intern.idb_meth->ft_tessellate) {
	    if (!nmg_raw_soup)
		(void)_nmg_tessellate_raw(&nmg_raw_soup, &intern, s);
	    if (nmg_raw_soup) {
		ret = vdb_reconstruct_soup(obot, nmg_raw_soup, dp->d_namep,
		    s->vdb_options);
	    } else {
		ret = BRLCAD_ERROR;
	    }
	} else {
	    ret = BRLCAD_ERROR;
	}
	if (ret == BRLCAD_OK) {
	    bu_vls_sprintf(method_flag, "VDB");
	    goto dp_tessellate_cleanup;
	}
    }

    if (mset.find(std::string("MDC")) != mset.end()) {
	ret = mdc_mesh(obot, dbip, dp->d_namep, s);
	if (ret == BRLCAD_OK) {
	    bu_vls_sprintf(method_flag, "MDC");
	    goto dp_tessellate_cleanup;
	}
    }

pnt_sampling_methods:

    if (mset.find(std::string("SPSR")) != mset.end()) {
	ret = spsr_mesh(obot, dbip, dp->d_namep, pnts,
	    best_effort_source, s);
	if (ret == BRLCAD_OK) {
	    bu_vls_sprintf(method_flag, "SPSR");
	    goto dp_tessellate_cleanup;
	}
    }

    bu_vls_sprintf(method_flag, "FAIL");

    {
	std::ostringstream methods;
	for (std::set<std::string>::iterator it = mset.begin(); it != mset.end(); ++it) {
	    if (it != mset.begin())
		methods << ", ";
	    methods << *it;
	}
	std::string method_list = methods.str();
	bu_log("FACETIZE_PROCESS: failed to tessellate %s (%s) with active method(s): %s. Try a different --methods list, increase the method max_time, or inspect the primitive with 'lint'.\n",
		dp->d_namep,
		intern.idb_meth ? intern.idb_meth->ft_label : "unknown",
		method_list.empty() ? "none" : method_list.c_str());
    }
    ret = BRLCAD_ERROR;

dp_tessellate_cleanup:
    if (nmg_raw_soup)
	_tess_facetize_free_bot(nmg_raw_soup);
    if (ret != BRLCAD_OK && *obot) {
	_tess_facetize_free_bot(*obot);
	*obot = NULL;
    }
    rt_db_free_internal(&intern);
    return ret;
}

void
print_methods_info()
{
    nmg_opts nopts;
    vdb_opts vdbopts;
    mdc_opts mdcopts;
    spsr_opts spsropts;

    std::string info;
    info.append(nopts.print_options_help());
    info.append(std::string("\n"));
    info.append(vdbopts.print_options_help());
    info.append(std::string("\n"));
    info.append(mdcopts.print_options_help());
    info.append(std::string("\n"));
    info.append(spsropts.print_options_help());
    fprintf(stdout, "%s\n", info.c_str());
}

void
print_tess_methods()
{
    fprintf(stdout, "NMG MDC_MESH VDB MDC SPSR\n");
}

static int
facetize_server_request(struct ged *gedp, struct db_i *result_dbip,
	const FacetizeWorkerRequest &request,
	FacetizeWorkerServer &worker_channel, bool *result_sent)
{
    const bool preserve_leaf = request.operation == FacetizeWorkerOperation::TessellateLeaf;
    if (!gedp || !result_sent || (preserve_leaf && !result_dbip) ||
	    (!preserve_leaf && request.operation != FacetizeWorkerOperation::TessellatePrimitive) ||
	    request.input_names.size() != 1)
	return BRLCAD_ERROR;
    *result_sent = false;

    if (!request.primitive.cache_directory.empty()) {
	bu_mkdir(request.primitive.cache_directory.c_str());
	if (bu_setenv("BU_DIR_CACHE",
		request.primitive.cache_directory.c_str(), 1) != 0)
	    return BRLCAD_ERROR;
    }

    tess_opts options;
    options.method_opts.methods = request.primitive.methods;
    for (const std::string &option_string :
	    request.primitive.method_options) {
	const char *option = option_string.c_str();
	if (_tess_method_opts(NULL, 1, &option, &options.method_opts) != 1)
	    return BRLCAD_ERROR;
    }
    method_setup(&options);
    if (request.primitive.point_limit > 0) {
	options.spsr_options.max_pnts = request.primitive.point_limit;
    }

    const char *object_name = request.input_names.front().c_str();
    struct directory *dp = db_lookup(gedp->dbip, object_name, LOOKUP_QUIET);
    if (!dp || dp->d_major_type != DB5_MAJORTYPE_BRLCAD)
	return BRLCAD_ERROR;

    if (preserve_leaf && facetize_partition_result(gedp->dbip, dp))
	return BRLCAD_OK;

    struct rt_bot_internal *obot = NULL;
    struct bu_vls method = BU_VLS_INIT_ZERO;
    FacetizeBotParts parts = {};
    int ret = dp_tessellate(&obot, &method, gedp, dp, &options,
	    preserve_leaf ? &parts : nullptr);
    if (ret == BRLCAD_OK && (obot || parts.front())) {
	// Waiting here lets the parent stop an over-time tessellation without
	// risking a partially replaced object in the working database.
	facetize_test_fault(FACETIZE_TEST_FAULT_TESS_READY, object_name);
	size_t payload_size = facetize_bot_payload_size(obot);
	for (const struct rt_bot_internal *part : parts)
	    facetize_payload_add(&payload_size, 1, facetize_bot_payload_size(part));
	if (!worker_channel.send_write_ready(payload_size,
		facetize_resident_size()) ||
		!worker_channel.receive_write_proceed() ||
		!worker_channel.send_write_started()) {
	    ret = BRLCAD_ERROR;
	} else {
	    struct db_i *output_dbip = result_dbip ? result_dbip : gedp->dbip;
	    const char *output_name = result_dbip ?
		FACETIZE_WORKER_RESULT_OBJECT : object_name;
	    if (parts.front()) {
		// Publish the fixed-name result only after staging the second BoT.
		ret = _tess_facetize_write_bot(result_dbip, parts.back(),
		    FACETIZE_WORKER_PART_OBJECT, FACETIZE_PARTITION_METHOD);
		parts.back() = nullptr;
		if (ret == BRLCAD_OK) {
		    ret = _tess_facetize_write_bot(result_dbip, parts.front(),
			output_name, FACETIZE_PARTITION_METHOD);
		    parts.front() = nullptr;
		}
	    } else {
		ret = _tess_facetize_write_bot(output_dbip, obot, output_name,
			bu_vls_cstr(&method));
		obot = nullptr;
	    }
	    if (result_dbip && ret == BRLCAD_OK)
		facetize_test_fault(FACETIZE_TEST_FAULT_STAGE_DONE,
			object_name);
	    if (!worker_channel.send_write_result(ret,
		    facetize_resident_size())) {
		ret = BRLCAD_ERROR;
	    } else {
		*result_sent = true;
	    }
	}
    }
    _tess_facetize_free_bot(obot);
    for (struct rt_bot_internal *part : parts)
	_tess_facetize_free_bot(part);
    bu_vls_free(&method);
    return ret;
}

static int
facetize_server(const char *work_file, const char *result_file)
{
    int server_status = BRLCAD_OK;
    setvbuf(stdout, NULL, _IONBF, 0);

    struct ged *gedp = ged_open("db", work_file, 1);
    if (!gedp)
	return BRLCAD_ERROR;
    /* Staged workers share this file, and the parent restores the working
     * database from it after a failed write. */
    if (result_file)
	gedp->dbip->dbi_read_only = 1;

    struct db_i *result_dbip = result_file ?
	db_create(result_file, BRLCAD_DB_FORMAT_LATEST) : NULL;
    if (result_file && !result_dbip) {
	ged_close(gedp);
	return BRLCAD_ERROR;
    }

    FacetizeWorkerServer worker_channel(stdin, stdout);
    while (true) {
	FacetizeWorkerRequest request;
	FacetizeWorkerReadResult read_result =
	    worker_channel.receive_request(request);
	if (read_result == FacetizeWorkerReadResult::End)
	    break;
	if (read_result == FacetizeWorkerReadResult::Error) {
	    server_status = BRLCAD_ERROR;
	    break;
	}

	bool result_sent = false;
	int ret = facetize_server_request(gedp, result_dbip,
		request, worker_channel, &result_sent);
	if (!result_sent && !worker_channel.send_tessellation_result(ret,
		facetize_resident_size())) {
	    server_status = BRLCAD_ERROR;
	    break;
	}
    }

    if (result_dbip)
	db_close(result_dbip);
    ged_close(gedp);
    return server_status;
}

static int
facetize_validation_server(const char *source_file)
{
    if (!source_file)
	return BRLCAD_ERROR;

    setvbuf(stdout, NULL, _IONBF, 0);
    struct db_i *dbip = db_open(source_file, DB_OPEN_READONLY);
    if (!dbip)
	return BRLCAD_ERROR;
    if (db_dirbuild(dbip) < 0) {
	db_close(dbip);
	return BRLCAD_ERROR;
    }

    int server_status = BRLCAD_OK;
    FacetizeWorkerServer channel(stdin, stdout);
    while (true) {
	FacetizeWorkerRequest request;
	FacetizeWorkerReadResult read_result =
	    channel.receive_request(request);
	if (read_result == FacetizeWorkerReadResult::End)
	    break;
	if (read_result == FacetizeWorkerReadResult::Error ||
		request.operation != FacetizeWorkerOperation::ValidateCsg ||
		request.input_names.size() != 1) {
	    server_status = BRLCAD_ERROR;
	    break;
	}

	const std::string &object_name = request.input_names.front();
	double surface_area = -1.0;
	double volume = -1.0;
	long crossings = facetize_csg_metrics(dbip, object_name.c_str(),
		&surface_area, &volume);
	int result = (crossings >= 0) ? BRLCAD_OK : BRLCAD_ERROR;
	if (!channel.send_csg_result(result, crossings, surface_area, volume,
		facetize_resident_size())) {
	    server_status = BRLCAD_ERROR;
	    break;
	}
    }

    db_close(dbip);
    return server_status;
}

static int
facetize_region_server_request(struct _ged_facetize_state *state,
	struct db_i *work_dbip, struct rt_wdb *work_wdbp,
	struct db_i *staging_dbip, struct rt_wdb *staging_wdbp,
	const char *object_name, FacetizeWorkerServer &channel,
	bool *result_sent)
{
    if (!state || !work_dbip || !work_wdbp || !staging_dbip ||
	    !staging_wdbp || !object_name || !result_sent)
	return BRLCAD_ERROR;
    *result_sent = false;

    struct db_i *result_dbip = db_create_inmem();
    if (!result_dbip)
	return BRLCAD_ERROR;

    const char *inputs[] = {object_name};
    int ret = _ged_facetize_booleval_tri_to_db(state, work_dbip,
	    work_wdbp, 1, inputs, FACETIZE_WORKER_RESULT_OBJECT, &rt_vlfree,
	    result_dbip, 0, 0);
    struct rt_db_internal result_internal;
    RT_DB_INTERNAL_INIT(&result_internal);
    bool result_internal_consumed = false;
    struct directory *result_dp = (ret == BRLCAD_OK) ?
	db_lookup(result_dbip, FACETIZE_WORKER_RESULT_OBJECT, LOOKUP_QUIET) :
	RT_DIR_NULL;
    if (!result_dp || result_dp->d_minor_type != ID_BOT ||
	    rt_db_get_internal(&result_internal, result_dp, result_dbip,
		NULL) < 0) {
	ret = BRLCAD_ERROR;
    }

    if (ret == BRLCAD_OK) {
	struct rt_bot_internal *result_bot =
	    (struct rt_bot_internal *)result_internal.idb_ptr;
	size_t payload_size = facetize_bot_payload_size(result_bot);
	if (!channel.send_region_write_ready(payload_size,
		facetize_resident_size(), state->tolerated_failures) ||
		!channel.receive_write_proceed() ||
		!channel.send_write_started()) {
	    ret = BRLCAD_ERROR;
	} else {
	    struct directory *old_dp = db_lookup(staging_dbip,
		    FACETIZE_WORKER_RESULT_OBJECT, LOOKUP_QUIET);
	    if (old_dp && (db_delete(staging_dbip, old_dp) != 0 ||
		    db_dirdelete(staging_dbip, old_dp) != 0)) {
		ret = BRLCAD_ERROR;
	    } else {
		ret = wdb_put_internal(staging_wdbp,
			FACETIZE_WORKER_RESULT_OBJECT, &result_internal,
			1.0);
		result_internal_consumed = true;
	    }
	    if (!channel.send_write_result(ret, facetize_resident_size()))
		ret = BRLCAD_ERROR;
	    else
		*result_sent = true;
	}
    }

    if (!result_internal_consumed && result_internal.idb_ptr)
	rt_db_free_internal(&result_internal);
    db_close(result_dbip);
    return ret;
}

static int
facetize_region_server(const char *work_file, const char *source_file,
	const char *result_file)
{
    if (!work_file || !source_file || !result_file)
	return BRLCAD_ERROR;

    setvbuf(stdout, NULL, _IONBF, 0);
    struct db_i *work_dbip = db_open(work_file, DB_OPEN_READONLY);
    struct db_i *source_dbip = db_open(source_file, DB_OPEN_READONLY);
    if (!work_dbip || !source_dbip) {
	if (work_dbip)
	    db_close(work_dbip);
	if (source_dbip)
	    db_close(source_dbip);
	return BRLCAD_ERROR;
    }
    if (db_dirbuild(work_dbip) < 0 || db_dirbuild(source_dbip) < 0) {
	db_close(source_dbip);
	db_close(work_dbip);
	return BRLCAD_ERROR;
    }
    db_update_nref(work_dbip);

    struct rt_wdb *work_wdbp = wdb_dbopen(work_dbip,
	    RT_WDB_TYPE_DB_DEFAULT);
    if (!work_wdbp) {
	db_close(source_dbip);
	db_close(work_dbip);
	return BRLCAD_ERROR;
    }

    (void)bu_file_delete(result_file);
    struct db_i *staging_dbip = db_create(result_file,
	    BRLCAD_DB_FORMAT_LATEST);
    struct rt_wdb *staging_wdbp = staging_dbip ?
	wdb_dbopen(staging_dbip, RT_WDB_TYPE_DB_DEFAULT) : NULL;
    if (!staging_dbip || !staging_wdbp) {
	if (staging_dbip)
	    db_close(staging_dbip);
	db_close(source_dbip);
	db_close(work_dbip);
	return BRLCAD_ERROR;
    }

    struct bu_vls failure_message = BU_VLS_INIT_ZERO;
    struct bu_vls tolerated_failure_log = BU_VLS_INIT_ZERO;
    struct _ged_facetize_state state = {};
    state.verbosity = -1;
    state.failure_msg = &failure_message;
    state.tolerated_failure_log = &tolerated_failure_log;
    state.dbip = source_dbip;

    int server_status = BRLCAD_OK;
    FacetizeWorkerServer channel(stdin, stdout);
    while (true) {
	FacetizeWorkerRequest request;
	FacetizeWorkerReadResult read_result =
	    channel.receive_request(request);
	if (read_result == FacetizeWorkerReadResult::End)
	    break;
	if (read_result == FacetizeWorkerReadResult::Error ||
		request.operation != FacetizeWorkerOperation::EvaluateRegion ||
		request.input_names.size() != 1) {
	    server_status = BRLCAD_ERROR;
	    break;
	}

	const std::string &object_name = request.input_names.front();
	state.no_empty = request.region.no_empty;
	state.no_fixup = request.region.no_fixup;
	state.tolerate_failures = request.region.tolerate_failures;
	state.error_flag = 0;
	state.facetize_tree = NULL;
	state.tolerated_failures = 0;
	state.tolerated_failure_details = 0;
	state.tolerated_failure_omitted = 0;
	bu_vls_trunc(&failure_message, 0);
	bu_vls_trunc(&tolerated_failure_log, 0);
	bool result_sent = false;
	int ret = facetize_region_server_request(&state, work_dbip,
		work_wdbp, staging_dbip, staging_wdbp, object_name.c_str(),
		channel, &result_sent);
	if (ret != BRLCAD_OK && bu_vls_strlen(&failure_message))
	    bu_log("FACETIZE: region Boolean evaluation failed for %s: %s\n",
		    object_name.c_str(), bu_vls_cstr(&failure_message));
	if (!result_sent && !channel.send_tessellation_result(ret,
		facetize_resident_size())) {
	    server_status = BRLCAD_ERROR;
	    break;
	}
    }

    bu_vls_free(&tolerated_failure_log);
    bu_vls_free(&failure_message);
    db_close(staging_dbip);
    db_close(source_dbip);
    db_close(work_dbip);
    return server_status;
}

static int
facetize_writer(const char *work_file)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    struct db_i *dbip = db_open(work_file, DB_OPEN_READWRITE);
    if (!dbip)
	return BRLCAD_ERROR;
    if (db_dirbuild(dbip) < 0) {
	db_close(dbip);
	return BRLCAD_ERROR;
    }

    int writer_status = BRLCAD_OK;
    FacetizeWorkerServer channel(stdin, stdout);
    while (true) {
	FacetizeCommitRequest request;
	FacetizeWorkerReadResult read_result = channel.receive_commit(request);
	if (read_result == FacetizeWorkerReadResult::End)
	    break;
	if (read_result == FacetizeWorkerReadResult::Error ||
		!channel.send_write_ready(request.payload_size,
		    facetize_resident_size())) {
	    writer_status = BRLCAD_ERROR;
	    break;
	}
	facetize_test_fault(FACETIZE_TEST_FAULT_WRITER_PROCEED,
		request.object_name.c_str());
	if (!channel.receive_write_proceed()) {
	    writer_status = BRLCAD_ERROR;
	    break;
	}
	if (!channel.send_write_started()) {
	    writer_status = BRLCAD_ERROR;
	    break;
	}

	int ret = facetize_transfer_staged_object(dbip,
		request.result_file.c_str(), request.object_name.c_str(), ID_BOT, true);
	if (ret == BRLCAD_OK)
	    facetize_test_fault(FACETIZE_TEST_FAULT_WRITER_DONE,
		    request.object_name.c_str());
	if (!channel.send_write_result(ret, facetize_resident_size())) {
	    writer_status = BRLCAD_ERROR;
	    break;
	}
    }

    db_close(dbip);
    return writer_status;
}

static int
facetize_nmg_server(const char *source_file, const char *result_file)
{
    if (!source_file || !result_file)
	return BRLCAD_ERROR;

    setvbuf(stdout, NULL, _IONBF, 0);
    struct ged *gedp = ged_open("db", source_file, 1);
    if (!gedp)
	return BRLCAD_ERROR;

    struct db_i *result_dbip = db_create(result_file,
	    BRLCAD_DB_FORMAT_LATEST);
    if (!result_dbip) {
	ged_close(gedp);
	return BRLCAD_ERROR;
    }

    FacetizeWorkerServer channel(stdin, stdout);
    FacetizeWorkerRequest request;
    FacetizeWorkerReadResult read_result = channel.receive_request(request);
    int server_status = BRLCAD_OK;
    FacetizeNmgBooleanResult *result = NULL;
    int ret = (read_result == FacetizeWorkerReadResult::Request) ?
	facetize_nmg_boolean_evaluate(gedp, request, &result) : BRLCAD_ERROR;
    if (read_result != FacetizeWorkerReadResult::Request) {
	server_status = BRLCAD_ERROR;
    } else if (ret == BRLCAD_OK) {
	size_t payload_size = facetize_nmg_boolean_payload_size(result);
	facetize_test_fault(FACETIZE_TEST_FAULT_NMG_READY,
		request.output_name.c_str());
	if (!channel.send_write_ready(payload_size,
		facetize_resident_size()) ||
		!channel.receive_write_proceed() ||
		!channel.send_write_started()) {
	    server_status = BRLCAD_ERROR;
	} else {
	    ret = facetize_nmg_boolean_write(result_dbip, result);
	    if (!channel.send_write_result(ret, facetize_resident_size()))
		server_status = BRLCAD_ERROR;
	}
    } else if (!channel.send_tessellation_result(ret,
	    facetize_resident_size())) {
	server_status = BRLCAD_ERROR;
    }

    facetize_nmg_boolean_destroy(result);
    db_close(result_dbip);
    ged_close(gedp);
    return server_status;
}

extern "C" int
facetize_process(int argc, const char **argv)
{
    if (!argc || !argv)
	return BRLCAD_ERROR;

    bu_setprogname(argv[0]);

    // Done with prog name
    argc--; argv++;

    static const char *usage = "Usage: ged_exec facetize_process [options] file.g input_obj [input_object_2 ...]\n";
    int print_help = 0;
    struct bu_vls cache_dir = BU_VLS_INIT_ZERO;
    tess_opts s;

    int list_methods = 0;
    int server_mode = 0;
    int writer_mode = 0;
    int validation_server_mode = 0;
    int region_server_mode = 0;
    int nmg_server_mode = 0;
    int max_time = 0;
    int max_pnts = 0;
    int worker_threads = 0;
    struct bu_vls result_file = BU_VLS_INIT_ZERO;

    struct bu_opt_desc d[16];
    BU_OPT(d[ 0],  "h",         "help",                         "",                  NULL,           &print_help, "Print help and exit");
    BU_OPT(d[ 1],   "", "list-methods",                         "",                  NULL,         &list_methods, "List available tessellation methods.  When used with -h, print an informational summary of each method.");
    BU_OPT(d[ 2],  "O",    "overwrite",                         "",                  NULL,    &(s.overwrite_obj), "Replace original object with BoT");
    BU_OPT(d[ 3],   "",      "methods",                "m1 m2 ...", &_tess_active_methods,        &s.method_opts, "List of active methods to use for this tessellation attempt");
    BU_OPT(d[ 4],   "",  "method-opts",  "M opt1=val opt2=val ...",    &_tess_method_opts,        &s.method_opts, "Set options for method M.  If specified just a method M and the -h option, print documentation about method options.");
    BU_OPT(d[ 5],   "",     "max-time",                        "#",           &bu_opt_int,             &max_time, "Maximum number of seconds to allow for runtime (not supported by all methods).");
    BU_OPT(d[ 6],   "",     "max-pnts",                        "#",           &bu_opt_int,             &max_pnts, "Maximum number of pnts to use when applying ray sampling methods.");
    BU_OPT(d[ 7],   "",     "cache-dir",                     "dir",           &bu_opt_vls,            &cache_dir, "Directory to use for cached outputs (default is libbu cache directory).");
    BU_OPT(d[ 8],   "",          "server",                        "",                  NULL,          &server_mode, "Run as a persistent worker.");
    BU_OPT(d[ 9],   "",         "threads",                       "#",           &bu_opt_int,       &worker_threads, "Maximum CPU threads available to this process.");
    BU_OPT(d[10],   "",     "result-file",                  "file.g",           &bu_opt_vls,          &result_file, "Write server results to a staging database.");
    BU_OPT(d[11],   "",          "writer",                        "",                  NULL,          &writer_mode, "Run as a persistent staged-result writer.");
    BU_OPT(d[12],   "", "validation-server",                        "",                  NULL, &validation_server_mode, "Run as a persistent CSG validation worker.");
    BU_OPT(d[13],   "",     "region-server",                        "",                  NULL,     &region_server_mode, "Run as a persistent region Boolean worker.");
    BU_OPT(d[14],   "",        "nmg-server",                        "",                  NULL,        &nmg_server_mode, "Run one isolated NMG Boolean request.");
    BU_OPT_NULL(d[15]);

    /* parse options */
    struct bu_vls omsg = BU_VLS_INIT_ZERO;
    argc = bu_opt_parse(&omsg, argc, argv, d);
    if (argc < 0) {
	bu_log("Option parsing error: %s\n", bu_vls_cstr(&omsg));
	bu_vls_free(&omsg);
	bu_exit(BRLCAD_ERROR, "%s failed", bu_getprogname());
    }
    bu_vls_free(&omsg);

    if (worker_threads < 0 || worker_threads > MAX_PSW) {
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return BRLCAD_ERROR;
    }
    if (worker_threads)
	bu_avail_cpus_set((size_t)worker_threads);

    int worker_mode_count = server_mode + writer_mode +
	validation_server_mode + region_server_mode + nmg_server_mode;
    if (worker_mode_count > 1) {
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return BRLCAD_ERROR;
    }

    if (list_methods && print_help) {
	print_methods_info();
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return BRLCAD_OK;
    }

    if (list_methods) {
	print_tess_methods();
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return BRLCAD_OK;
    }

    if (print_help) {
	struct bu_vls str = BU_VLS_INIT_ZERO;
	char *option_help;

	bu_vls_sprintf(&str, "%s", usage);

	if ((option_help = bu_opt_describe(d, NULL))) {
	    bu_vls_printf(&str, "Options:\n%s\n", option_help);
	    bu_free(option_help, "help str");
	}

	bu_log("%s\n", bu_vls_cstr(&str));
	bu_vls_free(&str);
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
        return BRLCAD_OK;
    }

    if (writer_mode) {
	int ret = (argc == 1 && !bu_vls_strlen(&result_file)) ?
	    facetize_writer(argv[0]) : BRLCAD_ERROR;
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return ret;
    }

    if (validation_server_mode) {
	int ret = (argc == 1 && !bu_vls_strlen(&result_file)) ?
	    facetize_validation_server(argv[0]) : BRLCAD_ERROR;
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return ret;
    }

    if (region_server_mode) {
	int ret = (argc == 2 && bu_vls_strlen(&result_file)) ?
	    facetize_region_server(argv[0], argv[1],
		    bu_vls_cstr(&result_file)) : BRLCAD_ERROR;
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return ret;
    }

    if (nmg_server_mode) {
	int ret = (argc == 1 && bu_vls_strlen(&result_file)) ?
	    facetize_nmg_server(argv[0], bu_vls_cstr(&result_file)) :
	    BRLCAD_ERROR;
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return ret;
    }

    if (server_mode) {
	int ret = (argc == 1) ?
	    facetize_server(argv[0], bu_vls_strlen(&result_file) ?
		    bu_vls_cstr(&result_file) : NULL) :
	    BRLCAD_ERROR;
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return ret;
    }

    // If we have a non-default cache directory specified, set it up
    if (bu_vls_strlen(&cache_dir)) {
	// Make sure it's there first
	bu_mkdir(bu_vls_cstr(&cache_dir));
	// Set the environment variable
	bu_setenv("BU_DIR_CACHE", bu_vls_cstr(&cache_dir), 1);
    }

    // Do the setup for the various tessellation methods.
    method_setup(&s);

    if (argc < 2) {
	bu_log("%s", usage);
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return BRLCAD_ERROR;
    }

    // Open the database
    struct ged *gedp = ged_open("db", argv[0], 1);
    if (!gedp) {
	bu_vls_free(&cache_dir);
	bu_vls_free(&result_file);
	return BRLCAD_ERROR;
    }

    // Translate specified object names to directory pointers
    struct bu_ptbl dps = BU_PTBL_INIT_ZERO;
    for (int i = 1; i < argc; i++) {
	struct directory *dp = db_lookup(gedp->dbip, argv[i], LOOKUP_NOISY);
	if (!dp) {
	    bu_ptbl_free(&dps);
	    ged_close(gedp);
	    bu_vls_free(&cache_dir);
	    bu_vls_free(&result_file);
	    return BRLCAD_ERROR;
	}
	bu_ptbl_ins(&dps, (long *)dp);
    }

    // Tessellate each object.  Note that we're doing this in series rather
    // than parallel because of the risks of high memory consumption and/or
    // CPU utilization for individual object operations.
    int process_ret = BRLCAD_OK;
    for (size_t i = 0; i < BU_PTBL_LEN(&dps); i++) {

	// If this isn't a proper BRL-CAD object, tessellation is a no-op
	struct directory *dp = (struct directory *)BU_PTBL_GET(&dps, i);
	if (dp->d_major_type != DB5_MAJORTYPE_BRLCAD)
	    continue;

	// Trigger the core tessellation routines
	struct rt_bot_internal *obot = NULL;
	struct bu_vls method_flag = BU_VLS_INIT_ZERO;
	if (dp_tessellate(&obot, &method_flag, gedp, dp, &s) != BRLCAD_OK) {
	    bu_vls_free(&method_flag);
	    process_ret = BRLCAD_ERROR;
	    break;
	}

	// If we didn't get anything and we had an OK code, just keep going
	if (!obot) {
	    bu_vls_free(&method_flag);
	    continue;
	}

	// If we've got something to write, handle it
	struct bu_vls obot_name = BU_VLS_INIT_ZERO;
	if (s.overwrite_obj) {
	    bu_vls_sprintf(&obot_name, "%s", dp->d_namep);
	} else {
	    bu_vls_sprintf(&obot_name, "%s_tess.bot", dp->d_namep);
	}
	// NOTE: _tess_facetize_write_bot frees obot
	int ret = _tess_facetize_write_bot(gedp->dbip, obot, bu_vls_cstr(&obot_name), bu_vls_cstr(&method_flag));
	bu_vls_free(&method_flag);
	bu_vls_free(&obot_name);
	if (ret != BRLCAD_OK) {
	    process_ret = BRLCAD_ERROR;
	    break;
	}

    }

    bu_ptbl_free(&dps);
    ged_close(gedp);
    bu_vls_free(&cache_dir);
    bu_vls_free(&result_file);

    return process_ret;
}

#include "../../include/plugin.h"
extern "C" {
struct ged_cmd_process_impl fp_impl = {
    facetize_process
};

const struct ged_cmd_process fp = { &fp_impl };
static const struct ged_process_plugin pinfo = { GED_API,  &fp };

COMPILER_DLLEXPORT const struct ged_process_plugin *ged_process_info(void)
{
    return &pinfo;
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
