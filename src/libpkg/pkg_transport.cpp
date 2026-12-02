/*                  P K G _ T R A N S P O R T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2025-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file libpkg/pkg_transport.cpp
 *
 * Transport probe, pair, connect, mux, and fd-move implementations.
 */

#include "common.h"

#include "bio.h"
#include "bsocket.h"
#include "bnetwork.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <cinttypes>
#include <cstddef>
#include <ctime>
#include <vector>

#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif
#ifdef HAVE_SYS_SOCKET_H
#  include <sys/socket.h>
#endif
#ifdef HAVE_SYS_UN_H
#  include <sys/un.h>
#endif
#ifdef HAVE_NETINET_IN_H
#  include <netinet/in.h>
#endif
#ifdef HAVE_ARPA_INET_H
#  include <arpa/inet.h>
#endif
#ifndef _WIN32
#  include <unistd.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#  ifdef HAVE_POLL_H
#    include <poll.h>
#  endif
#  ifdef HAVE_SYS_SELECT_H
#    include <sys/select.h>
#  endif
#endif

#include "pkg.h"

/* Internal pkg.c helpers used by this translation unit (not public API). */
extern "C" {
struct pkg_conn *pkg_open_fds(int rfd, int wfd,
                              const struct pkg_switch *switchp,
                              pkg_errlog errlog);
}


/* ================================================================== */
/* Internal helpers                                                     */
/* ================================================================== */

static void
_pkg_build_addr_env(struct pkg_conn *pc)
{
    snprintf(pc->pkc_addr_env, sizeof(pc->pkc_addr_env),
             "%s=%s", PKG_ADDR_ENVVAR, pc->pkc_addr);
}


static void
_pkg_safe_name(char *output, size_t output_size, const char *input)
{
    size_t output_index = 0;

    if (!output || output_size == 0)
	return;
    if (!input)
	input = "";
    for (size_t input_index = 0; input[input_index] != '\0' &&
	    output_index < output_size - 1; input_index++) {
	unsigned char character = (unsigned char)input[input_index];
	if (isalnum(character) || character == '-' || character == '_' ||
	    character == '.')
	    output[output_index++] = (char)character;
	else
	    output[output_index++] = '_';
    }
    output[output_index] = '\0';
}


static int
_pkg_parse_int(const char *text, int minimum, int maximum, const char **end)
{
    char *parse_end = NULL;
    long value;

    if (!text || !isdigit((unsigned char)text[0])) return -1;
    errno = 0;
    value = strtol(text, &parse_end, 10);
    if (parse_end == text || errno == ERANGE || value < minimum ||
            value > maximum)
        return -1;
    if (end)
        *end = parse_end;
    else if (*parse_end != '\0')
        return -1;
    return (int)value;
}


static int
_pkg_parse_fd_pair(const char *text, int *read_fd, int *write_fd)
{
    const char *separator;

    if (!read_fd || !write_fd ||
            (*read_fd = _pkg_parse_int(text, 0, INT_MAX, &separator)) < 0 ||
            *separator != ',')
        return -1;
    *write_fd = _pkg_parse_int(separator + 1, 0, INT_MAX, NULL);
    return *write_fd < 0 ? -1 : 0;
}


#ifdef _WIN32
static int
_pkg_parse_handle_pair(const char *text, uint64_t *read_handle,
        uint64_t *write_handle)
{
    char *separator = NULL;
    char *end = NULL;

    if (!text || !isxdigit((unsigned char)text[0]) || !read_handle ||
            !write_handle)
        return -1;
    errno = 0;
    *read_handle = strtoull(text, &separator, 16);
    if (separator == text || errno == ERANGE || *read_handle > UINTPTR_MAX ||
            *separator != ',' || !isxdigit((unsigned char)separator[1]))
        return -1;
    errno = 0;
    *write_handle = strtoull(separator + 1, &end, 16);
    if (end == separator + 1 || errno == ERANGE ||
            *write_handle > UINTPTR_MAX || *end != '\0')
        return -1;
    return 0;
}
#endif


#ifdef _WIN32
static int
_pkg_wsa_start_pair(void)
{
    WSADATA wsa;

    /* Each returned connection releases one WinSock reference. */
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        return -1;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        WSACleanup();
        return -1;
    }
    return 0;
}


static void
_pkg_wsa_cleanup_pair(void)
{
    WSACleanup();
    WSACleanup();
}
#endif


/* ================================================================== */
/* Transport 1: anonymous pipe                                          */
/* ================================================================== */

