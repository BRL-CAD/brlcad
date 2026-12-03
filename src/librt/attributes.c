/*                    A T T R I B U T E S . C
 * BRL-CAD
 *
 * Copyright (c) 2010-2026 United States Government as represented by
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

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bu/datetime.h"
#include "bu/debug.h"
#include "bu/hash.h"
#include "bu/parallel.h"
#include "raytrace.h"
#include "librt_private.h"


int
db5_import_attributes(struct bu_attribute_value_set *avs, const struct bu_external *ap)
{
    const char *cp;
    const char *ep;
    int count = 0;
#if defined(USE_BINARY_ATTRIBUTES)
    int bcount = 0; /* for the subset of binary attributes */
#endif

    BU_CK_EXTERNAL(ap);

    BU_ASSERT(ap->ext_nbytes >= 4);

    /* First pass -- count number of attributes */
    cp = (const char *)ap->ext_buf;
    ep = (const char *)ap->ext_buf+ap->ext_nbytes;

    /* An empty "name" string (a pair of nul bytes) indicates end of
     * attribute list (for the original ASCII-valued attributes).
     */
    while (*cp != '\0') {
	if (cp >= ep) {
	    bu_log("db5_import_attributes() ran off end of buffer, database is probably corrupted\n");
	    return -1;
	}
	cp += strlen(cp)+1;	/* value */
	cp += strlen(cp)+1;	/* next name */
	count++;
    }
#if defined(USE_BINARY_ATTRIBUTES)
    /* Do we have binary attributes?  If so, they are after the last
     * ASCII attribute.
     */
    if (ep > (cp+1)) {
	/* Count binary attrs. */
	/* format is: <ascii name> NULL <binary length [network order, must be decoded]> <bytes...> */
	size_t abinlen;
	cp += 2; /* We are now at the first byte of the first binary attribute... */
	while (cp != ep) {
	    ++bcount;
	    cp += strlen(cp)+1;	/* name */
	    /* The next value is an unsigned integer of variable width
	     * (a_width: DB5HDR_WIDTHCODE_x) so how do we get its
	     * width?  We now have a new member of struct bu_external:
	     * 'unsigned char widcode'.  Note that the integer is in
	     * network order and must be properly decoded for the
	     * local architecture.
	     */
	    cp += db5_decode_length(&abinlen, (const unsigned char*)cp, ap->widcode);
	    /* account for the abinlen bytes */
	    cp += abinlen;
	}
	/* now cp should be at the end */
	count += bcount;
    } else {
	/* step to the end for the sanity check */
	++cp;
    }
    /* Ensure we're exactly at the end */
    BU_ASSERT(cp == ep);
#else
    /* Ensure we're exactly at the end */
    BU_ASSERT(cp+1 == ep);
#endif

    /* not really needed for AVS_ADD since bu_avs_add will
     * incrementally allocate as it needs it. but one alloc is better
     * than many in case there are many attributes.
     */
    bu_avs_init(avs, count, "db5_import_attributes");

    /* Second pass -- populate attributes. */

    /* Copy the values from the external buffer instead of using them
     * directly without copying.  This presumes ap will not get free'd
     * before we're done with the avs.
     */

    cp = (const char *)ap->ext_buf;
    while (*cp != '\0') {
	const char *name = cp;  /* name */
	cp += strlen(cp)+1; /* value */
	bu_avs_add(avs, name, cp);
	cp += strlen(cp)+1; /* next name */
    }
#if defined(USE_BINARY_ATTRIBUTES)
    /* Do we have binary attributes?  If so, they are after the last
     * ASCII attribute. */
    if (ep > (cp+1)) {
	/* Count binary attrs. */
	/* format is: <ascii name> NULL <binary length [network order, must be decoded]> <bytes...> */
	size_t abinlen;
	cp += 2; /* We are now at the first byte of the first binary
		  * attribute...
		  */
	while (cp != ep) {
	    const char *name = cp;  /* name */
	    cp += strlen(cp)+1;	/* name */
	    cp += db5_decode_length(&abinlen, (const unsigned char*)cp, ap->widcode);
	    /* now decode for the abinlen bytes */
	    decode_binary_attribute(abinlen, (const unsigned char*)cp);
	    cp += abinlen;
	}
	/* now cp should be at the end */
    } else {
	/* step to the end for the sanity check */
	++cp;
    }
    /* Ensure we're exactly at the end */
    BU_ASSERT(cp == ep);
#else
    BU_ASSERT(cp+1 == ep);
