/*                    V S H O T _ T E S T . C P P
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
/** @file vshot_test.cpp
 *
 * Standalone micro-benchmark comparing the per-ray ft_shot() callback
 * against the (presently unused) vectorized ft_vshot() callback, to
 * gauge the potential cache-coherency benefit of batching rays.
 *
 * The sphere primitive (ID_SPH) is used because rt_sph_vshot() is a
 * verbatim per-ray copy of rt_sph_shot() -- identical arithmetic, the
 * only difference being that vshot writes results into a caller-supplied
 * flat seg[] array while shot allocates segs from a resource free list
 * and links them into a list.  That packaging difference is exactly the
 * cache/allocation overhead this test is meant to expose.
 *
 * A spherical rt_ell_internal is prepped via OBJ[ID_ELL].ft_prep(),
 * which delegates to rt_sph_prep() and rewrites stp->st_meth to
 * &OBJ[ID_SPH]; all subsequent calls go through the exported functab.
 *
 * Both callbacks are exercised over batches of 1, 2, 4, 8, 16, 32, 64,
 * 128 and 256 random rays, single threaded.
 */

#include "common.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include <random>
#include <vector>

#include "vmath.h"
#include "bu/app.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/magic.h"
#include "bu/datetime.h"
#include "bn/tol.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "rt/tol.h"


#define MAXN 256
#define HRT_RAY_COUNT 64


static struct soltab *
prep_solid(struct rt_i *rtip, int type, void *geometry,
	struct directory *entry, const char *name)
{
    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    internal.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    internal.idb_type = type;
    internal.idb_meth = &OBJ[type];
    internal.idb_ptr = geometry;

    std::memset(entry, 0, sizeof(*entry));
    entry->d_magic = RT_DIR_MAGIC;
    entry->d_namep = const_cast<char *>(name);

    struct soltab *stp = static_cast<struct soltab *>(
	bu_calloc(1, sizeof(struct soltab), "vshot soltab"));
    stp->l.magic = RT_SOLTAB_MAGIC;
    stp->l2.magic = RT_SOLTAB2_MAGIC;
    stp->st_rtip = rtip;
    stp->st_dp = entry;
    stp->st_id = type;
    stp->st_meth = &OBJ[type];
    if (OBJ[type].ft_prep(stp, &internal, rtip)) {
	bu_free(stp, "vshot soltab");
	return NULL;
    }
    return stp;
}


static bool
same_batch_hit(struct soltab *stp, struct xray *ray, struct hit *scalar,
	struct hit *batch, const struct bn_tol *tol)
{
    if (batch->hit_magic != RT_HIT_MAGIC ||
	batch->hit_surfno != scalar->hit_surfno ||
	!NEAR_EQUAL(batch->hit_dist, scalar->hit_dist, tol->dist))
	return false;

    stp->st_meth->ft_norm(scalar, stp, ray);
    stp->st_meth->ft_norm(batch, stp, ray);
    return VNEAR_EQUAL(scalar->hit_normal, batch->hit_normal, tol->perp);
}


static bool
check_batch_span(struct soltab *stp, struct xray *ray, struct application *ap,
	struct seg *span, int expected_segments)
{
    struct seg head;
    BU_LIST_INIT(&head.l);
    stp->st_meth->ft_shot(stp, ray, ap, &head);
    struct hit *entry = NULL;
    struct hit *exit_hit = NULL;
    int segment_count = 0;
    struct seg *segment;
    for (BU_LIST_FOR(segment, seg, &head.l)) {
	segment_count++;
	if (!entry || segment->seg_in.hit_dist < entry->hit_dist)
	    entry = &segment->seg_in;
	if (!exit_hit || segment->seg_out.hit_dist > exit_hit->hit_dist)
	    exit_hit = &segment->seg_out;
    }
    const struct bn_tol *tol = &ap->a_rt_i->rti_tol;

    const bool match = segment_count == expected_segments && entry && exit_hit &&
	span->seg_stp == stp &&
	same_batch_hit(stp, ray, entry, &span->seg_in, tol) &&
	same_batch_hit(stp, ray, exit_hit, &span->seg_out, tol);
    if (!match) {
	bu_log("Batch span: %d segments expected %d, scalar [%g/%d, %g/%d], batch [%g/%d, %g/%d]\n",
	    segment_count, expected_segments,
	    entry ? entry->hit_dist : 0.0, entry ? entry->hit_surfno : -1,
	    exit_hit ? exit_hit->hit_dist : 0.0,
	    exit_hit ? exit_hit->hit_surfno : -1,
	    span->seg_in.hit_dist, span->seg_in.hit_surfno,
	    span->seg_out.hit_dist, span->seg_out.hit_surfno);
    }
    while (BU_LIST_WHILE(segment, seg, &head.l)) {
	BU_LIST_DEQUEUE(&segment->l);
	RT_FREE_SEG(segment, ap->a_resource);
    }
    return match;
}


static bool
scalar_outer_span(const struct rt_functab *ft, struct soltab *stp,
	struct xray *ray, struct application *ap, struct resource *resp,
	double &entry, double &exit)
{
    struct seg head;
    BU_LIST_INIT(&head.l);
    const int shot_status = ft->ft_shot(stp, ray, ap, &head);
    bool hit = shot_status > 0 && !BU_LIST_IS_EMPTY(&head.l);
    entry = INFINITY;
    exit = -INFINITY;
    struct seg *segment;
    for (BU_LIST_FOR(segment, seg, &head.l)) {
	entry = std::min(entry,
	    static_cast<double>(segment->seg_in.hit_dist));
	exit = std::max(exit,
	    static_cast<double>(segment->seg_out.hit_dist));
    }
    while (BU_LIST_WHILE(segment, seg, &head.l)) {
	BU_LIST_DEQUEUE(&segment->l);
	RT_FREE_SEG(segment, resp);
    }
    return hit;
}


/* An oblique ray through a strongly tapered TGC requires the quartic
 * solver.  Check the actual cross sections so errors common to both
 * shooting paths cannot pass by agreement. */
