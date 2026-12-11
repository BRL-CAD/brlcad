/*              I N T E R A C T I V E _ R E C T . C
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
/** @file libged/view/faceplate/interactive_rect.c
 *
 * Compatibility adapter for the former faceplate rectangle API.
 */

#include "common.h"

#include "bu/log.h"

#include "../../ged_private.h"
#include "../ged_view.h"
#include "faceplate.h"


int
_fp_cmd_irect(void *bs, int argc, const char **argv)
{
    struct _ged_fp_info *faceplate_info = (struct _ged_fp_info *)bs;
    bu_log("WARNING: 'view faceplate irect' is deprecated and will be removed in a future release - use 'view rect' instead.\n");

    if (argc == 3 && (BU_STR_EQUAL(argv[1], "-h") || BU_STR_EQUAL(argv[1], "--help"))) {
	bu_vls_trunc(faceplate_info->gedp->ged_result_str, 0);
	bu_vls_printf(faceplate_info->gedp->ged_result_str,
	    "Usage: view faceplate irect %s [args]\n", argv[2]);
	return BRLCAD_OK;
    }

    if (argc == 2 && (BU_STR_EQUAL(argv[1], "0") || BU_STR_EQUAL(argv[1], "1"))) {
	const char *draw_argv[] = {argv[0], "draw", argv[1]};
	return _ged_rect_core(faceplate_info->gedp, 3, draw_argv);
    }

    return _ged_rect_core(faceplate_info->gedp, argc, argv);
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
