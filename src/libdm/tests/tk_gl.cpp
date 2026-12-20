/*                       T K _ G L . C P P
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
/** @file tk_gl.cpp
 * Native Tk adapters retain platform windows and shared display lists.
 */
#include "common.h"
#include <cstring>
#include <string>
#include "tcl.h"
#include "tk.h"
#include "bu/app.h"
#include "bu/env.h"
#include "bu/exit.h"
#include "bu/file.h"
#include "bu/malloc.h"
#include "bu/str.h"
#include "bv.h"
#include "dm.h"
#include "framebuffer_contract.h"

static const int display_unavailable = 77;
/* Window managers enforce a minimum toplevel width: near 120 pixels for
 * decorated Windows toplevels, 72 under XQuartz on macOS. */
static const int default_image_size = 128;

static void
check(bool success, const char *message)
{
    if (!success)
	bu_exit(1, "%s\n", message);
}

static void
check_size(struct dm *dmp, int expected)
{
    const int width = dm_get_width(dmp);
    const int height = dm_get_height(dmp);
    if (width != expected || height != expected)
	bu_exit(1, "Requested %dx%d framebuffer, got %dx%d\n",
	    expected, expected, width, height);
}

static void
set_library_path(Tcl_Interp *interp, const char *variable, const char *env_variable, const char *directory)
{
    char library[MAXPATHLEN];
    bu_dir(library, sizeof(library), BU_DIR_LIB, directory, NULL);
    /* Bundled Tcl/Tk scripts move with the build tree.  System libraries
     * retain their own search paths when no bundled directory exists. */
    if (!bu_file_directory(library))
	return;
    check(Tcl_SetVar(interp, variable, library, TCL_GLOBAL_ONLY) != NULL,
	"Script library path setup failed");
    /* Aqua Tk creates a separate console interpreter when stdin is
     * /dev/null (as under ctest).  It only sees the environment. */
    bu_setenv(env_variable, library, 1);
}

static void
check_image(struct dm *dmp)
{
    unsigned char *image = NULL;
    check(dm_get_display_image(dmp, &image, 0, 1) == BRLCAD_OK && image, "Capture failed");
    bool green = false;
    const size_t pixels = (size_t)dm_get_pixel_width(dmp) * dm_get_pixel_height(dmp);
    for (size_t i = 0; i < pixels; ++i)
	green = green || (image[i * 4] == 0 && image[i * 4 + 1] == 255 && image[i * 4 + 2] == 0);
    bu_free(image, "Tk captured image");
    check(green, "Captured Tk drawing has no foreground pixels");
}

static void
render(struct dm *dmp, int list)
{
    const int frame_count = 2;
    for (int frame = 0; frame < frame_count; ++frame) {
	check(dm_draw_begin(dmp) == BRLCAD_OK, "Frame begin failed");
	check(dm_set_light(dmp, 0) == BRLCAD_OK, "Lighting setup failed");
	check(dm_hud_begin(dmp) == BRLCAD_OK, "HUD setup failed");
	check(dm_set_fg(dmp, 0, 255, 0, 0, 1.0) == BRLCAD_OK, "Foreground failed");
	if (list)
	    check(dm_draw_dlist(dmp, list) == BRLCAD_OK, "Shared display list failed");
	else
	    check(dm_draw_line_2d(dmp, -0.5, 0, 0.5, 0) == BRLCAD_OK, "Line drawing failed");
	check(dm_draw_string_2d(dmp, "Tk", -0.8, 0.5, 12, 0) == BRLCAD_OK, "Native text failed");
	check(dm_hud_end(dmp) == BRLCAD_OK, "HUD restoration failed");
	check(dm_draw_end(dmp) == BRLCAD_OK, "Frame presentation failed");
	check_image(dmp);
    }
}

