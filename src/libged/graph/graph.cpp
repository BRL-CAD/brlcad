/*                       G R A P H . C P P
 * BRL-CAD
 *
 * Copyright (c) 2012-2026 United States Government.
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
/** @file libged/graph.cpp
 *
 *  Unified graph command supporting:
 *
 *   1) Legacy "igraph" textual mode (original graph.cpp functionality)
 *      enabled via --igraph. Produces textual node rectangles and edge
 *      polylines for the Tcl/Tk cadwidgets::GraphEditor/igraph scripts.
 *      updated for current libavoid API usage (Router::deleteConnector(),
 *      Router::deleteShape(), batched transactions, pin creation semantics).
 *
 *   2) High-level Adaptagrams mode producing SVG, JSON, ASCII, or a compact
 *      line-oriented format for lightweight GUI clients. Options:
 *        --tree               Collapse to spanning tree (at most one in-edge/node)
 *        --skip-routing       Skip connector routing (nodes only)
 *        --depth D            Limit traversal depth (non-negative)
 *        --root-obj OBJ       Specify traversal roots (repeatable)
 *
 * If no output file is specified, serialized output is returned in the GED
 * result string.  JSON is the default in that case.
 *
 * Future Enhancements (TODO):
 *   - Distinguish union/intersect/subtract edges visually (edge labels).
 *   - Optional orthogonal routing (OrthogonalRouting).
 *   - Separation constraints for logical layering (SepMatrix usage).
 *   - Cluster visualization (RootCluster from node groupings).
 *   - Edge direction arrowheads in SVG.
 *   - Color coding legend embedded in SVG.

 * NOTE ON MACRO COLLISIONS:
 *   BRL-CAD headers define UP, DOWN, LEFT, RIGHT macros. Adaptagrams uses
 *   identifiers with same names. We undefine those macros before including
 *   Adaptagrams headers to avoid expansion conflicts.
 */

#include "common.h"

#include <cstdlib>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include <deque>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <cctype>
#include <sstream>
#include <fstream>
#include <iomanip>
#include <limits>
#include <stdexcept>
#include <tuple>

#include "bu/vls.h"
#include "bu/arg.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/hash.h"
#include "bu/cv.h"
#include "ged.h"
#include "ged/commands.h"
#include "../../libbu/json.hpp"

struct graph_args {
    int print_help;
    int tree_mode;
    int skip_routing;
    int depth_limit;
    std::vector<std::string> roots;
    std::vector<std::pair<std::string, std::string>> layout_options;
    const char *layout;
    const char *format;
    int igraph_mode;
};

static int
graph_root_object_parse(struct bu_vls *msg, const char *arg, void *storage)
{
    if (!arg || !arg[0]) {
	if (msg)
	    bu_vls_printf(msg, "root object is required\n");
	return -1;
    }
    if (storage)
	static_cast<std::vector<std::string> *>(storage)->emplace_back(arg);
    return 0;
}

static int
graph_layout_option_parse(struct bu_vls *msg, const char *arg, void *storage)
{
    std::string setting = arg ? arg : "";
    size_t separator = setting.find('=');
    if (separator == std::string::npos || separator == 0 ||
	separator == setting.size() - 1) {
	if (msg)
	    bu_vls_printf(msg, "invalid layout option: %s\n", arg ? arg : "");
	return -1;
    }
    std::string name = setting.substr(0, separator);
    std::string value = setting.substr(separator + 1);
    std::transform(name.begin(), name.end(), name.begin(),
	    [](unsigned char c) { return (char)std::tolower(c); });
    std::transform(value.begin(), value.end(), value.begin(),
	    [](unsigned char c) { return (char)std::tolower(c); });
    if (storage)
	static_cast<std::vector<std::pair<std::string, std::string>> *>(storage)->emplace_back(name, value);
    return 0;
}

static const struct bu_arg_value_keyword graph_layout_values[] = {
    {"hierarchy", NULL, "Hierarchical tree layout"},
    {"cola", NULL, "Constraint-based layout"},
    {"hola", NULL, "Human-like orthogonal layout"},
    {NULL, NULL, NULL}
};
static const struct bu_arg_value_keyword graph_format_values[] = {
    {"svg", NULL, "Scalable Vector Graphics"},
    {"json", NULL, "Structured JSON"},
    {"ascii", NULL, "ASCII tree"},
    {"plain", NULL, "Plain text"},
    {NULL, NULL, NULL}
};
static const struct bu_arg_option graph_options[] = {
    BU_ARG_FLAG("h", "help", struct graph_args, print_help,
	"Show help and exit"),
    BU_ARG_FLAG(NULL, "tree", struct graph_args, tree_mode,
	"Collapse layout to a spanning tree"),
    BU_ARG_FLAG(NULL, "skip-routing", struct graph_args, skip_routing,
	"Skip connector routing"),
    BU_ARG_VALUE_VALIDATE(NULL, "depth", struct graph_args, depth_limit, BU_ARG_VALUE_INTEGER, bu_arg_nonnegative_integer_validate,
	"depth", "Limit traversal depth"),
    {NULL, "root-obj", "root-obj", "object", "Specify a traversal root",
	BU_ARG_VALUE_CUSTOM, offsetof(struct graph_args, roots), graph_root_object_parse,
	NULL, GED_CMD_PROVIDER_DB_OBJECT, NULL, 1, 0, NULL, BU_ARG_REQUIRED, NULL, NULL, NULL,
	BU_ARG_VALUE_RANGE_NONE, BU_ARG_SHAPE_SCALAR},
    BU_ARG_KEYWORD_VALUES("l", "layout", struct graph_args, layout, "method",
	"Layout method", graph_layout_values),
    BU_ARG_CUSTOM(NULL, "layout-option", struct graph_args, layout_options,
	graph_layout_option_parse, "name=value", "Algorithm-specific layout option"),
    BU_ARG_KEYWORD_VALUES("f", "format", struct graph_args, format, "format",
	"Output format", graph_format_values),
    BU_ARG_FLAG(NULL, "igraph", struct graph_args, igraph_mode,
	"Use legacy textual graph mode"),
    BU_ARG_OPTION_NULL
};
static const struct bu_arg_operand graph_output_operands[] = {
    BU_ARG_OPERAND("output_file", BU_ARG_VALUE_FILE, 0, 1,
	"Optional SVG, JSON, or text output file", GED_CMD_PROVIDER_FILE_PATH),
    BU_ARG_OPERAND_NULL
};
static const char * const graph_igraph_keywords[] = {"show", "positions", NULL};
static const struct bu_arg_operand graph_igraph_operands[] = {
    BU_ARG_OPERAND_KEYWORDS("igraph_command", BU_ARG_VALUE_KEYWORD, 1, 1,
	"Legacy graph operation", NULL, graph_igraph_keywords),
    BU_ARG_OPERAND_NULL
};
static const struct bu_arg_operand graph_native_operands[] = {
    BU_ARG_OPERAND("output_or_operation", BU_ARG_VALUE_RAW, 0, 1,
	"Output file or legacy graph operation", NULL),
    BU_ARG_OPERAND_NULL
};

static int
graph_schema_validate(const struct bu_arg_schema *schema, size_t argc,
	const char **argv, size_t cursor_arg, struct bu_arg_validate_result *result)
{
    struct bu_arg_schema mode = *schema;
    int igraph;
    int ret;

    igraph = bu_arg_schema_option_present(schema, argc, argv, "igraph");
    mode.operands = igraph ? graph_igraph_operands : graph_output_operands;
    ret = bu_arg_schema_validate_syntax(&mode, argc, argv, cursor_arg, result);
    if (ret || !igraph || bu_arg_schema_operand_count(schema, argc, argv) ||
	cursor_arg < argc)
	return ret;

    /* Once legacy mode is selected, the next meaningful word is its
     * operation.  Prefer that vocabulary over interspersed root options. */
    bu_arg_validate_result_clear(result);
    result->state = BU_ARG_VALIDATE_INCOMPLETE;
    result->token_start = cursor_arg;
    result->token_end = cursor_arg;
    result->expected = BU_ARG_EXPECT_OPERAND;
    result->completion_type = BU_ARG_VALUE_KEYWORD;
    result->hint = "legacy graph operation";
    bu_arg_keyword_candidates(result, graph_igraph_keywords, "");
    return 0;
}

static const struct bu_arg_schema graph_cmd_schema = BU_ARG_SCHEMA(
    "graph", "Generate hierarchy graph data or legacy graph positions",
    graph_options, graph_native_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, graph_schema_validate, NULL, NULL));

#ifdef HAVE_ADAPTAGRAMS

