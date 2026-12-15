/*                     D B _ I N M E M . C
 * BRL-CAD
 *
 * Copyright (c) 2006-2026 United States Government as represented by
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
/** @addtogroup dbio */
/** @{ */
/** @file librt/db_inmem.c
 *
 * Routines in support of maintaining geometry in-memory-only.  The
 * general process for adding geometry to an inmem database is to
 * either:
 *
 * 1) call wdb_export_external() providing an external representation
 * of the geometry object and a flag marking it as in-memory
 * (preferred), or
 *
 * 2) call db_diradd() and mark the directory entry as in-memory via a
 * call to db_inmem() providing an external representation.
 *
 */

#include "common.h"

#include "bio.h"

#include "vmath.h"
#include "rt/db4.h"
#include "raytrace.h"

#include "./librt_private.h"

#define DEFAULT_DB_TITLE "Untitled BRL-CAD Database"

static struct db_i *
db_open_inmem_internal(int instance_specifiers)
{
    register struct db_i *dbip = DBI_NULL;
    register int i;

    BU_ALLOC(dbip, struct db_i);
    dbip->i = db_i_internal_create();
    if (instance_specifiers >= 0)
	dbip->i->dbi_use_comb_instance_ids = instance_specifiers != 0;
    dbip->i->dbi_eof = (b_off_t)-1L;
    dbip->i->dbi_fp = NULL;
    dbip->i->dbi_mf = NULL;

    /* XXX it "should" be safe and recommended to set this to 1 as it
     * merely toggles whether the data can be written to _disk_.  the
     * various uses, however, haven't been exhaustively checked so
     * leave it off for now.
     */
    dbip->dbi_read_only = 0;

    /* Initialize fields */
    for (i = 0; i < RT_DBNHASH; i++) {
	dbip->i->dbi_Head[i] = RT_DIR_NULL;
    }

    dbip->dbi_local2base = 1.0;		/* mm */
    dbip->dbi_base2local = 1.0;
    dbip->dbi_title = bu_strdup(DEFAULT_DB_TITLE);
    dbip->i->dbi_uses = 1;
    dbip->dbi_filename = NULL;
    dbip->dbi_filepath = NULL;
    dbip->i->dbi_version = 5;

    /* XXX might want/need to stash an ident record so it's valid.
     * see db_fwrite_ident();
     */

    bu_ptbl_init(&dbip->i->dbi_clients, 128, "dbi_clients[]");
    bu_ptbl_init(&dbip->i->dbi_changed_clbks , 8, "dbi_changed_clbks]");
    bu_ptbl_init(&dbip->i->dbi_update_nref_clbks, 8, "dbi_update_nref_clbks");

    dbip->dbi_magic = DBI_MAGIC;		/* Now it's valid */

    /* These wdb modes aren't valid for an in-mem db */
    dbip->i->dbi_wdbp = NULL;
    dbip->i->dbi_wdbp_a = NULL;

    /* Set up the valid in-mem wdb modes */
    BU_ALLOC(dbip->i->dbi_wdbp_inmem, struct rt_wdb);
    wdb_init(dbip->i->dbi_wdbp_inmem, dbip, RT_WDB_TYPE_DB_INMEM);

    BU_ALLOC(dbip->i->dbi_wdbp_inmem_a, struct rt_wdb);
    wdb_init(dbip->i->dbi_wdbp_inmem_a, dbip, RT_WDB_TYPE_DB_INMEM_APPEND_ONLY);

    return dbip;
}

struct db_i *
db_open_inmem(void)
{
    return db_open_inmem_internal(-1);
}

struct db_i *
db_open_inmem_ex(unsigned int flags)
{
    if (flags & ~DB_OPEN_INMEM_COMB_INSTANCES)
	return DBI_NULL;
    return db_open_inmem_internal(flags & DB_OPEN_INMEM_COMB_INSTANCES);
}

struct db_i *
db_create_inmem(void) {
    struct db_i *dbip;
    struct rt_wdb *wdbp;
    struct bu_external obj;
    struct bu_attribute_value_set avs;
    struct bu_vls units = BU_VLS_INIT_ZERO;
    struct bu_external attr;
    int flags;

    dbip = db_open_inmem();

    RT_CK_DBI(dbip);

    wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_INMEM);
    RT_CK_WDB(wdbp);

    /* Second, create the attribute-only _GLOBAL object */
    bu_vls_printf(&units, "%.25e", dbip->dbi_local2base);

    bu_avs_init(&avs, 4, "db_create_inmem");
    bu_avs_add(&avs, "title", dbip->dbi_title);
    bu_avs_add(&avs, "units", bu_vls_addr(&units));

    db5_export_attributes(&attr, &avs);
    db5_export_object3(&obj, DB5HDR_HFLAGS_DLI_APPLICATION_DATA_OBJECT,
		       DB5_GLOBAL_OBJECT_NAME, DB5HDR_HFLAGS_HIDDEN_OBJECT, &attr, NULL,
		       DB5_MAJORTYPE_ATTRIBUTE_ONLY, 0,
		       DB5_ZZZ_UNCOMPRESSED, DB5_ZZZ_UNCOMPRESSED);
    flags = RT_DIR_HIDDEN | RT_DIR_NON_GEOM | RT_DIR_INMEM;
    wdb_export_external(wdbp, &obj, DB5_GLOBAL_OBJECT_NAME, flags, 0);

    bu_free_external(&obj);
    bu_free_external(&attr);
    bu_avs_free(&avs);
    bu_vls_free(&units);

    return dbip;
}

int
db_dir_to_inmem(struct directory *dp, struct bu_external *ext, int flags, struct db_i *dbip)
{
    BU_CK_EXTERNAL(ext);
    RT_CK_DIR(dp);

    if (db_version(dbip) == 5 && db5_update_mtime(ext, dbip) < 0)
	return -1;

    if (dp->d_flags & RT_DIR_INMEM)
	bu_free(dp->d_un.ptr, "db_inmem() ext ptr");
    dp->d_un.ptr = ext->ext_buf;
    if (db_version(dbip) < 5) {
	dp->d_len = ext->ext_nbytes / DB_MINREC;
    } else {
	dp->d_len = ext->ext_nbytes;
    }
    dp->d_flags = flags | RT_DIR_INMEM;

    /* Empty out the external structure, but leave it w/valid magic */
    ext->ext_buf = (uint8_t *)NULL;
    ext->ext_nbytes = 0;

    /* init delta state */
    db_delta_notify(dbip, dp, DB_CB_PRE_WRITE);
    db_notify_changed(dbip, dp, DB_CB_MODIFIED);
    return 0;
}


void
db_inmem(struct directory *dp, struct bu_external *ext, int flags, struct db_i *dbip)
{
    if (db_dir_to_inmem(dp, ext, flags, dbip) < 0)
	bu_log("db_inmem(%s): unable to store external object\n", dp->d_namep);
}

static struct directory *
dir_lookup_exact(const struct db_i *dbip, const char *name)
{
    if (!dbip || BU_STR_EMPTY(name))
	return RT_DIR_NULL;

    /*
     * Bypass db_lookup() '/' path fallback so slash-delimited object
     * names match only exact directory entries.
     */
    for (struct directory *dp = db_dirptr(dbip, db_dirhash(name));
	 dp != RT_DIR_NULL;
	 dp = dp->d_forw) {
	if (dp->d_namep && BU_STR_EQUAL(dp->d_namep, name))
	    return dp;
    }

    return RT_DIR_NULL;
}

static int
record_delta_entry(
    struct db_i *dbip,
    struct db_i *delta_dbip,
    struct directory *dp,
    int mode)
{
    if (BU_STR_EMPTY(dp->d_namep))
	return -1;
    if (dir_lookup_exact(delta_dbip, dp->d_namep) != RT_DIR_NULL)
	return 0;

    if (mode == DB_CB_ADDED) {
	unsigned char minor = dp->d_minor_type;
	struct directory *udp = db_diradd(delta_dbip, dp->d_namep,
					  RT_DIR_PHONY_ADDR, 0, 0,
					  (void *)&minor);
	return udp ? 0 : -1;
    }

    /*
     * In-memory and phony entries lack a disk pre-image to snapshot,
     * so fail closed rather than losing them on revert.
     */
    if ((dp->d_flags & RT_DIR_INMEM) || dp->d_addr == RT_DIR_PHONY_ADDR)
	return -1;

    struct bu_external ext = BU_EXTERNAL_INIT_ZERO;
    if (db_get_external(&ext, dp, dbip) < 0)
	return -1;

    struct db5_raw_internal raw;
    if (db_wrap_v5_external(&ext, dp->d_namep) < 0 ||
	db5_get_raw_internal_ptr(&raw,
				 (const unsigned char *)ext.ext_buf) == NULL) {
	bu_free_external(&ext);
	return -1;
    }

    /*
     * Extract original flags and types from the untouched v5 header
     * rather than dp, as wdb_export_external() mutates dp->d_flags
     * before firing DB_CB_PRE_WRITE.
     */
    struct directory *udp = db5_diradd(delta_dbip, &raw, RT_DIR_PHONY_ADDR,
				       NULL);
    if (!udp) {
	bu_free_external(&ext);
	return -1;
    }

    if (db_dir_to_inmem(udp, &ext, udp->d_flags, delta_dbip) < 0) {
	bu_free_external(&ext);
	(void)db_dirdelete(delta_dbip, udp);
	return -1;
    }
    return 0;
}

