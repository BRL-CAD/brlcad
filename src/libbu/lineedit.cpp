/*                    L I N E E D I T . C P P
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
/** @file lineedit.cpp
 *
 * Toolkit-neutral interactive presentation state.
 */

#include "common.h"

#include <mutex>
#include <new>

#include "bu/lineedit_state.h"

struct bu_lineedit_session {
    std::mutex mutex;
    size_t output_depth = 0;
    bool input_active = false;
    bool completion_active = false;
};

static void
lineedit_effects_clear(struct bu_lineedit_effects *effects)
{
    effects->count = 0;
}

static int
lineedit_effect_append(struct bu_lineedit_effects *effects,
	enum bu_lineedit_effect_type effect)
{
    if (effects->count >= BU_LINEEDIT_EFFECT_CAPACITY)
	return BRLCAD_ERROR;
    effects->effects[effects->count++] = effect;
    return BRLCAD_OK;
}

struct bu_lineedit_session *
bu_lineedit_session_create(void)
{
    try {
	return new (std::nothrow) bu_lineedit_session;
    } catch (...) {
	return NULL;
    }
}

void
bu_lineedit_session_destroy(struct bu_lineedit_session *session)
{
    delete session;
}

int
bu_lineedit_session_process(struct bu_lineedit_session *session,
	const struct bu_lineedit_event *event,
	struct bu_lineedit_effects *effects)
{
    if (!effects)
	return BRLCAD_ERROR;

    lineedit_effects_clear(effects);
    if (!session || !event)
	return BRLCAD_ERROR;

    try {
	std::lock_guard<std::mutex> guard(session->mutex);

	switch (event->type) {
	    case BU_LINEEDIT_INPUT_ACTIVATE:
		session->input_active = true;
		return BRLCAD_OK;
	    case BU_LINEEDIT_INPUT_DEACTIVATE:
		if (session->completion_active && !session->output_depth &&
			lineedit_effect_append(effects, BU_LINEEDIT_HIDE_COMPLETION) != BRLCAD_OK)
		    return BRLCAD_ERROR;
		session->completion_active = false;
		session->input_active = false;
		return BRLCAD_OK;
	    case BU_LINEEDIT_COMPLETION_ACTIVATE:
		if (!session->input_active)
		    return BRLCAD_ERROR;
		session->completion_active = true;
		return BRLCAD_OK;
	    case BU_LINEEDIT_COMPLETION_DEACTIVATE:
		if (session->completion_active && !session->output_depth &&
			lineedit_effect_append(effects, BU_LINEEDIT_HIDE_COMPLETION) != BRLCAD_OK)
		    return BRLCAD_ERROR;
		session->completion_active = false;
		return BRLCAD_OK;
	    case BU_LINEEDIT_OUTPUT_BEGIN:
		if (!session->output_depth) {
		    if (session->completion_active &&
			    lineedit_effect_append(effects, BU_LINEEDIT_HIDE_COMPLETION) != BRLCAD_OK)
			return BRLCAD_ERROR;
		    if (session->input_active &&
			    lineedit_effect_append(effects, BU_LINEEDIT_SUSPEND_INPUT) != BRLCAD_OK)
			return BRLCAD_ERROR;
		}
		session->output_depth++;
		return BRLCAD_OK;
	    case BU_LINEEDIT_OUTPUT_END:
		if (!session->output_depth)
		    return BRLCAD_ERROR;
		session->output_depth--;
		if (!session->output_depth && session->input_active) {
		    if (lineedit_effect_append(effects, BU_LINEEDIT_RESTORE_INPUT) != BRLCAD_OK)
			return BRLCAD_ERROR;
		    if (session->completion_active &&
			    lineedit_effect_append(effects, BU_LINEEDIT_RESTORE_COMPLETION) != BRLCAD_OK)
			return BRLCAD_ERROR;
		}
		return BRLCAD_OK;
	}
    } catch (...) {
	lineedit_effects_clear(effects);
	return BRLCAD_ERROR;
    }

    return BRLCAD_ERROR;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