/* Avoid macro collisions with Adaptagrams compass enums */
#ifdef UP
#  undef UP
#endif
#ifdef DOWN
#  undef DOWN
#endif
#ifdef LEFT
#  undef LEFT
#endif
#ifdef RIGHT
#  undef RIGHT
#endif
#ifdef NONE
#  undef NONE
#endif
#ifdef STRICT
#  undef STRICT
#endif

#undef PARALLEL
#include <libavoid/geomtypes.h>
#include <libavoid/shape.h>
#include <libavoid/connectionpin.h>
#include <libavoid/connend.h>
#include <libavoid/connector.h>
#include <libavoid/router.h>

#include <libcola/compound_constraints.h>
#include <libdialect/graphs.h>
#include <libdialect/hola.h>
#include <libdialect/routing.h>
#include <libdialect/ortho.h>
#include <libdialect/opts.h>
#include "../../librt/librt_private.h"

using namespace dialect;

/* -------------------------------------------------------------------- */
/* Constants                                                            */
/* -------------------------------------------------------------------- */
static const double BASE_NODE_WIDTH   = 60.0;
static const double BASE_NODE_HEIGHT  = 30.0;
static const double CHAR_WIDTH_APPROX = 7.0;
static const double TEXT_PADDING      = 16.0;
static const double DEFAULT_NODE_HORIZONTAL_GAP = 30.0;
static const double DEFAULT_RANK_VERTICAL_GAP = 50.0;
static const double DEFAULT_COLA_EDGE_LENGTH = 70.0;
static const double ASCII_HORIZONTAL_SCALE = 7.0;
static const double ASCII_VERTICAL_SCALE = 7.5;
static const size_t ASCII_MAX_COLUMNS = 240;
static const size_t ASCII_MAX_ROWS = 120;

/* Keep interactive warnings aligned with observed havoc.g and m35.g costs. */
static const uint64_t COLA_LAYOUT_WARNING_WORK = 50000;
static const uint64_t HOLA_LAYOUT_WARNING_WORK = 10000;
static const uint64_t HOLA_TREE_WARNING_WORK = 25000;
static const uint64_t ROUTING_WARNING_WORK = 500000;

/* -------------------------------------------------------------------- */
/* Options                                                              */
/* -------------------------------------------------------------------- */
struct graph_opts {
    bool igraph_mode = false;
    bool tree_mode = false;
    bool skip_routing = false;
    bool have_depth_limit = false;
    int  depth_limit = 0;
    std::vector<std::string> roots;
    std::vector<std::pair<std::string, std::string>> layout_options;
    std::string layout = "hierarchy";
    std::string format;
    std::string output_filename;
    std::string igraph_subcmd;
};

/* -------------------------------------------------------------------- */
/* ======================= LEGACY (--igraph) MODE ===================== */
/* -------------------------------------------------------------------- */

