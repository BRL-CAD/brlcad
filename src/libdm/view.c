/*                          V I E W . C
 * BRL-CAD
 *
 * Copyright (c) 2007-2026 United States Government as represented by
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

#include "common.h"

#include <string.h>

#include "bu/datetime.h"
#include "bu/units.h"
#include "bu/vls.h"
#include "bv/defines.h"
#include "bv/lod.h"
#include "bv/util.h"
#define DM_WITH_RT
#include "dm.h"
#include "dm/faceplate.h"

void
dm_draw_arrow(struct dm *dmp, point_t A, point_t B, fastf_t tip_length, fastf_t tip_width, fastf_t sf)
{
    point_t points[16];
    point_t BmA;
    point_t offset;
    point_t perp1, perp2;
    point_t a_base;
    point_t a_pt1, a_pt2, a_pt3, a_pt4;

    VSUB2(BmA, B, A);

    VUNITIZE(BmA);
    VSCALE(offset, BmA, -tip_length * sf);

    bn_vec_perp(perp1, BmA);
    VUNITIZE(perp1);

    VCROSS(perp2, BmA, perp1);
    VUNITIZE(perp2);

    VSCALE(perp1, perp1, tip_width * sf);
    VSCALE(perp2, perp2, tip_width * sf);

    VADD2(a_base, B, offset);
    VADD2(a_pt1, a_base, perp1);
    VADD2(a_pt2, a_base, perp2);
    VSUB2(a_pt3, a_base, perp1);
    VSUB2(a_pt4, a_base, perp2);

    VMOVE(points[0], B);
    VMOVE(points[1], a_pt1);
    VMOVE(points[2], B);
    VMOVE(points[3], a_pt2);
    VMOVE(points[4], B);
    VMOVE(points[5], a_pt3);
    VMOVE(points[6], B);
    VMOVE(points[7], a_pt4);
    VMOVE(points[8], a_pt1);
    VMOVE(points[9], a_pt2);
    VMOVE(points[10], a_pt2);
    VMOVE(points[11], a_pt3);
    VMOVE(points[12], a_pt3);
    VMOVE(points[13], a_pt4);
    VMOVE(points[14], a_pt4);
    VMOVE(points[15], a_pt1);

    (void)dm_draw_lines_3d(dmp, 16, points, 0);
}

// Draw an arrow head for each MOVE+LAST_DRAW paring
void
dm_add_arrows(struct dm *dmp, struct bv_scene_obj *s)
{
    struct bv_vlist *vp = (struct bv_vlist *)&s->s_vlist;
    struct bv_vlist *tvp;
    point_t A = VINIT_ZERO;
    point_t B = VINIT_ZERO;
    int pcnt = 0;
    if (!s->s_arrow)
	return;
    if (NEAR_ZERO(s->s_os->s_arrow_tip_length, SMALL_FASTF) || NEAR_ZERO(s->s_os->s_arrow_tip_width, SMALL_FASTF))
       return;
    for (BU_LIST_FOR(tvp, bv_vlist, &vp->l)) {
	int nused = tvp->nused;
	int *cmd = tvp->cmd;
	point_t *pt = tvp->pt;
	for (int i = 0; i < nused; i++, cmd++, pt++) {
	    pcnt++;
	    switch (*cmd) {
		case BV_VLIST_LINE_MOVE:
		    if (pcnt > 1) {
			// We have a move and more than one point - add an arrow
			// to the A -> B segment at B
			dm_draw_arrow(dmp, A, B, s->s_os->s_arrow_tip_length, s->s_os->s_arrow_tip_width, 1.0);
		    }
		    VMOVE(B,*pt);
		    break;
		case BV_VLIST_LINE_DRAW:
		    VMOVE(A,B);
		    VMOVE(B,*pt);
		    break;
		default:
		    // For these purposes, we're only interested in lines
		    break;
	    }

	}
    }
    // Get the last pairing
    if (pcnt > 1)
	dm_draw_arrow(dmp, A, B, s->s_os->s_arrow_tip_length, s->s_os->s_arrow_tip_width, 1.0);
}

void
dm_draw_arrows(struct dm *dmp, struct bv_data_arrow_state *gdasp, fastf_t sf)
{
    register int i;
    int saveLineWidth;
    int saveLineStyle;

    if (gdasp->gdas_num_points < 1)
	return;

    saveLineWidth = dm_get_linewidth(dmp);
    saveLineStyle = dm_get_linestyle(dmp);

    /* set color */
    (void)dm_set_fg(dmp,
		    gdasp->gdas_color[0],
		    gdasp->gdas_color[1],
		    gdasp->gdas_color[2], 1, 1.0);

    /* set linewidth */
    (void)dm_set_line_attr(dmp, gdasp->gdas_line_width, 0);  /* solid lines */

    (void)dm_draw_lines_3d(dmp,
			   gdasp->gdas_num_points,
			   gdasp->gdas_points, 0);

    for (i = 0; i < gdasp->gdas_num_points; i += 2) {
	point_t points[16];
	point_t A, B;
	point_t BmA;
	point_t offset;
	point_t perp1, perp2;
	point_t a_base;
	point_t a_pt1, a_pt2, a_pt3, a_pt4;

	VMOVE(A, gdasp->gdas_points[i]);
	VMOVE(B, gdasp->gdas_points[i+1]);
	VSUB2(BmA, B, A);

	VUNITIZE(BmA);
	VSCALE(offset, BmA, -gdasp->gdas_tip_length * sf);

	bn_vec_perp(perp1, BmA);
	VUNITIZE(perp1);

	VCROSS(perp2, BmA, perp1);
	VUNITIZE(perp2);

	VSCALE(perp1, perp1, gdasp->gdas_tip_width * sf);
	VSCALE(perp2, perp2, gdasp->gdas_tip_width * sf);

	VADD2(a_base, B, offset);
	VADD2(a_pt1, a_base, perp1);
	VADD2(a_pt2, a_base, perp2);
	VSUB2(a_pt3, a_base, perp1);
	VSUB2(a_pt4, a_base, perp2);

	VMOVE(points[0], B);
	VMOVE(points[1], a_pt1);
	VMOVE(points[2], B);
	VMOVE(points[3], a_pt2);
	VMOVE(points[4], B);
	VMOVE(points[5], a_pt3);
	VMOVE(points[6], B);
	VMOVE(points[7], a_pt4);
	VMOVE(points[8], a_pt1);
	VMOVE(points[9], a_pt2);
	VMOVE(points[10], a_pt2);
	VMOVE(points[11], a_pt3);
	VMOVE(points[12], a_pt3);
	VMOVE(points[13], a_pt4);
	VMOVE(points[14], a_pt4);
	VMOVE(points[15], a_pt1);

	(void)dm_draw_lines_3d(dmp, 16, points, 0);
    }

    /* Restore the line attributes */
    (void)dm_set_line_attr(dmp, saveLineWidth, saveLineStyle);
}

