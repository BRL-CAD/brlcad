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
#include "bu/log.h"
#include "bu/str.h"
#include "../include/bindings_x11.h"

static void check(bool valid, const char *message) { if (!valid) throw std::runtime_error(message); }

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);
    Display *display = XOpenDisplay(nullptr);
    if (!display)
	return 77;
    Window window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 64, 64, 0, 0, 0);
    XSelectInput(display, window, KeyPressMask | ButtonPressMask | ButtonReleaseMask);
    XMapWindow(display, window);
    XSync(display, False);
    int result = 0;
    try {
	XEvent sent = {};
	sent.xkey.type = KeyPress;
	sent.xkey.display = display;
	sent.xkey.window = window;
	sent.xkey.root = DefaultRootWindow(display);
	sent.xkey.same_screen = True;
	int first_code, last_code, symbols_per_code;
	XDisplayKeycodes(display, &first_code, &last_code);
	KeySym *mapping = XGetKeyboardMapping(display, (KeyCode)first_code, last_code - first_code + 1, &symbols_per_code);
	check(mapping != nullptr, "could not read the active keyboard layout");
	KeySym expected_symbol = NoSymbol;
	for (int code = first_code; code <= last_code && expected_symbol == NoSymbol; ++code) {
	    if (symbols_per_code < 2)
		break;
	    KeySym base = mapping[(code - first_code) * symbols_per_code];
	    KeySym shifted = mapping[(code - first_code) * symbols_per_code + 1];
	    if (base >= XK_space && base <= XK_asciitilde && shifted >= XK_space && shifted <= XK_asciitilde &&
		base != shifted && !(base >= XK_a && base <= XK_z)) {
		sent.xkey.keycode = (unsigned int)code;
		expected_symbol = shifted;
	    }
	}
	XFree(mapping);
	check(expected_symbol != NoSymbol, "keyboard layout has no shifted printable key");
	sent.xkey.state = ShiftMask;
	check(XSendEvent(display, window, False, KeyPressMask, &sent) != 0, "could not send native key event");
	XSync(display, False);
	XEvent received;
	check(XCheckWindowEvent(display, window, KeyPressMask, &received) != 0, "native key event was not received");
	char key[BU_BINDING_KEY_CAPACITY];
	char expected[BU_BINDING_KEY_CAPACITY];
	check(bu_binding_key_utf8((unsigned int)expected_symbol, expected) &&
	    BU_STR_EQUAL(dm_x11_event_key(&received.xkey, key), expected),
	    "Shift did not resolve the active keyboard layout");
	check(BU_STR_EQUAL(dm_x11_key(XK_Left, key), "ArrowLeft"), "special key was not canonicalized");
	check(BU_STR_EQUAL(dm_x11_key(0x0101f600, key), "\xf0\x9f\x98\x80"), "Unicode keysym was not encoded");
	check(dm_x11_modifiers(ShiftMask | ControlMask) == (BU_BINDING_MOD_SHIFT | BU_BINDING_MOD_CONTROL),
	    "modifiers were not normalized");
	struct bu_binding_event input = BU_BINDING_EVENT_INIT;
	input.type = BU_BINDING_MOUSE_PRESS;
	check(dm_x11_button_event(Button4, &input) && input.type == BU_BINDING_MOUSE_WHEEL && input.wheel > 0,
	    "wheel up was interpreted as a mouse button");
	input.type = BU_BINDING_MOUSE_RELEASE;
	check(!dm_x11_button_event(Button4, &input), "wheel release generated a second step");
	input.type = BU_BINDING_MOUSE_PRESS;
	check(dm_x11_button_event(Button5, &input) && input.wheel < 0, "wheel down did not reverse direction");
	input.type = BU_BINDING_MOUSE_PRESS;
	check(dm_x11_button_event(8, &input) && input.button == BU_BINDING_BUTTON_BACK, "back button mapping failed");
    } catch (const std::exception &error) {
	bu_log("X11 binding regression: %s\n", error.what());
	result = 1;
    }
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    return result;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
