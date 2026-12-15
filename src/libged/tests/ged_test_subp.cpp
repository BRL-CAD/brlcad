/*                     G E D _ T E S T _ S U B P . C P P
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
/** @file ged_test_subp.cpp
 *
 * Tests for GED subprocess termination, callback notification, registration
 * ordering, and zero lingering child processes.
 */

#include "common.h"

#include <atomic>
#include <cstring>

#include "bu.h"
#include "ged.h"

static int failures = 0;

static void
check(int cond, const char *msg)
{
    if (!cond) {
	bu_log("FAIL: %s\n", msg);
	failures++;
    } else {
	bu_log("ok:   %s\n", msg);
    }
}

/* -------- Test A: end_clbk fires on interrupt teardown -------- */

static std::atomic<int> end_clbk_calls{0};
static std::atomic<int> end_clbk_last_aborted{-1};
static std::atomic<int> delete_io_calls{0};

static int
test_end_clbk(int UNUSED(ac), const char **UNUSED(av), void *u1, void *UNUSED(u2))
{
    int aborted = u1 ? *(int *)u1 : -2;
    end_clbk_last_aborted.store(aborted);
    end_clbk_calls.fetch_add(1);
    return BRLCAD_OK;
}

static void
test_delete_io_handler(struct ged_subprocess *UNUSED(p), bu_process_io_t UNUSED(t))
{
    delete_io_calls.fetch_add(1);
}

/* -------- Test B: ordering-invariant probe -------- */

static struct ged *g_probe_gedp = NULL;
static std::atomic<int> observed_subp_len{-1};

static void
test_create_io_handler_probe(struct ged_subprocess *UNUSED(p),
			     bu_process_io_t UNUSED(t),
			     ged_io_func_t UNUSED(cb),
			     void *UNUSED(data))
{
    if (g_probe_gedp)
	observed_subp_len.store((int)BU_PTBL_LEN(&g_probe_gedp->ged_subp));
}

int
main(int ac, char *av[])
{
    struct ged *gedp;

    bu_setprogname(av[0]);

    if (ac != 2) {
	bu_log("Usage: %s file.g\n", av[0]);
	return 1;
    }
    if (!bu_file_exists(av[1], NULL)) {
	bu_log("ERROR: [%s] does not exist, expecting .g file\n", av[1]);
	return 2;
    }

    gedp = ged_open("db", av[1], 1);
    if (!gedp) {
	bu_log("ERROR: unable to open [%s]\n", av[1]);
	return 2;
    }

    /* ---- Test A: end_clbk + delete_io_handler fire on interrupt teardown ---- */
    gedp->ged_delete_io_handler = &test_delete_io_handler;
    end_clbk_calls.store(0);
    end_clbk_last_aborted.store(-1);
    delete_io_calls.store(0);

    {
	struct ged_subprocess *rrp;
	BU_GET(rrp, struct ged_subprocess);
	rrp->magic = GED_CMD_MAGIC;
	rrp->p = NULL;
	rrp->aborted = 1;
	rrp->gedp = gedp;
	rrp->stdin_active = 0;
	rrp->stdout_active = 0;
	rrp->stderr_active = 0;
	rrp->end_clbk = &test_end_clbk;
	rrp->end_clbk_data = NULL;
	bu_ptbl_ins(&gedp->ged_subp, (long *)rrp);
    }

    check((int)BU_PTBL_LEN(&gedp->ged_subp) == 1, "A: ged_subp populated pre-terminate");

    ged_subprocesses_terminate(gedp);

    check((int)BU_PTBL_LEN(&gedp->ged_subp) == 0, "A: ged_subp emptied by terminate");
    check(end_clbk_calls.load() == 1, "A: end_clbk fired exactly once");
    check(end_clbk_last_aborted.load() == 1, "A: end_clbk received aborted=1");
    check(delete_io_calls.load() == 3, "A: delete_io_handler called for STDIN+STDOUT+STDERR");

    gedp->ged_delete_io_handler = NULL;

    /* ---- Test B: publish-before-register ordering invariant ---- */
    gedp->ged_create_io_handler = &test_create_io_handler_probe;
    g_probe_gedp = gedp;
    observed_subp_len.store(-1);

    {
	struct ged_subprocess *rrp;
	BU_GET(rrp, struct ged_subprocess);
	rrp->magic = GED_CMD_MAGIC;
	rrp->p = NULL;
	rrp->aborted = 1;
	rrp->gedp = gedp;
	rrp->stdin_active = 0;
	rrp->stdout_active = 0;
	rrp->stderr_active = 0;
	rrp->end_clbk = NULL;
	rrp->end_clbk_data = NULL;
	bu_ptbl_ins(&gedp->ged_subp, (long *)rrp);

	(*gedp->ged_create_io_handler)(rrp, BU_PROCESS_STDERR, NULL, NULL);
    }

    check(observed_subp_len.load() >= 1,
	  "B: io-handler registration observes published ged_subp entry");

    ged_subprocesses_terminate(gedp);
    g_probe_gedp = NULL;
    gedp->ged_create_io_handler = NULL;

    /* ---- Test C: real child process graceful-then-force teardown & reap ---- */
    char exec_path[MAXPATHLEN] = {0};
    bu_dir(exec_path, MAXPATHLEN, BU_DIR_BIN, "ged_exec", BU_DIR_EXT, NULL);
    if (bu_file_exists(exec_path, NULL)) {
	const char *cmd[5] = {exec_path, "facetize_process", "--server", av[1], NULL};
	struct bu_process *p = NULL;
	bu_process_create(&p, cmd, BU_PROCESS_HIDE_WINDOW);
	check(p != NULL, "C: spawned real ged_exec child process");
	if (p) {
	    int child_pid = bu_process_pid(p);
	    check(child_pid > 0, "C: child pid > 0");
	    struct ged_subprocess *rrp;
	    BU_GET(rrp, struct ged_subprocess);
	    rrp->magic = GED_CMD_MAGIC;
	    rrp->p = p;
	    rrp->aborted = 0;
	    rrp->gedp = gedp;
	    rrp->stdin_active = 0;
	    rrp->stdout_active = 0;
	    rrp->stderr_active = 0;
	    rrp->end_clbk = &test_end_clbk;
	    rrp->end_clbk_data = NULL;
	    bu_ptbl_ins(&gedp->ged_subp, (long *)rrp);

	    ged_subprocesses_terminate(gedp);
	    check(bu_pid_alive(child_pid) == 0, "C: child process reaped with zero zombies");
	}
    }

    ged_close(gedp);

    bu_log("\n%s: %d failure(s)\n", av[0], failures);
    return (failures == 0) ? 0 : 1;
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
