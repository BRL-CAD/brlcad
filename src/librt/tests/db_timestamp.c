/*                 D B _ T I M E S T A M P . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#include "common.h"

#include <stdio.h>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/parallel.h"
#include "raytrace.h"
#include "wdb.h"

#define CHECK(_condition) do { \
    if (!(_condition)) { \
	bu_log("Database timestamp check failed at line %d: %s\n", __LINE__, #_condition); \
	failed = 1; \
	goto done; \
    } \
} while (0)

#define TIMESTAMP_ENABLE_ATTRIBUTE "rt::mtime"
#define TIMESTAMP_ENABLE_VALUE "1"
#define TIMESTAMP_THREADS 4


struct timestamp_parallel_data {
    const struct db_i *dbip;
    const struct directory *dp;
    int64_t expected;
    int failed[MAX_PSW];
};


static void
timestamp_parallel_query(int cpu, void *data)
{
    struct timestamp_parallel_data *parallel =
	(struct timestamp_parallel_data *)data;
    int64_t timestamp;

    if (db_timestamp(&timestamp, NULL, parallel->dbip, parallel->dp) != DB_TIMESTAMP_OK ||
	timestamp != parallel->expected)
	parallel->failed[cpu] = 1;
}


static int
add_geometry(struct db_i *dbip)
{
    struct rt_wdb *writer = wdb_dbopen(dbip, RT_WDB_TYPE_DB_DEFAULT);
    struct wmember members;
    point_t center = VINIT_ZERO;

    if (!writer || mk_sph(writer, "leaf.s", center, 1.0))
	return -1;

    BU_LIST_INIT(&members.l);
    if (!mk_addmember("leaf.s", &members.l, NULL, WMOP_UNION))
	return -1;
    if (!mk_addmember("cyclic_parent.c", &members.l, NULL, WMOP_UNION))
	return -1;

    return mk_lcomb(writer, "cyclic_parent.c", &members, 0, NULL, NULL, NULL, 0);
}


static int
timestamp_enabled(const struct db_i *dbip)
{
    struct bu_attribute_value_set avs;
    struct directory *global;
    const char *value;
    int enabled;

    global = db_lookup(dbip, DB5_GLOBAL_OBJECT_NAME, LOOKUP_QUIET);
    if (global == RT_DIR_NULL)
	return 0;

    bu_avs_init_empty(&avs);
    if (db5_get_attributes(dbip, &avs, global) < 0)
	return 0;
    value = bu_avs_get(&avs, TIMESTAMP_ENABLE_ATTRIBUTE);
    enabled = value && BU_STR_EQUAL(value, TIMESTAMP_ENABLE_VALUE);
    bu_avs_free(&avs);
    return enabled;
}


int
main(int UNUSED(argc), const char **argv)
{
    char path[MAXPATHLEN] = {0};
    struct db_i *dbip = DBI_NULL;
    struct db_i *inmem_dbip = DBI_NULL;
    struct directory *leaf;
    struct directory *inmem_leaf;
    struct directory *parent;
    struct directory *replacement;
    struct rt_db_internal intern;
    struct rt_wdb *disk_writer;
    struct rt_wdb *inmem_writer;
    FILE *temporary = NULL;
    point_t center = VINIT_ZERO;
    int64_t first_inmem_timestamp;
    int64_t second_inmem_timestamp;
    int64_t leaf_timestamp;
    int64_t parent_timestamp;
    int64_t tree_timestamp;
    struct timestamp_parallel_data parallel = {0};
    size_t changed = 0;
    int failed = 0;
    int thread;

    bu_setprogname(argv[0]);

    temporary = bu_temp_file(path, sizeof(path));
    CHECK(temporary);
    CHECK(fclose(temporary) == 0);
    temporary = NULL;

    dbip = db_create(path, 5);
    CHECK(dbip);
    CHECK(add_geometry(dbip) == 0);
    leaf = db_lookup(dbip, "leaf.s", LOOKUP_QUIET);
    parent = db_lookup(dbip, "cyclic_parent.c", LOOKUP_QUIET);
    CHECK(leaf && parent);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_MISSING);
    parent_timestamp = 11;
    tree_timestamp = 12;
    CHECK(db_timestamp(&parent_timestamp, &tree_timestamp, dbip, parent) == DB_TIMESTAMP_MISSING);
    CHECK(parent_timestamp == 11);
    CHECK(tree_timestamp == 12);
    CHECK(db_timestamp(NULL, NULL, dbip, leaf) == DB_TIMESTAMP_ERROR);
    CHECK(db_timestamp_touch(dbip, leaf) == DB_TIMESTAMP_DISABLED);

    CHECK(db_timestamp_initialize(dbip, 1000, &changed) == DB_TIMESTAMP_OK);
    CHECK(changed == 3);
    CHECK(timestamp_enabled(dbip));
    parallel.dbip = dbip;
    parallel.dp = leaf;
    parallel.expected = 1000;
    bu_parallel(timestamp_parallel_query, TIMESTAMP_THREADS, &parallel);
    for (thread = 0; thread < MAX_PSW; thread++)
	CHECK(!parallel.failed[thread]);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_OK);
    CHECK(leaf_timestamp == 1000);
    CHECK(db_timestamp(&parent_timestamp, &tree_timestamp, dbip, parent) == DB_TIMESTAMP_OK);
    CHECK(tree_timestamp == 1000);
    CHECK(parent_timestamp == 1000);
    CHECK(db_timestamp_touch(dbip, leaf) == DB_TIMESTAMP_OK);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_OK);
    CHECK(leaf_timestamp > 1000);
    tree_timestamp = leaf_timestamp;
    CHECK(db5_update_attribute("leaf.s", "note", "updated", dbip) == 0);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_OK);
    CHECK(leaf_timestamp > tree_timestamp);
    CHECK(db_timestamp(NULL, &tree_timestamp, dbip, parent) == DB_TIMESTAMP_OK);
    CHECK(tree_timestamp == leaf_timestamp);
    parent_timestamp = leaf_timestamp;

    db_close(dbip);
    dbip = DBI_NULL;
    dbip = db_open(path, DB_OPEN_READWRITE);
    CHECK(dbip && db_dirbuild(dbip) == 0);
    CHECK(timestamp_enabled(dbip));
    leaf = db_lookup(dbip, "leaf.s", LOOKUP_QUIET);
    parent = db_lookup(dbip, "cyclic_parent.c", LOOKUP_QUIET);
    CHECK(leaf && parent);

    RT_DB_INTERNAL_INIT(&intern);
    CHECK(rt_db_get_internal(&intern, leaf, dbip, NULL) >= 0);
    CHECK(rt_db_put_internal(leaf, dbip, &intern) == 0);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_OK);
    CHECK(leaf_timestamp > parent_timestamp);
    CHECK(db_timestamp(NULL, &tree_timestamp, dbip, parent) == DB_TIMESTAMP_OK);
    CHECK(tree_timestamp == leaf_timestamp);

    CHECK(db_timestamp_reset(dbip, 2000, &changed) == DB_TIMESTAMP_OK);
    CHECK(changed == 3);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_OK);
    CHECK(leaf_timestamp == 2000);
    CHECK(db_timestamp(NULL, &tree_timestamp, dbip, parent) == DB_TIMESTAMP_OK);
    CHECK(tree_timestamp == 2000);

    CHECK(db_timestamp_clear(dbip, &changed) == DB_TIMESTAMP_OK);
    CHECK(changed == 3);
    CHECK(!timestamp_enabled(dbip));
    CHECK(db_timestamp_touch(dbip, leaf) == DB_TIMESTAMP_DISABLED);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_MISSING);
    CHECK(db5_update_attribute("leaf.s", "note", "updated", dbip) == 0);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_MISSING);
    CHECK(db5_update_attribute("leaf.s", "mtime", "invalid", dbip) == 0);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_INVALID);
    CHECK(db_timestamp_reset(dbip, 3000, &changed) == DB_TIMESTAMP_OK);
    CHECK(changed == 3);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_OK);
    CHECK(leaf_timestamp == 3000);
    CHECK(db_timestamp_clear(dbip, &changed) == DB_TIMESTAMP_OK);
    CHECK(changed == 3);

    db_close(dbip);
    dbip = db_open(path, DB_OPEN_READWRITE);
    CHECK(dbip && db_dirbuild(dbip) == 0);
    leaf = db_lookup(dbip, "leaf.s", LOOKUP_QUIET);
    CHECK(leaf);
    CHECK(db5_update_attribute("leaf.s", "note", "still disabled", dbip) == 0);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_MISSING);
    CHECK(db5_update_attribute("leaf.s", "mtime", "invalid", dbip) == 0);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_INVALID);
    CHECK(db_delete(dbip, leaf) == 0);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, leaf) == DB_TIMESTAMP_ERROR);
    CHECK(db_dirdelete(dbip, leaf) == 0);
    disk_writer = wdb_dbopen(dbip, RT_WDB_TYPE_DB_DEFAULT);
    CHECK(disk_writer);
    CHECK(mk_sph(disk_writer, "replacement.s", center, 1.0) == 0);
    replacement = db_lookup(dbip, "replacement.s", LOOKUP_QUIET);
    CHECK(replacement);
    CHECK(db_timestamp(&leaf_timestamp, NULL, dbip, replacement) == DB_TIMESTAMP_MISSING);

    inmem_dbip = db_create_inmem();
    CHECK(inmem_dbip);
    inmem_writer = wdb_dbopen(inmem_dbip, RT_WDB_TYPE_DB_INMEM);
    CHECK(inmem_writer);
    CHECK(mk_sph(inmem_writer, "memory.s", center, 1.0) == 0);
    inmem_leaf = db_lookup(inmem_dbip, "memory.s", LOOKUP_QUIET);
    CHECK(inmem_leaf);
    CHECK(db_timestamp(&first_inmem_timestamp, NULL, inmem_dbip, inmem_leaf) == DB_TIMESTAMP_MISSING);
    CHECK(db_timestamp_initialize(inmem_dbip, 4000, &changed) == DB_TIMESTAMP_OK);
    CHECK(changed == 2);
    CHECK(timestamp_enabled(inmem_dbip));
    CHECK(db_timestamp(&first_inmem_timestamp, NULL, inmem_dbip, inmem_leaf) == DB_TIMESTAMP_OK);
    CHECK(first_inmem_timestamp == 4000);
    CHECK(mk_sph(inmem_writer, "memory.s", center, 2.0) == 0);
    CHECK(db_timestamp(&second_inmem_timestamp, NULL, inmem_dbip, inmem_leaf) == DB_TIMESTAMP_OK);
    CHECK(second_inmem_timestamp > first_inmem_timestamp);
    CHECK(db_timestamp_reset(inmem_dbip, 5000, &changed) == DB_TIMESTAMP_OK);
    CHECK(changed == 2);
    CHECK(db_timestamp(&first_inmem_timestamp, NULL, inmem_dbip, inmem_leaf) == DB_TIMESTAMP_OK);
    CHECK(first_inmem_timestamp == 5000);
    CHECK(db_timestamp_clear(inmem_dbip, &changed) == DB_TIMESTAMP_OK);
    CHECK(changed == 2);
    CHECK(!timestamp_enabled(inmem_dbip));
    CHECK(mk_sph(inmem_writer, "memory.s", center, 3.0) == 0);
    CHECK(db_timestamp(&first_inmem_timestamp, NULL, inmem_dbip, inmem_leaf) == DB_TIMESTAMP_MISSING);

done:
    if (temporary)
	fclose(temporary);
    if (dbip)
	db_close(dbip);
    if (inmem_dbip)
	db_close(inmem_dbip);
    if (path[0])
	bu_file_delete(path);
    return failed;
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
