/*                   E T O _ W I R E F R A M E . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 */
/* Exercise ETO plots with parallel cross-section and normal vectors. */

#include "common.h"

#include "bu/app.h"
#include "raytrace.h"
#include "rt/geom.h"

#include <math.h>
#include <string.h>

static int
check_plot(struct rt_db_internal *intern, const struct bg_tess_tol *ttol,
	const struct bn_tol *tol, struct bview *view, fastf_t size)
{
    struct bu_list vhead;
    struct bv_vlist *vp;
    int failed = 0;
    BU_LIST_INIT(&vhead);
    int result = view ?
	intern->idb_meth->ft_adaptive_plot(&vhead, intern, tol, view, size) :
	intern->idb_meth->ft_plot(&vhead, intern, ttol, tol, NULL);
    if (result != BRLCAD_OK || BU_LIST_IS_EMPTY(&vhead))
	failed = 1;
    for (BU_LIST_FOR(vp, bv_vlist, &vhead)) {
	for (size_t i = 0; i < vp->nused; i++) {
	    if (!isfinite(vp->pt[i][X]) || !isfinite(vp->pt[i][Y]) ||
		!isfinite(vp->pt[i][Z]))
		failed = 1;
	}
    }
    BV_FREE_VLIST(&rt_vlfree, &vhead);
    return failed;
}

static int
check_default(const struct bn_tol *tol)
{
    struct rt_db_internal ip;
    const struct rt_functab *ft = &OBJ[ID_ETO];
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    point_t origin = VINIT_ZERO;
    const double scale = 100.0;
    int failed;

    RT_DB_INTERNAL_INIT(&ip);
    if (ft->ft_make(ft, &ip, "eto", origin, scale) != BRLCAD_OK)
	return 1;
    failed = ft->ft_validate(&msg, &ip, tol) != 0;
    if (failed)
	bu_log("Default ETO validation failed: %s\n", bu_vls_cstr(&msg));

    /* Moving the tube inside its own minor radius must fail. */
    struct rt_eto_internal *eto = (struct rt_eto_internal *)ip.idb_ptr;
    eto->eto_r = eto->eto_rd / 2.0;
    bu_vls_trunc(&msg, 0);
    if (!ft->ft_validate(&msg, &ip, tol))
	failed = 1;
    bu_vls_free(&msg);
    rt_db_free_internal(&ip);
    return failed;
}

int
main(int UNUSED(argc), const char **argv)
{
    struct rt_eto_internal eto;
    struct rt_db_internal intern;
    struct bg_tess_tol ttol = BG_TESS_TOL_INIT_ZERO;
    struct bn_tol tol = BN_TOL_INIT_TOL;
    struct bview view;
    bu_setprogname(argv[0]);
    memset(&eto, 0, sizeof(eto));
    eto.eto_magic = RT_ETO_INTERNAL_MAGIC;
    VSET(eto.eto_V, 0.0, 0.0, 25.0);
    VSET(eto.eto_N, 0.0, 0.0, 0.98633320096251198);
    VSET(eto.eto_C, 0.0, 0.0, 4.93166600481256);
    eto.eto_r = 156.0;
    eto.eto_rd = 2.958999602887538;

    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_type = ID_ETO;
    intern.idb_meth = &OBJ[ID_ETO];
    intern.idb_ptr = &eto;
    ttol.rel = 0.01;


    bv_init(&view, NULL);
    /* bv_init leaves the window size unset, but point spacing depends on it */
    view.gv_width = 512;
    view.gv_height = 512;
    fastf_t size = 2.0 * (eto.eto_r + MAGNITUDE(eto.eto_C));
    int failed = check_default(&tol) | check_plot(&intern, &ttol, &tol, NULL, size) |
	check_plot(&intern, &ttol, &tol, &view, size);
    bv_free(&view);
    bu_avs_free(&intern.idb_avs);
    return failed;
}
