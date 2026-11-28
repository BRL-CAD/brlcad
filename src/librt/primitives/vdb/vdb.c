/*                          V D B . C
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
/** @addtogroup primitives */
/** @{ */
/** @file primitives/vdb/vdb.c
 *
 * Persistent manifest support for sparse OpenVDB data.  This file has no
 * OpenVDB dependency; geometry evaluation belongs in a separate backend.
 */
/** @} */

#include "common.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "bu/cv.h"
#include "bu/malloc.h"
#include "bu/opt.h"
#include "bu/str.h"
#include "bn/mat.h"
#include "raytrace.h"
#include "rt/primitives/vdb.h"


/*
 * DB5 body version 1, in byte order:
 *
 *   u32 magic ("VDB1"), wire version, header bytes, schema version,
 *       mode, interpolation, flags, source bytes, grid bytes, reserved;
 *   f64 iso value, grid-to-model[16];
 *   u8  SHA-256[32];
 *   u8  source[source bytes], grid[grid bytes].
 *
 * Integers and IEEE doubles are big-endian.  Strings are not terminated.
 * The fixed header is 208 bytes; exact body sizing rejects silent trailers.
 */
#define VDB_WIRE_MAGIC 0x56444231u /* VDB1 */
#define VDB_WIRE_VERSION 1u
#define VDB_WIRE_FLAG_SHA256 0x00000001u
#define VDB_WIRE_U32_COUNT 10u
#define VDB_WIRE_DOUBLE_COUNT (1u + ELEMENTS_PER_MAT)
#define VDB_WIRE_HEADER_SIZE \
    (VDB_WIRE_U32_COUNT * SIZEOF_NETWORK_LONG + \
     VDB_WIRE_DOUBLE_COUNT * SIZEOF_NETWORK_DOUBLE + RT_VDB_SHA256_LEN)
#define VDB_WIRE_MAX_STRING_BYTES (1024u * 1024u)


static void
vdb_validation_message(struct bu_vls *messages, const char *message)
{
    if (!messages)
	return;
    if (bu_vls_strlen(messages))
	bu_vls_strcat(messages, "; ");
    bu_vls_strcat(messages, message);
}


static const char *
vdb_mode_name(rt_vdb_mode mode)
{
    switch (mode) {
	case RT_VDB_MODE_MEDIUM:
	    return "medium";
	case RT_VDB_MODE_LEVEL_SET:
	    return "level_set";
	case RT_VDB_MODE_ISOVALUE:
	    return "isovalue";
    }
    return "invalid";
}


static int
vdb_mode_parse(const char *value, rt_vdb_mode *mode)
{
    if (BU_STR_EQUAL(value, "medium"))
	*mode = RT_VDB_MODE_MEDIUM;
    else if (BU_STR_EQUAL(value, "level_set"))
	*mode = RT_VDB_MODE_LEVEL_SET;
    else if (BU_STR_EQUAL(value, "isovalue"))
	*mode = RT_VDB_MODE_ISOVALUE;
    else
	return 0;
    return 1;
}


static const char *
vdb_interpolation_name(rt_vdb_interpolation interpolation)
{
    switch (interpolation) {
	case RT_VDB_INTERP_NEAREST:
	    return "nearest";
	case RT_VDB_INTERP_LINEAR:
	    return "linear";
	case RT_VDB_INTERP_QUADRATIC:
	    return "quadratic";
    }
    return "invalid";
}


static int
vdb_interpolation_parse(const char *value, rt_vdb_interpolation *interpolation)
{
    if (BU_STR_EQUAL(value, "nearest"))
	*interpolation = RT_VDB_INTERP_NEAREST;
    else if (BU_STR_EQUAL(value, "linear"))
	*interpolation = RT_VDB_INTERP_LINEAR;
    else if (BU_STR_EQUAL(value, "quadratic"))
	*interpolation = RT_VDB_INTERP_QUADRATIC;
    else
	return 0;
    return 1;
}


static void
vdb_internal_init(struct rt_vdb_internal *vdb)
{
    memset(vdb, 0, sizeof(*vdb));
    vdb->magic = RT_VDB_INTERNAL_MAGIC;
    vdb->schema_version = RT_VDB_SCHEMA_VERSION;
    bu_vls_init(&vdb->source);
    bu_vls_init(&vdb->grid);
    vdb->mode = RT_VDB_MODE_MEDIUM;
    vdb->interpolation = RT_VDB_INTERP_LINEAR;
    MAT_IDN(vdb->grid2model);
}


