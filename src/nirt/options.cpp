/*                        O P T S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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
/** @file nirt/options.cpp
 *
 * Natalie's Interactive Ray-Tracer (NIRT) option parsing.
 *
 * Shared option handling for the NIRT command and standalone program.
 */

/* BRL-CAD includes */
#include "common.h"

#include <iostream>
#include <fstream>
#include <map>
#include <set>
#include <string>

#include "bu/app.h"
#include "bu/malloc.h"
#include "bu/opt.h"
#include "bu/ptbl.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "rt/debug.h"
#include "nirt_private.h"


static int
decode_overlap(struct bu_vls *msg, const char *arg, void *storage)
{
    int *overlap = (int *)storage;

    if (BU_STR_EQUAL(arg, "resolve") || BU_STR_EQUAL(arg, "0"))
	*overlap = NIRT_CLI_OVLP_RESOLVE;
    else if (BU_STR_EQUAL(arg, "rebuild_fastgen") || BU_STR_EQUAL(arg, "1"))
	*overlap = NIRT_CLI_OVLP_REBUILD_FASTGEN;
    else if (BU_STR_EQUAL(arg, "rebuild_all") || BU_STR_EQUAL(arg, "2"))
	*overlap = NIRT_CLI_OVLP_REBUILD_ALL;
    else if (BU_STR_EQUAL(arg, "retain") || BU_STR_EQUAL(arg, "3"))
	*overlap = NIRT_CLI_OVLP_RETAIN;
    else {
	if (msg)
	    bu_vls_printf(msg, "illegal overlap action: '%s'\n", arg);
	return -1;
    }
    return 0;
}

static int
dequeue_scripts(struct bu_vls *UNUSED(msg), const char *UNUSED(arg), void *storage)
{
    struct nirt_cli_opt_vals *values = (struct nirt_cli_opt_vals *)storage;
    for (size_t i = 0; i < BU_PTBL_LEN(&values->init_scripts); i++) {
	char *script = (char *)BU_PTBL_GET(&values->init_scripts, i);
	bu_free(script, "script");
    }
    bu_ptbl_reset(&values->init_scripts);
    values->fmt_set = 0;
    values->script_set = 0;
    return 0;
}

static int
enqueue_script(struct bu_vls *UNUSED(msg), const char *arg, void *storage)
{
    struct nirt_cli_opt_vals *values = (struct nirt_cli_opt_vals *)storage;
    bu_ptbl_ins(&values->init_scripts, (long *)bu_strdup(arg));
    values->script_set = 1;
    return 0;
}

static int
enqueue_attrs(struct bu_vls *UNUSED(msg), const char *arg, void *storage)
{
    struct bu_ptbl *attrs = (struct bu_ptbl *)storage;
    std::map<std::string, char *> sorted_attrs;

    for (size_t i = 0; i < BU_PTBL_LEN(attrs); i++) {
	char *attr = (char *)BU_PTBL_GET(attrs, i);
	sorted_attrs[std::string(attr)] = attr;
    }
    if (sorted_attrs.find(std::string(arg)) == sorted_attrs.end())
	sorted_attrs[std::string(arg)] = bu_strdup(arg);

    bu_ptbl_reset(attrs);
    for (const auto &entry : sorted_attrs)
	bu_ptbl_ins(attrs, (long *)entry.second);
    return 0;
}

static int
enqueue_format(struct bu_vls *msg, const char *arg, void *storage)
{
    struct nirt_cli_opt_vals *values = (struct nirt_cli_opt_vals *)storage;
    std::ifstream file(arg);
    std::string line;

    if (!file.is_open()) {
	struct bu_vls path = BU_VLS_INIT_ZERO;
	bu_vls_printf(&path, "%s/%s.nrt",
		bu_dir(NULL, 0, BU_DIR_DATA, "nirt", NULL), arg);
	file.open(bu_vls_cstr(&path));
	bu_vls_free(&path);
    }
    if (!file.is_open()) {
	if (msg)
	    bu_vls_printf(msg,
		    "ERROR: -f [%s] does not exist as a file or predefined format\n",
		    arg);
	return -1;
    }
    while (std::getline(file, line))
	bu_ptbl_ins(&values->init_scripts, (long *)bu_strdup(line.c_str()));

    bu_vls_sprintf(&values->filename, "%s", arg);
    values->file_cnt++;
    values->fmt_set = 1;
    return 0;
}

static int
parse_vls(struct bu_vls *UNUSED(msg), const char *arg, void *storage)
{
    bu_vls_sprintf((struct bu_vls *)storage, "%s", arg);
    return 0;
}

