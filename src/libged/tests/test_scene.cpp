/*                     T E S T _ S C E N E . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */
/** @file test_scene.cpp */

#include "common.h"

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/malloc.h"
#include "bu/str.h"
#include "bn/mat.h"
#include "ged.h"
#include "ged/db_index.h"
#include "ged/event.h"
#include "ged/scene.h"
#include "wdb.h"

static int failures = 0;

#define CHECK(_condition, _message) do { \
	if (!(_condition)) { \
	    bu_log("FAIL [%s:%d] %s\n", __FILE__, __LINE__, (_message)); \
	    failures++; \
	} \
    } while (0)

struct observer_state {
    size_t calls = 0;
    enum ged_scene_delta_kind kind = GED_SCENE_DELTA_UNKNOWN;
    std::string path;
    uint64_t revision_before = 0;
    uint64_t revision_after = 0;
    std::thread::id thread;
};

static void
scene_changed(struct ged *UNUSED(gedp), const struct ged_scene_delta *delta,
	void *client_data)
{
    struct observer_state *state =
	static_cast<struct observer_state *>(client_data);
    state->calls++;
    state->thread = std::this_thread::get_id();
    state->kind = ged_scene_delta_kind(delta);
    const char *path = ged_scene_delta_path_at(delta, 0);
    state->path = path ? path : "";
    state->revision_before = ged_scene_delta_revision_before(delta);
    state->revision_after = ged_scene_delta_revision_after(delta);
}

static int
create_fixture(const char *path)
{
    struct rt_wdb *wdbp = wdb_fopen(path);
    if (!wdbp)
	return 0;
    point_t center = VINIT_ZERO;
    const int ret = mk_sph(wdbp, "sphere.s", center, 1.0);
    db_close(wdbp->dbip);
    return ret == 0;
}

static struct bv_scene_obj *
find_drawn_object(struct bview *view, const char *path)
{
    struct bu_ptbl *objects = bv_view_objs(view, BV_DB_OBJS);
    for (size_t pos = 0; pos < BU_PTBL_LEN(objects); ++pos) {
	auto *object = reinterpret_cast<struct bv_scene_obj *>(BU_PTBL_GET(objects, pos));
	if (BU_STR_EQUAL(bu_vls_cstr(&object->s_name), path))
	    return object;
    }
    return nullptr;
}

static union tree *
scene_leaf(fastf_t translation, const char *name = "sphere.s")
{
    union tree *node;
    BU_ALLOC(node, union tree);
    RT_TREE_INIT(node);
    node->tr_l.tl_op = OP_DB_LEAF;
    node->tr_l.tl_name = bu_strdup(name);
    if (!ZERO(translation)) {
	mat_t matrix = MAT_INIT_IDN;
	matrix[MDX] = translation;
	node->tr_l.tl_mat = bn_mat_dup(matrix);
    }
    return node;
}

static union tree *
scene_subtract(union tree *left, union tree *right)
{
    union tree *node;
    BU_ALLOC(node, union tree);
    RT_TREE_INIT(node);
    node->tr_b.tb_op = OP_SUBTRACT;
    node->tr_b.tb_left = left;
    node->tr_b.tb_right = right;
    return node;
}

static bool
write_scene_combination(struct ged *gedp, fastf_t first_translation, fastf_t second_translation)
{
    struct rt_comb_internal *comb;
    BU_ALLOC(comb, struct rt_comb_internal);
    RT_COMB_INTERNAL_INIT(comb);
    comb->tree = scene_subtract(scene_leaf(first_translation),
	scene_subtract(scene_leaf(second_translation), scene_leaf(0.0)));
    struct rt_wdb *writer = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DISK);
    return wdb_export(writer, "nested.g", comb, ID_COMBINATION, 1.0) == 0;
}

struct removal_observer {
    struct bview *view;
    const struct directory *retired;
    bool observed = false;
};

static void
observe_removal(struct ged *, const struct ged_event *events, size_t count,
	const struct ged_event_result *, void *data)
{
    auto *observer = static_cast<removal_observer *>(data);
    for (size_t event = 0; event < count; ++event) {
	if (events[event].kind != GED_EVENT_OBJECT_REMOVED)
	    continue;
	observer->observed = true;
	const auto *objects = bv_view_objs(observer->view, BV_DB_OBJS);
	for (size_t index = 0; index < BU_PTBL_LEN(objects); ++index) {
	    const auto *object = reinterpret_cast<const struct bv_scene_obj *>(BU_PTBL_GET(objects, index));
	    CHECK(object->dp != observer->retired, "database observers cannot see retired directory handles");
	}
    }
}

