/*                            C V . C
 * BRL-CAD
 *
 * Copyright (c) 1991-2026 United States Government as represented by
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
/** @file util/cv.c
 *
 */

#include "common.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "bio.h"

#include "bu/app.h"
#include "bu/cv.h"
#include "bu/exit.h"
#include "bu/getopt.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/opt.h"
#include "bu/str.h"
#include "cv.h"
#include "dm.h"
#include "vmath.h"

#if defined(HAVE_HYPOT) && !defined(HAVE_DECL_HYPOT)
extern double hypot(double, double);
#endif

static const char usage[] = "\
Usage: cv in_pat out_pat [[infile] outfile]\n\
       cv convert [-s factor | -n] [-i] from to [values ...]\n\
       cv bytes high|low\n\
       cv extract [-r] [-i] [-m] [-p] [-z]\n\
       cv interleave real_file imag_file\n\
       cv dump [-a] [-c] [-f format] [-s size] [-w width] [-n height] [-# depth] [file]\n\
       cv bitmap [-a] [-s size] [-w width] [-n height] [file]\n\
\n\
Where a pattern (no embedded blanks) is: [h|n] [s|u] [c|s|i|l|d|8|16|32|64]\n\
e.g., hui is host unsigned int, nl is network (signed) long\n\
";

enum sample_format { ASCII, HOST_BYTE, HOST_SHORT, HOST_USHORT, HOST_FLOAT, HOST_DOUBLE, FORMAT_COUNT };
enum { SAMPLE_BATCH = 512, COMPLEX_BATCH = 1024, COMPLEX_WIDTH = 2 };

static const struct {
    const char *name;
    size_t size;
    double minimum;
    double maximum;
    double normalization;
} formats[FORMAT_COUNT] = {
    [ASCII] = {"ascii", 0, 0, 0, 1},
    [HOST_BYTE] = {"huc", sizeof(uint8_t), 0, UINT8_MAX, UINT8_MAX},
    [HOST_SHORT] = {"hss", sizeof(int16_t), INT16_MIN, INT16_MAX, -(double)INT16_MIN},
    [HOST_USHORT] = {"hus", sizeof(uint16_t), 0, UINT16_MAX, (double)UINT16_MAX + 1},
    [HOST_FLOAT] = {"hf", sizeof(float), 0, 0, 1},
    [HOST_DOUBLE] = {"hd", sizeof(double), 0, 0, 1},
};

union sample_buffer {
    uint8_t bytes[SAMPLE_BATCH];
    int16_t shorts[SAMPLE_BATCH];
    uint16_t ushorts[SAMPLE_BATCH];
    float floats[SAMPLE_BATCH];
};

static int
sample_format(const char *name)
{
    for (int index = 0; index < FORMAT_COUNT; index++)
	if (BU_STR_EQUAL(name, formats[index].name))
	    return index;
    return FORMAT_COUNT;
}

static int
integer_format(int format)
{
    return format == HOST_BYTE || format == HOST_SHORT || format == HOST_USHORT;
}

static double
parse_number(const char *text)
{
    char *end;
    double value = strtod(text, &end);
    if (end == text || *end)
	bu_exit(1, "cv: invalid number: %s\n", text);
    return value;
}

static void
binary_stream(FILE *stream)
{
    if (isatty(fileno(stream)))
	bu_exit(1, "cv: refusing binary I/O on a terminal\n");
    if (setmode(fileno(stream), O_BINARY) == -1)
	bu_exit(1, "cv: cannot set binary stream mode\n");
}

static size_t
read_records(FILE *stream, void *buffer, size_t width, size_t capacity)
{
    size_t bytes = fread(buffer, 1, width * capacity, stream);
    if (ferror(stream))
	bu_exit(1, "cv: error reading input\n");
    if (bytes % width)
	bu_exit(1, "cv: incomplete binary input record\n");
    return bytes / width;
}

static void
write_samples(const void *buffer, size_t width, size_t count)
{
    if (fwrite(buffer, width, count, stdout) != count)
	bu_exit(1, "cv: error writing output\n");
}

static int
finish_output(void)
{
    if (fflush(stdout) == EOF)
	bu_exit(1, "cv: error writing output\n");
    return 0;
}

static size_t
read_ascii(double *values, size_t capacity)
{
    size_t count = 0;
    while (count < capacity) {
	int next = getchar();
	if (next == '#') {
	    while ((next = getchar()) != EOF && next != '\n')
		;
	    continue;
	}
	if (next == EOF)
	    break;
	if (isspace(next))
	    continue;
	if (ungetc(next, stdin) == EOF || scanf("%lf", &values[count]) != 1)
	    bu_exit(1, "cv: invalid ASCII sample\n");
	count++;
    }
    if (ferror(stdin))
	bu_exit(1, "cv: error reading input\n");
    return count;
}

