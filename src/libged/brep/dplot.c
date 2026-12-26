/*                         D P L O T . C
 * BRL-CAD
 *
 * Copyright (c) 2014-2026 United States Government as represented by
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
/** @file dplot.c
 *
 * Replay surface, trim and loop decisions from a Boolean evaluation.
 *
 */

#include "common.h"

#include <stdarg.h>
#include <string.h>

#include "bv/plot3.h"
#include "raytrace.h"
#include "../ged_private.h"
#include "./dplot_reader.h"

struct dplot_info {
    struct dplot_data fdata;
    FILE *logfile;
    char *prefix;
    struct bv_vlblock *block;
    struct bu_vls *out;
    int error;
};

/* Combine a whole frame before displaying it. Plot paths may contain
 * directory separators and cannot be used as database object names. */
static void
dplot_add(struct dplot_info *info, const char *format, ...)
{
    struct bu_vls file = BU_VLS_INIT_ZERO;
    va_list args;
    FILE *fp;
    if (info->error)
	return;
    bu_vls_strcpy(&file, info->prefix);
    va_start(args, format);
    bu_vls_vprintf(&file, format, args);
    va_end(args);
    bu_vls_strcat(&file, ".plot3");
    fp = fopen(bu_vls_cstr(&file), "rb");
    if (!fp || rt_uplot_to_vlist(info->block, fp, 1.0, PL_OUTPUT_MODE_BINARY) || ferror(fp)) {
	bu_vls_printf(info->out, "Cannot read plot %s\n", bu_vls_cstr(&file));
	info->error = 1;
    }
    if (fp)
	fclose(fp);
    bu_vls_free(&file);
}

/* The overview precedes pair selection and follows single-curve and
 * single-face views. Every step reconstructs its own complete display. */
static int
dplot_frame(struct dplot_info *info, const char *cmd, int pair, int iso, int step)
{
    const struct dplot_data *data = &info->fdata;
    const struct ssx *ssx;
    int count;
    if (BU_STR_EQUAL(cmd, "faces") || BU_STR_EQUAL(cmd, "lcurves")) {
	int faces = BU_STR_EQUAL(cmd, "faces");
	count = faces ? data->split_face_count : data->linked_curve_count;
	if (!count) {
	    bu_vls_printf(info->out, "No %s recorded\n", cmd);
	    return BRLCAD_OK;
	}
	for (int i = 0; i < count; ++i) {
	    if (step < count && i != step)
		continue;
	    if (!faces) {
		dplot_add(info, "_linked_curve%d", i);
		continue;
	    }
	    for (int j = 0; j < data->face[i].outerloop_curves; ++j)
		dplot_add(info, "_split_face%d_outerloop_curve%d", i, j);
	    for (int j = 0; j < data->face[i].innerloop_curves; ++j)
		dplot_add(info, "_split_face%d_innerloop_curve%d", i, j);
	}
	if (step >= count)
	    return BRLCAD_OK;
	bu_vls_printf(info->out, "%s %d. Press [Enter] for %s", faces ? "Split face" : "Linked curve",
	    step, step+1 < count ? "the next one" : "the overview");
	return GED_MORE;
    }

    if (pair < 0) {
	if (!data->ssx_count) {
	    bu_vls_printf(info->out, "No surface intersections recorded\n");
	    return BRLCAD_OK;
	}
	if (step > data->ssx_count)
	    return BRLCAD_ERROR;
	ssx = step ? &data->ssx[step-1] : NULL;
	for (int i = 0; i < data->brep1_surface_count; ++i)
	    dplot_add(info, ssx && i == ssx->brep1_surface ?
		    "_highlight_brep1_surface%d" : "_brep1_surface%d", i);
	for (int i = 0; i < data->brep2_surface_count; ++i)
	    dplot_add(info, ssx && i == ssx->brep2_surface ?
		    "_highlight_brep2_surface%d" : "_brep2_surface%d", i);
	if (step == data->ssx_count)
	    return BRLCAD_OK;
	bu_vls_printf(info->out, "Press [Enter] to show surface pair %d", step);
	return GED_MORE;
    }
    if (pair >= data->ssx_count) {
	bu_vls_printf(info->out, "No surface pair %d\n", pair);
	return BRLCAD_ERROR;
    }
    ssx = &data->ssx[pair];
    if (BU_STR_EQUAL(cmd, "fcurves")) {
	count = ssx->face1_clipped_curves + ssx->face2_clipped_curves;
	dplot_add(info, "_brep1_surface%d", ssx->brep1_surface);
	dplot_add(info, "_brep2_surface%d", ssx->brep2_surface);
	if (step < ssx->face1_clipped_curves)
	    dplot_add(info, "_ssx%d_brep1face_clipped_curve%d", pair, step);
	else if (step < count)
	    dplot_add(info, "_ssx%d_brep2face_clipped_curve%d", pair, step - ssx->face1_clipped_curves);
    } else if (BU_STR_EQUAL(cmd, "isocsx")) {
	if (iso >= ssx->intersecting_isocurves) {
	    bu_vls_printf(info->out, "No isocurve %d for pair %d\n", iso, pair);
	    return BRLCAD_ERROR;
	}
	int index = iso < 0 ? step : iso;
	int first = index < ssx->intersecting_brep1_isocurves;
	dplot_add(info, first ? "_brep1_surface%d" : "_highlight_brep1_surface%d", ssx->brep1_surface);
	dplot_add(info, first ? "_highlight_brep2_surface%d" : "_brep2_surface%d", ssx->brep2_surface);
	if (index < ssx->intersecting_isocurves)
	    dplot_add(info, "_highlight_ssx%d_isocurve%d", pair, index);
	count = iso < 0 ? ssx->intersecting_isocurves : ssx->isocsx_events[iso];
	if (iso >= 0 && step < count)
	    dplot_add(info, "_ssx%d_isocsx%d_event%d", pair, iso, step);
    } else {
	count = ssx->final_curve_events;
	dplot_add(info, "_highlight_brep1_surface%d", ssx->brep1_surface);
	dplot_add(info, "_highlight_brep2_surface%d", ssx->brep2_surface);
	if (step < count)
	    dplot_add(info, "_ssx%d_event%d", pair, step);
    }
    if (!count) {
	bu_vls_printf(info->out, "No %s curves for pair %d\n", cmd, pair);
	return BRLCAD_OK;
    }
    if (!step && (BU_STR_EQUAL(cmd, "ssx") || iso >= 0))
	bu_vls_printf(info->out, "yellow = transverse, white = tangent, green = overlap\n");
    bu_vls_printf(info->out, "%s index %d (%d curves)\n", cmd, step, count);
    if (step+1 >= count)
	return BRLCAD_OK;
    bu_vls_printf(info->out, "Press [Enter] to show the next curve");
    return GED_MORE;
}

