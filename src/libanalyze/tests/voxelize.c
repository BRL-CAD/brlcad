/*                    V O X E L I Z E . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 */

#include "common.h"

#include <stdio.h>
#include <string.h>

#include "analyze.h"
#include "bu.h"
#include "raytrace.h"
#include "wdb.h"

struct voxel_results {
    int occupied[3 * 4 * 4];
    int callbacks;
};

static void
collect_voxel(void *callback_data, int x, int y, int z,
	const char *region_name, fastf_t fill)
{
    struct voxel_results *results = (struct voxel_results *)callback_data;
    if (!region_name || fill <= 0.0)
	return;
    if (x < 0 || x >= 3 || y < 0 || y >= 4 || z < 0 || z >= 4) {
	bu_log("voxelize returned out-of-range occupied coordinate %d,%d,%d\n",
		x, y, z);
	++results->callbacks;
	return;
    }
    results->occupied[(z * 4 + y) * 3 + x] = 1;
    ++results->callbacks;
}

int
main(int UNUSED(argc), char **argv)
{
    char path[MAXPATHLEN] = {0};
    FILE *temporary;
    struct rt_wdb *wdbp;
    struct db_i *dbip;
    struct rt_i *rtip;
    point_t minimum = {-0.625, -0.75, -1.25};
    point_t maximum = {3.875, 2.25, 0.75};
    fastf_t voxel_size[3] = {1.5, 0.75, 0.5};
    struct voxel_results results = {{0}, 0};
    int failures = 0;

    bu_setprogname(argv[0]);
    temporary = bu_temp_file(path, MAXPATHLEN);
    if (!temporary)
	return 1;
    fclose(temporary);

    wdbp = wdb_fopen(path);
    if (!wdbp)
	return 1;
    mk_id_units(wdbp, "libanalyze voxel coordinate test", "mm");
    if (mk_rpp(wdbp, "fractional.r", minimum, maximum) < 0)
	return 1;
    db_close(wdbp->dbip);

    dbip = db_open(path, DB_OPEN_READONLY);
    if (!dbip || db_dirbuild(dbip) < 0)
	return 1;
    rtip = rt_i_create(dbip);
    if (!rtip || rt_gettree(rtip, "fractional.r") < 0)
	return 1;

    rt_prep_parallel(rtip, 1);
    VMOVE(rtip->mdl_min, minimum);
    VMOVE(rtip->mdl_max, maximum);

    voxelize(rtip, voxel_size, 2, collect_voxel, &results);
    for (int i = 0; i < 3 * 4 * 4; ++i) {
	if (!results.occupied[i]) {
	    bu_log("missing occupied voxel %d\n", i);
	    ++failures;
	}
    }
    if (results.callbacks != 3 * 4 * 4) {
	bu_log("expected 48 occupied callbacks, received %d\n", results.callbacks);
	++failures;
    }

    rt_i_destroy(rtip);
    db_close(dbip);
    bu_file_delete(path);
    return failures ? 1 : 0;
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