#ifndef _WIN32
static int
_try_pipe(struct pkg_conn **parent_end, struct pkg_conn **child_end,
          const struct pkg_switch *switchp, pkg_errlog errlog)
{
    int pc[2], cp[2];   /* pc: parent->child,  cp: child->parent */
    if (pipe(pc) < 0) return -1;
    if (pipe(cp) < 0) { close(pc[0]); close(pc[1]); return -1; }

    /* Parent: reads from cp[0], writes to pc[1] */
    struct pkg_conn *pe = pkg_open_fds(cp[0], pc[1], switchp, errlog);
    if (pe == PKC_ERROR || pe == PKC_NULL) {
        close(pc[0]); close(pc[1]); close(cp[0]); close(cp[1]);
        return -1;
    }

    /* Child: reads from pc[0], writes to cp[1] */
    struct pkg_conn *ce = pkg_open_fds(pc[0], cp[1], switchp, errlog);
    if (ce == PKC_ERROR || ce == PKC_NULL) {
        pkg_close(pe);
        close(pc[0]); close(cp[1]);
        return -1;
    }

    snprintf(ce->pkc_addr, sizeof(ce->pkc_addr), "pipe:%d,%d", pc[0], cp[1]);
    _pkg_build_addr_env(ce);
    snprintf(pe->pkc_addr, sizeof(pe->pkc_addr), "pipe_parent:%d,%d", cp[0], pc[1]);
    _pkg_build_addr_env(pe);

    *parent_end = pe;
    *child_end  = ce;
    return 0;
}
#else /* _WIN32 */
static int
_try_pipe(struct pkg_conn **parent_end, struct pkg_conn **child_end,
          const struct pkg_switch *switchp, pkg_errlog errlog)
{
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength              = sizeof(sa);
    sa.bInheritHandle       = TRUE;

    HANDLE hReadPC = INVALID_HANDLE_VALUE;
    HANDLE hWritePC = INVALID_HANDLE_VALUE;
    HANDLE hReadCP = INVALID_HANDLE_VALUE;
    HANDLE hWriteCP = INVALID_HANDLE_VALUE;
    int pc_r = -1;
    int pc_w = -1;
    int cp_r = -1;
    int cp_w = -1;
    int parent_read_fd = -1;
    int parent_write_fd = -1;
    uint64_t child_read_handle = 0;
    uint64_t child_write_handle = 0;
    struct pkg_conn *pe = PKC_NULL;
    struct pkg_conn *ce = PKC_NULL;

    if (!CreatePipe(&hReadPC, &hWritePC, &sa, 0))
        goto fail;
    if (!CreatePipe(&hReadCP, &hWriteCP, &sa, 0))
        goto fail;
    if (!SetHandleInformation(hWritePC, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(hReadCP, HANDLE_FLAG_INHERIT, 0))
        goto fail;

    pc_r = _open_osfhandle((intptr_t)hReadPC, _O_RDONLY | _O_BINARY);
    if (pc_r < 0) goto fail;
    hReadPC = INVALID_HANDLE_VALUE;
    pc_w = _open_osfhandle((intptr_t)hWritePC, _O_WRONLY | _O_BINARY);
    if (pc_w < 0) goto fail;
    hWritePC = INVALID_HANDLE_VALUE;
    cp_r = _open_osfhandle((intptr_t)hReadCP, _O_RDONLY | _O_BINARY);
    if (cp_r < 0) goto fail;
    hReadCP = INVALID_HANDLE_VALUE;
    cp_w = _open_osfhandle((intptr_t)hWriteCP, _O_WRONLY | _O_BINARY);
    if (cp_w < 0) goto fail;
    hWriteCP = INVALID_HANDLE_VALUE;

    child_read_handle = (uint64_t)(uintptr_t)_get_osfhandle(pc_r);
    child_write_handle = (uint64_t)(uintptr_t)_get_osfhandle(cp_w);
    parent_read_fd = cp_r;
    parent_write_fd = pc_w;

    pe = pkg_open_fds(cp_r, pc_w, switchp, errlog);
    if (pe == PKC_ERROR || pe == PKC_NULL) goto fail;
    cp_r = -1;
    pc_w = -1;
    ce = pkg_open_fds(pc_r, cp_w, switchp, errlog);
    if (ce == PKC_ERROR || ce == PKC_NULL) goto fail;
    pc_r = -1;
    cp_w = -1;

    snprintf(ce->pkc_addr, sizeof(ce->pkc_addr),
             "pipe_win:%" PRIx64 ",%" PRIx64,
             child_read_handle, child_write_handle);
    _pkg_build_addr_env(ce);
    snprintf(pe->pkc_addr, sizeof(pe->pkc_addr), "pipe_parent:%d,%d",
             parent_read_fd, parent_write_fd);
    _pkg_build_addr_env(pe);

    *parent_end = pe;
    *child_end  = ce;
    return 0;

fail:
    if (ce != PKC_NULL && ce != PKC_ERROR) pkg_close(ce);
    if (pe != PKC_NULL && pe != PKC_ERROR) pkg_close(pe);
    if (pc_r >= 0) _close(pc_r);
    if (pc_w >= 0) _close(pc_w);
    if (cp_r >= 0) _close(cp_r);
    if (cp_w >= 0) _close(cp_w);
    if (hReadPC != INVALID_HANDLE_VALUE) CloseHandle(hReadPC);
    if (hWritePC != INVALID_HANDLE_VALUE) CloseHandle(hWritePC);
    if (hReadCP != INVALID_HANDLE_VALUE) CloseHandle(hReadCP);
    if (hWriteCP != INVALID_HANDLE_VALUE) CloseHandle(hWriteCP);
    return -1;
}
#endif /* _WIN32 */


/* ================================================================== */
/* Transport 2: socketpair (POSIX only)                                 */
/* ================================================================== */

#if defined(HAVE_SYS_UN_H) && !defined(_WIN32)
static int
_try_socketpair(struct pkg_conn **parent_end, struct pkg_conn **child_end,
                const struct pkg_switch *switchp, pkg_errlog errlog)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) return -1;

    struct pkg_conn *pe = pkg_open_fds(sv[0], sv[0], switchp, errlog);
    if (pe == PKC_ERROR || pe == PKC_NULL) {
        close(sv[0]); close(sv[1]); return -1;
    }
    struct pkg_conn *ce = pkg_open_fds(sv[1], sv[1], switchp, errlog);
    if (ce == PKC_ERROR || ce == PKC_NULL) {
        pkg_close(pe); close(sv[1]); return -1;
    }

    snprintf(ce->pkc_addr, sizeof(ce->pkc_addr), "socket:%d", sv[1]);
    _pkg_build_addr_env(ce);
    snprintf(pe->pkc_addr, sizeof(pe->pkc_addr), "socket_parent:%d", sv[0]);
    _pkg_build_addr_env(pe);

    *parent_end = pe;
    *child_end  = ce;
    return 0;
}
#endif


/* ================================================================== */
/* Transport 3: TCP loopback (synchronous connect + accept)             */
/* ================================================================== */

