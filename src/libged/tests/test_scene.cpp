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
#include <vector>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "ged.h"
#include "ged/scene.h"
#include "wdb.h"

#include "../dbi.h"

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
};

static void
scene_changed(struct ged *UNUSED(gedp), const struct ged_scene_delta *delta,
	void *client_data)
{
    struct observer_state *state =
	static_cast<struct observer_state *>(client_data);
    state->calls++;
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

static void
erase_removed_clbk(struct db_i *UNUSED(dbip), struct directory *dp,
	int mode, void *u_data)
{
    if (mode == DB_CB_REMOVED)
	(void)dl_eraseDirFromDisplay(static_cast<struct ged *>(u_data), dp);
}

static void
test_dir_erase(const char *path)
{
    struct ged *gedp = ged_open("db", path, 1);
    CHECK(gedp != NULL, "display fixture opens");
    if (!gedp)
	return;

    const char *make_kept[] = {"make", "kept.s", "sph"};
    const char *make_other[] = {"make", "other.s", "sph"};
    const char *group_comb[] = {"g", "comb.c", "kept.s"};
    const char *draw_comb[] = {"draw", "comb.c"};
    const char *who[] = {"who"};
    const char *who_solids[] = {"who", "solids"};
    const char *zap[] = {"Z"};

    CHECK(dl_eraseDirFromDisplay(NULL, NULL) == 0 &&
	dl_eraseDirFromDisplay(gedp, NULL) == 0,
	"dl_eraseDirFromDisplay handles NULL inputs");
    CHECK(ged_exec(gedp, 3, make_kept) == BRLCAD_OK &&
	ged_exec(gedp, 3, make_other) == BRLCAD_OK &&
	ged_exec(gedp, 3, group_comb) == BRLCAD_OK &&
	ged_exec(gedp, 2, draw_comb) == BRLCAD_OK,
	"display comb is drawn");

    struct directory *other_dp = db_lookup(gedp->dbip, "other.s", LOOKUP_QUIET);
    CHECK(other_dp != RT_DIR_NULL && dl_eraseDirFromDisplay(gedp, other_dp) == 0,
	"undrawn directory entry is not erased");

    struct directory *kept_dp = db_lookup(gedp->dbip, "kept.s", LOOKUP_QUIET);
    CHECK(kept_dp != RT_DIR_NULL && dl_eraseDirFromDisplay(gedp, kept_dp) == 1 &&
	ged_exec(gedp, 1, who) == BRLCAD_OK &&
	bu_vls_strlen(gedp->ged_result_str) == 0,
	"erasing the last displayed member purges its parent display list");

    const char *make_temp[] = {"make", "temp.s", "sph"};
    const char *draw_temp[] = {"draw", "temp.s"};
    const char *add_temp[] = {"g", "comb.c", "temp.s"};
    CHECK(db_checkpoint(gedp->dbip) == BRLCAD_OK &&
	ged_exec(gedp, 3, make_temp) == BRLCAD_OK &&
	ged_exec(gedp, 2, draw_temp) == BRLCAD_OK &&
	ged_exec(gedp, 3, add_temp) == BRLCAD_OK &&
	ged_exec(gedp, 2, draw_comb) == BRLCAD_OK,
	"checkpointed top-level and nested additions are drawn");

    int add_cb_ret = db_add_changed_clbk(gedp->dbip, &erase_removed_clbk, gedp);
    int revert_ret = db_checkpoint_revert(gedp->dbip);
    int rm_cb_ret = db_rm_changed_clbk(gedp->dbip, &erase_removed_clbk, gedp);
    db_checkpoint_clear(gedp->dbip);
    CHECK(add_cb_ret == 0 && revert_ret == BRLCAD_OK && rm_cb_ret == 1,
	"checkpoint revert runs with DB_CB_REMOVED display callback");

    CHECK(ged_exec(gedp, 1, who) == BRLCAD_OK, "who succeeds after revert");
    bu_vls_trimspace(gedp->ged_result_str);
    CHECK(BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "comb.c"),
	"revert purges top-level temp.s and retains comb.c");

    CHECK(ged_exec(gedp, 2, who_solids) == BRLCAD_OK, "who solids succeeds");
    bu_vls_trimspace(gedp->ged_result_str);
    CHECK(BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "/comb.c/kept.s"),
	"DB_CB_REMOVED erases reverted nested solid while preserving kept path");

    CHECK(ged_exec(gedp, 1, zap) == BRLCAD_OK &&
	ged_exec(gedp, 1, who) == BRLCAD_OK &&
	bu_vls_strlen(gedp->ged_result_str) == 0,
	"Z clears remaining display list cleanly");

    ged_close(gedp);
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
	gedp->dbi_state = new DbiState(gedp);
	gedp->new_cmd_forms = 1;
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

	std::vector<unsigned long long> ids =
	    static_cast<DbiState *>(gedp->dbi_state)->digest_path("sphere.s");
	CHECK(ged_scene_path_state_ids(gedp, gedp->ged_gvp, ids.data(),
	    ids.size(), GED_SCENE_DRAW_DEFAULT) == GED_SCENE_PATH_DRAWN,
	    "indexed query reports the drawn path");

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
	const size_t observer_calls_after_redraw = observer.calls;
	CHECK(observer_calls_after_redraw == 1 + redraw_changed &&
	    (!redraw_changed || observer.kind == GED_SCENE_DELTA_REDRAW),
	    "redraw publishes a delta only when presentation changes");
	const uint64_t revision_after_redraw = ged_scene_revision(gedp);
	redraw_request.paths = paths;
	redraw_request.path_count = 1;
	CHECK(ged_scene_redraw(gedp, &redraw_request, result) ==
	    GED_SCENE_INVALID,
	    "legacy redraw rejects unsupported path filtering");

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
	CHECK(ged_scene_draw(gedp, &draw_request, result) == GED_SCENE_OK &&
	    observer.calls == observer_calls_after_redraw + 1,
	    "removed observer receives no delta");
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

	delete static_cast<DbiState *>(gedp->dbi_state);
	gedp->dbi_state = NULL;
	ged_close(gedp);
    }

    test_dir_erase(path);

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
