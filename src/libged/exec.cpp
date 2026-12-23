/*                        E X E C . C P P
 * BRL-CAD
 *
 * Copyright (c) 2020-2026 United States Government as represented by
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

#include <string>
#include <mutex>

#include "bu/datetime.h"
#include "bu/path.h"
#include "bu/vls.h"
#include "ged.h"
#include "./ged_private.h"
#include "./include/plugin.h"

extern "C" void libged_init(void);

namespace {

class ged_command_reference {
    public:
	explicit ged_command_reference(const char *name) : func(_ged_cmd_acquire(name)) {}
	~ged_command_reference() { if (func) _ged_cmd_release(); }
	ged_func_ptr get() const { return func; }

    private:
	ged_func_ptr func;
};

}

extern "C" int
ged_exec_owner_dispatch_set(struct ged *gedp, ged_exec_owner_dispatch_t dispatch,
    void *client_data)
{
    if (!gedp || !gedp->i || !gedp->i->i || ged_exec_active(gedp))
	return 0;
    gedp->i->i->owner_dispatch = dispatch;
    gedp->i->i->owner_dispatch_data = dispatch ? client_data : nullptr;
    return 1;
}

extern "C" int
ged_exec_owner_dispatch_configured(const struct ged *gedp)
{
    return gedp && gedp->i && gedp->i->i && gedp->i->i->owner_dispatch;
}

extern "C" int
ged_exec_owner_invoke(struct ged *gedp, ged_exec_owner_task_t task, void *task_data)
{
    if (!task)
	return BRLCAD_ERROR;
    if (!ged_exec_owner_dispatch_configured(gedp))
	return task(task_data);

    struct owner_request {
	ged_exec_owner_task_t task;
	void *data;
	bool started = false;
	bool completed = false;
    } request{task, task_data};
    const auto *internal = gedp->i->i;
    const int result = internal->owner_dispatch(internal->owner_dispatch_data,
	[](void *data) -> int {
	    auto *pending = static_cast<owner_request *>(data);
	    if (pending->started)
		return BRLCAD_ERROR;
	    pending->started = true;
	    const int status = pending->task(pending->data);
	    pending->completed = true;
	    return status;
	}, &request);
    if (request.completed)
	return result;
    bu_log("GED owner-context dispatch did not execute its task\n");
    return BRLCAD_ERROR;
}

extern "C" int
ged_exec_cancel_request(struct ged *gedp)
{
    if (!gedp || !gedp->i || !gedp->i->i)
	return 0;
    auto expected = Ged_Internal::command_state::running;
    return gedp->i->i->exec_state.compare_exchange_strong(expected,
	Ged_Internal::command_state::cancelled) ||
	expected == Ged_Internal::command_state::cancelled;
}

extern "C" int
ged_exec_cancel_requested(const struct ged *gedp)
{
    return gedp && gedp->i && gedp->i->i &&
	gedp->i->i->exec_state.load() == Ged_Internal::command_state::cancelled;
}

extern "C" int
ged_exec_active(const struct ged *gedp)
{
    return gedp && gedp->i && gedp->i->i &&
	gedp->i->i->exec_state.load() != Ged_Internal::command_state::idle;
}

static int
ged_exec_callback(struct ged *gedp, bu_clbk_t callback, void *client_data,
    int argc, const char *argv[])
{
    struct callback_request {
	struct ged *gedp;
	bu_clbk_t callback;
	void *data;
	int argc;
	const char **argv;
    } request{gedp, callback, client_data, argc, argv};
    return ged_exec_owner_invoke(gedp, [](void *data) -> int {
	const auto *pending = static_cast<const callback_request *>(data);
	return ged_clbk_exec(pending->gedp->ged_result_str, pending->gedp,
	    GED_CMD_RECURSION_LIMIT, pending->callback, pending->argc,
	    pending->argv, pending->gedp, pending->data);
    }, &request);
}

extern "C" int
ged_exec(struct ged *gedp, int argc, const char *argv[])
{
    int cret = BRLCAD_OK;

    if (!gedp || !gedp->ged_results || !argc || !argv) {
	return BRLCAD_ERROR;
    }

    /* make sure argc and argv agree, no NULL args */
    for (int i = 0; i < argc; i++) {
	if (!argv[i]) {
	    if (i == (argc -1)) {
		// NULL termination, decrement argc and move on
		argc--;
	    } else {
		bu_log("INTERNAL ERROR: ged_exec() argv[%d] is NULL (argc=%d)\n", i, argc);
		return BRLCAD_ERROR;
	    }
	}
    }

    /* Ensure registry is initialized exactly once (thread-safe). */
    ged_ensure_initialized();

    double start = 0.0;
    const char *tstr = getenv("GED_EXEC_TIME");
    if (tstr) {
	start = bu_gettime();
    }

    /* Until we are successful, return an error */
    gedp->ged_results->ret = BRLCAD_ERROR;

    /* Normalize command name to basename */
    struct bu_vls cmdvls = BU_VLS_INIT_ZERO;
    bu_path_component(&cmdvls, argv[0], BU_PATH_BASENAME);
    std::string cmdname = bu_vls_cstr(&cmdvls);
    bu_vls_free(&cmdvls);

    /* Lookup command via generalized registry */
    ged_command_reference command(cmdname.c_str());
    ged_func_ptr fn = command.get();
    if (!fn) {
        bu_vls_printf(gedp->ged_result_str, "unknown command: %s", cmdname.c_str());
	gedp->ged_results->ret = (BRLCAD_ERROR | GED_UNKNOWN);
	return gedp->ged_results->ret;
    }

    GED_CK_MAGIC(gedp);
    Ged_Internal *gedip = gedp->i->i;
    const bool outer_command = gedip->exec_stack.empty();
    gedip->exec_stack.push(cmdname);
    int &depth = gedip->cmd_recursion_depth_cnt[cmdname];
    ++depth;
    if (outer_command)
	gedip->exec_state.store(Ged_Internal::command_state::running);
    struct command_guard {
	Ged_Internal *owner;
	int &depth;
	bool outer;
	~command_guard()
	{
	    --depth;
	    owner->exec_stack.pop();
	    if (outer)
		owner->exec_state.store(Ged_Internal::command_state::idle);
	}
    } active{gedip, depth, outer_command};

    if (depth > GED_CMD_RECURSION_LIMIT) {
	bu_vls_printf(gedp->ged_result_str, "Recursion limit %d exceeded for command %s - aborted.  ged_exec call stack:\n", GED_CMD_RECURSION_LIMIT, cmdname.c_str());
	std::stack<std::string> lexec_stack = gedip->exec_stack;
	while (!lexec_stack.empty()) {
	    bu_vls_printf(gedp->ged_result_str, "%s\n", lexec_stack.top().c_str());
	    lexec_stack.pop();
	}
	gedp->ged_results->ret = BRLCAD_ERROR;
	return gedp->ged_results->ret;
    }

    // Check for a pre-exec callback.
    bu_clbk_t callback = NULL;
    void *callback_data = NULL;
    if (!gedp->ged_skip_clbks && (ged_clbk_get(&callback, &callback_data, gedp, cmdname.c_str(), BU_CLBK_PRE) == BRLCAD_OK) && callback) {
	cret = ged_exec_callback(gedp, callback, callback_data, argc, argv);
	if (cret != BRLCAD_OK) {
	    bu_log("error running %s pre-execution callback\n", cmdname.c_str());
	    gedp->ged_results->ret = cret;
	}
    }

    // TODO - if interactive command via cmd->i->interactive, don't execute
    // unless we have the necessary callbacks defined in gedp

    // Preliminaries complete - if the setup succeeded or wasn't needed, do the
    // actual command execution call
    if (cret == BRLCAD_OK)
	gedp->ged_results->ret = fn(gedp, argc, argv);

    // Command execution complete - check for a post command callback.  Note:
    // even in an error situation, there may be cases where a caller needs to
    // execute the post run hook.  (Cleanup, etc.)  Because this is application
    // specific, the responsibility for calling or not calling based on error
    // codes rests with the application's registered callback function - it can
    // check the return code with ged_results_ret(gedp->results) to learn what
    // it is.
    if (!gedp->ged_skip_clbks && (ged_clbk_get(&callback, &callback_data, gedp, cmdname.c_str(), BU_CLBK_POST) == BRLCAD_OK) && callback) {
	cret = ged_exec_callback(gedp, callback, callback_data, argc, argv);
	if (cret != BRLCAD_OK) {
	    bu_log("error running %s post-execution callback\n", cmdname.c_str());
	    gedp->ged_results->ret = cret;
	}
    }

    if (tstr)
	bu_log("%s time: %g\n", cmdname.c_str(), (bu_gettime() - start)/1e6);

    return gedp->ged_results->ret;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
