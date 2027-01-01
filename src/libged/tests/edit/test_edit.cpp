/*                  T E S T _ E D I T . C P P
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
/** @file test_edit.cpp
 *
 * Comprehensive test suite for the libged `edit` command.
 */

#include "common.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "bu.h"
#include "vmath.h"
#include "raytrace.h"
#include "rt/db_fullpath.h"
#include "rt/geom.h"
#include "rt/edit.h"
#include "rt/primitives/sketch.h"
#include "rt/primitives/pipe.h"
#include "wdb.h"
#include "ged.h"
#include "ged/edit.h"
#include "ged/selection.h"
#include "brep/util.h"

#include "ged/scene.h"
#include "../../ged_private.h"
#include "../../edit/uri.hh"

/* ================================================================== *
 * Shared infrastructure
 * ================================================================== */

static int total_tests  = 0;
static int failed_tests = 0;

/* Numeric tolerance: lenient enough for trig (sin/cos) results. */
#define NEAR_ENOUGH 1e-4

#define CHECK(cond, msg)                                             \
    do {                                                             \
        ++total_tests;                                               \
        if (!(cond)) {                                               \
            ++failed_tests;                                          \
            bu_log("FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);  \
        } else {                                                     \
            bu_log("PASS: %s\n", msg);                               \
        }                                                            \
    } while (0)

struct edit_session_observer {
    std::vector<enum ged_edit_session_event_kind> kinds;
    std::vector<uint64_t> revisions;
    std::vector<int> commands;
    std::vector<std::string> paths;
    std::vector<std::string> replacement_paths;
    std::vector<enum ged_edit_session_invalidation_reason> invalidation_reasons;
    ged_edit_observer_token remove_token = 0;
    int remove_result = 0;
};


struct reentrant_edit_observer {
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    int updates = 0;
    enum ged_edit_status cancel_status = GED_EDIT_ERROR;
};

static enum ged_edit_status
find_object_session(struct ged *gedp, const char *path,
	ged_edit_session_ref *session)
{
    size_t count = 0;
    enum ged_edit_status status = ged_edit_sessions_get(gedp, path,
	GED_EDIT_TARGET_OBJECT, session, 1, &count);
    if (status != GED_EDIT_OK)
	return status;
    if (!count)
	return GED_EDIT_NOT_FOUND;
    return count == 1 ? GED_EDIT_OK : GED_EDIT_CONFLICT;
}

static enum ged_edit_status
find_occurrence_session(struct ged *gedp, const char *path,
	ged_edit_session_ref *session)
{
    size_t count = 0;
    enum ged_edit_status status = ged_edit_sessions_get(gedp, path,
	GED_EDIT_TARGET_OCCURRENCE, session, 1, &count);
    if (status != GED_EDIT_OK)
	return status;
    if (!count)
	return GED_EDIT_NOT_FOUND;
    return count == 1 ? GED_EDIT_OK : GED_EDIT_CONFLICT;
}

static void
edit_session_cb(struct ged *gedp,
	const struct ged_edit_session_event *event, void *client_data)
{
    struct edit_session_observer *observer =
	(struct edit_session_observer *)client_data;
    if (!observer || !event)
	return;
    observer->kinds.push_back(event->kind);
    observer->revisions.push_back(event->revision);
    observer->commands.push_back(event->command_id);
    observer->paths.emplace_back(event->path ? event->path : "");
    observer->replacement_paths.emplace_back(event->replacement_path ?
	event->replacement_path : "");
    observer->invalidation_reasons.push_back(event->invalidation_reason);
    if (observer->remove_token) {
	observer->remove_result = ged_edit_observer_remove(gedp,
	    observer->remove_token);
	observer->remove_token = 0;
    }
}


static void
reentrant_edit_cancel_cb(struct ged *gedp,
	const struct ged_edit_session_event *event, void *client_data)
{
    struct reentrant_edit_observer *observer =
	(struct reentrant_edit_observer *)client_data;
    if (!observer || !event || event->kind != GED_EDIT_SESSION_UPDATE ||
	event->session.owner != observer->session.owner ||
	event->session.id != observer->session.id ||
	event->session.generation != observer->session.generation)
	return;
    observer->updates++;
    observer->cancel_status = ged_edit_session_cancel(gedp,
	observer->session);
}


/* ------------------------------------------------------------------ *
 * Shared helper: read rt_ell_internal for an ell or sphere by name.
 * ------------------------------------------------------------------ */
static int
read_ell(struct ged *gedp, const char *name, struct rt_ell_internal *out)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
        return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
        return BRLCAD_ERROR;

    if (intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_ELL) {
        rt_db_free_internal(&intern);
        return BRLCAD_ERROR;
    }

    *out = *(struct rt_ell_internal *)intern.idb_ptr;
    intern.idb_ptr = NULL;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

static int
read_hrt(struct ged *gedp, const char *name, struct rt_hrt_internal *out)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
        return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
        return BRLCAD_ERROR;

    if (intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_HRT) {
        rt_db_free_internal(&intern);
        return BRLCAD_ERROR;
    }

    *out = *(struct rt_hrt_internal *)intern.idb_ptr;
    intern.idb_ptr = NULL;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

static int
read_conic_semiaxes(struct ged *gedp, const char *name,
	fastf_t *major, fastf_t *minor)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    int id = rt_db_get_internal(&intern, dp, gedp->dbip, NULL);
    if (id == ID_EPA) {
	struct rt_epa_internal *epa = (struct rt_epa_internal *)intern.idb_ptr;
	*major = epa->epa_r1;
	*minor = epa->epa_r2;
    } else if (id == ID_EHY) {
	struct rt_ehy_internal *ehy = (struct rt_ehy_internal *)intern.idb_ptr;
	*major = ehy->ehy_r1;
	*minor = ehy->ehy_r2;
    } else {
	if (id > 0)
	    rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}


/* ------------------------------------------------------------------ *
 * Shared helper: open a fixture database with semantic scene state.
 * ------------------------------------------------------------------ */
static struct ged *
open_fixture(const char *path)
{
    struct ged *gedp = ged_open("db", path, 1);
    if (!gedp)
        return NULL;
    ged_scene_initialize(gedp);
    return gedp;
}


/* ------------------------------------------------------------------ *
 * Shared helper: open a fixture database WITHOUT DbiState.
 * ------------------------------------------------------------------ */
static struct ged *
open_fixture_no_dbistate(const char *path)
{
    struct ged *gedp = ged_open("db", path, 1);
    if (!gedp)
        return NULL;
    return gedp;
}


/* ------------------------------------------------------------------ *
 * Shared helper: allocate a fresh writable temp-file path.
 * The caller must bu_vls_free(v) when done.
 * ------------------------------------------------------------------ */
static int
make_temp_path(struct bu_vls *v)
{
    char tmpname[MAXPATHLEN] = {0};
    FILE *fp = bu_temp_file(tmpname, MAXPATHLEN);
    if (!fp)
        return BRLCAD_ERROR;
    fclose(fp);
    bu_vls_sprintf(v, "%s", tmpname);
    return BRLCAD_OK;
}


/* ================================================================== *
 * Section 0 — Infrastructure smoke tests
 * ================================================================== */

/**
 * Phase 0 fixture: one representative primitive of each type that has
 * a non-NULL ft_edit_desc(), plus arb8 and sph for generic tests.
 */
static int
create_p0_fixture(const char *dbpath)
{
    struct rt_wdb *wdbp = wdb_fopen(dbpath);
    if (!wdbp) {
        bu_log("ERROR: unable to create fixture database %s\n", dbpath);
        return BRLCAD_ERROR;
    }

    /* --- tor (torus) ------------------------------------------------ */
    point_t tor_V  = {0, 0, 0};
    vect_t  tor_H  = {0, 0, 1};
    if (mk_tor(wdbp, "tor.s", tor_V, tor_H, 10.0, 3.0) != 0) {
        bu_log("mk_tor failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }
    if (mk_tor(wdbp, "tor", tor_V, tor_H, 8.0, 2.0) != 0) {
        bu_log("mk_tor (tor) failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- tgc (truncated general cone) ------------------------------- */
    point_t tgc_V  = {20, 0, 0};
    vect_t  tgc_H  = {0, 0, 10};
    vect_t  tgc_A  = {5, 0, 0};
    vect_t  tgc_B  = {0, 5, 0};
    vect_t  tgc_C  = {4, 0, 0};
    vect_t  tgc_D  = {0, 4, 0};
    if (mk_tgc(wdbp, "tgc.s", tgc_V, tgc_H, tgc_A, tgc_B, tgc_C, tgc_D) != 0) {
        bu_log("mk_tgc failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- ell (ellipsoid) -------------------------------------------- */
    point_t ell_V  = {40, 0, 0};
    vect_t  ell_A  = {8, 0, 0};
    vect_t  ell_B  = {0, 5, 0};
    vect_t  ell_C  = {0, 0, 3};
    if (mk_ell(wdbp, "ell.s", ell_V, ell_A, ell_B, ell_C) != 0) {
        bu_log("mk_ell failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- sph (sphere — ell alias) ----------------------------------- */
    point_t sph_V  = {60, 0, 0};
    if (mk_sph(wdbp, "sph.s", sph_V, 6.0) != 0) {
        bu_log("mk_sph failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- arb8 (box) ------------------------------------------------- */
    fastf_t arb8_pts[8*3] = {
        -5, -5, -5,   5, -5, -5,   5,  5, -5,  -5,  5, -5,
        -5, -5,  5,   5, -5,  5,   5,  5,  5,  -5,  5,  5
    };
    {   /* offset by 80 in x */
        for (int k = 0; k < 8; k++) arb8_pts[k*3] += 80.0;
    }
    if (mk_arb8(wdbp, "arb8.s", arb8_pts) != 0) {
        bu_log("mk_arb8 failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- rpc (right parabolic cylinder) ----------------------------- */
    point_t rpc_V  = {0, 20, 0};
    vect_t  rpc_H  = {0, 0, 10};
    vect_t  rpc_B  = {5, 0, 0};
    if (mk_rpc(wdbp, "rpc.s", rpc_V, rpc_H, rpc_B, 4.0) != 0) {
        bu_log("mk_rpc failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- rhc (right hyperbolic cylinder) ---------------------------- */
    point_t rhc_V  = {20, 20, 0};
    vect_t  rhc_H  = {0, 0, 10};
    vect_t  rhc_B  = {5, 0, 0};
    if (mk_rhc(wdbp, "rhc.s", rhc_V, rhc_H, rhc_B, 4.0, 2.0) != 0) {
        bu_log("mk_rhc failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- epa (elliptical paraboloid) -------------------------------- */
    point_t epa_V  = {40, 20, 0};
    vect_t  epa_H  = {0, 0, 10};
    vect_t  epa_A  = {1, 0, 0};   /* must be a unit vector (breadth dir) */
    if (mk_epa(wdbp, "epa.s", epa_V, epa_H, epa_A, 5.0, 4.0) != 0) {
        bu_log("mk_epa failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- ehy (elliptical hyperboloid) ------------------------------- */
    point_t ehy_V  = {60, 20, 0};
    vect_t  ehy_H  = {0, 0, 10};
    vect_t  ehy_A  = {1, 0, 0};   /* must be a unit vector (breadth dir) */
    if (mk_ehy(wdbp, "ehy.s", ehy_V, ehy_H, ehy_A, 4.0, 2.0, 1.0) != 0) {
        bu_log("mk_ehy failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- eto (elliptical torus) ------------------------------------- */
    point_t eto_V  = {0, 40, 0};
    vect_t  eto_N  = {0, 0, 1};
    vect_t  eto_C  = {8, 0, 2};
    if (mk_eto(wdbp, "eto.s", eto_V, eto_N, eto_C, 12.0, 3.0) != 0) {
        bu_log("mk_eto failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- hyp (hyperboloid of one sheet) ----------------------------- */
    point_t hyp_Vi  = {20, 40, 0};
    vect_t  hyp_H  = {0, 0, 10};
    vect_t  hyp_A  = {5, 0, 0};
    if (mk_hyp(wdbp, "hyp.s", hyp_Vi, hyp_H, hyp_A, 4.0, 0.4) != 0) {
        bu_log("mk_hyp failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- part (particle) ------------------------------------------- */
    point_t part_V  = {40, 40, 0};
    vect_t  part_H  = {0, 0, 8};
    if (mk_particle(wdbp, "part.s", part_V, part_H, 5.0, 3.0) != 0) {
        bu_log("mk_particle failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- superell (super-ellipsoid) --------------------------------- */
    point_t sel_V  = {60, 40, 0};
    vect_t  sel_A  = {7, 0, 0};
    vect_t  sel_B  = {0, 5, 0};
    vect_t  sel_C  = {0, 0, 3};
    /* mk_superell takes (fp, name, center, a, b, c, n, e) */
    {
        struct rt_db_internal intern;
        RT_DB_INTERNAL_INIT(&intern);
        struct rt_superell_internal *sei;
        BU_ALLOC(sei, struct rt_superell_internal);
        sei->magic = RT_SUPERELL_INTERNAL_MAGIC;
        VMOVE(sei->v, sel_V);
        VMOVE(sei->a, sel_A);
        VMOVE(sei->b, sel_B);
        VMOVE(sei->c, sel_C);
        sei->n = 2.0;
        sei->e = 2.0;
        intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
        intern.idb_type = ID_SUPERELL;
        intern.idb_meth = &OBJ[ID_SUPERELL];
        intern.idb_ptr = sei;
        if (wdb_put_internal(wdbp, "superell.s", &intern, 1.0) < 0) {
            bu_log("wdb_put_internal(superell) failed\n");
            rt_db_free_internal(&intern);
            db_close(wdbp->dbip);
            return BRLCAD_ERROR;
        }
        rt_db_free_internal(&intern);
    }

    /* --- cline (cylinder/line element) ------------------------------ */
    point_t cl_V   = {80, 40, 0};
    vect_t  cl_H   = {0, 0, 15};
    if (mk_cline(wdbp, "cline.s", cl_V, cl_H, 2.0, 0.2) != 0) {
        bu_log("mk_cline failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    /* --- hrt (heart) ----------------------------------------------- */
    point_t hrt_V = {100, 20, 0};
    vect_t hrt_X = {4, 0, 0};
    vect_t hrt_Y = {0, 5, 0};
    vect_t hrt_Z = {0, 0, 6};
    if (mk_hrt(wdbp, "hrt.s", hrt_V, hrt_X, hrt_Y, hrt_Z, 2.0) != 0) {
        bu_log("mk_hrt failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    db_close(wdbp->dbip);
    return BRLCAD_OK;
}


/* ------------------------------------------------------------------ *
 * Section 0 test functions
 * ------------------------------------------------------------------ */

static void
test_p0_cmd_exists(void)
{
    CHECK(ged_cmd_exists("edit"), "edit command is registered");
}

static void
test_p0_noargs(struct ged *gedp)
{
    const char *argv[] = {"edit", NULL};
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 1, argv);
    (void)ret;
    CHECK(1, "edit with no args does not crash");
}

static void
test_p0_bad_geom(struct ged *gedp)
{
    const char *argv[] = {"edit", "nonexistent_object_xyzzy", NULL};
    bu_vls_trunc(gedp->ged_result_str, 0);
    ged_exec(gedp, 2, argv);
    CHECK(1, "edit with nonexistent geometry does not crash");
}

static void
test_p0_fixture_objects_exist(struct ged *gedp)
{
    static const char *names[] = {
        "tor.s", "tgc.s", "ell.s", "sph.s", "arb8.s",
        "rpc.s", "rhc.s", "epa.s", "ehy.s", "eto.s",
        "hyp.s", "part.s", "superell.s", "cline.s", "hrt.s",
        NULL
    };
    for (int i = 0; names[i] != NULL; i++) {
        struct directory *dp = db_lookup(gedp->dbip, names[i], LOOKUP_QUIET);
        std::string msg = std::string("fixture object exists: ") + names[i];
        CHECK(dp != RT_DIR_NULL, msg.c_str());
    }
}

static void
test_p0_obj_nosubcmd(struct ged *gedp)
{
    const char *argv[] = {"edit", "tor.s", NULL};
    bu_vls_trunc(gedp->ged_result_str, 0);
    ged_exec(gedp, 2, argv);
    CHECK(1, "edit <obj> with no subcommand does not crash");
}

static void
test_p0_perturb(struct ged *gedp)
{
    const char *argv[] = {"edit", "tor.s", "perturb", "0.1", NULL};
    bu_vls_trunc(gedp->ged_result_str, 0);
    ged_exec(gedp, 4, argv);
    CHECK(1, "edit tor.s perturb does not crash");
}

static void
test_p0_hrt_descriptor_ops(struct ged *gedp)
{
    struct rt_hrt_internal h = {};

    {
        const char *av[] = {"edit", "hrt", "--list-ops", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 3, av);
        CHECK(ret == BRLCAD_OK, "edit hrt --list-ops returns OK");
        CHECK(std::strstr(bu_vls_cstr(gedp->ged_result_str), "set_center") != NULL,
              "edit hrt --list-ops lists set_center");
        CHECK(std::strstr(bu_vls_cstr(gedp->ged_result_str), "set_cusp_distance") != NULL,
              "edit hrt --list-ops lists set_cusp_distance");
    }

    {
        const char *av[] = {"edit", "hrt.s", "set_center", "1", "2", "3", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 6, av);
        CHECK(ret == BRLCAD_OK, "edit hrt.s set_center 1 2 3 returns OK");
        CHECK(read_hrt(gedp, "hrt.s", &h) == BRLCAD_OK, "read hrt.s after set_center succeeds");
        CHECK(NEAR_EQUAL(h.v[X], 1.0, NEAR_ENOUGH), "hrt.s V.x == 1 after set_center");
        CHECK(NEAR_EQUAL(h.v[Y], 2.0, NEAR_ENOUGH), "hrt.s V.y == 2 after set_center");
        CHECK(NEAR_EQUAL(h.v[Z], 3.0, NEAR_ENOUGH), "hrt.s V.z == 3 after set_center");
    }

    {
        const char *av[] = {"edit", "hrt.s", "set_x_direction", "2", "0", "0", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 6, av);
        CHECK(ret == BRLCAD_OK && read_hrt(gedp, "hrt.s", &h) == BRLCAD_OK &&
	      NEAR_EQUAL(h.xdir[X], 2.0, NEAR_ENOUGH),
	      "edit hrt.s set_x_direction persists an orthogonal axis");
    }

    {
        const char *av[] = {"edit", "hrt.s", "set_y_direction", "0", "3", "0", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 6, av);
        CHECK(ret == BRLCAD_OK && read_hrt(gedp, "hrt.s", &h) == BRLCAD_OK &&
	      NEAR_EQUAL(h.ydir[Y], 3.0, NEAR_ENOUGH),
	      "edit hrt.s set_y_direction persists an orthogonal axis");
    }

    {
        const char *av[] = {"edit", "hrt.s", "set_z_direction", "0", "0", "1", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 6, av);
        CHECK(ret == BRLCAD_OK, "edit hrt.s set_z_direction 0 0 1 returns OK");
    }

    {
        const char *av[] = {"edit", "hrt.s", "set_cusp_distance", "2.5", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 4, av);
        CHECK(ret == BRLCAD_OK, "edit hrt.s set_cusp_distance 2.5 returns OK");
        CHECK(read_hrt(gedp, "hrt.s", &h) == BRLCAD_OK, "read hrt.s after set_d succeeds");
        CHECK(NEAR_EQUAL(h.d, 2.5, NEAR_ENOUGH), "hrt.s d == 2.5 after set_d");
    }

    {
        const char *av[] = {"edit", "hrt.s", "set_x_direction", "1", "1", "0", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 6, av);
        CHECK(ret == BRLCAD_ERROR &&
	      read_hrt(gedp, "hrt.s", &h) == BRLCAD_OK &&
	      NEAR_EQUAL(h.xdir[X], 2.0, NEAR_ENOUGH),
	      "edit hrt.s rejects a non-orthogonal axis without changing it");
    }

    {
        const char *av[] = {"edit", "hrt.s", "set_d", "0", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 4, av);
        CHECK(ret == BRLCAD_ERROR, "edit hrt.s set_d 0 returns error");
    }
}

static void
test_p0_typed_apply_rejection(struct ged *gedp)
{
    const int hrt_x_direction_command = 43002;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "hrt.s", GED_EDIT_TARGET_OBJECT, &session) == GED_EDIT_OK,
	"typed rejection test begins an HRT session");

    struct ged_edit_session_info before_info = {};
    struct rt_edit_cmd_values before_values;
    CHECK(ged_edit_session_info_get(gedp, session, &before_info) == GED_EDIT_OK,
	"typed rejection test reads initial session state");
    CHECK(ged_edit_session_command_values_get(gedp, session,
	hrt_x_direction_command, &before_values) == GED_EDIT_OK,
	"typed rejection test reads the initial HRT direction");

    fastf_t invalid_direction[] = {1.0, 1.0, 0.0};
    struct ged_edit_command_input input = {};
    input.command_id = hrt_x_direction_command;
    input.values = invalid_direction;
    input.value_count = 3;
    CHECK(ged_edit_session_apply(gedp, session, &input) ==
	GED_EDIT_REJECTED, "typed apply distinguishes semantic rejection");

    struct ged_edit_session_info after_info = {};
    struct rt_edit_cmd_values after_values;
    CHECK(ged_edit_session_info_get(gedp, session, &after_info) == GED_EDIT_OK &&
	after_info.revision == before_info.revision &&
	after_info.dirty == before_info.dirty,
	"rejected typed apply changes no session metadata");
    CHECK(ged_edit_session_command_values_get(gedp, session,
	hrt_x_direction_command, &after_values) == GED_EDIT_OK &&
	VNEAR_EQUAL(before_values.values, after_values.values, NEAR_ENOUGH),
	"rejected typed apply leaves intermediate geometry unchanged");
    CHECK(ged_edit_session_cancel(gedp, session) == GED_EDIT_OK,
	"typed rejection test cancels its session");
}

static void
test_p0_conic_semiaxis_errors(struct ged *gedp)
{
    const struct {
	const char *name;
	const char *operation;
	const char *value;
	const char *message;
    } cases[] = {
	{"epa.s", "r1", "1", "EPA rejects a semi-major axis below the semi-minor axis"},
	{"epa.s", "r2", "10", "EPA rejects a semi-minor axis above the semi-major axis"},
	{"ehy.s", "r1", "1", "EHY rejects a semi-major axis below the semi-minor axis"},
	{"ehy.s", "r2", "10", "EHY rejects a semi-minor axis above the semi-major axis"}
    };

    for (const auto &c : cases) {
	fastf_t before_major = 0.0, before_minor = 0.0;
	fastf_t after_major = 0.0, after_minor = 0.0;
	int have_before = read_conic_semiaxes(gedp, c.name,
		&before_major, &before_minor);
	const char *argv[] = {"edit", c.name, c.operation, c.value, NULL};
	int ret = ged_exec(gedp, 4, argv);
	int have_after = read_conic_semiaxes(gedp, c.name,
		&after_major, &after_minor);
	CHECK(have_before == BRLCAD_OK && ret == BRLCAD_ERROR &&
	      have_after == BRLCAD_OK &&
	      NEAR_EQUAL(before_major, after_major, NEAR_ENOUGH) &&
	      NEAR_EQUAL(before_minor, after_minor, NEAR_ENOUGH), c.message);
    }
}

static void
test_p0_obj_help_descriptor_ops(struct ged *gedp)
{
    {
        const char *av[] = {"edit", "tor.s", "-h", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 3, av);
        CHECK(ret == BRLCAD_OK, "edit tor.s -h returns OK");
        CHECK(std::strstr(bu_vls_cstr(gedp->ged_result_str), "Torus") != NULL,
              "edit tor.s -h prints Torus descriptor help");
    }

    {
        const char *av[] = {"edit", "hrt.s", "-h", NULL};
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 3, av);
        CHECK(ret == BRLCAD_OK, "edit hrt.s -h returns OK");
        CHECK(std::strstr(bu_vls_cstr(gedp->ged_result_str), "Heart") != NULL,
              "edit hrt.s -h prints Heart descriptor help");
    }
}

static void
test_p0_desc_coverage(void)
{
    static const int typed_prims[] = {
        ID_TOR, ID_TGC, ID_ELL,
        ID_ARB8,
        ID_HRT,
        ID_ARS, ID_BSPLINE, ID_NMG,
        ID_EBM, ID_VOL, ID_PIPE, ID_PARTICLE,
        ID_RPC, ID_RHC, ID_EPA, ID_EHY, ID_ETO,
        ID_DSP, ID_CLINE, ID_COMBINATION, ID_SKETCH,
        ID_SUPERELL, ID_HYP, ID_EXTRUDE,
        -1
    };
    for (int i = 0; typed_prims[i] >= 0; i++) {
        struct bu_vls out = BU_VLS_INIT_ZERO;
        int ret = rt_edit_type_to_json(&out, typed_prims[i]);
        std::string msg = std::string("rt_edit_type_to_json succeeds for prim id ")
            + std::to_string(typed_prims[i]);
        CHECK(ret == BRLCAD_OK && bu_vls_strlen(&out) > 0, msg.c_str());
        bu_vls_free(&out);
    }
}

static void
test_p0_no_desc_returns_error(void)
{
    static const int no_desc[] = {
	ID_NULL,
        -1
    };
    for (int i = 0; no_desc[i] >= 0; i++) {
        struct bu_vls out = BU_VLS_INIT_ZERO;
        int ret = rt_edit_type_to_json(&out, no_desc[i]);
        std::string msg = std::string("rt_edit_type_to_json returns error for undescribed prim id ")
            + std::to_string(no_desc[i]);
        bool acceptable = (ret != BRLCAD_OK) || (bu_vls_strlen(&out) == 0);
        CHECK(acceptable, msg.c_str());
        bu_vls_free(&out);
    }
}


/* ================================================================== *
 * Section 1 — Parser, selection, conflict arbiter, edit buffer
 * ================================================================== */

static int
create_p1_fixture(const char *path)
{
    struct rt_wdb *wdbp = wdb_fopen(path);
    if (!wdbp)
        return BRLCAD_ERROR;

    point_t v  = VINIT_ZERO;
    vect_t  h  = {0, 0, 1};
    if (mk_tor(wdbp, "tor.s", v, h, 4.0, 1.0) != 0) { wdb_close(wdbp); return BRLCAD_ERROR; }

    point_t sp = {10, 0, 0};
    if (mk_sph(wdbp, "sph.s", sp, 2.0) != 0) { wdb_close(wdbp); return BRLCAD_ERROR; }

    fastf_t arb_vertices[] = {
	0.0, 0.0, 0.0, 1.0, 0.0, 0.0,
	1.0, 1.0, 0.0, 0.0, 1.0, 0.0,
	0.0, 0.0, 1.0, 1.0, 0.0, 1.0,
	1.0, 1.0, 1.0, 0.0, 1.0, 1.0
    };
    if (mk_arb8(wdbp, "arb8.s", arb_vertices) != 0) {
	wdb_close(wdbp);
	return BRLCAD_ERROR;
    }

    fastf_t bot_vertices[] = {
	0.0, 0.0, 0.0,
	1.0, 0.0, 0.0,
	0.0, 1.0, 0.0,
	0.0, 0.0, 1.0
    };
    int bot_faces[] = {
	0, 1, 2,
	0, 1, 3,
	0, 2, 3,
	1, 2, 3
    };
    if (mk_bot(wdbp, "bot.s", RT_BOT_SOLID, RT_BOT_CCW, 0, 4, 4,
	    bot_vertices, bot_faces, NULL, NULL) != 0) {
	wdb_close(wdbp);
	return BRLCAD_ERROR;
    }

    struct wmember wm;
    BU_LIST_INIT(&wm.l);
    mk_addmember("tor.s", &wm.l, NULL, WMOP_UNION);
    if (mk_lcomb(wdbp, "group.c", &wm, 0, NULL, NULL, NULL, 0) != 0) {
        wdb_close(wdbp);
        return BRLCAD_ERROR;
    }

    BU_LIST_INIT(&wm.l);
    mk_addmember("tor.s", &wm.l, NULL, WMOP_UNION);
    if (mk_lcomb(wdbp, "group2.c", &wm, 0, NULL, NULL, NULL, 0) != 0) {
	wdb_close(wdbp);
	return BRLCAD_ERROR;
    }

    mat_t first_matrix = MAT_INIT_IDN;
    mat_t second_matrix = MAT_INIT_IDN;
    MAT_DELTAS(first_matrix, 10.0, 0.0, 0.0);
    MAT_DELTAS(second_matrix, 20.0, 0.0, 0.0);
    BU_LIST_INIT(&wm.l);
    mk_addmember("tor.s", &wm.l, first_matrix, WMOP_UNION);
    mk_addmember("tor.s", &wm.l, second_matrix, WMOP_UNION);
    mk_addmember("tor.s", &wm.l, first_matrix, WMOP_UNION);
    if (mk_lcomb(wdbp, "duplicates.c", &wm, 0, NULL, NULL, NULL, 0) != 0) {
	wdb_close(wdbp);
	return BRLCAD_ERROR;
    }

    mat_t outer_matrix;
    bn_mat_angles(outer_matrix, 0.0, 0.0, 90.0);
    BU_LIST_INIT(&wm.l);
    mk_addmember("duplicates.c", &wm.l, outer_matrix, WMOP_UNION);
    if (mk_lcomb(wdbp, "outer.c", &wm, 0, NULL, NULL, NULL, 0) != 0) {
	wdb_close(wdbp);
	return BRLCAD_ERROR;
    }

    wdb_close(wdbp);
    return BRLCAD_OK;
}

static void
test_p1_noargs(struct ged *gedp)
{
    const char *av[] = { "edit", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 1, av);
    CHECK(ret == BRLCAD_OK, "edit (no args) returns OK (prints help)");
}

static void
test_p1_bad_geom(struct ged *gedp)
{
    const char *av[] = { "edit", "nonexistent_object_xyz", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 2, av);
    CHECK(ret == BRLCAD_ERROR, "edit <nonexistent_object> returns error");
}

static void
test_p1_obj_nosubcmd(struct ged *gedp)
{
    const char *av[] = { "edit", "tor.s", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 2, av);
    CHECK(ret == BRLCAD_ERROR, "edit tor.s (no subcommand) returns error");
    CHECK(bu_vls_strlen(gedp->ged_result_str) > 0,
          "edit tor.s (no subcommand) prints a message");
}

static void
test_p1_help_flag(struct ged *gedp)
{
    const char *av[] = { "edit", "-h", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 2, av);
    CHECK(ret == BRLCAD_OK, "edit -h returns OK");
    CHECK(std::strstr(bu_vls_cstr(gedp->ged_result_str), "--list-all-prim-ops") != NULL,
          "edit -h mentions --list-all-prim-ops");
}

static void
test_p1_uri_fragment(void)
{
    std::string raw = "tor.s#V1";
    bool has_fragment = false;
    std::string fragment_val;
    try {
        uri obj_uri(std::string("g:") + raw);
        fragment_val = obj_uri.get_fragment();
        has_fragment = !fragment_val.empty();
    } catch (...) {}
    CHECK(has_fragment,         "URI fragment 'V1' is parsed from 'tor.s#V1'");
    CHECK(fragment_val == "V1", "URI fragment value is 'V1'");
}

static void
test_p1_uri_query(void)
{
    std::string raw = "tor.s?V*";
    bool has_query = false;
    std::string query_val;
    try {
        uri obj_uri(std::string("g:") + raw);
        query_val = obj_uri.get_query();
        has_query = !query_val.empty();
    } catch (...) {}
    CHECK(has_query,          "URI query 'V*' is parsed from 'tor.s?V*'");
    CHECK(query_val == "V*",  "URI query value is 'V*'");
}

static void
test_p1_batch_marker(struct ged *gedp)
{
    const char *av[] = { "edit", ".", "perturb", "0.1", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 4, av);
    CHECK(ret == BRLCAD_ERROR,
          "edit . perturb (no selection) returns error");
}

static void
test_p1_selection_fallback(struct ged *gedp)
{
    if (!ged_selection_select_path(gedp, NULL, "tor.s", 0)) {
	CHECK(0, "Could not select tor.s in the default selection set");
	return;
    }

    const char *av[] = { "edit", "perturb", "0.0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 3, av);
    CHECK(ret == BRLCAD_OK,
          "edit perturb 0.0 (via selection fallback) returns OK");
    (void)ged_selection_deselect_path(gedp, NULL, "tor.s", 0);
}

static void
test_p1_no_geom_no_sel(struct ged *gedp)
{
    (void)ged_selection_clear(gedp, NULL);

    const char *av[] = { "edit", "perturb", "0.1", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 3, av);
    CHECK(ret == BRLCAD_ERROR,
          "edit perturb (no geom, no selection) returns error");
}

static void
test_p1_conflict_arbiter(struct ged *gedp)
{
    if (!ged_selection_select_path(gedp, NULL, "tor.s", 0)) {
	CHECK(0, "Could not select tor.s in the default selection set");
	return;
    }

    const char *av[] = { "edit", "tor.s", "perturb", "0.1", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 4, av);
    CHECK(ret == BRLCAD_ERROR,
          "edit tor.s perturb (selection conflict, no flag) returns error");
    bool has_conflict_msg =
        (bu_vls_strlen(gedp->ged_result_str) > 0) &&
        (strstr(bu_vls_cstr(gedp->ged_result_str), "Conflict") != NULL ||
         strstr(bu_vls_cstr(gedp->ged_result_str), "conflict") != NULL);
    CHECK(has_conflict_msg,
          "edit tor.s perturb (selection conflict) prints conflict message");
    (void)ged_selection_deselect_path(gedp, NULL, "tor.s", 0);
}

static void
test_p1_flag_S(struct ged *gedp)
{
    if (!ged_selection_select_path(gedp, NULL, "tor.s", 0)) {
	CHECK(0, "Could not select tor.s in the default selection set");
	return;
    }

    const char *av[] = { "edit", "-S", "sph.s", "perturb", "0.0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 5, av);
    CHECK(ret == BRLCAD_OK,
          "edit -S sph.s perturb 0.0 (uses selection tor.s, not sph.s) returns OK");
    (void)ged_selection_deselect_path(gedp, NULL, "tor.s", 0);
}

static void
test_p1_flag_f(struct ged *gedp)
{
    if (!ged_selection_select_path(gedp, NULL, "tor.s", 0)) {
	CHECK(0, "Could not select tor.s in the default selection set");
	return;
    }

    const char *av[] = { "edit", "-f", "tor.s", "perturb", "0.0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 5, av);
    CHECK(ret == BRLCAD_OK,
          "edit -f tor.s perturb 0.0 (force, bypasses conflict) returns OK");
    (void)ged_selection_deselect_path(gedp, NULL, "tor.s", 0);
}


static int
read_tor(struct ged *gedp, const char *name, struct rt_tor_internal *out);


static void
test_p1_option_named_object(struct ged *gedp)
{
    const char *name = "-i";
    int type = ID_SPH;
    struct directory *option_name = db_diradd(gedp->dbip, name,
	RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, &type);
    CHECK(option_name != RT_DIR_NULL, "create a directory entry named -i");
    if (option_name == RT_DIR_NULL)
	return;

    const char *edit[] = {"edit", "-i", "tor.s", "translate", "-r", "1", "0", "0"};
    CHECK(ged_exec(gedp, 8, edit) == BRLCAD_OK,
	"edit parses -i as an option even when it names an object");
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    if (find_object_session(gedp, "tor.s", &session) == GED_EDIT_OK)
	CHECK(ged_edit_session_cancel(gedp, session) == GED_EDIT_OK,
	    "cancel the intermediate edit");
    else
	CHECK(0, "edit -i opens an intermediate session for the torus");
    CHECK(db_dirdelete(gedp->dbip, option_name) == 0,
	"remove the option-named directory entry");
}


static void
test_p1_flag_F(struct ged *gedp)
{
    struct rt_tor_internal baseline = {};
    CHECK(read_tor(gedp, "tor.s", &baseline) == BRLCAD_OK,
	"-F test reads committed torus geometry");

    const char *intermediate[] = {
	"edit", "-i", "tor.s", "translate", "-r", "10", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 8, intermediate) == BRLCAD_OK,
	"-F test creates translated intermediate state");
    ged_edit_session_ref abandoned = GED_EDIT_SESSION_REF_NULL;
    CHECK(find_object_session(gedp, "tor.s", &abandoned) == GED_EDIT_OK,
	"-F test finds the command-selected intermediate session");

    const char *abandon[] = {
	"edit", "-F", "tor.s", "translate", "-r", "1", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 8, abandon) == BRLCAD_OK,
	"edit -F abandons intermediate state and applies from disk");
    struct ged_edit_session_info info = {};
    CHECK(ged_edit_session_info_get(gedp, abandoned, &info) == GED_EDIT_STALE,
	"edit -F closes the abandoned command-selected session");
    struct rt_tor_internal translated = {};
    point_t expected;
    VSET(expected, baseline.v[X] + 1.0, baseline.v[Y], baseline.v[Z]);
    CHECK(read_tor(gedp, "tor.s", &translated) == BRLCAD_OK &&
	VNEAR_EQUAL(translated.v, expected, NEAR_ENOUGH),
	"edit -F ignores the discarded intermediate translation");

    const char *restore[] = {
	"edit", "tor.s", "translate", "-r", "-1", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 7, restore) == BRLCAD_OK,
	"-F test restores its committed fixture geometry");
}

static void
test_p1_buf_get_missing(struct ged *gedp)
{
    struct db_full_path dfp;
    db_full_path_init(&dfp);
    db_string_to_path(&dfp, gedp->dbip, "tor.s");

    struct rt_edit *s = ged_edit_buf_get(gedp, &dfp);
    CHECK(s == NULL, "ged_edit_buf_get returns NULL for absent entry");
    db_free_full_path(&dfp);
}

static void
test_p1_buf_set_get(struct ged *gedp)
{
    struct bn_tol tol = BN_TOL_INIT_ZERO;
    BN_TOL_INIT_SET_TOL(&tol);
    struct db_full_path dfp;
    db_full_path_init(&dfp);
    if (db_string_to_path(&dfp, gedp->dbip, "tor.s") < 0) {
        CHECK(0, "db_string_to_path for tor.s failed unexpectedly");
        return;
    }
    struct rt_edit *s = rt_edit_create(&dfp, gedp->dbip, &tol, NULL);
    if (!s) { CHECK(0, "rt_edit_create failed for tor.s"); db_free_full_path(&dfp); return; }

    ged_edit_buf_set(gedp, &dfp, s);
    struct rt_edit *got = ged_edit_buf_get(gedp, &dfp);
    CHECK(got == s, "ged_edit_buf_get returns the stored rt_edit * after set");

    ged_edit_buf_abandon(gedp, &dfp);
    db_free_full_path(&dfp);
}

static void
test_p1_buf_abandon(struct ged *gedp)
{
    struct bn_tol tol = BN_TOL_INIT_ZERO;
    BN_TOL_INIT_SET_TOL(&tol);
    struct db_full_path dfp;
    db_full_path_init(&dfp);
    if (db_string_to_path(&dfp, gedp->dbip, "sph.s") < 0) {
        CHECK(0, "db_string_to_path for sph.s failed unexpectedly");
        return;
    }
    struct rt_edit *s = rt_edit_create(&dfp, gedp->dbip, &tol, NULL);
    if (!s) { CHECK(0, "rt_edit_create failed for sph.s"); db_free_full_path(&dfp); return; }

    ged_edit_buf_set(gedp, &dfp, s);
    ged_edit_buf_abandon(gedp, &dfp);
    struct rt_edit *got = ged_edit_buf_get(gedp, &dfp);
    CHECK(got == NULL, "ged_edit_buf_get returns NULL after abandon");
    db_free_full_path(&dfp);
}

static void
test_p1_buf_flush(struct ged *gedp)
{
    struct bn_tol tol = BN_TOL_INIT_ZERO;
    BN_TOL_INIT_SET_TOL(&tol);
    struct db_full_path dfp1, dfp2;
    db_full_path_init(&dfp1);
    db_full_path_init(&dfp2);
    db_string_to_path(&dfp1, gedp->dbip, "tor.s");
    db_string_to_path(&dfp2, gedp->dbip, "sph.s");

    struct rt_edit *s1 = rt_edit_create(&dfp1, gedp->dbip, &tol, NULL);
    struct rt_edit *s2 = rt_edit_create(&dfp2, gedp->dbip, &tol, NULL);
    if (!s1 || !s2) {
        CHECK(0, "rt_edit_create failed for flush test fixture");
        if (s1) rt_edit_destroy(s1);
        if (s2) rt_edit_destroy(s2);
        db_free_full_path(&dfp1);
        db_free_full_path(&dfp2);
        return;
    }

    ged_edit_buf_set(gedp, &dfp1, s1);
    ged_edit_buf_set(gedp, &dfp2, s2);
    ged_edit_buf_flush(gedp);

    struct rt_edit *g1 = ged_edit_buf_get(gedp, &dfp1);
    struct rt_edit *g2 = ged_edit_buf_get(gedp, &dfp2);
    CHECK(g1 == NULL && g2 == NULL, "ged_edit_buf_flush removes all entries");

    db_free_full_path(&dfp1);
    db_free_full_path(&dfp2);
}

static void
test_p1_edit_session_api(struct ged *gedp)
{
    const int tor_radius_command = 1021;
    struct edit_session_observer observer;
    ged_edit_observer_token observer_token = ged_edit_observer_add(gedp,
	edit_session_cb, std::addressof(observer));
    CHECK(observer_token != 0, __func__);
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    ged_edit_session_ref default_session = GED_EDIT_SESSION_REF_NULL;
    ged_edit_session_ref joined = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_default_get(gedp, "tor.s", GED_EDIT_TARGET_OBJECT,
	1, &session) == GED_EDIT_OK &&
	!ged_edit_session_ref_is_null(session),
	"default edit session creation returns an opaque reference");
    CHECK(ged_edit_session_default_get(gedp, "/tor.s",
	GED_EDIT_TARGET_OBJECT, 0, &default_session) == GED_EDIT_OK &&
	default_session.owner == session.owner &&
	default_session.id == session.id &&
	default_session.generation == session.generation,
	"default edit session lookup reuses the designated session");
    CHECK(ged_edit_session_begin(gedp, "tor.s", GED_EDIT_TARGET_OBJECT, &joined) == GED_EDIT_OK &&
	joined.owner == session.owner && joined.id != session.id,
	"beginning the same path creates an independent session");
    size_t parallel_count = 0;
    CHECK(ged_edit_sessions_get(gedp, "tor.s", GED_EDIT_TARGET_OBJECT, NULL,
	0, &parallel_count) == GED_EDIT_OK && parallel_count == 2,
	"path lookup reports all parallel object sessions");
    CHECK(ged_edit_session_cancel(gedp, joined) == GED_EDIT_OK,
	"parallel session can be canceled independently");
    observer.kinds.resize(1);
    observer.revisions.resize(1);
    observer.commands.resize(1);
    observer.paths.resize(1);
    observer.replacement_paths.resize(1);
    observer.invalidation_reasons.resize(1);

    CHECK(observer.kinds.size() == 1, __func__);
    CHECK(observer.kinds[0] == GED_EDIT_SESSION_BEGIN, __func__);
    CHECK(observer.revisions[0] == 0, __func__);
    CHECK(observer.paths[0] == std::string(1, '/') + "tor.s", __func__);

    struct ged_edit_session_info info = {};
    CHECK(ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_OK &&
	info.primitive_type == ID_TOR && info.revision == 0 && !info.dirty,
	"session info reports the current primitive and clean revision");

    struct bu_vls path = BU_VLS_INIT_ZERO;
    CHECK(ged_edit_session_path_get(gedp, session, &path) == GED_EDIT_OK &&
	BU_STR_EQUAL(bu_vls_cstr(&path), "/tor.s"),
	"session path query returns the canonical path");
    bu_vls_free(&path);

    const struct rt_edit_prim_desc *descriptor = NULL;
    CHECK(ged_edit_session_descriptor_get(gedp, session, &descriptor) ==
	GED_EDIT_OK && descriptor && BU_STR_EQUAL(descriptor->prim_type, "tor"),
	"session descriptor query exposes primitive edit metadata");

    struct rt_edit_cmd_values values;
    CHECK(ged_edit_session_command_values_get(gedp, session,
	tor_radius_command, &values) == GED_EDIT_OK &&
	values.value_count == 1 && values.value_valid[0],
	"session value query exposes typed current values");

    fastf_t initial_radius[] = {12.5};
    struct ged_edit_command_input initial_input = {};
    initial_input.command_id = tor_radius_command;
    initial_input.values = initial_radius;
    initial_input.value_count = 1;
    CHECK(ged_edit_session_apply(gedp, session, &initial_input) == GED_EDIT_OK,
	__func__);
    CHECK(observer.kinds.back() == GED_EDIT_SESSION_UPDATE, __func__);
    CHECK(observer.revisions.back() == 1, __func__);
    CHECK(observer.commands.back() == tor_radius_command, __func__);

    fastf_t typed_radius[] = {17.25};
    struct ged_edit_command_input typed_input = {};
    typed_input.command_id = tor_radius_command;
    typed_input.values = typed_radius;
    typed_input.value_count = 1;
    CHECK(ged_edit_session_apply(gedp, session, &typed_input) == GED_EDIT_OK,
	"typed session apply updates intermediate geometry");
    CHECK(observer.kinds.back() == GED_EDIT_SESSION_UPDATE &&
	observer.revisions.back() == 2, "typed apply reports one session update");
    CHECK(ged_edit_session_command_values_get(gedp, session,
	tor_radius_command, &values) == GED_EDIT_OK &&
	NEAR_EQUAL(values.values[0], 17.25, NEAR_ENOUGH),
	"typed apply is visible through typed readback");

    struct ged_edit_command_input invalid_input = typed_input;
    invalid_input.value_count = 0;
    CHECK(ged_edit_session_apply(gedp, session, &invalid_input) ==
	GED_EDIT_INVALID, "typed apply rejects an invalid parameter count");
    CHECK(observer.revisions.back() == 2,
	"invalid typed input publishes no update event");

    ged_edit_session_ref bot_session = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "bot.s", GED_EDIT_TARGET_OBJECT, &bot_session) == GED_EDIT_OK,
	"BOT session begins for dynamic bounds validation");
    const int bot_pick_vertex_command = 30061;
    struct rt_edit_param_bounds bot_vertex_bounds = {};
    CHECK(ged_edit_session_parameter_bounds_get(gedp, bot_session,
	bot_pick_vertex_command, 0, &bot_vertex_bounds) == GED_EDIT_OK &&
	bot_vertex_bounds.has_minimum && bot_vertex_bounds.has_maximum &&
	NEAR_EQUAL(bot_vertex_bounds.minimum, -1.0, NEAR_ENOUGH) &&
	NEAR_EQUAL(bot_vertex_bounds.maximum, 3.0, NEAR_ENOUGH),
	"session bounds query exposes current BOT topology");
    fastf_t invalid_vertex[] = {4.0};
    struct ged_edit_command_input invalid_vertex_input = {};
    invalid_vertex_input.command_id = bot_pick_vertex_command;
    invalid_vertex_input.values = invalid_vertex;
    invalid_vertex_input.value_count = 1;
    CHECK(ged_edit_session_apply(gedp, bot_session, &invalid_vertex_input) ==
	GED_EDIT_INVALID,
	"typed apply rejects a vertex outside current BOT topology");
    CHECK(ged_edit_session_cancel(gedp, bot_session) == GED_EDIT_OK,
	"BOT bounds validation session cancels cleanly");
    bot_vertex_bounds.has_maximum = 1;
    bot_vertex_bounds.maximum = 3.0;
    CHECK(ged_edit_session_parameter_bounds_get(gedp, bot_session,
	bot_pick_vertex_command, 0, &bot_vertex_bounds) == GED_EDIT_STALE &&
	!bot_vertex_bounds.has_minimum && !bot_vertex_bounds.has_maximum,
	"stale session bounds query clears caller output");

    ged_edit_session_ref arb_session = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "arb8.s", GED_EDIT_TARGET_OBJECT, &arb_session) == GED_EDIT_OK,
	"ARB session begins for source-neutral selection");
    const int arb_select_vertex_command = 4037;
    fastf_t selected_vertex[] = {6.0};
    struct ged_edit_command_input arb_selection = {};
    arb_selection.command_id = arb_select_vertex_command;
    arb_selection.values = selected_vertex;
    arb_selection.value_count = 1;
    struct ged_edit_session_info arb_info = {};
    CHECK(ged_edit_session_apply(gedp, arb_session, &arb_selection) ==
	GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, arb_session, &arb_info) == GED_EDIT_OK &&
	arb_info.revision == 1 && !arb_info.dirty,
	"ARB typed selection revisions session state without dirtying geometry");
    struct rt_edit_cmd_values arb_values;
    CHECK(ged_edit_session_command_values_get(gedp, arb_session,
	arb_select_vertex_command, &arb_values) == GED_EDIT_OK &&
	arb_values.value_count == 1 && arb_values.value_valid[0] &&
	NEAR_EQUAL(arb_values.values[0], 6.0, NEAR_ENOUGH),
	"ARB session exposes selected vertex readback");
    CHECK(ged_edit_session_cancel(gedp, arb_session) == GED_EDIT_OK,
	"ARB selection session cancels cleanly");

    struct rt_db_internal preview;
    RT_DB_INTERNAL_INIT(&preview);
    CHECK(ged_edit_session_internal_copy(gedp, session, &preview) ==
	GED_EDIT_OK && preview.idb_type == ID_TOR,
	"session preview copy returns independent intermediate geometry");
    rt_db_free_internal(&preview);

    CHECK(ged_edit_session_checkpoint(gedp, session) == GED_EDIT_OK &&
	ged_edit_session_revert(gedp, session) == GED_EDIT_OK,
	"session checkpoint and revert preserve an active transaction");
    CHECK(observer.kinds.size() >= 2, __func__);
    CHECK(observer.kinds[observer.kinds.size() - 2] ==
	GED_EDIT_SESSION_CHECKPOINT, __func__);
    CHECK(observer.kinds.back() == GED_EDIT_SESSION_REVERT, __func__);
    CHECK(observer.revisions.back() == 3, __func__);

    CHECK(ged_edit_session_cancel(gedp, session) == GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_STALE,
	"cancel closes the session and invalidates its reference");

    CHECK(observer.kinds.back() == GED_EDIT_SESSION_CANCEL, __func__);

    ged_edit_session_ref committed = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "sph.s", GED_EDIT_TARGET_OBJECT, &committed) == GED_EDIT_OK &&
	ged_edit_session_commit(gedp, committed) == GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, committed, &info) == GED_EDIT_STALE,
	"commit closes the session and invalidates its reference");
    CHECK(observer.kinds.back() == GED_EDIT_SESSION_COMMIT, __func__);

    ged_edit_session_ref combination = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "group.c", GED_EDIT_TARGET_OBJECT, &combination) == GED_EDIT_OK,
	"string apply begins a combination session");
    const char *shader_values[] = {"plastic"};
    struct ged_edit_command_input string_input = {};
    string_input.command_id = 12007;
    string_input.strings = shader_values;
    string_input.string_count = 1;
    CHECK(ged_edit_session_apply(gedp, combination, &string_input) ==
	GED_EDIT_OK, "typed apply accepts descriptor string input");
    struct rt_edit_cmd_values string_values;
    CHECK(ged_edit_session_command_values_get(gedp, combination, 12007,
	&string_values) == GED_EDIT_OK && string_values.string_valid[0] &&
	BU_STR_EQUAL(string_values.strings[0], "plastic"),
	"typed string input is visible through session readback");
    const char *extra_shader_values[] = {"plastic", "unused"};
    struct ged_edit_command_input extra_string_input = string_input;
    extra_string_input.strings = extra_shader_values;
    extra_string_input.string_count = 2;
    CHECK(ged_edit_session_apply(gedp, combination, &extra_string_input) ==
	GED_EDIT_INVALID, "typed apply rejects extra string slots");
    CHECK(ged_edit_session_cancel(gedp, combination) == GED_EDIT_OK,
	"typed string session cancels without changing the database");
    CHECK(ged_edit_observer_remove(gedp, observer_token) == 1, __func__);
}

static fastf_t
path_x_translation(struct ged *gedp, const char *path)
{
    struct db_full_path full_path;
    db_full_path_init(&full_path);
    mat_t matrix = MAT_INIT_IDN;
    if (db_string_to_path(&full_path, gedp->dbip, path) != 0 ||
	!db_path_to_mat(gedp->dbip, &full_path, matrix,
	    (int)full_path.fp_len - 1)) {
	db_free_full_path(&full_path);
	return INFINITY;
    }
    db_free_full_path(&full_path);
    point_t origin = VINIT_ZERO;
    point_t transformed = VINIT_ZERO;
    MAT4X3PNT(transformed, matrix, origin);
    return transformed[X];
}

static void
test_p1_occurrence_capability_latch(struct ged *gedp)
{
    CHECK(!db_uses_instance_specifiers(gedp->dbip),
	"database records disabled combination instance specifiers");
    const char *disabled[] = {
	"edit", "--occurrence", "duplicates.c/tor.s@1", "translate",
	"-r", "1", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 8, disabled) == BRLCAD_ERROR &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "before opening") != NULL,
	"occurrence mode explains that support must precede database open");
    bu_setenv("LIBRT_USE_COMB_INSTANCE_SPECIFIERS", "1", 1);
    CHECK(!db_uses_instance_specifiers(gedp->dbip) &&
	ged_exec(gedp, 8, disabled) == BRLCAD_ERROR,
	"changing the environment does not alter an open database mode");
}

static void
test_p1_occurrence_sessions(struct ged *gedp)
{
    const char *paths[] = {
	"duplicates.c/tor.s",
	"duplicates.c/tor.s@1",
	"duplicates.c/tor.s@2"
    };
    ged_edit_session_ref sessions[3] = {
	GED_EDIT_SESSION_REF_NULL,
	GED_EDIT_SESSION_REF_NULL,
	GED_EDIT_SESSION_REF_NULL
    };
    for (size_t i = 0; i < 3; ++i) {
	CHECK(ged_edit_session_begin(gedp, paths[i],
		GED_EDIT_TARGET_OCCURRENCE, &sessions[i]) == GED_EDIT_OK,
	    "duplicate occurrence begins an independent matrix session");
	mat_t matrix;
	CHECK(ged_edit_session_occurrence_matrix_get(gedp, sessions[i],
		matrix) == GED_EDIT_OK &&
	    NEAR_EQUAL(matrix[MDX], i == 1 ? 20.0 : 10.0, NEAR_ENOUGH),
	    "occurrence session reads its exact duplicate-leaf matrix");
	MAT_DELTAS(matrix, 11.0 * (fastf_t)(i + 1), 0.0, 0.0);
	CHECK(ged_edit_session_occurrence_matrix_set(gedp, sessions[i],
		matrix) == GED_EDIT_OK,
	    "occurrence session changes only its intermediate matrix");
    }

    CHECK(ged_edit_session_commit(gedp, sessions[1]) == GED_EDIT_OK,
	"one duplicate occurrence matrix commits through its parent comb");
    struct ged_edit_session_info info = {};
    CHECK(ged_edit_session_info_get(gedp, sessions[0], &info) ==
	    GED_EDIT_STALE &&
	ged_edit_session_info_get(gedp, sessions[2], &info) == GED_EDIT_STALE,
	"committing one parent-comb variant invalidates sibling variants");
    CHECK(NEAR_EQUAL(path_x_translation(gedp, paths[0]), 10.0,
	    NEAR_ENOUGH) &&
	NEAR_EQUAL(path_x_translation(gedp, paths[1]), 22.0,
	    NEAR_ENOUGH) &&
	NEAR_EQUAL(path_x_translation(gedp, paths[2]), 10.0,
	    NEAR_ENOUGH),
	"commit updates only the selected duplicate occurrence matrix");
}

static void
test_p1_occurrence_command(struct ged *gedp)
{
    CHECK(db_uses_instance_specifiers(gedp->dbip),
	"database records enabled combination instance specifiers");

    const char *intermediate[] = {
	"edit", "--occurrence", "-i", "duplicates.c/tor.s@1",
	"translate", "-r", "5", "0", "0", NULL
    };
    ged_edit_session_ref intermediate_session = GED_EDIT_SESSION_REF_NULL;
    mat_t matrix = MAT_INIT_IDN;
    CHECK(ged_exec(gedp, 9, intermediate) == BRLCAD_OK &&
	find_occurrence_session(gedp, "duplicates.c/tor.s@1",
	    &intermediate_session) == GED_EDIT_OK &&
	ged_edit_session_occurrence_matrix_get(gedp, intermediate_session,
	    matrix) == GED_EDIT_OK && NEAR_EQUAL(matrix[MDX], 27.0, NEAR_ENOUGH) &&
	NEAR_EQUAL(path_x_translation(gedp, "duplicates.c/tor.s@1"), 22.0,
	    NEAR_ENOUGH),
	"occurrence -i updates only the selected intermediate arc matrix");

    const char *abandon[] = {
	"edit", "--occurrence", "-F", "duplicates.c/tor.s@1",
	"translate", "-r", "2", "0", "0", NULL
    };
    struct ged_edit_session_info info = {};
    CHECK(ged_exec(gedp, 9, abandon) == BRLCAD_OK &&
	ged_edit_session_info_get(gedp, intermediate_session, &info) ==
	    GED_EDIT_STALE &&
	NEAR_EQUAL(path_x_translation(gedp, "duplicates.c/tor.s@1"), 24.0,
	    NEAR_ENOUGH),
	"occurrence -F abandons intermediate state before applying the edit");

    const char *rotate[] = {
	"edit", "--occurrence", "duplicates.c/tor.s@2", "rotate",
	"0", "0", "90", NULL
    };
    struct db_full_path rotated_path;
    db_full_path_init(&rotated_path);
    mat_t rotated = MAT_INIT_IDN;
    CHECK(ged_exec(gedp, 7, rotate) == BRLCAD_OK &&
	db_string_to_path(&rotated_path, gedp->dbip,
	    "duplicates.c/tor.s@2") == 0 &&
	db_path_to_mat(gedp->dbip, &rotated_path, rotated, 1) &&
	NEAR_ZERO(rotated[0], NEAR_ENOUGH) &&
	NEAR_EQUAL(rotated[1], -1.0, NEAR_ENOUGH) &&
	NEAR_EQUAL(rotated[MDX], 10.0, NEAR_ENOUGH),
	"occurrence rotation preserves its pivot and changes only the exact arc");
    db_free_full_path(&rotated_path);

    const char *nested_translate[] = {
	"edit", "--occurrence", "outer.c/duplicates.c/tor.s@2",
	"translate", "-r", "1", "0", "0", NULL
    };
    fastf_t nested_before = path_x_translation(gedp,
	"outer.c/duplicates.c/tor.s@2");
    CHECK(ged_exec(gedp, 8, nested_translate) == BRLCAD_OK &&
	NEAR_EQUAL(path_x_translation(gedp,
	    "outer.c/duplicates.c/tor.s@2"), nested_before + 1.0,
	    NEAR_ENOUGH),
	"occurrence translation remains model-space under a rotated parent");

    const char *scale[] = {
	"edit", "--occurrence", "duplicates.c/tor.s", "scale", "2", NULL
    };
    struct db_full_path scaled_path;
    db_full_path_init(&scaled_path);
    mat_t scaled = MAT_INIT_IDN;
    point_t scaled_origin = VINIT_ZERO;
    point_t origin = VINIT_ZERO;
    int scale_result = ged_exec(gedp, 5, scale);
    int scale_path_result = db_string_to_path(&scaled_path, gedp->dbip,
	"duplicates.c/tor.s");
    int scale_matrix_result = scale_path_result == 0 ?
	db_path_to_mat(gedp->dbip, &scaled_path, scaled, 1) : 0;
    MAT4X3PNT(scaled_origin, scaled, origin);
    CHECK(scale_result == BRLCAD_OK && scale_path_result == 0 &&
	scale_matrix_result &&
	NEAR_EQUAL(scaled[15], 0.5, NEAR_ENOUGH) &&
	NEAR_EQUAL(scaled_origin[X], 10.0, NEAR_ENOUGH),
	"occurrence scale changes only the selected arc about its origin");
    db_free_full_path(&scaled_path);

    const char *tentative[] = {
	"edit", "--occurrence", "-i", "duplicates.c/tor.s", "translate",
	"-r", "1", "0", "0", NULL
    };
    const char *checkpoint[] = {
	"edit", "--occurrence", "duplicates.c/tor.s", "checkpoint", NULL
    };
    const char *second_edit[] = {
	"edit", "--occurrence", "-i", "duplicates.c/tor.s", "translate",
	"-r", "2", "0", "0", NULL
    };
    const char *revert[] = {
	"edit", "--occurrence", "-i", "duplicates.c/tor.s", "revert", NULL
    };
    const char *cancel[] = {
	"edit", "--occurrence", "duplicates.c/tor.s", "cancel", NULL
    };
    ged_edit_session_ref lifecycle_session = GED_EDIT_SESSION_REF_NULL;
    mat_t lifecycle_matrix = MAT_INIT_IDN;
    point_t lifecycle_origin = VINIT_ZERO;
    CHECK(ged_exec(gedp, 9, tentative) == BRLCAD_OK &&
	ged_exec(gedp, 4, checkpoint) == BRLCAD_OK &&
	ged_exec(gedp, 9, second_edit) == BRLCAD_OK &&
	ged_exec(gedp, 5, revert) == BRLCAD_OK &&
	find_occurrence_session(gedp, "duplicates.c/tor.s",
	    &lifecycle_session) == GED_EDIT_OK &&
	ged_edit_session_occurrence_matrix_get(gedp, lifecycle_session,
	    lifecycle_matrix) == GED_EDIT_OK,
	"occurrence lifecycle restores its checkpoint and remains active");
    MAT4X3PNT(lifecycle_origin, lifecycle_matrix, origin);
    CHECK(NEAR_EQUAL(lifecycle_origin[X], 11.0, NEAR_ENOUGH) &&
	ged_exec(gedp, 4, cancel) == BRLCAD_OK &&
	NEAR_EQUAL(path_x_translation(gedp, "duplicates.c/tor.s"), 10.0,
	    NEAR_ENOUGH),
	"occurrence cancel leaves the committed arc unchanged");

    const char *matrix_edit[] = {
	"edit", "--occurrence", "duplicates.c/tor.s@1", "mat",
	"1", "0", "0", "3", "0", "1", "0", "0",
	"0", "0", "1", "0", "0", "0", "0", "1", NULL
    };
    CHECK(ged_exec(gedp, 20, matrix_edit) == BRLCAD_OK &&
	NEAR_EQUAL(path_x_translation(gedp, "duplicates.c/tor.s@1"), 27.0,
	    NEAR_ENOUGH),
	"occurrence mat applies a model-space matrix to the selected arc");

    const char *invalid_index[] = {
	"edit", "--occurrence", "duplicates.c/tor.s@99", "translate",
	"-r", "1", "0", "0", NULL
    };
    const char *top_level[] = {
	"edit", "--occurrence", "tor.s", "translate", "-r", "1", "0",
	"0", NULL
    };
    const char *primitive[] = {
	"edit", "--occurrence", "duplicates.c/tor.s", "r1", "9", NULL
    };
    CHECK(ged_exec(gedp, 8, invalid_index) == BRLCAD_ERROR &&
	ged_exec(gedp, 8, top_level) == BRLCAD_ERROR &&
	ged_exec(gedp, 5, primitive) == BRLCAD_ERROR,
	"occurrence mode rejects missing arcs, top-level targets, and primitive operations");
}

static void
test_p1_descriptor_session_dispatch(struct ged *gedp)
{
    const int tor_radius_command = 1021;
    struct rt_tor_internal cancel_baseline = {};
    CHECK(read_tor(gedp, "tor.s", &cancel_baseline) == BRLCAD_OK,
	"cancel test reads the committed torus baseline");
    const char *nested_edit[] = {
	"edit", "-i", "group.c/tor.s", "r1", "19", NULL
    };
    CHECK(ged_exec(gedp, 5, nested_edit) == BRLCAD_OK,
	"descriptor CLI begins a nested occurrence session");

    ged_edit_session_ref nested = GED_EDIT_SESSION_REF_NULL;
    struct ged_edit_session_info info = {};
    struct rt_edit_cmd_values values = {};
    CHECK(find_object_session(gedp, "group.c/tor.s", &nested) ==
	GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, nested, &info) == GED_EDIT_OK &&
	info.revision == 1 && info.dirty &&
	ged_edit_session_command_values_get(gedp, nested, tor_radius_command,
	    &values) ==
	GED_EDIT_OK && values.value_count == 1 && values.value_valid[0] &&
	NEAR_EQUAL(values.values[0], 19.0, NEAR_ENOUGH),
	"descriptor CLI and typed clients share nested intermediate state");

    const char *nested_status[] = {
	"edit", "group.c/tor.s", "status", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, nested_status) == BRLCAD_OK &&
	strstr(bu_vls_cstr(gedp->ged_result_str),
	    "active path=/group.c/tor.s type=tor revision=1 dirty=1"),
	"CLI status reports the nested shared session state");

    const char *nested_get[] = {
	"edit", "group.c/tor.s", "get", "r1", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, nested_get) == BRLCAD_OK &&
	BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "r1 19\n"),
	"CLI get reports descriptor values from the shared session");

    const char *bad_value[] = {
	"edit", "-i", "group.c/tor.s", "r1", "not-a-number", NULL
    };
    CHECK(ged_exec(gedp, 5, bad_value) == BRLCAD_ERROR &&
	ged_edit_session_info_get(gedp, nested, &info) == GED_EDIT_OK &&
	info.revision == 1 && info.dirty,
	"failed CLI parsing leaves the shared revision unchanged");

    fastf_t typed_radius[] = {21.5};
    struct ged_edit_command_input typed_input = {};
    typed_input.command_id = tor_radius_command;
    typed_input.values = typed_radius;
    typed_input.value_count = 1;
    CHECK(ged_edit_session_apply(gedp, nested, &typed_input) == GED_EDIT_OK,
	"typed clients update the nested CLI session");
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, nested_get) == BRLCAD_OK &&
	BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "r1 21.5\n"),
	"CLI get observes typed updates to the shared session");

    const char *unknown_get[] = {
	"edit", "group.c/tor.s", "get", "unknown", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, unknown_get) == BRLCAD_ERROR &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "unknown operation"),
	"CLI get reports unavailable descriptor operations");

    const char *alternate_edit[] = {
	"edit", "-i", "group2.c/tor.s", "r1", "23", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 5, alternate_edit) == BRLCAD_OK,
	"descriptor CLI permits an independent path variant");
    ged_edit_session_ref alternate = GED_EDIT_SESSION_REF_NULL;
    const char *nested_cancel[] = {
	"edit", "group.c/tor.s", "cancel", NULL
    };
    CHECK(find_object_session(gedp, "group2.c/tor.s", &alternate) ==
	GED_EDIT_OK && ged_exec(gedp, 3, nested_cancel) == BRLCAD_OK &&
	ged_edit_session_info_get(gedp, nested, &info) == GED_EDIT_STALE,
	"canceling one path variant leaves the other active");
    struct rt_tor_internal after_cancel = {};
    CHECK(read_tor(gedp, "tor.s", &after_cancel) == BRLCAD_OK &&
	NEAR_EQUAL(after_cancel.r_a, cancel_baseline.r_a, NEAR_ENOUGH),
	"CLI cancel leaves committed geometry unchanged");

    const char *nested_translate[] = {
	"edit", "-i", "group.c/tor.s", "translate", "-r", "1", "2", "0",
	NULL
    };
    CHECK(ged_exec(gedp, 8, nested_translate) == BRLCAD_OK &&
	find_object_session(gedp, "group.c/tor.s", &nested) == GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, nested, &info) == GED_EDIT_OK &&
	info.revision == 1 && info.dirty,
	"generic CLI transforms use the nested path session");
    struct rt_db_internal preview = RT_DB_INTERNAL_INIT_ZERO;
    bool translated = ged_edit_session_internal_copy(gedp, nested, &preview) ==
	GED_EDIT_OK && preview.idb_type == ID_TOR && preview.idb_ptr;
    point_t expected_center = {1.0, 2.0, 0.0};
    if (translated) {
	struct rt_tor_internal *tor =
	    (struct rt_tor_internal *)preview.idb_ptr;
	translated = VNEAR_EQUAL(tor->v, expected_center, NEAR_ENOUGH);
    }
    rt_db_free_internal(&preview);
    CHECK(translated,
	"typed clients observe generic CLI transform geometry");
    const char *alternate_translate[] = {
	"edit", "-i", "group2.c/tor.s", "translate", "-r", "1", "0", "0",
	NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 8, alternate_translate) == BRLCAD_OK,
	"generic transforms permit independent path variants");

    const char *checkpoint[] = {
	"edit", "group.c/tor.s", "checkpoint", NULL
    };
    const char *second_translate[] = {
	"edit", "-i", "group.c/tor.s", "translate", "-r", "-1", "3", "0",
	NULL
    };
    const char *revert[] = {
	"edit", "-i", "group.c/tor.s", "revert", NULL
    };
    CHECK(ged_exec(gedp, 3, checkpoint) == BRLCAD_OK &&
	ged_exec(gedp, 8, second_translate) == BRLCAD_OK &&
	ged_exec(gedp, 4, revert) == BRLCAD_OK &&
	ged_edit_session_info_get(gedp, nested, &info) == GED_EDIT_OK &&
	info.revision == 3 && info.dirty,
	"nested checkpoint and revert share the authoritative session");
    RT_DB_INTERNAL_INIT(&preview);
    translated = ged_edit_session_internal_copy(gedp, nested, &preview) ==
	GED_EDIT_OK && preview.idb_type == ID_TOR && preview.idb_ptr;
    if (translated) {
	struct rt_tor_internal *tor =
	    (struct rt_tor_internal *)preview.idb_ptr;
	translated = VNEAR_EQUAL(tor->v, expected_center, NEAR_ENOUGH);
    }
    rt_db_free_internal(&preview);
    CHECK(translated, "nested revert restores checkpoint geometry");
    const char *reset[] = {"edit", "group.c/tor.s", "reset", NULL};
    CHECK(ged_exec(gedp, 3, reset) == BRLCAD_OK &&
	ged_edit_session_info_get(gedp, nested, &info) == GED_EDIT_STALE,
	"nested reset cancels the authoritative path session");
    CHECK(ged_edit_session_cancel(gedp, alternate) == GED_EDIT_OK,
	"alternate path variant cancels independently");

    const char *select_vertex[] = {
	"edit", "-i", "arb8.s", "select_vertex", "6", NULL
    };
    CHECK(ged_exec(gedp, 5, select_vertex) == BRLCAD_OK,
	"descriptor CLI records source-neutral ARB selection");
    ged_edit_session_ref arb = GED_EDIT_SESSION_REF_NULL;
    memset(&values, 0, sizeof(values));
    CHECK(find_object_session(gedp, "arb8.s", &arb) == GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, arb, &info) == GED_EDIT_OK &&
	info.revision == 1 && !info.dirty &&
	ged_edit_session_command_values_get(gedp, arb, 4037, &values) ==
	GED_EDIT_OK && values.value_count == 1 && values.value_valid[0] &&
	NEAR_EQUAL(values.values[0], 6.0, NEAR_ENOUGH),
	"CLI selection shares clean typed session state");
    CHECK(ged_edit_session_commit(gedp, arb) == GED_EDIT_OK,
	"clean CLI selection session closes without a database write");

    const fastf_t committed_radius = 17.5;
    const char *commit_edit[] = {
	"edit", "-i", "tor.s", "r1", "17.5", NULL
    };
    const char *commit_session[] = {"edit", "tor.s", "commit", NULL};
    ged_edit_session_ref committed = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_exec(gedp, 5, commit_edit) == BRLCAD_OK &&
	find_object_session(gedp, "tor.s", &committed) == GED_EDIT_OK &&
	ged_exec(gedp, 3, commit_session) == BRLCAD_OK &&
	ged_edit_session_info_get(gedp, committed, &info) == GED_EDIT_STALE,
	"CLI commit persists and closes the shared session");
    struct rt_tor_internal tor = {};
    CHECK(read_tor(gedp, "tor.s", &tor) == BRLCAD_OK &&
	NEAR_EQUAL(tor.r_a, committed_radius, NEAR_ENOUGH),
	"CLI commit writes intermediate geometry to the database");
}


static void
test_p1_independent_ged_context_sessions(struct ged *gedp,
	const char *database_path)
{
    const int tor_radius_command = 1021;
    ged_edit_session_ref first = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "tor.s", GED_EDIT_TARGET_OBJECT, &first) == GED_EDIT_OK,
	"first GED context begins an edit session");

    struct ged *other = open_fixture(database_path);
    CHECK(other != NULL, "a second GED context opens the same database");
    if (!other) {
	(void)ged_edit_session_cancel(gedp, first);
	return;
    }

    ged_edit_session_ref second = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(other, "tor.s", GED_EDIT_TARGET_OBJECT, &second) == GED_EDIT_OK &&
	second.owner != first.owner,
	"independent GED contexts have independent session authorities");
    struct ged_edit_session_info foreign_info = {};
    CHECK(ged_edit_session_info_get(other, first, &foreign_info) ==
	GED_EDIT_INVALID && ged_edit_session_info_get(gedp, second,
	    &foreign_info) == GED_EDIT_INVALID,
	"session references cannot cross GED context boundaries");

    fastf_t first_value[] = {21.0};
    fastf_t second_value[] = {22.0};
    struct ged_edit_command_input input = {};
    input.command_id = tor_radius_command;
    input.values = first_value;
    input.value_count = 1;
    CHECK(ged_edit_session_apply(gedp, first, &input) == GED_EDIT_OK,
	"first GED context updates its private intermediate");
    input.values = second_value;
    CHECK(ged_edit_session_apply(other, second, &input) == GED_EDIT_OK,
	"second GED context updates its private intermediate");

    struct rt_edit_cmd_values first_read = {};
    struct rt_edit_cmd_values second_read = {};
    CHECK(ged_edit_session_command_values_get(gedp, first,
	tor_radius_command, &first_read) == GED_EDIT_OK &&
	ged_edit_session_command_values_get(other, second,
	    tor_radius_command, &second_read) == GED_EDIT_OK &&
	NEAR_EQUAL(first_read.values[0], first_value[0], NEAR_ENOUGH) &&
	NEAR_EQUAL(second_read.values[0], second_value[0], NEAR_ENOUGH),
	"independent GED contexts do not leak intermediate values");

    CHECK(ged_edit_session_cancel(other, second) == GED_EDIT_OK,
	"second GED context cancels its intermediate cleanly");
    ged_close(other);
    CHECK(ged_edit_session_cancel(gedp, first) == GED_EDIT_OK,
	"first GED context remains valid after the second closes");
}


static void
test_p1_reentrant_session_observer(struct ged *gedp)
{
    const int tor_radius_command = 1021;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "tor.s", GED_EDIT_TARGET_OBJECT, &session) == GED_EDIT_OK,
	"reentrant observer test begins an edit session");

    struct reentrant_edit_observer mutator;
    mutator.session = session;
    struct edit_session_observer recorder;
    ged_edit_observer_token mutator_token = ged_edit_observer_add(gedp,
	reentrant_edit_cancel_cb, &mutator);
    ged_edit_observer_token recorder_token = ged_edit_observer_add(gedp,
	edit_session_cb, &recorder);
    CHECK(mutator_token && recorder_token,
	"reentrant observer test registers both observers");

    fastf_t radius[] = {9.25};
    struct ged_edit_command_input input = {};
    input.command_id = tor_radius_command;
    input.values = radius;
    input.value_count = 1;
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_OK,
	"an observer may cancel a session during its update");
    CHECK(mutator.updates == 1 && mutator.cancel_status == GED_EDIT_OK,
	"the reentrant observer cancels exactly once");
    CHECK(recorder.kinds.size() == 2 &&
	recorder.kinds[0] == GED_EDIT_SESSION_UPDATE &&
	recorder.kinds[1] == GED_EDIT_SESSION_CANCEL,
	"reentrant cancellation follows complete update delivery");

    struct ged_edit_session_info info = {};
    CHECK(ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_STALE,
	"reentrantly canceled session references become stale");
    CHECK(ged_edit_observer_remove(gedp, mutator_token) == 1 &&
	ged_edit_observer_remove(gedp, recorder_token) == 1,
	"reentrant observer registrations remove cleanly");
}


