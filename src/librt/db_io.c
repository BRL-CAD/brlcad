/*                         D B _ I O . C
 * BRL-CAD
 *
 * Copyright (c) 1988-2026 United States Government as represented by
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
/** @addtogroup db4 */
/** @{ */
/** @file librt/db_io.c
 *
 * v4 database read/write I/O routines
 *
 */

#include "common.h"

#include <string.h>
#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif
#include "bio.h"

#include "bu/parallel.h"
#include "bu/interrupt.h"
#include "vmath.h"
#include "rt/db4.h"
#include "rt/db_internal.h"
#include "rt/db_io.h"
#include "raytrace.h"
#include "librt_private.h"


/**
 * Reads 'count' bytes at file offset 'offset' into buffer at 'addr'.
 * A wrapper for the UNIX read() sys-call that takes into account
 * syscall semaphores, stdio-only machines, and in-memory buffering.
 *
 * Returns -
 * 0 OK
 * -1 FAILURE
 */
int
db_read(const struct db_i *dbip, void *addr, size_t count, b_off_t offset)
/* byte count */
/* byte offset from start of file */
{
    size_t got;
    int ret;

    RT_CK_DBI(dbip);

    if (RT_G_DEBUG&RT_DEBUG_DB) {
	bu_log("db_read(dbip=%p, addr=%p, count=%zu., offset=%jd)\n",
	       (void *)dbip, addr, count, (intmax_t)offset);
    }

    if (count == 0) {
	return -1;
    }
    if (offset+count > (size_t)dbip->i->dbi_eof) {
	/* Attempt to read off the end of the file */
	bu_log("db_read(%s) ERROR offset=%jd, count=%zu, dbi_eof=%jd\n",
	       dbip->dbi_filename,
	       (intmax_t)offset, count, (intmax_t)dbip->i->dbi_eof);
	return -1;
    }
    if (dbip->i->dbi_inmem) {
	memcpy(addr, ((char *)dbip->i->dbi_inmem) + offset, count);
	return 0;
    }
    bu_semaphore_acquire(BU_SEM_SYSCALL);

    ret = bu_fseek(dbip->i->dbi_fp, offset, 0);
    if (ret)
	bu_bomb("db_read: fseek error\n");
    got = (size_t)fread(addr, 1, count, dbip->i->dbi_fp);

    bu_semaphore_release(BU_SEM_SYSCALL);

    if (got != count) {
	perror(dbip->dbi_filename);
	bu_log("db_read(%s):  read error.  Wanted %zu, got %zu bytes\n", dbip->dbi_filename, count, got);
	return -1;
    }
    return 0;			/* OK */
}


const unsigned char *
db_external_view(const struct db_i *dbip, const struct directory *dp,
		 size_t *nbytes)
{
    size_t bytes;

    if (nbytes)
	*nbytes = 0;
    if (!dbip || !dp || !nbytes)
	return NULL;
    RT_CK_DBI(dbip);
    RT_CK_DIR(dp);

    if (db_version(dbip) < 5) {
	if (dp->d_len > SIZE_MAX / sizeof(union record))
	    return NULL;
	bytes = dp->d_len * sizeof(union record);
    } else {
	bytes = dp->d_len;
    }
    if (!bytes)
	return NULL;

    if (dp->d_flags & RT_DIR_INMEM) {
	if (!dp->d_un.ptr)
	    return NULL;
	*nbytes = bytes;
	return (const unsigned char *)dp->d_un.ptr;
    }
    if (dp->d_addr == RT_DIR_PHONY_ADDR || !dbip->i ||
	!dbip->i->dbi_inmem || dp->d_addr < 0)
	return NULL;
    if ((size_t)dp->d_addr > (size_t)dbip->i->dbi_eof ||
	bytes > (size_t)dbip->i->dbi_eof - (size_t)dp->d_addr)
	return NULL;

    *nbytes = bytes;
    return (const unsigned char *)dbip->i->dbi_inmem + dp->d_addr;
}