static size_t
read_numeric(int format, double *values)
{
    union sample_buffer input;
    size_t count;
    if (format == ASCII)
	return read_ascii(values, SAMPLE_BATCH);
    if (format == HOST_DOUBLE)
	return read_records(stdin, values, sizeof(*values), SAMPLE_BATCH);

    count = read_records(stdin, &input, formats[format].size, SAMPLE_BATCH);
    if (format == HOST_FLOAT) {
	for (size_t index = 0; index < count; index++)
	    values[index] = input.floats[index];
    } else if (count && bu_cv_w_cookie(values, bu_cv_cookie("hd"), SAMPLE_BATCH * sizeof(*values),
				       &input, bu_cv_cookie(formats[format].name), count) != count) {
	bu_exit(1, "cv: numeric conversion failed\n");
    }
    return count;
}

static void
write_numeric(int to, int from, const double *values, size_t count, size_t *line,
	      size_t *high, size_t *low)
{
    union sample_buffer output;
    if (to == HOST_DOUBLE) {
	write_samples(values, sizeof(*values), count);
	return;
    }
    for (size_t index = 0; index < count; index++) {
	double value = values[index];
	if (integer_format(to)) {
	    if (isnan(value))
		bu_exit(1, "cv: cannot convert NaN to an integer\n");
	    if (value > formats[to].maximum) {
		value = formats[to].maximum;
		(*high)++;
	    } else if (value < formats[to].minimum) {
		value = formats[to].minimum;
		(*low)++;
	    }
	}
	switch (to) {
	    case ASCII:
		if (line && printf("%zu ", (*line)++) < 0)
		    bu_exit(1, "cv: error writing output\n");
		if (printf(integer_format(from) ? "%.0f\n" : "%9g\n", value) < 0)
		    bu_exit(1, "cv: error writing output\n");
		break;
	    case HOST_BYTE: output.bytes[index] = (uint8_t)value; break;
	    case HOST_SHORT: output.shorts[index] = (int16_t)value; break;
	    case HOST_USHORT: output.ushorts[index] = (uint16_t)value; break;
	    case HOST_FLOAT: output.floats[index] = (float)value; break;
	}
    }
    if (to != ASCII)
	write_samples(&output, formats[to].size, count);
}

static int
convert_samples(int argc, char **argv)
{
    struct cv_operation scale = {CV_OP_MULTIPLY, 1};
    int index = 0, normalize = 0, scaled = 0, numbered = 0;
    int from, to, use_arguments;
    size_t line = 0, high = 0, low = 0;
    double values[SAMPLE_BATCH];

    while (index < argc && argv[index][0] == '-') {
	if (BU_STR_EQUAL(argv[index], "-n") && !scaled && !normalize) {
	    normalize = 1;
	} else if (BU_STR_EQUAL(argv[index], "-s") && !scaled && !normalize && index + 1 < argc) {
	    scaled = 1;
	    scale.operand = parse_number(argv[++index]);
	    if (!isfinite(scale.operand) || ZERO(scale.operand))
		bu_exit(1, "cv: scale must be finite and nonzero\n");
	} else if (BU_STR_EQUAL(argv[index], "-i") && !numbered) {
	    numbered = 1;
	} else {
	    bu_exit(1, "%s", usage);
	}
	index++;
    }
    if (argc - index < 2)
	bu_exit(1, "%s", usage);
    from = sample_format(argv[index++]);
    to = sample_format(argv[index++]);
    use_arguments = index < argc;
    if (from == FORMAT_COUNT || to == FORMAT_COUNT || (numbered && to != ASCII) ||
	(use_arguments && from != ASCII) || ((scaled || normalize) && to == ASCII))
	bu_exit(1, "%s", usage);

    if (normalize) {
	if (integer_format(from) && integer_format(to))
	    bu_exit(1, "cv: normalization requires a floating-point source or destination\n");
	scale.operand = formats[to].normalization / formats[from].normalization;
	if (to == HOST_SHORT)
	    scale.operand = INT16_MAX;
    }
    if (from != ASCII)
	binary_stream(stdin);
    if (to != ASCII)
	binary_stream(stdout);

    for (;;) {
	size_t count = 0;
	if (use_arguments) {
	    while (index < argc && count < SAMPLE_BATCH)
		values[count++] = parse_number(argv[index++]);
	} else {
	    count = read_numeric(from, values);
	}
	if (!count)
	    break;
	if (!EQUAL(scale.operand, 1.0) && cv_transform(values, count, &scale, 1))
	    bu_exit(1, "cv: scaling failed\n");
	write_numeric(to, from, values, count, numbered ? &line : NULL, &high, &low);
    }
    if (high || low)
	fprintf(stderr, "cv: warning: clipped %zu high, %zu low\n", high, low);
    return finish_output();
}