static void
test_p1_selection_session_state(struct ged *gedp)
{
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "bot.s", GED_EDIT_TARGET_OBJECT, &session) == GED_EDIT_OK,
	"selection-state test begins a BOT edit session");

    const struct rt_edit_prim_desc *descriptor = NULL;
    int select_vertex_command = 0;
    int select_edge_command = 0;
    int select_face_command = 0;
    if (ged_edit_session_descriptor_get(gedp, session, &descriptor) ==
	GED_EDIT_OK && descriptor) {
	for (int command_index = 0; command_index < descriptor->ncmd;
	    command_index++) {
	    if (descriptor->cmds[command_index].name &&
		BU_STR_EQUAL(descriptor->cmds[command_index].name,
		    "ECMD_BOT_PICKV")) {
		select_vertex_command = descriptor->cmds[command_index].cmd_id;
	    } else if (descriptor->cmds[command_index].name &&
		BU_STR_EQUAL(descriptor->cmds[command_index].name,
		    "ECMD_BOT_PICKE")) {
		select_edge_command = descriptor->cmds[command_index].cmd_id;
	    } else if (descriptor->cmds[command_index].name &&
		BU_STR_EQUAL(descriptor->cmds[command_index].name,
		    "ECMD_BOT_PICKT")) {
		select_face_command = descriptor->cmds[command_index].cmd_id;
	    }
	}
    }
    CHECK(select_vertex_command != 0 && select_edge_command != 0 &&
	select_face_command != 0,
	"selection-state test discovers the BOT selection operations");

    struct rt_edit_param_bounds bounds = {};
    CHECK(ged_edit_session_parameter_bounds_get(gedp, session,
	select_vertex_command, 0, &bounds) == GED_EDIT_OK &&
	bounds.has_minimum && bounds.has_maximum &&
	NEAR_EQUAL(bounds.minimum, -1.0, NEAR_ENOUGH) &&
	NEAR_EQUAL(bounds.maximum, 3.0, NEAR_ENOUGH),
	"BOT session exposes current-topology vertex bounds");

    fastf_t selected_vertex[] = {4.0};
    struct ged_edit_command_input input = {};
    input.command_id = select_vertex_command;
    input.values = selected_vertex;
    input.value_count = 1;
    struct ged_edit_session_info info = {};
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_INVALID &&
	ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_OK &&
	info.revision == 0 && !info.dirty,
	"BOT bounds reject an unavailable vertex without changing state");

    selected_vertex[0] = 1.0;
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_OK &&
	info.revision == 1 && !info.dirty,
	"selection advances revision without marking geometry dirty");
    CHECK(ged_edit_session_checkpoint(gedp, session) == GED_EDIT_OK,
	"clean selection state can be checkpointed");
    selected_vertex[0] = 2.0;
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_OK &&
	ged_edit_session_revert(gedp, session) == GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_OK &&
	!info.dirty,
	"selection checkpoint and revert preserve clean session state");
    selected_vertex[0] = -1.0;
    struct rt_edit_cmd_values selection = {};
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_OK &&
	ged_edit_session_command_values_get(gedp, session,
	    select_vertex_command, &selection) == GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_OK &&
	selection.value_valid[0] &&
	NEAR_EQUAL(selection.values[0], -1.0, NEAR_ENOUGH) && !info.dirty,
	"typed BOT selection supports the no-selection sentinel");
    fastf_t no_edge[] = {-1.0, -1.0};
    input.command_id = select_edge_command;
    input.values = no_edge;
    input.value_count = 2;
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_OK,
	"typed BOT edge selection supports the no-selection sentinel");
    fastf_t no_face[] = {-1.0, -1.0, -1.0};
    input.command_id = select_face_command;
    input.values = no_face;
    input.value_count = 3;
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_OK,
	"typed BOT face selection supports the no-selection sentinel");
    no_edge[1] = 0.0;
    input.command_id = select_edge_command;
    input.values = no_edge;
    input.value_count = 2;
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_REJECTED,
	"typed BOT edge selection rejects a partial selection");
    CHECK(ged_edit_session_commit(gedp, session) == GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_STALE,
	"clean selection commit closes without a database write");
}


static void
test_p1_edit_observer_self_remove(struct ged *gedp)
{
    struct edit_session_observer observer;
    observer.remove_token = ged_edit_observer_add(gedp, edit_session_cb,
	std::addressof(observer));
    CHECK(observer.remove_token != 0, __func__);

    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "sph.s", GED_EDIT_TARGET_OBJECT, std::addressof(session)) ==
	GED_EDIT_OK, __func__);
    CHECK(observer.remove_result == 1, __func__);
    CHECK(observer.kinds.size() == 1, __func__);
    CHECK(ged_edit_session_cancel(gedp, session) == GED_EDIT_OK, __func__);
    CHECK(observer.kinds.size() == 1, __func__);
}

static void
test_p1_edit_session_invalidation(struct ged *gedp, const char *database_path)
{
    struct edit_session_observer observer;
    ged_edit_observer_token token = ged_edit_observer_add(gedp,
	edit_session_cb, std::addressof(observer));
    CHECK(token != 0, __func__);

    struct ged_edit_session_info info = {};
    struct rt_tor_internal tor_baseline = {};
    CHECK(read_tor(gedp, "tor.s", &tor_baseline) == BRLCAD_OK,
	"source-change invalidation reads committed geometry");
    ged_edit_session_ref modified = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "tor.s", GED_EDIT_TARGET_OBJECT, std::addressof(modified)) ==
	GED_EDIT_OK, __func__);
    const int tor_radius_command = 1021;
    fastf_t uncommitted_radius[] = {99.0};
    struct ged_edit_command_input radius_input = {};
    radius_input.command_id = tor_radius_command;
    radius_input.values = uncommitted_radius;
    radius_input.value_count = 1;
    CHECK(ged_edit_session_apply(gedp, modified, &radius_input) == GED_EDIT_OK,
	"source-change invalidation leaves a dirty intermediate active");
    const char *set_attribute[] = {
	"attr", "set", "tor.s", "edit_session_test", "1", NULL
    };
    CHECK(ged_exec(gedp, 5, set_attribute) == BRLCAD_OK, __func__);
    CHECK(observer.kinds.back() == GED_EDIT_SESSION_INVALIDATE, __func__);
    CHECK(observer.invalidation_reasons.back() ==
	GED_EDIT_INVALIDATION_SOURCE_CHANGED, __func__);
    CHECK(ged_edit_session_info_get(gedp, modified, std::addressof(info)) ==
	GED_EDIT_STALE, __func__);
    struct rt_tor_internal tor_after_invalidation = {};
    CHECK(read_tor(gedp, "tor.s", &tor_after_invalidation) == BRLCAD_OK &&
	NEAR_EQUAL(tor_after_invalidation.r_a, tor_baseline.r_a, NEAR_ENOUGH),
	"external database changes discard stale intermediate geometry");

    ged_edit_session_ref renamed = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "sph.s", GED_EDIT_TARGET_OBJECT, std::addressof(renamed)) ==
	GED_EDIT_OK, __func__);
    const char *rename_object[] = {"move", "sph.s", "sph_renamed.s", NULL};
    CHECK(ged_exec(gedp, 3, rename_object) == BRLCAD_OK, __func__);
    CHECK(observer.invalidation_reasons.back() ==
	GED_EDIT_INVALIDATION_SOURCE_RENAMED, __func__);
    CHECK(observer.replacement_paths.back() == "/sph_renamed.s", __func__);
    CHECK(ged_edit_session_info_get(gedp, renamed, std::addressof(info)) ==
	GED_EDIT_STALE, __func__);
    const char *restore_name[] = {"move", "sph_renamed.s", "sph.s", NULL};
    CHECK(ged_exec(gedp, 3, restore_name) == BRLCAD_OK, __func__);

    ged_edit_session_ref nested = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "group.c/tor.s", GED_EDIT_TARGET_OBJECT,
	std::addressof(nested)) == GED_EDIT_OK, __func__);
    const char *remove_occurrence[] = {"rm", "group.c/tor.s", NULL};
    CHECK(ged_exec(gedp, 2, remove_occurrence) == BRLCAD_OK, __func__);
    CHECK(observer.invalidation_reasons.back() ==
	GED_EDIT_INVALIDATION_PATH_REMOVED, __func__);
    CHECK(ged_edit_session_info_get(gedp, nested, std::addressof(info)) ==
	GED_EDIT_STALE, __func__);

    struct rt_ell_internal sphere_baseline = {};
    CHECK(read_ell(gedp, "sph.s", &sphere_baseline) == BRLCAD_OK,
	"closedb invalidation reads committed geometry");
    const char *dirty_sphere[] = {
	"edit", "-i", "sph.s", "translate", "-r", "5", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 8, dirty_sphere) == BRLCAD_OK,
	"closedb invalidation leaves a dirty intermediate active");
    ged_edit_session_ref closing = GED_EDIT_SESSION_REF_NULL;
    CHECK(find_object_session(gedp, "sph.s", std::addressof(closing)) ==
	GED_EDIT_OK, __func__);
    const char *close_database[] = {"closedb", NULL};
    CHECK(ged_exec(gedp, 1, close_database) == BRLCAD_OK, __func__);
    CHECK(gedp->dbip == NULL, __func__);
    CHECK(observer.invalidation_reasons.back() ==
	GED_EDIT_INVALIDATION_DATABASE_CLOSED, __func__);
    CHECK(ged_edit_session_info_get(gedp, closing, std::addressof(info)) ==
	GED_EDIT_STALE, __func__);
    const char *open_database[] = {"opendb", database_path, NULL};
    CHECK(ged_exec(gedp, 2, open_database) == BRLCAD_OK, __func__);
    struct rt_ell_internal sphere_after_reopen = {};
    CHECK(read_ell(gedp, "sph.s", &sphere_after_reopen) == BRLCAD_OK &&
	VNEAR_EQUAL(sphere_after_reopen.v, sphere_baseline.v, NEAR_ENOUGH),
	"closedb invalidation does not commit intermediate geometry");
    ged_edit_session_ref reopened = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "sph.s", GED_EDIT_TARGET_OBJECT, std::addressof(reopened)) ==
	GED_EDIT_OK, __func__);
    CHECK(ged_edit_session_cancel(gedp, reopened) == GED_EDIT_OK, __func__);

    ged_edit_session_ref removed = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "sph.s", GED_EDIT_TARGET_OBJECT, std::addressof(removed)) ==
	GED_EDIT_OK, __func__);
    const char *remove_object[] = {"kill", "sph.s", NULL};
    CHECK(ged_exec(gedp, 2, remove_object) == BRLCAD_OK, __func__);
    CHECK(observer.invalidation_reasons.back() ==
	GED_EDIT_INVALIDATION_SOURCE_REMOVED, __func__);
    CHECK(ged_edit_session_info_get(gedp, removed, std::addressof(info)) ==
	GED_EDIT_STALE, __func__);
    CHECK(ged_edit_observer_remove(gedp, token) == 1, __func__);
}

static void
test_p1_perturb_regression(struct ged *gedp)
{
    const char *av[] = { "edit", "tor.s", "perturb", "0.001", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 4, av);
    CHECK(ret == BRLCAD_OK, "edit tor.s perturb 0.001 (regression) returns OK");
}


/* ================================================================== *
 * Section 2 — translate / rotate / scale / checkpoint / revert / mat
 * ================================================================== */

/**
 * Phase 2 fixture:
 *   sph.s   — sphere at (10,0,0), r=2     (translate tests)
 *   other.s — sphere at (20,0,0), r=2     (translate -k/-a reference)
 *   ell.s   — ell at origin, A=(5,0,0)    (rotate tests)
 *   sca.s   — sphere at origin, r=3       (scale tests)
 *   tor.s   — torus at origin             (checkpoint/revert/mat tests)
 */
static int
create_p2_fixture(const char *path)
{
    struct rt_wdb *wdbp = wdb_fopen(path);
    if (!wdbp)
        return BRLCAD_ERROR;

    point_t sp = {10.0, 0.0, 0.0};
    if (mk_sph(wdbp, "sph.s", sp, 2.0) != 0) goto fail;

    { point_t op = {20.0, 0.0, 0.0};
      if (mk_sph(wdbp, "other.s", op, 2.0) != 0) goto fail; }

    { point_t ev = VINIT_ZERO;
      vect_t ea = {5.0,0,0}, eb = {0,2.0,0}, ec = {0,0,3.0};
      if (mk_ell(wdbp, "ell.s", ev, ea, eb, ec) != 0) goto fail; }

    { point_t sv = VINIT_ZERO;
      if (mk_sph(wdbp, "sca.s", sv, 3.0) != 0) goto fail; }

    { point_t tv = VINIT_ZERO; vect_t th = {0,0,1};
      if (mk_tor(wdbp, "tor.s", tv, th, 4.0, 1.0) != 0) goto fail; }

    wdb_close(wdbp);
    return BRLCAD_OK;
fail:
    wdb_close(wdbp);
    return BRLCAD_ERROR;
}

/* ---- translate ---------------------------------------------------- */

static void
test_p2_translate_abs(struct ged *gedp)
{
    const char *av[] = { "edit", "sph.s", "translate", "-a", "15", "0", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 7, av) == BRLCAD_OK, "translate -a 15 0 0 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sph.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.v[X], 15.0, NEAR_ENOUGH), "translate -a: sph.s V.x == 15");
        CHECK(NEAR_EQUAL(ell.v[Y],  0.0, NEAR_ENOUGH), "translate -a: sph.s V.y == 0");
    } else { CHECK(0, "translate -a: read_ell(sph.s) succeeded"); }
}

static void
test_p2_translate_rel(struct ged *gedp)
{
    const char *av[] = { "edit", "sph.s", "translate", "-r", "-5", "0", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 7, av) == BRLCAD_OK, "translate -r -5 0 0 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sph.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(ell.v[X], 10.0, NEAR_ENOUGH), "translate -r: sph.s V.x == 10");
    else CHECK(0, "translate -r: read_ell(sph.s) succeeded");
}

static void
test_p2_tra(struct ged *gedp)
{
    const char *av[] = { "edit", "sph.s", "tra", "5", "0", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK, "tra 5 0 0 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sph.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(ell.v[X], 15.0, NEAR_ENOUGH), "tra: sph.s V.x == 15");
    else CHECK(0, "tra: read_ell(sph.s) succeeded");
}

static void
test_p2_translate_from_to(struct ged *gedp)
{
    /* sph.s at (15,0,0); other.s at (20,0,0).  -k sph.s -a other.s → move to (20,0,0). */
    const char *av[] = { "edit", "sph.s", "translate", "-k", "sph.s", "-a", "other.s", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 7, av) == BRLCAD_OK, "translate -k sph.s -a other.s returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sph.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(ell.v[X], 20.0, NEAR_ENOUGH), "translate -k/-a: sph.s V.x == 20");
    else CHECK(0, "translate -k/-a: read_ell(sph.s) succeeded");
}

static void
test_p2_translate_xonly(struct ged *gedp)
{
    /* sph.s at (20,0,0); -r -x 5 → (25,0,0) */
    const char *av[] = { "edit", "sph.s", "translate", "-r", "-x", "5", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK, "translate -r -x 5 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sph.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.v[X], 25.0, NEAR_ENOUGH), "translate -x: sph.s V.x == 25");
        CHECK(NEAR_EQUAL(ell.v[Y],  0.0, NEAR_ENOUGH), "translate -x: sph.s V.y unchanged == 0");
    } else CHECK(0, "translate -x: read_ell(sph.s) succeeded");
}

/* ---- rotate ------------------------------------------------------- */

static void
test_p2_rotate_3angle(struct ged *gedp)
{
    const char *av[] = { "edit", "ell.s", "rotate", "0", "0", "90", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK, "rotate 0 0 90 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.a[X], 0.0, NEAR_ENOUGH), "rotate 0 0 90: ell.s A.x ≈ 0");
        CHECK(NEAR_EQUAL(ell.a[Y], 5.0, NEAR_ENOUGH), "rotate 0 0 90: ell.s A.y ≈ 5");
        CHECK(NEAR_EQUAL(ell.b[X], -2.0, NEAR_ENOUGH), "rotate 0 0 90: ell.s B.x ≈ -2");
    } else CHECK(0, "rotate 0 0 90: read_ell(ell.s) succeeded");
}

static void
test_p2_rotate_undo(struct ged *gedp)
{
    const char *av[] = { "edit", "ell.s", "rotate", "0", "0", "-90", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK, "rotate 0 0 -90 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.a[X], 5.0, NEAR_ENOUGH), "rotate 0 0 -90: ell.s A.x ≈ 5 (undone)");
        CHECK(NEAR_EQUAL(ell.a[Y], 0.0, NEAR_ENOUGH), "rotate 0 0 -90: ell.s A.y ≈ 0 (undone)");
    } else CHECK(0, "rotate 0 0 -90: read_ell(ell.s) succeeded");
}

static void
test_p2_rotate_z_flag(struct ged *gedp)
{
    const char *av[] = { "edit", "ell.s", "rotate", "-z", "45", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 5, av) == BRLCAD_OK, "rotate -z 45 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell.s", &ell) == BRLCAD_OK) {
        fastf_t expected = 5.0 * cos(45.0 * DEG2RAD);
        CHECK(NEAR_EQUAL(ell.a[X], expected, 1e-4), "rotate -z 45: ell.s A.x ≈ 5·cos(45°)");
        CHECK(NEAR_EQUAL(ell.a[Y], expected, 1e-4), "rotate -z 45: ell.s A.y ≈ 5·sin(45°)");
    } else CHECK(0, "rotate -z 45: read_ell(ell.s) succeeded");
}

static void
test_p2_rotate_single_angle(struct ged *gedp)
{
    const char *av[] = { "edit", "ell.s", "rotate", "90", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_OK, "rotate 90 (single angle) returns OK");
}

static void
test_p2_rotate_180_ambiguous(struct ged *gedp)
{
    const char *av[] = { "edit", "ell.s", "rotate", "180", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 4, av);
    CHECK(ret == BRLCAD_ERROR, "rotate 180 (no axis) returns error (ambiguous)");
    bool has_msg = (strstr(bu_vls_cstr(gedp->ged_result_str), "ambiguous") != NULL ||
                    strstr(bu_vls_cstr(gedp->ged_result_str), "axis")      != NULL);
    CHECK(has_msg, "rotate 180 prints ambiguity message");
}

static void
test_p2_rotate_radians(struct ged *gedp)
{
    struct rt_ell_internal before;
    bool have_before = (read_ell(gedp, "ell.s", &before) == BRLCAD_OK);

    const char *av[] = {
        "edit", "ell.s", "rotate", "-R", "0", "0", "1.5707963267948966", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 7, av) == BRLCAD_OK, "rotate -R 0 0 pi/2 returns OK");

    if (have_before) {
        struct rt_ell_internal after;
        if (read_ell(gedp, "ell.s", &after) == BRLCAD_OK) {
            CHECK(NEAR_EQUAL(after.a[X], -before.a[Y], 1e-4), "rotate -R pi/2: A.x ≈ -before.A.y");
            CHECK(NEAR_EQUAL(after.a[Y],  before.a[X], 1e-4), "rotate -R pi/2: A.y ≈  before.A.x");
        } else CHECK(0, "rotate -R: read_ell after rotation succeeded");
    }
}

static void
test_p2_rotate_two_angles(struct ged *gedp)
{
    const char *av[] = { "edit", "ell.s", "rotate", "-45", "45", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 5, av) == BRLCAD_OK, "rotate -45 45 (two-angle) returns OK");
}

/* ---- scale -------------------------------------------------------- */

static void
test_p2_scale_scalar(struct ged *gedp)
{
    const char *av[] = { "edit", "sca.s", "scale", "2", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_OK, "scale 2 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 6.0, NEAR_ENOUGH), "scale 2: sca.s |A| == 6");
    else CHECK(0, "scale 2: read_ell(sca.s) succeeded");
}

static void
test_p2_scale_vector(struct ged *gedp)
{
    const char *av[] = { "edit", "sca.s", "scale", "2", "2", "2", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK, "scale 2 2 2 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 12.0, NEAR_ENOUGH), "scale 2 2 2: sca.s |A| == 12");
    else CHECK(0, "scale 2 2 2: read_ell(sca.s) succeeded");
}

static void
test_p2_scale_from_to(struct ged *gedp)
{
    const char *av[] = {
        "edit", "sca.s", "scale", "-k", "0", "0", "0", "-a", "2", "2", "2", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 11, av) == BRLCAD_OK, "scale -k 0 0 0 -a 2 2 2 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 24.0, NEAR_ENOUGH), "scale -k/-a: sca.s |A| == 24");
    else CHECK(0, "scale -k/-a: read_ell(sca.s) succeeded");
}

static void
test_p2_scale_explicit_r(struct ged *gedp)
{
    /* Ratio model: SCALE=(1,1,1)->(0,0,0) = (1,1,1), FACTOR=2 → effective=2/1=2
     * sca.s |A| was 24 before this call, so after: 24 * 2 = 48. */
    const char *av[] = {
        "edit", "sca.s", "scale", "-k", "0","0","0", "-a","1","1","1", "-r","2", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 13, av) == BRLCAD_OK, "scale -k 0 0 0 -a 1 1 1 -r 2 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 48.0, NEAR_ENOUGH),
              "scale ratio (-k 0 0 0 -a 1 1 1 -r 2): sca.s |A| == 48");
    else CHECK(0, "scale ratio: read_ell(sca.s) failed");
}

static void
test_p2_scale_complex(struct ged *gedp)
{
    /* Full ratio model: SCALE=(7-5, 11-10, -2-15)=(2,1,-17), |per-axis|=(2,1,17)
     * FACTOR=(4,2,34) → effective=(4/2, 2/1, 34/17)=(2,2,2) → uniform 2x scale.
     * sca.s |A| was 48 before this call, so after: 48 * 2 = 96. */
    const char *av[] = {
        "edit", "sca.s", "scale",
        "-k","5","10","15", "-a","7","11","-2", "-r","4","2","34", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 15, av) == BRLCAD_OK, "scale -k 5 10 15 -a 7 11 -2 -r 4 2 34 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 96.0, NEAR_ENOUGH),
              "scale ratio (-k 5 10 15 -a 7 11 -2 -r 4 2 34): sca.s |A| == 96");
    else CHECK(0, "scale ratio complex: read_ell(sca.s) failed");
}

static void
test_p2_scale_zero_error(struct ged *gedp)
{
    const char *av[] = { "edit", "sca.s", "scale", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_ERROR, "scale 0 returns error");
}

/* ---- checkpoint / revert / reset ---------------------------------- */

static void
test_p2_checkpoint(struct ged *gedp)
{
    const char *av[] = { "edit", "tor.s", "checkpoint", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK, "checkpoint returns OK");

    struct db_full_path dfp;
    db_full_path_init(&dfp);
    db_string_to_path(&dfp, gedp->dbip, "tor.s");
    struct rt_edit *s = ged_edit_buf_get(gedp, &dfp);
    CHECK(s != NULL, "checkpoint: edit buffer has entry for tor.s");
    db_free_full_path(&dfp);
}

static void
test_p2_revert(struct ged *gedp)
{
    { const char *av[] = { "edit", "tor.s", "checkpoint", NULL }; ged_exec(gedp, 3, av); }

    { const char *av[] = { "edit", "-i", "tor.s", "translate", "-r", "100", "0", "0", NULL };
      bu_vls_trunc(gedp->ged_result_str, 0);
      CHECK(ged_exec(gedp, 8, av) == BRLCAD_OK, "revert test: -i translate returns OK"); }

    { const char *av[] = { "edit", "tor.s", "revert", NULL };
      bu_vls_trunc(gedp->ged_result_str, 0);
      CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK, "revert returns OK"); }
}

static void
test_p2_reset(struct ged *gedp)
{
    { const char *av[] = { "edit", "tor.s", "checkpoint", NULL }; ged_exec(gedp, 3, av); }

    { const char *av[] = { "edit", "tor.s", "reset", NULL };
      bu_vls_trunc(gedp->ged_result_str, 0);
      CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK, "reset returns OK"); }

    struct db_full_path dfp;
    db_full_path_init(&dfp);
    db_string_to_path(&dfp, gedp->dbip, "tor.s");
    struct rt_edit *s = ged_edit_buf_get(gedp, &dfp);
    CHECK(s == NULL, "reset: buffer entry removed for tor.s");
    db_free_full_path(&dfp);
}

static void
test_p2_revert_no_checkpoint(struct ged *gedp)
{
    { struct db_full_path dfp;
      db_full_path_init(&dfp);
      db_string_to_path(&dfp, gedp->dbip, "sca.s");
      ged_edit_buf_abandon(gedp, &dfp);
      db_free_full_path(&dfp); }

    const char *av[] = { "edit", "sca.s", "revert", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_ERROR, "revert with no buffer entry returns error");
}

/* ---- mat ---------------------------------------------------------- */

static void
test_p2_mat_identity(struct ged *gedp)
{
    struct rt_ell_internal before;
    bool have_before = (read_ell(gedp, "ell.s", &before) == BRLCAD_OK);

    const char *av[] = {
        "edit", "ell.s", "mat",
        "1","0","0","0","0","1","0","0","0","0","1","0","0","0","0","1", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 19, av) == BRLCAD_OK, "mat identity returns OK");

    if (have_before) {
        struct rt_ell_internal after;
        if (read_ell(gedp, "ell.s", &after) == BRLCAD_OK)
            CHECK(NEAR_EQUAL(MAGNITUDE(after.a), MAGNITUDE(before.a), 1e-6),
                  "mat identity: |A| unchanged");
        else CHECK(0, "mat identity: read_ell after succeeded");
    }
}

static void
test_p2_mat_missing_values(struct ged *gedp)
{
    const char *av[] = {
        "edit", "ell.s", "mat",
        "1","0","0","0","0","1","0","0", NULL   /* only 8 of 16 */
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 10, av) == BRLCAD_ERROR, "mat with <16 values returns error");
}


/* ================================================================== *
 * Section A — DbiState null-safety
 * ================================================================== */

static int
create_pa_fixture(const char *path)
{
    struct rt_wdb *wdbp = wdb_fopen(path);
    if (!wdbp)
        return BRLCAD_ERROR;

    point_t sp = {10.0, 0.0, 0.0};
    if (mk_sph(wdbp, "pa_sph.s", sp, 2.0) != 0) goto fail;

    { point_t ev = VINIT_ZERO;
      vect_t ea = {5,0,0}, eb = {0,2,0}, ec = {0,0,3};
      if (mk_ell(wdbp, "pa_ell.s", ev, ea, eb, ec) != 0) goto fail; }

    { point_t sv = VINIT_ZERO;
      if (mk_sph(wdbp, "pa_sca.s", sv, 3.0) != 0) goto fail; }

    wdb_close(wdbp);
    return BRLCAD_OK;
fail:
    wdb_close(wdbp);
    return BRLCAD_ERROR;
}

static void
test_pa_translate_abs(struct ged *gedp)
{
    const char *av[] = { "edit", "pa_sph.s", "translate", "-a", "15", "0", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 7, av) == BRLCAD_OK, "no-DbiState translate -a returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "pa_sph.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(ell.v[X], 15.0, NEAR_ENOUGH),
              "no-DbiState translate -a: pa_sph.s V.x == 15");
    else CHECK(0, "no-DbiState translate -a: read_ell succeeded");
}

static void
test_pa_translate_rel(struct ged *gedp)
{
    const char *av[] = { "edit", "pa_sph.s", "translate", "-r", "-5", "0", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 7, av) == BRLCAD_OK, "no-DbiState translate -r returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "pa_sph.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(ell.v[X], 10.0, NEAR_ENOUGH),
              "no-DbiState translate -r: pa_sph.s V.x == 10 (restored)");
    else CHECK(0, "no-DbiState translate -r: read_ell succeeded");
}

static void
test_pa_rotate(struct ged *gedp)
{
    const char *av[] = { "edit", "pa_ell.s", "rotate", "0", "0", "90", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK, "no-DbiState rotate 0 0 90 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "pa_ell.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.a[X], 0.0, NEAR_ENOUGH), "no-DbiState rotate: pa_ell.s A.x ≈ 0");
        CHECK(NEAR_EQUAL(ell.a[Y], 5.0, NEAR_ENOUGH), "no-DbiState rotate: pa_ell.s A.y ≈ 5");
    } else CHECK(0, "no-DbiState rotate: read_ell succeeded");
}

static void
test_pa_scale(struct ged *gedp)
{
    const char *av[] = { "edit", "pa_sca.s", "scale", "2", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_OK, "no-DbiState scale 2 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "pa_sca.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 6.0, NEAR_ENOUGH),
              "no-DbiState scale 2: pa_sca.s |A| == 6");
    else CHECK(0, "no-DbiState scale 2: read_ell succeeded");
}

static void
test_pa_S_flag_no_crash(struct ged *gedp)
{
    const char *av[] = { "edit", "-S", "translate", "-r", "1", "0", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    ged_exec(gedp, 7, av);
    CHECK(1, "no-DbiState -S flag does not crash");
}

static void
test_pa_unknown_obj(struct ged *gedp)
{
    const char *av[] = { "edit", "nonexistent.s", "translate", "-r", "1", "0", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 7, av) == BRLCAD_ERROR,
          "no-DbiState unknown object returns error");
}


/* ================================================================== *
 * Section C — rotate axis-mode, scale -c, per-axis scale
 * ================================================================== */

/**
 * Phase C fixture:
 *   ell.s   — ell at origin, A=(5,0,0), B=(0,2,0), C=(0,0,3)  (rotate axis tests)
 *   sca2.s  — ell at origin, A=(6,0,0), B=(0,3,0), C=(0,0,2)  (per-axis scale)
 *   ctr.s   — sphere at (10,0,0), r=2                          (center-based tests)
 */
static int
create_pc_fixture(const char *path)
{
    struct rt_wdb *wdbp = wdb_fopen(path);
    if (!wdbp)
        return BRLCAD_ERROR;

    { point_t ev = VINIT_ZERO;
      vect_t ea = {5,0,0}, eb = {0,2,0}, ec = {0,0,3};
      if (mk_ell(wdbp, "ell.s", ev, ea, eb, ec) != 0) goto fail; }

    { point_t v = VINIT_ZERO;
      vect_t a = {6,0,0}, b = {0,3,0}, c = {0,0,2};
      if (mk_ell(wdbp, "sca2.s", v, a, b, c) != 0) goto fail; }

    { point_t cv = {10.0, 0.0, 0.0};
      if (mk_sph(wdbp, "ctr.s", cv, 2.0) != 0) goto fail; }

    wdb_close(wdbp);
    return BRLCAD_OK;
fail:
    wdb_close(wdbp);
    return BRLCAD_ERROR;
}

/* RC1: rotate -k 0 0 0 -a 0 0 1 -d 90 */
static void
test_pc_rotate_axis_z90(struct ged *gedp)
{
    { const char *av[] = { "edit","ell.s","rotate","0","0","0",NULL }; ged_exec(gedp,6,av); }

    const char *av[] = {
        "edit","ell.s","rotate","-k","0","0","0","-a","0","0","1","-d","90",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 13, av) == BRLCAD_OK, "rotate -k 0 0 0 -a 0 0 1 -d 90 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.a[X], 0.0, NEAR_ENOUGH), "axis rotate Z 90: ell.s A.x ≈ 0");
        CHECK(NEAR_EQUAL(ell.a[Y], 5.0, NEAR_ENOUGH), "axis rotate Z 90: ell.s A.y ≈ 5");
        CHECK(NEAR_EQUAL(ell.a[Z], 0.0, NEAR_ENOUGH), "axis rotate Z 90: ell.s A.z ≈ 0");
    } else CHECK(0, "axis rotate Z 90: read_ell(ell.s) succeeded");
}

/* RC2: rotate -k 0 0 0 -r 0 0 1 -d 90 (relative axis offset, same result) */
static void
test_pc_rotate_axis_z90_rel(struct ged *gedp)
{
    const char *av[] = {
        "edit","ell.s","rotate","-k","0","0","0","-r","0","0","1","-d","90",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 13, av) == BRLCAD_OK, "rotate -k 0 0 0 -r 0 0 1 -d 90 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.a[X], -5.0, NEAR_ENOUGH), "axis rotate Z 90 (rel): ell.s A.x ≈ -5");
        CHECK(NEAR_EQUAL(ell.a[Y],  0.0, NEAR_ENOUGH), "axis rotate Z 90 (rel): ell.s A.y ≈ 0");
    } else CHECK(0, "axis rotate Z 90 (rel): read_ell(ell.s) succeeded");
}

/* RC3: rotate ctr.s 90° around X-axis; center should stay at (10,0,0) */
static void
test_pc_rotate_axis_x90(struct ged *gedp)
{
    const char *av[] = {
        "edit","ctr.s","rotate","-k","0","0","0","-a","1","0","0","-d","90",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 13, av) == BRLCAD_OK, "rotate -k 0 0 0 -a 1 0 0 -d 90 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ctr.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.v[X], 10.0, NEAR_ENOUGH), "axis rotate X 90: ctr.s V.x ≈ 10");
        CHECK(NEAR_EQUAL(ell.v[Y],  0.0, NEAR_ENOUGH), "axis rotate X 90: ctr.s V.y ≈ 0");
        CHECK(NEAR_EQUAL(ell.v[Z],  0.0, NEAR_ENOUGH), "axis rotate X 90: ctr.s V.z ≈ 0");
    } else CHECK(0, "axis rotate X 90: read_ell(ctr.s) succeeded");
}

/* RC4: rotate ctr.s 90° around Z with center at its own position → center unchanged */
static void
test_pc_rotate_euler_center(struct ged *gedp)
{
    const char *av[] = {
        "edit","ctr.s","rotate","-c","10","0","0","0","0","90",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 10, av) == BRLCAD_OK, "rotate -c 10 0 0  0 0 90 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ctr.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.v[X], 10.0, NEAR_ENOUGH), "rotate euler -c 10 0 0: ctr.s V.x ≈ 10");
        CHECK(NEAR_EQUAL(ell.v[Y],  0.0, NEAR_ENOUGH), "rotate euler -c 10 0 0: ctr.s V.y ≈ 0");
        CHECK(NEAR_EQUAL(ell.v[Z],  0.0, NEAR_ENOUGH), "rotate euler -c 10 0 0: ctr.s V.z ≈ 0");
    } else CHECK(0, "rotate euler -c center: read_ell(ctr.s) succeeded");
}

/* RC5: axis-mode with missing angle → error */
static void
test_pc_rotate_axis_missing_angle(struct ged *gedp)
{
    const char *av[] = {
        "edit","ell.s","rotate","-k","0","0","0","-a","0","0","1",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 11, av) == BRLCAD_ERROR,
          "rotate axis mode without angle returns error");
    const char *msg = bu_vls_cstr(gedp->ged_result_str);
    CHECK((strstr(msg,"missing") != NULL || strstr(msg,"angle") != NULL),
          "rotate axis mode without angle prints helpful message");
}

/* SC1: scale -c 0 0 0 2 */
static void
test_pc_scale_uniform_center(struct ged *gedp)
{
    const char *av[] = { "edit","sca2.s","scale","-c","0","0","0","2",NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 8, av) == BRLCAD_OK, "scale -c 0 0 0 2 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca2.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.a[X], 12.0, NEAR_ENOUGH), "scale -c: sca2.s A.x ≈ 12");
        CHECK(NEAR_EQUAL(ell.b[Y],  6.0, NEAR_ENOUGH), "scale -c: sca2.s B.y ≈ 6");
        CHECK(NEAR_EQUAL(ell.c[Z],  4.0, NEAR_ENOUGH), "scale -c: sca2.s C.z ≈ 4");
    } else CHECK(0, "scale -c: read_ell(sca2.s) succeeded");
}

/* SC2: scale -c 0 0 0 0.5 (undo SC1) */
static void
test_pc_scale_center_halve(struct ged *gedp)
{
    const char *av[] = { "edit","sca2.s","scale","-c","0","0","0","0.5",NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 8, av) == BRLCAD_OK, "scale -c 0 0 0 0.5 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca2.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.a[X], 6.0, NEAR_ENOUGH), "scale -c 0.5: sca2.s A.x ≈ 6 (restored)");
        CHECK(NEAR_EQUAL(ell.b[Y], 3.0, NEAR_ENOUGH), "scale -c 0.5: sca2.s B.y ≈ 3 (restored)");
    } else CHECK(0, "scale -c 0.5: read_ell(sca2.s) succeeded");
}

/* SA1: scale 2 2 2 (three equal — still uniform) */
static void
test_pc_scale_three_equal(struct ged *gedp)
{
    const char *av[] = { "edit","sca2.s","scale","2","2","2",NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK, "scale 2 2 2 (uniform via 3 equal) returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca2.s", &ell) == BRLCAD_OK)
        CHECK(NEAR_EQUAL(ell.a[X], 12.0, NEAR_ENOUGH), "scale 2 2 2: sca2.s A.x ≈ 12");
    else CHECK(0, "scale 2 2 2: read_ell(sca2.s) succeeded");
}

/* SA2: scale 1 1 0.5 (anisotropic — halve Z only) */
static void
test_pc_scale_anisotropic(struct ged *gedp)
{
    /* After SA1: A=(12,0,0), B=(0,6,0), C=(0,0,4) */
    const char *av[] = { "edit","sca2.s","scale","1","1","0.5",NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK, "scale 1 1 0.5 (anisotropic Z) returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca2.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(ell.a[X], 12.0, NEAR_ENOUGH), "scale anisotropic: A.x unchanged (≈ 12)");
        CHECK(NEAR_EQUAL(ell.b[Y],  6.0, NEAR_ENOUGH), "scale anisotropic: B.y unchanged (≈ 6)");
        CHECK(NEAR_EQUAL(ell.c[Z],  2.0, NEAR_ENOUGH), "scale anisotropic: C.z halved (≈ 2)");
    } else CHECK(0, "scale anisotropic: read_ell(sca2.s) succeeded");
}

/* SA3: scale 0 1 1 → error */
static void
test_pc_scale_anisotropic_zero_error(struct ged *gedp)
{
    const char *av[] = { "edit","sca2.s","scale","0","1","1",NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_ERROR, "scale 0 1 1 (zero factor) returns error");
}


/* ================================================================== *
 * Section D — New design completions (edit2.cpp maturity):
 *   D1: translate -k with coordinate positions
 *   D2: translate -k . (self-reference as FROM)
 *   D3: translate per-component object extraction (-z ref.s)
 *   D4: rotate -c . (self-center rotation)
 *   D5: scale -c . (scale from own center)
 *   D6: rotate implicit angle from ANGLE_FROM→ANGLE_TO
 *   D7: rotate second -k/-a pair for explicit angle references
 * ================================================================== */

/**
 * Section D fixture:
 *   anchor.s — sphere at (0,0,0), r=1      (fixed reference origin)
 *   sph.s    — sphere at (10,0,0), r=2     (translate target)
 *   ref.s    — sphere at (0,7,3), r=1      (component-extraction reference)
 *   ell.s    — ell at origin, A=(5,0,0)    (rotate target)
 *   ctr.s    — sphere at (10,0,0), r=2     (rotate self-center target)
 *   sca.s    — sphere at origin, r=4       (scale target)
 */
static int
create_pd_fixture(const char *path)
{
    struct rt_wdb *wdbp = wdb_fopen(path);
    if (!wdbp)
	return BRLCAD_ERROR;

    { point_t v = VINIT_ZERO;
      if (mk_sph(wdbp, "anchor.s", v, 1.0) != 0) goto fail; }

    { point_t v = {10.0, 0.0, 0.0};
      if (mk_sph(wdbp, "sph.s", v, 2.0) != 0) goto fail; }

    { point_t v = {0.0, 7.0, 3.0};
      if (mk_sph(wdbp, "ref.s", v, 1.0) != 0) goto fail; }

    { point_t v = VINIT_ZERO;
      vect_t a = {5,0,0}, b = {0,2,0}, c = {0,0,3};
      if (mk_ell(wdbp, "ell.s", v, a, b, c) != 0) goto fail; }

    { point_t v = {10.0, 0.0, 0.0};
      if (mk_sph(wdbp, "ctr.s", v, 2.0) != 0) goto fail; }

    { point_t v = VINIT_ZERO;
      vect_t a = {5,0,0}, b = {0,2,0}, c = {0,0,3};
      if (mk_ell(wdbp, "ell2.s", v, a, b, c) != 0) goto fail; }

    { point_t v = VINIT_ZERO;
      vect_t a = {5,0,0}, b = {0,2,0}, c = {0,0,3};
      if (mk_ell(wdbp, "ell3.s", v, a, b, c) != 0) goto fail; }

    { point_t v = VINIT_ZERO;
      if (mk_sph(wdbp, "sca.s", v, 4.0) != 0) goto fail; }

    wdb_close(wdbp);
    return BRLCAD_OK;
fail:
    wdb_close(wdbp);
    return BRLCAD_ERROR;
}


/* D1: translate -k with explicit coordinate position (not object name) */
static void
test_pd_translate_k_coords(struct ged *gedp)
{
    /* sph.s starts at (10,0,0).  -k 10 0 0 -a 20 0 0: move by (10,0,0) */
    const char *av[] = {
	"edit","sph.s","translate","-k","10","0","0","-a","20","0","0",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 11, av) == BRLCAD_OK,
	  "translate -k 10 0 0 -a 20 0 0 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sph.s", &ell) == BRLCAD_OK) {
	CHECK(NEAR_EQUAL(ell.v[X], 20.0, NEAR_ENOUGH),
	      "translate -k coord: sph.s V.x == 20");
    } else {
	CHECK(0, "translate -k coord: read_ell(sph.s) succeeded");
    }
}

/* Reset sph.s to (10,0,0) for subsequent tests */
static void reset_pd_sph(struct ged *gedp)
{
    const char *av[] = {"edit","sph.s","translate","-a","10","0","0",NULL};
    ged_exec(gedp, 7, av);
}

/* D2: translate -k . (self-reference: FROM = own keypoint) */
static void
test_pd_translate_k_self(struct ged *gedp)
{
    /* sph.s at (10,0,0).  -k . means FROM=own_keypoint=(10,0,0); with -a 20 0 0
     * as TO, delta = (10,0,0), target = (20,0,0). */
    const char *av[] = {
	"edit","sph.s","translate","-k",".","20","0","0",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 8, av) == BRLCAD_OK,
	  "translate -k . 20 0 0 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sph.s", &ell) == BRLCAD_OK) {
	/* Without -a flag: the positional "20 0 0" is a relative delta, and
	 * -k . (FROM=own) is used only when combined with an explicit TO ref.
	 * With no -a, the mode is relative: delta=(20,0,0), target=(30,0,0). */
	CHECK(NEAR_EQUAL(ell.v[X], 30.0, NEAR_ENOUGH),
	      "translate -k . rel: sph.s V.x == 30 (relative, FROM=own)");
    } else {
	CHECK(0, "translate -k . rel: read_ell(sph.s) succeeded");
    }
}

/* D3: translate per-component object extraction (-a -z ref.s) */
static void
test_pd_translate_component_obj(struct ged *gedp)
{
    /* sph.s at (10,0,0); ref.s at (0,7,3).
     * -a -z ref.s: absolute Z = ref.s.z = 3, keep own X=10 and Y=0. */
    const char *av[] = {
	"edit","sph.s","translate","-a","-z","ref.s",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
	  "translate -a -z ref.s returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sph.s", &ell) == BRLCAD_OK) {
	CHECK(NEAR_EQUAL(ell.v[X], 10.0, NEAR_ENOUGH),
	      "translate -a -z ref.s: V.x unchanged == 10");
	CHECK(NEAR_EQUAL(ell.v[Y],  0.0, NEAR_ENOUGH),
	      "translate -a -z ref.s: V.y unchanged == 0");
	CHECK(NEAR_EQUAL(ell.v[Z],  3.0, NEAR_ENOUGH),
	      "translate -a -z ref.s: V.z == ref.s.z == 3");
    } else {
	CHECK(0, "translate -a -z ref.s: read_ell(sph.s) succeeded");
    }
}

/* D3b: translate -a -y ref.s (extract Y component) */
static void
test_pd_translate_component_obj_y(struct ged *gedp)
{
    /* sph.s now at (10,0,3) after D3.  ref.s at (0,7,3).
     * -a -y ref.s: absolute Y = ref.s.y = 7, keep own X and Z. */
    const char *av[] = {
	"edit","sph.s","translate","-a","-y","ref.s",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
	  "translate -a -y ref.s returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sph.s", &ell) == BRLCAD_OK) {
	CHECK(NEAR_EQUAL(ell.v[X], 10.0, NEAR_ENOUGH),
	      "translate -a -y ref.s: V.x unchanged == 10");
	CHECK(NEAR_EQUAL(ell.v[Y],  7.0, NEAR_ENOUGH),
	      "translate -a -y ref.s: V.y == ref.s.y == 7");
	CHECK(NEAR_EQUAL(ell.v[Z],  3.0, NEAR_ENOUGH),
	      "translate -a -y ref.s: V.z unchanged == 3");
    } else {
	CHECK(0, "translate -a -y ref.s: read_ell(sph.s) succeeded");
    }
}

/* D4: rotate -c . (self-center: pivot on own keypoint) */
static void
test_pd_rotate_c_self(struct ged *gedp)
{
    /* ctr.s is at (10,0,0).  Rotate 90° around Z with -c . → center stays
     * at own keypoint (10,0,0).  A sphere's keypoint is its center, so
     * the center is unaffected, and interior axes rotate (trivially no-op
     * geometry change for a sphere).  We verify the command succeeds. */
    const char *av[] = {
	"edit","ctr.s","rotate","-c",".","0","0","90",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 9, av) == BRLCAD_OK,
	  "rotate -c . 0 0 90 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ctr.s", &ell) == BRLCAD_OK) {
	/* Center of a sphere should not move when rotating about its own center */
	CHECK(NEAR_EQUAL(ell.v[X], 10.0, NEAR_ENOUGH),
	      "rotate -c .: ctr.s V.x unchanged == 10");
	CHECK(NEAR_EQUAL(ell.v[Y],  0.0, NEAR_ENOUGH),
	      "rotate -c .: ctr.s V.y unchanged == 0");
	CHECK(NEAR_EQUAL(ell.v[Z],  0.0, NEAR_ENOUGH),
	      "rotate -c .: ctr.s V.z unchanged == 0");
    } else {
	CHECK(0, "rotate -c .: read_ell(ctr.s) succeeded");
    }
}

/* D4b: rotate -c . in axis mode */
static void
test_pd_rotate_axis_c_self(struct ged *gedp)
{
    /* ell.s at origin with A=(5,0,0) at the start of section D.
     * No prior test in section D has touched ell.s.
     * Rotate 90° around Z-axis with -c . → pivot at own keypoint (origin).
     * A should go from (5,0,0) to (0,5,0). */
    const char *av[] = {
	"edit","ell.s","rotate","-k","0","0","0","-a","0","0","1","-c",".","90",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 14, av) == BRLCAD_OK,
	  "rotate -k 0 0 0 -a 0 0 1 -c . 90 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell.s", &ell) == BRLCAD_OK) {
	CHECK(NEAR_EQUAL(ell.a[X], 0.0, NEAR_ENOUGH),
	      "rotate axis -c .: ell.s A.x ≈ 0");
	CHECK(NEAR_EQUAL(ell.a[Y], 5.0, NEAR_ENOUGH),
	      "rotate axis -c .: ell.s A.y ≈ 5");
    } else {
	CHECK(0, "rotate axis -c .: read_ell(ell.s) succeeded");
    }
}

/* D5: scale -c . (scale about own center) */
static void
test_pd_scale_c_self(struct ged *gedp)
{
    /* sca.s at (0,0,0), r=4.  Scale 2 from own center: r → 8. */
    const char *av[] = {
	"edit","sca.s","scale","-c",".","2",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
	  "scale -c . 2 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca.s", &ell) == BRLCAD_OK) {
	CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 8.0, NEAR_ENOUGH),
	      "scale -c . 2: sca.s |A| == 8");
    } else {
	CHECK(0, "scale -c . 2: read_ell(sca.s) succeeded");
    }
}

/* D5b: scale -c . anisotropic */
static void
test_pd_scale_c_self_aniso(struct ged *gedp)
{
    /* sca.s |A|=8 after D5.  Scale 0.5 0.5 0.5 from own center → |A|=4. */
    const char *av[] = {
	"edit","sca.s","scale","-c",".","0.5","0.5","0.5",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 8, av) == BRLCAD_OK,
	  "scale -c . 0.5 0.5 0.5 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "sca.s", &ell) == BRLCAD_OK) {
	CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 4.0, NEAR_ENOUGH),
	      "scale -c . 0.5 0.5 0.5: sca.s |A| ≈ 4 (restored)");
    } else {
	CHECK(0, "scale -c . aniso: read_ell(sca.s) succeeded");
    }
}

/* D6: rotate implicit angle — single -k/-a pair, no -d
 *
 * ell2.s is a fresh ellipsoid at origin with A=(5,0,0) (separate from ell.s
 * which D4b rotates).
 *
 * Single-pair example:
 *   -k (1,0,0) -a (0,0,1):
 *     axis_dir = normalize((0,0,1)-(1,0,0)) = (-1,0,1)/√2
 *     angle_from defaults to axis_from = (1,0,0)
 *     angle_to  defaults to axis_to   = (0,0,1)
 *     center defaults to ell2.s keypoint = (0,0,0)
 *     vf_proj and vt_proj are non-zero (axis_from/to not on the axis) →
 *     implicit angle is computed and applied.
 */
static void
test_pd_rotate_implicit_angle_single_pair(struct ged *gedp)
{
    const char *av[] = {
	"edit","ell2.s","rotate","-k","1","0","0","-a","0","0","1",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 11, av);
    /* The angle derivation from projected arc should succeed for this
     * configuration (neither reference lies on the axis). */
    CHECK(ret == BRLCAD_OK,
	  "rotate -k 1 0 0 -a 0 0 1 (implicit angle, single pair) returns OK");
}

/* D6b: implicit angle where reference lies exactly on the axis → error */
static void
test_pd_rotate_implicit_angle_on_axis(struct ged *gedp)
{
    /* axis_dir = Z = (0,0,1).  angle_from defaults to axis_from = (0,0,0).
     * (0,0,0) − center(0,0,0) = (0,0,0) → projection is zero vector → error. */
    const char *av[] = {
	"edit","ell2.s","rotate","-k","0","0","0","-a","0","0","1",NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 11, av);
    /* axis_from = (0,0,0) = center → vf = (0,0,0) → |vf_proj| = 0 →
     * "reference lies on axis" error. */
    CHECK(ret == BRLCAD_ERROR,
	  "rotate -k 0 0 0 -a 0 0 1 (reference on axis) returns error");
}

/* D7: rotate two -k/-a pairs — explicit ANGLE_FROM/ANGLE_TO
 *
 * ell2.s at origin with A=(5,0,0) (state after D6 applies some implicit
 * rotation; we use a fresh "ell3.s" to keep tests independent).
 *
 * Actually we add ell3.s to the fixture for complete isolation.
 * If ell3.s is not in the fixture, fall back: just verify OK return.
 *
 * Two-pair command:
 *   First  pair: axis_from=(0,0,0), axis_to=(0,0,1) → rotation axis = +Z
 *   Second pair: angle_from=(1,0,0), angle_to=(0,1,0)
 *     proj(angle_from) = (1,0,0) ⊥ Z → keeps (1,0,0)
 *     proj(angle_to)   = (0,1,0) ⊥ Z → keeps (0,1,0)
 *     angle = atan2(dot(Z, cross((1,0,0),(0,1,0))), dot((1,0,0),(0,1,0)))
 *           = atan2(dot(Z,(0,0,1)), 0) = atan2(1,0) = 90°
 *
 * ell3.s A=(5,0,0) after 90° Z rotation → A=(0,5,0).
 */
static void
test_pd_rotate_implicit_angle_two_pairs(struct ged *gedp)
{
    const char *av[] = {
	"edit","ell3.s","rotate",
	"-k","0","0","0","-a","0","0","1",   /* axis: from origin up Z */
	"-k","1","0","0","-a","0","1","0",   /* angle ref: X→Y = 90° */
	NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 19, av) == BRLCAD_OK,
	  "rotate two-pair implicit angle returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell3.s", &ell) == BRLCAD_OK) {
	CHECK(NEAR_EQUAL(ell.a[X], 0.0, 1e-4),
	      "rotate two-pair: ell3.s A.x ≈ 0 (after 90° Z)");
	CHECK(NEAR_EQUAL(ell.a[Y], 5.0, 1e-4),
	      "rotate two-pair: ell3.s A.y ≈ 5 (after 90° Z)");
	CHECK(NEAR_EQUAL(ell.a[Z], 0.0, 1e-4),
	      "rotate two-pair: ell3.s A.z ≈ 0");
    } else {
	CHECK(0, "rotate two-pair: read_ell(ell3.s) succeeded");
    }
}

/* D7b: rotate two pairs with reversed angle references → -90° result */
static void
test_pd_rotate_implicit_angle_reversed(struct ged *gedp)
{
    /* ell3.s is now at A≈(0,5,0) after D7.
     * Same axis (Z), but angle ref reversed: (0,1,0)→(1,0,0) = -90°.
     * Result: A should go back to ≈(5,0,0). */
    const char *av[] = {
	"edit","ell3.s","rotate",
	"-k","0","0","0","-a","0","0","1",
	"-k","0","1","0","-a","1","0","0",
	NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 19, av) == BRLCAD_OK,
	  "rotate two-pair reversed angle returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell3.s", &ell) == BRLCAD_OK) {
	CHECK(NEAR_EQUAL(ell.a[X], 5.0, 1e-4),
	      "rotate two-pair reversed: ell3.s A.x ≈ 5 (restored)");
	CHECK(NEAR_EQUAL(ell.a[Y], 0.0, 1e-4),
	      "rotate two-pair reversed: ell3.s A.y ≈ 0 (restored)");
    } else {
	CHECK(0, "rotate two-pair reversed: read_ell(ell3.s) succeeded");
    }
}


/* ================================================================== *
 * Section 3 — Descriptor-driven per-primitive editing (Phase 3)
 * ================================================================== */

/**
 * Helper: read rt_tor_internal for a torus by name from the database.
 * Caller must *not* free the returned data — the idb_ptr points into a
 * stack copy that is released by the caller after use.
 */
static int
read_tor(struct ged *gedp, const char *name, struct rt_tor_internal *out)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
        return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
        return BRLCAD_ERROR;

    if (intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_TOR) {
        rt_db_free_internal(&intern);
        return BRLCAD_ERROR;
    }

    *out = *(struct rt_tor_internal *)intern.idb_ptr;
    intern.idb_ptr = NULL;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}


/* Section 3 uses the Phase 0 fixture (tor.s + ell.s are already there) */

/* 3-0: descriptor-driven edit — change torus major radius (r1) via slug */
static void
test_p3_tor_set_radius_1(struct ged *gedp)
{
    const char *av[] = { "edit", "tor.s", "set_radius_1", "12.0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_OK,
          "tor set_radius_1 12.0 returns OK");
    struct rt_tor_internal tor;
    if (read_tor(gedp, "tor.s", &tor) == BRLCAD_OK) {
        /* r_a is stored in base units (mm); compare with 12.0 */
        CHECK(NEAR_EQUAL(tor.r_a, 12.0, 0.1),
              "tor: r_a ≈ 12.0 after set_radius_1 12.0");
    } else {
        CHECK(0, "tor: read_tor succeeded after set_radius_1");
    }
}

/* 3-1: change torus minor radius (r2) via slug */
static void
test_p3_tor_set_radius_2(struct ged *gedp)
{
    const char *av[] = { "edit", "tor.s", "set_radius_2", "2.5", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_OK,
          "tor set_radius_2 2.5 returns OK");
    struct rt_tor_internal tor;
    if (read_tor(gedp, "tor.s", &tor) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(tor.r_h, 2.5, 0.1),
              "tor: r_h ≈ 2.5 after set_radius_2 2.5");
    } else {
        CHECK(0, "tor: read_tor succeeded after set_radius_2");
    }
}

/* 3-2: also accept param name "r1" as an alias for "set_radius_1" */
static void
test_p3_tor_r1_alias(struct ged *gedp)
{
    const char *av[] = { "edit", "tor.s", "r1", "15.0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_OK,
          "tor r1 15.0 (param-name alias) returns OK");
    struct rt_tor_internal tor;
    if (read_tor(gedp, "tor.s", &tor) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(tor.r_a, 15.0, 0.1),
              "tor: r_a ≈ 15.0 after r1 alias");
    } else {
        CHECK(0, "tor: read_tor succeeded after r1 alias");
    }
}

static void
test_p3_tor_invalid_radii(struct ged *gedp)
{
    const struct {
	const char *operation;
	const char *value;
	const char *message;
    } cases[] = {
	{"r1", "1", "tor rejects a major radius below its minor radius"},
	{"r2", "20", "tor rejects a minor radius above its major radius"}
    };

    for (const auto &c : cases) {
	struct rt_tor_internal before, after;
	int have_before = read_tor(gedp, "tor.s", &before);
	const char *argv[] = {"edit", "tor.s", c.operation, c.value, NULL};
	int ret = ged_exec(gedp, 4, argv);
	int have_after = read_tor(gedp, "tor.s", &after);
	CHECK(have_before == BRLCAD_OK && ret == BRLCAD_ERROR &&
	      have_after == BRLCAD_OK &&
	      NEAR_EQUAL(before.r_a, after.r_a, NEAR_ENOUGH) &&
	      NEAR_EQUAL(before.r_h, after.r_h, NEAR_ENOUGH), c.message);
    }
}

/* 3-3: ell set_a — change semi-axis A magnitude */
static void
test_p3_ell_set_a(struct ged *gedp)
{
    const char *av[] = { "edit", "ell.s", "set_a", "6.0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_OK,
          "ell set_a 6.0 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 6.0, 0.1),
              "ell: |A| ≈ 6.0 after set_a 6.0");
    } else {
        CHECK(0, "ell: read_ell succeeded after set_a");
    }
}

/* 3-4: ell "a" param-name alias for set_a */
static void
test_p3_ell_a_alias(struct ged *gedp)
{
    const char *av[] = { "edit", "ell.s", "a", "7.0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_OK,
          "ell a 7.0 (param-name alias) returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell.s", &ell) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(MAGNITUDE(ell.a), 7.0, 0.1),
              "ell: |A| ≈ 7.0 after 'a 7.0' alias");
    } else {
        CHECK(0, "ell: read_ell succeeded after 'a' alias");
    }
}

/* 3-5: ell set_a_b_c — uniform scale all three semi-axes */
static void
test_p3_ell_set_abc(struct ged *gedp)
{
    const char *av[] = { "edit", "ell.s", "set_a_b_c", "4.0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, av) == BRLCAD_OK,
          "ell set_a_b_c 4.0 returns OK");
    struct rt_ell_internal ell;
    if (read_ell(gedp, "ell.s", &ell) == BRLCAD_OK) {
        /* All three semi-axes should be equal in magnitude after uniform scale */
        double ma = MAGNITUDE(ell.a);
        double mb = MAGNITUDE(ell.b);
        double mc = MAGNITUDE(ell.c);
        CHECK(NEAR_EQUAL(ma, mb, 0.2),
              "ell: |A| ≈ |B| after set_a_b_c");
        CHECK(NEAR_EQUAL(mb, mc, 0.2),
              "ell: |B| ≈ |C| after set_a_b_c");
    } else {
        CHECK(0, "ell: read_ell succeeded after set_a_b_c");
    }
}

/* 3-6: 'edit tor --list-ops' now emits human-readable help (not JSON) */
static void
test_p3_list_ops_tor(struct ged *gedp)
{
    const char *av[] = { "edit", "tor", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit tor --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strlen(out) > 10,
          "edit tor --list-ops output is non-empty");
    CHECK(out && strstr(out, "Torus") != NULL,
          "edit tor --list-ops (human) mentions 'Torus'");
    CHECK(out && strstr(out, "set_radius") != NULL,
          "edit tor --list-ops (human) lists 'set_radius'");
    CHECK(out && strstr(out, "r1") != NULL,
          "edit tor --list-ops (human) lists short alias 'r1'");
    /* Must NOT be raw JSON */
    CHECK(out && strstr(out, "\"prim_type\"") == NULL,
          "edit tor --list-ops (human) does not contain raw JSON prim_type key");
}

/* 3-6b: 'edit tor --list-ops=json' emits JSON descriptor */
static void
test_p3_list_ops_tor_json(struct ged *gedp)
{
    const char *av[] = { "edit", "tor", "--list-ops=json", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit tor --list-ops=json returns OK");
    const char *json = bu_vls_cstr(gedp->ged_result_str);
    CHECK(json && strlen(json) > 10,
          "edit tor --list-ops=json output is non-empty");
    CHECK(json && strstr(json, "prim_type") != NULL,
          "edit tor --list-ops=json contains 'prim_type' JSON key");
    CHECK(json && strstr(json, "\"tor\"") != NULL,
          "edit tor --list-ops=json contains '\"tor\"'");
    CHECK(json && strstr(json, "canonical_name") != NULL,
          "edit tor --list-ops=json contains canonical_name");
    CHECK(json && strstr(json, "aliases") != NULL,
          "edit tor --list-ops=json contains aliases");
    CHECK(json && strstr(json, "\"set_radius_1\"") != NULL,
          "edit tor --list-ops=json includes canonical set_radius_1");
    CHECK(json && strstr(json, "\"r1\"") != NULL,
          "edit tor --list-ops=json includes alias r1");
}

/* 3-7: 'edit tor' (type-name help) prints category-grouped info */
static void
test_p3_type_help_tor(struct ged *gedp)
{
    const char *av[] = { "edit", "tor", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 2, av) == BRLCAD_OK,
          "edit tor (type help) returns OK");
    const char *help = bu_vls_cstr(gedp->ged_result_str);
    CHECK(help && strlen(help) > 10,
          "edit tor help output is non-empty");
    CHECK(help && strstr(help, "Torus") != NULL,
          "edit tor help mentions 'Torus'");
}

/* 3-8: unknown op for a descriptor primitive gives error + prim help */
static void
test_p3_unknown_prim_op(struct ged *gedp)
{
    const char *av[] = { "edit", "tor.s", "no_such_op", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_ERROR,
          "edit tor.s no_such_op returns BRLCAD_ERROR");
    const char *msg = bu_vls_cstr(gedp->ged_result_str);
    CHECK(msg && strlen(msg) > 0,
          "edit tor.s no_such_op prints an error message");
}

/* 3-9: missing value for a scalar param gives error */
static void
test_p3_missing_param(struct ged *gedp)
{
    const char *av[] = { "edit", "tor.s", "set_radius_1", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_ERROR,
          "edit tor.s set_radius_1 (no value) returns BRLCAD_ERROR");
}

/* 3-10: 'edit ell --list-ops' emits human-readable help */
static void
test_p3_list_ops_ell(struct ged *gedp)
{
    const char *av[] = { "edit", "ell", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit ell --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strstr(out, "Ellipsoid") != NULL,
          "edit ell --list-ops (human) mentions 'Ellipsoid'");
    CHECK(out && strstr(out, "\"prim_type\"") == NULL,
          "edit ell --list-ops (human) does not contain raw JSON");
}

/* 3-10b: 'edit ell --list-ops=json' emits JSON */
static void
test_p3_list_ops_ell_json(struct ged *gedp)
{
    const char *av[] = { "edit", "ell", "--list-ops=json", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit ell --list-ops=json returns OK");
    const char *json = bu_vls_cstr(gedp->ged_result_str);
    CHECK(json && strstr(json, "\"ell\"") != NULL,
          "edit ell --list-ops=json contains '\"ell\"'");
}

/* 3-11: 'edit --list-all-prim-ops' prints human-readable block for all types */
static void
test_p3_list_all_prim_ops(struct ged *gedp)
{
    const char *av[] = { "edit", "--list-all-prim-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 2, av) == BRLCAD_OK,
          "edit --list-all-prim-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strlen(out) > 50,
          "edit --list-all-prim-ops output is non-trivial");
    /* Should mention several known primitive types */
    CHECK(out && strstr(out, "Torus") != NULL,
          "edit --list-all-prim-ops mentions 'Torus'");
    CHECK(out && strstr(out, "Ellipsoid") != NULL,
          "edit --list-all-prim-ops mentions 'Ellipsoid'");
    /* Must not be raw JSON */
    CHECK(out && strstr(out, "\"prim_type\"") == NULL,
          "edit --list-all-prim-ops (human) does not contain raw JSON key");
}

/* 3-12: 'edit --list-all-prim-ops=json' emits a JSON array */
static void
test_p3_list_all_prim_ops_json(struct ged *gedp)
{
    const char *av[] = { "edit", "--list-all-prim-ops=json", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 2, av) == BRLCAD_OK,
          "edit --list-all-prim-ops=json returns OK");
    const char *json = bu_vls_cstr(gedp->ged_result_str);
    CHECK(json && strlen(json) > 50,
          "edit --list-all-prim-ops=json output is non-trivial");
    /* Should be a JSON array and contain multiple prim_type entries */
    CHECK(json && json[0] == '[',
          "edit --list-all-prim-ops=json starts with '['");
    CHECK(json && strstr(json, "prim_type") != NULL,
          "edit --list-all-prim-ops=json contains 'prim_type'");
    /* Must mention at least tor and ell */
    CHECK(json && strstr(json, "\"tor\"") != NULL,
          "edit --list-all-prim-ops=json contains '\"tor\"'");
    CHECK(json && strstr(json, "\"ell\"") != NULL,
          "edit --list-all-prim-ops=json contains '\"ell\"'");
}


/* ================================================================== *
 * Section 4 — Phase 4 descriptor completeness
 * ================================================================== */

/* ------------------------------------------------------------------ *
 * Helper: read rt_tgc_internal                                       *
 * ------------------------------------------------------------------ */
static int
read_tgc(struct ged *gedp, const char *name, struct rt_tgc_internal *out)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
        return BRLCAD_ERROR;
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
        return BRLCAD_ERROR;
    if (intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_TGC) {
        rt_db_free_internal(&intern);
        return BRLCAD_ERROR;
    }
    *out = *(struct rt_tgc_internal *)intern.idb_ptr;
    intern.idb_ptr = NULL;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

/* ------------------------------------------------------------------ *
 * Helper: read rt_eto_internal                                       *
 * ------------------------------------------------------------------ */
static int
read_eto(struct ged *gedp, const char *name, struct rt_eto_internal *out)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
        return BRLCAD_ERROR;
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
        return BRLCAD_ERROR;
    if (intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_ETO) {
        rt_db_free_internal(&intern);
        return BRLCAD_ERROR;
    }
    *out = *(struct rt_eto_internal *)intern.idb_ptr;
    intern.idb_ptr = NULL;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

/* ------------------------------------------------------------------ *
 * Helper: read rt_cline_internal                                     *
 * ------------------------------------------------------------------ */
static int
read_cline(struct ged *gedp, const char *name, struct rt_cline_internal *out)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
        return BRLCAD_ERROR;
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
        return BRLCAD_ERROR;
    if (intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_CLINE) {
        rt_db_free_internal(&intern);
        return BRLCAD_ERROR;
    }
    *out = *(struct rt_cline_internal *)intern.idb_ptr;
    intern.idb_ptr = NULL;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

/* ------------------------------------------------------------------ *
 * Helper: read rt_hyp_internal                                       *
 * ------------------------------------------------------------------ */
static int
read_hyp(struct ged *gedp, const char *name, struct rt_hyp_internal *out)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
        return BRLCAD_ERROR;
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
        return BRLCAD_ERROR;
    if (intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_HYP) {
        rt_db_free_internal(&intern);
        return BRLCAD_ERROR;
    }
    *out = *(struct rt_hyp_internal *)intern.idb_ptr;
    intern.idb_ptr = NULL;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

/* 4-0: tgc move_end_h_rt — POINT param moves H endpoint */
static void
test_p4_tgc_move_end_h_rt(struct ged *gedp)
{
    /* tgc.s: V={20,0,0}, H={0,0,10}; move H endpoint to (20,0,15) */
    const char *av[] = { "edit", "tgc.s", "move_end_h_rt", "20", "0", "15", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
          "tgc move_end_h_rt 20 0 15 returns OK");
    struct rt_tgc_internal tgc;
    if (read_tgc(gedp, "tgc.s", &tgc) == BRLCAD_OK) {
        /* new H = endpoint - V = {0,0,15} */
        CHECK(NEAR_EQUAL(MAGNITUDE(tgc.h), 15.0, 0.2),
              "tgc: |H| ≈ 15 after move_end_h_rt to (20,0,15)");
    } else {
        CHECK(0, "tgc: read_tgc succeeded after move_end_h_rt");
    }
}

/* 4-1: tgc move_end_h — POINT param, leave ends alone */
static void
test_p4_tgc_move_end_h(struct ged *gedp)
{
    const char *av[] = { "edit", "tgc.s", "move_end_h", "20", "0", "12", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
          "tgc move_end_h 20 0 12 returns OK");
    struct rt_tgc_internal tgc;
    if (read_tgc(gedp, "tgc.s", &tgc) == BRLCAD_OK) {
        CHECK(NEAR_EQUAL(MAGNITUDE(tgc.h), 12.0, 0.2),
              "tgc: |H| ≈ 12 after move_end_h to (20,0,12)");
    } else {
        CHECK(0, "tgc: read_tgc succeeded after move_end_h");
    }
}

/* 4-2: tgc rotate_h — VECTOR (degrees) rotates the H vector */
static void
test_p4_tgc_rotate_h(struct ged *gedp)
{
    /* Rotate H 90° around Y: initial H is approx (0,0,12), after rotation
     * it should point roughly along +X with the same magnitude. */
    const char *av[] = { "edit", "tgc.s", "rotate_h", "0", "90", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
          "tgc rotate_h 0 90 0 returns OK");
    struct rt_tgc_internal tgc;
    if (read_tgc(gedp, "tgc.s", &tgc) == BRLCAD_OK) {
        /* H magnitude must be preserved; direction should have changed */
        double mag = MAGNITUDE(tgc.h);
        CHECK(mag > 0.1, "tgc: |H| > 0 after rotate_h");
        /* After 90° around Y, Z component should be near zero */
        CHECK(fabs(tgc.h[Z]) < 1.0,
              "tgc: H[Z] ≈ 0 after 90° Y-rotation");
    } else {
        CHECK(0, "tgc: read_tgc succeeded after rotate_h");
    }
}

/* 4-3: tgc rotate_axb — VECTOR (degrees) rotates A,B,C,D vectors */
static void
test_p4_tgc_rotate_axb(struct ged *gedp)
{
    /* Rotate AxB by 45° around Z */
    struct rt_tgc_internal before;
    if (read_tgc(gedp, "tgc.s", &before) != BRLCAD_OK) {
        CHECK(0, "tgc: read_tgc before rotate_axb"); return;
    }
    const char *av[] = { "edit", "tgc.s", "rotate_axb", "0", "0", "45", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
          "tgc rotate_axb 0 0 45 returns OK");
    struct rt_tgc_internal after;
    if (read_tgc(gedp, "tgc.s", &after) == BRLCAD_OK) {
        /* |A| must be preserved */
        CHECK(NEAR_EQUAL(MAGNITUDE(after.a), MAGNITUDE(before.a), 0.3),
              "tgc: |A| preserved after rotate_axb 45°");
    } else {
        CHECK(0, "tgc: read_tgc succeeded after rotate_axb");
    }
}

/* 4-4: eto rotate_c — VECTOR (degrees) rotates the C vector */
static void
test_p4_eto_rotate_c(struct ged *gedp)
{
    /* eto.s: C = {8,0,2} — rotate 90° around Z */
    struct rt_eto_internal before;
    if (read_eto(gedp, "eto.s", &before) != BRLCAD_OK) {
        CHECK(0, "eto: read_eto before rotate_c"); return;
    }
    const char *av[] = { "edit", "eto.s", "rotate_c", "0", "0", "90", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
          "eto rotate_c 0 0 90 returns OK");
    struct rt_eto_internal after;
    if (read_eto(gedp, "eto.s", &after) == BRLCAD_OK) {
        /* |C| must be preserved */
        double mag_before = MAGNITUDE(before.eto_C);
        double mag_after  = MAGNITUDE(after.eto_C);
        CHECK(NEAR_EQUAL(mag_before, mag_after, 0.3),
              "eto: |C| preserved after rotate_c 90°");
        /* Direction must have changed */
        CHECK(!NEAR_EQUAL(before.eto_C[X], after.eto_C[X], 0.5),
              "eto: C[X] changed after rotate_c 90°");
    } else {
        CHECK(0, "eto: read_eto succeeded after rotate_c");
    }
}

/* 4-5: cline move_end_h — POINT param relocates the H endpoint */
static void
test_p4_cline_move_end_h(struct ged *gedp)
{
    /* cline.s: V={80,40,0}, H={0,0,15}; move endpoint to (80,40,10) */
    const char *av[] = { "edit", "cline.s", "move_end_h", "80", "40", "10", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
          "cline move_end_h 80 40 10 returns OK");
    struct rt_cline_internal cli;
    if (read_cline(gedp, "cline.s", &cli) == BRLCAD_OK) {
        /* new H = endpoint - V = {0,0,10} */
        CHECK(NEAR_EQUAL(MAGNITUDE(cli.h), 10.0, 0.2),
              "cline: |H| ≈ 10 after move_end_h to (80,40,10)");
    } else {
        CHECK(0, "cline: read_cline succeeded after move_end_h");
    }
}

/* 4-6: hyp rotate_h — VECTOR (degrees) rotates the H vector */
static void
test_p4_hyp_rotate_h(struct ged *gedp)
{
    /* hyp.s: H={0,0,10}; rotate 90° around X */
    struct rt_hyp_internal before;
    if (read_hyp(gedp, "hyp.s", &before) != BRLCAD_OK) {
        CHECK(0, "hyp: read_hyp before rotate_h"); return;
    }
    const char *av[] = { "edit", "hyp.s", "rotate_h", "90", "0", "0", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
          "hyp rotate_h 90 0 0 returns OK");
    struct rt_hyp_internal after;
    if (read_hyp(gedp, "hyp.s", &after) == BRLCAD_OK) {
        /* |H| must be preserved */
        double mag_before = MAGNITUDE(before.hyp_Hi);
        double mag_after  = MAGNITUDE(after.hyp_Hi);
        CHECK(NEAR_EQUAL(mag_before, mag_after, 0.3),
              "hyp: |H| preserved after rotate_h 90°");
        /* Z component should now be near zero after 90° X rotation */
        CHECK(fabs(after.hyp_Hi[Z]) < 1.0,
              "hyp: H[Z] ≈ 0 after 90° X-rotation");
    } else {
        CHECK(0, "hyp: read_hyp succeeded after rotate_h");
    }
}

static void
test_p4_hyp_absolute_parameters(struct ged *gedp)
{
    const char *height[] = {"edit", "hyp.s", "h", "12.5"};
    const char *neck_ratio[] = {"edit", "hyp.s", "c", "0.9"};
    const char *degenerate_neck_ratio[] = {"edit", "hyp.s", "c", "1"};
    CHECK(ged_exec(gedp, 4, height) == BRLCAD_OK,
	"HYP descriptor applies an absolute height");
    CHECK(ged_exec(gedp, 4, neck_ratio) == BRLCAD_OK,
	"HYP descriptor applies an absolute neck ratio");
    CHECK(ged_exec(gedp, 4, degenerate_neck_ratio) == BRLCAD_ERROR,
	"HYP descriptor rejects a neck ratio of one");
    struct rt_hyp_internal hyp = {};
    CHECK(read_hyp(gedp, "hyp.s", &hyp) == BRLCAD_OK &&
	NEAR_EQUAL(MAGNITUDE(hyp.hyp_Hi), 12.5, NEAR_ENOUGH) &&
	NEAR_EQUAL(hyp.hyp_bnr, 0.9, NEAR_ENOUGH),
	"Rejected HYP edit preserves the committed height and neck ratio");
}


/* 4-7: extrude --list-ops shows the extrude descriptor (no object needed) */
static void
test_p4_extrude_list_ops(struct ged *gedp)
{
    const char *av[] = { "edit", "extrude", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit extrude --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strlen(out) > 10,
          "edit extrude --list-ops output is non-empty");
    CHECK(out && strstr(out, "Extrusion") != NULL,
          "edit extrude --list-ops mentions 'Extrusion'");
    CHECK(out && strstr(out, "set_h") != NULL,
          "edit extrude --list-ops lists 'set_h'");
    CHECK(out && strstr(out, "move_end_h") != NULL,
          "edit extrude --list-ops lists 'move_end_h'");
    CHECK(out && strstr(out, "rotate_h") != NULL,
          "edit extrude --list-ops lists 'rotate_h'");
}

/* 4-8: extrude --list-ops=json returns valid JSON descriptor */
static void
test_p4_extrude_list_ops_json(struct ged *gedp)
{
    const char *av[] = { "edit", "extrude", "--list-ops=json", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit extrude --list-ops=json returns OK");
    const char *json = bu_vls_cstr(gedp->ged_result_str);
    CHECK(json && strstr(json, "\"extrude\"") != NULL,
          "edit extrude --list-ops=json contains '\"extrude\"'");
    CHECK(json && strstr(json, "\"Set H\"") != NULL,
          "edit extrude --list-ops=json contains '\"Set H\"'");
}

/* 4-9: tgc --list-ops now includes the new move/rotation ops */
static void
test_p4_tgc_list_ops_complete(struct ged *gedp)
{
    const char *av[] = { "edit", "tgc", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit tgc --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strstr(out, "move_end_h_rt") != NULL,
          "edit tgc --list-ops lists 'move_end_h_rt'");
    CHECK(out && strstr(out, "rotate_h") != NULL,
          "edit tgc --list-ops lists 'rotate_h'");
    CHECK(out && strstr(out, "rotate_axb") != NULL,
          "edit tgc --list-ops lists 'rotate_axb'");
}

/* 4-10: cline --list-ops now includes move_end_h */
static void
test_p4_cline_list_ops_complete(struct ged *gedp)
{
    const char *av[] = { "edit", "cline", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit cline --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strstr(out, "move_end_h") != NULL,
          "edit cline --list-ops lists 'move_end_h'");
}

/* 4-11: hyp --list-ops now includes rotate_h */
static void
test_p4_hyp_list_ops_complete(struct ged *gedp)
{
    const char *av[] = { "edit", "hyp", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit hyp --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strstr(out, "rotate_h") != NULL,
          "edit hyp --list-ops lists 'rotate_h'");
}

/* 4-12: eto --list-ops now includes rotate_c */
static void
test_p4_eto_list_ops_complete(struct ged *gedp)
{
    const char *av[] = { "edit", "eto", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit eto --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strstr(out, "rotate_c") != NULL,
          "edit eto --list-ops lists 'rotate_c'");
}

/* These variants were descriptor-only: never claim they edited geometry. */
static void
test_p4_tgc_unsupported_moves(struct ged *gedp)
{
    const char *ops[] = { "edit", "tgc", "--list-ops", NULL };
    CHECK(ged_exec(gedp, 3, ops) == BRLCAD_OK,
	  "tgc --list-ops succeeds");
    const char *listed = bu_vls_cstr(gedp->ged_result_str);
    CHECK(!strstr(listed, "move_end_h_adj_c_d") &&
	  !strstr(listed, "move_end_h_move_v_adj_a_b"),
	  "unimplemented TGC moves are not advertised");

    struct rt_tgc_internal before, after;
    if (read_tgc(gedp, "tgc.s", &before) != BRLCAD_OK) {
	CHECK(0, "tgc state available before rejected move");
	return;
    }
    const char *av[] = { "edit", "tgc.s", "move_end_h_adj_c_d", "20", "0", "8", NULL };
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_ERROR,
	  "unimplemented TGC move is rejected");
    CHECK(read_tgc(gedp, "tgc.s", &after) == BRLCAD_OK &&
	  VNEAR_EQUAL(before.v, after.v, NEAR_ENOUGH) &&
	  VNEAR_EQUAL(before.h, after.h, NEAR_ENOUGH),
	  "rejected TGC move leaves geometry unchanged");
}

/* 4-14: extrude is in --list-all-prim-ops */
static void
test_p4_all_prim_ops_has_extrude(struct ged *gedp)
{
    const char *av[] = { "edit", "--list-all-prim-ops=json", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 2, av) == BRLCAD_OK,
          "edit --list-all-prim-ops=json still returns OK after extrude added");
    const char *json = bu_vls_cstr(gedp->ged_result_str);
    CHECK(json && strstr(json, "\"extrude\"") != NULL,
          "edit --list-all-prim-ops=json includes '\"extrude\"'");
}


/* ================================================================== *
 * Section 5 — Phase 4+: pipe descriptor completions + arb8 descriptor
 * ================================================================== */

/* ------------------------------------------------------------------ *
 * Fixture helper: create a 3-point pipe + an arb8 box                *
 * ------------------------------------------------------------------ */
static int
create_p5_fixture(const char *dbpath)
{
    struct rt_wdb *wdbp = wdb_fopen(dbpath);
    if (!wdbp) {
        bu_log("ERROR: unable to create p5 fixture %s\n", dbpath);
        return BRLCAD_ERROR;
    }

    /* --- pipe with 3 points ----------------------------------------- */
    struct bu_list pipe_head;
    mk_pipe_init(&pipe_head);
    point_t pp0 = {0, 0,  0};
    point_t pp1 = {0, 0, 10};
    point_t pp2 = {0, 0, 20};
    mk_add_pipe_pnt(&pipe_head, pp0, 4.0, 2.0, 5.0);
    mk_add_pipe_pnt(&pipe_head, pp1, 4.0, 2.0, 5.0);
    mk_add_pipe_pnt(&pipe_head, pp2, 4.0, 2.0, 5.0);
    if (mk_pipe(wdbp, "pipe.s", &pipe_head) != 0) {
        bu_log("mk_pipe failed\n");
        mk_pipe_free(&pipe_head);
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }
    mk_pipe_free(&pipe_head);

    /* --- arb8 box --------------------------------------------------- */
    fastf_t arb_pts[8*3] = {
        -5,-5,-5,  5,-5,-5,  5, 5,-5, -5, 5,-5,
        -5,-5, 5,  5,-5, 5,  5, 5, 5, -5, 5, 5
    };
    if (mk_arb8(wdbp, "arb8.s", arb_pts) != 0) {
        bu_log("mk_arb8 failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }
    if (mk_arb8(wdbp, "arb8_rotate.s", arb_pts) != 0) {
	bu_log("mk_arb8 rotation fixture failed\n");
	db_close(wdbp->dbip);
	return BRLCAD_ERROR;
    }
    fastf_t arb4_pts[4*3] = {
	-5,-5,-5, 5,-5,-5, -5,5,-5, -5,-5,5
    };
    if (mk_arb4(wdbp, "arb4.s", arb4_pts) != 0) {
	bu_log("mk_arb4 failed\n");
	db_close(wdbp->dbip);
	return BRLCAD_ERROR;
    }

    struct rt_sketch_internal *sketch;
    BU_ALLOC(sketch, struct rt_sketch_internal);
    sketch->magic = RT_SKETCH_INTERNAL_MAGIC;
    VSET(sketch->V, 0, 0, 0);
    VSET(sketch->u_vec, 1, 0, 0);
    VSET(sketch->v_vec, 0, 1, 0);
    sketch->vert_count = 4;
    sketch->verts = (point2d_t *)bu_malloc(4 * sizeof(point2d_t),
	"GED edit sketch vertices");
    V2SET(sketch->verts[0], 0, 0);
    V2SET(sketch->verts[1], 10, 0);
    V2SET(sketch->verts[2], 10, 10);
    V2SET(sketch->verts[3], 0, 10);
    struct line_seg *line;
    BU_ALLOC(line, struct line_seg);
    line->magic = CURVE_LSEG_MAGIC;
    line->start = 0;
    line->end = 1;
    sketch->curve.count = 1;
    sketch->curve.segment = (void **)bu_malloc(sizeof(void *),
	"GED edit sketch segments");
    sketch->curve.reverse = (int *)bu_calloc(1, sizeof(int),
	"GED edit sketch reverse flags");
    sketch->curve.segment[0] = line;
    if (wdb_export(wdbp, "sketch.s", (void *)sketch, ID_SKETCH, 1.0) != 0) {
	bu_log("wdb_export sketch failed\n");
	db_close(wdbp->dbip);
	return BRLCAD_ERROR;
    }

    db_close(wdbp->dbip);
    return BRLCAD_OK;
}

static int
read_p5_pipe_points(struct ged *gedp, size_t *count, fastf_t z, bool *found)
{
    struct directory *dp = db_lookup(gedp->dbip, "pipe.s", LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    int id = rt_db_get_internal(&intern, dp, gedp->dbip, NULL);
    if (id != ID_PIPE) {
	if (id > 0)
	    rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    *count = 0;
    *found = false;
    struct rt_pipe_internal *pipe = (struct rt_pipe_internal *)intern.idb_ptr;
    struct wdb_pipe_pnt *point;
    for (BU_LIST_FOR(point, wdb_pipe_pnt, &pipe->pipe_segs_head)) {
	(*count)++;
	if (NEAR_EQUAL(point->pp_coord[Z], z, NEAR_ENOUGH))
	    *found = true;
    }
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

/* ------------------------------------------------------------------ *
 * pipe: --list-ops includes the new ops                              *
 * ------------------------------------------------------------------ */
static void
test_p5_pipe_list_ops(struct ged *gedp)
{
    const char *av[] = { "edit", "pipe", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit pipe --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strstr(out, "select_point") != NULL,
          "edit pipe --list-ops lists 'select_point'");
    CHECK(out && strstr(out, "next_point") != NULL,
          "edit pipe --list-ops lists 'next_point'");
    CHECK(out && strstr(out, "previous_point") != NULL,
          "edit pipe --list-ops lists 'previous_point'");
    CHECK(out && strstr(out, "move_point") != NULL,
          "edit pipe --list-ops lists 'move_point'");
    CHECK(out && strstr(out, "delete_point") != NULL,
          "edit pipe --list-ops lists 'delete_point'");
    CHECK(out && strstr(out, "append_point") != NULL,
          "edit pipe --list-ops lists 'append_point'");
    CHECK(out && strstr(out, "prepend_point") != NULL,
          "edit pipe --list-ops lists 'prepend_point'");
    CHECK(out && strstr(out, "split_segment") != NULL,
          "edit pipe --list-ops lists 'split_segment'");
}

/* ------------------------------------------------------------------ *
 * pipe: select + next_pt + prev_pt navigation                        *
 * ------------------------------------------------------------------ */
static void
test_p5_pipe_select_next_prev(struct ged *gedp)
{
    auto selected_at = [&](fastf_t z) {
	struct db_full_path fp;
	db_full_path_init(&fp);
	db_add_node_to_full_path(&fp, db_lookup(gedp->dbip, "pipe.s", LOOKUP_QUIET));
	struct rt_edit *edit = ged_edit_buf_get(gedp, &fp);
	struct rt_pipe_edit *pipe = edit ? (struct rt_pipe_edit *)edit->ipe_ptr : NULL;
	bool match = pipe && pipe->es_pipe_pnt &&
	    NEAR_EQUAL(pipe->es_pipe_pnt->pp_coord[Z], z, NEAR_ENOUGH);
	db_free_full_path(&fp);
	return match;
    };

    const char *no_selection[] = { "edit", "pipe.s", "next_point", NULL };
    CHECK(ged_exec(gedp, 3, no_selection) == BRLCAD_ERROR,
	  "pipe next_point without a live selection reports an error");

    const char *select[] = {
	"edit", "-i", "pipe.s", "select_point", "0", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 7, select) == BRLCAD_OK && selected_at(0.0),
	  "pipe incremental edit selects the first point");

    const char *next[] = { "edit", "-i", "pipe.s", "next_point", NULL };
    CHECK(ged_exec(gedp, 4, next) == BRLCAD_OK && selected_at(10.0),
	  "pipe next_point selects the next point");

    const char *previous[] = { "edit", "-i", "pipe.s", "previous_point", NULL };
    CHECK(ged_exec(gedp, 4, previous) == BRLCAD_OK && selected_at(0.0),
	  "pipe previous_point restores the first selection");

    const char *reset[] = { "edit", "pipe.s", "reset", NULL };
    CHECK(ged_exec(gedp, 3, reset) == BRLCAD_OK,
	  "pipe reset discards the incremental selection");
}

/* ------------------------------------------------------------------ *
 * pipe: append + delete point round-trip                             *
 * ------------------------------------------------------------------ */
static void
test_p5_pipe_append_del(struct ged *gedp)
{
    size_t point_count = 0;
    bool found = false;
    const char *append[] = {
	"edit", "pipe.s", "append_point", "1", "0", "30", NULL
    };
    CHECK(ged_exec(gedp, 6, append) == BRLCAD_OK &&
	read_p5_pipe_points(gedp, &point_count, 30.0, &found) == BRLCAD_OK &&
	point_count == 4 && found,
	"pipe append persists a fourth point at z=30");

    const char *select[] = {
	"edit", "-i", "pipe.s", "select_point", "1", "0", "30", NULL
    };
    CHECK(ged_exec(gedp, 7, select) == BRLCAD_OK,
	"pipe selection survives in the intermediate buffer");

    const char *remove[] = { "edit", "pipe.s", "delete_point", NULL };
    CHECK(ged_exec(gedp, 3, remove) == BRLCAD_OK &&
	read_p5_pipe_points(gedp, &point_count, 30.0, &found) == BRLCAD_OK &&
	point_count == 3 && !found,
	"pipe delete removes the selected appended point");
}

/* ------------------------------------------------------------------ *
 * pipe: prepend point                                                 *
 * ------------------------------------------------------------------ */
static void
test_p5_pipe_prepend(struct ged *gedp)
{
    const char *av[] = { "edit", "pipe.s", "prepend_point", "0", "0", "-10", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_OK,
          "pipe.s prepend_point 0 0 -10 returns OK");
}

/* ------------------------------------------------------------------ *
 * pipe: split_segment                                                 *
 * ------------------------------------------------------------------ */
static void
test_p5_pipe_split(struct ged *gedp)
{
    const char *select[] = {
	"edit", "-i", "pipe.s", "select_point", "0", "0", "-10", NULL
    };
    CHECK(ged_exec(gedp, 7, select) == BRLCAD_OK,
	"pipe split selection remains in the intermediate buffer");
    const char *next[] = { "edit", "-i", "pipe.s", "next_point", NULL };
    CHECK(ged_exec(gedp, 4, next) == BRLCAD_OK,
	"pipe split selects the segment from z=0 to z=10");

    size_t point_count = 0;
    bool found = false;
    const char *split[] = {
	"edit", "pipe.s", "split_segment", "0", "0", "5", NULL
    };
    int split_ret = ged_exec(gedp, 6, split);
    if (split_ret != BRLCAD_OK)
	bu_log("pipe split: %s\n", bu_vls_cstr(gedp->ged_result_str));
    CHECK(split_ret == BRLCAD_OK &&
	read_p5_pipe_points(gedp, &point_count, 5.0, &found) == BRLCAD_OK &&
	point_count == 5 && found,
	"pipe split persists a new point at z=5");
}

/* ------------------------------------------------------------------ *
 * arb8: --list-ops includes the new ops                              *
 * ------------------------------------------------------------------ */
static void
test_p5_arb8_list_ops(struct ged *gedp)
{
    const char *av[] = { "edit", "arb8", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit arb8 --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strstr(out, "move_face") != NULL,
          "edit arb8 --list-ops lists 'move_face'");
    CHECK(out && strstr(out, "move_edge") != NULL,
          "edit arb8 --list-ops lists 'move_edge'");
    CHECK(out && strstr(out, "move_vertex") != NULL,
          "edit arb8 --list-ops lists 'move_vertex'");
    CHECK(out && strstr(out, "rotate_face") != NULL,
          "edit arb8 --list-ops lists 'rotate_face'");
}

/* ------------------------------------------------------------------ *
 * arb8: move_face (face 0 through a point)                           *
 * The box runs from -5,-5,-5 to 5,5,5.  Face 0 is the bottom (Z=-5).*
 * Moving it through (0,0,-7) should shift the bottom face down.      *
 * ------------------------------------------------------------------ */
static int
read_arb8(struct ged *gedp, const char *name, struct rt_arb_internal *out)
{
    struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
        return BRLCAD_ERROR;
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
        return BRLCAD_ERROR;
    if (intern.idb_minor_type != DB5_MINORTYPE_BRLCAD_ARB8) {
        rt_db_free_internal(&intern);
        return BRLCAD_ERROR;
    }
    *out = *(struct rt_arb_internal *)intern.idb_ptr;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

static void
test_p5_arb8_rotate_face(struct ged *gedp)
{
    struct rt_arb_internal before, after;
    if (read_arb8(gedp, "arb8_rotate.s", &before) != BRLCAD_OK) {
	CHECK(0, "read ARB8 rotation fixture");
	return;
    }

    const char *av[] = {
	"edit", "arb8_rotate.s", "rotate_face", "4", "0", "45", "0", "0", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 8, av);
    if (ret != BRLCAD_OK)
	bu_log("ARB8 rotation: %s\n", bu_vls_cstr(gedp->ged_result_str));
    CHECK(ret == BRLCAD_OK, "ARB8 face rotation returns success");
    if (ret != BRLCAD_OK)
	return;

    if (read_arb8(gedp, "arb8_rotate.s", &after) != BRLCAD_OK) {
	CHECK(0, "read ARB8 after face rotation");
	return;
    }

    bool moved = false;
    for (size_t i = 0; i < sizeof(before.pt) / sizeof(before.pt[0]); i++) {
	if (DIST_PNT_PNT(before.pt[i], after.pt[i]) > VUNITIZE_TOL) {
	    moved = true;
	    break;
	}
    }
    CHECK(moved, "ARB8 face rotation persists changed geometry");
}

static void
test_p5_arb8_move_face(struct ged *gedp)
{
    struct rt_arb_internal before;
    if (read_arb8(gedp, "arb8.s", &before) != BRLCAD_OK) {
        CHECK(0, "arb8.s: read arb8 before move_face");
        return;
    }

    /* Move face 0 through point (0, 0, -7) */
    const char *av[] = { "edit", "arb8.s", "move_face",
                         "0", "0", "0", "-7", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 7, av);
    CHECK(ret == BRLCAD_OK,
          "arb8.s move_face 0  0 0 -7 returns OK");

    struct rt_arb_internal after;
    if (read_arb8(gedp, "arb8.s", &after) == BRLCAD_OK) {
        /* At least one vertex should have changed */
        double d = DIST_PNT_PNT(before.pt[0], after.pt[0]);
        CHECK(d > 0.01,
              "arb8.s: face moved — vertex 0 changed");
    } else {
        CHECK(0, "arb8.s: read arb8 after move_face");
    }
}

/* ------------------------------------------------------------------ *
 * ARB4 supports point movement; ARB8 does not.                       *
 * ------------------------------------------------------------------ */
static void
test_p5_arb4_move_vertex(struct ged *gedp)
{
    /* Move vertex 0 (originally at -5,-5,-5) to (-6,-5,-5) */
    const char *av[] = { "edit", "arb4.s", "move_vertex",
                         "0", "-6", "-5", "-5", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 7, av);
    if (ret != BRLCAD_OK)
	bu_log("ARB4 move vertex: %s\n", bu_vls_cstr(gedp->ged_result_str));
    CHECK(ret == BRLCAD_OK,
          "arb4.s move_vertex 0  -6 -5 -5 returns OK");
    if (ret == BRLCAD_OK) {
	struct rt_arb_internal after;
	point_t expected = {-6, -5, -5};
	CHECK(read_arb8(gedp, "arb4.s", &after) == BRLCAD_OK &&
	    VNEAR_EQUAL(after.pt[0], expected, VUNITIZE_TOL),
	    "arb4.s move_vertex persists the new point");
    }

    struct rt_arb_internal before;
    if (read_arb8(gedp, "arb8.s", &before) != BRLCAD_OK) {
	CHECK(0, "read arb8.s before unsupported vertex move");
	return;
    }
    const char *bad_av[] = { "edit", "arb8.s", "move_vertex",
	"0", "-6", "-5", "-5", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 7, bad_av) == BRLCAD_ERROR,
	"arb8.s rejects move_vertex");
    struct rt_arb_internal unchanged;
    CHECK(read_arb8(gedp, "arb8.s", &unchanged) == BRLCAD_OK &&
	VNEAR_EQUAL(before.pt[0], unchanged.pt[0], VUNITIZE_TOL),
	"rejected arb8 vertex move preserves geometry");
}

/* ------------------------------------------------------------------ *
 * arb8: type option reaches the primitive edit implementation        *
 * ------------------------------------------------------------------ */
static void
test_p5_arb8_type_option(struct ged *gedp)
{
    const char *ok_av[] = { "edit", "-O", "type=arb8", "arb8.s", "move_face",
                            "0", "0", "0", "-8", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 9, ok_av);
    if (ret != BRLCAD_OK)
	bu_log("ARB8 move face with type: %s\n",
	    bu_vls_cstr(gedp->ged_result_str));
    CHECK(ret == BRLCAD_OK,
          "arb8.s move_face with -O type=arb8 returns OK");

    const char *bad_av[] = { "edit", "-O", "type=bogus", "arb8.s", "move_face",
                             "0", "0", "0", "-9", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    ret = ged_exec(gedp, 9, bad_av);
    CHECK(ret == BRLCAD_ERROR,
          "arb8.s move_face with invalid -O type=bogus fails");
}

/* ------------------------------------------------------------------ *
 * arb8: --list-ops=json includes arb8                                *
 * ------------------------------------------------------------------ */
static void
test_p5_arb8_list_ops_json(struct ged *gedp)
{
    const char *av[] = { "edit", "arb8", "--list-ops=json", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit arb8 --list-ops=json returns OK");
    const char *json = bu_vls_cstr(gedp->ged_result_str);
    CHECK(json && strstr(json, "\"arb8\"") != NULL,
          "edit arb8 --list-ops=json contains '\"arb8\"'");
    CHECK(json && strstr(json, "Move Face") != NULL,
          "edit arb8 --list-ops=json contains 'Move Face'");
}

/* ------------------------------------------------------------------ *
 * all-prim-ops includes arb8                                         *
 * ------------------------------------------------------------------ */
static void
test_p5_all_prim_ops_has_arb8(struct ged *gedp)
{
    const char *av[] = { "edit", "--list-all-prim-ops=json", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 2, av) == BRLCAD_OK,
          "edit --list-all-prim-ops=json still returns OK after arb8 added");
    const char *json = bu_vls_cstr(gedp->ged_result_str);
    CHECK(json && strstr(json, "\"arb8\"") != NULL,
          "edit --list-all-prim-ops=json includes '\"arb8\"'");
}


static void
test_p5_sketch_session_state(struct ged *gedp)
{
    const char *json[] = {"edit", "sketch", "--list-ops=json", NULL};
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, json) == BRLCAD_OK &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "point2") &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "vector2") &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "integer_list") &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "scalar_list") &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "min_count"),
	"sketch descriptor publishes 2-D and variable-list semantics");

    const char *select_vertex[] = {
	"edit", "-i", "sketch.s", "pick_vertex", "2", NULL
    };
    CHECK(ged_exec(gedp, 5, select_vertex) == BRLCAD_OK,
	"sketch CLI selects a vertex in the shared session");

    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    struct ged_edit_session_info info = {};
    CHECK(find_object_session(gedp, "sketch.s", &session) == GED_EDIT_OK &&
	ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_OK &&
	info.revision == 1 && !info.dirty,
	"sketch selection advances revision without dirtying geometry");

    struct rt_edit_param_bounds vertex_bounds = {};
    CHECK(ged_edit_session_parameter_bounds_get(gedp, session,
	info.command_id, 0, &vertex_bounds) == GED_EDIT_OK &&
	vertex_bounds.has_maximum &&
	NEAR_EQUAL(vertex_bounds.maximum, 3.0, NEAR_ENOUGH),
	"sketch session exposes current vertex topology to controls");
    const char *invalid_select[] = {
	"edit", "-i", "sketch.s", "pick_vertex", "4", NULL
    };
    CHECK(ged_exec(gedp, 5, invalid_select) == BRLCAD_ERROR &&
	ged_edit_session_info_get(gedp, session, &info) == GED_EDIT_OK &&
	info.revision == 1 && !info.dirty,
	"sketch bounds reject an unavailable vertex atomically");

    const char *get_selection[] = {
	"edit", "sketch.s", "get", "pick_vertex", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, get_selection) == BRLCAD_OK &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "2"),
	"sketch command readback observes the authoritative selection");

    const char *move_vertex[] = {
	"edit", "-i", "sketch.s", "move_vertex", "12.5", "11.5", NULL
    };
    CHECK(ged_exec(gedp, 6, move_vertex) == BRLCAD_OK,
	"sketch move_vertex accepts exactly two UV coordinates");

    struct rt_db_internal preview = RT_DB_INTERNAL_INIT_ZERO;
    bool moved = false;
    if (ged_edit_session_internal_copy(gedp, session, &preview) == GED_EDIT_OK &&
	preview.idb_type == ID_SKETCH && preview.idb_ptr) {
	struct rt_sketch_internal *working =
	    (struct rt_sketch_internal *)preview.idb_ptr;
	moved = NEAR_EQUAL(working->verts[2][0], 12.5, NEAR_ENOUGH) &&
	    NEAR_EQUAL(working->verts[2][1], 11.5, NEAR_ENOUGH);
    }
    rt_db_free_internal(&preview);
    CHECK(moved, "sketch session snapshot contains the CLI vertex move");

    const char *get_move[] = {
	"edit", "sketch.s", "get", "move_vertex", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, get_move) == BRLCAD_OK &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "12.5") &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "11.5"),
	"sketch CLI reads the same moved UV values as typed clients");
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 4, get_selection) == BRLCAD_OK &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "2"),
	"sketch selection remains authoritative after a geometry update");

    const char *extra_move[] = {
	"edit", "-i", "sketch.s", "move_vertex", "1", "2", "3", NULL
    };
    CHECK(ged_exec(gedp, 7, extra_move) == BRLCAD_ERROR,
	"fixed-width sketch commands reject surplus values");
    const char *short_bezier[] = {
	"edit", "-i", "sketch.s", "append_bezier", "0", NULL
    };
    CHECK(ged_exec(gedp, 5, short_bezier) == BRLCAD_ERROR,
	"sketch variable-list commands enforce minimum arity");
    const char *append_bezier[] = {
	"edit", "-i", "sketch.s", "append_bezier", "0", "1", "2", NULL
    };
    CHECK(ged_exec(gedp, 7, append_bezier) == BRLCAD_OK,
	"sketch CLI submits a variable control-vertex list");
    const char *move_list[] = {
	"edit", "-i", "sketch.s", "move_vertex_list",
	"1", "-2", "0", "3", NULL
    };
    CHECK(ged_exec(gedp, 8, move_list) == BRLCAD_OK,
	"sketch CLI combines a 2-D delta with a variable vertex list");

    struct rt_db_internal topology = RT_DB_INTERNAL_INIT_ZERO;
    bool topology_changed = false;
    if (ged_edit_session_internal_copy(gedp, session, &topology) ==
	GED_EDIT_OK && topology.idb_type == ID_SKETCH && topology.idb_ptr) {
	struct rt_sketch_internal *working =
	    (struct rt_sketch_internal *)topology.idb_ptr;
	topology_changed = working->curve.count == 2 &&
	    NEAR_EQUAL(working->verts[0][0], 1.0, NEAR_ENOUGH) &&
	    NEAR_EQUAL(working->verts[0][1], -2.0, NEAR_ENOUGH) &&
	    NEAR_EQUAL(working->verts[3][0], 1.0, NEAR_ENOUGH) &&
	    NEAR_EQUAL(working->verts[3][1], 8.0, NEAR_ENOUGH);
    }
    rt_db_free_internal(&topology);
    CHECK(topology_changed,
	"sketch list commands update only the shared intermediate");

    const char *cancel[] = {"edit", "sketch.s", "cancel", NULL};
    CHECK(ged_exec(gedp, 3, cancel) == BRLCAD_OK,
	"sketch shared session cancels cleanly");
    struct directory *dp = db_lookup(gedp->dbip, "sketch.s", LOOKUP_QUIET);
    struct rt_db_internal committed = RT_DB_INTERNAL_INIT_ZERO;
    bool unchanged = dp && rt_db_get_internal(&committed, dp, gedp->dbip,
	NULL) >= 0;
    if (unchanged) {
	struct rt_sketch_internal *stored =
	    (struct rt_sketch_internal *)committed.idb_ptr;
	unchanged = NEAR_EQUAL(stored->verts[2][0], 10.0, NEAR_ENOUGH) &&
	    NEAR_EQUAL(stored->verts[2][1], 10.0, NEAR_ENOUGH);
    }
    rt_db_free_internal(&committed);
    CHECK(unchanged, "cancel leaves committed sketch geometry unchanged");
}


/* ================================================================== *
 * Section 6 — Phase 5.1: brep descriptor + select/move/set CV ops   *
 * ================================================================== */

/* ------------------------------------------------------------------ *
 * Fixture helper: create a brep sphere                               *
 * ------------------------------------------------------------------ */
static int
create_p6_fixture(const char *dbpath)
{
    struct rt_wdb *wdbp = wdb_fopen(dbpath);
    if (!wdbp) {
        bu_log("ERROR: unable to create p6 fixture %s\n", dbpath);
        return BRLCAD_ERROR;
    }

    if (mk_id_units(wdbp, "GED BREP edit unit test", "in") != 0) {
	wdb_close(wdbp);
	return BRLCAD_ERROR;
    }

    /* Build a BREP sphere at origin, radius 10. */
    ON_3dPoint centre(0.0, 0.0, 0.0);
    ON_Sphere sph(centre, 10.0);

    struct rt_brep_internal *bi;
    BU_ALLOC(bi, struct rt_brep_internal);
    bi->magic = RT_BREP_INTERNAL_MAGIC;
    bi->brep  = ON_BrepSphere(sph);

    if (!bi->brep)
	bu_exit(1, "ERROR: unable to create GED BREP sphere fixture\n");
    for (int i = 0; i < bi->brep->m_S.Count(); i++) {
	ON_Surface *surface = bi->brep->m_S[i];
	if (!surface)
	    bu_exit(1, "ERROR: GED BREP fixture has a null surface\n");
	if (dynamic_cast<ON_NurbsSurface *>(surface))
	    continue;
	ON_NurbsSurface *nurbs = new ON_NurbsSurface;
	if (surface->GetNurbForm(*nurbs, 0.0) <= 0)
	    bu_exit(1, "ERROR: cannot convert GED BREP fixture to NURBS\n");
	bi->brep->m_S[i] = nurbs;
	delete surface;
    }

    if (wdb_export(wdbp, "brep_sph.s", (void *)bi, ID_BREP, 1.0) < 0) {
        bu_log("wdb_export brep_sph.s failed\n");
        db_close(wdbp->dbip);
        return BRLCAD_ERROR;
    }

    db_close(wdbp->dbip);
    return BRLCAD_OK;
}

static int
read_brep_cv(struct ged *gedp, int face_index, int cv_i, int cv_j, point_t pos)
{
    struct directory *dp = db_lookup(gedp->dbip, "brep_sph.s", LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
	return BRLCAD_ERROR;

    int ret = BRLCAD_ERROR;
    if (intern.idb_type == ID_BREP) {
	struct rt_brep_internal *bi = (struct rt_brep_internal *)intern.idb_ptr;
	if (bi->brep && face_index >= 0 && face_index < bi->brep->m_F.Count()) {
	    ON_BrepFace *face = bi->brep->Face(face_index);
	    const ON_NurbsSurface *ns = face ?
		dynamic_cast<const ON_NurbsSurface *>(face->SurfaceOf()) : NULL;
	    ON_3dPoint cv;
	    if (ns && ns->GetCV(cv_i, cv_j, cv)) {
		VSET(pos, cv.x, cv.y, cv.z);
		ret = BRLCAD_OK;
	    }
	}
    }
    rt_db_free_internal(&intern);
    return ret;
}

/* ------------------------------------------------------------------ *
 * brep: --list-ops output includes the three CV ops                  *
 * ------------------------------------------------------------------ */
static void
test_p6_brep_list_ops(struct ged *gedp)
{
    const char *av[] = { "edit", "brep", "--list-ops", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit brep --list-ops returns OK");
    const char *out = bu_vls_cstr(gedp->ged_result_str);
    CHECK(out && strstr(out, "select_surface_cv") != NULL,
          "edit brep --list-ops lists 'select_surface_cv'");
    CHECK(out && strstr(out, "move_surface_cv") != NULL,
          "edit brep --list-ops lists 'move_surface_cv'");
    CHECK(out && strstr(out, "set_surface_cv_position") != NULL,
          "edit brep --list-ops lists 'set_surface_cv_position'");
}

/* ------------------------------------------------------------------ *
 * brep: --list-ops=json describes the descriptor                      *
 * ------------------------------------------------------------------ */
static void
test_p6_brep_list_ops_json(struct ged *gedp)
{
    const char *av[] = { "edit", "brep", "--list-ops=json", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 3, av) == BRLCAD_OK,
          "edit brep --list-ops=json returns OK");
    const char *json = bu_vls_cstr(gedp->ged_result_str);
    CHECK(json && strstr(json, "\"brep\"") != NULL,
          "edit brep --list-ops=json contains '\"brep\"'");
    CHECK(json && strstr(json, "Select Surface CV") != NULL,
          "edit brep --list-ops=json contains 'Select Surface CV'");
}

/* ------------------------------------------------------------------ *
 * brep: select a CV and move it                                       *
 * ------------------------------------------------------------------ */
static void
test_p6_brep_select_and_move(struct ged *gedp)
{
    CHECK(NEAR_EQUAL(gedp->dbip->dbi_local2base, 25.4, NEAR_ENOUGH),
	"brep_sph.s fixture uses inch database units");

    point_t before = VINIT_ZERO;
    int readable = read_brep_cv(gedp, 0, 0, 0, before);
    CHECK(readable == BRLCAD_OK, "brep_sph.s move target CV is readable");
    if (readable != BRLCAD_OK)
	return;

    /* Select face 0, CV (0, 0) */
    {
        const char *av[] = {
            "edit", "-i", "brep_sph.s", "select_surface_cv", "0", "0", "0", NULL
        };
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 7, av);
        CHECK(ret == BRLCAD_OK,
              "brep_sph.s intermediate select_surface_cv 0 0 0 returns OK");
    }
    /* Move the selected CV by (1, 0, 0) */
    {
        const char *av[] = {
            "edit", "brep_sph.s", "move_surface_cv", "1", "0", "0", NULL
        };
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 6, av);
        CHECK(ret == BRLCAD_OK,
              "brep_sph.s move_surface_cv 1 0 0 returns OK");
    }
    point_t after = VINIT_ZERO;
    int persisted = read_brep_cv(gedp, 0, 0, 0, after);
    CHECK(persisted == BRLCAD_OK &&
	NEAR_EQUAL(after[X], before[X] + gedp->dbip->dbi_local2base, NEAR_ENOUGH) &&
	NEAR_EQUAL(after[Y], before[Y], NEAR_ENOUGH) &&
	NEAR_EQUAL(after[Z], before[Z], NEAR_ENOUGH),
	"brep_sph.s CV move persists the requested delta");
}

/* ------------------------------------------------------------------ *
 * brep: select a CV and set its absolute position                     *
 * ------------------------------------------------------------------ */
static void
test_p6_brep_select_and_set(struct ged *gedp)
{
    /* Select face 0, CV (1, 0) */
    {
        const char *av[] = {
            "edit", "-i", "brep_sph.s", "select_surface_cv", "0", "1", "0", NULL
        };
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 7, av);
        CHECK(ret == BRLCAD_OK,
              "brep_sph.s intermediate select_surface_cv 0 1 0 returns OK");
    }
    /* Set the CV to (3, 4, 5) */
    {
        const char *av[] = {
            "edit", "brep_sph.s", "set_surface_cv_position", "3", "4", "5", NULL
        };
        bu_vls_trunc(gedp->ged_result_str, 0);
        int ret = ged_exec(gedp, 6, av);
        CHECK(ret == BRLCAD_OK,
              "brep_sph.s set_surface_cv_position 3 4 5 returns OK");
    }
    point_t after = VINIT_ZERO;
    int persisted = read_brep_cv(gedp, 0, 1, 0, after);
    CHECK(persisted == BRLCAD_OK &&
	NEAR_EQUAL(after[X], 3.0 * gedp->dbip->dbi_local2base, NEAR_ENOUGH) &&
	NEAR_EQUAL(after[Y], 4.0 * gedp->dbip->dbi_local2base, NEAR_ENOUGH) &&
	NEAR_EQUAL(after[Z], 5.0 * gedp->dbip->dbi_local2base, NEAR_ENOUGH),
	"brep_sph.s CV set persists the requested position");
}

/* ------------------------------------------------------------------ *
 * brep: bad face index rejected                                        *
 * ------------------------------------------------------------------ */
static void
test_p6_brep_bad_face(struct ged *gedp)
{
    point_t before = VINIT_ZERO;
    int readable = read_brep_cv(gedp, 0, 1, 0, before);
    CHECK(readable == BRLCAD_OK, "brep_sph.s invalid-face target is readable");
    const char *av[] = {
        "edit", "brep_sph.s", "select_surface_cv", "9999", "0", "0", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    int ret = ged_exec(gedp, 6, av);
    CHECK(ret == BRLCAD_ERROR, "brep_sph.s rejects an invalid face index");
    CHECK(strstr(bu_vls_cstr(gedp->ged_result_str), "invalid face index") != NULL,
          "brep_sph.s reports the invalid face index");
    point_t after = VINIT_ZERO;
    CHECK(readable == BRLCAD_OK &&
	read_brep_cv(gedp, 0, 1, 0, after) == BRLCAD_OK &&
	VNEAR_EQUAL(after, before, NEAR_ENOUGH),
	"brep_sph.s invalid face leaves the persisted CV unchanged");
}

/* ------------------------------------------------------------------ *
 * brep: move with no prior selection rejected                          *
 * ------------------------------------------------------------------ */
static void
test_p6_brep_move_no_selection(struct ged *gedp)
{
    point_t before = VINIT_ZERO;
    int readable = read_brep_cv(gedp, 0, 1, 0, before);
    CHECK(readable == BRLCAD_OK, "brep_sph.s no-selection target is readable");
    const char *av[] = {
        "edit", "brep_sph.s", "move_surface_cv", "1", "0", "0", NULL
    };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 6, av) == BRLCAD_ERROR,
          "brep_sph.s rejects a CV move without selection");
    point_t after = VINIT_ZERO;
    CHECK(readable == BRLCAD_OK &&
	read_brep_cv(gedp, 0, 1, 0, after) == BRLCAD_OK &&
	VNEAR_EQUAL(after, before, NEAR_ENOUGH),
	"brep_sph.s rejected move leaves the persisted CV unchanged");
}

/* ------------------------------------------------------------------ *
 * brep: --list-all-prim-ops includes brep                             *
 * ------------------------------------------------------------------ */
static void
test_p6_all_prim_ops_has_brep(struct ged *gedp)
{
    const char *av[] = { "edit", "--list-all-prim-ops=json", NULL };
    bu_vls_trunc(gedp->ged_result_str, 0);
    CHECK(ged_exec(gedp, 2, av) == BRLCAD_OK,
          "edit --list-all-prim-ops=json returns OK after brep added");
    const char *json = bu_vls_cstr(gedp->ged_result_str);
    CHECK(json && strstr(json, "\"brep\"") != NULL,
          "edit --list-all-prim-ops=json includes '\"brep\"'");
}


static void
check_brep_repair(bool condition, const char *message, const struct ged *gedp = nullptr)
{
    if (!condition)
	bu_exit(1, "%s%s%s\n", message, gedp ? ": " : "", gedp ? bu_vls_cstr(gedp->ged_result_str) : "");
}

static void
store_repair_brep(struct ged *gedp, const char *name, std::unique_ptr<ON_Brep> brep)
{
    struct rt_brep_internal *bip;
    BU_ALLOC(bip, struct rt_brep_internal);
    bip->magic = RT_BREP_INTERNAL_MAGIC;
    bip->brep = brep.release();
    check_brep_repair(wdb_export(wdb_dbopen(gedp->dbip, RT_WDB_TYPE_DB_DEFAULT), name, bip, ID_BREP, 1.0) == 0,
	"Could not store fixture", gedp);
}