static int
check_tgc_hits(struct rt_i *rtip, struct resource *resp)
{
    struct rt_tgc_internal cone = {};
    cone.magic = RT_TGC_INTERNAL_MAGIC;
    VSET(cone.h, 0.0, 0.0, 6140.0);
    VSET(cone.a, 240.0, 0.0, 0.0);
    VSET(cone.b, 0.0, 1.0, 0.0);
    VSET(cone.c, 520.0, 0.0, 0.0);
    VSET(cone.d, 0.0, 520.0, 0.0);

    struct directory entry;
    struct soltab *stp = prep_solid(rtip, ID_TGC, &cone, &entry, "taper.s");
    if (!stp)
	return 1;

    struct application ap;
    RT_APPLICATION_INIT(&ap);
    ap.a_rt_i = rtip;
    ap.a_resource = resp;
    struct xray ray = {};
    ray.magic = RT_RAY_MAGIC;
    VSET(ray.r_pt, -3905.0, 403.0, 0.0);
    VSET(ray.r_dir, 0.71, 0.002, 1.0);
    VUNITIZE(ray.r_dir);

    double in, out;
    const bool hit = scalar_outer_span(stp->st_meth, stp, &ray, &ap, resp,
	in, out);
    if (!hit || !(in < out)) {
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }

    for (double distance : {in, out}) {
	point_t point;
	VJOIN1(point, ray.r_pt, distance, ray.r_dir);
	const double t = point[Z] / cone.h[Z];
	const double a = cone.a[X] + t * (cone.c[X] - cone.a[X]);
	const double b = cone.b[Y] + t * (cone.d[Y] - cone.b[Y]);
	const double x = point[X] / a;
	const double y = point[Y] / b;
	const double radius = sqrt(x*x + y*y);
	if (!(t > 0.0 && t < 1.0) ||
	    !NEAR_EQUAL(radius, 1.0, rtip->rti_tol.dist / std::max(a, b)))
	{
	    bu_log("TGC body hit at height %g has normalized radius %.17g\n",
		t, radius);
	    stp->st_meth->ft_free(stp);
	    bu_free(stp, "vshot soltab");
	    return 1;
	}
    }

    struct xray transverse = {};
    transverse.magic = RT_RAY_MAGIC;
    VSET(transverse.r_pt, -cone.c[X], 0.0, cone.h[Z] * 0.5);
    VSET(transverse.r_dir, 1.0, 0.0, 0.0);

    struct xray lateral = {};
    lateral.magic = RT_RAY_MAGIC;
    VSET(lateral.r_pt, 0.0, -cone.d[Y], cone.h[Z] * 0.5);
    VSET(lateral.r_dir, 0.0, 1.0, 0.0);

    struct xray *rays[2] = {&transverse, &lateral};
    struct soltab *solids[2] = {stp, stp};
    struct seg segments[2] = {};
    double expected_in[2], expected_out[2];
    for (size_t i = 0; i < 2; i++) {
	if (!scalar_outer_span(stp->st_meth, stp, rays[i], &ap, resp,
		expected_in[i], expected_out[i]))
	{
	    stp->st_meth->ft_free(stp);
	    bu_free(stp, "vshot soltab");
	    return 1;
	}
    }

    stp->st_meth->ft_vshot(solids, rays, segments, 2, &ap);
    for (size_t i = 0; i < 2; i++) {
	if (!check_batch_span(stp, rays[i], &ap, &segments[i], 1) ||
	    !NEAR_EQUAL(segments[i].seg_in.hit_dist,
		expected_in[i], rtip->rti_tol.dist) ||
	    !NEAR_EQUAL(segments[i].seg_out.hit_dist,
		expected_out[i], rtip->rti_tol.dist))
	{
	    bu_log("TGC ray %zu scalar span [%g, %g], batch span [%g, %g]\n",
		i, expected_in[i], expected_out[i],
		segments[i].seg_in.hit_dist, segments[i].seg_out.hit_dist);
	    stp->st_meth->ft_free(stp);
	    bu_free(stp, "vshot soltab");
	    return 1;
	}
    }

    struct rt_tgc_internal regular = {};
    regular.magic = RT_TGC_INTERNAL_MAGIC;
    VSET(regular.h, 0.0, 0.0, 10.0);
    VSET(regular.a, 10.0, 0.0, 0.0);
    VSET(regular.b, 0.0, 1.0, 0.0);
    VSCALE(regular.c, regular.a, 0.5);
    VSCALE(regular.d, regular.b, 0.5);
    struct directory regular_entry;
    struct soltab *regular_stp = prep_solid(rtip, ID_TGC, &regular,
	&regular_entry, "regular.s");
    if (!regular_stp) {
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }

    struct xray generator = {};
    generator.magic = RT_RAY_MAGIC;
    VSET(generator.r_dir, regular.c[X] - regular.a[X], 0.0,
	regular.h[Z]);
    VSET(generator.r_pt, regular.a[X] * 0.25, 0.0, -regular.h[Z]);
    VUNITIZE(generator.r_dir);
    double generator_in, generator_out;
    const bool generator_hit = scalar_outer_span(regular_stp->st_meth,
	regular_stp, &generator, &ap, resp, generator_in, generator_out);
    struct seg generator_segment = {};
    struct xray *generator_ray = &generator;
    regular_stp->st_meth->ft_vshot(&regular_stp, &generator_ray,
	&generator_segment, 1, &ap);
    if (!generator_hit ||
	!check_batch_span(regular_stp, &generator, &ap,
	    &generator_segment, 1) ||
	!NEAR_EQUAL(generator_segment.seg_in.hit_dist,
	    generator_in, rtip->rti_tol.dist) ||
	!NEAR_EQUAL(generator_segment.seg_out.hit_dist,
	    generator_out, rtip->rti_tol.dist))
    {
	bu_log("TGC generator-parallel scalar span [%g, %g], batch span [%g, %g]\n",
	    generator_in, generator_out, generator_segment.seg_in.hit_dist,
	    generator_segment.seg_out.hit_dist);
	regular_stp->st_meth->ft_free(regular_stp);
	bu_free(regular_stp, "vshot soltab");
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }

    const double shallow_slope = 0.5 * RT_DOT_TOL;
    const double cap_offset = regular.a[X];
    struct xray bottom = {}, top = {};
    bottom.magic = top.magic = RT_RAY_MAGIC;
    VSET(bottom.r_pt, -cap_offset, 0.0, -cap_offset * shallow_slope);
    VSET(top.r_pt, -cap_offset, 0.0,
	regular.h[Z] + cap_offset * shallow_slope);
    VSET(bottom.r_dir, 1.0, 0.0, shallow_slope);
    VSET(top.r_dir, 1.0, 0.0, -shallow_slope);
    VUNITIZE(bottom.r_dir);
    VUNITIZE(top.r_dir);
    // The regular and split cones have the same cap planes.
    const auto check_caps = [&](struct soltab *cap_stp) {
	for (struct xray *cap_ray : {&bottom, &top}) {
	    double cap_in, cap_out;
	    const bool cap_hit = scalar_outer_span(cap_stp->st_meth,
		cap_stp, cap_ray, &ap, resp, cap_in, cap_out);
	    struct seg cap_segment = {};
	    cap_stp->st_meth->ft_vshot(&cap_stp, &cap_ray,
		&cap_segment, 1, &ap);
	    const double exp_in = cap_offset / cap_ray->r_dir[X];
	    if (!cap_hit ||
		!check_batch_span(cap_stp, cap_ray, &ap, &cap_segment, 1) ||
		!NEAR_EQUAL(cap_in, exp_in, rtip->rti_tol.dist) ||
		!NEAR_EQUAL(cap_segment.seg_in.hit_dist,
		    exp_in, rtip->rti_tol.dist) ||
		!NEAR_EQUAL(cap_segment.seg_in.hit_normal[Z],
		    (cap_ray == &top ? 1.0 : -1.0), rtip->rti_tol.perp) ||
		!(cap_out > cap_in) ||
		!(cap_segment.seg_out.hit_dist > cap_segment.seg_in.hit_dist))
	    {
		bu_log("TGC shallow-cap scalar span [%g, %g], batch span [%g, %g]\n",
		    cap_in, cap_out, cap_segment.seg_in.hit_dist,
		    cap_segment.seg_out.hit_dist);
		return false;
	    }
	}
	return true;
    };

    const double large_radius = 1.0e14;
    const double half_chord = 1.0e7;
    const double chord_x = 0.99 * half_chord;
    const double center_distance = large_radius * sqrt(
	(1.0 - half_chord / large_radius) *
	(1.0 + half_chord / large_radius));
    struct rt_tgc_internal shallow = {};
    shallow.magic = RT_TGC_INTERNAL_MAGIC;
    VSET(shallow.v, 0.0, center_distance, 0.0);
    VSET(shallow.h, 0.0, 0.0, 10.0);
    VSET(shallow.a, large_radius, 0.0, 0.0);
    VSET(shallow.b, 0.0, large_radius, 0.0);
    VMOVE(shallow.c, shallow.a);
    VMOVE(shallow.d, shallow.b);
    struct directory shallow_entry;
    struct soltab *shallow_stp = prep_solid(rtip, ID_TGC, &shallow,
	&shallow_entry, "shallow.s");
    if (!shallow_stp || shallow_stp->st_id != ID_REC) {
	if (shallow_stp) {
	    shallow_stp->st_meth->ft_free(shallow_stp);
	    bu_free(shallow_stp, "vshot soltab");
	}
	regular_stp->st_meth->ft_free(regular_stp);
	bu_free(regular_stp, "vshot soltab");
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }
    struct xray shallow_ray = {};
    shallow_ray.magic = RT_RAY_MAGIC;
    VSET(shallow_ray.r_pt, chord_x, -1.0, 5.0);
    VSET(shallow_ray.r_dir, 0.0, 1.0, 0.0);
    const double radial_distance = large_radius * sqrt(
	1.0 - chord_x * chord_x / (large_radius * large_radius));
    const double expected_shallow_in = 1.0 -
	(half_chord * half_chord - chord_x * chord_x) /
	(radial_distance + center_distance);
    double shallow_in, shallow_out;
    const bool shallow_hit = scalar_outer_span(shallow_stp->st_meth,
	shallow_stp, &shallow_ray, &ap, resp, shallow_in, shallow_out);
    struct xray tangent = shallow_ray;
    VSET(tangent.r_pt, large_radius, center_distance, shallow_ray.r_pt[Z]);
    struct soltab *rec_solids[] = {shallow_stp, shallow_stp};
    struct xray *rec_rays[] = {&shallow_ray, &tangent};
    struct seg rec_segments[2] = {};
    shallow_stp->st_meth->ft_vshot(rec_solids, rec_rays, rec_segments, 2, &ap);
    if (!shallow_hit ||
	!check_batch_span(shallow_stp, &shallow_ray, &ap, &rec_segments[0], 1) ||
	!check_batch_span(shallow_stp, &tangent, &ap, &rec_segments[1], 1) ||
	!NEAR_EQUAL(shallow_in, expected_shallow_in, RT_LEN_TOL) ||
	!NEAR_EQUAL(rec_segments[0].seg_in.hit_dist,
	    expected_shallow_in, RT_LEN_TOL)) {
	bu_log("REC shallow-root scalar entry %.17g, batch entry %.17g, expected %.17g\n",
	    shallow_in, rec_segments[0].seg_in.hit_dist,
	    expected_shallow_in);
	shallow_stp->st_meth->ft_free(shallow_stp);
	bu_free(shallow_stp, "vshot soltab");
	regular_stp->st_meth->ft_free(regular_stp);
	bu_free(regular_stp, "vshot soltab");
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }
    shallow_stp->st_meth->ft_free(shallow_stp);
    bu_free(shallow_stp, "vshot soltab");

    const double taper = 10.0;
    const double mid_radius = large_radius + 0.5 * taper;
    const double tapered_center = mid_radius * sqrt(
	(1.0 - half_chord / mid_radius) *
	(1.0 + half_chord / mid_radius));
    struct rt_tgc_internal shallow_taper = {};
    shallow_taper.magic = RT_TGC_INTERNAL_MAGIC;
    VSET(shallow_taper.v, 0.0, tapered_center, 0.0);
    VSET(shallow_taper.h, 0.0, 0.0, 10.0);
    VSET(shallow_taper.a, large_radius, 0.0, 0.0);
    VSET(shallow_taper.b, 0.0, large_radius, 0.0);
    VSET(shallow_taper.c, large_radius + taper, 0.0, 0.0);
    VSET(shallow_taper.d, 0.0, large_radius + taper, 0.0);
    struct directory shallow_taper_entry;
    struct soltab *shallow_taper_stp = prep_solid(rtip, ID_TGC,
	&shallow_taper, &shallow_taper_entry, "shallow_taper.s");
    if (!shallow_taper_stp || shallow_taper_stp->st_id != ID_TGC) {
	if (shallow_taper_stp) {
	    shallow_taper_stp->st_meth->ft_free(shallow_taper_stp);
	    bu_free(shallow_taper_stp, "vshot soltab");
	}
	regular_stp->st_meth->ft_free(regular_stp);
	bu_free(regular_stp, "vshot soltab");
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }
    struct xray shallow_taper_ray = shallow_ray;
    const double tapered_radial_distance = mid_radius * sqrt(
	1.0 - chord_x * chord_x / (mid_radius * mid_radius));
    const double expected_taper_in = 1.0 -
	(half_chord * half_chord - chord_x * chord_x) /
	(tapered_radial_distance + tapered_center);
    double shallow_taper_in, shallow_taper_out;
    const bool shallow_taper_hit = scalar_outer_span(
	shallow_taper_stp->st_meth, shallow_taper_stp,
	&shallow_taper_ray, &ap, resp, shallow_taper_in,
	shallow_taper_out);
    /* A following quartic must not disable shallow-root correction. */
    struct soltab *taper_solids[] = {shallow_taper_stp, stp};
    struct xray *taper_rays[] = {&shallow_taper_ray, &ray};
    struct seg taper_segments[2] = {};
    shallow_taper_stp->st_meth->ft_vshot(taper_solids, taper_rays,
	taper_segments, 2, &ap);
    if (!shallow_taper_hit ||
	!NEAR_EQUAL(shallow_taper_in, expected_taper_in, RT_LEN_TOL) ||
	!NEAR_EQUAL(taper_segments[0].seg_in.hit_dist,
	    expected_taper_in, RT_LEN_TOL)) {
	bu_log("TGC shallow tapered-root scalar entry %.17g, batch entry %.17g, expected %.17g\n",
	    shallow_taper_in, taper_segments[0].seg_in.hit_dist,
	    expected_taper_in);
	shallow_taper_stp->st_meth->ft_free(shallow_taper_stp);
	bu_free(shallow_taper_stp, "vshot soltab");
	regular_stp->st_meth->ft_free(regular_stp);
	bu_free(regular_stp, "vshot soltab");
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }
    shallow_taper_stp->st_meth->ft_free(shallow_taper_stp);
    bu_free(shallow_taper_stp, "vshot soltab");

    /* At z = 900 the radii are 550 and 180.1.  Aim at the (3/5, 4/5)
     * point of that ellipse.  In units of the narrow base the closest
     * point on this line lies far outside the finite cone. */
    struct rt_tgc_internal flare = {};
    flare.magic = RT_TGC_INTERNAL_MAGIC;
    VSET(flare.h, 0.0, 0.0, 1000.0);
    VSET(flare.a, 1000.0, 0.0, 0.0);
    VSET(flare.b, 0.0, 0.1, 0.0);
    VSET(flare.c, 500.0, 0.0, 0.0);
    VSET(flare.d, 0.0, 200.1, 0.0);
    struct directory flare_entry;
    struct soltab *flared = prep_solid(rtip, ID_TGC, &flare, &flare_entry, "flare.s");
    struct xray flare_ray = {};
    flare_ray.magic = RT_RAY_MAGIC;
    const point_t target = {330.0, 144.08, 900.0};
    VSET(flare_ray.r_dir, 1.0, 0.0001, 0.5);
    VJOIN1(flare_ray.r_pt, target, -flare.h[Z], flare_ray.r_dir);
    VUNITIZE(flare_ray.r_dir);

    bool flare_ok = false;
    if (flared) {
	struct soltab *flare_solids[] = {regular_stp, flared};
	struct xray *flare_rays[] = {&generator, &flare_ray};
	struct seg flare_segments[2] = {};
	flared->st_meth->ft_vshot(flare_solids, flare_rays, flare_segments, 2, &ap);
	const double expected_exit = DIST_PNT_PNT(flare_ray.r_pt, target);
	flare_ok = check_batch_span(flared, &flare_ray, &ap, &flare_segments[1], 1) &&
	    NEAR_EQUAL(flare_segments[1].seg_out.hit_dist, expected_exit, rtip->rti_tol.dist);
	if (!flare_ok)
	    bu_log("TGC exit at %.17g, expected %.17g\n",
		flare_segments[1].seg_out.hit_dist, expected_exit);
	flared->st_meth->ft_free(flared);
	bu_free(flared, "vshot soltab");
    }
    if (!flare_ok) {
	regular_stp->st_meth->ft_free(regular_stp);
	bu_free(regular_stp, "vshot soltab");
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }

    struct xray missed = generator;
    missed.r_pt[Y] = 2.0 * regular.a[X];
    struct soltab *contract_solids[4] = {
	regular_stp, stp, regular_stp, NULL
    };
    struct xray *contract_rays[4] = {&generator, &ray, &missed, NULL};
    struct application *batch_apps[] = {&ap, NULL};
    for (struct application *batch_ap : batch_apps) {
	struct seg contract_segments[4] = {};
	contract_segments[2].seg_stp = stp;
	contract_segments[3].seg_stp = stp;
	const long segment_gets = resp->re_segget;
	const long segment_frees = resp->re_segfree;
	regular_stp->st_meth->ft_vshot(contract_solids, contract_rays,
	    contract_segments, 4, batch_ap);
	const bool contract_ok =
	    segment_gets == resp->re_segget &&
	    segment_frees == resp->re_segfree &&
	    contract_segments[2].seg_stp == NULL &&
	    contract_segments[3].seg_stp == stp &&
	    check_batch_span(regular_stp, &generator, &ap,
		&contract_segments[0], 1) &&
	    check_batch_span(stp, &ray, &ap, &contract_segments[1], 1);
	if (!contract_ok)
	{
	    bu_log("TGC batch violated mixed hit, miss, skip, or allocation contracts\n");
	    regular_stp->st_meth->ft_free(regular_stp);
	    bu_free(regular_stp, "vshot soltab");
	    stp->st_meth->ft_free(stp);
	    bu_free(stp, "vshot soltab");
	    return 1;
	}
    }

    struct rt_tgc_internal split = {};
    split.magic = RT_TGC_INTERNAL_MAGIC;
    VSET(split.h, 0.0, 0.0, 10.0);
    VSET(split.a, 10.0, 0.0, 0.0);
    VSET(split.b, 0.0, 1.0, 0.0);
    VSET(split.c, 1.0, 0.0, 0.0);
    VSET(split.d, 0.0, 10.0, 0.0);
    struct directory split_entry;
    struct soltab *split_stp = prep_solid(rtip, ID_TGC, &split,
	&split_entry, "split.s");
    if (!split_stp) {
	regular_stp->st_meth->ft_free(regular_stp);
	bu_free(regular_stp, "vshot soltab");
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }

    /* Move one cap crossing at a time outside its ellipse.  Both
     * intervals remain, with two, three, then four wall hits. */
    auto split_ray = [&split](double base_y, double top_x) {
	struct xray r = {};
	r.magic = RT_RAY_MAGIC;
	VSET(r.r_pt, 9.0, base_y, 0.0);
	VSET(r.r_dir, top_x - r.r_pt[X], 9.0 - base_y, split.h[Z]);
	VSUB2(r.r_pt, r.r_pt, r.r_dir);
	VUNITIZE(r.r_dir);
	return r;
    };
    struct xray diagonal = split_ray(0.0, 0.0);
    struct xray one_cap = split_ray(0.0, -1.0);
    struct xray wall_ray = split_ray(-1.0, -1.0);

    /* The quartic solver must tolerate a skipped first slot. */
    struct soltab *split_solids[] = {NULL, split_stp, split_stp, split_stp};
    struct xray *split_rays[] = {NULL, &diagonal, &one_cap, &wall_ray};
    struct seg split_segments[4] = {};
    split_stp->st_meth->ft_vshot(split_solids, split_rays,
	split_segments, 4, &ap);
    if (!check_caps(regular_stp) || !check_caps(split_stp) ||
	!check_batch_span(split_stp, &diagonal, &ap, &split_segments[1], 2) ||
	!check_batch_span(split_stp, &one_cap, &ap, &split_segments[2], 2) ||
	!check_batch_span(split_stp, &wall_ray, &ap, &split_segments[3], 2)) {
	bu_log("TGC split cone span or shallow cap check failed\n");
	split_stp->st_meth->ft_free(split_stp);
	bu_free(split_stp, "vshot soltab");
	regular_stp->st_meth->ft_free(regular_stp);
	bu_free(regular_stp, "vshot soltab");
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	return 1;
    }
    split_stp->st_meth->ft_free(split_stp);
    bu_free(split_stp, "vshot soltab");
    regular_stp->st_meth->ft_free(regular_stp);
    bu_free(regular_stp, "vshot soltab");

    stp->st_meth->ft_free(stp);
    bu_free(stp, "vshot soltab");
    return 0;
}


