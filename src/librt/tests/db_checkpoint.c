/*                 D B _ C H E C K P O I N T . C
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
/** @file db_checkpoint.c
 *
 * Regression tests for lazy copy-on-write v5 database checkpoints
 * (db_checkpoint, db_checkpoint_is_dirty, db_checkpoint_revert, and
 * db_checkpoint_clear).
 */

#include "common.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vmath.h"
#include "bu/app.h"
#include "bu/avs.h"
#include "bu/defines.h"
#include "bu/env.h"
#include "bu/file.h"
#include "bu/list.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/str.h"
#include "bu/units.h"
#include "bu/vls.h"
#include "raytrace.h"
#include "rt/db5.h"
#include "wdb.h"


enum {
    CHECKPOINT_UNARMED = -1,
    CHECKPOINT_CLEAN = 0,
    CHECKPOINT_DIRTY = 1,
    SEED_GEOM_COUNT = 2
};

#define SEED_SOLID_NAME "sph.s"
#define SEED_REGION_NAME "reg.r"

static const point_t SEED_SPH_CENTER = {1.0, 2.0, 3.0};
static const fastf_t SEED_SPH_RADIUS = 10.0;
static const point_t ALT_SPH_CENTER = VINIT_ZERO;
static const fastf_t ALT_SPH_RADIUS = 5.0;
static const point_t THIRD_SPH_CENTER = {-4.0, 5.0, -6.0};
static const fastf_t THIRD_SPH_RADIUS = 7.5;

struct test_ctx {
    const char *group, *test;
    int failures;
};

struct scan_counts {
    size_t app_objects, free_objects, unexpected_dli;
};

static int expect_true(struct test_ctx *ctx, int cond, const char *fmt, ...)
    _BU_ATTR_PRINTF34;

static int
expect_true(struct test_ctx *ctx, int cond, const char *fmt, ...)
{
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    va_list ap;

    if (cond)
	return 1;
    va_start(ap, fmt);
    bu_vls_vprintf(&msg, fmt, ap);
    va_end(ap);
    bu_log("FAIL: [%s/%s] %s\n", ctx->group, ctx->test, bu_vls_cstr(&msg));
    bu_vls_free(&msg);
    ctx->failures++;
    return 0;
}

/*
 * Keep the placeholder file created by bu_temp_file() on disk until
 * db_create() truncates it, avoiding temp-name races across parallel
 * test processes.
 */
static int
reserve_temp_path(char path[MAXPATHLEN])
{
    FILE *fp;

    memset(path, 0, MAXPATHLEN);
    fp = bu_temp_file(path, MAXPATHLEN);
    if (!fp)
	return BRLCAD_ERROR;
    if (fclose(fp) != 0) {
	(void)bu_file_delete(path);
	return BRLCAD_ERROR;
    }
    return BRLCAD_OK;
}

static struct db_i *
open_existing_db(const char *path, const char *mode)
{
    struct db_i *dbip = db_open(path, mode);

    if (dbip != DBI_NULL && db_dirbuild(dbip) < 0) {
	db_close(dbip);
	return DBI_NULL;
    }
    return dbip;
}

static int
open_seeded_v5_db(struct test_ctx *ctx, char path[MAXPATHLEN],
		  struct db_i **dbip_out, struct rt_wdb **wdbp_out)
{
    struct rt_wdb *wdbp;
    struct db_i *dbip;

    *dbip_out = DBI_NULL;
    if (wdbp_out)
	*wdbp_out = RT_WDB_NULL;
    if (reserve_temp_path(path) != BRLCAD_OK) {
	expect_true(ctx, 0, "open seeded v5 fixture");
	return BRLCAD_ERROR;
    }

    wdbp = wdb_fopen(path);
    dbip = (wdbp != RT_WDB_NULL) ? wdbp->dbip : DBI_NULL;
    if (dbip == DBI_NULL ||
	mk_sph(wdbp, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS) != 0 ||
	mk_comb1(wdbp, SEED_REGION_NAME, SEED_SOLID_NAME, 1) != 0) {
	if (dbip != DBI_NULL)
	    db_close(dbip);
	(void)bu_file_delete(path);
	path[0] = '\0';
	expect_true(ctx, 0, "open seeded v5 fixture");
	return BRLCAD_ERROR;
    }

    db_update_nref(dbip);
    db_sync(dbip);
    *dbip_out = dbip;
    if (wdbp_out)
	*wdbp_out = wdbp;
    return BRLCAD_OK;
}

/*
 * Verify temp-file deletion after db_close() so leaked file handles
 * fail loudly without spamming output on routine teardown.
 */
static void
close_and_delete_db(struct test_ctx *ctx, struct db_i *dbip, const char *path)
{
    if (dbip != DBI_NULL)
	db_close(dbip);
    if (path && path[0] != '\0' && !bu_file_delete(path))
	expect_true(ctx, 0, "delete temporary database file");
}

static int
verify_sphere_geom(struct db_i *dbip, struct directory *dp,
		   const point_t center, fastf_t radius)
{
    struct rt_db_internal intern;
    const struct rt_ell_internal *sph;
    fastf_t rad_a, rad_b, rad_c;
    int id, ok;

    if (dp == RT_DIR_NULL || (dp->d_flags & RT_DIR_SOLID) == 0 ||
	dp->d_major_type != DB5_MAJORTYPE_BRLCAD ||
	(dp->d_minor_type != ID_SPH && dp->d_minor_type != ID_ELL))
	return 0;

    id = rt_db_get_internal(&intern, dp, dbip, NULL);
    if (id != ID_SPH && id != ID_ELL) {
	if (id >= 0)
	    rt_db_free_internal(&intern);
	return 0;
    }

    sph = (const struct rt_ell_internal *)intern.idb_ptr;
    rad_a = MAGNITUDE(sph->a);
    rad_b = MAGNITUDE(sph->b);
    rad_c = MAGNITUDE(sph->c);
    ok = (!ZERO(rad_a) && VNEAR_EQUAL(sph->v, center, SMALL_FASTF) &&
	  NEAR_EQUAL(rad_a, radius, SMALL_FASTF) &&
	  EQUAL(rad_a, rad_b) && EQUAL(rad_a, rad_c) &&
	  NEAR_ZERO(VDOT(sph->a, sph->b), SMALL_FASTF) &&
	  NEAR_ZERO(VDOT(sph->a, sph->c), SMALL_FASTF) &&
	  NEAR_ZERO(VDOT(sph->b, sph->c), SMALL_FASTF));
    rt_db_free_internal(&intern);
    return ok;
}

static int
verify_sphere(struct db_i *dbip, const char *name, const point_t center, fastf_t radius)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);

    if (dp == RT_DIR_NULL || !BU_STR_EQUAL(dp->d_namep, name) ||
	(dp->d_flags & RT_DIR_INMEM) != 0 || dp->d_addr == RT_DIR_PHONY_ADDR)
	return 0;
    return verify_sphere_geom(dbip, dp, center, radius);
}

static int
capture_external(struct test_ctx *ctx, struct db_i *dbip, const char *name,
		 struct bu_external *ext_out)
{
    struct directory *dp;

    bu_free_external(ext_out);
    dp = db_lookup(dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL || !BU_STR_EQUAL(dp->d_namep, name) ||
	db_get_external(ext_out, dp, dbip) < 0)
	return expect_true(ctx, 0, "capture baseline external for %s", name);
    return 1;
}

static int
external_matches(struct db_i *dbip, const char *name, const struct bu_external *expected)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);
    struct bu_external actual = BU_EXTERNAL_INIT_ZERO;
    int match;

    if (dp == RT_DIR_NULL || !BU_STR_EQUAL(dp->d_namep, name) ||
	db_get_external(&actual, dp, dbip) < 0)
	return 0;
    match = (actual.ext_nbytes == expected->ext_nbytes &&
	     (actual.ext_nbytes == 0 ||
	      memcmp(actual.ext_buf, expected->ext_buf, actual.ext_nbytes) == 0));
    bu_free_external(&actual);
    return match;
}

static int
update_sphere_in_place(struct db_i *dbip, const char *name,
		       const point_t center, fastf_t radius)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);
    struct rt_db_internal intern;
    struct rt_ell_internal *sph;
    int id;

    if (dp == RT_DIR_NULL || !BU_STR_EQUAL(dp->d_namep, name))
	return BRLCAD_ERROR;
    id = rt_db_get_internal(&intern, dp, dbip, NULL);
    if (id != ID_SPH && id != ID_ELL) {
	if (id >= 0)
	    rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    sph = (struct rt_ell_internal *)intern.idb_ptr;
    VMOVE(sph->v, center);
    VSET(sph->a, radius, 0.0, 0.0);
    VSET(sph->b, 0.0, radius, 0.0);
    VSET(sph->c, 0.0, 0.0, radius);

    /* rt_db_put_internal() frees intern on success and failure. */
    return (rt_db_put_internal(dp, dbip, &intern) < 0) ? BRLCAD_ERROR : BRLCAD_OK;
}

static int
rename_object_full(struct db_i *dbip, const char *old_name, const char *new_name)
{
    struct directory *dp = db_lookup(dbip, old_name, LOOKUP_QUIET);
    struct rt_db_internal intern;

    if (dp == RT_DIR_NULL || !BU_STR_EQUAL(dp->d_namep, old_name) ||
	rt_db_get_internal(&intern, dp, dbip, NULL) < 0)
	return BRLCAD_ERROR;
    if (db_rename(dbip, dp, new_name) != 0) {
	rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }
    return (rt_db_put_internal(dp, dbip, &intern) == 0) ? BRLCAD_OK : BRLCAD_ERROR;
}

static int
delete_object_full(struct db_i *dbip, const char *name)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);

    if (dp == RT_DIR_NULL || !BU_STR_EQUAL(dp->d_namep, name) ||
	db_delete(dbip, dp) != 0 || db_dirdelete(dbip, dp) != 0)
	return BRLCAD_ERROR;
    return BRLCAD_OK;
}

/*
 * Walk directory buckets directly because db_lookup() falls back to
 * hierarchical path traversal when name contains '/'.
 */
static int
has_exact_dir_entry(const struct db_i *dbip, const char *name)
{
    struct directory *dp;

    FOR_ALL_DIRECTORY_START(dp, dbip) {
	if (BU_STR_EQUAL(dp->d_namep, name))
	    return 1;
    } FOR_ALL_DIRECTORY_END;
    return 0;
}

/*
 * Detect "A_<name>" collision entries synthesized by db_dircheck()
 * when db_dirbuild() encounters duplicate object names on disk.
 */
static int
has_duplicate_prefix(const struct db_i *dbip)
{
    static const char DUP_NAME_PREFIX[] = "A_";
    struct directory *dp;

    FOR_ALL_DIRECTORY_START(dp, dbip) {
	if (bu_strncmp(dp->d_namep, DUP_NAME_PREFIX, sizeof(DUP_NAME_PREFIX) - 1) == 0)
	    return 1;
    } FOR_ALL_DIRECTORY_END;
    return 0;
}

static void
scan_count_cb(struct db_i *UNUSED(dbip), const struct db5_raw_internal *rip,
	      b_off_t UNUSED(addr), void *client_data)
{
    struct scan_counts *counts = (struct scan_counts *)client_data;

    if (rip->h_dli == DB5HDR_HFLAGS_DLI_APPLICATION_DATA_OBJECT)
	counts->app_objects++;
    else if (rip->h_dli == DB5HDR_HFLAGS_DLI_FREE_STORAGE)
	counts->free_objects++;
    else
	counts->unexpected_dli++;
}

static struct db_i *
reopen_verified_readonly_db(struct test_ctx *ctx, struct db_i **dbip,
			    const char *path, const char *label,
			    struct scan_counts *scan_out)
{
    struct scan_counts scan = {0, 0, 0};
    struct db_i *ro_dbip;
    int scan_rc;

    if (dbip != NULL && *dbip != DBI_NULL) {
	db_checkpoint_clear(*dbip);
	db_close(*dbip);
	*dbip = DBI_NULL;
    }
    ro_dbip = open_existing_db(path, DB_OPEN_READONLY);
    if (!expect_true(ctx, ro_dbip != DBI_NULL, "%s: reopen read-only", label))
	return DBI_NULL;

    scan_rc = db5_scan(ro_dbip, scan_count_cb, &scan);
    expect_true(ctx, scan_rc == 0 && scan.unexpected_dli == 0 &&
		!has_duplicate_prefix(ro_dbip) &&
		scan.app_objects == db_directory_size(ro_dbip),
		"%s: clean v5 scan matches directory without duplicates", label);
    if (scan_out)
	*scan_out = scan;
    return ro_dbip;
}

static void
disarm_and_verify_seed_db(struct test_ctx *ctx, struct db_i **dbip, const char *path,
			  const char *label, const char *absent1, const char *absent2)
{
    struct db_i *ro_dbip = reopen_verified_readonly_db(ctx, dbip, path, label, NULL);
    size_t geom_cnt;
    int absent_ok;

    if (ro_dbip == DBI_NULL)
	return;
    geom_cnt = db_ls(ro_dbip, DB_LS_PRIM | DB_LS_COMB, NULL, NULL);
    absent_ok = (!absent1 || !has_exact_dir_entry(ro_dbip, absent1)) &&
		(!absent2 || !has_exact_dir_entry(ro_dbip, absent2));
    expect_true(ctx, db_directory_size(ro_dbip) == SEED_GEOM_COUNT + 1 &&
		geom_cnt == SEED_GEOM_COUNT && absent_ok &&
		verify_sphere(ro_dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"%s: seed geometry intact and transient names absent on disk", label);
    db_close(ro_dbip);
}

static int
write_patterned_binunif(struct rt_wdb *wdbp, const char *name,
			size_t body_bytes, uint8_t seed_xor)
{
    enum { PATTERN_MULT = 131, PATTERN_ADD = 17 };
    uint8_t *buf;
    size_t i;
    int rc;

    if (body_bytes == 0)
	return BRLCAD_ERROR;
    buf = (uint8_t *)bu_malloc(body_bytes, "write_patterned_binunif");
    for (i = 0; i < body_bytes; i++)
	buf[i] = (uint8_t)(((i * (size_t)PATTERN_MULT) + (size_t)PATTERN_ADD) ^ (size_t)seed_xor);
    rc = mk_binunif(wdbp, name, buf, WDB_BINUNIF_UINT8, (long)body_bytes);
    bu_free(buf, "write_patterned_binunif");
    return (rc == 0) ? BRLCAD_OK : BRLCAD_ERROR;
}

static void
test_lifecycle_null_handles(struct test_ctx *ctx)
{
    expect_true(ctx, db_checkpoint(NULL) == BRLCAD_ERROR, "db_checkpoint(NULL) rejected");
    expect_true(ctx, db_checkpoint_is_dirty(NULL) == CHECKPOINT_UNARMED, "is_dirty(NULL) == -1");
    expect_true(ctx, db_checkpoint_revert(NULL) == BRLCAD_ERROR, "revert(NULL) rejected");
    db_checkpoint_clear(NULL);
}

static void
verify_rejected_db(struct test_ctx *ctx, struct db_i *dbip,
		   const char *path, const char *label)
{
    if (expect_true(ctx, dbip != DBI_NULL, "%s: opened handle", label)) {
	expect_true(ctx, db_checkpoint(dbip) == BRLCAD_ERROR, "%s: rejects db_checkpoint", label);
	expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_UNARMED, "%s: unarmed", label);
	expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_ERROR, "%s: rejects revert", label);
	db_checkpoint_clear(dbip);
    }
    close_and_delete_db(ctx, dbip, path);
}

static void
test_lifecycle_rejected_databases(struct test_ctx *ctx)
{
    enum { DB_FORMAT_V4 = 4 };
    char ro_path[MAXPATHLEN], v4_path[MAXPATHLEN];
    struct db_i *dbip;

    if (open_seeded_v5_db(ctx, ro_path, &dbip, NULL) == BRLCAD_OK) {
	db_close(dbip);
	verify_rejected_db(ctx, open_existing_db(ro_path, DB_OPEN_READONLY),
			   ro_path, "read-only v5 DB");
    }
    if (reserve_temp_path(v4_path) != BRLCAD_OK)
	expect_true(ctx, 0, "reserve temp path for v4 test");
    else
	verify_rejected_db(ctx, db_create(v4_path, DB_FORMAT_V4), v4_path, "v4 DB");

    verify_rejected_db(ctx, db_open_inmem(), NULL, "db_open_inmem");
    verify_rejected_db(ctx, db_create_inmem(), NULL, "db_create_inmem");
    verify_rejected_db(ctx, db_open_inmem_ex(DB_OPEN_INMEM_COMB_INSTANCES),
		       NULL, "db_open_inmem_ex(COMB_INSTANCES)");
}

