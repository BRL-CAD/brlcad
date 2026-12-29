/*                     R E P A I R . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
#include "common.h"

#include <stdlib.h>
#include <string.h>

#include "bu/opt.h"
#include "rt/geom.h"
#include "rt/db_internal.h"
#include "wdb.h"

#include "./ged_bot.h"

extern "C" int
_bot_cmd_repair(void *bs, int argc, const char **argv)
{
    if (_bot_cmd_msgs(bs, argc, argv, "bot repair [options] input.bot [input.bot ...]",
		"Repair BoTs to produce manifold solid meshes"))
	return BRLCAD_OK;

    struct _ged_bot_info *gb = (struct _ged_bot_info *)bs;

    return ged_exec_repair(gb->gedp, argc, argv);
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