static std::unique_ptr<ON_Brep>
read_repair_brep(struct ged *gedp, const char *name)
{
    const struct directory *dp = db_lookup(gedp->dbip, name, LOOKUP_QUIET);
    check_brep_repair(dp != RT_DIR_NULL, "Could not find fixture", gedp);
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    check_brep_repair(rt_db_get_internal(&intern, dp, gedp->dbip, nullptr) == ID_BREP, "Could not read fixture", gedp);
    const auto *bip = static_cast<const struct rt_brep_internal *>(intern.idb_ptr);
    std::unique_ptr<ON_Brep> brep(new ON_Brep(*bip->brep));
    rt_db_free_internal(&intern);
    return brep;
}

static int
run_brep_repair(struct ged *gedp, const char *name, const char *selection = nullptr)
{
    const char *argv[] = {"brep", name, "repair", "EC", selection};
    return ged_exec(gedp, selection ? 5 : 4, argv);
}

static void
test_brep_repair_box(struct ged *gedp)
{
    const char *name = "repair_box.s";
    constexpr int damaged_edge = 0;
    constexpr double damage = 0.25;
    const ON_3dPoint corners[] = {
	ON_3dPoint(0, 0, 0), ON_3dPoint(1, 0, 0), ON_3dPoint(1, 1, 0), ON_3dPoint(0, 1, 0),
	ON_3dPoint(0, 0, 1), ON_3dPoint(1, 0, 1), ON_3dPoint(1, 1, 1), ON_3dPoint(0, 1, 1)
    };
    std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
    check_brep_repair(box && box->IsValid(), "Invalid box fixture");
    ON_BrepEdge &edge = box->m_E[damaged_edge];
    const ON_Line expected(edge.PointAtStart(), edge.PointAtEnd());
    const ON_Interval domain(-5, 9);
    ON_BezierCurve bow(3, false, 3);
    bow.SetCV(0, expected.from);
    bow.SetCV(1, expected.PointAt(0.5) + ON_3dVector(0, 0, damage));
    bow.SetCV(2, expected.to);
    auto *bad_curve = new ON_NurbsCurve(bow);
    check_brep_repair(bad_curve->SetDomain(domain.Min(), domain.Max()) &&
	edge.ChangeEdgeCurve(box->AddEdgeCurve(bad_curve)), "Could not corrupt edge curve");

    ON_BrepTrim &trim = box->m_T[edge.m_ti[0]];
    const ON_Line uv(trim.PointAtStart(), trim.PointAtEnd());
    const ON_BoundingBox active_box = trim.m_pbox;
    const ON_Interval active_domain(0, 1);
    auto *extended_trim = new ON_LineCurve(uv.PointAt(-1), uv.PointAt(2));
    check_brep_repair(extended_trim->ChangeDimension(2) && extended_trim->SetDomain(-1, 2) &&
	box->SetTrimCurve(trim, box->AddTrimCurve(extended_trim), &active_domain), "Could not constrain trim proxy");
    trim.m_pbox = active_box;

    const char *conflict_name = "repair_conflict.s";
    std::unique_ptr<ON_Brep> conflict(new ON_Brep(*box));
    ON_BrepTrim &other_trim = conflict->m_T[edge.m_ti[1]];
    const ON_3dPoint trim_start = other_trim.PointAtStart();
    const ON_3dPoint trim_end = other_trim.PointAtEnd();
    const ON_3dPoint trim_mid = other_trim.PointAt(other_trim.Domain().Mid());
    ON_BezierCurve conflicting_trim(2, false, 3);
    conflicting_trim.SetCV(0, trim_start);
    conflicting_trim.SetCV(1, trim_mid + ON_3dVector(damage, damage, 0));
    conflicting_trim.SetCV(2, trim_end);
    check_brep_repair(other_trim.ChangeTrimCurve(conflict->AddTrimCurve(new ON_NurbsCurve(conflicting_trim))),
	"Could not create conflicting trim");
    store_repair_brep(gedp, conflict_name, std::move(conflict));
    check_brep_repair(run_brep_repair(gedp, conflict_name, "0") == BRLCAD_ERROR &&
	std::string(bu_vls_cstr(gedp->ged_result_str)).find("associated trims disagree") != std::string::npos,
	"Conflicting trims should not produce a replacement", gedp);
    const auto unchanged = read_repair_brep(gedp, conflict_name);
    check_brep_repair(unchanged->m_E[damaged_edge].PointAt(domain.Mid()).DistanceTo(expected.PointAt(0.5)) > BN_TOL_DIST,
	"Conflicting-trim repair modified the stored edge");

    store_repair_brep(gedp, name, std::move(box));

    const char *set_attr[] = {"attr", "set", name, "review_note", "preserved"};
    check_brep_repair(ged_exec(gedp, 5, set_attr) == BRLCAD_OK, "Could not set fixture attribute", gedp);
    check_brep_repair(run_brep_repair(gedp, name, "0,999") == BRLCAD_ERROR, "Out-of-range edge index accepted", gedp);
    check_brep_repair(run_brep_repair(gedp, name, "0-2147483647") == BRLCAD_ERROR, "Out-of-bounds edge range accepted", gedp);
    auto persisted = read_repair_brep(gedp, name);
    check_brep_repair(persisted->m_E[damaged_edge].PointAt(domain.Mid()).DistanceTo(expected.PointAt(0.5)) > BN_TOL_DIST,
	"Failed repair modified the stored edge");

    check_brep_repair(run_brep_repair(gedp, name, "0") == BRLCAD_OK && BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Repaired 1 edge curve(s).\n"),
	"Did not repair edge with correct endpoints and a bad interior", gedp);
    persisted = read_repair_brep(gedp, name);
    const ON_BrepEdge &fixed = persisted->m_E[damaged_edge];
    check_brep_repair(persisted->IsValid() && persisted->IsSolid(), "Repair did not preserve valid box topology");
    check_brep_repair(EQUAL(fixed.Domain().Min(), domain.Min()) && EQUAL(fixed.Domain().Max(), domain.Max()), "Edge domain changed");
    check_brep_repair(fixed.PointAtStart().DistanceTo(expected.from) <= BN_TOL_DIST &&
	fixed.PointAtEnd().DistanceTo(expected.to) <= BN_TOL_DIST &&
	fixed.PointAt(domain.Mid()).DistanceTo(expected.PointAt(0.5)) <= BN_TOL_DIST,
	"Repaired edge does not follow the trim in edge direction");

    const char *get_attr[] = {"attr", "get", name, "review_note"};
    check_brep_repair(ged_exec(gedp, 4, get_attr) == BRLCAD_OK && BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "preserved"),
	"Repair did not preserve the attribute", gedp);
    check_brep_repair(run_brep_repair(gedp, name) == BRLCAD_OK && BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Repaired 0 edge curve(s).\n"),
	"Repair rewrote healthy edges", gedp);
}

static void
test_brep_repair_cylinder(struct ged *gedp)
{
    const char *name = "repair_cylinder.s";
    constexpr double radius = 10;
    const ON_Circle circle(ON_3dPoint(0, 0, 0), radius);
    const ON_Cylinder cylinder(circle, radius);
    std::unique_ptr<ON_Brep> brep(ON_BrepCylinder(cylinder, true, true));
    check_brep_repair(brep && brep->IsValid(), "Invalid cylinder fixture");
    int closed_edge = 0;
    while (closed_edge < brep->m_E.Count() && !brep->m_E[closed_edge].IsClosed())
	++closed_edge;
    check_brep_repair(closed_edge < brep->m_E.Count(), "Cylinder has no closed edge");
    const std::string selection = std::to_string(closed_edge);
    ON_BrepEdge &edge = brep->m_E[closed_edge];
    const double height = edge.PointAtStart().z;
    store_repair_brep(gedp, name, std::unique_ptr<ON_Brep>(new ON_Brep(*brep)));
    check_brep_repair(run_brep_repair(gedp, name) == BRLCAD_OK && BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Repaired 0 edge curve(s).\n"),
	"Repair rewrote exact cylinder edges", gedp);

    edge.m_c3i = -1;
    edge.SetProxyCurve(nullptr);
    store_repair_brep(gedp, name, std::move(brep));
    check_brep_repair(run_brep_repair(gedp, name, selection.c_str()) == BRLCAD_OK &&
	BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Repaired 1 edge curve(s).\n"),
	"Could not reconstruct missing curved edge", gedp);
    const auto persisted = read_repair_brep(gedp, name);
    check_brep_repair(persisted->IsValid() && persisted->IsSolid(), "Repaired cylinder is not valid and solid");
    const ON_BrepEdge &fixed = persisted->m_E[closed_edge];
    constexpr int checks = 64;
    for (int sample = 0; sample <= checks; ++sample) {
	const ON_3dPoint point = fixed.PointAt(fixed.Domain().ParameterAt(double(sample) / checks));
	check_brep_repair(point.IsValid() && NEAR_EQUAL(point.z, height, BN_TOL_DIST) &&
	    NEAR_EQUAL(ON_2dVector(point.x, point.y).Length(), radius, BN_TOL_DIST),
	    "Reconstructed edge strays from the circle");
    }
}
static int
run_brep_repair_cmd(struct ged *gedp, const char *name, const char *subcmd,
	const char *arg1 = nullptr, const char *arg2 = nullptr)
{
    const char *argv[] = {"brep", name, "repair", subcmd, arg1, arg2};
    int argc = 4;
    if (arg1)
	argc = arg2 ? 6 : 5;
    return ged_exec(gedp, argc, argv);
}

/* Start with exact quarter-cylinder edges. Expanding the surface to a
 * full turn and wrapping just the corners sends the circular trims the
 * long way around. Use a nonzero domain origin and a non-radian period. */
static void
add_wrapped_sector(ON_Brep &brep, bool transposed)
{
    constexpr double radius = 2.0;
    const ON_Cylinder cylinder(ON_Circle(ON_3dPoint::Origin, radius), radius);
    std::unique_ptr<ON_RevSurface> sector(cylinder.RevSurfaceForm());
    constexpr double cut = 2.0;
    constexpr double period = 8.0;
    constexpr double extent = period / 8;
    check_brep_repair(sector && sector->SetAngleRadians(-ON_PI / 4, ON_PI / 4) &&
	    sector->SetDomain(0, cut - extent, cut + extent) &&
	    (!transposed || sector->Transpose()), "Could not create SEAM sector");
    ON_BrepFace *face = brep.NewFace(*sector);
    check_brep_repair(face && face->OuterLoop(), "Could not create SEAM face");
    ON_BrepLoop &loop = *face->OuterLoop();
    ON_RevSurface *full = ON_RevSurface::Cast(brep.m_S[face->m_si]);
    const int angular = transposed ? 1 : 0;
    check_brep_repair(full && full->SetAngleRadians(0, ON_2PI) &&
	    full->SetDomain(angular, cut, cut + period), "Could not expand SEAM sector");
    for (int i = 0; i < loop.TrimCount(); ++i) {
	ON_BrepTrim &trim = *loop.Trim(i);
	ON_2dPoint a(trim.PointAtStart()), b(trim.PointAtEnd());
	if (a[angular] < cut)
	    a[angular] += period;
	if (b[angular] < cut)
	    b[angular] += period;
	check_brep_repair(trim.ChangeTrimCurve(brep.AddTrimCurve(new ON_LineCurve(a, b))),
		"Could not wrap SEAM trim");
    }
    brep.FlipLoop(loop);
    face->m_bRev = !face->m_bRev;
}

static void
test_brep_repair_seam(struct ged *gedp)
{
    std::unique_ptr<ON_Brep> sectors(new ON_Brep);
    add_wrapped_sector(*sectors, false);
    add_wrapped_sector(*sectors, true);
    sectors->SetTolerancesBoxesAndFlags();
    for (int i = 0; i < sectors->m_E.Count(); ++i)
	sectors->m_E[i].m_tolerance = 0.0;
    ON_TextLog log;
    check_brep_repair(sectors->IsValid(&log), "Invalid SEAM fixture");

    const char *name = "repair_seam.s";
    store_repair_brep(gedp, name, std::unique_ptr<ON_Brep>(new ON_Brep(*sectors)));
    check_brep_repair(run_brep_repair_cmd(gedp, name, "SEAM", "0", "1") == BRLCAD_OK &&
	    BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Relocated 2 periodic seam(s).\n"),
	    "SEAM failed to relocate both cuts", gedp);
    const auto fixed = read_repair_brep(gedp, name);
    check_brep_repair(fixed->IsValid() && fixed->m_E.Count() == sectors->m_E.Count() &&
	    fixed->m_T.Count() == sectors->m_T.Count(), "SEAM changed topology");
    for (int i = 0; i < fixed->m_T.Count(); ++i) {
	const ON_BrepTrim &trim = fixed->m_T[i];
	const ON_BrepTrim &before = sectors->m_T[i];
	const ON_BrepEdge &edge = *before.Edge();
	check_brep_repair(trim.m_ei == before.m_ei &&
		(trim.m_bRev3d != trim.Face()->m_bRev) == (before.m_bRev3d != before.Face()->m_bRev) &&
		trim.PointAtEnd().DistanceTo(fixed->m_T[fixed->NextTrim(i)].PointAtStart()) <= ON_ZERO_TOLERANCE,
		"SEAM changed edge use or opened a loop");
	const ON_3dPoint uv = trim.PointAt(trim.Domain().Mid());
	const ON_3dPoint target = edge.PointAt(edge.Domain().Mid());
	check_brep_repair(trim.SurfaceOf()->PointAt(uv.x, uv.y).DistanceTo(target) <= BN_TOL_DIST &&
		trim.Edge()->PointAt(trim.Edge()->Domain().Mid()).DistanceTo(target) <= ON_ZERO_TOLERANCE,
		"SEAM lost the original edge");
    }
    check_brep_repair(run_brep_repair_cmd(gedp, name, "SEAM") == BRLCAD_OK &&
	    BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Relocated 0 periodic seam(s).\n"),
	    "SEAM rewrote repaired faces", gedp);

    /* Break a reference edge on the second face. The first face must
     * remain untouched if the second cannot be verified. */
    const char *bad = "repair_seam_bad.s";
    ON_BrepEdge &edge = *sectors->m_F[1].OuterLoop()->Trim(0)->Edge();
    ON_BezierCurve bent(3, false, 3);
    bent.SetCV(0, edge.PointAtStart());
    bent.SetCV(1, edge.PointAt(edge.Domain().Mid()) + ON_3dVector(1, 0, 0));
    bent.SetCV(2, edge.PointAtEnd());
    check_brep_repair(edge.ChangeEdgeCurve(sectors->AddEdgeCurve(new ON_NurbsCurve(bent))),
	    "Could not damage SEAM reference edge");
    store_repair_brep(gedp, bad, std::move(sectors));
    check_brep_repair(run_brep_repair_cmd(gedp, bad, "SEAM") == BRLCAD_ERROR,
	    "SEAM ignored a mismatched reference edge", gedp);
    const auto unchanged = read_repair_brep(gedp, bad);
    const ON_RevSurface *rev = ON_RevSurface::Cast(unchanged->m_F[0].SurfaceOf());
    check_brep_repair(rev && ZERO(rev->m_angle.Min()), "SEAM wrote a partial repair");
}

/* Two quarters of a sphere share a pair of meridians. Each loop
 * needlessly visits a private copy of a pole along the longitude cut.
 * The two equatorial semicircles mate with the same flat disk. */
static void
test_brep_repair_poles(struct ged *gedp)
{
    auto model = std::make_unique<ON_Brep>();
    ON_Brep &b = *model;
    const ON_Sphere sphere(ON_3dPoint::Origin, 1.0);
    const int si = b.AddSurface(sphere.RevSurfaceForm(false));
    const ON_Surface &s = *b.m_S[si];
    const double north = s.Domain(1).Max();
    const int east = b.NewVertex(s.PointAt(0, 0), 0).m_vertex_index;
    const int west = b.NewVertex(s.PointAt(ON_PI, 0), 0).m_vertex_index;
    const int pole = b.NewVertex(sphere.NorthPole(), 0).m_vertex_index;
    auto edge = [&](int from, int to, int dir, double level, double start, double end) {
	std::unique_ptr<ON_Curve> c(s.IsoCurve(dir, level));
	check_brep_repair(c && c->Trim(ON_Interval(start, end)), "Could not create spherical edge");
	return b.NewEdge(b.m_V[from], b.m_V[to], b.AddEdgeCurve(c.release()), nullptr, 0).m_edge_index;
    };
    const int first = edge(east, pole, 1, 0, 0, north);
    const int second = edge(west, pole, 1, ON_PI, 0, north);
    const int equator[] = {edge(east, west, 0, 0, 0, ON_PI), edge(west, east, 0, 0, ON_PI, ON_2PI)};
    for (int side = 0; side < 2; ++side) {
	ON_BrepLoop &loop = b.NewLoop(ON_BrepLoop::outer, b.NewFace(si));
	auto line = [&](ON_2dPoint a, ON_2dPoint z) {
	    return b.AddTrimCurve(new ON_LineCurve(a, z));
	};
	const ON_2dPoint a(0, 0), cut(ON_2PI, 0), top(ON_PI, north);
	const ON_2dPoint z(side ? -ON_PI : ON_PI, 0);
	if (!side) {
	    b.NewTrim(b.m_E[first], false, loop, line(cut, top));
	    b.NewTrim(b.m_E[second], true, loop, line(top, z));
	    b.NewTrim(b.m_E[equator[side]], true, loop, line(z, a));
	} else {
	    b.NewTrim(b.m_E[equator[side]], true, loop, line(a, z));
	    b.NewTrim(b.m_E[second], false, loop, line(z, top));
	    b.NewTrim(b.m_E[first], true, loop, line(top, cut));
	}
	const double level = side ? north : -north;
	const int extra = b.NewVertex(s.PointAt(0, level), 0).m_vertex_index;
	const int seam = side ? edge(east, extra, 1, 0, 0, north) : edge(extra, east, 1, 0, -north, 0);
	const ON_2dPoint start = side ? cut : a, end = side ? a : cut;
	const ON_2dPoint p(start.x, level), q(end.x, level);
	b.NewTrim(b.m_E[seam], !side, loop, line(start, p));
	b.NewSingularTrim(b.m_V[extra], loop, side ? ON_Surface::N_iso : ON_Surface::S_iso, line(p, q));
	b.NewTrim(b.m_E[seam], side != 0, loop, line(q, end));
    }

    auto *plane = new ON_PlaneSurface(ON_Plane::World_xy);
    for (int dir = 0; dir < 2; ++dir)
	plane->SetExtents(dir, ON_Interval(-1, 1), true);
    ON_BrepFace &disk = b.NewFace(b.AddSurface(plane));
    disk.m_bRev = true;
    ON_BrepLoop &rim = b.NewLoop(ON_BrepLoop::outer, disk);
    for (int ei : equator) {
	auto *arc = b.m_E[ei].DuplicateCurve();
	check_brep_repair(arc && arc->ChangeDimension(2), "Could not project equator");
	b.NewTrim(b.m_E[ei], false, rim, b.AddTrimCurve(arc));
    }
    b.SetTolerancesBoxesAndFlags();
    for (int i = 0; i < b.m_E.Count(); ++i)
	b.m_E[i].m_tolerance = 0.0;
    ON_TextLog log;
    check_brep_repair(b.IsValid(&log), "Invalid pole fixture");
    /* A late orientation failure must also roll back seam edge and
     * vertex deletions on both faces. */
    const char *bad = "repair_poles_bad.s";
    auto reversed = std::make_unique<ON_Brep>(b);
    reversed->m_F[1].m_bRev = !reversed->m_F[1].m_bRev;
    store_repair_brep(gedp, bad, std::move(reversed));
    check_brep_repair(run_brep_repair_cmd(gedp, bad, "SEAM", "-p") == BRLCAD_ERROR,
	    "SEAM accepted conflicting pole orientations", gedp);
    const auto unchanged = read_repair_brep(gedp, bad);
    check_brep_repair(unchanged->m_E.Count() == b.m_E.Count() && unchanged->m_V.Count() == b.m_V.Count(),
	    "SEAM persisted topology changes after a rejected repair");

    const char *name = "repair_poles.s";
    const int original_edges = b.m_E.Count();
    store_repair_brep(gedp, name, std::move(model));
    check_brep_repair(run_brep_repair_cmd(gedp, name, "SEAM", "-p", "0") == BRLCAD_ERROR &&
	    read_repair_brep(gedp, name)->m_E.Count() == original_edges, "SEAM allowed a partial pole edit", gedp);
    check_brep_repair(run_brep_repair_cmd(gedp, name, "SEAM", "-p") == BRLCAD_OK &&
	    BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Relocated 2 periodic seam(s).\n"),
	    "SEAM could not rebuild pole pair", gedp);
    const auto fixed = read_repair_brep(gedp, name);
    check_brep_repair(fixed->IsValid(&log) && fixed->IsSolid() && fixed->m_E.Count() == 4 &&
	    fixed->m_V.Count() == 3, "SEAM did not recover the closed hemisphere");
    for (int i = 0; i < 2; ++i) {
	const ON_BrepLoop &loop = *fixed->m_F[i].OuterLoop();
	check_brep_repair(loop.TrimCount() == 4 && fixed->LoopDirection(loop) == 1 &&
		fixed->m_F[i].SurfaceOf()->IsSphere(), "Invalid repaired spherical sector");
	int singular = 0;
	for (int k = 0; k < loop.TrimCount(); ++k) {
	    const auto &t = *loop.Trim(k);
	    if (t.m_type == ON_BrepTrim::singular && t.m_vi[0] == pole && t.m_vi[1] == pole)
		++singular;
	}
	check_brep_repair(singular == 1, "Pole connector did not use the shared vertex");
    }
    check_brep_repair(run_brep_repair_cmd(gedp, name, "SEAM", "-p") == BRLCAD_OK &&
	    BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Relocated 0 periodic seam(s).\n"),
	    "SEAM rewrote a repaired pole pair", gedp);
}

static void
check_box_seams(const ON_Brep &box)
{
    check_brep_repair(box.IsValid() && box.IsSolid(), "SNAP lost the solid");
    constexpr int checks = 64;
    for (int ti = 0; ti < box.m_T.Count(); ++ti) {
	const ON_BrepTrim &trim = box.m_T[ti];
	const ON_BrepEdge &edge = box.m_E[trim.m_ei];
	const ON_Line line(box.m_V[edge.m_vi[0]].point, box.m_V[edge.m_vi[1]].point);
	for (int k = 0; k <= checks; ++k) {
	    const double f = double(k) / checks;
	    const ON_3dPoint uv = trim.PointAt(trim.Domain().ParameterAt(f));
	    const ON_3dPoint point = trim.SurfaceOf()->PointAt(uv.x, uv.y);
	    double t;
	    check_brep_repair(line.ClosestPointTo(point, &t) &&
		    point.DistanceTo(line.PointAt(std::clamp(t, 0.0, 1.0))) <= BN_TOL_DIST &&
		    edge.PointAt(edge.Domain().ParameterAt(f)).DistanceTo(line.PointAt(f)) <= BN_TOL_DIST,
		    "SNAP left a gap or moved a box boundary");
	}
    }
}

/* Sew two rectangular hole loops to a single ring halfway through a
 * slab. The bottom face of ON_BrepBox exchanges x and y in UV. */
static void
test_wall_group(struct ged *gedp, const ON_3dPoint *corners, bool mismatch)
{
    const char *name = mismatch ? "repair_shifted.s" : "repair_group.s";
    std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
    check_brep_repair(box && box->IsValid(), "Invalid GROUP fixture");
    constexpr double mid = 0.5, tol = 0.001, margin = 0.1;
    constexpr int sides = 4, bottom = 4, top = 5;
    const ON_3dPoint rim[sides] = {
	ON_3dPoint(0.2, 0.3, mid), ON_3dPoint(0.8, 0.3, mid),
	ON_3dPoint(0.8, 0.7, mid), ON_3dPoint(0.2, 0.7, mid)
    };
    const int vi = box->m_V.Count(), ei = box->m_E.Count(), fi = box->m_F.Count();
    for (const auto &p : rim)
	box->NewVertex(p, tol);
    for (int i = 0; i < sides; ++i) {
	const int j = (i + 1) % sides;
	/* The middle control exceeds the projection budget. A
	 * quadratic reaches only half of its control displacement. */
	ON_BezierCurve span(3, false, 3);
	ON_3dPoint control = ON_Line(rim[i], rim[j]).PointAt(0.5);
	control.z += 1.5 * margin;
	check_brep_repair(span.SetCV(0, rim[i]) && span.SetCV(1, control) && span.SetCV(2, rim[j]),
		"Cannot create curved GROUP edge");
	const int ci = box->AddEdgeCurve(new ON_NurbsCurve(span));
	box->NewEdge(box->m_V[vi+i], box->m_V[vi+j], ci);
    }
    for (int cap : {bottom, top}) {
	ON_BrepFace &face = box->m_F[cap];
	ON_BrepLoop &loop = box->NewLoop(ON_BrepLoop::inner, face);
	const bool reverse = cap == top;
	auto uv = [&](const ON_3dPoint &p) {
	    const double u = reverse ? p.x : p.y;
	    const double v = reverse ? p.y : p.x;
	    return ON_2dPoint(face.Domain(0).ParameterAt(u), face.Domain(1).ParameterAt(v));
	};
	for (int k = 0; k < sides; ++k) {
	    const int i = reverse ? sides - 1 - k : k;
	    const int j = (i + 1) % sides;
	    const ON_2dPoint a = uv(rim[reverse ? j : i]), b = uv(rim[reverse ? i : j]);
	    ON_Curve *curve;
	    if (mismatch && reverse && !i) {
		/* All endpoints still agree after projection. Only the
		 * interior of one trim strays from the planned wall. */
		ON_Polyline line;
		line.Append(ON_3dPoint(a));
		line.Append(ON_3dPoint(uv(ON_3dPoint(mid, rim[i].y + margin, mid))));
		line.Append(ON_3dPoint(b));
		curve = new ON_PolylineCurve(line);
		check_brep_repair(curve->ChangeDimension(2), "Invalid bowed trim");
	    } else {
		curve = new ON_LineCurve(a, b);
	    }
	    box->NewTrim(box->m_E[ei+i], reverse, loop, box->AddTrimCurve(curve));
	}
    }
    box->SetTolerancesBoxesAndFlags(false, false, false);
    for (int i = 0; i < sides; ++i) {
	box->m_V[vi+i].m_tolerance = tol;
	box->m_E[ei+i].m_tolerance = mid + margin;
    }
    ON_TextLog log;
    check_brep_repair(box->IsValid(&log), "Invalid collapsed ring");
    check_brep_repair(box->IsSolid(), "Open collapsed ring");
    store_repair_brep(gedp, name, std::move(box));
    const std::string seed = std::to_string(vi);
    auto report = [&](const char *text) {
	return std::strstr(bu_vls_cstr(gedp->ged_result_str), text);
    };
    /* Even a generous movement budget cannot reconcile the two
     * separated planes while retaining a single vertex per corner. */
    const char *propagate[] = {"brep", name, "repair", "GROUP", "-n", "-p", "1"};
    check_brep_repair(ged_exec(gedp, 7, propagate) == BRLCAD_OK &&
	    report("No common support fit") && report("refitted=0"),
	    "Propagation missed a fixed support conflict", gedp);
    check_brep_repair(run_brep_repair_cmd(gedp, name, "GROUP", "-n", seed.c_str()) == BRLCAD_OK &&
	    report("components=1 vertices=4 fixed-edge-conflicts=4") &&
	    report(mismatch ? "projected rim disagrees with a cap trim" : "wall-groups=1") &&
	    read_repair_brep(gedp, name)->m_F.Count() == fi, "GROUP preview or traversal failed", gedp);
    check_brep_repair(run_brep_repair_cmd(gedp, name, "GROUP", "-w", seed.c_str()) == BRLCAD_OK,
	    "GROUP repair failed", gedp);
    const auto fixed = read_repair_brep(gedp, name);
    if (mismatch) {
	check_brep_repair(fixed->m_F.Count() == fi && fixed->m_V.Count() == vi+sides &&
		NEAR_EQUAL(fixed->m_V[vi].point.z, mid, ON_ZERO_TOLERANCE), "GROUP split an incompatible rim");
	return;
    }
    check_brep_repair(fixed->IsValid() && fixed->IsSolid() && fixed->m_F.Count() == fi+sides &&
	    fixed->m_E.Count() == ei+3*sides && fixed->m_V.Count() == vi+2*sides,
	    "GROUP did not close the entire hole");
    for (int i = vi; i < fixed->m_V.Count(); ++i) {
	const ON_BrepVertex &v = fixed->m_V[i];
	check_brep_repair(EQUAL(v.m_tolerance, tol) && v.EdgeCount() == 3 &&
		NEAR_EQUAL(std::abs(v.point.z - mid), mid, ON_ZERO_TOLERANCE), "Invalid split vertex");
    }
    check_brep_repair(run_brep_repair_cmd(gedp, name, "VERTEX", "-n") == BRLCAD_OK &&
	    report("movable=0 conflicting=0 unresolved=0"), "GROUP left endpoint conflicts", gedp);
    check_brep_repair(run_brep_repair_cmd(gedp, name, "GROUP", "-w") == BRLCAD_OK &&
	    report("components=0") && read_repair_brep(gedp, name)->m_F.Count() == fi+sides,
	    "GROUP was not idempotent", gedp);
}

/* The first two corners must move together. The third conflict
 * shares faces with them but lies beyond a sound vertex on each path. */
static void
test_group_propagation(struct ged *gedp, const ON_3dPoint *corners)
{
    const char *name = "repair_propagate.s";
    std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
    check_brep_repair(box && box->IsValid(), "Invalid propagation fixture");
    constexpr int first = 0, second = 1, separate = 6;
    constexpr double tol = 0.001, max_drift = 0.06;
    for (int vi : {first, second, separate}) {
	ON_BrepVertex &v = box->m_V[vi];
	v.point.x += vi == first ? 0.02 : max_drift;
	v.m_tolerance = tol;
	for (int j = 0; j < v.EdgeCount(); ++j) {
	    ON_BrepEdge &e = box->m_E[v.m_ei[j]];
	    const ON_3dPoint &a = box->m_V[e.m_vi[0]].point;
	    const ON_3dPoint &b = box->m_V[e.m_vi[1]].point;
	    auto *curve = new ON_LineCurve(a, b);
	    check_brep_repair(curve->SetDomain(e.Domain().Min(), e.Domain().Max()) &&
		    e.ChangeEdgeCurve(box->AddEdgeCurve(curve)),
		    "Cannot displace propagation edge");
	    e.m_tolerance = max_drift + tol;
	}
    }
    box->CullUnused3dCurves();
    ON_TextLog log;
    check_brep_repair(box->IsValid(&log), "Invalid displaced box");
    const ON_3dPoint before = box->m_V[first].point;
    const ON_3dPoint outside = box->m_V[separate].point;
    store_repair_brep(gedp, name, std::move(box));
    auto report = [&](const char *text) {
	return std::strstr(bu_vls_cstr(gedp->ged_result_str), text);
    };
    const char *preview[] = {"brep", name, "repair", "GROUP", "-n", "-p", "0.1", "0"};
    check_brep_repair(ged_exec(gedp, 8, preview) == BRLCAD_OK &&
	    report("regions=1 vertices=2 refitted=1") && report("edges=5 fixed boundary=4") &&
	    read_repair_brep(gedp, name)->m_V[first].point.DistanceTo(before) <= ON_ZERO_TOLERANCE,
	    "Propagation preview escaped the endpoint boundary", gedp);
    const char *apply[] = {"brep", name, "repair", "GROUP", "-p", "0.04", "0"};
    check_brep_repair(ged_exec(gedp, 7, apply) == BRLCAD_OK && report("refitted=0") &&
	    read_repair_brep(gedp, name)->m_V[first].point.DistanceTo(before) <= ON_ZERO_TOLERANCE,
	    "Propagation wrote a partial region", gedp);
    apply[5] = "0.1";
    check_brep_repair(ged_exec(gedp, 7, apply) == BRLCAD_OK && report("refitted=1"),
	    "Propagation rejected a feasible region", gedp);
    const auto fixed = read_repair_brep(gedp, name);
    check_brep_repair(fixed->IsValid() && fixed->IsSolid(), "Propagation opened the solid");
    for (int vi = 0; vi < fixed->m_V.Count(); ++vi) {
	const ON_BrepVertex &v = fixed->m_V[vi];
	if (vi == first || vi == second) {
	    check_brep_repair(v.point.DistanceTo(corners[vi]) <= tol && EQUAL(v.m_tolerance, tol),
		    "Propagation missed a corner or changed its tolerance");
	} else {
	    check_brep_repair(v.point.DistanceTo(vi == separate ? outside : corners[vi]) <= ON_ZERO_TOLERANCE,
		    "Propagation changed a fixed or unselected vertex");
	}
    }
    check_brep_repair(ged_exec(gedp, 7, apply) == BRLCAD_OK && report("regions=0"),
	    "Propagation did not stop at repaired endpoints", gedp);
    check_brep_repair(run_brep_repair_cmd(gedp, name, "GROUP", "-p", "-1") == BRLCAD_ERROR,
	    "Propagation accepted an invalid displacement");
}

