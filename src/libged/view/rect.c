/*                          R E C T . C
 * BRL-CAD
 *
 * Copyright (c) 1998-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file libged/view/rect.c
 *
 * Interactive view rectangle state.
 */

#include "common.h"

#include <math.h>

#include "bu/arg.h"
#include "bu/color.h"
#include "bu/log.h"
#include "vmath.h"

#include "../ged_private.h"
#include "ged_view.h"


static void
rect_usage(struct ged *gedp, const char *command)
{
    bu_vls_printf(gedp->ged_result_str,
	"Usage: %s subcommand [args]\n"
	" active [0|1]                  get or set active drag state\n"
	" draw [0|1]                    get or set rectangle visibility\n"
	" pos [x y]                     get or set pixel position\n"
	" dim [width height]            get or set pixel dimensions\n"
	" x|y|width|height [value]      get or set normalized coordinates\n"
	" canvas|cdim [width height]    get or set canvas dimensions\n"
	" color [color]                 get or set line color\n"
	" background|bg [color]         get or set background color\n"
	" line_width|lwidth [width]      get or set line width\n"
	" line_style|lstyle [style]      get or set solid/dashed style\n"
	" zoom                           zoom the view to the rectangle\n"
	" clear                          clear rectangle position and state\n"
	" get|vars                       report all rectangle state\n", command);
}


static int
rect_canvas_valid(struct ged *gedp, const struct bv_interactive_rect_state *rect)
{
    if (rect->cdim[X] > 0 && rect->cdim[Y] > 0)
	return 1;

    bu_vls_printf(gedp->ged_result_str,
	"rectangle canvas dimensions must be positive before setting coordinates\n");
    return 0;
}


static void
rect_image2view(struct bv_interactive_rect_state *rect)
{
    rect->x = (rect->pos[X] / (fastf_t)rect->cdim[X] - 0.5) * 2.0;
    rect->y = (rect->pos[Y] / (fastf_t)rect->cdim[Y] - 0.5) * 2.0 / rect->aspect;
    rect->width = rect->dim[X] * 2.0 / (fastf_t)rect->cdim[X];
    rect->height = rect->dim[Y] * 2.0 / (fastf_t)rect->cdim[X];
}


static void
rect_view2image(struct bv_interactive_rect_state *rect)
{
    rect->pos[X] = (int)((rect->x * 0.5 + 0.5) * rect->cdim[X]);
    rect->pos[Y] = (int)((rect->y * rect->aspect * 0.5 + 0.5) * rect->cdim[Y]);
    rect->dim[X] = (int)(rect->width * rect->cdim[X] * 0.5);
    rect->dim[Y] = (int)(rect->height * rect->cdim[X] * 0.5);
}


static void
rect_adjust_for_zoom(struct bv_interactive_rect_state *rect)
{
    fastf_t width = fabs(rect->width);
    fastf_t height = fabs(rect->height);

    if (width >= height)
	rect->height = copysign(width / rect->aspect, rect->height);
    else
	rect->width = copysign(height * rect->aspect, rect->width);
}


static int
rect_zoom(struct ged *gedp)
{
    struct bv_interactive_rect_state *rect = &gedp->ged_gvp->gv_s->gv_rect;
    point_t old_model_center;
    point_t new_model_center;
    point_t old_view_center;
    point_t new_view_center;

    if (ZERO(rect->width) && ZERO(rect->height))
	return BRLCAD_OK;

    rect_adjust_for_zoom(rect);
    MAT_DELTAS_GET_NEG(old_model_center, gedp->ged_gvp->gv_center);
    MAT4X3PNT(old_view_center, gedp->ged_gvp->gv_model2view, old_model_center);
    VSET(new_view_center, rect->x + rect->width * 0.5,
	rect->y + rect->height * 0.5, old_view_center[Z]);
    MAT4X3PNT(new_model_center, gedp->ged_gvp->gv_view2model, new_view_center);

    fastf_t width = fabs(rect->width);
    fastf_t height = fabs(rect->height);
    fastf_t scale = (width >= height) ? width * 0.5 : height * rect->aspect * 0.5;
    if (scale <= SMALL_FASTF || !isfinite(scale))
	return BRLCAD_OK;

    MAT_DELTAS_VEC_NEG(gedp->ged_gvp->gv_center, new_model_center);
    bv_view_set_scale(gedp->ged_gvp, gedp->ged_gvp->gv_scale * scale);
    bv_update(gedp->ged_gvp);
    return BRLCAD_OK;
}


