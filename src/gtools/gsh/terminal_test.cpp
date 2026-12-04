/* BRL-CAD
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

#include <chrono>
#include <mutex>
#include <thread>

#include "bu/app.h"
#include "bu/lineedit_state.h"
#include "bu/str.h"
#include "linenoise.hpp"

static int
process_event(struct bu_lineedit_session *session,
	linenoise::linenoiseState *terminal,
	enum bu_lineedit_event_type type)
{
    const struct bu_lineedit_event event = {type};
    struct bu_lineedit_effects effects = {};
    if (bu_lineedit_session_process(session, &event, &effects) != BRLCAD_OK)
	return BRLCAD_ERROR;
    for (size_t i = 0; i < effects.count; i++) {
	switch (effects.effects[i]) {
	    case BU_LINEEDIT_SUSPEND_INPUT:
		terminal->WipeLine();
		break;
	    case BU_LINEEDIT_RESTORE_INPUT:
		terminal->RefreshLine();
		break;
	    case BU_LINEEDIT_HIDE_COMPLETION:
	    case BU_LINEEDIT_RESTORE_COMPLETION:
		return BRLCAD_ERROR;
	}
    }
    return BRLCAD_OK;
}

static int
async_input_test(linenoise::linenoiseState *terminal)
{
    struct bu_lineedit_session *session = bu_lineedit_session_create();
    if (!session)
	return EXIT_FAILURE;

    std::mutex output_mutex;
    {
	std::lock_guard<std::mutex> guard(output_mutex);
	if (process_event(session, terminal, BU_LINEEDIT_INPUT_ACTIVATE) != BRLCAD_OK) {
	    bu_lineedit_session_destroy(session);
	    return EXIT_FAILURE;
	}
    }

    int output_result = BRLCAD_OK;
    std::thread output_thread([&]() {
	std::this_thread::sleep_for(std::chrono::seconds(1));
	std::lock_guard<std::mutex> guard(output_mutex);
	if (process_event(session, terminal, BU_LINEEDIT_OUTPUT_BEGIN) != BRLCAD_OK) {
	    output_result = BRLCAD_ERROR;
	    return;
	}
	std::cout << "ASYNC:ready" << std::endl;
	if (process_event(session, terminal, BU_LINEEDIT_OUTPUT_END) != BRLCAD_OK)
	    output_result = BRLCAD_ERROR;
    });

    std::string line;
    bool quit = terminal->Readline(line);
    int input_result = BRLCAD_OK;
    {
	std::lock_guard<std::mutex> guard(output_mutex);
	if (process_event(session, terminal, BU_LINEEDIT_INPUT_DEACTIVATE) != BRLCAD_OK)
	    input_result = BRLCAD_ERROR;
    }
    output_thread.join();
    bu_lineedit_session_destroy(session);
    if (quit || input_result != BRLCAD_OK || output_result != BRLCAD_OK)
	return EXIT_FAILURE;
    std::cout << "RESULT:" << line << std::endl;
    return EXIT_SUCCESS;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    linenoise::linenoiseState terminal("test> ", 0, 1);
    if (argc == 2 && BU_STR_EQUAL(argv[1], "async"))
	return async_input_test(&terminal);
    std::string line;
    if (terminal.Readline(line)) return EXIT_FAILURE;
    std::cout << "RESULT:" << line << std::endl;
    return EXIT_SUCCESS;
}