static void
test_brep_repair_extended(struct ged *gedp)
{
    const ON_3dPoint corners[] = {
	ON_3dPoint(0, 0, 0), ON_3dPoint(1, 0, 0), ON_3dPoint(1, 1, 0), ON_3dPoint(0, 1, 0),
	ON_3dPoint(0, 0, 1), ON_3dPoint(1, 0, 1), ON_3dPoint(1, 1, 1), ON_3dPoint(0, 1, 1)
    };

    test_wall_group(gedp, corners, false);
    test_wall_group(gedp, corners, true);
    test_group_propagation(gedp, corners);

    /* Three edge ends lie on an equilateral triangle around each
     * corner. At the second corner every pair fits in the tolerance
     * diameter, but the triangle has no common tolerance ball. */
    {
	const char *name = "repair_vertex.s";
	std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
	check_brep_repair(box && box->IsValid(), "Invalid VERTEX box");
	constexpr double tolerance = 0.01;
	constexpr int good = 0, bad = 6;
	for (int vi : {good, bad}) {
	    ON_BrepVertex &v = box->m_V[vi];
	    check_brep_repair(v.EdgeCount() == 3, "Expected three incident edges");
	    const double radius = (vi == good ? 0.9 : 1.1) * tolerance;
	    for (int i = 0; i < v.EdgeCount(); ++i) {
		const double angle = ON_2PI * i / v.EdgeCount();
		const ON_3dPoint p = v.point + radius * ON_3dVector(std::cos(angle), std::sin(angle), 0);
		ON_BrepEdge &edge = box->m_E[v.m_ei[i]];
		auto *curve = edge.DuplicateCurve();
		check_brep_repair(curve && (edge.m_vi[0] == vi ? curve->SetStartPoint(p) : curve->SetEndPoint(p)) &&
			edge.ChangeEdgeCurve(box->AddEdgeCurve(curve)), "Could not offset corner edge");
		edge.m_tolerance = radius;
	    }
	    v.m_tolerance = tolerance;
	}
	ON_BrepVertex &displaced = box->m_V[good];
	const ON_3dPoint anchor = displaced.point;
	displaced.point.z += 2 * tolerance;
	const ON_3dPoint before = displaced.point;
	store_repair_brep(gedp, name, std::move(box));
	check_brep_repair(run_brep_repair_cmd(gedp, name, "VERTEX", "-n") == BRLCAD_OK &&
		std::strstr(bu_vls_cstr(gedp->ged_result_str), "movable=1 conflicting=1") &&
		std::strstr(bu_vls_cstr(gedp->ged_result_str), "Edge ends alone") &&
		read_repair_brep(gedp, name)->m_V[good].point.DistanceTo(before) <= ON_ZERO_TOLERANCE,
		"VERTEX preview failed to distinguish joint feasibility", gedp);
	check_brep_repair(run_brep_repair_cmd(gedp, name, "VERTEX") == BRLCAD_ERROR &&
		read_repair_brep(gedp, name)->m_V[good].point.DistanceTo(before) <= ON_ZERO_TOLERANCE,
		"VERTEX wrote a partial repair", gedp);
	check_brep_repair(run_brep_repair_cmd(gedp, name, "VERTEX", "0") == BRLCAD_OK,
		"VERTEX rejected a feasible corner", gedp);
	const auto fixed = read_repair_brep(gedp, name);
	const ON_BrepVertex &v = fixed->m_V[good];
	check_brep_repair(fixed->IsSolid() && EQUAL(v.m_tolerance, tolerance) &&
		v.point.DistanceTo(anchor) <= tolerance, "VERTEX changed tolerance or missed trim ends");
	for (int i = 0; i < v.EdgeCount(); ++i) {
	    const ON_BrepEdge &edge = fixed->m_E[v.m_ei[i]];
	    const ON_3dPoint p = edge.m_vi[0] == good ? edge.PointAtStart() : edge.PointAtEnd();
	    check_brep_repair(p.DistanceTo(v.point) <= tolerance, "VERTEX missed an edge end");
	}
	check_brep_repair(run_brep_repair_cmd(gedp, name, "VERTEX", "0") == BRLCAD_OK &&
		std::strstr(bu_vls_cstr(gedp->ged_result_str), "movable=0 conflicting=0"),
		"VERTEX was not idempotent", gedp);
    }

    /* A nested cylinder in place of a planar cap leaves the edge
     * ends intact but makes their lifted trims incompatible. The
     * axis offset must be subtracted from the radial separation. */
    {
	const char *name = "repair_vertex_gap.s";
	const ON_Cylinder outer(ON_Circle(ON_3dPoint::Origin, 2.0), 1.0);
	const ON_Cylinder inner(ON_Circle(ON_3dPoint(0.25, 0, 0), 1.0), 1.0);
	std::unique_ptr<ON_Brep> cylinder(ON_BrepCylinder(outer, true, false));
	check_brep_repair(cylinder && cylinder->m_F.Count() == 2, "Invalid VERTEX cylinder fixture");
	ON_BrepFace &cap = cylinder->m_F[1];
	cap.m_si = cylinder->AddSurface(inner.RevSurfaceForm());
	check_brep_repair(cap.m_si >= 0, "Could not install nested surface");
	cap.SetProxySurface(cylinder->m_S[cap.m_si]);
	store_repair_brep(gedp, name, std::move(cylinder));
	check_brep_repair(run_brep_repair_cmd(gedp, name, "VERTEX", "-n") == BRLCAD_OK &&
		std::strstr(bu_vls_cstr(gedp->ged_result_str), "support gap of at least 0.75 mm") &&
		!std::strstr(bu_vls_cstr(gedp->ged_result_str), "Edge ends alone"),
		"VERTEX did not separate support conflicts from edge conflicts", gedp);
    }

    /* 1. LOOPS: misoriented / misclassified outer loop */
    {
	const char *name = "repair_loops.s";
	std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
	check_brep_repair(box && box->IsValid(), "Invalid box fixture for LOOPS");
	ON_BrepLoop &lp = box->m_L[box->m_F[0].m_li[0]];
	box->FlipLoop(lp);
	lp.m_type = ON_BrepLoop::inner;
	check_brep_repair(!box->IsValid(), "Flipped loop should make box invalid");
	store_repair_brep(gedp, name, std::move(box));
	check_brep_repair(run_brep_repair_cmd(gedp, name, "LOOPS", "0") == BRLCAD_OK,
	    "LOOPS repair failed", gedp);
	const auto fixed = read_repair_brep(gedp, name);
	check_brep_repair(fixed->IsValid() && fixed->IsSolid(),
	    "LOOPS repair did not restore valid solid box");
    }

    /* 2. PC: drifted 2D trim pcurve rebuilt via pullback */
    {
	const char *name = "repair_pc.s";
	std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
	check_brep_repair(box && box->IsValid(), "Invalid box fixture for PC");
	const int ti = box->m_E[0].m_ti[0];
	ON_BrepTrim &tr = box->m_T[ti];
	/* Leave the loop closed at a slightly displaced corner. The
	 * exact pullback would separate this trim from its neighbor. */
	ON_BrepTrim &prev = box->m_T[box->PrevTrim(ti)];
	const ON_3dPoint join = tr.PointAtStart() + (tr.PointAtEnd() - tr.PointAtStart()) * (BN_TOL_DIST / 2);
	std::unique_ptr<ON_NurbsCurve> neighbor(prev.NurbsCurve());
	check_brep_repair(neighbor && neighbor->SetEndPoint(join) &&
		prev.ChangeTrimCurve(box->AddTrimCurve(neighbor.release())), "Could not offset PC join");
	box->SetTrimIsoFlags(prev);
	ON_BezierCurve bad_uv(2, false, 3);
	bad_uv.SetCV(0, join);
	bad_uv.SetCV(1, tr.PointAt(tr.Domain().Mid()) + ON_3dVector(0.2, 0.2, 0.0));
	bad_uv.SetCV(2, tr.PointAtEnd());
	check_brep_repair(tr.ChangeTrimCurve(box->AddTrimCurve(new ON_NurbsCurve(bad_uv))),
	    "Could not corrupt 2D trim for PC test");
	store_repair_brep(gedp, name, std::move(box));
	const std::string tstr = std::to_string(ti);
	check_brep_repair(run_brep_repair_cmd(gedp, name, "PC", tstr.c_str()) == BRLCAD_OK,
	    "PC repair failed", gedp);
	const auto fixed = read_repair_brep(gedp, name);
	check_brep_repair(fixed->IsValid() && fixed->IsSolid(),
	    "PC repair did not restore valid solid box");
	check_brep_repair(fixed->m_T[ti].PointAtStart().DistanceTo(join) <= ON_ZERO_TOLERANCE,
	    "PC opened an existing loop join");
    }

    /* 3. SNAP: localized NURBS boundary CV fit closes a surface seam gap */
    {
	const char *name = "repair_snap.s";
	std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
	check_brep_repair(box && box->IsValid(), "Invalid box fixture for SNAP");
	ON_BrepEdge &e0 = box->m_E[0];
	const int fi0 = box->m_T[e0.m_ti[0]].FaceIndexOf();
	ON_BrepFace &f0 = box->m_F[fi0];
	std::unique_ptr<ON_NurbsSurface> ns0(new ON_NurbsSurface);
	check_brep_repair(f0.SurfaceOf()->GetNurbForm(*ns0) != 0, "Could not get NURB form for SNAP");
	for (int i = 0; i < ns0->CVCount(0); ++i) {
	    for (int j = 0; j < ns0->CVCount(1); ++j) {
		ON_3dPoint pt;
		ns0->GetCV(i, j, pt);
		pt.z += 0.05;
		ns0->SetCV(i, j, pt);
	    }
	}
	f0.m_si = box->AddSurface(ns0.release());
	f0.SetProxySurface(box->m_S[f0.m_si]);
	store_repair_brep(gedp, name, std::move(box));
	check_brep_repair(run_brep_repair_cmd(gedp, name, "SNAP", "0") == BRLCAD_OK,
	    "SNAP repair failed", gedp);
	const auto fixed = read_repair_brep(gedp, name);
	check_box_seams(*fixed);
    }

    /* Reparameterizing the same line must be a no-op, including
     * when a trim runs opposite the shared edge. */
    {
	const char *name = "repair_speed.s";
	std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
	ON_BrepEdge &edge = box->m_E[0];
	ON_BrepTrim &trim = box->m_T[edge.m_ti[0]];
	ON_BezierCurve speed(2, false, 3);
	speed.SetCV(0, trim.PointAtStart());
	speed.SetCV(1, trim.PointAtStart());
	speed.SetCV(2, trim.PointAtEnd());
	check_brep_repair(trim.ChangeTrimCurve(box->AddTrimCurve(new ON_NurbsCurve(speed))),
		"Could not reparameterize trim");
	store_repair_brep(gedp, name, std::move(box));
	check_brep_repair(run_brep_repair_cmd(gedp, name, "SNAP", "0") == BRLCAD_OK &&
		BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Snapped 0 edge seam(s).\n"),
		"SNAP moved coincident traces with different speeds", gedp);
    }

    /* Neither side is a reference. Bow the two boundary rows in
     * opposite directions, leaving all four adjacent edges intact. */
    {
	const char *name = "repair_joint.s";
	std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
	const ON_BrepEdge &edge = box->m_E[0];
	constexpr double bow = 0.04;
	constexpr double weight = 1.5;
	for (int s = 0; s < 2; ++s) {
	    const ON_BrepTrim &trim = box->m_T[edge.m_ti[s]];
	    ON_BrepFace &face = box->m_F[trim.FaceIndexOf()];
	    std::unique_ptr<ON_NurbsSurface> ns(new ON_NurbsSurface);
	    const ON_3dPoint uv = trim.PointAt(trim.Domain().Mid());
	    const int dir = EQUAL(uv.x, face.Domain(0).Mid()) ? 0 : 1;
	    check_brep_repair(face.GetNurbForm(*ns) == 1 && ns->IncreaseDegree(dir, 2) &&
		    ns->MakeRational(), "Could not initialize rational SNAP surface");
	    const int row = EQUAL(uv[1-dir], face.Domain(1-dir).Min()) ? 0 : 1;
	    const int u = dir ? row : 1;
	    const int v = dir ? 1 : row;
	    ON_3dPoint p;
	    check_brep_repair(ns->GetCV(u, v, p), "Missing seam control");
	    p.z += s ? -bow : bow;
	    check_brep_repair(ns->SetCV(u, v, ON_4dPoint(weight * p.x, weight * p.y, weight * p.z, weight)),
		    "Could not bow the seam");
	    face.m_si = box->AddSurface(ns.release());
	    face.SetProxySurface(box->m_S[face.m_si]);
	}
	store_repair_brep(gedp, name, std::move(box));
	check_brep_repair(run_brep_repair_cmd(gedp, name, "SNAP", "0") == BRLCAD_OK &&
		BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Snapped 1 edge seam(s).\n"),
		"Could not jointly repair bowed seam", gedp);
	const auto fixed = read_repair_brep(gedp, name);
	check_box_seams(*fixed);
	for (int s = 0; s < 2; ++s) {
	    const ON_BrepTrim &trim = fixed->m_T[fixed->m_E[0].m_ti[s]];
	    const ON_NurbsSurface *ns = ON_NurbsSurface::Cast(trim.SurfaceOf());
	    const ON_3dPoint uv = trim.PointAt(trim.Domain().Mid());
	    check_brep_repair(ns && ns->IsRational(), "SNAP lost a rational surface");
	    const int u = ns->Degree(0) == 2 ? 1 : int(EQUAL(uv.x, ns->Domain(0).Max()));
	    const int v = ns->Degree(1) == 2 ? 1 : int(EQUAL(uv.y, ns->Domain(1).Max()));
	    check_brep_repair(EQUAL(ns->Weight(u, v), weight), "SNAP changed a rational weight");
	}
	check_brep_repair(run_brep_repair_cmd(gedp, name, "SNAP") == BRLCAD_OK &&
		BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "Snapped 0 edge seam(s).\n"),
		"Joint SNAP was not idempotent", gedp);
    }

    /* Two planar sheets slope toward an open strip. The connecting
     * cubic must rise above the chord and match both tangent planes. */
    {
	const char *name = "repair_smooth.s";
	std::unique_ptr<ON_Brep> sheets(new ON_Brep);
	constexpr double slope = 0.5;
	std::string edge_ids[2];
	for (int s = 0; s < 2; ++s) {
	    ON_NurbsSurface sheet(3, false, 2, 2, 2, 2);
	    for (int d = 0; d < 2; ++d) {
		sheet.SetKnot(d, 0, 0.0);
		sheet.SetKnot(d, 1, 1.0);
	    }
	    for (int i = 0; i < 2; ++i)
		for (int j = 0; j < 2; ++j)
		    sheet.SetCV(i, j, ON_3dPoint(s ? 1+i : i-1, j, -slope * (s ? i : 1-i)));
	    const ON_BrepFace *face = sheets->NewFace(sheet);
	    check_brep_repair(face && face->OuterLoop(), "Could not create smooth fill fixture");
	    const ON_BrepTrim *trim = face->OuterLoop()->Trim(s ? 3 : 1);
	    edge_ids[s] = std::to_string(trim->m_ei);
	}
	sheets->SetTolerancesBoxesAndFlags();
	for (int i = 0; i < sheets->m_E.Count(); ++i)
	    sheets->m_E[i].m_tolerance = 0.0;
	ON_TextLog fixture_log;
	check_brep_repair(sheets->IsValid(&fixture_log), "Invalid smooth fill fixture");
	store_repair_brep(gedp, name, std::move(sheets));
	const char *args[] = {"brep", name, "repair", "FILL", "-s", edge_ids[0].c_str(), edge_ids[1].c_str()};
	check_brep_repair(ged_exec(gedp, 7, args) == BRLCAD_OK, "Smooth FILL failed", gedp);
	const auto fixed = read_repair_brep(gedp, name);
	check_brep_repair(fixed->IsValid() && fixed->m_F.Count() == 3, "Invalid smooth bridge");
	const ON_BrepFace &strip = fixed->m_F[2];
	check_brep_repair(strip.PointAt(strip.Domain(0).Mid(), strip.Domain(1).Mid()).z > BN_TOL_DIST,
		"Smooth FILL returned a flat ruled strip");
	for (int s = 0; s < 2; ++s) {
	    const ON_3dVector normal = fixed->m_F[s].NormalAt(0.5, 0.5);
	    constexpr int checks = 16;
	    for (int k = 0; k <= checks; ++k) {
		const double u = strip.Domain(0).ParameterAt(double(k) / checks);
		const double v = strip.Domain(1)[s];
		const ON_3dPoint p = strip.PointAt(u, v);
		check_brep_repair(NEAR_EQUAL(p.x, double(s), BN_TOL_DIST) && NEAR_ZERO(p.z, BN_TOL_DIST) &&
			NEAR_EQUAL(std::fabs(strip.NormalAt(u, v) * normal), 1.0, ON_ZERO_TOLERANCE),
			"Smooth FILL lost boundary position or tangency");
	    }
	}
    }

    /* 4. PATCH: Coons patch replaces a corrupted 4-edge face surface */
    {
	const char *name = "repair_patch.s";
	std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
	check_brep_repair(box && box->IsValid(), "Invalid box fixture for PATCH");
	const ON_3dPoint orig_mid = box->m_F[0].SurfaceOf()->PointAt(
	    box->m_F[0].SurfaceOf()->Domain(0).Mid(),
	    box->m_F[0].SurfaceOf()->Domain(1).Mid());
	std::unique_ptr<ON_NurbsSurface> bad_s(new ON_NurbsSurface);
	check_brep_repair(box->m_F[0].SurfaceOf()->GetNurbForm(*bad_s) != 0, "Could not get NURB form for PATCH");
	for (int i = 0; i < bad_s->CVCount(0); ++i) {
	    for (int j = 0; j < bad_s->CVCount(1); ++j) {
		ON_3dPoint pt;
		bad_s->GetCV(i, j, pt);
		pt.z += 0.5;
		bad_s->SetCV(i, j, pt);
	    }
	}
	box->m_F[0].m_si = box->AddSurface(bad_s.release());
	box->m_F[0].SetProxySurface(box->m_S[box->m_F[0].m_si]);
	store_repair_brep(gedp, name, std::move(box));
	check_brep_repair(run_brep_repair_cmd(gedp, name, "PATCH", "0") == BRLCAD_OK,
	    "PATCH repair failed", gedp);
	const auto fixed = read_repair_brep(gedp, name);
	const ON_Surface *fs = fixed->m_F[0].SurfaceOf();
	const ON_3dPoint new_mid = fs->PointAt(fs->Domain(0).Mid(), fs->Domain(1).Mid());
	check_brep_repair(new_mid.DistanceTo(orig_mid) < 1.0e-2,
	    "PATCH replacement surface drifted from boundary plane");
    }

    /* 5. FILL: ruled fill face across two naked boundary edges */
    {
	const char *name = "repair_fill.s";
	std::unique_ptr<ON_Brep> box(ON_BrepBox(corners));
	check_brep_repair(box && box->IsValid(), "Invalid box fixture for FILL");
	box->DeleteFace(box->m_F[0], true);
	box->Compact();
	std::vector<int> naked;
	for (int i = 0; i < box->m_E.Count(); ++i) {
	    if (box->m_E[i].m_ti.Count() == 1)
		naked.push_back(i);
	}
	check_brep_repair(naked.size() == 4, "Expected 4 naked edges after deleting 1 box face");
	/* Pick two opposite naked edges (no shared vertex). */
	int eA = naked[0], eB = -1;
	for (size_t i = 1; i < naked.size(); ++i) {
	    const ON_BrepEdge &a = box->m_E[eA];
	    const ON_BrepEdge &b = box->m_E[naked[i]];
	    if (a.m_vi[0] != b.m_vi[0] && a.m_vi[0] != b.m_vi[1] &&
		    a.m_vi[1] != b.m_vi[0] && a.m_vi[1] != b.m_vi[1]) {
		eB = naked[i];
		break;
	    }
	}
	check_brep_repair(eB >= 0, "Could not find opposite naked edges for FILL");
	const int prev_faces = box->m_F.Count();
	store_repair_brep(gedp, name, std::move(box));
	const std::string sA = std::to_string(eA);
	const std::string sB = std::to_string(eB);
	const char *args[] = {"brep", name, "repair", "FILL", "-s", sA.c_str(), sB.c_str()};
	check_brep_repair(ged_exec(gedp, 7, args) == BRLCAD_ERROR &&
		read_repair_brep(gedp, name)->m_F.Count() == prev_faces,
		"Smooth FILL should reject perpendicular walls without writing", gedp);
	check_brep_repair(run_brep_repair_cmd(gedp, name, "FILL", sA.c_str(), sB.c_str()) == BRLCAD_OK,
	    "FILL repair failed", gedp);
	const auto fixed = read_repair_brep(gedp, name);
	check_brep_repair(fixed->m_F.Count() == prev_faces + 1 && fixed->IsValid(),
	    "FILL did not add a valid ruled face");
    }
}

static int
test_brep_edge_repair()
{
    struct bu_vls path = BU_VLS_INIT_ZERO;
    check_brep_repair(make_temp_path(&path) == BRLCAD_OK, "Could not allocate test database path");
    struct ged *gedp = ged_open("file", bu_vls_cstr(&path), 0);
    check_brep_repair(gedp && gedp->dbip, "Could not open test database");
    test_brep_repair_box(gedp);
    test_brep_repair_cylinder(gedp);
    test_brep_repair_seam(gedp);
    test_brep_repair_poles(gedp);
    test_brep_repair_extended(gedp);
    ged_close(gedp);
    check_brep_repair(bu_file_delete(bu_vls_cstr(&path)), "Could not remove test database");
    bu_vls_free(&path);
    return 0;
}


/* ------------------------------------------------------------------ *
 * Database unit coverage
 * ------------------------------------------------------------------ */
struct unit_sketch_state {
    size_t vert_count;
    point2d_t last_vertex;
    fastf_t arc_radius;
    int arc_center_is_left;
    int arc_reverse;
};

static int
create_unit_sketch(struct rt_wdb *wdbp, const char *name, fastf_t inch)
{
    struct rt_sketch_internal *skt;
    BU_ALLOC(skt, struct rt_sketch_internal);
    skt->magic = RT_SKETCH_INTERNAL_MAGIC;
    VSET(skt->V, 0.0, 0.0, 0.0);
    VSET(skt->u_vec, 1.0, 0.0, 0.0);
    VSET(skt->v_vec, 0.0, 1.0, 0.0);
    skt->vert_count = 3;
    skt->verts = (point2d_t *)bu_calloc(skt->vert_count,
	    sizeof(point2d_t), "unit sketch vertices");
    V2SET(skt->verts[1], inch, 0.0);
    V2SET(skt->verts[2], inch, inch);

    struct line_seg *line;
    BU_ALLOC(line, struct line_seg);
    line->magic = CURVE_LSEG_MAGIC;
    line->start = 0;
    line->end = 1;

    struct carc_seg *arc;
    BU_ALLOC(arc, struct carc_seg);
    arc->magic = CURVE_CARC_MAGIC;
    arc->start = 1;
    arc->end = 2;
    arc->radius = inch;
    arc->center_is_left = 1;
    arc->orientation = 0;
    arc->center = -1;

    skt->curve.count = 2;
    skt->curve.segment = (void **)bu_calloc(skt->curve.count,
	    sizeof(void *), "unit sketch segments");
    skt->curve.reverse = (int *)bu_calloc(skt->curve.count,
	    sizeof(int), "unit sketch reverse flags");
    skt->curve.segment[0] = line;
    skt->curve.segment[1] = arc;
    return wdb_export(wdbp, name, (void *)skt, ID_SKETCH, 1.0);
}

static int
read_unit_sketch(struct ged *gedp, struct unit_sketch_state *out)
{
    struct directory *dp = db_lookup(gedp->dbip, "sketch.s", LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) < 0)
	return BRLCAD_ERROR;

    int ret = BRLCAD_ERROR;
    if (intern.idb_type == ID_SKETCH) {
	struct rt_sketch_internal *skt =
	    (struct rt_sketch_internal *)intern.idb_ptr;
	if (skt->vert_count && skt->curve.count == 2 &&
	    skt->curve.segment[1] &&
	    *(uint32_t *)skt->curve.segment[1] == CURVE_CARC_MAGIC) {
	    struct carc_seg *arc = (struct carc_seg *)skt->curve.segment[1];
	    out->vert_count = skt->vert_count;
	    V2MOVE(out->last_vertex, skt->verts[skt->vert_count - 1]);
	    out->arc_radius = arc->radius;
	    out->arc_center_is_left = arc->center_is_left;
	    out->arc_reverse = skt->curve.reverse ? skt->curve.reverse[1] : 0;
	    ret = BRLCAD_OK;
	}
    }
    rt_db_free_internal(&intern);
    return ret;
}

static int
create_unit_revolve(struct rt_wdb *wdbp)
{
    struct rt_revolve_internal *rip;
    BU_ALLOC(rip, struct rt_revolve_internal);
    rip->magic = RT_REVOLVE_INTERNAL_MAGIC;
    VSET(rip->v3d, 0.0, 0.0, 0.0);
    VSET(rip->axis3d, 0.0, 0.0, 1.0);
    VSET(rip->r, 1.0, 0.0, 0.0);
    rip->ang = M_2PI;
    bu_vls_init(&rip->sketch_name);
    bu_vls_strcpy(&rip->sketch_name, "sketch.s");
    rip->skt = NULL;
    return wdb_export(wdbp, "revolve.s", (void *)rip, ID_REVOLVE, 1.0);
}

static int
create_unit_pipe(struct rt_wdb *wdbp, fastf_t inch)
{
    struct bu_list points;
    mk_pipe_init(&points);
    point_t first = VINIT_ZERO;
    point_t middle = {inch, 0.0, 0.0};
    point_t last = {2.0 * inch, 0.0, 0.0};
    mk_add_pipe_pnt(&points, first, 0.1 * inch, 0.04 * inch, 0.5 * inch);
    mk_add_pipe_pnt(&points, middle, 0.1 * inch, 0.04 * inch, 0.5 * inch);
    mk_add_pipe_pnt(&points, last, 0.1 * inch, 0.04 * inch, 0.5 * inch);

    int ret = mk_pipe(wdbp, "unit_pipe.s", &points);
    mk_pipe_free(&points);
    return ret;
}

static int
create_unit_vol(struct rt_wdb *wdbp, fastf_t inch)
{
    struct rt_vol_internal *vol;
    BU_ALLOC(vol, struct rt_vol_internal);
    vol->magic = RT_VOL_INTERNAL_MAGIC;
    bu_strlcpy(vol->name, "unit_vol.data", RT_VOL_NAME_LEN);
    vol->datasrc = RT_VOL_SRC_FILE;
    vol->xdim = 4;
    vol->ydim = 4;
    vol->zdim = 4;
    vol->lo = 5;
    vol->hi = 250;
    VSETALL(vol->cellsize, inch);
    MAT_IDN(vol->mat);
    vol->map = NULL;
    vol->bip = NULL;
    return wdb_export(wdbp, "unit_vol.s", (void *)vol, ID_VOL, 1.0);
}

static int
create_unit_fixture(const char *dbpath)
{
    const fastf_t inch = 25.4;
    struct rt_wdb *wdbp = wdb_fopen(dbpath);
    if (!wdbp)
        return BRLCAD_ERROR;

    point_t sph_v = {inch, 0.0, 0.0};
    point_t other_v = {3.0 * inch, 0.0, 0.0};
    point_t extr_v = VINIT_ZERO;
    vect_t extr_h = {0.0, 0.0, 1.0};
    vect_t extr_u = {1.0, 0.0, 0.0};
    vect_t extr_w = {0.0, 1.0, 0.0};
    if (mk_id_units(wdbp, "ged edit unit test", "in") != 0 ||
        mk_sph(wdbp, "sph.s", sph_v, inch) != 0 ||
        mk_sph(wdbp, "other.s", other_v, inch) != 0 ||
        mk_sph(wdbp, "scale.s", sph_v, inch) != 0 ||
        mk_sph(wdbp, "knob.s", sph_v, inch) != 0 ||
	create_unit_sketch(wdbp, "sketch.s", inch) != 0 ||
	create_unit_sketch(wdbp, "sketch_other.s", inch) != 0 ||
	create_unit_sketch(wdbp, "sketch_ops.s", inch) != 0 ||
	mk_extrusion(wdbp, "extrude.s", "sketch.s", extr_v,
		extr_h, extr_u, extr_w, 0) != 0 ||
	create_unit_revolve(wdbp) != 0 ||
	create_unit_pipe(wdbp, inch) != 0 ||
	create_unit_vol(wdbp, inch) != 0) {
        wdb_close(wdbp);
        return BRLCAD_ERROR;
    }

    wdb_close(wdbp);
    return BRLCAD_OK;
}

static void
test_unit_sensitive_edits(struct ged *gedp)
{
    const fastf_t inch = 25.4;
    struct rt_ell_internal ell;

    const char *tra[] = { "edit", "sph.s", "tra", "1", "0", "0", NULL };
    CHECK(ged_exec(gedp, 6, tra) == BRLCAD_OK, "inch edit tra returns OK");
    CHECK(read_ell(gedp, "sph.s", &ell) == BRLCAD_OK &&
          NEAR_EQUAL(ell.v[X], 2.0 * inch, NEAR_ENOUGH),
          "inch edit tra translates by one inch");

    const char *rel[] = { "edit", "sph.s", "translate", "-r", "1", "0", "0", NULL };
    CHECK(ged_exec(gedp, 7, rel) == BRLCAD_OK, "inch edit translate -r returns OK");
    CHECK(read_ell(gedp, "sph.s", &ell) == BRLCAD_OK &&
          NEAR_EQUAL(ell.v[X], 3.0 * inch, NEAR_ENOUGH),
          "inch edit translate -r translates by one inch");

    const char *abs[] = { "edit", "sph.s", "translate", "-a", "2", "0", "0", NULL };
    CHECK(ged_exec(gedp, 7, abs) == BRLCAD_OK, "inch edit translate -a returns OK");
    CHECK(read_ell(gedp, "sph.s", &ell) == BRLCAD_OK &&
          NEAR_EQUAL(ell.v[X], 2.0 * inch, NEAR_ENOUGH),
          "inch edit translate -a uses local coordinates");

    const char *obj[] = { "edit", "sph.s", "translate", "other.s", NULL };
    CHECK(ged_exec(gedp, 4, obj) == BRLCAD_OK, "inch edit translate object returns OK");
    CHECK(read_ell(gedp, "sph.s", &ell) == BRLCAD_OK &&
          NEAR_EQUAL(ell.v[X], 3.0 * inch, NEAR_ENOUGH),
          "inch edit translate object preserves base keypoint units");

    const char *rot[] = { "edit", "sph.s", "rotate", "-c", "0", "0", "0", "-z", "90", NULL };
    CHECK(ged_exec(gedp, 9, rot) == BRLCAD_OK, "inch edit rotate center returns OK");
    CHECK(read_ell(gedp, "sph.s", &ell) == BRLCAD_OK &&
          NEAR_EQUAL(ell.v[X], 0.0, NEAR_ENOUGH) &&
          NEAR_EQUAL(ell.v[Y], 3.0 * inch, NEAR_ENOUGH),
          "inch edit rotate center uses local coordinates");

    const char *scale[] = { "edit", "scale.s", "scale", "-c", "0", "0", "0", "2", NULL };
    CHECK(ged_exec(gedp, 8, scale) == BRLCAD_OK, "inch edit scale center returns OK");
    CHECK(read_ell(gedp, "scale.s", &ell) == BRLCAD_OK &&
          NEAR_EQUAL(ell.v[X], 2.0 * inch, NEAR_ENOUGH) &&
          NEAR_EQUAL(MAGNITUDE(ell.a), 2.0 * inch, NEAR_ENOUGH),
          "inch edit scale center uses local coordinates");

    const char *scale_ref[] = { "edit", "scale.s", "scale", "-k", "0", "0", "0", "-a", "2", "2", "2", NULL };
    CHECK(ged_exec(gedp, 11, scale_ref) == BRLCAD_OK, "inch edit scale reference returns OK");
    CHECK(read_ell(gedp, "scale.s", &ell) == BRLCAD_OK &&
          NEAR_EQUAL(MAGNITUDE(ell.a), 4.0 * inch, NEAR_ENOUGH),
          "inch edit scale reference remains a factor");

    const char *set_a[] = { "edit", "sph.s", "set_a", "2", NULL };
    CHECK(ged_exec(gedp, 4, set_a) == BRLCAD_OK, "inch descriptor set_a returns OK");
    CHECK(read_ell(gedp, "sph.s", &ell) == BRLCAD_OK &&
          NEAR_EQUAL(MAGNITUDE(ell.a), 2.0 * inch, NEAR_ENOUGH),
          "inch descriptor length input uses local coordinates");
}

static void
test_unit_sketch_descriptor_edits(struct ged *gedp)
{
    const fastf_t inch = 25.4;
    struct unit_sketch_state skt = {};

    const int move_vertex_list_command = 26010;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "sketch.s", GED_EDIT_TARGET_OBJECT, &session) == GED_EDIT_OK,
	"typed sketch list session begins");
    fastf_t list_values[] = {0.25, 0.5, 0.0, 2.0};
    struct ged_edit_command_input list_input = {};
    list_input.command_id = move_vertex_list_command;
    list_input.values = list_values;
    list_input.value_count = 4;
    CHECK(ged_edit_session_apply(gedp, session, &list_input) == GED_EDIT_OK,
	"typed sketch vertex list accepts a 2-D delta and index tail");
    list_input.value_count = 2;
    CHECK(ged_edit_session_apply(gedp, session, &list_input) ==
	GED_EDIT_INVALID, "typed sketch vertex list enforces minimum arity");
    fastf_t fractional_index[] = {0.25, 0.5, 1.5};
    list_input.values = fractional_index;
    list_input.value_count = 3;
    CHECK(ged_edit_session_apply(gedp, session, &list_input) ==
	GED_EDIT_INVALID, "typed sketch vertex list requires integer indices");
    CHECK(ged_edit_session_cancel(gedp, session) == GED_EDIT_OK,
	"typed sketch list session cancels cleanly");

    const char *move_list[] = {
	"edit", "-i", "sketch.s", "move_vertex_list", "0.25", "0.5",
	"0", "2", NULL
    };
    CHECK(ged_exec(gedp, 8, move_list) == BRLCAD_OK,
	"CLI sketch vertex list accepts a variable index tail");
    session = GED_EDIT_SESSION_REF_NULL;
    CHECK(find_object_session(gedp, "sketch.s", &session) == GED_EDIT_OK &&
	ged_edit_session_cancel(gedp, session) == GED_EDIT_OK,
	"CLI sketch vertex list intermediate edit cancels cleanly");

    const char *add[] = { "edit", "sketch.s", "add_vertex", "2", "3", NULL };
    CHECK(ged_exec(gedp, 5, add) == BRLCAD_OK,
	  "inch sketch add_vertex accepts two UV coordinates");
    CHECK(read_unit_sketch(gedp, &skt) == BRLCAD_OK &&
	  skt.vert_count == 4 &&
	  NEAR_EQUAL(skt.last_vertex[0], 2.0 * inch, NEAR_ENOUGH) &&
	  NEAR_EQUAL(skt.last_vertex[1], 3.0 * inch, NEAR_ENOUGH),
	  "inch sketch vertex coordinates are converted once");

    const char *orient[] = { "edit", "sketch.s", "toggle_arc_orient", "1", NULL };
    CHECK(ged_exec(gedp, 4, orient) == BRLCAD_OK,
	  "sketch arc orientation accepts an explicit segment index");
    CHECK(read_unit_sketch(gedp, &skt) == BRLCAD_OK &&
	  skt.arc_center_is_left == 0,
	  "sketch arc orientation persists without session selection");

    const char *radius[] = { "edit", "sketch.s", "set_arc_radius", "1", "2", NULL };
    CHECK(ged_exec(gedp, 5, radius) == BRLCAD_OK,
	  "inch sketch set_arc_radius accepts segment and radius");
    CHECK(read_unit_sketch(gedp, &skt) == BRLCAD_OK &&
	  NEAR_EQUAL(skt.arc_radius, 2.0 * inch, NEAR_ENOUGH),
	  "inch sketch arc radius is converted once");

    const char *reverse[] = { "edit", "sketch.s", "toggle_seg_reverse", "1", NULL };
    CHECK(ged_exec(gedp, 4, reverse) == BRLCAD_OK,
	  "sketch segment reversal accepts an explicit index");
    CHECK(read_unit_sketch(gedp, &skt) == BRLCAD_OK &&
	  skt.arc_reverse == 1,
	  "sketch segment reversal persists");

    const char *tangent[] = {
	"edit", "sketch.s", "set_arc_tangency", "1", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 6, tangent) == BRLCAD_OK,
	  "sketch arc tangency accepts arc, adjacent segment and angle");
    CHECK(read_unit_sketch(gedp, &skt) == BRLCAD_OK &&
	  NEAR_EQUAL(skt.arc_radius, 0.5 * inch, NEAR_ENOUGH),
	  "sketch arc tangency computes a base-unit radius");

    const char *bad_radius[] = {
	"edit", "sketch.s", "set_arc_radius", "999", "1", NULL
    };
    CHECK(ged_exec(gedp, 5, bad_radius) == BRLCAD_ERROR,
	  "sketch arc radius rejects an invalid segment index");
    CHECK(read_unit_sketch(gedp, &skt) == BRLCAD_OK &&
	  NEAR_EQUAL(skt.arc_radius, 0.5 * inch, NEAR_ENOUGH),
	  "invalid sketch edit leaves the persisted arc unchanged");
}

struct sketch_segment_expected {
    uint32_t magic;
    int start;
    int end;
};

struct sketch_ops_expected {
    std::vector<fastf_t> uv;
    std::vector<sketch_segment_expected> segments;
};

static bool
sketch_ops_match(struct ged *gedp, const struct sketch_ops_expected &expected)
{
    struct directory *dp = db_lookup(gedp->dbip, "sketch_ops.s", LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return false;
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    int type = rt_db_get_internal(&intern, dp, gedp->dbip, NULL);
    if (type != ID_SKETCH) {
	if (type > 0)
	    rt_db_free_internal(&intern);
	return false;
    }
    const struct rt_sketch_internal *sketch =
	(const struct rt_sketch_internal *)intern.idb_ptr;
    const fastf_t inch = 25.4;
    bool ok = sketch->vert_count == expected.uv.size() / 2 &&
	sketch->curve.count == expected.segments.size();
    for (size_t i = 0; ok && i < expected.uv.size(); ++i)
	ok = NEAR_EQUAL(sketch->verts[i / 2][i % 2], expected.uv[i],
	    NEAR_ENOUGH);
    for (size_t i = 0; ok && i < expected.segments.size(); ++i) {
	const struct sketch_segment_expected &segment = expected.segments[i];
	const void *data = sketch->curve.segment[i];
	if (!data || *(const uint32_t *)data != segment.magic ||
	    sketch->curve.reverse[i]) {
	    ok = false;
	    break;
	}
	if (segment.magic == CURVE_LSEG_MAGIC) {
	    const struct line_seg *line = (const struct line_seg *)data;
	    ok = line->start == segment.start && line->end == segment.end;
	} else {
	    const struct carc_seg *arc = (const struct carc_seg *)data;
	    ok = arc->start == segment.start && arc->end == segment.end &&
		NEAR_EQUAL(arc->radius, inch, NEAR_ENOUGH) &&
		arc->center_is_left == 1 && arc->orientation == 0;
	}
    }
    rt_db_free_internal(&intern);
    return ok;
}

static void
test_unit_sketch_topology_edits(struct ged *gedp)
{
    const fastf_t inch = 25.4;
    struct sketch_ops_expected expected = {
	{0, 0, inch, 0, inch, inch},
	{{CURVE_LSEG_MAGIC, 0, 1}, {CURVE_CARC_MAGIC, 1, 2}}
    };
    CHECK(sketch_ops_match(gedp, expected),
	"inch sketch topology fixture starts with the expected geometry");

    const char *append[] = {
	"edit", "sketch_ops.s", "append_line", "2", "0", NULL
    };
    expected.segments.push_back({CURVE_LSEG_MAGIC, 2, 0});
    CHECK(ged_exec(gedp, 5, append) == BRLCAD_OK &&
	sketch_ops_match(gedp, expected),
	"inch sketch append_line persists the correct endpoints");

    const char *split[] = {
	"edit", "sketch_ops.s", "split_segment", "0", "0.5", NULL
    };
    expected.uv.insert(expected.uv.end(), {0.5 * inch, 0});
    expected.segments[0].end = 3;
    expected.segments.insert(expected.segments.begin() + 1,
	{CURVE_LSEG_MAGIC, 3, 1});
    CHECK(ged_exec(gedp, 5, split) == BRLCAD_OK &&
	sketch_ops_match(gedp, expected),
	"inch sketch split_segment persists the midpoint and both halves");

    const char *remove_line[] = {
	"edit", "sketch_ops.s", "delete_segment", "3", NULL
    };
    expected.segments.pop_back();
    CHECK(ged_exec(gedp, 4, remove_line) == BRLCAD_OK &&
	sketch_ops_match(gedp, expected),
	"inch sketch delete_segment removes the requested line");

    const char *add[] = {
	"edit", "sketch_ops.s", "add_vertex", "2", "3", NULL
    };
    expected.uv.insert(expected.uv.end(), {2 * inch, 3 * inch});
    CHECK(ged_exec(gedp, 5, add) == BRLCAD_OK &&
	sketch_ops_match(gedp, expected),
	"inch sketch add_vertex persists local UV coordinates");

    const char *remove_vertex[] = {
	"edit", "sketch_ops.s", "delete_vertex", "4", NULL
    };
    expected.uv.resize(expected.uv.size() - 2);
    CHECK(ged_exec(gedp, 4, remove_vertex) == BRLCAD_OK &&
	sketch_ops_match(gedp, expected),
	"inch sketch delete_vertex removes the unused index");

    const char *append_bezier[] = {
	"edit", "sketch_ops.s", "append_bezier", "0", "1", NULL
    };
    CHECK(ged_exec(gedp, 5, append_bezier) == BRLCAD_OK,
	"sketch append_bezier accepts an integer-list descriptor");

    const char *append_nurb[] = {
	"edit", "sketch_ops.s", "append_nurb", "2", "0", "1", NULL
    };
    CHECK(ged_exec(gedp, 6, append_nurb) == BRLCAD_OK,
	"sketch append_nurb accepts an order and vertex list");

    const int pick_segment_command = 26003;
    const int edit_knots_command = 26013;
    ged_edit_session_ref session = GED_EDIT_SESSION_REF_NULL;
    CHECK(ged_edit_session_begin(gedp, "sketch_ops.s", GED_EDIT_TARGET_OBJECT, &session) ==
	GED_EDIT_OK, "typed sketch NURB session begins");
    fastf_t segment_value[] = {4.0};
    struct ged_edit_command_input input = {};
    input.command_id = pick_segment_command;
    input.values = segment_value;
    input.value_count = 1;
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_OK,
	"typed sketch session selects the appended NURB");
    fastf_t knot_values[] = {4.0, 0.0, 0.0, 1.0, 1.0};
    input.command_id = edit_knots_command;
    input.values = knot_values;
    input.value_count = 5;
    CHECK(ged_edit_session_apply(gedp, session, &input) == GED_EDIT_OK,
	"typed sketch knot edit accepts a scalar-list descriptor");
    CHECK(ged_edit_session_commit(gedp, session) == GED_EDIT_OK,
	"typed sketch NURB session commits");

    const char *edit_weights[] = {
	"edit", "sketch_ops.s", "nurb_edit_weights", "4", "2", "1", "1",
	NULL
    };
    CHECK(ged_exec(gedp, 7, edit_weights) == BRLCAD_OK,
	"sketch NURB weights accept a scalar-list descriptor");

    const char *set_plane[] = {
	"edit", "sketch_ops.s", "set_plane", "0", "0", "0", "1", "0",
	"0", "0", "1", "0", NULL
    };
    CHECK(ged_exec(gedp, 12, set_plane) == BRLCAD_OK,
	"sketch plane accepts point and vector descriptors");
}

