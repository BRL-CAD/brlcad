/*                  T E S S E L L A T E . H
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
/** @file tessellate.h
 *
 * Private header for facetize subprocess ged_exec module.
 *
 */

#ifndef TESSELLATE_EXEC_H
#define TESSELLATE_EXEC_H

#include "common.h"

#include <array>

#include "vmath.h"
#include "bu/vls.h"
#include "bn/tol.h"
#include "bg/spsr.h"
#include "raytrace.h"
#include "../tess_opts.h"

__BEGIN_DECLS

class tess_opts {
    public:
	method_options_t method_opts;
	nmg_opts nmg_options;
	mdc_opts mdc_mesh_options;
	vdb_opts vdb_options;
	mdc_opts mdc_options;
	spsr_opts spsr_options;

	int overwrite_obj = 0;
};

extern struct rt_bot_internal *
_tess_facetize_decimate(struct rt_bot_internal *bot, fastf_t feature_size);

extern int
_tess_facetize_write_bot(struct db_i *dbip, struct rt_bot_internal *bot, const char *name, const char *method);

extern void
_tess_facetize_free_bot(struct rt_bot_internal *bot);

extern int
_brep_csg_tessellate(struct rt_bot_internal **obot, struct ged *gedp,
	struct directory *dp, tess_opts *s);

extern int
_nmg_tessellate_raw(struct rt_bot_internal **nbot, struct rt_db_internal *intern, tess_opts *s);

extern int
_nmg_tessellate(struct rt_bot_internal **nbot, struct rt_bot_internal **raw_soup,
	struct rt_db_internal *intern, tess_opts *s);

extern int
mdc_soup_mesh(struct rt_bot_internal **output, struct db_i *dbip,
	const char *object, tess_opts *settings,
	const struct rt_bot_internal *fallback_soup);

extern int
mdc_mesh(struct rt_bot_internal **output, struct db_i *dbip,
	const char *object, tess_opts *settings);

extern int
spsr_mesh(struct rt_bot_internal **obot, struct db_i *dbip,
	const char *object, struct rt_pnts_internal *pnts,
	bool best_effort_source, tess_opts *s);

extern bool
bot_is_manifold(struct rt_bot_internal *bot);

__END_DECLS

using FacetizeBotParts = std::array<struct rt_bot_internal *, 2>;

/* On success, the caller owns both closed half-space meshes. */
bool
brep_contact_partition(FacetizeBotParts &parts, const struct rt_db_internal *intern,
	const char *name, const struct bg_tess_tol *ttol);

#endif // TESSELLATE_EXEC_H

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
