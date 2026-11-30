/*                     T E S T _ U U I D . C
 * BRL-CAD
 *
 * Copyright (c) 2016-2026 United States Government as represented by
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

#include "bu/app.h"
#include "bu/str.h"
#include "bu/uuid.h"


static const uint8_t sample_uuid[16] = {
    0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
    0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
};


static int
test_uuid_encode(void)
{
    uint8_t encoded[37] = {0};

    if (bu_uuid_encode(sample_uuid, encoded) != 0)
	return 1;

    return bu_strcmp((const char *)encoded,
	"00112233-4455-6677-8899-AABBCCDDEEFF") != 0;
}


static int
test_uuid_v5(void)
{
    static const uint8_t dns_namespace[16] = {
	0x6b, 0xa7, 0xb8, 0x10, 0x9d, 0xad, 0x11, 0xd1,
	0x80, 0xb4, 0x00, 0xc0, 0x4f, 0xd4, 0x30, 0xc8
    };
    static const uint8_t expected[16] = {
	0x21, 0xf7, 0xf8, 0xde, 0x80, 0x51, 0x5b, 0x89,
	0x86, 0x80, 0x01, 0x95, 0xef, 0x79, 0x8b, 0x6a
    };
    static const uint8_t name[] = "www.widgets.com";
    uint8_t uuid[16] = {0};

    if (bu_uuid_create(uuid, sizeof(name) - 1, name, dns_namespace) != 5)
	return 1;

    return memcmp(uuid, expected, sizeof(uuid)) != 0;
}


static int
test_uuid_decode(void)
{
    static const char valid[] = "{00112233-4455-6677-8899-AABBCCDDEEFF}";
    static const char invalid[] = "00112233-4455-6677-8899-AABBCCDDEEFF!";
    uint8_t decoded[16];

    if (bu_uuid_decode(valid, decoded) != 0
	|| memcmp(decoded, sample_uuid, sizeof(decoded)) != 0)
	return 1;

    if (bu_uuid_decode(invalid, decoded) != 2)
	return 1;

    if (memcmp(decoded, sample_uuid, sizeof(decoded)) != 0)
	return 1;

    return bu_uuid_decode(NULL, decoded) != 1;
}


int
main(int UNUSED(argc), char *argv[])
{
    // Normally this file is part of bu_test, so only set this if it
    // looks like the program name is still unset.
    if (bu_getprogname()[0] == '\0')
	bu_setprogname(argv[0]);

    return test_uuid_encode() || test_uuid_v5() || test_uuid_decode();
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