#endif

    BU_ASSERT(avs->count <= avs->max);
    BU_ASSERT((size_t)avs->count == (size_t)count);

    if (bu_debug & BU_DEBUG_AVS) {
	bu_avs_print(avs, "db5_import_attributes");
    }
    return avs->count;
}


void
db5_export_attributes(struct bu_external *ext, const struct bu_attribute_value_set *avs)
{
    size_t need = 0;
    const struct bu_attribute_value_pair *avpp;
    char *cp;
    size_t i;
    size_t len;

    BU_CK_AVS(avs);
    BU_EXTERNAL_INIT(ext);

    if (avs->count <= 0) {
	return;
    }

    if (bu_debug & BU_DEBUG_AVS) {
	bu_avs_print(avs, "db5_export_attributes");
    }

    /* First pass -- determine how much space is required */
    need = 0;
    avpp = avs->avp;
    for (i = 0; i < avs->count; i++, avpp++) {
	if (avpp->name) {
	    need += strlen(avpp->name);
	}
	need += 1; /* include room for nul byte */
	if (avpp->value) {
	    need += strlen(avpp->value);
	}
	need += 1; /* include room for nul byte */
    }
    /* include a final nul byte */
    need += 1;

    if (need <= 1) {
	/* nothing to do */
	return;
    }

    ext->ext_nbytes = need;
    ext->ext_buf = (uint8_t*)bu_calloc(1, need, "external attributes");

    /* Second pass -- store in external form */
    cp = (char *)ext->ext_buf;
    avpp = avs->avp;
    for (i = 0; i < avs->count; i++, avpp++) {
	if (avpp->name) {
	    len = strlen(avpp->name);
	    memcpy(cp, avpp->name, len);
	    cp += len;
	}
	*(cp++) = '\0'; /* pad nul byte */

	if (avpp->value) {
	    len = strlen(avpp->value);
	    memcpy(cp, avpp->value, strlen(avpp->value));
	    cp += len;
	}
	*(cp++) = '\0'; /* pad nul byte */
    }
    *(cp++) = '\0'; /* final nul byte */

    /* sanity check */
    need = cp - ((char *)ext->ext_buf);
    BU_ASSERT(need == ext->ext_nbytes);
}


static int
db_timestamp_parse(int64_t *timestamp, const char *value)
{
    char *end = NULL;
    intmax_t parsed;

    if (!timestamp || !value)
	return DB_TIMESTAMP_MISSING;
    if (!value[0])
	return DB_TIMESTAMP_INVALID;

    errno = 0;
    parsed = strtoimax(value, &end, 10);
    if (errno == ERANGE || end == value || *end != '\0' || parsed < 0 || parsed > INT64_MAX)
	return DB_TIMESTAMP_INVALID;

    *timestamp = (int64_t)parsed;
    return DB_TIMESTAMP_OK;
}


struct db_timestamp_cache_entry {
    int64_t timestamp;
    int status;
};


static int
db_timestamp_cache_lookup(int64_t *timestamp, const struct db_i *dbip,
			  const struct directory *dp)
{
    struct db_timestamp_cache_entry *entry;
    int status = DB_TIMESTAMP_ERROR;

    bu_semaphore_acquire(dbip->i->dbi_mtime_cache_sem);
    if (!dbip->i->dbi_mtime_cache)
	goto done;

    entry = (struct db_timestamp_cache_entry *)bu_hash_get(
	dbip->i->dbi_mtime_cache, (const uint8_t *)&dp, sizeof(dp));
    if (!entry)
	goto done;

    if (entry->status == DB_TIMESTAMP_OK)
	*timestamp = entry->timestamp;
    status = entry->status;

done:
    bu_semaphore_release(dbip->i->dbi_mtime_cache_sem);
    return status;
}


static void
db_timestamp_cache_store(const struct db_i *dbip, const struct directory *dp,
			 int64_t timestamp, int status)
{
    struct db_timestamp_cache_entry *entry;

    if (status != DB_TIMESTAMP_OK && status != DB_TIMESTAMP_MISSING &&
	status != DB_TIMESTAMP_INVALID)
	return;

    bu_semaphore_acquire(dbip->i->dbi_mtime_cache_sem);
    if (!dbip->i->dbi_mtime_cache)
	dbip->i->dbi_mtime_cache = bu_hash_create((unsigned long)dbip->i->dbi_nrec);
    if (!dbip->i->dbi_mtime_cache)
	goto done;

    entry = (struct db_timestamp_cache_entry *)bu_hash_get(
	dbip->i->dbi_mtime_cache, (const uint8_t *)&dp, sizeof(dp));
    if (!entry) {
	BU_GET(entry, struct db_timestamp_cache_entry);
	if (bu_hash_set(dbip->i->dbi_mtime_cache,
		(const uint8_t *)&dp, sizeof(dp), entry) < 0) {
	    BU_PUT(entry, struct db_timestamp_cache_entry);
	    goto done;
	}
    }
    entry->timestamp = timestamp;
    entry->status = status;

done:
    bu_semaphore_release(dbip->i->dbi_mtime_cache_sem);
}


