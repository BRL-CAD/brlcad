#           R T W I Z A R D _ X M I N _ G U I . T C L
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
if {![info exists ::env(GUI_TEST_LIBRARY)] ||
    ![info exists ::env(RTWIZARD_TEST_DATABASE)]} {
    puts stderr "GUI_TEST_LIBRARY and RTWIZARD_TEST_DATABASE are required"
    exit 2
}
source $::env(GUI_TEST_LIBRARY)

namespace eval ::rtwizard::xmin {
    variable dialog_seen ""
    variable ready_retries 0
    variable dialog_poll_delay_ms 25
    variable ready_retry_limit 400
    variable retry_delay_ms 25
    variable startup_delay_ms 1500
}

proc ::rtwizard::xmin::finish {status message} {
    catch {destroy .}
    catch {update}
    lassign [::gui::test::check_background_errors $status $message] \
	status message
    puts $message
    if {$status != 0} {
	puts stderr $message
    }
    exit $status
}

proc ::rtwizard::xmin::compare_manifest {actual} {
    if {![info exists ::env(RTWIZARD_MENU_MANIFEST)]} {
	return
    }
    set channel [open $::env(RTWIZARD_MENU_MANIFEST) r]
    set expected [string trim [read $channel]]
    close $channel
    if {$actual ne $expected} {
	::gui::test::write menu_inventory_actual $actual
	error "live rtwizard menu inventory differs from its manifest"
    }
}

proc ::rtwizard::xmin::toplevels {} {
    set toplevels {}
    foreach widget [linsert [::gui::test::descendants .] 0 .] {
	if {[winfo toplevel $widget] eq $widget} {
	    lappend toplevels $widget
	}
    }
    return [lsort -unique $toplevels]
}

proc ::rtwizard::xmin::dismiss_dialog {} {
    variable dialog_seen
    foreach widget [toplevels] {
	# The startup feedback window can still be mapped when an alert opens.
	if {![winfo ismapped $widget] || [winfo class $widget] ne "Dialog"} {
	    continue
	}
	set dialog_seen [wm title $widget]
	destroy $widget
	return
    }
    variable dialog_poll_delay_ms
    after $dialog_poll_delay_ms ::rtwizard::xmin::dismiss_dialog
}

proc ::rtwizard::xmin::exercise_dialog {labels expected_title} {
    variable dialog_seen
    variable dialog_poll_delay_ms
    set dialog_seen ""
    after $dialog_poll_delay_ms ::rtwizard::xmin::dismiss_dialog
    ::gui::test::invoke_menu_entry . $labels
    ::gui::test::require {$dialog_seen ne ""} \
	"menu entry did not display a dialog: [join $labels { > }]"
    if {$expected_title ne ""} {
	::gui::test::require {$dialog_seen eq $expected_title} \
	    "unexpected dialog title '$dialog_seen', expected '$expected_title'"
    }
}

proc ::rtwizard::xmin::step_labels {} {
    set labels {}
    foreach entry [split [::gui::test::menu_inventory .] "\n"] {
	if {[lindex $entry 0] eq "Steps" &&
	    [lindex $entry end-1] ne "separator"} {
	    lappend labels [lindex $entry 1]
	}
    }
    return [lsort -dictionary $labels]
}

proc ::rtwizard::xmin::exercise_pane_resize {} {
    $::wizardInstance select fullColor
    update
    set pages [itcl::find objects -class ::RtWizard::FullColorPage]
    ::gui::test::require {[llength $pages] > 0} \
	"rtwizard did not create the full-color MGED page"
    set page [lindex $pages 0]

    set panes [$page component midFrame]
    set hierarchy [$panes childsite hierarchyView]
    set sash [$panes component sash1]
    set original_geometry [wm geometry .]
    set original_width [winfo width $hierarchy]
    lassign [list [winfo width .] [winfo height .]] window_width window_height

    wm geometry . "[expr {$window_width + 200}]x$window_height"
    update
    ::gui::test::require {
	abs([winfo width $hierarchy] - $original_width) <= 1
    } "resizing rtwizard changed the hierarchy pane width"

    set drag_distance 50
    event generate $sash <ButtonPress-1> -x 0 -y 0
    event generate $sash <B1-Motion> -x $drag_distance -y 0
    event generate $sash <B1-ButtonRelease-1> -x $drag_distance -y 0
    update
    after 50
    update
    set dragged_width [winfo width $hierarchy]
    ::gui::test::require {$dragged_width > $original_width} \
	"dragging the hierarchy sash did not increase its width"
    ::gui::test::require {abs($::gpane_width - $dragged_width) <= 1} \
	"rtwizard did not retain the manually selected hierarchy width"

    wm geometry . "[expr {$window_width + 300}]x$window_height"
    update
    ::gui::test::require {
	abs([winfo width $hierarchy] - $dragged_width) <= 1
    } "resizing rtwizard changed the manually selected hierarchy width"

    set ::gpane_width $original_width
    wm geometry . $original_geometry
    update
}

