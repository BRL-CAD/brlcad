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

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

#include "bio.h"
#include "bu/app.h"
#include "bu/datetime.h"
#include "bu/env.h"
#include "bu/file.h"
#include "bu/interrupt.h"
#include "bu/process.h"
#include "bu/snooze.h"
#include "bu/str.h"
#include "ged.h"
#include "tclcad.h"
#include "wdb.h"

static const int REQUEST_TIMEOUT_MS = 5000;
/* Loading a new server and its DLLs can dominate a request on busy hosts. */
#if defined(_WIN32)
static const int STARTUP_TIMEOUT_MS = 20000;
#else
static const int STARTUP_TIMEOUT_MS = REQUEST_TIMEOUT_MS;
#endif
static const int FAILURE_TIMEOUT_MS = 1000;
static const int FAILURE_LIMIT_MS = 3000;
static const int FRAGMENT_DELAY_USEC = 1000;
static const int CANCEL_AFTER_EVENTS = 5;
static const size_t LARGE_PAYLOAD_SIZE = 2 * 1024 * 1024;
static const char SUCCESS[] = "READY\n";

static void
check(bool condition, const char *message)
{
    if (!condition)
	bu_exit(EXIT_FAILURE, "nirt I/O: %s\n", message);
}

static bool
read_bytes(size_t length, std::string *result = nullptr)
{
    char buffer[4096];
    while (length) {
	size_t wanted = length < sizeof(buffer) ? length : sizeof(buffer);
	size_t count = fread(buffer, 1, wanted, stdin);
	if (!count)
	    return false;
	if (result)
	    result->append(buffer, count);
	length -= count;
    }
    return true;
}

static bool
read_request(unsigned long long &id, std::string &script)
{
    char header[256];
    size_t objects = 0, setup_length = 0, script_length = 0;
    if (!bu_fgets(header, sizeof(header), stdin) ||
	sscanf(header, "NIRT1 %llu %zu %zu %zu", &id, &objects,
	    &setup_length, &script_length) != 4)
	return false;
    for (size_t i = 0; i < objects; i++) {
	size_t length = 0;
	if (!bu_fgets(header, sizeof(header), stdin) ||
	    sscanf(header, "%zu", &length) != 1 || !read_bytes(length))
	    return false;
    }
    script.clear();
    return read_bytes(setup_length) && read_bytes(script_length, &script);
}

static int
stall_server()
{
    /* The client must terminate us well before this safety limit. */
    bu_snooze(BU_SEC2USEC(30));
    return EXIT_FAILURE;
}

static int
fake_server()
{
    const char *mode = getenv("NIRT_IO_TEST_MODE");
    if (!mode)
	return EXIT_FAILURE;
    (void)setmode(fileno(stdin), O_BINARY);
    (void)setmode(fileno(stdout), O_BINARY);
    const char *requested_mode = mode;
    if (BU_STR_EQUAL(mode, "stderr-pressure")) {
	std::string diagnostic(LARGE_PAYLOAD_SIZE, 'D');
	fwrite(diagnostic.data(), 1, diagnostic.size(), stderr);
	fprintf(stderr, "diagnostic-tail\n");
	fflush(stderr);
    } else if (!BU_STR_EQUAL(mode, "fragmented") && !BU_STR_EQUAL(mode, "empty")) {
	/* Acknowledge startup normally before injecting the fault. */
	mode = "ready";
    }
    unsigned long long id = 0;
    std::string script;
    while (read_request(id, script)) {
	if (BU_STR_EQUAL(mode, "stalled"))
	    return stall_server();
	if (script.find("\nq\n") != std::string::npos || script == "q\n")
	    return EXIT_FAILURE;
	if (BU_STR_EQUAL(mode, "wrong-id"))
	    ++id;
	size_t length = BU_STR_EQUAL(mode, "empty") ? 0 : sizeof(SUCCESS) - 1;
	if (BU_STR_EQUAL(mode, "oversized"))
	    length = std::numeric_limits<size_t>::max();
	char header[256];
	snprintf(header, sizeof(header), "NIRT1 %llu 0 %zu\n", id, length);
	if (BU_STR_EQUAL(mode, "fragmented")) {
	    for (const char *byte = header; *byte; byte++) {
		fputc(*byte, stdout);
		fflush(stdout);
		bu_snooze(FRAGMENT_DELAY_USEC);
	    }
	} else {
	    fprintf(stdout, "%s", header);
	}
	if (BU_STR_EQUAL(mode, "truncated")) {
	    fputc(SUCCESS[0], stdout);
	    fflush(stdout);
	    return EXIT_SUCCESS;
	}
	if (length && !BU_STR_EQUAL(mode, "oversized")) {
	    for (size_t i = 0; i < sizeof(SUCCESS) - 1; i++) {
		fputc(SUCCESS[i], stdout);
		fflush(stdout);
		if (BU_STR_EQUAL(mode, "fragmented"))
		    bu_snooze(FRAGMENT_DELAY_USEC);
	    }
	}
	fflush(stdout);
	mode = requested_mode;
	/* Leave the next request in the pipe to exercise a blocked write. */
	if (BU_STR_EQUAL(mode, "blocked-writer"))
	    return stall_server();
    }
    return EXIT_SUCCESS;
}