namespace legacy {

/* Layout constants (unchanged) */
static const double POSITION_COORDINATE = 50.0;
static const double X_WIDTH = 30.0;
static const double Y_HEIGHT = 30.0;
static const unsigned CENTRE_PIN_CLASS = 1;

struct graph_data {
    Avoid::Router *router = nullptr;
    struct bu_hash_tbl *ids = nullptr;          /* id string -> name */
    struct bu_hash_tbl *object_types = nullptr; /* name -> raw dp->d_flags string */
    struct bu_hash_tbl *name_to_id = nullptr;   /* name -> id string */
    uint32_t object_nr = 0;                     /* count of shapes actually created */
    uint32_t last_connref_id = 0;               /* starting connector id */
    std::unordered_map<unsigned, Avoid::ShapeRef *> shapes_by_id;
};

/* Ensure each shape has exactly one centre pin before any connector */
static void ensure_centre_pin(Avoid::ShapeRef *shape)
{
    /* Check if a centre pin already exists for class CENTRE_PIN_CLASS */
    /* libavoid does not expose direct pin enumeration publicly here, assume we always add once */
    new Avoid::ShapeConnectionPin(shape,
                                  CENTRE_PIN_CLASS,
                                  0.5, 0.5,      /* proportional centre */
                                  true, 0.0,
                                  Avoid::ConnDirNone);
}

static Avoid::ShapeRef *find_shape(graph_data *dag, unsigned id)
{
    for (auto obs : dag->router->m_obstacles) {
        if (obs->id() == id) return dynamic_cast<Avoid::ShapeRef *>(obs);
    }
    return nullptr;
}

static Avoid::ShapeRef *create_shape_if_absent(graph_data *dag, unsigned id)
{
    // Fast lookup independent of transaction commit
    auto it = dag->shapes_by_id.find(id);
    if (it != dag->shapes_by_id.end()) return it->second;

    // Fallback scan (kept for safety, but usually redundant now)
    for (auto obs : dag->router->m_obstacles) {
        if (obs->id() == id) {
            Avoid::ShapeRef *s = dynamic_cast<Avoid::ShapeRef *>(obs);
            if (s) {
                dag->shapes_by_id[id] = s;
                return s;
            }
        }
    }

    Avoid::Point tl(dag->object_nr * POSITION_COORDINATE + 2.0,
                    dag->object_nr * POSITION_COORDINATE + 2.0);
    Avoid::Point br(POSITION_COORDINATE + dag->object_nr * POSITION_COORDINATE,
                    POSITION_COORDINATE + dag->object_nr * POSITION_COORDINATE);
    Avoid::Rectangle rect(tl, br);
    Avoid::ShapeRef *sr = new Avoid::ShapeRef(dag->router, rect, id);
    ensure_centre_pin(sr);
    dag->object_nr++;
    dag->shapes_by_id[id] = sr;
    return sr;
}

static void decorate(graph_data *dag, const char *name, int flags)
{
    if (!dag->object_types) {
        dag->object_types = bu_hash_create(1);
        if (!dag->object_types) {
            bu_log("legacy::decorate: failed to allocate object_types hash table\n");
            return;
        }
    }
    if (bu_hash_get(dag->object_types,
                    (uint8_t *)name,
                    strlen(name)+1)) return;

    char buf[32];
    snprintf(buf, sizeof(buf), "%d", flags);
    size_t slen = strlen(buf);
    char *val = (char *)bu_malloc(slen + 1, "legacy type");
    memcpy(val, buf, slen + 1); /* copies terminating '\0' */
    bu_hash_set(dag->object_types,
                (uint8_t *)name,
                strlen(name)+1,
                (void *)val);
}

/* Build bidirectional id maps (names -> ids, ids -> names) */
static void build_id_maps(struct ged *gedp, graph_data *dag)
{
    /* Allocate needed hash tables for IDs if not already done */
    if (!dag->name_to_id) dag->name_to_id = bu_hash_create(1);
    if (!dag->ids)        dag->ids        = bu_hash_create(1);

    int next_id = 0;
    struct directory *dp;
    FOR_ALL_DIRECTORY_START(dp, gedp->dbip)
        if (!bu_hash_get(dag->name_to_id,
                         (uint8_t *)dp->d_namep,
                         strlen(dp->d_namep)+1)) {
            next_id++;
	char ibuf[32];
            snprintf(ibuf, sizeof(ibuf), "%d", next_id);
            size_t slen = strlen(ibuf);
            char *idstr = (char *)bu_malloc(slen + 1, "legacy id");
            memcpy(idstr, ibuf, slen + 1); // includes '\0'
            bu_hash_set(dag->name_to_id,
                        (uint8_t *)dp->d_namep,
                        strlen(dp->d_namep)+1, idstr);
            bu_hash_set(dag->ids,
                        (uint8_t *)idstr,
                        strlen(idstr)+1,
                        (void *)dp->d_namep);
            }
    FOR_ALL_DIRECTORY_END;
    dag->last_connref_id = gedp->dbip->i->dbi_nrec;
}

/* Process a combination: ensure parent shape exists, flatten leaves, create child shapes + connectors immediately */
static void process_comb(struct ged *gedp,
                         struct directory *dp,
                         graph_data *dag)
{
    const char *parent_id_str = (const char *)bu_hash_get(dag->name_to_id,
                                       (uint8_t *)dp->d_namep,
                                       strlen(dp->d_namep)+1);
    if (!parent_id_str) return;
    unsigned parent_id = (unsigned)atoi(parent_id_str);
    Avoid::ShapeRef *parent_shape = create_shape_if_absent(dag, parent_id);
    decorate(dag, dp->d_namep, dp->d_flags);

    struct rt_db_internal intern;
    if (rt_db_get_internal(&intern, dp, gedp->dbip,
                           (fastf_t *)NULL) < 0)
        return;
    struct rt_comb_internal *comb = (struct rt_comb_internal *)intern.idb_ptr;

    if (!comb->tree) {
        rt_db_free_internal(&intern);
        return;
    }

    if (db_ck_v4gift_tree(comb->tree) < 0) {
        db_non_union_push(comb->tree);
        if (db_ck_v4gift_tree(comb->tree) < 0) {
            rt_db_free_internal(&intern);
            return;
        }
    }

    size_t leaf_cnt = db_tree_nleaves(comb->tree);
    if (leaf_cnt == 0) {
        rt_db_free_internal(&intern);
        return;
    }

    struct rt_tree_array *rta = (struct rt_tree_array *)bu_calloc(
            leaf_cnt, sizeof(struct rt_tree_array), "legacy comb flatten");
    size_t actual = (struct rt_tree_array *)db_flatten_tree(rta, comb->tree,
                        OP_UNION, 1) - rta;
    BU_ASSERT(actual == leaf_cnt);
    comb->tree = TREE_NULL;

    for (size_t i = 0; i < actual; ++i) {
        const char *child_name = rta[i].tl_tree->tr_l.tl_name;
        const char *child_id_str = (const char *)bu_hash_get(dag->name_to_id,
                               (uint8_t *)child_name,
                               strlen(child_name)+1);
        if (!child_id_str) {
            db_free_tree(rta[i].tl_tree);
            continue;
        }
        unsigned child_id = (unsigned)atoi(child_id_str);
        Avoid::ShapeRef *child_shape = create_shape_if_absent(dag, child_id);

        /* If child is a solid (or any object) decorate if not already */
        struct directory *cdp = db_lookup(gedp->dbip, child_name, LOOKUP_QUIET);
        if (cdp) {
            if (!bu_hash_get(dag->object_types,
                             (uint8_t *)child_name,
                             strlen(child_name)+1)) {
                decorate(dag, child_name, cdp->d_flags);
            }
        }

        /* Create connector (centre to centre) */
        Avoid::ConnEnd dst(parent_shape, CENTRE_PIN_CLASS);
        Avoid::ConnEnd src(child_shape,  CENTRE_PIN_CLASS);
        dag->last_connref_id++;
        Avoid::ConnRef *cr = new Avoid::ConnRef(dag->router, src, dst,
                                                dag->last_connref_id);
        /* Callback: route when needed (matches legacy intent) */
        cr->setCallback([](void *ptr){
            ((Avoid::ConnRef *)ptr)->route();
        }, cr);

        db_free_tree(rta[i].tl_tree);
    }

    bu_free(rta, "legacy comb rta free");
    rt_db_free_internal(&intern);
}

/* Build shapes and connectors replicating original logic */
static int build_graph(struct ged *gedp, graph_data *dag)
{
    dag->router->setTransactionUse(true);

#ifdef idealNudgingDistance
    dag->router->setRoutingParameter(Avoid::idealNudgingDistance, 25);
#endif

    /* Ensure hash tables are allocated before use */
    build_id_maps(gedp, dag);
    if (!dag->object_types) {
        dag->object_types = bu_hash_create(1);
        if (!dag->object_types) {
            bu_log("legacy::build_graph: failed to allocate object_types\n");
            return BRLCAD_ERROR;
        }
    }

    /* Pass 1: create shapes for primitives (solids) and decorate all objects */
    struct directory *dp;
    FOR_ALL_DIRECTORY_START(dp, gedp->dbip)

        const char *id_str = (const char *)bu_hash_get(dag->name_to_id,
                             (uint8_t *)dp->d_namep,
                             strlen(dp->d_namep)+1);
        if (!id_str) continue;
        unsigned sid = (unsigned)atoi(id_str);

        decorate(dag, dp->d_namep, dp->d_flags);

        if (dp->d_flags & RT_DIR_SOLID) {
            (void)create_shape_if_absent(dag, sid);
        }
    FOR_ALL_DIRECTORY_END;

    dag->router->processTransaction(); /* shapes committed */

    /* Pass 2: process combinations, creating edges immediately */
    FOR_ALL_DIRECTORY_START(dp, gedp->dbip)
        if (dp->d_flags & RT_DIR_COMB) {
            process_comb(gedp, dp, dag);
        }
    FOR_ALL_DIRECTORY_END;

    dag->router->processTransaction(); /* connectors committed */
    return BRLCAD_OK;
}

/* Root finding (same semantics as original) */
static std::vector<unsigned> find_roots(graph_data *dag)
{
    std::vector<unsigned> roots;
    for (auto obs : dag->router->m_obstacles) {
        Avoid::IntList incoming;
        dag->router->attachedShapes(incoming, obs->id(), Avoid::runningFrom);
        if (incoming.empty()) roots.push_back(obs->id());
    }
    return roots;
}

static void position_node(graph_data *dag,
                          bool has_parent,
                          Avoid::ShapeRef *parent,
                          Avoid::ShapeRef *child,
                          unsigned &level,
                          std::vector<double> &maxX_level)
{
    if (!child) return;
    Avoid::Box cb = child->polygon().offsetBoundingBox(0);
    double c_min_y = cb.min.y;
    double c_max_x = cb.max.x;

    if (has_parent && parent) {
        Avoid::Box pb = parent->polygon().offsetBoundingBox(0);
        double target_y = pb.min.y + POSITION_COORDINATE;
        if (!NEAR_EQUAL(c_min_y, target_y, 0.001)) {
            c_min_y = target_y;
        } else {
            maxX_level[level] = std::max(c_max_x, maxX_level[level]);
            return;
        }
    } else {
        c_min_y = POSITION_COORDINATE - 20.0;
    }

    double new_x0 = maxX_level[level] + POSITION_COORDINATE;
    double new_x1 = new_x0 + X_WIDTH;
    double new_y0 = c_min_y;
    double new_y1 = new_y0 + Y_HEIGHT;

    Avoid::Point tl(new_x0, new_y0);
    Avoid::Point br(new_x1, new_y1);
    Avoid::Rectangle nr(tl, br);
    dag->router->moveShape(child, nr, true);
    maxX_level[level] = std::max(new_x1, maxX_level[level]);
}

static void set_layout(graph_data *dag,
                       bool has_parent,
                       unsigned long parent_id,
                       unsigned long child_id,
                       unsigned &level,
                       std::vector<double> &maxX_level)
{
    Avoid::ShapeRef *parent = nullptr;
    Avoid::ShapeRef *child  = nullptr;
    parent = has_parent ? find_shape(dag, parent_id) : nullptr;
    child  = find_shape(dag, child_id);
    if (!child) return;

    std::list<unsigned> grandkids;
    dag->router->attachedShapes(grandkids, child_id, Avoid::runningTo);

    position_node(dag, has_parent, parent, child, level, maxX_level);
    dag->router->processTransaction();

    if (grandkids.empty()) return;

    has_parent = true;
    level++;
    if (maxX_level.size() <= level) maxX_level.push_back(0.0);
    for (auto cid : grandkids) {
        set_layout(dag, has_parent, child_id, cid, level, maxX_level);
    }
    level--;
}

static void emit_nodes(struct ged *gedp, graph_data *dag)
{
    for (auto obs : dag->router->m_obstacles) {
        unsigned sid = obs->id();
        char ibuf[32];
        snprintf(ibuf, sizeof(ibuf), "%u", sid);
        const char *name = (const char *)bu_hash_get(dag->ids,
                               (uint8_t *)ibuf, strlen(ibuf)+1);
        if (!name) continue;
        const char *type_str = (const char *)bu_hash_get(dag->object_types,
                                    (uint8_t *)name,
                                    strlen(name)+1);
        if (!type_str) continue;
        Avoid::Box bb = obs->polygon().offsetBoundingBox(0);
        /* Output: name raw_flags minX minY maxX maxY (legacy format) */
        bu_vls_printf(gedp->ged_result_str, "%s %s %f %f %f %f\n",
                      name, type_str,
                      bb.min.x, bb.min.y, bb.max.x, bb.max.y);
    }
}

static void emit_edges(struct ged *gedp, graph_data *dag)
{
    for (auto cr : dag->router->connRefs) {
        bu_vls_printf(gedp->ged_result_str, "edge\n");
        Avoid::PolyLine &pls = cr->displayRoute();
        for (auto &pt : pls.ps) {
            bu_vls_printf(gedp->ged_result_str, "%f %f\n", pt.x, pt.y);
        }
    }
}

/* Cleanup unchanged except ensure null checks */
static void cleanup(graph_data *dag)
{
    if (!dag) return;
    if (dag->router) {
        for (auto cr : dag->router->connRefs) {
            cr->setCallback(nullptr, nullptr);
        }
        delete dag->router;
    }
    if (dag->name_to_id) {
        struct bu_hash_entry *e = bu_hash_next(dag->name_to_id, NULL);
        while (e) {
            void *v = bu_hash_value(e, NULL);
            if (v) bu_free(v, "name_to_id val");
            e = bu_hash_next(dag->name_to_id, e);
        }
        bu_hash_destroy(dag->name_to_id);
    }
    if (dag->object_types) {
        struct bu_hash_entry *e = bu_hash_next(dag->object_types, NULL);
        while (e) {
            void *v = bu_hash_value(e, NULL);
            if (v) bu_free(v, "object_types val");
            e = bu_hash_next(dag->object_types, e);
        }
        bu_hash_destroy(dag->object_types);
    }
    if (dag->ids) bu_hash_destroy(dag->ids);
}

static int positions(struct ged *gedp)
{
    graph_data *dag = new graph_data();
    dag->router = new Avoid::Router(Avoid::PolyLineRouting);

    if (build_graph(gedp, dag) != BRLCAD_OK) {
        cleanup(dag);
        delete dag;
        return BRLCAD_ERROR;
    }

    std::vector<unsigned> roots = find_roots(dag);
    std::vector<double> maxX_level;
    unsigned level = 0;
    for (size_t i = 0; i < roots.size(); ++i) {
        level = 0;
        if (i == 0) maxX_level.push_back(0.0);
        set_layout(dag, false, roots[i], roots[i], level, maxX_level);
    }
    dag->router->processTransaction();

    for (auto cr : dag->router->connRefs) {
	cr->route();
    }
    dag->router->processTransaction();

    emit_nodes(gedp, dag);

    cleanup(dag);
    delete dag;
    return BRLCAD_OK;
}

static int show(struct ged *gedp)
{
    graph_data *dag = new graph_data();
    dag->router = new Avoid::Router(Avoid::PolyLineRouting);

    if (build_graph(gedp, dag) != BRLCAD_OK) {
        cleanup(dag);
        delete dag;
        return BRLCAD_ERROR;
    }

    std::vector<unsigned> roots = find_roots(dag);
    std::vector<double> maxX_level;
    unsigned level = 0;
    for (size_t i = 0; i < roots.size(); ++i) {
        level = 0;
        if (i == 0) maxX_level.push_back(0.0);
        set_layout(dag, false, roots[i], roots[i], level, maxX_level);
    }
    dag->router->processTransaction();

    for (auto cr : dag->router->connRefs) {
	cr->route();
    }
    dag->router->processTransaction();

    emit_nodes(gedp, dag);
    emit_edges(gedp, dag);

    cleanup(dag);
    delete dag;
    return BRLCAD_OK;
}

} /* namespace legacy */