static int
check_tor_hits(struct rt_i *rtip, struct resource *resp)
{
    struct application ap;
    RT_APPLICATION_INIT(&ap);
    ap.a_rt_i = rtip;
    ap.a_resource = resp;

    struct rt_tor_internal torus = {};
    torus.magic = RT_TOR_INTERNAL_MAGIC;
    VSET(torus.h, 0.0, 0.0, 1.0);
    torus.r_a = torus.r_b = 4.0;
    torus.r_h = 1.0;
    VSET(torus.a, torus.r_a, 0.0, 0.0);
    VSET(torus.b, 0.0, torus.r_b, 0.0);
    struct directory entry;
    struct soltab *stp = prep_solid(rtip, ID_TOR, &torus, &entry, "ring.s");
    if (!stp)
	return 1;

    /* A skipped first slot must not suppress the tube crossing. */
    struct xray tube = {};
    tube.magic = RT_RAY_MAGIC;
    VSET(tube.r_pt, torus.r_a, 0.0, -2.0 * torus.r_h);
    VSET(tube.r_dir, 0.0, 0.0, 1.0);
    struct soltab *solids[] = {NULL, stp};
    struct xray *rays[] = {NULL, &tube};
    struct seg segments[2] = {};
    segments[0].seg_stp = stp;
    stp->st_meth->ft_vshot(solids, rays, segments, 2, &ap);
    const bool ok = segments[0].seg_stp == stp && segments[1].seg_stp == stp &&
	NEAR_EQUAL(segments[1].seg_in.hit_dist, torus.r_h, rtip->rti_tol.dist) &&
	NEAR_EQUAL(segments[1].seg_out.hit_dist, 3.0 * torus.r_h, rtip->rti_tol.dist);

    stp->st_meth->ft_free(stp);
    bu_free(stp, "vshot soltab");
    return ok ? 0 : 1;
}