proc ::rtwizard::xmin::set_framebuffer_entry {component variable value} {
    set control [$::fbp component $component]
    ::gui::test::require {[winfo exists $control]} \
	"missing framebuffer-page component: $component"
    $control clear
    $control insert 0 $value
    update idletasks
    ::gui::test::require {
	$::RtWizard::wizard_state($variable) eq $value
    } "framebuffer control $component did not update $variable"
}

proc ::rtwizard::xmin::exercise_framebuffer_controls {} {
    $::wizardInstance select fbp
    update

    set width 96
    set height 72
    foreach {component value} [list width $width height $height] {
	set control [$::fbp component $component]
	::gui::test::require {[winfo exists $control]} \
	    "missing framebuffer-page component: $component"
	$control clear
	$control insert 0 $value
    }
    ::gui::test::require {
	[$::fbp getWidth] == $width && [$::fbp getHeight] == $height
    } "framebuffer dimension controls did not retain their values"

    foreach {component variable value} {
	cutSteps cut_steps 12
	animationFps animation_fps 8
	animationDuration animation_duration 1.5
	orbitSettings orbit_angle 90
	orbitAxis orbit_axis {0 1 1}
	turntableSettings turntable_angle 270
	turntableAxis turntable_axis {1 0 1}
	cutDirection cut_direction {1 0 -1}
	aoSamples ao_samples 16
	aoRadius ao_radius 2.5
    } {
	set_framebuffer_entry $component $variable $value
    }

    set animation [$::fbp component cutAnimation]
    ::gui::test::require {[winfo exists $animation]} \
	"missing framebuffer-page component: cutAnimation"
    set ::RtWizard::wizard_state(make_animation) 0
    $animation invoke
    ::gui::test::require {$::RtWizard::wizard_state(make_animation) == 1} \
	"cut-animation control did not update its state"

    set filename [$::fbp component fileName]
    set browse [$::fbp component browse]
    set render [$::fbp component render]
    set background [$::fbp component backgroundColor]
    ::gui::test::require {
	[$filename cget -state] eq "normal" &&
	[$browse cget -state] eq "normal" &&
	[$render cget -text] eq "Render"
    } "render output controls are not available"

    set original_background $::RtWizard::wizard_state(bg_color)
    set ::RtWizard::wizard_state(bg_color) {12 34 56}
    $::fbp onSelect
    ::gui::test::require {
	[$background cget -text] eq "12 34 56"
    } "background color control did not reflect the render setting"
    set ::RtWizard::wizard_state(bg_color) $original_background
    $::fbp onSelect
}