#define DM_DRAW_POLY(_dmp, _gdpsp, _i, _last_poly, _mode) {	\
	size_t _j; \
	\
	/* set color */ \
	(void)dm_set_fg((_dmp), \
			(_gdpsp)->gdps_polygons.polygon[_i].gp_color[0], \
			(_gdpsp)->gdps_polygons.polygon[_i].gp_color[1], \
			(_gdpsp)->gdps_polygons.polygon[_i].gp_color[2], \
			1, 1.0);					\
	\
	for (_j = 0; _j < (_gdpsp)->gdps_polygons.polygon[_i].num_contours; ++_j) { \
	    size_t _last = (_gdpsp)->gdps_polygons.polygon[_i].contour[_j].num_points-1; \
	    int _line_style; \
	    \
	    /* always draw holes using segmented lines */ \
	    if ((_gdpsp)->gdps_polygons.polygon[_i].hole[_j]) { \
		_line_style = 1; \
	    } else { \
		_line_style = (_gdpsp)->gdps_polygons.polygon[_i].gp_line_style; \
	    } \
	    \
	    /* set the linewidth and linestyle for polygon i, contour j */	\
	    (void)dm_set_line_attr((_dmp), \
				   (_gdpsp)->gdps_polygons.polygon[_i].gp_line_width, \
				   _line_style); \
	    \
	    (void)dm_draw_lines_3d((_dmp),				\
				   (_gdpsp)->gdps_polygons.polygon[_i].contour[_j].num_points, \
				   (_gdpsp)->gdps_polygons.polygon[_i].contour[_j].point, 1); \
	    \
	    if (_mode != BV_POLY_CONTOUR_MODE || _i != _last_poly || (_gdpsp)->gdps_cflag == 0) { \
		(void)dm_draw_line_3d((_dmp),				\
				      (_gdpsp)->gdps_polygons.polygon[_i].contour[_j].point[_last], \
				      (_gdpsp)->gdps_polygons.polygon[_i].contour[_j].point[0]); \
	    } \
	}}


void
dm_draw_polys(struct dm *dmp, bv_data_polygon_state *gdpsp, int mode)
{
    register size_t i, last_poly;
    int saveLineWidth;
    int saveLineStyle;

    if (gdpsp->gdps_polygons.num_polygons < 1)
	return;

    saveLineWidth = dm_get_linewidth(dmp);
    saveLineStyle = dm_get_linestyle(dmp);

    last_poly = gdpsp->gdps_polygons.num_polygons - 1;
    for (i = 0; i < gdpsp->gdps_polygons.num_polygons; ++i) {
	if (i == gdpsp->gdps_target_polygon_i)
	    continue;

	DM_DRAW_POLY(dmp, gdpsp, i, last_poly, mode);
    }

    /* draw the target poly last */
    DM_DRAW_POLY(dmp, gdpsp, gdpsp->gdps_target_polygon_i, last_poly, mode);

    /* Restore the line attributes */
    (void)dm_set_line_attr(dmp, saveLineWidth, saveLineStyle);
}

void
dm_draw_lines(struct dm *dmp, struct bv_data_line_state *gdlsp)
{
    int saveLineWidth;
    int saveLineStyle;

    if (gdlsp->gdls_num_points < 1)
	return;

    saveLineWidth = dm_get_linewidth(dmp);
    saveLineStyle = dm_get_linestyle(dmp);

    /* set color */
    (void)dm_set_fg(dmp,
		    gdlsp->gdls_color[0],
		    gdlsp->gdls_color[1],
		    gdlsp->gdls_color[2], 1, 1.0);

    /* set linewidth */
    (void)dm_set_line_attr(dmp, gdlsp->gdls_line_width, 0);  /* solid lines */

    (void)dm_draw_lines_3d(dmp,
			   gdlsp->gdls_num_points,
			   gdlsp->gdls_points, 0);

    /* Restore the line attributes */
    (void)dm_set_line_attr(dmp, saveLineWidth, saveLineStyle);
}



/* Bounds are measured by the backend, in pixels, since a fixed character
 * estimate cannot accommodate proportional fonts or display scaling. */
static fastf_t
status_text_width(struct dm *dmp, const char *text)
{
    vect2d_t bmin = {0, 0}, bmax = {0, 0};
    if (dm_string_bbox_2d(dmp, &bmin, &bmax, text, 0, 0, 0, 0) == BRLCAD_OK &&
	bmax[0] > bmin[0])
	return bmax[0] - bmin[0];
    /* Older backends without bounds use a conservative full-em estimate. */
    return strlen(text) * dm_get_fontsize(dmp);
}

static void
draw_status_text(struct dm *dmp, const char *text, int requested_size)
{
    const int auto_max_size = 14;
    const int auto_min_size = 10;
    const fastf_t line_spacing = 1.3;
    const fastf_t descent_fraction = 0.25;
    const fastf_t margin_fraction = 0.02;
    const int minimum_margin = 6;
    int width = dm_get_width(dmp), height = dm_get_height(dmp);
    int size = requested_size > 0 ? requested_size : auto_max_size;
    int saved_size = dm_get_fontsize(dmp);
    struct bu_vls wrapped = BU_VLS_INIT_ZERO;
    struct bu_vls line = BU_VLS_INIT_ZERO;
    size_t lines = 0;
    const char *start = text;
    if (width <= 0 || height <= 0 || !text || !text[0]) return;
    fastf_t margin = FMAX(minimum_margin, width * margin_fraction);
    fastf_t available = FMAX(1, width - 2 * margin);
    dm_set_fontsize(dmp, size);
    if (requested_size <= 0) {
	while (size > auto_min_size && status_text_width(dmp, text) > available)
	    dm_set_fontsize(dmp, --size);
    }

    vect2d_t bmin = {0, 0}, bmax = {0, 0};
    fastf_t text_height = size;
    if (dm_string_bbox_2d(dmp, &bmin, &bmax, "Mg", 0, 0, 0, 0) == BRLCAD_OK &&
	bmax[1] > bmin[1]) text_height = bmax[1] - bmin[1];

    /* Keep the established fixed-size anchor whenever the whole line fits.
     * Existing callers and image controls rely on that placement. */
    const fastf_t fixed_x = -0.98;
    const fastf_t fixed_y = -0.965;
    fastf_t fixed_left = (fixed_x + 1) * 0.5 * width;
    fastf_t fixed_baseline = (fixed_y + 1) * 0.5 * height;
    fastf_t descent = text_height * descent_fraction;
    if (requested_size > 0 && status_text_width(dmp, text) <= width - 2 * fixed_left &&
	fixed_baseline >= descent && fixed_baseline + text_height < height) {
	(void)dm_draw_string_2d(dmp, text, fixed_x, fixed_y, 0, 0);
	dm_set_fontsize(dmp, saved_size);
	return;
    }

    fastf_t advance = text_height * line_spacing;
    fastf_t bottom_baseline = FMAX(minimum_margin, height * margin_fraction) + descent;
    fastf_t top_baseline = height - text_height;
    /* Keep the first fields visible when the viewport cannot fit every row. */
    while (*start && bottom_baseline + lines * advance <= top_baseline) {
	size_t length = strlen(start), fit = 0, space = 0;
	for (size_t i = 1; i <= length; i++) {
	    bu_vls_strncpy(&line, start, i);
	    if (status_text_width(dmp, bu_vls_cstr(&line)) > available) break;
	    fit = i;
	    if (start[i-1] == ' ') space = i-1;
	}
	if (!fit) break;
	if (fit < length && space) fit = space;
	bu_vls_strncat(&wrapped, start, fit);
	bu_vls_putc(&wrapped, '\n');
	lines++;
	start += fit;
	while (*start == ' ') start++;
    }
    char *row = lines ? bu_vls_addr(&wrapped) : NULL;
    for (size_t remaining = lines; remaining > 0; remaining--) {
	char *end = strchr(row, '\n');
	*end = '\0';
	fastf_t baseline = bottom_baseline + (remaining - 1) * advance;
	(void)dm_draw_string_2d(dmp, row, -1 + 2 * margin / width,
	    -1 + 2 * baseline / height, 0, 0);
	row = end + 1;
    }
    bu_vls_free(&line);
    bu_vls_free(&wrapped);
    dm_set_fontsize(dmp, saved_size);
}


