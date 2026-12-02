#                    R E N D E R V I E W E R . T C L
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

namespace eval ::RtWizard::RenderViewer {
    variable window .rtwizard_render_viewer
    variable state
    variable poll_ms 75

    proc display_divisor {width height} {
	set max_width [expr {min(960, max(1, round(0.75 * [winfo screenwidth .])))}]
	set max_height [expr {min(720, max(1, round(0.65 * [winfo screenheight .])))}]
	return [expr {max(1, int(ceil(double($width) / $max_width)),
	    int(ceil(double($height) / $max_height)))}]
    }

    proc open {type settings fps {mode preview}} {
	variable window
	variable state

	if {[winfo exists $window]} {
	    if {$state(closing)} {return}
	    if {$state(running)} {
		raise $window
		return
	    }
	    close
	}

	set animated [dict exists $settings _animation_json]
	if {$animated && $fps <= 0} {error "Animation frame rate must be positive."}
	set directory [::brlcad::rtwizard render $type $settings $mode]
	set output [expr {[dict exists $settings _output_file] ? [dict get $settings _output_file] : ""}]
	set width [dict get $settings _w]
	set height [dict get $settings _n]
	set divisor [display_divisor $width $height]
	set display_width [expr {int(ceil(double($width) / $divisor))}]
	set display_height [expr {int(ceil(double($height) / $divisor))}]
	lassign [dict get $settings _bgcolor] red green blue
	set background [format "#%02x%02x%02x" $red $green $blue]
	set photo [image create photo -width $display_width -height $display_height]
	$photo put $background -to 0 0 $display_width $display_height
	array set state [list directory $directory photo $photo source [image create photo] \
		frame 0 ready 0 running 1 playing 1 cancelled 0 closing 0 failureShown 0 saving 0 \
		mode $mode animated $animated output $output \
		tick {} poll {} savePoll {} interval [expr {max(1, round(1000.0 / $fps))}] \
		status [expr {$mode eq "render" ? "Planning full-size render..." : "Planning preview..."}]]
	toplevel $window
	wm title $window [expr {$mode eq "render" ? "RtWizard Render" : "RtWizard Preview"}]
	wm protocol $window WM_DELETE_WINDOW [namespace code close]

	ttk::label $window.image -image $state(photo) -anchor center
	ttk::label $window.status -textvariable [namespace current]::state(status) -wraplength 360
	scale $window.frame -from 1 -to 1 -orient horizontal -length 240 -showvalue 0 \
		-variable [namespace current]::state(frame) -command [namespace code show_frame] -state disabled
	bind $window.frame <ButtonPress-1> [namespace code {play 0}]
	ttk::frame $window.controls
	ttk::button $window.controls.play -text Pause -state disabled -command [namespace code toggle_play]
	ttk::button $window.controls.save -text "Save As..." -state disabled -command [namespace code save_as]
	ttk::button $window.controls.cancel -text Cancel -command [namespace code cancel]
	ttk::button $window.controls.close -text Close -command [namespace code close]
	if {$animated} {pack $window.controls.play -side left -padx 4}
	pack $window.controls.save $window.controls.cancel $window.controls.close -side left -padx 4
	pack $window.image -fill both -expand true -padx 8 -pady 8
	if {$animated} {pack $window.frame -fill x -padx 8 -pady 4}
	pack $window.status $window.controls -fill x -padx 8 -pady 4
	if {$mode eq "render"} {
	    $::wizardInstance renderProgress 0 0 $state(status) true
	}
	poll
    }

    proc show_frame {number} {
	variable window
	variable state
	set number [expr {int($number)}]
	if {$number < 1 || $number > $state(ready)} {return}
	$state(source) configure -file [file join $state(directory) [format "frame-%06d.png" $number]]
	set divisor [display_divisor [image width $state(source)] [image height $state(source)]]
	$state(photo) blank
	$state(photo) copy $state(source) -subsample $divisor $divisor
	set state(frame) $number
    }

