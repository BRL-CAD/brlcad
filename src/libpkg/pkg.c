/*                           P K G . C
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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
/** @file libpkg/pkg.c
 *
 * LIBPKG provides routines to manage multiplexing and de-multiplexing
 * synchronous and asynchronous messages across stream connections.
 *
 */

#include "common.h"

#include <ctype.h>
#include <stdlib.h>
#include <limits.h>
#include <stddef.h>
#include <time.h>
#include <string.h>
#include <fcntl.h>


#ifdef HAVE_SYS_PARAM_H
#  include <sys/param.h>
#endif
#ifdef HAVE_SYS_TIME_H
#  include <sys/time.h>
#endif
#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif
#ifdef HAVE_SYS_STAT_H
#  include <sys/stat.h>
#endif

#ifdef HAVE_WINSOCK2_H
#  include <process.h>
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <sys/socket.h>
#  include <sys/ioctl.h>	/* for FIONBIO */
#  include <netinet/in.h>	/* for htons(), etc. */
#  include <netdb.h>
#  include <netinet/tcp.h>	/* for TCP_NODELAY sockopt */
#  include <arpa/inet.h>
#  undef LITTLE_ENDIAN		/* defined in netinet/{ip.h, tcp.h} */
#endif

/* Not all systems with "BSD Networking" include UNIX Domain sockets */
#ifdef HAVE_SYS_UN_H
#  include <sys/un.h>		/* UNIX Domain sockets */
#endif

#ifdef n16
/* Encore multimax */
#  include <sys/h/socket.h>
#  include <sys/ioctl.h>
#  include <sys/netinet/in.h>
#  include <sys/aux/netdb.h>
#  include <sys/netinet/tcp.h>
#endif

#ifdef HAVE_SYS_UIO_H
#  include <sys/uio.h>		/* for struct iovec (writev) */
#endif

#include <errno.h>

#include "bio.h"

#include "pkg.h"

#ifdef __cplusplus
extern "C" {
#endif
struct pkg_conn *pkg_open_fds(int rfd, int wfd, const struct pkg_switch *switchp, void (*errlog)(const char *msg));
#ifdef __cplusplus
}
#endif

static int
_pkg_resolve_ipv4(const char *host, struct in_addr *address)
{
    struct addrinfo hints = {0};
    struct addrinfo *result = NULL;
    int status;

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    status = getaddrinfo(host, NULL, &hints, &result);
    if (status != 0 || result == NULL)
	return -1;

    *address = ((struct sockaddr_in *)result->ai_addr)->sin_addr;
    freeaddrinfo(result);
    return 0;
}

/* compatibility for pedantic bug/limitation in gcc 4.6.2, need to
 * mark macros as extensions else they may emit "ISO C forbids
 * braced-groups within expressions" warnings.
 */
#if defined(__extension__) && GCC_PREREQ(4, 6) && !GCC_PREREQ(4, 7)

#  if defined(FD_SET) && defined(__FD_SET)
#    undef FD_SET
#    define FD_SET(x, y) __extension__ __FD_SET((x), (y))
#  endif

#  if defined(FD_ISSET) && defined(__FD_ISSET)
#    undef FD_ISSET
#    define FD_ISSET(x, y) __extension__ __FD_ISSET((x), (y))
#  endif

#endif /* __extension__ */


/* XXX is this really necessary?  the _read() and _write()
 * compatibility macros should take care of this.
 */
#ifdef HAVE_WINSOCK2_H
static int _pkg_read_win(int d, void *buf, int nbytes) {
    intptr_t osfd = _get_osfhandle(d);
    HANDLE h = (HANDLE)osfd;
    if (h != INVALID_HANDLE_VALUE && GetFileType(h) == FILE_TYPE_PIPE) {
        DWORD nr = 0;
        if (!ReadFile(h, buf, (DWORD)nbytes, &nr, NULL))
            return (GetLastError() == ERROR_BROKEN_PIPE) ? 0 : -1;
        return (int)nr;
    }
    return recv((SOCKET)(uintptr_t)d, (char *)buf, nbytes, 0);
}
static int _pkg_send_win(int d, const void *buf, int nbytes) {
    intptr_t osfd = _get_osfhandle(d);
    HANDLE h = (HANDLE)osfd;
    if (h != INVALID_HANDLE_VALUE && GetFileType(h) == FILE_TYPE_PIPE) {
        DWORD nw = 0;
        if (!WriteFile(h, buf, (DWORD)nbytes, &nw, NULL))
            return -1;
        return (int)nw;
    }
    return send((SOCKET)(uintptr_t)d, (const char *)buf, nbytes, 0);
}
#  define PKG_READ(d, buf, nbytes) _pkg_read_win((d), (buf), (int)(nbytes))
#  define PKG_SEND(d, buf, nbytes) _pkg_send_win((d), (buf), (int)(nbytes))
#else
#  define PKG_READ(d, buf, nbytes) read((d), (buf), (nbytes))
#  define PKG_SEND(d, buf, nbytes) write((d), (buf), (nbytes))
#endif

#define PKG_CK(p) { \
	if (p==PKC_NULL||p->pkc_magic!=PKG_MAGIC) { \
		snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "%s: bad pointer %p line %d\n", __FILE__, (void *)(p), __LINE__); \
		_pkg_errlog(_pkg_errbuf);abort(); \
	} \
}

#define MAXQLEN 512	/* largest packet we will queue on stream */

/* A macro for logging a string message when the debug file is open */
#ifndef NO_DEBUG_CHECKING
#  define DMSG(s) if (_pkg_debug) { _pkg_timestamp(); fprintf(_pkg_debug, "%s", s); fflush(_pkg_debug); }
#else
#  define DMSG(s) /**/
#endif

int pkg_nochecking = 0;	/* set to disable extra checking for input */
/* Internal sentinel fd value for split-fd (pipe) transport mode.
 * Not exposed publicly; use pkg_is_stdio_mode() to test.         */
#define PKG_STDIO_MODE (-3)

#define MAX_PKG_ERRBUF_SIZE 2048 + 100 /* Use the fallback MAXPATHLEN from common.h plus some extra for the msgs */
static char _pkg_errbuf[MAX_PKG_ERRBUF_SIZE] = {0};
static FILE *_pkg_debug = (FILE*)NULL;

/* Forward declarations for internal functions used by the Listener API */
static struct pkg_conn *
pkg_getclient(int fd, const struct pkg_switch *switchp, void (*errlog)(const char *msg), int nodelay);

#ifdef _WIN32
#  ifndef PIPE_REJECT_REMOTE_CLIENTS
#    define PIPE_REJECT_REMOTE_CLIENTS 0x00000008
#  endif

static HANDLE
pkg_create_named_pipe(const char *pipe_name)
{
    HANDLE token = NULL;
    TOKEN_USER *token_user = NULL;
    BYTE system_sid[SECURITY_MAX_SID_SIZE] = {0};
    DWORD system_sid_size = sizeof(system_sid);
    DWORD token_user_size = 0;
    DWORD acl_size;
    PACL dacl = NULL;
    SECURITY_DESCRIPTOR descriptor;
    SECURITY_ATTRIBUTES security = {0};
    HANDLE pipe_h = INVALID_HANDLE_VALUE;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
	goto done;
    (void)GetTokenInformation(token, TokenUser, NULL, 0, &token_user_size);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
	goto done;
    token_user = (TOKEN_USER *)LocalAlloc(LPTR, token_user_size);
    if (!token_user ||
	!GetTokenInformation(token, TokenUser, token_user, token_user_size,
	    &token_user_size) ||
	!CreateWellKnownSid(WinLocalSystemSid, NULL, system_sid,
	    &system_sid_size))
	goto done;

    acl_size = sizeof(ACL) +
	2 * (sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD)) +
	GetLengthSid(token_user->User.Sid) + GetLengthSid(system_sid);
    dacl = (PACL)LocalAlloc(LPTR, acl_size);
    if (!dacl || !InitializeAcl(dacl, acl_size, ACL_REVISION) ||
	!AddAccessAllowedAce(dacl, ACL_REVISION, GENERIC_ALL,
	    token_user->User.Sid) ||
	!AddAccessAllowedAce(dacl, ACL_REVISION, GENERIC_ALL, system_sid) ||
	!InitializeSecurityDescriptor(&descriptor,
	    SECURITY_DESCRIPTOR_REVISION) ||
	!SetSecurityDescriptorOwner(&descriptor, token_user->User.Sid, FALSE) ||
	!SetSecurityDescriptorDacl(&descriptor, TRUE, dacl, FALSE) ||
	!SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED,
	    SE_DACL_PROTECTED))
	goto done;

    security.nLength = sizeof(security);
    security.lpSecurityDescriptor = &descriptor;
    pipe_h = CreateNamedPipeA(pipe_name,
	PIPE_ACCESS_DUPLEX,
	PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
	PIPE_REJECT_REMOTE_CLIENTS,
	PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, &security);

done:
    if (dacl)
	LocalFree(dacl);
    if (token_user)
	LocalFree(token_user);
    if (token)
	CloseHandle(token);
    return pipe_h;
}

static int
pkg_named_pipe_fds(HANDLE pipe_h, int *rfd, int *wfd)
{
    HANDLE proc = GetCurrentProcess();
    HANDLE hRead = INVALID_HANDLE_VALUE;
    HANDLE hWrite = INVALID_HANDLE_VALUE;

    if (!rfd || !wfd)
	return -1;
    *rfd = -1;
    *wfd = -1;

    if (!DuplicateHandle(proc, pipe_h, proc, &hRead, 0, FALSE, DUPLICATE_SAME_ACCESS) ||
	    !DuplicateHandle(proc, pipe_h, proc, &hWrite, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
	if (hRead != INVALID_HANDLE_VALUE) CloseHandle(hRead);
	if (hWrite != INVALID_HANDLE_VALUE) CloseHandle(hWrite);
	return -1;
    }

    *rfd = _open_osfhandle((intptr_t)hRead, _O_RDONLY | _O_BINARY);
    *wfd = _open_osfhandle((intptr_t)hWrite, _O_WRONLY | _O_BINARY);
    if (*rfd < 0 || *wfd < 0) {
	if (*rfd >= 0) (void)close(*rfd); else CloseHandle(hRead);
	if (*wfd >= 0) (void)close(*wfd); else CloseHandle(hWrite);
	*rfd = -1;
	*wfd = -1;
	return -1;
    }

    return 0;
}
#endif


/*
 * Routines to insert/extract short/long's into char arrays,
 * independent of machine byte order and word-alignment.
 */


unsigned short
pkg_gshort(char *buf)
{
    unsigned char *p = (unsigned char *)buf;
    unsigned short u;

    u = *p++ << 8;
    return (unsigned short)(u | *p);
}


unsigned long
pkg_glong(char *buf)
{
    unsigned char *p = (unsigned char *)buf;
    unsigned long u;

    u = *p++; u <<= 8;
    u |= *p++; u <<= 8;
    u |= *p++; u <<= 8;
    return (u | *p);
}


char *
pkg_pshort(char *buf, unsigned short s)
{
    buf[1] = s;
    buf[0] = s >> 8;
    return (char *)buf+2;
}


char *
pkg_plong(char *buf, unsigned long l)
{
    buf[3] = l;
    buf[2] = (l >>= 8);
    buf[1] = (l >>= 8);
    buf[0] = l >> 8;
    return (char *)buf+4;
}


/**
 * Output a timestamp to the log, suitable for starting each line
 * with.
 *
 * This is a private implementation function.
 */
static void
_pkg_timestamp(void)
{
    time_t now;
    struct tm *tmp;
    int pid;

    if (!_pkg_debug)
	return;
    (void)time(&now);
    tmp = localtime(&now);

    /* avoid libbu dependency */
#ifdef HAVE_UNISTD_H
    pid = (int)getpid();
#else
    pid = (int)GetCurrentProcessId();
#endif

    fprintf(_pkg_debug, "%2.2d/%2.2d %2.2d:%2.2d:%2.2d [%5d] ",
	    tmp->tm_mon+1, tmp->tm_mday, tmp->tm_hour, tmp->tm_min, tmp->tm_sec, pid);
    /* Don't fflush here, wait for rest of line */
}


/**
 * Default error logger.  Writes to stderr.
 *
 * This is a private implementation function.
 */
static void
_pkg_errlog(const char *s)
{
    if (_pkg_debug) {
	_pkg_timestamp();
	fputs(s, _pkg_debug);
	fflush(_pkg_debug);
    }
    fputs(s, stderr);
}


/**
 * Produce a perror on the error logging output.
 *
 * This is a private implementation function.
 */
static void
_pkg_perror(void (*errlog)(const char *msg), const char *s)
{
    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "%s: ", s);

    if (errno >= 0 || strlen(_pkg_errbuf) >= MAX_PKG_ERRBUF_SIZE) {
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "%s: errno=%d\n", s, errno);
	fprintf(stderr, "%s", _pkg_errbuf);
	return;
    }

    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "%s: %s\n", s, strerror(errno));
    if (errlog)
	errlog(_pkg_errbuf);
}