struct event_state {
    ged_io_func_t output_callback = nullptr;
    ged_io_func_t error_callback = nullptr;
    void *output_data = nullptr;
    void *error_data = nullptr;
    int callbacks = 0;
    int events = 0;
    bool cancel = false;
};

static void
output_ready(void *data, int mask)
{
    auto *state = (struct event_state *)data;
    ++state->callbacks;
    state->output_callback(state->output_data, mask);
}

static void
error_ready(void *data, int mask)
{
    auto *state = (struct event_state *)data;
    ++state->callbacks;
    state->error_callback(state->error_data, mask);
}

static void
create_handler(struct ged_subprocess *process, bu_process_io_t stream,
	ged_io_func_t callback, void *data)
{
    auto *state = (struct event_state *)process->gedp->ged_refresh_clientdata;
    if (stream == BU_PROCESS_STDOUT) {
	state->output_callback = callback;
	state->output_data = data;
	tclcad_create_io_handler(process, stream, output_ready, state);
    } else {
	state->error_callback = callback;
	state->error_data = data;
	tclcad_create_io_handler(process, stream, error_ready, state);
    }
}

static int
service_events(int argc, const char **argv, void *, void *data)
{
    if (argc == 1 && BU_STR_EQUAL(argv[0], "io-handlers"))
	return 1;
    auto *state = (struct event_state *)data;
    ++state->events;
    Tcl_DoOneEvent(TCL_FILE_EVENTS | TCL_DONT_WAIT);
    return state->cancel && state->events >= CANCEL_AFTER_EVENTS ? BRLCAD_ERROR : BRLCAD_OK;
}

static int
query(struct ged *gedp, int timeout_ms = REQUEST_TIMEOUT_MS,
	bool large = false)
{
    std::string timeout = std::to_string(timeout_ms);
    std::string script = large ? "#" + std::string(LARGE_PAYLOAD_SIZE, 'S') : "xyz 0 0 0";
    const char *arguments[] = {"nirt", "--timeout-ms", timeout.c_str(),
	"-e", script.c_str(), "ball.r"};
    return ged_exec(gedp, 6, arguments);
}

static void
abort_server(struct ged *gedp)
{
    const char *arguments[] = {"process", "gabort", "nirt*"};
    check(ged_exec(gedp, 3, arguments) == BRLCAD_OK, "could not stop test server");
}

static void
mode(struct ged *gedp, const char *value)
{
    abort_server(gedp);
    check(bu_setenv("NIRT_IO_TEST_MODE", value, 1) == 0, "could not select test mode");
}

static void
start_server(struct ged *gedp, const char *test_mode, const char *expected = SUCCESS)
{
    mode(gedp, test_mode);
    int status = query(gedp, STARTUP_TIMEOUT_MS);
    const char *result = bu_vls_cstr(gedp->ged_result_str);
    if (status != BRLCAD_OK || !BU_STR_EQUAL(result, expected))
	bu_exit(EXIT_FAILURE, "nirt I/O: %s startup result (%d): [%s]\n",
		test_mode, status, result);
}

static int
server_pid(struct ged *gedp)
{
    check(BU_PTBL_LEN(&gedp->ged_subp) == 1, "expected one persistent server");
    auto *process = (struct ged_subprocess *)BU_PTBL_GET(&gedp->ged_subp, 0);
    check(!process->stdin_active && !process->stdout_active && !process->stderr_active,
	"idle server retained request I/O handlers");
    return bu_process_pid(process->p);
}

enum class request_action { normal, large_write, cancel };

static void
expect_failure(struct ged *gedp, const char *test_mode, const char *message,
	request_action action = request_action::normal)
{
    /* The first reply also verifies recovery from the preceding failure.
     * Time or cancel only the second request on this persistent session. */
    start_server(gedp, test_mode);
    auto *events = (struct event_state *)gedp->ged_refresh_clientdata;
    events->events = 0;
    events->cancel = action == request_action::cancel;
    int64_t start = bu_gettime();
    check(query(gedp, FAILURE_TIMEOUT_MS, action == request_action::large_write) == BRLCAD_ERROR,
	"invalid request unexpectedly succeeded");
    if (!strstr(bu_vls_cstr(gedp->ged_result_str), message)) {
	bu_log("%s result (expected %s): %s\n", test_mode, message,
		bu_vls_cstr(gedp->ged_result_str));
	check(false, "request did not report the expected error");
    }
    check(bu_gettime() - start < (int64_t)FAILURE_LIMIT_MS * 1000,
	"failed request did not return promptly");
    check(BU_PTBL_LEN(&gedp->ged_subp) == 0, "failed server was not reaped");
    events->cancel = false;
}