static void
vdb_internal_clear(struct rt_vdb_internal *vdb)
{
    bu_vls_free(&vdb->source);
    bu_vls_free(&vdb->grid);
    memset(vdb, 0, sizeof(*vdb));
}


static void
vdb_internal_copy(struct rt_vdb_internal *dest,
	const struct rt_vdb_internal *src)
{
    dest->schema_version = src->schema_version;
    bu_vls_strcpy(&dest->source, bu_vls_addr(&src->source));
    bu_vls_strcpy(&dest->grid, bu_vls_addr(&src->grid));
    dest->mode = src->mode;
    dest->interpolation = src->interpolation;
    dest->iso_value = src->iso_value;
    MAT_COPY(dest->grid2model, src->grid2model);
    dest->digest_present = src->digest_present;
    memcpy(dest->digest, src->digest, RT_VDB_SHA256_LEN);
}


static int
vdb_matrix_valid(const mat_t mat)
{
    mat_t inverse;
    size_t i;

    for (i = 0; i < ELEMENTS_PER_MAT; i++)
	if (!isfinite(mat[i]))
	    return 0;
    /* Ray traversal assumes an affine map.  Tolerating even a very small
     * projective term is unsafe because its effect grows with position. */
    if (mat[12] != 0.0 || mat[13] != 0.0 || mat[14] != 0.0)
	return 0;
    if (mat[15] == 0.0 || !bn_mat_inverse(inverse, mat))
	return 0;
    for (i = 0; i < ELEMENTS_PER_MAT; i++)
	if (!isfinite(inverse[i]))
	    return 0;
    return 1;
}


int
rt_vdb_validate(const struct rt_vdb_internal *vdb, struct bu_vls *messages)
{
    size_t i;
    int errors = 0;

    if (!vdb) {
	vdb_validation_message(messages, "missing VDB internal");
	return 1;
    }
    if (vdb->magic != RT_VDB_INTERNAL_MAGIC) {
	vdb_validation_message(messages, "invalid VDB internal magic");
	return 1;
    }
    if (vdb->schema_version != RT_VDB_SCHEMA_VERSION) {
	vdb_validation_message(messages, "unsupported schema version");
	errors++;
    }
    if (bu_vls_strlen(&vdb->source) > VDB_WIRE_MAX_STRING_BYTES) {
	vdb_validation_message(messages, "source reference is too long");
	errors++;
    }
    if (bu_vls_strlen(&vdb->grid) > VDB_WIRE_MAX_STRING_BYTES) {
	vdb_validation_message(messages, "grid name is too long");
	errors++;
    }
    if (vdb->mode < RT_VDB_MODE_MEDIUM ||
	    vdb->mode > RT_VDB_MODE_ISOVALUE) {
	vdb_validation_message(messages, "unknown VDB mode");
	errors++;
    }
    if (vdb->interpolation < RT_VDB_INTERP_NEAREST ||
	    vdb->interpolation > RT_VDB_INTERP_QUADRATIC) {
	vdb_validation_message(messages, "unknown interpolation mode");
	errors++;
    }
    if (!isfinite(vdb->iso_value)) {
	vdb_validation_message(messages, "iso value is not finite");
	errors++;
    }
    if (!vdb_matrix_valid(vdb->grid2model)) {
	vdb_validation_message(messages, "model transform is not finite, affine, and invertible");
	errors++;
    }
    if (vdb->digest_present != 0 && vdb->digest_present != 1) {
	vdb_validation_message(messages, "invalid digest-present flag");
	errors++;
    } else if (!vdb->digest_present) {
	for (i = 0; i < RT_VDB_SHA256_LEN; i++) {
	    if (vdb->digest[i]) {
		vdb_validation_message(messages, "absent digest has nonzero bytes");
		errors++;
		break;
	    }
	}
    }

    return errors ? 1 : 0;
}


