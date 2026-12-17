#           X M I N _ G U I _ G Q A . T C L
# BRL-CAD
#
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License
# version 2.1 as published by the Free Software Foundation.
#
# This library is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with this file; see the file named COPYING for more
# information.
#
###
# Exercise repeated analysis snapshots through MGED's GUI-thread bridge.

source $::env(MGED_GUI_TEST_LIBRARY)

namespace eval ::mged::xmin::gqa {}

proc ::mged::xmin::gqa::run {id top} {
    set database [file join $::env(GUI_TEST_DIR) analysis.g]
    cd $::env(GUI_TEST_DIR)
    opendb $database y
    units mm
    in analysis.s rpp 0 100 0 200 0 300
    r analysis.r u analysis.s
    draw analysis.r
    autoview

    foreach options {
        {--measure volume --spacing 25 --refine 1}
        {--measure volume --sampler grid-rotated --spacing 25 --refine 0}
        {--measure volume --sampler crofton --sequence random --seed 42 --rays 4096}
        {--check overlaps --spacing 25 --refine 0}
    } {
        # With no explicit objects, every invocation also checks the displayed
        # geometry fallback after an analysis overlay has been installed.
        set result [gqa --analyze --plot-view {*}$options]
        ::gui::test::require {[string first {gqa analysis (} $result] >= 0} \
            "analysis invocation did not complete"
        ::mged::gui::test::settle
        set names [split [string trim [view obj]] \n]
        ::gui::test::require {
            [llength [lsearch -all -exact $names gqa::analysis]] == 1
        } "analysis replacement lost or duplicated its overlay"
    }
    ::gui::test::require_no_background_errors
}

::mged::gui::test::start ::mged::xmin::gqa::run \
    {MGED GQA analysis overlays} {MGED GQA overlay regression}

# Local Variables:
# mode: Tcl
# tab-width: 8
# indent-tabs-mode: t
# End:
