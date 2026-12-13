/*                    B I N D I N G S _ X 1 1 . H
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
/** @file bindings_x11.h
 * Shared translation for X11 framebuffer input adapters.
 */
#ifndef DM_BINDINGS_X11_H
#define DM_BINDINGS_X11_H

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include "bu/binding.h"

static unsigned int
dm_x11_modifiers(unsigned int state)
{
    return ((state & ShiftMask) ? BU_BINDING_MOD_SHIFT : 0) |
	((state & ControlMask) ? BU_BINDING_MOD_CONTROL : 0) |
	((state & Mod1Mask) ? BU_BINDING_MOD_ALT : 0) |
	((state & Mod4Mask) ? BU_BINDING_MOD_META : 0);
}

static const char *
dm_x11_key(KeySym symbol, char printable[BU_BINDING_KEY_CAPACITY])
{
    switch (symbol) {
	case XK_Return: case XK_KP_Enter: return "Enter";
	case XK_Escape: return "Escape";
	case XK_Left: return "ArrowLeft";
	case XK_Right: return "ArrowRight";
	case XK_Up: return "ArrowUp";
	case XK_Down: return "ArrowDown";
	case XK_BackSpace: return "Backspace";
	case XK_Delete: return "Delete";
	case XK_Tab: return "Tab";
	case XK_Home: return "Home";
	case XK_End: return "End";
	case XK_Prior: return "PageUp";
	case XK_Next: return "PageDown";
	default: break;
    }
    /* Latin-1 keysyms directly encode their Unicode scalar value. */
    if (symbol >= XK_space && symbol <= XK_ydiaeresis)
	return bu_binding_key_utf8((unsigned int)symbol, printable) ? printable : NULL;
    const KeySym unicode_keysym_tag = 0x01000000;
    if ((symbol & 0xff000000) == unicode_keysym_tag)
	return bu_binding_key_utf8((unsigned int)(symbol & ~unicode_keysym_tag), printable) ? printable : NULL;
    return XKeysymToString(symbol);
}

static const char *
dm_x11_event_key(XKeyEvent *event, char printable[BU_BINDING_KEY_CAPACITY])
{
    KeySym symbol = NoSymbol;
    char ignored;
    /* XLookupString resolves the active layout and Shift/CapsLock state.
     * Only its keysym is used, avoiding locale-dependent byte encoding. */
    (void)XLookupString(event, &ignored, sizeof(ignored), &symbol, NULL);
    return dm_x11_key(symbol, printable);
}

static int
dm_x11_button_event(unsigned int button, struct bu_binding_event *event)
{
    enum { X_WHEEL_UP = 4, X_WHEEL_DOWN = 5, X_BUTTON_BACK = 8, X_BUTTON_FORWARD = 9 };
    if (button == X_WHEEL_UP || button == X_WHEEL_DOWN) {
	if (event->type != BU_BINDING_MOUSE_PRESS)
	    return 0;
	event->type = BU_BINDING_MOUSE_WHEEL;
	event->wheel = button == X_WHEEL_UP ? 1.0 : -1.0;
	event->button = BU_BINDING_NO_BUTTON;
	return 1;
    }
    switch (button) {
	case Button1: event->button = BU_BINDING_BUTTON_LEFT; break;
	case Button2: event->button = BU_BINDING_BUTTON_MIDDLE; break;
	case Button3: event->button = BU_BINDING_BUTTON_RIGHT; break;
	case X_BUTTON_BACK: event->button = BU_BINDING_BUTTON_BACK; break;
	case X_BUTTON_FORWARD: event->button = BU_BINDING_BUTTON_FORWARD; break;
	default: return 0;
    }
    return 1;
}

#endif /* DM_BINDINGS_X11_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