/* -------------------------------------------------------------------- */
/* High-level (default) mode                                            */
/* -------------------------------------------------------------------- */

struct child_ref {
    std::string name;
    std::string operation;
};

struct HLContext {
    Graph_SP graph;
    std::unordered_map<std::string, int> type_flags;
    std::unordered_map<std::string, std::vector<child_ref>> children;
    std::unordered_map<std::string, unsigned> ext_id;
    std::unordered_map<unsigned, std::string> id_to_name;
    std::map<id_type, std::string> edge_operations;
    unsigned next_ext = 1;
};

static std::string
hl_operation_name(int operation)
{
    switch (operation) {
	case OP_UNION:
	    return "union";
	case OP_INTERSECT:
	    return "intersection";
	case OP_SUBTRACT:
	    return "subtraction";
	case OP_XOR:
	    return "exclusive_or";
	default:
	    return "reference";
    }
}

static unsigned
hl_assign(HLContext &ctx, const std::string &n)
{
    auto it = ctx.ext_id.find(n);
    if (it != ctx.ext_id.end()) return it->second;
    unsigned id = ctx.next_ext++;
    ctx.ext_id[n] = id;
    ctx.id_to_name[id] = n;
    return id;
}

static void
hl_scan_db(struct ged *gedp, HLContext &ctx)
{
    struct directory *dp;
    FOR_ALL_DIRECTORY_START(dp, gedp->dbip)
	if (!(dp->d_flags & (RT_DIR_SOLID | RT_DIR_COMB))) continue;

	ctx.type_flags[dp->d_namep] = dp->d_flags;
	if (dp->d_flags & RT_DIR_COMB) {
	    struct rt_db_internal intern;
	    if (rt_db_get_internal(&intern, dp, gedp->dbip, (fastf_t *)NULL) < 0)
		continue;
	    struct rt_comb_internal *comb = (struct rt_comb_internal *)intern.idb_ptr;
	    if (comb->tree) {
		if (db_ck_v4gift_tree(comb->tree) < 0) {
		    db_non_union_push(comb->tree);
		    if (db_ck_v4gift_tree(comb->tree) < 0) {
			rt_db_free_internal(&intern);
			continue;
		    }
		}
		size_t leaf_cnt = db_tree_nleaves(comb->tree);
		if (leaf_cnt > 0) {
		    struct rt_tree_array *rta = (struct rt_tree_array *)bu_calloc(
			    leaf_cnt, sizeof(struct rt_tree_array), "hl rta");
		    size_t actual = (struct rt_tree_array *)db_flatten_tree(rta,
			    comb->tree, OP_UNION, 1) - rta;
		    BU_ASSERT(actual == leaf_cnt);
		    comb->tree = TREE_NULL;
		    auto &vec = ctx.children[dp->d_namep];
		    for (size_t k = 0; k < actual; ++k) {
			child_ref child;
			child.name = rta[k].tl_tree->tr_l.tl_name;
			child.operation = hl_operation_name(rta[k].tl_op);
			vec.push_back(child);
			db_free_tree(rta[k].tl_tree);
		    }
		    bu_free(rta, "hl rta free");
		}
	    }
	    rt_db_free_internal(&intern);
	}
    FOR_ALL_DIRECTORY_END;
}

static void
hl_populate_graph(HLContext &ctx,
	dialect::Graph &G,
	const std::vector<std::string> &roots,
	bool tree_mode,
	bool have_depth,
	int depth_limit)
{
    struct EdgeRec {
	std::string src;
	std::string dst;
	std::string operation;
    };
    std::vector<EdgeRec> edge_recs;
    std::unordered_set<std::string> node_seen;

    for (const auto &root : roots) {
	if (!ctx.type_flags.count(root)) continue;
	std::unordered_set<std::string> local_incoming;
	std::deque<std::pair<std::string,int>> q;
	q.emplace_back(root, 0);
	while (!q.empty()) {
	    auto cur = q.front(); q.pop_front();
	    const std::string &n = cur.first;
	    int d = cur.second;
	    if (have_depth && d > depth_limit) continue;
	    node_seen.insert(n);
	    auto cit = ctx.children.find(n);
	    if (cit == ctx.children.end()) continue;
	    for (const auto &child : cit->second) {
		if (!ctx.type_flags.count(child.name)) continue;
		bool add = true;
		if (tree_mode && local_incoming.count(child.name)) add = false;
		if (add) edge_recs.push_back({n, child.name, child.operation});
		if (!node_seen.count(child.name)) q.emplace_back(child.name, d + 1);
		if (tree_mode) local_incoming.insert(child.name);
	    }
	}
    }
    for (const auto &r : roots) {
	if (ctx.type_flags.count(r)) node_seen.insert(r);
    }

    std::vector<std::string> node_names(node_seen.begin(), node_seen.end());
    std::sort(node_names.begin(), node_names.end());
    std::sort(edge_recs.begin(), edge_recs.end(), [](const EdgeRec &a, const EdgeRec &b) {
	return std::tie(a.src, a.dst, a.operation) <
	    std::tie(b.src, b.dst, b.operation);
    });

    /* Create Nodes */
    for (const auto &nm : node_names) {
	unsigned eid = hl_assign(ctx, nm);
	double w = std::max(BASE_NODE_WIDTH,
		TEXT_PADDING + nm.size() * CHAR_WIDTH_APPROX);
	double h = BASE_NODE_HEIGHT;
	Node_SP node = Node::allocate(w, h);
	try { node->setExternalId((int)eid); } catch (...) {}
	G.addNode(node, true);
    }

    /* Map external ID to Node_SP */
    std::unordered_map<unsigned, Node_SP> ext_to_node;
    for (auto &p : G.getNodeLookup()) {
	Node_SP u = p.second;
	int ext;
	try { ext = u->getExternalId(); } catch (...) { ext = u->id(); }
	if (ext >= 0) ext_to_node[(unsigned)ext] = u;
    }

    /* Create Edges */
    for (const auto &er : edge_recs) {
	unsigned sE = ctx.ext_id[er.src];
	unsigned tE = ctx.ext_id[er.dst];
	Node_SP sN = ext_to_node[sE];
	Node_SP tN = ext_to_node[tE];
	if (!sN || !tN) continue;
	Edge_SP e = Edge::allocate(sN, tN);
	G.addEdge(e, true);
	ctx.edge_operations[e->id()] = er.operation;
    }
}

