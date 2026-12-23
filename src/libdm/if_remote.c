/*                     I F _ R E M O T E . C
 * BRL-CAD
 *
 * Copyright (c) 1986-2026 United States Government as represented by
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
/** @addtogroup libstruct fb */
/** @{ */
/** @file if_remote.c
 *
 * Remote libfb interface.
 *
 * Duplicates the functions in libfb via communication with a remote
 * server (fbserv).
 *
 * Note that internal errors are returned as -2 and below, because
 * most remote errors (unpacked by ntohl) will be -1 (although they
 * could be anything).
 *
 */
/** @} */

#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#ifdef HAVE_SYS_TYPES_H
#  include <sys/types.h>
#endif
#ifdef HAVE_WRITEV
#  include <sys/uio.h>		/* for struct iovec */
#endif
#include "bnetwork.h"

#include "bu/color.h"
#include "bu/log.h"
#include "bu/str.h"
#include "bu/log.h"
#include "pkg.h"
#include "./include/private.h"
#include "dm.h"

#define NET_LONG_LEN 4	/* # bytes to network long */

#define MAX_HOSTNAME 128
#define PCP(ptr)	((struct pkg_conn *)((ptr)->i->u1.p))
#define PCPL(ptr)	((ptr)->i->u1.p)	/* left hand side version */


/* Package Handlers. */
static void pkgerror(struct pkg_conn *pcpp, char *buf);	/* error message handler */
static struct pkg_switch pkgswitch[] = {
    { MSG_ERROR, pkgerror, "Error Message", NULL },
    { 0, NULL, NULL, NULL }
};


#ifdef HAVE_PKG_TLS
static int
rem_tls_negotiate(struct pkg_conn *connection)
{
    const char request = 1;
    char response = 0;

    return pkg_send(MSG_FBTLS, &request, sizeof(request), connection) ==
	(int)sizeof(request) &&
	pkg_waitfor(MSG_FBTLS, &response, sizeof(response), connection) ==
	(int)sizeof(response) && response == 1;
}
#endif


/* True if the non-null string s is all digits */
static int
numeric(const char *s)
{
    if (s == (char *)0 || *s == 0)
	return 0;

    while (*s) {
	if (*s < '0' || *s > '9')
	    return 0;
	s++;
    }

    return 1;
}


/*
 * Break up a file specification into its component parts.  We try to
 * be infinitely flexible here which makes this complicated.  Handle
 * any of the following:
 *
 *	File			Host		Port		Dev
 *	0			localhost	0		NULL
 *	0:[dev]			localhost	0		dev
 *	:0			localhost	0		NULL
 *	host:[dev]		host		remotefb	dev
 *	host:0			host		0		NULL
 *	host:0:[dev]		host		0		dev
 *
 * Return -1 on error, else 0.
 */
static int
parse_file(const char *file, char *host, int *portp, char *device, int length)
/* input file spec */
/* host part */
/* port number */
/* device part */
{
    int port;
    char prefix[256];
    const char *rest;
    const char *dev;
    const char *colon;

    if (numeric(file)) {
	/* 0 */
	port = atoi(file);
	bu_strlcpy(host, "localhost", length);
	dev = "";
	goto done;
    }
    if ((colon = strchr(file, ':')) != NULL) {
	bu_strlcpy(prefix, file, colon - file + 1);
	rest = colon+1;
	if (numeric(prefix)) {
	    /* 0:[dev] */
	    port = atoi(prefix);
	    bu_strlcpy(host, "localhost", length);
	    dev = rest;
	    goto done;
	} else {
	    /* :[dev] or host:[dev] */
	    bu_strlcpy(host, prefix, length);
	    if (numeric(rest)) {
		/* :0 or host:0 */
		port = atoi(rest);
		dev = "";
		goto done;
	    } else {
		/* check for [host]:0:[dev] */
		if ((colon = strchr(rest, ':')) != NULL) {
		    bu_strlcpy(prefix, rest, colon - rest + 1);
		    if (numeric(prefix)) {
			port = atoi(prefix);
			dev = colon+1;
			goto done;
		    } else {
			/* No port given! */
			dev = rest;
			port = 5558;	/*XXX*/
			goto done;
		    }
		} else {
		    /* No port given */
		    dev = rest;
		    port = 5558;	/*XXX*/
		    goto done;
		}
	    }
	}
    }
    /* bad file spec */
    return -1;

done:
    /* Default hostname */
    if (strlen(host) == 0) {
	bu_strlcpy(host, "localhost", length);
    }
    /* Magic port number mapping */
    if (port < 0)
	return -1;
    if (port < 1024)
	port += 5559;
    /*
     * In the spirit of X, let "unix" be an alias for the "localhost".
     * Eventually this may invoke UNIX Domain PKG (if we can figure
     * out what to do about socket pathnames).
     */
    if (BU_STR_EQUAL(host, "unix"))
	bu_strlcpy(host, "localhost", length);

    /* copy out port and device */
    *portp = port;
    bu_strlcpy(device, dev, length);

    return 0;
}


static void
rem_log(const char *msg)
{
    fb_log("%s", msg);
}


/*
 * Open a connection to the remotefb.
 *
 * We send NET_LONG_LEN bytes of mode, NET_LONG_LEN bytes of size,
 * then the devname (or NULL if default).
 *
 * If the environment variable FBSERV_TOKEN is set, we first send a
 * MSG_FBAUTH message with the token before the MSG_FBOPEN request.
 * This allows the fbserv to verify we are an authorized client.
 *
 * If FBSERV_TLS=1 is set (and OpenSSL is available), we attempt a
 * TLS handshake immediately after the TCP connection is established.
 */
static int
rem_open(register struct fb *ifp, const char *file, int width, int height)
{
    size_t i;
    struct pkg_conn *pc;
    char buf[128] = {0};
    char hostname[MAX_HOSTNAME] = {0};
    char portname[MAX_HOSTNAME] = {0};
    char device[MAX_HOSTNAME] = {0};
    int port = 0;
    int is_ipc = 0;
    const char *auth_token;
    const char *tls_pin;

    FB_CK_FB(ifp->i);

    /* Explicit IPC path: if framebuffer spec is "ipc:<addr>", connect
     * directly to that libpkg address and skip TCP parsing. */
    if (file && bu_strncmp(file, "ipc:", 4) == 0 && file[4] != '\0') {
	const char *ipc_addr = file + 4;
	pc = pkg_connect_addr(ipc_addr, pkgswitch, rem_log);
	if (pc == PKC_ERROR || pc == PKC_NULL) {
	    fb_log("rem_open: pkg_connect_addr('%s') failed\n", ipc_addr);
	    return -8;
	}
	PCPL(ifp) = (char *)pc;
	ifp->i->if_fd = pkg_get_read_fd(pc);
	is_ipc = 1;
	goto ipc_connected;
    }

    /* Phase 2: IPC fast path.
     * If PKG_ADDR is present in the environment (set by the parent before
     * spawning us), connect to the framebuffer server via the inherited IPC
     * channel (anonymous pipe or socketpair) instead of opening a TCP socket.
     * The file/port arguments are ignored in this case — the channel is
     * already established.                                                    */
    {
	const char *ipc_addr = getenv(PKG_ADDR_ENVVAR);
	if (ipc_addr && ipc_addr[0] != '\0') {
	    pc = pkg_connect_addr(ipc_addr, pkgswitch, rem_log);
	    if (pc != PKC_ERROR && pc != PKC_NULL) {
		PCPL(ifp) = (char *)pc;
		ifp->i->if_fd = pkg_get_read_fd(pc);
		is_ipc = 1;
		/* Fall through to MSG_FBOPEN / MSG_RETURN handshake below. */
		goto ipc_connected;
	    }
	    fb_log("rem_open: pkg_connect_addr('%s') failed; "
		   "falling back to TCP\n", ipc_addr);
	}
    }

    if (file == NULL || parse_file(file, hostname, &port, device, MAX_HOSTNAME) < 0) {
	/* too wild for our tastes */
	fb_log("rem_open: bad device name \"%s\"\n", file == NULL ? "(null)" : file);
	return -2;
    }
    /*printf("hostname = \"%s\", port = %d, device = \"%s\"\n", hostname, port, device);*/

    if (port != 5558) {
	sprintf(portname, "%d", port);
	if ((pc = pkg_open(hostname, portname, 0, 0, 0, pkgswitch, rem_log)) == PKC_ERROR) {
	    fb_log("rem_open: can't connect to fb server on host \"%s\", port \"%s\".\n", hostname, portname);
	    return -3;
	}
    } else {
	pc = pkg_open(hostname, "remotefb", 0, 0, 0, pkgswitch, rem_log);
	if (pc == PKC_ERROR) {
	    pc = pkg_open(hostname, "5558", 0, 0, 0, pkgswitch, rem_log);
	    if (pc == PKC_ERROR) {
		fb_log("rem_open: can't connect to remotefb server on host \"%s\".\n", hostname);
		return -4;
	    }
	}
    }
    PCPL(ifp) = (char *)pc;		/* stash in u1 */
    ifp->i->if_fd = pkg_get_read_fd(pc);	/* unused */

ipc_connected:

    ifp->i->u2.l = is_ipc;
    tls_pin = fb_tls_pin_override();
    if (!tls_pin)
	tls_pin = getenv("FBSERV_TLS_PIN");

#ifdef HAVE_PKG_TLS
    /* Local IPC is already protected by the inherited transport. */
    if (!is_ipc && (getenv("FBSERV_TLS") || tls_pin)) {
	pkg_tls_ctx_t *tls_ctx = pkg_tls_client_ctx();
	if (!tls_ctx || !rem_tls_negotiate(pc) ||
	    pkg_tls_connect(tls_ctx, pc, tls_pin, NULL, NULL, 0) !=
	    PKG_TLS_OK) {
	    fb_log("rem_open: authenticated TLS connection to %s failed\n", hostname);
	    if (tls_ctx)
		pkg_tls_ctx_free(tls_ctx);
	    pkg_close(pc);
	    PCPL(ifp) = NULL;
	    return -9;
	}
	fb_log("rem_open: TLS established with %s\n", hostname);
	pkg_tls_ctx_free(tls_ctx);
    }
#else
    if (!is_ipc && (getenv("FBSERV_TLS") || tls_pin)) {
	fb_log("rem_open: TLS requested but OpenSSL support is unavailable\n");
	pkg_close(pc);
	PCPL(ifp) = NULL;
	return -9;
    }
#endif

    /* Optional authentication: prefer the current call's explicit token,
     * then fall back to FBSERV_TOKEN for existing callers. */
    auth_token = fb_auth_token_override();
    if (!auth_token)
	auth_token = getenv("FBSERV_TOKEN");
    if (auth_token && auth_token[0] != '\0') {
	size_t tlen = strlen(auth_token);
	if (pkg_send(MSG_FBAUTH, auth_token, tlen, pc) != (int)tlen) {
	    fb_log("rem_open: failed to send MSG_FBAUTH\n");
	    /* non-fatal — server may not require auth */
	}
    }

#ifdef HAVE_SYS_SOCKET_H
    pkg_set_send_buffer(pc, 32767);
    pkg_set_recv_buffer(pc, 32767);
#endif

    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(width);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(height);
    bu_strlcpy(&buf[2*NET_LONG_LEN], device, 128-2*NET_LONG_LEN);

    i = strlen(device)+2*NET_LONG_LEN;
    if ((size_t)pkg_send(MSG_FBOPEN, buf, i, pc) != i)
	return -5;

    /* return code, max_width, max_height, width, height as longs */
    if (pkg_waitfor (MSG_RETURN, buf, sizeof(buf), pc) < 5*NET_LONG_LEN)
	return -6;

    ifp->i->if_max_width = ntohl(*(uint32_t *)&buf[1*NET_LONG_LEN]);
    ifp->i->if_max_height = ntohl(*(uint32_t *)&buf[2*NET_LONG_LEN]);
    ifp->i->if_width = ntohl(*(uint32_t *)&buf[3*NET_LONG_LEN]);
    ifp->i->if_height = ntohl(*(uint32_t *)&buf[4*NET_LONG_LEN]);

    if (ntohl(*(uint32_t *)&buf[0*NET_LONG_LEN]) != 0)
	return -7;		/* fail */

    return 0;		/* OK */
}

static struct fb_platform_specific *
rem_get_fbps(uint32_t UNUSED(magic))
{
        return NULL;
}


static void
rem_put_fbps(struct fb_platform_specific *UNUSED(fbps))
{
        return;
}

static int
rem_open_existing(struct fb *UNUSED(ifp), int UNUSED(width), int UNUSED(height), struct fb_platform_specific *UNUSED(fb_p))
{
        return 0;
}

static int
rem_close_existing(struct fb *UNUSED(ifp))
{
        return 0;
}

static int
rem_configure_window(struct fb *UNUSED(ifp), int UNUSED(width), int UNUSED(height))
{
        return 0;
}

static int
rem_refresh(struct fb *UNUSED(ifp), int UNUSED(x), int UNUSED(y), int UNUSED(w), int UNUSED(h))
{
        return 0;
}


static int
rem_close(struct fb *ifp)
{
    unsigned char buf[NET_LONG_LEN+1];

    /* send a close package to remote */
    if (pkg_send(MSG_FBCLOSE, (const char *)0, 0, PCP(ifp)) < 0)
	return -2;
    /*
     * When some libfb interfaces with a "linger mode" window gets
     * its fb_close() call here, it closes down the network file
     * descriptor, and so the PKG connection is terminated at this
     * point.  If there was no transmission error noted in the
     * pkg_send() above, but the pkg_waitfor () here gets an error,
     * clean up and declare this a successful close() operation.
     */
    if (pkg_waitfor (MSG_RETURN, (char *)buf, NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN) {
	pkg_close(PCP(ifp));
	return 0;
    }
    pkg_close(PCP(ifp));
    return ntohl(*(uint32_t *)&buf[0*NET_LONG_LEN]);
}


static int
rem_free(struct fb *ifp)
{
    unsigned char buf[NET_LONG_LEN+1];

    /* send a free package to remote */
    if (pkg_send(MSG_FBFREE, (const char *)0, 0, PCP(ifp)) < 0)
	return -2;
    if (pkg_waitfor (MSG_RETURN, (char *)buf, NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN)
	return -3;
    pkg_close(PCP(ifp));
    return ntohl(*(uint32_t *)&buf[0*NET_LONG_LEN]);
}


static int
rem_clear(struct fb *ifp, unsigned char *bgpp)
{
    unsigned char buf[NET_LONG_LEN+1];

    /* send a clear package to remote */
    if (bgpp == PIXEL_NULL) {
	buf[0] = buf[1] = buf[2] = 0;	/* black */
    } else {
	buf[0] = (bgpp)[RED];
	buf[1] = (bgpp)[GRN];
	buf[2] = (bgpp)[BLU];
    }
    if (pkg_send(MSG_FBCLEAR, (const char *)buf, 3, PCP(ifp)) < 3)
	return -2;
    if (pkg_waitfor (MSG_RETURN, (char *)buf, NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN)
	return -3;
    return ntohl(*(uint32_t *)buf);
}


/*
 * Send as longs:  x, y, num
 */
static ssize_t
rem_read(register struct fb *ifp, int x, int y, unsigned char *pixelp, size_t num)
{
    ssize_t ret;
    unsigned char buf[3*NET_LONG_LEN+1];

    if (num == 0)
	return 0;
    /* Send Read Command */
    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(x);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(y);
    *(uint32_t *)&buf[2*NET_LONG_LEN] = htonl((long)num);
    if (pkg_send(MSG_FBREAD, (const char *)buf, 3*NET_LONG_LEN, PCP(ifp)) < 3*NET_LONG_LEN)
	return -2;

    /* Get response;  0 len means failure */
    ret = pkg_waitfor(MSG_RETURN, (char *)pixelp, num*sizeof(RGBpixel), PCP(ifp));
    if (ret <= 0) {
	fb_log("rem_read: read %zu at <%d, %d> failed, ret=%zd.\n",
	       num, x, y, ret);
	return -3;
    }
    return ret/sizeof(RGBpixel);
}


/*
 * As longs, x, y, num
 */
static ssize_t
rem_write(register struct fb *ifp, int x, int y, const unsigned char *pixelp, size_t num)
{
    ssize_t ret;
    unsigned char buf[3*NET_LONG_LEN+1];

    if (num <= 0) return num;

    /* Send Write Command */
    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(x);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(y);
    *(uint32_t *)&buf[2*NET_LONG_LEN] = htonl((long)num);
    ret = pkg_2send(MSG_FBWRITE+MSG_NORETURN,
		    (const char *)buf, 3*NET_LONG_LEN,
		    (const char *)pixelp, num*sizeof(RGBpixel),
		    PCP(ifp));
    ret -= 3*NET_LONG_LEN;
    if (ret < 0)
	return -1;	/* Error from libpkg */
    return ret/sizeof(RGBpixel);
    /* No reading an error return package, sacrificed for speed. */
}


static int
rem_readrect(struct fb *ifp, int xmin, int ymin, int width, int height, unsigned char *pp)
{
    int num;
    int ret;
    unsigned char buf[4*NET_LONG_LEN+1];

    num = width*height;
    if (num <= 0)
	return 0;
    /* Send Read Command */
    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(xmin);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(ymin);
    *(uint32_t *)&buf[2*NET_LONG_LEN] = htonl(width);
    *(uint32_t *)&buf[3*NET_LONG_LEN] = htonl(height);
    if (pkg_send(MSG_FBREADRECT, (const char *)buf, 4*NET_LONG_LEN, PCP(ifp)) < 4*NET_LONG_LEN)
	return -2;

    /* Get response;  0 len means failure */
    ret = pkg_waitfor (MSG_RETURN, (char *)pp,
		       num*sizeof(RGBpixel), PCP(ifp));
    if (ret <= 0) {
	fb_log("rem_rectread: read %d at <%d, %d> failed, ret=%d.\n",
	       num, xmin, ymin, ret);
	return -3;
    }
    return ret/sizeof(RGBpixel);
}


static int
rem_writerect(struct fb *ifp, int xmin, int ymin, int width, int height, const unsigned char *pp)
{
    int num;
    int ret;
    unsigned char buf[4*NET_LONG_LEN+1];

    num = width*height;
    if (num <= 0)
	return 0;

    /* Send Write Command */
    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(xmin);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(ymin);
    *(uint32_t *)&buf[2*NET_LONG_LEN] = htonl(width);
    *(uint32_t *)&buf[3*NET_LONG_LEN] = htonl(height);
    ret = pkg_2send(MSG_FBWRITERECT+MSG_NORETURN,
		    (const char *)buf, 4*NET_LONG_LEN,
		    (const char *)pp, num*sizeof(RGBpixel),
		    PCP(ifp));
    ret -= 4*NET_LONG_LEN;
    if (ret < 0)
	return -4;	/* Error from libpkg */
    return ret/sizeof(RGBpixel);
    /* No reading an error return package, sacrificed for speed. */
}


/*
 * Issue:  Determining if other end has support for this yet.
 */
static int
rem_bwreadrect(struct fb *ifp, int xmin, int ymin, int width, int height, unsigned char *pp)
{
    int num;
    int ret;
    unsigned char buf[4*NET_LONG_LEN+1];

    num = width*height;
    if (num <= 0)
	return 0;
    /* Send Read Command */
    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(xmin);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(ymin);
    *(uint32_t *)&buf[2*NET_LONG_LEN] = htonl(width);
    *(uint32_t *)&buf[3*NET_LONG_LEN] = htonl(height);
    if (pkg_send(MSG_FBBWREADRECT, (const char *)buf, 4*NET_LONG_LEN, PCP(ifp)) < 4*NET_LONG_LEN)
	return -2;

    /* Get response;  0 len means failure */
    ret = pkg_waitfor (MSG_RETURN, (char *)pp, num, PCP(ifp));
    if (ret <= 0) {
	fb_log("rem_bwrectread: read %d at <%d, %d> failed, ret=%d.\n",
	       num, xmin, ymin, ret);
	return -3;
    }
    return ret;
}


static int
rem_bwwriterect(struct fb *ifp, int xmin, int ymin, int width, int height, const unsigned char *pp)
{
    int num;
    int ret;
    unsigned char buf[4*NET_LONG_LEN+1];

    num = width*height;
    if (num <= 0)
	return 0;

    /* Send Write Command */
    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(xmin);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(ymin);
    *(uint32_t *)&buf[2*NET_LONG_LEN] = htonl(width);
    *(uint32_t *)&buf[3*NET_LONG_LEN] = htonl(height);
    ret = pkg_2send(MSG_FBBWWRITERECT+MSG_NORETURN,
		    (const char *)buf, 4*NET_LONG_LEN,
		    (const char *)pp, num,
		    PCP(ifp));
    ret -= 4*NET_LONG_LEN;
    if (ret < 0)
	return -4;	/* Error from libpkg */
    return ret;
    /* No reading an error return package, sacrificed for speed. */
}


/*
 * 32-bit longs: mode, x, y
 */
static int
rem_cursor(struct fb *ifp, int mode, int x, int y)
{
    unsigned char buf[3*NET_LONG_LEN+1];

    /* Send Command */
    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(mode);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(x);
    *(uint32_t *)&buf[2*NET_LONG_LEN] = htonl(y);
    if (pkg_send(MSG_FBCURSOR, (const char *)buf, 3*NET_LONG_LEN, PCP(ifp)) < 3*NET_LONG_LEN)
	return -2;
    if (pkg_waitfor (MSG_RETURN, (char *)buf, NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN)
	return -3;
    return ntohl(*(uint32_t *)buf);
}


static int
rem_getcursor(struct fb *ifp, int *mode, int *x, int *y)
{
    unsigned char buf[4*NET_LONG_LEN+1];

    /* Send Command */
    if (pkg_send(MSG_FBGETCURSOR, (char *)0, 0, PCP(ifp)) < 0)
	return -2;

    /* return code, xcenter, ycenter, xzoom, yzoom as longs */
    if (pkg_waitfor (MSG_RETURN, (char *)buf, sizeof(buf), PCP(ifp)) < 4*NET_LONG_LEN)
	return -3;
    *mode = ntohl(*(uint32_t *)&buf[1*NET_LONG_LEN]);
    *x = ntohl(*(uint32_t *)&buf[2*NET_LONG_LEN]);
    *y = ntohl(*(uint32_t *)&buf[3*NET_LONG_LEN]);
    if (ntohl(*(uint32_t *)&buf[0*NET_LONG_LEN]) != 0)
	return -4;		/* fail */
    return 0;			/* OK */
}


/*
 * Program the "shape" of the cursor.
 *
 * bits[] has xbits*ybits bits in it, rounded up to next largest byte.
 *
 * Do not confuse this routine with the old fb_scursor() call.
 */
static int
rem_setcursor(struct fb *ifp, const unsigned char *bits, int xbits, int ybits, int xorig, int yorig)
{
    unsigned char buf[4*NET_LONG_LEN+1];
    int ret;

    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(xbits);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(ybits);
    *(uint32_t *)&buf[2*NET_LONG_LEN] = htonl(xorig);
    *(uint32_t *)&buf[3*NET_LONG_LEN] = htonl(yorig);

    ret = pkg_2send(MSG_FBSETCURSOR+MSG_NORETURN,
		    (const char *)buf, 4*NET_LONG_LEN,
		    (const char *)bits, (xbits*ybits+7)>>3,
		    PCP(ifp));
    ret -= 4*NET_LONG_LEN;
    if (ret < 0)
	return -1;	/* Error from libpkg */

    /* Since this call got somehow overlooked until Release 4.3, older
     * 'fbserv' programs won't have support for this request.  Rather
     * than dooming LGT users to endless frustration, simply launch
     * off the request and tell our caller that all is well.  LGT
     * never actually checks the return code of this routine anyway.
     */
    return 0;
}


static int
rem_view(struct fb *ifp, int xcenter, int ycenter, int xzoom, int yzoom)
{
    unsigned char buf[4*NET_LONG_LEN+1];

    /* Send Command */
    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(xcenter);
    *(uint32_t *)&buf[1*NET_LONG_LEN] = htonl(ycenter);
    *(uint32_t *)&buf[2*NET_LONG_LEN] = htonl(xzoom);
    *(uint32_t *)&buf[3*NET_LONG_LEN] = htonl(yzoom);
    if (pkg_send(MSG_FBVIEW, (const char *)buf, 4*NET_LONG_LEN, PCP(ifp)) < 4*NET_LONG_LEN)
	return -2;
    if (pkg_waitfor (MSG_RETURN, (char *)buf, NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN)
	return -3;
    return ntohl(*(uint32_t *)buf);
}


static int
rem_getview(struct fb *ifp, int *xcenter, int *ycenter, int *xzoom, int *yzoom)
{
    unsigned char buf[5*NET_LONG_LEN+1];

    /* Send Command */
    if (pkg_send(MSG_FBGETVIEW, (char *)0, 0, PCP(ifp)) < 0)
	return -2;

    /* return code, xcenter, ycenter, xzoom, yzoom as longs */
    if (pkg_waitfor (MSG_RETURN, (char *)buf, sizeof(buf), PCP(ifp)) < 5*NET_LONG_LEN)
	return -3;
    *xcenter = ntohl(*(uint32_t *)&buf[1*NET_LONG_LEN]);
    *ycenter = ntohl(*(uint32_t *)&buf[2*NET_LONG_LEN]);
    *xzoom = ntohl(*(uint32_t *)&buf[3*NET_LONG_LEN]);
    *yzoom = ntohl(*(uint32_t *)&buf[4*NET_LONG_LEN]);
    if (ntohl(*(uint32_t *)&buf[0*NET_LONG_LEN]) != 0)
	return -4;		/* fail */
    return 0;			/* OK */
}


#define REM_CMAP_BYTES (256*3*2)

static int
rem_rmap(register struct fb *ifp, register ColorMap *cmap)
{
    register int i;
    unsigned char buf[NET_LONG_LEN+1];
    unsigned char cm[REM_CMAP_BYTES+4];

    if (pkg_send(MSG_FBRMAP, (const char *)0, 0, PCP(ifp)) < 0)
	return -2;
    if (pkg_waitfor (MSG_DATA, (char *)cm, REM_CMAP_BYTES, PCP(ifp)) < REM_CMAP_BYTES)
	return -3;
    for (i = 0; i < 256; i++) {
	cmap->cm_red[i] = ntohs(*(uint32_t *)(cm+2*(0+i)));
	cmap->cm_green[i] = ntohs(*(uint32_t *)(cm+2*(256+i)));
	cmap->cm_blue[i] = ntohs(*(uint16_t *)(cm+2*(512+i)));
    }
    if (pkg_waitfor (MSG_RETURN, (char *)buf, NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN)
	return -4;
    return ntohl(*(uint32_t *)&buf[0*NET_LONG_LEN]);
}


static int
rem_wmap(register struct fb *ifp, const ColorMap *cmap)
{
    register int i;
    unsigned char buf[NET_LONG_LEN+1];
    unsigned char cm[REM_CMAP_BYTES+4];

    if (cmap == COLORMAP_NULL) {
	if (pkg_send(MSG_FBWMAP, (const char *)0, 0, PCP(ifp)) < 0)
	    return -2;
    } else {
	for (i = 0; i < 256; i++) {
	    *(uint16_t *)(cm+2*(0+i)) = htons(cmap->cm_red[i]);
	    *(uint16_t *)(cm+2*(256+i)) = htons(cmap->cm_green[i]);
	    *(uint16_t *)(cm+2*(512+i)) = htons(cmap->cm_blue[i]);
	}
	if (pkg_send(MSG_FBWMAP, (const char *)cm, REM_CMAP_BYTES, PCP(ifp)) < REM_CMAP_BYTES)
	    return -3;
    }
    if (pkg_waitfor (MSG_RETURN, (char *)buf, NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN)
	return -4;
    return ntohl(*(uint32_t *)&buf[0*NET_LONG_LEN]);
}


/*
 * Poll tells the remote end to handle input events.  There is no need
 * to wait for a reply (FLUSH can be used for synchronization.  In
 * fact, we may not want to send polls at all....
 */
static int
rem_poll(struct fb *ifp)
{
    /* send a poll package to remote */
    if (pkg_send(MSG_FBPOLL, (char *)0, 0, PCP(ifp)) < 0)
	return -1;
    return 0;
}


static int
rem_flush(struct fb *ifp)
{
    unsigned char buf[NET_LONG_LEN+1];

    /* send a flush package to remote */
    if (pkg_send(MSG_FBFLUSH, (const char *)0, 0, PCP(ifp)) < 0)
	return -2;
    if (pkg_waitfor (MSG_RETURN, (char *)buf, NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN)
	return -3;
    return ntohl(*(uint32_t *)&buf[0*NET_LONG_LEN]);
}


static int
rem_help(struct fb *ifp)
{
    unsigned char buf[1*NET_LONG_LEN+1];

    fb_log("Remote Interface:\n");

    /* Send Command */
    *(uint32_t *)&buf[0*NET_LONG_LEN] = htonl(0L);
    if (pkg_send(MSG_FBHELP, (const char *)buf, 1*NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN)
	return -2;
    if (pkg_waitfor (MSG_RETURN, (char *)buf, NET_LONG_LEN, PCP(ifp)) < 1*NET_LONG_LEN)
	return -3;
    return ntohl(*(uint32_t *)&buf[0*NET_LONG_LEN]);
}


/*
 * This is where we come on asynchronous error or log messages.  We
 * are counting on the remote machine now to prefix his own name to
 * messages, so we don't touch them ourselves.
 */
static void
pkgerror(struct pkg_conn *UNUSED(pcpp), char *buf)
{
    fb_log("%s", buf);
    free(buf);
}


struct fb_impl remote_interface_impl = {
    0,
    FB_REMOTE_MAGIC,
    rem_open,
    rem_open_existing,
    rem_close_existing,
    rem_get_fbps,
    rem_put_fbps,
    rem_close,
    rem_clear,
    rem_read,
    rem_write,
    rem_rmap,
    rem_wmap,
    rem_view,
    rem_getview,
    rem_setcursor,
    rem_cursor,
    rem_getcursor,
    rem_readrect,
    rem_writerect,
    rem_bwreadrect,
    rem_bwwriterect,
    rem_configure_window,
    rem_refresh,
    rem_poll,
    rem_flush,
    rem_free,
    rem_help,
    "Remote Device Interface",	/* should be filled in */
    FB_XMAXSCREEN,		/* max width */
    FB_YMAXSCREEN,		/* max height */
    "host:[dev]",
    512,
    512,
    -1,				/* select fd */
    -1,
    1, 1,			/* zoom */
    256, 256,			/* window center */
    0, 0, 0,			/* cursor */
    PIXEL_NULL,
    PIXEL_NULL,
    PIXEL_NULL,
    -1,
    0,
    0L,
    0L,
    0,			/* debug */
    0,			/* refresh rate */
    NULL,
    NULL,
    0,
    NULL,
    {0}, /* u1 */
    {0}, /* u2 */
    {0}, /* u3 */
    {0}, /* u4 */
    {0}, /* u5 */
    {0}, /* u6 */
    0,   /* if_interactive */
    {{FB_EVENT_NONE, 0, 0, 0, 0, 0}}, /* if_equeue */
    0,   /* if_ehead */
    0    /* if_etail */
};

struct fb remote_interface = { &remote_interface_impl };

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