static void *
dplot_malloc(size_t s) {
    return bu_malloc(s, "dplot_malloc");
}

static void
dplot_free(void *p) {
    bu_free(p, "dplot_free");
}

static void
dplot_load_file_data(struct dplot_info *info)
{
    int i, j;
    struct ssx *curr_ssx;
    struct isocsx *curr_isocsx;
    int token_id;
    perplex_t scanner;
    void *parser;

    /* initialize scanner and parser */
    parser = ParseAlloc(dplot_malloc);
    scanner = perplexFileScanner(info->logfile);

    info->fdata.brep1_surface_count = info->fdata.brep2_surface_count = 0;
    info->fdata.ssx_count = 0;
    BU_LIST_INIT(&info->fdata.ssx_list);
    BU_LIST_INIT(&info->fdata.isocsx_list);
    perplexSetExtra(scanner, (void *)&info->fdata);

    /* parse */
    while ((token_id = yylex(scanner)) != YYEOF) {
	Parse(parser, token_id, info->fdata.token_data, &info->fdata);
    }
    Parse(parser, 0, info->fdata.token_data, &info->fdata);

    /* clean up */
    ParseFree(parser, dplot_free);
    perplexFree(scanner);

    /* move ssx to dynamic array for easy access */
    info->fdata.ssx = NULL;
    if (info->fdata.ssx_count > 0) {

	info->fdata.ssx = (struct ssx *)bu_malloc(
		sizeof(struct ssx) * info->fdata.ssx_count, "ssx array");

	i = info->fdata.ssx_count - 1;
	while (BU_LIST_WHILE(curr_ssx, ssx, &info->fdata.ssx_list)) {
	    BU_LIST_DEQUEUE(&curr_ssx->l);

	    /* Index only event counts actually present in the log. */
	    curr_ssx->intersecting_isocurves = 0;
	    for (BU_LIST_FOR(curr_isocsx, isocsx, &curr_ssx->isocsx_list))
		++curr_ssx->intersecting_isocurves;
	    curr_ssx->isocsx_events = NULL;
	    if (curr_ssx->intersecting_isocurves > 0) {
		curr_ssx->isocsx_events = (int *)bu_malloc(sizeof(int) *
			curr_ssx->intersecting_isocurves, "isocsx array");

		j = curr_ssx->intersecting_isocurves - 1;
		while (BU_LIST_WHILE(curr_isocsx, isocsx, &curr_ssx->isocsx_list)) {
		    BU_LIST_DEQUEUE(&curr_isocsx->l);
		    curr_ssx->isocsx_events[j--] = curr_isocsx->events;
		    BU_PUT(curr_isocsx, struct isocsx);
		}
	    }
	    info->fdata.ssx[i--] = *curr_ssx;
	    BU_PUT(curr_ssx, struct ssx);
	}
    }
}

