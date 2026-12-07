#             G R A P H E D I T O R . T C L
# BRL-CAD
#
# Copyright (c) 2012-2026 United States Government as represented by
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

package require Itcl
package require Itk

package provide cadwidgets::GraphEditor 1.0

::itcl::class cadwidgets::GraphEditor {
    inherit itk::Toplevel

    itk_option define -command command Command {}
    itk_option define -depth depth Depth {}
    itk_option define -layout layout Layout hierarchy
    itk_option define -layoutoptions layoutOptions LayoutOptions {}
    itk_option define -rootobjects rootObjects RootObjects {}
    itk_option define -routeedges routeEdges RouteEdges 0
    itk_option define -tree tree Tree 0

    constructor {args} {}

    public {
	method refresh {}
	method clearDisplay {}
	method autosizeDisplay {}
	method zoomDisplay {{zoom in}}
    }

    private {
	variable _scale 1.0
	variable _status ""

	method drawLayout {serialized}
	method edgeColor {operation}
	method layoutChanged {}
	method mouseWheel {delta}
	method nodeColor {kind}
	method updateScrollRegion {}
    }
}

::itcl::body cadwidgets::GraphEditor::constructor {args} {
    eval itk_initialize $args

    if {$itk_option(-command) eq ""} {
	if {![llength [info commands ::brlcad::mged]]} {
	    error "cadwidgets::GraphEditor requires a GED command prefix"
	}
	set itk_option(-command) [list ::brlcad::mged]
    }
    if {$itk_option(-layout) ni {hierarchy cola hola}} {
	error "layout must be hierarchy, cola, or hola"
    }
    if {$itk_option(-depth) ne "" &&
	![string is integer -strict $itk_option(-depth)]} {
	error "depth must be a non-negative integer"
    }
    if {$itk_option(-depth) ne "" && $itk_option(-depth) < 0} {
	error "depth must be a non-negative integer"
    }

    $this configure -title "Geometry Graph"

    set menubar [menu $itk_interior.menubar -tearoff 0]
    set file_menu [menu $menubar.file -tearoff 0]
    set view_menu [menu $menubar.view -tearoff 0]
    set layout_menu [menu $view_menu.layout -tearoff 0]
    $menubar add cascade -label "File" -underline 0 -menu $file_menu
    $menubar add cascade -label "View" -underline 0 -menu $view_menu
    $file_menu add command -label "Close" -underline 0 \
	-command [list ::itcl::delete object $this]
    $view_menu add command -label "Refresh" -accelerator F5 \
	-command [::itcl::code $this refresh]
    $view_menu add command -label "Fit" -accelerator Ctrl+0 \
	-command [::itcl::code $this autosizeDisplay]
    $view_menu add separator
    $view_menu add command -label "Zoom In" -accelerator Ctrl++ \
	-command [::itcl::code $this zoomDisplay in]
    $view_menu add command -label "Zoom Out" -accelerator Ctrl+- \
	-command [::itcl::code $this zoomDisplay out]
    $view_menu add separator
    $view_menu add cascade -label "Layout" -menu $layout_menu
    foreach {label value} {Hierarchy hierarchy COLA cola HOLA hola} {
	$layout_menu add radiobutton -label $label -value $value \
	    -variable [::itcl::scope itk_option(-layout)] \
	    -command [::itcl::code $this layoutChanged]
    }
    $view_menu add separator
    $view_menu add checkbutton -label "Route Edges" \
	-variable [::itcl::scope itk_option(-routeedges)] \
	-command [::itcl::code $this refresh]
    $this component hull configure -menu $menubar

    itk_component add graphview {
	frame $itk_interior.graphview
    }
    itk_component add canvas {
	canvas $itk_component(graphview).canvas \
	    -background white -highlightthickness 0 \
	    -xscrollcommand [list $itk_component(graphview).xscroll set] \
	    -yscrollcommand [list $itk_component(graphview).yscroll set]
    }
    itk_component add xscroll {
	scrollbar $itk_component(graphview).xscroll -orient horizontal \
	    -command [list $itk_component(canvas) xview]
    }
    itk_component add yscroll {
	scrollbar $itk_component(graphview).yscroll -orient vertical \
	    -command [list $itk_component(canvas) yview]
    }
    itk_component add status {
	label $itk_interior.status -anchor w \
	    -textvariable [::itcl::scope _status]
    }

    grid $itk_component(canvas) -row 0 -column 0 -sticky nsew
    grid $itk_component(yscroll) -row 0 -column 1 -sticky ns
    grid $itk_component(xscroll) -row 1 -column 0 -sticky ew
    grid rowconfigure $itk_component(graphview) 0 -weight 1
    grid columnconfigure $itk_component(graphview) 0 -weight 1
    pack $itk_component(graphview) -expand yes -fill both
    pack $itk_component(status) -fill x -padx 4 -pady 2

    wm minsize $itk_interior 320 240
    wm geometry $itk_interior 900x600
    wm protocol $itk_interior WM_DELETE_WINDOW \
	[list ::itcl::delete object $this]

    bind $itk_interior <F5> [::itcl::code $this refresh]
    bind $itk_interior <Control-Key-0> [::itcl::code $this autosizeDisplay]
    bind $itk_interior <Control-Key-plus> [::itcl::code $this zoomDisplay in]
    bind $itk_interior <Control-Key-minus> [::itcl::code $this zoomDisplay out]
    bind $itk_component(canvas) <MouseWheel> \
	[::itcl::code $this mouseWheel %D]
    bind $itk_component(canvas) <Button-4> \
	[::itcl::code $this mouseWheel 1]
    bind $itk_component(canvas) <Button-5> \
	[::itcl::code $this mouseWheel -1]

    $this refresh
}

