/*                       N I R T . C P P
 * BRL-CAD
 *
 * Copyright (c) 1988-2026 United States Government as represented by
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
/** @addtogroup libged */
/** @{ */
/** @file libged/nirt.cpp
 *
 * Routines to interface to nirt.
 *
 * This code was imported from the RTUIF and modified to work as part
 * of the drawable geometry object.
 *
 */
/** @} */

#include "common.h"

#include <atomic>
#include <chrono>
#include <exception>
#include <locale>
#include <sstream>
#include <string>
#include <thread>
#include <fstream>

#include <stdlib.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "bio.h"

#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif
#ifdef HAVE_PTHREAD_H
#  include <pthread.h>
#endif
#include "bresource.h"

#include "bn.h"
#include "bu/app.h"
#include "bu/arg.h"
#include "bu/file.h"
#include "bu/interrupt.h"
#include "bu/snooze.h"
#include "bu/process.h"
#include "bu/str.h"
#include "vmath.h"
#include "../../nirt/nirt_private.h"

#include "../qray.h"
#include "../ged_private.h"

static void
dl_set_wflag(struct bu_list *hdlp, int wflag)
{
    struct display_list *gdlp;
    struct display_list *next_gdlp;
    struct bv_scene_obj *sp;
    /* calculate the bounding for of all solids being displayed */
    gdlp = BU_LIST_NEXT(display_list, hdlp);
    while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	next_gdlp = BU_LIST_PNEXT(display_list, gdlp);

	for (BU_LIST_FOR(sp, bv_scene_obj, &gdlp->dl_head_scene_obj)) {
	    sp->s_old.s_wflag = wflag;
	}

	gdlp = next_gdlp;
    }
}

struct nirt_info {
    struct nirt_cli_opt_vals *nv;
    struct bu_process *p;
    FILE *fp_in;
    struct bu_vls setup;
    struct bu_vls script;
};

static const int NIRT_REQUEST_TIMEOUT_MS = 300000;
static const int NIRT_IO_POLL_USEC = 1000;
static const int NIRT_TERMINATE_TIMEOUT_MS = 1000;
static const size_t NIRT_RESPONSE_HEADER_MAX = 128;
static const size_t NIRT_RESPONSE_MAX = 64 * 1024 * 1024;
static const size_t NIRT_DIAGNOSTIC_MAX = 64 * 1024;

struct ged_nirt_args {
    struct nirt_cli_opt_vals nirt;
    int reset_session;
    int request_timeout_ms;
};

static int
ged_nirt_timeout_validate(struct bu_vls *msg, const char *arg)
{
    int timeout_ms;

    if (bu_arg_integer_from_str(NULL, &timeout_ms, arg, 0) && timeout_ms > 0)
	return 0;
    if (msg)
	bu_vls_strcat(msg, "--timeout-ms must be positive");
    return -1;
}

static const struct bu_arg_option ged_nirt_options[] = {
    BU_ARG_FLAG(NULL, "reset", struct ged_nirt_args, reset_session,
	"Reset persistent state before this request"),
    BU_ARG_VALUE_VALIDATE(NULL, "timeout-ms", struct ged_nirt_args,
	request_timeout_ms, BU_ARG_VALUE_INTEGER,
	ged_nirt_timeout_validate, "milliseconds",
	"Set the maximum GED request duration"),
    BU_ARG_OPTION_NULL
};

enum nirt_write_status {
    NIRT_WRITE_PENDING,
    NIRT_WRITE_COMPLETE,
    NIRT_WRITE_FAILED
};

struct nirt_request {
    unsigned long long id;
    std::string response;
    std::string diagnostics;
    std::string error;
    size_t length = 0;
    int status = BRLCAD_ERROR;
    bool header_received = false;
    bool complete = false;
    bool diagnostics_truncated = false;
    bool stderr_closed = false;
};

struct ged_nirt_process {
    struct ged *gedp;
    struct db_i *dbip;
    struct ged_subprocess *subprocess;
    FILE *input;
    unsigned long long request_id;
    int invalidated;
    int updating_plot;
    struct nirt_request *request;
};

static void nirt_process_database_changed(struct db_i *, struct directory *,
	int, void *);

static void
nirt_process_detach(struct ged_nirt_process *session)
{
    if (!session->subprocess || !session->gedp->ged_delete_io_handler)
	return;
    session->gedp->ged_delete_io_handler(session->subprocess, BU_PROCESS_STDOUT);
    session->gedp->ged_delete_io_handler(session->subprocess, BU_PROCESS_STDERR);
}

static void
nirt_process_close(struct ged_nirt_process *session)
{
    if (!session->subprocess)
	return;
    nirt_process_detach(session);
    struct ged_subprocess *subprocess = session->subprocess;
    if (subprocess->p) {
	if (bu_process_alive(subprocess->p)) {
	    (void)bu_process_terminate(subprocess->p);
	    subprocess->aborted = 1;
	}
	(void)bu_process_wait_n(&subprocess->p, NIRT_TERMINATE_TIMEOUT_MS);
    }
    bu_ptbl_rm(&session->gedp->ged_subp, (long *)subprocess);
    BU_PUT(subprocess, struct ged_subprocess);
    session->subprocess = NULL;
    session->input = NULL;
}

static void
nirt_process_destroy(void *data)
{
    struct ged_nirt_process *session = (struct ged_nirt_process *)data;
    if (!session)
	return;
    if (session->dbip)
	(void)db_rm_changed_clbk(session->dbip, nirt_process_database_changed, session);
    nirt_process_close(session);
    Ged_Internal *internal = session->gedp->i->i;
    if (internal->nirt_process == session) {
	internal->nirt_process = nullptr;
	internal->nirt_process_destroy = nullptr;
    }
    BU_PUT(session, struct ged_nirt_process);
}