void
dm_draw_faceplate(struct bview *v)
{
    struct dm *dmp = (struct dm *)v->dmp;

    /* Center dot */
    if (v->gv_s->gv_center_dot.gos_draw) {
	(void)dm_set_fg(dmp,
			v->gv_s->gv_center_dot.gos_line_color[0],
			v->gv_s->gv_center_dot.gos_line_color[1],
			v->gv_s->gv_center_dot.gos_line_color[2],
			1, 1.0);
	(void)dm_draw_point_2d(dmp, 0.0, 0.0);
    }

    /* Model axes */
    if (v->gv_s->gv_model_axes.draw) {
	point_t map;
	point_t save_map;

	VMOVE(save_map, v->gv_s->gv_model_axes.axes_pos);
	VSCALE(map, v->gv_s->gv_model_axes.axes_pos, v->gv_local2base);
	MAT4X3PNT(v->gv_s->gv_model_axes.axes_pos, v->gv_model2view, map);

	dm_draw_hud_axes(dmp,
		     v->gv_size,
		     v->gv_rotation,
		     &v->gv_s->gv_model_axes);

	VMOVE(v->gv_s->gv_model_axes.axes_pos, save_map);
    }

    /* View axes */
    if (v->gv_s->gv_view_axes.draw) {
	int width, height;
	fastf_t inv_aspect;
	fastf_t save_ypos;

	save_ypos = v->gv_s->gv_view_axes.axes_pos[Y];
	width = dm_get_width(dmp);
	height = dm_get_height(dmp);
	inv_aspect = (fastf_t)height / (fastf_t)width;
	v->gv_s->gv_view_axes.axes_pos[Y] = save_ypos * inv_aspect;
	dm_draw_hud_axes(dmp,
		     v->gv_size,
		     v->gv_rotation,
		     &v->gv_s->gv_view_axes);

	v->gv_s->gv_view_axes.axes_pos[Y] = save_ypos;
    }


    /* View scale - TODO view_scale needs its own text color */
    if (v->gv_s->gv_view_scale.gos_draw)
	dm_draw_scale(dmp,
		      v->gv_size*v->gv_base2local,
		      bu_units_string(1/v->gv_base2local),
		      v->gv_s->gv_view_scale.gos_line_color,
		      v->gv_s->gv_view_params.color);


    /* Draw the angle distance cursor */
    if (v->gv_s->gv_adc.draw)
	dm_draw_adc(dmp, &(v->gv_s->gv_adc), v->gv_view2model, v->gv_model2view);

    /* Draw grid */
    if (v->gv_s->gv_grid.draw) {
	dm_draw_grid(dmp, &v->gv_s->gv_grid, v->gv_scale, v->gv_model2view, v->gv_base2local);
    }

    /* Draw rect */
    if (v->gv_s->gv_rect.draw && v->gv_s->gv_rect.line_width)
	dm_draw_rect(dmp, &v->gv_s->gv_rect);

    dm_draw_faceplate_gui(dmp);

    /* View parameters - drawn last so the FPS incorporates as much as possible
     * of the drawing work. */
    if (v->gv_s->gv_view_params.draw) {

	struct bu_vls vls = BU_VLS_INIT_ZERO;
	point_t center;
	char *ustr = (char *)bu_units_string(v->gv_local2base);
	MAT_DELTAS_GET_NEG(center, v->gv_center);
	VSCALE(center, center, v->gv_base2local);
	int64_t elapsed_time = bu_gettime() - (dmp)->start_time;
	/* Only use reasonable measurements */
	if (elapsed_time > 10LL && elapsed_time < 30000000LL) {
	    /* Smoothly transition to new speed */
	    v->gv_s->gv_frametime = 0.9 * v->gv_s->gv_frametime + 0.1 * elapsed_time / 1000000LL;
	}

	struct bv_params_state *ps = &v->gv_s->gv_view_params;
	if (ps->draw_size) {
	    if (bu_vls_strlen(&vls) > 0)
		bu_vls_printf(&vls, " ");
	    bu_vls_printf(&vls, "size[%s]: %.2f", ustr, v->gv_size * v->gv_base2local);
	}
	if (ps->draw_center) {
	    if (bu_vls_strlen(&vls) > 0)
		bu_vls_printf(&vls, " ");
	    bu_vls_printf(&vls, "center[%s]: (%.2f, %.2f, %.2f)", ustr, V3ARGS(center));
	}
	if (ps->draw_az) {
	    if (bu_vls_strlen(&vls) > 0)
		bu_vls_printf(&vls, " ");
	    bu_vls_printf(&vls, "az:%.2f", v->gv_aet[0]);
	}
	if (ps->draw_el) {
	    if (bu_vls_strlen(&vls) > 0)
		bu_vls_printf(&vls, " ");
	    bu_vls_printf(&vls, "el:%.2f", v->gv_aet[1]);
	}
	if (ps->draw_tw) {
	    if (bu_vls_strlen(&vls) > 0)
		bu_vls_printf(&vls, " ");
	    bu_vls_printf(&vls, "tw:%.2f", v->gv_aet[2]);
	}
	if (ps->draw_fps) {
	    if (bu_vls_strlen(&vls) > 0)
		bu_vls_printf(&vls, " ");
	    bu_vls_printf(&vls, "FPS:%.2f", 1/v->gv_s->gv_frametime);
	}

	// TODO - really should put a rectangle behind this to ensure visibility...

	(void)dm_set_fg(dmp,
			v->gv_s->gv_view_params.color[0],
			v->gv_s->gv_view_params.color[1],
			v->gv_s->gv_view_params.color[2],
			1, 1.0);
	draw_status_text(dmp, bu_vls_cstr(&vls), ps->font_size);
	bu_vls_free(&vls);

    }
}