void
db_timestamp_cache_invalidate(struct db_i *dbip, const struct directory *dp)
{
    struct db_timestamp_cache_entry *entry;

    if (!dbip || !dp)
	return;

    bu_semaphore_acquire(dbip->i->dbi_mtime_cache_sem);
    if (!dbip->i->dbi_mtime_cache)
	goto done;

    entry = (struct db_timestamp_cache_entry *)bu_hash_get(
	dbip->i->dbi_mtime_cache, (const uint8_t *)&dp, sizeof(dp));
    if (!entry)
	goto done;

    bu_hash_rm(dbip->i->dbi_mtime_cache, (const uint8_t *)&dp, sizeof(dp));
    BU_PUT(entry, struct db_timestamp_cache_entry);

done:
    bu_semaphore_release(dbip->i->dbi_mtime_cache_sem);
}


void
db_timestamp_cache_destroy(struct db_i_internal *i)
{
    struct bu_hash_entry *hash_entry;

    if (!i)
	return;

    bu_semaphore_acquire(i->dbi_mtime_cache_sem);
    if (!i->dbi_mtime_cache)
	goto done;

    hash_entry = bu_hash_next(i->dbi_mtime_cache, NULL);
    while (hash_entry) {
	struct db_timestamp_cache_entry *entry =
	    (struct db_timestamp_cache_entry *)bu_hash_value(hash_entry, NULL);
	hash_entry = bu_hash_next(i->dbi_mtime_cache, hash_entry);
	BU_PUT(entry, struct db_timestamp_cache_entry);
    }
    bu_hash_destroy(i->dbi_mtime_cache);
    i->dbi_mtime_cache = NULL;

done:
    bu_semaphore_release(i->dbi_mtime_cache_sem);
}


static int
db_timestamp_read(int64_t *timestamp, const struct db_i *dbip,
		  const struct directory *dp)
{
    struct bu_attribute_value_set avs;
    int64_t parsed = 0;
    int status;

    status = db_timestamp_cache_lookup(timestamp, dbip, dp);
    if (status != DB_TIMESTAMP_ERROR)
	return status;

    bu_avs_init_empty(&avs);
    if (db5_get_attributes(dbip, &avs, dp) < 0)
	return DB_TIMESTAMP_ERROR;

    status = db_timestamp_parse(&parsed,
	bu_avs_get(&avs, db5_standard_attribute(ATTR_TIMESTAMP)));
    bu_avs_free(&avs);
    db_timestamp_cache_store(dbip, dp, parsed, status);
    if (status == DB_TIMESTAMP_OK)
	*timestamp = parsed;
    return status;
}


int
db5_update_mtime(struct bu_external *ep, struct db_i *dbip)
{
    struct bu_attribute_value_set avs;
    struct bu_external attributes;
    struct bu_external updated;
    struct db5_raw_internal raw;
    struct bu_vls value = BU_VLS_INIT_ZERO;
    const char *old_value;
    int64_t old_timestamp;
    int64_t timestamp;

    RT_CK_DBI(dbip);
    BU_CK_EXTERNAL(ep);

    if (!dbip->i->dbi_store_mtime)
	return 0;

    if (db5_get_raw_internal_ptr(&raw, ep->ext_buf) == NULL)
	return -1;

    bu_avs_init_empty(&avs);
    if (raw.attributes.ext_buf && db5_import_attributes(&avs, &raw.attributes) < 0)
	return -1;

    timestamp = bu_gettime();
    if (timestamp < 0) {
	bu_avs_free(&avs);
	return -1;
    }

    old_value = bu_avs_get(&avs, db5_standard_attribute(ATTR_TIMESTAMP));
    if (db_timestamp_parse(&old_timestamp, old_value) == DB_TIMESTAMP_OK && timestamp <= old_timestamp) {
	if (old_timestamp == INT64_MAX) {
	    bu_avs_free(&avs);
	    return -1;
	}
	timestamp = old_timestamp + 1;
    }

    bu_vls_printf(&value, "%" PRId64, timestamp);
    (void)bu_avs_add(&avs, db5_standard_attribute(ATTR_TIMESTAMP), bu_vls_cstr(&value));
    db5_export_attributes(&attributes, &avs);
    BU_EXTERNAL_INIT(&updated);
    db5_export_object3(&updated,
		       raw.h_dli,
		       (const char *)raw.name.ext_buf,
		       raw.h_name_hidden,
		       &attributes,
		       &raw.body,
		       raw.major_type, raw.minor_type,
		       raw.a_zzz, raw.b_zzz);

    bu_vls_free(&value);
    bu_avs_free(&avs);
    bu_free_external(&attributes);
    bu_free_external(ep);
    *ep = updated;
    return 0;
}