static void
test_indexed_scene_edges(struct ged *gedp)
{
    const fastf_t first_translation = 1.0;
    const fastf_t second_translation = 4.0;
    CHECK(write_scene_combination(gedp, first_translation, second_translation),
	"create nested subtraction with three occurrences");
    CHECK(!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"reconcile the new combination before drawing");

    const char *paths[] = {"nested.g"};
    struct ged_scene_draw_request draw;
    ged_scene_draw_request_init(&draw);
    draw.view = gedp->ged_gvp;
    draw.paths = paths;
    draw.path_count = 1;
    draw.style.color_override = 1;
    VSET(draw.style.color, 31, 127, 223);
    draw.style.opacity = 0.35;
    draw.style.line_width = 3;
    CHECK(ged_scene_draw(gedp, &draw, nullptr) == GED_SCENE_OK,
	"draw the indexed occurrences");

    auto *first = find_drawn_object(draw.view, "nested.g/sphere.s");
    auto *second = find_drawn_object(draw.view, "nested.g/sphere.s@1");
    auto *third = find_drawn_object(draw.view, "nested.g/sphere.s@2");
    CHECK(first && second && EQUAL(first->s_mat[MDX], first_translation) &&
	EQUAL(second->s_mat[MDX], second_translation),
	"rendered transforms agree with indexed occurrence order");
    CHECK(first && second && third && !first->s_soldash && second->s_soldash && !third->s_soldash,
	"only odd complement parity uses dashed lines");

    VSET(draw.style.color, 223, 31, 127);
    auto *restyle = ged_scene_result_create();
    CHECK(ged_scene_draw(gedp, &draw, restyle) == GED_SCENE_OK &&
	ged_scene_result_changed(restyle), "restyling an already drawn path reports a scene change");
    first = find_drawn_object(draw.view, "nested.g/sphere.s");
    CHECK(first && VNEAR_EQUAL(first->s_color, draw.style.color, SMALL_FASTF),
	"an existing occurrence uses the new draw color immediately");
    CHECK(ged_scene_draw(gedp, &draw, restyle) == GED_SCENE_OK &&
	!ged_scene_result_changed(restyle), "repeating the updated style is a no-op");
    ged_scene_result_destroy(restyle);

    CHECK(write_scene_combination(gedp, 0.0, second_translation),
	"replace the first occurrence transform with identity");
    CHECK(!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"reconcile the changed combination");
    first = find_drawn_object(draw.view, "nested.g/sphere.s");
    second = find_drawn_object(draw.view, "nested.g/sphere.s@1");
    CHECK(first && ZERO(first->s_mat[MDX]) && second && second->s_soldash,
	"redraw drops the replaced transform and retains indexed subtraction style");
    CHECK(first && second && VNEAR_EQUAL(first->s_color, draw.style.color, SMALL_FASTF) &&
	VNEAR_EQUAL(second->s_color, draw.style.color, SMALL_FASTF) &&
	EQUAL(second->s_os->transparency, draw.style.opacity) &&
	second->s_os->s_line_width == draw.style.line_width,
	"regenerated occurrences retain the parent draw style");

    const char *kill[] = {"kill", "sphere.s"};
    removal_observer observer{draw.view, db_lookup(gedp->dbip, kill[1], LOOKUP_QUIET)};
    const auto token = ged_event_observer_add(gedp, GED_EVENT_OBSERVER_POST_RECONCILE,
	observe_removal, &observer);
    CHECK(ged_exec(gedp, 2, kill) == BRLCAD_OK &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"remove a primitive still referenced by the drawn combination");
    const int observer_removed = ged_event_observer_remove(gedp, token);
    CHECK(observer.observed && observer_removed,
	"observe removal before the next scene reconciliation");
    second = find_drawn_object(draw.view, "nested.g/sphere.s@1");
    CHECK(second && !second->dp && !second->s_i_data,
	"drawing intent survives without borrowing the removed directory");
    const char *missing[] = {"sphere.s"};
    struct ged_scene_draw_request missing_draw = draw;
    missing_draw.paths = missing;
    CHECK(ged_scene_draw(gedp, &missing_draw, nullptr) == GED_SCENE_NOT_FOUND &&
	ged_scene_path_state_get(gedp, draw.view, "nested.g/sphere.s@1", GED_SCENE_DRAW_WIRE) ==
	GED_SCENE_PATH_DRAWN, "draw rejects missing roots without hiding retained references");
    struct rt_wdb *writer = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DISK);
    point_t center = VINIT_ZERO;
    CHECK(mk_sph(writer, "sphere.s", center, 1.0) == 0 &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"recreate the referenced primitive without issuing another draw");
    second = find_drawn_object(draw.view, "nested.g/sphere.s@1");
    CHECK(second && second->dp && second->s_soldash &&
	VNEAR_EQUAL(second->s_color, draw.style.color, SMALL_FASTF) &&
	EQUAL(second->s_os->transparency, draw.style.opacity),
	"the restored occurrence is drawn with the retained style");

    const char *rename_root[] = {"mv", "nested.g", "renamed.g"};
    CHECK(ged_exec(gedp, 3, rename_root) == BRLCAD_OK &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"rename the drawn root without another draw");
    second = find_drawn_object(draw.view, "renamed.g/sphere.s@1");
    CHECK(second && second->dp && second->s_soldash &&
	VNEAR_EQUAL(second->s_color, draw.style.color, SMALL_FASTF) &&
	!find_drawn_object(draw.view, "nested.g/sphere.s@1") &&
	ged_scene_path_state_get(gedp, draw.view, "renamed.g", GED_SCENE_DRAW_WIRE) == GED_SCENE_PATH_DRAWN,
	"root rename moves coverage and style and retires the old geometry");

    const char *rename_leaf[] = {"mv", "sphere.s", "renamed.s"};
    CHECK(ged_exec(gedp, 3, rename_leaf) == BRLCAD_OK &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"rename a referenced object without rewriting its parent");
    second = find_drawn_object(draw.view, "renamed.g/sphere.s@1");
    CHECK(second && !second->dp && !find_drawn_object(draw.view, "renamed.g/renamed.s@1"),
	"directory-only rename leaves existing combination references dangling");
    const char *restore_leaf[] = {"mv", "renamed.s", "sphere.s"};
    CHECK(ged_exec(gedp, 3, restore_leaf) == BRLCAD_OK &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"restore the referenced name");
    const char *restore_root[] = {"mv", "renamed.g", "nested.g"};
    CHECK(ged_exec(gedp, 3, restore_root) == BRLCAD_OK &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"restore the fixture root name");

    struct ged_scene_erase_request erase;
    ged_scene_erase_request_init(&erase);
    erase.view = draw.view;
    erase.path = paths[0];
    CHECK(ged_scene_erase(gedp, &erase, nullptr) == GED_SCENE_OK,
	"erase the test combination");

    draw.style.flags = GED_SCENE_STYLE_SOLID_LINES_ONLY;
    CHECK(ged_scene_draw(gedp, &draw, nullptr) == GED_SCENE_OK &&
	find_drawn_object(draw.view, "nested.g/sphere.s") &&
	!find_drawn_object(draw.view, "nested.g/sphere.s@1") &&
	find_drawn_object(draw.view, "nested.g/sphere.s@2"),
	"solid-lines-only drawing still includes doubly complemented leaves");
    CHECK(ged_scene_erase(gedp, &erase, nullptr) == GED_SCENE_OK,
	"erase the filtered drawing");

    paths[0] = "nested.g/sphere.s@1";
    draw.style.flags = 0;
    CHECK(ged_scene_draw(gedp, &draw, nullptr) == GED_SCENE_OK,
	"draw only the numbered occurrence before rewriting references");
    const char *rename_references[] = {"mvall", "sphere.s", "renamed.s"};
    CHECK(ged_exec(gedp, 3, rename_references) == BRLCAD_OK &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"rename a referenced object and rewrite its parent");
    second = find_drawn_object(draw.view, "nested.g/renamed.s@1");
    CHECK(second && second->dp && second->s_soldash &&
	VNEAR_EQUAL(second->s_color, draw.style.color, SMALL_FASTF) &&
	!find_drawn_object(draw.view, "nested.g/sphere.s@1") &&
	!find_drawn_object(draw.view, "nested.g/renamed.s"),
	"a rewritten edge keeps the specific occurrence and its style");
    const char *restore_references[] = {"mvall", "renamed.s", "sphere.s"};
    CHECK(ged_exec(gedp, 3, restore_references) == BRLCAD_OK &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"restore the fixture references");
    CHECK(ged_scene_erase(gedp, &erase, nullptr) == GED_SCENE_OK,
	"erase the retargeted occurrence");

    CHECK(ged_scene_draw(gedp, &draw, nullptr) == GED_SCENE_OK,
	"draw the occurrence before it is removed from the parent");
    struct rt_comb_internal *single;
    BU_ALLOC(single, struct rt_comb_internal);
    RT_COMB_INTERNAL_INIT(single);
    single->tree = scene_leaf(0.0);
    CHECK(wdb_export(writer, "nested.g", single, ID_COMBINATION, 1.0) == 0 &&
	!ged_db_index_path_exists(gedp, paths[0]), "publish the topology without the numbered edge");
    erase.path = paths[0];
    CHECK(ged_scene_erase(gedp, &erase, nullptr) == GED_SCENE_OK &&
	!find_drawn_object(draw.view, paths[0]), "erase retained coverage after its indexed edge disappears");
}