int
rt_vdb_functab_validate(struct bu_vls *messages,
	const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    const struct rt_vdb_internal *vdb;

    RT_CK_DB_INTERNAL(ip);
    vdb = (const struct rt_vdb_internal *)ip->idb_ptr;
    return rt_vdb_validate(vdb, messages);
}


int
rt_vdb_prep(struct soltab *stp, struct rt_db_internal *ip,
	struct rt_i *rtip)
{
    const struct rt_vdb_internal *vdb;

    RT_CK_SOLTAB(stp);
    RT_CK_DB_INTERNAL(ip);
    if (rtip)
	RT_CK_RTI(rtip);
    vdb = (const struct rt_vdb_internal *)ip->idb_ptr;
    RT_VDB_CK_MAGIC(vdb);
    stp->st_specific = NULL;

    if (!bu_vls_strlen(&vdb->source))
	bu_log("VDB '%s' has no source file\n", stp->st_name);
    else if (vdb->mode == RT_VDB_MODE_MEDIUM)
	bu_log("VDB '%s' is participating media and has no LIBRT surface shot implementation\n",
		stp->st_name);
    else
	bu_log("VDB '%s' surface evaluation requires the OpenVDB backend\n",
		stp->st_name);
    return -1;
}


int
rt_vdb_shot(struct soltab *stp, struct xray *ray,
	struct application *ap, struct seg *seghead)
{
    if (stp)
	RT_CK_SOLTAB(stp);
    if (ray)
	RT_CK_RAY(ray);
    if (ap)
	RT_CK_APPLICATION(ap);
    (void)seghead;

    /* No backend means no surface segments.  Medium mode is not a surface. */
    return 0;
}


void
rt_vdb_norm(struct hit *hitp, struct soltab *stp, struct xray *ray)
{
    if (!hitp)
	return;
    RT_CK_HIT(hitp);
    if (stp)
	RT_CK_SOLTAB(stp);
    if (ray) {
	RT_CK_RAY(ray);
	VJOIN1(hitp->hit_point, ray->r_pt, hitp->hit_dist, ray->r_dir);
    }
    VSETALL(hitp->hit_normal, 0.0);
}


int
rt_vdb_bbox(struct rt_db_internal *ip, point_t *min, point_t *max,
	const struct bn_tol *UNUSED(tol))
{
    const struct rt_vdb_internal *vdb;

    RT_CK_DB_INTERNAL(ip);
    vdb = (const struct rt_vdb_internal *)ip->idb_ptr;
    RT_VDB_CK_MAGIC(vdb);
    if (min)
	VSETALL(*min, 0.0);
    if (max)
	VSETALL(*max, 0.0);

    /* Grid bounds require reading metadata through the future backend. */
    return -1;
}


void
rt_vdb_free(struct soltab *stp)
{
    if (!stp)
	return;
    RT_CK_SOLTAB(stp);
    stp->st_specific = NULL;
}


static void
vdb_put_u32(unsigned char **cursor, uint32_t value)
{
    (*cursor)[0] = (unsigned char)(value >> 24);
    (*cursor)[1] = (unsigned char)(value >> 16);
    (*cursor)[2] = (unsigned char)(value >> 8);
    (*cursor)[3] = (unsigned char)value;
    *cursor += SIZEOF_NETWORK_LONG;
}