union record *
db_getmrec(const struct db_i *dbip, const struct directory *dp)
{
    union record *where;

    RT_CK_DBI(dbip);
    RT_CK_DIR(dp);

    if (db_version(dbip) > 4) {
	/* can't get an mrec on a v5 */
	return (union record *)NULL;
    }

    if (RT_G_DEBUG&RT_DEBUG_DB)
	bu_log("db_getmrec(%s) %p, %p\n", dp->d_namep, (void *)dbip, (void *)dp);

    if (dp->d_addr == RT_DIR_PHONY_ADDR)
	return (union record *)0;	/* was dummy DB entry */
    where = (union record *)bu_malloc(
	dp->d_len * sizeof(union record),
	"db_getmrec record[]");

    if (dp->d_flags & RT_DIR_INMEM) {
	memcpy((char *)where, dp->d_un.ptr, dp->d_len * sizeof(union record));
	return where;
    }

    if (db_read(dbip, (char *)where,
		dp->d_len * sizeof(union record),
		dp->d_addr) < 0) {
	bu_free((void *)where, "db_getmrec record[]");
	return (union record *)0;	/* VERY BAD */
    }
    return where;
}


int
db_get(const struct db_i *dbip, const struct directory *dp, union record *where, b_off_t offset, size_t len)
{

    RT_CK_DBI(dbip);
    RT_CK_DIR(dp);

    if (RT_G_DEBUG&RT_DEBUG_DB) {
	bu_log("db_get(%s) %p, %p %p off=%jd len=%zu\n",
	       dp->d_namep, (void *)dbip, (void *)dp, (void *)where, (intmax_t)offset, len);
    }

    if (dp->d_addr == RT_DIR_PHONY_ADDR) {
	where->u_id = '\0';	/* undefined id */
	return -1;
    }
    if (offset < 0 || len+(size_t)offset > dp->d_len) {
	bu_log("db_get(%s):  xfer %jd..%jd exceeds 0..%zu\n",
	       dp->d_namep, (intmax_t)offset, (intmax_t)offset+len, dp->d_len);
	where->u_id = '\0';	/* undefined id */
	return -1;
    }

    if (dp->d_flags & RT_DIR_INMEM) {
	memcpy((char *)where,
	       ((char *)dp->d_un.ptr) + offset * sizeof(union record),
	       len * sizeof(union record));
	return 0;		/* OK */
    }

    if (db_read(dbip, (char *)where, len * sizeof(union record),
		dp->d_addr + offset * sizeof(union record)) < 0) {
	where->u_id = '\0';	/* undefined id */
	return -1;
    }
    return 0;			/* OK */
}


int
db_write(struct db_i *dbip, const void *addr, size_t count, b_off_t offset)
{
    register size_t got;

    RT_CK_DBI(dbip);

    if (RT_G_DEBUG&RT_DEBUG_DB) {
	bu_log("db_write(dbip=%p, addr=%p, count=%zu., offset=%jd)\n",
	       (void *)dbip, addr, count, (intmax_t)offset);
    }

    if (dbip->dbi_read_only) {
	bu_log("db_write(%s):  READ-ONLY file\n", dbip->dbi_filename);
	return -1;
    }
    if (count == 0) {
	return -1;
    }
    if (dbip->i->dbi_inmem) {
	bu_log("db_write() in memory?\n");
	return -1;
    }
    bu_semaphore_acquire(BU_SEM_SYSCALL);
    bu_interrupt_suspend();

    (void)bu_fseek(dbip->i->dbi_fp, offset, 0);
    got = fwrite(addr, 1, count, dbip->i->dbi_fp);
    fflush(dbip->i->dbi_fp);

    bu_interrupt_restore();
    bu_semaphore_release(BU_SEM_SYSCALL);
    if (got != count) {
	perror("db_write");
	bu_log("db_write(%s):  write error.  Wanted %zu, got %zu bytes.\nFile forced read-only.\n",
	       dbip->dbi_filename, count, got);
	dbip->dbi_read_only = 1;
	return -1;
    }
    return 0;			/* OK */
}


int
db_put(struct db_i *dbip, const struct directory *dp, union record *where, b_off_t offset, size_t len)
{
    RT_CK_DBI(dbip);
    RT_CK_DIR(dp);

    if (RT_G_DEBUG&RT_DEBUG_DB)
	bu_log("db_put(%s) %p, %p %p off=%jd len=%zu\n",
	       dp->d_namep, (void *)dbip, (void *)dp, (void *)where, (intmax_t)offset, len);

    if ((len+(size_t)offset) > dp->d_len) {
	bu_log("db_put(%s):  xfer %jd..%jd exceeds 0..%zu\n",
	       dp->d_namep, (intmax_t)offset, (intmax_t)offset+len, dp->d_len);
	return -1;
    }

    if (dp->d_flags & RT_DIR_INMEM) {
	db_notify_changed(dbip, (struct directory *)dp, DB_CB_PRE_WRITE);
	memcpy(((char *)dp->d_un.ptr) + offset * sizeof(union record),
	       (char *)where,
	       len * sizeof(union record));
	return 0;		/* OK */
    }

    if (dbip->dbi_read_only) {
	bu_log("db_put(%s):  READ-ONLY file\n",
	       dbip->dbi_filename);
	return -1;
    }

    db_notify_changed(dbip, (struct directory *)dp, DB_CB_PRE_WRITE);

    if (db_write(dbip, (char *)where, len * sizeof(union record),
		 dp->d_addr + offset * sizeof(union record)) < 0) {
	return -1;
    }
    return 0;
}


