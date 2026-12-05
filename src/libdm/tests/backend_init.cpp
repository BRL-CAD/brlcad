/*                 B A C K E N D _ I N I T . C P P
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

#include <atomic>
#include <cstdlib>
#include <thread>
#include <vector>

#include "bu/app.h"
#include "bu/env.h"
#include "bu/log.h"
#include "bu/str.h"
#include "dm.h"


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 2)
	return 1;

    const bool manual = BU_STR_EQUAL(argv[1], "manual");
    const bool blocked = manual || BU_STR_EQUAL(argv[1], "blocked");
    if (!BU_STR_EQUAL(getenv("DM_TEST_PLUGIN_STATE"), "unloaded")) {
	bu_log("Backend plugin loaded before main\n");
	return 1;
    }

    struct dm *dmp = dm_open(NULL, NULL, "nu", 0, NULL);
    if (!dmp)
	return 1;
    dm_close(dmp);
    if (!BU_STR_EQUAL(getenv("DM_TEST_PLUGIN_STATE"), "unloaded")) {
	bu_log("Opening the null display triggered discovery\n");
	return 1;
    }

    const char *expected_types = blocked ? DM_TEST_BUILTIN_TYPES : DM_TEST_LOADED_TYPES;
    const char *expected_state = blocked ? "unloaded" : "loaded";
    std::atomic<bool> failed(false);
    const size_t query_threads = 8;
    std::vector<std::thread> queries;
    for (size_t i = 0; i < query_threads; ++i) {
	queries.emplace_back([&]() {
	    struct bu_vls types = BU_VLS_INIT_ZERO;
	    dm_list_types(&types, " ");
	    if (!BU_STR_EQUAL(bu_vls_cstr(&types), expected_types))
		failed = true;
	    bu_vls_free(&types);
	});
    }
    for (auto &query : queries)
	query.join();

    if (failed || !BU_STR_EQUAL(getenv("DM_TEST_PLUGIN_STATE"), expected_state) ||
	!BU_STR_EQUAL(dm_init_msgs(), "")) {
	bu_log("Backend discovery or constructor callback failed: %s\n", dm_init_msgs());
	return 1;
    }

    /* The policy is sampled once, including when discovery is disabled. */
    bu_setenv("DM_NO_PLUGIN_SCAN", blocked ? "0" : "1", 1);
    bu_setenv("BRLCAD_NO_PLUGIN_SCAN", blocked ? "0" : "1", 1);
    struct bu_vls types = BU_VLS_INIT_ZERO;
    dm_list_types(&types, " ");
    const bool unchanged = BU_STR_EQUAL(bu_vls_cstr(&types), expected_types);
    bu_vls_free(&types);
    if (!unchanged || !BU_STR_EQUAL(getenv("DM_TEST_PLUGIN_STATE"), expected_state))
	return 1;

    if (manual) {
	bu_setenv("DM_NO_PLUGIN_SCAN", "1", 1);
	bu_setenv("BRLCAD_NO_PLUGIN_SCAN", "1", 1);
	if (dm_load_plugins() != BRLCAD_OK || dm_load_plugins() != BRLCAD_OK)
	    return 1;
	dm_list_types(&types, " ");
	const bool loaded = BU_STR_EQUAL(bu_vls_cstr(&types), DM_TEST_LOADED_TYPES) &&
	    BU_STR_EQUAL(getenv("DM_TEST_PLUGIN_STATE"), "loaded") &&
	    BU_STR_EQUAL(dm_init_msgs(), "");
	bu_vls_free(&types);
	if (!loaded)
	    return 1;
    }

#ifdef DM_TEST_BUILTIN_TXT
    const char *attach = "attach";
    dmp = dm_open(NULL, NULL, "TXT", 1, &attach);
    if (!dmp || !BU_STR_EQUAL(dm_get_name(dmp), "txt")) {
	bu_log("Built-in text display is unavailable\n");
	return 1;
    }
    dm_close(dmp);
#endif

#ifdef DM_TEST_BUILTIN_X
    struct fb *xfbp = fb_raw("X");
    if (!xfbp || !BU_STR_EQUAL(fb_get_name(xfbp), "/dev/X")) {
	bu_log("Built-in X framebuffer is unavailable\n");
	return 1;
    }
    fb_put(xfbp);
#endif

    struct fb *fbp = fb_open("/dev/mem", 1, 1);
    if (!fbp)
	return 1;
    return fb_close(fbp);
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