/*
 * Arming before db_dirbuild() is hazardous because directory scan
 * callbacks look like newly added objects and revert would wipe the
 * existing database contents from disk.
 */
static void
test_lifecycle_unbuilt_directory(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;

    if (open_seeded_v5_db(ctx, path, &dbip, NULL) != BRLCAD_OK)
	return;
    db_close(dbip);

    dbip = db_open(path, DB_OPEN_READWRITE);
    if (expect_true(ctx, dbip != DBI_NULL, "db_open without db_dirbuild")) {
	expect_true(ctx, db_checkpoint(dbip) == BRLCAD_ERROR, "unbuilt rejects db_checkpoint");
	expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_UNARMED, "unbuilt unarmed");
	expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_ERROR, "unbuilt rejects revert");
	expect_true(ctx, db_dirbuild(dbip) >= 0, "deferred db_dirbuild");
	expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_ERROR,
		    "revert still rejected until checkpoint is armed after db_dirbuild");
	expect_true(ctx, verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		    "sph.s preserved across deferred db_dirbuild");
	db_checkpoint_clear(dbip);
	expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		    db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN,
		    "db_checkpoint succeeds once db_dirbuild completes");
	db_checkpoint_clear(dbip);
    }
    close_and_delete_db(ctx, dbip, path);
}

static void
test_lifecycle_empty_fresh_database(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *wdbp;
    struct bu_external global_base = BU_EXTERNAL_INIT_ZERO;

    if (reserve_temp_path(path) != BRLCAD_OK) {
	expect_true(ctx, 0, "reserve temp path for fresh v5 DB");
	return;
    }
    wdbp = wdb_fopen(path);
    dbip = (wdbp != RT_WDB_NULL) ? wdbp->dbip : DBI_NULL;
    if (dbip == DBI_NULL ||
	!capture_external(ctx, dbip, DB5_GLOBAL_OBJECT_NAME, &global_base)) {
	expect_true(ctx, 0, "create fresh v5 database with _GLOBAL");
	goto cleanup;
    }

    expect_true(ctx, db_ls(dbip, DB_LS_PRIM | DB_LS_COMB, NULL, NULL) == 0 &&
		db_checkpoint(dbip) == BRLCAD_OK &&
		mk_sph(wdbp, "fresh.s", SEED_SPH_CENTER, SEED_SPH_RADIUS) == 0 &&
		mk_comb1(wdbp, "fresh.r", "fresh.s", 1) == 0,
		"arm checkpoint and populate sphere and region on fresh DB");
    db_update_nref(dbip);

    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN &&
		db_ls(dbip, DB_LS_PRIM | DB_LS_COMB, NULL, NULL) == 0 &&
		!has_exact_dir_entry(dbip, "fresh.s") && !has_exact_dir_entry(dbip, "fresh.r") &&
		external_matches(dbip, DB5_GLOBAL_OBJECT_NAME, &global_base),
		"revert restores empty geometry set with _GLOBAL intact");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "fresh empty DB", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, db_ls(ro_dbip, DB_LS_PRIM | DB_LS_COMB, NULL, NULL) == 0 &&
		    external_matches(ro_dbip, DB5_GLOBAL_OBJECT_NAME, &global_base),
		    "reopened fresh DB has zero geometry objects and _GLOBAL");
	db_close(ro_dbip);
    }

cleanup:
    bu_free_external(&global_base);
    close_and_delete_db(ctx, dbip, path);
}

static void
test_lifecycle_arm_clear_states(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;
    struct rt_wdb *wdbp = RT_WDB_NULL;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;

    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_UNARMED &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR, "unarmed DB rejects revert");
    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN, "arm starts clean");

    db_checkpoint_clear(dbip);
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_UNARMED &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR, "disarmed DB rejects revert");
    db_checkpoint_clear(dbip);
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_UNARMED,
		"repeated db_checkpoint_clear remains CHECKPOINT_UNARMED");

    /* Disarming while dirty commits mutations and disables revert. */
    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		mk_sph(wdbp, "kept.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0 &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY, "dirty with kept.s");
    db_checkpoint_clear(dbip);
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_UNARMED &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR &&
		verify_sphere(dbip, "kept.s", ALT_SPH_CENTER, ALT_SPH_RADIUS),
		"clear while dirty retains kept.s and disables revert");
    close_and_delete_db(ctx, dbip, path);
}

static void
test_lifecycle_multicycle_same_object(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *sph_dp;
    struct bu_external sph_base = BU_EXTERNAL_INIT_ZERO;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		capture_external(ctx, dbip, SEED_SOLID_NAME, &sph_base) &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN,
		"read-only external read and clean revert stay clean and armed");

    expect_true(ctx, update_sphere_in_place(dbip, SEED_SOLID_NAME,
					    ALT_SPH_CENTER, ALT_SPH_RADIUS) == BRLCAD_OK &&
		mk_sph(wdbp, "tmp1.s", THIRD_SPH_CENTER, THIRD_SPH_RADIUS) == 0 &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN &&
		!has_exact_dir_entry(dbip, "tmp1.s") &&
		external_matches(dbip, SEED_SOLID_NAME, &sph_base) &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS) &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN,
		"modify+add reverts cleanly and consecutive revert stays armed");

    expect_true(ctx, delete_object_full(dbip, SEED_SOLID_NAME) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, SEED_SOLID_NAME) &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK,
		"delete and revert sph.s without manual re-arming");
    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN &&
		sph_dp != RT_DIR_NULL && sph_dp->d_nref == 1 &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"sph.s restored with d_nref == 1");

    expect_true(ctx, rename_object_full(dbip, SEED_SOLID_NAME, "sph_ren.s") == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN &&
		!has_exact_dir_entry(dbip, "sph_ren.s") &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"full-rename and revert restores sph.s without re-arming");

    disarm_and_verify_seed_db(ctx, &dbip, path, "multicycle_same_object", "tmp1.s", "sph_ren.s");
    bu_free_external(&sph_base);
    close_and_delete_db(ctx, dbip, path);
}

static void
test_lifecycle_rearm_clone_and_close_dirty(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *cloned, *ro_dbip;
    struct rt_wdb *wdbp = RT_WDB_NULL;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		mk_sph(wdbp, "base_add.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0 &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN,
		"re-arming checkpoint commits baseline and resets dirty");
    expect_true(ctx, mk_sph(wdbp, "transient.s", THIRD_SPH_CENTER, THIRD_SPH_RADIUS) == 0 &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, "transient.s") &&
		verify_sphere(dbip, "base_add.s", ALT_SPH_CENTER, ALT_SPH_RADIUS),
		"revert after re-arm drops transient.s and keeps base_add.s");

    /*
     * db_clone_dbi() increments dbi_uses to 2; closing the clone must
     * not disarm or discard the active checkpoint delta.
     */
    cloned = db_clone_dbi(dbip, NULL);
    expect_true(ctx, cloned == dbip &&
		mk_sph(wdbp, "cloned_mut.s", THIRD_SPH_CENTER, THIRD_SPH_RADIUS) == 0 &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY,
		"clone handle and mutate with cloned_mut.s");
    db_close(cloned);
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN &&
		!has_exact_dir_entry(dbip, "cloned_mut.s") &&
		verify_sphere(dbip, "base_add.s", ALT_SPH_CENTER, ALT_SPH_RADIUS),
		"db_close(cloned) preserves armed checkpoint for revert");

    expect_true(ctx, mk_sph(wdbp, "unreverted.s", THIRD_SPH_CENTER, THIRD_SPH_RADIUS) == 0 &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY,
		"create unreverted.s to leave checkpoint dirty at close");
    db_close(dbip);
    dbip = DBI_NULL;

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "close while dirty", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, verify_sphere(ro_dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS) &&
		    verify_sphere(ro_dbip, "base_add.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) &&
		    verify_sphere(ro_dbip, "unreverted.s", THIRD_SPH_CENTER, THIRD_SPH_RADIUS) &&
		    !has_exact_dir_entry(ro_dbip, "transient.s") &&
		    !has_exact_dir_entry(ro_dbip, "cloned_mut.s"),
		    "committed and unreverted objects persist; reverted stay absent");
	db_close(ro_dbip);
    }
    close_and_delete_db(ctx, dbip, path);
}

static void
test_operations_add_objects(struct test_ctx *ctx)
{
    enum { ADD_BINUNIF_BYTES = 16, ADD_BINUNIF_SEED = 0x5A };
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *sph_dp;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		mk_sph(wdbp, "added.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0 &&
		mk_comb1(wdbp, "added.c", SEED_SOLID_NAME, 0) == 0 &&
		write_patterned_binunif(wdbp, "added.bin", ADD_BINUNIF_BYTES, ADD_BINUNIF_SEED) == BRLCAD_OK,
		"create added.s, added.c referencing sph.s, and added.bin");
    db_update_nref(dbip);

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		sph_dp != RT_DIR_NULL && sph_dp->d_nref == 2 &&
		db_checkpoint_revert(dbip) == BRLCAD_OK,
		"additions mark dirty, increment d_nref, and revert");
    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, !has_exact_dir_entry(dbip, "added.s") &&
		!has_exact_dir_entry(dbip, "added.c") &&
		!has_exact_dir_entry(dbip, "added.bin") &&
		sph_dp != RT_DIR_NULL && sph_dp->d_nref == 1 &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS) &&
		db_lookup(dbip, SEED_REGION_NAME, LOOKUP_QUIET) != RT_DIR_NULL,
		"revert removes added objects and restores sph.s d_nref == 1");

    disarm_and_verify_seed_db(ctx, &dbip, path, "add_objects", "added.s", "added.c");
    close_and_delete_db(ctx, dbip, path);
}

enum { GROW_ATTR_BYTES = 512 };

static void
test_operations_overwrite_sizes(struct test_ctx *ctx)
{
    char path[MAXPATHLEN], large_attr[GROW_ATTR_BYTES + 1];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct directory *sph_dp;
    struct bu_external sph_base = BU_EXTERNAL_INIT_ZERO, reg_base = BU_EXTERNAL_INIT_ZERO;
    struct bu_external sph_wide_base = BU_EXTERNAL_INIT_ZERO;
    struct bu_attribute_value_set empty_avs;
    size_t orig_len, wide_len;

    if (open_seeded_v5_db(ctx, path, &dbip, NULL) != BRLCAD_OK)
	return;
    if (!capture_external(ctx, dbip, SEED_SOLID_NAME, &sph_base) ||
	!capture_external(ctx, dbip, SEED_REGION_NAME, &reg_base))
	goto cleanup;
    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    orig_len = sph_dp->d_len;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		update_sphere_in_place(dbip, SEED_SOLID_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS) == BRLCAD_OK &&
		db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET)->d_len == orig_len &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		verify_sphere(dbip, SEED_SOLID_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS),
		"same-size overwrite mutates sph.s at unchanged d_len");
    expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_OK &&
		external_matches(dbip, SEED_SOLID_NAME, &sph_base) &&
		external_matches(dbip, SEED_REGION_NAME, &reg_base) &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"revert restores sph.s and leaves reg.r untouched");

    memset(large_attr, 'g', GROW_ATTR_BYTES);
    large_attr[GROW_ATTR_BYTES] = '\0';
    expect_true(ctx, db5_update_attribute(SEED_SOLID_NAME, "notes", large_attr, dbip) == 0 &&
		db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET)->d_len > orig_len &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET)->d_len == orig_len &&
		external_matches(dbip, SEED_SOLID_NAME, &sph_base),
		"growing +512 B attribute overwrite reverts d_len and bytes");

    db_checkpoint_clear(dbip);
    if (db5_update_attribute(SEED_SOLID_NAME, "notes", large_attr, dbip) != 0 ||
	!capture_external(ctx, dbip, SEED_SOLID_NAME, &sph_wide_base)) {
	expect_true(ctx, 0, "seed wide attribute baseline");
	goto cleanup;
    }
    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    wide_len = sph_dp->d_len;
    bu_avs_init_empty(&empty_avs);
    expect_true(ctx, wide_len > orig_len && db_checkpoint(dbip) == BRLCAD_OK &&
		db5_replace_attributes(sph_dp, &empty_avs, dbip) == 0,
		"arm checkpoint on wide baseline and replace with empty AVS");
    bu_avs_free(&empty_avs);

    expect_true(ctx, db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET)->d_len < wide_len &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET)->d_len == wide_len &&
		external_matches(dbip, SEED_SOLID_NAME, &sph_wide_base),
		"shrinking revert restores wide d_len and baseline bytes");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "overwrite_sizes", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, external_matches(ro_dbip, SEED_SOLID_NAME, &sph_wide_base),
		    "reopened DB preserves restored wide sph.s bytes");
	db_close(ro_dbip);
    }

cleanup:
    bu_free_external(&sph_base);
    bu_free_external(&reg_base);
    bu_free_external(&sph_wide_base);
    close_and_delete_db(ctx, dbip, path);
}

static int
seed_region_restored(struct db_i *dbip, const struct bu_external *reg_base)
{
    struct directory *reg_dp = db_lookup(dbip, SEED_REGION_NAME, LOOKUP_QUIET);
    struct directory *sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);

    return (reg_dp != RT_DIR_NULL &&
	    reg_dp->d_flags == (RT_DIR_COMB | RT_DIR_REGION) &&
	    reg_dp->d_major_type == DB5_MAJORTYPE_BRLCAD &&
	    reg_dp->d_minor_type == ID_COMBINATION &&
	    external_matches(dbip, SEED_REGION_NAME, reg_base) &&
	    sph_dp != RT_DIR_NULL && sph_dp->d_nref == 1);
}

/*
 * wdb_export_external() overwrites dp->d_flags and type fields before
 * db_put_external() fires DB_CB_PRE_WRITE. Verify pre-image capture
 * recovers the original combination/region flags from the v5 header.
 */
static void
test_operations_wdb_flag_clobber(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *reg_dp;
    struct bu_external sph_ext = BU_EXTERNAL_INIT_ZERO, reg_base = BU_EXTERNAL_INIT_ZERO;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;
    if (!capture_external(ctx, dbip, SEED_SOLID_NAME, &sph_ext) ||
	!capture_external(ctx, dbip, SEED_REGION_NAME, &reg_base))
	goto cleanup;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		wdb_export_external(wdbp, &sph_ext, SEED_REGION_NAME, RT_DIR_SOLID, ID_ELL) == 0,
		"clobber reg.r with solid via wdb_export_external");
    reg_dp = db_lookup(dbip, SEED_REGION_NAME, LOOKUP_QUIET);
    expect_true(ctx, reg_dp != RT_DIR_NULL && reg_dp->d_flags == RT_DIR_SOLID &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		seed_region_restored(dbip, &reg_base),
		"clobbered reg.r reverts to RT_DIR_COMB | RT_DIR_REGION");

    disarm_and_verify_seed_db(ctx, &dbip, path, "wdb_flag_clobber", NULL, NULL);

cleanup:
    bu_free_external(&sph_ext);
    bu_free_external(&reg_base);
    close_and_delete_db(ctx, dbip, path);
}

