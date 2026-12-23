/*                        P L O T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file libged/bot/plot.cpp
 *
 * Visual inspection of BoT mesh components and per-face data.
 */

#include "common.h"

#include <climits>
#include <cmath>
#include <set>
#include <vector>

#include "bu/arg.h"
#include "bu/cmd.h"
#include "bv/vlist.h"
#include "rt/primitives/bot.h"

#include "../ged_private.h"
#include "./ged_bot.h"

struct _ged_bot_iplot {
    struct _ged_bot_info *gb;
    struct bu_vls *vls;
    const struct bu_cmdtab *cmds;
    const struct rt_bot_internal *bot;
};

static const struct bu_arg_operand bot_plot_indices_operands[] = {
    BU_ARG_OPERAND("indices", BU_ARG_VALUE_RAW, 0, BU_ARG_COUNT_UNLIMITED,
	"Index or index-list/range specification", NULL),
    BU_ARG_OPERAND_NULL
};

struct bot_plot_face_args {
    int outline;
};

static const struct bu_arg_option bot_plot_face_options[] = {
    BU_ARG_FLAG("", "outline", struct bot_plot_face_args, outline,
	"Draw boundaries without crosshatching"),
    BU_ARG_OPTION_NULL
};

static const struct bu_arg_schema bot_plot_face_schema = BU_ARG_SCHEMA(
    "F", "Plot triangle faces", bot_plot_face_options,
    bot_plot_indices_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));

struct bot_plot_normal_args {
    fastf_t scale;
};

static const struct bu_arg_option bot_plot_normal_options[] = {
    BU_ARG_VALUE("s", "scale", struct bot_plot_normal_args, scale,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "length", "Normal vector length"),
    BU_ARG_OPTION_NULL
};

static const struct bu_arg_schema bot_plot_normal_schema = BU_ARG_SCHEMA(
    "normal", "Plot surface normals", bot_plot_normal_options,
    bot_plot_indices_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META(NULL, NULL, NULL, NULL));

static int
_bot_plot_msgs(void *bs, int argc, const char **argv, const char *usage, const char *purpose)
{
    struct _ged_bot_iplot *gib = (struct _ged_bot_iplot *)bs;
    if (argc == 2 && BU_STR_EQUAL(argv[1], HELPFLAG)) {
	bu_vls_printf(gib->vls, "%s\n%s\n", usage, purpose);
	return 1;
    }
    if (argc == 2 && BU_STR_EQUAL(argv[1], PURPOSEFLAG)) {
	bu_vls_printf(gib->vls, "%s\n", purpose);
	return 1;
    }
    return 0;
}

static void
_bot_plot_output(struct _ged_bot_iplot *gib, const char *type)
{
    struct bu_vls name = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&name, "_BOT_%s_%s", type, gib->gb->solid_name.c_str());
    if (gib->gb->gedp->new_cmd_forms) {
	struct bu_vls root = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&root, "bot::%s", bu_vls_cstr(&name));
	bv_vlblock_obj(gib->gb->vbp, gib->gb->gedp->ged_gvp, bu_vls_cstr(&root));
	bu_vls_free(&root);
    } else {
	_ged_cvt_vlblock_to_solids(gib->gb->gedp, gib->gb->vbp, bu_vls_cstr(&name), 0);
    }
    bu_vls_free(&name);
}

static struct bu_list *
_bot_plot_vhead(struct _ged_bot_iplot *gib)
{
    unsigned char rgb[3] = {255, 255, 0};
    if (gib->gb->color)
	bu_color_to_rgb_chars(gib->gb->color, rgb);
    return bv_vlblock_find(gib->gb->vbp, rgb[0], rgb[1], rgb[2]);
}