void
dm_draw_label(struct dm *dmp, struct bv_scene_obj *s)
{
    struct bv_label *l = (struct bv_label *)s->s_i_data;

    /* set color */
    (void)dm_set_fg(dmp, s->s_color[0], s->s_color[1], s->s_color[2], 1, 1.0);

    point_t vpoint;
    MAT4X3PNT(vpoint, s->s_v->gv_model2view, l->p);

    // Check that we can calculate the bbox before drawing text
    vect2d_t bmin = V2INIT_ZERO;
    vect2d_t bmax = V2INIT_ZERO;
    (void)dm_hud_begin(dmp);
    int txt_ok = dm_string_bbox_2d(dmp, &bmin, &bmax, bu_vls_cstr(&l->label), vpoint[X], vpoint[Y], 1, 1);
    (void)dm_hud_end(dmp);

    // Have bbox - go ahead and write the label
    if (txt_ok == BRLCAD_OK) {
	(void)dm_hud_begin(dmp);
	(void)dm_draw_string_2d(dmp, bu_vls_cstr(&l->label), vpoint[X], vpoint[Y], 0, 1);
	(void)dm_hud_end(dmp);
    }

    if (!l->line_flag)
	return;

    point_t l3d = VINIT_ZERO;
    point_t mpt = VINIT_ZERO;

    if (txt_ok == BRLCAD_OK) {
	vect2d_t bmid;
	bmid[0] = (bmax[0] - bmin[0]) * 0.5 + bmin[0];
	bmid[1] = (bmax[1] - bmin[1]) * 0.5 + bmin[1];
	bu_log("bmid: %f,%f\n", bmid[0], bmid[1]);

	vect2d_t anchor = V2INIT_ZERO;
	if (l->anchor == BV_ANCHOR_AUTO) {
	    fastf_t xvals[3];
	    fastf_t yvals[3];
	    xvals[0] = bmin[0];
	    xvals[1] = bmid[0];
	    xvals[2] = bmax[0];
	    yvals[0] = bmin[1];
	    yvals[1] = bmid[1];
	    yvals[2] = bmax[1];
	    fastf_t closest_dist = MAX_FASTF;
	    for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
		    point_t t3d, tpt;
		    if (bv_screen_to_view(s->s_v, &t3d[0], &t3d[1], (int)xvals[i], (int)yvals[j]) < 0) {
			return;
		    }
		    t3d[2] = 0;
		    MAT4X3PNT(tpt, s->s_v->gv_view2model, t3d);
		    double dsq = DIST_PNT_PNT_SQ(tpt, l->target);
		    if (dsq < closest_dist) {
			V2SET(anchor, xvals[i], yvals[j]);
			closest_dist = dsq;
		    }
		}
	    }
	} else {
	    switch (l->anchor) {
		case BV_ANCHOR_BOTTOM_LEFT:
		    V2SET(anchor, bmin[0], bmin[1]);
		    break;
		case BV_ANCHOR_BOTTOM_CENTER:
		    V2SET(anchor, bmid[0], bmin[1]);
		    break;
		case BV_ANCHOR_BOTTOM_RIGHT:
		    V2SET(anchor, bmax[0], bmin[1]);
		    break;
		case BV_ANCHOR_MIDDLE_LEFT:
		    V2SET(anchor, bmin[0], bmid[1]);
		    break;
		case BV_ANCHOR_MIDDLE_CENTER:
		    V2SET(anchor, bmid[0], bmid[1]);
		    break;
		case BV_ANCHOR_MIDDLE_RIGHT:
		    V2SET(anchor, bmax[0], bmid[1]);
		    break;
		case BV_ANCHOR_TOP_LEFT:
		    V2SET(anchor, bmin[0], bmax[1]);
		    break;
		case BV_ANCHOR_TOP_CENTER:
		    V2SET(anchor, bmid[0], bmax[1]);
		    break;
		case BV_ANCHOR_TOP_RIGHT:
		    V2SET(anchor, bmax[0], bmax[1]);
		    break;
		default:
		    bu_log("Unhandled anchor case: %d\n", l->anchor);
		    return;
	    }
	}
	bv_screen_to_view(s->s_v, &l3d[0], &l3d[1], (int)anchor[0], (int)anchor[1]);
	MAT4X3PNT(mpt, s->s_v->gv_view2model, l3d);
    } else {
	VMOVE(mpt, l->p);
    }

    if (l->arrow) {
	dm_draw_arrow(dmp, mpt, l->target, s->s_os->s_arrow_tip_length, s->s_os->s_arrow_tip_width, 1.0);
    } else {
	dm_draw_line_3d(dmp, mpt, l->target);
    }
}

