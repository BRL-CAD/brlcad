/*              F A C E T I Z E _ P R O C E S S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * 3. The name of the author may not be used to endorse or promote
 * products derived from this software without specific prior written
 * permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS
 * OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
 * GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER
 * IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 * IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
/** @file facetize/tests/process.cpp
 *
 * Tests that stopping a facetize worker keeps the last messages it sent.
 * The test program runs itself as the worker.
 */

#include "common.h"

#include <cstdio>
#include <string>
#include <vector>

#include "bu/app.h"
#include "bu/log.h"
#include "bu/process.h"
#include "bu/snooze.h"
#include "bu/str.h"
#include "../facetize_process.h"
#include "../ged_facetize.h"

static const char WORKER_MODE[] = "--worker";
static const int OUTPUT_TIMEOUT_MSEC = 30000;
static const int WORKER_WAIT_SEC = 60;
static int failures = 0;


/* The process code logs worker diagnostics through libged, which this test
 * doesn't link. */
void
facetize_log(struct _ged_facetize_state *UNUSED(s), int UNUSED(msg_level),
	const char *UNUSED(fmt), ...)
{
}


static void
expect(bool condition, const char *message)
{
    if (condition)
	return;
    bu_log("FAIL: %s\n", message);
    failures++;
}


static int
run_worker(void)
{
    FacetizeWorkerServer server(stdin, stdout);
    if (!server.send_write_started())
	return 1;
    (void)bu_snooze(BU_SEC2USEC(WORKER_WAIT_SEC));
    return 0;
}


/* A worker that is stopped before its output was read, as happens when a write
 * times out, must still be known to have started writing. */
static void
test_stop_keeps_final_messages(const std::vector<std::string> &command)
{
    struct bu_process *process = NULL;
    FILE *input = NULL;
    FacetizeWorkerClient channel;
    if (facetize_process_start(&process, &input, channel, command, "",
	    WORKER_MODE) != BRLCAD_OK) {
	expect(false, "start worker");
	return;
    }
    expect(bu_fd_read_ready(bu_process_fileno(process, BU_PROCESS_STDOUT),
	    OUTPUT_TIMEOUT_MSEC) > 0, "worker sends output");

    FacetizeWorkerStatus status;
    (void)facetize_process_stop(NULL, &process, input, channel, true, &status);
    expect(status.write_started, "stopping a worker keeps its write start");
    expect(!status.result_received, "a stopped worker has no result");
}


int
main(int argc, const char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 2) {
	bu_log("Usage: %s path-to-this-program\n", argv[0]);
	return 1;
    }
    if (BU_STR_EQUAL(argv[1], WORKER_MODE))
	return run_worker();

    test_stop_keeps_final_messages({argv[1]});
    if (!failures)
	bu_log("facetize process tests passed\n");
    return failures ? 1 : 0;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