static int
rect_parse_int(struct ged *gedp, const char *value, int *result)
{
    if (bu_arg_integer_from_str(NULL, result, value, 0))
	return BRLCAD_OK;
    bu_vls_printf(gedp->ged_result_str, "invalid integer: %s\n", value);
    return BRLCAD_ERROR;
}


static int
rect_parse_fastf(struct ged *gedp, const char *value, fastf_t *result)
{
    if (bu_arg_number_from_str(NULL, result, value))
	return BRLCAD_OK;
    bu_vls_printf(gedp->ged_result_str, "invalid number: %s\n", value);
    return BRLCAD_ERROR;
}


static int
rect_toggle(struct ged *gedp, int *value, const char *name, int argc, const char **argv)
{
    if (!argc) {
	bu_vls_printf(gedp->ged_result_str, "%d", *value);
	return BRLCAD_OK;
    }
    int input = 0;
    if (argc != 1 || rect_parse_int(gedp, argv[0], &input) != BRLCAD_OK) {
	if (argc != 1)
	    bu_vls_printf(gedp->ged_result_str, "%s accepts zero or one argument\n", name);
	return BRLCAD_ERROR;
    }
    *value = input ? 1 : 0;
    return BRLCAD_OK;
}


static int
rect_color(struct ged *gedp, int color[3], const char *name, int argc, const char **argv)
{
    if (!argc) {
	bu_vls_printf(gedp->ged_result_str, "%d %d %d", V3ARGS(color));
	return BRLCAD_OK;
    }
    struct bu_color parsed;
    int consumed = bu_arg_color_from_argv(&parsed, (size_t)argc,
	(const char * const *)argv);
    if ((consumed != 1 && consumed != 3) || consumed != argc) {
	bu_vls_printf(gedp->ged_result_str, "invalid %s color\n", name);
	return BRLCAD_ERROR;
    }
    bu_color_to_rgb_ints(&parsed, &color[0], &color[1], &color[2]);
    return BRLCAD_OK;
}


static void
rect_get(struct ged *gedp, const struct bv_interactive_rect_state *rect)
{
    bu_vls_printf(gedp->ged_result_str,
	"active = %d\ndraw = %d\npos = %d %d\ndim = %d %d\n"
	"x = %.17g\ny = %.17g\nwidth = %.17g\nheight = %.17g\n"
	"canvas = %d %d\ncolor = %d %d %d\nbackground = %d %d %d\n"
	"line_width = %d\nline_style = %d\n",
	rect->active, rect->draw, V2ARGS(rect->pos), V2ARGS(rect->dim),
	rect->x, rect->y, rect->width, rect->height, V2ARGS(rect->cdim),
	V3ARGS(rect->color), V3ARGS(rect->bg), rect->line_width, rect->line_style);
}


