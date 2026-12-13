/*                 B I N D I N G S . C P P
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

#include <memory>
#include <stdexcept>

#include "bu/app.h"
#include "bu/log.h"
#include "bv/util.h"
#include "bu/str.h"
#include "tclcad.h"

namespace {

constexpr double scale_tolerance = 1e-9;

using owned_interpreter = std::unique_ptr<Tcl_Interp, decltype(&Tcl_DeleteInterp)>;

static void
check(bool condition, const char *message)
{
    if (!condition)
	throw std::runtime_error(message);
}

static void
evaluate(Tcl_Interp *interp, const char *script)
{
    if (Tcl_Eval(interp, script) != TCL_OK)
	throw std::runtime_error(Tcl_GetStringResult(interp));
}

static struct bview *
find_view(Tcl_Interp *interp, const char *object_name, const char *view_name)
{
    Tcl_CmdInfo command;
    if (!Tcl_GetCommandInfo(interp, object_name, &command))
	return nullptr;
    auto *object = static_cast<struct tclcad_obj *>(command.clientData);
    return bv_set_find_view(&object->to_gedp->ged_views, view_name);
}

static void
initialize(Tcl_Interp *interp)
{
    check(Tcl_Init(interp) == TCL_OK && Ged_Init(interp) == TCL_OK, "interpreter initialization failed");
    char database[MAXPATHLEN] = {0};
    bu_dir(database, sizeof(database), BU_DIR_DATA, "db", "m35.g", NULL);
    Tcl_SetVar(interp, "database", database, TCL_GLOBAL_ONLY);
    evaluate(interp, "go_open first db $database; first new_view primary nu; go_open second db $database; second new_view other nu");
}

static void
run()
{
    owned_interpreter first(Tcl_CreateInterp(), Tcl_DeleteInterp);
    owned_interpreter second(Tcl_CreateInterp(), Tcl_DeleteInterp);
    initialize(first.get());
    initialize(second.get());
    struct bview *primary = find_view(first.get(), "first", "primary");
    struct bview *other = find_view(first.get(), "second", "other");
    struct bview *independent = find_view(second.get(), "first", "primary");
    check(primary && other && independent, "test views were not created");
    double other_azimuth = other->gv_aet[0];
    double independent_azimuth = independent->gv_aet[0];
    evaluate(first.get(), "tclcad_dispatch_event first primary key-press R 0 0 1");
    check(BU_STR_EQUAL(Tcl_GetStringResult(first.get()), "1") && EQUAL(primary->gv_aet[0], 180.0),
	"Tcl Shift+R or event argument order failed");
    check(EQUAL(other->gv_aet[0], other_azimuth) && EQUAL(independent->gv_aet[0], independent_azimuth),
	"event changed a different object or interpreter");
    evaluate(second.get(), "tclcad_dispatch_event first primary key-press r 0 0 0");
    check(EQUAL(independent->gv_aet[0], 270.0) && EQUAL(primary->gv_aet[0], 180.0),
	"Tcl key normalization or interpreter routing failed");
    check(Tcl_Eval(first.get(), "tclcad_dispatch_event first missing key-press R 0 0 0") == TCL_ERROR,
	"missing event target was silently accepted");
    check(Tcl_Eval(first.get(), "tclcad_dispatch_event first primary mouse-move 0 bad 0 0") == TCL_ERROR,
	"invalid coordinates were silently accepted");
    check(Tcl_Eval(first.get(), "tclcad_dispatch_event first primary mouse-wheel 0 0 0 0") == TCL_ERROR,
	"missing wheel delta was silently accepted");
    double scale = primary->gv_scale;
    evaluate(first.get(), "tclcad_dispatch_event first primary mouse-wheel 0 0 0 0 840");
    check(primary->gv_scale > BV_MINVIEWSCALE && NEAR_EQUAL(primary->gv_scale, scale * pow(0.85, 7.0), scale_tolerance),
	"Tcl wheel direction or large-step behavior disagrees with Qt");
    evaluate(first.get(), "tclcad_dispatch_event first primary mouse-wheel 0 0 0 0 -840");
    check(NEAR_EQUAL(primary->gv_scale, scale, scale_tolerance), "opposite Tcl wheel steps did not cancel");
    evaluate(first.get(), "tclcad_dispatch_event first primary mouse-press 4 0 0 0");
    check(NEAR_EQUAL(primary->gv_scale, scale * 0.85, scale_tolerance), "X11 Button-4 was not translated to wheel input");
    evaluate(first.get(), "tclcad_dispatch_event first primary mouse-release 4 0 0 0");
    check(BU_STR_EQUAL(Tcl_GetStringResult(first.get()), "0") &&
	NEAR_EQUAL(primary->gv_scale, scale * 0.85, scale_tolerance), "X11 wheel release generated a second wheel step or invalid result");
    evaluate(first.get(), "tclcad_dispatch_event first primary mouse-press 5 0 0 0");
    check(NEAR_EQUAL(primary->gv_scale, scale, scale_tolerance), "X11 Button-5 did not reverse wheel input");
    evaluate(first.get(), "rename first {}; rename second {}");
    check(Tcl_Eval(first.get(), "tclcad_dispatch_event first primary key-press R 0 0 0") == TCL_ERROR,
	"deleted target remained dispatchable");
}

} // namespace

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    Tcl_FindExecutable(argv[0]);
    try {
	run();
	return 0;
    } catch (const std::exception &error) {
	bu_log("Tcl binding regression: %s\n", error.what());
	return 1;
    }
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
