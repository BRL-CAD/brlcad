/*                        F B S E R V . C
 * BRL-CAD
 *
 * Copyright (c) 1995-2026 United States Government as represented by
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
/** @file mged/fbserv.c
 *
 * This code was developed by modifying the stand-alone version of
 * fbserv to work within MGED.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "bio.h"
#include "bnetwork.h"
#include "bsocket.h"

#include "bu/env.h"
#include "bu/secure_random.h"
#include "bu/str.h"
#include "tcl.h"
#include "vmath.h"
#include "raytrace.h"

#include "./mged.h"
#include "./mged_dm.h"

/* Enable token verification for MGED's embedded fbserv */
#define FBSERV_AUTH_IMPL
#include "../fbserv/auth.h"

#define NET_LONG_LEN 4 /* # bytes to network long */

// FIXME: Global
extern struct pkg_switch pkg_switch[];
static int mged_conn_idx(struct pkg_conn *pcp);

/*
 * Communication error.  An error occurred on the PKG link.
 */
static void
communications_error(const char *str)
{
    bu_log("%s", str);
}


static void
fbserv_setup_socket(int fd)
{
    int on = 1;

#if defined(SO_KEEPALIVE)
    if (setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, (char *)&on, sizeof(on)) < 0) {
	perror("setsockopt (SO_KEEPALIVE)");
    }
#endif
#if defined(SO_RCVBUF)
    /* try to set our buffers up larger */
    {
	int m = -1, n = -1;
	int val;
	int size;

	for (size = 256; size > 16; size /= 2) {
	    val = size * 1024;
	    m = setsockopt(fd, SOL_SOCKET, SO_RCVBUF,
		    (char *)&val, sizeof(val));
	    val = size * 1024;
	    n = setsockopt(fd, SOL_SOCKET, SO_SNDBUF,
		    (char *)&val, sizeof(val));
	    if (m >= 0 && n >= 0) break;
	}

	if (m < 0 || n < 0)
	    perror("setsockopt");
    }
#endif
}


static void
fbserv_drop_client(int sub)
{
    struct mged_state *s = MGED_STATE;
    if (clients[sub].c_pkg != PKC_NULL) {
	pkg_close(clients[sub].c_pkg);
	Tcl_DeleteChannelHandler(clients[sub].c_chan,
		clients[sub].c_handler,
		(ClientData)(size_t)clients[sub].c_fd);

	if (dm_interp(DMP) != NULL) {
	    Tcl_Close((Tcl_Interp *)dm_interp(DMP), clients[sub].c_chan);
	}
	clients[sub].c_chan = NULL;
	clients[sub].c_pkg = PKC_NULL;
	clients[sub].c_fd = 0;
	clients[sub].c_auth_ok = 0;
	clients[sub].c_pending_drop = 0;
    }
}

/*
 * Process arrivals from existing clients.
 */
static void
fbserv_existing_client_handler(ClientData clientData, int UNUSED(mask))
{
    struct mged_state *s = MGED_STATE;
    int i;

    /* NOTE: assumes fd's will be small */
    int fd = (uint16_t)((long)(uintptr_t)clientData & 0xFFFF);

    int npp;			/* number of processed packages */
    struct mged_dm *dlp = MGED_DM_NULL;
    struct mged_dm *scdlp;  /* save current dm_list pointer */

    for (size_t di = 0; di < BU_PTBL_LEN(&active_dm_set); di++) {
	struct mged_dm *m_dmp = (struct mged_dm *)BU_PTBL_GET(&active_dm_set, di);
	for (i = MAX_CLIENTS-1; i >= 0; i--)
	    if (fd == m_dmp->dm_clients[i].c_fd) {
		dlp = m_dmp;
		goto found;
	    }
    }

    return;

found:
    /* save */
    scdlp = s->mged_curr_dm;

    set_curr_dm(MGED_STATE, dlp);
    for (i = MAX_CLIENTS-1; i >= 0; i--) {
	if (clients[i].c_fd == 0)
	    continue;

	if ((npp = pkg_process(clients[i].c_pkg)) < 0) {
	    bu_log("pkg_process error encountered (1)\n");
	    fbserv_drop_client(i);
	    continue;
	}

	/* Act on any deferred drop requested by a handler (e.g. token mismatch).
	 * We must not call pkg_close() from inside pkg_process's dispatch loop. */
	if (clients[i].c_pending_drop) {
	    fbserv_drop_client(i);
	    continue;
	}

	if (npp > 0) {
	    DMP_dirty = 1;
	    dm_set_dirty(DMP, 1);
	}

	if (clients[i].c_fd != fd)
	    continue;

	if (pkg_suckin(clients[i].c_pkg) <= 0) {
	    /* Probably EOF */
	    fbserv_drop_client(i);

	    continue;
	}

	if ((npp = pkg_process(clients[i].c_pkg)) < 0) {
	    bu_log("pkg_process error encountered (2)\n");
	    fbserv_drop_client(i);
	    continue;
	}

	/* Deferred drop from second-pass handler */
	if (clients[i].c_pending_drop) {
	    fbserv_drop_client(i);
	    continue;
	}

	if (npp > 0) {
	    DMP_dirty = 1;
	    dm_set_dirty(DMP, 1);
	}
    }

    /* restore */
    set_curr_dm(MGED_STATE, scdlp);
}