static void
test_empty_and_cyclic_combinations(struct ged *gedp)
{
    struct rt_wdb *writer = wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DISK);
    struct rt_comb_internal *empty;
    BU_ALLOC(empty, struct rt_comb_internal);
    RT_COMB_INTERNAL_INIT(empty);
    CHECK(wdb_export(writer, "empty.g", empty, ID_COMBINATION, 1.0) == 0,
	"create the empty combination");

    struct rt_comb_internal *cyclic;
    BU_ALLOC(cyclic, struct rt_comb_internal);
    RT_COMB_INTERNAL_INIT(cyclic);
    cyclic->tree = scene_leaf(0.0, "cycle.g");
    CHECK(wdb_export(writer, "cycle.g", cyclic, ID_COMBINATION, 1.0) == 0,
	"create the cyclic combination");

    const char *paths[] = {"empty.g", "cycle.g"};
    struct ged_scene_draw_request draw;
    ged_scene_draw_request_init(&draw);
    draw.view = gedp->ged_gvp;
    draw.paths = paths;
    draw.path_count = sizeof(paths) / sizeof(paths[0]);
    CHECK(ged_scene_draw(gedp, &draw, nullptr) == GED_SCENE_OK,
	"draw empty and cyclic combinations without expanding them indefinitely");
    for (const char *path : paths) {
	CHECK(ged_scene_path_state_get(gedp, draw.view, path, GED_SCENE_DRAW_WIRE) == GED_SCENE_PATH_DRAWN,
	    "retain coverage for combination placeholders");
    }
    const auto *empty_object = find_drawn_object(draw.view, "empty.g");
    const auto *cycle_object = find_drawn_object(draw.view, "cycle.g/cycle.g");
    CHECK(empty_object && !empty_object->have_bbox && cycle_object && !cycle_object->have_bbox,
	"combination placeholders do not publish bounds");
    struct ged_scene_clear_request clear;
    ged_scene_clear_request_init(&clear);
    CHECK(ged_scene_clear(gedp, &clear, nullptr) == GED_SCENE_OK,
	"clear placeholder coverage");
}

