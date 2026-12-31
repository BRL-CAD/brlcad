/*                       P N T S _ F I E L D . C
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

#include <limits.h>
#include <stdint.h>

#include "bu/app.h"
#include "bu/log.h"
#include "bu/list.h"
#include "rt/db_internal.h"
#include "rt/field.h"
#include "rt/geom.h"


static int
check_count(struct rt_pnts_internal *pnts, unsigned long count,
	enum rt_field_status expected)
{
    struct rt_db_internal intern;
    struct rt_field *field = NULL;
    enum rt_field_status status;
    int failed = 0;

    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_type = ID_PNTS;
    intern.idb_ptr = pnts;
    pnts->count = count;
    status = rt_field_open(&field, &intern, NULL, NULL);
    if (status != expected) {
	bu_log("PNTS count %lu: expected field status %d, got %d\n",
		count, expected, status);
	failed = 1;
    }
    if ((status == RT_FIELD_STATUS_OK) != (field != NULL)) {
	bu_log("PNTS count %lu: field handle does not match status\n", count);
	failed = 1;
    }
    rt_field_destroy(field);
    return failed;
}


int
main(int argc, char **argv)
{
    struct pnt head = {0};
    struct pnt point = {0};
    struct rt_pnts_internal pnts = {0};
    int failed = 0;

    (void)argc;
    bu_setprogname(argv[0]);

    BU_LIST_INIT(&head.l);
    BU_LIST_APPEND(&head.l, &point.l);
    pnts.magic = RT_PNTS_INTERNAL_MAGIC;
    pnts.scale = 1.0;
    pnts.type = RT_PNT_TYPE_PNT;
    pnts.point = &head;

    failed |= check_count(&pnts, 0, RT_FIELD_STATUS_INVALID);
    failed |= check_count(&pnts, 1, RT_FIELD_STATUS_OK);
    failed |= check_count(&pnts, 2, RT_FIELD_STATUS_INVALID);

    /* A representable count must reach list validation, even at ULONG_MAX. */
#if ULONG_MAX > SIZE_MAX
    failed |= check_count(&pnts, ULONG_MAX, RT_FIELD_STATUS_RANGE);
#else
    failed |= check_count(&pnts, ULONG_MAX, RT_FIELD_STATUS_INVALID);
#endif

    return failed ? 1 : 0;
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
