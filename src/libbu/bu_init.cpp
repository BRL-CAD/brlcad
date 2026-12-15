/*                     B U _ I N I T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2019-2026 United States Government as represented by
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
/** @file init.c
 *
 * Sole purpose of this file is to capture status and aspects of an
 * application and the application's environment when first run such
 * as initial working directory and available memory.  That is, it's
 * intended to be reflective, not generative or conditional logic.
 *
 * Please do NOT add application-specific logic here.
 *
 * NOTE: as this init is global to ALL applications before main(),
 * care must be taken to not write to STDOUT or STDERR or app output
 * may be corrupted, signals can be raised, or worse.
 *
 */

#include "common.h"

#include "bu/defines.h"
#include "bu/app.h"
#include "bu/parallel.h"
#include "bu/dylib.h"

/* These ARE exported outside LIBBU */
int BU_SEM_GENERAL = BU_SEM_ID_GENERAL;
int BU_SEM_SYSCALL = BU_SEM_ID_SYSCALL;
int BU_SEM_MAPPEDFILE = BU_SEM_ID_MAPPEDFILE;

/* These ARE NOT exported outside LIBBU */
extern "C" int BU_SEM_DATETIME;
extern "C" int BU_SEM_DIR;
extern "C" int BU_SEM_LOG_HOOK;
extern "C" int BU_SEM_THREAD;

extern "C" int bu_bomb_failsafe_init(void);


static void
libbu_init(void)
{
    char iwd[MAXPATHLEN] = {0};

    bu_getiwd(iwd, MAXPATHLEN);

    /* Reserve the memory bu_bomb() releases to report an allocation
     * failure.  Doing it once here keeps bu_malloc() free of a
     * first-call check that would need its own lock.
     */
    (void)bu_bomb_failsafe_init();
}


static void
libbu_clear(void)
{
    (void)bu_dlunload();
}


struct libbu_initializer {
    /* constructor */
    libbu_initializer() {
	libbu_init();
    }
    /* destructor */
    ~libbu_initializer() {
	libbu_clear();
    }
};

static libbu_initializer LIBBU;


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
