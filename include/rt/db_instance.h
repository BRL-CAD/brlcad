/*                   D B _ I N S T A N C E . H
 * BRL-CAD
 *
 * Copyright (c) 1993-2026 United States Government as represented by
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
/** @file db_instance.h
 *
 */

#ifndef RT_DB_INSTANCE_H
#define RT_DB_INSTANCE_H

#include "common.h"

/* system headers */
#include <stdio.h> /* for FILE */

/* interface headers */
#include "bu/magic.h"
#include "bu/file.h"
#include "bu/mapped_file.h"
#include "bu/ptbl.h"
#include "bn/tol.h"
#include "rt/mem.h"
#include "rt/op.h"
#include "rt/directory.h"
#include "rt/anim.h"
#include "rt/tol.h"

__BEGIN_DECLS

struct db_i;   /* forward declaration */
struct rt_wdb; /* forward declaration */

/* Callback called when database objects are changed.  The int indicates
 * the change type (0 = mod, 1 = add, 2 = rm). ctx is a user
 * supplied context and is passed back as the last argument. For removal,
 * the name is already unlinked.  A rename reports removal of a borrowed
 * snapshot of the old entry and addition of the live entry, after the
 * new name is linked.  Removal entries expire when the callback returns.
 */
#define DB_CB_MODIFIED   0	/* run callback when modified */
#define DB_CB_ADDED      1	/* run callback when added */
#define DB_CB_REMOVED    2	/* run callback when removed */
#define DB_CB_PRE_WRITE  3	/* run callback BEFORE write */
#define DB_CB_PRE_DELETE 4	/* run callback BEFORE delete */
typedef void (*dbi_changed_t)(struct db_i *, struct directory *, int, void *);


/* Callback called when references are updated. Args are:
 *
 * 1. parent dp,
 * 2. child dp referenced by parent dp
 * 3. the child name (should be available even if the child dp is null, which can happen with references to
 * non-existent objects)
 * 4. the boolean operation used to include the child
 * 5. the matrix above the child (NULL == IDN matrix)
 * 6. dbi_u_data (generally application context set for use in these callbacks)
 *
 * There are two particular sets of callback args that have special significance:
 *
 * NULL, NULL, NULL, DB_OP_UNION, NULL == the beginning of a db_update_nref cycle
 * NULL, NULL, NULL, DB_OP_SUBTRACT, NULL == the end of a db_update_nref cycle
 *
 * NOTE:  the contents of the child name and matrix should be copied by the
 * caller if they want to make use of them - they are not references to
 * stable storage.
 *
 * NOTE:  the parent may be a non-comb object, if extrudes or other primitives
 * that reference other primitives are present in the .g - the caller should
 * be aware of that when processing the results.
 *
 * librt only stores the reference count in d_nref, but applications may
 * need more explicit awareness of the parent/child relationships.  Since
 * db_update_nref must be called in any case for librt to function
 * properly, this callback lets the parent application benefit from the
 * work db_update_nref is already doing to figure out these relationships.
 * */
typedef void (*dbi_update_nref_t)(struct db_i *, struct directory *, struct directory *, const char *, db_op_t, matp_t, void *);

/**
 * One of these structures is used to describe each separate instance
 * of a BRL-CAD model database ".g" file.
 *
 * dbi_filepath is a C-style argv array of places to search when
 * opening related files (such as data files for EBM solids or
 * texture-maps).  The array and strings are all dynamically
 * allocated.
 *
 * Note that the current working units are specified as a conversion
 * factor to/from millimeters (they are the 'base' in local2base and
 * base2local) because database dimensional values are always stored
 * as millimeters (mm).  The units conversion factor only affects the
 * display and conversion of input values.  This helps prevent error
 * accumulation and improves numerical stability when calculations are
 * made.
 *
 * TODO - make a db_i_internal struct, and move all the LIBRT ONLY
 * elements into it.  That will also give us a place to do fancier
 * database state management using things like C++ containers without
 * bothering the public API.
 */
struct db_i_internal;
struct db_i {
    uint32_t dbi_magic;         /**< @brief magic number */

    /* THESE ELEMENTS ARE AVAILABLE FOR APPLICATIONS TO READ */

    char * dbi_filename;                /**< @brief file name */
    int dbi_read_only;                  /**< @brief !0 => read only file */
    double dbi_local2base;              /**< @brief local2mm */
    double dbi_base2local;              /**< @brief unit conversion factors */
    char * dbi_title;                   /**< @brief title from IDENT rec */
    char ** dbi_filepath;               /**< @brief search path for aux file opens (convenience var) */

    /* PRIVATE librt-internal state; see src/librt/librt_private.h */
    struct db_i_internal *i;
};
#define DBI_NULL ((struct db_i *)0)
#define RT_CHECK_DBI(_p) BU_CKMAG(_p, DBI_MAGIC, "struct db_i")
#define RT_CK_DBI(_p) RT_CHECK_DBI(_p)

/* Functions for registering and unregistering callbacks with a dbip */
extern RT_EXPORT int db_add_changed_clbk(struct db_i *dbip, dbi_changed_t c, void *u_data);
extern RT_EXPORT int db_rm_changed_clbk(struct db_i *dbip, dbi_changed_t c, void *u_data);

