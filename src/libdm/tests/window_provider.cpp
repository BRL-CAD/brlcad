/*                       W I N D O W _ P R O V I D E R . C P P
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
/** @file window_provider.cpp
 * Provider lifetime and reentrancy do not require a GUI toolkit.
 */
#include "common.h"
#include "bu/app.h"
#include "bu/env.h"
#include "bu/exit.h"
#include "bu/log.h"
#include "dm.h"
#include "dm/fb_window.h"
#include "../include/fb_window.h"

static void
check(bool success, const char *message)
{
    if (!success)
	bu_exit(1, "%s\n", message);
}

struct fixture {
    int created = 0;
    int updated = 0;
    int polled = 0;
    int waited = 0;
    int destroyed = 0;
    bool fail = false;
    bool fail_wait = false;
    struct dm *display = NULL;
};

static int
create_window(void *data, struct fb *UNUSED(fbp), int UNUSED(width), int UNUSED(height),
    void **window, struct dm **display)
{
    auto *state = static_cast<fixture *>(data);
    ++state->created;
    *window = state;
    check(fb_unregister_window_provider("test") == BRLCAD_ERROR,
	"Provider was removed during its create callback");
    struct bu_vls names = BU_VLS_INIT_ZERO;
    dm_list_types(&names, " ");
    bu_vls_free(&names);
    if (state->fail)
	return BRLCAD_ERROR;
    state->display = dm_open(NULL, NULL, "nu", 0, NULL);
    *display = state->display;
    return state->display ? BRLCAD_OK : BRLCAD_ERROR;
}

static void update_window(void *data) { ++static_cast<fixture *>(data)->updated; }
static int poll_window(void *data) { ++static_cast<fixture *>(data)->polled; return 0; }
static int wait_window(void *data)
{
    auto *state = static_cast<fixture *>(data);
    ++state->waited;
    return state->fail_wait ? BRLCAD_ERROR : BRLCAD_OK;
}
static void
destroy_window(void *data)
{
    auto *state = static_cast<fixture *>(data);
    ++state->destroyed;
    if (state->display) {
	dm_close(state->display);
	state->display = NULL;
    }
}

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    bu_setenv("BRLCAD_NO_PLUGIN_SCAN", "1", 1);
    fixture state;
    struct fb_window_provider provider = {
	FB_WINDOW_API_VERSION, &state, create_window, update_window,
	poll_window, wait_window, destroy_window
    };
    struct fb *fbp = fb_raw("mem");
    check(fbp != NULL, "Memory framebuffer unavailable");
    check(!fb_window_open("test", fbp, 1, 1), "Missing provider unexpectedly opened a window");
    auto invalid = provider;
    invalid.api_version = 0;
    check(fb_register_window_provider("test", &invalid) == BRLCAD_ERROR, "Invalid API accepted");
    invalid = provider;
    invalid.create = NULL;
    check(fb_register_window_provider("test", &invalid) == BRLCAD_ERROR, "Missing factory accepted");
    check(fb_register_window_provider("TEST", &provider) == BRLCAD_OK, "Registration failed");
    check(fb_register_window_provider("test", &provider) == BRLCAD_OK, "Repeated registration failed");
    auto *window = fb_window_open("test", fbp, 1, 1);
    check(window && fb_window_dm(window) == state.display, "Factory result was lost");
    fixture other;
    auto replacement = provider;
    replacement.data = &other;
    check(fb_register_window_provider("test", &replacement) == BRLCAD_ERROR, "Live provider replaced");
    check(fb_unregister_window_provider("test") == BRLCAD_ERROR, "Live provider unregistered");
    fb_window_update(window);
    check(fb_window_poll(window) == 0, "Polling failed");
    state.fail_wait = true;
    check(fb_window_close(window) == BRLCAD_ERROR, "Wait failure was ignored");
    check(state.destroyed == 0, "Failed wait destroyed a live window");
    state.fail_wait = false;
    check(fb_window_close(window) == BRLCAD_OK, "Closing failed");
    check(state.created == 1 && state.updated == 1 && state.polled == 1 &&
	state.waited == 2 && state.destroyed == 1, "Lifecycle callbacks were not balanced");
    state.fail = true;
    check(!fb_window_open("test", fbp, 1, 1), "Failed creation succeeded");
    check(state.destroyed == 2 && state.waited == 2, "Partial creation was not destroyed directly");
    check(fb_unregister_window_provider("test") == BRLCAD_OK, "Failed creation retained the provider");
    fb_put(fbp);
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