    proc tick {} {
	variable state
	set state(tick) {}
	if {!$state(playing)} {return}
	if {$state(frame) < $state(ready)} {
	    show_frame [expr {$state(frame) + 1}]
	} elseif {!$state(running) && $state(ready) > 1} {
	    show_frame 1
	}
	set state(tick) [after $state(interval) [namespace code tick]]
    }

    proc play {playing} {
	variable window
	variable state
	set state(playing) $playing
	after cancel $state(tick)
	set state(tick) {}
	$window.controls.play configure -text [expr {$playing ? "Pause" : "Play"}]
	if {$playing} {tick}
    }

    proc toggle_play {} {
	variable state
	play [expr {!$state(playing)}]
    }

    proc set_save_idle {} {
	variable window
	$window.controls.save configure -state normal
	$window.controls.cancel configure -text Cancel -command [namespace code cancel] -state disabled
	$window.controls.close configure -state normal
    }

    proc save_as {} {
	variable window
	variable state
	variable poll_ms
	if {$state(animated)} {
	    set title "Save Animation As"
	    set extension .gif
	    set types {{{GIF Animation} {.gif}} {{Animated PNG} {.apng .png}} \
		{{MJPEG Animation} {.mjpg .avi}} {{All Files} *}}
	} else {
	    set title "Save Image As"
	    set extension .png
	    set types {{{PNG Image} {.png}} {{JPEG Image} {.jpg .jpeg}} \
		{{GIF Image} {.gif}} {{PIX Image} {.pix}} {{PPM Image} {.ppm}} {{All Files} *}}
	}
	set filename [tk_getSaveFile -parent $window -title $title \
		-defaultextension $extension -filetypes $types]
	if {$filename eq ""} {return}
	set extension [string tolower [file extension $filename]]
	if {$extension in {.gif .mjpg .avi .jpg .jpeg}} {
	    set format [expr {$extension in {.jpg .jpeg} ? "JPEG" :
		($extension eq ".gif" ? "GIF" : "MJPEG")}]
	    if {[tk_messageBox -parent $window -type okcancel -icon warning \
		    -title "Lossy Output Format" \
		    -message "$format output is lossy. Continue saving?"] ne "ok"} {return}
	}
	set noun [expr {$state(animated) ? "Animation" : "Image"}]
	set state(status) "Saving [string tolower $noun]..."
	set state(saving) 1
	set state(saveOutput) $filename
	set state(saveNoun) $noun
	$window.controls.save configure -state disabled
	$window.controls.cancel configure -text Cancel -command [namespace code cancel_save] -state normal
	$window.controls.close configure -state disabled
	update idletasks
	if {[catch {::brlcad::rtwizard session save $filename} message]} {
	    set state(saving) 0
	    set state(status) [string trim $message]
	    tk_messageBox -parent $window -type ok -icon error -title "Save $noun Failed" -message $state(status)
	    set_save_idle
	    return
	}
	set state(savePoll) [after $poll_ms [namespace code poll_save]]
    }

    proc cancel_save {} {
	variable window
	variable state
	if {!$state(saving)} {return}
	if {[catch {::brlcad::rtwizard session save_cancel} message]} {
	    set state(status) [string trim $message]
	    return
	}
	set state(status) "Cancelling save..."
	$window.controls.cancel configure -text "Cancelling..." -state disabled
    }

    proc poll_save {} {
	variable window
	variable state
	variable poll_ms
	set state(savePoll) {}
	if {[catch {::brlcad::rtwizard session save_poll} result]} {
	    set state(saving) 0
	    set state(status) [string trim $result]
	    if {$state(status) eq "save cancelled"} {
		set state(status) "Save cancelled"
	    } else {
		tk_messageBox -parent $window -type ok -icon error \
		    -title "Save $state(saveNoun) Failed" -message $state(status)
	    }
	} elseif {$result} {
	    set state(savePoll) [after $poll_ms [namespace code poll_save]]
	    return
	} else {
	    set state(saving) 0
	    set state(output) $state(saveOutput)
	    set state(status) "$state(saveNoun) saved: $state(saveOutput)"
	}
	set_save_idle
    }