static int
ignore_deprecated(struct bu_vls *UNUSED(msg), const char *UNUSED(arg), void *UNUSED(storage))
{
    return 0;
}

static const struct bu_arg_option nirt_cli_options[] = {
    BU_ARG_FLAG("h", "help", struct nirt_cli_opt_vals, print_help,
	"Print help and exit"),
    BU_ARG_ALIAS("?", NULL, "help", 1),
    BU_ARG_CUSTOM("A", NULL, struct nirt_cli_opt_vals, attrs,
	enqueue_attrs, "attribute", "Add an attribute to report"),
    BU_ARG_FLAG("M", NULL, struct nirt_cli_opt_vals, read_matrix,
	"Read a matrix and commands from standard input"),
    BU_ARG_CUSTOM_FLAG("b", NULL, "b", struct nirt_cli_opt_vals,
	current_center, ignore_deprecated,
	"Deprecated; backing out before the first shot is the default"),
    BU_ARG_FLAG("c", NULL, struct nirt_cli_opt_vals, current_center,
	"Shoot from the current center"),
    BU_ARG_CUSTOM("e", NULL, struct nirt_cli_opt_vals, current_center,
	enqueue_script, "script", "Run a script before interacting"),
    BU_ARG_CUSTOM("f", NULL, struct nirt_cli_opt_vals, current_center,
	enqueue_format, "format", "Load a predefined format or file"),
    BU_ARG_CUSTOM_FLAG("E", NULL, "E", struct nirt_cli_opt_vals,
	current_center, dequeue_scripts,
	"Ignore earlier -e and -f options"),
    BU_ARG_FLAG("L", NULL, struct nirt_cli_opt_vals, show_formats,
	"List output formatting options"),
    BU_ARG_FLAG("s", NULL, struct nirt_cli_opt_vals, silent_mode,
	"Run in silent mode"),
    BU_ARG_FLAG("v", NULL, struct nirt_cli_opt_vals, verbose_mode,
	"Run in verbose mode"),
    BU_ARG_VALUE("H", NULL, struct nirt_cli_opt_vals, header_mode,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "n",
	"Enable or disable the informational header"),
    BU_ARG_VALUE("u", NULL, struct nirt_cli_opt_vals, use_air,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "n", "Set use_air"),
    BU_ARG_CUSTOM("O", NULL, struct nirt_cli_opt_vals, overlap_claims,
	decode_overlap, "action", "Select overlap claim handling"),
    BU_ARG_VALUE("x", NULL, struct nirt_cli_opt_vals, rt_debug_value,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "value",
	"Set librt diagnostic flags"),
    BU_ARG_CUSTOM("X", NULL, struct nirt_cli_opt_vals, nirt_debug,
	parse_vls, "value", "Set NIRT diagnostic flags"),
    BU_ARG_VECTOR3(NULL, "center", struct nirt_cli_opt_vals, center_model,
	"x,y,z", "Specify the model-space center point"),
    BU_ARG_VECTOR3(NULL, "xyz", struct nirt_cli_opt_vals, center_model,
	"x,y,z", "Specify the model-space center point"),
    BU_ARG_CUSTOM(NULL, "plotfile", struct nirt_cli_opt_vals, plotfile,
	parse_vls, "filename", "Write graphical segment plots to a file"),
    BU_ARG_COLOR_COMPAT(NULL, "color_odd", struct nirt_cli_opt_vals,
	color_odd, "r/g/b", "Set the odd-segment plot color"),
    BU_ARG_COLOR_COMPAT(NULL, "color_even", struct nirt_cli_opt_vals,
	color_even, "r/g/b", "Set the even-segment plot color"),
    BU_ARG_COLOR_COMPAT(NULL, "color_gap", struct nirt_cli_opt_vals,
	color_gap, "r/g/b", "Set the gap plot color"),
    BU_ARG_COLOR_COMPAT(NULL, "color_ovlp", struct nirt_cli_opt_vals,
	color_ovlp, "r/g/b", "Set the overlap plot color"),
    BU_ARG_CUSTOM_FLAG("B", NULL, "B", struct nirt_cli_opt_vals,
	current_center, ignore_deprecated, "Deprecated; no longer used"),
    BU_ARG_OPTION_NULL
};

static const struct bu_arg_operand nirt_cli_operands[] = {
    BU_ARG_OPERAND("database_and_objects", BU_ARG_VALUE_RAW, 0,
	BU_ARG_COUNT_UNLIMITED, "Database and object names", NULL),
    BU_ARG_OPERAND_NULL
};

