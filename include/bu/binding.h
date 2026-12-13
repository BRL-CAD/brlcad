/*                        B I N D I N G . H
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

/** @file bu/binding.h
 * Toolkit-independent input matching.  JSON is used only for configuration.
 */
#ifndef BU_BINDING_H
#define BU_BINDING_H

#include <stddef.h>
#include "bu/defines.h"

__BEGIN_DECLS

enum { BU_BINDING_KEY_CAPACITY = 5 };
/** Encode a printable Unicode scalar as a key, normalizing ASCII letters to
 * uppercase.  Return 1 for a key or 0 for invalid/control input.
 */
BU_EXPORT extern int bu_binding_key_utf8(unsigned int scalar, char key[BU_BINDING_KEY_CAPACITY]);
/** Decode one UTF-16 code unit.  The caller owns pending_high (initially zero)
 * per input stream and clears it on cancellation.  Return 1 when a complete
 * key was written, or 0 for an incomplete pair or invalid/control input.
 */
BU_EXPORT extern int bu_binding_key_utf16(unsigned int *pending_high, unsigned int unit, char key[BU_BINDING_KEY_CAPACITY]);

/** Owned configuration; handlers and event targets are supplied at dispatch. */
struct bu_binding_set;

enum bu_binding_event_type {
    BU_BINDING_EVENT_NONE,
    BU_BINDING_KEY_PRESS,
    BU_BINDING_KEY_RELEASE,
    BU_BINDING_MOUSE_PRESS,
    BU_BINDING_MOUSE_RELEASE,
    BU_BINDING_MOUSE_MOVE,
    BU_BINDING_MOUSE_WHEEL
};

enum bu_binding_button {
    BU_BINDING_NO_BUTTON = -1,
    BU_BINDING_BUTTON_LEFT,
    BU_BINDING_BUTTON_MIDDLE,
    BU_BINDING_BUTTON_RIGHT,
    BU_BINDING_BUTTON_BACK,
    BU_BINDING_BUTTON_FORWARD
};

enum bu_binding_modifier {
    BU_BINDING_MOD_NONE = 0,
    BU_BINDING_MOD_SHIFT = 1 << 0,
    BU_BINDING_MOD_CONTROL = 1 << 1,
    BU_BINDING_MOD_ALT = 1 << 2,
    BU_BINDING_MOD_META = 1 << 3
};

/** Coordinates and deltas are in the receiving view's coordinate system.
 * Wheel delta is measured in wheel steps, positive away from the user.
 * Key names use printable UTF-8 text or canonical names such as Escape,
 * ArrowLeft, Enter, and F1.  Adapters normalize letter shortcuts to uppercase
 * and report Shift separately.  The key storage must outlive dispatch.
 */
struct bu_binding_event {
    enum bu_binding_event_type type;
    const char *key;
    int button;
    unsigned int modifiers;
    int x;
    int y;
    int dx;
    int dy;
    double wheel;
};
#define BU_BINDING_EVENT_INIT {BU_BINDING_EVENT_NONE, NULL, BU_BINDING_NO_BUTTON, BU_BINDING_MOD_NONE, 0, 0, 0, 0, 0.0}

/** Return positive if handled, zero if declined, negative on failure. */
typedef int (*bu_action_func_t)(const struct bu_binding_event *, const void *registered_data, void *event_data);

/** A target's handlers.  Terminate the array with {NULL, NULL, NULL}.
 * Tables may be shared by targets with the same implementation; event_data
 * identifies the receiving instance.  No handler is registered globally.
 */
struct bu_binding_action {
    const char *name;
    bu_action_func_t func;
    const void *data;
};

enum bu_binding_layer {
    BU_BINDING_DEFAULTS,
    BU_BINDING_USER
};

/** Create an empty configuration; returns NULL on allocation failure. */
BU_EXPORT extern struct bu_binding_set *bu_binding_create(void);
/** Destroy a configuration after its users have stopped dispatching. */
BU_EXPORT extern void bu_binding_free(struct bu_binding_set *bindings);

/** Load an action catalog for a context before loading bindings.
 * Catalogs contain an "actions" object mapping names to descriptions.
 * Returns zero on success, negative on failure.  Failure preserves the
 * previous catalog.  A catalog cannot change while bindings are installed.
 */
BU_EXPORT extern int bu_binding_set_schema(struct bu_binding_set *bindings, const char *context, const char *path);

/** Atomically replace one complete configuration layer from a JSON file.
 * Defaults remain available below user overrides.  Repeated loads replace
 * rather than append; an empty contexts object clears the selected layer.
 * A null action explicitly unbinds a matching input, including defaults.
 * Returns zero on success, negative on failure, preserving the old layer.
 */
BU_EXPORT extern int bu_binding_load(struct bu_binding_set *bindings, const char *path, enum bu_binding_layer layer);
/** Same replacement semantics as bu_binding_load, for an in-memory document. */
BU_EXPORT extern int bu_binding_load_str(struct bu_binding_set *bindings, const char *document, enum bu_binding_layer layer);

/** Dispatch through the receiving target's handler table.
 * User matches precede defaults.  Within a layer more constrained matches
 * precede general matches; ties use file order.  Omitted modifiers match
 * any modifier state, while an explicit array requires an exact set.
 * A missing or declining handler leaves the event unhandled; it does not
 * fall through to a different action.  Returns the handler's result, zero
 * for no match/unbinding/missing handler, or negative for invalid input.
 * Configuration operations are synchronized; callbacks run without locks.
 */
BU_EXPORT extern int bu_binding_process_event(struct bu_binding_set *bindings, const char *context, const struct bu_binding_event *event, const struct bu_binding_action *actions, void *event_data);

__END_DECLS
#endif /* BU_BINDING_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
