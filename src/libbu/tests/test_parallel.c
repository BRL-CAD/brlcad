/*                 T E S T _ P A R A L L E L . C
 * BRL-CAD
 *
 * Copyright (c) 2013-2026 United States Government as represented by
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
/** @file test_parallel.c
 *
 * Tests libbu parallel processing.
 *
 */

#include "common.h"

#include "bu.h"

#include <string.h>


struct parallel_data {
    size_t iterations;
    void (*call)(int, void*);
    size_t inner_ncpu; /* workers per recursive call, 0 inherits the limit */
};


/* intentionally not in struct so we can test the data arg,
 * intentionally per-cpu so we can avoid calling
 * bu_semaphore_acquire().
 */
size_t counter[MAX_PSW] = {0};

/* callbacks given an ID that cannot index a MAX_PSW-sized array */
static size_t bad_ids = 0;


static void
callback(int cpu, void *d)
{
    size_t i;
    struct parallel_data *data = (struct parallel_data *)d;
    size_t iterations = 0;

    /* bu_log("I'm child %d (id=%d)\n", cpu, bu_parallel_id()); */

    if (cpu < 0 || cpu >= MAX_PSW) {
	bu_semaphore_acquire(BU_SEM_GENERAL);
	bad_ids++;
	bu_semaphore_release(BU_SEM_GENERAL);
	return;
    }

    if (data)
	iterations = data->iterations;

    for (i=0; i < iterations; i++) {
	counter[cpu] += 1;
    }

    return;
}


static void
recursive_callback(int UNUSED(cpu), void *d)
{
    struct parallel_data *parent = (struct parallel_data *)d;
    struct parallel_data data;
    data.iterations = parent->iterations;
    data.call = NULL;
    data.inner_ncpu = 0;

    /* bu_log("I'm parent %d (id=%d)\n", cpu, bu_parallel_id()); */

    bu_parallel(parent->call, parent->inner_ncpu, &data);
}


static size_t
tally(size_t ncpu)
{
    size_t total = 0;
    size_t i;

    for (i = 0; i < ncpu; i++) {
	total += counter[i];
    }

    return total;
}


int
main(int argc, char *argv[])
{
    const char * const USAGE = "Usage: %s [-P ncpu]\n";

    int c;
    size_t ncpu = bu_avail_cpus();
    unsigned long ncpu_opt;
    struct parallel_data data = {0, NULL, 0};
    size_t nested_ncpu;

    // Normally this file is part of bu_test, so only set this if it
    // looks like the program name is still unset.
    if (bu_getprogname()[0] == '\0')
	bu_setprogname(argv[0]);

    {
	size_t detected_cpus = bu_avail_cpus();
	size_t requested_cpus = (detected_cpus > MAX_PSW) ? MAX_PSW :
	    detected_cpus;
	struct parallel_data limit_data = {1, NULL, 0};
	bu_avail_cpus_set(1);
	if (bu_avail_cpus() != 1) {
	    bu_log("bu_avail_cpus process limit [FAIL]\n");
	    return 1;
	}
	memset(counter, 0, sizeof(counter));
	bu_parallel(callback, requested_cpus, &limit_data);
	if (tally(MAX_PSW) != 1) {
	    bu_log("bu_parallel process limit [FAIL]\n");
	    return 1;
	}
	bu_avail_cpus_set(0);
	if (bu_avail_cpus() != detected_cpus) {
	    bu_log("bu_avail_cpus process limit reset [FAIL]\n");
	    return 1;
	}
	bu_log("bu_avail_cpus and bu_parallel process limit [PASS]\n");
    }

    while ((c = bu_getopt(argc, argv, "P:!:")) != -1) {
	switch (c) {
	    case 'P':
		ncpu_opt = (size_t)strtoul(bu_optarg, NULL, 0);
		if (ncpu_opt > 0 && ncpu_opt < MAX_PSW)
		    ncpu = ncpu_opt;
		break;
	    case '!':
		sscanf(bu_optarg, "%x", (unsigned int *)&bu_debug);
		break;
	    default:
		bu_exit(1, USAGE, argv[0]);
	}
    }

    /* test calling without a hook function */
    memset(counter, 0, sizeof(counter));
    bu_parallel(NULL, ncpu, NULL);
    if (tally(MAX_PSW) != 0) {
	bu_log("bu_parallel zero callback [FAIL]\n");
	return 1;
    }
    bu_log("bu_parallel zero callback [PASS]\n");

    /* test calling a simple hook function */
    memset(counter, 0, sizeof(counter));
    bu_parallel(callback, ncpu, NULL);
    if (tally(ncpu) != 0) {
	bu_log("bu_parallel simple callback [FAIL]\n");
	return 1;
    }
    bu_log("bu_parallel simple callback [PASS]\n");

    /* test calling a simple hook function with data */
    memset(counter, 0, sizeof(counter));
    data.iterations = 0;
    bu_parallel(callback, ncpu, &data);
    if (tally(ncpu) != 0) {
	bu_log("bu_parallel simple callback with data, no iterations [FAIL]\n");
	return 1;
    }
    bu_log("bu_parallel simple callback with data, no iterations [PASS]\n");

    /* test calling a simple hook function with data, minimal
     * potential for collisions.
     */
    memset(counter, 0, sizeof(counter));
    data.iterations = 10;
    bu_parallel(callback, ncpu, &data);
    if (tally(MAX_PSW) != ncpu*data.iterations) {
	bu_log("bu_parallel simple callback with data, few iterations [FAIL] (got %zd, expected %zd)\n", tally(ncpu), ncpu*data.iterations);
	return 1;
    }
    bu_log("bu_parallel simple callback with data, few iterations [PASS]\n");

    /* test calling a simple hook function again with data, but lots
     * of collision potential.
     */
    memset(counter, 0, sizeof(counter));
    data.iterations = 1000000;
    bu_parallel(callback, ncpu, &data);
    if (tally(MAX_PSW) != ncpu*data.iterations) {
	bu_log("bu_parallel simple callback with data, many iterations [FAIL] (got %zd, expected %zd)\n", tally(ncpu), ncpu*data.iterations);
	return 1;
    }
    bu_log("bu_parallel simple callback with data, many iterations [PASS]\n");

    /* test calling a simple hook function with data, zero cpus,
     * potential for collisions.
     */
    memset(counter, 0, sizeof(counter));
    data.iterations = 1000000;
    bu_parallel(callback, 0, &data);
    if (tally(MAX_PSW) != bu_avail_cpus()*data.iterations) {
	bu_log("bu_parallel simple callback with data, many iterations [FAIL] (got %zd, expected %zd)\n", tally(MAX_PSW), bu_avail_cpus()*data.iterations);
	return 1;
    }
    bu_log("bu_parallel simple callback with data, many iterations [PASS]\n");

    /* test calling a recursive hook function without data */
    memset(counter, 0, sizeof(counter));
    data.iterations = 10;
    data.call = &callback;
    bu_parallel(recursive_callback, ncpu, &data);
    if (tally(MAX_PSW) != ncpu*ncpu*data.iterations) {
	bu_log("bu_parallel recursive callback, few iterations [FAIL] (got %zd, expected %zd)\n", tally(MAX_PSW), ncpu*ncpu*data.iterations);
	return 1;
    }
    bu_log("bu_parallel recursive callback, few iterations [PASS]\n");

    /* test calling a recursive hook function without data, more
     * collision potential.
     */
    memset(counter, 0, sizeof(counter));
    data.iterations = 1000000;
    data.call = &callback;
    bu_parallel(recursive_callback, ncpu, &data);
    if (tally(MAX_PSW) != ncpu*ncpu*data.iterations) {
	bu_log("bu_parallel recursive callback, many iterations [FAIL] (got %zd, expected %zd)\n", tally(MAX_PSW), ncpu*ncpu*data.iterations);
	return 1;
    }
    bu_log("bu_parallel recursive callback, many iterations [PASS]\n");

    /* test recursive calls that together request more workers than
     * there are parallel IDs, which must not hand out IDs that
     * overflow MAX_PSW-sized per-cpu arrays.
     */
    nested_ncpu = 1;
    while (nested_ncpu * nested_ncpu <= MAX_PSW)
	nested_ncpu++;
    memset(counter, 0, sizeof(counter));
    bad_ids = 0;
    data.iterations = 10;
    data.call = &callback;
    data.inner_ncpu = nested_ncpu;
    bu_parallel(recursive_callback, nested_ncpu, &data);
    if (bad_ids != 0 || tally(MAX_PSW) != nested_ncpu*nested_ncpu*data.iterations) {
	bu_log("bu_parallel recursive callback, more workers than IDs [FAIL] (got %zd with %zd bad IDs, expected %zd)\n", tally(MAX_PSW), bad_ids, nested_ncpu*nested_ncpu*data.iterations);
	return 1;
    }
    bu_log("bu_parallel recursive callback, more workers than IDs [PASS]\n");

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