static const struct bu_arg_schema nirt_cli_schema = BU_ARG_SCHEMA(
    "nirt", "Interactively ray trace geometry", nirt_cli_options,
    nirt_cli_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL));

const struct bu_arg_schema *
nirt_cli_arg_schema(void)
{
    return &nirt_cli_schema;
}

void
nirt_cli_opt_vals_reset(struct nirt_cli_opt_vals *v)
{
    if (!v)
	return;

    struct nirt_cli_opt_vals opt_defaults = NIRT_CLI_OPT_INIT;
    v->current_center = opt_defaults.current_center;
    v->file_cnt = opt_defaults.file_cnt;
    v->header_mode = opt_defaults.header_mode;
    v->overlap_claims = opt_defaults.overlap_claims;
    v->print_help = opt_defaults.print_help;
    v->read_matrix = opt_defaults.read_matrix;
    v->show_formats = opt_defaults.show_formats;
    v->silent_mode = opt_defaults.silent_mode;
    v->use_air = opt_defaults.use_air;
    v->verbose_mode = opt_defaults.verbose_mode;
    v->rt_debug_value = opt_defaults.rt_debug_value;

    // Reset colors
    struct bu_color cyan = BU_COLOR_CYAN;
    struct bu_color yellow = BU_COLOR_YELLOW;
    struct bu_color purple = BU_COLOR_PURPLE;
    struct bu_color white = BU_COLOR_WHITE;
    BU_COLOR_CPY(&v->color_odd, &cyan);
    BU_COLOR_CPY(&v->color_even, &yellow);
    BU_COLOR_CPY(&v->color_gap, &purple);
    BU_COLOR_CPY(&v->color_ovlp, &white);

    bu_vls_trunc(&v->nirt_debug, 0);
    bu_vls_trunc(&v->filename, 0);
    bu_vls_trunc(&v->plotfile, 0);

    for (size_t i = 0; i < BU_PTBL_LEN(&v->init_scripts); i++) {
	char *s = (char *)BU_PTBL_GET(&v->init_scripts, i);
	bu_free(s, "script");
    }
    bu_ptbl_reset(&v->init_scripts);

    for (size_t i = 0; i < BU_PTBL_LEN(&v->attrs); i++) {
	char *s = (char *)BU_PTBL_GET(&v->attrs, i);
	bu_free(s, "script");
    }
    bu_ptbl_reset(&v->attrs);
}

void
nirt_cli_opt_vals_free(struct nirt_cli_opt_vals *v)
{
    if (!v)
	return;

    nirt_cli_opt_vals_reset(v);

    bu_vls_free(&v->nirt_debug);
    bu_vls_free(&v->filename);
    bu_vls_free(&v->plotfile);
    bu_ptbl_free(&v->init_scripts);
    bu_ptbl_free(&v->attrs);
}