::itcl::body cadwidgets::GraphEditor::refresh {} {
    set graph_command [list {*}$itk_option(-command) graph --format plain \
	--layout $itk_option(-layout)]
    foreach option $itk_option(-layoutoptions) {
	lappend graph_command --layout-option $option
    }
    foreach root $itk_option(-rootobjects) {
	lappend graph_command --root-obj $root
    }
    if {$itk_option(-depth) ne ""} {
	lappend graph_command --depth $itk_option(-depth)
    }
    if {$itk_option(-tree)} {
	lappend graph_command --tree
    }
    if {!$itk_option(-routeedges)} {
	lappend graph_command --skip-routing
    }
    set serialized [{*}$graph_command]
    $this clearDisplay
    $this drawLayout $serialized
    update idletasks
    $this autosizeDisplay
}

::itcl::body cadwidgets::GraphEditor::layoutChanged {} {
    set itk_option(-layoutoptions) {}
    $this refresh
}

::itcl::body cadwidgets::GraphEditor::clearDisplay {} {
    $itk_component(canvas) delete all
    set _scale 1.0
    set _status "No graph loaded"
    $itk_component(canvas) configure -scrollregion {0 0 1 1}
}

::itcl::body cadwidgets::GraphEditor::drawLayout {serialized} {
    set lines [split [string trim $serialized] \n]
    if {[llength $lines] < 2 || [lindex $lines 0] ne "brlcad_graph_layout 1"} {
	error "Unsupported graph layout data"
    }

    set nodes {}
    set edges {}
    foreach line [lrange $lines 1 end] {
	if {[string trim $line] eq ""} {
	    continue
	}
	switch -- [lindex $line 0] {
	    bounds {
		if {[llength $line] != 5} {
		    error "Invalid graph bounds record"
		}
	    }
	    node {
		if {[llength $line] != 9} {
		    error "Invalid graph node record"
		}
		lappend nodes $line
	    }
	    edge {
		if {[llength $line] < 5} {
		    error "Invalid graph edge record"
		}
		set point_count [lindex $line 4]
		if {[llength $line] != 5 + 2 * $point_count} {
		    error "Invalid graph edge point count"
		}
		lappend edges $line
	    }
	    default {
		error "Unknown graph layout record: [lindex $line 0]"
	    }
	}
    }

    array set centers {}
    foreach node $nodes {
	lassign $node record id flags kind x y width height encoded_name
	set centers($id) [list [expr {$x + $width / 2.0}] \
	    [expr {$y + $height / 2.0}]]
    }

    foreach edge $edges {
	lassign $edge record source target operation point_count
	set points [lrange $edge 5 end]
	if {$point_count < 2 && [info exists centers($source)] &&
	    [info exists centers($target)]} {
	    set points [concat $centers($source) $centers($target)]
	}
	if {[llength $points] >= 4} {
	    $itk_component(canvas) create line $points -arrow last -width 2 \
		-fill [$this edgeColor $operation] \
		-tags [list edge "edge:$source:$target" $operation]
	}
    }

    foreach node $nodes {
	lassign $node record id flags kind x y width height encoded_name
	set name [encoding convertfrom utf-8 [binary decode base64 $encoded_name]]
	set x2 [expr {$x + $width}]
	set y2 [expr {$y + $height}]
	$itk_component(canvas) create rectangle $x $y $x2 $y2 \
	    -fill [$this nodeColor $kind] -outline #333333 -width 1 \
	    -tags [list node "node:$id" $kind]
	$itk_component(canvas) create text [expr {$x + $width / 2.0}] \
	    [expr {$y + $height / 2.0}] -text $name \
	    -tags [list node_label "node:$id"]
    }

    set routing [expr {$itk_option(-routeedges) ? "routed" : "straight"}]
    set _status "[llength $nodes] nodes, [llength $edges] $routing edges, \
	$itk_option(-layout) layout"
    $this updateScrollRegion
}