static void
hl_hierarchical_layout(dialect::Graph &graph, double node_gap, double rank_gap)
{
    std::map<unsigned, Node_SP> nodes;
    std::unordered_map<unsigned, unsigned> indegree;
    std::unordered_map<unsigned, std::vector<unsigned>> children;
    std::unordered_map<unsigned, std::vector<unsigned>> parents;

    for (const auto &entry : graph.getNodeLookup()) {
	Node_SP node = entry.second;
	int external_id = node->getExternalId();
	if (external_id < 0) continue;
	unsigned id = (unsigned)external_id;
	nodes[id] = node;
	indegree[id] = 0;
    }

    for (const auto &entry : graph.getEdgeLookup()) {
	Edge_SP edge = entry.second;
	int source_id = edge->getSourceEnd()->getExternalId();
	int target_id = edge->getTargetEnd()->getExternalId();
	if (source_id < 0 || target_id < 0) continue;
	unsigned source = (unsigned)source_id;
	unsigned target = (unsigned)target_id;
	children[source].push_back(target);
	parents[target].push_back(source);
	indegree[target]++;
    }

    std::set<unsigned> ready;
    std::unordered_map<unsigned, size_t> depth;
    for (const auto &entry : nodes) {
	if (indegree[entry.first] == 0) ready.insert(entry.first);
	depth[entry.first] = 0;
    }

    while (!ready.empty()) {
	unsigned source = *ready.begin();
	ready.erase(ready.begin());
	for (unsigned target : children[source]) {
	    depth[target] = std::max(depth[target], depth[source] + 1);
	    if (--indegree[target] == 0) ready.insert(target);
	}
    }

    std::map<size_t, std::vector<unsigned>> ranks;
    for (const auto &entry : nodes) ranks[depth[entry.first]].push_back(entry.first);

    std::unordered_map<unsigned, size_t> order;
    for (auto &rank : ranks) {
	if (rank.first > 0) {
	    std::unordered_map<unsigned, double> parent_position;
	    for (unsigned id : rank.second) {
		double total = 0.0;
		size_t count = 0;
		for (unsigned parent : parents[id]) {
		    auto position = order.find(parent);
		    if (position == order.end()) continue;
		    total += position->second;
		    count++;
		}
		parent_position[id] = count ? total / count : 0.0;
	    }
	    std::stable_sort(rank.second.begin(), rank.second.end(),
		[&parent_position](unsigned left, unsigned right) {
		    double left_position = parent_position.at(left);
		    double right_position = parent_position.at(right);
		    if (left_position < right_position) return true;
		    if (right_position < left_position) return false;
		    return left < right;
		});
	}
	for (size_t i = 0; i < rank.second.size(); ++i) order[rank.second[i]] = i;
    }

    double y = 0.0;
    for (const auto &rank : ranks) {
	double rank_width = 0.0;
	double rank_height = 0.0;
	for (unsigned id : rank.second) {
	    dimensions size = nodes[id]->getDimensions();
	    rank_width += size.first;
	    rank_height = std::max(rank_height, size.second);
	}
	if (rank.second.size() > 1)
	    rank_width += node_gap * (rank.second.size() - 1);

	double x = -rank_width / 2.0;
	for (unsigned id : rank.second) {
	    dimensions size = nodes[id]->getDimensions();
	    nodes[id]->setCentre(x + size.first / 2.0, y + rank_height / 2.0);
	    x += size.first + node_gap;
	}
	y += rank_height + rank_gap;
    }
}

static void
hl_warn_layout_cost(const graph_opts &opts, const dialect::Graph &graph)
{
    uint64_t node_count = graph.getNodeLookup().size();
    uint64_t edge_count = graph.getEdgeLookup().size();
    uint64_t max_degree = graph.getMaxDegree();
    bool is_forest = edge_count < node_count;
    uint64_t work = opts.layout == "hola" && is_forest ?
	node_count * max_degree :
	node_count * node_count + edge_count * max_degree;
    uint64_t warning_work = COLA_LAYOUT_WARNING_WORK;
    if (opts.layout == "hola")
	warning_work = is_forest ? HOLA_TREE_WARNING_WORK :
	    HOLA_LAYOUT_WARNING_WORK;
    if (opts.layout == "hierarchy" || work < warning_work) return;
    bu_log("graph: warning: projected %s layout cost is high for %llu nodes, "
	    "%llu edges, and maximum degree %llu; consider --root-obj, --depth, "
	    "--tree, or --layout hierarchy\n", opts.layout.c_str(),
	    (unsigned long long)node_count, (unsigned long long)edge_count,
	    (unsigned long long)max_degree);
}

static bool
hl_bool_option(const std::string &name, std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
	    [](unsigned char c) { return (char)std::tolower(c); });
    if (value == "1" || value == "true" || value == "on" || value == "yes") return true;
    if (value == "0" || value == "false" || value == "off" || value == "no") return false;
    throw std::invalid_argument(name + " expects a boolean value");
}

static double
hl_double_option(const std::string &name, const std::string &value)
{
    char *endp = NULL;
    double result = strtod(value.c_str(), &endp);
    if (!endp || *endp != '\0' || !std::isfinite(result) || result < 0.0)
	throw std::invalid_argument(name + " expects a non-negative number");
    return result;
}

static unsigned
hl_unsigned_option(const std::string &name, const std::string &value)
{
    if (value.empty() || value[0] == '-')
	throw std::invalid_argument(name + " expects a non-negative integer");
    char *endp = NULL;
    unsigned long result = strtoul(value.c_str(), &endp, 10);
    if (!endp || *endp != '\0' || result > std::numeric_limits<unsigned>::max())
	throw std::invalid_argument(name + " expects a non-negative integer");
    return (unsigned)result;
}

static CardinalDir
hl_cardinal_option(const std::string &name, const std::string &value)
{
    if (value == "north") return CardinalDir::NORTH;
    if (value == "east") return CardinalDir::EAST;
    if (value == "south") return CardinalDir::SOUTH;
    if (value == "west") return CardinalDir::WEST;
    throw std::invalid_argument(name + " expects north, east, south, or west");
}

static void
hl_apply_hierarchy_layout(const graph_opts &opts, dialect::Graph &graph)
{
    double node_gap = DEFAULT_NODE_HORIZONTAL_GAP;
    double rank_gap = DEFAULT_RANK_VERTICAL_GAP;
    for (const auto &option : opts.layout_options) {
	if (option.first == "node-separation")
	    node_gap = hl_double_option(option.first, option.second);
	else if (option.first == "rank-separation")
	    rank_gap = hl_double_option(option.first, option.second);
	else
	    throw std::invalid_argument("hierarchy layout does not support option '" +
		option.first + "'");
    }
    hl_hierarchical_layout(graph, node_gap, rank_gap);
}

static void
hl_apply_cola_layout(const graph_opts &opts, dialect::Graph &graph)
{
    ColaOptions layout_opts;
    layout_opts.preventOverlaps = true;
    layout_opts.makeFeasible = true;
    layout_opts.idealEdgeLength = DEFAULT_COLA_EDGE_LENGTH;
    for (const auto &option : opts.layout_options) {
	const std::string &name = option.first;
	const std::string &value = option.second;
	if (name == "ideal-edge-length") layout_opts.idealEdgeLength = hl_double_option(name, value);
	else if (name == "prevent-overlaps") layout_opts.preventOverlaps = hl_bool_option(name, value);
	else if (name == "solidify-aligned-edges") layout_opts.solidifyAlignedEdges = hl_bool_option(name, value);
	else if (name == "x-axis") layout_opts.xAxis = hl_bool_option(name, value);
	else if (name == "y-axis") layout_opts.yAxis = hl_bool_option(name, value);
	else if (name == "make-feasible") layout_opts.makeFeasible = hl_bool_option(name, value);
	else if (name == "feasible-x-border") layout_opts.makeFeasible_xBorder = hl_double_option(name, value);
	else if (name == "feasible-y-border") layout_opts.makeFeasible_yBorder = hl_double_option(name, value);
	else if (name == "neighbour-stress") layout_opts.useNeighbourStress = hl_bool_option(name, value);
	else if (name == "neighbour-stress-edge-length-scalar")
	    layout_opts.nbrStressIELScalar = hl_double_option(name, value);
	else if (name == "majorization") layout_opts.useMajorization = hl_bool_option(name, value);
	else if (name == "scaling") layout_opts.useScaling = hl_bool_option(name, value);
	else throw std::invalid_argument("cola layout does not support option '" + name + "'");
    }
    graph.putInBasePosition();
    graph.destress(layout_opts);
}

