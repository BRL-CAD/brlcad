/*                          D M O D . C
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
/** @file dmod.c
 *
 * Modify a stream of doubles.
 *
 * Allows any number of add, subtract, multiply, divide, or
 * exponentiation operations to be performed on a stream of values.
 *
 */

#include "common.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/malloc.h"
#include "bu/getopt.h"
#include "bu/exit.h"
#include "cv.h"
#include "vmath.h"

enum sig_mod_type {
    SIG_MOD_DOUBLE,
    SIG_MOD_SIGNED,
    SIG_MOD_UNSIGNED,
    SIG_MOD_LEGACY_SIGNED
};

struct mod_entry {
    int value;
    int clip;
};

static size_t
read_operations(int argc, char *argv[], struct cv_operation *ops, const char *progname)
{
    size_t count = 0;
    int option;

    while ((option = bu_getopt(argc, argv, "a:s:m:d:Ae:r:h?")) != -1) {
	double value = bu_optarg ? atof(bu_optarg) : 0.0;
	enum cv_operation_kind kind;

	switch (option) {
	    case 'a': kind = CV_OP_ADD; break;
	    case 's': kind = CV_OP_ADD; value = -value; break;
	    case 'm': kind = CV_OP_MULTIPLY; break;
	    case 'd':
		if (ZERO(value))
		    bu_exit(2, "%s: divide by zero!\n", progname);
		kind = CV_OP_MULTIPLY;
		value = 1.0 / value;
		break;
	    case 'A': kind = CV_OP_ABSOLUTE; break;
	    case 'e': kind = CV_OP_POWER; break;
	    case 'r':
		if (ZERO(value))
		    bu_exit(2, "%s: zero root!\n", progname);
		kind = CV_OP_POWER;
		value = 1.0 / value;
		break;
	    default:
		bu_exit(1, "Usage: %s [-a add | -s sub | -m mult | -d div | -A | -e exp | -r root] [file]\n", progname);
		return 0;
	}
	ops[count].kind = kind;
	ops[count++].operand = value;
    }
    return count;
}

static struct mod_entry *
build_table(enum sig_mod_type type, const struct cv_operation *ops, size_t count, const char *progname)
{
    const int low = type == SIG_MOD_UNSIGNED ? 0 : INT16_MIN;
    const int high = type == SIG_MOD_UNSIGNED ? UINT16_MAX : INT16_MAX;
    struct mod_entry *table = (struct mod_entry *)bu_calloc(CV_INT16_LEVELS, sizeof(*table), "sample map");
    double *values = (double *)bu_malloc(CV_INT16_LEVELS * sizeof(*values), "sample map inputs");

    for (size_t index = 0; index < CV_INT16_LEVELS; index++)
	values[index] = (int)index + low;
    if (cv_transform(values, CV_INT16_LEVELS, ops, count))
	bu_exit(1, "%s: invalid operation\n", progname);

    for (size_t index = 0; index < CV_INT16_LEVELS; index++) {
	double value = values[index];
	if (isnan(value)) {
	    table[index].clip = 0;
	    table[index].value = 0;
	} else if (value < low) {
	    table[index].clip = -1;
	    table[index].value = low;
	} else if (value > high) {
	    table[index].clip = 1;
	    table[index].value = high;
	} else {
	    table[index].value = (int)(value + (value < 0.0 && type != SIG_MOD_LEGACY_SIGNED ? -0.5 : 0.5));
	}
    }
    bu_free(values, "sample map inputs");
    return table;
}

int
main(int argc, char *argv[])
{
    const enum sig_mod_type type = SIG_MOD_TYPE;
    const size_t sample_size = type == SIG_MOD_DOUBLE ? sizeof(double) : sizeof(int16_t);
    union {
	double doubles[BU_PAGE_SIZE];
	int16_t shorts[BU_PAGE_SIZE];
	uint16_t ushorts[BU_PAGE_SIZE];
    } buffer;
    const char *progname;
    FILE *input = stdin;
    size_t count;
    size_t clip_high = 0, clip_low = 0;
    struct mod_entry *table = NULL;
    struct cv_operation *ops;
    size_t op_count;
    size_t op_capacity = 1;

    bu_setprogname(argv[0]);
    progname = bu_getprogname();
    for (int arg_index = 1; arg_index < argc; arg_index++) {
	if (argv[arg_index][0] == '-')
	    op_capacity += strlen(argv[arg_index] + 1);
    }
    ops = (struct cv_operation *)bu_calloc(op_capacity, sizeof(*ops), "sample operations");
    op_count = read_operations(argc, argv, ops, progname);
    if (bu_optind < argc) {
	input = fopen(argv[bu_optind], "rb");
	if (!input)
	    bu_exit(1, "%s: cannot open %s for reading\n", progname, argv[bu_optind]);
	if (argc - bu_optind > 1)
	    fprintf(stderr, "%s: excess argument(s) ignored\n", progname);
    }
    if (isatty(fileno(input)) || isatty(fileno(stdout)))
	bu_exit(1, "Usage: %s [operations] [file]\n", progname);
    if (setmode(fileno(input), O_BINARY) == -1 || setmode(fileno(stdout), O_BINARY) == -1)
	bu_exit(1, "%s: cannot set binary stream mode\n", progname);

    if (type != SIG_MOD_DOUBLE)
	table = build_table(type, ops, op_count, progname);

    while ((count = fread(&buffer, sample_size, BU_PAGE_SIZE, input)) > 0) {
	if (type == SIG_MOD_DOUBLE) {
	    if (cv_transform(buffer.doubles, count, ops, op_count))
		bu_exit(1, "%s: invalid operation\n", progname);
	} else {
	    for (size_t index = 0; index < count; index++) {
		size_t bin = type == SIG_MOD_UNSIGNED ? buffer.ushorts[index] :
		    (size_t)((int)buffer.shorts[index] - INT16_MIN);
		const struct mod_entry entry = table[bin];
		if (type == SIG_MOD_UNSIGNED)
		    buffer.ushorts[index] = (uint16_t)entry.value;
		else
		    buffer.shorts[index] = (int16_t)entry.value;
		clip_low += entry.clip < 0;
		clip_high += entry.clip > 0;
	    }
	}
	if (fwrite(&buffer, sample_size, count, stdout) != count)
	    bu_exit(1, "%s: error writing stdout\n", progname);
    }
    if (ferror(input) || fflush(stdout) == EOF)
	bu_exit(1, "%s: stream I/O error\n", progname);
    if (clip_high || clip_low)
	fprintf(stderr, "%s: clipped %zu high, %zu low\n", progname, clip_high, clip_low);

    if (input != stdin)
	fclose(input);
    if (table)
	bu_free(table, "sample map");
    bu_free(ops, "sample operations");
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
