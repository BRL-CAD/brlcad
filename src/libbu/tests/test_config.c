/*                 T E S T _ C O N F I G . C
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

#include <string.h>
#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif
#ifdef HAVE_UNISTD_H
#  include <unistd.h>
#endif

#include "bio.h"
#include "bnetwork.h"
#include "bu/app.h"

#if defined(_WIN32) && !defined(__CYGWIN__) && !defined(__MINGW32__)
#  if defined(HAVE_FORK) || defined(HAVE_VFORK)
#    error "Native Windows must not report fork or vfork"
#  endif
#endif

static int
test_pipe(void)
{
#ifdef HAVE_PIPE
    static const char message[] = "binary\r\npipe";
    char result[sizeof(message)] = {0};
    int descriptors[2] = {-1, -1};

    if (pipe(descriptors) != 0)
	return 1;
    if (write(descriptors[1], message, sizeof(message)) != (ssize_t)sizeof(message))
	return 1;
    if (close(descriptors[1]) != 0)
	return 1;
    descriptors[1] = -1;
    if (read(descriptors[0], result, sizeof(result)) != (ssize_t)sizeof(result))
	return 1;
    if (close(descriptors[0]) != 0)
	return 1;
    return memcmp(message, result, sizeof(message)) != 0;
#else
    return 0;
#endif
}

int
main(int UNUSED(argc), char *argv[])
{
    pid_t process_id = (pid_t)0;
    socklen_t socket_length = (socklen_t)0;
#ifdef HAVE_GID_T
    gid_t group_id = (gid_t)0;
    if (group_id)
	return 1;
#endif
#ifdef HAVE_UID_T
    uid_t user_id = (uid_t)0;
    if (user_id)
	return 1;
#endif
    mode_t mode = (mode_t)(S_IRUSR | S_IWUSR | S_IXUSR);
    int open_flags = O_RDONLY | O_BINARY | O_CREAT;
    int access_flags = R_OK | W_OK | X_OK | F_OK;
    int descriptors = STDIN_FILENO + STDOUT_FILENO + STDERR_FILENO;

    bu_setprogname(argv[0]);

    if (process_id || socket_length)
	return 1;
    if (!mode || open_flags < 0 || access_flags < 0 || descriptors < 0)
	return 1;
    return test_pipe();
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
