/*                    V 4 _ P O L Y . C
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

#include "bu/app.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "rt/db4.h"
#include "raytrace.h"

#define GOOD_NPTS 4

/*
 * Import a version 4 polysolid with the given vertex counts.  The caller frees
 * the object, even if the import fails.
 */
static int
import_poly(struct rt_db_internal *object, const int *counts, size_t count)
{
    static const dbfloat_t corners[GOOD_NPTS][3] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    struct bu_external input = BU_EXTERNAL_INIT_ZERO;
    union record *records;
    int status;

    input.ext_nbytes = (1 + count) * sizeof(union record);
    input.ext_buf = (uint8_t *)bu_calloc(1, input.ext_nbytes, "records");
    records = (union record *)input.ext_buf;
    records[0].p.p_id = ID_P_HEAD;
    for (size_t i = 0; i < count; ++i) {
	struct polydata *polygon = &records[1 + i].q;
	polygon->q_id = ID_P_DATA;
	polygon->q_count = (char)counts[i];
	for (size_t j = 0; j < GOOD_NPTS; ++j)
	    VMOVE(polygon->q_verts[j], corners[j]);
    }

    RT_DB_INTERNAL_INIT(object);
    status = OBJ[ID_POLY].ft_import4(object, &input, NULL, NULL);
    bu_free_external(&input);
    return status;
}

int
main(int UNUSED(argc), const char **argv)
{
    const int invalid[] = {-1, 0, 2, 6, 127};
    struct rt_db_internal object;

    bu_setprogname(argv[0]);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
	const int counts[] = {GOOD_NPTS, invalid[i], GOOD_NPTS, invalid[i]};
	if (import_poly(&object, counts, sizeof(counts) / sizeof(counts[0])) < 0) {
	    bu_log("V4 import rejected a polysolid because of a polygon with %d vertices\n", invalid[i]);
	    return 1;
	}

	const struct rt_pg_internal *poly = (const struct rt_pg_internal *)object.idb_ptr;
	if (poly->npoly != 2 || poly->max_npts != GOOD_NPTS
	    || poly->poly[0].npts != GOOD_NPTS || poly->poly[1].npts != GOOD_NPTS) {
	    bu_log("V4 import did not skip a polygon with %d vertices\n", invalid[i]);
	    return 1;
	}
	rt_db_free_internal(&object);

	if (import_poly(&object, &invalid[i], 1) >= 0) {
	    bu_log("V4 import accepted a polysolid with only a polygon of %d vertices\n", invalid[i]);
	    return 1;
	}
	rt_db_free_internal(&object);
    }
    return 0;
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