void
dm_draw_labels(struct dm *dmp, struct bv_data_label_state *gdlsp, matp_t m2vmat)
{
    /* set color */
    (void)dm_set_fg(dmp,
		    gdlsp->gdls_color[0],
		    gdlsp->gdls_color[1],
		    gdlsp->gdls_color[2], 1, 1.0);

    for (int i = 0; i < gdlsp->gdls_num_labels; ++i) {
	point_t vpoint;

	MAT4X3PNT(vpoint, m2vmat,
		  gdlsp->gdls_points[i]);
	(void)dm_draw_string_2d(dmp, gdlsp->gdls_labels[i],
				vpoint[X], vpoint[Y], 0, 1);
    }
}

static void
draw_scene_obj(struct dm *dmp, struct bv_scene_obj *s, struct bview *v, int force_draw, struct bv_obj_settings *obj_settings)
{
    if (!s || !v || (s->s_flag == DOWN && !force_draw))
	return;

    int do_force_draw = (force_draw || s->s_force_draw) ? 1 : 0;

    // Draw children. TODO - drawing children first may not
    // always be the desired behavior - might need interior and exterior
    // children tables to provide some control
    for (size_t i = 0; i < BU_PTBL_LEN(&s->children); i++) {
	struct bv_scene_obj *s_c = (struct bv_scene_obj *)BU_PTBL_GET(&s->children, i);
	draw_scene_obj(dmp, s_c, v, do_force_draw, obj_settings);
    }

    // Assign color attributes
    if (obj_settings) {
	dm_set_fg(dmp, obj_settings->color[0], obj_settings->color[1], obj_settings->color[2], 0, obj_settings->transparency);
    } else {
	if (s->s_iflag == UP) {
	    dm_set_fg(dmp, 255, 255, 255, 0, s->s_os->transparency);
	} else {
	    if (s->s_os->color_override) {
		dm_set_fg(dmp, s->s_os->color[0], s->s_os->color[1], s->s_os->color[2], 0, s->s_os->transparency);
	    } else {
		dm_set_fg(dmp, s->s_color[0], s->s_color[1], s->s_color[2], 0, s->s_os->transparency);
	    }
	}
    }
    dm_set_line_attr(dmp, s->s_os->s_line_width, s->s_soldash);

    // Primary object drawing.  See if we have an active view-specific object - if so,
    // use that, otherwise use the original object
    if (s->s_type_flags & BV_DB_OBJS) {
	struct bv_scene_obj *vo = bv_obj_for_view(s, v);
	if (!vo) {
	    vo = s;
	    bv_log(1, "draw_scene_obj - no view obj, drawing %s", bu_vls_cstr(&s->s_name));
	} else {
	    bv_log(1, "draw_scene_obj - drawing view obj %s[%s]", bu_vls_cstr(&vo->s_name), bu_vls_cstr(&v->gv_name));
	}

	// If this is a database object, it may have a view dependent
	// update to do.
	if (vo->s_update_callback)
	    (*vo->s_update_callback)(vo, v, 0);

	dm_draw_obj(dmp, vo);
    } else {
	dm_draw_obj(dmp, s);
    }

    if (!(s->s_type_flags & BV_MESH_LOD)) {
	dm_add_arrows(dmp, s);
    }

    if (s->s_type_flags & BV_AXES) {
	dm_draw_scene_axes(dmp, s);
    }

    if (s->s_type_flags & BV_LABELS) {
	dm_draw_label(dmp, s);
    }
}