proc ::rtwizard::xmin::check_render_viewer {} {
    variable mock_poll_result {1 0 1}
    set directory [file join $::env(GUI_TEST_DIR) rtwizard-placeholder]
    file delete -force -- $directory
    file mkdir $directory
    rename ::brlcad::rtwizard ::rtwizard::xmin::native_dispatch
    proc ::brlcad::rtwizard {subcommand args} {
	switch -- $subcommand {
	    render {return $::rtwizard::xmin::mock_render_directory}
	    session {
		switch -- [lindex $args 0] {
		    poll {return $::rtwizard::xmin::mock_poll_result}
		    cancel - release {return}
		}
	    }
	}
	error "unexpected RtWizard request: $subcommand $args"
    }
    try {
	set ::rtwizard::xmin::mock_render_directory $directory
	set settings [dict create _w 37 _n 29 _bgcolor {12 34 56}]
	::RtWizard::RenderViewer::open A $settings 24 preview
	upvar #0 ::RtWizard::RenderViewer::state viewer
	::gui::test::require {
	    [image width $viewer(photo)] == 37 &&
	    [image height $viewer(photo)] == 29 &&
	    [$viewer(photo) get 0 0] eq {12 34 56}
	} "render viewer did not open with the target-sized background"

	set rendered [image create photo -width 37 -height 29]
	$rendered put #c86432 -to 0 0 37 29
	$rendered write [file join $directory frame-000001.png] -format png
	image delete $rendered
	after cancel $viewer(poll)
	set viewer(poll) {}
	set mock_poll_result {0 1 1}
	::RtWizard::RenderViewer::poll
	::gui::test::require {
	    $viewer(frame) == 1 && $viewer(ready) == 1 &&
	    [image width $viewer(source)] == 37 &&
	    [$viewer(photo) get 0 0] eq {200 100 50}
	} "single-frame render did not replace the background"
    } finally {
	if {[winfo exists .rtwizard_render_viewer]} {
	    set viewer(running) 0
	    ::RtWizard::RenderViewer::close
	}
	rename ::brlcad::rtwizard {}
	rename ::rtwizard::xmin::native_dispatch ::brlcad::rtwizard
	file delete -force -- $directory
	unset -nocomplain ::rtwizard::xmin::mock_render_directory \
	    ::rtwizard::xmin::mock_poll_result
    }
}

proc ::rtwizard::xmin::check_process_timeout {} {
    rename ::brlcad::rtwizard ::rtwizard::xmin::native_dispatch
    proc ::brlcad::rtwizard {subcommand type settings} {
	if {$subcommand ne "render"} {
	    error "expected render, got $subcommand"
	}
	return [dict get $settings _process_timeout]
    }
    set frame_dir $::RtWizard::wizard_state(frame_dir)
    try {
	set ::RtWizard::wizard_state(frame_dir) mock-synchronous-render
	set timeout [::RtWizard::render A {}]
	::gui::test::require {$timeout == 7} "render did not receive the CLI process timeout"
    } finally {
	set ::RtWizard::wizard_state(frame_dir) $frame_dir
	rename ::brlcad::rtwizard {}
	rename ::rtwizard::xmin::native_dispatch ::brlcad::rtwizard
    }
}

proc ::rtwizard::xmin::check_temp_cleanup {} {
    set channel [file tempfile temporary]
    close $channel
    file delete -- $temporary
    set root [file dirname $temporary]
    set dead [file join $root .rtwizard-2147483646-cleanup-dead]
    set live [file join $root .rtwizard-[pid]-cleanup-live]
    set worker [file join $root .rtwizard-2147483646-cleanup-worker]
    file mkdir $dead $live $worker
    set channel [open [file join $worker preview.worker] w]
    puts $channel [pid]
    close $channel
    try {
	lassign [::brlcad::rtwizard cleanup] removed active failed
	::gui::test::require {
	    ![file exists $dead] && [file isdirectory $live] && [file isdirectory $worker] &&
	    $removed >= 1 && $active >= 2 && $failed == 0
	} "temporary cleanup did not preserve active RtWizard owners: $removed $active $failed"
    } finally {
	file delete -force -- $dead $live $worker
    }
}

proc ::rtwizard::xmin::check_animation_settings {} {
    set preset $::RtWizard::wizard_state(animation_preset)
    set axis $::RtWizard::wizard_state(orbit_axis)
    set direction $::RtWizard::wizard_state(cut_direction)
    try {
	set ::RtWizard::wizard_state(animation_preset) orbit
	set ::RtWizard::wizard_state(orbit_axis) {0 1}
	::gui::test::require {
	    [catch {::RtWizard::animation_settings} error] &&
	    [string match {*exactly 3*} $error]
	} "an invalid orbit axis was accepted"

	foreach value {{0 0 1} {0,0,1} {0, 0, 1}} {
	    set ::RtWizard::wizard_state(animation_preset) cut
	    set ::RtWizard::wizard_state(cut_direction) $value
	    ::gui::test::require {
		![catch {::RtWizard::animation_settings}]
	    } "cut direction '$value' was rejected"
	}
    } finally {
	set ::RtWizard::wizard_state(animation_preset) $preset
	set ::RtWizard::wizard_state(orbit_axis) $axis
	set ::RtWizard::wizard_state(cut_direction) $direction
    }
}

