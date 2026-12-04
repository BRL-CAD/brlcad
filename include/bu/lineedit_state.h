/*                       L I N E E D I T . H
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
 * You should have received a copy of the GNU Lesser General Public License
 * along with this file; see the file named COPYING for more information.
 */
/** @file bu/lineedit_state.h
 *
 * Coordinate presentation state shared by interactive line editors.
 */

#ifndef BU_LINEEDIT_STATE_H
#define BU_LINEEDIT_STATE_H

#include "common.h"

#include <stddef.h>

#include "bu/defines.h"

__BEGIN_DECLS

struct bu_lineedit_session;

enum bu_lineedit_event_type {
    BU_LINEEDIT_INPUT_ACTIVATE = 0,
    BU_LINEEDIT_INPUT_DEACTIVATE,
    BU_LINEEDIT_COMPLETION_ACTIVATE,
    BU_LINEEDIT_COMPLETION_DEACTIVATE,
    BU_LINEEDIT_OUTPUT_BEGIN,
    BU_LINEEDIT_OUTPUT_END
};

struct bu_lineedit_event {
    enum bu_lineedit_event_type type;
};

enum bu_lineedit_effect_type {
    BU_LINEEDIT_HIDE_COMPLETION = 0,
    BU_LINEEDIT_SUSPEND_INPUT,
    BU_LINEEDIT_RESTORE_INPUT,
    BU_LINEEDIT_RESTORE_COMPLETION
};

#define BU_LINEEDIT_EFFECT_CAPACITY 2

struct bu_lineedit_effects {
    size_t count;
    enum bu_lineedit_effect_type effects[BU_LINEEDIT_EFFECT_CAPACITY];
};

/**
 * Create an independent line-editing presentation session.
 *
 * The session coordinates semantic state only.  It does not own input text,
 * render output, schedule work, or call frontend code.  Events may be
 * submitted from multiple threads, but returned effects must be performed by
 * the frontend thread that owns its renderer.
 */
BU_EXPORT extern struct bu_lineedit_session *bu_lineedit_session_create(void);

/** Destroy a session created by bu_lineedit_session_create. */
BU_EXPORT extern void bu_lineedit_session_destroy(struct bu_lineedit_session *session);

/**
 * Apply one event and return the ordered frontend effects it requires.
 *
 * OUTPUT_BEGIN and OUTPUT_END may be nested.  Only the outermost pair
 * suspends and restores active input.  If input or completion becomes
 * inactive while output is suspended, it is not restored.  Repeated
 * activation and deactivation events are safe and have no additional effect.
 *
 * Returns BRLCAD_OK for a valid transition and BRLCAD_ERROR for invalid
 * arguments, completion activation without active input, or an unmatched
 * OUTPUT_END.
 */
BU_EXPORT extern int bu_lineedit_session_process(
	struct bu_lineedit_session *session,
	const struct bu_lineedit_event *event,
	struct bu_lineedit_effects *effects);

__END_DECLS

#endif /* BU_LINEEDIT_STATE_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