static int
_try_tcp(struct pkg_conn **parent_end, struct pkg_conn **child_end,
         const struct pkg_switch *switchp, pkg_errlog errlog)
{
    int lsock, csock, psock;
    struct sockaddr_in sa, bound, csa, client_local, peer;
#ifdef _WIN32
    int blen, plen;
#else
    socklen_t blen, plen;
#endif
    int port;
    int opt = 1;

#ifdef _WIN32
    if (_pkg_wsa_start_pair() != 0)
        return -1;
    lsock = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (lsock == (int)INVALID_SOCKET) {
        _pkg_wsa_cleanup_pair();
        return -1;
    }
#else
    lsock = socket(AF_INET, SOCK_STREAM, 0);
    if (lsock < 0) return -1;
#endif
    setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    memset(&sa, 0, sizeof(sa));
    sa.sin_family      = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port        = 0;
    if (bind(lsock, (struct sockaddr*)&sa, sizeof(sa)) < 0 ||
            listen(lsock, 1) < 0) {
#ifdef _WIN32
        closesocket((SOCKET)lsock);
        _pkg_wsa_cleanup_pair();
#else
        close(lsock);
#endif
        return -1;
    }

    blen = sizeof(bound);
    memset(&bound, 0, sizeof(bound));
    getsockname(lsock, (struct sockaddr*)&bound, &blen);
    port = ntohs(bound.sin_port);

#ifdef _WIN32
    csock = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (csock == (int)INVALID_SOCKET) {
        closesocket((SOCKET)lsock);
        _pkg_wsa_cleanup_pair();
        return -1;
    }
#else
    csock = socket(AF_INET, SOCK_STREAM, 0);
    if (csock < 0) { close(lsock); return -1; }
#endif

    memset(&csa, 0, sizeof(csa));
    csa.sin_family      = AF_INET;
    csa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    csa.sin_port        = htons((uint16_t)port);
    if (connect(csock, (struct sockaddr*)&csa, sizeof(csa)) < 0) {
#ifdef _WIN32
        closesocket((SOCKET)csock); closesocket((SOCKET)lsock);
        _pkg_wsa_cleanup_pair();
#else
        close(csock); close(lsock);
#endif
        return -1;
    }

    plen = sizeof(client_local);
    memset(&client_local, 0, sizeof(client_local));
    if (getsockname(csock, (struct sockaddr *)&client_local, &plen) < 0) {
#ifdef _WIN32
        closesocket((SOCKET)csock); closesocket((SOCKET)lsock);
        _pkg_wsa_cleanup_pair();
#else
        close(csock); close(lsock);
#endif
        return -1;
    }

    plen = sizeof(peer);
    memset(&peer, 0, sizeof(peer));
#ifdef _WIN32
    psock = (int)accept((SOCKET)lsock, (struct sockaddr*)&peer, &plen);
    closesocket((SOCKET)lsock);
    if (psock == (int)INVALID_SOCKET) {
        closesocket((SOCKET)csock);
        _pkg_wsa_cleanup_pair();
        return -1;
    }
#else
    psock = accept(lsock, (struct sockaddr*)&peer, &plen);
    close(lsock);
    if (psock < 0) { close(csock); return -1; }
#endif

    if (peer.sin_family != AF_INET ||
            peer.sin_addr.s_addr != client_local.sin_addr.s_addr ||
            peer.sin_port != client_local.sin_port) {
#ifdef _WIN32
        closesocket((SOCKET)psock); closesocket((SOCKET)csock);
        _pkg_wsa_cleanup_pair();
#else
        close(psock); close(csock);
#endif
        return -1;
    }

    struct pkg_conn *pe = pkg_open_fds(psock, psock, switchp, errlog);
    if (pe == PKC_ERROR || pe == PKC_NULL) {
#ifdef _WIN32
        closesocket((SOCKET)psock); closesocket((SOCKET)csock);
        _pkg_wsa_cleanup_pair();
#else
        close(psock); close(csock);
#endif
        return -1;
    }
    struct pkg_conn *ce = pkg_open_fds(csock, csock, switchp, errlog);
    if (ce == PKC_ERROR || ce == PKC_NULL) {
        pkg_close(pe);
#ifdef _WIN32
        closesocket((SOCKET)csock);
        /* pkg_close(pe) released the other pair reference. */
        WSACleanup();
#else
        close(csock);
#endif
        return -1;
    }

    *parent_end = pe;
    *child_end  = ce;
    return 0;
}


/* ================================================================== */
/* Probe order helper                                                   */
/* ================================================================== */

static int
_try_one(pkg_transport_t t, struct pkg_conn **pe, struct pkg_conn **ce,
         const struct pkg_switch *switchp, pkg_errlog errlog)
{
    switch (t) {
        case PKG_TRANSPORT_PIPE:
            return _try_pipe(pe, ce, switchp, errlog);
#if defined(HAVE_SYS_UN_H) && !defined(_WIN32)
        case PKG_TRANSPORT_SOCKET:
            return _try_socketpair(pe, ce, switchp, errlog);
#endif
        case PKG_TRANSPORT_TCP:
            return _try_tcp(pe, ce, switchp, errlog);
        default:
            return -1;
    }
}

static pkg_transport_t
_read_prefer_env(void)
{
    const char *v = getenv(PKG_TRANSPORT_PREFER_ENVVAR);
    if (!v) return PKG_TRANSPORT_AUTO;
    if (strcmp(v, "pipe")   == 0) return PKG_TRANSPORT_PIPE;
    if (strcmp(v, "socket") == 0) return PKG_TRANSPORT_SOCKET;
    if (strcmp(v, "tcp")    == 0) return PKG_TRANSPORT_TCP;
    return PKG_TRANSPORT_AUTO;
}


/* ================================================================== */
/* Public: pkg_pair / pkg_pair_prefer                                   */
/* ================================================================== */

int
pkg_pair_prefer(struct pkg_conn **parent_end, struct pkg_conn **child_end,
                const struct pkg_switch *switchp, pkg_errlog errlog,
                pkg_transport_t preferred)
{
    pkg_transport_t order[3];
    int i, pos;

    if (!parent_end || !child_end) return -1;
    *parent_end = PKC_NULL;
    *child_end = PKC_NULL;
    if (preferred < PKG_TRANSPORT_AUTO || preferred > PKG_TRANSPORT_TCP)
        return -1;

    order[0] = PKG_TRANSPORT_PIPE;
    order[1] = PKG_TRANSPORT_SOCKET;
    order[2] = PKG_TRANSPORT_TCP;

    if (preferred > PKG_TRANSPORT_AUTO) {
        pos = 0;
        for (i = 0; i < 3; ++i)
            if (order[i] == preferred) { pos = i; break; }
        if (pos > 0) {
            pkg_transport_t tmp = order[0];
            order[0] = order[pos];
            order[pos] = tmp;
        }
    }

    for (i = 0; i < 3; ++i) {
        if (_try_one(order[i], parent_end, child_end, switchp, errlog) == 0)
            return 0;
    }
    return -1;
}

int
pkg_pair(struct pkg_conn **parent_end, struct pkg_conn **child_end,
         const struct pkg_switch *switchp, pkg_errlog errlog)
{
    return pkg_pair_prefer(parent_end, child_end, switchp, errlog, _read_prefer_env());
}


/* ================================================================== */
/* Address API                                                          */
/* ================================================================== */

const char *
pkg_child_addr_env(struct pkg_conn *pc)
{
    if (!pc || pc == PKC_ERROR) return NULL;
    if (pc->pkc_addr[0] != '\0' &&
            (pc->pkc_addr_env[0] == '\0' ||
             strstr(pc->pkc_addr_env, pc->pkc_addr) == NULL)) {
        _pkg_build_addr_env(pc);
    }
    return (pc->pkc_addr_env[0] != '\0') ? pc->pkc_addr_env : NULL;
}