int
db_get_external(register struct bu_external *ep, const struct directory *dp, const struct db_i *dbip)
{
    RT_CK_DBI(dbip);
    RT_CK_DIR(dp);
    if (RT_G_DEBUG&RT_DEBUG_DB) bu_log("db_get_external(%s) ep=%p, dbip=%p, dp=%p\n",
				    dp->d_namep, (void *)ep, (void *)dbip, (void *)dp);

    if ((dp->d_flags & RT_DIR_INMEM) == 0 && dp->d_addr == RT_DIR_PHONY_ADDR)
	return -1;		/* was dummy DB entry */

    BU_EXTERNAL_INIT(ep);
    if (db_version(dbip) < 5)
	ep->ext_nbytes = dp->d_len * sizeof(union record);
    else
	ep->ext_nbytes = dp->d_len;
    ep->ext_buf = (uint8_t *)bu_malloc(ep->ext_nbytes, "db_get_ext ext_buf");

    if (dp->d_flags & RT_DIR_INMEM) {
	memcpy((char *)ep->ext_buf, dp->d_un.ptr, ep->ext_nbytes);
	return 0;
    }

    if (db_read(dbip, (char *)ep->ext_buf, ep->ext_nbytes, dp->d_addr) < 0) {
	bu_free(ep->ext_buf, "db_get_ext ext_buf");
	ep->ext_buf = (uint8_t *)NULL;
	ep->ext_nbytes = 0;
	return -1;	/* VERY BAD */
    }
    return 0;
}


int
db_put_external(struct bu_external *ep, struct directory *dp, struct db_i *dbip)
{

    RT_CK_DBI(dbip);
    RT_CK_DIR(dp);
    BU_CK_EXTERNAL(ep);
    if (RT_G_DEBUG&RT_DEBUG_DB) bu_log("db_put_external(%s) ep=%p, dbip=%p, dp=%p\n",
				    dp->d_namep, (void *)ep, (void *)dbip, (void *)dp);


    if (dbip->dbi_read_only) {
	bu_log("db_put_external(%s):  READ-ONLY file\n",
	       dbip->dbi_filename);
	return -1;
    }

    if (db_version(dbip) == 5)
	return db_put_external5(ep, dp, dbip);

    if (db_version(dbip) < 5) {
	size_t ngran;

	db_notify_changed(dbip, dp, DB_CB_PRE_WRITE);

	ngran = (ep->ext_nbytes+sizeof(union record)-1)/sizeof(union record);
	if (ngran != dp->d_len) {
	    if (dp->d_addr != RT_DIR_PHONY_ADDR) {
		if (db_delete(dbip, dp))
		    return -2;
	    }
	    if (db_alloc(dbip, dp, ngran)) {
		return -3;
	    }
	}
	/* Sanity check */
	if (ngran != dp->d_len) {
	    bu_log("db_put_external(%s) ngran=%zu != dp->d_len %zu\n",
		   dp->d_namep, ngran, dp->d_len);
	    bu_bomb("db_io.c: db_put_external()");
	}

	db_wrap_v4_external(ep, dp->d_namep);
    } else
	bu_bomb("db_put_external(): unknown database version\n");

    if (dp->d_flags & RT_DIR_INMEM) {
	memcpy(dp->d_un.ptr, (char *)ep->ext_buf, ep->ext_nbytes);
    } else if (db_write(dbip, (char *)ep->ext_buf, ep->ext_nbytes, dp->d_addr) < 0) {
	return -1;
    }

    db_notify_changed(dbip, dp, DB_CB_MODIFIED);
    return 0;
}