static uint32_t
vdb_get_u32(const unsigned char **cursor)
{
    const unsigned char *p = *cursor;
    uint32_t value = ((uint32_t)p[0] << 24) |
	((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    *cursor += SIZEOF_NETWORK_LONG;
    return value;
}


static void
vdb_put_double(unsigned char **cursor, double value)
{
    bu_cv_htond(*cursor, (const unsigned char *)&value, 1);
    *cursor += SIZEOF_NETWORK_DOUBLE;
}


static double
vdb_get_double(const unsigned char **cursor)
{
    double value;
    bu_cv_ntohd((unsigned char *)&value, *cursor, 1);
    *cursor += SIZEOF_NETWORK_DOUBLE;
    return value;
}


static int
vdb_vls_from_bytes(struct bu_vls *dest, const unsigned char *bytes, size_t len)
{
    char *text;

    if (memchr(bytes, '\0', len))
	return 0;
    text = (char *)bu_calloc(len + 1, 1, "VDB wire string");
    if (len)
	memcpy(text, bytes, len);
    bu_vls_strcpy(dest, text);
    bu_free(text, "VDB wire string");
    return 1;
}


int
rt_vdb_export5(struct bu_external *ep, const struct rt_db_internal *ip,
	double local2mm, const struct db_i *dbip)
{
    const struct rt_vdb_internal *vdb;
    unsigned char *cursor;
    size_t source_len;
    size_t grid_len;
    size_t total;
    double wire_mat[ELEMENTS_PER_MAT];
    size_t i;

    if (dbip)
	RT_CK_DBI(dbip);
    BU_CK_EXTERNAL(ep);
    RT_CK_DB_INTERNAL(ip);
    if (ip->idb_type != ID_VDB || !isfinite(local2mm) || local2mm <= 0.0)
	return -1;
    vdb = (const struct rt_vdb_internal *)ip->idb_ptr;
    RT_VDB_CK_MAGIC(vdb);
    if (rt_vdb_validate(vdb, NULL))
	return -1;

    source_len = bu_vls_strlen(&vdb->source);
    grid_len = bu_vls_strlen(&vdb->grid);
    if (source_len > SIZE_MAX - VDB_WIRE_HEADER_SIZE ||
	grid_len > SIZE_MAX - VDB_WIRE_HEADER_SIZE - source_len)
	return -1;
    total = VDB_WIRE_HEADER_SIZE + source_len + grid_len;
    ep->ext_nbytes = total;
    ep->ext_buf = (uint8_t *)bu_calloc(1, total, "VDB external");
    cursor = (unsigned char *)ep->ext_buf;

    vdb_put_u32(&cursor, VDB_WIRE_MAGIC);
    vdb_put_u32(&cursor, VDB_WIRE_VERSION);
    vdb_put_u32(&cursor, (uint32_t)VDB_WIRE_HEADER_SIZE);
    vdb_put_u32(&cursor, vdb->schema_version);
    vdb_put_u32(&cursor, (uint32_t)vdb->mode);
    vdb_put_u32(&cursor, (uint32_t)vdb->interpolation);
    vdb_put_u32(&cursor, vdb->digest_present ? VDB_WIRE_FLAG_SHA256 : 0u);
    vdb_put_u32(&cursor, (uint32_t)source_len);
    vdb_put_u32(&cursor, (uint32_t)grid_len);
    vdb_put_u32(&cursor, 0u);
    vdb_put_double(&cursor, (double)vdb->iso_value);

    for (i = 0; i < ELEMENTS_PER_MAT; i++)
	wire_mat[i] = (double)vdb->grid2model[i];
    wire_mat[15] /= local2mm;
    if (!isfinite(wire_mat[15]) || ZERO(wire_mat[15])) {
	bu_free_external(ep);
	return -1;
    }
    for (i = 0; i < ELEMENTS_PER_MAT; i++)
	vdb_put_double(&cursor, wire_mat[i]);
    if (vdb->digest_present)
	memcpy(cursor, vdb->digest, RT_VDB_SHA256_LEN);
    cursor += RT_VDB_SHA256_LEN;
    memcpy(cursor, bu_vls_addr(&vdb->source), source_len);
    cursor += source_len;
    memcpy(cursor, bu_vls_addr(&vdb->grid), grid_len);

    return 0;
}


int
rt_vdb_import5(struct rt_db_internal *ip, const struct bu_external *ep,
	const mat_t mat, const struct db_i *dbip)
{
    const unsigned char *cursor;
    const unsigned char *strings;
    struct rt_vdb_internal *vdb = NULL;
    uint32_t header_size;
    uint32_t flags;
    uint32_t source_len;
    uint32_t grid_len;
    uint32_t reserved;
    uint32_t mode;
    uint32_t interpolation;
    size_t expected;
    size_t i;
    mat_t transformed;

    if (dbip)
	RT_CK_DBI(dbip);
    BU_CK_EXTERNAL(ep);
    RT_CK_DB_INTERNAL(ip);
    if (!ep->ext_buf || ep->ext_nbytes < VDB_WIRE_HEADER_SIZE)
	return -1;

    cursor = (const unsigned char *)ep->ext_buf;
    if (vdb_get_u32(&cursor) != VDB_WIRE_MAGIC ||
	vdb_get_u32(&cursor) != VDB_WIRE_VERSION)
	return -1;
    header_size = vdb_get_u32(&cursor);
    if (header_size != VDB_WIRE_HEADER_SIZE)
	return -1;

    BU_ALLOC(vdb, struct rt_vdb_internal);
    vdb_internal_init(vdb);
    vdb->schema_version = vdb_get_u32(&cursor);
    mode = vdb_get_u32(&cursor);
    interpolation = vdb_get_u32(&cursor);
    flags = vdb_get_u32(&cursor);
    source_len = vdb_get_u32(&cursor);
    grid_len = vdb_get_u32(&cursor);
    reserved = vdb_get_u32(&cursor);
    if (mode > (uint32_t)RT_VDB_MODE_ISOVALUE ||
	interpolation > (uint32_t)RT_VDB_INTERP_QUADRATIC ||
	(flags & ~VDB_WIRE_FLAG_SHA256) || reserved ||
	source_len > VDB_WIRE_MAX_STRING_BYTES ||
	grid_len > VDB_WIRE_MAX_STRING_BYTES)
	goto import_error;
    vdb->mode = (rt_vdb_mode)mode;
    vdb->interpolation = (rt_vdb_interpolation)interpolation;

    vdb->iso_value = (fastf_t)vdb_get_double(&cursor);
    for (i = 0; i < ELEMENTS_PER_MAT; i++)
	vdb->grid2model[i] = (fastf_t)vdb_get_double(&cursor);
    vdb->digest_present = (flags & VDB_WIRE_FLAG_SHA256) ? 1 : 0;
    memcpy(vdb->digest, cursor, RT_VDB_SHA256_LEN);
    cursor += RT_VDB_SHA256_LEN;
    if (!vdb->digest_present)
	memset(vdb->digest, 0, RT_VDB_SHA256_LEN);

    if (source_len > SIZE_MAX - header_size ||
	grid_len > SIZE_MAX - header_size - source_len)
	goto import_error;
    expected = header_size + (size_t)source_len + (size_t)grid_len;
    if (expected != ep->ext_nbytes)
	goto import_error;
    strings = (const unsigned char *)ep->ext_buf + header_size;
    if (!vdb_vls_from_bytes(&vdb->source, strings, source_len) ||
	!vdb_vls_from_bytes(&vdb->grid, strings + source_len, grid_len))
	goto import_error;

    if (mat) {
	bn_mat_mul(transformed, mat, vdb->grid2model);
	MAT_COPY(vdb->grid2model, transformed);
    }
    if (rt_vdb_validate(vdb, NULL))
	goto import_error;

    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_VDB;
    ip->idb_meth = &OBJ[ID_VDB];
    ip->idb_ptr = (void *)vdb;
    return 0;

import_error:
    vdb_internal_clear(vdb);
    bu_free(vdb, "VDB import");
    return -1;
}


void
rt_vdb_ifree(struct rt_db_internal *ip)
{
    struct rt_vdb_internal *vdb;

    RT_CK_DB_INTERNAL(ip);
    if (!ip->idb_ptr)
	return;
    vdb = (struct rt_vdb_internal *)ip->idb_ptr;
    RT_VDB_CK_MAGIC(vdb);
    vdb_internal_clear(vdb);
    bu_free(vdb, "VDB internal");
    ip->idb_ptr = NULL;
    ip->idb_type = ID_NULL;
}


static void
vdb_digest_string(char digest_string[RT_VDB_SHA256_LEN * 2 + 1],
	const struct rt_vdb_internal *vdb)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;

    if (!vdb->digest_present) {
	bu_strlcpy(digest_string, "none", RT_VDB_SHA256_LEN * 2 + 1);
	return;
    }
    for (i = 0; i < RT_VDB_SHA256_LEN; i++) {
	digest_string[i * 2] = hex[vdb->digest[i] >> 4];
	digest_string[i * 2 + 1] = hex[vdb->digest[i] & 0x0f];
    }
    digest_string[RT_VDB_SHA256_LEN * 2] = '\0';
}


static void
vdb_matrix_to_vls(struct bu_vls *str, const mat_t mat)
{
    size_t i;

    for (i = 0; i < ELEMENTS_PER_MAT; i++) {
	if (i)
	    bu_vls_putc(str, ' ');
	bu_vls_printf(str, "%.17g", mat[i]);
    }
}


int
rt_vdb_describe(struct bu_vls *str, const struct rt_db_internal *ip,
	int verbose, double UNUSED(mm2local))
{
    const struct rt_vdb_internal *vdb;
    char digest_string[RT_VDB_SHA256_LEN * 2 + 1];

    BU_CK_VLS(str);
    RT_CK_DB_INTERNAL(ip);
    vdb = (const struct rt_vdb_internal *)ip->idb_ptr;
    RT_VDB_CK_MAGIC(vdb);
    bu_vls_strcat(str, "OpenVDB grid (VDB)\n");
    if (!verbose)
	return 0;

    vdb_digest_string(digest_string, vdb);
    bu_vls_printf(str, "\tsource: %s\n\tgrid: %s\n\tmode: %s%s\n",
	bu_vls_addr(&vdb->source), bu_vls_addr(&vdb->grid),
	vdb_mode_name(vdb->mode),
	vdb->mode == RT_VDB_MODE_MEDIUM ? " (participating medium, not a surface)" : "");
    bu_vls_printf(str, "\tinterpolation: %s\n\tiso value: %.17g\n",
	vdb_interpolation_name(vdb->interpolation), vdb->iso_value);
    bu_vls_printf(str, "\tschema: %u\n\tSHA-256: %s\n\tgrid-to-model: ",
	vdb->schema_version, digest_string);
    vdb_matrix_to_vls(str, vdb->grid2model);
    bu_vls_putc(str, '\n');
    return 0;
}


int
rt_vdb_get(struct bu_vls *logstr, const struct rt_db_internal *intern,
	const char *attr)
{
    const struct rt_vdb_internal *vdb;
    struct bu_vls encoded_source = BU_VLS_INIT_ZERO;
    struct bu_vls encoded_grid = BU_VLS_INIT_ZERO;
    char digest_string[RT_VDB_SHA256_LEN * 2 + 1];

    BU_CK_VLS(logstr);
    RT_CK_DB_INTERNAL(intern);
    vdb = (const struct rt_vdb_internal *)intern->idb_ptr;
    RT_VDB_CK_MAGIC(vdb);
    vdb_digest_string(digest_string, vdb);

    if (!attr) {
	bu_vls_printf(logstr, "vdb schema %u source %s grid %s mode %s interpolation %s iso %.17g mat {",
	    vdb->schema_version,
	    bu_vls_encode(&encoded_source, bu_vls_addr(&vdb->source)),
	    bu_vls_encode(&encoded_grid, bu_vls_addr(&vdb->grid)),
	    vdb_mode_name(vdb->mode),
	    vdb_interpolation_name(vdb->interpolation), vdb->iso_value);
	vdb_matrix_to_vls(logstr, vdb->grid2model);
	bu_vls_printf(logstr, "} digest %s", digest_string);
    } else if (BU_STR_EQUAL(attr, "schema")) {
	bu_vls_printf(logstr, "%u", vdb->schema_version);
    } else if (BU_STR_EQUAL(attr, "source") || BU_STR_EQUAL(attr, "file") ||
	BU_STR_EQUAL(attr, "F")) {
	bu_vls_strcpy(logstr, bu_vls_addr(&vdb->source));
    } else if (BU_STR_EQUAL(attr, "grid") || BU_STR_EQUAL(attr, "G")) {
	bu_vls_strcpy(logstr, bu_vls_addr(&vdb->grid));
    } else if (BU_STR_EQUAL(attr, "mode")) {
	bu_vls_strcpy(logstr, vdb_mode_name(vdb->mode));
    } else if (BU_STR_EQUAL(attr, "interpolation") ||
	BU_STR_EQUAL(attr, "interp")) {
	bu_vls_strcpy(logstr, vdb_interpolation_name(vdb->interpolation));
    } else if (BU_STR_EQUAL(attr, "iso") || BU_STR_EQUAL(attr, "isovalue")) {
	bu_vls_printf(logstr, "%.17g", vdb->iso_value);
    } else if (BU_STR_EQUAL(attr, "mat") || BU_STR_EQUAL(attr, "M")) {
	vdb_matrix_to_vls(logstr, vdb->grid2model);
    } else if (BU_STR_EQUAL(attr, "digest") || BU_STR_EQUAL(attr, "sha256")) {
	bu_vls_strcpy(logstr, digest_string);
    } else {
	bu_vls_printf(logstr, "ERROR: unknown VDB attribute '%s'", attr);
	bu_vls_free(&encoded_source);
	bu_vls_free(&encoded_grid);
	return BRLCAD_ERROR;
    }
    bu_vls_free(&encoded_source);
    bu_vls_free(&encoded_grid);
    return BRLCAD_OK;
}


static int
vdb_hex_value(char c)
{
    if (c >= '0' && c <= '9')
	return c - '0';
    c = (char)tolower((unsigned char)c);
    if (c >= 'a' && c <= 'f')
	return c - 'a' + 10;
    return -1;
}


static int
vdb_digest_parse(struct rt_vdb_internal *vdb, const char *value)
{
    size_t i;

    if (!value[0] || BU_STR_EQUAL(value, "none")) {
	vdb->digest_present = 0;
	memset(vdb->digest, 0, RT_VDB_SHA256_LEN);
	return 1;
    }
    if (strlen(value) != RT_VDB_SHA256_LEN * 2)
	return 0;
    for (i = 0; i < RT_VDB_SHA256_LEN; i++) {
	int high = vdb_hex_value(value[i * 2]);
	int low = vdb_hex_value(value[i * 2 + 1]);
	if (high < 0 || low < 0)
	    return 0;
	vdb->digest[i] = (unsigned char)((high << 4) | low);
    }
    vdb->digest_present = 1;
    return 1;
}


static int
vdb_matrix_parse(mat_t matrix, const char *value)
{
    const char **elements = NULL;
    int element_count = 0;
    int i;
    int valid = 1;

    if (bu_argv_from_tcl_list(value, &element_count, &elements) != 0 ||
	element_count != ELEMENTS_PER_MAT) {
	valid = 0;
	goto done;
    }
    for (i = 0; i < element_count; i++) {
	double coefficient;
	if (!bu_opt_scan_double(elements[i], &coefficient, NULL)) {
	    valid = 0;
	    goto done;
	}
	matrix[i] = (fastf_t)coefficient;
    }

done:
    if (elements)
	bu_free((void *)elements, "VDB matrix elements");
    return valid;
}


int
rt_vdb_adjust(struct bu_vls *logstr, struct rt_db_internal *intern,
	int argc, const char **argv)
{
    struct rt_vdb_internal *vdb;
    struct rt_vdb_internal candidate;
    struct bu_vls validation = BU_VLS_INIT_ZERO;

    BU_CK_VLS(logstr);
    RT_CK_DB_INTERNAL(intern);
    vdb = (struct rt_vdb_internal *)intern->idb_ptr;
    RT_VDB_CK_MAGIC(vdb);
    if (argc < 0 || (argc % 2)) {
	bu_vls_strcat(logstr, "ERROR: VDB adjustments require attribute/value pairs");
	return BRLCAD_ERROR;
    }

    vdb_internal_init(&candidate);
    vdb_internal_copy(&candidate, vdb);
    while (argc > 0) {
	const char *attr = argv[0];
	const char *value = argv[1];

	if (BU_STR_EQUAL(attr, "schema")) {
	    size_t schema;
	    if (!bu_opt_scan_size_t(value, &schema, NULL) || schema > UINT32_MAX) {
		bu_vls_printf(logstr, "ERROR: invalid schema version '%s'", value);
		goto adjust_error;
	    }
	    candidate.schema_version = (uint32_t)schema;
	} else if (BU_STR_EQUAL(attr, "source") || BU_STR_EQUAL(attr, "file") ||
		BU_STR_EQUAL(attr, "F")) {
	    bu_vls_strcpy(&candidate.source, value);
	} else if (BU_STR_EQUAL(attr, "grid") || BU_STR_EQUAL(attr, "G")) {
	    bu_vls_strcpy(&candidate.grid, value);
	} else if (BU_STR_EQUAL(attr, "mode")) {
	    if (!vdb_mode_parse(value, &candidate.mode)) {
		bu_vls_printf(logstr, "ERROR: mode must be medium, level_set, or isovalue");
		goto adjust_error;
	    }
	} else if (BU_STR_EQUAL(attr, "interpolation") ||
		BU_STR_EQUAL(attr, "interp")) {
	    if (!vdb_interpolation_parse(value, &candidate.interpolation)) {
		bu_vls_printf(logstr, "ERROR: interpolation must be nearest, linear, or quadratic");
		goto adjust_error;
	    }
	} else if (BU_STR_EQUAL(attr, "iso") || BU_STR_EQUAL(attr, "isovalue")) {
	    double iso_value;
	    if (!bu_opt_scan_double(value, &iso_value, NULL)) {
		bu_vls_printf(logstr, "ERROR: invalid iso value '%s'", value);
		goto adjust_error;
	    }
	    candidate.iso_value = (fastf_t)iso_value;
	} else if (BU_STR_EQUAL(attr, "mat") || BU_STR_EQUAL(attr, "M")) {
	    fastf_t matrix[ELEMENTS_PER_MAT];
	    if (!vdb_matrix_parse(matrix, value)) {
		bu_vls_strcat(logstr, "ERROR: model transform requires 16 coefficients");
		goto adjust_error;
	    }
	    MAT_COPY(candidate.grid2model, matrix);
	} else if (BU_STR_EQUAL(attr, "digest") || BU_STR_EQUAL(attr, "sha256")) {
	    if (!vdb_digest_parse(&candidate, value)) {
		bu_vls_strcat(logstr, "ERROR: digest must be 'none' or 64 hexadecimal digits");
		goto adjust_error;
	    }
	} else {
	    bu_vls_printf(logstr, "ERROR: unknown VDB attribute '%s'", attr);
	    goto adjust_error;
	}
	argc -= 2;
	argv += 2;
    }

    if (rt_vdb_validate(&candidate, &validation)) {
	bu_vls_printf(logstr, "ERROR: %s", bu_vls_addr(&validation));
	goto adjust_error;
    }
    vdb_internal_copy(vdb, &candidate);
    vdb_internal_clear(&candidate);
    bu_vls_free(&validation);
    return BRLCAD_OK;

adjust_error:
    vdb_internal_clear(&candidate);
    bu_vls_free(&validation);
    return BRLCAD_ERROR;
}


int
rt_vdb_form(struct bu_vls *logstr, const struct rt_functab *ftp)
{
    BU_CK_VLS(logstr);
    RT_CK_FUNCTAB(ftp);
    bu_vls_strcat(logstr,
	"schema %d source %s grid %s mode %s interpolation %s iso %f "
	"mat { %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f } "
	"digest %s");
    return BRLCAD_OK;
}


int
rt_vdb_make(const struct rt_functab *ftp, struct rt_db_internal *intern,
	const char *UNUSED(variant), const point_t UNUSED(origin),
	double UNUSED(scale))
{
    struct rt_vdb_internal *vdb;

    RT_CK_FUNCTAB(ftp);
    RT_CK_DB_INTERNAL(intern);
    intern->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern->idb_type = ID_VDB;
    BU_ASSERT(&OBJ[ID_VDB] == ftp);
    intern->idb_meth = ftp;
    BU_ALLOC(vdb, struct rt_vdb_internal);
    vdb_internal_init(vdb);
    intern->idb_ptr = (void *)vdb;
    return BRLCAD_OK;
}


int
rt_vdb_mat(struct rt_db_internal *op, const mat_t mat,
	const struct rt_db_internal *ip)
{
    const struct rt_vdb_internal *input;
    struct rt_vdb_internal *output;
    mat_t transformed;

    if (!op || !ip || !mat)
	return BRLCAD_OK;
    RT_CK_DB_INTERNAL(op);
    RT_CK_DB_INTERNAL(ip);
    input = (const struct rt_vdb_internal *)ip->idb_ptr;
    output = (struct rt_vdb_internal *)op->idb_ptr;
    RT_VDB_CK_MAGIC(input);
    RT_VDB_CK_MAGIC(output);
    bn_mat_mul(transformed, mat, input->grid2model);
    if (!vdb_matrix_valid(transformed))
	return BRLCAD_ERROR;
    MAT_COPY(output->grid2model, transformed);
    return BRLCAD_OK;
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