static struct pkg_conn *
fbserv_makeconn(int fd, const struct pkg_switch *switchp)
{
    struct pkg_conn *pc = pkg_borrow_socket(fd, switchp, communications_error);
    if (pc == PKC_ERROR) {
	communications_error("fbserv_makeconn: pkg_borrow_socket failure\n");
    }
    return pc;
}

static void
fbserv_new_client(struct pkg_conn *pcp, Tcl_Channel chan)
{
    struct mged_state *s = MGED_STATE;
    int i;

    if (pcp == PKC_ERROR)
	return;

    for (i = MAX_CLIENTS-1; i >= 0; i--) {
	if (clients[i].c_fd != 0)
	    continue;

	/* Found an available slot */
	clients[i].c_pkg = pcp;
	clients[i].c_fd = pkg_get_read_fd(pcp);
	clients[i].c_auth_ok = 0;
	clients[i].c_pending_drop = 0;
	fbserv_setup_socket(pkg_get_read_fd(pcp));

	clients[i].c_chan = chan;
	clients[i].c_handler = fbserv_existing_client_handler;
	Tcl_CreateChannelHandler(clients[i].c_chan, TCL_READABLE, clients[i].c_handler, (ClientData)(size_t)clients[i].c_fd);
	return;
    }

    bu_log("fbserv_new_client: too many clients\n");
    pkg_close(pcp);
}

/*
 * Accept any new client connections.  Callback signature matches
 * Tcl_TcpServerAcceptProc as required by Tcl_OpenTcpServer.
 */
static void
fbserv_new_client_handler(ClientData clientData,
	Tcl_Channel chan,
	char *UNUSED(host),
	int UNUSED(port))
{
    struct mged_state *s = MGED_STATE;
    struct mged_dm *scdlp;  /* save current dm_list pointer */

    /* clientData is the mged_dm pointer passed to Tcl_OpenTcpServer */
    struct mged_dm *dlp = (struct mged_dm *)clientData;
    if (dlp == NULL)
	return;

    /* save */
    scdlp = s->mged_curr_dm;

    set_curr_dm(MGED_STATE, dlp);

    /* Extract the native OS handle from the connected channel and wrap it
     * in a pkg_conn so the rest of the fbserv machinery can use it. */
    uintptr_t fd;
    if (Tcl_GetChannelHandle(chan, TCL_READABLE, (ClientData *)&fd) == TCL_OK)
	fbserv_new_client(fbserv_makeconn((int)fd, pkg_switch), chan);

    /* restore */
    set_curr_dm(MGED_STATE, scdlp);
}

/** Return non-zero if Tcl opened an IPv4 listener in @p channel. */
static int
fbserv_has_ipv4_listener(Tcl_Channel channel)
{
    Tcl_DString socket_names;
    const char **values = NULL;
    int value_count = 0;
    int have_ipv4 = 0;
    enum { SOCKET_NAME_FIELD_COUNT = 3 };

    Tcl_DStringInit(&socket_names);
    if (Tcl_GetChannelOption(NULL, channel, "-sockname", &socket_names) != TCL_OK)
	goto done;
    if (Tcl_SplitList(NULL, Tcl_DStringValue(&socket_names), &value_count, &values) != TCL_OK)
	goto done;

    /* Tcl reports address, host name, and port for each listening socket.
     * The first value is numeric, so IPv6 addresses contain a colon. */
    for (int i = 0; i + SOCKET_NAME_FIELD_COUNT <= value_count;
	 i += SOCKET_NAME_FIELD_COUNT) {
	if (strchr(values[i], ':') == NULL) {
	    have_ipv4 = 1;
	    break;
	}
    }

done:
    if (values)
	Tcl_Free((char *)values);
    Tcl_DStringFree(&socket_names);
    return have_ipv4;
}


/** Select the framebuffer authentication token inherited by child tools. */
void
mged_fbserv_set_active_session(struct mged_dm *display_manager)
{
    const char *token = "";

    if (display_manager && display_manager->dm_netchan &&
	display_manager->dm_session_token[0] != '\0')
	token = display_manager->dm_session_token;

    if (bu_setenv(FBSERV_AUTH_TOKEN_ENVVAR, token, 1) != 0)
	bu_log("MGED: unable to update the active framebuffer session token\n");
}


static void
fbserv_clear_session(struct mged_dm *display_manager)
{
    display_manager->dm_session_token[0] = '\0';
    display_manager->dm_require_auth = 0;
    mged_fbserv_set_active_session(display_manager);
}


void
fbserv_set_port(const struct bu_structparse *UNUSED(sp), const char *UNUSED(c1), void *UNUSED(v1), const char *UNUSED(c2), void *UNUSED(v2))
{
    struct mged_state *s = MGED_STATE;
    int i;
    int save_port;

#define MAX_PORT_TRIES 100

    /* Check to see if previously active --- if so then deactivate */
    if (s->mged_curr_dm->dm_netchan != NULL) {
	/* first drop all clients */
	for (i = 0; i < MAX_CLIENTS; ++i)
	    fbserv_drop_client(i);

	/* Close the server channel; this unregisters the accept callback and
	 * closes the underlying listen socket. */
	if (dm_interp(DMP) != NULL)
	    Tcl_Close((Tcl_Interp *)dm_interp(DMP), s->mged_curr_dm->dm_netchan);

	s->mged_curr_dm->dm_netchan = NULL;
	s->mged_curr_dm->dm_netfd = -1;
	fbserv_clear_session(s->mged_curr_dm);
    }

    if (!mged_variables->mv_listen)
	return;

    if (!mged_variables->mv_fb) {
	mged_variables->mv_listen = 0;
	return;
    }

    /* Token-capable BRL-CAD clients present this display manager's
     * token.  Tokenless clients remain accepted for compatibility with the
     * public "listen for clients" feature and older framebuffer tools. */
    if (bu_secure_random_hex(s->mged_curr_dm->dm_session_token,
	    sizeof(s->mged_curr_dm->dm_session_token)) != BRLCAD_OK) {
	bu_log("Unable to generate a secure framebuffer session token\n");
	mged_variables->mv_listen = 0;
	return;
    }
    s->mged_curr_dm->dm_require_auth = 0;
    mged_fbserv_set_active_session(s->mged_curr_dm);

    save_port = mged_variables->mv_port;

    /* Compute the actual port number to try first */
    int port;
    if (mged_variables->mv_port < 0)
	port = 5559;
    else if (mged_variables->mv_port < 1024)
	port = mged_variables->mv_port + 5559;
    else
	port = mged_variables->mv_port;

    /* Try a reasonable number of times to hang a listen.
     * Tcl_OpenTcpServer is fully cross-platform and replaces the previous
     * POSIX-only pkg_permserver + Tcl_CreateFileHandler approach. */
    for (i = 0; i < MAX_PORT_TRIES; ++i) {
	s->mged_curr_dm->dm_netchan = NULL;
	if (dm_interp(DMP) != NULL) {
	    /* NULL host means listen on all interfaces (INADDR_ANY) */
	    s->mged_curr_dm->dm_netchan = Tcl_OpenTcpServer(
		    (Tcl_Interp *)dm_interp(DMP), port, NULL,
		    fbserv_new_client_handler, (ClientData)s->mged_curr_dm);
	}

	/* Tcl considers the operation successful when any resolved address
	 * binds.  If another process owns the IPv4 port it may return an
	 * IPv6-only listener, although framebuffer clients using a numeric
	 * port connect over IPv4.  Reject that partial bind and keep looking. */
	if (s->mged_curr_dm->dm_netchan &&
	    !fbserv_has_ipv4_listener(s->mged_curr_dm->dm_netchan)) {
	    Tcl_Close((Tcl_Interp *)dm_interp(DMP), s->mged_curr_dm->dm_netchan);
	    s->mged_curr_dm->dm_netchan = NULL;
	}
	if (s->mged_curr_dm->dm_netchan == NULL)
	    ++port;
	else
	    break;
    }

    if (s->mged_curr_dm->dm_netchan == NULL) {
	mged_variables->mv_port = save_port;
	mged_variables->mv_listen = 0;
	fbserv_clear_session(s->mged_curr_dm);
	bu_log("fbserv_set_port: failed to hang a listen on ports %d - %d\n",
		save_port, save_port + MAX_PORT_TRIES - 1);
    } else {
	mged_variables->mv_port = port;
	/* Stash the underlying fd for diagnostics; not used for I/O. */
	{
	    uintptr_t fd = 0;
	    Tcl_GetChannelHandle(s->mged_curr_dm->dm_netchan, TCL_READABLE, (ClientData *)&fd);
	    s->mged_curr_dm->dm_netfd = (int)fd;
	}
    }
}

/*
 * This is where we go for message types we don't understand.
 */
void
fb_server_fb_unknown(struct pkg_conn *pcp, char *buf)
{
    if (buf == NULL) {
	bu_log("fb_server_fb_unknown: null buffer\n");
	return;
    }

    bu_log("fbserv: unable to handle message type %d\n", pcp->pkc_type);
    (void)free(buf);
}


static void
fb_server_fb_tls(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    const char unsupported = 0;
    int idx = mged_conn_idx(pcp);

    (void)pkg_send(MSG_FBTLS, &unsupported, 1, pcp);
    if (idx >= 0)
	clients[idx].c_pending_drop = 1;
    if (buf) (void)free(buf);
}


/******** Here's where the hooks lead *********/

/**
 * Find the dm_clients[] slot index for the given pkg_conn.
 * Returns -1 if not found.
 */
