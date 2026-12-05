/*                 I N I T _ P L U G I N . C P P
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

#include "bu/env.h"
#include "bu/str.h"
#include "dm.h"
#include "../include/private.h"


static struct dm_impl test_impl;
static struct dm test_dm = { DM_MAGIC, &test_impl, 0 };
static struct fb_impl test_fb_impl;
static struct fb test_fb = { &test_fb_impl };


struct reentrant_backend {
    reentrant_backend()
    {
	struct bu_vls types = BU_VLS_INIT_ZERO;
	dm_list_types(&types, " ");
	struct fb *fbp = fb_open("/dev/null", 1, 1);
	const bool ready = BU_STR_EQUAL(bu_vls_cstr(&types), DM_TEST_BUILTIN_TYPES) && fbp &&
	    dm_load_plugins() == BRLCAD_ERROR;
	if (fbp) {
	    test_fb_impl = *fbp->i;
	    test_fb_impl.if_name = "/dev/null";
	    fb_close(fbp);
	}
	bu_vls_free(&types);
	bu_setenv("DM_TEST_PLUGIN_STATE", ready ? "loaded" : "failed", 1);

	test_impl = *dm_null.i;
	test_impl.dm_name = "lazy-test";
    }
};

static reentrant_backend backend;


extern "C" COMPILER_DLLEXPORT const struct dm_plugin *
dm_plugin_info(void)
{
    static const struct dm_plugin info = { DM_API, &test_dm };
    return &info;
}


extern "C" COMPILER_DLLEXPORT const struct fb_plugin *
fb_plugin_info(void)
{
    static const struct fb_plugin info = { &test_fb };
    return &info;
}


/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