int
db5_replace_attributes(struct directory *dp, struct bu_attribute_value_set *avsp, struct db_i *dbip)
{
    struct bu_external ext;
    struct db5_raw_internal raw;
    struct bu_external attr;
    struct bu_external ext2;
    int ret;

    RT_CK_DIR(dp);
    BU_CK_AVS(avsp);
    RT_CK_DBI(dbip);

    if (RT_G_DEBUG&RT_DEBUG_DB) {
	bu_log("db5_replace_attributes(%s) dbip=%p\n",
	       dp->d_namep, (void *)dbip);
	bu_avs_print(avsp, "new attributes");
    }

    if (dbip->dbi_read_only) {
	bu_log("db5_replace_attributes(%s):  READ-ONLY file\n",
	       dbip->dbi_filename);
	return -1;
    }

    BU_ASSERT(dbip->i->dbi_version == 5);

    if (db_get_external(&ext, dp, dbip) < 0)
	return -2;		/* FAIL */

    if (db5_get_raw_internal_ptr(&raw, ext.ext_buf) == NULL) {
	bu_log("db5_replace_attributes(%s):  import failure\n",
	       dp->d_namep);
	bu_free_external(&ext);
	return -3;
    }

    db5_export_attributes(&attr, avsp);
    BU_EXTERNAL_INIT(&ext2);
    db5_export_object3(&ext2,
		       raw.h_dli,
		       dp->d_namep,
		       raw.h_name_hidden,
		       &attr,
		       &raw.body,
		       raw.major_type, raw.minor_type,
		       raw.a_zzz, raw.b_zzz);

    /* Write it */
    ret = db_put_external5(&ext2, dp, dbip);
    if (ret < 0) bu_log("db5_replace_attributes(%s):  db_put_external5() failure\n",
			dp->d_namep);

    bu_free_external(&attr);
    bu_free_external(&ext2);
    bu_free_external(&ext);		/* 'raw' is now invalid */
    bu_avs_free(avsp);

    return ret;
}