void
dm_draw_viewobjs(struct rt_wdb *wdbp, struct bview *v, struct dm_view_data *vd)
{
    bv_log(3, "libdm:dm_draw_viewobjs");
    struct dm *dmp = (struct dm *)v->dmp;
    int width = dm_get_width(dmp);
    fastf_t sf = (fastf_t)(v->gv_size) / (fastf_t)width;

    if (v->gv_tcl.gv_data_arrows.gdas_draw)
	dm_draw_arrows(dmp, &v->gv_tcl.gv_data_arrows, sf);

    if (v->gv_tcl.gv_sdata_arrows.gdas_draw)
	dm_draw_arrows(dmp, &v->gv_tcl.gv_sdata_arrows, sf);

    if (v->gv_tcl.gv_data_axes.draw)
	dm_draw_data_axes(dmp, sf, &v->gv_tcl.gv_data_axes);

    if (v->gv_tcl.gv_sdata_axes.draw)
	dm_draw_data_axes(dmp, sf, &v->gv_tcl.gv_sdata_axes);

    if (v->gv_tcl.gv_data_lines.gdls_draw)
	dm_draw_lines(dmp, &v->gv_tcl.gv_data_lines);

    if (v->gv_tcl.gv_sdata_lines.gdls_draw)
	dm_draw_lines(dmp, &v->gv_tcl.gv_sdata_lines);

    if (v->gv_tcl.gv_data_polygons.gdps_draw)
	dm_draw_polys(dmp, &v->gv_tcl.gv_data_polygons, v->gv_tcl.gv_polygon_mode);

    if (v->gv_tcl.gv_sdata_polygons.gdps_draw)
	dm_draw_polys(dmp, &v->gv_tcl.gv_sdata_polygons, v->gv_tcl.gv_polygon_mode);

#if 0
    // Update selections (if any)
    for (size_t i = 0; i < BU_PTBL_LEN(v->gv_selected); i++) {
	struct bv_scene_obj *s = (struct bv_scene_obj *)BU_PTBL_GET(v->gv_selected, i);
	// TODO - set illum flag or otherwise visually indicate what is selected
    }
#endif

    // Draw geometry view objects
    struct bu_ptbl *db_objs = bv_view_objs(v, BV_DB_OBJS);
    if (db_objs) {
	for (size_t i = 0; i < BU_PTBL_LEN(db_objs); i++) {
	    struct bv_scene_group *g = (struct bv_scene_group *)BU_PTBL_GET(db_objs, i);
	    draw_scene_obj(dmp, g, v, g->s_force_draw, (g->s_inherit_settings) ? g->s_os : NULL);
	}
    }
    struct bu_ptbl *local_db_objs = bv_view_objs(v, BV_DB_OBJS | BV_LOCAL_OBJS);
    if (local_db_objs) {
	for (size_t i = 0; i < BU_PTBL_LEN(local_db_objs); i++) {
	    struct bv_scene_group *g = (struct bv_scene_group *)BU_PTBL_GET(local_db_objs, i);
	    draw_scene_obj(dmp, g, v, g->s_force_draw, (g->s_inherit_settings) ? g->s_os : NULL);
	}
    }

    // Draw view-only objects
    struct bu_ptbl *view_objs = bv_view_objs(v, BV_VIEW_OBJS);
    if (view_objs) {
	for (size_t i = 0; i < BU_PTBL_LEN(view_objs); i++) {
	    struct bv_scene_obj *s = (struct bv_scene_obj *)BU_PTBL_GET(view_objs, i);
	    draw_scene_obj(dmp, s, v, s->s_force_draw, (s->s_inherit_settings) ? s->s_os : NULL);
	}
    }
    struct bu_ptbl *local_view_objs = bv_view_objs(v, BV_VIEW_OBJS | BV_LOCAL_OBJS);
    if (view_objs) {
	for (size_t i = 0; i < BU_PTBL_LEN(local_view_objs); i++) {
	    struct bv_scene_obj *s = (struct bv_scene_obj *)BU_PTBL_GET(local_view_objs, i);
	    draw_scene_obj(dmp, s, v, s->s_force_draw, (s->s_inherit_settings) ? s->s_os : NULL);
	}
    }

    /* Set up matrices for HUD drawing, rather than 3D scene drawing. */
    (void)dm_hud_begin(dmp);

    dm_draw_faceplate(v);

    if (v->gv_tcl.gv_data_labels.gdls_draw)
	dm_draw_labels(dmp, &v->gv_tcl.gv_data_labels, v->gv_model2view);

    if (v->gv_tcl.gv_sdata_labels.gdls_draw)
	dm_draw_labels(dmp, &v->gv_tcl.gv_sdata_labels, v->gv_model2view);

    /* Draw labels */
    if (wdbp && vd && v->gv_tcl.gv_prim_labels.gos_draw) {
	for (int i = 0; i < vd->prim_label_list_size; ++i) {
	    dm_draw_prim_labels(dmp,
			   wdbp,
			   bu_vls_cstr(&vd->prim_label_list[i]),
			   v->gv_model2view,
			   v->gv_tcl.gv_prim_labels.gos_text_color,
			   NULL, NULL);
	}
    }

    /* Restore non-HUD settings. */
    (void)dm_hud_end(dmp);

}

// To allow completely custom modes like the sketch editor to be defined by
// applications in terms of libdm, we allow an optional callback that can be
// passed in to this function.  If non-NULL, that function will be called in
// lieu of the standard logic below.
//
// Current thought is that this will allow the definition of a sketch editor
// (or, for that matter, any custom visual) in libdm terms rather than in Tk or
// even in OpenGL (although the latter may be what the custom function does
// under the hood, if it doesn't want to define itself in libdm terms - libdm
// doesn't guarantee raw OpenGL drawing is supported, but the dmp should
// provide enough information for the calling app to know if that is possible.)
void
dm_draw_objs(struct bview *v, void (*dm_draw_custom)(struct bview *, void *), void *u_data)
{
    bv_log(3, "libdm:dm_draw_objs");
    struct dm *dmp = (struct dm *)v->dmp;
    if (!dmp) {
	bu_log("Warning - dm_draw_objs called when view has no associated display manager\n");
	return;
    }
    dm_set_view_scale(dmp, v->gv_scale);
    if (dm_draw_custom) {
	(*dm_draw_custom)(v, u_data);
	return;
    }

    // This is the start of a draw cycle - start the stopwatch to time the
    // frame.  If the faceplate fps display is enabled, the faceplate draw at
    // the end of the cycle will need this start time.
    dmp->start_time = bu_gettime();

    // If we're drawing the framebuffer, that's the first order of business.
    // The rest of the drawing layers manipulate the OpenGL view and projection
    // matrices, but the framebuffer is always aligned to the view.  We also
    // can't have the zbuffer enabled or the fb image won't draw correctly.
    if (v->gv_s->gv_fb_mode && dm_get_fb(dmp)) {
	int zbuff_restore = dm_get_zbuffer(dmp);
	dm_set_zbuffer(dmp, 0);
	if (dm_get_fb_refresh_rect(dmp)) {
	    dm_refresh_rect(dmp, &v->gv_s->gv_rect);
	} else {
	    fb_refresh(dm_get_fb(dmp), 0, 0, dm_get_pixel_width(dmp), dm_get_pixel_height(dmp));
	}
	if (zbuff_restore)
	    dm_set_zbuffer(dmp, 1);
	if (v->gv_s->gv_fb_mode == 1) {
	    // In overlay mode, it's just the fb - skip all the rest
	    return;
	}
    }

    // On to the scene objects - for drawing those we need the view matrix
    matp_t mat = v->gv_model2view;
    dm_loadmatrix(dmp, mat, 0);


    // Set up to render using current perspective settings
    if (SMALL_FASTF < v->gv_perspective)
	(void)dm_loadpmatrix(dmp, v->gv_pmat);
    else {
	(void)dm_loadpmatrix(dmp, NULL);
    }


    // Draw geometry view objects
    // TODO - draw opaque, then transparent
    struct bu_ptbl *sobjs = bv_view_objs(v, BV_DB_OBJS);
    if (!v->independent && sobjs) {
	for (size_t i = 0; i < BU_PTBL_LEN(sobjs); i++) {
	    struct bv_scene_group *g = (struct bv_scene_group *)BU_PTBL_GET(sobjs, i);
	    //bu_log("dm_draw_objs %s\n", bu_vls_cstr(&g->s_name));
	    draw_scene_obj(dmp, g, v, g->s_force_draw, (g->s_inherit_settings) ? g->s_os : NULL);
	}
    }
    struct bu_ptbl *iobjs = bv_view_objs(v, BV_DB_OBJS | BV_LOCAL_OBJS);
    if (iobjs && (iobjs != sobjs || v->independent)) {
	for (size_t i = 0; i < BU_PTBL_LEN(iobjs); i++) {
	    struct bv_scene_group *g = (struct bv_scene_group *)BU_PTBL_GET(iobjs, i);
	    //bu_log("dm_draw_objs(i) %s\n", bu_vls_cstr(&g->s_name));
	    draw_scene_obj(dmp, g, v, g->s_force_draw, (g->s_inherit_settings) ? g->s_os : NULL);
	}
    }

    // Draw view-only objects
    struct bu_ptbl *view_objs = bv_view_objs(v, BV_VIEW_OBJS);
    if (view_objs && !v->independent) {
	for (size_t i = 0; i < BU_PTBL_LEN(view_objs); i++) {
	    struct bv_scene_obj *s = (struct bv_scene_obj *)BU_PTBL_GET(view_objs, i);
	    draw_scene_obj(dmp, s, v, s->s_force_draw, (s->s_inherit_settings) ? s->s_os : NULL);
	}
    }
    struct bu_ptbl *vo = bv_view_objs(v, BV_VIEW_OBJS | BV_LOCAL_OBJS);
    if (vo && (vo != view_objs || v->independent)) {
	for (size_t i = 0; i < BU_PTBL_LEN(vo); i++) {
	    struct bv_scene_obj *s = (struct bv_scene_obj *)BU_PTBL_GET(vo, i);
	    draw_scene_obj(dmp, s, v, s->s_force_draw, (s->s_inherit_settings) ? s->s_os : NULL);
	}
    }

    // Done with perspective/orthogonal drawing
    dm_pop_pmatrix(dmp);

    /* And finally, faceplate.  Set up matrices for HUD drawing, rather than 3D
     * scene drawing. */
    (void)dm_hud_begin(dmp);

    /* Draw faceplate elements based on their current enable/disable settings */
    dm_draw_faceplate(v);

    /* Restore non-HUD settings. */
    (void)dm_hud_end(dmp);
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
