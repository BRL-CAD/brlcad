/*                     D B _ V E R S I O N . C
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

#include "bu/app.h"
#include "bu/file.h"
#include "rt/db4.h"
#include "raytrace.h"


static int
test_invalid_v4_units(void)
{
    unsigned char data[sizeof(union record)] = {0};
    char path[MAXPATHLEN] = {0};
    struct db_i *dbip;
    FILE *fp;
    int version;
    int directory_status;

    fp = bu_temp_file(path, sizeof(path));
    if (!fp)
	return 1;

    data[0] = ID_IDENT;
    data[1] = ID_MI_UNIT + 1;
    data[2] = ID_VERSION[0];
    data[3] = ID_VERSION[1];
    if (fwrite(data, sizeof(data), 1, fp) != 1) {
	fclose(fp);
	bu_file_delete(path);
	return 1;
    }
    fclose(fp);

    dbip = db_open(path, DB_OPEN_READONLY);
    if (dbip == DBI_NULL) {
	bu_file_delete(path);
	return 1;
    }

    version = db_version(dbip);
    directory_status = db_dirbuild(dbip);
    db_close(dbip);
    bu_file_delete(path);
    if (version != -1 || directory_status != -1) {
	bu_log("v4 header with invalid units was not rejected\n");
	return 1;
    }
    return 0;
}

static int
test_v4_header(void)
{
    char path[MAXPATHLEN] = {0};
    struct db_i *dbip;
    FILE *fp;
    int version;

    fp = bu_temp_file(path, sizeof(path));
    if (!fp)
	return 1;
    fclose(fp);
    bu_file_delete(path);

    dbip = db_create(path, 4);

    if (dbip == DBI_NULL) {
	bu_file_delete(path);
	return 1;
    }
    db_close(dbip);

    dbip = db_open(path, DB_OPEN_READONLY);
    if (dbip == DBI_NULL) {
	bu_file_delete(path);
	return 1;
    }
    version = db_version(dbip);
    db_close(dbip);
    bu_file_delete(path);

    if (version != 4) {
	bu_log("valid v4 header incorrectly reported database version %d\n", version);
	return 1;
    }

    return 0;
}


int
main(int UNUSED(argc), const char **argv)
{
    int failures = 0;

    bu_setprogname(argv[0]);
    failures += test_invalid_v4_units();
    failures += test_v4_header();

    return failures;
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