int
db5_update_attributes(struct directory *dp, struct bu_attribute_value_set *avsp, struct db_i *dbip)
{
    struct bu_external ext;
    struct db5_raw_internal raw;
    struct bu_attribute_value_set old_avs;
    struct bu_external attr;
    struct bu_external ext2;
    int ret;

    RT_CK_DIR(dp);
    BU_CK_AVS(avsp);
    RT_CK_DBI(dbip);

    if (RT_G_DEBUG&RT_DEBUG_DB) {
	bu_log("db5_update_attributes(%s) dbip=%p\n",
	       dp->d_namep, (void *)dbip);
	bu_avs_print(avsp, "new attributes");
    }

    if (dbip->dbi_read_only) {
	bu_log("db5_update_attributes(%s):  READ-ONLY file\n",
	       dbip->dbi_filename);
	return -1;
    }

    BU_ASSERT(dbip->i->dbi_version == 5);

    if (db_get_external(&ext, dp, dbip) < 0)
	return -2;		/* FAIL */

    if (db5_get_raw_internal_ptr(&raw, ext.ext_buf) == NULL) {
	bu_log("db5_update_attributes(%s):  import failure\n",
	       dp->d_namep);
	bu_free_external(&ext);
	return -3;
    }

    /* db5_import_attributes will allocate space */
    bu_avs_init_empty(&old_avs);

    if (raw.attributes.ext_buf) {
	if (db5_import_attributes(&old_avs, &raw.attributes) < 0) {
	    bu_log("db5_update_attributes(%s):  mal-formed attributes in database\n",
		   dp->d_namep);
	    bu_avs_free(&old_avs);
	    bu_free_external(&ext);
	    return -8;
	}
    }

    /* set the material_id field using the material given by the
     * material_name field
     */
    const char *material_name = bu_avs_get(avsp, "material_name");
    if (material_name != NULL && !BU_STR_EQUAL(material_name, "(null)") && !BU_STR_EQUAL(material_name, "del")) {
	struct directory *material_dp = db_lookup(dbip, material_name, LOOKUP_QUIET);
	if (material_dp != RT_DIR_NULL) {
	    struct rt_db_internal intern;
	    struct rt_material_internal *material_ip;
	    if (rt_db_get_internal(&intern, material_dp, dbip, NULL) >= 0) {
		if (intern.idb_minor_type == DB5_MINORTYPE_BRLCAD_MATERIAL) {
		    material_ip = (struct rt_material_internal *) intern.idb_ptr;
		    const char *id_string = bu_avs_get(&material_ip->physicalProperties, "id");
		    // the material_id will only be set if the material object has an id field set
		    if (id_string != NULL) {
			bu_avs_add(avsp, "material_id", id_string);
		    }
		}
	    }
	}
    }

    bu_avs_merge(&old_avs, avsp);

    db5_export_attributes(&attr, &old_avs);
    BU_EXTERNAL_INIT(&ext2);
    db5_export_object3(&ext2,
		       raw.h_dli,
		       dp->d_namep,
		       raw.h_name_hidden,
		       &attr,
		       &raw.body,
		       raw.major_type, raw.minor_type,
		       raw.a_zzz, raw.b_zzz);

    /* Write it */
    ret = db_put_external5(&ext2, dp, dbip);
    if (ret < 0) {
	bu_log("db5_update_attributes(%s):  db_put_external5() failure\n", dp->d_namep);
    }

    bu_free_external(&attr);
    bu_free_external(&ext2);
    bu_free_external(&ext); /* 'raw' is now invalid */
    bu_avs_free(&old_avs);
    bu_avs_free(avsp);

    return ret;
}


int
db5_update_attribute(const char *obj_name, const char *name, const char *value, struct db_i *dbip)
{
    struct directory *dp;
    struct bu_attribute_value_set avs;

    RT_CK_DBI(dbip);
    if ((dp = db_lookup(dbip, obj_name, LOOKUP_NOISY)) == RT_DIR_NULL)
	return -1;

    bu_avs_init(&avs, 2, "db5_update_attribute");
    bu_avs_add(&avs, name, value);

    return db5_update_attributes(dp, &avs, dbip);
}


int db5_update_ident(struct db_i *dbip, const char *title, double local2mm)
{
    struct bu_attribute_value_set avs;
    struct directory *dp;
    struct bu_vls units = BU_VLS_INIT_ZERO;
    int ret;
    char *old_title = NULL;

    RT_CK_DBI(dbip);

    if (!isfinite(local2mm) || local2mm <= 0.0)
	return -1;
    if (!title) title = "";

    if ((dp = db_lookup(dbip, DB5_GLOBAL_OBJECT_NAME, LOOKUP_QUIET)) == RT_DIR_NULL) {
	struct bu_external global;
	unsigned char minor_type=0;

	bu_log("db5_update_ident() WARNING: %s object is missing, creating new one.\nYou may have lost important global state when you deleted this object.\n",
	       DB5_GLOBAL_OBJECT_NAME);

	/* OK, make one. Will be empty to start, updated below. */
	db5_export_object3(&global,
			   DB5HDR_HFLAGS_DLI_APPLICATION_DATA_OBJECT,
			   DB5_GLOBAL_OBJECT_NAME, DB5HDR_HFLAGS_HIDDEN_OBJECT, NULL, NULL,
			   DB5_MAJORTYPE_ATTRIBUTE_ONLY, 0,
			   DB5_ZZZ_UNCOMPRESSED, DB5_ZZZ_UNCOMPRESSED);

	dp = db_diradd(dbip, DB5_GLOBAL_OBJECT_NAME, RT_DIR_PHONY_ADDR, 0, 0, (void *)&minor_type);
	dp->d_major_type = DB5_MAJORTYPE_ATTRIBUTE_ONLY;
	if (db_put_external(&global, dp, dbip) < 0) {
	    bu_log("db5_update_ident() unable to create replacement %s object!\n", DB5_GLOBAL_OBJECT_NAME);
	    bu_free_external(&global);
	    return -1;
	}
	bu_free_external(&global);
    }

    bu_vls_printf(&units, "%.25e", local2mm);

    bu_avs_init(&avs, 4, "db5_update_ident");
    bu_avs_add(&avs, "title", title);
    bu_avs_add(&avs, "units", bu_vls_addr(&units));

    ret = db5_update_attributes(dp, &avs, dbip);
    bu_vls_free(&units);
    bu_avs_free(&avs);
    if (ret < 0) return ret;

    /* protect from losing memory & freeing what we're about to dup */
    if (dbip->dbi_title) {
	old_title = dbip->dbi_title;
    }
    dbip->dbi_title = bu_strdup(title);
    if (old_title) {
	bu_free(old_title, "replaced dbi_title with new");
    }
    dbip->dbi_local2base = local2mm;
    dbip->dbi_base2local = 1.0 / local2mm;

    return ret;
}


