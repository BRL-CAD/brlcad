/*            T E S T _ T E M P _ F I L E N A M E . C
 * BRL-CAD
 *
 * Copyright (c) 2014-2026 United States Government as represented by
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

#include "bio.h"
#include "bu/app.h"
#include "bu/file.h"
#include "bu/parallel.h"
#include "bu/log.h"
#include "bu/str.h"


static int
temp_file_binary(void)
{
    /* LF and DOS EOF expose text-mode translation on Windows. */
    const unsigned char expected[] = {0x00, 0x0a, 0x1a, 0x0d, 0xff};
    unsigned char actual[sizeof(expected) + 1] = {0};
    char path[MAXPATHLEN] = {0};
    size_t count;
    FILE *fp = bu_temp_file(path, sizeof(path));

    if (!fp) {
	bu_log("temp_filename failure: cannot create temporary file\n");
	return 1;
    }

    count = fwrite(expected, 1, sizeof(expected), fp);
    if (fclose(fp) != 0 || count != sizeof(expected)) {
	bu_log("temp_filename failure: cannot write binary data\n");
	bu_file_delete(path);
	return 1;
    }

    fp = fopen(path, "rb");
    if (!fp) {
	bu_log("temp_filename failure: cannot reopen temporary file\n");
	bu_file_delete(path);
	return 1;
    }

    count = fread(actual, 1, sizeof(actual), fp);
    if (fclose(fp) != 0 || count != sizeof(expected) || memcmp(actual, expected, sizeof(expected))) {
	bu_log("temp_filename failure: binary data changed (%zu bytes read, expected %zu)\n", count, sizeof(expected));
	bu_file_delete(path);
	return 1;
    }

    if (!bu_file_delete(path)) {
	bu_log("temp_filename failure: cannot delete temporary file\n");
	return 1;
    }

    return 0;
}


/* Enough concurrent temp files to grow libbu's tracking list past both
 * its initial static array and its first heap allocation. */
#define TEMP_FILE_THREADS 4
#define TEMP_FILES_PER_THREAD 6


static void
temp_file_thread(int UNUSED(cpu), void *ptr)
{
    int *failures = (int *)ptr;

    for (int i = 0; i < TEMP_FILES_PER_THREAD; i++) {
	/* left open: libbu closes and deletes tracked files at exit */
	if (!bu_temp_file(NULL, 0)) {
	    bu_semaphore_acquire(BU_SEM_GENERAL);
	    (*failures)++;
	    bu_semaphore_release(BU_SEM_GENERAL);
	}
    }
}


static int
temp_file_suffix(void)
{
    const char *suffixes[] = {".png", ".tar.gz", "XXX", "", NULL};
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
	char first[MAXPATHLEN] = {0}, second[MAXPATHLEN] = {0};
	FILE *a = bu_temp_file_suffix(first, sizeof(first), suffixes[i]);
	FILE *b = bu_temp_file_suffix(second, sizeof(second), suffixes[i]);
	int failed = !a || !b || !bu_strcmp(first, second);
	const size_t suffix_length = suffixes[i] ? strlen(suffixes[i]) : 0;
	if (a && (strlen(first) < suffix_length ||
	    bu_strcmp(first + strlen(first) - suffix_length, suffixes[i] ? suffixes[i] : "")))
	    failed = 1;
	if (a && (fputs("retained reservation", a) < 0 || fflush(a) != 0))
	    failed = 1;
	// A third-party writer must be able to reopen the reserved pathname.
	FILE *writer = a ? fopen(first, "wb") : NULL;
	if (!writer || fputs("converted image", writer) < 0)
	    failed = 1;
	if (writer && fclose(writer) != 0)
	    failed = 1;
	FILE *reader = a ? fopen(first, "rb") : NULL;
	char contents[sizeof("converted image")] = {0};
	if (!reader || fread(contents, 1, sizeof(contents) - 1, reader) != sizeof(contents) - 1 ||
	    bu_strcmp(contents, "converted image"))
	    failed = 1;
	if (reader && fclose(reader) != 0)
	    failed = 1;
	if (a && fclose(a) != 0)
	    failed = 1;
	if (b && fclose(b) != 0)
	    failed = 1;
	if (a && !bu_file_delete(first))
	    failed = 1;
	if (b && !bu_file_delete(second))
	    failed = 1;
	if (failed) {
	    bu_log("temp_filename failure: suffix or reserved-file access\n");
	    return 1;
	}
    }

    const char *invalid[] = {"/image.png", "\\image.png"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
	FILE *unexpected = bu_temp_file_suffix(NULL, 0, invalid[i]);
	if (unexpected) {
	    fclose(unexpected);
	    return 1;
	}
    }
    char small[1] = {0};
    FILE *unexpected = bu_temp_file_suffix(small, sizeof(small), ".png");
    if (unexpected) {
	fclose(unexpected);
	return 1;
    }
    return 0;
}


