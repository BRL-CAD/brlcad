/*               T E S T _ M A P P E D F I L E . C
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

#include <stdio.h>
#include <string.h>

#include "bu.h"


const char *FILE_PREFIX = "bu_mapped_file";

struct mapped_file_worker_info {
    long int file_cnt;
    long int test_num;
    long int value;
};


static long int
mapped_file_read_number(long int i, long int test_num, long int file_cnt)
{
    char filename[MAXPATHLEN] = {0};
    struct bu_mapped_file *mfp;
    double num = -1.0;
    double zero = 0.0;
    char *endptr;

    snprintf(filename, MAXPATHLEN, "%s-%ld-%ld-%ld", FILE_PREFIX, test_num, file_cnt, i);

    mfp = bu_open_mapped_file(filename, NULL);
    if (!mfp || !mfp->buf) {
	bu_log("%s -> [FAIL]  (unable to open mapped file)\n", filename);
	return -1;
    }

    num = strtod((char*)mfp->buf, &endptr);
    bu_close_mapped_file(mfp);

    if (memcmp(&num, &zero, sizeof(double)) == 0 && endptr == mfp->buf) {
	bu_log("%s -> [FAIL]  (unable to read number from file)\n", filename);
	return -2;
    }

    return (long int)num;
}


static int
test_mapped_file_serial(long int file_cnt, long int test_num)
{
    long int num = 0;
    long int i;

    for (i = 0; i < file_cnt; i++) {

	num = mapped_file_read_number(i, test_num, file_cnt);
	if (num != i) {
	    bu_log("%s-%ld-%ld-%ld -> %ld [FAIL]  (should be: %ld)\n", FILE_PREFIX, test_num, file_cnt, i, num, i);
	    break;
	}
    }
    if (num == file_cnt-1) {
	bu_log("Test %ld: mapped file serial test: [PASS]\n", test_num);
	return 0;
    }

    return 1;
}


static int
test_mapped_file_serial_repeat(long int file_cnt, long int test_num)
{
    if (test_mapped_file_serial(file_cnt, test_num)) {
	return 1;
    }
    bu_free_mapped_files(0);
    if (test_mapped_file_serial(file_cnt, test_num)) {
	return 1;
    }
    return 0;
}


static void
mapped_file_worker(int cpu, void *data)
{
    int order = cpu % 2;
    long int i;
    struct mapped_file_worker_info *info = &(((struct mapped_file_worker_info *)data)[cpu]);

    info->value = 0;

    if (order) {
	for (i = 0; i < info->file_cnt; i++) {
	    info->value = mapped_file_read_number(i, info->test_num, info->file_cnt);
	    if (info->value != i) {
		bu_log("%s-%ld-%ld-%ld -> %ld [FAIL]  (should be: %ld)\n", FILE_PREFIX, info->test_num, info->file_cnt, i, info->value, i);
		break;
	    }
	}
    } else {
	for (i = info->file_cnt - 1; i >= 0; i--) {
	    info->value = mapped_file_read_number(i, info->test_num, info->file_cnt);
	    if (info->value != i) {
		bu_log("%s-%ld-%ld-%ld -> %ld [FAIL]  (should be: %ld)\n", FILE_PREFIX, info->test_num, info->file_cnt, i, info->value, i);
		break;
	    }

	}
    }

    if ((order && info->value == info->file_cnt-1) || (!order && info->value == 0)) {
	info->value = 0;
    } else {
	info->value = 1;
    }
}


static int
test_mapped_file_parallel(long int file_cnt, long int test_num)
{
    int ret = 0;
    size_t ncpus = bu_avail_cpus();
    struct mapped_file_worker_info *infos;

    infos = (struct mapped_file_worker_info *)bu_calloc(ncpus+1, sizeof(struct mapped_file_worker_info), "parallel data");

    for (size_t i = 0; i < ncpus; i++) {
	infos[i].file_cnt = file_cnt;
	infos[i].test_num = test_num;
	infos[i].value = 0;
    }

    bu_parallel(mapped_file_worker, ncpus, (void *)infos);

    for (size_t i = 0; i < ncpus; i++) {
	if (infos[i].value) {
	    ret = 1;
	    break;
	}
    }

    bu_free(infos, "free parallel data");
    if (ret == 0) {
	bu_log("Test %ld: mapped file parallel test: [PASS]\n", test_num);
    }

    return ret;
}


static int
test_mapped_file_parallel_repeat(long int file_cnt, long int test_num)
{
    if (test_mapped_file_parallel(file_cnt, test_num)) {
	return 1;
    }
    bu_free_mapped_files(0);
    if (test_mapped_file_parallel(file_cnt, test_num)) {
	return 1;
    }
    return 0;
}


static int
test_mapped_file_rooted_path(long int file_cnt, long int test_num)
{
    const char expected[] = "0\n";
    char rooted_path[MAXPATHLEN] = {0};
    char *search_path[] = {(char *)"bu_mapped_file_missing_directory", NULL};
    struct bu_mapped_file *mfp = NULL;
    struct bu_vls relative_path = BU_VLS_INIT_ZERO;
    int ret = 1;

    bu_vls_sprintf(&relative_path, "%s-%ld-%ld-0", FILE_PREFIX, test_num, file_cnt);
    if (!bu_file_realpath(bu_vls_cstr(&relative_path), rooted_path)) {
	bu_log("Unable to resolve %s [FAIL]\n", bu_vls_cstr(&relative_path));
	goto cleanup;
    }
#if defined(HAVE_WINDOWS_H)
    /* Tcl normalizes Windows paths to forward slashes.  Reproduce the exact
     * form used by the MGED regression that exposed this bug. */
    for (char *character = rooted_path; *character != '\0'; character++) {
	if (*character == '\\')
	    *character = '/';
    }