static void
test_view_lifetimes(struct ged *gedp)
{
    struct bview *original = gedp->ged_gvp;
    const char *paths[] = {"sphere.s"};
    struct ged_scene_draw_request draw;
    ged_scene_draw_request_init(&draw);
    draw.view = original;
    draw.paths = paths;
    draw.path_count = 1;
    draw.style.opacity = 0.5;
    CHECK(ged_scene_draw(gedp, &draw, nullptr) == GED_SCENE_OK,
	"draw geometry in the shared view scope");

    struct bview local = {};
    bv_init(&local, &gedp->ged_views);
    bv_set_add_view(&gedp->ged_views, &local);
    local.independent = 1;
    draw.view = &local;
    CHECK(ged_scene_draw(gedp, &draw, nullptr) == GED_SCENE_OK &&
	find_drawn_object(&local, paths[0]), "draw independently owned geometry");
    bv_set_rm_view(&gedp->ged_views, &local);
    CHECK(!find_drawn_object(&local, paths[0]) && find_drawn_object(original, paths[0]),
	"detaching an independent view releases only its geometry");
    bv_free(&local);
    bv_init(&local, &gedp->ged_views);
    bv_set_add_view(&gedp->ged_views, &local);
    local.independent = 1;
    CHECK(ged_scene_path_state_get(gedp, &local, paths[0], GED_SCENE_DRAW_DEFAULT) ==
	GED_SCENE_PATH_NOT_DRAWN, "reusing a view address does not revive old coverage");
    bv_free(&local);

    struct bview peer = {};
    bv_init(&peer, &gedp->ged_views);
    bv_set_add_view(&gedp->ged_views, &peer);
    peer.gv_s = original->gv_s;
    long snap_marker = 0;
    bu_ptbl_ins(&peer.gv_s->gv_snap_objs, &snap_marker);
    bv_set_rm_view(&gedp->ged_views, original);
    const auto *object = find_drawn_object(&peer, paths[0]);
    CHECK(gedp->ged_gvp == &peer && object && object->s_v == &peer,
	"a surviving shared view owns the retained geometry");
    bv_free(&peer);
    CHECK(!gedp->ged_gvp && bu_ptbl_locate(&original->gv_s->gv_snap_objs, &snap_marker) >= 0,
	"freeing the last shared view clears the active view but not borrowed settings");
    bu_ptbl_rm(&original->gv_s->gv_snap_objs, &snap_marker);

    const char *rename[] = {"mv", "sphere.s", "detached.s"};
    CHECK(ged_exec(gedp, 3, rename) == BRLCAD_OK &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"reconcile database changes even while no views are attached");

    bv_set_add_view(&gedp->ged_views, original);
    gedp->ged_gvp = original;
    CHECK(!find_drawn_object(original, "detached.s") &&
	ged_scene_path_state_get(gedp, original, "detached.s", GED_SCENE_DRAW_DEFAULT) ==
	GED_SCENE_PATH_DRAWN, "drawing intent survives independently of geometry");
    struct ged_scene_redraw_request redraw;
    ged_scene_redraw_request_init(&redraw);
    redraw.view = original;
    CHECK(ged_scene_redraw(gedp, &redraw, nullptr) == GED_SCENE_OK,
	"realize retained shared drawing in a replacement view");
    object = find_drawn_object(original, "detached.s");
    CHECK(object && object->s_v == original && EQUAL(object->s_os->transparency, draw.style.opacity),
	"the replacement view restores the geometry and its style");

    const char *restore[] = {"mv", "detached.s", "sphere.s"};
    CHECK(ged_exec(gedp, 3, restore) == BRLCAD_OK &&
	!(ged_db_change_reconcile(gedp) & GED_DB_CHANGE_EFFECT_ERROR),
	"restore the fixture name after replacing the view");
    struct ged_scene_clear_request clear;
    ged_scene_clear_request_init(&clear);
    auto *native_first = bv_obj_get(original, BV_DB_OBJS);
    auto *native_second = bv_obj_get(original, BV_DB_OBJS);
    auto *overlay = bv_obj_get(original, BV_VIEW_OBJS);
    CHECK(ged_scene_clear(gedp, &clear, nullptr) == GED_SCENE_OK &&
	!find_drawn_object(original, paths[0]) &&
	ged_scene_path_state_get(gedp, original, paths[0], GED_SCENE_DRAW_DEFAULT) ==
	GED_SCENE_PATH_NOT_DRAWN, "clear removes both geometry and retained coverage");
    CHECK(!native_first->s_v && !native_second->s_v && overlay->s_v == original,
	"scene clear retires every native database object but leaves overlays alone");
    bv_obj_put(overlay);
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    char path[MAXPATHLEN] = {0};
    FILE *temp = bu_temp_file(path, MAXPATHLEN);
    if (!temp)
	return 1;
    std::fclose(temp);
    if (!create_fixture(path)) {
	bu_file_delete(path);
	return 1;
    }

    struct ged *gedp = ged_open("db", path, 1);
    CHECK(gedp != NULL, "fixture opens in a GED context");
    if (gedp) {
	CHECK(ged_scene_initialize(gedp), "semantic scene initializes");
	CHECK(ged_scene_available(gedp), "semantic scene is available");
	CHECK(ged_scene_path_state_get(gedp, gedp->ged_gvp, "sphere.s",
	    GED_SCENE_DRAW_DEFAULT) == GED_SCENE_PATH_NOT_DRAWN,
	    "fixture path starts undrawn");

	struct observer_state observer;
	ged_scene_observer_token token = ged_scene_observer_add(gedp,
	    scene_changed, &observer);
	CHECK(token != 0, "scene observer registration succeeds");

	const char *paths[] = {"sphere.s"};
	struct ged_scene_draw_request draw_request;
	ged_scene_draw_request_init(&draw_request);
	draw_request.view = gedp->ged_gvp;
	draw_request.paths = paths;
	draw_request.path_count = 1;
	draw_request.autoview = 1;
	struct ged_scene_result *result = ged_scene_result_create();
	CHECK(result != NULL, "scene result allocation succeeds");
	struct dispatch_state {
	    bool skip = true;
	    std::thread::id owner;
	} dispatch;
	CHECK(ged_exec_owner_dispatch_set(gedp, [](void *data,
		ged_exec_owner_task_t task, void *task_data) -> int {
	    auto *state = static_cast<dispatch_state *>(data);
	    if (state->skip)
		return BRLCAD_OK;
	    if (state->owner == std::this_thread::get_id())
		return task(task_data);
	    int status = BRLCAD_ERROR;
	    std::thread owner([&]() {
		state->owner = std::this_thread::get_id();
		status = task(task_data);
	    });
	    owner.join();
	    state->owner = {};
	    return status;
	}, &dispatch), "scene dispatcher installs");
	CHECK(ged_scene_draw(gedp, &draw_request, result) == GED_SCENE_ERROR &&
	    ged_scene_result_status(result) == GED_SCENE_ERROR && observer.calls == 0,
	    "skipped scene dispatch fails without publishing a delta");
	dispatch.skip = false;
	CHECK(ged_scene_draw(gedp, &draw_request, result) == GED_SCENE_OK,
	    "scene draw succeeds");
	CHECK(ged_scene_result_changed(result) == 1 &&
	    ged_scene_result_path_count(result) == 1 &&
	    BU_STR_EQUAL(ged_scene_result_path_at(result, 0), "sphere.s"),
	    "draw result reports the changed path");
	CHECK(ged_scene_result_revision_before(result) == 0 &&
	    ged_scene_result_revision_after(result) == 1,
	    "draw result reports its revision transition");
	CHECK(observer.calls == 1 && observer.kind == GED_SCENE_DELTA_DRAW &&
	    observer.path == "sphere.s" && observer.revision_before == 0 &&
	    observer.revision_after == 1,
	    "draw publishes one structured delta");
	CHECK(observer.thread != std::this_thread::get_id(),
	    "scene delta reaches the owner rather than the caller");
	CHECK(ged_exec_owner_dispatch_set(gedp, nullptr, nullptr),
	    "scene owner dispatcher clears");

	std::vector<ged_db_index_id> ids(
	    ged_db_index_path_resolve(gedp, "sphere.s", NULL, 0));
	ged_db_index_path_resolve(gedp, "sphere.s", ids.data(), ids.size());
	CHECK(ged_scene_path_state_ids(gedp, gedp->ged_gvp, ids.data(),
	    ids.size(), GED_SCENE_DRAW_DEFAULT) == GED_SCENE_PATH_DRAWN,
	    "indexed query reports the drawn path");

	for (int mode = GED_SCENE_DRAW_DEFAULT; mode <= GED_SCENE_DRAW_EVALUATED_POINTS; ++mode) {
	    for (int listing = GED_SCENE_PATHS_DRAW_INTENTS;
		listing <= GED_SCENE_PATHS_REALIZED_OCCURRENCES; ++listing) {
		const auto draw_mode = static_cast<enum ged_scene_draw_mode>(mode);
		const auto path_listing = static_cast<enum ged_scene_path_listing>(listing);
		const size_t count = ged_scene_paths_visit(gedp, gedp->ged_gvp,
		    draw_mode, path_listing, NULL, NULL);
		const size_t visited = ged_scene_paths_visit(gedp, gedp->ged_gvp,
		    draw_mode, path_listing, [](const char *, void *) { return 1; }, NULL);
		CHECK(count == visited, "path count agrees with traversal for the selected mode and listing");
	    }
	}

	ged_scene_result_clear(result);
	CHECK(ged_scene_draw(gedp, &draw_request, result) == GED_SCENE_OK &&
	    !ged_scene_result_changed(result) && observer.calls == 1,
	    "idempotent draw publishes no delta");

	struct ged_scene_redraw_request redraw_request;
	ged_scene_redraw_request_init(&redraw_request);
	redraw_request.view = gedp->ged_gvp;
	CHECK(ged_scene_redraw(gedp, &redraw_request, result) == GED_SCENE_OK,
	    "whole-view redraw succeeds");
	const size_t redraw_changed = ged_scene_result_changed(result);
	size_t observer_calls_after_redraw = observer.calls;
	CHECK(observer_calls_after_redraw == 1 + redraw_changed &&
	    (!redraw_changed || observer.kind == GED_SCENE_DELTA_REDRAW),
	    "redraw publishes a delta only when presentation changes");
	redraw_request.paths = paths;
	redraw_request.path_count = 1;
	CHECK(ged_scene_refresh(gedp, &redraw_request, result) == GED_SCENE_OK &&
	    ged_scene_result_changed(result) && observer.calls == observer_calls_after_redraw + 1,
	    "filtered refresh regenerates the specified drawing");
	observer_calls_after_redraw = observer.calls;
	const uint64_t revision_after_redraw = ged_scene_revision(gedp);

	struct ged_scene_erase_request erase_request;
	ged_scene_erase_request_init(&erase_request);
	erase_request.view = gedp->ged_gvp;
	erase_request.path = "sphere.s";
	CHECK(ged_scene_erase(gedp, &erase_request, result) == GED_SCENE_OK &&
	    ged_scene_result_changed(result), "scene erase succeeds");
	CHECK(observer.calls == observer_calls_after_redraw + 1 &&
	    observer.kind == GED_SCENE_DELTA_ERASE &&
	    observer.revision_after == revision_after_redraw + 1,
	    "erase publishes one structured delta");
	CHECK(ged_scene_path_state_get(gedp, gedp->ged_gvp, "sphere.s",
	    GED_SCENE_DRAW_DEFAULT) == GED_SCENE_PATH_NOT_DRAWN,
	    "erased path state is visible through the scene API");

	CHECK(ged_scene_observer_remove(gedp, token) == 1,
	    "scene observer removal succeeds");
	test_indexed_scene_edges(gedp);
	test_empty_and_cyclic_combinations(gedp);
	test_view_lifetimes(gedp);
	draw_request.style.draw_mode = GED_SCENE_DRAW_SHADED;
	CHECK(ged_scene_draw(gedp, &draw_request, result) == GED_SCENE_OK &&
	    observer.calls == observer_calls_after_redraw + 1,
	    "removed observer receives no delta");
	CHECK(ged_scene_path_state_get(gedp, gedp->ged_gvp, "sphere.s",
	    GED_SCENE_DRAW_SHADED) == GED_SCENE_PATH_DRAWN,
	    "typed scene draw applies a non-default draw mode");
	erase_request.draw_mode = GED_SCENE_DRAW_SHADED;
	CHECK(ged_scene_erase(gedp, &erase_request, result) == GED_SCENE_OK &&
	    ged_scene_path_state_get(gedp, gedp->ged_gvp, "sphere.s",
		GED_SCENE_DRAW_SHADED) == GED_SCENE_PATH_NOT_DRAWN,
	    "typed scene erase applies a non-default draw mode");
	CHECK(ged_scene_draw(gedp, &draw_request, result) == GED_SCENE_OK,
	    "non-default scene draw restores the displayed primitive");
	const char *kill[] = {"kill", "sphere.s"};
	CHECK(ged_exec(gedp, 2, kill) == BRLCAD_OK,
	    "delete a displayed primitive");
	const unsigned int effects = ged_db_change_reconcile(gedp);
	CHECK((effects & (GED_DB_CHANGE_EFFECT_DATABASE | GED_DB_CHANGE_EFFECT_VIEW)) ==
	    (GED_DB_CHANGE_EFFECT_DATABASE | GED_DB_CHANGE_EFFECT_VIEW),
	    "reconciliation reports database and view changes for a deleted primitive");
	CHECK(ged_scene_path_state_get(gedp, gedp->ged_gvp, "sphere.s",
	    GED_SCENE_DRAW_DEFAULT) == GED_SCENE_PATH_NOT_DRAWN,
	    "reconciliation removes the deleted primitive from the view");
	ged_scene_result_destroy(result);

	ged_close(gedp);
    }

    bu_file_delete(path);
    return failures ? 1 : 0;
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