static int
nirt_process_reset(struct ged *gedp)
{
    Ged_Internal *internal = gedp->i->i;
    struct ged_nirt_process *session =
	(struct ged_nirt_process *)internal->nirt_process;
    if (!session)
	return BRLCAD_OK;
    if (session->request) {
	bu_vls_printf(gedp->ged_result_str,
		"A NIRT request is already running.\n");
	return BRLCAD_ERROR;
    }
    nirt_process_destroy(session);
    return BRLCAD_OK;
}

static void
nirt_process_database_changed(struct db_i *, struct directory *entry, int, void *data)
{
    struct ged_nirt_process *session = (struct ged_nirt_process *)data;
    if (!session || session->invalidated)
	return;
    /* Query plots are transient directory entries, not geometry changes
     * visible to the subprocess reading the database file. */
    if (session->updating_plot && entry && entry->d_addr == RT_DIR_PHONY_ADDR)
	return;
    session->invalidated = 1;
    if (session->request) {
	/* A request still owns the pipes until its writer has joined. */
	session->request->error = "Database changed during NIRT request.\n";
	(void)bu_process_terminate(session->subprocess->p);
	session->subprocess->aborted = 1;
    } else {
	nirt_process_close(session);
    }
}

static struct ged_nirt_process *
nirt_process_get(struct ged *gedp, const char *executable)
{
    Ged_Internal *internal = gedp->i->i;
    struct ged_nirt_process *session =
	(struct ged_nirt_process *)internal->nirt_process;
    if (session && session->request)
	return session;
    if (session && (session->invalidated || session->dbip != gedp->dbip ||
	    !session->subprocess || session->subprocess->aborted ||
	    !bu_process_alive(session->subprocess->p))) {
	nirt_process_destroy(session);
	session = NULL;
    }
    if (session)
	return session;

    const char *command[] = {
	executable, "--ged-server", gedp->dbip->dbi_filename, NULL
    };
    struct bu_process *process = NULL;
    bu_process_create(&process, command, BU_PROCESS_HIDE_WINDOW);
    if (!process || bu_process_pid(process) == -1) {
	if (process)
	    (void)bu_process_wait_n(&process, 0);
	return NULL;
    }

    BU_GET(session, struct ged_nirt_process);
    session->gedp = gedp;
    session->dbip = gedp->dbip;
    session->input = bu_process_file_open(process, BU_PROCESS_STDIN);
    BU_GET(session->subprocess, struct ged_subprocess);
    *session->subprocess = {};
    session->subprocess->magic = GED_CMD_MAGIC;
    session->subprocess->p = process;
    session->subprocess->gedp = gedp;

    if (!session->input || setvbuf(session->input, NULL, _IONBF, 0) != 0 ||
	    setmode(fileno(session->input), O_BINARY) < 0 ||
	    db_add_changed_clbk(session->dbip, nirt_process_database_changed,
		session) != 0) {
	nirt_process_destroy(session);
	return NULL;
    }

    bu_ptbl_ins(&gedp->ged_subp, (long *)session->subprocess);
    internal->nirt_process = session;
    internal->nirt_process_destroy = nirt_process_destroy;
    return session;
}

static void
nirt_process_response(struct nirt_request &request, const char *data, size_t length)
{
    request.response.append(data, length);
    if (!request.header_received) {
	size_t end = request.response.find('\n');
	if ((end == std::string::npos && request.response.size() > NIRT_RESPONSE_HEADER_MAX) ||
	    (end != std::string::npos && end > NIRT_RESPONSE_HEADER_MAX)) {
	    request.error = "NIRT response header is too long.\n";
	    return;
	}
	if (end == std::string::npos)
	    return;
	std::istringstream header(request.response.substr(0, end));
	header.imbue(std::locale::classic());
	std::string protocol;
	unsigned long long id = 0;
	if (!(header >> protocol >> id >> request.status >> request.length) ||
	    protocol != NIRT_SERVER_PROTOCOL || id != request.id ||
	    (request.status != BRLCAD_OK && request.status != BRLCAD_ERROR) ||
	    request.length > NIRT_RESPONSE_MAX) {
	    request.error = "Invalid NIRT server response header.\n";
	    return;
	}
	header >> std::ws;
	if (!header.eof()) {
	    request.error = "Unexpected data in NIRT response header.\n";
	    return;
	}
	request.header_received = true;
	request.response.erase(0, end + 1);
    }
    if (request.response.size() > request.length)
	request.error = "Unexpected data after NIRT response.\n";
    else
	request.complete = request.response.size() == request.length;
}

static void
nirt_process_read(struct ged_nirt_process *session, bu_process_io_t stream)
{
    if (!session->request || !session->request->error.empty())
	return;
    struct nirt_request &request = *session->request;
    if (stream == BU_PROCESS_STDERR && request.stderr_closed)
	return;
    int fd = bu_process_fileno(session->subprocess->p, stream);
    int ready = bu_fd_read_ready(fd, 0);
    if (ready == 0 || (ready < 0 && errno == EINTR))
	return;
    char buffer[RT_MAXLINE];
    int count = ready > 0 ? bu_process_read_n(session->subprocess->p,
	    stream, sizeof(buffer), buffer) : -1;
    if (count < 0 && errno == EINTR)
	return;
    if (count > 0) {
	if (stream == BU_PROCESS_STDOUT) {
	    nirt_process_response(request, buffer, (size_t)count);
	} else {
	    request.diagnostics.append(buffer, (size_t)count);
	    if (request.diagnostics.size() > NIRT_DIAGNOSTIC_MAX) {
		request.diagnostics.erase(0, request.diagnostics.size() - NIRT_DIAGNOSTIC_MAX);
		request.diagnostics_truncated = true;
	    }
	}
    } else {
	if (stream == BU_PROCESS_STDERR)
	    request.stderr_closed = true;
	if (session->gedp->ged_delete_io_handler)
	    session->gedp->ged_delete_io_handler(session->subprocess, stream);
	if (stream == BU_PROCESS_STDOUT || count < 0) {
	    session->invalidated = 1;
	    request.error = "NIRT subprocess closed its output before completing the request.\n";
	}
    }
}

static void
nirt_process_stdout(void *data, int)
{
    nirt_process_read((struct ged_nirt_process *)data, BU_PROCESS_STDOUT);
}

