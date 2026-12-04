/*               T E S T _ L I N E E D I T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <atomic>
#include <initializer_list>
#include <thread>
#include <vector>

#include "bu/app.h"
#include "bu/lineedit_state.h"

static int
process(struct bu_lineedit_session *session, enum bu_lineedit_event_type type,
	struct bu_lineedit_effects *effects)
{
    const struct bu_lineedit_event event = {type};
    return bu_lineedit_session_process(session, &event, effects);
}

static bool
effects_are(const struct bu_lineedit_effects *effects,
	std::initializer_list<enum bu_lineedit_effect_type> expected)
{
    if (effects->count != expected.size())
	return false;
    size_t index = 0;
    for (enum bu_lineedit_effect_type effect : expected) {
	if (effects->effects[index++] != effect)
	    return false;
    }
    return true;
}

static int
test_output_lifecycle(struct bu_lineedit_session *session)
{
    struct bu_lineedit_effects effects = {};
    if (process(session, BU_LINEEDIT_OUTPUT_BEGIN, &effects) != BRLCAD_OK || effects.count)
	return 1;
    if (process(session, BU_LINEEDIT_OUTPUT_END, &effects) != BRLCAD_OK || effects.count)
	return 2;
    if (process(session, BU_LINEEDIT_OUTPUT_END, &effects) != BRLCAD_ERROR || effects.count)
	return 3;
    if (process(session, BU_LINEEDIT_INPUT_ACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 4;
    if (process(session, BU_LINEEDIT_OUTPUT_BEGIN, &effects) != BRLCAD_OK ||
	    !effects_are(&effects, {BU_LINEEDIT_SUSPEND_INPUT}))
	return 5;
    if (process(session, BU_LINEEDIT_OUTPUT_BEGIN, &effects) != BRLCAD_OK || effects.count)
	return 6;
    if (process(session, BU_LINEEDIT_OUTPUT_END, &effects) != BRLCAD_OK || effects.count)
	return 7;
    if (process(session, BU_LINEEDIT_OUTPUT_END, &effects) != BRLCAD_OK ||
	    !effects_are(&effects, {BU_LINEEDIT_RESTORE_INPUT}))
	return 8;
    return 0;
}

static int
test_completion_lifecycle(struct bu_lineedit_session *session)
{
    struct bu_lineedit_effects effects = {};
    if (process(session, BU_LINEEDIT_INPUT_ACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 1;
    if (process(session, BU_LINEEDIT_COMPLETION_ACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 2;
    if (process(session, BU_LINEEDIT_OUTPUT_BEGIN, &effects) != BRLCAD_OK ||
	    !effects_are(&effects, {BU_LINEEDIT_HIDE_COMPLETION, BU_LINEEDIT_SUSPEND_INPUT}))
	return 3;
    if (process(session, BU_LINEEDIT_OUTPUT_END, &effects) != BRLCAD_OK ||
	    !effects_are(&effects, {BU_LINEEDIT_RESTORE_INPUT, BU_LINEEDIT_RESTORE_COMPLETION}))
	return 4;
    if (process(session, BU_LINEEDIT_COMPLETION_DEACTIVATE, &effects) != BRLCAD_OK ||
	    !effects_are(&effects, {BU_LINEEDIT_HIDE_COMPLETION}))
	return 5;
    if (process(session, BU_LINEEDIT_INPUT_DEACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 6;
    if (process(session, BU_LINEEDIT_COMPLETION_ACTIVATE, &effects) != BRLCAD_ERROR ||
	    effects.count)
	return 7;
    return 0;
}

static int
test_state_changes_while_suspended(struct bu_lineedit_session *session)
{
    struct bu_lineedit_effects effects = {};
    if (process(session, BU_LINEEDIT_INPUT_ACTIVATE, &effects) != BRLCAD_OK)
	return 1;
    if (process(session, BU_LINEEDIT_COMPLETION_ACTIVATE, &effects) != BRLCAD_OK)
	return 2;
    if (process(session, BU_LINEEDIT_OUTPUT_BEGIN, &effects) != BRLCAD_OK)
	return 3;
    if (process(session, BU_LINEEDIT_COMPLETION_DEACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 4;
    if (process(session, BU_LINEEDIT_OUTPUT_END, &effects) != BRLCAD_OK ||
	    !effects_are(&effects, {BU_LINEEDIT_RESTORE_INPUT}))
	return 5;
    if (process(session, BU_LINEEDIT_OUTPUT_BEGIN, &effects) != BRLCAD_OK)
	return 6;
    if (process(session, BU_LINEEDIT_INPUT_DEACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 7;
    if (process(session, BU_LINEEDIT_OUTPUT_END, &effects) != BRLCAD_OK || effects.count)
	return 8;
    return 0;
}

static int
test_concurrent_output(struct bu_lineedit_session *session)
{
    const size_t thread_count = 8;
    const size_t iterations = 1000;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    struct bu_lineedit_effects effects = {};

    if (process(session, BU_LINEEDIT_INPUT_ACTIVATE, &effects) != BRLCAD_OK)
	return 1;
    for (size_t thread_index = 0; thread_index < thread_count; thread_index++) {
	threads.emplace_back([session, &failures, iterations]() {
	    for (size_t iteration = 0; iteration < iterations; iteration++) {
		struct bu_lineedit_effects local_effects = {};
		if (process(session, BU_LINEEDIT_OUTPUT_BEGIN, &local_effects) != BRLCAD_OK ||
			process(session, BU_LINEEDIT_OUTPUT_END, &local_effects) != BRLCAD_OK)
		    failures++;
	    }
	});
    }
    for (std::thread &thread : threads)
	thread.join();
    if (failures)
	return 2;
    if (process(session, BU_LINEEDIT_OUTPUT_BEGIN, &effects) != BRLCAD_OK ||
	    !effects_are(&effects, {BU_LINEEDIT_SUSPEND_INPUT}))
	return 3;
    if (process(session, BU_LINEEDIT_OUTPUT_END, &effects) != BRLCAD_OK ||
	    !effects_are(&effects, {BU_LINEEDIT_RESTORE_INPUT}))
	return 4;
    return 0;
}

static int
test_invalid_arguments(struct bu_lineedit_session *session)
{
    struct bu_lineedit_effects effects = {};
    const struct bu_lineedit_event event = {BU_LINEEDIT_INPUT_ACTIVATE};
    const struct bu_lineedit_event invalid_event = {
	static_cast<enum bu_lineedit_event_type>(BU_LINEEDIT_OUTPUT_END + 1)
    };

    effects.count = BU_LINEEDIT_EFFECT_CAPACITY;
    if (bu_lineedit_session_process(NULL, &event, &effects) != BRLCAD_ERROR || effects.count)
	return 1;
    effects.count = BU_LINEEDIT_EFFECT_CAPACITY;
    if (bu_lineedit_session_process(session, NULL, &effects) != BRLCAD_ERROR || effects.count)
	return 2;
    if (bu_lineedit_session_process(session, &event, NULL) != BRLCAD_ERROR)
	return 3;
    effects.count = BU_LINEEDIT_EFFECT_CAPACITY;
    if (bu_lineedit_session_process(session, &invalid_event, &effects) != BRLCAD_ERROR ||
	    effects.count)
	return 4;
    return 0;
}

static int
test_idempotent_events(struct bu_lineedit_session *session)
{
    struct bu_lineedit_effects effects = {};

    if (process(session, BU_LINEEDIT_INPUT_ACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 1;
    if (process(session, BU_LINEEDIT_INPUT_ACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 2;
    if (process(session, BU_LINEEDIT_COMPLETION_ACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 3;
    if (process(session, BU_LINEEDIT_COMPLETION_ACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 4;
    if (process(session, BU_LINEEDIT_INPUT_DEACTIVATE, &effects) != BRLCAD_OK ||
	    !effects_are(&effects, {BU_LINEEDIT_HIDE_COMPLETION}))
	return 5;
    if (process(session, BU_LINEEDIT_INPUT_DEACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 6;
    if (process(session, BU_LINEEDIT_COMPLETION_DEACTIVATE, &effects) != BRLCAD_OK || effects.count)
	return 7;
    return 0;
}

int
main(int UNUSED(argc), char **argv)
{
    bu_setprogname(argv[0]);

    struct bu_lineedit_session *session = bu_lineedit_session_create();
    if (!session)
	return 1;
    int result = test_output_lifecycle(session);
    bu_lineedit_session_destroy(session);
    if (result)
	return 10 + result;

    session = bu_lineedit_session_create();
    result = test_completion_lifecycle(session);
    bu_lineedit_session_destroy(session);
    if (result)
	return 20 + result;

    session = bu_lineedit_session_create();
    result = test_state_changes_while_suspended(session);
    bu_lineedit_session_destroy(session);
    if (result)
	return 30 + result;

    session = bu_lineedit_session_create();
    result = test_concurrent_output(session);
    bu_lineedit_session_destroy(session);
    if (result)
	return 40 + result;

    session = bu_lineedit_session_create();
    result = test_invalid_arguments(session);
    bu_lineedit_session_destroy(session);
    if (result)
	return 50 + result;

    session = bu_lineedit_session_create();
    result = test_idempotent_events(session);
    bu_lineedit_session_destroy(session);
    if (result)
	return 60 + result;

    return 0;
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