static int
read_unit_extrude_reference(struct ged *gedp, std::string *name)
{
    struct directory *dp = db_lookup(gedp->dbip, "extrude.s", LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    int id = rt_db_get_internal(&intern, dp, gedp->dbip, NULL);
    if (id != ID_EXTRUDE) {
	if (id > 0)
	    rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    struct rt_extrude_internal *extr =
	(struct rt_extrude_internal *)intern.idb_ptr;
    name->assign(extr->sketch_name);
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

static void
test_unit_extrude_reference(struct ged *gedp)
{
    std::string name;
    const char *set_ref[] = {
	"edit", "extrude.s", "referenced_sketch", "sketch_other.s", NULL
    };
    CHECK(ged_exec(gedp, 4, set_ref) == BRLCAD_OK,
	  "extrude referenced_sketch changes the sketch");
    CHECK(read_unit_extrude_reference(gedp, &name) == BRLCAD_OK &&
	  name == "sketch_other.s",
	  "extrude sketch reference persists");

    const char *missing[] = {
	"edit", "extrude.s", "referenced_sketch", "missing.s", NULL
    };
    CHECK(ged_exec(gedp, 4, missing) == BRLCAD_ERROR,
	  "extrude rejects a missing sketch");
    CHECK(read_unit_extrude_reference(gedp, &name) == BRLCAD_OK &&
	  name == "sketch_other.s",
	  "missing sketch leaves extrusion unchanged");

    const char *wrong_type[] = {
	"edit", "extrude.s", "referenced_sketch", "sph.s", NULL
    };
    CHECK(ged_exec(gedp, 4, wrong_type) == BRLCAD_ERROR,
	  "extrude rejects a non-sketch reference");
    CHECK(read_unit_extrude_reference(gedp, &name) == BRLCAD_OK &&
	  name == "sketch_other.s",
	  "non-sketch reference leaves extrusion unchanged");
}

struct unit_revolve_state {
    point_t vertex;
    vect_t axis;
    vect_t start;
    fastf_t angle;
    std::string sketch_name;
    bool sketch_loaded;
};

static int
read_unit_revolve(struct ged *gedp, struct unit_revolve_state *out)
{
    struct directory *dp = db_lookup(gedp->dbip, "revolve.s", LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    int id = rt_db_get_internal(&intern, dp, gedp->dbip, NULL);
    if (id != ID_REVOLVE) {
	if (id > 0)
	    rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    struct rt_revolve_internal *rip =
	(struct rt_revolve_internal *)intern.idb_ptr;
    VMOVE(out->vertex, rip->v3d);
    VMOVE(out->axis, rip->axis3d);
    VMOVE(out->start, rip->r);
    out->angle = rip->ang;
    out->sketch_name = bu_vls_cstr(&rip->sketch_name);
    out->sketch_loaded = rip->skt != NULL;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

static void
test_unit_revolve_edits(struct ged *gedp)
{
    const fastf_t inch = 25.4;
    struct unit_revolve_state rev = {};

    const char *vertex[] = {
	"edit", "revolve.s", "set_vertex", "1", "2", "3", NULL
    };
    CHECK(ged_exec(gedp, 6, vertex) == BRLCAD_OK &&
	  read_unit_revolve(gedp, &rev) == BRLCAD_OK &&
	  NEAR_EQUAL(rev.vertex[X], inch, NEAR_ENOUGH) &&
	  NEAR_EQUAL(rev.vertex[Y], 2.0 * inch, NEAR_ENOUGH) &&
	  NEAR_EQUAL(rev.vertex[Z], 3.0 * inch, NEAR_ENOUGH),
	  "inch revolve vertex edit persists in base units");

    const char *axis[] = {
	"edit", "revolve.s", "set_axis", "0", "0", "2", NULL
    };
    CHECK(ged_exec(gedp, 6, axis) == BRLCAD_OK &&
	  read_unit_revolve(gedp, &rev) == BRLCAD_OK &&
	  NEAR_EQUAL(rev.axis[Z], 2.0 * inch, NEAR_ENOUGH),
	  "inch revolve axis edit persists in base units");

    const char *start[] = {
	"edit", "revolve.s", "set_start_vector", "3", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 6, start) == BRLCAD_OK &&
	  read_unit_revolve(gedp, &rev) == BRLCAD_OK &&
	  NEAR_EQUAL(rev.start[X], 3.0 * inch, NEAR_ENOUGH),
	  "inch revolve start vector persists in base units");

    const char *angle[] = {
	"edit", "revolve.s", "set_sweep_angle", "180", NULL
    };
    CHECK(ged_exec(gedp, 4, angle) == BRLCAD_OK &&
	  read_unit_revolve(gedp, &rev) == BRLCAD_OK &&
	  NEAR_EQUAL(rev.angle, M_PI, NEAR_ENOUGH),
	  "revolve sweep angle remains unitless");

    const char *sketch[] = {
	"edit", "revolve.s", "set_sketch_name", "sketch_other.s", NULL
    };
    CHECK(ged_exec(gedp, 4, sketch) == BRLCAD_OK &&
	  read_unit_revolve(gedp, &rev) == BRLCAD_OK &&
	  rev.sketch_name == "sketch_other.s" && rev.sketch_loaded,
	  "revolve sketch reference persists and loads");

    const char *missing[] = {
	"edit", "revolve.s", "set_sketch_name", "missing.s", NULL
    };
    CHECK(ged_exec(gedp, 4, missing) == BRLCAD_ERROR &&
	  read_unit_revolve(gedp, &rev) == BRLCAD_OK &&
	  rev.sketch_name == "sketch_other.s" && rev.sketch_loaded,
	  "missing revolve sketch leaves persisted reference unchanged");

    const char *wrong_type[] = {
	"edit", "revolve.s", "set_sketch_name", "sph.s", NULL
    };
    CHECK(ged_exec(gedp, 4, wrong_type) == BRLCAD_ERROR &&
	  read_unit_revolve(gedp, &rev) == BRLCAD_OK &&
	  rev.sketch_name == "sketch_other.s" && rev.sketch_loaded,
	  "non-sketch revolve reference leaves geometry unchanged");
}


struct unit_pipe_state {
    size_t point_count;
    point_t first;
    point_t second;
    point_t last;
    fastf_t first_od;
    fastf_t first_id;
    fastf_t first_bend;
    fastf_t second_od;
    fastf_t second_id;
    fastf_t second_bend;
};

static int
read_unit_pipe(struct ged *gedp, struct unit_pipe_state *out)
{
    struct directory *dp = db_lookup(gedp->dbip, "unit_pipe.s", LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    int id = rt_db_get_internal(&intern, dp, gedp->dbip, NULL);
    if (id != ID_PIPE) {
	if (id > 0)
	    rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    struct rt_pipe_internal *pipe =
	(struct rt_pipe_internal *)intern.idb_ptr;
    out->point_count = 0;
    struct wdb_pipe_pnt *point;
    for (BU_LIST_FOR(point, wdb_pipe_pnt, &pipe->pipe_segs_head)) {
	if (out->point_count == 0) {
	    VMOVE(out->first, point->pp_coord);
	    out->first_od = point->pp_od;
	    out->first_id = point->pp_id;
	    out->first_bend = point->pp_bendradius;
	} else if (out->point_count == 1) {
	    VMOVE(out->second, point->pp_coord);
	    out->second_od = point->pp_od;
	    out->second_id = point->pp_id;
	    out->second_bend = point->pp_bendradius;
	}
	VMOVE(out->last, point->pp_coord);
	out->point_count++;
    }
    rt_db_free_internal(&intern);
    return out->point_count >= 2 ? BRLCAD_OK : BRLCAD_ERROR;
}

static int
select_unit_pipe_point(struct ged *gedp, const char *x)
{
    const char *select[] = {
	"edit", "-i", "unit_pipe.s", "select_point", x, "0", "0", NULL
    };
    return ged_exec(gedp, 7, select);
}

static void
test_unit_pipe_edits(struct ged *gedp)
{
    const fastf_t inch = 25.4;
    struct unit_pipe_state pipe = {};

    const char *append[] = {
	"edit", "unit_pipe.s", "append_point", "3", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 6, append) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	pipe.point_count == 4 && NEAR_EQUAL(pipe.last[X], 3.0 * inch, NEAR_ENOUGH),
	"inch pipe append persists a base-unit point");

    const char *prepend[] = {
	"edit", "unit_pipe.s", "prepend_point", "-1", "0", "0", NULL
    };
    CHECK(ged_exec(gedp, 6, prepend) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	pipe.point_count == 5 && NEAR_EQUAL(pipe.first[X], -inch, NEAR_ENOUGH),
	"inch pipe prepend persists a base-unit point");

    const char *move[] = {
	"edit", "unit_pipe.s", "move_point", "-1.5", "0", "0", NULL
    };
    CHECK(select_unit_pipe_point(gedp, "-1") == BRLCAD_OK &&
	ged_exec(gedp, 6, move) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	NEAR_EQUAL(pipe.first[X], -1.5 * inch, NEAR_ENOUGH),
	"inch pipe move persists a base-unit point");

    const char *split[] = {
	"edit", "unit_pipe.s", "split_segment", "-0.75", "0", "0", NULL
    };
    CHECK(select_unit_pipe_point(gedp, "-1.5") == BRLCAD_OK &&
	ged_exec(gedp, 6, split) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	pipe.point_count == 6 && NEAR_EQUAL(pipe.second[X], -0.75 * inch, NEAR_ENOUGH),
	"inch pipe split persists a base-unit point");

    const char *remove[] = {
	"edit", "unit_pipe.s", "delete_point", NULL
    };
    CHECK(select_unit_pipe_point(gedp, "-0.75") == BRLCAD_OK &&
	ged_exec(gedp, 3, remove) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	pipe.point_count == 5 && NEAR_EQUAL(pipe.second[X], 0.0, NEAR_ENOUGH),
	"inch pipe delete removes the selected point");

    const char *point_od[] = {
	"edit", "unit_pipe.s", "set_point_od", "0.2", NULL
    };
    CHECK(select_unit_pipe_point(gedp, "-1.5") == BRLCAD_OK &&
	ged_exec(gedp, 4, point_od) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	NEAR_EQUAL(pipe.first_od, 0.2 * inch, NEAR_ENOUGH) &&
	NEAR_EQUAL(pipe.second_od, 0.1 * inch, NEAR_ENOUGH),
	"inch pipe point OD converts once");

    const char *point_id[] = {
	"edit", "unit_pipe.s", "set_point_id", "0.05", NULL
    };
    CHECK(select_unit_pipe_point(gedp, "-1.5") == BRLCAD_OK &&
	ged_exec(gedp, 4, point_id) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	NEAR_EQUAL(pipe.first_id, 0.05 * inch, NEAR_ENOUGH),
	"inch pipe point ID converts once");

    const char *point_bend[] = {
	"edit", "unit_pipe.s", "set_point_bend", "0.6", NULL
    };
    CHECK(select_unit_pipe_point(gedp, "-1.5") == BRLCAD_OK &&
	ged_exec(gedp, 4, point_bend) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	NEAR_EQUAL(pipe.first_bend, 0.6 * inch, NEAR_ENOUGH),
	"inch pipe point bend converts once");

    const char *pipe_od[] = {
	"edit", "unit_pipe.s", "set_pipe_od", "0.25", NULL
    };
    CHECK(ged_exec(gedp, 4, pipe_od) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	NEAR_EQUAL(pipe.first_od, 0.25 * inch, NEAR_ENOUGH) &&
	NEAR_EQUAL(pipe.second_od, 0.125 * inch, NEAR_ENOUGH),
	"inch pipe OD sets the reference point and scales the pipe");

    const char *pipe_id[] = {
	"edit", "unit_pipe.s", "set_pipe_id", "0.06", NULL
    };
    CHECK(ged_exec(gedp, 4, pipe_id) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	NEAR_EQUAL(pipe.first_id, 0.06 * inch, NEAR_ENOUGH) &&
	NEAR_EQUAL(pipe.second_id, 0.048 * inch, NEAR_ENOUGH),
	"inch pipe ID sets the reference point and scales the pipe");

    const char *pipe_bend[] = {
	"edit", "unit_pipe.s", "set_pipe_bend", "0.7", NULL
    };
    CHECK(ged_exec(gedp, 4, pipe_bend) == BRLCAD_OK &&
	read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	NEAR_EQUAL(pipe.first_bend, 0.7 * inch, NEAR_ENOUGH) &&
	NEAR_EQUAL(pipe.second_bend, 0.5 * inch * (0.7 / 0.6), NEAR_ENOUGH),
	"inch pipe bend sets the reference point and scales the pipe");
}

struct unit_vol_state {
    vect_t cellsize;
    uint32_t lo;
    uint32_t hi;
};

static int
read_unit_vol(struct ged *gedp, struct unit_vol_state *out)
{
    struct directory *dp = db_lookup(gedp->dbip, "unit_vol.s", LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return BRLCAD_ERROR;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    int id = rt_db_get_internal(&intern, dp, gedp->dbip, NULL);
    if (id != ID_VOL) {
	if (id > 0)
	    rt_db_free_internal(&intern);
	return BRLCAD_ERROR;
    }

    struct rt_vol_internal *vol = (struct rt_vol_internal *)intern.idb_ptr;
    VMOVE(out->cellsize, vol->cellsize);
    out->lo = vol->lo;
    out->hi = vol->hi;
    rt_db_free_internal(&intern);
    return BRLCAD_OK;
}

static void
test_unit_vol_edits(struct ged *gedp)
{
    const fastf_t inch = 25.4;
    struct unit_vol_state vol = {};
    const vect_t expected = {2.0 * inch, 3.0 * inch, 4.0 * inch};

    const char *size[] = {
	"edit", "unit_vol.s", "voxel_size_x_y_z", "2", "3", "4", NULL
    };
    CHECK(ged_exec(gedp, 7, size) == BRLCAD_OK &&
	read_unit_vol(gedp, &vol) == BRLCAD_OK &&
	VNEAR_EQUAL(vol.cellsize, expected, NEAR_ENOUGH),
	"inch VOL voxel sizes persist in base units");

    const char *invalid_size[] = {
	"edit", "unit_vol.s", "voxel_size_x_y_z", "2", "-3", "4", NULL
    };
    CHECK(ged_exec(gedp, 7, invalid_size) == BRLCAD_ERROR &&
	read_unit_vol(gedp, &vol) == BRLCAD_OK &&
	VNEAR_EQUAL(vol.cellsize, expected, NEAR_ENOUGH),
	"invalid VOL voxel size leaves persisted geometry unchanged");

    const char *low[] = {
	"edit", "unit_vol.s", "threshold_low", "0", NULL
    };
    CHECK(ged_exec(gedp, 4, low) == BRLCAD_OK &&
	read_unit_vol(gedp, &vol) == BRLCAD_OK && vol.lo == 0,
	"inch VOL accepts a unitless zero low threshold");

    const char *high[] = {
	"edit", "unit_vol.s", "threshold_hi", "200", NULL
    };
    CHECK(ged_exec(gedp, 4, high) == BRLCAD_OK &&
	read_unit_vol(gedp, &vol) == BRLCAD_OK && vol.hi == 200,
	"inch VOL high threshold remains unitless");
}

static void
test_unit_sensitive_knob_translation(struct ged *gedp)
{
    const fastf_t inch = 25.4;
    struct db_full_path dfp;
    db_full_path_init(&dfp);
    db_add_node_to_full_path(&dfp, db_lookup(gedp->dbip, "knob.s", LOOKUP_QUIET));
    struct bn_tol tol = BN_TOL_INIT_TOL;
    struct bview view;
    bv_init(&view, NULL);
    struct rt_edit *edit = rt_edit_create(&dfp, gedp->dbip, &tol, &view);
    vect_t delta = {1.0, 0.0, 0.0};

    CHECK(edit != NULL, "inch rt_edit knob fixture created");
    if (edit) {
        VMOVE(edit->curr_e_axes_pos, edit->e_keypoint);
        rt_knob_edit_tran(edit, 'm', 0, delta);
        struct rt_ell_internal *ell = (struct rt_ell_internal *)edit->es_int.idb_ptr;
        CHECK(NEAR_EQUAL(ell->v[X], 2.0 * inch, NEAR_ENOUGH),
              "inch rt_edit knob translation converts once");
        rt_edit_destroy(edit);
    }

    db_free_full_path(&dfp);
}

/* ================================================================== *
 * main
 * ================================================================== */

int
main(int ac, char *av[])
{
    int need_help = 0;
    int brep_repair_only = 0;

    bu_setprogname(av[0]);

    struct bu_opt_desc d[3];
    BU_OPT(d[0], "h", "help", "", NULL, &need_help, "Print help and exit");
    BU_OPT(d[1], "", "brep-repair", "", NULL, &brep_repair_only, "Test BRep edge repair only");
    BU_OPT_NULL(d[2]);

    int opt_ret = bu_opt_parse(NULL, ac, (const char **)av, d);
    if (need_help || opt_ret < 0) {
        bu_log("Usage: %s [-h] [--brep-repair]\n", av[0]);
        return (need_help) ? 0 : 1;
    }
    if (brep_repair_only)
	return test_brep_edge_repair();

    /* ---------------------------------------------------------------- *
     * Database-unit handling
     * ---------------------------------------------------------------- */
    struct bu_vls units_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&units_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for unit coverage\n"); return 1;
    }
    if (create_unit_fixture(bu_vls_cstr(&units_path)) != BRLCAD_OK) {
        bu_log("ERROR: unit fixture creation failed\n");
        bu_vls_free(&units_path); return 1;
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&units_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (unit coverage)\n"); bu_vls_free(&units_path); return 1; }
        bu_log("\n--- Database-unit handling ---\n");
        test_unit_sensitive_edits(gedp);
	test_unit_sketch_descriptor_edits(gedp);
	test_unit_sketch_topology_edits(gedp);
	test_unit_extrude_reference(gedp);
	test_unit_revolve_edits(gedp);
	test_unit_pipe_edits(gedp);
	test_unit_vol_edits(gedp);
        test_unit_sensitive_knob_translation(gedp);
        ged_close(gedp);
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&units_path));
        if (!gedp) {
            bu_log("ERROR: cannot reopen unit fixture\n");
            bu_vls_free(&units_path);
            return 1;
        }
        struct rt_ell_internal ell;
        const fastf_t inch = 25.4;
        CHECK(read_ell(gedp, "sph.s", &ell) == BRLCAD_OK &&
              NEAR_EQUAL(ell.v[Y], 3.0 * inch, NEAR_ENOUGH) &&
              NEAR_EQUAL(MAGNITUDE(ell.a), 2.0 * inch, NEAR_ENOUGH),
              "inch edits survive closing and reopening the database");
	struct unit_sketch_state skt = {};
	CHECK(read_unit_sketch(gedp, &skt) == BRLCAD_OK &&
	      skt.vert_count == 4 &&
	      NEAR_EQUAL(skt.arc_radius, 0.5 * inch, NEAR_ENOUGH) &&
	      skt.arc_reverse == 1,
	      "inch sketch edits survive closing and reopening the database");
	std::string sketch_name;
	CHECK(read_unit_extrude_reference(gedp, &sketch_name) == BRLCAD_OK &&
	      sketch_name == "sketch_other.s",
	      "extrude sketch reference survives database reopen");
	struct unit_revolve_state rev = {};
	CHECK(read_unit_revolve(gedp, &rev) == BRLCAD_OK &&
	      NEAR_EQUAL(rev.vertex[X], inch, NEAR_ENOUGH) &&
	      NEAR_EQUAL(rev.axis[Z], 2.0 * inch, NEAR_ENOUGH) &&
	      NEAR_EQUAL(rev.start[X], 3.0 * inch, NEAR_ENOUGH) &&
	      NEAR_EQUAL(rev.angle, M_PI, NEAR_ENOUGH) &&
	      rev.sketch_name == "sketch_other.s" && rev.sketch_loaded,
	      "inch revolve edits survive database reopen");
	struct unit_pipe_state pipe = {};
	CHECK(read_unit_pipe(gedp, &pipe) == BRLCAD_OK &&
	      pipe.point_count == 5 &&
	      NEAR_EQUAL(pipe.first[X], -1.5 * inch, NEAR_ENOUGH) &&
	      NEAR_EQUAL(pipe.second[X], 0.0, NEAR_ENOUGH) &&
	      NEAR_EQUAL(pipe.last[X], 3.0 * inch, NEAR_ENOUGH) &&
	      NEAR_EQUAL(pipe.first_od, 0.25 * inch, NEAR_ENOUGH) &&
	      NEAR_EQUAL(pipe.first_id, 0.06 * inch, NEAR_ENOUGH) &&
	      NEAR_EQUAL(pipe.first_bend, 0.7 * inch, NEAR_ENOUGH),
	      "inch pipe edits survive database reopen");
	struct unit_vol_state vol = {};
	const vect_t expected_vol_cellsize = {
	    2.0 * inch, 3.0 * inch, 4.0 * inch
	};
	CHECK(read_unit_vol(gedp, &vol) == BRLCAD_OK &&
	      VNEAR_EQUAL(vol.cellsize, expected_vol_cellsize, NEAR_ENOUGH) &&
	      vol.lo == 0 && vol.hi == 200,
	      "inch VOL edits survive database reopen");
        ged_close(gedp);
    }
    bu_vls_free(&units_path);

    /* ---------------------------------------------------------------- *
     * Section 0 — Infrastructure / smoke tests
     * ---------------------------------------------------------------- */
    struct bu_vls p0_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&p0_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section 0\n"); return 1;
    }
    if (create_p0_fixture(bu_vls_cstr(&p0_path)) != BRLCAD_OK) {
        bu_log("ERROR: section 0 fixture creation failed\n");
        bu_vls_free(&p0_path); return 1;
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&p0_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section 0)\n"); bu_vls_free(&p0_path); return 1; }
        bu_log("\n--- Section 0: infrastructure ---\n");
        test_p0_cmd_exists();
        test_p0_fixture_objects_exist(gedp);
        test_p0_noargs(gedp);
        test_p0_bad_geom(gedp);
        test_p0_obj_nosubcmd(gedp);
        test_p0_perturb(gedp);
        test_p0_hrt_descriptor_ops(gedp);
        test_p0_typed_apply_rejection(gedp);
        test_p0_conic_semiaxis_errors(gedp);
        test_p0_obj_help_descriptor_ops(gedp);
        test_p0_desc_coverage();
        test_p0_no_desc_returns_error();
        ged_close(gedp);
    }
    bu_vls_free(&p0_path);

    /* ---------------------------------------------------------------- *
     * Section 1 — Parser, selection, conflict arbiter, edit buffer
     * ---------------------------------------------------------------- */
    struct bu_vls p1_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&p1_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section 1\n"); return 1;
    }
    if (create_p1_fixture(bu_vls_cstr(&p1_path)) != BRLCAD_OK) {
        bu_log("ERROR: section 1 fixture creation failed\n");
        bu_vls_free(&p1_path); return 1;
    }
    bu_setenv("LIBRT_USE_COMB_INSTANCE_SPECIFIERS", "0", 1);
    {
	struct ged *disabled = open_fixture(bu_vls_cstr(&p1_path));
	if (!disabled) {
	    bu_log("ERROR: ged_open failed (disabled occurrence mode)\n");
	    bu_vls_free(&p1_path);
	    return 1;
	}
	test_p1_occurrence_capability_latch(disabled);
	ged_close(disabled);
    }
    bu_setenv("LIBRT_USE_COMB_INSTANCE_SPECIFIERS", "1", 1);
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&p1_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section 1)\n"); bu_vls_free(&p1_path); return 1; }
        bu_log("\n--- Section 1: parser / selection / edit buffer ---\n");
        test_p1_noargs(gedp);
        test_p1_bad_geom(gedp);
        test_p1_obj_nosubcmd(gedp);
        test_p1_help_flag(gedp);
        test_p1_uri_fragment();
        test_p1_uri_query();
        test_p1_batch_marker(gedp);
        test_p1_selection_fallback(gedp);
        test_p1_no_geom_no_sel(gedp);
        test_p1_conflict_arbiter(gedp);
        test_p1_flag_S(gedp);
        test_p1_flag_f(gedp);
        test_p1_flag_F(gedp);
        test_p1_option_named_object(gedp);
        test_p1_buf_get_missing(gedp);
        test_p1_buf_set_get(gedp);
        test_p1_buf_abandon(gedp);
        test_p1_buf_flush(gedp);
        test_p1_edit_session_api(gedp);
        test_p1_occurrence_sessions(gedp);
	test_p1_occurrence_command(gedp);
        test_p1_descriptor_session_dispatch(gedp);
        test_p1_independent_ged_context_sessions(gedp, bu_vls_cstr(&p1_path));
        test_p1_reentrant_session_observer(gedp);
        test_p1_selection_session_state(gedp);
        test_p1_edit_observer_self_remove(gedp);
        test_p1_edit_session_invalidation(gedp, bu_vls_cstr(&p1_path));
        test_p1_perturb_regression(gedp);
        struct rt_tor_internal shutdown_baseline = {};
        CHECK(read_tor(gedp, "tor.s", &shutdown_baseline) == BRLCAD_OK,
	    "GED shutdown test reads committed geometry");
        const char *shutdown_edit[] = {
	    "edit", "-i", "tor.s", "r1", "123.5", NULL
	};
        CHECK(ged_exec(gedp, 5, shutdown_edit) == BRLCAD_OK,
	    "GED shutdown test leaves a dirty intermediate active");
        ged_close(gedp);
        gedp = open_fixture(bu_vls_cstr(&p1_path));
        CHECK(gedp != NULL, "database reopens after dirty GED shutdown");
        if (gedp) {
	    struct rt_tor_internal shutdown_after = {};
	    CHECK(read_tor(gedp, "tor.s", &shutdown_after) == BRLCAD_OK &&
		NEAR_EQUAL(shutdown_after.r_a, shutdown_baseline.r_a,
		    NEAR_ENOUGH),
		"ged_close discards intermediate geometry");
	    ged_close(gedp);
	}
    }
    bu_setenv("LIBRT_USE_COMB_INSTANCE_SPECIFIERS", "0", 1);
    bu_vls_free(&p1_path);

    /* ---------------------------------------------------------------- *
     * Section 2 — translate / rotate / scale / checkpoint / mat
     * ---------------------------------------------------------------- */
    struct bu_vls p2_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&p2_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section 2\n"); return 1;
    }
    if (create_p2_fixture(bu_vls_cstr(&p2_path)) != BRLCAD_OK) {
        bu_log("ERROR: section 2 fixture creation failed\n");
        bu_vls_free(&p2_path); return 1;
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&p2_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section 2)\n"); bu_vls_free(&p2_path); return 1; }
        bu_log("\n--- Section 2: translate ---\n");
        test_p2_translate_abs(gedp);
        test_p2_translate_rel(gedp);
        test_p2_tra(gedp);
        test_p2_translate_from_to(gedp);
        test_p2_translate_xonly(gedp);
        bu_log("--- Section 2: rotate ---\n");
        test_p2_rotate_3angle(gedp);
        test_p2_rotate_undo(gedp);
        test_p2_rotate_z_flag(gedp);
        test_p2_rotate_single_angle(gedp);
        test_p2_rotate_180_ambiguous(gedp);
        test_p2_rotate_radians(gedp);
        test_p2_rotate_two_angles(gedp);
        bu_log("--- Section 2: scale ---\n");
        test_p2_scale_scalar(gedp);
        test_p2_scale_vector(gedp);
        test_p2_scale_from_to(gedp);
        test_p2_scale_explicit_r(gedp);
        test_p2_scale_complex(gedp);
        test_p2_scale_zero_error(gedp);
        bu_log("--- Section 2: checkpoint/revert/reset/mat ---\n");
        test_p2_checkpoint(gedp);
        test_p2_revert(gedp);
        test_p2_reset(gedp);
        test_p2_revert_no_checkpoint(gedp);
        test_p2_mat_identity(gedp);
        test_p2_mat_missing_values(gedp);
        ged_close(gedp);
    }
    bu_vls_free(&p2_path);

    /* ---------------------------------------------------------------- *
     * Section A — DbiState null-safety
     * ---------------------------------------------------------------- */
    struct bu_vls pa_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&pa_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section A\n"); return 1;
    }
    if (create_pa_fixture(bu_vls_cstr(&pa_path)) != BRLCAD_OK) {
        bu_log("ERROR: section A fixture creation failed\n");
        bu_vls_free(&pa_path); return 1;
    }
    {
        struct ged *gedp = open_fixture_no_dbistate(bu_vls_cstr(&pa_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section A)\n"); bu_vls_free(&pa_path); return 1; }
        CHECK(!ged_scene_available(gedp), "fixture opened without a scene renderer");
        bu_log("\n--- Section A: DbiState null-safety ---\n");
        test_pa_translate_abs(gedp);
        test_pa_translate_rel(gedp);
        test_pa_rotate(gedp);
        test_pa_scale(gedp);
        test_pa_S_flag_no_crash(gedp);
        test_pa_unknown_obj(gedp);
        ged_close(gedp);
    }
    bu_vls_free(&pa_path);

    /* ---------------------------------------------------------------- *
     * Section C — rotate axis-mode, scale -c, per-axis scale
     * ---------------------------------------------------------------- */
    struct bu_vls pc_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&pc_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section C\n"); return 1;
    }
    if (create_pc_fixture(bu_vls_cstr(&pc_path)) != BRLCAD_OK) {
        bu_log("ERROR: section C fixture creation failed\n");
        bu_vls_free(&pc_path); return 1;
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&pc_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section C)\n"); bu_vls_free(&pc_path); return 1; }
        bu_log("\n--- Section C: rotate axis-mode ---\n");
        test_pc_rotate_axis_z90(gedp);
        test_pc_rotate_axis_z90_rel(gedp);
        test_pc_rotate_axis_x90(gedp);
        test_pc_rotate_euler_center(gedp);
        test_pc_rotate_axis_missing_angle(gedp);
        bu_log("--- Section C: scale -c and per-axis ---\n");
        test_pc_scale_uniform_center(gedp);
        test_pc_scale_center_halve(gedp);
        test_pc_scale_three_equal(gedp);
        test_pc_scale_anisotropic(gedp);
        test_pc_scale_anisotropic_zero_error(gedp);
        ged_close(gedp);
    }
    bu_vls_free(&pc_path);

    /* ---------------------------------------------------------------- *
     * Section D — Design-completion features
     * ---------------------------------------------------------------- */
    struct bu_vls pd_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&pd_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section D\n"); return 1;
    }
    if (create_pd_fixture(bu_vls_cstr(&pd_path)) != BRLCAD_OK) {
        bu_log("ERROR: section D fixture creation failed\n");
        bu_vls_free(&pd_path); return 1;
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&pd_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section D)\n"); bu_vls_free(&pd_path); return 1; }
        bu_log("\n--- Section D: translate design completions ---\n");
        test_pd_translate_k_coords(gedp);
        reset_pd_sph(gedp);
        test_pd_translate_k_self(gedp);
        reset_pd_sph(gedp);
        test_pd_translate_component_obj(gedp);
        test_pd_translate_component_obj_y(gedp);
        bu_log("--- Section D: rotate -c . and implicit angle ---\n");
        test_pd_rotate_c_self(gedp);
        test_pd_rotate_axis_c_self(gedp);
        test_pd_rotate_implicit_angle_single_pair(gedp);
        test_pd_rotate_implicit_angle_on_axis(gedp);
        test_pd_rotate_implicit_angle_two_pairs(gedp);
        test_pd_rotate_implicit_angle_reversed(gedp);
        bu_log("--- Section D: scale -c . ---\n");
        test_pd_scale_c_self(gedp);
        test_pd_scale_c_self_aniso(gedp);
        ged_close(gedp);
    }
    bu_vls_free(&pd_path);

    /* ---------------------------------------------------------------- *
     * Section 3 — Descriptor-driven per-primitive editing (Phase 3)
     * Uses the Phase 0 fixture which already has tor.s and ell.s.
     * ---------------------------------------------------------------- */
    struct bu_vls p3_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&p3_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section 3\n"); return 1;
    }
    if (create_p0_fixture(bu_vls_cstr(&p3_path)) != BRLCAD_OK) {
        bu_log("ERROR: section 3 fixture creation failed\n");
        bu_vls_free(&p3_path); return 1;
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&p3_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section 3)\n"); bu_vls_free(&p3_path); return 1; }
        bu_log("\n--- Section 3: descriptor-driven primitive editing ---\n");
        test_p3_tor_set_radius_1(gedp);
        test_p3_tor_set_radius_2(gedp);
        test_p3_tor_r1_alias(gedp);
        test_p3_tor_invalid_radii(gedp);
        test_p3_ell_set_a(gedp);
        test_p3_ell_a_alias(gedp);
        test_p3_ell_set_abc(gedp);
        bu_log("--- Section 3: type-level help, --list-ops, and --list-ops=json ---\n");
        test_p3_list_ops_tor(gedp);
        test_p3_list_ops_tor_json(gedp);
        test_p3_type_help_tor(gedp);
        test_p3_list_ops_ell(gedp);
        test_p3_list_ops_ell_json(gedp);
        bu_log("--- Section 3: --list-all-prim-ops ---\n");
        test_p3_list_all_prim_ops(gedp);
        test_p3_list_all_prim_ops_json(gedp);
        bu_log("--- Section 3: error cases ---\n");
        test_p3_unknown_prim_op(gedp);
        test_p3_missing_param(gedp);
        ged_close(gedp);
    }
    bu_vls_free(&p3_path);

    /* ---------------------------------------------------------------- *
     * Section 4 — Phase 4: complete descriptor coverage
     * Uses the Phase 0 fixture (all needed primitives already there).
     * ---------------------------------------------------------------- */
    struct bu_vls p4_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&p4_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section 4\n"); return 1;
    }
    if (create_p0_fixture(bu_vls_cstr(&p4_path)) != BRLCAD_OK) {
        bu_log("ERROR: section 4 fixture creation failed\n");
        bu_vls_free(&p4_path); return 1;
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&p4_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section 4)\n"); bu_vls_free(&p4_path); return 1; }
        bu_log("\n--- Section 4: Phase 4 descriptor completeness ---\n");
        bu_log("--- tgc: new POINT and VECTOR ops ---\n");
        test_p4_tgc_move_end_h_rt(gedp);
        test_p4_tgc_move_end_h(gedp);
        test_p4_tgc_rotate_h(gedp);
        test_p4_tgc_rotate_axb(gedp);
        test_p4_tgc_unsupported_moves(gedp);
        bu_log("--- eto: ROT_C ---\n");
        test_p4_eto_rotate_c(gedp);
        bu_log("--- cline: MOVE_H ---\n");
        test_p4_cline_move_end_h(gedp);
        bu_log("--- hyp: ROT_H ---\n");
        test_p4_hyp_rotate_h(gedp);
        test_p4_hyp_absolute_parameters(gedp);
        bu_log("--- extrude: new descriptor ---\n");
        test_p4_extrude_list_ops(gedp);
        test_p4_extrude_list_ops_json(gedp);
        test_p4_all_prim_ops_has_extrude(gedp);
        bu_log("--- --list-ops completeness checks ---\n");
        test_p4_tgc_list_ops_complete(gedp);
        test_p4_cline_list_ops_complete(gedp);
        test_p4_hyp_list_ops_complete(gedp);
        test_p4_eto_list_ops_complete(gedp);
        ged_close(gedp);
    }
    bu_vls_free(&p4_path);

    /* ---------------------------------------------------------------- *
     * Section 5 — Phase 4+: pipe descriptor completions + arb8 desc.
     * ---------------------------------------------------------------- */
    struct bu_vls p5_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&p5_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section 5\n"); return 1;
    }
    if (create_p5_fixture(bu_vls_cstr(&p5_path)) != BRLCAD_OK) {
        bu_log("ERROR: section 5 fixture creation failed\n");
        bu_vls_free(&p5_path); return 1;
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&p5_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section 5)\n"); bu_vls_free(&p5_path); return 1; }
        bu_log("\n--- Section 5: pipe descriptor completions ---\n");
        test_p5_pipe_list_ops(gedp);
        test_p5_pipe_select_next_prev(gedp);
        test_p5_pipe_append_del(gedp);
        test_p5_pipe_prepend(gedp);
        test_p5_pipe_split(gedp);
        bu_log("--- Section 5: arb8 descriptor ---\n");
        test_p5_arb8_list_ops(gedp);
        test_p5_arb8_list_ops_json(gedp);
        test_p5_all_prim_ops_has_arb8(gedp);
        test_p5_arb8_rotate_face(gedp);
        test_p5_arb8_move_face(gedp);
        test_p5_arb4_move_vertex(gedp);
        test_p5_arb8_type_option(gedp);
	bu_log("--- Section 5: sketch shared editing semantics ---\n");
	test_p5_sketch_session_state(gedp);
        ged_close(gedp);
    }
    bu_vls_free(&p5_path);

    /* ---------------------------------------------------------------- *
     * Section 6 — Phase 5.1: brep descriptor + CV ops                 *
     * ---------------------------------------------------------------- */
    struct bu_vls p6_path = BU_VLS_INIT_ZERO;
    if (make_temp_path(&p6_path) != BRLCAD_OK) {
        bu_log("ERROR: cannot create temp file for section 6\n"); return 1;
    }
    if (create_p6_fixture(bu_vls_cstr(&p6_path)) != BRLCAD_OK) {
        bu_log("ERROR: section 6 fixture creation failed\n");
        bu_vls_free(&p6_path); return 1;
    }
    {
        struct ged *gedp = open_fixture(bu_vls_cstr(&p6_path));
        if (!gedp) { bu_log("ERROR: ged_open failed (section 6)\n"); bu_vls_free(&p6_path); return 1; }
        bu_log("\n--- Section 6: brep descriptor and CV editing ---\n");
        test_p6_brep_list_ops(gedp);
        test_p6_brep_list_ops_json(gedp);
        test_p6_all_prim_ops_has_brep(gedp);
        test_p6_brep_select_and_move(gedp);
        test_p6_brep_select_and_set(gedp);
        test_p6_brep_bad_face(gedp);
        test_p6_brep_move_no_selection(gedp);
        ged_close(gedp);
    }
    bu_vls_free(&p6_path);

    bu_log("\n========================================\n");
    bu_log("edit comprehensive tests: %d/%d passed\n",
           total_tests - failed_tests, total_tests);
    bu_log("========================================\n");

    return (failed_tests == 0) ? 0 : 1;
}


/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