proc ::rtwizard::xmin::compare_animation_cli {output motion} {
    set spec "$output.json"
    set channel [open "$output.gui.json" w]
    puts $channel [::RtWizard::animation_settings]
    close $channel
    switch -- $motion {
	cut {set options {"cut_direction": [1, 0, -1]}}
	orbit {set options {"orbit_angle": 90, "orbit_axis": [0, 1, 1]}}
	turntable {set options {"turntable_angle": 270, "turntable_axis": [1, 0, 1], "turntable_object": "arb8_quadrants.c"}}
    }
    set channel [open $spec w]
    puts $channel [format {{"preset": "%s", "timing": {"duration": 1.5, "frames": 3, "fps": 24}, "options": {%s}}} \
	$motion $options]
    close $channel
    set view [regsub -all {;} [$::mgedObj gedCmd get_eyemodel] {}]
    lassign [split [string trim $view] \n] size orientation eye
    set args [list [file join [bu_dir bin] rtwizard] --no-gui --benchmark \
	-i $::env(RTWIZARD_TEST_DATABASE) -c groundplane.r,arb8_quadrants.c -t A \
	-s [$::fbp getWidth] --viewsize [lindex $size 1] \
	--orientation [join [lrange $orientation 1 end] /] \
	--eye_pt [join [lrange $eye 1 end] /] \
	--perspective [$::mgedObj gedCmd perspective] \
	--ao-samples $::RtWizard::wizard_state(ao_samples) \
	--ao-radius $::RtWizard::wizard_state(ao_radius) \
	--animation-spec $spec -o "$output.cli.png"]
    exec {*}$args 2>@1
    foreach path [list $output "$output.cli.png"] {
	set channel [open $path rb]
	lappend images [read $channel]
	close $channel
    }
    ::gui::test::require {[lindex $images 0] eq [lindex $images 1]} \
	"GUI $motion settings rendered differently from their JSON specification"
}

proc ::rtwizard::xmin::wait_for_preview {condition message} {
    variable ready_retry_limit
    variable retry_delay_ms
    for {set i 0} {$i < $ready_retry_limit} {incr i} {
	update
	if {[uplevel 1 [list expr $condition]]} {return}
	after $retry_delay_ms
    }
    error $message
}

proc ::rtwizard::xmin::wait_for_save {} {
    variable ready_retry_limit
    variable retry_delay_ms
    for {set i 0} {$i < $ready_retry_limit} {incr i} {
	update
	if {![::brlcad::rtwizard session save_poll]} {return}
	after $retry_delay_ms
    }
    error "render viewer Save As did not finish"
}

proc ::rtwizard::xmin::exercise_animation_preview {title dimension output} {
    set win .rtwizard_render_viewer
    upvar #0 ::RtWizard::RenderViewer::state preview
    ::gui::test::invoke_menu_entry . {Render Preview}
    ::gui::test::require {[winfo exists $win]} "missing animation player for '$title'"
    wait_for_preview {!$preview(running)} "animation preview did not finish for '$title'"
    ::gui::test::require {
	$preview(status) eq "Preview ready (3 frames)" &&
	[image width $preview(photo)] == $dimension &&
	[image height $preview(photo)] == $dimension &&
	[$win.controls.save cget -state] eq "normal"
    } "unexpected '$title' animation preview: $preview(status)"

    set saved_output "$output.saved.gif"
    file delete -force -- $saved_output
    ::brlcad::rtwizard session save $saved_output
    wait_for_save
    ::gui::test::require {[file exists $saved_output]} \
	"Save As backend did not create an animation for '$title'"

    $win.controls.play invoke
    $win.frame set 1
    update idletasks
    set first [$preview(photo) data]
    $win.frame set 3
    update idletasks
    ::gui::test::require {$preview(frame) == 3 && $first ne [$preview(photo) data]} \
	"scrubbing did not display a different frame for '$title'"
    $win.controls.play invoke
    wait_for_preview {$preview(frame) != 3} "playback did not advance or loop for '$title'"
    set directory $preview(directory)
    $win.controls.close invoke
    ::gui::test::require {![winfo exists $win] && ![file exists $directory]} \
	"closing the '$title' animation preview did not clean up"
    ::gui::test::require {![file exists $output]} "preview published the final animation for '$title'"
}

