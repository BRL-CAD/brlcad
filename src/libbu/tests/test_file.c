/*                     T E S T _ F I L E . C
 * BRL-CAD
 *
 * Copyright (c) 2011-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above
 * copyright notice, this list of conditions and the following
 * disclaimer in the documentation and/or other materials provided
 * with the distribution.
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
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "common.h"

#include <string.h>
#ifdef HAVE_SYS_STAT_H
#  include <sys/stat.h>
#endif
#ifdef HAVE_WINDOWS_H
#  include <direct.h>
#endif
#include <errno.h>
#include "bu.h"
#include "bio.h"


static void
cleanup(const char *dir, int file_cnt)
{
    struct bu_vls fname = BU_VLS_INIT_ZERO;

    for (int i = 1; i < file_cnt+1; i++) {
	bu_vls_sprintf(&fname, "%s/bu_file_%d", dir, i);
	const char *file = bu_vls_cstr(&fname);

	if (bu_file_exists(file, NULL)) {
	    (void)bu_file_delete(file);
	}

	/* file still exists post-delete */
	if (bu_file_exists(file, NULL)) {
	    bu_exit(1, "[FAIL] test file %s was deleted but still exists\n", file);
	}
    }

    if (bu_file_exists(dir, NULL)) {
	(void)bu_file_delete(dir);
    }

    return;
}


static void
test_file_large_offsets(void)
{
    if (sizeof(b_off_t) < sizeof(int64_t))
	return;

    /* Cross the 32-bit boundary without allocating a large file. */
    const b_off_t large_offset = (b_off_t)((uint64_t)UINT32_MAX + 1);
    char filepath[MAXPATHLEN] = {0};
    FILE *fp = bu_temp_file(filepath, MAXPATHLEN);
    if (!fp)
	bu_exit(1, "[FAIL] unable to open temporary file for offset tests\n");

    if (bu_fseek(fp, large_offset, SEEK_SET) != 0 ||
	    bu_ftell(fp) != large_offset)
	bu_exit(1, "[FAIL] stream positioning truncated a large offset\n");
    if (fputc(0, fp) == EOF || fflush(fp) != 0 ||
	    bu_file_size(filepath) != large_offset + 1)
	bu_exit(1, "[FAIL] file size truncated a large offset\n");
    if (bu_fseek(fp, 0, SEEK_SET) != 0 ||
	    bu_lseek(fileno(fp), large_offset, SEEK_SET) != large_offset)
	bu_exit(1, "[FAIL] descriptor positioning truncated a large offset\n");
    if (fclose(fp) != 0)
	bu_exit(1, "[FAIL] unable to close offset test file\n");
    if (!bu_file_delete(filepath))
	bu_exit(1, "[FAIL] unable to delete offset test file\n");
}


static int
completion_filter(const char *candidate, const void *data)
{
    int *calls = (int *)data;

    (*calls)++;
    return !(BU_STR_EQUAL(candidate, "bu_file_test_dir/bu_file_1") ||
	BU_STR_EQUAL(candidate, "bu_file_test_dir/bu_file_10"));
}


