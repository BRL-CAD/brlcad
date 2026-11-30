/*                     T E S T _ S O R T . C
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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
#include "bu.h"
#include "bn.h"
#include "string.h"


/* Sort signed integers from small to big. */
static int
comp_int(const void *num1, const void *num2, void *UNUSED(arg))
{
    const int value1 = *(const int *)num1;
    const int value2 = *(const int *)num2;

    return (value1 > value2) - (value1 < value2);
}


/* Sort unsigned integers from small to big. */
static int
comp_uint(const void *num1, const void *num2, void *UNUSED(arg))
{
    const unsigned int value1 = *(const unsigned int *)num1;
    const unsigned int value2 = *(const unsigned int *)num2;

    return (value1 > value2) - (value1 < value2);
}


/* sort from small to big for fastf_t */
static int
comp_2(const void *num1, const void *num2, void *UNUSED(arg))
{
    if (*(fastf_t *)num1 > *(fastf_t *)num2)
	return 1;
    else if ((*(fastf_t *)num1 < *(fastf_t *)num2))
	return -1;
    return 0;
}


/* sort strings based on ASCII-table */
static int
comp_3(const void *str1, const void *str2, void *UNUSED(arg))
{
    return bu_strcmp((char *)str1, (char *)str2);
}


/* sort fastf_t's by their distance to cmp */
static int
comp_4(const void *num1, const void *num2, void *cmp)
{
    if (fabs(*(fastf_t *)num1 - *(fastf_t *)cmp) > fabs((*(fastf_t *)num2)- *(fastf_t *)cmp))
	return 1;
    else if (fabs(*(fastf_t *)num1 - *(fastf_t *)cmp) < fabs((*(fastf_t *)num2)- *(fastf_t *)cmp))
	return -1;
    return 0;
}


static int comparison_count = 0;


static int
count_compare(const void *UNUSED(left), const void *UNUSED(right), void *UNUSED(context))
{
    comparison_count++;
    return 0;
}


int
main(int argc, char *argv[])
{
    int arg_1[6] = {5, 2, 6, -15, 168, 3};
    int exp_1[6] = {-15, 2, 3, 5, 6, 168};
    unsigned int arg_2[8] = {56, 4, 7, 156, 2, 0, 23, 8};
    unsigned int exp_2[8] = {0, 2, 4, 7, 8, 23, 56, 156};
    fastf_t arg_3[5] = {5.5, 3.8, -5.5, 1, -7};
    fastf_t exp_3[5] = {-7, -5.5, 1, 3.8, 5.5};
    fastf_t arg_4[7] = {7.42, -5.2, -5.9, 7.36, 7.0, 0, 7.36};
    fastf_t exp_4[7] = {-5.9, -5.2, 0, 7.0, 7.36, 7.36, 7.42};
    char arg_5[4][256] = {"Zfg", "ZFg", "azf", "bzf"};
    char exp_5[4][256] = {"ZFg", "Zfg", "azf", "bzf"};
    char arg_6[3][256] = {"test", "BAB", "aab"};
    char exp_6[3][256] = {"BAB", "aab", "test"};
    fastf_t cmp_7 = -2;
    fastf_t arg_7[9] = {-3, 7, -9, 34, 33, -34, 0, -12, 6};
    fastf_t exp_7[9] = {-3, 0, -9, 6, 7, -12, -34, 33, 34};
    fastf_t cmp_8 = 3;
    fastf_t arg_8[5] = {-5, 23, 5.5, 0, 2};
    fastf_t exp_8[5] = {2, 5.5, 0, -5, 23};
    fastf_t arg_9[5] = {0, 0, 0, 0, 0};
    fastf_t exp_9[5] = {0, 0, 0, 0, 0};
    fastf_t arg_10[5] = {INFINITY, 5, 5.2, 0, -INFINITY};
    fastf_t exp_10[5] = {-INFINITY, 0, 5, 5.2, INFINITY};
    int i, function_num;

    // Normally this file is part of bu_test, so only set this if it
    // looks like the program name is still unset.
    if (bu_getprogname()[0] == '\0')
	bu_setprogname(argv[0]);

    if (argc != 2) {
	bu_log("Usage: %s {function_num}\n", argv[0]);
	bu_exit(1, "ERROR: wrong number of parameters");
    }

    sscanf(argv[1], "%d", &function_num);
    switch (function_num) {
	case 11: {
	    int singleton = 42;
	    comparison_count = 0;
	    bu_sort(NULL, 0, sizeof(singleton), count_compare, NULL);
	    bu_sort(&singleton, 1, sizeof(singleton), count_compare, NULL);
	    return singleton != 42 || comparison_count != 0;
	}
	case 1:
	    bu_sort(&arg_1, 6, sizeof(int), comp_int, NULL);
	    for (i = 0; i < 6; i++)
		if (arg_1[i] != exp_1[i])
		    return 1;
	    break;
	case 2:
	    bu_sort(&arg_2, 8, sizeof(int), comp_uint, NULL);
	    for (i = 0; i < 8; i++)
		if (arg_2[i] != exp_2[i])
		    return 1;
	    break;
	case 3:
	    bu_sort(&arg_3, 5, sizeof(fastf_t), comp_2, NULL);
	    for (i = 0; i < 5; i++)
		if (!EQUAL(arg_3[i], exp_3[i]))
		    return 1;
	    break;
	case 4:
	    bu_sort(&arg_4, 7, sizeof(fastf_t), comp_2, NULL);
	    for (i = 0; i < 7; i++)
		if (!EQUAL(arg_4[i], exp_4[i]))
		    return 1;
	    break;
	case 5:
	    bu_sort(&arg_5, 4, sizeof(char[256]), comp_3, NULL);
	    for (i = 0; i < 4; i++)
		if (bu_strcmp(arg_5[i], exp_5[i]) != 0)
		    return 1;
	    break;
	case 6:
	    bu_sort(&arg_6, 3, sizeof(char[256]), comp_3, NULL);
	    for (i = 0; i < 3; i++)
		if (bu_strcmp(arg_6[i], exp_6[i]) != 0)
		    return 1;
	    break;
	case 7:
	    bu_sort(&arg_7, 9, sizeof(fastf_t), comp_4, &cmp_7);
	    for (i = 0; i < 9; i++)
		if (!EQUAL(arg_7[i], exp_7[i]))
		    return 1;
	    break;
	case 8:
	    bu_sort(&arg_8, 5, sizeof(fastf_t), comp_4, &cmp_8);
	    for (i = 0; i < 5; i++)
		if (!EQUAL(arg_8[i], exp_8[i]))
		    return 1;
	    break;
	case 9:
	    bu_sort(&arg_9, 5, sizeof(fastf_t), comp_2, NULL);
	    for (i = 0; i < 5; i++)
		if (!EQUAL(arg_9[i], exp_9[i]))
		    return 1;
	    break;
	case 10:
	    bu_sort(&arg_10, 5, sizeof(fastf_t), comp_2, NULL);
	    for (i = 0; i < 5; i++)
		if ((!EQUAL(arg_10[i], exp_10[i]) && (!isinf(arg_10[i]) || !isinf(exp_10[i]))) || ((exp_10[i] < 0) != (arg_10[i] < 0)))
		    return 1;
	    break;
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