int
db5_fwrite_ident(FILE *fp, const char *title, double local2mm)
{
    struct bu_attribute_value_set avs;
    struct bu_vls units = BU_VLS_INIT_ZERO;
    struct bu_external out;
    struct bu_external attr;
    int result;

    if (local2mm <= 0) {
	bu_log("db5_fwrite_ident(%s, %g) local2mm <= 0\n",
	       title, local2mm);
	return -1;
    }

    /* First, write the header object */
    db5_export_object3(&out, DB5HDR_HFLAGS_DLI_HEADER_OBJECT,
		       NULL, 0, NULL, NULL,
		       DB5_MAJORTYPE_RESERVED, 0,
		       DB5_ZZZ_UNCOMPRESSED, DB5_ZZZ_UNCOMPRESSED);

    result = bu_fwrite_external(fp, &out);
    bu_free_external(&out);
    if (result < 0) {
	return -1;
    }

    /* Second, create the attribute-only object */
    bu_vls_printf(&units, "%.25e", local2mm);

    bu_avs_init(&avs, 4, "db5_fwrite_ident");
    bu_avs_add(&avs, "title", title);
    bu_avs_add(&avs, "units", bu_vls_addr(&units));

    db5_export_attributes(&attr, &avs);
    db5_export_object3(&out, DB5HDR_HFLAGS_DLI_APPLICATION_DATA_OBJECT,
		       DB5_GLOBAL_OBJECT_NAME, DB5HDR_HFLAGS_HIDDEN_OBJECT, &attr, NULL,
		       DB5_MAJORTYPE_ATTRIBUTE_ONLY, 0,
		       DB5_ZZZ_UNCOMPRESSED, DB5_ZZZ_UNCOMPRESSED);

    result = bu_fwrite_external(fp, &out);
    bu_free_external(&out);
    bu_free_external(&attr);
    bu_avs_free(&avs);
    bu_vls_free(&units);
    if (result < 0) {
	return -1;
    }

    return 0;
}


struct db_timestamp_walk {
    const struct db_i *dbip;
    struct bu_hash_tbl *visited;
    int64_t newest;
};


static int db_timestamp_object(struct db_timestamp_walk *walk, const struct directory *dp);


static int
db_timestamp_tree(struct db_timestamp_walk *walk, const union tree *tree)
{
    struct directory *member;
    int status;

    if (!tree)
	return DB_TIMESTAMP_OK;

    RT_CK_TREE(tree);
    switch (tree->tr_op) {
	case OP_NOP:
	    return DB_TIMESTAMP_OK;
	case OP_DB_LEAF:
	    member = db_lookup((struct db_i *)walk->dbip, tree->tr_l.tl_name, LOOKUP_QUIET);
	    if (member == RT_DIR_NULL)
		return DB_TIMESTAMP_ERROR;
	    return db_timestamp_object(walk, member);
	case OP_NOT:
	case OP_GUARD:
	case OP_XNOP:
	    return db_timestamp_tree(walk, tree->tr_b.tb_left);
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	case OP_XOR:
	    status = db_timestamp_tree(walk, tree->tr_b.tb_left);
	    if (status != DB_TIMESTAMP_OK)
		return status;
	    return db_timestamp_tree(walk, tree->tr_b.tb_right);
	default:
	    return DB_TIMESTAMP_ERROR;
    }
}


static int
db_timestamp_object(struct db_timestamp_walk *walk, const struct directory *dp)
{
    struct rt_db_internal intern;
    int64_t timestamp;
    int status;

    if (bu_hash_get(walk->visited, (const uint8_t *)&dp, sizeof(dp)))
	return DB_TIMESTAMP_OK;
    if (bu_hash_set(walk->visited, (const uint8_t *)&dp, sizeof(dp), walk) < 0)
	return DB_TIMESTAMP_ERROR;

    status = db_timestamp_read(&timestamp, walk->dbip, dp);
    if (status != DB_TIMESTAMP_OK)
	return status;

    if (timestamp > walk->newest)
	walk->newest = timestamp;

    if (!(dp->d_flags & RT_DIR_COMB))
	return DB_TIMESTAMP_OK;

    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, walk->dbip, NULL) < 0)
	return DB_TIMESTAMP_ERROR;

    status = db_timestamp_tree(walk,
	((const struct rt_comb_internal *)intern.idb_ptr)->tree);
    rt_db_free_internal(&intern);
    return status;
}


int
db_timestamp(int64_t *object_timestamp, int64_t *tree_timestamp,
	     const struct db_i *dbip, const struct directory *dp)
{
    struct db_timestamp_walk walk;
    int64_t direct_timestamp;
    int status;

    if ((!object_timestamp && !tree_timestamp) || !dbip || !dp ||
	db_version(dbip) != 5)
	return DB_TIMESTAMP_ERROR;

    status = db_timestamp_read(&direct_timestamp, dbip, dp);
    if (status != DB_TIMESTAMP_OK)
	return status;

    if (!tree_timestamp) {
	*object_timestamp = direct_timestamp;
	return DB_TIMESTAMP_OK;
    }

    walk.dbip = dbip;
    walk.newest = -1;
    walk.visited = bu_hash_create((unsigned long)dbip->i->dbi_nrec);
    if (!walk.visited)
	return DB_TIMESTAMP_ERROR;
    status = db_timestamp_object(&walk, dp);
    bu_hash_destroy(walk.visited);
    if (status == DB_TIMESTAMP_OK) {
	if (object_timestamp)
	    *object_timestamp = direct_timestamp;
	*tree_timestamp = walk.newest;
    }
    return status;
}


int
db_timestamp_touch(struct db_i *dbip, struct directory *dp)
{
    struct bu_attribute_value_set avs;
    struct bu_vls timestamp_value = BU_VLS_INIT_ZERO;
    const char *mtime = db5_standard_attribute(ATTR_TIMESTAMP);
    const char *old_value;
    int64_t old_timestamp;
    int64_t timestamp;
    int ret;

    if (!dbip || !dp || db_version(dbip) != 5 || dbip->dbi_read_only)
	return DB_TIMESTAMP_ERROR;
    if (!dbip->i->dbi_store_mtime)
	return DB_TIMESTAMP_DISABLED;

    bu_avs_init_empty(&avs);
    if (db5_get_attributes(dbip, &avs, dp) < 0) {
	bu_avs_free(&avs);
	return DB_TIMESTAMP_ERROR;
    }

    timestamp = bu_gettime();
    if (timestamp < 0) {
	bu_avs_free(&avs);
	return DB_TIMESTAMP_ERROR;
    }
    old_value = bu_avs_get(&avs, mtime);
    if (db_timestamp_parse(&old_timestamp, old_value) == DB_TIMESTAMP_OK &&
	timestamp <= old_timestamp) {
	if (old_timestamp == INT64_MAX) {
	    bu_avs_free(&avs);
	    return DB_TIMESTAMP_ERROR;
	}
	timestamp = old_timestamp + 1;
    }

    bu_vls_printf(&timestamp_value, "%" PRId64, timestamp);
    (void)bu_avs_add(&avs, mtime, bu_vls_cstr(&timestamp_value));
    bu_vls_free(&timestamp_value);

    dbip->i->dbi_store_mtime = 0;
    ret = db5_replace_attributes(dp, &avs, dbip);
    dbip->i->dbi_store_mtime = 1;
    return ret < 0 ? DB_TIMESTAMP_ERROR : DB_TIMESTAMP_OK;
}


enum db_timestamp_action {
    DB_TIMESTAMP_INITIALIZE,
    DB_TIMESTAMP_RESET,
    DB_TIMESTAMP_CLEAR
};