static void
nirt_process_stderr(void *data, int)
{
    nirt_process_read((struct ged_nirt_process *)data, BU_PROCESS_STDERR);
}

static bool
nirt_process_write(FILE *input, const std::string &request)
{
#if defined(HAVE_PTHREAD_H) && defined(SIGPIPE)
    /* Suppress only this writer's broken-pipe signal; changing the
     * application's process-wide signal disposition is unsafe here. */
    sigset_t signals, saved, pending;
    if (sigemptyset(&signals) != 0 || sigaddset(&signals, SIGPIPE) != 0 ||
	pthread_sigmask(SIG_BLOCK, &signals, &saved) != 0)
	return false;
    bool was_pending = sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1;
#endif
    bool written = fwrite(request.data(), 1, request.size(), input) == request.size() &&
	fflush(input) == 0;
#if defined(HAVE_PTHREAD_H) && defined(SIGPIPE)
    if (!was_pending && sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1) {
	int received = 0;
	if (sigwait(&signals, &received) != 0)
	    written = false;
    }
    if (pthread_sigmask(SIG_SETMASK, &saved, NULL) != 0)
	written = false;
#endif
    return written;
}

static int
nirt_process_request(struct ged *gedp, struct ged_nirt_process *session,
	const std::vector<std::string> &objects, const struct bu_vls *setup,
	const struct bu_vls *script, int timeout_ms)
{
    if (session->request) {
	bu_vls_printf(gedp->ged_result_str, "A NIRT request is already running.\n");
	return BRLCAD_ERROR;
    }
    struct nirt_request request;
    request.id = ++session->request_id;
    std::ostringstream payload;
    payload.imbue(std::locale::classic());
    payload << NIRT_SERVER_PROTOCOL << ' ' << request.id << ' ' << objects.size() << ' '
	<< bu_vls_strlen(setup) << ' ' << bu_vls_strlen(script) << '\n';
    for (const std::string &object : objects)
	payload << object.size() << '\n' << object;
    payload << bu_vls_cstr(setup) << bu_vls_cstr(script);
    std::string commands = payload.str();

    bu_clbk_t service_events = NULL;
    void *event_data = NULL;
    ged_clbk_get(&service_events, &event_data, gedp, "nirt", BU_CLBK_DURING);
    /* A host may be executing GED on a worker, where installing its GUI
     * handlers would violate toolkit thread ownership. */
#if defined(_WIN32)
    /* Tcl pipe channels buffer subprocess output internally on Windows, so
     * raw reads must use the polling path while Tcl events are serviced. */
    const bool use_handlers = false;
#else
    const char *capability[] = {"io-handlers"};
    const bool use_handlers = service_events &&
	service_events(1, capability, gedp, event_data) > 0 &&
	gedp->ged_create_io_handler && gedp->ged_delete_io_handler;
#endif
    session->request = &request;
    if (use_handlers) {
	gedp->ged_create_io_handler(session->subprocess, BU_PROCESS_STDOUT,
		nirt_process_stdout, session);
	gedp->ged_create_io_handler(session->subprocess, BU_PROCESS_STDERR,
		nirt_process_stderr, session);
    }

    std::atomic<nirt_write_status> write_status{NIRT_WRITE_PENDING};
    std::thread writer;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    try {
	/* Only the writer touches stdin.  A blocked large request must not
	 * prevent stderr draining, cancellation, or the request deadline. */
	writer = std::thread([&]() {
	    write_status.store(nirt_process_write(session->input, commands) ?
		    NIRT_WRITE_COMPLETE : NIRT_WRITE_FAILED, std::memory_order_release);
	});
    } catch (const std::exception &error) {
	request.error = std::string("Unable to start the NIRT request writer: ") + error.what() + "\n";
    }

    while (request.error.empty()) {
	if (service_events && service_events(0, NULL, gedp, event_data) != BRLCAD_OK) {
	    request.error = "NIRT request interrupted.\n";
	    break;
	}
	/* The same readers support clients without an event loop and classic
	 * MGED, where servicing Tcl file events would consume scripted stdin. */
	if (!request.complete)
	    nirt_process_read(session, BU_PROCESS_STDOUT);
	nirt_process_read(session, BU_PROCESS_STDERR);
	nirt_write_status written = write_status.load(std::memory_order_acquire);
	if (written == NIRT_WRITE_FAILED)
	    request.error = "Unable to write the NIRT request.\n";
	else if (request.complete && written == NIRT_WRITE_COMPLETE &&
		(request.stderr_closed || bu_fd_read_ready(bu_process_fileno(
		    session->subprocess->p, BU_PROCESS_STDERR), 0) == 0))
	    break;
	else if (session->subprocess->aborted)
	    request.error = "NIRT request aborted.\n";
	else if (std::chrono::steady_clock::now() >= deadline)
	    request.error = "NIRT request timed out.\n";
	else if (!bu_process_alive(session->subprocess->p) &&
		bu_fd_read_ready(bu_process_fileno(session->subprocess->p,
		    BU_PROCESS_STDOUT), 0) == 0)
	    request.error = "NIRT subprocess exited before completing the request.\n";
	if (request.error.empty())
	    (void)bu_snooze(NIRT_IO_POLL_USEC);
    }
    if (!request.error.empty()) {
	session->invalidated = 1;
	(void)bu_process_terminate(session->subprocess->p);
	session->subprocess->aborted = 1;
    }
    if (writer.joinable())
	writer.join();
    /* Handlers belong to a request, not the idle service lifetime. */
    nirt_process_detach(session);
    session->request = NULL;

    if (request.diagnostics_truncated)
	bu_vls_printf(gedp->ged_result_str, "NIRT diagnostics truncated to the last %zu bytes.\n", NIRT_DIAGNOSTIC_MAX);
    bu_vls_strncat(gedp->ged_result_str, request.diagnostics.data(), request.diagnostics.size());
    if (!request.error.empty()) {
	bu_vls_strcat(gedp->ged_result_str, request.error.c_str());
	nirt_process_close(session);
	return BRLCAD_ERROR;
    }
    size_t output_length = 0;
    for (size_t i = 0; i < request.response.size(); i++) {
	if (request.response[i] == '\r' && i + 1 < request.response.size() &&
	    request.response[i + 1] == '\n')
	    continue;
	request.response[output_length++] = request.response[i];
    }
    request.response.resize(output_length);
    if (DG_QRAY_TEXT(gedp->i->ged_gdp) || request.status != BRLCAD_OK)
	bu_vls_strncat(gedp->ged_result_str, request.response.data(), request.response.size());
    return request.status;
}