const char *
pkg_child_addr(struct pkg_conn *pc)
{
    if (!pc || pc == PKC_ERROR) return NULL;
    return (pc->pkc_addr[0] != '\0') ? pc->pkc_addr : NULL;
}


int
pkg_addr_uses_inherited_fds(const char *addr)
{
    if (!addr)
        return 0;
    if (strncmp(addr, "pipe:", 5) == 0)
        return 1;
#ifdef _WIN32
    return strncmp(addr, "pipe_win:", 9) == 0;
#else
    return strncmp(addr, "socket:", 7) == 0;
#endif
}

int
pkg_addr_is_ipc_listener(const char *addr)
{
    if (!addr) return 0;
#ifdef _WIN32
    if (strncmp(addr, "npipe:", 6) == 0)
	return 1;
#endif
#if defined(HAVE_SYS_UN_H) && !defined(_WIN32)
    if (strncmp(addr, "unix-private:", 13) == 0)
	return 1;
    if (strncmp(addr, "unix:", 5) == 0)
	return 1;
#  if defined(__linux__)
    if (strncmp(addr, "unix-abstract:", 14) == 0)
	return 1;
#  endif
#endif
    return 0;
}

int
pkg_ipc_addr(char *addr, size_t len, const char *name_hint)
{
    static std::atomic<unsigned long> counter{0};
    const char *hint = (name_hint && name_hint[0]) ? name_hint : "brlcad-pkg";
#ifndef _WIN32
    const char *tmpdir = getenv("TMPDIR");
#  if defined(HAVE_SYS_UN_H) && defined(HAVE_GETEUID)
    char safe_hint[32] = {0};
    time_t now = time(NULL);
    int need;
#  endif

    if (!addr || len == 0)
	return -1;

    if (!tmpdir || tmpdir[0] == '\0')
	tmpdir = "/tmp";

#  if defined(HAVE_SYS_UN_H) && defined(HAVE_GETEUID)
    if (tmpdir[0] != '/')
	tmpdir = "/tmp";
    _pkg_safe_name(safe_hint, sizeof(safe_hint), hint);
    if (safe_hint[0] == '\0')
	snprintf(safe_hint, sizeof(safe_hint), "%s", "brlcad-pkg");
    need = snprintf(addr, len,
	"unix-private:%s/.%s-%lu-%ld-%lld-%lu/socket",
	tmpdir, safe_hint, (unsigned long)geteuid(), (long)getpid(),
	(long long)now, counter.fetch_add(1, std::memory_order_relaxed));
    if (need < 0 || (size_t)need >= len) {
	addr[0] = '\0';
	return -1;
    }

    if (strlen(addr + 13) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
	if (strcmp(tmpdir, "/tmp") != 0) {
	    need = snprintf(addr, len,
		"unix-private:/tmp/.%s-%lu-%ld-%lld-%lu/socket",
		safe_hint, (unsigned long)geteuid(), (long)getpid(),
		(long long)now,
		counter.fetch_add(1, std::memory_order_relaxed));
	    if (need < 0 || (size_t)need >= len ||
		    strlen(addr + 13) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
		addr[0] = '\0';
		return -1;
	    }
	} else {
	    addr[0] = '\0';
	    return -1;
	}
    }
    return 0;
#  endif
    (void)hint;
    (void)counter;
    addr[0] = '\0';
    return -1;
#else
    char safe_hint[64] = {0};
    time_t now = time(NULL);
    int need;

    if (!addr || len == 0)
	return -1;

    _pkg_safe_name(safe_hint, sizeof(safe_hint), hint);
    if (safe_hint[0] == '\0')
	snprintf(safe_hint, sizeof(safe_hint), "%s", "brlcad-pkg");

    need = snprintf(addr, len, "npipe:\\\\.\\pipe\\%s-%lu-%lld-%lu",
		    safe_hint, (unsigned long)GetCurrentProcessId(),
		    (long long)now,
		    counter.fetch_add(1, std::memory_order_relaxed));
    if (need < 0 || (size_t)need >= len) {
	addr[0] = '\0';
	return -1;
    }
    return 0;
#endif
}


/* ================================================================== */
/* pkg_connect_addr / pkg_connect_env                                   */
/* ================================================================== */

