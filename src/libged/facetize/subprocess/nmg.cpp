/*                        N M G . C P P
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
/** @file libged/facetize/tessellate/nmg.cpp
 *
 * Invoke the standard librt/libnmg routines to generate a mesh from
 * an implicit solid.
 */

#include "common.h"

#include <sstream>
#include <string>
#include <vector>

#include "bu/app.h"
#include "bu/opt.h"
#include "rt/primitives/bot.h"
#include "ged.h"
#include "./tessellate.h"

int
_nmg_tessellate_raw(struct rt_bot_internal **nbot, struct rt_db_internal *intern, tess_opts *s)
{
    int status = -1;
    volatile int ret = BRLCAD_ERROR;
    struct bu_list *vlfree = &rt_vlfree;

    if (!nbot || !intern || !intern->idb_meth || !s ||
	    !intern->idb_meth->ft_tessellate)
	return BRLCAD_ERROR;

    (*nbot) = NULL;

    struct model *m = nmg_mm();
    struct nmgregion *r1 = (struct nmgregion *)NULL;
    // Try the NMG routines (primary means of CSG implicit -> explicit mesh conversion)
    if (!BU_SETJUMP) {
	status = intern->idb_meth->ft_tessellate(&r1, m, intern, &s->nmg_options.ttol, &s->nmg_options.tol);
    } else {
	BU_UNSETJUMP;
	status = -1;
    } BU_UNSETJUMP;

    if (status <= -1)
	goto nmg_tessellate_cleanup;

    // NMG reports success, now get a BoT
    if (!BU_SETJUMP) {
	(*nbot) = (struct rt_bot_internal *)nmg_mdl_to_bot(m, vlfree, &s->nmg_options.tol);
    } else {
	BU_UNSETJUMP;
	(*nbot) = NULL;
    } BU_UNSETJUMP;

    if (!(*nbot))
	goto nmg_tessellate_cleanup;

    // An empty BoT (zero faces) means the primitive is a zero-volume degenerate
    // (e.g. a torus whose tube radius is below calculational tolerance).  Return
    // success with a NULL BoT so the caller treats this as a no-op.
    if ((*nbot)->num_faces == 0) {
	bu_log("rt tessellation produced an empty mesh (zero-volume primitive); treating as no-op\n");
	_tess_facetize_free_bot(*nbot);
	(*nbot) = NULL;
	ret = BRLCAD_OK;
	goto nmg_tessellate_cleanup;
    }

    ret = BRLCAD_OK;

nmg_tessellate_cleanup:
    if (m && m->magic == NMG_MODEL_MAGIC)
	nmg_km(m);
    return ret;
}

int
_nmg_tessellate(struct rt_bot_internal **nbot, struct rt_bot_internal **raw_soup,
	struct rt_db_internal *intern, tess_opts *s)
{
    if (raw_soup)
	*raw_soup = NULL;

    int ret = _nmg_tessellate_raw(nbot, intern, s);
    if (ret != BRLCAD_OK || !(*nbot))
	return ret;

    if (!bot_is_manifold(*nbot)) {
	bu_log("We got an NMG mesh, but it's no good for a Manifold(!?)\n");
	if (raw_soup) {
	    *raw_soup = *nbot;
	} else {
	    _tess_facetize_free_bot(*nbot);
	}
	*nbot = NULL;
	return BRLCAD_ERROR;
    }

    return BRLCAD_OK;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
