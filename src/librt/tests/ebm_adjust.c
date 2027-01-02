/*                     E B M _ A D J U S T . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#include "common.h"

#include "bu/app.h"
#include "raytrace.h"

#define CHECK(expr) do { if (!(expr)) bu_exit(EXIT_FAILURE, "EBM adjustment check failed at line %d: %s\n", __LINE__, #expr); } while (0)

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    const char *names[] = {"bitmap", "bitmap with spaces", "odd{bitmap}\"\\$[x]"};
    const char *sources[] = {"f", "o"};
    struct bu_vls text = BU_VLS_INIT_ZERO;
    for (size_t n = 0; n < sizeof(names)/sizeof(names[0]); ++n) {
	for (size_t s = 0; s < sizeof(sources)/sizeof(sources[0]); ++s) {
	    struct rt_db_internal original = RT_DB_INTERNAL_INIT_ZERO, copy = RT_DB_INTERNAL_INIT_ZERO;
	    OBJ[ID_EBM].ft_make(&OBJ[ID_EBM], &original, NULL, NULL, 1);
	    const char *args[] = {"src", sources[s], "F", names[n], "W", "2", "N", "2", "H", "1"};
	    CHECK(OBJ[ID_EBM].ft_adjust(&text, &original, 10, args) == BRLCAD_OK);
	    bu_vls_trunc(&text, 0);
	    CHECK(!OBJ[ID_EBM].ft_get(&text, &original, "src") && BU_STR_EQUAL(bu_vls_cstr(&text), sources[s]));
	    bu_vls_trunc(&text, 0);
	    CHECK(!OBJ[ID_EBM].ft_get(&text, &original, NULL));
	    int count = 0;
	    const char **words = NULL;
	    CHECK(!bu_argv_from_tcl_list(bu_vls_cstr(&text), &count, &words) && count > 1);
	    OBJ[ID_EBM].ft_make(&OBJ[ID_EBM], &copy, NULL, NULL, 1);
	    CHECK(OBJ[ID_EBM].ft_adjust(&text, &copy, count-1, words+1) == BRLCAD_OK);
	    const struct rt_ebm_internal *ebm = (const struct rt_ebm_internal *)copy.idb_ptr;
	    CHECK(ebm->datasrc == sources[s][0] && BU_STR_EQUAL(ebm->name, names[n]));
	    CHECK(ebm->xdim == 2 && ebm->ydim == 2 && EQUAL(ebm->tallness, 1));
	    bu_free((void *)words, "EBM get words");
	    const char *invalid[] = {"", "x", "oo", "file"};
	    for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
		const char *bad[] = {"src", invalid[i]};
		CHECK(OBJ[ID_EBM].ft_adjust(&text, &copy, 2, bad) == BRLCAD_ERROR);
		CHECK(ebm->datasrc == sources[s][0]);
	    }
	    const char *dangling[] = {"src"};
	    CHECK(OBJ[ID_EBM].ft_adjust(&text, &copy, 1, dangling) == BRLCAD_ERROR);
	    rt_db_free_internal(&copy);
	    rt_db_free_internal(&original);
	    bu_vls_trunc(&text, 0);
	}
    }
    bu_vls_free(&text);
    return EXIT_SUCCESS;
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