/**
 * Low-level read wrapper.  Routes through pkc_tls_read when set,
 * otherwise falls back to the raw fd.  Used in place of PKG_READ()
 * at call sites that have a struct pkg_conn * available.
 *
 * This is a private implementation function.
 */
static ssize_t
_pkg_io_read(struct pkg_conn *pc, void *buf, size_t n)
{
    if (pc->pkc_tls_read)
	return (ssize_t)pc->pkc_tls_read(pc->pkc_tls_ctx, buf, n);
#ifdef HAVE_WINSOCK2_H
    /* pkc_fd is a WinSock SOCKET stored as int.  _get_osfhandle() must NOT
     * be called with a raw SOCKET value — on modern Windows it invokes
     * _invalid_parameter_noinfo_noreturn() which calls __fastfail() and
     * terminates the process with STATUS_FAST_FAIL_EXCEPTION (0xC0000409).
     * recv() accepts the SOCKET directly and is the correct call here.     */
    if (pc->pkc_tx_kind == 1)
	return PKG_READ(pc->pkc_in_fd, buf, n);
    {
	int nb = (n > (size_t)INT_MAX) ? INT_MAX : (int)n;
	return (ssize_t)recv((SOCKET)(uintptr_t)pc->pkc_fd, (char *)buf, nb, 0);
    }
#else
    /* Retry on EINTR: a signal may interrupt read()/write() before any
     * bytes are transferred.  Per libcurl Curl_recv_plain (lib/sendf.c),
     * the correct response is to restart the syscall.  This only applies
     * to the raw-fd POSIX path; TLS callbacks manage their own state. */
    {
	ssize_t ret;
	int fd = (pc->pkc_tx_kind == 1) ? pc->pkc_in_fd : pc->pkc_fd;
	do {
	    ret = PKG_READ(fd, buf, n);
	} while (ret < 0 && errno == EINTR);
	return ret;
    }
#endif
}


/**
 * Low-level write wrapper.  Routes through pkc_tls_write when set,
 * otherwise falls back to the raw fd.  Used in place of PKG_SEND()
 * and write() at call sites that have a struct pkg_conn * available.
 *
 * TLS does not support scatter-gather (writev) I/O; callers using
 * writev must linearise their buffers before calling this helper.
 *
 * This is a private implementation function.
 */
static ssize_t
_pkg_io_write(struct pkg_conn *pc, const void *buf, size_t n)
{
    if (pc->pkc_tls_write)
	return (ssize_t)pc->pkc_tls_write(pc->pkc_tls_ctx, buf, n);
#ifdef HAVE_WINSOCK2_H
    /* Same reasoning as _pkg_io_read: pkc_fd is a WinSock SOCKET; must use
     * send() directly rather than PKG_SEND/_get_osfhandle().               */
    if (pc->pkc_tx_kind == 1)
	return PKG_SEND(pc->pkc_out_fd, buf, n);
    {
	int nb = (n > (size_t)INT_MAX) ? INT_MAX : (int)n;
	return (ssize_t)send((SOCKET)(uintptr_t)pc->pkc_fd, (const char *)buf, nb, 0);
    }
#else
    /* Retry on EINTR (see _pkg_io_read comment). */
    {
	ssize_t ret;
	int fd = (pc->pkc_tx_kind == 1) ? pc->pkc_out_fd : pc->pkc_fd;
	do {
	    ret = PKG_SEND(fd, buf, n);
	} while (ret < 0 && errno == EINTR);
	return ret;
    }
#endif
}


/**
 * Malloc and initialize a pkg_conn structure.  We have already
 * connected to a client or server on the given file descriptor.
 *
 * Returns >0 ptr to pkg_conn block of new connection or PKC_ERROR
 * fatal error.
 *
 * This is a private implementation function.
 */
static
struct pkg_conn *
_pkg_makeconn(int fd, const struct pkg_switch *switchp, void (*errlog)(const char *msg))
{
    struct pkg_conn *pc;

    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"_pkg_makeconn(fd=%d, switchp=%p, errlog=x%llx)\n",
		fd, (void *)switchp, (unsigned long long)((uintptr_t)errlog));
	fflush(_pkg_debug);
    }

    /* Check for default error handler */
    if (errlog == NULL)
	errlog = _pkg_errlog;

    if ((pc = (struct pkg_conn *)malloc(sizeof(struct pkg_conn)))==PKC_NULL) {
	_pkg_perror(errlog, "_pkg_makeconn: malloc failure\n");
	return PKC_ERROR;
    }
    memset((char *)pc, 0, sizeof(struct pkg_conn));
    pc->pkc_magic = PKG_MAGIC;
    pc->pkc_fd = fd;
    if (fd == PKG_STDIO_MODE) {
	pc->pkc_in_fd = -1;
	pc->pkc_out_fd = -1;
    } else {
	pc->pkc_in_fd = fd;
	pc->pkc_out_fd = fd;
    }
    pc->pkc_switch = switchp;
    pc->pkc_errlog = errlog;
    pc->pkc_left = -1;
    pc->pkc_buf = (char *)0;
    pc->pkc_curpos = (char *)0;
    pc->pkc_strpos = 0;
    pc->pkc_incur = pc->pkc_inend = 0;
    pc->pkc_tx_kind   = (fd == PKG_STDIO_MODE) ? 1 : 0;
    pc->pkc_listen_fd = -1;
    pc->pkc_owns_fd   = 1;
    pc->pkc_addr[0]   = '\0';
    pc->pkc_addr_env[0] = '\0';
    return pc;
}


/**
 * This is a private implementation function.
 */
static void
_pkg_ck_debug(void)
{
    char *place;
    char buf[128] = {0};
    struct stat sbuf;

    if (_pkg_debug)
	return;
    if ((place = (char *)getenv("LIB_PKG_DEBUG")) == (char *)0) {
	snprintf(buf, 128, "/tmp/pkg.log");
	place = buf;
    }
    /* Named file must exist and be writeable */
    if ((_pkg_debug = fopen(place, "a")) == NULL)
	return;
    if (fstat(fileno(_pkg_debug), &sbuf) < 0)
	return;

    /* Log version number of this code */
    _pkg_timestamp();
    fprintf(_pkg_debug, "_pkg_ck_debug %s\n", pkg_version());
}


struct pkg_conn *
pkg_open_fds(int rfd, int wfd, const struct pkg_switch *switchp, void (*errlog)(const char *msg))
{
    struct pkg_conn *pc;

    if (rfd < 0)
	return PKC_ERROR;
    if (wfd < 0)
	wfd = rfd;

    if (rfd == wfd) {
	/* Bidirectional socket (socketpair, accepted TCP fd, etc.).
	 * Behaves identically to a connection made by pkg_open().      */
	return _pkg_makeconn(rfd, switchp, errlog);
    }

    /* Unidirectional pipe pair: use internal sentinel fd for split-fd transport. */
    pc = _pkg_makeconn(PKG_STDIO_MODE, switchp, errlog);
    if (pc == PKC_ERROR || pc == PKC_NULL)
	return pc;
    pc->pkc_in_fd  = rfd;
    pc->pkc_out_fd = wfd;
    return pc;
}


struct pkg_conn *
pkg_adopt_socket(int fd, const struct pkg_switch *switchp, pkg_errlog errlog)
{
    struct pkg_conn *pc;
#ifdef HAVE_WINSOCK2_H
    WORD wVersionRequested;
    WSADATA wsaData;
#endif

    if (fd < 0)
	return PKC_ERROR;

    if (errlog == NULL)
	errlog = _pkg_errlog;

#ifdef HAVE_WINSOCK2_H
    /* WSAStartup is reference-counted; safe to call once per pkg_conn. */
    wVersionRequested = MAKEWORD(1, 1);
    if (WSAStartup(wVersionRequested, &wsaData) != 0) {
	_pkg_perror(errlog, "pkg_adopt_socket: could not find a usable WinSock DLL");
	return PKC_ERROR;
    }
#endif

    pc = _pkg_makeconn(fd, switchp, errlog);
#ifdef HAVE_WINSOCK2_H
    if (pc == PKC_ERROR || pc == PKC_NULL)
	WSACleanup();
#endif
    return pc;
}


struct pkg_conn *
pkg_borrow_socket(int fd, const struct pkg_switch *switchp, pkg_errlog errlog)
{
    struct pkg_conn *pc = pkg_adopt_socket(fd, switchp, errlog);

    if (pc != PKC_ERROR && pc != PKC_NULL)
	pc->pkc_owns_fd = 0;
    return pc;
}


/* ---------------------------------------------------------------- */
/* Transport accessors                                              */
/* ---------------------------------------------------------------- */

int
pkg_get_read_fd(const struct pkg_conn *pc)
{
    if (pc == PKC_NULL || pc == PKC_ERROR)
	return -1;
    if (pc->pkc_tx_kind == 1)
	return pc->pkc_in_fd;
    return pc->pkc_fd;
}


int
pkg_get_write_fd(const struct pkg_conn *pc)
{
    if (pc == PKC_NULL || pc == PKC_ERROR)
	return -1;
    if (pc->pkc_tx_kind == 1)
	return pc->pkc_out_fd;
    return pc->pkc_fd;
}


int
pkg_is_stdio_mode(const struct pkg_conn *pc)
{
    if (pc == PKC_NULL || pc == PKC_ERROR)
	return 0;
    return (pc->pkc_tx_kind == 1) ? 1 : 0;
}


int
pkg_set_send_buffer(struct pkg_conn *pc, size_t bytes)
{
    if (pc == PKC_NULL || pc == PKC_ERROR)
	return -1;
    /* Pipe / split-fd transports do not support socket buffer tuning. */
    if (pc->pkc_tx_kind == 1)
	return 0;
#ifdef SOL_SOCKET
    {
	int val = (int)bytes;
	if (setsockopt(pc->pkc_fd, SOL_SOCKET, SO_SNDBUF,
		       (const char *)&val, sizeof(val)) < 0) {
	    _pkg_perror(pc->pkc_errlog, "pkg_set_send_buffer: setsockopt SO_SNDBUF");
	    return -1;
	}
    }
#else
    (void)bytes;
#endif
    return 0;
}


int
pkg_set_recv_buffer(struct pkg_conn *pc, size_t bytes)
{
    if (pc == PKC_NULL || pc == PKC_ERROR)
	return -1;
    if (pc->pkc_tx_kind == 1)
	return 0;
#ifdef SOL_SOCKET
    {
	int val = (int)bytes;
	if (setsockopt(pc->pkc_fd, SOL_SOCKET, SO_RCVBUF,
		       (const char *)&val, sizeof(val)) < 0) {
	    _pkg_perror(pc->pkc_errlog, "pkg_set_recv_buffer: setsockopt SO_RCVBUF");
	    return -1;
	}
    }
#else
    (void)bytes;
#endif
    return 0;
}


int
pkg_set_nodelay(struct pkg_conn *pc, int on)
{
    if (pc == PKC_NULL || pc == PKC_ERROR)
	return -1;
    if (pc->pkc_tx_kind == 1)
	return 0;
#if defined(TCP_NODELAY)
    {
	int val = on ? 1 : 0;
	if (setsockopt(pc->pkc_fd, IPPROTO_TCP, TCP_NODELAY,
		       (const char *)&val, sizeof(val)) < 0) {
	    _pkg_perror(pc->pkc_errlog, "pkg_set_nodelay: setsockopt TCP_NODELAY");
	    return -1;
	}
    }
#else
    (void)on;
#endif
    return 0;
}


int
pkg_set_tls(struct pkg_conn *pc,
	    void *tls_ctx,
	    ptrdiff_t (*tls_read)(void *ctx, void *buf, size_t n),
	    ptrdiff_t (*tls_write)(void *ctx, const void *buf, size_t n),
	    int (*tls_pending)(void *ctx),
	    void (*tls_free)(void *ctx))
{
    if (pc == PKC_NULL || pc == PKC_ERROR)
	return -1;
    pc->pkc_tls_ctx   = tls_ctx;
    pc->pkc_tls_read  = tls_read;
    pc->pkc_tls_write = tls_write;
    pc->pkc_tls_pending = tls_pending;
    pc->pkc_tls_free  = tls_free;
    return 0;
}


struct pkg_conn *
pkg_open(const char *host, const char *service, const char *protocol, const char *uname, const char *UNUSED(passwd), const struct pkg_switch *switchp, void (*errlog)(const char *msg))
{
    if (strlen(host) == 5 && !strncmp(host, "STDIO", 5)) {
	return _pkg_makeconn(PKG_STDIO_MODE, switchp, errlog);
    }
#ifdef HAVE_WINSOCK2_H
    SOCKET netfd;
    SOCKADDR_IN saServer;
    WORD wVersionRequested;		/* initialize Windows socket networking, increment reference count */
    WSADATA wsaData;
#else
    struct sockaddr_in sinme;		/* Client */
    struct sockaddr_in sinhim;		/* Server */
#ifdef HAVE_SYS_UN_H
    struct sockaddr_un sunhim;		/* Server, UNIX Domain */
#endif
    int netfd;
    struct sockaddr *addr;			/* UNIX or INET addr */
    size_t addrlen;			/* length of address */
#endif

    _pkg_ck_debug();
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_open(%s, %s, %s, %s, (passwd), switchp=%p, errlog=x%llx)\n",
		host, service, protocol, uname,
		(void *)switchp, (unsigned long long)((uintptr_t)errlog));
	fflush(_pkg_debug);
    }

    /* Check for default error handler */
    if (errlog == NULL)
	errlog = _pkg_errlog;

#ifdef HAVE_WINSOCK2_H
    wVersionRequested = MAKEWORD(1, 1);
    if (WSAStartup(wVersionRequested, &wsaData) != 0) {
	_pkg_perror(errlog, "pkg_open: could not find a usable WinSock DLL");
	return PKC_ERROR;
    }

    memset((char *)&saServer, 0, sizeof(saServer));
    if (_pkg_resolve_ipv4(host, &saServer.sin_addr) != 0) {
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		 "pkg_open(%s, %s): unknown host\n", host, service);
	errlog(_pkg_errbuf);
	WSACleanup();
	return PKC_ERROR;
    }

    if ((netfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) == INVALID_SOCKET) {
	_pkg_perror(errlog, "pkg_open: socket");
	WSACleanup();
	return PKC_ERROR;
    }
    if (atoi(service) > 0) {
	saServer.sin_port = htons((unsigned short)atoi(service));
    } else {
	struct servent *sp;
	if ((sp = getservbyname(service, "tcp")) == NULL) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_open(%s, %s): unknown service\n",
		     host, service);
	    errlog(_pkg_errbuf);
	    closesocket(netfd);
	    WSACleanup();
	    return PKC_ERROR;
	}
	saServer.sin_port = sp->s_port;
    }
    saServer.sin_family = AF_INET;

    if (connect(netfd, (LPSOCKADDR)&saServer, sizeof(struct sockaddr)) == SOCKET_ERROR) {
	_pkg_perror(errlog, "pkg_open: client connect");
	closesocket(netfd);
	WSACleanup();
	return PKC_ERROR;
    }

    return _pkg_makeconn(netfd, switchp, errlog);
#else
    memset((char *)&sinhim, 0, sizeof(sinhim));
    memset((char *)&sinme, 0, sizeof(sinme));

#ifdef HAVE_SYS_UN_H
    if (host == NULL || strlen(host) == 0 || strcmp(host, "unix")==0) {
	/* UNIX Domain socket, port = pathname */
	sunhim.sun_family = AF_UNIX;
	snprintf(sunhim.sun_path, sizeof(sunhim.sun_path), "%s", service);
	addr = (struct sockaddr *) &sunhim;
	addrlen = strlen(sunhim.sun_path) + 2;
	goto ready;
    }
#endif

    /* Determine port for service */
    if (atoi(service) > 0) {
	sinhim.sin_port = htons((unsigned short)atoi(service));
    } else {
	struct servent *sp;
	if ((sp = getservbyname(service, "tcp")) == NULL) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_open(%s, %s): unknown service\n",
		     host, service);
	    errlog(_pkg_errbuf);
	    return PKC_ERROR;
	}
	sinhim.sin_port = sp->s_port;
    }

    /* Get Internet address */
    if (_pkg_resolve_ipv4(host, &sinhim.sin_addr) != 0) {
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_open(%s, %s): unknown host\n",
		 host, service);
	errlog(_pkg_errbuf);
	return PKC_ERROR;
    }
    sinhim.sin_family = AF_INET;
    addr = (struct sockaddr *) &sinhim;
    addrlen = sizeof(struct sockaddr_in);

#ifdef HAVE_SYS_UN_H
 ready:
#endif

    if ((netfd = socket(addr->sa_family, SOCK_STREAM, 0)) < 0) {
	_pkg_perror(errlog, "pkg_open: client socket");
	return PKC_ERROR;
    }

#if defined(TCP_NODELAY)
    /* SunOS 3.x defines it but doesn't support it! */
    if (addr->sa_family == AF_INET) {
	int on = 1;
	if (setsockopt(netfd, IPPROTO_TCP, TCP_NODELAY,
		       (char *)&on, sizeof(on)) < 0) {
	    _pkg_perror(errlog, "pkg_open: setsockopt TCP_NODELAY");
	}
    }
#endif

    if (connect(netfd, addr, addrlen) < 0) {
	_pkg_perror(errlog, "pkg_open: client connect");
#ifdef HAVE_WINSOCK2_H
	(void)closesocket(netfd);
#else
	(void)close(netfd);
#endif
	return PKC_ERROR;
    }
    return _pkg_makeconn(netfd, switchp, errlog);
#endif
}


/**
 * This is a private implementation function.
 */
static int
_pkg_permserver_impl(struct in_addr iface, const char *service, const char *protocol, int backlog, void (*errlog)(const char *msg))
{
    struct servent *sp;
    char *service_end = NULL;
    long service_port;
    int numeric_service;
#ifdef HAVE_WINSOCK2_H
    SOCKET pkg_listenfd;
    SOCKADDR_IN saServer;
    WORD wVersionRequested;		/* initialize Windows socket networking, increment reference count */
    WSADATA wsaData;
#else
    int pkg_listenfd;
    struct sockaddr_in sinme;
#  ifdef HAVE_SYS_UN_H
    struct sockaddr_un sunme;		/* UNIX Domain */
#  endif
    struct sockaddr *addr;			/* UNIX or INET addr */
    size_t addrlen;			/* length of address */
    int on = 1;
#endif

    if (service == NULL)
      return -1;

    service_port = strtol(service, &service_end, 10);
    numeric_service = service[0] != '\0' && service_end &&
	*service_end == '\0' && service_port >= 0 && service_port <= USHRT_MAX;

    _pkg_ck_debug();
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_permserver(%s, %s, backlog=%d, errlog=x%llx\n",
		service, protocol, backlog, (unsigned long long)((uintptr_t)errlog));
	fflush(_pkg_debug);
    }

    /* Check for default error handler */
    if (errlog == NULL)
	errlog = _pkg_errlog;

#ifdef HAVE_WINSOCK2_H
    wVersionRequested = MAKEWORD(1, 1);
    if (WSAStartup(wVersionRequested, &wsaData) != 0) {
	_pkg_perror(errlog, "pkg_open: could not find a usable WinSock DLL");
	return -1;
    }

    memset((char *)&saServer, 0, sizeof(saServer));

    if (numeric_service) {
	saServer.sin_port = htons((unsigned short)service_port);
    } else {
	if ((sp = getservbyname(service, "tcp")) == NULL) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		     "pkg_permserver(%s, %d): unknown service\n",
		     service, backlog);
	    errlog(_pkg_errbuf);
	    return -1;
	}
	saServer.sin_port = sp->s_port;
    }

    if ((pkg_listenfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) == INVALID_SOCKET) {
	_pkg_perror(errlog, "pkg_permserver: socket");
	return -1;
    }

    saServer.sin_family = AF_INET;
    saServer.sin_addr = iface;

    if (bind(pkg_listenfd, (LPSOCKADDR)&saServer, sizeof(struct sockaddr)) == SOCKET_ERROR) {
	_pkg_perror(errlog, "pkg_permserver: bind");
	closesocket(pkg_listenfd);

	return -1;
    }

    if (backlog > 5)
	backlog = 5;

    if (listen(pkg_listenfd, backlog) == SOCKET_ERROR) {
	_pkg_perror(errlog, "pkg_permserver: listen");
	closesocket(pkg_listenfd);

	return -1;
    }

    return (int)pkg_listenfd;

#else /* !HAVE_WINSOCK2_H */

    memset((char *)&sinme, 0, sizeof(sinme));

#  ifdef HAVE_SYS_UN_H
    if (strncmp(service, "unix-abstract:", 14) == 0) {
#    if defined(__linux__)
	const char *name = service + 14;
	size_t name_len = strlen(name);

	if (name_len == 0 || name_len >= sizeof(sunme.sun_path) - 1) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		     "pkg_permserver(%s): abstract UNIX socket name too long\n", service);
	    errlog(_pkg_errbuf);
	    return -1;
	}

	memset((char *)&sunme, 0, sizeof(sunme));
	sunme.sun_family = AF_UNIX;
	sunme.sun_path[0] = '\0';
	memcpy(sunme.sun_path + 1, name, name_len);
	addr = (struct sockaddr *) &sunme;
	addrlen = offsetof(struct sockaddr_un, sun_path) + 1 + name_len;
	goto ready;
#    else
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		 "pkg_permserver(%s): abstract UNIX sockets are not available\n", service);
	errlog(_pkg_errbuf);
	return -1;
#    endif
    }

    if (service[0] == '/') {
	/* UNIX Domain socket */
	memset((char *)&sunme, 0, sizeof(sunme));
	if (strlen(service) >= sizeof(sunme.sun_path)) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		     "pkg_permserver(%s): UNIX socket path too long\n", service);
	    errlog(_pkg_errbuf);
	    return -1;
	}
	snprintf(sunme.sun_path, sizeof(sunme.sun_path), "%s", service);
	sunme.sun_family = AF_UNIX;
	addr = (struct sockaddr *) &sunme;
	addrlen = offsetof(struct sockaddr_un, sun_path) + strlen(sunme.sun_path) + 1;
	goto ready;
    }
#  endif /* HAVE_SYS_UN_H */
    /* Determine port for service */
    if (numeric_service) {
	sinme.sin_port = htons((unsigned short)service_port);
    } else {
	if ((sp = getservbyname(service, "tcp")) == NULL) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		     "pkg_permserver(%s, %d): unknown service\n",
		     service, backlog);
	    errlog(_pkg_errbuf);
	    return -1;
	}
	sinme.sin_port = sp->s_port;
    }
    sinme.sin_family = AF_INET;
    sinme.sin_addr = iface;
    addr = (struct sockaddr *) &sinme;
    addrlen = sizeof(struct sockaddr_in);

#  ifdef HAVE_SYS_UN_H
 ready:
#  endif

    if ((pkg_listenfd = socket(addr->sa_family, SOCK_STREAM, 0)) < 0) {
	_pkg_perror(errlog, "pkg_permserver: socket");
	return -1;
    }

    if (addr->sa_family == AF_INET) {
	if (setsockopt(pkg_listenfd, SOL_SOCKET, SO_REUSEADDR,
		       (char *)&on, sizeof(on)) < 0) {
	    _pkg_perror(errlog, "pkg_permserver: setsockopt SO_REUSEADDR");
	}
#  if defined(TCP_NODELAY)
	/* SunOS 3.x defines it but doesn't support it! */
	if (setsockopt(pkg_listenfd, IPPROTO_TCP, TCP_NODELAY,
		       (char *)&on, sizeof(on)) < 0) {
	    _pkg_perror(errlog, "pkg_permserver: setsockopt TCP_NODELAY");
	}
#  endif
    }

    if (bind(pkg_listenfd, addr, addrlen) < 0) {
	_pkg_perror(errlog, "pkg_permserver: bind");
#  ifdef HAVE_WINSOCK2_H
	(void)closesocket(pkg_listenfd);
#  else
	close(pkg_listenfd);
#  endif
	return -1;
    }

    if (backlog > 5)  backlog = 5;
    if (listen(pkg_listenfd, backlog) < 0) {
	_pkg_perror(errlog, "pkg_permserver: listen");
#  ifdef HAVE_WINSOCK2_H
	(void)closesocket(pkg_listenfd);
#  else
	close(pkg_listenfd);
#  endif
	return -1;
    }
    return pkg_listenfd;
#endif /* HAVE_WINSOCK2_H */
}


#ifdef FIONBIO
static int
pkg_set_nonblocking(int fd, int enabled)
{
#  ifdef HAVE_WINSOCK2_H
    u_long mode = (u_long)enabled;
    int result = ioctlsocket((SOCKET)(uintptr_t)fd, FIONBIO, &mode);
    if (result == SOCKET_ERROR)
	errno = WSAGetLastError();
    return result;
#  else
    return ioctl(fd, FIONBIO, &enabled);
#  endif
}
#endif


static struct pkg_conn *
pkg_getclient(int fd, const struct pkg_switch *switchp, void (*errlog)(const char *msg), int nodelay)
{
    if (fd == PKG_STDIO_MODE) {
	// Client has specified stdin/stdout mode.  That means we're doing
	// communication via pipes, not TCP.  No need to do the socket setup.
	return _pkg_makeconn(fd, switchp, errlog);
    }
    int s2;
#ifdef HAVE_WINSOCK2_H
    WORD wVersionRequested;		/* initialize Windows socket networking, increment reference count */
    WSADATA wsaData;
#endif

    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_getclient(fd=%d, switchp=%p, errlog=x%llx, nodelay=%d)\n",
		fd, (void *)switchp, (unsigned long long)((uintptr_t)errlog), nodelay);
	fflush(_pkg_debug);
    }

    /* Check for default error handler */
    if (errlog == NULL)
	errlog = _pkg_errlog;

#ifdef HAVE_WINSOCK2_H
    wVersionRequested = MAKEWORD(1, 1);
    if (WSAStartup(wVersionRequested, &wsaData) != 0) {
	_pkg_perror(errlog, "pkg_open: could not find a usable WinSock DLL");
	return PKC_ERROR;
    }
#endif

#ifdef FIONBIO
    if (nodelay && pkg_set_nonblocking(fd, 1) < 0)
	_pkg_perror(errlog, "pkg_getclient: FIONBIO 1");
#endif

    do  {
	errno = 0;
#ifdef HAVE_WINSOCK2_H
	s2 = accept(fd, (struct sockaddr *)NULL, NULL);
#else
	s2 = accept(fd, (struct sockaddr *)NULL, NULL);
#endif
	if (s2 < 0) {
	    if (errno == EINTR)
		continue;
#ifdef HAVE_WINSOCK2_H
		errno = WSAGetLastError();
	    if (errno == WSAEWOULDBLOCK)
		return PKC_NULL;
#else
	    if (errno == EWOULDBLOCK)
		return PKC_NULL;
#endif
	    _pkg_perror(errlog, "pkg_getclient: accept");
#ifdef HAVE_WINSOCK2_H
		char msgbuf[256] = { '\0' };
		FormatMessage(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, errno, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), msgbuf, sizeof(msgbuf), NULL);
		_pkg_perror(errlog, (char *)msgbuf);
#endif
	    return PKC_ERROR;
	}
    }  while (s2 < 0);
#ifdef FIONBIO
    if (nodelay) {
	if (pkg_set_nonblocking(fd, 0) < 0)
	    _pkg_perror(errlog, "pkg_getclient: FIONBIO 2");
	if (pkg_set_nonblocking(s2, 0) < 0)
	    _pkg_perror(errlog, "pkg_getclient: FIONBIO 3");
    }
#endif

    return _pkg_makeconn(s2, switchp, errlog);
}


void
pkg_close(struct pkg_conn *pc)
{
    PKG_CK(pc);
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_close(pc=%p) fd=%d\n",
		(void *)pc, pc->pkc_fd);
	fflush(_pkg_debug);
    }

    /* Flush any queued stream output first. */
    if (pc->pkc_strpos > 0) {
	(void)pkg_flush(pc);
    }

    if (pc->pkc_buf != (char *)0) {
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_close(%p): partial input pkg discarded, buf=%p\n",
		 (void *)pc, (void *)(pc->pkc_buf));
	pc->pkc_errlog(_pkg_errbuf);
	(void)free(pc->pkc_buf);
    }
    if (pc->pkc_inbuf != (char *)0) {
	(void)free(pc->pkc_inbuf);
	pc->pkc_inbuf = (char *)0;
	pc->pkc_inlen = 0;
    }

    if (pc->pkc_tx_kind == 1) {
	/* Pipe pair transport: close both ends. */
	if (pc->pkc_in_fd  >= 0) (void)close(pc->pkc_in_fd);
	if (pc->pkc_out_fd >= 0 && pc->pkc_out_fd != pc->pkc_in_fd)
	    (void)close(pc->pkc_out_fd);
    } else {
	/* Socket/TCP transport. */
	if (pc->pkc_tls_free && pc->pkc_tls_ctx)
	    pc->pkc_tls_free(pc->pkc_tls_ctx);
	pc->pkc_tls_ctx = NULL;
	if (pc->pkc_listen_fd >= 0) {
#ifdef HAVE_WINSOCK2_H
	    (void)closesocket(pc->pkc_listen_fd);
#else
	    (void)close(pc->pkc_listen_fd);
#endif
	    pc->pkc_listen_fd = -1;
	}
	if (pc->pkc_fd >= 0 && pc->pkc_owns_fd) {
#ifdef HAVE_WINSOCK2_H
	    (void)closesocket(pc->pkc_fd);
#else
	    (void)close(pc->pkc_fd);
#endif
	}
#ifdef HAVE_WINSOCK2_H
	WSACleanup();
#endif
    }

    pc->pkc_fd = -1;		/* safety */
    pc->pkc_buf = (char *)0;	/* safety */
    pc->pkc_magic = 0;		/* safety */
    (void)free((char *)pc);
}


/**
 * A functional replacement for bu_mread() through the first level
 * input buffer.
 *
 * This will block if the required number of bytes are not available.
 * The number of bytes actually transferred is returned.
 *
 * This is a private implementation function.
 */
static size_t
_pkg_inget(struct pkg_conn *pc, char *buf, size_t count)
{
    size_t len = 0;
    int todo = (int)count;

    while (todo > 0) {

	while ((len = pc->pkc_inend - pc->pkc_incur) <= 0) {
	    /* This can block */
	    if (pkg_suckin(pc) < 1)
		return count - todo;
	}
	/* Input Buffer has some data in it, move to caller's buffer */
	if ((int)len > todo)  len = todo;
	memcpy(buf, &pc->pkc_inbuf[pc->pkc_incur], len);
	pc->pkc_incur += (int)len;
	buf += len;
	todo -= (int)len;
    }
    return count;
}


/**
 * This routine is called whenever it is necessary to see if there is
 * more input that can be read.  If input is available, it is read
 * into pkc_inbuf[].  If nodelay is set, poll without waiting.
 *
 * This is a private implementation function.
 */
static void
_pkg_checkin(struct pkg_conn *pc)
{
    int ready;

    /* TLS control records can make the socket readable without providing
     * application data.  A speculative SSL_read() on the blocking transport
     * would then wait for a later application record.  Explicit receive paths
     * perform the required read when the caller is ready to wait for data. */
    if (pc->pkc_tls_read)
	return;

    ready = pkg_conn_poll(pc);
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"_pkg_checkin: poll on fd %d returned %d\n",
		pkg_get_read_fd(pc), ready);
	fflush(_pkg_debug);
    }
    if (ready > 0)
	(void)pkg_suckin(pc);
    else if (ready < 0)
	pc->pkc_errlog("_pkg_checkin: input poll failed\n");
}


int
pkg_send(int type, const char *buf, size_t len, struct pkg_conn *pc)
{
#ifdef HAVE_WRITEV
    struct iovec cmdvec[2];
#endif
    struct pkg_header hdr;
    ssize_t i;

    PKG_CK(pc);

    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_send(type=%d, buf=%p, len=%llu, pc=%p)\n",
		type, (void *)buf, (unsigned long long)len, (void *)pc);
	fflush(_pkg_debug);
    }

    /* Check for any pending input, no delay */
    /* Input may be read, but not acted upon, to prevent deep recursion */
    _pkg_checkin(pc);

    /* Flush any queued stream output first. */
    if (pc->pkc_strpos > 0) {
	/*
	 * Buffered output is already queued, and needs to be flushed
	 * before sending this one.  If this pkg will also fit in the
	 * buffer, add it to the stream, and then send the whole thing
	 * with one flush.  Otherwise, just flush, and proceed.
	 */
	if (len <= MAXQLEN && len <= PKG_STREAMLEN -
	    sizeof(struct pkg_header) - pc->pkc_strpos) {
	    (void)pkg_stream(type, buf, len, pc);
	    return (pkg_flush(pc) < 0) ? -1 : (int)len;
	}
	if (pkg_flush(pc) < 0)
	    return -1;	/* assumes 2nd write would fail too */
    }

    pkg_pshort((char *)hdr.pkh_magic, (unsigned long)PKG_MAGIC);
    pkg_pshort((char *)hdr.pkh_type, (unsigned short)type);	/* should see if valid type */
    pkg_plong((char *)hdr.pkh_len, (unsigned long)len);

#ifdef HAVE_WRITEV
    cmdvec[0].iov_base = (void *)&hdr;
    cmdvec[0].iov_len = sizeof(hdr);
    cmdvec[1].iov_base = (void *)buf;
    cmdvec[1].iov_len = len;

    /*
     * TODO: set this FD to NONBIO.  If not all output got sent, loop
     * in select() waiting for capacity to go out, and reading input
     * as well.  Prevents deadlocking.
     */
    if (pc->pkc_tls_write) {
	/* TLS does not support scatter-gather I/O.  Build a linear
	 * buffer containing [header][data] and pass it to the TLS
	 * write callback in one shot.
	 * For small payloads reuse pkc_stream to avoid a malloc. */
	char *tbuf;
	int need_free = 0;
	size_t total = sizeof(hdr) + len;
	if (total <= PKG_STREAMLEN) {
	    tbuf = pc->pkc_stream;
	} else {
	    tbuf = (char *)malloc(total);
	    if (!tbuf) {
		_pkg_perror(pc->pkc_errlog, "pkg_send: malloc for TLS buffer");
		return -1;
	    }
	    need_free = 1;
	}
	memcpy(tbuf, (char *)&hdr, sizeof(hdr));
	if (len > 0)
	    memcpy(tbuf + sizeof(hdr), buf, len);
	i = (ssize_t)pc->pkc_tls_write(pc->pkc_tls_ctx, tbuf, total);
	if (need_free) free(tbuf);
	if (i != (ssize_t)total) {
	    if (i < 0) {
		_pkg_perror(pc->pkc_errlog, "pkg_send: TLS write");
		return -1;
	    }
	    return (int)(i > (ssize_t)sizeof(hdr) ? i - sizeof(hdr) : 0);
	}
    } else if (pc->pkc_tx_kind == 1) {
	/* Retry on EINTR: writev() may be interrupted before writing any
	 * bytes (POSIX.1-2017 §2.9.5).  Per libcurl Curl_send_plain
	 * (lib/sendf.c), restart the syscall.  A short write (0 < i <
	 * total) cannot be retried atomically and is handled below. */
	do { i = writev(pc->pkc_out_fd, cmdvec, (len>0)?2:1); } while (i < 0 && errno == EINTR);
    } else {
	do { i = writev(pc->pkc_fd, cmdvec, (len>0)?2:1); } while (i < 0 && errno == EINTR);
    }
    if (!pc->pkc_tls_write && i != (ssize_t)(len+sizeof(hdr))) {
	if (i < 0) {
	    _pkg_perror(pc->pkc_errlog, "pkg_send: writev");
	    return -1;
	}
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_send of %llu+%llu, wrote %d\n",
		 (unsigned long long)sizeof(hdr), (unsigned long long)len, (int)i);
	(pc->pkc_errlog)(_pkg_errbuf);
	return i-sizeof(hdr);	/* amount of user data sent */
    }
#else
    /*
     * On the assumption that buffer copying is less expensive than
     * having this transmission broken into two network packets (with
     * TCP, each with a "push" bit set), merge it all into one buffer
     * here, unless size is enormous.
     */
    if (len + sizeof(hdr) <= 16*1024) {
	char tbuf[16*1024] = {0};

	memcpy(tbuf, (char *)&hdr, sizeof(hdr));
	if (len > 0)
	    memcpy(tbuf+sizeof(hdr), buf, len);

	errno = 0;
	i = (ssize_t)_pkg_io_write(pc, tbuf, len+sizeof(hdr));
	if ((size_t)i != len+sizeof(hdr)) {
	    if (i < 0) {
		if (errno == EBADF)
		    return -1;
		_pkg_perror(pc->pkc_errlog, "pkg_send: tbuf write");
		return -1;
	    }
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_send of %zu, wrote %zd\n",
		     len, i-(ssize_t)sizeof(hdr));
	    (pc->pkc_errlog)(_pkg_errbuf);
	    return (int)(i-sizeof(hdr));	/* amount of user data sent */
	}
	return (int)len;
    }
    /* Send them separately */
    errno = 0;
    i = (ssize_t)_pkg_io_write(pc, (char *)&hdr, sizeof(hdr));
    if (i != sizeof(hdr)) {
	if (i < 0) {
	    if (errno == EBADF)
		return -1;
	    _pkg_perror(pc->pkc_errlog, "pkg_send: header write");
	    return -1;
	}
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_send header of %llu, wrote %zd\n",
		 (unsigned long long)sizeof(hdr), i);
	(pc->pkc_errlog)(_pkg_errbuf);
	return -1;		/* amount of user data sent */
    }
    if (len <= 0)
	return 0;
    errno = 0;
    i = (ssize_t)_pkg_io_write(pc, buf, len);
    if ((size_t)i != len) {
	if (i < 0) {
	    if (errno == EBADF)
		return -1;
	    _pkg_perror(pc->pkc_errlog, "pkg_send: write");
	    return -1;
	}
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_send of %zu, wrote %zd\n", len, i);
	(pc->pkc_errlog)(_pkg_errbuf);
	return i;		/* amount of user data sent */
    }
#endif
    return (int)len;
}


int
pkg_2send(int type, const char *buf1, size_t len1, const char *buf2, size_t len2, struct pkg_conn *pc)
{
#ifdef HAVE_WRITEV
    struct iovec cmdvec[3];
#endif
    struct pkg_header hdr;
    ssize_t i;

    PKG_CK(pc);

    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_send2(type=%d, buf1=%p, len1=%llu, buf2=%p, len2=%llu, pc=%p)\n",
		type, (void *)buf1, (unsigned long long)len1, (void *)buf2, (unsigned long long)len2, (void *)pc);
	fflush(_pkg_debug);
    }

    /* Check for any pending input, no delay */
    /* Input may be read, but not acted upon, to prevent deep recursion */
    _pkg_checkin(pc);

    /* Flush any queued stream output first. */
    if (pc->pkc_strpos > 0) {
	if (pkg_flush(pc) < 0)
	    return -1;	/* assumes 2nd write would fail too */
    }

    pkg_pshort((char *)hdr.pkh_magic, (unsigned short)PKG_MAGIC);
    pkg_pshort((char *)hdr.pkh_type, (unsigned short)type);	/* should see if valid type */
    pkg_plong((char *)hdr.pkh_len, (unsigned long)(len1+len2));

#ifdef HAVE_WRITEV
    cmdvec[0].iov_base = (void *)&hdr;
    cmdvec[0].iov_len = sizeof(hdr);
    cmdvec[1].iov_base = (void *)buf1;
    cmdvec[1].iov_len = len1;
    cmdvec[2].iov_base = (void *)buf2;
    cmdvec[2].iov_len = len2;

    /*
     * TODO: set this FD to NONBIO.  If not all output got sent, loop
     * in select() waiting for capacity to go out, and reading input
     * as well.  Prevents deadlocking.
     */
    if (pc->pkc_tls_write) {
	/* TLS does not support scatter-gather.  Build a single linear
	 * buffer [header][buf1][buf2] and send it with one call.
	 * For small payloads reuse pkc_stream to avoid a malloc. */
	char *tbuf;
	int need_free = 0;
	size_t total = sizeof(hdr) + len1 + len2;
	if (total <= PKG_STREAMLEN) {
	    tbuf = pc->pkc_stream;
	} else {
	    tbuf = (char *)malloc(total);
	    if (!tbuf) {
		_pkg_perror(pc->pkc_errlog, "pkg_2send: malloc for TLS buffer");
		return -1;
	    }
	    need_free = 1;
	}
	memcpy(tbuf, (char *)&hdr, sizeof(hdr));
	if (len1 > 0)
	    memcpy(tbuf + sizeof(hdr), buf1, len1);
	if (len2 > 0)
	    memcpy(tbuf + sizeof(hdr) + len1, buf2, len2);
	i = (ssize_t)pc->pkc_tls_write(pc->pkc_tls_ctx, tbuf, total);
	if (need_free) free(tbuf);
	if (i != (ssize_t)total) {
	    if (i < 0) {
		_pkg_perror(pc->pkc_errlog, "pkg_2send: TLS write");
		return -1;
	    }
	    return (int)(i > (ssize_t)sizeof(hdr) ? i - sizeof(hdr) : 0);
	}
    } else if (pc->pkc_tx_kind == 1) {
	do { i = writev(pc->pkc_out_fd, cmdvec, 3); } while (i < 0 && errno == EINTR);
    } else {
	do { i = writev(pc->pkc_fd, cmdvec, 3); } while (i < 0 && errno == EINTR);
    }
    if (!pc->pkc_tls_write && i != (ssize_t)(len1+len2+sizeof(hdr))) {
	if (i < 0) {
	    _pkg_perror(pc->pkc_errlog, "pkg_2send: writev");
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		     "pkg_send2(type=%d, buf1=x%lx, len1=%ld, buf2=x%lx, len2=%ld, pc=x%lx)\n",
		     type, (unsigned long int)buf1, (long)len1,
		     (unsigned long int)buf2, (long)len2, (unsigned long int)pc);
	    (pc->pkc_errlog)(_pkg_errbuf);
	    return -1;
	}
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_2send of %llu+%llu+%llu, wrote %ld\n",
		 (unsigned long long)sizeof(hdr), (unsigned long long)len1, (unsigned long long)len2, (long int)i);
	(pc->pkc_errlog)(_pkg_errbuf);
	return i-sizeof(hdr);	/* amount of user data sent */
    }
#else
    /*
     * On the assumption that buffer copying is less expensive than
     * having this transmission broken into two network packets (with
     * TCP, each with a "push" bit set), merge it all into one buffer
     * here, unless size is enormous.
     */
    if (len1 + len2 + sizeof(hdr) <= 16*1024) {
	char tbuf[16*1024] = {0};

	memcpy(tbuf, (char *)&hdr, sizeof(hdr));
	if (len1 > 0)
	    memcpy(tbuf+sizeof(hdr), buf1, len1);
	if (len2 > 0)
	    memcpy(tbuf+sizeof(hdr)+len1, buf2, len2);
	errno = 0;
	i = (ssize_t)_pkg_io_write(pc, tbuf, len1+len2+sizeof(hdr));
	if ((size_t)i != len1+len2+sizeof(hdr)) {
	    if (i < 0) {
		if (errno == EBADF)
		    return -1;
		_pkg_perror(pc->pkc_errlog, "pkg_2send: tbuf write");
		return -1;
	    }
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_2send of %llu+%llu, wrote %zd\n",
		     (unsigned long long)len1, (unsigned long long)len2, i-(ssize_t)sizeof(hdr));
	    (pc->pkc_errlog)(_pkg_errbuf);
	    return (int)(i-sizeof(hdr));	/* amount of user data sent */
	}
	return (int)(len1+len2);
    }
    /* Send it in three pieces */
    errno = 0;
    i = (ssize_t)_pkg_io_write(pc, (char *)&hdr, sizeof(hdr));
    if (i != sizeof(hdr)) {
	if (i < 0) {
	    if (errno == EBADF)
		return -1;
	    _pkg_perror(pc->pkc_errlog, "pkg_2send: header write");
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_2send write(%d, %p, %zu) ret=%zd\n",
		     pc->pkc_fd, (void *)&hdr, sizeof(hdr), i);
	    (pc->pkc_errlog)(_pkg_errbuf);
	    return -1;
	}
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_2send of %zu+%zu+%zu, wrote header=%zd\n",
		 sizeof(hdr), len1, len2, i);
	(pc->pkc_errlog)(_pkg_errbuf);
	return -1;		/* amount of user data sent */
    }

    errno = 0;
    i = (ssize_t)_pkg_io_write(pc, buf1, len1);
    if ((size_t)i != len1) {
	if (i < 0) {
	    if (errno == EBADF)
		return -1;
	    _pkg_perror(pc->pkc_errlog, "pkg_2send: write buf1");
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_2send write(%d, %p, %zu) ret=%zd\n",
		     pc->pkc_fd, (void *)buf1, len1, i);
	    (pc->pkc_errlog)(_pkg_errbuf);
	    return -1;
	}
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_2send of %zu+%zu+%zu, wrote len1=%zd\n",
		 sizeof(hdr), len1, len2, i);
	(pc->pkc_errlog)(_pkg_errbuf);
	return i;		/* amount of user data sent */
    }
    if (len2 <= (size_t)0)
	return i;

    errno = 0;
    i = (ssize_t)_pkg_io_write(pc, buf2, len2);
    if (i != (ssize_t)len2) {
	if (i < 0) {
	    if (errno == EBADF)
		return -1;
	    _pkg_perror(pc->pkc_errlog, "pkg_2send: write buf2");
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_2send write(%d, %p, %zu) ret=%zd\n",
		     pc->pkc_fd, (void *)buf2, len2, i);
	    (pc->pkc_errlog)(_pkg_errbuf);
	    return -1;
	}
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_2send of %zu+%zu+%zu, wrote len2=%zd\n",
		 sizeof(hdr), len1, len2, i);
	(pc->pkc_errlog)(_pkg_errbuf);
	return (int)(len1+i);		/* amount of user data sent */
    }
#endif
    return (int)(len1+len2);
}


int
pkg_stream(int type, const char *buf, size_t len, struct pkg_conn *pc)
{
    struct pkg_header hdr;

    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_stream(type=%d, buf=%p, len=%llu, pc=%p)\n",
		type, (void *)buf, (unsigned long long)len, (void *)pc);
	fflush(_pkg_debug);
    }

    if (len > MAXQLEN)
	return pkg_send(type, buf, len, pc);

    if (len > PKG_STREAMLEN - sizeof(struct pkg_header) - pc->pkc_strpos)
	pkg_flush(pc);

    /* Queue it */
    pkg_pshort((char *)hdr.pkh_magic, (unsigned short)PKG_MAGIC);
    pkg_pshort((char *)hdr.pkh_type, (unsigned short)type);	/* should see if valid type */
    pkg_plong((char *)hdr.pkh_len, (unsigned long)len);

    memcpy(&(pc->pkc_stream[pc->pkc_strpos]), (char *)&hdr, sizeof(struct pkg_header));
    pc->pkc_strpos += sizeof(struct pkg_header);
    memcpy(&(pc->pkc_stream[pc->pkc_strpos]), buf, len);
    pc->pkc_strpos += (int)len;

    return (int)(len + sizeof(struct pkg_header));
}


int
pkg_flush(struct pkg_conn *pc)
{
    int i;

    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_flush(pc=%p)\n",
		(void *)pc);
	fflush(_pkg_debug);
    }

    if (pc->pkc_strpos <= 0) {
	pc->pkc_strpos = 0;	/* sanity for < 0 */
	return 0;
    }

    errno = 0;
    i = (int)_pkg_io_write(pc, pc->pkc_stream, (size_t)pc->pkc_strpos);
    if (i != pc->pkc_strpos) {
	if (i < 0) {
	    if (errno == EBADF)
		return -1;
	    _pkg_perror(pc->pkc_errlog, "pkg_flush: write");
	    return -1;
	}
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_flush of %d, wrote %d\n",
		 pc->pkc_strpos, i);
	(pc->pkc_errlog)(_pkg_errbuf);
	pc->pkc_strpos -= i;
	/* copy leftovers to front of stream */
	memmove(pc->pkc_stream, pc->pkc_stream + i, (size_t)pc->pkc_strpos);
	return i;	/* amount of user data sent */
    }
    pc->pkc_strpos = 0;
    return i;
}


/**
 * Get header from a new message.
 *
 * Returns 1 when there is some message to go look at and -1 on fatal
 * errors.
 *
 * This is a private implementation function.
 */
static int
_pkg_gethdr(struct pkg_conn *pc, char *buf)
{
    size_t i;

    PKG_CK(pc);
    if (pc->pkc_left >= 0)
	return 1;	/* go get it! */

    /*
     * At message boundary, read new header.  This will block until
     * the new header arrives (feature).
     */
    if ((i = _pkg_inget(pc, (char *)&(pc->pkc_hdr),
			sizeof(struct pkg_header))) != sizeof(struct pkg_header)) {
	if (i > 0) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "_pkg_gethdr: header read of %ld?\n", (long)i);
	    (pc->pkc_errlog)(_pkg_errbuf);
	}
	return -1;
    }
    while (pkg_gshort((char *)pc->pkc_hdr.pkh_magic) != PKG_MAGIC) {
	int c;
	c = *((unsigned char *)&pc->pkc_hdr);
	if (isprint(c)) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		     "_pkg_gethdr: skipping noise x%x %c\n",
		     c, c);
	} else {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		     "_pkg_gethdr: skipping noise x%x\n",
		     c);
	}
	if (pc->pkc_errlog) {
	    (pc->pkc_errlog)(_pkg_errbuf);
	} else {
	    fprintf(stderr, "%s", _pkg_errbuf);
	}
	/* Slide over one byte and try again */
	memmove((char *)&pc->pkc_hdr, ((char *)&pc->pkc_hdr)+1, sizeof(struct pkg_header)-1);
	if ((i = _pkg_inget(pc,
			    ((char *)&pc->pkc_hdr)+sizeof(struct pkg_header)-1,
			    1)) != 1) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "_pkg_gethdr: hdr read=%ld?\n", (long)i);
	    if (pc->pkc_errlog) {
		(pc->pkc_errlog)(_pkg_errbuf);
	    } else {
		fprintf(stderr, "%s", _pkg_errbuf);
	    }
	    return -1;
	}
    }
    pc->pkc_type = pkg_gshort((char *)pc->pkc_hdr.pkh_type);	/* host order */
    pc->pkc_len = pkg_glong((char *)pc->pkc_hdr.pkh_len);
    pc->pkc_buf = (char *)0;
    pc->pkc_left = (int)pc->pkc_len;
    if (pc->pkc_left == 0)
	return 1;		/* msg here, no data */

    /* ensure we don't allocate maliciously */
    if (pc->pkc_len >= SSIZE_MAX-2)
	return -1;

    if (buf) {
	pc->pkc_buf = buf;
    } else {
	/* Prepare to read message into dynamic buffer */
	if ((pc->pkc_buf = (char *)malloc(pc->pkc_len+2)) == NULL) {
	    _pkg_perror(pc->pkc_errlog, "_pkg_gethdr: malloc fail");
	    return -1;
	}
    }
    pc->pkc_curpos = pc->pkc_buf;
    return 1;			/* something ready */
}


int
pkg_waitfor (int type, char *buf, size_t len, struct pkg_conn *pc)
{
    size_t i;

    PKG_CK(pc);
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_waitfor (type=%d, buf=%p, len=%llu, pc=%p)\n",
		type, (void *)buf, (unsigned long long)len, (void *)pc);
	fflush(_pkg_debug);
    }
 again:
    if (pc->pkc_left >= 0) {
	/* Finish up remainder of partially received message */
	if (pkg_block(pc) < 0)
	    return -1;
    }

    if (pc->pkc_buf != (char *)0) {
	pc->pkc_errlog("pkg_waitfor: buffer clash\n");
	return -1;
    }
    if (_pkg_gethdr(pc, buf) < 0)
	return -1;

    /* ensure we don't allocate maliciously */
    if (pc->pkc_len >= SSIZE_MAX-2)
	return -1;

    if (pc->pkc_type != type) {
	/* A message of some other type has unexpectedly arrived. */
	if (pc->pkc_len > 0) {
	    if ((pc->pkc_buf = (char *)malloc(pc->pkc_len+2)) == NULL) {
		_pkg_perror(pc->pkc_errlog, "pkg_waitfor: malloc failed");
		return -1;
	    }
	    pc->pkc_curpos = pc->pkc_buf;
	}
	goto again;
    }
    pc->pkc_left = -1;
    if (pc->pkc_len == 0)
	return 0;

    /* See if incoming message is larger than user's buffer */
    if (pc->pkc_len > len) {
	char *bp;
	size_t excess;
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		 "pkg_waitfor: message %ld exceeds buffer %ld\n",
		 (long)pc->pkc_len, (long)len);
	(pc->pkc_errlog)(_pkg_errbuf);
	if ((i = _pkg_inget(pc, buf, len)) != len) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		     "pkg_waitfor: _pkg_inget %ld gave %ld\n", (long)len, (long)i);
	    (pc->pkc_errlog)(_pkg_errbuf);
	    return -1;
	}
	excess = pc->pkc_len - len;	/* size of excess message */
	if ((bp = (char *)malloc(excess)) == NULL) {
	    _pkg_perror(pc->pkc_errlog, "pkg_waitfor: excess message, malloc failed");
	    return -1;
	}
	if ((i = _pkg_inget(pc, bp, excess)) != excess) {
	    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		     "pkg_waitfor: _pkg_inget of excess, %ld gave %ld\n",
		     (long)excess, (long)i);
	    (pc->pkc_errlog)(_pkg_errbuf);
	    (void)free(bp);
	    return -1;
	}
	(void)free(bp);
	return (int)len;	/* potentially truncated, but OK */
    }

    /* Read the whole message into the users buffer */
    if ((i = _pkg_inget(pc, buf, pc->pkc_len)) != pc->pkc_len) {
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		 "pkg_waitfor: _pkg_inget %ld gave %ld\n",
		 (long)pc->pkc_len, (long)i);
	(pc->pkc_errlog)(_pkg_errbuf);
	return -1;
    }
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_waitfor () message type=%d arrived\n", type);
	fflush(_pkg_debug);
    }
    pc->pkc_buf = (char *)0;
    pc->pkc_curpos = (char *)0;
    pc->pkc_left = -1;		/* safety */
    return (int)pc->pkc_len;
}


char *
pkg_bwaitfor (int type, struct pkg_conn *pc)
{
    size_t i;
    char *tmpbuf;

    PKG_CK(pc);
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_bwaitfor (type=%d, pc=%p)\n",
		type, (void *)pc);
	fflush(_pkg_debug);
    }
    do  {
	/* Finish any unsolicited msg */
	if (pc->pkc_left >= 0)
	    if (pkg_block(pc) < 0)
		return (char *)0;
	if (pc->pkc_buf != (char *)0) {
	    pc->pkc_errlog("pkg_bwaitfor: buffer clash\n");
	    return (char *)0;
	}
	if (_pkg_gethdr(pc, (char *)0) < 0)
	    return (char *)0;
    }  while (pc->pkc_type != type);

    pc->pkc_left = -1;
    if (pc->pkc_len == 0)
	return (char *)0;

    /* Read the whole message into the dynamic buffer */
    if (pc->pkc_buf != (char *)0) {
      if ((i = _pkg_inget(pc, pc->pkc_buf, pc->pkc_len)) != pc->pkc_len) {
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
	    "pkg_bwaitfor: _pkg_inget %ld gave %ld\n", (long)pc->pkc_len, (long)i);
	(pc->pkc_errlog)(_pkg_errbuf);
      }
    } else {
      snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_bwaitfor: tried to read from null pc->pkc_buf!\n");
      return (char *)0;
    }
    tmpbuf = pc->pkc_buf;
    pc->pkc_buf = (char *)0;
    pc->pkc_curpos = (char *)0;
    pc->pkc_left = -1;		/* safety */
    /* User must free the buffer */
    return tmpbuf;
}


/**
 * Given that a whole message has arrived, send it to the appropriate
 * User Handler, or else grouse.  Returns -1 on fatal error, 0 on no
 * handler, 1 if all's well.
 *
 * This is a private implementation function.
 */
static int
_pkg_dispatch(struct pkg_conn *pc)
{
    int i;

    PKG_CK(pc);
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"_pkg_dispatch(pc=%p) type=%d, buf=%p, len=%llu\n",
		(void *)pc, pc->pkc_type, (void *)(pc->pkc_buf), (unsigned long long)(pc->pkc_len));
	fflush(_pkg_debug);
    }
    if (pc->pkc_left != 0)
	return -1;

    /* Whole message received, process it via switchout table */
    for (i = 0; pc->pkc_switch[i].pks_handler != NULL; i++) {
	char *tempbuf;

	if (pc->pkc_switch[i].pks_type != pc->pkc_type)
	    continue;
	/*
	 * NOTICE: User Handler must free() message buffer!
	 * WARNING: Handler may recurse back to pkg_suckin() --
	 * reset all connection state variables first!
	 */
	tempbuf = pc->pkc_buf;
	pc->pkc_buf = (char *)0;
	pc->pkc_curpos = (char *)0;
	pc->pkc_left = -1;		/* safety */

	/* copy the user_data from the current pkg_switch into the pkg_conn */
	pc->pkc_user_data = pc->pkc_switch[i].pks_user_data;

	/* pc->pkc_type, pc->pkc_len are preserved for handler */
	pc->pkc_switch[i].pks_handler(pc, tempbuf);

	/* sanity */
	pc->pkc_user_data = (void *)NULL;
	return 1;
    }
    snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "_pkg_dispatch: no handler for message type %d, len %ld\n",
	     pc->pkc_type, (long)pc->pkc_len);
    (pc->pkc_errlog)(_pkg_errbuf);
    (void)free(pc->pkc_buf);
    pc->pkc_buf = (char *)0;
    pc->pkc_curpos = (char *)0;
    pc->pkc_left = -1;		/* safety */
    pc->pkc_user_data = (void *)NULL;
    return 0;
}


int
pkg_process(struct pkg_conn *pc)
{
    size_t len;
    int available;
    int errcnt;
    int ret;
    int goodcnt;

    goodcnt = 0;

    PKG_CK(pc);
    /* This loop exists only to cut off "hard" errors */
    for (errcnt=0; errcnt < 500;) {
	available = pc->pkc_inend - pc->pkc_incur;	/* amt in input buf */
	if (_pkg_debug) {
	    if (pc->pkc_left < 0) {
		snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "awaiting new header");
	    } else if (pc->pkc_left > 0) {
		snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "need more data");
	    } else {
		snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg is all here");
	    }
	    _pkg_timestamp();
	    fprintf(_pkg_debug,
		    "pkg_process(pc=%p) pkc_left=%d %s (avail=%d)\n",
		    (void *)pc, pc->pkc_left, _pkg_errbuf, available);
	    fflush(_pkg_debug);
	}
	if (pc->pkc_left < 0) {
	    /*
	     * Need to get a new PKG header.  Do so ONLY if the full
	     * header is already in the internal buffer, to prevent
	     * blocking in _pkg_gethdr().
	     */
	    if ((size_t)available < sizeof(struct pkg_header))
		break;

	    if (_pkg_gethdr(pc, (char *)0) < 0) {
		DMSG("_pkg_gethdr < 0\n");
		errcnt++;
		continue;
	    }

	    if (pc->pkc_left < 0) {
		/* _pkg_gethdr() didn't get a header */
		DMSG("pkc_left still < 0 after _pkg_gethdr()\n");
		errcnt++;
		continue;
	    }
	}
	/*
	 * Now pkc_left >= 0, implying header has been obtained.  Find
	 * amount still available in input buffer.
	 */
	available = pc->pkc_inend - pc->pkc_incur;

	/* copy what is here already, and dispatch when all here */
	if (pc->pkc_left > 0) {
	    if (available <= 0)  break;

	    /* Sanity check -- buffer must be allocated by now */
	    if (pc->pkc_curpos == 0) {
		DMSG("curpos=0\n");
		errcnt++;
		continue;
	    }

	    if (available > pc->pkc_left) {
		/* There is more in input buf than just this pkg */
		len = pc->pkc_left; /* trim to amt needed */
	    } else {
		/* Take all that there is */
		len = available;
	    }
	    len = _pkg_inget(pc, pc->pkc_curpos, len);
	    pc->pkc_curpos += len;
	    pc->pkc_left -= (int)len;
	    if (pc->pkc_left > 0) {
		/*
		 * Input buffer is exhausted, but more data is needed
		 * to finish this package.
		 */
		break;
	    }
	}

	if (pc->pkc_left != 0) {
	    /* Somehow, a full PKG has not yet been obtained */
	    DMSG("pkc_left != 0\n");
	    errcnt++;
	    continue;
	}

	/* Now, pkc_left == 0, dispatch the message */
	if (_pkg_dispatch(pc) <= 0) {
	    /* something bad happened */
	    DMSG("_pkg_dispatch failed\n");
	    errcnt++;
	} else {
	    /* it worked */
	    goodcnt++;
	}
    }

    if (errcnt > 0) {
	ret = -errcnt;
    } else {
	ret = goodcnt;
    }

    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_process() ret=%d, pkc_left=%d, errcnt=%d, goodcnt=%d\n",
		ret, pc->pkc_left, errcnt, goodcnt);
	fflush(_pkg_debug);
    }
    return ret;
}


int
pkg_block(struct pkg_conn *pc)
{
    PKG_CK(pc);
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_block(pc=%p)\n",
		(void *)pc);
	fflush(_pkg_debug);
    }

    /* If no read operation going now, start one. */
    if (pc->pkc_left < 0) {
	if (_pkg_gethdr(pc, (char *)0) < 0)
	    return -1;
	/* Now pkc_left >= 0 */
    }

    /* Read the rest of the message, blocking if necessary */
    if (pc->pkc_left > 0) {
	if (_pkg_inget(pc, pc->pkc_curpos, (size_t)pc->pkc_left) != (size_t)pc->pkc_left) {
	    pc->pkc_left = -1;
	    return -1;
	}
	pc->pkc_left = 0;
    }

    /* Now, pkc_left == 0, dispatch the message */
    return _pkg_dispatch(pc);
}


int
pkg_suckin(struct pkg_conn *pc)
{
    size_t avail;
    int got;
    int ret;

    got = 0;
    PKG_CK(pc);

    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_suckin() incur=%d, inend=%d, inlen=%d\n",
		pc->pkc_incur, pc->pkc_inend, pc->pkc_inlen);
	fflush(_pkg_debug);
    }

    /* If no buffer allocated yet, get one */
    if (pc->pkc_inbuf == (char *)0 || pc->pkc_inlen <= 0) {
	pc->pkc_inlen = PKG_STREAMLEN;
	if ((pc->pkc_inbuf = (char *)malloc((size_t)pc->pkc_inlen)) == (char *)0) {
	    if (pc->pkc_errlog)
		pc->pkc_errlog("pkg_suckin malloc failure\n");
	    pc->pkc_inlen = 0;
	    ret = -1;
	    goto out;
	}
	pc->pkc_incur = pc->pkc_inend = 0;
    }

    if (pc->pkc_incur >= pc->pkc_inend) {
	/* Reset to beginning of buffer */
	pc->pkc_incur = pc->pkc_inend = 0;
    }

    /* If cur point is near end of buffer, recopy data to buffer front */
    if (pc->pkc_incur >= (pc->pkc_inlen * 7) / 8) {
	size_t amount;

	amount = pc->pkc_inend - pc->pkc_incur;
	/* This copy can not overlap itself, because of 7/8 above */
	memcpy(pc->pkc_inbuf, &pc->pkc_inbuf[pc->pkc_incur], amount);
	pc->pkc_incur = 0;
	pc->pkc_inend = (int)amount;
    }

    /* If remaining buffer space is small, make buffer bigger */
    avail = pc->pkc_inlen - pc->pkc_inend;
    if (avail < 10 * sizeof(struct pkg_header)) {
	pc->pkc_inlen <<= 1;
	if (_pkg_debug) {
	    _pkg_timestamp();
	    fprintf(_pkg_debug,
		    "pkg_suckin: realloc inbuf to %d\n",
		    pc->pkc_inlen);
	    fflush(_pkg_debug);
	}
	if ((pc->pkc_inbuf = (char *)realloc(pc->pkc_inbuf, (size_t)pc->pkc_inlen)) == (char *)0) {
	    if (pc->pkc_errlog)
		pc->pkc_errlog("pkg_suckin realloc failure\n");
	    pc->pkc_inlen = 0;
	    ret = -1;
	    goto out;
	}
	/* since the input buffer has grown, lets update avail */
	avail = (size_t)pc->pkc_inlen - (size_t)pc->pkc_inend;
    }

    /* Take as much as the system will give us, up to buffer size */
    got = (int)_pkg_io_read(pc, &pc->pkc_inbuf[pc->pkc_inend], avail);
    if (got <= 0) {
	if (got == 0) {
	    if (_pkg_debug) {
		_pkg_timestamp();
		fprintf(_pkg_debug,
			"pkg_suckin: fd=%d, read for %ld bytes returned 0\n",
			pc->pkc_fd, (long)avail);
		fflush(_pkg_debug);
	    }
	    ret = 0;	/* EOF */
	    goto out;
	}
#ifndef HAVE_WINSOCK2_H
	_pkg_perror(pc->pkc_errlog, "pkg_suckin: read");
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE, "pkg_suckin: read(%d, %p, %ld) ret=%d inbuf=%p, inend=%d\n",
		 pc->pkc_fd, (void *)(&pc->pkc_inbuf[pc->pkc_inend]), (long)avail,
		 got, (void *)pc->pkc_inbuf, pc->pkc_inend);
	if (pc->pkc_errlog) {
	    (pc->pkc_errlog)(_pkg_errbuf);
	} else {
	    fprintf(stderr, "%s", _pkg_errbuf);
	}
#endif
	ret = -1;
	goto out;
    }
    if (got > (int)avail) {
	if (pc->pkc_errlog)
	    pc->pkc_errlog("pkg_suckin: read more bytes than desired\n");
	got = (int)avail;
    }
    pc->pkc_inend += got;
    ret = 1;
 out:
    if (_pkg_debug) {
	_pkg_timestamp();
	fprintf(_pkg_debug,
		"pkg_suckin() ret=%d, got %d, total=%d\n",
		ret, got, pc->pkc_inend - pc->pkc_incur);
	fflush(_pkg_debug);
    }
    return ret;
}


/* ---------------------------------------------------------------- */
/* Listener API                                                      */
/* ---------------------------------------------------------------- */

struct pkg_listener {
    int fd;
    int port;
    int kind;
#ifdef _WIN32
    HANDLE pipe_h;
#endif
    pkg_errlog errlog;
    char path[MAXPATHLEN];
    char cleanup_dir[MAXPATHLEN];
};

pkg_listener_t *
pkg_listen(const char *service, const char *iface_or_null, int backlog, pkg_errlog errlog)
{
    int lfd;
    struct in_addr iface;
    struct pkg_listener *L;
    const char *listen_service = service;
    int kind = 0;
    int port = -1;
#ifndef _WIN32
    char private_dir[MAXPATHLEN] = {0};
#endif
#ifdef _WIN32
    HANDLE pipe_h = INVALID_HANDLE_VALUE;
#endif

#ifdef _WIN32
    if (service && strncmp(service, "npipe:", 6) == 0) {
	listen_service = service + 6;
	if (listen_service[0] == '\0')
	    return NULL;
	pipe_h = pkg_create_named_pipe(listen_service);
	if (pipe_h == INVALID_HANDLE_VALUE)
	    return NULL;
	lfd = -1;
	kind = 2;
	goto have_lfd;
    }
#endif

#ifndef _WIN32
    if (service && strncmp(service, "unix-private:", 13) == 0) {
#  ifdef HAVE_GETEUID
	const char *separator;
	struct stat directory_stat;
	size_t directory_len;

	listen_service = service + 13;
	separator = strrchr(listen_service, '/');
	directory_len = separator ? (size_t)(separator - listen_service) : 0;
	if (listen_service[0] != '/' || directory_len == 0 ||
	    directory_len >= sizeof(private_dir))
	    return NULL;
	memcpy(private_dir, listen_service, directory_len);
	private_dir[directory_len] = '\0';
	if (mkdir(private_dir, 0700) != 0 || chmod(private_dir, 0700) != 0 ||
	    stat(private_dir, &directory_stat) != 0 ||
	    !S_ISDIR(directory_stat.st_mode) ||
	    directory_stat.st_uid != geteuid() ||
	    (directory_stat.st_mode & 0777) != 0700) {
	    (void)rmdir(private_dir);
	    return NULL;
	}
#  else
	return NULL;
#  endif
    }
#endif

    if (service && strncmp(service, "unix:", 5) == 0)
	listen_service = service + 5;

    iface.s_addr = INADDR_ANY;
    if (iface_or_null && inet_pton(AF_INET, iface_or_null, &iface) != 1) {
	snprintf(_pkg_errbuf, MAX_PKG_ERRBUF_SIZE,
		"pkg_listen: invalid IPv4 interface %s\n", iface_or_null);
	(errlog ? errlog : _pkg_errlog)(_pkg_errbuf);
	return NULL;
    }
    lfd = _pkg_permserver_impl(iface, listen_service, "tcp", backlog, errlog);
    if (lfd < 0) {
#ifndef _WIN32
	if (private_dir[0] != '\0') {
	    (void)remove(listen_service);
	    (void)rmdir(private_dir);
	}
#endif
	return NULL;
    }

#ifndef _WIN32
    if (listen_service && listen_service[0] == '/' &&
	chmod(listen_service, 0600) != 0) {
	close(lfd);
	(void)remove(listen_service);
	if (private_dir[0] != '\0')
	    (void)rmdir(private_dir);
	return NULL;
    }
#endif

    {
	struct sockaddr_in addr;
#ifdef _WIN32
	int addrlen = (int)sizeof(addr);
#else
	socklen_t addrlen = (socklen_t)sizeof(addr);
#endif
	memset(&addr, 0, sizeof(addr));
	if (getsockname(lfd, (struct sockaddr *)&addr, &addrlen) == 0 &&
	    addr.sin_family == AF_INET)
	    port = (int)ntohs(addr.sin_port);
    }

#ifdef _WIN32
have_lfd:
#endif
    L = (struct pkg_listener *)malloc(sizeof(struct pkg_listener));
    if (!L) {
#ifdef _WIN32
	if (kind == 2 && pipe_h != INVALID_HANDLE_VALUE)
	    CloseHandle(pipe_h);
	else
#endif
#ifdef HAVE_WINSOCK2_H
	closesocket(lfd);
#else
	close(lfd);
#endif
#ifndef _WIN32
	if (listen_service && listen_service[0] == '/')
	    (void)remove(listen_service);
	if (private_dir[0] != '\0')
	    (void)rmdir(private_dir);
#endif
	return NULL;
    }
    L->fd     = lfd;
    L->port   = port;
    L->kind   = kind;
#ifdef _WIN32
    L->pipe_h = pipe_h;
#endif
    L->errlog = errlog;
    L->path[0] = '\0';
    L->cleanup_dir[0] = '\0';
    if (listen_service && listen_service[0] == '/')
	snprintf(L->path, sizeof(L->path), "%s", listen_service);
#ifdef _WIN32
    if (kind == 2)
	snprintf(L->path, sizeof(L->path), "%s", listen_service);
#endif
#ifndef _WIN32
    if (private_dir[0] != '\0')
	snprintf(L->cleanup_dir, sizeof(L->cleanup_dir), "%s", private_dir);
#endif
    return L;
}

struct pkg_conn *
pkg_accept(pkg_listener_t *L, const struct pkg_switch *switchp, pkg_errlog errlog, int nonblocking)
{
    if (!L) return PKC_ERROR;
#ifdef _WIN32
    if (L->kind != 2 && L->fd < 0) return PKC_ERROR;
#else
    if (L->fd < 0) return PKC_ERROR;
#endif

#ifdef _WIN32
    if (L && L->kind == 2) {
	HANDLE connected_h;
	HANDLE next_h;
	struct pkg_conn *pc;
	int rfd = -1;
	int wfd = -1;
	BOOL connected;
	DWORD err;

	if (L->pipe_h == INVALID_HANDLE_VALUE || L->path[0] == '\0')
	    return PKC_ERROR;
	if (nonblocking) {
	    DWORD nowait_mode = PIPE_NOWAIT;
	    if (!SetNamedPipeHandleState(L->pipe_h, &nowait_mode, NULL, NULL))
		return PKC_ERROR;
	}

	connected = ConnectNamedPipe(L->pipe_h, NULL);
	err = connected ? ERROR_SUCCESS : GetLastError();
	if (nonblocking) {
	    DWORD wait_mode = PIPE_WAIT;
	    if (!SetNamedPipeHandleState(L->pipe_h, &wait_mode, NULL, NULL)) {
		if (connected || err == ERROR_PIPE_CONNECTED)
		    (void)DisconnectNamedPipe(L->pipe_h);
		return PKC_ERROR;
	    }
	}
	if (!connected && nonblocking && err == ERROR_NO_DATA) {
	    (void)DisconnectNamedPipe(L->pipe_h);
	    return PKC_NULL;
	}
	if (!connected && nonblocking && err == ERROR_PIPE_LISTENING)
	    return PKC_NULL;
	if (!connected && err != ERROR_PIPE_CONNECTED)
	    return PKC_ERROR;

	connected_h = L->pipe_h;
	next_h = pkg_create_named_pipe(L->path);
	if (next_h == INVALID_HANDLE_VALUE) {
	    DisconnectNamedPipe(connected_h);
	    CloseHandle(connected_h);
	    L->pipe_h = INVALID_HANDLE_VALUE;
	    return PKC_ERROR;
	}
	L->pipe_h = next_h;

	if (pkg_named_pipe_fds(connected_h, &rfd, &wfd) != 0) {
	    DisconnectNamedPipe(connected_h);
	    CloseHandle(connected_h);
	    return PKC_ERROR;
	}
	CloseHandle(connected_h);

	pc = pkg_open_fds(rfd, wfd, switchp, errlog);
	if (pc == PKC_ERROR || pc == PKC_NULL) {
	    (void)close(rfd);
	    (void)close(wfd);
	}
	return pc;
    }
#endif

    return pkg_getclient(L->fd, switchp, errlog, nonblocking);
}

int
pkg_get_listener_fd(const pkg_listener_t *L)
{
    return L ? L->fd : -1;
}

int
pkg_get_listener_port(const pkg_listener_t *L)
{
    return L ? L->port : -1;
}

void
pkg_listener_close(pkg_listener_t *L)
{
    if (!L) return;
#ifdef _WIN32
    if (L->kind == 2) {
	if (L->pipe_h != INVALID_HANDLE_VALUE)
	    CloseHandle(L->pipe_h);
	free(L);
	return;
    }
#endif
    if (L->fd >= 0) {
#ifdef HAVE_WINSOCK2_H
	closesocket(L->fd);
#else
	close(L->fd);
#endif
    }
    if (L->path[0] != '\0')
	(void)remove(L->path);
    if (L->cleanup_dir[0] != '\0')
	(void)rmdir(L->cleanup_dir);
    free(L);
}


/*
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