static int
restore_delta_entry(struct db_i *target_dbip, const struct directory *udp)
{
    if (!target_dbip || !udp || !udp->d_namep || !udp->d_un.ptr)
	return -1;

    int orig_flags = udp->d_flags & ~(RT_DIR_INMEM);

    struct directory *dp = dir_lookup_exact(target_dbip, udp->d_namep);
    if (!dp) {
	unsigned char minor = udp->d_minor_type;
	dp = db_diradd(target_dbip, udp->d_namep, RT_DIR_PHONY_ADDR, 0,
		       orig_flags, (void *)&minor);
	if (!dp)
	    return -1;
    } else if (dp->d_flags & RT_DIR_INMEM) {
	return -1;
    } else if (dp->d_addr == RT_DIR_PHONY_ADDR) {
	dp->d_len = 0;
    }
    dp->d_major_type = udp->d_major_type;
    dp->d_minor_type = udp->d_minor_type;
    dp->d_flags = orig_flags;

    struct bu_external src_ext = BU_EXTERNAL_INIT_ZERO;
    src_ext.ext_nbytes = udp->d_len;
    src_ext.ext_buf = (uint8_t *)udp->d_un.ptr;

    return db_put_external(&src_ext, dp, target_dbip);
}

static int
delta_ident_dirty(const struct db_i *dbip, const struct db_i *delta)
{
    const char *cur_title = dbip->dbi_title ? dbip->dbi_title : "";
    const char *orig_title = delta->dbi_title ? delta->dbi_title : "";
    return (!BU_STR_EQUAL(cur_title, orig_title) ||
	    !NEAR_EQUAL(delta->dbi_local2base, dbip->dbi_local2base,
			SMALL_FASTF));
}

static int
checkpoint_dbi_valid(const struct db_i *dbip)
{
    /*
     * Require dbi_dir_built so db_dirbuild() scan callbacks cannot be
     * recorded as newly added objects and deleted on revert.
     */
    return (dbip && dbip->i && dbip->i->dbi_fp && !dbip->dbi_read_only &&
	    dbip->i->dbi_dir_built && db_version(dbip) >= 5);
}

static int
delta_apply(struct db_i *dbip, struct db_i *delta)
{
    if (!checkpoint_dbi_valid(dbip))
	return BRLCAD_ERROR;
    if (!delta || !delta->i || delta->dbi_read_only ||
	dbip->i->dbi_delta == delta)
	return BRLCAD_ERROR;

    int ident_dirty = delta_ident_dirty(dbip, delta);
    if (delta->i->dbi_nrec == 0 && !ident_dirty) {
	/* nothing to apply */
	return BRLCAD_OK;
    }

    int failed = 0;
    struct directory *udp = RT_DIR_NULL;

    /* Pass 1: Delete objects created after delta capture began */
    FOR_ALL_DIRECTORY_START(udp, delta) {
	if (udp->d_flags & RT_DIR_INMEM)
	    continue;
	struct directory *cdp = dir_lookup_exact(dbip, udp->d_namep);
	if (!cdp)
	    continue;
	if (!(cdp->d_flags & RT_DIR_INMEM) &&
	    cdp->d_addr != RT_DIR_PHONY_ADDR) {
	    if (db_delete(dbip, cdp) < 0)
		failed = 1;
	}
	if (db_dirdelete(dbip, cdp) < 0)
	    failed = 1;
    } FOR_ALL_DIRECTORY_END;

    /*
     * Suspend automatic mtime updates while replaying pre-images so
     * db_put_external5() neither frees delta's borrowed buffer nor
     * overwrites restored timestamps.
     */
    int prev_store_mtime = dbip->i->dbi_store_mtime;
    dbip->i->dbi_store_mtime = 0;

    /* Pass 2: Restore pre-existing modified or deleted objects */
    FOR_ALL_DIRECTORY_START(udp, delta) {
	if (!(udp->d_flags & RT_DIR_INMEM) || !udp->d_un.ptr)
	    continue;
	if (restore_delta_entry(dbip, udp) < 0) {
	    failed = 1;
	    break;
	}
    } FOR_ALL_DIRECTORY_END;

    if (failed) {
	dbip->i->dbi_store_mtime = prev_store_mtime;
	return BRLCAD_ERROR;
    }

    if (ident_dirty) {
	char *old_title = dbip->dbi_title;
	dbip->dbi_title = delta->dbi_title ? bu_strdup(delta->dbi_title) : NULL;
	if (old_title)
	    bu_free(old_title, "delta_apply dbi_title");
	dbip->dbi_local2base = delta->dbi_local2base;
	dbip->dbi_base2local = delta->dbi_base2local;
    }

    dbip->i->dbi_store_mtime = prev_store_mtime;
    if (dir_lookup_exact(delta, DB5_GLOBAL_OBJECT_NAME)) {
	struct directory *global_dp =
	    dir_lookup_exact(dbip, DB5_GLOBAL_OBJECT_NAME);
	if (global_dp) {
	    struct bu_attribute_value_set avs;
	    bu_avs_init_empty(&avs);
	    if (db5_get_attributes(dbip, &avs, global_dp) == 0) {
		const char *val =
		    bu_avs_get(&avs, DB_TIMESTAMP_ENABLE_ATTRIBUTE);
		dbip->i->dbi_store_mtime =
		    (val && BU_STR_EQUAL(val, DB_TIMESTAMP_ENABLE_VALUE)) ? 1 : 0;
	    }
	    bu_avs_free(&avs);
	} else {
	    dbip->i->dbi_store_mtime = 0;
	}
    }

    db_update_nref(dbip);
    db_sync(dbip);
    return BRLCAD_OK;
}