static int
select_bytes(int argc, char **argv)
{
    uint16_t input[SAMPLE_BATCH];
    uint8_t output[SAMPLE_BATCH];
    size_t count;
    unsigned int shift;

    if (argc != 1 || (!BU_STR_EQUAL(argv[0], "high") && !BU_STR_EQUAL(argv[0], "low")))
	bu_exit(1, "%s", usage);
    shift = BU_STR_EQUAL(argv[0], "high") ? CHAR_BIT : 0;
    binary_stream(stdin);
    binary_stream(stdout);
    while ((count = read_records(stdin, input, sizeof(*input), SAMPLE_BATCH))) {
	for (size_t index = 0; index < count; index++)
	    output[index] = (uint8_t)(input[index] >> shift);
	write_samples(output, sizeof(*output), count);
    }
    return finish_output();
}

static int
extract_complex(int argc, char **argv)
{
    enum { REAL, IMAGINARY, MAGNITUDE, PHASE, ZERO_COMPONENT, COMPONENTS };
    static const char * const options[COMPONENTS] = {"-r", "-i", "-m", "-p", "-z"};
    int selected[COMPONENTS] = {0};
    double input[SAMPLE_BATCH][COMPLEX_WIDTH];
    double output[SAMPLE_BATCH * COMPONENTS];
    size_t count;

    if (!argc)
	bu_exit(1, "%s", usage);
    for (int arg = 0; arg < argc; arg++) {
	int component;
	for (component = 0; component < COMPONENTS; component++)
	    if (BU_STR_EQUAL(argv[arg], options[component]))
		break;
	if (component == COMPONENTS)
	    bu_exit(1, "%s", usage);
	selected[component] = 1;
    }
    binary_stream(stdin);
    binary_stream(stdout);
    while ((count = read_records(stdin, input, sizeof(*input), SAMPLE_BATCH))) {
	size_t written = 0;
	for (size_t index = 0; index < count; index++) {
	    double real = input[index][0];
	    double imag = input[index][1];
	    if (selected[REAL])
		output[written++] = real;
	    if (selected[IMAGINARY])
		output[written++] = imag;
	    if (selected[MAGNITUDE])
		output[written++] = hypot(real, imag);
	    if (selected[PHASE])
		output[written++] = ZERO(real) && ZERO(imag) ? 0.0 : atan2(real, imag);
	    if (selected[ZERO_COMPONENT])
		output[written++] = 0.0;
	}
	write_samples(output, sizeof(*output), written);
    }
    return finish_output();
}

static FILE *
open_component(const char *name)
{
    FILE *stream;
    if (BU_STR_EQUAL(name, "."))
	return NULL;
    if (BU_STR_EQUAL(name, "-")) {
	binary_stream(stdin);
	return stdin;
    }
    stream = fopen(name, "rb");
    if (!stream)
	bu_exit(1, "cv: cannot open %s\n", name);
    return stream;
}

static int
interleave_complex(int argc, char **argv)
{
    double real[COMPLEX_BATCH], imag[COMPLEX_BATCH];
    double output[COMPLEX_BATCH][COMPLEX_WIDTH];
    FILE *real_stream, *imag_stream;

    if (argc != 2)
	bu_exit(1, "%s", usage);
    binary_stream(stdout);
    real_stream = open_component(argv[0]);
    imag_stream = open_component(argv[1]);
    for (;;) {
	size_t real_count = real_stream ? read_records(real_stream, real, sizeof(*real), COMPLEX_BATCH) : 0;
	size_t imag_count = imag_stream ? read_records(imag_stream, imag, sizeof(*imag), COMPLEX_BATCH) : 0;
	size_t count = real_count > imag_count ? real_count : imag_count;
	if (!count)
	    break;
	for (size_t index = 0; index < count; index++) {
	    output[index][0] = index < real_count ? real[index] : 0.0;
	    output[index][1] = index < imag_count ? imag[index] : 0.0;
	}
	write_samples(output, sizeof(*output), count);
    }
    if (real_stream && real_stream != stdin)
	fclose(real_stream);
    if (imag_stream && imag_stream != stdin)
	fclose(imag_stream);
    return finish_output();
}