static void
temp_filename_thread(int cpu, void* ptr)
{
    // unroll ptr into names arr
    char** names = (char**)ptr;

    // generate name
    const char* buf = bu_temp_file_name(NULL, 0);

    // add to arr
    size_t len = strlen(buf);
    names[cpu - 1] = (char*)bu_malloc(len * sizeof(char), "alloc name");
    bu_strlcpy(names[cpu - 1], buf, len);
}


int
main(int argc, char *argv[])
{
    // Normally this file is part of bu_test, so only set this if it
    // looks like the program name is still unset.
    if (bu_getprogname()[0] == '\0')
	bu_setprogname(argv[0]);

    /* group tests so failures are easier to pinpoint */
    char* curr = NULL;
    for (int test = 1; test < argc; test++) {
	curr = argv[test];

	if (!bu_strcmp(curr, "single")) {
	    // test with different configurations - all thread and
	    // proc ID's should be the same

	    // no prefix - buffer + no-buffer should match
	    char plain[25] = {0};
	    bu_temp_file_name(plain, 25);
	    const char* non_alloc = bu_temp_file_name(NULL, 0);
	    // validate
	    if (bu_strncmp(plain, non_alloc, strlen(plain))) /* should match */
		bu_exit(EXIT_FAILURE, "temp_filename failure: expected match, got [%s] | [%s]\n", plain, non_alloc);

	    const char *null_output = bu_temp_file_name(NULL, 1);
	    if (!BU_STR_EQUAL(plain, null_output))
		bu_exit(EXIT_FAILURE, "temp_filename failure: NULL output buffer was not handled safely\n");

	    // prefix - buffer + no-buffer should match
	    char prefix[25] = "prefix";
	    bu_temp_file_name(prefix, 25);
	    const char* prefix_non_alloc = bu_temp_file_name(prefix, 0);
	    // validate
	    if (bu_strncmp(prefix, prefix_non_alloc, strlen(prefix))) /* should match */
		bu_exit(EXIT_FAILURE, "temp_filename failure: expected match, got [%s] | [%s]\n", prefix, prefix_non_alloc);

	    // validate prefix != generic
	    if (!bu_strncmp(plain, prefix, strlen(plain))) /* should not match */
		bu_exit(EXIT_FAILURE, "temp_filename failure: expected non-matching names\n");

	    // undersized buffer - should create 4 chars + null termination
	    char under_size[5] = {0};
	    bu_temp_file_name(under_size, 5);
	    // validate
	    if (strlen(under_size) != 4)    /* buffer size -1 */
		bu_exit(EXIT_FAILURE, "temp_filename failure: expected size [%d], got [%zu]\n", 4, strlen(under_size));

	} else if (!bu_strcmp(curr, "auto-clean")) {
	    // Leave files open so the parent test can verify process-exit cleanup.
	    const int file_count = 25;
	    for (int i = 0; i < file_count; ++i) {
		FILE *stream = i % 2 ? bu_temp_file(NULL, 0) :
		    bu_temp_file_suffix(NULL, 0, ".png");
		if (!stream || fputs("automatic cleanup", stream) < 0)
		    return EXIT_FAILURE;
	    }
	} else if (!bu_strcmp(curr, "suffix")) {
	    if (temp_file_suffix())
		return EXIT_FAILURE;
	} else if (!bu_strcmp(curr, "binary")) {
	    if (temp_file_binary())
		return EXIT_FAILURE;
	} else if (!bu_strcmp(curr, "parallel_file")) {
	    int failures = 0;

	    bu_parallel(temp_file_thread, TEMP_FILE_THREADS, &failures);
	    if (failures)
		bu_exit(EXIT_FAILURE, "temp_filename failure: %d concurrent temp files not created\n", failures);
	} else if (!bu_strcmp(curr, "parallel")) {
	    // test parallel / threaded -
	    uint8_t threads = bu_avail_cpus();

	    /* create names array. passed to each thread to ensure
	     * each name is created uniquely */
	    char** names = (char**)bu_malloc(threads * sizeof(char*), "alloc names arr");
	    /* individual names are allocated in each thread */
	    /* for (int i = 0; i < threads; i++)
	     * names[i] = (char*)bu_malloc(25 * sizeof(char), "zero alloc name");
	     */

	    bu_parallel(temp_filename_thread, threads, &names);

	    // check names are all unique, free memory as we go
	    int failed = 0;
	    for (int i = 0; i < threads; i++) {
		for (int j = i + 1; j < threads; j++) {
		    /* keep going even if we've failed to make sure
		     * memory is released.
		     */
		    if (failed || !bu_strncmp(names[i], names[j], 25))
			failed = 1;
		}
		bu_free(names[i], "free name");
	    }

	    /* cleanup */
	    bu_free(names, "free names");

	    if (failed)
		bu_exit(EXIT_FAILURE, "temp_filename failure: parallel did not create unique names\n");
	} else {
	    bu_exit(EXIT_FAILURE, "temp_filename failure: unknown test mode [%s]\n", curr);
	}
    }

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
