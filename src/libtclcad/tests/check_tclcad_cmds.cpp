/*           C H E C K _ T C L C A D _ C M D S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2024-2026 United States Government as represented by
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
/** @file check_tclcad_cmds.cpp
 *
 * Interrogate the libtclcad to_cmds function table and see if any of the
 * command strings collide with libged command names.
 */

#include "common.h"

#include <cstdio>
#include <set>

#include <bu.h>
#include <ged.h>
#include <tclcad.h>
#include "../tclcad_private.h" // for to_cmdtab and to_cmds

static bool
check_bot_edits()
{
    Tcl_Interp *interp = Tcl_CreateInterp();
    if (!interp)
	return false;

    struct bu_vls log = BU_VLS_INIT_ZERO;
    bool passed = tclcad_init(interp, 0, &log) == TCL_OK;
    if (!passed)
	bu_log("TclCAD initialization failed: %s\n", bu_vls_cstr(&log));
    bu_vls_free(&log);

    if (passed) {
	const char *script =
	    "go_open test_ged inmem 0\n"
	    "test_ged put mesh.s bot mode surface orient no flags {} "
	    "V {{0 0 0} {10 0 0} {0 10 0} {0 0 10}} F {{0 1 2} {0 3 1} {0 2 3} {1 3 2}}\n"
	    "test_ged bot_move_pnt mesh.s 0 {1 2 3}\n"
	    "test_ged bot_move_pnt -r mesh.s 0 {1 0 0}\n"
	    "test_ged bot_move_pnts mesh.s {2 0 0} 0 1\n"
	    "if {[lrange [test_ged get mesh.s V0] 0 end] ne {4 2 3} || "
	    "[lrange [test_ged get mesh.s V1] 0 end] ne {12 0 0}} {error \"unexpected vertex positions: [test_ged get mesh.s V]\"}\n"
	    "test_ged bot_edge_split mesh.s {0 1}\n"
	    "test_ged bot_face_split mesh.s 2\n"
	    "if {[llength [test_ged get mesh.s V]] != 6 || [llength [test_ged get mesh.s F]] != 8} "
	    "{error {unexpected mesh size after splitting}}\n"
	    "test_ged edit -i mesh.s select_vertex 0\n"
	    "if {![catch {test_ged bot_move_pnt mesh.s 0 {0 0 0}} message] || "
	    "![string match {*edit session is already active*} $message]} {error {expected an edit-session conflict}}\n"
	    "test_ged edit mesh.s move_vertex 5 6 7\n"
	    "if {[lrange [test_ged get mesh.s V0] 0 end] ne {5 6 7}} {error {edit session was not preserved}}\n"
	    "test_ged g group mesh.s\n"
	    "test_ged putmat group/mesh.s 0 -1 0 10 1 0 0 20 0 0 1 0 0 0 0 1\n"
	    "test_ged bot_move_pnt group/mesh.s 0 {8 21 3}\n"
	    "test_ged bot_move_pnts group/mesh.s {0 2 0} 0\n"
	    "if {[lrange [test_ged get mesh.s V0] 0 end] ne {3 2 3}} {error {path transform was not applied}}\n"
	    "set vertices {}; set indices {}\n"
	    "for {set index 0} {$index < 24} {incr index} {lappend vertices [list $index 0 0]; lappend indices $index}\n"
	    "test_ged put large.s bot mode surface orient no flags {} V $vertices F {{0 1 2}}\n"
	    "if {![catch {test_ged bot_move_pnts large.s {0 1 0} {*}$indices 24}]} {error {invalid vertex accepted}}\n"
	    "if {[lrange [test_ged get large.s V0] 0 end] ne {0 0 0}} {error {failed move changed the mesh}}\n"
	    "test_ged bot_move_pnts large.s {0 1 0} {*}$indices\n"
	    "if {[lrange [test_ged get large.s V0] 0 end] ne {0 1 0} || "
	    "[lrange [test_ged get large.s V23] 0 end] ne {23 1 0}} {error {large vertex selection was not moved}}\n";
	passed = Tcl_Eval(interp, script) == TCL_OK;
	if (!passed)
	    bu_log("BoT wrapper check failed: %s\n", Tcl_GetStringResult(interp));
    }

    Tcl_DeleteInterp(interp);
    return passed;
}

int
main(int UNUSED(argc), const char **argv)
{
    std::set<std::string> skip_names;
    bu_setprogname(argv[0]);
    Tcl_FindExecutable(argv[0]);

    skip_names.insert(std::string("NULL"));

    std::set<std::string> have_collision;
    std::set<std::string> no_collision;

    struct to_cmdtab *ctp;
    for (ctp = to_cmds; ctp->to_name != (char *)NULL; ctp++) {
	if (skip_names.find(std::string(ctp->to_name)) != skip_names.end())
	    continue;
	if (ged_cmd_exists(ctp->to_name)) {
	    have_collision.insert(std::string(ctp->to_name));
	} else {
	    no_collision.insert(std::string(ctp->to_name));
	}
    }

    std::set<std::string>::iterator p_it;
    std::cout << "libtclcad commands matching a GED command:\n";
    for (p_it = have_collision.begin(); p_it != have_collision.end(); ++p_it)
	std::cout << "\t" << *p_it << "\n";
    std::cout << "Primitives without a GED command:\n";
    for (p_it = no_collision.begin(); p_it != no_collision.end(); ++p_it)
	std::cout << "\t" << *p_it << "\n";

    if (!ged_cmd_exists("find_metaball_pnt")) {
	bu_log("The Archer metaball picker has no GED command\n");
	return 1;
    }
    return check_bot_edits() ? 0 : 1;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