/* Draw a line that only a widened depth range keeps visible. */
static void
render_deep(struct dm *dmp)
{
    point_t start = {-0.5, 0.0, 5.0};
    point_t end = {0.5, 0.0, 5.0};
    mat_t identity = MAT_INIT_IDN;
    check(dm_draw_begin(dmp) == BRLCAD_OK, "Deep frame begin failed");
    check(dm_set_light(dmp, 0) == BRLCAD_OK, "Deep lighting setup failed");
    check(dm_loadmatrix(dmp, identity, 0) == BRLCAD_OK, "Deep matrix setup failed");
    check(dm_set_fg(dmp, 0, 255, 0, 0, 1.0) == BRLCAD_OK, "Deep foreground failed");
    check(dm_draw_line_3d(dmp, start, end) == BRLCAD_OK, "Deep line drawing failed");
    check(dm_draw_end(dmp) == BRLCAD_OK, "Deep frame presentation failed");
    check_image(dmp);
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 2)
	return 1;
    const int image_size = default_image_size;
    bu_setenv("BRLCAD_NO_PLUGIN_SCAN", "1", 1);
    Tcl_FindExecutable(argv[0]);
    Tcl_Interp *interp = Tcl_CreateInterp();
    set_library_path(interp, "tcl_library", "TCL_LIBRARY", "tcl" TCL_VERSION);
    set_library_path(interp, "tk_library", "TK_LIBRARY", "tk" TK_VERSION);
    if (Tcl_Init(interp) != TCL_OK)
	bu_exit(1, "Tcl initialization failed: %s\n", Tcl_GetStringResult(interp));
    if (Tk_Init(interp) != TCL_OK) {
	bu_log("Tk display unavailable: %s\n", Tcl_GetStringResult(interp));
	Tcl_DeleteInterp(interp);
	return display_unavailable;
    }
#ifndef DM_TEST_STATIC_NATIVE
    check(dm_load_plugins() == BRLCAD_OK, "Backend discovery failed");