static void
hl_apply_hola_layout(const graph_opts &opts, dialect::Graph &graph)
{
    HolaOpts layout_opts;
    for (const auto &option : opts.layout_options) {
	const std::string &name = option.first;
	const std::string &value = option.second;
	if (name == "tree-growth-direction") layout_opts.defaultTreeGrowthDir = hl_cardinal_option(name, value);
	else if (name == "tree-node-separation") layout_opts.treeLayoutScalar_nodeSep = hl_double_option(name, value);
	else if (name == "tree-rank-separation") layout_opts.treeLayoutScalar_rankSep = hl_double_option(name, value);
	else if (name == "prefer-convex-trees") layout_opts.preferConvexTrees = hl_bool_option(name, value);
	else if (name == "avoid-flat-triangles") layout_opts.orthoHubAvoidFlatTriangles = hl_bool_option(name, value);
	else if (name == "aca-links") layout_opts.useACAforLinks = hl_bool_option(name, value);
	else if (name == "crossing-penalty") layout_opts.routingScalar_crossingPenalty = hl_double_option(name, value);
	else if (name == "segment-penalty") layout_opts.routingScalar_segmentPenalty = hl_double_option(name, value);
	else if (name == "nudging-distance") layout_opts.routingAbs_nudgingDistance = hl_double_option(name, value);
	else if (name == "near-alignment") layout_opts.do_near_align = hl_bool_option(name, value);
	else if (name == "alignment-repetitions") layout_opts.align_reps = hl_unsigned_option(name, value);
	else if (name == "node-padding") layout_opts.nodePaddingScalar = hl_double_option(name, value);
	else if (name == "preferred-tree-growth-direction")
	    layout_opts.preferredTreeGrowthDir = hl_cardinal_option(name, value);
	else if (name == "aspect-ratio") {
	    if (value == "none") layout_opts.preferredAspectRatio = AspectRatioClass::NONE;
	    else if (value == "portrait") layout_opts.preferredAspectRatio = AspectRatioClass::PORTRAIT;
	    else if (value == "landscape") layout_opts.preferredAspectRatio = AspectRatioClass::LANDSCAPE;
	    else throw std::invalid_argument(name + " expects none, portrait, or landscape");
	} else throw std::invalid_argument("hola layout does not support option '" + name + "'");
    }
    doHOLA(graph, layout_opts);
}

static void
hl_apply_layout(const graph_opts &opts, dialect::Graph &graph)
{
    if (opts.layout == "hierarchy") hl_apply_hierarchy_layout(opts, graph);
    else if (opts.layout == "cola") hl_apply_cola_layout(opts, graph);
    else hl_apply_hola_layout(opts, graph);
}

/* SVG document builder */
namespace svg {
static std::string escape(const std::string &s)
{
    std::ostringstream out;
    for (unsigned char c : s) {
	switch (c) {
	    case '&': out << "&amp;"; break;
	    case '<': out << "&lt;";  break;
	    case '>': out << "&gt;";  break;
	    case '"': out << "&quot;"; break;
	    case '\'': out << "&apos;"; break;
	    default: out << c; break;
	}
    }
    return out.str();
}
struct Document {
    double minX =  std::numeric_limits<double>::max();
    double minY =  std::numeric_limits<double>::max();
    double maxX = -std::numeric_limits<double>::max();
    double maxY = -std::numeric_limits<double>::max();
    bool empty = true;
    std::ostringstream body;
    void update_point(double x, double y) {
	minX = std::min(minX, x);
	minY = std::min(minY, y);
	maxX = std::max(maxX, x);
	maxY = std::max(maxY, y);
	empty = false;
    }
    void update_rect(double x, double y, double w, double h) {
	update_point(x, y);
	update_point(x+w, y+h);
    }
    void pad(double p) {
	if (empty) { minX = 0; minY = 0; maxX = 10; maxY = 10; }
	minX -= p; minY -= p; maxX += p; maxY += p;
	if (maxX - minX < 10) maxX = minX + 10;
	if (maxY - minY < 10) maxY = minY + 10;
    }
    void rect(double x, double y, double w, double h,
	    const std::string &fill, const std::string &stroke,
	    const std::string &label)
    {
	body << "<rect x=\"" << x << "\" y=\"" << y
	    << "\" width=\"" << w << "\" height=\"" << h
	    << "\" fill=\"" << escape(fill)
	    << "\" stroke=\"" << escape(stroke)
	    << "\" stroke-width=\"1\"/>\n";
	if (!label.empty()) {
	    body << "<text x=\"" << (x + w/2.0) << "\" y=\"" << (y + h/2.0)
		<< "\" font-size=\"12\" text-anchor=\"middle\" "
		<< "dominant-baseline=\"central\" fill=\"#000\">"
		<< escape(label) << "</text>\n";
	}
    }
    void polyline(const std::vector<Avoid::Point> &pts, const std::string &col)
    {
	if (pts.empty()) return;
	body << "<polyline points=\"";
	for (auto &p : pts) body << p.x << "," << p.y << " ";
	body << "\" fill=\"none\" stroke=\"" << escape(col)
	    << "\" stroke-width=\"2\"/>\n";
    }
    std::string str() const {
	std::ostringstream out;
	out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
	out << "<svg xmlns=\"http://www.w3.org/2000/svg\" "
	    "viewBox=\"" << minX << " " << minY << " "
	    << (maxX - minX) << " " << (maxY - minY) << "\" "
	    << "width=\"" << (maxX - minX) << "\" height=\""
	    << (maxY - minY) << "\">\n";
	out << "<defs><style><![CDATA[text{font-family:Helvetica,Arial,sans-serif;}]]></style></defs>\n";
	out << body.str();
	out << "</svg>\n";
	return out.str();
    }
};
} /* namespace svg */

struct layout_bounds {
    double min_x = std::numeric_limits<double>::max();
    double min_y = std::numeric_limits<double>::max();
    double max_x = -std::numeric_limits<double>::max();
    double max_y = -std::numeric_limits<double>::max();
    bool empty = true;

    void update(double x, double y)
    {
	min_x = std::min(min_x, x);
	min_y = std::min(min_y, y);
	max_x = std::max(max_x, x);
	max_y = std::max(max_y, y);
	empty = false;
    }

    void update(double x, double y, double width, double height)
    {
	update(x, y);
	update(x + width, y + height);
    }

    void pad(double amount)
    {
	if (empty) {
	    min_x = 0.0;
	    min_y = 0.0;
	    max_x = 10.0;
	    max_y = 10.0;
	    empty = false;
	}
	min_x -= amount;
	min_y -= amount;
	max_x += amount;
	max_y += amount;
    }
};

struct layout_node {
    unsigned id;
    std::string name;
    std::string kind;
    int flags;
    double x;
    double y;
    double width;
    double height;
};

struct layout_edge {
    unsigned source;
    unsigned target;
    std::string operation;
    std::vector<Avoid::Point> points;
};

struct graph_layout {
    std::vector<layout_node> nodes;
    std::vector<layout_edge> edges;
    layout_bounds bounds;
};

static std::string
node_kind(int flags)
{
    if (flags & RT_DIR_REGION) return "region";
    if (flags & RT_DIR_COMB) return "combination";
    if (flags & RT_DIR_SOLID) return "primitive";
    return "other";
}

static std::string
node_fill(const std::string &kind)
{
    if (kind == "primitive") return "#a5c8ff";
    if (kind == "region") return "#b9ffb9";
    if (kind == "combination") return "#fff0a8";
    return "#ffc4c4";
}

static std::string
edge_color(const std::string &operation)
{
    if (operation == "union") return "#3572b0";
    if (operation == "intersection") return "#7a3db8";
    if (operation == "subtraction") return "#c43b3b";
    return "#555555";
}