static int
mged_conn_idx(struct pkg_conn *pcp)
{
    struct mged_state *s = MGED_STATE;
    int i;
    for (i = MAX_CLIENTS - 1; i >= 0; i--) {
	if (clients[i].c_pkg == pcp)
	    return i;
    }
    return -1;
}


/**
 * Guard for mged data-op handlers: check auth + non-NULL fbp.
 * Returns 0 on success.  On failure sends a -1 reply, schedules a
 * deferred drop, frees buf, and returns -1.
 */
static int
mged_data_guard(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    char erbuf[NET_LONG_LEN+1];

    if (pcp == PKC_NULL) {
	if (buf) (void)free(buf);
	return -1;
    }

    if (s->mged_curr_dm->dm_require_auth) {
	int idx = mged_conn_idx(pcp);
	if (idx < 0 || !clients[idx].c_auth_ok) {
	    bu_log("mged fbserv: unauthenticated data request rejected\n");
	    (void)pkg_plong(erbuf, -1);
	    pkg_send(MSG_RETURN, erbuf, NET_LONG_LEN, pcp);
	    if (idx >= 0)
		clients[idx].c_pending_drop = 1;
	    if (buf) (void)free(buf);
	    return -1;
	}
    }

    if (fbp == FB_NULL) {
	bu_log("mged fbserv: data request with null framebuffer\n");
	(void)pkg_plong(erbuf, -1);
	pkg_send(MSG_RETURN, erbuf, NET_LONG_LEN, pcp);
	if (buf) (void)free(buf);
	return -1;
    }

    return 0;
}


/**
 * MSG_FBAUTH — session token authentication for MGED's embedded fbserv.
 *
 * Client sends a FBSERV_AUTH_TOKEN_LEN-byte hex string.  If it matches
 * dm_session_token the connection is marked authenticated.
 */
static void
fb_server_fb_auth(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    char provided[FBSERV_AUTH_TOKEN_LEN + 1] = {0};
    int idx;
    const char *expected;

    if (pcp == PKC_NULL) {
	if (buf) (void)free(buf);
	return;
    }

    idx = mged_conn_idx(pcp);
    expected = s->mged_curr_dm->dm_session_token;

    if (!expected || expected[0] == '\0') {
	/* No token configured; mark connection as authenticated */
	if (idx >= 0)
	    clients[idx].c_auth_ok = 1;
	if (buf) (void)free(buf);
	return;
    }

    if (buf && pcp->pkc_len >= FBSERV_AUTH_TOKEN_LEN)
	bu_strlcpy(provided, buf, sizeof(provided));

    if (fbserv_verify_token(provided, expected)) {
	if (idx >= 0)
	    clients[idx].c_auth_ok = 1;
    } else {
	bu_log("mged fbserv: MSG_FBAUTH token mismatch — dropping client\n");
	/* Use deferred drop: pkg_process still holds a reference to pcp.
	 * Freeing it here causes a use-after-free in pkg_process's loop. */
	if (idx >= 0)
	    clients[idx].c_pending_drop = 1;
    }

    if (buf) (void)free(buf);
}


static void
fb_server_fb_open(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    char rbuf[5*NET_LONG_LEN+1] = {0};
    int want;

    if (buf == NULL) {
	bu_log("fb_server_fb_open: null buffer\n");
	return;
    }

    /* Auth check: if dm_require_auth is set, reject unauthenticated clients */
    if (s->mged_curr_dm->dm_require_auth) {
	int idx = mged_conn_idx(pcp);
	if (idx < 0 || !clients[idx].c_auth_ok) {
	    bu_log("mged fbserv: unauthenticated MSG_FBOPEN rejected (strict mode)\n");
	    (void)pkg_plong(&rbuf[0*NET_LONG_LEN], -1);
	    (void)pkg_plong(&rbuf[1*NET_LONG_LEN], 0);
	    (void)pkg_plong(&rbuf[2*NET_LONG_LEN], 0);
	    (void)pkg_plong(&rbuf[3*NET_LONG_LEN], 0);
	    (void)pkg_plong(&rbuf[4*NET_LONG_LEN], 0);
	    pkg_send(MSG_RETURN, rbuf, 5*NET_LONG_LEN, pcp);
	    /* Deferred drop: pkg_process still holds pcp; close after it returns */
	    if (idx >= 0)
		clients[idx].c_pending_drop = 1;
	    (void)free(buf);
	    return;
	}
    }

    /* Don't really open a new framebuffer --- use existing one */
    (void)pkg_plong(&rbuf[0*NET_LONG_LEN], 0);	/* ret */
    (void)pkg_plong(&rbuf[1*NET_LONG_LEN], fb_get_max_width(fbp));
    (void)pkg_plong(&rbuf[2*NET_LONG_LEN], fb_get_max_height(fbp));
    (void)pkg_plong(&rbuf[3*NET_LONG_LEN], fb_getwidth(fbp));
    (void)pkg_plong(&rbuf[4*NET_LONG_LEN], fb_getheight(fbp));

    want = 5*NET_LONG_LEN;
    if (pkg_send(MSG_RETURN, rbuf, want, pcp) != want)
	communications_error("pkg_send fb_open reply\n");

    (void)free(buf);
}


