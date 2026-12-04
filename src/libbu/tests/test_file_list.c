/*                         T E S T _ F I L E _ L I S T . C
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

#include "common.h"

#include <stddef.h>

#include "bu/app.h"
#include "bu/exit.h"
#include "bu/file.h"
#include "bu/str.h"

/* Model files disappearing between directory opens without relying on
 * scheduler timing.  Compile the implementation with controlled directory
 * operations; allocations, matching and sorting still use libbu. */
#define LIBBU_UCE_DIRENT_H

struct dirent {
    const char *d_name;
};

typedef struct {
    size_t index;
    size_t opens;
    struct dirent entry;
} DIR;

static DIR listing;

static DIR *
opendir(const char *UNUSED(path))
{
    listing.index = 0;
    ++listing.opens;
    return &listing;
}

static struct dirent *
readdir(DIR *dir)
{
    const char *names[] = {"entry_b", "entry_a"};
    size_t count = sizeof(names) / sizeof(names[0]);

    if (dir->opens > 1)
	--count;
    if (dir->index == count)
	return NULL;
    dir->entry.d_name = names[dir->index++];
    return &dir->entry;
}

static int
closedir(DIR *UNUSED(dir))
{
    return 0;
}

#define bu_file_list test_file_list
#include "../dirent.c"
#undef bu_file_list


int
main(int UNUSED(argc), char **argv)
{
    char **files = NULL;
    bu_setprogname(argv[0]);

    const size_t expected_count = 2;
    size_t count = test_file_list("directory", "entry_*", &files);
    if (count != expected_count || !files || !files[0] || !files[1] ||
	!BU_STR_EQUAL(files[0], "entry_a") ||
	!BU_STR_EQUAL(files[1], "entry_b") || files[count])
	bu_exit(1, "Directory listing did not return the entries it counted\n");
    bu_argv_free(count, files);

    listing.opens = 0;
    if (test_file_list("directory", "entry_*", NULL) != expected_count)
	bu_exit(1, "Count-only directory listing failed\n");

    listing.opens = 0;
    count = test_file_list("directory", "missing_*", &files);
    if (count || !files || files[0])
	bu_exit(1, "Empty directory listing is not null-terminated\n");
    bu_argv_free(count, files);

    return 0;
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