static int
db_timestamp_set_marker(struct db_i *dbip, int enabled)
{
    struct bu_attribute_value_set avs;
    struct directory *dp;
    const char *value;

    dp = db_lookup(dbip, DB5_GLOBAL_OBJECT_NAME, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return DB_TIMESTAMP_ERROR;

    bu_avs_init_empty(&avs);
    if (db5_get_attributes(dbip, &avs, dp) < 0) {
	bu_avs_free(&avs);
	return DB_TIMESTAMP_ERROR;
    }

    value = bu_avs_get(&avs, DB_TIMESTAMP_ENABLE_ATTRIBUTE);
    if (enabled) {
	if (value && BU_STR_EQUAL(value, DB_TIMESTAMP_ENABLE_VALUE)) {
	    bu_avs_free(&avs);
	    return DB_TIMESTAMP_OK;
	}
	(void)bu_avs_add(&avs, DB_TIMESTAMP_ENABLE_ATTRIBUTE, DB_TIMESTAMP_ENABLE_VALUE);
    } else {
	if (!value) {
	    bu_avs_free(&avs);
	    return DB_TIMESTAMP_OK;
	}
	(void)bu_avs_remove(&avs, DB_TIMESTAMP_ENABLE_ATTRIBUTE);
    }

    return db5_replace_attributes(dp, &avs, dbip) < 0 ?
	DB_TIMESTAMP_ERROR : DB_TIMESTAMP_OK;
}


static int
db_timestamp_apply(struct db_i *dbip, int64_t timestamp,
		   enum db_timestamp_action action, size_t *changed)
{
    struct directory *dp;
    struct bu_vls timestamp_value = BU_VLS_INIT_ZERO;
    const char *mtime = db5_standard_attribute(ATTR_TIMESTAMP);
    size_t count = 0;
    int previous_enabled;
    int status = DB_TIMESTAMP_OK;

    if (changed)
	*changed = 0;
    if (!dbip || db_version(dbip) != 5 || dbip->dbi_read_only)
	return DB_TIMESTAMP_ERROR;

    if (action != DB_TIMESTAMP_CLEAR && timestamp < 0) {
	timestamp = bu_gettime();
	if (timestamp < 0)
	    return DB_TIMESTAMP_ERROR;
    }
    if (action != DB_TIMESTAMP_CLEAR)
	bu_vls_printf(&timestamp_value, "%" PRId64, timestamp);

    previous_enabled = dbip->i->dbi_store_mtime;
    dbip->i->dbi_store_mtime = 0;
    if (action == DB_TIMESTAMP_CLEAR &&
	db_timestamp_set_marker(dbip, 0) != DB_TIMESTAMP_OK) {
	dbip->i->dbi_store_mtime = previous_enabled;
	status = DB_TIMESTAMP_ERROR;
	goto done;
    }

    FOR_ALL_DIRECTORY_START(dp, dbip)
	struct bu_attribute_value_set avs;
	const char *value;

	bu_avs_init_empty(&avs);
	if (db5_get_attributes(dbip, &avs, dp) < 0) {
	    bu_avs_free(&avs);
	    status = DB_TIMESTAMP_ERROR;
	    break;
	}
	value = bu_avs_get(&avs, mtime);
	if ((action == DB_TIMESTAMP_INITIALIZE && value) ||
	    (action == DB_TIMESTAMP_CLEAR && !value)) {
	    bu_avs_free(&avs);
	    continue;
	}

	if (action == DB_TIMESTAMP_CLEAR)
	    (void)bu_avs_remove(&avs, mtime);
	else
	    (void)bu_avs_add(&avs, mtime, bu_vls_cstr(&timestamp_value));

	if (db5_replace_attributes(dp, &avs, dbip) < 0) {
	    status = DB_TIMESTAMP_ERROR;
	    break;
	}
	count++;
    FOR_ALL_DIRECTORY_END;

    if (action == DB_TIMESTAMP_CLEAR) {
	dbip->i->dbi_store_mtime = 0;
    } else if (status == DB_TIMESTAMP_OK &&
	db_timestamp_set_marker(dbip, 1) == DB_TIMESTAMP_OK) {
	dbip->i->dbi_store_mtime = 1;
    } else {
	dbip->i->dbi_store_mtime = previous_enabled;
	status = DB_TIMESTAMP_ERROR;
    }

done:
    bu_vls_free(&timestamp_value);
    if (changed)
	*changed = count;
    return status;
}


int
db_timestamp_initialize(struct db_i *dbip, int64_t timestamp, size_t *initialized)
{
    return db_timestamp_apply(dbip, timestamp, DB_TIMESTAMP_INITIALIZE, initialized);
}


int
db_timestamp_reset(struct db_i *dbip, int64_t timestamp, size_t *reset)
{
    return db_timestamp_apply(dbip, timestamp, DB_TIMESTAMP_RESET, reset);
}


int
db_timestamp_clear(struct db_i *dbip, size_t *cleared)
{
    return db_timestamp_apply(dbip, 0, DB_TIMESTAMP_CLEAR, cleared);
}


#if defined(USE_BINARY_ATTRIBUTES)
void
decode_binary_attribute(const size_t len, const unsigned char *cp)
{
}
#endif

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