static bool
check_hit_distances(struct soltab *stp, struct xray *ray, struct application *ap,
	const std::vector<double> &expected, struct seg *result = nullptr)
{
    struct seg head;
    BU_LIST_INIT(&head.l);
    const int hit_count = stp->st_meth->ft_shot(stp, ray, ap, &head);
    struct seg *segment;
    std::vector<double> hits;
    while (BU_LIST_WHILE(segment, seg, &head.l)) {
	hits.push_back(segment->seg_in.hit_dist);
	hits.push_back(segment->seg_out.hit_dist);
	BU_LIST_DEQUEUE(&segment->l);
	RT_FREE_SEG(segment, ap->a_resource);
    }
    std::sort(hits.begin(), hits.end());
    const double tolerance = ap->a_rt_i->rti_tol.dist;
    if (hit_count != static_cast<int>(expected.size()) || hits.size() != expected.size() ||
	!std::equal(hits.begin(), hits.end(), expected.begin(),
	    [tolerance](double a, double b) { return NEAR_EQUAL(a, b, tolerance); }))
    {
	bu_log("Unexpected %s intersections (%zu hits, expected %zu)\n",
		stp->st_name, hits.size(), expected.size());
	return false;
    }
    struct seg span = {};
    stp->st_meth->ft_vshot(&stp, &ray, &span, 1, ap);
    if (!check_batch_span(stp, ray, ap, &span, static_cast<int>(expected.size() / 2)))
	return false;
    if (result)
	*result = span;
    return true;
}


