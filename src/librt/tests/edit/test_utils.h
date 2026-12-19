/*                    T E S T _ U T I L S . H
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

#ifndef RT_EDIT_TEST_UTILS_H
#define RT_EDIT_TEST_UTILS_H

#include "common.h"

#include "bu/defines.h"
#include "bu/malloc.h"
#include "vmath.h"
#include "raytrace.h"
#include "rt/edit.h"
#include "wdb.h"

static inline int
edit_test_get_params(struct rt_edit *edit, int command_id, fastf_t *values)
{
    if (!values)
	return -1;

    struct rt_edit_cmd_values current;
    const enum rt_edit_value_status status =
	rt_edit_cmd_values_get(edit, command_id, &current);
    if (status == RT_EDIT_VALUE_ERROR)
	return -1;
    if (status == RT_EDIT_VALUE_UNAVAILABLE)
	return 0;
    for (size_t i = 0; i < current.value_count; i++) {
	if (current.value_valid[i])
	    values[i] = current.values[i];
    }
    return (int)current.value_count;
}

static inline int
edit_test_make_sketch(struct rt_wdb *wdbp, const char *name, fastf_t marker)
{
    struct rt_sketch_internal *skt;
    BU_ALLOC(skt, struct rt_sketch_internal);
    skt->magic = RT_SKETCH_INTERNAL_MAGIC;
    VSET(skt->V, 0, 0, 0);
    VSET(skt->u_vec, 1, 0, 0);
    VSET(skt->v_vec, 0, 1, 0);
    skt->vert_count = 3;
    skt->verts = (point2d_t *)bu_calloc(3, sizeof(point2d_t), "edit test sketch vertices");
    V2SET(skt->verts[0], marker, 0.0);
    V2SET(skt->verts[1], marker + 1.0, 0.0);
    V2SET(skt->verts[2], marker + 1.0, 1.0);
    skt->curve.count = 3;
    skt->curve.reverse = (int *)bu_calloc(3, sizeof(int), "edit test sketch reverse");
    skt->curve.segment = (void **)bu_calloc(3, sizeof(void *), "edit test sketch segments");
    for (int i = 0; i < 3; ++i) {
	struct line_seg *lsg;
	BU_ALLOC(lsg, struct line_seg);
	lsg->magic = CURVE_LSEG_MAGIC;
	lsg->start = i;
	lsg->end = (i + 1) % 3;
	skt->curve.segment[i] = lsg;
    }

    return wdb_export(wdbp, name, (void *)skt, ID_SKETCH, 1.0);
}

static inline int
edit_test_filename_callback(int UNUSED(argc), const char **UNUSED(argv),
                            void *data, void *result)
{
    *(const char **)result = (const char *)data;
    return BRLCAD_OK;
}

static inline int
edit_test_mouse_knobs_match(const struct rt_edit *s, const point_t view_target)
{
    if (!s || !s->vp || ZERO(s->vp->gv_scale))
	return 0;

    point_t model_target, axes_view;
    vect_t expected_model, expected_view;
    MAT4X3PNT(model_target, s->vp->gv_view2model, view_target);
    VSUB2(expected_model, model_target, s->e_axes_pos);
    VSCALE(expected_model, expected_model, 1.0 / s->vp->gv_scale);
    MAT4X3PNT(axes_view, s->vp->gv_model2view, s->e_axes_pos);
    VSUB2(expected_view, view_target, axes_view);

    return VNEAR_EQUAL(s->k.tra_m_abs, expected_model, VUNITIZE_TOL) &&
	VNEAR_EQUAL(s->k.tra_m_abs_last, expected_model, VUNITIZE_TOL) &&
	VNEAR_EQUAL(s->k.tra_v_abs, expected_view, VUNITIZE_TOL) &&
	VNEAR_EQUAL(s->k.tra_v_abs_last, expected_view, VUNITIZE_TOL);
}

#endif /* RT_EDIT_TEST_UTILS_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