void
nirt_cli_opt_mk_args(struct bu_ptbl *tbl, struct nirt_cli_opt_vals *tgt, struct nirt_cli_opt_vals *src, int add_scripts)
{
    if (!tbl || !tgt || !src)
	return;

    char *str = NULL;
    struct bu_vls tmp = BU_VLS_INIT_ZERO;

    if (src->print_help && !tgt->print_help) {
	str = bu_strdup("-h");
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (src->read_matrix && !tgt->read_matrix) {
	str = bu_strdup("-M");
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (src->current_center && !tgt->current_center) {
	str = bu_strdup("-c");
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (src->show_formats && !tgt->show_formats) {
	str = bu_strdup("-L");
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (src->silent_mode && !tgt->silent_mode) {
	str = bu_strdup("-s");
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (src->verbose_mode && !tgt->verbose_mode) {
	str = bu_strdup("-v");
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (src->header_mode != tgt->header_mode) {
	str = bu_strdup("-H");
	bu_ptbl_ins(tbl, (long *)str);
	bu_vls_sprintf(&tmp, "%d", tgt->header_mode);
	str = bu_strdup(bu_vls_cstr(&tmp));
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (src->use_air != tgt->use_air) {
	str = bu_strdup("-u");
	bu_ptbl_ins(tbl, (long *)str);
	bu_vls_sprintf(&tmp, "%d", tgt->use_air);
	str = bu_strdup(bu_vls_cstr(&tmp));
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (src->overlap_claims != tgt->overlap_claims) {
	str = bu_strdup("-O");
	bu_ptbl_ins(tbl, (long *)str);
	bu_vls_sprintf(&tmp, "%d", tgt->overlap_claims);
	str = bu_strdup(bu_vls_cstr(&tmp));
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (bu_vls_strcmp(&src->nirt_debug, &tgt->nirt_debug)) {
	str = bu_strdup("-X");
	bu_ptbl_ins(tbl, (long *)str);
	str = bu_strdup(bu_vls_cstr(&tgt->nirt_debug));
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (bu_vls_strcmp(&src->plotfile , &tgt->plotfile)) {
	str = bu_strdup("--plotfile");
	bu_ptbl_ins(tbl, (long *)str);
	str = bu_strdup(bu_vls_cstr(&tgt->plotfile));
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (!BU_COLOR_NEAR_EQUAL(src->color_odd, tgt->color_odd, VUNITIZE_TOL)) {
	str = bu_strdup("--color_odd");
	bu_ptbl_ins(tbl, (long *)str);
	int rgb[3] = {0, 0, 0};
	bu_color_to_rgb_ints(&tgt->color_odd, &rgb[RED], &rgb[GRN], &rgb[BLU]);
	bu_vls_sprintf(&tmp, "%d/%d/%d", rgb[RED], rgb[GRN], rgb[BLU]);
	str = bu_strdup(bu_vls_cstr(&tmp));
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (!BU_COLOR_NEAR_EQUAL(src->color_even, tgt->color_even, VUNITIZE_TOL)) {
	str = bu_strdup("--color_even");
	bu_ptbl_ins(tbl, (long *)str);
	int rgb[3] = {0, 0, 0};
	bu_color_to_rgb_ints(&tgt->color_even, &rgb[RED], &rgb[GRN], &rgb[BLU]);
	bu_vls_sprintf(&tmp, "%d/%d/%d", rgb[RED], rgb[GRN], rgb[BLU]);
	str = bu_strdup(bu_vls_cstr(&tmp));
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (!BU_COLOR_NEAR_EQUAL(src->color_gap, tgt->color_gap, VUNITIZE_TOL)) {
	str = bu_strdup("--color_gap");
	bu_ptbl_ins(tbl, (long *)str);
	int rgb[3] = {0, 0, 0};
	bu_color_to_rgb_ints(&tgt->color_gap, &rgb[RED], &rgb[GRN], &rgb[BLU]);
	bu_vls_sprintf(&tmp, "%d/%d/%d", rgb[RED], rgb[GRN], rgb[BLU]);
	str = bu_strdup(bu_vls_cstr(&tmp));
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (!BU_COLOR_NEAR_EQUAL(src->color_ovlp, tgt->color_ovlp, VUNITIZE_TOL)) {
	str = bu_strdup("--color_ovlp");
	bu_ptbl_ins(tbl, (long *)str);
	int rgb[3] = {0, 0, 0};
	bu_color_to_rgb_ints(&tgt->color_ovlp, &rgb[RED], &rgb[GRN], &rgb[BLU]);
	bu_vls_sprintf(&tmp, "%d/%d/%d", rgb[RED], rgb[GRN], rgb[BLU]);
	str = bu_strdup(bu_vls_cstr(&tmp));
	bu_ptbl_ins(tbl, (long *)str);
    }

    if (!VNEAR_EQUAL(src->center_model, tgt->center_model, VUNITIZE_TOL)) {
	str = bu_strdup("--xyz");
	bu_ptbl_ins(tbl, (long *)str);
	bu_vls_sprintf(&tmp, "%0.17f,%0.17f,%0.17f", V3ARGS(tgt->center_model));
	str = bu_strdup(bu_vls_cstr(&tmp));
	bu_ptbl_ins(tbl, (long *)str);
    }

    std::set<std::string> attrset;
    for (size_t i = 0; i < BU_PTBL_LEN(&src->attrs); i++) {
	char *a = (char *)BU_PTBL_GET(&src->attrs, i);
	attrset.insert(std::string(a));
    }

    for (size_t i = 0; i < BU_PTBL_LEN(&tgt->attrs); i++) {
	char *a = (char *)BU_PTBL_GET(&tgt->attrs, i);
	if (attrset.find(std::string(a)) == attrset.end()) {
	    str = bu_strdup("-A");
	    bu_ptbl_ins(tbl, (long *)str);
	    str = bu_strdup(a);
	    bu_ptbl_ins(tbl, (long *)str);
	}
    }

    if (add_scripts) {
	for (size_t i = 0; i < BU_PTBL_LEN(&tgt->init_scripts); i++) {
	    char *script = (char *)BU_PTBL_GET(&tgt->init_scripts, i);
	    str = bu_strdup("-e");
	    bu_ptbl_ins(tbl, (long *)str);
	    str = bu_strdup(script);
	    bu_ptbl_ins(tbl, (long *)str);
	}
    }

    bu_vls_free(&tmp);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
