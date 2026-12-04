/*                         D I R E N T . C
 * BRL-CAD
 *
 * Copyright (c) 2001-2026 United States Government as represented by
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

#include "bu/file.h"
#include "bu/path.h"
#include "bu/malloc.h"
#include "bu/ptbl.h"
#include "bu/sort.h"
#include "bu/str.h"
#include "uce-dirent.h"


static int
cmpdir(const void *a, const void *b, void *UNUSED(context))
{
    return (bu_strcmp(*(const char **)a, *(const char **)b));
}


size_t
bu_file_list(const char *path, const char *pattern, char ***files)
{
    size_t filecount = 0;
    struct bu_ptbl names = BU_PTBL_INIT_ZERO;
    DIR *dir = opendir(path);
    struct dirent *dp = NULL;

    /* Entries may change while the directory is being read.  Collect names
     * and count them in the same pass so the array matches its count. */
    while (dir && (dp = readdir(dir)) != NULL) {
	if (pattern && pattern[0] && bu_path_match(pattern, dp->d_name, 0))
	    continue;
	if (files)
	    bu_ptbl_ins(&names, (long *)bu_strdup(dp->d_name));
	++filecount;
    }
    if (dir)
	(void)closedir(dir);

    if (files) {
	*files = (char **)bu_calloc(filecount+1, sizeof(char *), "files alloc");
	for (size_t i = 0; i < filecount; ++i)
	    (*files)[i] = (char *)BU_PTBL_GET(&names, i);
	bu_ptbl_free(&names);
	bu_sort(*files, filecount, sizeof(char *), cmpdir, NULL);
    }

    return filecount;
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
