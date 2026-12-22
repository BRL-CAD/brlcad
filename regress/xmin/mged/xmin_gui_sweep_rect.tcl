#              X M I N _ G U I _ S W E E P _ R E C T . T C L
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
# Exercise MGED's restored sweep rectangle modes through their live menu
# controls and display-manager input path.

source $::env(MGED_GUI_TEST_LIBRARY)

namespace eval ::mged::xmin::sweep_rect {}

proc ::mged::xmin::sweep_rect::select_mode {id top label value} {
    global mged_gui mouse_behavior

    ::mged::gui::test::invoke $top [list Settings {Mouse Behavior} $label]
    if {$mged_gui($id,mouse_behavior) ne $value || $mouse_behavior ne $value} {
	error "$label selected '$mouse_behavior', expected '$value'"
    }
}

proc ::mged::xmin::sweep_rect::drag {dm} {
    set width [winfo width $dm]
    set height [winfo height $dm]
    if {$width < 8 || $height < 8} {
	error "active display has unusable dimensions ${width}x${height}"
    }

    dm m [expr {$width / 4}] [expr {$height / 4}]
    # Motion ends event processing; the fixture must still release the drag.
    try {
	dm motion [expr {$width * 3 / 4}] [expr {$height * 3 / 4}]
    } on return {} {}

    lassign [rset rb dim] rect_width rect_height
    if {$rect_width == 0 || $rect_height == 0} {
	error "sweep drag did not produce a non-empty rectangle"
    }
    dm idle
}

proc ::mged::xmin::sweep_rect::exercise {id top} {
    global fb mged_gui

    set dm $mged_gui($id,active_dm)
    winset $dm
    update idletasks

    if {!$fb} {
	::mged::gui::test::invoke $top \
	    [list Settings Framebuffer {Framebuffer Active}]
    }
    if {!$fb} {
	error "framebuffer activation failed"
    }

    select_mode $id $top {Sweep Paint-Rectangle} p
    drag $dm

    select_mode $id $top {Sweep Raytrace-Rectangle} r
    drag $dm
    if {![rect fb]} {
	error "raytrace sweep did not enable rectangular framebuffer drawing"
    }

    set initial_size [size]
    select_mode $id $top {Sweep Zoom-Rectangle} z
    drag $dm
    if {[size] >= $initial_size} {
	error "zoom sweep did not reduce the view size"
    }

    ::mged::gui::test::invoke $top [list Modes {Persistent Sweep Rectangle}]
    if {![rset rb draw]} {
	error "persistent sweep rectangle mode did not enable drawing"
    }
    ::mged::gui::test::invoke $top [list Modes {Persistent Sweep Rectangle}]
    if {[rset rb draw]} {
	error "persistent sweep rectangle mode did not disable drawing"
    }
}

::mged::gui::test::start \
    ::mged::xmin::sweep_rect::exercise \
    {MGED sweep rectangle modes} \
    {MGED sweep rectangle regression}

# Local Variables:
# mode: Tcl
# tab-width: 8
# indent-tabs-mode: t
# End:
