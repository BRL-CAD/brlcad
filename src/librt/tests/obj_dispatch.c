/*                    O B J _ D I S P A T C H . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 */
/* Verify generic geometry dispatch honors the internal's runtime type. */

#include "common.h"

#include "bu/app.h"
#include "raytrace.h"

int
main(int UNUSED(argc), const char **argv)
{
    struct rt_db_internal intern;
    struct nmgregion *region = NULL;
    struct bu_list vhead;

    bu_setprogname(argv[0]);

    RT_DB_INTERNAL_INIT(&intern);
    intern.idb_major_type = DB5_MAJORTYPE_BINARY_UNIF;
    intern.idb_minor_type = DB5_MINORTYPE_BINU_8BITINT_U;
    intern.idb_meth = &OBJ[ID_BINUNIF];
    BU_LIST_INIT(&vhead);

    /* This binunif subtype's numeric value overlaps a geometry primitive.
     * Both generic operations must reject the unsupported runtime method,
     * not reinterpret the payload according to that numeric coincidence. */
    if (rt_obj_tess(&region, NULL, &intern, NULL, NULL) != -4 || region ||
	rt_obj_plot(&vhead, &intern, NULL, NULL) != -4 ||
	!BU_LIST_IS_EMPTY(&vhead))
	return 2;

    bu_avs_free(&intern.idb_avs);
    return 0;
}