struct pkg_conn *
pkg_connect_addr(const char *addr, const struct pkg_switch *switchp, pkg_errlog errlog)
{
    if (!addr) return PKC_ERROR;

#ifdef _WIN32
    if (strncmp(addr, "npipe:", 6) == 0) {
	const char *pipe_name = addr + 6;
	HANDLE h = INVALID_HANDLE_VALUE;
	HANDLE hRead = INVALID_HANDLE_VALUE;
	HANDLE hWrite = INVALID_HANDLE_VALUE;
	HANDLE proc = GetCurrentProcess();
	int rfd = -1;
	int wfd = -1;
	DWORD mode = PIPE_READMODE_BYTE;

	if (!pipe_name || pipe_name[0] == '\0')
	    return PKC_ERROR;

	for (;;) {
	    h = CreateFileA(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL,
			    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	    if (h != INVALID_HANDLE_VALUE)
		break;
	    if (GetLastError() != ERROR_PIPE_BUSY)
		return PKC_ERROR;
	    if (!WaitNamedPipeA(pipe_name, 5000))
		return PKC_ERROR;
	}

	(void)SetNamedPipeHandleState(h, &mode, NULL, NULL);

	if (!DuplicateHandle(proc, h, proc, &hRead, 0, FALSE, DUPLICATE_SAME_ACCESS) ||
		!DuplicateHandle(proc, h, proc, &hWrite, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
	    if (hRead != INVALID_HANDLE_VALUE) CloseHandle(hRead);
	    if (hWrite != INVALID_HANDLE_VALUE) CloseHandle(hWrite);
	    CloseHandle(h);
	    return PKC_ERROR;
	}
	CloseHandle(h);

	rfd = _open_osfhandle((intptr_t)hRead, _O_RDONLY | _O_BINARY);
	wfd = _open_osfhandle((intptr_t)hWrite, _O_WRONLY | _O_BINARY);
	if (rfd < 0 || wfd < 0) {
	    if (rfd >= 0) _close(rfd); else CloseHandle(hRead);
	    if (wfd >= 0) _close(wfd); else CloseHandle(hWrite);
	    return PKC_ERROR;
	}

	struct pkg_conn *pc = pkg_adopt_fds(rfd, wfd, switchp, errlog);
	if (pc != PKC_ERROR && pc != PKC_NULL) {
	    snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s", addr);
	    _pkg_build_addr_env(pc);
	} else {
	    _close(rfd);
	    _close(wfd);
	}
	return pc;
    }

    if (strncmp(addr, "pipe_win:", 9) == 0) {
        uint64_t hr64 = 0, hw64 = 0;
        if (_pkg_parse_handle_pair(addr + 9, &hr64, &hw64) == 0) {
            HANDLE hRead  = (HANDLE)(uintptr_t)hr64;
            HANDLE hWrite = (HANDLE)(uintptr_t)hw64;
            DWORD read_flags = 0;
            DWORD write_flags = 0;
            if (!GetHandleInformation(hRead, &read_flags) ||
                    !GetHandleInformation(hWrite, &write_flags)) {
                if (errlog) {
                    char message[256];
                    snprintf(message, sizeof(message),
                        "pkg_connect_addr: inherited pipe handle is invalid "
                        "(error %lu)\n", (unsigned long)GetLastError());
                    errlog(message);
                }
                return PKC_ERROR;
            }
            int rfd = _open_osfhandle((intptr_t)hRead,  _O_RDONLY | _O_BINARY);
            int wfd = _open_osfhandle((intptr_t)hWrite, _O_WRONLY | _O_BINARY);
            if (rfd >= 0 && wfd >= 0) {
                struct pkg_conn *pc = pkg_adopt_fds(rfd, wfd, switchp, errlog);
                if (pc != PKC_ERROR && pc != PKC_NULL) {
                    snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s", addr);
                    _pkg_build_addr_env(pc);
                }
                return pc;
            }
            if (errlog) {
                char message[256];
                snprintf(message, sizeof(message),
                    "pkg_connect_addr: could not adopt inherited pipe "
                    "handles (errno %d)\n", errno);
                errlog(message);
            }
            if (rfd >= 0) _close(rfd);
            if (wfd >= 0) _close(wfd);
        }
        return PKC_ERROR;
    }
#endif

    if (strncmp(addr, "pipe:", 5) == 0) {
        int rfd = -1, wfd = -1;
        if (_pkg_parse_fd_pair(addr + 5, &rfd, &wfd) == 0) {
            struct pkg_conn *pc = pkg_adopt_fds(rfd, wfd, switchp, errlog);
            if (pc != PKC_ERROR && pc != PKC_NULL) {
                snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s", addr);
                _pkg_build_addr_env(pc);
            }
            return pc;
        }
        return PKC_ERROR;
    }

    if (strncmp(addr, "pipe_parent:", 12) == 0) {
        int rfd = -1, wfd = -1;
        if (_pkg_parse_fd_pair(addr + 12, &rfd, &wfd) == 0) {
            struct pkg_conn *pc = pkg_adopt_fds(rfd, wfd, switchp, errlog);
            if (pc != PKC_ERROR && pc != PKC_NULL) {
                snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s", addr);
                _pkg_build_addr_env(pc);
            }
            return pc;
        }
        return PKC_ERROR;
    }

#if defined(HAVE_SYS_UN_H) && !defined(_WIN32)
    if (strncmp(addr, "unix-abstract:", 14) == 0) {
#  if defined(__linux__)
	int csock;
	struct sockaddr_un csa;
	const char *name = addr + 14;
	size_t name_len = strlen(name);

	if (name_len == 0 || name_len >= sizeof(csa.sun_path) - 1)
	    return PKC_ERROR;

	csock = socket(AF_UNIX, SOCK_STREAM, 0);
	if (csock < 0)
	    return PKC_ERROR;

	memset(&csa, 0, sizeof(csa));
	csa.sun_family = AF_UNIX;
	csa.sun_path[0] = '\0';
	memcpy(csa.sun_path + 1, name, name_len);

	if (connect(csock, (struct sockaddr *)&csa,
		    offsetof(struct sockaddr_un, sun_path) + 1 + name_len) < 0) {
	    close(csock);
	    return PKC_ERROR;
	}

	struct pkg_conn *pc = pkg_adopt_fds(csock, csock, switchp, errlog);
	if (pc != PKC_ERROR && pc != PKC_NULL) {
	    snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s", addr);
	    _pkg_build_addr_env(pc);
	}
	return pc;
#  else
	return PKC_ERROR;
#  endif
    }

    if (strncmp(addr, "unix-private:", 13) == 0 ||
	    strncmp(addr, "unix:", 5) == 0) {
	int csock;
	struct sockaddr_un csa;
	const char *path = addr +
	    (strncmp(addr, "unix-private:", 13) == 0 ? 13 : 5);

	if (path[0] == '\0' || strlen(path) >= sizeof(csa.sun_path))
	    return PKC_ERROR;

	csock = socket(AF_UNIX, SOCK_STREAM, 0);
	if (csock < 0)
	    return PKC_ERROR;

	memset(&csa, 0, sizeof(csa));
	csa.sun_family = AF_UNIX;
	snprintf(csa.sun_path, sizeof(csa.sun_path), "%s", path);

	if (connect(csock, (struct sockaddr *)&csa, sizeof(csa)) < 0) {
	    close(csock);
	    return PKC_ERROR;
	}

	struct pkg_conn *pc = pkg_adopt_fds(csock, csock, switchp, errlog);
	if (pc != PKC_ERROR && pc != PKC_NULL) {
	    snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s", addr);
	    _pkg_build_addr_env(pc);
	}
	return pc;
    }
#endif

    if (strncmp(addr, "socket:", 7) == 0) {
        int sfd = -1;
        sfd = _pkg_parse_int(addr + 7, 0, INT_MAX, NULL);
        if (sfd >= 0) {
            struct pkg_conn *pc = pkg_adopt_fds(sfd, sfd, switchp, errlog);
            if (pc != PKC_ERROR && pc != PKC_NULL) {
                snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s", addr);
                _pkg_build_addr_env(pc);
            }
            return pc;
        }
        return PKC_ERROR;
    }

    if (strncmp(addr, "socket_parent:", 14) == 0) {
        int sfd = -1;
        sfd = _pkg_parse_int(addr + 14, 0, INT_MAX, NULL);
        if (sfd >= 0) {
            struct pkg_conn *pc = pkg_adopt_fds(sfd, sfd, switchp, errlog);
            if (pc != PKC_ERROR && pc != PKC_NULL) {
                snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s", addr);
                _pkg_build_addr_env(pc);
            }
            return pc;
        }
        return PKC_ERROR;
    }

    if (strncmp(addr, "tcp:", 4) == 0) {
        int port = 0;
        port = _pkg_parse_int(addr + 4, 1, 65535, NULL);
        if (port >= 0) {
            int csock;
            struct sockaddr_in csa;
#ifdef _WIN32
            WSADATA wsa;
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
                return PKC_ERROR;
            csock = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (csock == (int)INVALID_SOCKET) {
                WSACleanup();
                return PKC_ERROR;
            }
#else
            csock = socket(AF_INET, SOCK_STREAM, 0);
            if (csock < 0) return PKC_ERROR;
#endif
            memset(&csa, 0, sizeof(csa));
            csa.sin_family      = AF_INET;
            csa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            csa.sin_port        = htons((uint16_t)port);
            if (connect(csock, (struct sockaddr*)&csa, sizeof(csa)) < 0) {
#ifdef _WIN32
                closesocket((SOCKET)csock);
                WSACleanup();
#else
                close(csock);
#endif
                return PKC_ERROR;
            }
            struct pkg_conn *pc = pkg_adopt_fds(csock, csock, switchp, errlog);
            if (pc != PKC_ERROR && pc != PKC_NULL) {
                snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s", addr);
                _pkg_build_addr_env(pc);
            } else {
#ifdef _WIN32
                closesocket((SOCKET)csock);
                WSACleanup();
#else
                close(csock);
#endif
            }
            return pc;
        }
        return PKC_ERROR;
    }

    return PKC_ERROR;
}

struct pkg_conn *
pkg_connect_env(const struct pkg_switch *switchp, pkg_errlog errlog)
{
    const char *addr = getenv(PKG_ADDR_ENVVAR);
    if (!addr) return PKC_ERROR;
    return pkg_connect_addr(addr, switchp, errlog);
}


/* ================================================================== */
/* pkg_adopt_fds / pkg_adopt_stdio                                      */
/* ================================================================== */

struct pkg_conn *
pkg_adopt_fds(int rfd, int wfd, const struct pkg_switch *switchp, pkg_errlog errlog)
{
    return pkg_open_fds(rfd, wfd, switchp, errlog);
}

struct pkg_conn *
pkg_adopt_stdio(const struct pkg_switch *switchp, pkg_errlog errlog)
{
    return pkg_open_fds(STDIN_FILENO, STDOUT_FILENO, switchp, errlog);
}


/* ================================================================== */
/* pkg_move_high_fd                                                     */
/* ================================================================== */

#ifdef _WIN32
static int
_pkg_dup_fd_min(int fd, int min_fd)
{
    std::vector<int> low_fds;
    int moved_fd;
    HANDLE source_handle = (HANDLE)_get_osfhandle(fd);
    DWORD source_flags = 0;

    if (fd >= min_fd)
        return fd;
    if (source_handle == INVALID_HANDLE_VALUE ||
            !GetHandleInformation(source_handle, &source_flags))
        return -1;
    while ((moved_fd = _dup(fd)) >= 0 && moved_fd < min_fd)
        low_fds.push_back(moved_fd);
    for (int low_fd : low_fds)
        (void)_close(low_fd);
    if (moved_fd >= 0) {
        HANDLE moved_handle = (HANDLE)_get_osfhandle(moved_fd);
        if (moved_handle == INVALID_HANDLE_VALUE ||
                !SetHandleInformation(moved_handle, HANDLE_FLAG_INHERIT,
                    source_flags & HANDLE_FLAG_INHERIT)) {
            (void)_close(moved_fd);
            return -1;
        }
    }
    return moved_fd;
}
#endif


int
pkg_move_high_fd(struct pkg_conn *pc, int min_fd)
{
    if (!pc || pc == PKC_ERROR || min_fd < 3) return -1;

#ifdef _WIN32
    if (pc->pkc_tx_kind != 1)
        return pc->pkc_fd >= min_fd ? 0 : -1;

    int moved_read_fd = _pkg_dup_fd_min(pc->pkc_in_fd, min_fd);
    if (moved_read_fd < 0)
        return -1;
    int moved_write_fd = pc->pkc_out_fd == pc->pkc_in_fd ? moved_read_fd :
        _pkg_dup_fd_min(pc->pkc_out_fd, min_fd);
    if (moved_write_fd < 0) {
        if (moved_read_fd != pc->pkc_in_fd)
            (void)_close(moved_read_fd);
        return -1;
    }

    if (moved_read_fd != pc->pkc_in_fd)
        (void)_close(pc->pkc_in_fd);
    if (moved_write_fd != pc->pkc_out_fd && pc->pkc_out_fd != pc->pkc_in_fd)
        (void)_close(pc->pkc_out_fd);
    pc->pkc_in_fd = moved_read_fd;
    pc->pkc_out_fd = moved_write_fd;

    if (strncmp(pc->pkc_addr, "pipe_win:", 9) == 0) {
        uint64_t read_handle = (uint64_t)(uintptr_t)_get_osfhandle(moved_read_fd);
        uint64_t write_handle = (uint64_t)(uintptr_t)_get_osfhandle(moved_write_fd);
        snprintf(pc->pkc_addr, sizeof(pc->pkc_addr),
            "pipe_win:%" PRIx64 ",%" PRIx64, read_handle, write_handle);
        _pkg_build_addr_env(pc);
    } else if (strncmp(pc->pkc_addr, "pipe_parent:", 12) == 0) {
        snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "pipe_parent:%d,%d",
            moved_read_fd, moved_write_fd);
        _pkg_build_addr_env(pc);
    }
    return 0;
#else
    if (pc->pkc_tx_kind != 1) {
        /* Socket/TCP: move pkc_fd */
        if (pc->pkc_fd >= 0 && pc->pkc_fd < min_fd) {
            const bool child_endpoint = strncmp(pc->pkc_addr, "socket:", 7) == 0;
            const bool parent_endpoint = strncmp(pc->pkc_addr, "socket_parent:", 14) == 0;
            int nfd = fcntl(pc->pkc_fd, F_DUPFD, min_fd);
            if (nfd < 0) return -1;
            close(pc->pkc_fd);
            pc->pkc_fd     = nfd;
            pc->pkc_in_fd  = nfd;
            pc->pkc_out_fd = nfd;
            if (child_endpoint || parent_endpoint) {
                snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s%d",
                    child_endpoint ? "socket:" : "socket_parent:", nfd);
                _pkg_build_addr_env(pc);
            }
        }
        return 0;
    }

    /* Pipe transport: move read fd */
    if (pc->pkc_in_fd >= 0 && pc->pkc_in_fd < min_fd) {
        int nfd = fcntl(pc->pkc_in_fd, F_DUPFD, min_fd);
        if (nfd < 0) return -1;
        if (pc->pkc_out_fd == pc->pkc_in_fd)
            pc->pkc_out_fd = nfd;
        close(pc->pkc_in_fd);
        pc->pkc_in_fd = nfd;
    }

    /* Pipe transport: move write fd (if different) */
    if (pc->pkc_out_fd >= 0 && pc->pkc_out_fd < min_fd &&
            pc->pkc_out_fd != pc->pkc_in_fd)
    {
        int nfd = fcntl(pc->pkc_out_fd, F_DUPFD, min_fd);
        if (nfd < 0) return -1;
        close(pc->pkc_out_fd);
        pc->pkc_out_fd = nfd;
    }

    /* Preserve which side of the pair this address represents. */
    if (pc->pkc_addr[0] != '\0') {
        const bool parent_endpoint = strncmp(pc->pkc_addr,
            "pipe_parent:", 12) == 0;
        snprintf(pc->pkc_addr, sizeof(pc->pkc_addr), "%s%d,%d",
                 parent_endpoint ? "pipe_parent:" : "pipe:",
                 pc->pkc_in_fd, pc->pkc_out_fd);
        _pkg_build_addr_env(pc);
    }

    return 0;
#endif
}


static int
_pkg_fd_poll(int fd, int is_socket [[maybe_unused]])
{
    if (fd < 0)
        return -1;

#ifdef _WIN32
    if (!is_socket) {
        HANDLE pipe_handle = (HANDLE)_get_osfhandle(fd);
        DWORD available = 0;
        if (pipe_handle == INVALID_HANDLE_VALUE)
            return -1;
        if (GetFileType(pipe_handle) == FILE_TYPE_PIPE) {
            if (PeekNamedPipe(pipe_handle, NULL, 0, NULL, &available, NULL))
                return available > 0 ? 1 : 0;
            DWORD error = GetLastError();
            if (error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA ||
                    error == ERROR_PIPE_NOT_CONNECTED)
                return 1;
            return -1;
        }
        DWORD wait_result = WaitForSingleObject(pipe_handle, 0);
        if (wait_result == WAIT_OBJECT_0)
            return 1;
        return wait_result == WAIT_TIMEOUT ? 0 : -1;
    }
#endif

#if defined(HAVE_POLL_H) && !defined(_WIN32)
    struct pollfd descriptor = {fd, POLLIN, 0};
    int selected;
    do {
        selected = poll(&descriptor, 1, 0);
    } while (selected < 0 && errno == EINTR);
    if (selected <= 0)
        return selected;
    return (descriptor.revents & (POLLIN | POLLHUP)) ? 1 :
        ((descriptor.revents & (POLLERR | POLLNVAL)) ? -1 : 0);
#else
    fd_set readable;
    struct timeval timeout = {0, 0};
#ifndef _WIN32
    if (fd >= FD_SETSIZE)
        return -1;
#endif
    FD_ZERO(&readable);
    FD_SET(fd, &readable);
    int selected = select(fd + 1, &readable, NULL, NULL, &timeout);
    if (selected <= 0)
        return selected;
    return FD_ISSET(fd, &readable) ? 1 : 0;
#endif
}


int
pkg_conn_poll(const struct pkg_conn *pc)
{
    if (!pc || pc == PKC_ERROR)
        return -1;
    if (pc->pkc_tls_pending && pc->pkc_tls_ctx &&
            pc->pkc_tls_pending(pc->pkc_tls_ctx))
        return 1;
    return _pkg_fd_poll(pkg_get_read_fd(pc), pc->pkc_tx_kind == 0);
}


/* ================================================================== */
/* pkg_mux_t: cross-platform read-readiness multiplexer                */
/* ================================================================== */

#ifndef _WIN32

struct pkg_mux {
    std::vector<int> entries;
    std::vector<int> ready;
};

pkg_mux_t *
pkg_mux_create(void)
{
    return new pkg_mux_t();
}

void
pkg_mux_destroy(pkg_mux_t *m)
{
    if (!m) return;
    delete m;
}

int
pkg_mux_add_fd(pkg_mux_t *m, int fd, int /*is_socket*/)
{
    if (!m || fd < 0) return -1;
    for (int entry : m->entries)
        if (entry == fd) return 0;
    m->entries.push_back(fd);
    return 0;
}

int
pkg_mux_add_conn(pkg_mux_t *m, const struct pkg_conn *pc)
{
    if (!m || !pc || pc == PKC_ERROR) return -1;
    int fd = pkg_get_read_fd(pc);
    return pkg_mux_add_fd(m, fd, 0);
}

int
pkg_mux_add_listener(pkg_mux_t *m, const pkg_listener_t *L)
{
    if (!m || !L) return -1;
    int fd = pkg_get_listener_fd(L);
    return pkg_mux_add_fd(m, fd, 1);
}

void
pkg_mux_remove_fd(pkg_mux_t *m, int fd)
{
    if (!m || fd < 0) return;
    for (auto it = m->entries.begin(); it != m->entries.end(); ++it)
        if (*it == fd) { m->entries.erase(it); return; }
}

int
pkg_mux_wait(pkg_mux_t *m, int timeout_ms)
{
    if (!m) return -1;
    m->ready.clear();
    if (m->entries.empty()) return 0;
#ifdef HAVE_POLL_H
    std::vector<struct pollfd> descriptors;
    descriptors.reserve(m->entries.size());
    for (int fd : m->entries)
        descriptors.push_back({fd, POLLIN, 0});
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
    int wait_ms = timeout_ms;
    int selected;
    do {
        selected = poll(descriptors.data(), descriptors.size(), wait_ms);
        if (selected >= 0 || errno != EINTR)
            break;
        if (timeout_ms < 0)
            continue;
        const auto remaining = deadline - std::chrono::steady_clock::now();
        if (remaining <= std::chrono::steady_clock::duration::zero())
            return 0;
        wait_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
            remaining + std::chrono::milliseconds(1) -
            std::chrono::steady_clock::duration(1)).count());
    } while (true);
    if (selected <= 0)
        return selected;
    for (const auto &descriptor : descriptors) {
        if (descriptor.revents & (POLLIN | POLLHUP))
            m->ready.push_back(descriptor.fd);
        else if (descriptor.revents & (POLLERR | POLLNVAL))
            return -1;
    }
    return (int)m->ready.size();
#else
    if (m->entries.size() > FD_SETSIZE)
        return -1;
    int max_fd = -1;
    for (int fd : m->entries) {
        if (fd >= FD_SETSIZE)
            return -1;
        if (fd > max_fd) max_fd = fd;
    }
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
    fd_set readable;
    int selected;
    do {
        FD_ZERO(&readable);
        for (int fd : m->entries)
            FD_SET(fd, &readable);
        struct timeval tv, *tvp = NULL;
        if (timeout_ms >= 0) {
            auto remaining = deadline - std::chrono::steady_clock::now();
            if (timeout_ms == 0)
                remaining = std::chrono::steady_clock::duration::zero();
            if (remaining <= std::chrono::steady_clock::duration::zero() && timeout_ms > 0)
                return 0;
            const auto microseconds = std::chrono::duration_cast<std::chrono::microseconds>(remaining);
            tv.tv_sec = static_cast<long>(microseconds.count() / 1000000);
            tv.tv_usec = static_cast<long>(microseconds.count() % 1000000);
            tvp = &tv;
        }
        selected = select(max_fd + 1, &readable, NULL, NULL, tvp);
    } while (selected < 0 && errno == EINTR);
    if (selected <= 0)
        return selected;
    for (int fd : m->entries)
        if (FD_ISSET(fd, &readable)) m->ready.push_back(fd);
    return (int)m->ready.size();
#endif
}

int
pkg_mux_is_ready_fd(const pkg_mux_t *m, int fd)
{
    if (!m || fd < 0) return 0;
    for (int ready_fd : m->ready)
        if (ready_fd == fd) return 1;
    return 0;
}

int
pkg_mux_is_ready_conn(const pkg_mux_t *m, const struct pkg_conn *pc)
{
    if (!m || !pc || pc == PKC_ERROR) return 0;
    return pkg_mux_is_ready_fd(m, pkg_get_read_fd(pc));
}

int
pkg_mux_is_ready_listener(const pkg_mux_t *m, const pkg_listener_t *L)
{
    if (!m || !L) return 0;
    return pkg_mux_is_ready_fd(m, pkg_get_listener_fd(L));
}

#else /* _WIN32 */

struct pkg_mux_entry {
    int    fd;
    int    is_socket;
    HANDLE pipe_h;
};

struct pkg_mux {
    std::vector<pkg_mux_entry> entries;
    std::vector<int>           ready;
};

pkg_mux_t *
pkg_mux_create(void)
{
    return new pkg_mux_t();
}

void
pkg_mux_destroy(pkg_mux_t *m)
{
    if (!m) return;
    delete m;
}

int
pkg_mux_add_fd(pkg_mux_t *m, int fd, int is_socket)
{
    if (!m || fd < 0) return -1;
    for (auto &e : m->entries)
        if (e.fd == fd) return 0;
    pkg_mux_entry ent;
    ent.fd = fd;
    ent.is_socket = is_socket ? 1 : 0;
    if (is_socket) {
        ent.pipe_h = INVALID_HANDLE_VALUE;
    } else {
        HANDLE h = (HANDLE)_get_osfhandle(fd);
        ent.pipe_h = (h != INVALID_HANDLE_VALUE && GetFileType(h) == FILE_TYPE_PIPE)
                     ? h : INVALID_HANDLE_VALUE;
    }
    m->entries.push_back(ent);
    return 0;
}

int
pkg_mux_add_conn(pkg_mux_t *m, const struct pkg_conn *pc)
{
    if (!m || !pc || pc == PKC_ERROR) return -1;
    int fd = pkg_get_read_fd(pc);
    int is_socket = (pc->pkc_tx_kind == 0) ? 1 : 0;
    return pkg_mux_add_fd(m, fd, is_socket);
}

int
pkg_mux_add_listener(pkg_mux_t *m, const pkg_listener_t *L)
{
    if (!m || !L) return -1;
    return pkg_mux_add_fd(m, pkg_get_listener_fd(L), 1);
}

void
pkg_mux_remove_fd(pkg_mux_t *m, int fd)
{
    if (!m) return;
    for (auto it = m->entries.begin(); it != m->entries.end(); ++it)
        if (it->fd == fd) { m->entries.erase(it); return; }
}

int
pkg_mux_wait(pkg_mux_t *m, int timeout_ms)
{
    if (!m) return -1;
    m->ready.clear();
    if (m->entries.empty()) return 0;
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        for (const auto &entry : m->entries) {
            int status = _pkg_fd_poll(entry.fd, entry.is_socket);
            if (status < 0)
                return -1;
            if (status > 0)
                m->ready.push_back(entry.fd);
        }
        if (!m->ready.empty() || timeout_ms == 0)
            return (int)m->ready.size();

        DWORD delay = 10;
        if (timeout_ms > 0) {
            ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= (ULONGLONG)timeout_ms)
                return 0;
            ULONGLONG remaining = (ULONGLONG)timeout_ms - elapsed;
            if (remaining < delay)
                delay = (DWORD)remaining;
        }
        Sleep(delay);
    }
}

int
pkg_mux_is_ready_fd(const pkg_mux_t *m, int fd)
{
    if (!m || fd < 0) return 0;
    for (int r : m->ready)
        if (r == fd) return 1;
    return 0;
}

int
pkg_mux_is_ready_conn(const pkg_mux_t *m, const struct pkg_conn *pc)
{
    if (!m || !pc || pc == PKC_ERROR) return 0;
    return pkg_mux_is_ready_fd(m, pkg_get_read_fd(pc));
}

int
pkg_mux_is_ready_listener(const pkg_mux_t *m, const pkg_listener_t *L)
{
    if (!m || !L) return 0;
    return pkg_mux_is_ready_fd(m, pkg_get_listener_fd(L));
}

#endif /* _WIN32 */


/* Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