// A cone z = 2r with a cylindrical bore r = 100. Shallow rays
// must resolve the lean, and a vertical line in the sketch must
// remain a cylinder even for an exactly horizontal ray.
static int
check_revolve_hits(struct rt_i *rtip, struct resource *resp, double sign)
{
    point2d_t vertices[] = {{100, 200}, {500, 1000}, {100, 1000}};
    for (auto &vertex : vertices)
	vertex[X] *= sign;
    struct line_seg lines[3] = {};
    void *segments[3];
    int reverse[3] = {};
    for (int i = 0; i < 3; ++i) {
	lines[i].magic = CURVE_LSEG_MAGIC;
	lines[i].start = i;
	lines[i].end = (i + 1) % 3;
	segments[i] = &lines[i];
    }
    struct rt_sketch_internal sketch = {};
    sketch.magic = RT_SKETCH_INTERNAL_MAGIC;
    sketch.vert_count = 3;
    sketch.verts = vertices;
    sketch.curve.count = 3;
    sketch.curve.segment = segments;
    sketch.curve.reverse = reverse;
    struct rt_revolve_internal solid = {};
    solid.magic = RT_REVOLVE_INTERNAL_MAGIC;
    VSET(solid.axis3d, 0.0, 0.0, 1.0);
    VSET(solid.r, 1.0, 0.0, 0.0);
    solid.ang = M_2PI;
    solid.skt = &sketch;
    BU_VLS_INIT(&solid.sketch_name);
    struct directory entry;
    struct soltab *stp = prep_solid(rtip, ID_REVOLVE, &solid, &entry, "bored.s");
    bu_vls_free(&solid.sketch_name);
    if (!stp)
	return 1;

    struct application ap;
    RT_APPLICATION_INIT(&ap);
    ap.a_rt_i = rtip;
    ap.a_resource = resp;
    int failures = 0;
    for (double lean : {0.0, 0.5 * RT_DOT_TOL}) {
	struct xray ray = {};
	ray.magic = RT_RAY_MAGIC;
	VSET(ray.r_pt, -1000.0, 0.0, 600.0);
	VSET(ray.r_dir, 1.0, 0.0, lean);
	VUNITIZE(ray.r_dir);
	const double x = ray.r_dir[X], z = ray.r_dir[Z];
	if (!check_hit_distances(stp, &ray, &ap, {700.0 / (x + 0.5*z),
		    900.0 / x, 1100.0 / x, 1300.0 / (x - 0.5*z)}))
	    ++failures;

	VSET(ray.r_pt, 200.0, 0.0, -100.0);
	VSET(ray.r_dir, lean, 0.0, 1.0);
	VUNITIZE(ray.r_dir);
	struct seg span = {};
	if (!check_hit_distances(stp, &ray, &ap, {500.0 / (ray.r_dir[Z] - 2.0*ray.r_dir[X]),
		    1100.0 / ray.r_dir[Z]}, &span)) {
	    ++failures;
	    continue;
	}

	// The cap and cone have different normals even at the same
	// azimuth. The cap interpolates from radius 500 down to 100.
	struct uvcoord uv = {};
	span.seg_out.hit_rayp = &ray;
	stp->st_meth->ft_uv(&ap, stp, &span.seg_out, &uv);
	const double radius = ray.r_pt[X] + 1100.0 * lean;
	const double tol = rtip->rti_tol.perp;
	if (!NEAR_EQUAL(span.seg_in.hit_normal[Z], -1.0 / sqrt(5.0), tol) ||
	    !NEAR_EQUAL(span.seg_out.hit_normal[Z], 1.0, tol) ||
	    !NEAR_EQUAL(uv.uv_v, (500.0 - radius) / 400.0, tol)) {
	    bu_log("REVOLVE profile sign %g lean %g: normals Z %g and %g, cap V %g\n",
		sign, lean, span.seg_in.hit_normal[Z], span.seg_out.hit_normal[Z], uv.uv_v);
	    ++failures;
	}
    }
    stp->st_meth->ft_free(stp);
    bu_free(stp, "vshot soltab");
    return failures;
}


/* In the z = -3 section the tilted ellipse crosses the rotation axis.
 * Its signed radial coordinates satisfy 73r^2 - 222r - 148 = 0.  Only
 * the positive root bounds the solid.  At z = 0 both radii are valid. */
static int
check_eto_hits(struct rt_i *rtip, struct resource *resp)
{
    struct rt_eto_internal torus = {};
    torus.eto_magic = RT_ETO_INTERNAL_MAGIC;
    VSET(torus.eto_N, 0.0, 0.0, 1.0);
    VSET(torus.eto_C, 3.0, 0.0, 4.0);
    torus.eto_r = 3.0;
    torus.eto_rd = 2.5;
    struct directory entry;
    struct soltab *stp = prep_solid(rtip, ID_ETO, &torus, &entry, "tilted.s");
    if (!stp)
	return 1;

    struct application ap;
    RT_APPLICATION_INIT(&ap);
    ap.a_rt_i = rtip;
    ap.a_resource = resp;
    const double outer = (111.0 + sqrt(111.0 * 111.0 + 73.0 * 148.0)) / 73.0;
    const double half_width = 25.0 / sqrt(73.0);
    const double origin = 2.0 * (torus.eto_r + half_width);
    int failures = 0;
    for (double height : {-3.0, 0.0}) {
	struct xray ray = {};
	ray.magic = RT_RAY_MAGIC;
	VSET(ray.r_pt, -origin, 0.0, height);
	VSET(ray.r_dir, 1.0, 0.0, 0.0);

	std::vector<double> expected = ZERO(height) ?
	    std::vector<double>{-torus.eto_r - half_width, -torus.eto_r + half_width,
		torus.eto_r - half_width, torus.eto_r + half_width} :
	    std::vector<double>{-outer, outer};
	for (double &distance : expected)
	    distance += origin;
	if (!check_hit_distances(stp, &ray, &ap, expected))
	    ++failures;
    }

    struct xray contract_hit = {};
    contract_hit.magic = RT_RAY_MAGIC;
    VSET(contract_hit.r_pt, -origin, 0.0, -3.0);
    VSET(contract_hit.r_dir, 1.0, 0.0, 0.0);
    struct xray missed = contract_hit;
    missed.r_pt[Y] = 2.0 * (torus.eto_r + half_width);
    struct soltab *contract_solids[3] = {stp, stp, NULL};
    struct xray *contract_rays[3] = {&contract_hit, &missed, NULL};
    struct application *batch_apps[] = {&ap, NULL};
    for (struct application *batch_ap : batch_apps) {
	struct seg contract_segments[3] = {};
	contract_segments[1].seg_stp = stp;
	contract_segments[2].seg_stp = stp;
	const long segment_gets = resp->re_segget;
	const long segment_frees = resp->re_segfree;
	stp->st_meth->ft_vshot(contract_solids, contract_rays,
	    contract_segments, 3, batch_ap);
	const bool contract_ok =
	    segment_gets == resp->re_segget &&
	    segment_frees == resp->re_segfree &&
	    contract_segments[1].seg_stp == NULL &&
	    contract_segments[2].seg_stp == stp &&
	    check_batch_span(stp, &contract_hit, &ap,
		&contract_segments[0], 1);
	if (!contract_ok) {
	    bu_log("ETO batch violated hit, miss, skip, or allocation contracts\n");
	    ++failures;
	}
    }
    stp->st_meth->ft_free(stp);
    bu_free(stp, "vshot soltab");
    return failures;
}