extern RT_EXPORT int db_add_update_nref_clbk(struct db_i *dbip, dbi_update_nref_t c, void *u_data);
extern RT_EXPORT int db_rm_update_nref_clbk(struct db_i *dbip, dbi_update_nref_t c, void *u_data);

/**
 * for db_open(), open the specified file as read-only
 */
#define DB_OPEN_READONLY "r"

/**
 * for db_open(), open the specified file as read-write
 */
#define DB_OPEN_READWRITE "rw"

/**
 * Open the named database.
 *
 * The 'name' parameter specifies the file or filepath to a .g
 * geometry database file for reading and/or writing.
 *
 * The 'mode' parameter specifies whether to open read-only or in
 * read-write mode, specified via the DB_OPEN_READONLY and
 * DB_OPEN_READWRITE symbols respectively.
 *
 * As a convenience, the returned db_t structure's dbi_filepath field
 * is a C-style argv array of dirs to search when attempting to open
 * related files (such as data files for EBM solids or texture-maps).
 * The default values are "." and the directory containing the ".g"
 * file.  They may be overridden by setting the environment variable
 * BRLCAD_FILE_PATH.
 *
 * DB5 databases with automatic modification timestamps enabled record that
 * state on the _GLOBAL object and resume maintenance when opened.  Timestamp
 * maintenance is disabled by default and has no effect on DB4 databases.
 *
 * Returns:
 * DBI_NULL error
 * db_i * success
 */
RT_EXPORT extern struct db_i *
db_open(const char *name, const char *mode);

/**
 * "open" an in-memory-only database instance.  this initializes a
 * dbip for use, creating an inmem dbi_wdbp as the means to add
 * geometry to the directory (use wdb_export_external()).
 */
RT_EXPORT extern struct db_i * db_open_inmem(void);

#define DB_OPEN_INMEM_DEFAULT 0x0u
#define DB_OPEN_INMEM_COMB_INSTANCES 0x1u

/**
 * Create an in-memory database with explicit setup flags.
 *
 * Unlike db_open_inmem(), this function does not consult the process
 * environment.  The requested mode is fixed for the lifetime of the returned
 * database instance.  Returns DBI_NULL if @p flags contains unknown bits.
 */
RT_EXPORT extern struct db_i *db_open_inmem_ex(unsigned int flags);


/**
 * Create a new database containing just a header record, regardless
 * of whether the database previously existed or not, and open it for
 * reading and writing.
 *
 * This routine also calls db_dirbuild(), so the caller doesn't need
 * to.
 *
 * Returns:
 * DBI_NULL on error
 * db_i * on success
 */
RT_EXPORT extern struct db_i *
db_create(const char *name, int version);

/**
 * creates an in-memory-only database.  this is very similar to
 * db_open_inmem() with the exception that the this routine adds a
 * default _GLOBAL object.
 */
RT_EXPORT extern struct db_i * db_create_inmem(void);

/**
 * Report whether combination instance specifiers were enabled when @p dbip
 * was opened.
 *
 * This state is initialized from LIBRT_USE_COMB_INSTANCE_SPECIFIERS and is
 * fixed for the lifetime of the database instance.  Changing the environment
 * after opening a database does not change its path interpretation.
 */
RT_EXPORT extern int db_uses_instance_specifiers(const struct db_i *dbip);


/**
 * Close a database, releasing dynamic memory. Will also release the db_i
 * struct memory itself, not just the internal struct contents.  However, the
 * actual freeing of memory Waits until last user is done - db_close is a no-op
 * if dbi_uses is greater than 1.
 */
RT_EXPORT extern void db_close(struct db_i *dbip);


/**
 * Arm a lazy copy-on-write checkpoint for @p dbip. Mutated objects are
 * captured on demand in-memory.
 * Use db_checkpoint_clear() to disarm.
 *
 * Returns BRLCAD_OK on success, BRLCAD_ERROR on failure.
 */
RT_EXPORT extern int db_checkpoint(struct db_i *dbip);

/**
 * Return 1 if the database has been mutated since db_checkpoint()
 * was armed, 0 if unchanged, and -1 if no checkpoint is active / error
 */
RT_EXPORT extern int db_checkpoint_is_dirty(const struct db_i *dbip);

/**
 * Revert to the last db_checkpoint state (restoring any mutations).
 * Leaves the checkpoint active until db_checkpoint_clear().
 *
 * Returns BRLCAD_OK on success, BRLCAD_ERROR on failure.
 */
RT_EXPORT extern int db_checkpoint_revert(struct db_i *dbip);

/**
 * Disarm any active checkpoint on @p dbip and release captured pre-image data.
 */
RT_EXPORT extern void db_checkpoint_clear(struct db_i *dbip);


/**
 * Return the i-th directory hash list head for the given database instance.
 * Used by FOR_ALL_DIRECTORY_START and other iteration code.
 */
RT_EXPORT extern struct directory *db_dirptr(const struct db_i *dbip, int index);


/**
 * Convenience macros for iterating over all dp in a database instance
 */
#define FOR_ALL_DIRECTORY_START(_dp, _dbip) { int _i; \
    for (_i = RT_DBNHASH-1; _i >= 0; _i--) { \
    for ((_dp) = db_dirptr((_dbip), _i); (_dp); (_dp) = (_dp)->d_forw) {

#define FOR_ALL_DIRECTORY_END   }}}


__END_DECLS

#endif /* RT_DB_INSTANCE_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