static void
test_operations_delete_and_recreate(struct test_ctx *ctx)
{
    char path[MAXPATHLEN], large_attr[GROW_ATTR_BYTES + 1];
    struct db_i *dbip = DBI_NULL;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *sph_dp, *reg_dp, *dp, **tops = NULL;
    struct bu_external sph_base = BU_EXTERNAL_INIT_ZERO, reg_base = BU_EXTERNAL_INIT_ZERO;
    struct bu_attribute_value_set empty_avs;
    size_t tops_cnt, orig_len, grown_len;
    int orig_sph_flags;
    unsigned char orig_sph_major, orig_sph_minor;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;
    if (!capture_external(ctx, dbip, SEED_SOLID_NAME, &sph_base) ||
	!capture_external(ctx, dbip, SEED_REGION_NAME, &reg_base))
	goto cleanup;

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    orig_len = sph_dp->d_len;
    orig_sph_flags = sph_dp->d_flags;
    orig_sph_major = sph_dp->d_major_type;
    orig_sph_minor = sph_dp->d_minor_type;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		delete_object_full(dbip, SEED_REGION_NAME) == BRLCAD_OK &&
		delete_object_full(dbip, SEED_SOLID_NAME) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, SEED_REGION_NAME) &&
		!has_exact_dir_entry(dbip, SEED_SOLID_NAME) &&
		db_checkpoint_revert(dbip) == BRLCAD_OK,
		"full delete and revert of reg.r and sph.s succeeds");
    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    reg_dp = db_lookup(dbip, SEED_REGION_NAME, LOOKUP_QUIET);
    tops_cnt = db_ls(dbip, DB_LS_TOPS, NULL, &tops);
    expect_true(ctx, sph_dp != RT_DIR_NULL && reg_dp != RT_DIR_NULL &&
		sph_dp->d_flags == orig_sph_flags && sph_dp->d_major_type == orig_sph_major &&
		sph_dp->d_minor_type == orig_sph_minor && reg_dp->d_nref == 0 &&
		seed_region_restored(dbip, &reg_base) &&
		tops_cnt == 1 && tops != NULL && tops[0] == reg_dp &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"full delete revert restores flags, types, d_nref, and tops");
    if (tops)
	bu_free(tops, "DB_LS_TOPS array");

    expect_true(ctx, delete_object_full(dbip, SEED_REGION_NAME) == BRLCAD_OK &&
		mk_sph(wdbp, SEED_REGION_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0,
		"delete reg.r and recreate as RT_DIR_SOLID sphere");
    db_update_nref(dbip);
    reg_dp = db_lookup(dbip, SEED_REGION_NAME, LOOKUP_QUIET);
    expect_true(ctx, reg_dp != RT_DIR_NULL && reg_dp->d_flags == RT_DIR_SOLID &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		seed_region_restored(dbip, &reg_base),
		"revert restores reg.r region combination and sph.s d_nref");

    expect_true(ctx, mk_sph(wdbp, "ephem.s", SEED_SPH_CENTER, SEED_SPH_RADIUS) == 0 &&
		update_sphere_in_place(dbip, "ephem.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == BRLCAD_OK &&
		db5_update_attribute("ephem.s", "notes", "transient", dbip) == 0 &&
		delete_object_full(dbip, "ephem.s") == BRLCAD_OK &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, "ephem.s") &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"revert ephemeral create-modify-delete leaves DB clean");

    expect_true(ctx, mk_sph(wdbp, "half_del.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0,
		"create half_del.s for interrupted deletion");
    dp = db_lookup(dbip, "half_del.s", LOOKUP_QUIET);
    expect_true(ctx, dp != RT_DIR_NULL && db_delete(dbip, dp) == 0 &&
		dp->d_addr == RT_DIR_PHONY_ADDR &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, "half_del.s"),
		"revert removes half-deleted phony directory entry");

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, sph_dp != RT_DIR_NULL && db_delete(dbip, sph_dp) == 0 &&
		sph_dp->d_addr == RT_DIR_PHONY_ADDR &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		external_matches(dbip, SEED_SOLID_NAME, &sph_base) &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"revert reallocates disk storage for half-deleted sph.s");

    memset(large_attr, 'm', GROW_ATTR_BYTES);
    large_attr[GROW_ATTR_BYTES] = '\0';
    expect_true(ctx, update_sphere_in_place(dbip, SEED_SOLID_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS) == BRLCAD_OK &&
		db5_update_attribute(SEED_SOLID_NAME, "notes", large_attr, dbip) == 0,
		"3-write chain: same-size geometry write then +512 B grow");
    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    grown_len = (sph_dp != RT_DIR_NULL) ? sph_dp->d_len : 0;
    bu_avs_init_empty(&empty_avs);
    expect_true(ctx, grown_len > orig_len && sph_dp != RT_DIR_NULL &&
		db5_replace_attributes(sph_dp, &empty_avs, dbip) == 0 &&
		sph_dp->d_len < grown_len,
		"3-write chain: third write shrinks sph.s via empty AVS");
    bu_avs_free(&empty_avs);
    expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_OK &&
		external_matches(dbip, SEED_SOLID_NAME, &sph_base) &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"3-write chain revert preserves first-touch sph.s pre-image");

    disarm_and_verify_seed_db(ctx, &dbip, path, "delete_and_recreate", "ephem.s", "half_del.s");

cleanup:
    bu_free_external(&sph_base);
    bu_free_external(&reg_base);
    close_and_delete_db(ctx, dbip, path);
}

static int
seed_inmem_sphere(struct db_i *dbip, struct rt_wdb *inmem_wdbp, const char *name)
{
    struct directory *dp;

    if (mk_sph(inmem_wdbp, name, SEED_SPH_CENTER, SEED_SPH_RADIUS) != 0)
	return BRLCAD_ERROR;
    dp = db_lookup(dbip, name, LOOKUP_QUIET);
    return (dp != RT_DIR_NULL && (dp->d_flags & RT_DIR_INMEM) != 0 &&
	    dp->d_un.ptr != NULL) ? BRLCAD_OK : BRLCAD_ERROR;
}

static void
verify_inmem_wdb_overwrite_latches(struct test_ctx *ctx, struct db_i *dbip,
				   struct rt_wdb *inmem_wdbp, const char *name,
				   const char *label)
{
    struct directory *dp;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		mk_sph(inmem_wdbp, name, ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0,
		"%s: overwrite via inmem_wdbp", label);
    dp = db_lookup(dbip, name, LOOKUP_QUIET);
    expect_true(ctx, dp != RT_DIR_NULL && (dp->d_flags & RT_DIR_INMEM) != 0 &&
		verify_sphere_geom(dbip, dp, ALT_SPH_CENTER, ALT_SPH_RADIUS),
		"%s: holds updated RT_DIR_INMEM sphere geometry", label);
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY,
		"%s: db_inmem overwrite marks checkpoint dirty", label);
    expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_ERROR,
		"%s: db_inmem overwrite rejects revert", label);
    db_checkpoint_clear(dbip);
}

/*
 * Checkpoints do not snapshot pre-existing RT_DIR_INMEM buffers:
 * added scratch entries are removed on revert, while mutating,
 * deleting, or converting existing objects to RT_DIR_INMEM latches
 * BRLCAD_ERROR until db_checkpoint_clear() disarms the checkpoint.
 */
static void
test_operations_inmem_scratch_objects(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;
    struct rt_wdb *disk_wdbp = RT_WDB_NULL, *inmem_wdbp;
    struct directory *dp;

    if (open_seeded_v5_db(ctx, path, &dbip, &disk_wdbp) != BRLCAD_OK)
	return;
    inmem_wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM);
    if (!expect_true(ctx, inmem_wdbp != RT_WDB_NULL, "open INMEM wdbp"))
	goto cleanup;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		mk_sph(inmem_wdbp, "inmem_new.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0,
		"add RT_DIR_INMEM scratch object under checkpoint");
    dp = db_lookup(dbip, "inmem_new.s", LOOKUP_QUIET);
    expect_true(ctx, dp != RT_DIR_NULL && (dp->d_flags & RT_DIR_INMEM) != 0 &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, "inmem_new.s") &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN,
		"revert removes newly added RT_DIR_INMEM object");
    db_checkpoint_clear(dbip);

    expect_true(ctx, seed_inmem_sphere(dbip, inmem_wdbp, "inmem_upd.s") == BRLCAD_OK &&
		db_checkpoint(dbip) == BRLCAD_OK &&
		update_sphere_in_place(dbip, "inmem_upd.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR,
		"mutating pre-existing RT_DIR_INMEM latches BRLCAD_ERROR");
    db_checkpoint_clear(dbip);
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_UNARMED,
		"db_checkpoint_clear disarms latched inmem_upd.s checkpoint");

    expect_true(ctx, seed_inmem_sphere(dbip, inmem_wdbp, "inmem_del.s") == BRLCAD_OK &&
		db_checkpoint(dbip) == BRLCAD_OK &&
		delete_object_full(dbip, "inmem_del.s") == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR,
		"deleting pre-existing RT_DIR_INMEM latches BRLCAD_ERROR");
    db_checkpoint_clear(dbip);

    expect_true(ctx, mk_sph(disk_wdbp, "disk_victim.s", SEED_SPH_CENTER, SEED_SPH_RADIUS) == 0 &&
		db_checkpoint(dbip) == BRLCAD_OK &&
		delete_object_full(dbip, "disk_victim.s") == BRLCAD_OK &&
		mk_sph(inmem_wdbp, "disk_victim.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0,
		"delete disk_victim.s and recreate same name via inmem_wdbp");
    dp = db_lookup(dbip, "disk_victim.s", LOOKUP_QUIET);
    expect_true(ctx, dp != RT_DIR_NULL && (dp->d_flags & RT_DIR_INMEM) != 0 &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR,
		"revert refuses to overwrite colliding RT_DIR_INMEM object");
    db_checkpoint_clear(dbip);
    expect_true(ctx, delete_object_full(dbip, "disk_victim.s") == BRLCAD_OK,
		"remove scratch disk_victim.s after disarming");

    expect_true(ctx, seed_inmem_sphere(dbip, inmem_wdbp, "inmem_wdb.s") == BRLCAD_OK,
		"seed inmem_wdb.s before arming checkpoint");
    verify_inmem_wdb_overwrite_latches(ctx, dbip, inmem_wdbp, "inmem_wdb.s",
				       "seeded RT_DIR_INMEM inmem_wdb.s");
    verify_inmem_wdb_overwrite_latches(ctx, dbip, inmem_wdbp, SEED_SOLID_NAME,
				       "pre-existing disk sph.s");

    disarm_and_verify_seed_db(ctx, &dbip, path, "inmem_scratch_objects",
			      "disk_victim.s", "inmem_new.s");

cleanup:
    close_and_delete_db(ctx, dbip, path);
}

static void
test_naming_single_and_interrupted_rename(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;
    struct directory *sph_dp;

    if (open_seeded_v5_db(ctx, path, &dbip, NULL) != BRLCAD_OK)
	return;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		rename_object_full(dbip, SEED_SOLID_NAME, "sph_moved.s") == BRLCAD_OK &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, "sph_moved.s") &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"full rename sph.s -> sph_moved.s reverts in memory");
    disarm_and_verify_seed_db(ctx, &dbip, path, "full rename", "sph_moved.s", NULL);

    /*
     * Interrupted mid-rename before rt_db_put_internal(): the dir
     * entry holds the new name in memory while its disk slot still
     * holds the old v5 name; revert must free that slot cleanly.
     */
    dbip = open_existing_db(path, DB_OPEN_READWRITE);
    if (expect_true(ctx, dbip != DBI_NULL, "reopen RW for mid-rename")) {
	sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
	expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK && sph_dp != RT_DIR_NULL &&
		    db_rename(dbip, sph_dp, "sph_half.s") == 0 &&
		    db_checkpoint_revert(dbip) == BRLCAD_OK &&
		    !has_exact_dir_entry(dbip, "sph_half.s") &&
		    verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		    "interrupted db_rename reverts sph.s in memory");
	disarm_and_verify_seed_db(ctx, &dbip, path, "interrupted rename", "sph_half.s", NULL);
    }
    close_and_delete_db(ctx, dbip, path);
}

static int
swap_pair_restored(struct db_i *dbip)
{
    return (!has_exact_dir_entry(dbip, "swap_tmp.s") &&
	    verify_sphere(dbip, "swap_a.s", SEED_SPH_CENTER, SEED_SPH_RADIUS) &&
	    verify_sphere(dbip, "swap_b.s", ALT_SPH_CENTER, ALT_SPH_RADIUS));
}

static void
verify_swap_reopen(struct test_ctx *ctx, struct db_i **dbip, const char *path,
		   const char *label)
{
    struct db_i *ro_dbip = reopen_verified_readonly_db(ctx, dbip, path, label, NULL);

    if (ro_dbip == DBI_NULL)
	return;
    expect_true(ctx, db_ls(ro_dbip, DB_LS_PRIM | DB_LS_COMB, NULL, NULL) == (SEED_GEOM_COUNT + 2) &&
		swap_pair_restored(ro_dbip),
		"%s: swap_a.s and swap_b.s restored on disk", label);
    db_close(ro_dbip);
}

static void
test_naming_chained_and_swap_renames(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;
    struct rt_wdb *wdbp = RT_WDB_NULL;

    if (open_seeded_v5_db(ctx, path, &dbip, NULL) != BRLCAD_OK)
	return;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		rename_object_full(dbip, SEED_SOLID_NAME, "chain1.s") == BRLCAD_OK &&
		rename_object_full(dbip, "chain1.s", "chain2.s") == BRLCAD_OK &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, "chain1.s") &&
		!has_exact_dir_entry(dbip, "chain2.s") &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"chained rename sph.s -> chain1.s -> chain2.s reverts");
    disarm_and_verify_seed_db(ctx, &dbip, path, "chained rename", "chain1.s", "chain2.s");

    dbip = open_existing_db(path, DB_OPEN_READWRITE);
    wdbp = (dbip != DBI_NULL) ? wdb_dbopen(dbip, RT_WDB_TYPE_DB_DISK) : RT_WDB_NULL;
    if (dbip == DBI_NULL || wdbp == RT_WDB_NULL ||
	mk_sph(wdbp, "swap_a.s", SEED_SPH_CENTER, SEED_SPH_RADIUS) != 0 ||
	mk_sph(wdbp, "swap_b.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) != 0) {
	expect_true(ctx, 0, "seed swap_a.s and swap_b.s");
	close_and_delete_db(ctx, dbip, path);
	return;
    }

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		rename_object_full(dbip, "swap_a.s", "swap_tmp.s") == BRLCAD_OK &&
		rename_object_full(dbip, "swap_b.s", "swap_a.s") == BRLCAD_OK &&
		rename_object_full(dbip, "swap_tmp.s", "swap_b.s") == BRLCAD_OK &&
		verify_sphere(dbip, "swap_a.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) &&
		verify_sphere(dbip, "swap_b.s", SEED_SPH_CENTER, SEED_SPH_RADIUS) &&
		db_checkpoint_revert(dbip) == BRLCAD_OK && swap_pair_restored(dbip),
		"completed 3-step swap exchanges and reverts swap pair");
    verify_swap_reopen(ctx, &dbip, path, "3-step swap");

    dbip = open_existing_db(path, DB_OPEN_READWRITE);
    if (expect_true(ctx, dbip != DBI_NULL, "reopen RW for 2-step mid-swap")) {
	expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		    rename_object_full(dbip, "swap_a.s", "swap_tmp.s") == BRLCAD_OK &&
		    rename_object_full(dbip, "swap_b.s", "swap_a.s") == BRLCAD_OK &&
		    db_checkpoint_revert(dbip) == BRLCAD_OK && swap_pair_restored(dbip),
		    "interrupted 2-step mid-swap reverts swap pair");
	verify_swap_reopen(ctx, &dbip, path, "2-step mid-swap");
    }
    close_and_delete_db(ctx, dbip, path);
}

static void
fill_repeated_name(char *buf, size_t len, char fill_ch)
{
    memset(buf, fill_ch, len);
    buf[len] = '\0';
}

enum {
    INLINE_NAME_MAX = sizeof(((struct directory *)0)->d_shortname) - 1,
    WIDE_V5_NAME_LEN = 300
};

static int
verify_boundary_sphere(struct db_i *dbip, const char *name, size_t expected_len,
		       const point_t center, fastf_t radius)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);
    int expect_inline = (expected_len <= INLINE_NAME_MAX);

    if (dp == RT_DIR_NULL || strlen(dp->d_namep) != expected_len ||
	!BU_STR_EQUAL(dp->d_namep, name) ||
	((dp->d_namep == dp->d_shortname) != expect_inline))
	return 0;
    return verify_sphere(dbip, name, center, radius);
}

static int
boundary_set_intact(struct db_i *dbip, const char names[][WIDE_V5_NAME_LEN + 1],
		    const size_t *lens, size_t count)
{
    size_t i;

    for (i = 0; i < count; i++) {
	if (!verify_boundary_sphere(dbip, names[i], lens[i], SEED_SPH_CENTER, SEED_SPH_RADIUS))
	    return 0;
    }
    return 1;
}