int
main(int ac, char *av[])
{
    int ret = 0;
    FILE *fp = NULL;
    int file_cnt = 1024; /* arbitrarily "a lot" of files */
    struct bu_vls fname = BU_VLS_INIT_ZERO;
    struct bu_vls fname2 = BU_VLS_INIT_ZERO;
    const char *tdir = "bu_file_test_dir";

    // Normally this file is part of bu_test, so only set this if it
    // looks like the program name is still unset.
    if (bu_getprogname()[0] == '\0')
	bu_setprogname(av[0]);

    if (ac != 1)
	bu_exit(1, "Usage: %s \n", av[0]);

    test_file_large_offsets();

    /* make sure output dir doesn't exist, previous interruption */
    cleanup(tdir, file_cnt);

#ifdef HAVE_WINDOWS_H
    ret = _mkdir(tdir);
#else
    ret = mkdir(tdir, S_IRWXU);
#endif

    /* make sure can create an output directory */
    if (ret != 0 && !bu_file_exists(tdir, NULL)) {
	bu_exit(ret, "%s [FAIL] - could not make \"%s\" directory\n", av[0], tdir);
    }
    if (!bu_file_directory(tdir)) {
	bu_exit(1, "%s [FAIL] %s is not recognized as a directory\n", av[0], tdir);
    }


    /* make sure can create files on open */
    for (int i = 1; i < file_cnt+1; i++) {
	bu_vls_sprintf(&fname, "%s/bu_file_%d", tdir, i);

	/* file does NOT exist pre-fopen() */
	if (bu_file_exists(bu_vls_cstr(&fname), NULL)) {
	    bu_exit(1, "%s [FAIL] test file %s already exists\n", av[0], bu_vls_cstr(&fname));
	}

	/* opening file should create it */
	fp = fopen(bu_vls_cstr(&fname), "wb");
	if (!fp) {
	    bu_exit(1, "%s [FAIL] Unable to create test file %s\n", av[0], bu_vls_cstr(&fname));
	}

	/* file exists post-fopen() */
	if (!bu_file_exists(bu_vls_cstr(&fname), NULL)) {
	    bu_exit(1, "%s [FAIL] test file %s does not exist\n", av[0], bu_vls_cstr(&fname));
	}

	/* write something to it (some impl. of bu_fchmod() may require non-zero file) */
	fprintf(fp, "%d", i);
	fflush(fp);

	/* make file permissive.
	 *
	 * NOTE: some filesystems like exfat are fixed 777, so we
	 * cannot test non-execution/non-read/non-write without taking
	 * filesystem into consideration.  should be able to make
	 * permissive, however, and test positive case accordingly.
	 */
	ret = bu_fchmod(fileno(fp), 0777);
	if (ret) {
	    perror("bu_fchmod");
	    bu_exit(1, "%s [FAIL] test file %s threw an fchmod() error\n", av[0], bu_vls_cstr(&fname));
	}

	/* write something else to it */
	fprintf(fp, "%d", i);
	fclose(fp);

	/* file exists post-fclose() */
	if (!bu_file_exists(bu_vls_cstr(&fname), NULL)) {
	    bu_exit(1, "%s [FAIL] test file %s does not exist\n", av[0], bu_vls_cstr(&fname));
	}
    }

    /* Do some tests on the files */
    for (int i = 1; i < file_cnt+1; i++) {

	/* NOTE: some filesystems (e.g., exfat) are ONLY permissible
	 * (e.g., 777), so we can only trigger on not being readable,
	 * not writeable, not executable after running bu_fchmod(777).
	 */

	bu_vls_sprintf(&fname, "%s/bu_file_%d", tdir, i);
	if (!bu_file_readable(bu_vls_cstr(&fname))) {
	    bu_exit(1, "%s [FAIL] test file %s not readable after bu_fchmod(777)\n", av[0], bu_vls_cstr(&fname));
	}
	if (!bu_file_writable(bu_vls_cstr(&fname))) {
	    bu_exit(1, "%s [FAIL] test file %s not readable after bu_fchmod(777)\n", av[0], bu_vls_cstr(&fname));
	}
#ifndef _WIN32
	/* Windows does not provide POSIX execute mode bits. */
	if (!bu_file_executable(bu_vls_cstr(&fname))) {
	    bu_exit(1, "%s [FAIL] test file %s not executable after bu_fchmod(777)\n", av[0], bu_vls_cstr(&fname));
	}
#endif
    }

    bu_vls_sprintf(&fname, "%s/bu_file_1", tdir);
    bu_vls_sprintf(&fname2, "%s/bu_file_2", tdir);

    if (bu_file_same(bu_vls_cstr(&fname), bu_vls_cstr(&fname2))) {
	bu_exit(1, "%s [FAIL] test input files %s and %s are incorrectly reported to be the same file\n", av[0], bu_vls_cstr(&fname), bu_vls_cstr(&fname2));
    }

    if (bu_file_directory(bu_vls_cstr(&fname))) {
	bu_exit(1, "%s [FAIL] %s is incorrectly identified as being a directory\n", av[0], bu_vls_cstr(&fname));
    }

    if (bu_file_symbolic(bu_vls_cstr(&fname))) {
	bu_exit(1, "%s [FAIL] %s is incorrectly identified as being a symbolic link\n", av[0], bu_vls_cstr(&fname));
    }

    /* null device */
    {
	const char *null_file = bu_file_null();
	if (BU_STR_EMPTY(null_file)) {
	    bu_exit(1, "%s [FAIL] bu_file_null returned an empty path\n", av[0]);
	}
	fp = fopen(null_file, "rb");
	if (!fp) {
	    bu_exit(1, "%s [FAIL] bu_file_null path %s could not be opened for reading\n", av[0], null_file);
	}
	fclose(fp);
	fp = fopen(null_file, "wb");
	if (!fp) {
	    bu_exit(1, "%s [FAIL] bu_file_null path %s could not be opened for writing\n", av[0], null_file);
	}
	fclose(fp);
    }

    /* file list */
    {
	const char *pattern = "bu_file_*";
	char **lfiles = NULL;
	size_t count = bu_file_list(tdir, pattern, &lfiles);
	if (count != (size_t)file_cnt) {
	    bu_exit(1, "%s [FAIL] %s should contain %d files, found %zd\n", av[0], tdir, file_cnt, count);
	}
	/* bu_file_list doesn't guarantee ordering, but make sure each lfiles entry matches the pattern */
	for (size_t c = 0; c < count; c++) {
	    if (bu_path_match(pattern, lfiles[c], 0)) {
		bu_exit(1, "%s [FAIL] file array entry %zd (%s) doesn't match the bu file test pattern \"%s\"\n", av[0], c, lfiles[c], pattern);
	    }
	}
	if (lfiles) {
	    bu_argv_free(count, lfiles);
	}
    }

    /* platform-neutral path completion */
    {
	char **matches = NULL;
	size_t count = bu_file_complete("bu_file_test_dir/bu_file_10", 0, NULL, &matches);
	int found = 0;
	for (size_t i = 0; i < count; i++)
	    if (BU_STR_EQUAL(matches[i], "bu_file_test_dir/bu_file_10")) found = 1;
	if (!found)
	    bu_exit(1, "%s [FAIL] bu_file_complete did not preserve and complete a directory prefix\n", av[0]);
	if (matches) bu_argv_free(count, matches);

	matches = NULL;
	count = bu_file_complete("bu_file_test", BU_FILE_COMPLETE_DIRS_ONLY | BU_FILE_COMPLETE_APPEND_SLASH, NULL, &matches);
	found = 0;
	for (size_t i = 0; i < count; i++)
	    if (BU_STR_EQUAL(matches[i], "bu_file_test_dir/")) found = 1;
	if (!found)
	    bu_exit(1, "%s [FAIL] directory-only completion did not append a path separator\n", av[0]);
	if (matches) bu_argv_free(count, matches);

	const char *extensions[] = {".g", NULL};
	matches = NULL;
	count = bu_file_complete("bu_file_test_dir/bu_file_", 0, extensions, &matches);
	if (count)
	    bu_exit(1, "%s [FAIL] extension filtering returned non-.g files\n", av[0]);
	if (matches) bu_argv_free(count, matches);

	{
	    struct bu_vls common = BU_VLS_INIT_ZERO;
	    size_t total = 0;
	    matches = NULL;
	    count = bu_file_complete_query("bu_file_test_dir/bu_file_", 0, NULL,
		3, &matches, &total, &common);
	    if (count != 3 || total != (size_t)file_cnt ||
		    !BU_STR_EQUAL(bu_vls_cstr(&common), "bu_file_test_dir/bu_file_"))
		bu_exit(1, "%s [FAIL] bounded file completion returned inconsistent full-set metadata\n", av[0]);
	    if (bu_strcmp(matches[0], matches[1]) >= 0 ||
		    bu_strcmp(matches[1], matches[2]) >= 0)
		bu_exit(1, "%s [FAIL] bounded file completion is not sorted\n", av[0]);
	    if (!BU_STR_EQUAL(matches[0], "bu_file_test_dir/bu_file_1") ||
		    !BU_STR_EQUAL(matches[1], "bu_file_test_dir/bu_file_10") ||
		    !BU_STR_EQUAL(matches[2], "bu_file_test_dir/bu_file_100"))
		bu_exit(1, "%s [FAIL] bounded file completion did not retain the lexical first matches\n", av[0]);
	    if (matches) bu_argv_free(count, matches);
	    bu_vls_free(&common);
	}

	{
	    struct bu_vls common = BU_VLS_INIT_ZERO;
	    size_t total = 0;
	    int filter_calls = 0;
	    matches = NULL;
	    count = bu_file_complete_query_filtered("bu_file_test_dir/bu_file_", 0, NULL,
		1, completion_filter, &filter_calls, &matches, &total, &common);
	    if (count != 1 || total != 2 || filter_calls != file_cnt ||
		    !BU_STR_EQUAL(bu_vls_cstr(&common), "bu_file_test_dir/bu_file_1"))
		bu_exit(1, "%s [FAIL] filtered file completion returned inconsistent full-set metadata\n", av[0]);
	    if (!BU_STR_EQUAL(matches[0], "bu_file_test_dir/bu_file_1"))
		bu_exit(1, "%s [FAIL] filtered file completion did not retain the lexical first match\n", av[0]);
	    if (matches) bu_argv_free(count, matches);
	    bu_vls_free(&common);
	}
    }

    /* realpath */
    {
	char *rpath = bu_file_realpath(bu_vls_cstr(&fname), NULL);
	if (BU_STR_EQUAL(rpath, bu_vls_cstr(&fname))) {
	    bu_exit(1, "%s [FAIL] path %s was not successfully expanded by bu_file_realpath (got %s)\n", av[0], bu_vls_cstr(&fname), rpath);
	}
	bu_free(rpath, "free realpath");
    }

    /* Clean up, delete all our files and dir */
    cleanup(tdir, file_cnt);

    bu_vls_free(&fname);
    bu_vls_free(&fname2);

    return ret;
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
