/*                        S K E T C H . H
 * BRL-CAD
 *
 * Copyright (c) 1993-2026 United States Government as represented by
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
/** @addtogroup rt_sketch */
/** @{ */
/** @file rt/primitives/sketch.h */

#ifndef RT_PRIMITIVES_SKETCH_H
#define RT_PRIMITIVES_SKETCH_H

#include "common.h"
#include "vmath.h"
#include "bu/list.h"
#include "bu/vls.h"
#include "bn/tol.h"
#include "bv/defines.h"
#include "rt/defines.h"
#include "rt/directory.h"
#include "rt/db_instance.h"

__BEGIN_DECLS

/* SKETCH specific editing info */
struct rt_sketch_edit {
    int curr_vert;  /* index of the currently selected vertex (-1 = none) */
    int curr_seg;   /* index of the currently selected curve segment (-1 = none) */
    /* Mouse-proximity pick: ft_edit_xy stores cursor here; ft_edit reads it */
    point_t v_pos;      /* view-space cursor position set by ft_edit_xy */
    int v_pos_valid;    /* non-zero when v_pos holds a pending proximity query */
};

/** An independently owned polynomial or rational Bezier span.
 *
 * Control points are Euclidean.  A NULL weights array denotes a polynomial
 * span; otherwise every weight is finite, positive, and normalized by a
 * common scale.
 */
struct rt_sketch_bezier_span {
    int degree;
    point2d_t *ctl_points;
    fastf_t *weights;
};

/** The non-empty knot spans of a NURBS curve in exact Bezier form. */
struct rt_sketch_bezier_curve {
    size_t count;
    struct rt_sketch_bezier_span *spans;
};

RT_EXPORT extern int rt_check_curve(const struct rt_curve *crv,
				    const struct rt_sketch_internal *skt,
				    int noisy);

RT_EXPORT extern void rt_sketch_bounds(struct rt_sketch_internal *sketch,
				       fastf_t *bounds);

/**
 * Convert a sketch NURBS segment into exact polynomial or rational Bezier
 * spans.  Rational sketch vertices are interpreted as homogeneous numerator
 * coordinates and returned as Euclidean controls with separate weights.
 *
 * Returns zero on success.  The result is initialized to empty on entry and
 * must be released with rt_sketch_bezier_curve_free() after success.
 */
RT_EXPORT extern int rt_sketch_nurb_to_beziers(
	struct rt_sketch_bezier_curve *result,
	const struct rt_sketch_internal *sketch,
	const struct nurb_seg *segment);

/** Convert any supported sketch segment into exact Bezier spans.
 *
 * Lines and polynomial Beziers map to one span, circular arcs map to exact
 * rational quadratic spans, and NURBS map one-to-one with their non-empty
 * knot spans.  Segment traversal direction does not change the geometric
 * spans.  The initialized result must be released with
 * rt_sketch_bezier_curve_free() after success.
 */
RT_EXPORT extern int rt_sketch_segment_to_beziers(
	struct rt_sketch_bezier_curve *result,
	const struct rt_sketch_internal *sketch,
	size_t segment_index);

/** Recover the exact center, radius, and directed angular interval of a
 * circular sketch segment. */
RT_EXPORT extern int rt_sketch_arc_parameters(
	point2d_t center,
	fastf_t *radius,
	fastf_t *start_angle,
	fastf_t *sweep_angle,
	const struct rt_sketch_internal *sketch,
	const struct carc_seg *segment);

/** Release all storage owned by a mapped Bezier curve and reset it. */
RT_EXPORT extern void rt_sketch_bezier_curve_free(
	struct rt_sketch_bezier_curve *curve);

RT_EXPORT extern void rt_curve_reverse_segment(uint32_t *lng);
RT_EXPORT extern void rt_curve_order_segments(struct rt_curve *crv);

RT_EXPORT extern void rt_copy_curve(struct rt_curve *crv_out,
				    const struct rt_curve *crv_in);

RT_EXPORT extern void rt_curve_free(struct rt_curve *crv);
RT_EXPORT extern void rt_copy_curve(struct rt_curve *crv_out,
				    const struct rt_curve *crv_in);
RT_EXPORT extern struct rt_sketch_internal *rt_copy_sketch(const struct rt_sketch_internal *sketch_ip);

RT_EXPORT extern struct bv_scene_obj *
db_sketch_to_scene_obj(const char *sname, struct db_i *dbip, struct directory *dp, struct bview *sv, int flags);

RT_EXPORT extern struct directory *
db_scene_obj_to_sketch(struct db_i *dbip, const char *sname, struct bv_scene_obj *s);

__END_DECLS

/** @} */

#endif /* RT_PRIMITIVES_SKETCH_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