int
main(int argc, char **argv)
{
    if (argc > 1 && BU_STR_EQUAL(argv[1], "--ged-server"))
	return fake_server();
    bu_setprogname(argv[0]);
#ifdef SIGPIPE
    (void)signal(SIGPIPE, SIG_DFL);
#endif
    Tcl_FindExecutable(argv[0]);
    Tcl_Interp *interp = Tcl_CreateInterp();
    check(interp != nullptr, "could not create event-loop interpreter");
    char path[MAXPATHLEN] = {0};
    FILE *temp = bu_temp_file(path, sizeof(path));
    check(temp != nullptr, "could not create database path");
    fclose(temp);
    struct rt_wdb *database = wdb_fopen(path);
    point_t center = {0, 0, 0};
    check(database != nullptr && mk_sph(database, "ball.s", center, 1) == 0 &&
	mk_region1(database, "ball.r", "ball.s", NULL, NULL, NULL) == 0,
	"could not create test geometry");
    wdb_close(database);
    struct ged *gedp = ged_open("db", path, 1);
    check(gedp != nullptr, "could not open GED context");
    check(ged_cmd_exists("nirt"), "NIRT GED command was not loaded");
    check(bu_setenv("BRLCAD_ROOT", NIRT_IO_TEST_ROOT, 1) == 0,
	"could not select the fake NIRT server root");
    struct event_state events;
    auto *io_data = tclcad_create_io_data();
    io_data->interp = interp;
    io_data->io_mode = TCL_READABLE;
    gedp->ged_io_data = io_data;
    gedp->ged_refresh_clientdata = &events;
    gedp->ged_create_io_handler = create_handler;
    gedp->ged_delete_io_handler = tclcad_delete_io_handler;
    ged_clbk_set(gedp, "nirt", BU_CLBK_DURING, service_events, &events);

    start_server(gedp, "fragmented");
#if !defined(_WIN32)
    check(events.callbacks > 0, "Tcl I/O callbacks were never serviced");
#endif
    int pid = server_pid(gedp);
    check(query(gedp) == BRLCAD_OK && server_pid(gedp) == pid,
	"completed query did not reuse the server");
    check(query(gedp, 0) == BRLCAD_ERROR &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "--timeout-ms must be positive"),
	"zero request timeout was accepted");
    check(query(gedp, -1) == BRLCAD_ERROR &&
	strstr(bu_vls_cstr(gedp->ged_result_str), "--timeout-ms must be positive"),
	"negative request timeout was accepted");
    start_server(gedp, "empty", "");
    mode(gedp, "stderr-pressure");
    int pressure_status = query(gedp, STARTUP_TIMEOUT_MS, true);
    const char *pressure_result = bu_vls_cstr(gedp->ged_result_str);
    if (pressure_status != BRLCAD_OK || !strstr(pressure_result, "diagnostic-tail") ||
	    !strstr(pressure_result, SUCCESS)) {
	size_t result_length = bu_vls_strlen(gedp->ged_result_str);
	bu_log("stderr pressure result (%d, %zu bytes): [%s]\n", pressure_status,
		result_length, pressure_result + (result_length > 256 ? result_length - 256 : 0));
    }
    check(pressure_status == BRLCAD_OK &&
	strstr(pressure_result, "diagnostic-tail") && strstr(pressure_result, SUCCESS),
	"stderr pressure blocked request writing or hid its response");

    expect_failure(gedp, "wrong-id", "Invalid NIRT");
    expect_failure(gedp, "oversized", "Invalid NIRT");
    expect_failure(gedp, "truncated", "completing the request");
    expect_failure(gedp, "stalled", "timed out");
    expect_failure(gedp, "blocked-writer", "timed out", request_action::large_write);
    expect_failure(gedp, "stalled", "interrupted", request_action::cancel);
    start_server(gedp, "fragmented");
    check(query(gedp) == BRLCAD_OK, "cancellation did not permit a later query");
    ged_close(gedp);
    tclcad_destroy_io_data(io_data);
    Tcl_DeleteInterp(interp);
    check(bu_file_delete(path), "test database remains open");
    return EXIT_SUCCESS;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// End:
// ex: shiftwidth=4 tabstop=8