static bool
hl_layout(struct ged *gedp, const graph_opts &opts, graph_layout &layout)
{
    HLContext ctx;
    ctx.graph = std::make_shared<Graph>();
    hl_scan_db(gedp, ctx);

    std::vector<std::string> names;
    names.reserve(ctx.type_flags.size());
    for (const auto &entry : ctx.type_flags) names.push_back(entry.first);
    std::sort(names.begin(), names.end());
    for (const auto &name : names) hl_assign(ctx, name);

    /* Roots: if none specified, choose indegree-0 nodes */
    std::vector<std::string> roots;
    if (opts.roots.empty()) {
	std::unordered_map<std::string,int> indeg;
	for (const auto &entry : ctx.children) {
	    for (const auto &child : entry.second) indeg[child.name]++;
	}
	for (const auto &name : names) {
	    if (!indeg.count(name)) roots.push_back(name);
	}
	if (roots.empty()) roots = names;
    } else {
	roots = opts.roots;
	for (const auto &root : roots) {
	    if (!ctx.type_flags.count(root)) {
		bu_vls_printf(gedp->ged_result_str,
			"graph: root object '%s' does not exist\n", root.c_str());
		return false;
	    }
	}
    }

    std::sort(roots.begin(), roots.end());

    hl_populate_graph(ctx, *ctx.graph, roots,
	    opts.tree_mode, opts.have_depth_limit, opts.depth_limit);

    hl_warn_layout_cost(opts, *ctx.graph);
    try {
	hl_apply_layout(opts, *ctx.graph);
    } catch (const std::exception &error) {
	bu_vls_printf(gedp->ged_result_str, "graph: %s layout failed: %s\n",
		opts.layout.c_str(), error.what());
	return false;
    } catch (...) {
	bu_vls_printf(gedp->ged_result_str, "graph: %s layout failed\n",
		opts.layout.c_str());
	return false;
    }

    if (!opts.skip_routing && opts.layout != "hola") {
	uint64_t routing_work = (uint64_t)ctx.graph->getNodeLookup().size() *
	    ctx.graph->getEdgeLookup().size();
	if (routing_work >= ROUTING_WARNING_WORK) {
	    bu_log("graph: warning: routing %zu edges may take a long time; consider --skip-routing\n",
		    ctx.graph->getEdgeLookup().size());
	}
	ctx.graph->route(Avoid::PolyLineRouting);
    }

    for (auto &pair : ctx.graph->getNodeLookup()) {
	dialect::Node_SP u = pair.second;
	int ext;
	try { ext = u->getExternalId(); } catch (...) { ext = u->id(); }
	if (ext < 0) continue;
	std::string name = ctx.id_to_name[ext];
	int flags = ctx.type_flags[name];
	Avoid::Point c = u->getCentre();
	dimensions d = u->getDimensions();
	double x = c.x - d.first/2.0;
	double y = c.y - d.second/2.0;
	layout.nodes.push_back({(unsigned)ext, name, node_kind(flags), flags,
		x, y, d.first, d.second});
	layout.bounds.update(x, y, d.first, d.second);
    }

    for (auto &pair : ctx.graph->getEdgeLookup()) {
	Edge_SP edge = pair.second;
	Node_SP source = edge->getSourceEnd();
	Node_SP target = edge->getTargetEnd();
	int source_id = source->getExternalId();
	int target_id = target->getExternalId();
	if (source_id < 0 || target_id < 0) continue;
	layout_edge entry;
	entry.source = (unsigned)source_id;
	entry.target = (unsigned)target_id;
	entry.operation = ctx.edge_operations[edge->id()];
	if (!opts.skip_routing) entry.points = edge->getRoute();
	for (const auto &point : entry.points) {
	    layout.bounds.update(point.x, point.y);
	}
	layout.edges.push_back(entry);
    }


    std::sort(layout.nodes.begin(), layout.nodes.end(),
	    [](const layout_node &a, const layout_node &b) { return a.id < b.id; });
    std::sort(layout.edges.begin(), layout.edges.end(),
	    [](const layout_edge &a, const layout_edge &b) {
		return std::tie(a.source, a.target, a.operation) <
		    std::tie(b.source, b.target, b.operation);
	    });
    layout.bounds.pad(20.0);
    return true;
}

static std::string
layout_to_svg(const graph_layout &layout)
{
    svg::Document doc;
    for (const auto &edge : layout.edges) {
	if (!edge.points.empty()) doc.polyline(edge.points, edge_color(edge.operation));
    }
    for (const auto &node : layout.nodes) {
	doc.rect(node.x, node.y, node.width, node.height,
		node_fill(node.kind), "#333333", node.name);
    }
    doc.minX = layout.bounds.min_x;
    doc.minY = layout.bounds.min_y;
    doc.maxX = layout.bounds.max_x;
    doc.maxY = layout.bounds.max_y;
    doc.empty = false;
    return doc.str();
}

static std::string
layout_to_json(const graph_layout &layout)
{
    using json = nlohmann::json;
    json result;
    result["schema"] = "brlcad.graph.layout";
    result["version"] = 1;
    result["bounds"] = {
	{"min_x", layout.bounds.min_x}, {"min_y", layout.bounds.min_y},
	{"max_x", layout.bounds.max_x}, {"max_y", layout.bounds.max_y}
    };
    result["nodes"] = json::array();
    for (const auto &node : layout.nodes) {
	result["nodes"].push_back({
	    {"id", node.id}, {"name", node.name}, {"kind", node.kind},
	    {"flags", node.flags}, {"x", node.x}, {"y", node.y},
	    {"width", node.width}, {"height", node.height}
	});
    }
    result["edges"] = json::array();
    for (const auto &edge : layout.edges) {
	json points = json::array();
	for (const auto &point : edge.points) points.push_back({point.x, point.y});
	result["edges"].push_back({
	    {"source", edge.source}, {"target", edge.target},
	    {"operation", edge.operation}, {"points", points}
	});
    }
    return result.dump(2) + "\n";
}

static std::string
layout_to_plain(const graph_layout &layout)
{
    std::ostringstream output;
    output << std::setprecision(17);
    output << "brlcad_graph_layout 1\n";
    output << "bounds " << layout.bounds.min_x << " " << layout.bounds.min_y
	<< " " << layout.bounds.max_x << " " << layout.bounds.max_y << "\n";
    for (const auto &node : layout.nodes) {
	signed char *encoded = bu_b64_encode_block(
		(const signed char *)node.name.data(), node.name.size());
	std::string encoded_name = encoded ? (const char *)encoded : "";
	encoded_name.erase(std::remove_if(encoded_name.begin(), encoded_name.end(),
		[](unsigned char c) { return std::isspace(c) != 0; }),
		encoded_name.end());
	output << "node " << node.id << " " << node.flags << " " << node.kind
	    << " " << node.x << " " << node.y << " " << node.width << " "
	    << node.height << " " << encoded_name << "\n";
	if (encoded) bu_free(encoded, "base64 graph node name");
    }
    for (const auto &edge : layout.edges) {
	output << "edge " << edge.source << " " << edge.target << " "
	    << edge.operation << " " << edge.points.size();
	for (const auto &point : edge.points) {
	    output << " " << point.x << " " << point.y;
	}
	output << "\n";
    }
    return output.str();
}

static char
ascii_line_character(int delta_x, int delta_y)
{
    if (delta_x == 0) return '|';
    if (delta_y == 0) return '-';
    return ((delta_x < 0) == (delta_y < 0)) ? '\\' : '/';
}

static void
ascii_plot(std::vector<std::string> &canvas, int x, int y, char value)
{
    if (x < 0 || y < 0 || (size_t)y >= canvas.size() ||
	    (size_t)x >= canvas[(size_t)y].size()) return;
    char &cell = canvas[(size_t)y][(size_t)x];
    if (cell == ' ' || cell == value) {
	cell = value;
    } else {
	cell = '+';
    }
}

static void
ascii_line(std::vector<std::string> &canvas, int x0, int y0, int x1, int y1)
{
    int delta_x = std::abs(x1 - x0);
    int step_x = x0 < x1 ? 1 : -1;
    int delta_y = -std::abs(y1 - y0);
    int step_y = y0 < y1 ? 1 : -1;
    int error = delta_x + delta_y;
    char value = ascii_line_character(x1 - x0, y1 - y0);

    while (true) {
	ascii_plot(canvas, x0, y0, value);
	if (x0 == x1 && y0 == y1) break;
	int twice_error = 2 * error;
	if (twice_error >= delta_y) {
	    error += delta_y;
	    x0 += step_x;
	}
	if (twice_error <= delta_x) {
	    error += delta_x;
	    y0 += step_y;
	}
    }
}

static std::string
ascii_label(const std::string &name, size_t max_length)
{
    std::string label = name.substr(0, max_length);
    for (char &value : label) {
	unsigned char byte = (unsigned char)value;
	if (byte < 32 || byte > 126) value = '?';
    }
    return label;
}