::itcl::body cadwidgets::GraphEditor::nodeColor {kind} {
    switch -- $kind {
	primitive { return #a5c8ff }
	region { return #b9ffb9 }
	combination { return #fff0a8 }
	default { return #ffc4c4 }
    }
}

::itcl::body cadwidgets::GraphEditor::edgeColor {operation} {
    switch -- $operation {
	union { return #3572b0 }
	intersection { return #7a3db8 }
	subtraction { return #c43b3b }
	default { return #555555 }
    }
}

::itcl::body cadwidgets::GraphEditor::mouseWheel {delta} {
    if {$delta > 0} {
	$this zoomDisplay in
    } else {
	$this zoomDisplay out
    }
}

::itcl::body cadwidgets::GraphEditor::updateScrollRegion {} {
    set bounds [$itk_component(canvas) bbox all]
    if {[llength $bounds] != 4} {
	$itk_component(canvas) configure -scrollregion {0 0 1 1}
	return
    }
    lassign $bounds x1 y1 x2 y2
    set padding 20
    $itk_component(canvas) configure -scrollregion \
	[list [expr {$x1 - $padding}] [expr {$y1 - $padding}] \
	      [expr {$x2 + $padding}] [expr {$y2 + $padding}]]
}

::itcl::body cadwidgets::GraphEditor::autosizeDisplay {} {
    set canvas $itk_component(canvas)
    set bounds [$canvas bbox all]
    if {[llength $bounds] != 4} {
	return
    }

    if {$_scale != 1.0} {
	$canvas scale all 0 0 [expr {1.0 / $_scale}] [expr {1.0 / $_scale}]
	set _scale 1.0
	set bounds [$canvas bbox all]
    }

    update idletasks
    lassign $bounds x1 y1 x2 y2
    set graph_width [expr {max(1.0, $x2 - $x1)}]
    set graph_height [expr {max(1.0, $y2 - $y1)}]
    set view_width [expr {max(1, [winfo width $canvas] - 40)}]
    set view_height [expr {max(1, [winfo height $canvas] - 40)}]
    set factor [expr {min($view_width / $graph_width, $view_height / $graph_height)}]
    if {$factor > 0.0} {
	$canvas scale all $x1 $y1 $factor $factor
	set _scale $factor
    }
    $this updateScrollRegion
    $canvas xview moveto 0
    $canvas yview moveto 0
}

::itcl::body cadwidgets::GraphEditor::zoomDisplay {{zoom in}} {
    if {$zoom eq "in"} {
	set factor 1.2
    } elseif {$zoom eq "out"} {
	set factor [expr {1.0 / 1.2}]
    } elseif {[string is double -strict $zoom] && $zoom > 0.0} {
	set factor $zoom
    } else {
	error "zoom must be 'in', 'out', or a positive number"
    }

    set new_scale [expr {$_scale * $factor}]
    if {$new_scale < 0.05 || $new_scale > 20.0} {
	return
    }
    set canvas $itk_component(canvas)
    set center_x [$canvas canvasx [expr {[winfo width $canvas] / 2.0}]]
    set center_y [$canvas canvasy [expr {[winfo height $canvas] / 2.0}]]
    $canvas scale all $center_x $center_y $factor $factor
    set _scale $new_scale
    $this updateScrollRegion
}

# Local Variables:
# mode: Tcl
# tab-width: 8
# c-basic-offset: 4
# tcl-indent-level: 4
# indent-tabs-mode: t
# End:
# ex: shiftwidth=4 tabstop=8