static int
valid_dump_format(const char *format)
{
    int conversions = 0;
    while (*format) {
	if (*format++ != '%')
	    continue;
	if (*format == '%') {
	    format++;
	    continue;
	}
	if (++conversions > 1)
	    return 0;
	while (*format && strchr("-+ #0", *format))
	    format++;
	while (isdigit((unsigned char)*format))
	    format++;
	if (*format == '.') {
	    format++;
	    while (isdigit((unsigned char)*format))
		format++;
	}
	if (*format == 'l')
	    format++;
	if (!*format || !strchr("aAeEfFgG", *format++))
	    return 0;
    }
    return 1;
}

static int
dump_samples(int argc, char **argv, int bitmap)
{
    enum { DEFAULT_IMAGE_WIDTH = 512, MAX_RECORD_BYTES = 64 * 1024 };
    unsigned char *record;
    const char *format = " %g";
    const char *path = NULL;
    FILE *input = stdin;
    long width = DEFAULT_IMAGE_WIDTH;
    int depth = 1, autosize = 0, coordinates = 0, option;
    size_t row = 0, col = 0, record_size;

    while ((option = bu_getopt(argc, argv, bitmap ? "as:n:w:h?" : "acf:s:n:w:#:h?")) != -1) {
	switch (option) {
	    case 'a': autosize = 1; break;
	    case 'c': coordinates = 1; break;
	    case 'f': format = bu_optarg; break;
	    case '#':
		if (!bu_opt_scan_int_range(bu_optarg, &depth, 1, MAX_RECORD_BYTES / SIZEOF_NETWORK_DOUBLE, "depth"))
		    return 1;
		break;
	    case 's':
	    case 'w':
	    case 'n': {
		long dimension;
		if (!bu_opt_scan_long_range(bu_optarg, &dimension, 1, LONG_MAX, "image size"))
		    return 1;
		if (option != 'n')
		    width = dimension;
		autosize = 0;
		break;
	    }
	    case 'h':
		fputs(usage, stdout);
		return finish_output();
	    default: bu_exit(1, "%s", usage);
	}
    }
    if (argc - bu_optind > 1)
	bu_exit(1, "%s", usage);
    if (!valid_dump_format(format))
	bu_exit(1, "cv: expected a format with at most one floating-point conversion\n");

    record_size = bitmap ? sizeof(uint8_t) : (size_t)depth * SIZEOF_NETWORK_DOUBLE;
    if (bu_optind == argc) {
	binary_stream(stdin);
    } else {
	path = argv[bu_optind];
	input = fopen(path, "rb");
	if (!input)
	    bu_exit(1, "cv: cannot open %s\n", path);
	if (autosize) {
	    size_t inferred_width, inferred_height;
	    if (fb_common_file_size(&inferred_width, &inferred_height, path, (int)record_size) &&
		inferred_width && inferred_width <= LONG_MAX)
		width = (long)inferred_width;
	    else
		bu_log("cv: unable to autosize %s\n", path);
	}
    }

    if (bitmap) {
	enum { BITMAP_THRESHOLD = 127 };
	int pixel;
	if (setmode(fileno(stdout), O_BINARY) == -1)
	    bu_exit(1, "cv: cannot set binary stream mode\n");
	while ((pixel = getc(input)) != EOF) {
	    if (putchar(pixel < BITMAP_THRESHOLD ? '#' : '-') == EOF)
		bu_exit(1, "cv: error writing output\n");
	    if (++col == (size_t)width) {
		if (putchar('\n') == EOF)
		    bu_exit(1, "cv: error writing output\n");
		col = 0;
	    }
	}
	if (ferror(input))
	    bu_exit(1, "cv: error reading input\n");
	if (input != stdin)
	    fclose(input);
	return finish_output();
    }
    record = (unsigned char *)bu_malloc(record_size, "cv network double record");
    while (read_records(input, record, record_size, 1)) {
	if (coordinates && printf("%zu %zu", col, row) < 0)
	    bu_exit(1, "cv: error writing output\n");
	for (size_t offset = 0; offset < record_size; offset += SIZEOF_NETWORK_DOUBLE) {
	    double value;
	    bu_cv_ntohd((unsigned char *)&value, record + offset, 1);
	    if (printf(format, value) < 0)
		bu_exit(1, "cv: error writing output\n");
	}
	if (putchar('\n') == EOF)
	    bu_exit(1, "cv: error writing output\n");
	if (++col == (size_t)width) {
	    col = 0;
	    row++;
	}
    }
    bu_free(record, "cv network double record");
    if (input != stdin)
	fclose(input);
    return finish_output();
}

static int
convert_patterns(int argc, char **argv)
{
    enum { PATTERN_BATCH = 64 * 1024 };
    const char *in_pat;
    const char *out_pat;
    int in_cookie, out_cookie;
    size_t iitem, oitem, inbytes, outbytes;
    FILE *infp, *outfp;
    void *ibuf, *obuf;
    size_t m;
    size_t n;

    if (argc < 3 || argc > 5) {
	fputs(usage, stderr);
	return 1;
    }

    in_pat = argv[1];
    if (BU_STR_EQUAL(in_pat, "")) {
	in_pat = "huc";
    } else if (strlen(in_pat) > 4 || strlen(in_pat) < 1) {
	fprintf(stderr, "cv: unrecognized input pattern\n");
	return 1;
    }

    out_pat = argv[2];
    if (BU_STR_EQUAL(out_pat, "")) {
	out_pat = "nuc";
    } else if (strlen(out_pat) > 4 || strlen(out_pat) < 1) {
	fprintf(stderr, "cv: unrecognized output pattern\n");
	return 1;
    }

    if (argc == 5) {
	if ((outfp = fopen(argv[4], "wb")) == NULL) {
	    perror(argv[4]);
	    return 2;
	}
    } else {
	outfp = stdout;
	setmode(fileno(outfp), O_BINARY);
    }

    if (argc >= 4) {
	if ((infp = fopen(argv[3], "rb")) == NULL) {
	    perror(argv[3]);
	    return 3;
	}
    } else {
	infp = stdin;
	setmode(fileno(infp), O_BINARY);
    }

    if (isatty(fileno(outfp))) {
	fprintf(stderr, "cv: trying to send binary output to terminal\n");
	return 5;
    }

    in_cookie = bu_cv_cookie(in_pat);
    out_cookie = bu_cv_cookie(out_pat);
    iitem = bu_cv_itemlen(in_cookie);
    oitem = bu_cv_itemlen(out_cookie);

    if (iitem == 0) {
	fprintf(stderr, "cv: unrecognized input format [%s]\n", in_pat);
	return 6;
    } else if (oitem == 0) {
	fprintf(stderr, "cv: unrecognized output format [%s]\n", out_pat);
	return 6;
    }

    inbytes = PATTERN_BATCH * iitem;
    outbytes = PATTERN_BATCH * oitem;

    ibuf = (void *)bu_malloc(inbytes, "cv input buffer");
    obuf = (void *)bu_malloc(outbytes, "cv output buffer");

    while (!feof(infp)) {
	if ((n = fread(ibuf, iitem, PATTERN_BATCH, infp)) == 0)
	    break;
	m = bu_cv_w_cookie(obuf, out_cookie, outbytes, ibuf, in_cookie, n);
	if (m != n) {
	    bu_log("cv: bu_cv_w_cookie() ret=%zu, count=%zu\n", m, n);
	    return 4;
	}
	m = fwrite(obuf, oitem, n, outfp);
	if (m != n) {
	    perror("fwrite");
	    bu_log("cv: fwrite() ret=%zu, count=%zu\n", m, n);
	    return 5;
	}
    }
    bu_free(ibuf, "cv input buffer");
    bu_free(obuf, "cv output buffer");
    fclose(infp);
    fclose(outfp);

    return 0;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);

    if (argc == 2 && BU_STR_EQUAL(argv[1], "--help")) {
	fputs(usage, stdout);
	return finish_output();
    }
    if (argc > 1 && BU_STR_EQUAL(argv[1], "convert"))
	return convert_samples(argc - 2, argv + 2);
    if (argc > 1 && BU_STR_EQUAL(argv[1], "bytes"))
	return select_bytes(argc - 2, argv + 2);
    if (argc > 1 && BU_STR_EQUAL(argv[1], "extract"))
	return extract_complex(argc - 2, argv + 2);
    if (argc > 1 && BU_STR_EQUAL(argv[1], "interleave"))
	return interleave_complex(argc - 2, argv + 2);
    if (argc > 1 && BU_STR_EQUAL(argv[1], "dump"))
	return dump_samples(argc - 1, argv + 1, 0);
    if (argc > 1 && BU_STR_EQUAL(argv[1], "bitmap"))
	return dump_samples(argc - 1, argv + 1, 1);
    return convert_patterns(argc, argv);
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