#endif

    mfp = bu_open_mapped_file_with_path(search_path, rooted_path, NULL);
    if (!mfp || !mfp->buf) {
	bu_log("%s -> [FAIL]  (unable to open rooted mapped-file path)\n",
	    rooted_path);
	goto cleanup;
    }
    if (mfp->buflen != sizeof(expected) - 1 ||
	memcmp(mfp->buf, expected, sizeof(expected) - 1) != 0) {
	bu_log("%s -> [FAIL]  (rooted mapped-file contents differ)\n",
	    rooted_path);
	goto cleanup;
    }

    bu_log("Test %ld: mapped file rooted-path test: [PASS]\n", test_num);
    ret = 0;

cleanup:
    if (mfp)
	bu_close_mapped_file(mfp);
    bu_vls_free(&relative_path);
    return ret;
}


static void
mapped_file_worker_with_free(int cpu, void *data)
{
    int order = cpu % 2;
    long int i;
    struct mapped_file_worker_info *info = &(((struct mapped_file_worker_info *)data)[cpu]);
    info->value = 0;

    if (order) {
	for (i = 0; i < info->file_cnt; i++) {
	    info->value = mapped_file_read_number(i, info->test_num, info->file_cnt);
	    if (info->value != i) {
		bu_log("%s-%ld-%ld-%ld -> %ld [FAIL]  (should be: %ld)\n", FILE_PREFIX, info->test_num, info->file_cnt, i, info->value, i);
		break;
	    }
	    if ((i+cpu)%3 == 0) {
		bu_free_mapped_files(0);
	    }
	}
    } else {
	for (i = info->file_cnt - 1; i >= 0; i--) {
	    info->value = mapped_file_read_number(i, info->test_num, info->file_cnt);
	    if (info->value != i) {
		bu_log("%s-%ld-%ld-%ld -> %ld [FAIL]  (should be: %ld)\n", FILE_PREFIX, info->test_num, info->file_cnt, i, info->value, i);
		break;
	    }
	    if ((i+cpu)%3 == 0) {
		bu_free_mapped_files(0);
	    }
	}
    }

    if ((order && info->value == info->file_cnt-1) || (!order && info->value == 0)) {
	info->value = 0;
    } else {
	info->value = 1;
    }
}


static int
test_mapped_file_parallel_with_free(long int file_cnt, long int test_num)
{
    int ret = 0;
    size_t ncpus = bu_avail_cpus();
    struct mapped_file_worker_info *infos;

    infos = (struct mapped_file_worker_info *)bu_calloc(ncpus+1, sizeof(struct mapped_file_worker_info), "parallel data");

    for (size_t i = 0; i < ncpus; i++) {
	infos[i].file_cnt = file_cnt;
	infos[i].test_num = test_num;
	infos[i].value = 0;
    }

    bu_parallel(mapped_file_worker_with_free, ncpus, (void *)infos);

    for (size_t i = 0; i < ncpus; i++) {
	if (infos[i].value) {
	    ret = 1;
	    break;
	}
    }

    bu_free(infos, "free parallel data");
    if (ret == 0) {
	bu_log("Test %ld: mapped file parallel test: [PASS]\n", test_num);
    }

    return ret;
}


int
main(int ac, char *av[])
{
    FILE *fp = NULL;
    int ret = 1;
    long int file_cnt = 100;
    long int test_num = 0;
    struct bu_vls fname = BU_VLS_INIT_ZERO;

    // Normally this file is part of bu_test, so only set this if it
    // looks like the program name is still unset.
    if (bu_getprogname()[0] == '\0')
	bu_setprogname(av[0]);

    /* bu_debug |= BU_DEBUG_MAPPED_FILE; */

    if (ac < 2 || ac > 3) {
	bu_exit(1, "Usage: %s {test_number} [file_count]\n", av[0]);
    }

    if (ac > 2)
	sscanf(av[2], "%ld", &file_cnt);
    if (file_cnt < 1)
	file_cnt = 1;

    sscanf(av[1], "%ld", &test_num);

    /* Create our set of test input files */
    for (long int i = 0; i < file_cnt; i++) {
	bu_vls_sprintf(&fname, "%s-%ld-%ld-%ld", FILE_PREFIX, test_num, file_cnt, i);
	fp = fopen(bu_vls_cstr(&fname), "wb");
	if (!fp)
	    bu_exit(1, "Unable to create test input file %s\n", bu_vls_cstr(&fname));
	fprintf(fp, "%ld\n", i);
	fclose(fp);
	if (!bu_file_exists(bu_vls_cstr(&fname), NULL))
	    bu_exit(1, "Unable to verify test input file %s\n", bu_vls_cstr(&fname));
    }

    /* Run our test */
    switch(test_num) {
	case 1:
	    ret = test_mapped_file_serial(file_cnt, test_num);
	    break;
	case 2:
	    ret = test_mapped_file_parallel(file_cnt, test_num);
	    break;
	case 3:
	    ret = test_mapped_file_serial_repeat(file_cnt, test_num);
	    break;
	case 4:
	    ret = test_mapped_file_parallel_repeat(file_cnt, test_num);
	    break;
	case 5:
	    ret = test_mapped_file_parallel_with_free(file_cnt, test_num);
	    break;
	case 6:
	    ret = test_mapped_file_rooted_path(file_cnt, test_num);
	    break;
    }

    /* Unmap everything so we can delete files */
    bu_free_mapped_files(0);

    /* Delete our set of test input files */
    for (long int i = 0; i < file_cnt; i++) {
	bu_vls_sprintf(&fname, "%s-%ld-%ld-%ld", FILE_PREFIX, test_num, file_cnt, i);
	bu_file_delete(bu_vls_cstr(&fname));
    }

    return ret;
}


/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