void
db_notify_changed(struct db_i *dbip, struct directory *dp, int mode)
{
    struct bu_ptbl *callbacks;

    if (!dbip || !dbip->i || !dp)
	return;

    db_timestamp_cache_invalidate(dbip, dp);
    if (dbip->i->dbi_delta)
	db_delta_notify(dbip, dp, mode);
    callbacks = &dbip->i->dbi_changed_clbks;
    if (!BU_PTBL_IS_INITIALIZED(callbacks))
	return;
    for (size_t i = 0; i < BU_PTBL_LEN(callbacks); i++) {
	struct dbi_changed_clbk *callback =
	    (struct dbi_changed_clbk *)BU_PTBL_GET(callbacks, i);
	callback->f(dbip, dp, mode, callback->u_data);
    }
}


int
db_fwrite_external(FILE *fp, const char *name, struct bu_external *ep)
{

    if (RT_G_DEBUG&RT_DEBUG_DB) bu_log("db_fwrite_external(%s) ep=%p\n", name, (void *)ep);

    BU_CK_EXTERNAL(ep);

    db_wrap_v4_external(ep, name);

    return bu_fwrite_external(fp, ep);
}

int
db_add_changed_clbk(struct db_i *dbip, dbi_changed_t c, void *u_data)
{
    if (!dbip || !c)
	return -1;
    struct dbi_changed_clbk *cb;
    BU_GET(cb, struct dbi_changed_clbk);
    cb->f = c;
    cb->u_data = u_data;
    bu_ptbl_ins(&dbip->i->dbi_changed_clbks, (long *)cb);
    return 0;
}

int
db_rm_changed_clbk(struct db_i *dbip, dbi_changed_t c, void *u_data)
{
    if (!dbip || !c)
	return -1;
    struct bu_ptbl rm_clbks = BU_PTBL_INIT_ZERO;
    for (size_t i = 0; i < BU_PTBL_LEN(&dbip->i->dbi_changed_clbks); i++) {
	struct dbi_changed_clbk *cb = (struct dbi_changed_clbk *)BU_PTBL_GET(&dbip->i->dbi_changed_clbks, i);
	if (cb->f == c) {
	    if (u_data == NULL || u_data == cb->u_data) {
		bu_ptbl_ins(&rm_clbks, (long *)cb);
	    }
	}
    }
    int rm_cnt = 0;
    for (size_t i = 0; i < BU_PTBL_LEN(&rm_clbks); i++) {
	struct dbi_changed_clbk *cb = (struct dbi_changed_clbk *)BU_PTBL_GET(&rm_clbks, i);
	bu_ptbl_rm(&dbip->i->dbi_changed_clbks, (long *)cb);
	BU_PUT(cb, struct dbi_changed_clbk);
	rm_cnt++;
    }
    bu_ptbl_free(&rm_clbks);

    return rm_cnt;
}

int
db_add_update_nref_clbk(struct db_i *dbip, dbi_update_nref_t c, void *u_data)
{
    if (!dbip || !c)
	return -1;
    struct dbi_update_nref_clbk *cb;
    BU_GET(cb, struct dbi_update_nref_clbk);
    cb->f = c;
    cb->u_data = u_data;
    bu_ptbl_ins(&dbip->i->dbi_update_nref_clbks, (long *)cb);
    return 0;
}

int
db_rm_update_nref_clbk(struct db_i *dbip, dbi_update_nref_t c, void *u_data)
{
    if (!dbip || !c)
	return -1;
    struct bu_ptbl rm_clbks = BU_PTBL_INIT_ZERO;
    for (size_t i = 0; i < BU_PTBL_LEN(&dbip->i->dbi_update_nref_clbks); i++) {
	struct dbi_update_nref_clbk *cb = (struct dbi_update_nref_clbk *)BU_PTBL_GET(&dbip->i->dbi_update_nref_clbks, i);
	if (cb->f == c) {
	    if (u_data == NULL || u_data == cb->u_data) {
		bu_ptbl_ins(&rm_clbks, (long *)cb);
	    }
	}
    }
    int rm_cnt = 0;
    for (size_t i = 0; i < BU_PTBL_LEN(&rm_clbks); i++) {
	struct dbi_update_nref_clbk *cb = (struct dbi_update_nref_clbk *)BU_PTBL_GET(&rm_clbks, i);
	bu_ptbl_rm(&dbip->i->dbi_update_nref_clbks, (long *)cb);
	BU_PUT(cb, struct dbi_update_nref_clbk);
	rm_cnt++;
    }
    bu_ptbl_free(&rm_clbks);

    return rm_cnt;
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