static const char * const rect_bool_keywords[] = {"0", "1", NULL};
static const struct bu_arg_operand rect_bool_operands[] = {
    BU_ARG_OPERAND_KEYWORDS("enabled", BU_ARG_VALUE_KEYWORD, 0, 1,
	"Zero to disable or one to enable", NULL, rect_bool_keywords),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand rect_integer_pair_operands[] = {
    BU_ARG_OPERAND("coordinates", BU_ARG_VALUE_INTEGER, 0, 2,
	"Optional pair of integer coordinates", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand rect_positive_pair_operands[] = {
    BU_ARG_OPERAND_INTEGER_RANGE("dimensions", 0, 2, 1, 1, 0, 0,
	"Optional positive canvas dimensions", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand rect_number_operands[] = {
    BU_ARG_OPERAND("value", BU_ARG_VALUE_NUMBER, 0, 1,
	"Optional normalized coordinate", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_shape rect_rgb_shape = {
    BU_ARG_SHAPE_RGB, 1, 3, "packed r/g/b or three RGB channels",
    NULL, NULL
};
static const struct bu_arg_operand rect_color_operands[] = {
    BU_ARG_OPERAND_SHAPED("color", BU_ARG_VALUE_RAW, 0, 3, NULL,
	"Optional packed r/g/b or three RGB channels", NULL, &rect_rgb_shape),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand rect_integer_operands[] = {
    BU_ARG_OPERAND("value", BU_ARG_VALUE_INTEGER, 0, 1,
	"Optional integer value", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand rect_style_operands[] = {
    BU_ARG_OPERAND("style", BU_ARG_VALUE_RAW, 0, 1,
	"Optional solid, dashed, or integer style", NULL),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand rect_rt_operands[] = {
    BU_ARG_OPERAND("rt_arguments", BU_ARG_VALUE_RAW, 0, BU_ARG_COUNT_UNLIMITED,
	"Arguments forwarded to the raytracer", NULL),
    BU_ARG_OPERAND_NULL
};

static int
rect_integer_pair_validate(const struct bu_arg_schema *UNUSED(schema), size_t argc,
    const char **argv, size_t cursor_arg, struct bu_arg_validate_result *result)
{
    return bu_arg_integer_pair_optional_validate(argc, argv, cursor_arg, result);
}

static int
rect_positive_pair_validate(const struct bu_arg_schema *schema, size_t argc,
    const char **argv, size_t cursor_arg, struct bu_arg_validate_result *result)
{
    int ret = rect_integer_pair_validate(schema, argc, argv, cursor_arg, result);

    if (ret || result->state == BU_ARG_VALIDATE_INVALID)
	return ret;
    for (size_t i = 0; i < argc; i++) {
	if (bu_arg_positive_integer_validate(NULL, argv[i]) != 0) {
	    bu_arg_validate_result_clear(result);
	    result->state = BU_ARG_VALIDATE_INVALID;
	    result->token_start = i;
	    result->token_end = i;
	    result->expected = BU_ARG_EXPECT_OPERAND;
	    result->completion_type = BU_ARG_VALUE_INTEGER;
	    result->hint = "canvas dimensions must be positive integers";
	    break;
	}
    }
    return 0;
}

static int
rect_color_validate(const struct bu_arg_schema *UNUSED(schema), size_t argc,
    const char **argv, size_t cursor_arg, struct bu_arg_validate_result *result)
{
    return bu_arg_color_optional_validate(argc, argv, cursor_arg, result);
}

#define RECT_SCHEMA(_id, _name, _help, _operands, _validator) \
    static const struct bu_arg_schema _id##_schema = BU_ARG_SCHEMA( \
	_name, _help, NULL, _operands, BU_ARG_PARSE_STOP_AT_FIRST_OPERAND, \
	BU_ARG_SCHEMA_META(NULL, NULL, _validator, NULL))
RECT_SCHEMA(rect_active, "active", "Query or set active drag state", rect_bool_operands, NULL);
RECT_SCHEMA(rect_draw, "draw", "Query or set rectangle visibility", rect_bool_operands, NULL);
RECT_SCHEMA(rect_pos, "pos", "Query or set pixel position", rect_integer_pair_operands, rect_integer_pair_validate);
RECT_SCHEMA(rect_dim, "dim", "Query or set pixel dimensions", rect_integer_pair_operands, rect_integer_pair_validate);
RECT_SCHEMA(rect_x, "x", "Query or set normalized X position", rect_number_operands, NULL);
RECT_SCHEMA(rect_y, "y", "Query or set normalized Y position", rect_number_operands, NULL);
RECT_SCHEMA(rect_width, "width", "Query or set normalized width", rect_number_operands, NULL);
RECT_SCHEMA(rect_height, "height", "Query or set normalized height", rect_number_operands, NULL);
RECT_SCHEMA(rect_canvas, "canvas", "Query or set canvas dimensions", rect_positive_pair_operands, rect_positive_pair_validate);
RECT_SCHEMA(rect_color, "color", "Query or set line color", rect_color_operands, rect_color_validate);
RECT_SCHEMA(rect_background, "background", "Query or set background color", rect_color_operands, rect_color_validate);
RECT_SCHEMA(rect_line_width, "line_width", "Query or set line width", rect_integer_operands, NULL);
RECT_SCHEMA(rect_line_style, "line_style", "Query or set line style", rect_style_operands, NULL);
RECT_SCHEMA(rect_zoom, "zoom", "Zoom the view to the rectangle", NULL, NULL);
RECT_SCHEMA(rect_clear, "clear", "Clear rectangle position and state", NULL, NULL);
RECT_SCHEMA(rect_get, "get", "Report all rectangle state", NULL, NULL);
RECT_SCHEMA(rect_rt, "rt", "Raytrace the selected rectangle", rect_rt_operands, NULL);
RECT_SCHEMA(rect_fb, "fb", "Query or set rectangular framebuffer refresh", rect_bool_operands, NULL);
#undef RECT_SCHEMA

GED_EXPORT const struct bu_arg_schema ged_rect_native_schema = BU_ARG_SCHEMA(
    "rect", "Query or configure the current view rectangle", NULL, NULL,
    BU_ARG_PARSE_OPTIONS_FIRST, BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));

static const char * const rect_canvas_aliases[] = {"cdim", NULL};
static const char * const rect_background_aliases[] = {"bg", NULL};
static const char * const rect_line_width_aliases[] = {"lwidth", NULL};
static const char * const rect_line_style_aliases[] = {"lstyle", NULL};
static const char * const rect_get_aliases[] = {"vars", NULL};

#define RECT_NODE(_schema, _aliases) \
    BU_ARG_TREE_NODE(&_schema, _aliases, NULL, BU_ARG_TREE_CHILD_AFTER_OPTIONS, _view_cmd_rect)
GED_EXPORT const struct bu_arg_tree_node ged_rect_subcommands[] = {
    RECT_NODE(rect_active_schema, NULL),
    RECT_NODE(rect_draw_schema, NULL),
    RECT_NODE(rect_pos_schema, NULL),
    RECT_NODE(rect_dim_schema, NULL),
    RECT_NODE(rect_x_schema, NULL),
    RECT_NODE(rect_y_schema, NULL),
    RECT_NODE(rect_width_schema, NULL),
    RECT_NODE(rect_height_schema, NULL),
    RECT_NODE(rect_canvas_schema, rect_canvas_aliases),
    RECT_NODE(rect_color_schema, NULL),
    RECT_NODE(rect_background_schema, rect_background_aliases),
    RECT_NODE(rect_line_width_schema, rect_line_width_aliases),
    RECT_NODE(rect_line_style_schema, rect_line_style_aliases),
    RECT_NODE(rect_zoom_schema, NULL),
    RECT_NODE(rect_clear_schema, NULL),
    RECT_NODE(rect_get_schema, rect_get_aliases),
    BU_ARG_TREE_NODE_NULL
};
GED_EXPORT const struct bu_arg_tree ged_rect_tree = {
    &ged_rect_native_schema, ged_rect_subcommands, BU_ARG_TREE_CHILD_AFTER_OPTIONS
};

static const struct bu_arg_tree_node rect_legacy_subcommands[] = {
    RECT_NODE(rect_active_schema, NULL),
    RECT_NODE(rect_draw_schema, NULL),
    RECT_NODE(rect_pos_schema, NULL),
    RECT_NODE(rect_dim_schema, NULL),
    RECT_NODE(rect_x_schema, NULL),
    RECT_NODE(rect_y_schema, NULL),
    RECT_NODE(rect_width_schema, NULL),
    RECT_NODE(rect_height_schema, NULL),
    RECT_NODE(rect_canvas_schema, rect_canvas_aliases),
    RECT_NODE(rect_color_schema, NULL),
    RECT_NODE(rect_background_schema, rect_background_aliases),
    RECT_NODE(rect_line_width_schema, rect_line_width_aliases),
    RECT_NODE(rect_line_style_schema, rect_line_style_aliases),
    RECT_NODE(rect_zoom_schema, NULL),
    RECT_NODE(rect_clear_schema, NULL),
    RECT_NODE(rect_get_schema, rect_get_aliases),
    RECT_NODE(rect_rt_schema, NULL),
    RECT_NODE(rect_fb_schema, NULL),
    BU_ARG_TREE_NODE_NULL
};
#undef RECT_NODE
static const struct bu_arg_tree rect_legacy_tree = {
    &ged_rect_native_schema, rect_legacy_subcommands,
    BU_ARG_TREE_CHILD_AFTER_OPTIONS
};

static int
ged_rect_grammar_validate(struct ged *gedp, const char *input,
    size_t cursor_pos, struct ged_cmd_validate_result *result)
{
    return ged_cmd_tree_validate(gedp, &rect_legacy_tree, input,
	cursor_pos, result);
}

static int
ged_rect_grammar_analyze(struct ged *gedp, const char *input,
    struct ged_cmd_analysis *analysis)
{
    return ged_cmd_tree_analyze(gedp, &rect_legacy_tree, input, analysis);
}

static char *
ged_rect_grammar_json(void)
{
    return bu_arg_tree_describe_json(&rect_legacy_tree);
}

static int
ged_rect_grammar_lint(struct bu_vls *msgs)
{
    return bu_arg_tree_lint(&rect_legacy_tree, msgs);
}

static char *
ged_rect_grammar_help(const char *invocation)
{
    return bu_arg_tree_help(&rect_legacy_tree, invocation);
}

GED_EXPORT const struct ged_cmd_grammar ged_rect_grammar = {
    "rect", "Query or configure the current view rectangle",
    ged_rect_grammar_validate, ged_rect_grammar_analyze,
    ged_rect_grammar_json, ged_rect_grammar_lint, NULL,
    ged_rect_grammar_help
};


int
_ged_rect_core(struct ged *gedp, int argc, const char *argv[])
{
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);
    bu_vls_trunc(gedp->ged_result_str, 0);

    if (argc < 2 || BU_STR_EQUAL(argv[1], "help")) {
	rect_usage(gedp, argv[0]);
	return (argc < 2) ? BRLCAD_ERROR : GED_HELP;
    }

    const char *command = argv[0];
    const char *subcmd = argv[1];
    argc -= 2;
    argv += 2;
    struct bv_interactive_rect_state *rect = &gedp->ged_gvp->gv_s->gv_rect;

    if (BU_STR_EQUAL(subcmd, "active"))
	return rect_toggle(gedp, &rect->active, subcmd, argc, argv);
    if (BU_STR_EQUAL(subcmd, "draw"))
	return rect_toggle(gedp, &rect->draw, subcmd, argc, argv);

    if (BU_STR_EQUAL(subcmd, "pos") || BU_STR_EQUAL(subcmd, "dim") ||
	BU_STR_EQUAL(subcmd, "canvas") || BU_STR_EQUAL(subcmd, "cdim")) {
	int *values = BU_STR_EQUAL(subcmd, "pos") ? rect->pos :
	    (BU_STR_EQUAL(subcmd, "dim") ? rect->dim : rect->cdim);
	if (!argc) {
	    bu_vls_printf(gedp->ged_result_str, "%d %d", V2ARGS(values));
	    return BRLCAD_OK;
	}
	int input[2] = {0, 0};
	if (argc != 2 || rect_parse_int(gedp, argv[0], &input[X]) != BRLCAD_OK ||
	    rect_parse_int(gedp, argv[1], &input[Y]) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	if (values == rect->cdim) {
	    if (input[X] <= 0 || input[Y] <= 0) {
		bu_vls_printf(gedp->ged_result_str, "rectangle canvas dimensions must be positive\n");
		return BRLCAD_ERROR;
	    }
	    V2MOVE(rect->cdim, input);
	    rect->aspect = (fastf_t)input[X] / input[Y];
	} else {
	    if (!rect_canvas_valid(gedp, rect))
		return BRLCAD_ERROR;
	    V2MOVE(values, input);
	}
	rect_image2view(rect);
	return BRLCAD_OK;
    }

    fastf_t *normalized = NULL;
    if (BU_STR_EQUAL(subcmd, "x")) normalized = &rect->x;
    if (BU_STR_EQUAL(subcmd, "y")) normalized = &rect->y;
    if (BU_STR_EQUAL(subcmd, "width")) normalized = &rect->width;
    if (BU_STR_EQUAL(subcmd, "height")) normalized = &rect->height;
    if (normalized) {
	if (!argc) {
	    bu_vls_printf(gedp->ged_result_str, "%.17g", *normalized);
	    return BRLCAD_OK;
	}
	if (!rect_canvas_valid(gedp, rect))
	    return BRLCAD_ERROR;
	fastf_t input = 0.0;
	if (argc != 1 || rect_parse_fastf(gedp, argv[0], &input) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	*normalized = input;
	rect_view2image(rect);
	return BRLCAD_OK;
    }

    if (BU_STR_EQUAL(subcmd, "color"))
	return rect_color(gedp, rect->color, subcmd, argc, argv);
    if (BU_STR_EQUAL(subcmd, "background") || BU_STR_EQUAL(subcmd, "bg"))
	return rect_color(gedp, rect->bg, subcmd, argc, argv);

    if (BU_STR_EQUAL(subcmd, "line_width") || BU_STR_EQUAL(subcmd, "lwidth")) {
	if (!argc) {
	    bu_vls_printf(gedp->ged_result_str, "%d", rect->line_width);
	    return BRLCAD_OK;
	}
	int width = 0;
	if (argc != 1 || rect_parse_int(gedp, argv[0], &width) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	rect->line_width = (width > 0) ? width : 0;
	return BRLCAD_OK;
    }

    if (BU_STR_EQUAL(subcmd, "line_style") || BU_STR_EQUAL(subcmd, "lstyle")) {
	if (!argc) {
	    bu_vls_printf(gedp->ged_result_str, "%d", rect->line_style);
	    return BRLCAD_OK;
	}
	if (argc != 1) {
	    bu_vls_printf(gedp->ged_result_str, "%s accepts zero or one argument\n", subcmd);
	    return BRLCAD_ERROR;
	}
	if (BU_STR_EQUAL(argv[0], "solid")) rect->line_style = 0;
	else if (BU_STR_EQUAL(argv[0], "dashed")) rect->line_style = 1;
	else {
	    int style = 0;
	    if (rect_parse_int(gedp, argv[0], &style) != BRLCAD_OK)
		return BRLCAD_ERROR;
	    rect->line_style = style > 0 ? 1 : 0;
	}
	return BRLCAD_OK;
    }

    if (BU_STR_EQUAL(subcmd, "zoom")) {
	if (!argc)
	    return rect_zoom(gedp);
	bu_vls_printf(gedp->ged_result_str, "zoom accepts no arguments\n");
	return BRLCAD_ERROR;
    }
    if (BU_STR_EQUAL(subcmd, "clear")) {
	if (argc) {
	    bu_vls_printf(gedp->ged_result_str, "clear accepts no arguments\n");
	    return BRLCAD_ERROR;
	}
	rect->active = 0;
	rect->draw = 0;
	V2SET(rect->pos, 0, 0);
	V2SET(rect->dim, 0, 0);
	rect->x = rect->y = rect->width = rect->height = 0.0;
	return BRLCAD_OK;
    }
    if (BU_STR_EQUAL(subcmd, "get") || BU_STR_EQUAL(subcmd, "vars")) {
	if (argc) {
	    bu_vls_printf(gedp->ged_result_str, "%s accepts no arguments\n", subcmd);
	    return BRLCAD_ERROR;
	}
	rect_get(gedp, rect);
	return BRLCAD_OK;
    }

    bu_vls_printf(gedp->ged_result_str, "unrecognized rectangle subcommand '%s'\n", subcmd);
    rect_usage(gedp, command);
    return BRLCAD_ERROR;
}


int
_view_cmd_rect(void *bs, int argc, const char **argv)
{
    struct _ged_view_info *view_info = (struct _ged_view_info *)bs;
    struct bview *saved_view = view_info->gedp->ged_gvp;
    view_info->gedp->ged_gvp = view_info->cv;
    int ret = _ged_rect_core(view_info->gedp, argc, argv);
    view_info->gedp->ged_gvp = saved_view;
    return ret;
}


int
ged_rect_core(struct ged *gedp, int argc, const char *argv[])
{
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);
    bu_log("WARNING: top-level 'rect' is deprecated and will be removed in a future release - use 'view rect' instead.\n");

    if (argc > 1 && BU_STR_EQUAL(argv[1], "rt")) {
	int extra = argc - 2;
	if (extra == 1) {
	    int legacy_port = 0;
	    if (bu_arg_integer_from_str(NULL, &legacy_port, argv[2], 0))
		extra = 0;
	}
	const char **ert_argv = (const char **)bu_calloc(extra + 2, sizeof(char *), "rect ert arguments");
	ert_argv[0] = "ert";
	ert_argv[1] = "--rect";
	for (int i = 0; i < extra; i++)
	    ert_argv[i + 2] = argv[i + 2];
	int ret = ged_exec_ert(gedp, extra + 2, ert_argv);
	bu_free(ert_argv, "rect ert arguments");
	return ret;
    }

    if (argc > 1 && BU_STR_EQUAL(argv[1], "fb")) {
	GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
	bu_vls_trunc(gedp->ged_result_str, 0);
	const char *get_area[] = {"dm", "fb", "area"};
	int ret = ged_exec(gedp, 3, get_area);
	if (ret != BRLCAD_OK)
	    return ret;
	int enabled = BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "rect");
	if (argc == 2) {
	    bu_vls_sprintf(gedp->ged_result_str, "%d", enabled);
	    return BRLCAD_OK;
	}
	if (argc == 3) {
	    ret = rect_toggle(gedp, &enabled, "fb", 1, &argv[2]);
	    if (ret != BRLCAD_OK)
		return ret;
	    const char *set_area[] = {"dm", "fb", "area", enabled ? "rect" : "all"};
	    return ged_exec(gedp, 4, set_area);
	}
	bu_vls_printf(gedp->ged_result_str, "fb accepts zero or one argument\n");
	return BRLCAD_ERROR;
    }

    return _ged_rect_core(gedp, argc, argv);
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
