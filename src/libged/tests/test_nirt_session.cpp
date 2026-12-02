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

#include <cstdlib>
#include <cstring>

#include "bu/app.h"
#include "bu/log.h"
#include "ged.h"

static void
check(bool condition, const char *message)
{
    if (!condition) {
	bu_log("nirt session: %s\n", message);
	exit(EXIT_FAILURE);
    }
}

static int
nirt_request(struct ged *gedp, const char *request)
{
    const char *argv[2] = {"nirt", request};
    return ged_exec(gedp, 2, argv);
}

static int
nirt_exec(struct ged *gedp, const char *script)
{
    const char *argv[3] = {"nirt", "--ged-session-exec", script};
    return ged_exec(gedp, 3, argv);
}

int
main(int, char **argv)
{
    bu_setprogname(argv[0]);
    struct ged *gedp = ged_open("inmem", "0", 0);
    check(gedp != NULL, "could not create GED context");

    check(nirt_request(gedp, "--ged-session-init") == BRLCAD_OK,
	    "initialization failed");
    check(nirt_exec(gedp, "useair 1") == BRLCAD_OK,
	    "state update failed");
    check(nirt_exec(gedp, "useair") == BRLCAD_OK,
	    "state query failed");
    check(BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), "use_air = 1\n"),
	    "state did not persist between commands");

    check(nirt_request(gedp, "--ged-session-attach") == BRLCAD_OK,
	    "database attachment failed");
    check(nirt_exec(gedp, "not_a_nirt_command") == BRLCAD_ERROR,
	    "invalid command did not fail");
    check(nirt_exec(gedp, "q") == GED_EXIT,
	    "quit did not request exit");

    ged_close(gedp);
    return EXIT_SUCCESS;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// End:
// ex: shiftwidth=4 tabstop=8
