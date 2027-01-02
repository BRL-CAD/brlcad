/*               T E S T _ C O N F I G . C P P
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
 * 2. Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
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

#include <cmath>
#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif

#include "bio.h"
#include "bnetwork.h"
#include "bu/app.h"

#if defined(_MSVC_LANG)
static_assert(_MSVC_LANG >= 201703L, "BRL-CAD requires C++17");
#else
static_assert(__cplusplus >= 201703L, "BRL-CAD requires C++17");
#endif

class config_names
{
public:
    int open() const { return 1; }
    int close() const { return 2; }
    int read() const { return 3; }
};

int
main(int UNUSED(argc), char *argv[])
{
    config_names names;
    pid_t process_id = static_cast<pid_t>(0);
    socklen_t socket_length = static_cast<socklen_t>(0);
#ifdef HAVE_GID_T
    gid_t group_id = static_cast<gid_t>(0);
    if (group_id)
	return 1;
#endif
#ifdef HAVE_UID_T
    uid_t user_id = static_cast<uid_t>(0);
    if (user_id)
	return 1;
#endif
    mode_t mode = static_cast<mode_t>(S_IRUSR | S_IWUSR | S_IXUSR);
    double value = std::asinh(1.0) + std::fmax(1.0, 2.0);
    double adjacent = std::nextafter(value, 0.0);
    float adjacent_float = std::nextafter(1.0f, 2.0f);
    long double adjacent_long = std::nextafter(1.0L, 2.0L);

    bu_setprogname(argv[0]);

    if (process_id || socket_length || !mode)
	return 1;
    if (names.open() + names.close() + names.read() != 6)
	return 1;
    if (std::isnan(adjacent) || std::isinf(adjacent))
	return 1;
    return (adjacent_float > 1.0f && adjacent_long > 1.0L) ? 0 : 1;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
