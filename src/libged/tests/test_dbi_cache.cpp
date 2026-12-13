/*                 T E S T _ D B I _ C A C H E . C P P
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
/** @file test_dbi_cache.cpp
 *
 * DbiState keeps per-database drawing information in an on-disk
 * cache.  The test points BU_DIR_CACHE at a private directory so it
 * never reads or clears the user's own cache.
 */

#include "common.h"

#include <cstdio>
#include <string>

#include "bu/app.h"
#include "bu/env.h"
#include "bu/file.h"
#include "ged.h"
#include "wdb.h"

#include "../dbi.h"

static int failures = 0;

#define CHECK(_condition, _message) do { \
	if (!(_condition)) { \
	    bu_log("FAIL [%s:%d] %s\n", __FILE__, __LINE__, (_message)); \
	    failures++; \
	} \
    } while (0)

/* Must match DBI_CACHEDIR in dbi_state.cpp. */
static const char *DBI_CACHE_SUBDIR = ".Dbi";

/* No cache format version is ever 0. */
static const char *STALE_FORMAT = "0\n";

static const char *SPHERE_OBJ = "sphere.s";

static bool
make_dir(const std::string &path)
{
    bu_mkdir(path.c_str());
    return bu_file_directory(path.c_str()) != 0;
}

static bool
write_file(const std::string &path, const char *contents)
{
    FILE *fp = fopen(path.c_str(), "w");
    if (!fp)
	return false;
    const bool written = fputs(contents, fp) >= 0;
    return fclose(fp) == 0 && written;
}

static bool
create_fixture(const char *path)
{
    struct rt_wdb *wdbp = wdb_fopen(path);
    if (!wdbp)
	return false;
    point_t center = VINIT_ZERO;
    const bool created = mk_sph(wdbp, SPHERE_OBJ, center, 1.0) == 0;
    db_close(wdbp->dbip);
    return created;
}

/* Run DbiState over the database once, as an editor opening it would. */
static bool
open_dbi_state(const char *db_path)
{
    struct ged *gedp = ged_open("db", db_path, 1);
    if (!gedp)
	return false;
    delete new DbiState(gedp);
    ged_close(gedp);
    return true;
}

/* A cache written in another format must be discarded for every
 * database, not only for the first one opened after the change. */
static void
test_format_change_clears_all(const std::string &cache_dir, const char *db_path)
{
    const std::string dbi_dir = cache_dir + "/" + DBI_CACHE_SUBDIR;
    const std::string other_db_cache = dbi_dir + "/other_database_0";
    CHECK(make_dir(other_db_cache) &&
	write_file(other_db_cache + "/data.mdb", "stale") &&
	write_file(dbi_dir + "/format", STALE_FORMAT),
	"stale cache fixture is written");

    CHECK(open_dbi_state(db_path), "database opens with a stale cache");
    CHECK(!bu_file_exists(other_db_cache.c_str(), NULL),
	"a format change clears other databases' caches");
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    char db_path[MAXPATHLEN] = {0};
    FILE *temp = bu_temp_file(db_path, MAXPATHLEN);
    if (!temp)
	return 1;
    std::fclose(temp);
    const std::string cache_dir = std::string(db_path) + ".cache";
    if (!create_fixture(db_path) || !make_dir(cache_dir) ||
	bu_setenv("BU_DIR_CACHE", cache_dir.c_str(), 1) != 0) {
	bu_log("FAIL: cannot create fixture database and cache\n");
	bu_dirclear(cache_dir.c_str());
	bu_file_delete(db_path);
	return 1;
    }

    test_format_change_clears_all(cache_dir, db_path);

    bu_dirclear(cache_dir.c_str());
    bu_file_delete(db_path);
    if (failures)
	bu_log("%d DbiState cache test failure(s)\n", failures);
    return failures ? 1 : 0;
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
