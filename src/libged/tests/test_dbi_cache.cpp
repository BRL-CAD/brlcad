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
 * DbiState keeps per-database drawing information, such as each
 * object's color, in an on-disk cache.  Results must be the same
 * whether they come from the attributes or from the cache.  The test
 * points BU_DIR_CACHE at a private directory so it never reads or
 * clears the user's own cache.
 */

#include "common.h"

#include <cstdio>
#include <string>
#include <vector>

#include "bu/app.h"
#include "bu/color.h"
#include "bu/env.h"
#include "bu/file.h"
#include "ged.h"
#include "ged/scene.h"
#include "wdb.h"

#include "../ged_private.h"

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

static const char *GOOD_COLOR_OBJ = "good_color.s";
static const char *BAD_COLOR_OBJ = "bad_color.s";
static const char *RGB_ONLY_OBJ = "rgb_only.s";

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
add_sphere(struct rt_wdb *wdbp, const char *name, const char *attribute,
	const char *value)
{
    point_t center = VINIT_ZERO;
    return mk_sph(wdbp, name, center, 1.0) == 0 &&
	db5_update_attribute(name, attribute, value, wdbp->dbip) == 0;
}

static bool
create_fixture(const char *path)
{
    struct rt_wdb *wdbp = wdb_fopen(path);
    if (!wdbp)
	return false;
    const bool created =
	add_sphere(wdbp, GOOD_COLOR_OBJ, "color", "0/255/0") &&
	add_sphere(wdbp, BAD_COLOR_OBJ, "color", "not-a-color") &&
	add_sphere(wdbp, RGB_ONLY_OBJ, "rgb", "0/0/255");
    db_close(wdbp->dbip);
    return created;
}

static bool
color_is(const struct bu_color *c, int r, int g, int b)
{
    int cr, cg, cb;
    return bu_color_to_rgb_ints(c, &cr, &cg, &cb) &&
	cr == r && cg == g && cb == b;
}

/* ged_scene_path_color_private() reports whether a color was set; without one it
 * supplies the default, red. */
static void
check_color(struct ged *gedp, const char *obj, bool set, int r, int g, int b,
	const char *pass, const char *message)
{
    struct bu_color c = BU_COLOR_INIT_ZERO;
    if ((ged_scene_path_color_private(gedp, obj, &c) != 0) != set ||
	!color_is(&c, r, g, b)) {
	bu_log("FAIL (%s): %s\n", pass, message);
	failures++;
    }
}

/* Initialize semantic scene state, as an editor opening it would, and
 * check the drawing color it resolves for each fixture object. */
static bool
open_and_check_colors(const char *db_path, const char *pass)
{
    struct ged *gedp = ged_open("db", db_path, 1);
    if (!gedp)
	return false;
    if (!ged_scene_initialize(gedp)) {
	ged_close(gedp);
	return false;
    }
    check_color(gedp, GOOD_COLOR_OBJ, true, 0, 255, 0, pass,
	"a valid color attribute is not used");
    check_color(gedp, RGB_ONLY_OBJ, true, 0, 0, 255, pass,
	"an rgb attribute is not used without a color attribute");
    check_color(gedp, BAD_COLOR_OBJ, false, 255, 0, 0, pass,
	"an unparseable color attribute does not leave the default");
    ged_close(gedp);
    return true;
}

static void
test_legacy_cache_is_ignored(const std::string &cache_dir, const char *db_path)
{
    const std::string dbi_dir = cache_dir + "/" + DBI_CACHE_SUBDIR;
    const std::string other_db_cache = dbi_dir + "/other_database_0";
    CHECK(make_dir(other_db_cache) &&
	write_file(other_db_cache + "/data.mdb", "stale") &&
	write_file(dbi_dir + "/format", STALE_FORMAT),
	"stale cache fixture is written");

    CHECK(open_and_check_colors(db_path, "stale format"),
	"database opens with a stale cache");
    CHECK(bu_file_exists(other_db_cache.c_str(), NULL),
	"the new cache namespace leaves legacy caches alone");
}

static void
test_changed_database(const char *db_path)
{
    struct db_i *dbip = db_open(db_path, DB_OPEN_READWRITE);
    CHECK(dbip, "open the cached database for an external edit");
    if (!dbip)
	return;
    const bool edited = db_dirbuild(dbip) == 0 &&
	db5_update_attribute(GOOD_COLOR_OBJ, "color", "255/255/0", dbip) == 0;
    db_close(dbip);
    CHECK(edited, "change a cached color outside the scene session");
    if (!edited)
	return;

    struct ged *gedp = ged_open("db", db_path, 1);
    CHECK(gedp && ged_scene_initialize(gedp), "reopen the edited database");
    if (!gedp)
	return;
    check_color(gedp, GOOD_COLOR_OBJ, true, 255, 255, 0, "external edit",
	"stale cached color overrides the edited database");
    ged_close(gedp);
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

    /* The first open fills the cache and the second reads from it. */
    CHECK(open_and_check_colors(db_path, "empty cache"),
	"database opens with an empty cache");
    CHECK(open_and_check_colors(db_path, "filled cache"),
	"database opens with a filled cache");
    test_legacy_cache_is_ignored(cache_dir, db_path);

    const std::string blocked_cache = cache_dir + "/blocked";
    CHECK(write_file(blocked_cache, "not a directory") &&
	bu_setenv("BU_DIR_CACHE", blocked_cache.c_str(), 1) == 0 &&
	open_and_check_colors(db_path, "unavailable cache"),
	"drawing uses database attributes when cache storage is unavailable");
    CHECK(bu_setenv("BU_DIR_CACHE", cache_dir.c_str(), 1) == 0,
	"restore the populated cache directory");
    test_changed_database(db_path);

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