static int
_bot_plot_indices(std::set<int> &indices, struct _ged_bot_iplot *gib,
	int argc, const char **argv, size_t count, const char *type)
{
    if (count > INT_MAX) {
	bu_vls_printf(gib->vls, "%s count exceeds supported index range\n", type);
	return BRLCAD_ERROR;
    }
    if (_bot_face_specifiers(indices, gib->vls, argc, argv) != BRLCAD_OK)
	return BRLCAD_ERROR;
    if (!indices.size()) {
	for (size_t i = 0; i < count; i++)
	    indices.insert((int)i);
    }
    for (int index : indices) {
	if (index < 0 || (size_t)index >= count) {
	    bu_vls_printf(gib->vls, "%s index %d out of range (0..%zu)\n",
		type, index, count ? count - 1 : 0);
	    return BRLCAD_ERROR;
	}
    }
    return BRLCAD_OK;
}

static int
_bot_plot_face_vertices(point_t vertices[3], struct _ged_bot_iplot *gib, int face_index)
{
    for (int corner = 0; corner < 3; corner++) {
	int vertex_index = gib->bot->faces[face_index * 3 + corner];
	if (vertex_index < 0 || (size_t)vertex_index >= gib->bot->num_vertices) {
	    bu_vls_printf(gib->vls, "face %d references invalid vertex %d\n",
		face_index, vertex_index);
	    return BRLCAD_ERROR;
	}
	VMOVE(vertices[corner], &gib->bot->vertices[vertex_index * 3]);
    }
    return BRLCAD_OK;
}

static int
_bot_plot_face_normal(vect_t normal, point_t vertices[3], struct _ged_bot_iplot *gib,
	int face_index)
{
    if (_bot_plot_face_vertices(vertices, gib, face_index) != BRLCAD_OK)
	return BRLCAD_ERROR;
    vect_t edge1, edge2;
    VSUB2(edge1, vertices[1], vertices[0]);
    VSUB2(edge2, vertices[2], vertices[0]);
    VCROSS(normal, edge1, edge2);
    if (ZERO(MAGNITUDE(normal))) {
	bu_vls_printf(gib->vls, "face %d is degenerate\n", face_index);
	return BRLCAD_ERROR;
    }
    VUNITIZE(normal);
    return BRLCAD_OK;
}

static fastf_t
_bot_plot_scale(const struct rt_bot_internal *bot)
{
    if (!bot->num_vertices)
	return 1.0;
    point_t minimum, maximum;
    VMOVE(minimum, bot->vertices);
    VMOVE(maximum, bot->vertices);
    for (size_t i = 1; i < bot->num_vertices; i++)
	VMINMAX(minimum, maximum, &bot->vertices[i * 3]);
    fastf_t diagonal = DIST_PNT_PNT(minimum, maximum);
    return ZERO(diagonal) ? 1.0 : 0.05 * diagonal;
}

static void
_bot_plot_line(struct _ged_bot_iplot *gib, struct bu_list *vhead,
	const point_t start, const point_t end)
{
    BV_ADD_VLIST(gib->gb->vlfree, vhead, start, BV_VLIST_LINE_MOVE);
    BV_ADD_VLIST(gib->gb->vlfree, vhead, end, BV_VLIST_LINE_DRAW);
}

static void
_bot_plot_hatched_face(struct _ged_bot_iplot *gib, struct bu_list *vhead,
	point_t vertices[3], bool hatch)
{
    _bot_plot_line(gib, vhead, vertices[0], vertices[1]);
    _bot_plot_line(gib, vhead, vertices[1], vertices[2]);
    _bot_plot_line(gib, vhead, vertices[2], vertices[0]);
    if (!hatch)
	return;

    const fastf_t fractions[] = {0.25, 0.5, 0.75};
    for (fastf_t fraction : fractions) {
	point_t first, second;
	VBLEND2(first, 1.0 - fraction, vertices[0], fraction, vertices[1]);
	VBLEND2(second, 1.0 - fraction, vertices[0], fraction, vertices[2]);
	_bot_plot_line(gib, vhead, first, second);
	VBLEND2(first, 1.0 - fraction, vertices[1], fraction, vertices[0]);
	VBLEND2(second, 1.0 - fraction, vertices[1], fraction, vertices[2]);
	_bot_plot_line(gib, vhead, first, second);
    }
}

extern "C" int
_bot_cmd_face_plot(void *bs, int argc, const char **argv)
{
    const char *usage = "bot [options] plot <objname> F [--outline] [[index][index-index]]";
    const char *purpose = "triangle faces, crosshatched by default";
    if (_bot_plot_msgs(bs, argc, argv, usage, purpose))
	return BRLCAD_OK;
    argc--; argv++;

    struct _ged_bot_iplot *gib = (struct _ged_bot_iplot *)bs;
    struct bot_plot_face_args args = {0};
    int operand_index = bu_arg_schema_parse_complete(&bot_plot_face_schema,
	&args, gib->vls, argc, argv);
    if (operand_index < 0)
	return BRLCAD_ERROR;
    argc -= operand_index;
    argv += operand_index;

    std::set<int> faces;
    if (_bot_plot_indices(faces, gib, argc, argv, gib->bot->num_faces, "face") != BRLCAD_OK)
	return BRLCAD_ERROR;
    struct bu_list *vhead = _bot_plot_vhead(gib);
    for (int face_index : faces) {
	point_t vertices[3];
	if (_bot_plot_face_vertices(vertices, gib, face_index) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	_bot_plot_hatched_face(gib, vhead, vertices, !args.outline);
    }
    _bot_plot_output(gib, "F");
    return BRLCAD_OK;
}

extern "C" int
_bot_cmd_edge_plot(void *bs, int argc, const char **argv)
{
    const char *usage = "bot [options] plot <objname> E [[index][index-index]]";
    const char *purpose = "unique mesh edges";
    if (_bot_plot_msgs(bs, argc, argv, usage, purpose))
	return BRLCAD_OK;
    argc--; argv++;
    struct _ged_bot_iplot *gib = (struct _ged_bot_iplot *)bs;
    size_t *edge_vertices = NULL;
    size_t edge_count = rt_bot_get_edge_list(gib->bot, &edge_vertices);
    std::set<int> edges;
    if (_bot_plot_indices(edges, gib, argc, argv, edge_count, "edge") != BRLCAD_OK) {
	if (edge_vertices)
	    bu_free(edge_vertices, "BoT edge list");
	return BRLCAD_ERROR;
    }
    struct bu_list *vhead = _bot_plot_vhead(gib);
    for (int edge_index : edges) {
	size_t first = edge_vertices[edge_index * 2];
	size_t second = edge_vertices[edge_index * 2 + 1];
	if (first >= gib->bot->num_vertices || second >= gib->bot->num_vertices) {
	    bu_vls_printf(gib->vls, "edge %d references an invalid vertex\n", edge_index);
	    bu_free(edge_vertices, "BoT edge list");
	    return BRLCAD_ERROR;
	}
	_bot_plot_line(gib, vhead, &gib->bot->vertices[first * 3],
	    &gib->bot->vertices[second * 3]);
    }
    if (edge_vertices)
	bu_free(edge_vertices, "BoT edge list");
    _bot_plot_output(gib, "E");
    return BRLCAD_OK;
}

extern "C" int
_bot_cmd_vertex_plot(void *bs, int argc, const char **argv)
{
    const char *usage = "bot [options] plot <objname> V [[index][index-index]]";
    const char *purpose = "mesh vertices";
    if (_bot_plot_msgs(bs, argc, argv, usage, purpose))
	return BRLCAD_OK;
    argc--; argv++;
    struct _ged_bot_iplot *gib = (struct _ged_bot_iplot *)bs;
    std::set<int> vertices;
    if (_bot_plot_indices(vertices, gib, argc, argv, gib->bot->num_vertices, "vertex") != BRLCAD_OK)
	return BRLCAD_ERROR;
    struct bu_list *vhead = _bot_plot_vhead(gib);
    BV_VLIST_SET_POINT_SIZE(gib->gb->vlfree, vhead, 5.0);
    for (int vertex_index : vertices)
	BV_ADD_VLIST(gib->gb->vlfree, vhead,
	    &gib->bot->vertices[vertex_index * 3], BV_VLIST_POINT_DRAW);
    _bot_plot_output(gib, "V");
    return BRLCAD_OK;
}

extern "C" int
_bot_cmd_face_normal_plot(void *bs, int argc, const char **argv)
{
    const char *usage = "bot [options] plot <objname> FN [--scale length] [[index][index-index]]";
    const char *purpose = "geometric face normals at triangle centroids";
    if (_bot_plot_msgs(bs, argc, argv, usage, purpose))
	return BRLCAD_OK;
    argc--; argv++;
    struct _ged_bot_iplot *gib = (struct _ged_bot_iplot *)bs;
    struct bot_plot_normal_args args = {_bot_plot_scale(gib->bot)};
    int operand_index = bu_arg_schema_parse_complete(&bot_plot_normal_schema,
	&args, gib->vls, argc, argv);
    if (operand_index < 0)
	return BRLCAD_ERROR;
    argc -= operand_index;
    argv += operand_index;
    if (!std::isfinite(args.scale) || args.scale <= 0.0) {
	bu_vls_printf(gib->vls, "normal scale must be positive\n");
	return BRLCAD_ERROR;
    }
    std::set<int> faces;
    if (_bot_plot_indices(faces, gib, argc, argv, gib->bot->num_faces, "face") != BRLCAD_OK)
	return BRLCAD_ERROR;
    struct bu_list *vhead = _bot_plot_vhead(gib);
    for (int face_index : faces) {
	point_t vertices[3], centroid, endpoint;
	vect_t normal;
	if (_bot_plot_face_normal(normal, vertices, gib, face_index) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	VADD3(centroid, vertices[0], vertices[1], vertices[2]);
	VSCALE(centroid, centroid, 1.0 / 3.0);
	VJOIN1(endpoint, centroid, args.scale, normal);
	_bot_plot_line(gib, vhead, centroid, endpoint);
    }
    _bot_plot_output(gib, "FN");
    return BRLCAD_OK;
}

extern "C" int
_bot_cmd_stored_normal_plot(void *bs, int argc, const char **argv)
{
    const char *usage = "bot [options] plot <objname> N [--scale length] [[index][index-index]]";
    const char *purpose = "stored per-corner surface normals";
    if (_bot_plot_msgs(bs, argc, argv, usage, purpose))
	return BRLCAD_OK;
    argc--; argv++;
    struct _ged_bot_iplot *gib = (struct _ged_bot_iplot *)bs;
    if (!(gib->bot->bot_flags & RT_BOT_HAS_SURFACE_NORMALS) ||
	!gib->bot->normals || !gib->bot->face_normals) {
	bu_vls_printf(gib->vls, "BoT has no stored surface normals\n");
	return BRLCAD_ERROR;
    }
    struct bot_plot_normal_args args = {_bot_plot_scale(gib->bot)};
    int operand_index = bu_arg_schema_parse_complete(&bot_plot_normal_schema,
	&args, gib->vls, argc, argv);
    if (operand_index < 0)
	return BRLCAD_ERROR;
    argc -= operand_index;
    argv += operand_index;
    if (!std::isfinite(args.scale) || args.scale <= 0.0) {
	bu_vls_printf(gib->vls, "normal scale must be positive\n");
	return BRLCAD_ERROR;
    }
    std::set<int> faces;
    if (_bot_plot_indices(faces, gib, argc, argv, gib->bot->num_faces, "face") != BRLCAD_OK)
	return BRLCAD_ERROR;
    struct bu_list *vhead = _bot_plot_vhead(gib);
    for (int face_index : faces) {
	if ((size_t)face_index >= gib->bot->num_face_normals) {
	    bu_vls_printf(gib->vls, "face %d has no stored normals\n", face_index);
	    return BRLCAD_ERROR;
	}
	for (int corner = 0; corner < 3; corner++) {
	    int vertex_index = gib->bot->faces[face_index * 3 + corner];
	    int normal_index = gib->bot->face_normals[face_index * 3 + corner];
	    if (vertex_index < 0 || (size_t)vertex_index >= gib->bot->num_vertices ||
		normal_index < 0 || (size_t)normal_index >= gib->bot->num_normals) {
		bu_vls_printf(gib->vls, "face %d has invalid normal data\n", face_index);
		return BRLCAD_ERROR;
	    }
	    point_t endpoint;
	    const fastf_t *start = &gib->bot->vertices[vertex_index * 3];
	    VJOIN1(endpoint, start, args.scale, &gib->bot->normals[normal_index * 3]);
	    _bot_plot_line(gib, vhead, start, endpoint);
	}
    }
    _bot_plot_output(gib, "N");
    return BRLCAD_OK;
}

extern "C" int
_bot_cmd_uv_plot(void *bs, int argc, const char **argv)
{
    const char *usage = "bot [options] plot <objname> UV [[index][index-index]]";
    const char *purpose = "face triangles in texture-coordinate space";
    if (_bot_plot_msgs(bs, argc, argv, usage, purpose))
	return BRLCAD_OK;
    argc--; argv++;
    struct _ged_bot_iplot *gib = (struct _ged_bot_iplot *)bs;
    if (!rt_bot_has_uvs(gib->bot)) {
	bu_vls_printf(gib->vls, "BoT does not have valid texture coordinates\n");
	return BRLCAD_ERROR;
    }
    std::set<int> faces;
    if (_bot_plot_indices(faces, gib, argc, argv, gib->bot->num_faces, "face") != BRLCAD_OK)
	return BRLCAD_ERROR;
    struct bu_list *vhead = _bot_plot_vhead(gib);
    for (int face_index : faces) {
	point_t uv[3];
	for (int corner = 0; corner < 3; corner++) {
	    int uv_index = gib->bot->face_uvs[face_index * 3 + corner];
	    VSET(uv[corner], gib->bot->uvs[uv_index * 3],
		gib->bot->uvs[uv_index * 3 + 1], 0.0);
	}
	_bot_plot_hatched_face(gib, vhead, uv, false);
    }
    _bot_plot_output(gib, "UV");
    return BRLCAD_OK;
}

extern "C" int
_bot_cmd_plate_plot(void *bs, int argc, const char **argv)
{
    const char *usage = "bot [options] plot <objname> P [[index][index-index]]";
    const char *purpose = "nominal plate thickness along geometric face normals";
    if (_bot_plot_msgs(bs, argc, argv, usage, purpose))
	return BRLCAD_OK;
    argc--; argv++;
    struct _ged_bot_iplot *gib = (struct _ged_bot_iplot *)bs;
    if ((gib->bot->mode != RT_BOT_PLATE && gib->bot->mode != RT_BOT_PLATE_NOCOS) ||
	!gib->bot->thickness) {
	bu_vls_printf(gib->vls, "BoT is not a plate-mode mesh with thickness data\n");
	return BRLCAD_ERROR;
    }
    std::set<int> faces;
    if (_bot_plot_indices(faces, gib, argc, argv, gib->bot->num_faces, "face") != BRLCAD_OK)
	return BRLCAD_ERROR;
    struct bu_list *vhead = _bot_plot_vhead(gib);
    for (int face_index : faces) {
	point_t vertices[3], centroid, start, end;
	vect_t normal;
	if (_bot_plot_face_normal(normal, vertices, gib, face_index) != BRLCAD_OK)
	    return BRLCAD_ERROR;
	VADD3(centroid, vertices[0], vertices[1], vertices[2]);
	VSCALE(centroid, centroid, 1.0 / 3.0);
	fastf_t thickness = gib->bot->thickness[face_index];
	bool appended = gib->bot->face_mode &&
	    (size_t)face_index < bu_bitv_length(gib->bot->face_mode) &&
	    BU_BITTEST(gib->bot->face_mode, face_index);
	if (appended) {
	    VMOVE(start, centroid);
	    VJOIN1(end, centroid, thickness, normal);
	} else {
	    VJOIN1(start, centroid, -0.5 * thickness, normal);
	    VJOIN1(end, centroid, 0.5 * thickness, normal);
	}
	_bot_plot_line(gib, vhead, start, end);
    }
    _bot_plot_output(gib, "P");
    return BRLCAD_OK;
}

static void
_bot_plot_help(struct _ged_bot_iplot *gib, int argc, const char **argv)
{
    if (!argc || !argv) {
	bu_vls_printf(gib->vls, "bot [options] plot <objname> <subcommand> [args]\n");
	bu_vls_printf(gib->vls, "Available subcommands:\n");
	const char *help[2] = {NULL, PURPOSEFLAG};
	for (const struct bu_cmdtab *command = gib->cmds; command->ct_name; command++) {
	    int ret;
	    bu_vls_printf(gib->vls, "  %-4s  ", command->ct_name);
	    help[0] = command->ct_name;
	    bu_cmd(gib->cmds, 2, help, 0, (void *)gib, &ret);
	}
	return;
    }
    const char *help[2] = {argv[0], HELPFLAG};
    int ret;
    bu_cmd(gib->cmds, 2, help, 0, (void *)gib, &ret);
}

const struct bu_cmdtab _bot_plot_cmds[] = {
    {"E",  _bot_cmd_edge_plot},
    {"F",  _bot_cmd_face_plot},
    {"FN", _bot_cmd_face_normal_plot},
    {"N",  _bot_cmd_stored_normal_plot},
    {"P",  _bot_cmd_plate_plot},
    {"UV", _bot_cmd_uv_plot},
    {"V",  _bot_cmd_vertex_plot},
    {(char *)NULL, NULL}
};

static int
bot_plot(struct _ged_bot_info *gb, int argc, const char **argv)
{
    struct _ged_bot_iplot gib;
    gib.gb = gb;
    gib.vls = gb->gedp->ged_result_str;
    gib.cmds = _bot_plot_cmds;
    gib.bot = (const struct rt_bot_internal *)gb->intern->idb_ptr;
    RT_BOT_CK_MAGIC(gib.bot);

    if (!argc) {
	_bot_plot_help(&gib, 0, NULL);
	return BRLCAD_OK;
    }
    if (argc > 1 && BU_STR_EQUAL(argv[1], HELPFLAG)) {
	_bot_plot_help(&gib, argc - 2, argv + 2);
	return BRLCAD_OK;
    }
    if (bu_cmd_valid(_bot_plot_cmds, argv[0]) != BRLCAD_OK) {
	std::vector<const char *> face_args;
	face_args.reserve((size_t)argc + 1);
	face_args.push_back("F");
	face_args.insert(face_args.end(), argv, argv + argc);
	int ret;
	if (bu_cmd(_bot_plot_cmds, (int)face_args.size(), face_args.data(), 0,
		(void *)&gib, &ret) == BRLCAD_OK)
	    return ret;
	return BRLCAD_ERROR;
    }
    int ret;
    if (bu_cmd(_bot_plot_cmds, argc, argv, 0, (void *)&gib, &ret) == BRLCAD_OK)
	return ret;
    return BRLCAD_ERROR;
}

extern "C" int
_bot_cmd_plot(void *bs, int argc, const char **argv)
{
    const char *usage = "bot [options] plot <objname> <subcommand> [args]";
    const char *purpose = "visualize BoT mesh components and per-face data";
    if (_bot_cmd_msgs(bs, argc, argv, usage, purpose))
	return BRLCAD_OK;

    argc--; argv++;
    struct _ged_bot_info *gb = (struct _ged_bot_info *)bs;
    if (!argc) {
	bu_vls_printf(gb->gedp->ged_result_str, "%s\n", usage);
	return BRLCAD_ERROR;
    }
    if (_bot_obj_setup(gb, argv[0]) != BRLCAD_OK)
	return BRLCAD_ERROR;
    argc--; argv++;
    return bot_plot(gb, argc, argv);
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
