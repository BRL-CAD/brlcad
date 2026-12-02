/*              T E S T _ S E C U R E _ R A N D O M . C
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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
 * copyright notice, this list of conditions and the following disclaimer
 * in the documentation and/or other materials provided with the
 * distribution.
 *
 * 3. The name of the author may not be used to endorse or promote
 * products derived from this software without specific prior written
 * permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS
 * OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT,
 * INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
 * STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include "common.h"

#include <ctype.h>
#include <string.h>

#include "bu/app.h"
#include "bu/secure_random.h"

#define SECURE_RANDOM_TEST_LENGTH 512


int
main(int argc, char **argv)
{
    unsigned char bytes[SECURE_RANDOM_TEST_LENGTH] = {0};
    char token[65] = {0};
    char invalid[64] = "unchanged";
    size_t index;
    int all_zero = 1;

    bu_setprogname(argv[0]);
    (void)argc;

    if (bu_secure_random(NULL, 0) != BRLCAD_OK ||
	bu_secure_random(NULL, 1) != BRLCAD_ERROR ||
	bu_secure_random(bytes, sizeof(bytes)) != BRLCAD_OK)
	return 1;

    for (index = 0; index < sizeof(bytes); index++)
	all_zero = all_zero && bytes[index] == 0;
    if (all_zero)
	return 1;

    if (bu_secure_random_hex(token, sizeof(token)) != BRLCAD_OK ||
	strlen(token) != sizeof(token) - 1)
	return 1;
    for (index = 0; token[index] != '\0'; index++) {
	if (!isdigit((unsigned char)token[index]) &&
	    (token[index] < 'a' || token[index] > 'f'))
	    return 1;
    }

    if (bu_secure_random_hex(invalid, sizeof(invalid)) != BRLCAD_ERROR ||
	invalid[0] != '\0')
	return 1;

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
