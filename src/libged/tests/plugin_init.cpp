/*                 P L U G I N _ I N I T . C P P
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
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "bu/app.h"
#include "bu/env.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/str.h"
#include "ged.h"


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 2 || (!BU_STR_EQUAL(argv[1], "automatic") &&
	!BU_STR_EQUAL(argv[1], "blocked") && !BU_STR_EQUAL(argv[1], "manual") &&
	!BU_STR_EQUAL(argv[1], "invalid")))
	return 1;
    const bool automatic = BU_STR_EQUAL(argv[1], "automatic");
    const bool invalid = BU_STR_EQUAL(argv[1], "invalid");
    const bool manual = invalid || BU_STR_EQUAL(argv[1], "manual");
    bu_setenv("GED_TEST_INVALID_PLUGIN", invalid ? "1" : "0", 1);
    if (!BU_STR_EQUAL(getenv("GED_TEST_PLUGIN_STATE"), "unloaded")) {
	bu_log("GED plugin loaded before main\n");
	return 1;
    }

    struct ged session;
    ged_init(&session);
    ged_free(&session);
    char database_path[MAXPATHLEN] = {0};
    FILE *file = bu_temp_file(database_path, sizeof(database_path));
    if (!file)
	return 1;
    std::fclose(file);
    bu_file_delete(database_path);
    struct ged *database = ged_open("db", database_path, 0);
    if (!database) {
	bu_file_delete(database_path);
	return 1;
    }
    ged_close(database);
    bu_file_delete(database_path);
    if (!BU_STR_EQUAL(getenv("GED_TEST_PLUGIN_STATE"), "unloaded")) {
	bu_log("ged_init or ged_open triggered discovery\n");
	return 1;
    }

    const size_t query_threads = 8;
    std::atomic<bool> failed(false);
    std::vector<std::thread> queries;
    for (size_t i = 0; i < query_threads; ++i) {
	queries.emplace_back([&]() {
	    if ((ged_cmd_exists("loader-test") != 0) != automatic)
		failed = true;
	});
    }
    for (auto &query : queries)
	query.join();
    const char *expected_state = automatic ? "loaded" : "unloaded";
    if (failed || !BU_STR_EQUAL(getenv("GED_TEST_PLUGIN_STATE"), expected_state)) {
	bu_log("GED discovery or constructor callback failed: %s\n", ged_init_msgs());
	return 1;
    }

    bu_setenv("GED_NO_PLUGIN_SCAN", automatic ? "1" : "0", 1);
    bu_setenv("BRLCAD_NO_PLUGIN_SCAN", automatic ? "1" : "0", 1);
    if ((ged_cmd_exists("loader-test") != 0) != automatic ||
	!BU_STR_EQUAL(getenv("GED_TEST_PLUGIN_STATE"), expected_state)) {
	bu_log("Changing the environment restarted GED discovery\n");
	return 1;
    }

    if (manual) {
	bu_setenv("GED_NO_PLUGIN_SCAN", "1", 1);
	bu_setenv("BRLCAD_NO_PLUGIN_SCAN", "1", 1);
	const int expected_status = invalid ? BRLCAD_ERROR : BRLCAD_OK;
	if (ged_load_plugins() != expected_status ||
	    ged_load_plugins() != expected_status ||
	    !BU_STR_EQUAL(getenv("GED_TEST_PLUGIN_STATE"), "loaded") ||
	    ((ged_cmd_exists("loader-test") != 0) == invalid)) {
	    bu_log("Explicit GED discovery failed: %s\n", ged_init_msgs());
	    return 1;
	}
    }

    const bool has_messages = ged_init_msgs()[0] != '\0';
    if (has_messages != invalid) {
	bu_log("Unexpected GED discovery diagnostics: %s\n", ged_init_msgs());
	return 1;
    }
    if (automatic || (manual && !invalid)) {
	ged_init(&session);
	const char *command[] = { "loader-test" };
	const int status = ged_exec(&session, 1, command);
	ged_free(&session);
	if (status != BRLCAD_OK)
	    return 1;
    }
    return 0;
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