static void
nirt_append_output(struct ged *gedp, std::string &pending, const char *data,
	size_t data_len, bool display, bool flush)
{
    if (data_len)
	pending.append(data, data_len);
    size_t line_end = std::string::npos;
    while ((line_end = pending.find('\n')) != std::string::npos) {
	std::string line = pending.substr(0, line_end);
	pending.erase(0, line_end + 1);
	if (display) {
	    struct bu_vls trimmed = BU_VLS_INIT_ZERO;
	    bu_vls_strncpy(&trimmed, line.c_str(), line.size());
	    bu_vls_trimspace(&trimmed);
	    bu_vls_printf(gedp->ged_result_str, "%s\n", bu_vls_cstr(&trimmed));
	    bu_vls_free(&trimmed);
	}
    }

    if (flush && !pending.empty()) {
	if (display) {
	    struct bu_vls trimmed = BU_VLS_INIT_ZERO;
	    bu_vls_strncpy(&trimmed, pending.c_str(), pending.size());
	    bu_vls_trimspace(&trimmed);
	    bu_vls_printf(gedp->ged_result_str, "%s\n", bu_vls_cstr(&trimmed));
	    bu_vls_free(&trimmed);
	}
	pending.clear();
    }
}


static int
nirt_cmd_print(struct ged *gedp, struct nirt_info *np)
{
    if (!gedp || !np || !np->p)
	return BRLCAD_ERROR;

    const int out_fd = bu_process_fileno(np->p, BU_PROCESS_STDOUT);
    const int err_fd = bu_process_fileno(np->p, BU_PROCESS_STDERR);
    bool out_open = (out_fd >= 0);
    bool err_open = (err_fd >= 0);
    bool complete = false;
    std::string out_pending;
    std::string err_pending;
    char buffer[RT_MAXLINE];

    while (!complete || out_open || err_open) {
	bool progressed = false;
	if (out_open && bu_fd_read_ready(out_fd, 0) > 0) {
	    int count = bu_process_read_n(np->p, BU_PROCESS_STDOUT,
		    (int)sizeof(buffer), buffer);
	    if (count > 0)
		nirt_append_output(gedp, out_pending, buffer, (size_t)count,
			DG_QRAY_TEXT(gedp->i->ged_gdp), false);
	    else
		out_open = false;
	    progressed = true;
	}
	if (err_open && bu_fd_read_ready(err_fd, 0) > 0) {
	    int count = bu_process_read_n(np->p, BU_PROCESS_STDERR,
		    (int)sizeof(buffer), buffer);
	    if (count > 0)
		nirt_append_output(gedp, err_pending, buffer, (size_t)count,
			true, false);
	    else
		err_open = false;
	    progressed = true;
	}

	int poll_ret = bu_process_poll(np->p, NULL);
	if (poll_ret < 0)
	    return BRLCAD_ERROR;
	complete = (poll_ret == 1);
	if (complete) {
	    if (out_open && bu_fd_read_ready(out_fd, 0) <= 0)
		out_open = false;
	    if (err_open && bu_fd_read_ready(err_fd, 0) <= 0)
		err_open = false;
	}
	if (!progressed && (!complete || out_open || err_open))
	    (void)bu_snooze(1000);
    }

    nirt_append_output(gedp, out_pending, NULL, 0,
	    DG_QRAY_TEXT(gedp->i->ged_gdp), true);
    nirt_append_output(gedp, err_pending, NULL, 0, true, true);
    return BRLCAD_OK;
}


/**
 * Invoke nirt, optionally using the current view info to drive
 * shot center and direction.
 */