    proc cancel {} {
	variable window
	variable state
	if {!$state(running) || $state(cancelled)} {return}
	::brlcad::rtwizard session cancel
	set state(cancelled) 1
	set state(status) "Cancelling..."
	play 0
	$window.controls.cancel configure -state disabled
    }

    proc close {} {
	variable window
	variable state
	if {$state(saving)} {return}
	if {$state(running)} {
	    cancel
	    set state(closing) 1
	    wm withdraw $window
	    return
	}
	if {$state(poll) ne ""} {
	    after cancel $state(poll)
	    set state(poll) {}
	}
	if {$state(savePoll) ne ""} {
	    after cancel $state(savePoll)
	    set state(savePoll) {}
	}
	play 0
	::brlcad::rtwizard session release
	image delete $state(photo)
	image delete $state(source)
	destroy $window
    }

    proc poll {} {
	variable window
	variable state
	variable poll_ms
	set state(poll) {}
	if {[catch {::brlcad::rtwizard session poll} result]} {
	    set state(running) 0
	    set state(status) [string trim $result]
	    if {$state(mode) eq "render"} {
		$::wizardInstance renderProgress 0 0 "Render failed"
	    }
	    if {!$state(closing) && !$state(failureShown)} {
		set state(failureShown) 1
		tk_messageBox -parent $window -type ok -icon error \
		    -title "RtWizard Render Failed" -message $state(status)
	    }
	} else {
	    lassign $result state(running) ready total
	    if {$ready > $state(ready)} {
		set state(ready) $ready
		$window.frame configure -to $ready
		if {[image width $state(source)] == 0} {show_frame 1}
		if {$ready > 1} {
		    $window.frame configure -state normal
		    $window.controls.play configure -state normal
		    if {$state(playing) && $state(tick) eq ""} {play 1}
		}
	    }
	    if {$state(cancelled)} {
		if {!$state(running)} {
		    set state(status) [expr {$state(mode) eq "render" ? "Render cancelled" : "Preview cancelled"}]
		    if {$state(mode) eq "render"} {
			$::wizardInstance renderProgress 0 0 "Render cancelled"
		    }
		}
	    } elseif {$state(running)} {
		if {$total > 0} {
		    if {$state(animated)} {
			set state(status) [expr {$ready == $total && $state(mode) eq "render" ?
			    "Encoding animation..." : "Rendering frames ($ready of $total)"}]
		    } else {
			set state(status) "Rendering image..."
		    }
		    if {$state(mode) eq "render"} {
			if {$state(animated) && $ready == $total} {
			    $::wizardInstance renderProgress 0 0 $state(status) true
			} else {
			    $::wizardInstance renderProgress $ready $total $state(status)
			}
		    }
		} elseif {$state(mode) eq "render"} {
		    $::wizardInstance renderProgress 0 0 $state(status) true
		}
	    } else {
		if {$state(mode) eq "render"} {
		    set state(status) [expr {$state(animated) ?
			"Render complete ($total frames)" : "Render complete"}]
		    if {$state(output) ne ""} {append state(status) ": $state(output)"}
		    $::wizardInstance renderProgress $total $total "Render complete"
		} else {
		    set state(status) [expr {$state(animated) ?
			"Preview ready ($total frames)" : "Preview ready"}]
		}
	    }
	}
	if {$state(running)} {
	    set state(poll) [after $poll_ms [namespace code poll]]
	} elseif {$state(closing)} {
	    close
	} else {
	    $window.controls.cancel configure -state disabled
	    if {!$state(cancelled) && $state(ready) == $total && $total > 0} {
		$window.controls.save configure -state normal
	    }
	}
    }
}

# Local Variables:
# mode: Tcl
# tab-width: 8
# c-basic-offset: 4
# tcl-indent-level: 4
# indent-tabs-mode: t
# End:
# ex: shiftwidth=4 tabstop=8