static void
test_naming_length_boundaries(struct test_ctx *ctx)
{
    enum {
	HEAP_NAME_MIN = sizeof(((struct directory *)0)->d_shortname),
	BOUNDARY_COUNT = 4
    };
    static const size_t BOUNDARY_LENS[BOUNDARY_COUNT] = {
	1, INLINE_NAME_MAX, HEAP_NAME_MIN, WIDE_V5_NAME_LEN
    };
    static const char BOUNDARY_CHARS[BOUNDARY_COUNT] = {'a', 's', 'h', 'w'};
    char names[BOUNDARY_COUNT][WIDE_V5_NAME_LEN + 1];
    char ren_16[HEAP_NAME_MIN + 1], ren_300[WIDE_V5_NAME_LEN + 1], ren_1[2], path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    size_t i;
    int all_ok = 1;

    for (i = 0; i < BOUNDARY_COUNT; i++)
	fill_repeated_name(names[i], BOUNDARY_LENS[i], BOUNDARY_CHARS[i]);
    fill_repeated_name(ren_16, HEAP_NAME_MIN, 'q');
    fill_repeated_name(ren_300, WIDE_V5_NAME_LEN, 'r');
    fill_repeated_name(ren_1, 1, 'z');

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;

    for (i = 0; i < BOUNDARY_COUNT; i++) {
	if (mk_sph(wdbp, names[i], SEED_SPH_CENTER, SEED_SPH_RADIUS) != 0)
	    all_ok = 0;
    }
    expect_true(ctx, all_ok &&
		boundary_set_intact(dbip, names, BOUNDARY_LENS, BOUNDARY_COUNT) &&
		db_checkpoint(dbip) == BRLCAD_OK,
		"seed 1-, 15-, 16-, and 300-char spheres and arm checkpoint");

    all_ok = 1;
    for (i = 0; i < BOUNDARY_COUNT; i++) {
	if (update_sphere_in_place(dbip, names[i], ALT_SPH_CENTER, ALT_SPH_RADIUS) != BRLCAD_OK)
	    all_ok = 0;
    }
    expect_true(ctx, all_ok && db_checkpoint_revert(dbip) == BRLCAD_OK &&
		boundary_set_intact(dbip, names, BOUNDARY_LENS, BOUNDARY_COUNT),
		"modify and revert restores all boundary-named spheres");

    expect_true(ctx, rename_object_full(dbip, names[1], ren_16) == BRLCAD_OK &&
		verify_boundary_sphere(dbip, ren_16, HEAP_NAME_MIN, SEED_SPH_CENTER, SEED_SPH_RADIUS) &&
		rename_object_full(dbip, ren_16, ren_300) == BRLCAD_OK &&
		verify_boundary_sphere(dbip, ren_300, WIDE_V5_NAME_LEN, SEED_SPH_CENTER, SEED_SPH_RADIUS) &&
		rename_object_full(dbip, ren_300, ren_1) == BRLCAD_OK &&
		verify_boundary_sphere(dbip, ren_1, 1, SEED_SPH_CENTER, SEED_SPH_RADIUS) &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, ren_16) && !has_exact_dir_entry(dbip, ren_300) &&
		!has_exact_dir_entry(dbip, ren_1) &&
		boundary_set_intact(dbip, names, BOUNDARY_LENS, BOUNDARY_COUNT),
		"chained 15 -> 16 -> 300 -> 1 rename reverts inline name");

    all_ok = 1;
    for (i = 0; i < BOUNDARY_COUNT; i++) {
	if (delete_object_full(dbip, names[i]) != BRLCAD_OK)
	    all_ok = 0;
    }
    expect_true(ctx, all_ok && db_checkpoint_revert(dbip) == BRLCAD_OK &&
		boundary_set_intact(dbip, names, BOUNDARY_LENS, BOUNDARY_COUNT),
		"delete and revert restores all boundary-named spheres");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "length_boundaries", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx,
		    db_ls(ro_dbip, DB_LS_PRIM | DB_LS_COMB, NULL, NULL) == (SEED_GEOM_COUNT + BOUNDARY_COUNT) &&
		    !has_exact_dir_entry(ro_dbip, ren_16) &&
		    !has_exact_dir_entry(ro_dbip, ren_300) &&
		    !has_exact_dir_entry(ro_dbip, ren_1) &&
		    boundary_set_intact(ro_dbip, names, BOUNDARY_LENS, BOUNDARY_COUNT),
		    "reopened DB preserves all boundary-length spheres");
	db_close(ro_dbip);
    }
    close_and_delete_db(ctx, dbip, path);
}

/*
 * RT_WDB_TYPE_DB_DISK calls db_lookup() first, which resolves
 * "reg.r/sph.s" to member "sph.s"; APPEND_ONLY calls db_diradd()
 * directly so literal slash-named objects can be seeded for testing.
 */
static void
test_naming_slash_delimited_names(struct test_ctx *ctx)
{
    static const char SLASH_OBJ_NAME[] = SEED_REGION_NAME "/" SEED_SOLID_NAME;
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *append_wdbp;
    struct bu_external slash_base = BU_EXTERNAL_INIT_ZERO, reg_base = BU_EXTERNAL_INIT_ZERO;

    if (open_seeded_v5_db(ctx, path, &dbip, NULL) == BRLCAD_OK) {
	append_wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_DISK_APPEND_ONLY);
	expect_true(ctx, append_wdbp != RT_WDB_NULL && db_checkpoint(dbip) == BRLCAD_OK &&
		    mk_sph(append_wdbp, SLASH_OBJ_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0 &&
		    has_exact_dir_entry(dbip, SLASH_OBJ_NAME) &&
		    delete_object_full(dbip, SLASH_OBJ_NAME) == BRLCAD_OK,
		    "create and delete literal reg.r/sph.s under checkpoint");
	expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_OK &&
		    !has_exact_dir_entry(dbip, SLASH_OBJ_NAME) &&
		    verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		    "revert removes transient reg.r/sph.s and keeps sph.s");
	disarm_and_verify_seed_db(ctx, &dbip, path, "slash create+delete", SLASH_OBJ_NAME, NULL);
	close_and_delete_db(ctx, dbip, path);
    }

    /*
     * Seed "reg.r/sph.s" once and test first-touch capture when
     * "reg.r" and "sph.s" already exist in the checkpoint delta
     * before testing delete+revert of seeded "reg.r/sph.s".
     */
    if (open_seeded_v5_db(ctx, path, &dbip, NULL) != BRLCAD_OK)
	return;
    append_wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_DISK_APPEND_ONLY);
    if (append_wdbp == RT_WDB_NULL ||
	mk_sph(append_wdbp, SLASH_OBJ_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS) != 0 ||
	!capture_external(ctx, dbip, SLASH_OBJ_NAME, &slash_base) ||
	!capture_external(ctx, dbip, SEED_REGION_NAME, &reg_base)) {
	expect_true(ctx, 0, "seed literal reg.r/sph.s fixture");
	goto cleanup;
    }

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		db5_update_attribute(SEED_REGION_NAME, "notes", "in_delta", dbip) == 0 &&
		update_sphere_in_place(dbip, SEED_SOLID_NAME, THIRD_SPH_CENTER, THIRD_SPH_RADIUS) == BRLCAD_OK &&
		update_sphere_in_place(dbip, SLASH_OBJ_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS) == BRLCAD_OK,
		"mutate reg.r and sph.s before mutating reg.r/sph.s");
    expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_OK &&
		external_matches(dbip, SEED_REGION_NAME, &reg_base) &&
		external_matches(dbip, SLASH_OBJ_NAME, &slash_base) &&
		verify_sphere(dbip, SLASH_OBJ_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS) &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"revert restores reg.r, sph.s, and reg.r/sph.s");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "slash first-touch", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, external_matches(ro_dbip, SLASH_OBJ_NAME, &slash_base) &&
		    verify_sphere(ro_dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		    "reopen confirms clean slash first-touch revert");
	db_close(ro_dbip);
    }

    dbip = open_existing_db(path, DB_OPEN_READWRITE);
    if (!expect_true(ctx, dbip != DBI_NULL, "reopen RW for slash delete"))
	goto cleanup;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		delete_object_full(dbip, SLASH_OBJ_NAME) == BRLCAD_OK &&
		!has_exact_dir_entry(dbip, SLASH_OBJ_NAME),
		"delete seeded literal reg.r/sph.s under checkpoint");
    expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_OK &&
		has_exact_dir_entry(dbip, SLASH_OBJ_NAME) &&
		external_matches(dbip, SLASH_OBJ_NAME, &slash_base) &&
		verify_sphere(dbip, SLASH_OBJ_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS) &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"revert restores reg.r/sph.s without clobbering sph.s");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "slash delete+revert", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, db_ls(ro_dbip, DB_LS_PRIM | DB_LS_COMB, NULL, NULL) == (SEED_GEOM_COUNT + 1) &&
		    has_exact_dir_entry(ro_dbip, SLASH_OBJ_NAME) &&
		    verify_sphere(ro_dbip, SLASH_OBJ_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS) &&
		    verify_sphere(ro_dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		    "reopen preserves both reg.r/sph.s and sph.s");
	db_close(ro_dbip);
    }

cleanup:
    bu_free_external(&slash_base);
    bu_free_external(&reg_base);
    close_and_delete_db(ctx, dbip, path);
}

static int
resolves_instance_path(const struct db_i *dbip, const char *path_str, int expected_inst)
{
    struct db_full_path fp;
    int rc = db_string_to_path(&fp, dbip, path_str);
    int ok = (rc == 0 && DB_FULL_PATH_LEN(&fp) == 2 &&
	      DB_FULL_PATH_GET_COMB_INST(&fp, 1) == expected_inst);

    db_free_full_path(&fp);
    return ok;
}

static void
test_naming_instance_specifiers(struct test_ctx *ctx)
{
    static const char INSTANCE_SPEC_ENV[] = "LIBRT_USE_COMB_INSTANCE_SPECIFIERS";
    char path[MAXPATHLEN] = {0};
    struct db_i *probe, *dbip = DBI_NULL;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *sph_dp;
    struct bu_external sph_base = BU_EXTERNAL_INIT_ZERO, reg_base = BU_EXTERNAL_INIT_ZERO;
    struct wmember wm;
    mat_t inst_mat;
    int prev_enabled = 0, env_changed = 0, comb_ok;

    probe = db_open_inmem();
    if (probe != DBI_NULL) {
	prev_enabled = db_uses_instance_specifiers(probe);
	db_close(probe);
    }
    if (!expect_true(ctx, bu_setenv(INSTANCE_SPEC_ENV, "1", 1) == 0,
		     "enable LIBRT_USE_COMB_INSTANCE_SPECIFIERS=1"))
	return;
    env_changed = 1;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK ||
	!expect_true(ctx, db_uses_instance_specifiers(dbip) == 1,
		     "opened DB reports db_uses_instance_specifiers == 1"))
	goto cleanup;

    MAT_IDN(inst_mat);
    MAT_DELTAS(inst_mat, 25.0, 0.0, 0.0);
    BU_LIST_INIT(&wm.l);
    comb_ok = (mk_addmember(SEED_SOLID_NAME, &wm.l, NULL, WMOP_UNION) != NULL &&
	       mk_addmember(SEED_SOLID_NAME, &wm.l, inst_mat, WMOP_UNION) != NULL &&
	       mk_lcomb(wdbp, SEED_REGION_NAME, &wm, 1, NULL, NULL, NULL, 0) == 0);
    mk_freemembers(&wm.l);
    db_update_nref(dbip);

    if (!expect_true(ctx, comb_ok && resolves_instance_path(dbip, "reg.r/sph.s@1", 1),
		     "seed two sph.s instances so reg.r/sph.s@1 resolves") ||
	!capture_external(ctx, dbip, SEED_SOLID_NAME, &sph_base) ||
	!capture_external(ctx, dbip, SEED_REGION_NAME, &reg_base))
	goto cleanup;

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK,
		"arm checkpoint with instance specifiers enabled");

    BU_LIST_INIT(&wm.l);
    comb_ok = (update_sphere_in_place(dbip, SEED_SOLID_NAME, ALT_SPH_CENTER, ALT_SPH_RADIUS) == BRLCAD_OK &&
	       mk_sph(wdbp, "inst_extra.s", THIRD_SPH_CENTER, THIRD_SPH_RADIUS) == 0 &&
	       mk_addmember(SEED_SOLID_NAME, &wm.l, NULL, WMOP_UNION) != NULL &&
	       mk_addmember("inst_extra.s", &wm.l, NULL, WMOP_UNION) != NULL &&
	       mk_lcomb(wdbp, SEED_REGION_NAME, &wm, 1, NULL, NULL, NULL, 0) == 0);
    mk_freemembers(&wm.l);
    db_update_nref(dbip);
    expect_true(ctx, comb_ok && db_checkpoint_revert(dbip) == BRLCAD_OK,
		"mutate and revert comb and solid with instance specifiers");

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, db_uses_instance_specifiers(dbip) == 1 &&
		!has_exact_dir_entry(dbip, "inst_extra.s") &&
		external_matches(dbip, SEED_REGION_NAME, &reg_base) &&
		external_matches(dbip, SEED_SOLID_NAME, &sph_base) &&
		sph_dp != RT_DIR_NULL && sph_dp->d_nref == 2 &&
		resolves_instance_path(dbip, "reg.r/sph.s@1", 1) &&
		verify_sphere(dbip, SEED_SOLID_NAME, SEED_SPH_CENTER, SEED_SPH_RADIUS),
		"revert restores reg.r/sph.s@1, solid, d_nref, and mode");

    disarm_and_verify_seed_db(ctx, &dbip, path, "instance_specifiers", "inst_extra.s", NULL);

cleanup:
    if (env_changed) {
	expect_true(ctx, bu_setenv(INSTANCE_SPEC_ENV, prev_enabled ? "1" : "0", 1) == 0,
		    "restore LIBRT_USE_COMB_INSTANCE_SPECIFIERS environment");
	probe = db_open_inmem();
	if (probe != DBI_NULL) {
	    expect_true(ctx, db_uses_instance_specifiers(probe) == prev_enabled,
			"new handles reflect restored instance-specifier env");
	    db_close(probe);
	}
    }
    bu_free_external(&sph_base);
    bu_free_external(&reg_base);
    close_and_delete_db(ctx, dbip, path);
}


static int
create_attr_only_object(struct db_i *dbip, const char *name, const char *key, const char *val)
{
    struct bu_attribute_value_set avs;
    struct bu_external attr = BU_EXTERNAL_INIT_ZERO, obj = BU_EXTERNAL_INIT_ZERO;
    const struct bu_external *attrp = NULL;
    struct directory *dp;
    int put_rc;

    if (key != NULL) {
	bu_avs_init(&avs, 2, "create_attr_only_object");
	bu_avs_add(&avs, key, val ? val : "");
	db5_export_attributes(&attr, &avs);
	bu_avs_free(&avs);
	attrp = &attr;
    }
    db5_export_object3(&obj, DB5HDR_HFLAGS_DLI_APPLICATION_DATA_OBJECT,
		       name, 0, attrp, NULL, DB5_MAJORTYPE_ATTRIBUTE_ONLY,
		       DB5_MINORTYPE_RESERVED, DB5_ZZZ_UNCOMPRESSED, DB5_ZZZ_UNCOMPRESSED);
    bu_free_external(&attr);

    dp = db_diradd5(dbip, name, RT_DIR_PHONY_ADDR, DB5_MAJORTYPE_ATTRIBUTE_ONLY,
		    DB5_MINORTYPE_RESERVED, 0, 0, NULL);
    if (dp == RT_DIR_NULL) {
	bu_free_external(&obj);
	return BRLCAD_ERROR;
    }
    put_rc = db_put_external(&obj, dp, dbip);
    bu_free_external(&obj);
    return (put_rc == 0) ? BRLCAD_OK : BRLCAD_ERROR;
}

static int
verify_attr_only_state(struct db_i *dbip, const char *name, int expect_attrs,
		       const char *key, const char *val, const struct bu_external *expected)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);
    struct bu_external ext = BU_EXTERNAL_INIT_ZERO;
    struct db5_raw_internal raw;
    struct bu_attribute_value_set avs;
    const char *actual_val;
    int ok = 0;

    if (dp == RT_DIR_NULL || dp->d_flags != 0 ||
	dp->d_major_type != DB5_MAJORTYPE_ATTRIBUTE_ONLY ||
	dp->d_minor_type != DB5_MINORTYPE_RESERVED ||
	!external_matches(dbip, name, expected) || db_get_external(&ext, dp, dbip) < 0)
	return 0;

    if (db5_get_raw_internal_ptr(&raw, ext.ext_buf) != NULL &&
	((raw.a_present != 0) == (expect_attrs != 0)) && raw.b_present == 0) {
	if (!expect_attrs) {
	    ok = 1;
	} else if (db5_get_attributes(dbip, &avs, dp) == 0) {
	    actual_val = bu_avs_get(&avs, key);
	    ok = (avs.count == 1 && actual_val != NULL && BU_STR_EQUAL(actual_val, val));
	    bu_avs_free(&avs);
	}
    }
    bu_free_external(&ext);
    return ok;
}

static void
test_metadata_attribute_only_objects(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct bu_external kv_base = BU_EXTERNAL_INIT_ZERO, empty_base = BU_EXTERNAL_INIT_ZERO;

    if (open_seeded_v5_db(ctx, path, &dbip, NULL) != BRLCAD_OK)
	return;
    if (create_attr_only_object(dbip, "meta_kv", "k0", "v0") != BRLCAD_OK ||
	create_attr_only_object(dbip, "meta_empty", NULL, NULL) != BRLCAD_OK ||
	!capture_external(ctx, dbip, "meta_kv", &kv_base) ||
	!capture_external(ctx, dbip, "meta_empty", &empty_base)) {
	expect_true(ctx, 0, "seed non-empty and 0-attribute user objects");
	goto cleanup;
    }

    expect_true(ctx, verify_attr_only_state(dbip, "meta_kv", 1, "k0", "v0", &kv_base) &&
		verify_attr_only_state(dbip, "meta_empty", 0, NULL, NULL, &empty_base) &&
		db_checkpoint(dbip) == BRLCAD_OK,
		"seed attribute-only baselines and arm checkpoint");

    expect_true(ctx, db5_update_attribute("meta_kv", "k0", "mutated", dbip) == 0 &&
		db5_update_attribute("meta_kv", "extra", "1", dbip) == 0 &&
		db5_update_attribute("meta_empty", "added", "yes", dbip) == 0 &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		verify_attr_only_state(dbip, "meta_kv", 1, "k0", "v0", &kv_base) &&
		verify_attr_only_state(dbip, "meta_empty", 0, NULL, NULL, &empty_base),
		"mutate and revert restores meta_kv and a_present==0 meta_empty");

    expect_true(ctx, delete_object_full(dbip, "meta_kv") == BRLCAD_OK &&
		delete_object_full(dbip, "meta_empty") == BRLCAD_OK &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		verify_attr_only_state(dbip, "meta_kv", 1, "k0", "v0", &kv_base) &&
		verify_attr_only_state(dbip, "meta_empty", 0, NULL, NULL, &empty_base),
		"delete and revert restores user attribute-only objects");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "attribute_only_objects", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, verify_attr_only_state(ro_dbip, "meta_kv", 1, "k0", "v0", &kv_base) &&
		    verify_attr_only_state(ro_dbip, "meta_empty", 0, NULL, NULL, &empty_base),
		    "reopened DB preserves both user attribute-only objects");
	db_close(ro_dbip);
    }

cleanup:
    bu_free_external(&kv_base);
    bu_free_external(&empty_base);
    close_and_delete_db(ctx, dbip, path);
}

static int
verify_empty_comb(struct db_i *dbip, const char *name, int expect_region,
		  const struct bu_external *expected)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);
    struct rt_db_internal intern;
    const struct rt_comb_internal *comb;
    int expect_flags = expect_region ? (RT_DIR_COMB | RT_DIR_REGION) : RT_DIR_COMB;
    int id, ok;

    if (dp == RT_DIR_NULL || dp->d_flags != expect_flags ||
	dp->d_major_type != DB5_MAJORTYPE_BRLCAD || dp->d_minor_type != ID_COMBINATION ||
	!external_matches(dbip, name, expected))
	return 0;

    id = rt_db_get_internal(&intern, dp, dbip, NULL);
    if (id != ID_COMBINATION) {
	if (id >= 0)
	    rt_db_free_internal(&intern);
	return 0;
    }
    comb = (const struct rt_comb_internal *)intern.idb_ptr;
    ok = (comb->tree == NULL && ((comb->region_flag != 0) == (expect_region != 0)));
    rt_db_free_internal(&intern);
    return ok;
}

static int
make_empty_comb(struct rt_wdb *wdbp, const char *comb_name, int is_region)
{
    struct wmember wm;

    BU_LIST_INIT(&wm.l);
    return (mk_lcomb(wdbp, comb_name, &wm, is_region, NULL, NULL, NULL, 0) == 0)
	? BRLCAD_OK : BRLCAD_ERROR;
}

static void
test_metadata_empty_combinations(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *empty_r_dp, *sph_dp;
    struct bu_external empty_c_base = BU_EXTERNAL_INIT_ZERO, empty_r_base = BU_EXTERNAL_INIT_ZERO;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;
    if (make_empty_comb(wdbp, "empty.c", 0) != BRLCAD_OK ||
	make_empty_comb(wdbp, "empty.r", 1) != BRLCAD_OK ||
	!capture_external(ctx, dbip, "empty.c", &empty_c_base) ||
	!capture_external(ctx, dbip, "empty.r", &empty_r_base)) {
	expect_true(ctx, 0, "seed empty.c and empty.r baselines");
	goto cleanup;
    }
    db_update_nref(dbip);

    expect_true(ctx, verify_empty_comb(dbip, "empty.c", 0, &empty_c_base) &&
		verify_empty_comb(dbip, "empty.r", 1, &empty_r_base) &&
		db_checkpoint(dbip) == BRLCAD_OK,
		"seed empty.c and empty.r with tree == NULL and arm");

    expect_true(ctx, mk_comb1(wdbp, "empty.c", SEED_SOLID_NAME, 0) == 0 &&
		make_empty_comb(wdbp, "empty.r", 0) == BRLCAD_OK,
		"populate empty.c with sph.s and strip region flag on empty.r");
    db_update_nref(dbip);

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    empty_r_dp = db_lookup(dbip, "empty.r", LOOKUP_QUIET);
    expect_true(ctx, sph_dp != RT_DIR_NULL && sph_dp->d_nref == 2 &&
		empty_r_dp != RT_DIR_NULL && (empty_r_dp->d_flags & RT_DIR_REGION) == 0 &&
		db_checkpoint_revert(dbip) == BRLCAD_OK,
		"mutations update d_nref/flags and revert cleanly");

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, verify_empty_comb(dbip, "empty.c", 0, &empty_c_base) &&
		verify_empty_comb(dbip, "empty.r", 1, &empty_r_base) &&
		sph_dp != RT_DIR_NULL && sph_dp->d_nref == 1,
		"revert restores empty trees, region flag, and d_nref == 1");

    expect_true(ctx, delete_object_full(dbip, "empty.c") == BRLCAD_OK &&
		delete_object_full(dbip, "empty.r") == BRLCAD_OK &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		verify_empty_comb(dbip, "empty.c", 0, &empty_c_base) &&
		verify_empty_comb(dbip, "empty.r", 1, &empty_r_base),
		"delete and revert restores both empty.c and empty.r");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "empty_combinations", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, verify_empty_comb(ro_dbip, "empty.c", 0, &empty_c_base) &&
		    verify_empty_comb(ro_dbip, "empty.r", 1, &empty_r_base),
		    "reopened DB preserves empty.c and empty.r");
	db_close(ro_dbip);
    }

cleanup:
    bu_free_external(&empty_c_base);
    bu_free_external(&empty_r_base);
    close_and_delete_db(ctx, dbip, path);
}

static int
verify_binunif_meta(struct db_i *dbip, const char *name, int expect_body_present,
		    const struct bu_external *expected)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);
    struct bu_external ext = BU_EXTERNAL_INIT_ZERO;
    struct db5_raw_internal raw;
    int ok = 0;

    if (dp == RT_DIR_NULL || dp->d_flags != RT_DIR_NON_GEOM ||
	dp->d_major_type != DB5_MAJORTYPE_BINARY_UNIF ||
	dp->d_minor_type != DB5_MINORTYPE_BINU_8BITINT_U ||
	!external_matches(dbip, name, expected) || db_get_external(&ext, dp, dbip) < 0)
	return 0;

    if (db5_get_raw_internal_ptr(&raw, ext.ext_buf) != NULL)
	ok = ((raw.b_present != 0) == (expect_body_present != 0));
    bu_free_external(&ext);
    return ok;
}

static void
test_metadata_binary_uniform_objects(struct test_ctx *ctx)
{
    enum { U8_COUNT = 4, U16_COUNT = 4 };
    static const uint8_t SEED_U8[U8_COUNT] = {0x10, 0x20, 0x30, 0x40};
    static const uint8_t MUT_U8[U8_COUNT] = {0xAA, 0xBB, 0xCC, 0xDD};
    static const uint16_t MUT_U16[U16_COUNT] = {1000, 2000, 3000, 4000};
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct bu_external zero_obj = BU_EXTERNAL_INIT_ZERO;
    struct bu_external zero_base = BU_EXTERNAL_INIT_ZERO, u8_base = BU_EXTERNAL_INIT_ZERO;
    int zero_rc;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;

    /* Export 0-body binunif directly; mk_binunif rejects 0 count. */
    db5_export_object3(&zero_obj, DB5HDR_HFLAGS_DLI_APPLICATION_DATA_OBJECT,
		       "bin_zero", 0, NULL, NULL, DB5_MAJORTYPE_BINARY_UNIF,
		       DB5_MINORTYPE_BINU_8BITINT_U, DB5_ZZZ_UNCOMPRESSED, DB5_ZZZ_UNCOMPRESSED);
    zero_rc = wdb_export_external(wdbp, &zero_obj, "bin_zero", RT_DIR_NON_GEOM,
				  DB5_MINORTYPE_BINU_8BITINT_U);
    bu_free_external(&zero_obj);

    if (zero_rc != 0 || mk_binunif(wdbp, "bin_u8", SEED_U8, WDB_BINUNIF_UINT8, U8_COUNT) != 0 ||
	!capture_external(ctx, dbip, "bin_zero", &zero_base) ||
	!capture_external(ctx, dbip, "bin_u8", &u8_base)) {
	expect_true(ctx, 0, "seed 0-body bin_zero and 4-byte bin_u8");
	goto cleanup;
    }

    expect_true(ctx, verify_binunif_meta(dbip, "bin_zero", 0, &zero_base) &&
		verify_binunif_meta(dbip, "bin_u8", 1, &u8_base) &&
		db_checkpoint(dbip) == BRLCAD_OK,
		"seed bin_zero (b_present==0) and bin_u8 and arm checkpoint");

    expect_true(ctx, mk_binunif(wdbp, "bin_zero", MUT_U8, WDB_BINUNIF_UINT8, U8_COUNT) == 0 &&
		mk_binunif(wdbp, "bin_u8", MUT_U16, WDB_BINUNIF_UINT16, U16_COUNT) == 0 &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		verify_binunif_meta(dbip, "bin_zero", 0, &zero_base) &&
		verify_binunif_meta(dbip, "bin_u8", 1, &u8_base),
		"overwrite and revert restores bin_zero and bin_u8 metadata");

    expect_true(ctx, delete_object_full(dbip, "bin_zero") == BRLCAD_OK &&
		delete_object_full(dbip, "bin_u8") == BRLCAD_OK &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		verify_binunif_meta(dbip, "bin_zero", 0, &zero_base) &&
		verify_binunif_meta(dbip, "bin_u8", 1, &u8_base),
		"delete and revert restores bin_zero and bin_u8");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "binary_uniform_objects", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, verify_binunif_meta(ro_dbip, "bin_zero", 0, &zero_base) &&
		    verify_binunif_meta(ro_dbip, "bin_u8", 1, &u8_base),
		    "reopened DB preserves bin_zero and bin_u8");
	db_close(ro_dbip);
    }

cleanup:
    bu_free_external(&zero_base);
    bu_free_external(&u8_base);
    close_and_delete_db(ctx, dbip, path);
}

static int
set_object_hidden(struct db_i *dbip, const char *name, int hidden)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);
    struct bu_external ext = BU_EXTERNAL_INIT_ZERO, out = BU_EXTERNAL_INIT_ZERO;
    struct db5_raw_internal raw;
    int put_rc;

    if (dp == RT_DIR_NULL || db_get_external(&ext, dp, dbip) < 0)
	return BRLCAD_ERROR;
    if (db5_get_raw_internal_ptr(&raw, ext.ext_buf) == NULL) {
	bu_free_external(&ext);
	return BRLCAD_ERROR;
    }

    db5_export_object3(&out, DB5HDR_HFLAGS_DLI_APPLICATION_DATA_OBJECT,
		       dp->d_namep, hidden ? DB5HDR_HFLAGS_HIDDEN_OBJECT : 0,
		       raw.a_present ? &raw.attributes : NULL,
		       raw.b_present ? &raw.body : NULL,
		       raw.major_type, raw.minor_type, raw.a_zzz, raw.b_zzz);
    bu_free_external(&ext);
    put_rc = db_put_external(&out, dp, dbip);
    bu_free_external(&out);
    if (put_rc != 0)
	return BRLCAD_ERROR;
    dp->d_flags = hidden ? (dp->d_flags | RT_DIR_HIDDEN) : (dp->d_flags & ~RT_DIR_HIDDEN);
    return BRLCAD_OK;
}

static int
has_hidden_state(struct db_i *dbip, const char *name, int expect_hidden)
{
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);
    struct bu_external ext = BU_EXTERNAL_INIT_ZERO;
    struct db5_raw_internal raw;
    int ok = 0;

    if (dp == RT_DIR_NULL ||
	(((dp->d_flags & RT_DIR_HIDDEN) != 0) != (expect_hidden != 0)) ||
	db_get_external(&ext, dp, dbip) < 0)
	return 0;
    if (db5_get_raw_internal_ptr(&raw, ext.ext_buf) != NULL)
	ok = ((raw.h_name_hidden != 0) == (expect_hidden != 0));
    bu_free_external(&ext);
    return ok;
}

static int
is_phony_ell(const struct directory *dp)
{
    return (dp != RT_DIR_NULL && dp->d_addr == RT_DIR_PHONY_ADDR &&
	    dp->d_flags == RT_DIR_SOLID && dp->d_major_type == DB5_MAJORTYPE_BRLCAD &&
	    dp->d_minor_type == DB5_MINORTYPE_BRLCAD_ELL && dp->d_len == 0);
}

static void
test_metadata_hidden_and_phony_flags(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *phony_dp;
    unsigned char sph_minor = DB5_MINORTYPE_BRLCAD_ELL;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;
    if (mk_sph(wdbp, "secret.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) != 0 ||
	set_object_hidden(dbip, "secret.s", 1) != BRLCAD_OK) {
	expect_true(ctx, 0, "seed hidden secret.s before checkpoint");
	close_and_delete_db(ctx, dbip, path);
	return;
    }

    phony_dp = db_diradd(dbip, "pre_phony.s", RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, (void *)&sph_minor);
    expect_true(ctx, is_phony_ell(phony_dp) && has_hidden_state(dbip, SEED_SOLID_NAME, 0) &&
		has_hidden_state(dbip, "secret.s", 1) && db_checkpoint(dbip) == BRLCAD_OK,
		"seed hidden secret.s, pre_phony.s placeholder, and arm");

    expect_true(ctx, set_object_hidden(dbip, SEED_SOLID_NAME, 1) == BRLCAD_OK &&
		has_hidden_state(dbip, SEED_SOLID_NAME, 1) &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		has_hidden_state(dbip, SEED_SOLID_NAME, 0),
		"hide sph.s then revert clears RT_DIR_HIDDEN in memory");

    expect_true(ctx, set_object_hidden(dbip, "secret.s", 0) == BRLCAD_OK &&
		has_hidden_state(dbip, "secret.s", 0) &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		has_hidden_state(dbip, "secret.s", 1),
		"unhide secret.s then revert restores RT_DIR_HIDDEN");

    expect_true(ctx, set_object_hidden(dbip, "secret.s", 0) == BRLCAD_OK &&
		delete_object_full(dbip, "secret.s") == BRLCAD_OK &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		has_hidden_state(dbip, "secret.s", 1) &&
		verify_sphere(dbip, "secret.s", ALT_SPH_CENTER, ALT_SPH_RADIUS),
		"unhide + delete secret.s then revert keeps RT_DIR_HIDDEN");

    expect_true(ctx, mk_sph(wdbp, "pre_phony.s", THIRD_SPH_CENTER, THIRD_SPH_RADIUS) == 0 &&
		db_lookup(dbip, "pre_phony.s", LOOKUP_QUIET)->d_addr != RT_DIR_PHONY_ADDR &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR,
		"populating pre-existing pre_phony.s latches BRLCAD_ERROR");
    db_checkpoint_clear(dbip);
    expect_true(ctx, delete_object_full(dbip, "pre_phony.s") == BRLCAD_OK,
		"remove populated pre_phony.s after disarming");

    phony_dp = db_diradd(dbip, "pre_phony.s", RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, (void *)&sph_minor);
    expect_true(ctx, is_phony_ell(phony_dp) && db_checkpoint(dbip) == BRLCAD_OK &&
		db_dirdelete(dbip, phony_dp) == 0 &&
		!has_exact_dir_entry(dbip, "pre_phony.s") &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR,
		"db_dirdelete pre-existing pre_phony.s latches BRLCAD_ERROR");
    db_checkpoint_clear(dbip);

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "hidden_and_phony_flags", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, has_hidden_state(ro_dbip, SEED_SOLID_NAME, 0) &&
		    has_hidden_state(ro_dbip, "secret.s", 1) &&
		    !has_exact_dir_entry(ro_dbip, "pre_phony.s"),
		    "reopened DB preserves hidden states without pre_phony.s");
	db_close(ro_dbip);
    }
    close_and_delete_db(ctx, dbip, path);
}

static int
global_lacks_attr(struct db_i *dbip, const char *attr_name)
{
    struct directory *global_dp = db_lookup(dbip, DB5_GLOBAL_OBJECT_NAME, LOOKUP_QUIET);
    struct bu_attribute_value_set avs;
    int absent = 0;

    if (global_dp != RT_DIR_NULL && db5_get_attributes(dbip, &avs, global_dp) == 0) {
	absent = (bu_avs_get(&avs, attr_name) == NULL);
	bu_avs_free(&avs);
    }
    return absent;
}

static int
global_ident_restored(struct db_i *dbip, const char *orig_title, double orig_l2b,
		      double orig_b2l, const struct bu_external *global_base)
{
    return (dbip->dbi_title != NULL && BU_STR_EQUAL(dbip->dbi_title, orig_title) &&
	    NEAR_EQUAL(dbip->dbi_local2base, orig_l2b, SMALL_FASTF) &&
	    NEAR_EQUAL(dbip->dbi_base2local, orig_b2l, SMALL_FASTF) &&
	    external_matches(dbip, DB5_GLOBAL_OBJECT_NAME, global_base));
}

static void
test_metadata_global_ident(struct test_ctx *ctx)
{
    const double in2mm = bu_units_conversion("in");
    char path[MAXPATHLEN], *orig_title = NULL;
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct bu_external global_base = BU_EXTERNAL_INIT_ZERO;
    double orig_l2b, orig_b2l;

    if (open_seeded_v5_db(ctx, path, &dbip, NULL) != BRLCAD_OK)
	return;
    if (!capture_external(ctx, dbip, DB5_GLOBAL_OBJECT_NAME, &global_base))
	goto cleanup;

    orig_title = bu_strdup(dbip->dbi_title ? dbip->dbi_title : "");
    orig_l2b = dbip->dbi_local2base;
    orig_b2l = dbip->dbi_base2local;
    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK, "arm checkpoint for _GLOBAL tests");

    /* Mutate unit fields in memory without touching _GLOBAL. */
    dbip->dbi_local2base = in2mm;
    dbip->dbi_base2local = 1.0 / in2mm;
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN &&
		global_ident_restored(dbip, orig_title, orig_l2b, orig_b2l, &global_base),
		"in-memory-only unit change marks dirty and reverts cleanly");

    expect_true(ctx, db_update_ident(dbip, "Mutated Title", in2mm) == 0, "db_update_ident");
    dbip->dbi_local2base = in2mm;
    dbip->dbi_base2local = 1.0 / in2mm;
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN &&
		global_ident_restored(dbip, orig_title, orig_l2b, orig_b2l, &global_base),
		"revert restores dbi_title, units conversions, and _GLOBAL");

    expect_true(ctx, db5_update_attribute(DB5_GLOBAL_OBJECT_NAME, "project_code", "alpha", dbip) == 0 &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		global_lacks_attr(dbip, "project_code") &&
		external_matches(dbip, DB5_GLOBAL_OBJECT_NAME, &global_base),
		"standalone custom attribute on _GLOBAL reverts cleanly");

    expect_true(ctx, db5_update_attribute(DB5_GLOBAL_OBJECT_NAME, "project_code", "alpha", dbip) == 0 &&
		db_update_ident(dbip, "Combined Title", in2mm) == 0,
		"apply custom _GLOBAL attribute and db_update_ident together");
    dbip->dbi_local2base = in2mm;
    dbip->dbi_base2local = 1.0 / in2mm;
    expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_OK &&
		global_lacks_attr(dbip, "project_code") &&
		global_ident_restored(dbip, orig_title, orig_l2b, orig_b2l, &global_base),
		"combined _GLOBAL revert removes project_code and restores ident");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "global_ident", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, global_lacks_attr(ro_dbip, "project_code") &&
		    global_ident_restored(ro_dbip, orig_title, orig_l2b, orig_b2l, &global_base),
		    "reopened DB preserves baseline _GLOBAL ident and attributes");
	db_close(ro_dbip);
    }

cleanup:
    if (orig_title)
	bu_free(orig_title, "orig_title");
    bu_free_external(&global_base);
    close_and_delete_db(ctx, dbip, path);
}

static void
test_metadata_object_timestamps(struct test_ctx *ctx)
{
    const int64_t seed_mtime = 1700000000000000LL;
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct directory *sph_dp;
    int64_t obj_ts = 0;

    if (open_seeded_v5_db(ctx, path, &dbip, NULL) != BRLCAD_OK)
	return;

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, sph_dp != RT_DIR_NULL &&
		db_timestamp_touch(dbip, sph_dp) == DB_TIMESTAMP_DISABLED &&
		db_checkpoint(dbip) == BRLCAD_OK,
		"timestamps start disabled before checkpoint");

    expect_true(ctx, db_timestamp_initialize(dbip, seed_mtime, NULL) == DB_TIMESTAMP_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN,
		"db_timestamp_initialize under checkpoint reverts cleanly");

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, sph_dp != RT_DIR_NULL &&
		db_timestamp(&obj_ts, NULL, dbip, sph_dp) == DB_TIMESTAMP_MISSING &&
		db_timestamp_touch(dbip, sph_dp) == DB_TIMESTAMP_DISABLED,
		"revert clears initialized mtime and disables dbi_store_mtime");
    db_checkpoint_clear(dbip);

    expect_true(ctx, db_timestamp_initialize(dbip, seed_mtime, NULL) == DB_TIMESTAMP_OK &&
		db_checkpoint(dbip) == BRLCAD_OK,
		"enable timestamps at seed_mtime and arm checkpoint");

    expect_true(ctx, update_sphere_in_place(dbip, SEED_SOLID_NAME,
					    ALT_SPH_CENTER, ALT_SPH_RADIUS) == BRLCAD_OK,
		"modify sph.s while automatic mtime updates are enabled");
    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, sph_dp != RT_DIR_NULL &&
		db_timestamp(&obj_ts, NULL, dbip, sph_dp) == DB_TIMESTAMP_OK &&
		obj_ts > seed_mtime &&
		db_checkpoint_revert(dbip) == BRLCAD_OK,
		"sph.s mtime advances on write and reverts without freeing delta");

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, sph_dp != RT_DIR_NULL &&
		verify_sphere_geom(dbip, sph_dp, SEED_SPH_CENTER, SEED_SPH_RADIUS) &&
		db_timestamp(&obj_ts, NULL, dbip, sph_dp) == DB_TIMESTAMP_OK &&
		obj_ts == seed_mtime,
		"revert restores exact pre-image geometry and seed_mtime");

    expect_true(ctx, db_timestamp_clear(dbip, NULL) == DB_TIMESTAMP_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK,
		"db_timestamp_clear under checkpoint reverts cleanly");

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    expect_true(ctx, sph_dp != RT_DIR_NULL &&
		db_timestamp(&obj_ts, NULL, dbip, sph_dp) == DB_TIMESTAMP_OK &&
		obj_ts == seed_mtime &&
		db_timestamp_touch(dbip, sph_dp) == DB_TIMESTAMP_OK &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_timestamp(&obj_ts, NULL, dbip, sph_dp) == DB_TIMESTAMP_OK &&
		obj_ts == seed_mtime,
		"revert re-syncs dbi_store_mtime from _GLOBAL and preserves seed_mtime");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "object_timestamps", NULL);
    if (ro_dbip != DBI_NULL) {
	sph_dp = db_lookup(ro_dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
	expect_true(ctx, sph_dp != RT_DIR_NULL &&
		    db_timestamp(&obj_ts, NULL, ro_dbip, sph_dp) == DB_TIMESTAMP_OK &&
		    obj_ts == seed_mtime,
		    "reopened DB preserves seed_mtime after revert");
	db_close(ro_dbip);
    }
    close_and_delete_db(ctx, dbip, path);
}


enum { CSG_REGION_ID = 1001, CSG_LOS = 80 };
static const unsigned char REG_RGB[3] = {200, 100, 50};

static int
verify_hierarchy_state(struct db_i *dbip, const struct bu_external *reg_base,
		       const struct bu_external *assy_base, const struct bu_external *dsp_base)
{
    enum { CSG_TOP_ROOTS = 2 };
    struct directory *sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    struct directory *cut_dp = db_lookup(dbip, "cut.s", LOOKUP_QUIET);
    struct directory *reg_dp = db_lookup(dbip, SEED_REGION_NAME, LOOKUP_QUIET);
    struct directory *assy_dp = db_lookup(dbip, "assy.c", LOOKUP_QUIET);
    struct directory *elev_dp = db_lookup(dbip, "elev.bin", LOOKUP_QUIET);
    struct directory *dsp_dp = db_lookup(dbip, "terrain.dsp", LOOKUP_QUIET);
    struct directory **tops = NULL;
    struct rt_db_internal intern;
    const struct rt_comb_internal *comb;
    size_t tops_cnt;
    int id, comb_ok = 0, tops_ok = 0;

    if (sph_dp == RT_DIR_NULL || cut_dp == RT_DIR_NULL || reg_dp == RT_DIR_NULL ||
	assy_dp == RT_DIR_NULL || elev_dp == RT_DIR_NULL || dsp_dp == RT_DIR_NULL ||
	sph_dp->d_nref != 1 || cut_dp->d_nref != 1 || reg_dp->d_nref != 1 ||
	elev_dp->d_nref != 1 || assy_dp->d_nref != 0 || dsp_dp->d_nref != 0 ||
	!external_matches(dbip, SEED_REGION_NAME, reg_base) ||
	!external_matches(dbip, "assy.c", assy_base) ||
	!external_matches(dbip, "terrain.dsp", dsp_base))
	return 0;

    id = rt_db_get_internal(&intern, reg_dp, dbip, NULL);
    if (id == ID_COMBINATION) {
	comb = (const struct rt_comb_internal *)intern.idb_ptr;
	comb_ok = (comb->region_flag != 0 && comb->region_id == CSG_REGION_ID &&
		   comb->los == CSG_LOS && comb->rgb_valid != 0 &&
		   memcmp(comb->rgb, REG_RGB, sizeof(REG_RGB)) == 0 &&
		   BU_STR_EQUAL(bu_vls_cstr(&comb->shader), "plastic"));
    }
    if (id >= 0)
	rt_db_free_internal(&intern);
    if (!comb_ok)
	return 0;

    tops_cnt = db_ls(dbip, DB_LS_TOPS, NULL, &tops);
    if (tops_cnt == CSG_TOP_ROOTS && tops != NULL)
	tops_ok = ((tops[0] == assy_dp && tops[1] == dsp_dp) ||
		   (tops[0] == dsp_dp && tops[1] == assy_dp));
    if (tops)
	bu_free(tops, "DB_LS_TOPS array");
    return tops_ok;
}

static void
test_hierarchy_csg_tree_and_nref(struct test_ctx *ctx)
{
    enum { DSP_GRID_DIM = 2, ELEV_SAMPLE_COUNT = DSP_GRID_DIM * DSP_GRID_DIM };
    static const point_t CUT_CENTER = {6.0, 2.0, 3.0};
    static const fastf_t CUT_RADIUS = 6.0;
    static const uint16_t ELEV_SAMPLES[ELEV_SAMPLE_COUNT] = {10, 20, 30, 40};
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *cut_dp, *elev_dp;
    struct bu_external reg_base = BU_EXTERNAL_INIT_ZERO, assy_base = BU_EXTERNAL_INIT_ZERO;
    struct bu_external dsp_base = BU_EXTERNAL_INIT_ZERO;
    struct wmember wm;
    mat_t cut_mat, assy_mat, stom;
    int reg_ok, assy_ok;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;

    MAT_IDN(cut_mat);
    MAT_DELTAS(cut_mat, 2.0, -1.0, 0.5);
    MAT_IDN(assy_mat);
    MAT_DELTAS(assy_mat, 10.0, 20.0, 30.0);
    MAT_IDN(stom);

    BU_LIST_INIT(&wm.l);
    reg_ok = (mk_sph(wdbp, "cut.s", CUT_CENTER, CUT_RADIUS) == 0 &&
	      mk_addmember(SEED_SOLID_NAME, &wm.l, NULL, WMOP_UNION) != NULL &&
	      mk_addmember("cut.s", &wm.l, cut_mat, WMOP_SUBTRACT) != NULL &&
	      mk_comb(wdbp, SEED_REGION_NAME, &wm.l, 1, "plastic", NULL,
		      REG_RGB, CSG_REGION_ID, 0, 0, CSG_LOS, 0, 0, 0) == 0);
    mk_freemembers(&wm.l);

    BU_LIST_INIT(&wm.l);
    assy_ok = (reg_ok &&
	       mk_addmember(SEED_REGION_NAME, &wm.l, assy_mat, WMOP_UNION) != NULL &&
	       mk_lcomb(wdbp, "assy.c", &wm, 0, NULL, NULL, NULL, 0) == 0 &&
	       mk_binunif(wdbp, "elev.bin", ELEV_SAMPLES, WDB_BINUNIF_UINT16, ELEV_SAMPLE_COUNT) == 0 &&
	       mk_dsp_obj(wdbp, "terrain.dsp", "elev.bin", DSP_GRID_DIM, DSP_GRID_DIM, stom) == 0);
    mk_freemembers(&wm.l);

    if (!expect_true(ctx, assy_ok, "seed CSG and DSP hierarchy") ||
	!capture_external(ctx, dbip, SEED_REGION_NAME, &reg_base) ||
	!capture_external(ctx, dbip, "assy.c", &assy_base) ||
	!capture_external(ctx, dbip, "terrain.dsp", &dsp_base))
	goto cleanup;
    db_update_nref(dbip);

    expect_true(ctx, verify_hierarchy_state(dbip, &reg_base, &assy_base, &dsp_base) &&
		db_checkpoint(dbip) == BRLCAD_OK,
		"baseline CSG and DSP hierarchy has expected d_nref and roots");

    expect_true(ctx, mk_comb1(wdbp, SEED_REGION_NAME, SEED_SOLID_NAME, 1) == 0 &&
		delete_object_full(dbip, "assy.c") == BRLCAD_OK &&
		delete_object_full(dbip, "terrain.dsp") == BRLCAD_OK,
		"overwrite reg.r tree and delete assy.c and terrain.dsp");
    db_update_nref(dbip);

    cut_dp = db_lookup(dbip, "cut.s", LOOKUP_QUIET);
    elev_dp = db_lookup(dbip, "elev.bin", LOOKUP_QUIET);
    expect_true(ctx, cut_dp != RT_DIR_NULL && cut_dp->d_nref == 0 &&
		elev_dp != RT_DIR_NULL && elev_dp->d_nref == 0 &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		verify_hierarchy_state(dbip, &reg_base, &assy_base, &dsp_base),
		"revert restores CSG tree, DSP dependency, d_nref, and roots");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "csg_tree_and_nref", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, verify_hierarchy_state(ro_dbip, &reg_base, &assy_base, &dsp_base),
		    "reopened DB preserves CSG hierarchy, DSP, and d_nref");
	db_close(ro_dbip);
    }

cleanup:
    bu_free_external(&reg_base);
    bu_free_external(&assy_base);
    bu_free_external(&dsp_base);
    close_and_delete_db(ctx, dbip, path);
}

struct ray_probe {
    int hit;
    fastf_t inhit, outhit;
};

static int
ray_hit_cb(struct application *ap, struct partition *part_headp, struct seg *UNUSED(segs))
{
    struct ray_probe *probe = (struct ray_probe *)ap->a_uptr;
    const struct partition *pp = part_headp->pt_forw;

    if (pp == part_headp)
	return 0;
    probe->hit = 1;
    probe->inhit = pp->pt_inhit->hit_dist;
    probe->outhit = pp->pt_outhit->hit_dist;
    return 1;
}

static int
ray_miss_cb(struct application *ap)
{
    ((struct ray_probe *)ap->a_uptr)->hit = 0;
    return 0;
}

static int
shoot_region_ray(struct db_i *dbip, const point_t ray_pt,
		 const vect_t ray_dir, struct ray_probe *probe_out)
{
    struct rt_i *rtip;
    struct application ap;

    memset(probe_out, 0, sizeof(*probe_out));
    rtip = rt_i_create(dbip);
    if (rtip == RTI_NULL)
	return BRLCAD_ERROR;
    if (rt_gettree(rtip, SEED_REGION_NAME) != 0) {
	rt_i_destroy(rtip);
	return BRLCAD_ERROR;
    }

    rt_prep(rtip);
    RT_APPLICATION_INIT(&ap);
    ap.a_rt_i = rtip;
    ap.a_resource = &rt_uniresource;
    ap.a_hit = ray_hit_cb;
    ap.a_miss = ray_miss_cb;
    ap.a_uptr = probe_out;
    VMOVE(ap.a_ray.r_pt, ray_pt);
    VMOVE(ap.a_ray.r_dir, ray_dir);

    (void)rt_shootray(&ap);
    rt_i_destroy(rtip);
    return BRLCAD_OK;
}

static void
test_hierarchy_raytrace_after_revert(struct test_ctx *ctx)
{
    static const point_t RAY_ORIGIN = {-20.0, 2.0, 3.0};
    static const vect_t RAY_DIR = {1.0, 0.0, 0.0};
    static const point_t MOVED_CENTER = {0.0, 50.0, 0.0};
    static const fastf_t MOVED_RADIUS = 2.0;
    const fastf_t expected_inhit = (SEED_SPH_CENTER[X] - SEED_SPH_RADIUS) - RAY_ORIGIN[X];
    const fastf_t expected_outhit = (SEED_SPH_CENTER[X] + SEED_SPH_RADIUS) - RAY_ORIGIN[X];
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;
    struct ray_probe base_probe, moved_probe, rev_probe;

    if (open_seeded_v5_db(ctx, path, &dbip, NULL) != BRLCAD_OK)
	return;

    expect_true(ctx, shoot_region_ray(dbip, RAY_ORIGIN, RAY_DIR, &base_probe) == BRLCAD_OK &&
		base_probe.hit == 1 &&
		NEAR_EQUAL(base_probe.inhit, expected_inhit, BN_TOL_DIST) &&
		NEAR_EQUAL(base_probe.outhit, expected_outhit, BN_TOL_DIST),
		"baseline ray hits reg.r at expected inhit=11 and outhit=31");

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		update_sphere_in_place(dbip, SEED_SOLID_NAME, MOVED_CENTER, MOVED_RADIUS) == BRLCAD_OK &&
		shoot_region_ray(dbip, RAY_ORIGIN, RAY_DIR, &moved_probe) == BRLCAD_OK &&
		moved_probe.hit == 0,
		"moving sph.s off-axis causes fresh rt_i ray shoot to miss");

    expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_OK &&
		shoot_region_ray(dbip, RAY_ORIGIN, RAY_DIR, &rev_probe) == BRLCAD_OK &&
		rev_probe.hit == 1 &&
		NEAR_EQUAL(rev_probe.inhit, base_probe.inhit, SMALL_FASTF) &&
		NEAR_EQUAL(rev_probe.outhit, base_probe.outhit, SMALL_FASTF),
		"revert restores exact raytrace inhit and outhit distances");

    db_checkpoint_clear(dbip);
    close_and_delete_db(ctx, dbip, path);
}

enum { ONE_MIB_BYTES = 1024 * 1024 };

static void
test_storage_size_thresholds(struct test_ctx *ctx)
{
    enum {
	SPEC_SUB_8K, SPEC_AT_8K, SPEC_ABOVE_8K, SPEC_ONE_MIB, SPEC_GROW, SPEC_COUNT,
	DB5_FREE_ZERO_THRESHOLD = 8192,
	TINY_SHRINK_BYTES = 8
    };
    static const struct {
	const char *name;
	size_t bytes;
	uint8_t seed;
    } THRESHOLD_SPECS[SPEC_COUNT] = {
	{"thr_lt.bin", 8000, 0x11},
	{"thr_eq.bin", 8168, 0x22},
	{"thr_gt.bin", 8176, 0x33},
	{"one_mib.bin", ONE_MIB_BYTES, 0x44},
	{"grow_me.bin", 64, 0x55}
    };
    static const uint8_t MUT_SAME = 0xAA;
    static const uint8_t MUT_TINY = 0xBB;
    static const uint8_t MUT_SMALL = 0xCC;
    static const uint8_t MUT_GROW = 0xDD;
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *dp;
    struct bu_external bases[SPEC_COUNT];
    size_t orig_lens[SPEC_COUNT], i;
    int all_ok;

    for (i = 0; i < SPEC_COUNT; i++)
	BU_EXTERNAL_INIT(&bases[i]);
    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;

    for (i = 0; i < SPEC_COUNT; i++) {
	if (write_patterned_binunif(wdbp, THRESHOLD_SPECS[i].name, THRESHOLD_SPECS[i].bytes,
				    THRESHOLD_SPECS[i].seed) != BRLCAD_OK ||
	    !capture_external(ctx, dbip, THRESHOLD_SPECS[i].name, &bases[i])) {
	    expect_true(ctx, 0, "seed threshold binunif objects");
	    goto cleanup;
	}
	orig_lens[i] = db_lookup(dbip, THRESHOLD_SPECS[i].name, LOOKUP_QUIET)->d_len;
    }

    expect_true(ctx, orig_lens[SPEC_SUB_8K] < DB5_FREE_ZERO_THRESHOLD &&
		orig_lens[SPEC_AT_8K] == DB5_FREE_ZERO_THRESHOLD &&
		orig_lens[SPEC_ABOVE_8K] > DB5_FREE_ZERO_THRESHOLD &&
		orig_lens[SPEC_ONE_MIB] > ONE_MIB_BYTES && db_checkpoint(dbip) == BRLCAD_OK,
		"seeded binunif d_len values bracket 8192 B and exceed 1 MiB");

    expect_true(ctx, write_patterned_binunif(wdbp, THRESHOLD_SPECS[SPEC_ONE_MIB].name,
					     ONE_MIB_BYTES, MUT_SAME) == BRLCAD_OK &&
		!external_matches(dbip, THRESHOLD_SPECS[SPEC_ONE_MIB].name, &bases[SPEC_ONE_MIB]) &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		external_matches(dbip, THRESHOLD_SPECS[SPEC_ONE_MIB].name, &bases[SPEC_ONE_MIB]),
		"same-size 1 MiB overwrite reverts cleanly");

    expect_true(ctx, write_patterned_binunif(wdbp, THRESHOLD_SPECS[SPEC_ONE_MIB].name,
					     ONE_MIB_BYTES - TINY_SHRINK_BYTES, MUT_TINY) == BRLCAD_OK &&
		db_lookup(dbip, THRESHOLD_SPECS[SPEC_ONE_MIB].name, LOOKUP_QUIET)->d_len < orig_lens[SPEC_ONE_MIB] &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		external_matches(dbip, THRESHOLD_SPECS[SPEC_ONE_MIB].name, &bases[SPEC_ONE_MIB]),
		"8 B shrink on 1 MiB reverts to original length and bytes");

    expect_true(ctx, write_patterned_binunif(wdbp, THRESHOLD_SPECS[SPEC_ONE_MIB].name,
					     THRESHOLD_SPECS[SPEC_GROW].bytes, MUT_SMALL) == BRLCAD_OK &&
		db_lookup(dbip, THRESHOLD_SPECS[SPEC_ONE_MIB].name, LOOKUP_QUIET)->d_len < DB5_FREE_ZERO_THRESHOLD &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		external_matches(dbip, THRESHOLD_SPECS[SPEC_ONE_MIB].name, &bases[SPEC_ONE_MIB]),
		"dramatic 1 MiB -> 64 B shrink reverts cleanly");

    expect_true(ctx, write_patterned_binunif(wdbp, THRESHOLD_SPECS[SPEC_GROW].name,
					     ONE_MIB_BYTES, MUT_GROW) == BRLCAD_OK &&
		db_lookup(dbip, THRESHOLD_SPECS[SPEC_GROW].name, LOOKUP_QUIET)->d_len > ONE_MIB_BYTES &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		external_matches(dbip, THRESHOLD_SPECS[SPEC_GROW].name, &bases[SPEC_GROW]),
		"dramatic 64 B -> 1 MiB grow reverts cleanly");

    all_ok = 1;
    for (i = 0; i < SPEC_GROW; i++) {
	if (delete_object_full(dbip, THRESHOLD_SPECS[i].name) != BRLCAD_OK)
	    all_ok = 0;
    }
    expect_true(ctx, all_ok && db_checkpoint_revert(dbip) == BRLCAD_OK,
		"delete and revert all 4 threshold/large binunif objects");

    all_ok = 1;
    for (i = 0; i < SPEC_COUNT; i++) {
	dp = db_lookup(dbip, THRESHOLD_SPECS[i].name, LOOKUP_QUIET);
	if (dp == RT_DIR_NULL || dp->d_len != orig_lens[i] ||
	    !external_matches(dbip, THRESHOLD_SPECS[i].name, &bases[i]))
	    all_ok = 0;
    }
    expect_true(ctx, all_ok, "all 5 binunif objects match baseline lengths and bytes");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "size_thresholds", NULL);
    if (ro_dbip != DBI_NULL) {
	all_ok = 1;
	for (i = 0; i < SPEC_COUNT; i++) {
	    if (!external_matches(ro_dbip, THRESHOLD_SPECS[i].name, &bases[i]))
		all_ok = 0;
	}
	expect_true(ctx, all_ok, "reopened DB preserves all 5 threshold/large objects");
	db_close(ro_dbip);
    }

cleanup:
    for (i = 0; i < SPEC_COUNT; i++)
	bu_free_external(&bases[i]);
    close_and_delete_db(ctx, dbip, path);
}

static void
test_storage_hole_fragmentation(struct test_ctx *ctx)
{
    enum {
	FRAG_COUNT = 50, FRAG_NAME_LEN = 16, DELETE_STRIDE = 3, MODIFY_STRIDE = 5,
	HOLE_PATTERN_SEED = 0x6B, EXPECTED_APP_OBJECTS = SEED_GEOM_COUNT + 3
    };
    char frag_names[FRAG_COUNT][FRAG_NAME_LEN], path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *dp;
    struct bu_external hole_base = BU_EXTERNAL_INIT_ZERO, anchor_base = BU_EXTERNAL_INIT_ZERO;
    struct scan_counts scan = {0, 0, 0};
    b_off_t hole_addr, anchor_addr;
    size_t i;
    int all_ok = 1;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;
    if (write_patterned_binunif(wdbp, "big_hole.bin", ONE_MIB_BYTES, HOLE_PATTERN_SEED) != BRLCAD_OK ||
	mk_sph(wdbp, "anchor.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) != 0 ||
	!capture_external(ctx, dbip, "big_hole.bin", &hole_base) ||
	!capture_external(ctx, dbip, "anchor.s", &anchor_base)) {
	expect_true(ctx, 0, "seed 1 MiB big_hole.bin followed by anchor.s");
	goto cleanup;
    }

    hole_addr = db_lookup(dbip, "big_hole.bin", LOOKUP_QUIET)->d_addr;
    anchor_addr = db_lookup(dbip, "anchor.s", LOOKUP_QUIET)->d_addr;
    expect_true(ctx, hole_addr != RT_DIR_PHONY_ADDR && anchor_addr != RT_DIR_PHONY_ADDR &&
		hole_addr < anchor_addr && db_checkpoint(dbip) == BRLCAD_OK &&
		delete_object_full(dbip, "big_hole.bin") == BRLCAD_OK,
		"arm checkpoint and delete 1 MiB big_hole.bin before anchor.s");

    for (i = 0; i < FRAG_COUNT; i++) {
	snprintf(frag_names[i], sizeof(frag_names[i]), "frag_%02u.s", (unsigned int)i);
	if (mk_sph(wdbp, frag_names[i], SEED_SPH_CENTER, SEED_SPH_RADIUS) != 0) {
	    all_ok = 0;
	    continue;
	}
	dp = db_lookup(dbip, frag_names[i], LOOKUP_QUIET);
	if (dp == RT_DIR_NULL || dp->d_addr < hole_addr || dp->d_addr >= anchor_addr)
	    all_ok = 0;
    }
    expect_true(ctx, all_ok, "all 50 fragments allocate within [hole_addr, anchor_addr)");

    all_ok = 1;
    for (i = 0; i < FRAG_COUNT; i++) {
	if (i % DELETE_STRIDE == 0 && delete_object_full(dbip, frag_names[i]) != BRLCAD_OK)
	    all_ok = 0;
	else if (i % DELETE_STRIDE != 0 && i % MODIFY_STRIDE == 0 &&
		 update_sphere_in_place(dbip, frag_names[i], THIRD_SPH_CENTER, THIRD_SPH_RADIUS) != BRLCAD_OK)
	    all_ok = 0;
    }
    expect_true(ctx, all_ok && db_checkpoint_revert(dbip) == BRLCAD_OK,
		"interleaved deletes/overwrites in hole revert cleanly");

    all_ok = 1;
    for (i = 0; i < FRAG_COUNT; i++) {
	if (has_exact_dir_entry(dbip, frag_names[i]))
	    all_ok = 0;
    }
    expect_true(ctx, all_ok && external_matches(dbip, "big_hole.bin", &hole_base) &&
		external_matches(dbip, "anchor.s", &anchor_base),
		"all 50 fragments absent and big_hole.bin + anchor.s restored");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "hole_fragmentation", &scan);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, scan.free_objects == 0 && scan.app_objects == EXPECTED_APP_OBJECTS &&
		    external_matches(ro_dbip, "big_hole.bin", &hole_base) &&
		    external_matches(ro_dbip, "anchor.s", &anchor_base),
		    "reopened DB coalesces hole cleanly with free_objects == 0");
	db_close(ro_dbip);
    }

cleanup:
    bu_free_external(&hole_base);
    bu_free_external(&anchor_base);
    close_and_delete_db(ctx, dbip, path);
}


static void
test_resilience_corrupt_preimage_latch(struct test_ctx *ctx)
{
    static const uint8_t CORRUPT_MAGIC2 = (uint8_t)(DB5HDR_MAGIC2 ^ 0xFF);
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL, *ro_dbip;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *sph_dp;
    b_off_t trailer_off;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;
    if (mk_sph(wdbp, "valid_peer.s", SEED_SPH_CENTER, SEED_SPH_RADIUS) != 0) {
	expect_true(ctx, 0, "seed valid_peer.s before checkpoint");
	close_and_delete_db(ctx, dbip, path);
	return;
    }
    db_sync(dbip);

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    if (!expect_true(ctx, sph_dp != RT_DIR_NULL && sph_dp->d_addr != RT_DIR_PHONY_ADDR &&
		     sph_dp->d_len > sizeof(CORRUPT_MAGIC2) && db_checkpoint(dbip) == BRLCAD_OK,
		     "sync fixture and arm checkpoint before disk corruption")) {
	close_and_delete_db(ctx, dbip, path);
	return;
    }

    /*
     * Corrupt sph.s's trailing DB5HDR_MAGIC2 byte via raw db_write()
     * so pre-image capture fails when sph.s is later overwritten.
     */
    trailer_off = sph_dp->d_addr + (b_off_t)sph_dp->d_len - 1;
    expect_true(ctx, db_write(dbip, &CORRUPT_MAGIC2, sizeof(CORRUPT_MAGIC2), trailer_off) == 0 &&
		update_sphere_in_place(dbip, "valid_peer.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == BRLCAD_OK &&
		mk_sph(wdbp, SEED_SOLID_NAME, THIRD_SPH_CENTER, THIRD_SPH_RADIUS) == 0 &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY,
		"corrupt sph.s trailer, mutate valid_peer.s, and heal sph.s");

    expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_ERROR &&
		db_checkpoint_revert(dbip) == BRLCAD_ERROR &&
		verify_sphere(dbip, "valid_peer.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) &&
		verify_sphere(dbip, SEED_SOLID_NAME, THIRD_SPH_CENTER, THIRD_SPH_RADIUS),
		"latched revert returns BRLCAD_ERROR without partial rollback");

    db_checkpoint_clear(dbip);
    expect_true(ctx, db_checkpoint_is_dirty(dbip) == CHECKPOINT_UNARMED &&
		db_checkpoint(dbip) == BRLCAD_OK &&
		update_sphere_in_place(dbip, "valid_peer.s", SEED_SPH_CENTER, SEED_SPH_RADIUS) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_DIRTY &&
		db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN &&
		verify_sphere(dbip, "valid_peer.s", ALT_SPH_CENTER, ALT_SPH_RADIUS),
		"db_checkpoint_clear disarms latch for fresh checkpoint cycle");

    ro_dbip = reopen_verified_readonly_db(ctx, &dbip, path, "corrupt_preimage_latch", NULL);
    if (ro_dbip != DBI_NULL) {
	expect_true(ctx, verify_sphere(ro_dbip, "valid_peer.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) &&
		    verify_sphere(ro_dbip, SEED_SOLID_NAME, THIRD_SPH_CENTER, THIRD_SPH_RADIUS),
		    "reopened DB reflects healed sph.s and valid_peer.s");
	db_close(ro_dbip);
    }
    close_and_delete_db(ctx, dbip, path);
}

struct obj_cb_stats {
    size_t added, pre_write, modified, pre_delete, removed;
    size_t first_added_seq, first_pre_write_seq, first_modified_seq;
    size_t first_pre_delete_seq, last_pre_delete_seq, first_removed_seq;
};

struct observer_state {
    int expected_dirty;
    size_t seq, unexpected_changed, reentrant_calls, reentrant_bad;
    struct obj_cb_stats add_obj, reg_obj, sph_obj;
    size_t nref_begin, nref_end, reg_to_sph_edges, unexpected_nref;
    size_t nref_begin_seq, edge_seq, nref_end_seq;
};

static void
record_obj_cb(struct obj_cb_stats *st, int mode, size_t seq, size_t *unexpected)
{
    switch (mode) {
	case DB_CB_ADDED:
	    if (st->added++ == 0)
		st->first_added_seq = seq;
	    break;
	case DB_CB_PRE_WRITE:
	    if (st->pre_write++ == 0)
		st->first_pre_write_seq = seq;
	    break;
	case DB_CB_MODIFIED:
	    if (st->modified++ == 0)
		st->first_modified_seq = seq;
	    break;
	case DB_CB_PRE_DELETE:
	    if (st->pre_delete++ == 0)
		st->first_pre_delete_seq = seq;
	    st->last_pre_delete_seq = seq;
	    break;
	case DB_CB_REMOVED:
	    if (st->removed++ == 0)
		st->first_removed_seq = seq;
	    break;
	default:
	    (*unexpected)++;
	    break;
    }
}

static void
observer_changed_cb(struct db_i *dbip, struct directory *dp, int mode, void *u_data)
{
    struct observer_state *obs = (struct observer_state *)u_data;
    size_t cur_seq = ++obs->seq;

    obs->reentrant_calls++;
    if (db_checkpoint_is_dirty(dbip) != obs->expected_dirty)
	obs->reentrant_bad++;
    if (dp == RT_DIR_NULL || dp->d_namep == NULL) {
	obs->unexpected_changed++;
	return;
    }
    if (BU_STR_EQUAL(dp->d_namep, "obs_add.s"))
	record_obj_cb(&obs->add_obj, mode, cur_seq, &obs->unexpected_changed);
    else if (BU_STR_EQUAL(dp->d_namep, SEED_REGION_NAME))
	record_obj_cb(&obs->reg_obj, mode, cur_seq, &obs->unexpected_changed);
    else if (BU_STR_EQUAL(dp->d_namep, SEED_SOLID_NAME))
	record_obj_cb(&obs->sph_obj, mode, cur_seq, &obs->unexpected_changed);
    else
	obs->unexpected_changed++;
}

static void
observer_nref_cb(struct db_i *dbip, struct directory *parent_dp, struct directory *child_dp,
		 const char *child_name, db_op_t op, matp_t UNUSED(mat), void *u_data)
{
    struct observer_state *obs = (struct observer_state *)u_data;
    size_t cur_seq = ++obs->seq;

    obs->reentrant_calls++;
    if (db_checkpoint_is_dirty(dbip) != obs->expected_dirty)
	obs->reentrant_bad++;

    if (parent_dp == RT_DIR_NULL && child_dp == RT_DIR_NULL &&
	child_name == NULL && op == DB_OP_UNION) {
	obs->nref_begin++;
	obs->nref_begin_seq = cur_seq;
    } else if (parent_dp == RT_DIR_NULL && child_dp == RT_DIR_NULL &&
	       child_name == NULL && op == DB_OP_SUBTRACT) {
	obs->nref_end++;
	obs->nref_end_seq = cur_seq;
    } else if (parent_dp != RT_DIR_NULL && child_dp != RT_DIR_NULL &&
	       BU_STR_EQUAL(parent_dp->d_namep, SEED_REGION_NAME) &&
	       BU_STR_EQUAL(child_dp->d_namep, SEED_SOLID_NAME) &&
	       child_name != NULL && BU_STR_EQUAL(child_name, SEED_SOLID_NAME) &&
	       op == DB_OP_UNION) {
	obs->reg_to_sph_edges++;
	obs->edge_seq = cur_seq;
    } else {
	obs->unexpected_nref++;
    }
}

static void
test_resilience_observer_callbacks(struct test_ctx *ctx)
{
    char path[MAXPATHLEN];
    struct db_i *dbip = DBI_NULL;
    struct rt_wdb *wdbp = RT_WDB_NULL;
    struct directory *sph_dp, *reg_dp;
    struct observer_state obs;

    if (open_seeded_v5_db(ctx, path, &dbip, &wdbp) != BRLCAD_OK)
	return;

    memset(&obs, 0, sizeof(obs));
    obs.expected_dirty = CHECKPOINT_DIRTY;
    expect_true(ctx, db_add_changed_clbk(dbip, observer_changed_cb, &obs) == 0 &&
		db_add_update_nref_clbk(dbip, observer_nref_cb, &obs) == 0,
		"register changed and update_nref observer callbacks");

    expect_true(ctx, db_checkpoint(dbip) == BRLCAD_OK &&
		mk_sph(wdbp, "obs_add.s", ALT_SPH_CENTER, ALT_SPH_RADIUS) == 0 &&
		update_sphere_in_place(dbip, SEED_SOLID_NAME, THIRD_SPH_CENTER, THIRD_SPH_RADIUS) == BRLCAD_OK &&
		delete_object_full(dbip, SEED_REGION_NAME) == BRLCAD_OK &&
		obs.reentrant_calls > 0 && obs.reentrant_bad == 0,
		"normal writes report CHECKPOINT_DIRTY to observer callbacks");

    memset(&obs, 0, sizeof(obs));
    obs.expected_dirty = CHECKPOINT_UNARMED;
    expect_true(ctx, db_checkpoint_revert(dbip) == BRLCAD_OK &&
		db_checkpoint_is_dirty(dbip) == CHECKPOINT_CLEAN,
		"revert reports CHECKPOINT_UNARMED in callbacks then CLEAN");

    /*
     * Full disk deletion invokes db_delete() and db_dirdelete(), each
     * emitting DB_CB_PRE_DELETE before DB_CB_REMOVED.
     */
    expect_true(ctx, obs.add_obj.pre_delete == 2 && obs.add_obj.removed == 1 &&
		obs.add_obj.added == 0 && obs.add_obj.pre_write == 0 && obs.add_obj.modified == 0 &&
		obs.add_obj.first_pre_delete_seq < obs.add_obj.last_pre_delete_seq &&
		obs.add_obj.last_pre_delete_seq < obs.add_obj.first_removed_seq,
		"obs_add.s fires DB_CB_PRE_DELETE before DB_CB_REMOVED");

    expect_true(ctx, obs.reg_obj.added == 1 && obs.reg_obj.pre_write == 1 &&
		obs.reg_obj.modified == 1 && obs.reg_obj.pre_delete == 0 && obs.reg_obj.removed == 0 &&
		obs.reg_obj.first_added_seq < obs.reg_obj.first_pre_write_seq &&
		obs.reg_obj.first_pre_write_seq < obs.reg_obj.first_modified_seq,
		"reg.r fires DB_CB_ADDED -> DB_CB_PRE_WRITE -> DB_CB_MODIFIED");

    expect_true(ctx, obs.sph_obj.pre_write == 1 && obs.sph_obj.modified == 1 &&
		obs.sph_obj.added == 0 && obs.sph_obj.pre_delete == 0 && obs.sph_obj.removed == 0 &&
		obs.sph_obj.first_pre_write_seq < obs.sph_obj.first_modified_seq,
		"sph.s fires DB_CB_PRE_WRITE -> DB_CB_MODIFIED");

    expect_true(ctx, obs.unexpected_changed == 0 &&
		obs.add_obj.first_removed_seq < obs.reg_obj.first_added_seq &&
		obs.add_obj.first_removed_seq < obs.sph_obj.first_pre_write_seq,
		"no stray/_GLOBAL callbacks and removals precede restores");

    sph_dp = db_lookup(dbip, SEED_SOLID_NAME, LOOKUP_QUIET);
    reg_dp = db_lookup(dbip, SEED_REGION_NAME, LOOKUP_QUIET);
    expect_true(ctx, obs.nref_begin == 1 && obs.reg_to_sph_edges == 1 &&
		obs.nref_end == 1 && obs.unexpected_nref == 0 &&
		obs.reg_obj.first_modified_seq < obs.nref_begin_seq &&
		obs.sph_obj.first_modified_seq < obs.nref_begin_seq &&
		obs.nref_begin_seq < obs.edge_seq && obs.edge_seq < obs.nref_end_seq &&
		sph_dp != RT_DIR_NULL && sph_dp->d_nref == 1 &&
		reg_dp != RT_DIR_NULL && reg_dp->d_nref == 0 &&
		obs.reentrant_calls > 0 && obs.reentrant_bad == 0,
		"nref reset + reg.r->sph.s edge fire in order and restore d_nref");

    expect_true(ctx, db_rm_changed_clbk(dbip, observer_changed_cb, &obs) == 1 &&
		db_rm_update_nref_clbk(dbip, observer_nref_cb, &obs) == 1,
		"unregistering changed and update_nref callbacks returns 1");

    db_checkpoint_clear(dbip);
    close_and_delete_db(ctx, dbip, path);
}

struct test_entry {
    const char *group, *name;
    void (*fn)(struct test_ctx *ctx);
};

static const struct test_entry TESTS[] = {
    {"lifecycle", "null_handles", test_lifecycle_null_handles},
    {"lifecycle", "rejected_databases", test_lifecycle_rejected_databases},
    {"lifecycle", "unbuilt_directory", test_lifecycle_unbuilt_directory},
    {"lifecycle", "empty_fresh_database", test_lifecycle_empty_fresh_database},
    {"lifecycle", "arm_clear_states", test_lifecycle_arm_clear_states},
    {"lifecycle", "multicycle_same_object", test_lifecycle_multicycle_same_object},
    {"lifecycle", "rearm_clone_and_close_dirty", test_lifecycle_rearm_clone_and_close_dirty},
    {"operations", "add_objects", test_operations_add_objects},
    {"operations", "overwrite_sizes", test_operations_overwrite_sizes},
    {"operations", "wdb_flag_clobber", test_operations_wdb_flag_clobber},
    {"operations", "delete_and_recreate", test_operations_delete_and_recreate},
    {"operations", "inmem_scratch_objects", test_operations_inmem_scratch_objects},
    {"naming", "single_and_interrupted_rename", test_naming_single_and_interrupted_rename},
    {"naming", "chained_and_swap_renames", test_naming_chained_and_swap_renames},
    {"naming", "length_boundaries", test_naming_length_boundaries},
    {"naming", "instance_specifiers", test_naming_instance_specifiers},
    {"naming", "slash_delimited_names", test_naming_slash_delimited_names},
    {"metadata", "attribute_only_objects", test_metadata_attribute_only_objects},
    {"metadata", "empty_combinations", test_metadata_empty_combinations},
    {"metadata", "binary_uniform_objects", test_metadata_binary_uniform_objects},
    {"metadata", "hidden_and_phony_flags", test_metadata_hidden_and_phony_flags},
    {"metadata", "global_ident", test_metadata_global_ident},
    {"metadata", "object_timestamps", test_metadata_object_timestamps},
    {"hierarchy", "csg_tree_and_nref", test_hierarchy_csg_tree_and_nref},
    {"hierarchy", "raytrace_after_revert", test_hierarchy_raytrace_after_revert},
    {"storage", "size_thresholds", test_storage_size_thresholds},
    {"storage", "hole_fragmentation", test_storage_hole_fragmentation},
    {"resilience", "corrupt_preimage_latch", test_resilience_corrupt_preimage_latch},
    {"resilience", "observer_callbacks", test_resilience_observer_callbacks}
};

static int
run_entry(const struct test_entry *entry)
{
    struct test_ctx ctx = {entry->group, entry->name, 0};

    entry->fn(&ctx);
    return ctx.failures;
}

int
main(int argc, char *argv[])
{
    size_t num_tests = sizeof(TESTS) / sizeof(TESTS[0]);
    size_t i, matched = 0, group_len;
    const char *sel, *slash;
    int total_failures = 0;

    bu_setprogname(argv[0]);
    if (argc == 1) {
	for (i = 0; i < num_tests; i++)
	    total_failures += run_entry(&TESTS[i]);
	return (total_failures == 0) ? 0 : 1;
    }
    if (argc != 2) {
	bu_log("Usage: %s [--list | --help | <group> | <group>/<name> | <name>]\n", argv[0]);
	return 1;
    }

    sel = argv[1];
    if (BU_STR_EQUAL(sel, "--help") || BU_STR_EQUAL(sel, "-h")) {
	bu_log("Usage: %s [--list | --help | <group> | <group>/<name> | <name>]\n", argv[0]);
	return 0;
    }
    if (BU_STR_EQUAL(sel, "--list")) {
	for (i = 0; i < num_tests; i++)
	    bu_log("%s/%s\n", TESTS[i].group, TESTS[i].name);
	return 0;
    }

    slash = strchr(sel, '/');
    if (slash != NULL) {
	group_len = (size_t)(slash - sel);
	for (i = 0; i < num_tests; i++) {
	    if (strlen(TESTS[i].group) == group_len &&
		bu_strncmp(TESTS[i].group, sel, group_len) == 0 &&
		BU_STR_EQUAL(TESTS[i].name, slash + 1)) {
		total_failures += run_entry(&TESTS[i]);
		matched++;
	    }
	}
    } else {
	for (i = 0; i < num_tests; i++) {
	    if (BU_STR_EQUAL(TESTS[i].group, sel)) {
		total_failures += run_entry(&TESTS[i]);
		matched++;
	    }
	}
	for (i = 0; matched == 0 && i < num_tests; i++) {
	    if (BU_STR_EQUAL(TESTS[i].name, sel)) {
		total_failures += run_entry(&TESTS[i]);
		matched++;
	    }
	}
    }

    if (matched == 0) {
	bu_log("Unknown test selector '%s' (use --list)\n", sel);
	return 1;
    }
    return (total_failures == 0) ? 0 : 1;
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