static void
fb_server_fb_close(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    char rbuf[NET_LONG_LEN+1] = {0};

    if (mged_data_guard(pcp, buf) < 0) return;
    /*
     * We are playing FB server so we don't really close the frame
     * buffer.  We should flush output however.
     */
    (void)fb_flush(fbp);
    (void)pkg_plong(&rbuf[0], 0);		/* return success */

    /* Don't check for errors, SGI linger mode or other events may
     * have already closed down all the file descriptors.  If
     * communication has broken, other end will know we are gone.
     */
    (void)pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_free(struct pkg_conn *pcp, char *buf)
{
    char rbuf[NET_LONG_LEN+1] = {0};

    if (mged_data_guard(pcp, buf) < 0) return;
    /* Don't really free framebuffer */
    if (pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp) != NET_LONG_LEN)
	communications_error("pkg_send fb_free reply\n");

    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_clear(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    RGBpixel bg;
    char rbuf[NET_LONG_LEN+1] = {0};

    if (buf == NULL) {
	bu_log("fb_server_fb_window: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    bg[RED] = buf[0];
    bg[GRN] = buf[1];
    bg[BLU] = buf[2];

    (void)pkg_plong(rbuf, fb_clear(fbp, bg));
    pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);

    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_read(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int x, y;
    size_t num;
    int ret;
    static unsigned char *scanbuf = NULL;
    static size_t buflen = 0;

    if (buf == NULL) {
	bu_log("fb_server_fb_readrect: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    x = pkg_glong(&buf[0*NET_LONG_LEN]);
    y = pkg_glong(&buf[1*NET_LONG_LEN]);
    num = (size_t)pkg_glong(&buf[2*NET_LONG_LEN]);

    if (num*sizeof(RGBpixel) > buflen) {
	if (scanbuf != NULL)
	    free((char *)scanbuf);
	buflen = num*sizeof(RGBpixel);
	if (buflen < 1024*sizeof(RGBpixel))
	    buflen = 1024*sizeof(RGBpixel);
	if ((scanbuf = (unsigned char *)malloc(buflen)) == NULL) {
	    fb_log("fb_read: malloc failed!");
	    if (buf)
		(void)free(buf);
	    buflen = 0;
	    return;
	}
    }

    ret = fb_read(fbp, x, y, scanbuf, num);
    if (ret < 0) ret = 0;		/* map error indications */
    /* sending a 0-length package indicates error */
    pkg_send(MSG_RETURN, (char *)scanbuf, ret*sizeof(RGBpixel), pcp);
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_write(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int x, y, num;
    char rbuf[NET_LONG_LEN+1] = {0};
    int ret;
    int type;

    if (buf == NULL) {
	bu_log("fb_server_fb_readrect: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    x = pkg_glong(&buf[0*NET_LONG_LEN]);
    y = pkg_glong(&buf[1*NET_LONG_LEN]);
    num = pkg_glong(&buf[2*NET_LONG_LEN]);
    type = pcp->pkc_type;
    ret = fb_write(fbp, x, y, (unsigned char *)&buf[3*NET_LONG_LEN], num);

    if (type < MSG_NORETURN) {
	(void)pkg_plong(&rbuf[0*NET_LONG_LEN], ret);
	pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    }
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_readrect(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int xmin, ymin;
    int width, height;
    size_t num;
    int ret;
    static unsigned char *scanbuf = NULL;
    static size_t buflen = 0;

    if (buf == NULL) {
	bu_log("fb_server_fb_readrect: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    xmin = pkg_glong(&buf[0*NET_LONG_LEN]);
    ymin = pkg_glong(&buf[1*NET_LONG_LEN]);
    width = pkg_glong(&buf[2*NET_LONG_LEN]);
    height = pkg_glong(&buf[3*NET_LONG_LEN]);
    num = width * height;

    if (num*sizeof(RGBpixel) > buflen) {
	if (scanbuf != NULL)
	    free((char *)scanbuf);
	buflen = num*sizeof(RGBpixel);
	if (buflen < 1024*sizeof(RGBpixel))
	    buflen = 1024*sizeof(RGBpixel);
	if ((scanbuf = (unsigned char *)malloc(buflen)) == NULL) {
	    fb_log("fb_read: malloc failed!");
	    if (buf)
		(void)free(buf);
	    buflen = 0;
	    return;
	}
    }

    ret = fb_readrect(fbp, xmin, ymin, width, height, scanbuf);
    if (ret < 0) ret = 0;		/* map error indications */
    /* sending a 0-length package indicates error */
    pkg_send(MSG_RETURN, (char *)scanbuf, ret*sizeof(RGBpixel), pcp);
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_writerect(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int x, y;
    int width, height;
    char rbuf[NET_LONG_LEN+1] = {0};
    int ret;
    int type;

    if (buf == NULL) {
	bu_log("fb_server_fb_readrect: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    x = pkg_glong(&buf[0*NET_LONG_LEN]);
    y = pkg_glong(&buf[1*NET_LONG_LEN]);
    width = pkg_glong(&buf[2*NET_LONG_LEN]);
    height = pkg_glong(&buf[3*NET_LONG_LEN]);

    type = pcp->pkc_type;
    ret = fb_writerect(fbp, x, y, width, height,
	    (unsigned char *)&buf[4*NET_LONG_LEN]);

    if (type < MSG_NORETURN) {
	(void)pkg_plong(&rbuf[0*NET_LONG_LEN], ret);
	pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    }
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_bwreadrect(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int xmin, ymin;
    int width, height;
    int num;
    int ret;
    static unsigned char *scanbuf = NULL;
    static int buflen = 0;

    if (buf == NULL) {
	bu_log("fb_server_fb_bwreadrect: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;
    xmin = pkg_glong(&buf[0*NET_LONG_LEN]);
    ymin = pkg_glong(&buf[1*NET_LONG_LEN]);
    width = pkg_glong(&buf[2*NET_LONG_LEN]);
    height = pkg_glong(&buf[3*NET_LONG_LEN]);
    num = width * height;

    if (num > buflen) {
	if (scanbuf != NULL)
	    free((char *)scanbuf);
	buflen = num;
	if (buflen < 1024)
	    buflen = 1024;
	if ((scanbuf = (unsigned char *)malloc(buflen)) == NULL) {
	    fb_log("fb_server_fb_bwreadrect: malloc failed!");
	    (void)free(buf);
	    buflen = 0;
	    return;
	}
    }

    ret = fb_bwreadrect(fbp, xmin, ymin, width, height, scanbuf);
    if (ret < 0) ret = 0;		/* map error indications */
    /* sending a 0-length package indicates error */
    pkg_send(MSG_RETURN, (char *)scanbuf, ret, pcp);
    (void)free(buf);
}


/*
 * A whole rectangle of monochrome pixels at once, probably large.
 */
static void
fb_server_fb_bwwriterect(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int x, y;
    int width, height;
    char rbuf[NET_LONG_LEN+1] = {0};
    int ret;
    int type;

    if (buf == NULL) {
	bu_log("rfbbwwriterect: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;
    x = pkg_glong(&buf[0*NET_LONG_LEN]);
    y = pkg_glong(&buf[1*NET_LONG_LEN]);
    width = pkg_glong(&buf[2*NET_LONG_LEN]);
    height = pkg_glong(&buf[3*NET_LONG_LEN]);

    type = pcp->pkc_type;
    ret = fb_writerect(fbp, x, y, width, height,
	    (unsigned char *)&buf[4*NET_LONG_LEN]);

    if (type < MSG_NORETURN) {
	(void)pkg_plong(&rbuf[0*NET_LONG_LEN], ret);
	pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    }
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_cursor(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int mode, x, y;
    char rbuf[NET_LONG_LEN+1] = {0};

    if (buf == NULL) {
	bu_log("fb_server_fb_window: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    mode = pkg_glong(&buf[0*NET_LONG_LEN]);
    x = pkg_glong(&buf[1*NET_LONG_LEN]);
    y = pkg_glong(&buf[2*NET_LONG_LEN]);

    (void)pkg_plong(&rbuf[0], fb_cursor(fbp, mode, x, y));
    pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_getcursor(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int ret;
    int mode, x, y;
    char rbuf[4*NET_LONG_LEN+1];

    if (mged_data_guard(pcp, buf) < 0) return;
    ret = fb_getcursor(fbp, &mode, &x, &y);
    (void)pkg_plong(&rbuf[0*NET_LONG_LEN], ret);
    (void)pkg_plong(&rbuf[1*NET_LONG_LEN], mode);
    (void)pkg_plong(&rbuf[2*NET_LONG_LEN], x);
    (void)pkg_plong(&rbuf[3*NET_LONG_LEN], y);
    pkg_send(MSG_RETURN, rbuf, 4*NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_setcursor(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    char rbuf[NET_LONG_LEN+1] = {0};
    int ret;
    int xbits, ybits;
    int xorig, yorig;

    if (buf == NULL) {
	bu_log("fb_server_fb_readrect: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    xbits = pkg_glong(&buf[0*NET_LONG_LEN]);
    ybits = pkg_glong(&buf[1*NET_LONG_LEN]);
    xorig = pkg_glong(&buf[2*NET_LONG_LEN]);
    yorig = pkg_glong(&buf[3*NET_LONG_LEN]);

    ret = fb_setcursor(fbp, (unsigned char *)&buf[4*NET_LONG_LEN],
	    xbits, ybits, xorig, yorig);

    if (pcp->pkc_type < MSG_NORETURN) {
	(void)pkg_plong(&rbuf[0*NET_LONG_LEN], ret);
	pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    }
    if (buf)
	(void)free(buf);
}


/*
 * An OLD interface.  Retained so old clients can still be served.
 */
static void
fb_server_fb_scursor(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int mode, x, y;
    char rbuf[NET_LONG_LEN+1] = {0};

    if (buf == NULL) {
	bu_log("fb_server_fb_open: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    mode = pkg_glong(&buf[0*NET_LONG_LEN]);
    x = pkg_glong(&buf[1*NET_LONG_LEN]);
    y = pkg_glong(&buf[2*NET_LONG_LEN]);

    (void)pkg_plong(&rbuf[0], fb_scursor(fbp, mode, x, y));
    pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    (void)free(buf);
}


/*
 * An OLD interface.  Retained so old clients can still be served.
 */
static void
fb_server_fb_window(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int x, y;
    char rbuf[NET_LONG_LEN+1] = {0};

    if (buf == NULL) {
	bu_log("fb_server_fb_window: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    x = pkg_glong(&buf[0*NET_LONG_LEN]);
    y = pkg_glong(&buf[1*NET_LONG_LEN]);

    (void)pkg_plong(&rbuf[0], fb_window(fbp, x, y));
    pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}


/*
 * An OLD interface.  Retained so old clients can still be served.
 */
static void
fb_server_fb_zoom(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int x, y;
    char rbuf[NET_LONG_LEN+1] = {0};

    if (buf == NULL) {
	bu_log("fb_server_fb_readrect: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    x = pkg_glong(&buf[0*NET_LONG_LEN]);
    y = pkg_glong(&buf[1*NET_LONG_LEN]);

    (void)pkg_plong(&rbuf[0], fb_zoom(fbp, x, y));
    pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_view(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int ret;
    int xcenter, ycenter, xzoom, yzoom;
    char rbuf[NET_LONG_LEN+1] = {0};

    if (buf == NULL) {
	bu_log("fb_server_fb_readrect: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    xcenter = pkg_glong(&buf[0*NET_LONG_LEN]);
    ycenter = pkg_glong(&buf[1*NET_LONG_LEN]);
    xzoom = pkg_glong(&buf[2*NET_LONG_LEN]);
    yzoom = pkg_glong(&buf[3*NET_LONG_LEN]);

    ret = fb_view(fbp, xcenter, ycenter, xzoom, yzoom);
    (void)pkg_plong(&rbuf[0], ret);
    pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_getview(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int ret;
    int xcenter, ycenter, xzoom, yzoom;
    char rbuf[5*NET_LONG_LEN+1];

    if (mged_data_guard(pcp, buf) < 0) return;
    ret = fb_getview(fbp, &xcenter, &ycenter, &xzoom, &yzoom);
    (void)pkg_plong(&rbuf[0*NET_LONG_LEN], ret);
    (void)pkg_plong(&rbuf[1*NET_LONG_LEN], xcenter);
    (void)pkg_plong(&rbuf[2*NET_LONG_LEN], ycenter);
    (void)pkg_plong(&rbuf[3*NET_LONG_LEN], xzoom);
    (void)pkg_plong(&rbuf[4*NET_LONG_LEN], yzoom);
    pkg_send(MSG_RETURN, rbuf, 5*NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_rmap(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int i;
    char rbuf[NET_LONG_LEN+1] = {0};
    ColorMap map;
    unsigned char cm[256*2*3];

    if (mged_data_guard(pcp, buf) < 0) return;
    (void)pkg_plong(&rbuf[0*NET_LONG_LEN], fb_rmap(fbp, &map));
    for (i = 0; i < 256; i++) {
	(void)pkg_pshort((char *)(cm+2*(0+i)), map.cm_red[i]);
	(void)pkg_pshort((char *)(cm+2*(256+i)), map.cm_green[i]);
	(void)pkg_pshort((char *)(cm+2*(512+i)), map.cm_blue[i]);
    }
    pkg_send(MSG_DATA, (char *)cm, sizeof(cm), pcp);
    pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}


/*
 * Accept a color map sent by the client, and write it to the
 * framebuffer.  Network format is to send each entry as a network
 * (IBM) order 2-byte short, 256 red shorts, followed by 256 green and
 * 256 blue, for a total of 3*256*2 bytes.
 */
static void
fb_server_fb_wmap(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int i;
    char rbuf[NET_LONG_LEN+1] = {0};
    long ret;
    ColorMap map;

    if (buf == NULL) {
	bu_log("fb_server_fb_wmap: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    if (pcp->pkc_len == 0)
	ret = fb_wmap(fbp, COLORMAP_NULL);
    else {
	for (i = 0; i < 256; i++) {
	    map.cm_red[i] = pkg_gshort(buf+2*(0+i));
	    map.cm_green[i] = pkg_gshort(buf+2*(256+i));
	    map.cm_blue[i] = pkg_gshort(buf+2*(512+i));
	}
	ret = fb_wmap(fbp, &map);
    }
    (void)pkg_plong(&rbuf[0], ret);
    pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_flush(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    int ret;
    char rbuf[NET_LONG_LEN+1] = {0};

    if (mged_data_guard(pcp, buf) < 0) return;
    ret = fb_flush(fbp);

    if (pcp->pkc_type < MSG_NORETURN) {
	(void)pkg_plong(rbuf, ret);
	pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    }

    if (buf)
	(void)free(buf);
}


static void
fb_server_fb_poll(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    if (mged_data_guard(pcp, buf) < 0) return;
    (void)fb_poll(fbp);
    if (buf) (void)free(buf);
}


/*
 * At one time at least we couldn't send a zero length PKG message
 * back and forth, so we receive a dummy long here.
 */
static void
fb_server_fb_help(struct pkg_conn *pcp, char *buf)
{
    struct mged_state *s = MGED_STATE;
    long ret;
    char rbuf[NET_LONG_LEN+1] = {0};

    if (buf == NULL) {
	bu_log("fb_server_fb_window: null buffer\n");
	return;
    }
    if (mged_data_guard(pcp, buf) < 0) return;

    (void)pkg_glong(&buf[0*NET_LONG_LEN]);

    ret = fb_help(fbp);
    (void)pkg_plong(&rbuf[0], ret);
    pkg_send(MSG_RETURN, rbuf, NET_LONG_LEN, pcp);
    if (buf)
	(void)free(buf);
}

struct pkg_switch pkg_switch[] = {
    { MSG_FBTLS,                        fb_server_fb_tls,         "TLS Capability", NULL },
    { MSG_FBAUTH,                       fb_server_fb_auth,        "Session Authentication", NULL },
    { MSG_FBOPEN,                       fb_server_fb_open,        "Open Framebuffer", NULL },
    { MSG_FBCLOSE,                      fb_server_fb_close,       "Close Framebuffer", NULL },
    { MSG_FBCLEAR,                      fb_server_fb_clear,       "Clear Framebuffer", NULL },
    { MSG_FBREAD,                       fb_server_fb_read,        "Read Pixels", NULL },
    { MSG_FBWRITE,                      fb_server_fb_write,       "Write Pixels", NULL },
    { MSG_FBWRITE + MSG_NORETURN,       fb_server_fb_write,       "Asynch write", NULL },
    { MSG_FBCURSOR,                     fb_server_fb_cursor,      "Cursor", NULL },
    { MSG_FBGETCURSOR,                  fb_server_fb_getcursor,   "Get Cursor", NULL },      /*NEW*/
    { MSG_FBSCURSOR,                    fb_server_fb_scursor,     "Screen Cursor", NULL }, /*OLD*/
    { MSG_FBWINDOW,                     fb_server_fb_window,      "Window", NULL },          /*OLD*/
    { MSG_FBZOOM,                       fb_server_fb_zoom,        "Zoom", NULL },    /*OLD*/
    { MSG_FBVIEW,                       fb_server_fb_view,        "View", NULL },    /*NEW*/
    { MSG_FBGETVIEW,                    fb_server_fb_getview,     "Get View", NULL },        /*NEW*/
    { MSG_FBRMAP,                       fb_server_fb_rmap,        "R Map", NULL },
    { MSG_FBWMAP,                       fb_server_fb_wmap,        "W Map", NULL },
    { MSG_FBHELP,                       fb_server_fb_help,        "Help Request", NULL },
    { MSG_ERROR,                        fb_server_fb_unknown,     "Error Message", NULL },
    { MSG_CLOSE,                        fb_server_fb_unknown,     "Close Connection", NULL },
    { MSG_FBREADRECT,                   fb_server_fb_readrect,    "Read Rectangle", NULL },
    { MSG_FBWRITERECT,                  fb_server_fb_writerect,   "Write Rectangle", NULL },
    { MSG_FBWRITERECT + MSG_NORETURN,   fb_server_fb_writerect,   "Write Rectangle", NULL },
    { MSG_FBBWREADRECT,                 fb_server_fb_bwreadrect,  "Read BW Rectangle", NULL },
    { MSG_FBBWWRITERECT,                fb_server_fb_bwwriterect, "Write BW Rectangle", NULL },
    { MSG_FBBWWRITERECT + MSG_NORETURN, fb_server_fb_bwwriterect, "Write BW Rectangle", NULL },
    { MSG_FBFLUSH,                      fb_server_fb_flush,       "Flush Output", NULL },
    { MSG_FBFLUSH + MSG_NORETURN,       fb_server_fb_flush,       "Flush Output", NULL },
    { MSG_FBFREE,                       fb_server_fb_free,        "Free Resources", NULL },
    { MSG_FBPOLL,                       fb_server_fb_poll,        "Handle Events", NULL },
    { MSG_FBSETCURSOR,                  fb_server_fb_setcursor,   "Set Cursor Shape", NULL },
    { MSG_FBSETCURSOR + MSG_NORETURN,   fb_server_fb_setcursor,   "Set Cursor Shape", NULL },
    { 0,                                NULL,           NULL, NULL }
};


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
