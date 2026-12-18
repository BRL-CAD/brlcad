/*                         D C O N V . C
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file dconv.c
 * Apply a raw double FIR kernel to a raw double stream.
 */

#include "common.h"

#include <string.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/exit.h"
#include "bu/malloc.h"
#include "cv.h"

int
main(int argc, char *argv[])
{
    enum { KERNEL_LIMIT = BU_PAGE_SIZE, EXTRA_BLOCK_SAMPLES = 2 };
    double kernel[KERNEL_LIMIT + 1];
    double samples[KERNEL_LIMIT + EXTRA_BLOCK_SAMPLES];
    struct cv_convolver *filter;
    FILE *input;
    size_t kernel_size, block, count;

    bu_setprogname(argv[0]);
    if (argc != 2 || isatty(fileno(stdin)) || isatty(fileno(stdout)))
	bu_exit(1, "Usage: dconv filterfile < doubles > doubles\n       Kernel size must be one less than a power of two.\n");
    if (setmode(fileno(stdin), O_BINARY) == -1 || setmode(fileno(stdout), O_BINARY) == -1)
	bu_exit(1, "dconv: cannot set binary stream mode\n");

    input = fopen(argv[1], "rb");
    if (!input)
	bu_exit(2, "dconv: can't open %s\n", argv[1]);
    kernel_size = fread(kernel, 1, sizeof(kernel), input);
    if (ferror(input) || kernel_size % sizeof(*kernel))
	bu_exit(3, "dconv: error reading filter samples\n");
    fclose(input);
    kernel_size /= sizeof(*kernel);
    if (!kernel_size || kernel_size > KERNEL_LIMIT || (kernel_size & (kernel_size + 1)))
	bu_exit(4, "dconv: kernel size must be one less than a power of two and at most %d\n", KERNEL_LIMIT);
    filter = cv_convolver_create(kernel, kernel_size);
    if (!filter)
	bu_exit(4, "dconv: cannot initialize filter\n");

    block = kernel_size + EXTRA_BLOCK_SAMPLES;
    while ((count = fread(samples, sizeof(*samples), block, stdin)) > 0) {
	memset(samples + count, 0, (block - count) * sizeof(*samples));
	if (cv_convolver_update(filter, samples, samples, block))
	    bu_exit(1, "dconv: convolution failed\n");
	if (fwrite(samples, sizeof(*samples), block, stdout) != block)
	    bu_exit(1, "dconv: error writing stdout\n");
    }
    if (ferror(stdin) || fflush(stdout) == EOF)
	bu_exit(1, "dconv: stream I/O error\n");
    cv_convolver_destroy(filter);
    return 0;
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