int
ged_nirt_core(struct ged *gedp, int argc, const char *argv[])
{
    // Container holding info common to both setup and printing stages
    struct nirt_info np = {NULL, NULL, NULL, BU_VLS_INIT_ZERO,
	BU_VLS_INIT_ZERO};

    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* we know we're the nirt command */
    argc-=(argc>0); argv+=(argc>0);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* If we don't have the nirt executable, we're out of luck. */
    char nexec_buf[MAXPATHLEN] = {'\0'};
    const char *nexec = bu_dir(nexec_buf, MAXPATHLEN, BU_DIR_BIN, "nirt", BU_DIR_EXT, NULL);
    if (!nexec) {
	bu_vls_printf(gedp->ged_result_str, "ERROR: Unable to find 'nirt' executable.\n");
	return BRLCAD_ERROR;
    }

    /* We will be uniformly freeing all of the main argv contents at the end, so
     * make our own copy of the exec path. */
    char *nirt = bu_strdup(nexec_buf);

    /* Look for options which solely print information to user.  If we have one
     * of those, there's no point in doing the rest of the setup. */
    const char *info_arg = NULL;

    /* To mimic normal option parsing, we want a "last option supplied wins"
     * behavior. */
    for (int i = 0; i < argc; i++) {
	if (BU_STR_EQUAL(argv[i], "-h") ||
		BU_STR_EQUAL(argv[i], "-?") ||
		BU_STR_EQUAL(argv[i], "--help") ||
		BU_STR_EQUAL(argv[i], "-L")) {
	    info_arg = argv[i];
	}
    }

    // If we found something, print and return
    if (info_arg) {
	// load av with request
	const char *av[6] = {NULL};
	av[0] = (const char *)nirt;
	av[1] = info_arg;
	av[2] = "-s";
	av[3] = "-X";
	av[4] = "ged";
	av[5] = NULL;

	bu_process_create(&np.p, (const char **)av, BU_PROCESS_HIDE_WINDOW);
	if (!np.p) {
	    bu_free(nirt, "nirt exec");
	    return BRLCAD_ERROR;
	}

	// open pipes
	np.fp_in = bu_process_file_open(np.p, BU_PROCESS_STDIN);

	/* send quit command to nirt */
	fprintf(np.fp_in, "q\n");
	bu_process_file_close(np.p, BU_PROCESS_STDIN);

	/* Not using the general argv array, so free nirt exec path
	 * individually. */
	bu_free(nirt, "nirt exec");

	nirt_cmd_print(gedp, &np);
	if (!BU_STR_EQUAL(info_arg, "-L"))
	    bu_vls_printf(gedp->ged_result_str,
		    "GED options:\n"
		    "  --reset reset persistent state before this request\n"
		    "  --timeout-ms milliseconds (default %d)\n",
		    NIRT_REQUEST_TIMEOUT_MS);

	int retcode = bu_process_wait_n(&np.p, 0);
	if (retcode != 0)
	    _ged_wait_status(gedp->ged_result_str, retcode);

	dl_set_wflag(gedp->i->ged_gdp->gd_headDisplay, DOWN);

	return BRLCAD_OK;
    }

    /* Doing work with the database - start setting up */
    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);

    // There are two possible sources of settings - the ones we deduce
    // from view state, and the ones we get from the user.  User supplied
    // always overrides deduced, so we first set up the state-based values
    // to serve as defaults and then process the args to get any user
    // overrides.
    //
    // Execution scripts are an exception to the above - user specified
    // options there are additive to what we use, not instead of.
    struct ged_nirt_args args = {NIRT_CLI_OPT_INIT, 0,
	NIRT_REQUEST_TIMEOUT_MS};
    struct nirt_cli_opt_vals &nv = args.nirt;
    np.nv = &nv;

    /* For now, we need to support the deprecated x y z at end of args
     * feature.  Try to be smart about it by skipping this step if all
     * three args at the end aren't valid numbers. */
    int use_input_orig = 0;
    if (argc == 3) {
	int have_xyz = 1;

	// First, see if they are all numbers
	for (int i = 0; i < 3; i++) {
	    fastf_t value;
	    if (!bu_arg_number_from_str(NULL, &value, argv[i])) {
		have_xyz = 0;
		break;
	    }
	}

	// If all three are numbers, assume it is an x y z assignment
	if (have_xyz) {
	    bu_log("WARNING: Specifying center with 'x y z' at the end of the nirt command is deprecated - use the --xyz option instead\n");
	    for (int i = 0; i < 3; i++) {
		fastf_t val;
		bu_arg_number_from_str(NULL, &val, argv[i]);
		nv.center_model[i] = val;
	    }

	    // The last three options are now handled
	    use_input_orig = 1;
	    argc -= 3;
	}
    }

    /* Grab settings from ged_drawable */
    unsigned char rgbc[3];

    /* Odd color */
    rgbc[RED] = gedp->i->ged_gdp->gd_qray_odd_color.r;
    rgbc[GRN] = gedp->i->ged_gdp->gd_qray_odd_color.g;
    rgbc[BLU] = gedp->i->ged_gdp->gd_qray_odd_color.b;
    bu_color_from_rgb_chars(&nv.color_odd, rgbc);
    /* Even color */
    rgbc[RED] = gedp->i->ged_gdp->gd_qray_even_color.r;
    rgbc[GRN] = gedp->i->ged_gdp->gd_qray_even_color.g;
    rgbc[BLU] = gedp->i->ged_gdp->gd_qray_even_color.b;
    bu_color_from_rgb_chars(&nv.color_even, rgbc);
    /* Void color */
    rgbc[RED] = gedp->i->ged_gdp->gd_qray_void_color.r;
    rgbc[GRN] = gedp->i->ged_gdp->gd_qray_void_color.g;
    rgbc[BLU] = gedp->i->ged_gdp->gd_qray_void_color.b;
    bu_color_from_rgb_chars(&nv.color_gap, rgbc);
    /* Ovlp color */
    rgbc[RED] = gedp->i->ged_gdp->gd_qray_overlap_color.r;
    rgbc[GRN] = gedp->i->ged_gdp->gd_qray_overlap_color.g;
    rgbc[BLU] = gedp->i->ged_gdp->gd_qray_overlap_color.b;
    bu_color_from_rgb_chars(&nv.color_ovlp, rgbc);

    const struct bu_arg_schema *shared_schema = nirt_cli_arg_schema();
    size_t common_option_count = 0;
    while (shared_schema->options[common_option_count].shortopt ||
	shared_schema->options[common_option_count].longopt)
	common_option_count++;
    size_t ged_option_count = common_option_count + 2;
    struct bu_arg_option *options = (struct bu_arg_option *)bu_calloc(
	ged_option_count + 1, sizeof(struct bu_arg_option), "GED NIRT options");
    memcpy(options, shared_schema->options,
	common_option_count * sizeof(struct bu_arg_option));
    memcpy(options + common_option_count, ged_nirt_options,
	3 * sizeof(struct bu_arg_option));
    struct bu_arg_schema schema = *shared_schema;
    schema.options = options;

    /* Parse shared NIRT options and GED-only session controls together. */
    if (argc > 0) {
	struct bu_vls parse_msg = BU_VLS_INIT_ZERO;
	int operand_index = bu_arg_schema_parse(&schema, &args, &parse_msg,
		argc, (const char **)argv);
	if (operand_index < 0) {
	    bu_free(options, "GED NIRT options");
	    bu_free(nirt, "nirt exec");
	    nirt_cli_opt_vals_free(&nv);
	    bu_vls_printf(gedp->ged_result_str,
		    "ERROR: option parsing failed: %s.\n",
		    bu_vls_cstr(&parse_msg));
	    bu_vls_free(&parse_msg);
	    return BRLCAD_ERROR;
	}
	argv += operand_index;
	argc -= operand_index;
	bu_vls_free(&parse_msg);
    }
    bu_free(options, "GED NIRT options");
    rt_debug = nv.rt_debug_value;

    int have_user_plotfile = bu_vls_strlen(&nv.plotfile);
    if (!have_user_plotfile) {
	// The user didn't ask us to save the plot file, so we will
	// make a temporary one in the cache and delete it once the
	// run is complete.
	char dir[MAXPATHLEN];
	bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, NULL);
	if (!bu_file_exists(dir, NULL))
	    bu_mkdir(dir);

	bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, "nirt", NULL);
	if (!bu_file_exists(dir, NULL))
	    bu_mkdir(dir);

	struct bu_vls ncachefile = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&ncachefile, "%d_plots.pl", bu_pid());
	bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, "nirt", bu_vls_cstr(&ncachefile), NULL);
	bu_vls_free(&ncachefile);
	bu_vls_sprintf(&nv.plotfile, "%s", dir);
    }

    /* Calculate point from xyz point from which to fire the ray, if it was not
     * explicitly supplied by one of the above. */
    if (VNEAR_ZERO(nv.center_model, VUNITIZE_TOL)) {
	struct bview *bv = gedp->ged_gvp;
	VSET(nv.center_model, -bv->gv_center[MDX], -bv->gv_center[MDY], -bv->gv_center[MDZ]);
	/* Because we are preparing an input for the nirt command line, we need
	 * to convert to local units - lower level logic will be expecting
	 * those units and convert back. */
	VSCALE(nv.center_model, nv.center_model, gedp->dbip->dbi_base2local);
    }

    /* Before launching the process, check if user requested objects other than
     * what is drawn and whether those objects are valid */
    int skip_drawn = 0;
    int invalid_obj = 0;
    for (int i = 0; i < argc; i++) {
	if (argv[i][0] == '-') {
	    /* ignore obvious trailing flag */
	    break;
	}
	if (db_lookup(gedp->dbip, argv[i], 0) != RT_DIR_NULL) {
	    skip_drawn = 1;
	    continue;
	}
	/* It might be a path, not just a solid specifier - try that as well */
	struct db_full_path pp;
	db_full_path_init(&pp);
	if (!db_string_to_path(&pp, gedp->dbip, argv[i])) {
	    skip_drawn = 1;
	    db_free_full_path(&pp);
	    continue;
	}
	db_free_full_path(&pp);
	invalid_obj = 1;
    }
    if (invalid_obj) {
	bu_vls_printf(gedp->ged_result_str, "\nUser specified invalid objects.\n");
	bu_free(nirt, "nirt exec");
	nirt_cli_opt_vals_free(&nv);
	return BRLCAD_ERROR;

    }

    if (args.reset_session && nirt_process_reset(gedp) != BRLCAD_OK) {
	bu_free(nirt, "nirt exec");
	nirt_cli_opt_vals_free(&nv);
	return BRLCAD_ERROR;
    }

    struct ged_nirt_process *process = nirt_process_get(gedp, nirt);
    bu_free(nirt, "nirt exec");
    if (!process) {
	bu_vls_printf(gedp->ged_result_str,
		"Unable to launch the persistent NIRT subprocess.\n");
	nirt_cli_opt_vals_free(&nv);
	return BRLCAD_ERROR;
    }

    if (gedp->i->ged_gdp->gd_qray_cmd_echo)
	bu_vls_printf(gedp->ged_result_str, "nirt --ged-server %s\n",
		gedp->dbip->dbi_filename);

    int rgb[3] = {0, 0, 0};
    struct bu_vls plot_path = BU_VLS_INIT_ZERO;
    bu_vls_printf(&np.setup, "plotfile %s\n",
	    bu_vls_encode(&plot_path, bu_vls_cstr(&nv.plotfile)));
    bu_vls_free(&plot_path);
    bu_color_to_rgb_ints(&nv.color_odd, &rgb[RED], &rgb[GRN], &rgb[BLU]);
    bu_vls_printf(&np.setup, "color odd %d/%d/%d\n", V3ARGS(rgb));
    bu_color_to_rgb_ints(&nv.color_even, &rgb[RED], &rgb[GRN], &rgb[BLU]);
    bu_vls_printf(&np.setup, "color even %d/%d/%d\n", V3ARGS(rgb));
    bu_color_to_rgb_ints(&nv.color_gap, &rgb[RED], &rgb[GRN], &rgb[BLU]);
    bu_vls_printf(&np.setup, "color gap %d/%d/%d\n", V3ARGS(rgb));
    bu_color_to_rgb_ints(&nv.color_ovlp, &rgb[RED], &rgb[GRN], &rgb[BLU]);
    bu_vls_printf(&np.setup, "color overlap %d/%d/%d\n", V3ARGS(rgb));

    // NOTE: user specified -f, if present, will come later in option
    // processing and override these settings.
    if (DG_QRAY_TEXT(gedp->i->ged_gdp)) {

	if (gedp->i->ged_gdp->gd_qray_fmts) {

	    for (int i = 0; gedp->i->ged_gdp->gd_qray_fmts[i].type != (char)0; ++i) {
		struct ged_qray_fmt *d = &gedp->i->ged_gdp->gd_qray_fmts[i];
		bu_vls_printf(&np.setup, "fmt %c %s\n", d->type,
			bu_vls_cstr(&d->fmt));
	    }

	} else {

	    struct bu_vls ged_fmt_file = BU_VLS_INIT_ZERO;
	    bu_vls_sprintf(&ged_fmt_file, "%s/ged.nrt", bu_dir(NULL, 0, BU_DIR_DATA, "nirt", NULL));
	    std::string s;
	    std::ifstream file;
	    file.open(bu_vls_cstr(&ged_fmt_file));
	    while (std::getline(file, s))
		bu_vls_printf(&np.setup, "%s\n", s.c_str());
	    file.close();
	    bu_vls_free(&ged_fmt_file);
	}

    }


    //**************************************************************************
    // Set up the xyz firing point and ray direction.  These will be consistent
    // for all processing unless overridden by user options, so we only need to
    // set them up once at the beginning.
    //**************************************************************************
    struct bu_vls nirt_cmd = BU_VLS_INIT_ZERO;

    // Base our backout setting on the current_center value
    bu_vls_sprintf(&nirt_cmd, "backout %d", (nv.current_center) ? 0 : 1);
    bu_vls_printf(&np.setup, "%s\n", bu_vls_cstr(&nirt_cmd));

    bu_vls_printf(&np.setup, "useair %d\n", nv.use_air);
    const char *overlap_claims[] = {
	"resolve", "rebuild_fastgen", "rebuild_all", "retain"
    };
    if (nv.overlap_claims >= NIRT_CLI_OVLP_RESOLVE &&
	    nv.overlap_claims <= NIRT_CLI_OVLP_RETAIN)
	bu_vls_printf(&np.setup, "overlap_claims %s\n",
		overlap_claims[nv.overlap_claims]);

    if (BU_PTBL_LEN(&nv.attrs)) {
	bu_vls_printf(&np.setup, "attr");
	for (size_t i = 0; i < BU_PTBL_LEN(&nv.attrs); i++)
	    bu_vls_printf(&np.setup, " %s",
		    (const char *)BU_PTBL_GET(&nv.attrs, i));
	bu_vls_printf(&np.setup, "\n");
    }

    // xyz center - either from the view or by user setting
    bu_vls_sprintf(&nirt_cmd, "xyz %0.17f %0.17f %0.17f", V3ARGS(nv.center_model));
    bu_vls_printf(&np.setup, "%s\n", bu_vls_cstr(&nirt_cmd));

    // calculate the ray direction from the view.
    vect_t dir = VINIT_ZERO;
    VMOVEN(dir, gedp->ged_gvp->gv_rotation + 8, 3);
    VSCALE(dir, dir, -1.0);
    bu_vls_sprintf(&nirt_cmd, "dir %0.17f %0.17f %0.17f", V3ARGS(dir));
    bu_vls_printf(&np.setup, "%s\n", bu_vls_cstr(&nirt_cmd));


    /* If we do have user specified objects, append.  Otherwise, pull from the
     * who list */
    std::vector<std::string> objects;
    if (skip_drawn) {
	for (int i = 0; i < argc; i++)
	    objects.push_back(argv[i]);
    } else {
	size_t drawn_cnt = ged_who_argc(gedp);
	char **who_argv = (char **)bu_calloc(drawn_cnt+1, sizeof(char *), "who_argv");
	/* Note - ged_who_argv sets the last vp to (char *)0 */
	drawn_cnt = ged_who_argv(gedp, who_argv, (const char **)&who_argv[drawn_cnt+1]);
	for (size_t i = 0; i < drawn_cnt; i++)
	    objects.push_back(who_argv[i]);
	bu_argv_free(drawn_cnt, who_argv);
    }

    // If we have a script stored in the GED structure, start there
    int have_script = 0;
    if (bu_vls_strlen(&gedp->i->ged_gdp->gd_qray_script)) {
	bu_vls_printf(&np.script, "%s\n",
		bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_script));
	have_script = 1;
    }

    /* If the user specified their own scripts, do the work they have asked for.
     * Otherwise, we do a single shot using the view xyz and dir.
     *
     * If we only got -f scripts, those are for formatting setting and we still
     * need to take a shot ourselves.  Otherwise, allow the user scripts full
     * control over what does or doesn't happen shot wise. */
    if (BU_PTBL_LEN(&nv.init_scripts)) {
	for (size_t i = 0; i < BU_PTBL_LEN(&nv.init_scripts); i++) {
	    const char *escript = (const char *)BU_PTBL_GET(&nv.init_scripts, i);
	    bu_vls_printf(&np.script, "%s\n", escript);
	}
    }
    if (!have_script && !nv.script_set) {
	// User output printing shot.
	// printing is formatted with either nirt default or user specified '-f fmt'
	if (use_input_orig) {
	    bu_vls_printf(gedp->ged_result_str, "\nFiring from (%lf, %lf, %lf)...\n",
		    nv.center_model[X], nv.center_model[Y], nv.center_model[Z]);
	} else {
	    bu_vls_printf(gedp->ged_result_str, "\nFiring from view center...\n");
	}
	bu_vls_printf(&np.script, "s\n");
    }

    bu_vls_free(&nirt_cmd);

    int retcode = nirt_process_request(gedp, process, objects, &np.setup,
	    &np.script, args.request_timeout_ms);
    bu_vls_free(&np.setup);
    bu_vls_free(&np.script);
    if (retcode != BRLCAD_OK) {
	if (!bu_vls_strlen(gedp->ged_result_str))
	    bu_vls_printf(gedp->ged_result_str,
		    "NIRT subprocess request failed or was aborted.\n");
	if (!have_user_plotfile)
	    bu_file_delete(bu_vls_cstr(&nv.plotfile));
	nirt_cli_opt_vals_free(&nv);
	return BRLCAD_ERROR;
    }

    dl_set_wflag(gedp->i->ged_gdp->gd_headDisplay, DOWN);

    /* Whether or not we're doing graphics, if we took a shot we should clear any
     * old objects from prior shots. */
    process->updating_plot = 1;
    if (gedp->new_cmd_forms) {
	struct bview *view = gedp->ged_gvp;
	struct bv_scene_obj *nobj = bv_find_obj(view, bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename));
	if (nobj)
	    bv_obj_put(nobj);
    } else {
	struct directory **dpv;
	struct bu_vls dp_pattern = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&dp_pattern, "%s*", bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename));
	size_t lscnt = db_ls(gedp->dbip, DB_LS_PHONY, bu_vls_cstr(&dp_pattern), &dpv);
	for (size_t i = 0; i < lscnt; i++)
	    dl_erasePathFromDisplay(gedp, dpv[i]->d_namep, 0);
	if (lscnt)
	    bu_free(dpv, "query plot directory entries");
	bu_vls_free(&dp_pattern);
    }

    /* If we're supposed to do graphics, look for the plot file */
    struct bu_list *vlfree = &rt_vlfree;
    if (DG_QRAY_GRAPHICS(gedp->i->ged_gdp) && bu_vls_strlen(&nv.plotfile)) {
	FILE *fp = fopen(bu_vls_cstr(&nv.plotfile), "rb");
	if (fp) {
	    struct bv_vlblock*vbp = bv_vlblock_init(vlfree, 32);
	    fastf_t csize = gedp->ged_gvp->gv_scale * 0.01;
	    int pret = rt_uplot_to_vlist(vbp, fp, csize, gedp->i->ged_gdp->gd_uplotOutputMode);
	    fclose(fp);
	    if (pret < 0) {
		bu_log("Error loading plot data from %s\n", bu_vls_cstr(&nv.plotfile));
	    } else {
		if (gedp->new_cmd_forms) {
		    struct bview *view = gedp->ged_gvp;
		    struct bv_scene_obj *nobj = bv_vlblock_obj(vbp, view, bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename));
		    bu_vls_sprintf(&nobj->s_name, "%s", bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename));
		} else {
		    _ged_cvt_vlblock_to_solids(gedp, vbp, bu_vls_cstr(&gedp->i->ged_gdp->gd_qray_basename), 0);
		}

		bv_vlblock_free(vbp);
	    }
	}
    }
    process->updating_plot = 0;

    /* Delete the plot file, if the user didn't ask for it. */
    if (!have_user_plotfile)
	bu_file_delete(bu_vls_cstr(&nv.plotfile));

    /* Free option memory */
    nirt_cli_opt_vals_free(&nv);

    // Success
    return BRLCAD_OK;
}