// A shallow lean can move a long cylinder's far end, or tilt the cap
// of a broad one, by much more than the distance tolerance. Compare
// both shot paths with the sections of the original solid.
static int
check_skew_cylinders(struct rt_i *rtip, struct resource *resp)
{
    struct application ap;
    RT_APPLICATION_INIT(&ap);
    ap.a_rt_i = rtip;
    ap.a_resource = resp;
    const double slope = 0.5 * RT_DOT_TOL;
    const double tol = rtip->rti_tol.dist;
    for (bool tall : {true, false}) {
	const double height = tall ? 100.0 : 1.0;
	const double radius = tall ? 1.0 : 100.0;
	struct rt_tgc_internal cylinder = {};
	cylinder.magic = RT_TGC_INTERNAL_MAGIC;
	VSET(cylinder.h, slope * height, 0.0, height);
	VSET(cylinder.a, radius, 0.0, 0.0);
	VSET(cylinder.b, 0.0, radius, 0.0);
	VMOVE(cylinder.c, cylinder.a);
	VMOVE(cylinder.d, cylinder.b);
	struct directory entry;
	struct soltab *stp = prep_solid(rtip, ID_TGC, &cylinder, &entry, "skew.s");
	if (!stp)
	    return 1;

	struct xray ray = {};
	ray.magic = RT_RAY_MAGIC;
	if (tall) {
	    VSET(ray.r_pt, 0.5 * cylinder.h[X] - 2.0 * radius, 0.0, 0.5 * height);
	    VSET(ray.r_dir, 1.0, 0.0, 0.0);
	} else {
	    VSET(ray.r_pt, 0.5 * radius, 0.0, -height);
	    VSET(ray.r_dir, 0.0, 0.0, 1.0);
	}
	double start, end;
	struct seg span = {};
	struct xray *rp = &ray;
	stp->st_meth->ft_vshot(&stp, &rp, &span, 1, &ap);
	const double expected = tall ? radius : height;
	const double last = tall ? 3.0 * radius : 2.0 * height;
	const bool valid = scalar_outer_span(stp->st_meth, stp, &ray, &ap, resp, start, end) &&
	    NEAR_EQUAL(start, expected, tol) && NEAR_EQUAL(end, last, tol) &&
	    span.seg_stp && NEAR_EQUAL(span.seg_in.hit_dist, expected, tol) &&
	    NEAR_EQUAL(span.seg_out.hit_dist, last, tol);
	stp->st_meth->ft_free(stp);
	bu_free(stp, "vshot soltab");
	if (!valid) {
	    bu_log("Skew cylinder %s distances %.12g to %.12g, expected %g to %g\n",
		tall ? "wall" : "cap", start, end, expected, last);
	    return 1;
	}
    }
    return 0;
}


static int
check_hrt_vshot(struct rt_i *rtip, struct resource *resp)
{
    struct rt_hrt_internal first = {};
    first.hrt_magic = RT_HRT_INTERNAL_MAGIC;
    VSET(first.v, 3.0, -2.0, 5.0);
    VSET(first.xdir, 8.0, 6.0, 0.0);
    VSET(first.ydir, -3.0, 4.0, 0.0);
    VSET(first.zdir, 0.0, 0.0, 4.0);
    first.d = 0.5;

    /* d is a validated legacy field.  A second value must preserve the
     * established scalar HRT surface, and therefore the B-Rep contract. */
    struct rt_hrt_internal second = first;
    second.d = 2.0;

    struct directory first_entry;
    struct directory second_entry;
    struct soltab *first_stp = prep_solid(rtip, ID_HRT, &first, &first_entry,
	"hrt-vshot-first.s");
    struct soltab *second_stp = prep_solid(rtip, ID_HRT, &second, &second_entry,
	"hrt-vshot-second.s");
    if (!first_stp || !second_stp) {
	if (first_stp) {
	    first_stp->st_meth->ft_free(first_stp);
	    bu_free(first_stp, "vshot soltab");
	}
	if (second_stp) {
	    second_stp->st_meth->ft_free(second_stp);
	    bu_free(second_stp, "vshot soltab");
	}
	return 1;
    }

    struct application ap;
    RT_APPLICATION_INIT(&ap);
    ap.a_rt_i = rtip;
    ap.a_resource = resp;

    struct xray rays[HRT_RAY_COUNT];
    struct xray *ray_ptrs[HRT_RAY_COUNT];
    struct soltab *first_stps[HRT_RAY_COUNT];
    struct soltab *second_stps[HRT_RAY_COUNT];
    bool scalar_hits[HRT_RAY_COUNT];
    double scalar_entries[HRT_RAY_COUNT];
    double scalar_exits[HRT_RAY_COUNT];

    for (int i = 0; i < HRT_RAY_COUNT; ++i) {
	const double angle = M_2PI * static_cast<double>(i) /
	    static_cast<double>(HRT_RAY_COUNT);
	vect_t shell = {cos(angle), sin(angle), 0.5 * sin(2.0 * angle)};
	VUNITIZE(shell);
	point_t origin;
	VJOIN3(origin, first.v, 3.0 * shell[X], first.xdir,
	    3.0 * shell[Y], first.ydir, 3.0 * shell[Z], first.zdir);
	point_t target;
	VJOIN3(target, first.v, 0.25 * cos(5.0 * angle), first.xdir,
	    0.15 * sin(3.0 * angle), first.ydir,
	    0.20 * cos(7.0 * angle), first.zdir);

	std::memset(&rays[i], 0, sizeof(rays[i]));
	rays[i].magic = RT_RAY_MAGIC;
	rays[i].index = i;
	VMOVE(rays[i].r_pt, origin);
	VSUB2(rays[i].r_dir, target, origin);
	VUNITIZE(rays[i].r_dir);
	ray_ptrs[i] = &rays[i];
	first_stps[i] = first_stp;
	second_stps[i] = second_stp;
	scalar_hits[i] = scalar_outer_span(first_stp->st_meth, first_stp,
	    &rays[i], &ap, resp, scalar_entries[i], scalar_exits[i]);
    }

    struct seg first_segments[HRT_RAY_COUNT] = {};
    struct seg second_segments[HRT_RAY_COUNT] = {};
    first_stp->st_meth->ft_vshot(first_stps, ray_ptrs, first_segments,
	HRT_RAY_COUNT, &ap);
    second_stp->st_meth->ft_vshot(second_stps, ray_ptrs, second_segments,
	HRT_RAY_COUNT, &ap);

    int failures = 0;
    for (unsigned int corner = 0; corner < 8; ++corner) {
	point_t point = {
	    (corner & 1) ? first_stp->st_max[X] : first_stp->st_min[X],
	    (corner & 2) ? first_stp->st_max[Y] : first_stp->st_min[Y],
	    (corner & 4) ? first_stp->st_max[Z] : first_stp->st_min[Z]
	};
	if (DIST_PNT_PNT(point, first_stp->st_center) >
		first_stp->st_bradius + 1.0e-9)
	{
	    ++failures;
	    break;
	}
    }
    int hits = 0;
    for (int i = 0; i < HRT_RAY_COUNT; ++i) {
	const bool first_hit = first_segments[i].seg_stp != NULL;
	const bool second_hit = second_segments[i].seg_stp != NULL;
	if (scalar_hits[i])
	    ++hits;
	if (first_hit != scalar_hits[i] || second_hit != scalar_hits[i]) {
	    ++failures;
	    continue;
	}
	if (!scalar_hits[i])
	    continue;
	if (!NEAR_EQUAL(first_segments[i].seg_in.hit_dist,
		scalar_entries[i], 1.0e-6) ||
	    !NEAR_EQUAL(first_segments[i].seg_out.hit_dist,
		scalar_exits[i], 1.0e-6) ||
	    !NEAR_EQUAL(second_segments[i].seg_in.hit_dist,
		first_segments[i].seg_in.hit_dist, 1.0e-6) ||
	    !NEAR_EQUAL(second_segments[i].seg_out.hit_dist,
		first_segments[i].seg_out.hit_dist, 1.0e-6))
	{
	    ++failures;
	}
    }
    if (hits == 0)
	++failures;

    std::printf("# HRT correctness: %d/%d rays hit, %d scalar/vshot or d-contract mismatch(es)\n",
	hits, HRT_RAY_COUNT, failures);
    first_stp->st_meth->ft_free(first_stp);
    second_stp->st_meth->ft_free(second_stp);
    bu_free(first_stp, "vshot soltab");
    bu_free(second_stp, "vshot soltab");
    return failures ? 1 : 0;
}