proc ::rtwizard::xmin::run {} {
    variable ready_retries
    variable ready_retry_limit
    variable retry_delay_ms
    if {![info exists ::wizardInstance] || $::wizardInstance eq "" ||
	![info exists ::RtWizard::wizard_state(gui_ready)] ||
	!$::RtWizard::wizard_state(gui_ready) || ![winfo ismapped .]} {
	if {[incr ready_retries] > $ready_retry_limit} {
	    error "rtwizard did not finish constructing its GUI"
	}
	after $retry_delay_ms ::rtwizard::xmin::run_checked
	return
    }

    set expected_title "RtWizard - [file tail $::env(RTWIZARD_TEST_DATABASE)]"
    ::gui::test::require {[wm title .] eq $expected_title} \
	"unexpected rtwizard main-window title"

    check_process_timeout
    check_render_viewer
    check_temp_cleanup

    set widget_inventory [::gui::test::widget_inventory .]
    set menu_inventory [::gui::test::menu_inventory .]
    ::gui::test::write widget_inventory $widget_inventory
    ::gui::test::write menu_inventory $menu_inventory
    compare_manifest $menu_inventory

    foreach labels {
	{File {Write .rtwizardrc}}
	{Image {New Image...}}
	{Render Preview}
	{Render Full-Size}
	{Help Help...}
	{Help About...}
    } {
	::gui::test::require {
	    [::gui::test::find_menu_entry . $labels] ne ""
	} "missing rtwizard menu entry: [join $labels { > }]"
    }

    foreach {title pages expected_steps} {
	{Simple Full-Color Image} {fullColor} {{Configure Full-Color Elements}}
	{Simple Line Drawing} {lines} {{Configure Line-Drawing Elements}}
	{Highlighted Image} {highlighted} {{Configure Highlighted Elements}}
	{Mixed Full-Color and Edges} {fullColor lines} {
	    {Configure Full-Color Elements} {Configure Line-Drawing Elements}}
	{Ghost Image with Insert} {ghost fullColor} {
	    {Configure Ghost Elements} {Configure Full-Color Elements}}
	{Ghost Image with Insert and Lines} {ghost fullColor lines} {
	    {Configure Ghost Elements} {Configure Full-Color Elements}
	    {Configure Line-Drawing Elements}}
    } {
	::gui::test::invoke_menu_entry . [list Image $title]
	::gui::test::require {[$::exp getImageType] eq $title} \
	    "rtwizard did not select image type: $title"
	foreach page [concat {dbp fbp intro help exp} $pages] {
	    $::wizardInstance select $page
	    update
	}
	set expected_steps [concat $expected_steps \
	    {Greeting {Configure Rendering}}]
	set actual_steps [step_labels]
	::gui::test::require {
	    $actual_steps eq [lsort -dictionary $expected_steps]
	} "unexpected Steps menu for '$title': $actual_steps"
    }

    exercise_pane_resize

    exercise_framebuffer_controls
    check_animation_settings

    exercise_dialog {Help About...} "About RtWizard"

    set config_file $::env(RTWIZARD_RCFILE)
    exercise_dialog {File {Write .rtwizardrc}} ""
    ::gui::test::require {[file exists $config_file]} \
	"rtwizard did not create the requested configuration file"
    set channel [open $config_file r]
    set config [read $channel]
    close $channel
    foreach setting {wizard_width wizard_height gpane} {
	::gui::test::require {
	    [string first "set ::$setting " $config] >= 0
	} "rtwizard configuration omitted $setting"
    }

    set render_dimension 64
    foreach component {width height} {
	set control [$::fbp component $component]
	$control clear
	$control insert 0 $render_dimension
    }
    set ::RtWizard::wizard_state(make_animation) 0
    set animation [$::fbp component cutAnimation]
    set preset [$::fbp component animationPreset]
    set render [$::fbp component render]
    upvar #0 ::RtWizard::RenderViewer::state render_window
    set_framebuffer_entry cutSteps cut_steps 3
    set_framebuffer_entry animationFps animation_fps 24
    set_framebuffer_entry turntableObject turntable_object arb8_quadrants.c
    set rgb_bytes_per_pixel 3
    set expected_size [expr {$render_dimension * $render_dimension * $rgb_bytes_per_pixel}]
    set preview_dimension [expr {$render_dimension / 2}]
    ::gui::test::require {
	[info exists ::RtWizard::wizard_state(verbose)]
    } "RaytraceWizard did not initialize its optional verbose state"
    ::gui::test::require {
	[llength [info commands ::brlcad::rtwizard]] == 1 &&
	[llength [info commands ::rtwizard_render]] == 1 &&
	[llength [info commands ::rtwizard_fbserv_start]] == 1
    } "rtwizard did not register its canonical and compatibility commands"
    foreach {title basename} {
	{Simple Full-Color Image} full-color
	{Simple Line Drawing} line
	{Highlighted Image} highlighted
	{Mixed Full-Color and Edges} mixed
	{Ghost Image with Insert} ghost
	{Ghost Image with Insert and Lines} ghost-line
    } {
	::gui::test::invoke_menu_entry . [list Image $title]
	set render_file [file join $::env(GUI_TEST_DIR) rtwizard-$basename.pix]
	set old_output [open $render_file w]
	puts $old_output "previous image"
	close $old_output
	set_framebuffer_entry fileName output_filename $render_file
	$render invoke
	wait_for_preview {!$render_window(running)} \
	    "rtwizard '$title' still render did not finish"
	::gui::test::require {
	    [string match {Render complete*} $render_window(status)] &&
	    !$render_window(animated) &&
	    [image width $render_window(photo)] == $render_dimension &&
	    [image height $render_window(photo)] == $render_dimension &&
	    ![winfo ismapped .rtwizard_render_viewer.frame] &&
	    ![winfo ismapped .rtwizard_render_viewer.controls.play]
	} "rtwizard '$title' still render window is incorrect"
	::gui::test::require {[file exists $render_file]} \
	    "rtwizard '$title' render did not create its output file"
	::gui::test::require {[file size $render_file] == $expected_size} \
	    "rtwizard '$title' render has an unexpected byte count"
	::gui::test::require {
	    [$::wizardInstance component renderProgress cget -value] ==
	    [$::wizardInstance component renderProgress cget -maximum]
	} "rtwizard '$title' render did not complete its progress bar"
	::RtWizard::RenderViewer::close

	$animation invoke
	foreach motion {cut orbit turntable} {
	    [$preset cget -menu] invoke $motion
	    ::gui::test::require {$::RtWizard::wizard_state(animation_preset) eq $motion} \
		"animation menu did not select $motion"
	    set extension [expr {$basename eq "full-color" && $motion eq "cut" ? "gif" : "png"}]
	    set render_file [file join $::env(GUI_TEST_DIR) rtwizard-$basename-$motion.$extension]
	    set_framebuffer_entry fileName output_filename $render_file
	    exercise_animation_preview "$title / $motion" $preview_dimension $render_file
	    $render invoke
	    wait_for_preview {!$render_window(running)} \
		"rtwizard '$title' $motion full-size render did not finish"
	    ::gui::test::require {
		[string match {Render complete*} $render_window(status)]
	    } "rtwizard '$title' $motion full-size render did not report completion"
	    ::gui::test::require {
		[$::wizardInstance component renderProgress cget -value] ==
		[$::wizardInstance component renderProgress cget -maximum]
	    } "rtwizard '$title' $motion animation did not complete its progress bar"
	    set prefix [file join $::env(GUI_TEST_DIR) rtwizard-$basename-$motion-frame]
	    exec [file join [bu_dir bin] icv] anim extract $render_file $prefix
	    set files [lsort [glob -- "$prefix*.png"]]
	    ::gui::test::require {[llength $files] == 3} \
	        "rtwizard '$title' $motion did not render all three animation frames"
	    set channel [open [lindex $files 0] rb]
	    set first [read $channel]
	    close $channel
	    set channel [open [lindex $files end] rb]
	    set last [read $channel]
	    close $channel
	    ::gui::test::require {$first ne $last} "rtwizard '$title' $motion animation did not move"
	    if {$basename eq "full-color"} {
		compare_animation_cli $render_file $motion
	    }
	    ::RtWizard::RenderViewer::close
	}
	$animation invoke
    }

    set expected_preview_size [expr {
	$preview_dimension * $preview_dimension * $rgb_bytes_per_pixel
    }]
    set preview_file [file join $::env(GUI_TEST_DIR) rtwizard-preview.pix]
    set ::RtWizard::wizard_state(output_filename) $preview_file
    ::gui::test::invoke_menu_entry . {Render Preview}
    wait_for_preview {!$render_window(running)} "rtwizard still preview did not finish"
    ::gui::test::require {
	$render_window(status) eq "Preview ready" && !$render_window(animated) &&
	[image width $render_window(photo)] == $preview_dimension &&
	[image height $render_window(photo)] == $preview_dimension &&
	[file exists $preview_file] && [file size $preview_file] == $expected_preview_size
    } "rtwizard preview did not create the expected half-size image"
    ::RtWizard::RenderViewer::close

    $animation invoke
    set ::RtWizard::wizard_state(animation_preset) orbit
    set_framebuffer_entry cutSteps cut_steps 0
    set_framebuffer_entry animationDuration animation_duration 1
    set_framebuffer_entry animationFps animation_fps 2
    set automatic_output "$preview_file.animation.png"
    set_framebuffer_entry fileName output_filename $automatic_output
    exercise_animation_preview "automatic frame count" $preview_dimension $automatic_output
    set_framebuffer_entry animationFps animation_fps 24
    set_framebuffer_entry fileName output_filename ""
    set_framebuffer_entry cutSteps cut_steps 120
    set win .rtwizard_render_viewer
    upvar #0 ::RtWizard::RenderViewer::state preview
    ::gui::test::invoke_menu_entry . {Render Preview}
    wait_for_preview {$preview(ready) > 0} "no preview frame arrived before cancellation"
    ::gui::test::require {$preview(running)} "preview completed before cancellation could be exercised"
    $win.controls.cancel invoke
    wait_for_preview {!$preview(running)} "cancelled animation preview did not stop"
    ::gui::test::require {
	$preview(status) eq "Preview cancelled" && $preview(ready) < 120 &&
	[image width $preview(photo)] == $preview_dimension
    } "cancelling the preview did not stop rendering and retain completed frames"
    set directory $preview(directory)
    $win.controls.close invoke
    ::gui::test::require {![file exists $directory]} "cancelled preview left temporary frames"
    $animation invoke

    set ::RtWizard::wizard_state(output_filename) ""
    ::gui::test::invoke_menu_entry . {Render Preview}
    wait_for_preview {!$render_window(running)} "screen-only still preview did not finish"
    ::gui::test::require {
	$render_window(status) eq "Preview ready" && $render_window(output) eq "" &&
	[$win.controls.save cget -state] eq "normal"
    } "screen-only still preview did not remain available for Save As"
    ::RtWizard::RenderViewer::close

    $::wizardInstance select exp
    update
    finish 0 "PASS: rtwizard menus, controls, preview, and stills and animations for all six picture types"
}

proc ::rtwizard::xmin::run_checked {} {
    if {[catch {run} message options]} {
	puts stderr $message
	if {[dict exists $options -errorinfo]} {
	    puts stderr [dict get $options -errorinfo]
	}
	finish 1 "FAIL: rtwizard GUI regression"
    }
}

namespace eval ::RtWizard {}
set ::benchmark_mode -B
set ::env(RTWIZARD_RCFILE) [file join $::env(GUI_TEST_DIR) .rtwizardrc]
set ::RtWizard::wizard_state(dbFile) $::env(RTWIZARD_TEST_DATABASE)
foreach {role objects} {
    color {groundplane.r arb8_quadrants.c}
    ghost {arb8_axes.c}
    line {arb8_quadrants.c}
} {
    set ::RtWizard::wizard_state(${role}_objlist) $objects
}
set argv {}
set argc 0
::gui::test::capture_background_errors
after $::rtwizard::xmin::startup_delay_ms ::rtwizard::xmin::run_checked

# Local Variables:
# mode: Tcl
# tab-width: 8
# indent-tabs-mode: t
# End:
