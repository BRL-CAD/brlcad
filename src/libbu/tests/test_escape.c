/*                   T E S T _ E S C A P E . C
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

#include "bu.h"


static int
esc_compare(const char *input, const char *output, const char *correct)
{
    if (BU_STR_EQUAL(output, correct)) {
	printf("%24s -> %28s [PASS]\n", input, output);
	return 1;
    } else {
	printf("%24s -> %28s [FAIL]  (should be '%s')\n", input, output, correct);
	return 0;
    }
}


static int
esc_test3(int test_num)
{
    int pass = 0;
    char *bufp;
    char buffer[32];
    switch (test_num) {
	case 1:
	    bufp = bu_str_unescape(bu_str_escape("abc", "b", buffer, 32), NULL, 0);
	    pass = esc_compare("abc", bufp, "abc");
	    bu_free(bufp, NULL);
	    return !pass;
	case 2:
	    bufp = bu_str_unescape(bu_str_escape("abc\\cba", "b", buffer, 32), NULL, 0);
	    pass = esc_compare("abc\\cba", bufp, "abccba");
	    bu_free(bufp, NULL);
	    return !pass;
	case 3:
	    bufp = bu_str_unescape(bu_str_escape("abc\\\\cba", "b", buffer, 32), NULL, 0);
	    pass = esc_compare("abc\\\\cba", bufp, "abc\\cba");
	    bu_free(bufp, NULL);
	    return !pass;
	case 4:
	    bufp = bu_str_unescape(bu_str_escape("abc\\\\\\c\\ba\\", "b", buffer, 32), NULL, 0);
	    pass = esc_compare("abc\\\\\\c\\ba\\", bufp, "abc\\c\\ba");
	    bu_free(bufp, NULL);
	    return !pass;
	default:
	    pass += esc_test3(1);
	    pass += esc_test3(2);
	    pass += esc_test3(3);
	    pass += esc_test3(4);
	    return (pass == 4) ? 0 : 1;
    }
}


int
main(int ac, char *av[])
{
    int function_num = 0;
    int test_num = 0;
    char buffer[32];

    // Normally this file is part of bu_test, so only set this if it
    // looks like the program name is still unset.
    if (bu_getprogname()[0] == '\0')
	bu_setprogname(av[0]);

    if (ac < 3)
	bu_exit(1, "Usage: %s {function_number} {test_number}\n", av[0]);

    sscanf(av[1], "%d", &function_num);
    sscanf(av[2], "%d", &test_num);

    if (function_num == 1) {
#define CMP_UNESC(in, out) esc_compare((in), bu_str_unescape((in), buffer, 32), (out))
	switch (test_num) {
	    case 1:
		return !CMP_UNESC(NULL, "");
	    case 2:
		return !CMP_UNESC("", "");
	    case 3:
		return !CMP_UNESC(" ", " ");
	    case 4:
		return !CMP_UNESC("hello", "hello");
	    case 5:
		return !CMP_UNESC("\"", "\"");
	    case 6:
		return !CMP_UNESC("\'", "\'");
	    case 7:
		return !CMP_UNESC("\\", "");
	    case 8:
		return !CMP_UNESC("\\\"", "\"");
	    case 9:
		return !CMP_UNESC("\\\\", "\\");
	    case 10:
		return !CMP_UNESC("\"hello\"", "\"hello\"");
	    case 11:
		return !CMP_UNESC("\'hello\'", "'hello'");
	    case 12:
		return !CMP_UNESC("\\hello", "hello");
	    case 13:
		return !CMP_UNESC("\\hello\"", "hello\"");
	    case 14:
		return !CMP_UNESC("hello\\\\", "hello\\");
	    case 15:
		return !CMP_UNESC("\"hello\'\"", "\"hello'\"");
	    case 16:
		return !CMP_UNESC("\"hello\'", "\"hello'");
	    case 17:
		return !CMP_UNESC("\'hello\'", "'hello'");
	    case 18:
		return !CMP_UNESC("\'hello\"", "'hello\"");
	    case 19:
		return !CMP_UNESC("\"\"hello\"", "\"\"hello\"");
	    case 20:
		return !CMP_UNESC("\'\'hello\'\'", "''hello''");
	    case 21:
		return !CMP_UNESC("\'\"hello\"\'", "'\"hello\"'");
	    case 22:
		return !CMP_UNESC("\"\"hello\"\"", "\"\"hello\"\"");
	    case 23:
		return !CMP_UNESC("\\\"\\\"\\\"hello\\", "\"\"\"hello");
	}
	return 1;
    }

    if (function_num == 2) {
#define CMP_ESC(in, c, out) esc_compare((in), bu_str_escape((in), (c), buffer, 32), (out))
	switch (test_num) {
	    case 1:
		return !CMP_ESC(NULL, NULL, "");
	    case 2:
		return !CMP_ESC(NULL, "", "");
	    case 3:
		return !CMP_ESC("", NULL, "");
	    case 4:
		return !CMP_ESC("", "", "");
	    case 5:
		return !CMP_ESC(" ", "", " ");
	    case 6:
		return !CMP_ESC("[ ]", " ", "[\\ ]");
	    case 7:
		return !CMP_ESC("[  ]", " ", "[\\ \\ ]");
	    case 8:
		return !CMP_ESC("h e l l o", " ", "h\\ e\\ l\\ l\\ o");
	    case 9:
		return !CMP_ESC("h\\ ello", " ", "h\\\\ ello");
	    case 10:
		return !CMP_ESC("[]", "\\", "[]");
	    case 11:
		return !CMP_ESC("\\", "\\", "\\\\");
	    case 12:
		return !CMP_ESC("\\\\", "\\", "\\\\\\\\");
	    case 13:
		return !CMP_ESC("\\a\\b", "\\", "\\\\a\\\\b");
	    case 14:
		return !CMP_ESC("abc", "a", "\\abc");
	    case 15:
		return !CMP_ESC("abc", "b", "a\\bc");
	    case 16:
		return !CMP_ESC("abc", "c", "ab\\c");
	    case 17:
		return !CMP_ESC("abc", "ab", "\\a\\bc");
	    case 18:
		return !CMP_ESC("abc", "bc", "a\\b\\c");
	    case 19:
		return !CMP_ESC("abc", "abc", "\\a\\b\\c");
	    case 20:
		return !CMP_ESC("aaa", "bc", "aaa");
	    case 21:
		return !CMP_ESC("aaa", "a", "\\a\\a\\a");
	    case 22:
		return !CMP_ESC("aaa", "aaa", "\\a\\a\\a");
	    case 23:
		return !CMP_ESC("abc", "^a", "a\\b\\c");
	    case 24:
		return !CMP_ESC("abc", "^b", "\\ab\\c");
	    case 25:
		return !CMP_ESC("abc", "^c", "\\a\\bc");
	    case 26:
		return !CMP_ESC("abc", "^ab", "ab\\c");
	    case 27:
		return !CMP_ESC("abc", "^bc", "\\abc");
	    case 28:
		return !CMP_ESC("abc", "^abc", "abc");
	    case 29:
		return !CMP_ESC("aaa", "^bc", "\\a\\a\\a");
	    case 30:
		return !CMP_ESC("aaa", "^a", "aaa");
	    case 31:
		return !CMP_ESC("aaa", "^aaa", "aaa");
	    /* character ranges, as documented in bu/str.h */
	    case 32:
		return !CMP_ESC("my fair lady", "a-zA-Z", "\\m\\y \\f\\a\\i\\r \\l\\a\\d\\y");
	    case 33:
		return !CMP_ESC("x5y-", "0-9", "x\\5y-");
	    case 34:
		return !CMP_ESC("a-c", "^a-c", "a\\-c");
	    /* a dash at either end of the expression is literal */
	    case 35:
		return !CMP_ESC("a-b", "-", "a\\-b");
	    case 36:
		return !CMP_ESC("a-z", "a-", "\\a\\-z");
	    case 37:
		return !CMP_ESC("a-z", "-z", "a\\-\\z");
	    /* a reversed range is not a range: all three characters are literal */
	    case 38:
		return !CMP_ESC("b-za", "z-a", "b\\-\\z\\a");
	    /* a dash right after the circumflex is literal */
	    case 39:
		return !CMP_ESC("a-b", "^-", "\\a-\\b");
	    /* the example from bu/str.h: "0-9a-c" is "0123456789abc" */
	    case 40:
		return !CMP_ESC("x1bd", "0-9a-c", "x\\1\\bd");
	}
	return 1;
    }

    if (function_num == 3) {
	return esc_test3(test_num);
    }

    return 1;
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
