/*                        B R E P . H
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
/** @addtogroup rt_brep */
/** @{ */
/** @file rt/primitives/brep.h */

#ifndef RT_PRIMITIVES_BREP_H
#define RT_PRIMITIVES_BREP_H

#include <stddef.h>

#include "common.h"
#include "vmath.h"
#include "bu/list.h"
#include "bu/vls.h"
#include "bn/tol.h"
#include "rt/defines.h"

__BEGIN_DECLS

struct soltab;
struct hit;
struct rt_bot_internal;

/** Tessellate a closed B-Rep directly to a certified solid BoT.
 * Returns zero and transfers ownership of the BoT on success.
 * The optional log receives a diagnostic on failure. */
RT_EXPORT extern int
rt_brep_tessellate_bot(struct rt_bot_internal **bot,
	const struct rt_db_internal *ip, const struct bg_tess_tol *ttol,
	const char *name, int with_normals, struct bu_vls *log);

/** Get a prepared BRep face's explicit RGB and transparency (0 opaque, 255 clear).
 * Returns one if the face has an appearance override, zero otherwise. */
RT_EXPORT extern int rt_brep_face_color(const struct soltab *stp, int face, unsigned char rgba[4]);

/** Evaluate a lighting normal for a prepared B-Rep hit.  Supply the
 * oriented hit normal, a positive model-space radius (mm), and a crease
 * angle in degrees (0 < angle <= 90).  Returns one on adjustment, zero
 * with output unchanged otherwise.  Never use this for ray geometry. */
RT_EXPORT extern int
rt_brep_shading_normal(vect_t normal, const struct soltab *stp,
	const struct hit *hitp, fastf_t radius, fastf_t angle);

/* BREP drawing routines */
RT_EXPORT extern int rt_brep_plot(struct bu_list                *vhead,
				  struct rt_db_internal          *ip,
				  const struct bg_tess_tol       *ttol,
				  const struct bn_tol            *tol,
				  const struct bview *info);

/** Options for bounded B-Rep wireframe and surface-cue drawing. */
struct rt_brep_draw_options {
    size_t max_workers;
    /** Retained output memory; zero selects the library default. */
    size_t max_result_bytes;
    /** Temporary edge and curve-tree working memory; zero selects default. */
    size_t max_working_bytes;
    size_t max_points;
    long max_time_ms;
    int include_surface_cues;
    void (*item_status)(int item_type, int item_index, int status,
	void *data);
    void *item_status_data;
};

#define RT_BREP_DRAW_EDGE 0
#define RT_BREP_DRAW_SURFACE_CUE 1
#define RT_BREP_DRAW_ITEM_COMPLETED 0
#define RT_BREP_DRAW_ITEM_FAILED 1
#define RT_BREP_DRAW_ITEM_NOT_PROCESSED 2
#define RT_BREP_DRAW_ITEM_APPROXIMATED 3

struct rt_brep_draw_report {
    int requested_edges;
    int completed_edges;
    int failed_edges;
    int requested_surface_cues;
    int completed_surface_cues;
    /** Cues drawn from the bounded untrimmed surface envelope. */
    int approximated_surface_cues;
    int memory_approximated_surface_cues;
    int time_approximated_surface_cues;
    size_t output_points;
    size_t result_bytes;
    int hit_time_limit;
    int hit_memory_limit;
    int hit_point_limit;
};

#define RT_BREP_DRAW_OK 0
#define RT_BREP_DRAW_PARTIAL 1
#define RT_BREP_DRAW_ERROR -1
#define RT_BREP_DRAW_LIMIT -2

/** Initialize drawing options with safe bounded defaults. */
RT_EXPORT extern void
rt_brep_draw_options_default(struct rt_brep_draw_options *options);

/** Draw bounded B-Rep wireframe edges and optional surface cues. */
RT_EXPORT extern int
rt_brep_plot_ex(struct bu_list *vhead, struct rt_db_internal *ip,
	const struct bg_tess_tol *ttol, const struct bn_tol *tol,
	const struct bview *info, const struct rt_brep_draw_options *options,
	struct rt_brep_draw_report *report);
RT_EXPORT extern int rt_brep_plot_poly(struct bu_list           *vhead,
				       const struct directory   *dp,
				       struct rt_db_internal     *ip,
				       const struct bg_tess_tol  *ttol,
				       const struct bn_tol       *tol,
				       const struct bview *info);
/* BREP validity test */
/* Preserved intended solid whose reconstruction is incomplete.  Clear
 * this marker only after repairing and validating its solid semantics. */
#define RT_BREP_INVALID_SOLID_ATTRIBUTE "_brep_invalid_solid"
#define RT_BREP_OPENNURBS    0x1    /**< @brief OpenNURBS tests (default)*/
#define RT_BREP_UV_PARAM     0x2    /**< @brief sanity checks for UV parameterization bounds */
#define RT_BREP_EDGE_CRACK   0x4    /**< @brief check for trim geometry at edges that isn't closely aligned */
RT_EXPORT extern int rt_brep_valid(struct bu_vls *log, struct rt_db_internal *ip, int flags);

/* BREP function to make sure all curve and surface parameterizations range
 * from either 0 to their 3D length or from 0 to pmax (if pmax is nonzero.)
 */
RT_EXPORT extern int rt_brep_normalize(struct rt_db_internal *ip, double pmax);


/* Report if the brep is a plate mode object: returns 1 if plate mode, otherwise 0.
 * Explicit _plate_mode_placement (center or append) also selects plate mode
 * for closed reference sheets. Explicit _brep_surface_mode=1 selects
 * zero-length surface hits instead. Invalid B-Reps are never plate mode. */
RT_EXPORT extern int rt_brep_plate_mode(const struct rt_db_internal *ip);

/* Get plate mode settings if  brep is a plate mode object. Note: default
 * returns are 0 regardless of the object type - use rt_brep_plate_mode to test
 * if an object is or isn't plate mode*/
RT_EXPORT extern void rt_brep_plate_mode_getvals(double *pthickness, int *nocos, const struct rt_db_internal *ip);

/** @} */

__END_DECLS

#endif /* RT_PRIMITIVES_BREP_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
