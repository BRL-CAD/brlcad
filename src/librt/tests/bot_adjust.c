/*                     B O T _ A D J U S T . C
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

#include <string.h>

#include "bu/app.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "rt/primitives/bot.h"

static int
populate_empty_bot(int mode)
{
    struct rt_db_internal ip = RT_DB_INTERNAL_INIT_ZERO;
    struct rt_bot_internal bot = {0};
    struct bu_vls log = BU_VLS_INIT_ZERO;
    const char *vertices[] = {"V", "{0 0 0} {1 0 0} {0 1 0}"};
    const char *faces[] = {"F", "{0 1 2}"};
    bot.magic = RT_BOT_INTERNAL_MAGIC;
    bot.mode = mode;
    bot.orientation = RT_BOT_CCW;
    ip.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip.idb_type = ID_BOT;
    ip.idb_meth = &OBJ[ID_BOT];
    ip.idb_ptr = &bot;
    int failed = ip.idb_meth->ft_adjust(&log, &ip, 2, vertices) != BRLCAD_OK ||
	bot.num_vertices != 3 || bot.faces || bot.num_faces ||
	ip.idb_meth->ft_adjust(&log, &ip, 2, faces) != BRLCAD_OK ||
	bot.num_faces != 1 || !bot.faces || bot.faces[2] != 2 ||
	!bot.vertices || !EQUAL(bot.vertices[3], 1.0) ||
	(mode == RT_BOT_PLATE && (!bot.thickness || !bot.face_mode));
    if (failed)
	bu_log("Failed to populate empty BoT: %s\n", bu_vls_cstr(&log));
    rt_bot_internal_free(&bot);
    bu_vls_free(&log);
    return failed;
}

int
main(int UNUSED(argc), char **argv)
{
    struct rt_db_internal intern = RT_DB_INTERNAL_INIT_ZERO;
    struct bu_vls log = BU_VLS_INIT_ZERO;
    const point_t origin = VINIT_ZERO;
    const char *args[] = {"N", "{0 0 1} {0 1 0}"};
    int ret = 0;

    bu_setprogname(argv[0]);
    if (populate_empty_bot(RT_BOT_SURFACE) || populate_empty_bot(RT_BOT_PLATE))
	return 1;
    if (OBJ[ID_BOT].ft_make(&OBJ[ID_BOT], &intern, NULL, origin, 1.0) != BRLCAD_OK)
	return 1;

    struct rt_bot_internal *bot = (struct rt_bot_internal *)intern.idb_ptr;
    if (OBJ[ID_BOT].ft_adjust(&log, &intern, 2, args) != BRLCAD_OK ||
	    bot->num_normals != 2 || !bot->normals || !EQUAL(bot->normals[4], 1.0)) {
	bu_log("Failed to set two BoT normals: %s\n", bu_vls_cstr(&log));
	ret = 1;
    }

    args[1] = "{1 0 0}";
    if (OBJ[ID_BOT].ft_adjust(&log, &intern, 2, args) != BRLCAD_OK ||
	    bot->num_normals != 1 || !bot->normals || !EQUAL(bot->normals[0], 1.0)) {
	bu_log("Failed to replace BoT normals: %s\n", bu_vls_cstr(&log));
	ret = 1;
    }

    const char *texture[] = {"fuv", "{0 1 2} {2 1 0}", "UV", "{0 0 0} {1 0 0} {0 1 0}",
	"F", "{0 1 2} {1 2 3}"};
    const char *update[] = {"UV2", "-1 0.5 1", "fuv0", "2 1 0"};
    const char *invalid[][2] = {
	{"UV", "{0 0 0}"}, {"UV2", "nan 1 0"}, {"UV2", "0 0"}, {"UV2", "0 0 1 2"},
	{"UV3", "0 1 2"}, {"UVx", "0 1 2"}, {"fuv", "{0 0 0}"}, {"fuv0", "0 -1 1"},
	{"fuv0", "1 2 3"}, {"fuv1", "0 0.5 2"}, {"F", "{0 1 2}"}
    };
    if (OBJ[ID_BOT].ft_adjust(&log, &intern, 6, texture) != BRLCAD_OK ||
	    OBJ[ID_BOT].ft_adjust(&log, &intern, 4, update) != BRLCAD_OK ||
	    !(bot->bot_flags & RT_BOT_HAS_TEXTURE_UVS)) {
	bu_log("Cannot set BoT texture: %s\n", bu_vls_cstr(&log));
	ret = 1;
    }
    for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
	bu_vls_trunc(&log, 0);
	if (OBJ[ID_BOT].ft_adjust(&log, &intern, 2, invalid[i]) != BRLCAD_ERROR ||
		!bu_vls_strlen(&log)) {
	    bu_log("Invalid BoT edit accepted: %s %s\n", invalid[i][0], invalid[i][1]);
	    ret = 1;
	}
    }
    const char *expected[][2] = {{"UV2", "-1 0.5 1"}, {"fuv0", "2 1 0"}, {"nuv", "3"}, {"nfuv", "2"}};
    for (size_t i = 0; i < sizeof(expected)/sizeof(expected[0]); ++i) {
	bu_vls_trunc(&log, 0);
	if (OBJ[ID_BOT].ft_get(&log, &intern, expected[i][0]) != BRLCAD_OK ||
		!BU_STR_EQUAL(bu_vls_cstr(&log), expected[i][1])) {
	    bu_log("Unexpected %s after rejected edits: %s\n", expected[i][0], bu_vls_cstr(&log));
	    ret = 1;
	}
    }
    const char *clear[] = {"flags", "has_normals"};
    const char *missing[] = {"flags", "has_uvs"};
    if (OBJ[ID_BOT].ft_adjust(&log, &intern, 2, clear) != BRLCAD_OK ||
	    OBJ[ID_BOT].ft_adjust(&log, &intern, 2, missing) != BRLCAD_ERROR ||
	    bot->uvs || bot->face_uvs || bot->num_uvs || bot->num_face_uvs ||
	    (bot->bot_flags & RT_BOT_HAS_TEXTURE_UVS)) {
	bu_log("Clearing BoT UVs failed\n");
	ret = 1;
    }
    /* A table of normals may exist before any face indices are assigned. */
    const char **words = NULL;
    int count = 0;
    bu_vls_trunc(&log, 0);
    if (OBJ[ID_BOT].ft_get(&log, &intern, NULL) != BRLCAD_OK ||
	    bu_argv_from_tcl_list(bu_vls_cstr(&log), &count, &words) || count < 2 ||
	    OBJ[ID_BOT].ft_adjust(&log, &intern, count-1, words+1) != BRLCAD_OK ||
	    bot->num_normals != 1 || bot->num_face_normals || bot->face_normals) {
	bu_log("BoT get/adjust lost unassigned normals: %s\n", bu_vls_cstr(&log));
	ret = 1;
    }
    bu_free((void *)words, "BoT fields");
    const char *plate[] = {"mode", "plate", "fm1", "append", "T1", "2.25"};
    const char *grow[] = {"F", "{0 1 2} {1 2 3} {0 2 3}", "T2", "0.75"};
    const char *bad_fn[] = {"fn0", "0 0 0"};
    const char *bad_indices[] = {"fn", "{0 0 0} {0 0 0} {0 0 1}"};
    if (OBJ[ID_BOT].ft_adjust(&log, &intern, 6, plate) != BRLCAD_OK ||
	    OBJ[ID_BOT].ft_adjust(&log, &intern, 4, grow) != BRLCAD_OK ||
	    OBJ[ID_BOT].ft_adjust(&log, &intern, 2, bad_fn) != BRLCAD_ERROR ||
	    OBJ[ID_BOT].ft_adjust(&log, &intern, 2, bad_indices) != BRLCAD_ERROR ||
	    bot->num_faces != 3 || bot->face_normals || !bot->thickness || !bot->face_mode ||
	    !EQUAL(bot->thickness[1], 2.25) || !EQUAL(bot->thickness[2], 0.75) ||
	    !BU_BITTEST(bot->face_mode, 1) || BU_BITTEST(bot->face_mode, 2)) {
	bu_log("Failed to resize BoT plate or validate normal indices: %s\n", bu_vls_cstr(&log));
	ret = 1;
    }
    bu_vls_trunc(&log, 0);
    const char *fields[] = {"mode", "orient", "flags", "V", "F", "T", "fm", "N", "fn", "UV", "fuv"};
    if (OBJ[ID_BOT].ft_form(&log, &OBJ[ID_BOT]) != BRLCAD_OK)
	ret = 1;
    for (size_t i = 0; i < sizeof(fields)/sizeof(fields[0]); ++i) {
	if (!strstr(bu_vls_cstr(&log), fields[i])) {
	    bu_log("Missing BoT form field %s\n", fields[i]);
	    ret = 1;
	}
    }
    rt_db_free_internal(&intern);
    bu_vls_free(&log);
    return ret;
}
