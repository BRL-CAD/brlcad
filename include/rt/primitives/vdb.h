/*                          V D B . H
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
/** @addtogroup rt_vdb */
/** @{ */
/** @file rt/primitives/vdb.h */

#ifndef RT_PRIMITIVES_VDB_H
#define RT_PRIMITIVES_VDB_H

#include "common.h"

#include <stdint.h>

#include "bu/magic.h"
#include "bu/vls.h"
#include "vmath.h"
#include "rt/defines.h"
#include "rt/field.h"

__BEGIN_DECLS

#define RT_VDB_SCHEMA_VERSION 1u
#define RT_VDB_SHA256_LEN 32u

/**
 * Persistent, implementation-language-neutral VDB primitive state.
 *
 * grid2model maps coordinates in the VDB file's world space into BRL-CAD
 * model space.  An empty source is an unresolved, editable manifest.  An
 * empty grid name requests the file's unambiguous default grid; backends must
 * reject an empty name when the file has multiple grids.
 *
 * The object occupies the part of the grid whose linearly interpolated values
 * lie from lo through hi.  Space that the grid does not store is empty no
 * matter what the limits are, so every object is finite.  Without limits the
 * object occupies everything stored.
 */
struct rt_vdb_internal {
    uint32_t magic;
    uint32_t schema_version;
    struct bu_vls source;
    struct bu_vls source_dir;	/**< @brief folder of a relative source, set by import and not stored */
    struct bu_vls grid;
    fastf_t lo;			/**< @brief lowest value inside, -INFINITY for no limit */
    fastf_t hi;			/**< @brief highest value inside, INFINITY for no limit */
    mat_t grid2model;
    int digest_present;
    unsigned char digest[RT_VDB_SHA256_LEN];
};
#define RT_VDB_CK_MAGIC(_p) BU_CKMAG(_p, RT_VDB_INTERNAL_MAGIC, "rt_vdb_internal")

struct application;
struct bg_tess_tol;
struct bn_tol;
struct bu_external;
struct bu_list;
struct bview;
struct db_i;
struct hit;
struct rt_db_internal;
struct rt_field;
struct rt_functab;
struct rt_i;
struct seg;
struct soltab;
struct xray;

/**
 * Open this manifest through the renderer-neutral field interface.
 *
 * Channel 0 is the object's own grid.  The other scalar grids of the file
 * follow it, so that a renderer can combine them, such as density with
 * temperature.  They are read when first used.
 *
 * Relative source paths are resolved beside dbip's database file, or in
 * source_dir when dbip is NULL.  Builds without an OpenVDB backend return
 * RT_FIELD_STATUS_UNSUPPORTED and append an explanatory diagnostic when
 * messages is non-NULL.
 */
RT_EXPORT extern enum rt_field_status rt_vdb_field_open(struct rt_field **field,
	const struct rt_vdb_internal *vdb, const struct db_i *dbip,
	struct bu_vls *messages);

/** Validate manifest state without opening the referenced VDB file. */
RT_EXPORT extern int rt_vdb_validate(const struct rt_vdb_internal *vdb,
	struct bu_vls *messages);

/** Primitive-table validation adapter. */
RT_EXPORT extern int rt_vdb_functab_validate(struct bu_vls *messages,
	const struct rt_db_internal *ip, const struct bn_tol *tol);

/**
 * Geometry callbacks treat the object as a solid.  Builds without an OpenVDB
 * backend cannot read grids, so prep, bbox and plot fail there with a message.
 */
RT_EXPORT extern int rt_vdb_prep(struct soltab *stp,
	struct rt_db_internal *ip, struct rt_i *rtip);
RT_EXPORT extern int rt_vdb_shot(struct soltab *stp, struct xray *ray,
	struct application *ap, struct seg *seghead);
RT_EXPORT extern void rt_vdb_norm(struct hit *hitp, struct soltab *stp,
	struct xray *ray);
RT_EXPORT extern int rt_vdb_bbox(struct rt_db_internal *ip, point_t *min,
	point_t *max, const struct bn_tol *tol);
RT_EXPORT extern int rt_vdb_plot(struct bu_list *vhead,
	struct rt_db_internal *ip, const struct bg_tess_tol *ttol,
	const struct bn_tol *tol, const struct bview *info);
RT_EXPORT extern void rt_vdb_free(struct soltab *stp);

RT_EXPORT extern int rt_vdb_import5(struct rt_db_internal *ip,
	const struct bu_external *ep, const mat_t mat, const struct db_i *dbip);
RT_EXPORT extern int rt_vdb_export5(struct bu_external *ep,
	const struct rt_db_internal *ip, double local2mm,
	const struct db_i *dbip);
RT_EXPORT extern void rt_vdb_ifree(struct rt_db_internal *ip);
RT_EXPORT extern int rt_vdb_describe(struct bu_vls *str,
	const struct rt_db_internal *ip, int verbose, double mm2local);
RT_EXPORT extern int rt_vdb_get(struct bu_vls *logstr,
	const struct rt_db_internal *intern, const char *attr);
RT_EXPORT extern int rt_vdb_adjust(struct bu_vls *logstr,
	struct rt_db_internal *intern, int argc, const char **argv);
RT_EXPORT extern int rt_vdb_form(struct bu_vls *logstr,
	const struct rt_functab *ftp);
RT_EXPORT extern int rt_vdb_make(const struct rt_functab *ftp,
	struct rt_db_internal *intern, const char *variant,
	const point_t origin, double scale);
RT_EXPORT extern int rt_vdb_mat(struct rt_db_internal *op, const mat_t mat,
	const struct rt_db_internal *ip);

__END_DECLS

/** @} */

#endif /* RT_PRIMITIVES_VDB_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
