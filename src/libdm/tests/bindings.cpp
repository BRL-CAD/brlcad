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

#include <stdexcept>

#include "bu/app.h"
#include "bu/binding.h"
#include "bu/log.h"
#include "dm.h"

namespace {

enum action_id { RIGHT_VIEW, REAR_VIEW, ROTATE_VIEW, TRANSLATE_VIEW, SCALE_VIEW, ADJUST_VIEW, ACTIVATE_VIEW, CENTER_VIEW, OTHER_TARGET };

static void
check(bool condition, const char *message)
{
    if (!condition)
	throw std::runtime_error(message);
}

static int
capture(const struct bu_binding_event *, const void *action, void *target)
{
    *static_cast<action_id *>(target) = *static_cast<const action_id *>(action);
    return 1;
}

static void
run()
{
    auto *bindings = dm_binding_set();
    check(bindings != nullptr && bindings == dm_binding_set(), "default configuration was not initialized once");
    action_id right = RIGHT_VIEW, rear = REAR_VIEW, rotate = ROTATE_VIEW, translate = TRANSLATE_VIEW;
    action_id scale = SCALE_VIEW, adjust = ADJUST_VIEW, activate = ACTIVATE_VIEW, center = CENTER_VIEW, other = OTHER_TARGET;
    const struct bu_binding_action actions[] = {
	{"view_right", capture, &right}, {"view_rear", capture, &rear},
	{"view_rotate", capture, &rotate}, {"view_translate", capture, &translate},
	{"view_scale", capture, &scale}, {"view_adjust", capture, &adjust},
	{"view_activate", capture, &activate}, {"view_center_at", capture, &center},
	{nullptr, nullptr, nullptr}
    };
    const struct bu_binding_action other_actions[] = {
	{"view_right", capture, &other}, {nullptr, nullptr, nullptr}
    };
    action_id selected = OTHER_TARGET;
    struct bu_binding_event event = BU_BINDING_EVENT_INIT;
    event.type = BU_BINDING_KEY_PRESS;
    event.key = "R";
    event.modifiers = BU_BINDING_MOD_SHIFT;
    check(bu_binding_process_event(bindings, "dm", &event, actions, &selected) == 1 && selected == REAR_VIEW,
	"installed Shift+R default is shadowed");
    event.modifiers = BU_BINDING_MOD_NONE;
    check(bu_binding_process_event(bindings, "dm", &event, actions, &selected) == 1 && selected == RIGHT_VIEW,
	"installed R default failed");
    check(bu_binding_process_event(bindings, "dm", &event, other_actions, &selected) == 1 && selected == OTHER_TARGET,
	"receiving target did not select its own handler");
    event.type = BU_BINDING_MOUSE_MOVE;
    event.key = nullptr;
    event.button = BU_BINDING_BUTTON_LEFT;
    const struct { unsigned int modifiers; action_id expected; } drags[] = {
	{BU_BINDING_MOD_NONE, ADJUST_VIEW}, {BU_BINDING_MOD_CONTROL, ROTATE_VIEW},
	{BU_BINDING_MOD_SHIFT, TRANSLATE_VIEW}, {BU_BINDING_MOD_CONTROL | BU_BINDING_MOD_SHIFT, SCALE_VIEW}
    };
    for (const auto &drag : drags) {
	event.modifiers = drag.modifiers;
	check(bu_binding_process_event(bindings, "dm", &event, actions, &selected) == 1 && selected == drag.expected,
	    "installed drag bindings or catalog failed");
    }
    event.type = BU_BINDING_MOUSE_RELEASE;
    event.modifiers = BU_BINDING_MOD_NONE;
    check(bu_binding_process_event(bindings, "dm", &event, actions, &selected) == 1 && selected == ACTIVATE_VIEW,
	"catalog rejected the release action");
    // Rebinding the gesture must preserve the operation, independent of button.
    const char *override_document = R"({"contexts":{"dm":{"bindings":[{"match":{"type":"mouse-release","button":0},"action":"view_center_at"}]}}})";
    check(bu_binding_load_str(bindings, override_document, BU_BINDING_USER) == 0, "custom binding was rejected");
    struct fb *framebuffer = fb_open("/dev/null", 16, 16);
    check(framebuffer != nullptr, "null framebuffer did not open");
    fb_close(framebuffer);
    check(bindings == dm_binding_set() &&
	bu_binding_process_event(bindings, "dm", &event, actions, &selected) == 1 && selected == CENTER_VIEW,
	"opening another target reset custom bindings");
}

} // namespace

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    try {
	run();
	return 0;
    } catch (const std::exception &error) {
	bu_log("display binding regression: %s\n", error.what());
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