int
main(int argc, char *argv[])
{
    bu_setprogname(argv[0]);

    /* minimum wall-clock seconds each timed phase (shot, vshot) must run;
     * the repetition count is auto-calibrated to reach it.  Override via
     * argv[1].  With 9 N-levels x 2 phases, the default ~10s/phase yields a
     * total run of roughly 3 minutes. */
    double min_seconds = 10.0;
    if (argc > 1) {
	double v = atof(argv[1]);
	if (v > 0.0)
	    min_seconds = v;
    }
    const double min_us = min_seconds * 1.0e6;

    /* ------------------------------------------------------------------
     * Build a sphere as a spherical ellipsoid internal.
     * ------------------------------------------------------------------ */
    const double R = 100.0;
    struct rt_ell_internal ell;
    ell.magic = RT_ELL_INTERNAL_MAGIC;
    VSET(ell.v, 0.0, 0.0, 0.0);
    VSET(ell.a,   R, 0.0, 0.0);
    VSET(ell.b, 0.0,   R, 0.0);
    VSET(ell.c, 0.0, 0.0,   R);

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern.idb_type = ID_ELL;
    intern.idb_meth = &OBJ[ID_ELL];
    intern.idb_ptr = (void *)&ell;

    /* ------------------------------------------------------------------
     * Minimal rt instance: supplies valid tolerances + resource infra.
     * ------------------------------------------------------------------ */
    struct rt_i *rtip = rt_dirbuild_inmem(NULL, 0, NULL, 0);
    if (!rtip)
	bu_exit(1, "rt_dirbuild_inmem() failed\n");

    rtip->rti_tol.magic = BN_TOL_MAGIC;
    rtip->rti_tol.dist = 0.0005;
    rtip->rti_tol.dist_sq = rtip->rti_tol.dist * rtip->rti_tol.dist;
    rtip->rti_tol.perp = 1.0e-6;
    rtip->rti_tol.para = 1.0 - 1.0e-6;

    rt_init_resource(&rt_uniresource, 0, rtip);
    struct resource *resp = &rt_uniresource;	/* RT_*_SEG macros need a ptr lvalue */

    if (check_tgc_hits(rtip, resp))
	bu_exit(1, "FAIL: TGC body intersection regression\n");

    if (check_tor_hits(rtip, resp))
	bu_exit(1, "FAIL: TOR skipped-slot regression\n");

    for (double sign : {1.0, -1.0}) {
	if (check_revolve_hits(rtip, resp, sign))
	    bu_exit(1, "FAIL: REVOLVE scalar/vshot intersection regression\n");
    }

    if (check_eto_hits(rtip, resp))
	bu_exit(1, "FAIL: ETO scalar/vshot intersection regression\n");

    if (check_skew_cylinders(rtip, resp))
	bu_exit(1, "FAIL: skew cylinder intersection regression\n");

    if (check_hrt_vshot(rtip, resp))
	bu_exit(1, "FAIL: HRT scalar/vshot compatibility regression\n");

    /* ------------------------------------------------------------------
     * Hand-build and prep one soltab via the exported functab.
     * ------------------------------------------------------------------ */
    struct soltab *stp = (struct soltab *)bu_calloc(1, sizeof(struct soltab), "soltab");
    stp->l.magic = RT_SOLTAB_MAGIC;
    stp->l2.magic = RT_SOLTAB2_MAGIC;
    stp->st_rtip = rtip;

    if (OBJ[ID_ELL].ft_prep(stp, &intern, rtip))
	bu_exit(1, "ft_prep() failed\n");

    const struct rt_functab *ft = stp->st_meth;
    if (stp->st_id != ID_SPH)
	bu_exit(1, "prep did not resolve to ID_SPH (st_id=%d)\n", stp->st_id);
    if (!ft->ft_shot || !ft->ft_vshot)
	bu_exit(1, "primitive '%s' missing ft_shot/ft_vshot\n", ft->ft_name);

    printf("# primitive: %s   (st_id=%d, radius=%.1f)\n", ft->ft_label, stp->st_id, R);

    /* ------------------------------------------------------------------
     * Application + reusable per-ray scratch arrays.
     * ------------------------------------------------------------------ */
    struct application ap;
    RT_APPLICATION_INIT(&ap);
    ap.a_rt_i = rtip;
    ap.a_resource = resp;

    struct xray   rays[MAXN];
    struct soltab *stparr[MAXN];	/* all point at the single soltab */
    struct xray   *rparr[MAXN];		/* pointers into rays[]          */
    struct seg     segarr[MAXN];	/* flat vshot result array       */

    /* Reproducible random rays: origins on a shell at 5R, aimed at a
     * jittered point near the center so we get a realistic hit/miss mix. */
    std::mt19937_64 rng(0x5EED1234ULL);
    std::uniform_real_distribution<double> u(-1.0, 1.0);
    for (int i = 0; i < MAXN; i++) {
	vect_t d, off;
	do {
	    VSET(d, u(rng), u(rng), u(rng));
	} while (MAGSQ(d) < 1.0e-6);
	VUNITIZE(d);

	point_t origin;
	VSCALE(origin, d, 5.0 * R);		/* 5R out in direction d   */

	/* aim back toward center +/- 2R jitter -> ~mix of hits/misses */
	VSET(off, u(rng) * 2.0 * R, u(rng) * 2.0 * R, u(rng) * 2.0 * R);
	vect_t dir;
	VSUB2(dir, off, origin);
	VUNITIZE(dir);

	rays[i].magic = RT_RAY_MAGIC;
	rays[i].index = i;
	VMOVE(rays[i].r_pt, origin);
	VMOVE(rays[i].r_dir, dir);

	stparr[i] = stp;
	rparr[i] = &rays[i];
    }

    /* ------------------------------------------------------------------
     * Correctness: confirm shot and vshot agree, ray by ray.
     * ------------------------------------------------------------------ */
    {
	int hits = 0;
	double maxdiff = 0.0;
	int mismatch = 0;
	for (int i = 0; i < MAXN; i++) {
	    struct seg shead;
	    BU_LIST_INIT(&shead.l);
	    int nh = ft->ft_shot(stp, &rays[i], &ap, &shead);

	    struct soltab *one_stp[1] = { stp };
	    struct xray   *one_rp[1]  = { &rays[i] };
	    struct seg     one_seg[1];
	    one_seg[0].seg_stp = (struct soltab *)0;
	    ft->ft_vshot(one_stp, one_rp, one_seg, 1, &ap);

	    int shot_hit = (nh > 0);
	    int vshot_hit = (one_seg[0].seg_stp != (struct soltab *)0);
	    if (shot_hit != vshot_hit) {
		mismatch++;
	    } else if (shot_hit) {
		struct seg *s = BU_LIST_FIRST(seg, &shead.l);
		double din = fabs(s->seg_in.hit_dist - one_seg[0].seg_in.hit_dist);
		double dout = fabs(s->seg_out.hit_dist - one_seg[0].seg_out.hit_dist);
		if (din > maxdiff) maxdiff = din;
		if (dout > maxdiff) maxdiff = dout;
		hits++;
	    }
	    /* recycle the shot seg list */
	    struct seg *s_tmp;
	    while (BU_LIST_WHILE(s_tmp, seg, &shead.l)) {
		BU_LIST_DEQUEUE(&s_tmp->l);
		RT_FREE_SEG(s_tmp, resp);
	    }
	}

	/* shot and vshot run identical arithmetic, so distances should match
	 * to the bit; allow a tiny slack for any compiler FP reassociation. */
	const double match_tol = 1.0e-6;

	printf("# correctness: %d/%d rays hit, %d in/out mismatches, max |dist diff| = %.3e\n",
	       hits, MAXN, mismatch, maxdiff);
	if (mismatch)
	    bu_exit(1, "FAIL: shot/vshot disagree on %d hit/miss result(s)\n", mismatch);
	if (maxdiff > match_tol)
	    bu_exit(1, "FAIL: shot/vshot hit distances differ by %.3e (> %.3e)\n",
		    maxdiff, match_tol);
    }

    /* ------------------------------------------------------------------
     * Timing.
     * ------------------------------------------------------------------ */
    static const int Ns[] = {1, 2, 4, 8, 16, 32, 64, 128, 256};
    const int nNs = (int)(sizeof(Ns) / sizeof(Ns[0]));

    printf("\n# >= %.1f s per timed phase (reps auto-calibrated)\n\n", min_seconds);
    printf("%6s %12s %11s %7s %12s %11s %7s %9s\n",
	   "N", "shot reps", "shot ns", "shot s", "vshot reps", "vshot ns", "vshot s", "speedup");
    printf("%6s %12s %11s %7s %12s %11s %7s %9s\n",
	   "------", "------------", "-----------", "-------",
	   "------------", "-----------", "-------", "---------");

    volatile double sink = 0.0;	/* defeat dead-code elimination */

    for (int k = 0; k < nNs; k++) {
	const int N = Ns[k];

	/* warm up both paths once */
	for (int i = 0; i < N; i++) {
	    struct seg shead;
	    BU_LIST_INIT(&shead.l);
	    ft->ft_shot(stp, &rays[i], &ap, &shead);
	    struct seg *s;
	    while (BU_LIST_WHILE(s, seg, &shead.l)) {
		BU_LIST_DEQUEUE(&s->l);
		RT_FREE_SEG(s, resp);
	    }
	}
	ft->ft_vshot(stparr, rparr, segarr, N, &ap);

	/* ---- ft_shot: N individual calls per rep; grow reps until the
	 * timed run spans at least min_seconds, then keep that run ---- */
	int64_t shot_reps = 1024;
	int64_t shot_dt = 0;
	double chk_shot = 0.0;
	for (;;) {
	    chk_shot = 0.0;
	    int64_t t0 = bu_gettime();
	    for (int64_t r = 0; r < shot_reps; r++) {
		struct seg shead;
		BU_LIST_INIT(&shead.l);
		for (int i = 0; i < N; i++)
		    ft->ft_shot(stp, &rays[i], &ap, &shead);
		/* consume + recycle (intrinsic to the per-ray seg-list design) */
		struct seg *s;
		while (BU_LIST_WHILE(s, seg, &shead.l)) {
		    chk_shot += s->seg_in.hit_dist;
		    BU_LIST_DEQUEUE(&s->l);
		    RT_FREE_SEG(s, resp);
		}
	    }
	    shot_dt = bu_gettime() - t0;
	    if ((double)shot_dt >= min_us || shot_reps > (INT64_C(1) << 40))
		break;
	    /* scale toward target with 15% headroom (>=2x each step) */
	    double factor = (min_us / (double)(shot_dt > 0 ? shot_dt : 1)) * 1.15;
	    if (factor < 2.0)
		factor = 2.0;
	    shot_reps = (int64_t)((double)shot_reps * factor) + 1;
	}

	/* ---- ft_vshot: one batched call per rep; same calibration ---- */
	int64_t vshot_reps = 1024;
	int64_t vshot_dt = 0;
	double chk_vshot = 0.0;
	for (;;) {
	    chk_vshot = 0.0;
	    int64_t t2 = bu_gettime();
	    for (int64_t r = 0; r < vshot_reps; r++) {
		ft->ft_vshot(stparr, rparr, segarr, N, &ap);
		for (int i = 0; i < N; i++)
		    if (segarr[i].seg_stp)
			chk_vshot += segarr[i].seg_in.hit_dist;
	    }
	    vshot_dt = bu_gettime() - t2;
	    if ((double)vshot_dt >= min_us || vshot_reps > (INT64_C(1) << 40))
		break;
	    double factor = (min_us / (double)(vshot_dt > 0 ? vshot_dt : 1)) * 1.15;
	    if (factor < 2.0)
		factor = 2.0;
	    vshot_reps = (int64_t)((double)vshot_reps * factor) + 1;
	}

	sink += chk_shot + chk_vshot;

	double shot_ns = (double)shot_dt * 1000.0 / ((double)shot_reps * (double)N);
	double vshot_ns = (double)vshot_dt * 1000.0 / ((double)vshot_reps * (double)N);
	double speedup = (vshot_ns > 0.0) ? shot_ns / vshot_ns : 0.0;

	printf("%6d %12" PRId64 " %11.3f %7.1f %12" PRId64 " %11.3f %7.1f %8.2fx\n",
	       N, shot_reps, shot_ns, (double)shot_dt / 1.0e6,
	       vshot_reps, vshot_ns, (double)vshot_dt / 1.0e6, speedup);
	fflush(stdout);
    }

    (void)sink;		/* volatile reads/writes keep the checksum work live */

    bu_free(stp, "soltab");
    return 0;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