#endif
    struct bu_vls command = BU_VLS_INIT_ZERO;
    bu_vls_printf(&command,
	"proc test_init {path} {set ::initialized_path $path}; "
	"frame .host -width %d -height %d; pack propagate .host 0; pack .host; "
	"wm geometry . +%d+%d; update",
	image_size * 2, image_size, image_size * 3, image_size * 3);
    check(Tcl_Eval(interp, bu_vls_cstr(&command)) == TCL_OK, "Tk parent creation failed");
    bu_vls_free(&command);
    const std::string requested_size = std::to_string(image_size);
    if (BU_STR_EQUAL(argv[1], "tkswrast")) {
	struct bview failed_view;
	bv_init(&failed_view, NULL);
	const char *missing_parent_args[] = {
	    "attach", "-n", ".missing.child", "-t", "0",
	    "-s", requested_size.c_str()
	};
	struct dm *failed = dm_open(&failed_view, interp, argv[1],
	    sizeof(missing_parent_args) / sizeof(missing_parent_args[0]),
	    missing_parent_args);
	check(failed == NULL, "Backend accepted a missing Tk parent");
	bv_free(&failed_view);
    }
    struct bview first_view, second_view;
    bv_init(&first_view, NULL);
    bv_init(&second_view, NULL);
    const char *first_args[] = {"attach", "-n", ".first", "-s", requested_size.c_str(), "-i", "test_init"};
    struct dm *first = dm_open(&first_view, interp, argv[1], sizeof(first_args) / sizeof(first_args[0]), first_args);
    check(first != NULL, "Toplevel backend could not open");
    if (!BU_STR_EQUAL(argv[1], "tkswrast"))
	check(BU_STR_EQUAL(Tcl_GetVar(interp, "initialized_path", TCL_GLOBAL_ONLY), ".first"), "Tk initializer was not preserved");
    check(Tcl_Eval(interp, "raise .first; update") == TCL_OK, "Tk toplevel update failed");
    check(dm_configure_win(first, 1) == BRLCAD_OK, "Toplevel configure failed");
    check_size(first, image_size);
    render(first, 0);
    if (BU_STR_EQUAL(argv[1], "togl")) {
	/* A capture may fail while the window is off the screen, but it must
	 * not take the application down. */
	unsigned char *image = NULL;
	check(Tcl_Eval(interp, "set home [wm geometry .first]; wm geometry .first +20000+20000; update") == TCL_OK, "Moving off screen failed");
	if (dm_get_display_image(first, &image, 0, 1) == BRLCAD_OK && image)
	    bu_free(image, "Tk captured image");
	check(Tcl_Eval(interp, "wm geometry .first $home; raise .first; update") == TCL_OK, "Moving back on screen failed");
	render(first, 0);
    }
    const char *second_args[] = {"attach", "-n", ".host.second", "-t", "0", "-s", requested_size.c_str()};
    struct dm *second = dm_open(&second_view, interp, argv[1], sizeof(second_args) / sizeof(second_args[0]), second_args);
    check(second != NULL, "Embedded backend could not open");
    check(Tcl_Eval(interp, "pack .host.second -fill both -expand 1; raise .; update") == TCL_OK, "Embedded layout failed");
    check(dm_configure_win(second, 1) == BRLCAD_OK, "Embedded configure failed");
    render(second, 0);
    struct fb *framebuffer = dm_get_fb(second);
    check(framebuffer != NULL, "Embedded framebuffer could not attach");
    exercise_framebuffer_contract(framebuffer, dm_get_pixel_width(second), dm_get_pixel_height(second));
    exercise_framebuffer_resize_contract(framebuffer, dm_get_pixel_width(second), dm_get_pixel_height(second));
    bu_vls_printf(&command, ".host configure -width %d -height %d; update", image_size * 3, image_size * 2);
    check(Tcl_Eval(interp, bu_vls_cstr(&command)) == TCL_OK, "Embedded resize failed");
    bu_vls_free(&command);
    check(dm_configure_win(second, 1) == BRLCAD_OK, "Resized drawable configure failed");
    check(dm_get_width(second) == image_size * 3 && dm_get_height(second) == image_size * 2,
	"Embedded drawable did not follow its parent size");
    check(fb_getwidth(framebuffer) == dm_get_pixel_width(second) && fb_getheight(framebuffer) == dm_get_pixel_height(second),
	"Attached framebuffer did not follow drawable resize");
    render(second, 0);
    exercise_screenshot_contract(second);

    if (!BU_STR_EQUAL(argv[1], "tkswrast")) {
	check(dm_make_current(first) == BRLCAD_OK, "Source context activation failed");
	const int list = dm_gen_dlists(first, 1);
	check(list > 0 && dm_begin_dlist(first, list) == BRLCAD_OK, "Display list creation failed");
	check(dm_draw_line_2d(first, -0.5, 0, 0.5, 0) == BRLCAD_OK, "Display list geometry failed");
	check(dm_end_dlist(first) == BRLCAD_OK, "Display list completion failed");
	/* Togl keeps the depth range when its context is replaced. */
	const bool keeps_bounds = BU_STR_EQUAL(argv[1], "togl");
	fastf_t bounds[6] = {-10.0, 10.0, -10.0, 10.0, -10.0, 10.0};
	if (keeps_bounds) {
	    check(dm_make_current(second) == BRLCAD_OK, "Destination context activation failed");
	    check(dm_set_win_bounds(second, bounds) == BRLCAD_OK, "Depth range setup failed");
	    render_deep(second);
	}
	check(dm_share_dlist(first, second) == BRLCAD_OK, "Context sharing failed");
	if (keeps_bounds)
	    render_deep(second);
	render(second, list);
	check(dm_close(first) == BRLCAD_OK, "Source context close failed");
	first = NULL;
	render(second, list);
	check(dm_free_dlists(second, list, 1) == BRLCAD_OK, "Shared display list cleanup failed");
	check(dm_share_dlist(second, NULL) == BRLCAD_OK, "Context unsharing failed");
	if (keeps_bounds)
	    render_deep(second);
	render(second, 0);
    }
    if (first)
	check(dm_close(first) == BRLCAD_OK, "Toplevel close failed");
    check(dm_close(second) == BRLCAD_OK, "Embedded close failed");
    check(Tcl_Eval(interp, "winfo exists .host") == TCL_OK && BU_STR_EQUAL(Tcl_GetStringResult(interp), "1"),
	"Backend destroyed its parent window");
    bv_free(&first_view);
    bv_free(&second_view);
    Tcl_DeleteInterp(interp);
    return 0;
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