static std::string
layout_to_ascii(const graph_layout &layout)
{
    size_t columns = (size_t)std::ceil(
	    (layout.bounds.max_x - layout.bounds.min_x) / ASCII_HORIZONTAL_SCALE) + 1;
    size_t rows = (size_t)std::ceil(
	    (layout.bounds.max_y - layout.bounds.min_y) / ASCII_VERTICAL_SCALE) + 1;
    std::ostringstream output;
    if (columns > ASCII_MAX_COLUMNS || rows > ASCII_MAX_ROWS) {
	output << "graph: ASCII layout would require " << columns << " columns by "
	    << rows << " rows; select a subtree with --root-obj and --depth "
	    << "or use SVG output\n";
	return output.str();
    }

    std::vector<std::string> canvas(rows, std::string(columns, ' '));
    auto canvas_x = [&layout](double x) {
	return (int)std::lround((x - layout.bounds.min_x) / ASCII_HORIZONTAL_SCALE);
    };
    auto canvas_y = [&layout](double y) {
	return (int)std::lround((y - layout.bounds.min_y) / ASCII_VERTICAL_SCALE);
    };
    std::unordered_map<unsigned, std::pair<int, int>> centers;
    for (const auto &node : layout.nodes) {
	centers[node.id] = std::make_pair(
		canvas_x(node.x + node.width / 2.0),
		canvas_y(node.y + node.height / 2.0));
    }

    for (const auto &edge : layout.edges) {
	if (edge.points.size() > 1) {
	    for (size_t i = 1; i < edge.points.size(); ++i) {
		ascii_line(canvas, canvas_x(edge.points[i - 1].x),
			canvas_y(edge.points[i - 1].y), canvas_x(edge.points[i].x),
			canvas_y(edge.points[i].y));
	    }
	    continue;
	}
	auto source = centers.find(edge.source);
	auto target = centers.find(edge.target);
	if (source != centers.end() && target != centers.end()) {
	    ascii_line(canvas, source->second.first, source->second.second,
		    target->second.first, target->second.second);
	}
    }

    for (const auto &node : layout.nodes) {
	int left = canvas_x(node.x);
	int top = canvas_y(node.y);
	int width = std::max(3, (int)std::ceil(node.width / ASCII_HORIZONTAL_SCALE));
	int height = std::max(3, (int)std::ceil(node.height / ASCII_VERTICAL_SCALE));
	int right = left + width;
	int bottom = top + height - 1;
	for (int y = top + 1; y < bottom; ++y) {
	    for (int x = left + 1; x < right; ++x) {
		if (x >= 0 && y >= 0 && (size_t)y < canvas.size() &&
			(size_t)x < canvas[(size_t)y].size()) {
		    canvas[(size_t)y][(size_t)x] = ' ';
		}
	    }
	}
	for (int x = left + 1; x < right; ++x) {
	    ascii_plot(canvas, x, top, '-');
	    ascii_plot(canvas, x, bottom, '-');
	}
	for (int y = top + 1; y < bottom; ++y) {
	    ascii_plot(canvas, left, y, '|');
	    ascii_plot(canvas, right, y, '|');
	}
	ascii_plot(canvas, left, top, '+');
	ascii_plot(canvas, right, top, '+');
	ascii_plot(canvas, left, bottom, '+');
	ascii_plot(canvas, right, bottom, '+');
	std::string label = ascii_label(node.name, (size_t)(width - 1));
	int label_x = left + std::max(1, (width - (int)label.size()) / 2);
	int label_y = top + height / 2;
	for (size_t i = 0; i < label.size(); ++i) {
	    int x = label_x + (int)i;
	    if (x < right && label_y >= 0 && (size_t)label_y < canvas.size()) {
		canvas[(size_t)label_y][(size_t)x] = label[i];
	    }
	}
    }

    while (!canvas.empty() && canvas.back().find_first_not_of(' ') == std::string::npos) {
	canvas.pop_back();
    }
    for (std::string &line : canvas) {
	size_t end = line.find_last_not_of(' ');
	if (end != std::string::npos) output << line.substr(0, end + 1);
	output << '\n';
    }
    return output.str();
}

static int
write_graph_output(struct ged *gedp, const graph_opts &opts,
	const std::string &serialized)
{
    if (opts.output_filename.empty()) {
	bu_vls_strcat(gedp->ged_result_str, serialized.c_str());
	return BRLCAD_OK;
    }

    std::ofstream ofs(opts.output_filename.c_str(),
	    std::ios::out | std::ios::trunc | std::ios::binary);
    if (!ofs.good()) {
	bu_vls_printf(gedp->ged_result_str,
		"graph: cannot open output file '%s'\n",
		opts.output_filename.c_str());
	return BRLCAD_ERROR;
    }
    ofs << serialized;
    ofs.close();
    if (!ofs.good()) {
	bu_vls_printf(gedp->ged_result_str,
		"graph: failed writing output file '%s'\n",
		opts.output_filename.c_str());
	return BRLCAD_ERROR;
    }
    return BRLCAD_OK;
}

static void
graph_usage(struct ged *gedp)
{
    char *help = bu_arg_schema_help(&graph_cmd_schema, "graph");
    if (help) {
	bu_vls_strcat(gedp->ged_result_str, help);
	bu_free(help, "native graph help");
    }
    bu_vls_strcat(gedp->ged_result_str,
	"\nForms:\n"
	"  graph [options] [output.{svg,json,txt}]\n"
	"  graph --igraph show|positions\n"
	"Without an output file, JSON is returned in the command result.\n");
}

/* -------------------------------------------------------------------- */
/* Dispatcher                                                           */
/* -------------------------------------------------------------------- */
extern "C" int
ged_graph(struct ged *gedp, int argc, const char *argv[])
{
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);
    bu_vls_trunc(gedp->ged_result_str, 0);

    graph_args args = {};
    graph_opts opts;
    const char **operands;
    int operand_index;
    int operand_count;

    args.depth_limit = -1;
    argc-=(argc>0); argv+=(argc>0); /* skip command name argv[0] */

    operand_index = bu_arg_schema_parse(&graph_cmd_schema, &args,
	gedp->ged_result_str, argc, argv);
    if (operand_index < 0)
	return BRLCAD_ERROR;
    operand_count = argc - operand_index;
    operands = argv + operand_index;

    if (args.print_help) {
	graph_usage(gedp);
	return BRLCAD_OK;
    }

    opts.igraph_mode = args.igraph_mode;
    opts.tree_mode = args.tree_mode;
    opts.skip_routing = args.skip_routing;
    opts.have_depth_limit = args.depth_limit >= 0;
    opts.depth_limit = args.depth_limit;
    opts.roots.swap(args.roots);
    opts.layout_options.swap(args.layout_options);
    if (args.layout)
	opts.layout = args.layout;
    if (args.format)
	opts.format = args.format;

    if (opts.igraph_mode) {
	if (operand_count != 1) {
	    graph_usage(gedp);
	    return BRLCAD_ERROR;
	}
	opts.igraph_subcmd = operands[0];
	if (BU_STR_EQUAL(opts.igraph_subcmd.c_str(), "show"))
	    return legacy::show(gedp);
	if (BU_STR_EQUAL(opts.igraph_subcmd.c_str(), "positions"))
	    return legacy::positions(gedp);
	bu_vls_printf(gedp->ged_result_str,
		"graph: unknown igraph subcommand '%s'\n",
		opts.igraph_subcmd.c_str());
	return BRLCAD_ERROR;
    }

    if (operand_count > 1) {
	bu_vls_printf(gedp->ged_result_str,
		"graph: expected at most one output file\n");
	return BRLCAD_ERROR;
    }
    if (operand_count == 1)
	opts.output_filename = operands[0];

    if (opts.format.empty()) {
	if (opts.output_filename.size() >= 5 &&
		opts.output_filename.substr(opts.output_filename.size() - 5) == ".json") {
	    opts.format = "json";
	} else if (opts.output_filename.size() >= 4 &&
		opts.output_filename.substr(opts.output_filename.size() - 4) == ".svg") {
	    opts.format = "svg";
	} else if (opts.output_filename.size() >= 4 &&
		opts.output_filename.substr(opts.output_filename.size() - 4) == ".txt") {
	    opts.format = "ascii";
	} else if (opts.output_filename.empty()) {
	    opts.format = "json";
	} else {
	    bu_vls_printf(gedp->ged_result_str,
		    "graph: use --format for output files without .svg, .json, or .txt\n");
	    return BRLCAD_ERROR;
	}
    }

    graph_layout layout;
    if (!hl_layout(gedp, opts, layout))
	return BRLCAD_ERROR;

    if (opts.format == "svg")
	return write_graph_output(gedp, opts, layout_to_svg(layout));
    if (opts.format == "json")
	return write_graph_output(gedp, opts, layout_to_json(layout));
    if (opts.format == "ascii")
	return write_graph_output(gedp, opts, layout_to_ascii(layout));
    return write_graph_output(gedp, opts, layout_to_plain(layout));
}

#define PARALLEL BRLCAD_PARALLEL
#undef BRLCAD_PARALLEL

#else /* HAVE_ADAPTAGRAMS not defined */

#include "../ged_private.h"

/**
 * Dummy graph function in case no Adaptagrams library is found.
 */
extern "C" int
ged_graph(struct ged *gedp, int argc, const char *argv[])
{
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* Initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    bu_vls_printf(gedp->ged_result_str, "%s : ERROR This command is disabled due to the absence of Adaptagrams library",
	    argv[0]);
    return BRLCAD_ERROR;
}

#endif /* HAVE_ADAPTAGRAMS */

#include "../include/plugin.h"

#define GED_GRAPH_COMMANDS(N, NID, G, GID) \
    N(graph, ged_graph, GED_CMD_DEFAULT, &graph_cmd_schema)

GED_DECLARE_COMMAND_SET_WITH_NATIVE_SCHEMA_AND_GRAMMAR(GED_GRAPH_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST_WITH_NATIVE_SCHEMA_AND_GRAMMAR("libged_graph", 1, GED_GRAPH_COMMANDS)

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
