/*                 D M _ P L U G I N . C P P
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
#include "common.h"

#include <cstring>

#include "bu/app.h"
#include "bu/log.h"
#include "bu/str.h"
#include "bv.h"
#include "dm.h"
#include "ged.h"


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 2 || (!BU_STR_EQUAL(argv[1], "automatic") &&
	!BU_STR_EQUAL(argv[1], "blocked") && !BU_STR_EQUAL(argv[1], "manual")))
	return 1;
    const bool manual = BU_STR_EQUAL(argv[1], "manual");
    bool scan_enabled = BU_STR_EQUAL(argv[1], "automatic");
    const char *commands[] = {
	"dm", "ert", "rtwizard", "screen_grab", "screengrab",
	"fb2pix", "fbclear", "overlay", "pix2fb", "png2fb"
    };

    struct ged session;
    ged_init(&session);
    int result = 0;
    for (const char *command : commands) {
	const bool exists = ged_cmd_exists(command) != 0;
	if (exists != scan_enabled) {
	    bu_log("%s is unexpectedly %s with plugin discovery %s: %s\n",
		command, exists ? "present" : "absent",
		scan_enabled ? "enabled" : "disabled", ged_init_msgs());
	    result = 1;
	}
    }
    if (manual) {
	if (ged_load_plugins() != BRLCAD_OK) {
	    bu_log("Explicit plugin loading failed: %s\n", ged_init_msgs());
	    ged_free(&session);
	    return 1;
	}
	for (const char *command : commands) {
	    if (!ged_cmd_exists(command)) {
		bu_log("%s is absent after explicit loading\n", command);
		result = 1;
	    }
	}
	scan_enabled = true;
    }
    if (scan_enabled) {
	if (ged_load_plugins() != BRLCAD_OK)
	    result = 1;
	if (!ged_cmd_same("screen_grab", "screengrab"))
	    result = 1;
	const char *types[] = { "dm", "types" };
	if (ged_exec(&session, 2, types) != BRLCAD_OK ||
	    !std::strstr(bu_vls_cstr(session.ged_result_str), "nu\n")) {
	    bu_log("Plugin command execution failed: %s\n", bu_vls_cstr(session.ged_result_str));
	    result = 1;
	}
	struct bview view = {};
	struct bview_settings settings = {};
	struct dm *dmp = dm_open(NULL, NULL, "nu", 0, NULL);
	view.gv_s = &settings;
	view.dmp = dmp;
	session.ged_gvp = &view;
	const char *set_area[] = {"dm", "fb", "area", "rect"};
	const char *get_area[] = {"dm", "fb", "area"};
	if (!dmp || ged_exec(&session, 4, set_area) != BRLCAD_OK || !dm_get_fb_refresh_rect(dmp) ||
	    ged_exec(&session, 3, get_area) != BRLCAD_OK ||
	    !BU_STR_EQUAL(bu_vls_cstr(session.ged_result_str), "rect")) {
	    bu_log("DM framebuffer area test failed: %s\n", bu_vls_cstr(session.ged_result_str));
	    result = 1;
	}
	session.ged_gvp = NULL;
	(void)dm_close(dmp);
    }
    ged_free(&session);
    return result;
}


/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