int
ged_vnirt_core(struct ged *gedp, int argc, const char *argv[])
{
    int status;
    fastf_t sf = 1.0 * INV_BV;
    vect_t view_ray_orig;
    vect_t center_model;
    double scan[3];
    struct bu_vls x_vls = BU_VLS_INIT_ZERO;
    struct bu_vls y_vls = BU_VLS_INIT_ZERO;
    struct bu_vls z_vls = BU_VLS_INIT_ZERO;
    char **av;
    static const char *usage = "vnirt options vX vY";

    GED_CHECK_DATABASE_OPEN(gedp, BRLCAD_ERROR);
    GED_CHECK_DRAWABLE(gedp, BRLCAD_ERROR);
    GED_CHECK_VIEW(gedp, BRLCAD_ERROR);
    GED_CHECK_ARGC_GT_0(gedp, argc, BRLCAD_ERROR);

    /* initialize result */
    bu_vls_trunc(gedp->ged_result_str, 0);

    /* must be wanting help */
    if (argc == 1) {
	bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	return GED_HELP;
    }

    if (argc < 3) {
	bu_vls_printf(gedp->ged_result_str, "Usage: %s %s", argv[0], usage);
	return BRLCAD_ERROR;
    }

    /*
     * The last two arguments are expected to be x, y in view
     * coordinates.  It is also assumed that view z will be the front
     * of the viewing cube.  These coordinates are converted to x, y,
     * z in model coordinates and then converted to local units before
     * being handed to nirt. All other arguments are passed straight
     * through to nirt.
     */
    if (sscanf(argv[argc-2], "%lf", &scan[X]) != 1 ||
	sscanf(argv[argc-1], "%lf", &scan[Y]) != 1) {
	return BRLCAD_ERROR;
    }
    scan[Z] = BV_MAX;
    argc -= 2;

    av = (char **)bu_calloc(1, sizeof(char *) * (argc + 5), "gd_vnirt_cmd: av");

    /* Calculate point from which to fire ray. */
    VSCALE(view_ray_orig, scan, sf);
    MAT4X3PNT(center_model, gedp->ged_gvp->gv_view2model, view_ray_orig);
    /* Initial center_model value will be in base units, and main nirt
     * evaluation path assumes inputs are in local units, so convert. */
    VSCALE(center_model, center_model, gedp->dbip->dbi_base2local);

    bu_vls_printf(&x_vls, "%lf", center_model[X]);
    bu_vls_printf(&y_vls, "%lf", center_model[Y]);
    bu_vls_printf(&z_vls, "%lf", center_model[Z]);

    av[0] = bu_strdup("nirt");

    /* pass modified coordinates to nirt */
    av[1] = bu_strdup("--xyz");
    av[2] = bu_vls_addr(&x_vls);
    av[3] = bu_vls_addr(&y_vls);
    av[4] = bu_vls_addr(&z_vls);

    /* pass remaining arguments to ged nirt command */
    int i = 0;
    for (i = 1; i < argc; ++i)
	av[i+4] = (char *)argv[i];

    av[i] = (char *)NULL;

    status = ged_nirt_core(gedp, argc + 4, (const char **)av);

    bu_free(av[0], "av0");
    bu_free(av[1], "av1");
    bu_vls_free(&x_vls);
    bu_vls_free(&y_vls);
    bu_vls_free(&z_vls);
    bu_free((void *)av, "ged_vnirt_core: av");
    av = NULL;

    return status;
}

#include "../include/plugin.h"

#define GED_NIRT_COMMANDS(X, XID) \
    X(nirt, ged_nirt_core, GED_CMD_DEFAULT, &nirt_command_schema) \
    X(query_ray, ged_nirt_core, GED_CMD_DEFAULT, &nirt_command_schema) \
    X(vnirt, ged_vnirt_core, GED_CMD_DEFAULT, &nirt_command_schema) \
    X(vquery_ray, ged_vnirt_core, GED_CMD_DEFAULT, &nirt_command_schema) \

GED_DECLARE_COMMAND_SET_WITH_NATIVE_SCHEMA(GED_NIRT_COMMANDS)
GED_DECLARE_PLUGIN_MANIFEST_WITH_NATIVE_SCHEMA("libged_nirt", 1, GED_NIRT_COMMANDS)

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