int
ged_dplot_core(struct ged *gedp, int argc, const char *argv[])
{
    /* MGED repeats the command on Enter. Retain only the cursor, never
     * the parsed trace or a pointer to the previous database. */
    static struct bu_vls previous = BU_VLS_INIT_ZERO;
    static int step = 0;
    struct dplot_info info = {0};
    struct bu_vls request = BU_VLS_INIT_ZERO;
    const char *cmd = argc >= 3 ? argv[2] : "";
    int pair = -1, iso = -1;
    char extra;
    char *dot;
    int ret;
    struct bu_vls *out = gedp->ged_result_str;
    bu_vls_trunc(out, 0);
    if (BU_STR_EQUAL(cmd, "pairs") && argc == 3) {
	step = 0;
	return ged_dplot_pairs(gedp, argv[1]);
    }
    if (BU_STR_EQUAL(cmd, "loops") || BU_STR_EQUAL(cmd, "loop") || BU_STR_EQUAL(cmd, "gap")) {
	step = 0;
	return ged_dplot_loops(gedp, argc, argv);
    }
    if (!((BU_STR_EQUAL(cmd, "ssx") && (argc == 3 || argc == 4)) ||
	    (BU_STR_EQUAL(cmd, "isocsx") && (argc == 4 || argc == 5)) ||
	    (BU_STR_EQUAL(cmd, "fcurves") && argc == 4) ||
	    ((BU_STR_EQUAL(cmd, "lcurves") || BU_STR_EQUAL(cmd, "faces")) && argc == 3)) ||
	(argc > 3 && (bu_sscanf(argv[3], "%d%c", &pair, &extra) != 1 || pair < 0)) ||
	(argc > 4 && (bu_sscanf(argv[4], "%d%c", &iso, &extra) != 1 || iso < 0))) {
	step = 0;
	bu_vls_printf(out, "Usage: dplot file.dplot command\n"
		"  pairs            face indices, overlap checks and intersection work\n"
		"  ssx [N]          surface pairs or intersections of pair N\n"
		"  isocsx N [M]     isocurves of pair N or overlaps of isocurve M\n"
		"  fcurves N        clipped curves of pair N\n"
		"  lcurves          linked intersection curves\n"
		"  faces            split faces\n"
		"  loops            list loop arrangements\n"
		"  loop N [model|uv] [edge]        oriented edges and selection reasons\n"
		"  gap N edge reference [gain]     sampled separation in model space\n");
	return argc < 3 ? GED_HELP : BRLCAD_ERROR;
    }
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
    info.logfile = fopen(argv[1], "r");
    if (!info.logfile) {
	step = 0;
	bu_vls_printf(out, "Cannot open log file %s\n", argv[1]);
	return BRLCAD_ERROR;
    }
    bu_vls_printf(&request, "%s %s %d %d", argv[1], cmd, pair, iso);
    if (!BU_STR_EQUAL(bu_vls_cstr(&previous), bu_vls_cstr(&request)))
	step = 0;
    info.prefix = bu_strdup(argv[1]);
    dot = strrchr(info.prefix, '.');
    if (dot && !strpbrk(dot, "/\\"))
	*dot = '\0';

    dplot_load_file_data(&info);
    fclose(info.logfile);
    info.out = out;
    /* Reserve room for the surface, event and trim colors. */
    const int color_slots = 16;
    info.block = bv_vlblock_init(&rt_vlfree, color_slots);
    ret = dplot_frame(&info, cmd, pair, iso, step);
    if (info.error)
	ret = BRLCAD_ERROR;
    if (ret != BRLCAD_ERROR)
	ged_dplot_display(gedp, info.block, "dplot_frame");
    bv_vlblock_free(info.block);
    bu_free(info.prefix, "prefix");
    for (int i = 0; i < info.fdata.ssx_count; ++i)
	bu_free(info.fdata.ssx[i].isocsx_events, "isocsx array");
    bu_free(info.fdata.ssx, "ssx array");
    bu_free(info.fdata.face, "split face array");
    bu_vls_free(&previous);
    if (ret == GED_MORE) {
	bu_vls_strcpy(&previous, bu_vls_cstr(&request));
	++step;
    } else {
	step = 0;
    }
    bu_vls_free(&request);
    return ret;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