void
db_delta_notify(struct db_i *dbip, struct directory *dp, int mode)
{
    if (mode != DB_CB_ADDED && mode != DB_CB_PRE_WRITE &&
	mode != DB_CB_PRE_DELETE)
	return;
    if (!dbip || !dbip->i || !dbip->i->dbi_fp || !dp || !dp->d_namep)
	return;

    bu_semaphore_acquire(BU_SEM_GENERAL);
    struct db_i *delta = dbip->i->dbi_delta;
    /*
     * Track mutation count in dbi_nrec and latch dbi_read_only on
     * error so delta_apply() rejects incomplete deltas.
     */
    if (delta && !delta->dbi_read_only) {
	delta->i->dbi_nrec++;
	if (record_delta_entry(dbip, delta, dp, mode) < 0)
	    delta->dbi_read_only = 1;
    }
    bu_semaphore_release(BU_SEM_GENERAL);
}

static struct db_i *
swap_delta(struct db_i *dbip, struct db_i *next)
{
    if (!dbip || !dbip->i)
	return DBI_NULL;

    bu_semaphore_acquire(BU_SEM_GENERAL);
    struct db_i *prev = dbip->i->dbi_delta;
    dbip->i->dbi_delta = next;
    bu_semaphore_release(BU_SEM_GENERAL);

    return prev;
}

int
db_checkpoint(struct db_i *dbip)
{
    if (!checkpoint_dbi_valid(dbip))
	return BRLCAD_ERROR;

    struct db_i *delta =
	db_open_inmem_internal(dbip->i->dbi_use_comb_instance_ids);
    if (!delta)
	return BRLCAD_ERROR;

    if (delta->dbi_title)
	bu_free(delta->dbi_title, "default delta dbi_title");
    delta->dbi_title = dbip->dbi_title ? bu_strdup(dbip->dbi_title) : NULL;
    delta->dbi_local2base = dbip->dbi_local2base;
    delta->dbi_base2local = dbip->dbi_base2local;

    struct db_i *old_delta = swap_delta(dbip, delta);
    if (old_delta)
	db_close(old_delta);

    return BRLCAD_OK;
}

int
db_checkpoint_is_dirty(const struct db_i *dbip)
{
    if (!dbip || !dbip->i)
	return -1;

    bu_semaphore_acquire(BU_SEM_GENERAL);
    const struct db_i *delta = dbip->i->dbi_delta;
    int dirty = -1;
    if (delta && delta->i) {
	dirty = (delta->i->dbi_nrec > 0 || delta_ident_dirty(dbip, delta))
	    ? 1 : 0;
    }
    bu_semaphore_release(BU_SEM_GENERAL);

    return dirty;
}

int
db_checkpoint_revert(struct db_i *dbip)
{
    if (!checkpoint_dbi_valid(dbip))
	return BRLCAD_ERROR;

    int dirty = db_checkpoint_is_dirty(dbip);
    if (dirty < 0)
	return BRLCAD_ERROR;
    if (dirty == 0)
	return BRLCAD_OK;

    struct db_i *delta = swap_delta(dbip, DBI_NULL);
    if (!delta)
	return BRLCAD_ERROR;

    if (delta_apply(dbip, delta) != BRLCAD_OK) {
	delta->dbi_read_only = 1;
	struct db_i *other = swap_delta(dbip, delta);
	if (other)
	    db_close(other);
	return BRLCAD_ERROR;
    }

    db_close(delta);
    return db_checkpoint(dbip);
}

void
db_checkpoint_clear(struct db_i *dbip)
{
    struct db_i *delta = swap_delta(dbip, DBI_NULL);
    if (delta)
	db_close(delta);
}


/** @} */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
