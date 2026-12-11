/*                        M A S T E R . C
 * BRL-CAD / ADRT
 *
 * Copyright (c) 2007-2026 United States Government as represented by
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
/** @file master.c
 *
 * ADRT master: coordinates rendering by dispatching work units to
 * connected slaves and relaying assembled results to observers.
 *
 */

#include "common.h"

/* interface header */
#include "./master.h"

/* system headers */
#include <stdlib.h>
#include <string.h>
#ifdef HAVE_SYS_TIME_H
#  include <sys/time.h>
#endif
#ifdef HAVE_GETOPT_H
#  include <getopt.h>
#endif
#include "bio.h"

/* public api headers */
#include "bu/app.h"
#include "bu/interrupt.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/debug.h"
#include "bu/datetime.h"
#include "bu/getopt.h"
#include "bu/str.h"
#include "bu/snooze.h"
#include "pkg.h"

/* adrt headers */
#include "adrt.h"		/* adrt Defines */
#include "adrt_struct.h"	/* adrt common structs */
#include "tienet.h"
#include "tienet_master.h"
#include "camera.h"
#include "dispatcher.h"		/* Dispatcher that creates work units */
#include "protocol.h"


/* socket structure */
typedef struct master_socket_s
{
    struct pkg_conn *connection;
    int controller;
    int validated;
    int closing;
    int tls_ready;
    int64_t tls_deadline;
    uint32_t capabilities;
    uint8_t workspaces[ADRT_MAX_WORKSPACE_NUM];
    tienet_sem_t frame_sem;
    struct master_socket_s *prev;
    struct master_socket_s *next;
} master_socket_t;


typedef struct master_s
{
    uint8_t wid_list[ADRT_MAX_WORKSPACE_NUM];

    uint16_t image_w;
    uint16_t image_h;
    uint16_t image_format;

    uint32_t tile_num;

    master_socket_t *socklist;
    master_socket_t *waiting_observer;
    tienet_sem_t wait_sem;

    tienet_buffer_t buf;
    tienet_buffer_t observer_work;
    tienet_buffer_t observer_result;
    tienet_buffer_t observer_payload;
    tienet_buffer_t observer_wire;
    uint32_t frame_ind;
    tienet_thread_t networking_thread;
    uint32_t active_connections;
    uint32_t alive;
} master_t;


struct master_observer_config {
    int port;
    const char *address;
};


void master_dispatcher_init(void);
int master_networking(void *ptr);
void master_result(tienet_buffer_t *result);

master_t master;

static pkg_tls_ctx_t *master_tls_context = NULL;
static const int64_t master_worker_wait_usec = 10 * 1000 * 1000;
static const int master_worker_poll_usec = 10 * 1000;
static const char master_tls_request[] = "ADTLS1\r\n";
static const char master_tls_response[] = "ADTLS1OK";


int
master_tls_init(const char *certfile, const char *keyfile,
	const char *fingerprint_file)
{
    char fingerprint[PKG_TLS_FINGERPRINT_HEX_LEN + 1] = {0};
    FILE *stream = NULL;

    master_tls_context = pkg_tls_server_ctx(certfile, keyfile);
    if (!master_tls_context ||
	!pkg_tls_server_fingerprint(master_tls_context, fingerprint,
	    sizeof(fingerprint)))
	return 0;
    if (fingerprint_file) {
	int write_failed;

	stream = fopen(fingerprint_file, "wb");
	if (!stream) {
	    master_tls_free();
	    return 0;
	}
	write_failed = fprintf(stream, "%s\n", fingerprint) < 0;
	if (fclose(stream) != 0)
	    write_failed = 1;
	if (write_failed) {
	    master_tls_free();
	    return 0;
	}
    }
    fprintf(stderr, "ADRT TLS public-key pin: %s\n", fingerprint);
    return 1;
}


void
master_tls_free(void)
{
    pkg_tls_ctx_free(master_tls_context);
    master_tls_context = NULL;
}


int
master_tls_enabled(void)
{
    return master_tls_context != NULL;
}


int
master_tls_accept_step(struct pkg_conn *connection)
{
    if (!master_tls_context)
	return PKG_TLS_OK;
    return pkg_tls_accept_step(master_tls_context, connection,
	master_tls_request, master_tls_response,
	sizeof(master_tls_request) - 1);
}


static size_t
master_pixel_size(uint16_t format)
{
    if (format == RENDER_CAMERA_BIT_DEPTH_24)
	return 3;
    if (format == RENDER_CAMERA_BIT_DEPTH_128)
	return 4 * sizeof(TFLOAT);

    return 0;
}


static int
master_frame_size(uint16_t width, uint16_t height, uint16_t format,
	size_t *frame_size)
{
    size_t pixel_size = master_pixel_size(format);
    size_t wire_pixel_size = format == RENDER_CAMERA_BIT_DEPTH_24 ? 3 :
	4 * ADRT_PROTOCOL_SCALAR_SIZE;
    size_t wire_overhead = ADRT_PROTOCOL_WORK_HEADER_SIZE +
	ADRT_PROTOCOL_TILE_SIZE;
    size_t pixels;

    if (!width || !height || !pixel_size ||
	(size_t)width > SIZE_MAX / height)
	return 0;
    pixels = (size_t)width * height;
    if (pixels > UINT32_MAX / pixel_size ||
	pixels > (ADRT_PROTOCOL_MAX_PAYLOAD - wire_overhead) /
	    wire_pixel_size)
	return 0;
    *frame_size = pixels * pixel_size;
    return 1;
}


static void
master_setup(void)
{
    uint16_t i;

    master.active_connections = 0;
    master.waiting_observer = NULL;

    master.alive = 1;

    master.frame_ind = 0;

    TIENET_BUFFER_INIT(master.buf);
    TIENET_BUFFER_INIT(master.observer_work);
    TIENET_BUFFER_INIT(master.observer_result);
    TIENET_BUFFER_INIT(master.observer_payload);
    TIENET_BUFFER_INIT(master.observer_wire);

    /* 0 indicates this slot is not used and thus does not contain an open project. */
    for (i = 0; i < ADRT_MAX_WORKSPACE_NUM; i++)
	master.wid_list[i] = 0;
}


void
master_init(int port, const char *worker_address, int obs_port,
	const char *observer_address, char *list, char *exec, int verbose)
{
    struct master_observer_config observer_config = {
	obs_port, observer_address
    };
    /* Setup defaults */
    master_setup();

    /* Initialize tienet master */
    master.tile_num = DISPATCHER_TILE_NUM * DISPATCHER_TILE_NUM;
    tienet_master_init(port, worker_address, master_result, list, exec, 5, ADRT_VER_KEY, verbose);
    tienet_sem_init(&master.wait_sem, 0);

    /* Launch a thread to handle networking */
    if (tienet_thread_start(&master.networking_thread, master_networking,
	&observer_config)) {
	fprintf(stderr, "unable to start observer thread, exiting.\n");
	exit(1);
    }

    /* Initialize the work dispatcher */
    master_dispatcher_init();

    /* Process work units */
    tienet_sem_wait(&master.wait_sem);

    /* Wait for the tienet master work buffer to empty and for all the results to come back */
    tienet_master_wait();

    /* Shutdown */
    tienet_master_shutdown();

    /* Wait for observer networking to release its sockets. */
    tienet_thread_join(&master.networking_thread);

    /* Free network data */
    tienet_master_free();

    /* Free the dispatcher data */
    master_dispatcher_free();

    TIENET_BUFFER_FREE(master.buf);
    TIENET_BUFFER_FREE(master.observer_work);
    TIENET_BUFFER_FREE(master.observer_result);
    TIENET_BUFFER_FREE(master.observer_payload);
    TIENET_BUFFER_FREE(master.observer_wire);
    tienet_sem_free(&master.wait_sem);
}


void
master_result(tienet_buffer_t *result)
{
    camera_tile_t tile;
    uint8_t *rgb_data, op;
    uint16_t wid;
    uint32_t i, ind, ind2, update;
    size_t pixel_size;

    static int lastop;

    update = 0;
    ind = 0;

    op = result->data[ind];
    ind += 1;

    TCOPY(uint16_t, result->data, ind, &wid, 0);
    ind += 2;

    if (bu_debug & BU_DEBUG_UNUSED_2 && lastop != op) {
	bu_log("ADRT Master OP: %d\n", op);
	lastop = op;
    }

    switch (op) {
	case ADRT_WORK_FRAME:
	    /* Work unit data */
	    TCOPY(camera_tile_t, result->data, ind, &tile, 0);
	    ind += sizeof(camera_tile_t);

	    /* Pointer to RGB Data */
	    rgb_data = &result->data[ind];
	    pixel_size = master_pixel_size(tile.format);

	    /* Copy the tile into the image */
	    ind = 0;
	    ind2 = tile.orig_x + tile.orig_y * master.image_w;

	    for (i = 0; i < tile.size_y; i++) {
		memcpy(&master.buf.data[pixel_size*ind2],
		       &rgb_data[pixel_size*ind], pixel_size*tile.size_x);
		ind += tile.size_x;
		ind2 += master.image_w;
	    }

	    master.frame_ind++;

	    /* Image is complete, draw the frame. */
	    if (master.frame_ind == master.tile_num) {
		update = 1;
		master.frame_ind = 0;
		master.buf.ind = pixel_size * master.image_w * master.image_h;
	    }
	    break;

	case ADRT_WORK_SHOTLINE:
	    {
		tienet_buffer_t selection_buf;
		uint32_t num, tind;
		uint8_t c;
		char name[256];

		TIENET_BUFFER_INIT(selection_buf);
		TIENET_BUFFER_SIZE(selection_buf, result->ind);

		/* Make sure we have somewhere to copy data to */
		if (!selection_buf.data)
		    return;

		/* Send this data to the slaves as ADRT_WORK_SELECT for highlighting hit components */
		selection_buf.ind = 0;

		op = ADRT_WORK_SELECT;
		TCOPY(uint8_t, &op, 0, selection_buf.data, selection_buf.ind);
		selection_buf.ind += 1;

		TCOPY(uint16_t, &wid, 0, selection_buf.data, selection_buf.ind);
		selection_buf.ind += 2;

		tind = ind;

		/* Skip over in-hit */
		tind += sizeof(TIE_3);

		/* Number of meshes */
		TCOPY(uint32_t, result->data, tind, &num, 0);
		tind += 4;

		/* Reset Flag */
		op = 1;
		TCOPY(uint8_t, &op, 0, selection_buf.data, selection_buf.ind);
		selection_buf.ind += 1;

		/* Number of meshes */
		TCOPY(uint32_t, &num, 0, selection_buf.data, selection_buf.ind);
		selection_buf.ind += 4;

		/* For each intersected mesh extract the name and pack it, skipping the thickness */
		for (i = 0; i < num; i++) {
		    /* length of string */
		    TCOPY(uint8_t, result->data, tind, &c, 0);
		    tind += 1;

		    /* the name */
		    memcpy(name, &result->data[tind], c);
		    tind += c;

		    /* skip over the thickness */
		    tind += sizeof(TFLOAT);

		    /* pack the mesh name length and name */
		    TCOPY(uint8_t, &c, 0, selection_buf.data, selection_buf.ind);
		    selection_buf.ind += 1;

		    memcpy(&selection_buf.data[selection_buf.ind], name, c);
		    selection_buf.ind += c;
		}

		/* Shotline Selection data being sent to slaves */
		tienet_master_broadcast(selection_buf.data, selection_buf.ind);
		update = 1;

		TIENET_BUFFER_FREE(selection_buf);

		/* The data that will be sent to the observer */
		TIENET_BUFFER_SIZE(master.buf, result->ind - ind + 1);
		master.buf.ind = 0;
		memcpy(&master.buf.data[master.buf.ind], &result->data[ind], result->ind - ind);
		master.buf.ind += result->ind - ind;
	    }
	    break;

	case ADRT_WORK_MINMAX:
	    /* The data that will be sent to the observer */
	    TIENET_BUFFER_SIZE(master.buf, result->ind - ind);
	    master.buf.ind = 0;
	    memcpy(&master.buf.data[master.buf.ind], &result->data[ind], result->ind - ind);
	    master.buf.ind += result->ind - ind;
	    update = 1;
	    break;

	default:
	    break;
    }

    /* Alert the observers that a new frame is available for viewing */
    if (update)
	if (master.waiting_observer)
	    tienet_sem_post(&master.waiting_observer->frame_sem);
}


static void
master_observer_error(master_socket_t *sock, const char *message)
{
    (void)pkg_send(ADRT_OBSERVER_ERROR, message, strlen(message) + 1,
	sock->connection);
}


static int
master_observer_decode(master_socket_t *sock, const void *buffer,
	size_t buffer_size)
{
    return adrt_protocol_unwrap_payload(&master.observer_wire, buffer,
	buffer_size, sock->capabilities) &&
	adrt_protocol_decode_observer_work(&master.observer_work,
	    master.observer_wire.data, master.observer_wire.ind);
}


static void
master_observer_hello(struct pkg_conn *connection, char *buffer)
{
    master_socket_t *sock = (master_socket_t *)connection->pkc_server_data;
    char hello[ADRT_PROTOCOL_HELLO_SIZE];
    uint32_t requested_capabilities = 0;

    sock->validated = adrt_protocol_validate_hello(buffer,
	connection->pkc_len, ADRT_ROLE_OBSERVER, &requested_capabilities);
    free(buffer);
    if (!sock->validated) {
	(void)pkg_send(ADRT_OBSERVER_COMPLETE, NULL, 0, connection);
	sock->closing = 1;
	return;
    }
    sock->capabilities = requested_capabilities & ADRT_PROTOCOL_CAPABILITIES;
    adrt_protocol_pack_hello(hello, ADRT_ROLE_OBSERVER,
	sock->capabilities);
    (void)pkg_send(ADRT_OBSERVER_HELLO_ACK, hello, sizeof(hello), connection);
}


static void
master_observer_workspace(struct pkg_conn *connection, char *buffer)
{
    master_socket_t *sock = (master_socket_t *)connection->pkc_server_data;
    char workspace_data[2];
    uint16_t workspace = 0;

    free(buffer);
    if (!sock->validated || connection->pkc_len) {
	master_observer_error(sock, "invalid workspace request");
	return;
    }
    while (workspace < ADRT_MAX_WORKSPACE_NUM && master.wid_list[workspace])
	workspace++;
    if (workspace == ADRT_MAX_WORKSPACE_NUM) {
	master_observer_error(sock, "no ADRT workspace is available");
	return;
    }
    master.wid_list[workspace] = 1;
    sock->workspaces[workspace] = 1;
    (void)pkg_pshort(workspace_data, workspace);
    (void)pkg_send(ADRT_OBSERVER_WORKSPACE, workspace_data,
	sizeof(workspace_data), connection);
}


static void
master_observer_load(struct pkg_conn *connection, char *buffer)
{
    master_socket_t *sock = (master_socket_t *)connection->pkc_server_data;
    uint16_t workspace;

    if (!sock->validated || !master_observer_decode(sock, buffer,
	    connection->pkc_len) ||
	master.observer_work.ind < ADRT_PROTOCOL_WORK_HEADER_SIZE ||
	master.observer_work.data[0] != ADRT_WORK_INIT) {
	master_observer_error(sock, "invalid ADRT load message");
    } else {
	memcpy(&workspace, master.observer_work.data + 1, sizeof(workspace));
	if (workspace >= ADRT_MAX_WORKSPACE_NUM || !sock->workspaces[workspace]) {
	    master_observer_error(sock, "invalid ADRT workspace");
	} else {
	    int64_t deadline = bu_gettime() + master_worker_wait_usec;
	    int recipients;

	    do {
		recipients = tienet_master_broadcast(master.observer_work.data,
		    master.observer_work.ind);
		if (recipients)
		    break;
		bu_snooze(master_worker_poll_usec);
	    } while (bu_gettime() < deadline);
	    if (!recipients)
		master_observer_error(sock, "no ADRT worker is ready");
	    else
		(void)pkg_send(ADRT_OBSERVER_ACK, NULL, 0, connection);
	}
    }
    free(buffer);
}


static int
master_observer_send_result(master_socket_t *sock, uint8_t operation,
	uint16_t workspace, int include_data)
{
    size_t result_size = ADRT_PROTOCOL_WORK_HEADER_SIZE;
    size_t data_offset = result_size;
    camera_tile_t tile = {0, 0, master.image_w, master.image_h,
	master.image_format, 0};

    if (include_data) {
	if (operation == ADRT_WORK_FRAME) {
	    if (sizeof(tile) > UINT32_MAX - result_size)
		return 0;
	    result_size += sizeof(tile);
	    data_offset = result_size;
	}
	if (master.buf.ind > UINT32_MAX - result_size)
	    return 0;
	result_size += master.buf.ind;
    }
    TIENET_BUFFER_SIZE(master.observer_work, result_size);
    master.observer_work.ind = (uint32_t)result_size;
    master.observer_work.data[0] = operation;
    memcpy(master.observer_work.data + 1, &workspace, sizeof(workspace));
    if (include_data && operation == ADRT_WORK_FRAME)
	memcpy(master.observer_work.data + ADRT_PROTOCOL_WORK_HEADER_SIZE,
	    &tile, sizeof(tile));
    if (include_data && master.buf.ind)
	memcpy(master.observer_work.data + data_offset,
	    master.buf.data, master.buf.ind);
    if (!adrt_protocol_encode_result(&master.observer_result,
	    master.observer_work.data, master.observer_work.ind))
	return 0;
    if (!adrt_protocol_wrap_payload(&master.observer_payload,
	    master.observer_result.data, master.observer_result.ind,
	    sock->capabilities))
	return 0;
    return pkg_send(ADRT_OBSERVER_RESULT,
	(const char *)master.observer_payload.data, master.observer_payload.ind,
	sock->connection) == (int)master.observer_payload.ind;
}


static void
master_observer_work(struct pkg_conn *connection, char *buffer)
{
    master_socket_t *sock = (master_socket_t *)connection->pkc_server_data;
    size_t frame_size;
    uint8_t operation;
    uint16_t workspace;
    int wait_for_result = 0;
    int include_data = 0;

    if (!sock->validated || !master_observer_decode(sock, buffer,
	    connection->pkc_len) ||
	master.observer_work.ind < ADRT_PROTOCOL_WORK_HEADER_SIZE) {
	master_observer_error(sock, "invalid ADRT work message");
	free(buffer);
	return;
    }
    free(buffer);
    operation = master.observer_work.data[0];
    memcpy(&workspace, master.observer_work.data + 1, sizeof(workspace));
    if (workspace >= ADRT_MAX_WORKSPACE_NUM || !sock->workspaces[workspace]) {
	master_observer_error(sock, "invalid ADRT workspace");
	return;
    }

    switch (operation) {
	case ADRT_WORK_FRAME_ATTR:
	    {
		uint16_t width, height, format;

		memcpy(&width, master.observer_work.data + 3, sizeof(width));
		memcpy(&height, master.observer_work.data + 5, sizeof(height));
		memcpy(&format, master.observer_work.data + 7, sizeof(format));
		if (!master_frame_size(width, height, format, &frame_size)) {
		    master_observer_error(sock, "invalid ADRT frame attributes");
		    return;
		}
		master.image_w = width;
		master.image_h = height;
		master.image_format = format;
	    }
	    TIENET_BUFFER_SIZE(master.buf, frame_size);
	    tienet_master_broadcast(master.observer_work.data,
		master.observer_work.ind);
	    break;
	case ADRT_WORK_FRAME:
	    master.waiting_observer = sock;
	    master_dispatcher_generate(master.observer_work.data,
		master.observer_work.ind, master.image_w, master.image_h,
		master.image_format);
	    wait_for_result = 1;
	    include_data = 1;
	    break;
	case ADRT_WORK_SHOTLINE:
	case ADRT_WORK_MINMAX:
	    master.waiting_observer = sock;
	    tienet_master_push(master.observer_work.data,
		master.observer_work.ind);
	    wait_for_result = 1;
	    include_data = 1;
	    break;
	case ADRT_WORK_SELECT:
	case ADRT_WORK_STATUS:
	    tienet_master_broadcast(master.observer_work.data,
		master.observer_work.ind);
	    break;
	default:
	    master_observer_error(sock, "unsupported ADRT work operation");
	    return;
    }
    if (wait_for_result)
	tienet_sem_wait(&sock->frame_sem);
    master.waiting_observer = NULL;
    if (!master_observer_send_result(sock, operation, workspace, include_data))
	sock->closing = 1;
}


static void
master_observer_shutdown(struct pkg_conn *connection, char *buffer)
{
    master_socket_t *sock = (master_socket_t *)connection->pkc_server_data;

    free(buffer);
    if (!sock->validated || connection->pkc_len || !sock->controller) {
	master_observer_error(sock, "invalid ADRT shutdown request");
	return;
    }
    (void)pkg_send(ADRT_OBSERVER_COMPLETE, NULL, 0, connection);
    sock->closing = 1;
    master.alive = 0;
    tienet_sem_post(&master.wait_sem);
}


static void
master_observer_complete(struct pkg_conn *connection, char *buffer)
{
    master_socket_t *sock = (master_socket_t *)connection->pkc_server_data;

    sock->closing = 1;
    free(buffer);
}


static const struct pkg_switch master_observer_callbacks[] = {
    {ADRT_OBSERVER_HELLO, master_observer_hello, "ADRT observer hello", NULL},
    {ADRT_OBSERVER_REQUEST_WORKSPACE, master_observer_workspace,
	"ADRT workspace request", NULL},
    {ADRT_OBSERVER_LOAD, master_observer_load, "ADRT geometry load", NULL},
    {ADRT_OBSERVER_WORK, master_observer_work, "ADRT observer work", NULL},
    {ADRT_OBSERVER_SHUTDOWN, master_observer_shutdown, "ADRT shutdown", NULL},
    {ADRT_OBSERVER_COMPLETE, master_observer_complete, "ADRT completion", NULL},
    {0, NULL, NULL, NULL}
};


static void
master_drop_observer(pkg_mux_t *mux, master_socket_t *sock)
{
    uint16_t workspace;

    pkg_mux_remove_fd(mux, pkg_get_read_fd(sock->connection));
    pkg_close(sock->connection);
    if (sock->prev)
	sock->prev->next = sock->next;
    if (sock->next)
	sock->next->prev = sock->prev;
    if (sock == master.socklist)
	master.socklist = sock->next;
    for (workspace = 0; workspace < ADRT_MAX_WORKSPACE_NUM; workspace++)
	if (sock->workspaces[workspace])
	    master.wid_list[workspace] = 0;
    tienet_sem_free(&sock->frame_sem);
    bu_free(sock, "ADRT observer");
    master.active_connections--;
    if (master.socklist) {
	master_socket_t *controller;
	for (controller = master.socklist; controller; controller = controller->next)
	    controller->controller = 0;
	master.socklist->controller = 1;
    }
}


static void
master_accept_observer(pkg_listener_t *listener, pkg_mux_t *mux)
{
    struct pkg_conn *connection = pkg_accept(listener,
	master_observer_callbacks, NULL, 1);
    master_socket_t *sock;

    if (connection == PKC_NULL || connection == PKC_ERROR)
	return;
    BU_ALLOC(sock, master_socket_t);
    sock->connection = connection;
    sock->tls_ready = !master_tls_enabled();
    sock->tls_deadline = bu_gettime() +
	(int64_t)PKG_TLS_HANDSHAKE_TIMEOUT_MS * 1000;
    sock->controller = master.active_connections == 0;
    sock->next = master.socklist;
    if (master.socklist)
	master.socklist->prev = sock;
    master.socklist = sock;
    tienet_sem_init(&sock->frame_sem, 0);
    connection->pkc_server_data = sock;
    master.active_connections++;
    if (pkg_mux_add_conn(mux, connection) < 0)
	master_drop_observer(mux, sock);
}


int
master_networking(void *ptr)
{
    static const int ipc_poll_interval_usec = 10000;
    struct master_observer_config *config =
	(struct master_observer_config *)ptr;
    char service[16];
    const char *listener_address = config->address;
    pkg_listener_t *listener;
    pkg_mux_t *mux;
    master_socket_t *sock;
    int listener_muxed;

    if (!listener_address) {
	snprintf(service, sizeof(service), "%d", config->port);
	listener_address = service;
    }
    listener = pkg_listen(listener_address, NULL, 3, NULL);
    if (!listener)
	return 1;
    observer_listener_result = 0;
    mux = pkg_mux_create();
    listener_muxed = pkg_get_listener_fd(listener) >= 0;
    if (!mux || (listener_muxed && pkg_mux_add_listener(mux, listener) < 0)) {
	pkg_mux_destroy(mux);
	pkg_listener_close(listener);
	return 1;
    }

    if (go_daemon_mode) {
	while (master_listener_result == 1)
	    bu_snooze(BU_SEC2USEC(0));
	if (master_listener_result == 0) {
#ifdef HAVE_WORKING_DAEMON_FUNCTION
	    daemon(0, 0);
#elif defined(_WIN32) && !defined(__CYGWIN__)
	    bu_exit(1, "ADRT daemon mode is unavailable on Windows.\n");
#else
	    switch (fork()) {
		case 0: break;
		case -1: bu_exit(1, "fork failed\n");
		default: bu_exit(0, NULL);
	    }
#endif
	}
    }
    if (tienet_master_verbose)
	printf("Now listening\n");

    while (master.alive) {
	if (!listener_muxed)
	    master_accept_observer(listener, mux);
	int ready = pkg_mux_wait(mux, master_tls_enabled() ?
	    PKG_TLS_HANDSHAKE_POLL_MS : 100);
	if (ready < 0)
	    break;
	if (ready == 0) {
	    if (!listener_muxed)
		bu_snooze(ipc_poll_interval_usec);
	}
	if (listener_muxed && pkg_mux_is_ready_listener(mux, listener))
	    master_accept_observer(listener, mux);
	for (sock = master.socklist; sock;) {
	    master_socket_t *next = sock->next;
	    if (!sock->tls_ready && bu_gettime() >= sock->tls_deadline) {
		master_drop_observer(mux, sock);
		sock = next;
		continue;
	    }
	    if (!sock->tls_ready) {
		int status = master_tls_accept_step(sock->connection);
		if (status == PKG_TLS_OK)
		    sock->tls_ready = 1;
		else if (status == PKG_TLS_ERR)
		    master_drop_observer(mux, sock);
		sock = next;
		continue;
	    }
	    if (pkg_mux_is_ready_conn(mux, sock->connection)) {
		int status;
		status = pkg_suckin(sock->connection);
		if (status > 0) {
		    while ((status = pkg_process(sock->connection)) > 0)
			;
		}
		if (status < 0 || sock->closing)
		    master_drop_observer(mux, sock);
	    }
	    sock = next;
	}
    }

    while (master.socklist) {
	sock = master.socklist;
	(void)pkg_send(ADRT_OBSERVER_COMPLETE, NULL, 0, sock->connection);
	master_drop_observer(mux, sock);
    }
    pkg_mux_destroy(mux);
    pkg_listener_close(listener);
    return 0;
}


#ifdef HAVE_GETOPT_LONG
static struct option longopts[] =
{
    { "exec",	required_argument,	NULL, 'e' },
    { "help",	no_argument,		NULL, 'h' },
    { "ipc", required_argument, NULL, 'I' },
    { "tls", no_argument, NULL, 'T' },
    { "tls-cert", required_argument, NULL, 'C' },
    { "tls-key", required_argument, NULL, 'K' },
    { "tls-fingerprint-file", required_argument, NULL, 'F' },
    { "daemon",	no_argument,		NULL, 'd' },
    { "obs_port",	required_argument,	NULL, 'o' },
    { "observer_ipc", required_argument, NULL, 'O' },
    { "port",	required_argument,	NULL, 'p' },
    { "build",	no_argument,		NULL, 'b' },
    { "verbose",	no_argument,		NULL, 'v' },
    { "list",	required_argument,	NULL, 'l' },
};
#endif

static char shortopts[] = "bdC:e:F:I:K:O:Tho:p:vl:?";

unsigned char go_daemon_mode = 0;
unsigned int master_listener_result = 1;
unsigned int observer_listener_result = 1;

static void finish(int sig) {
    printf("Collected signal %d, aborting!\n", sig);
    exit(EXIT_FAILURE);
}


static void help(void) {
    fprintf(stderr,"%s\n", "Usage: adrt_master [options]\n\
  -h\t\tdisplay help.\n\
  -I\t\tuse an opaque libpkg IPC address for workers.\n\
  -T\t\tenable TLS with an ephemeral identity.\n\
  -C\t\tTLS certificate chain file.\n\
  -K\t\tTLS private key file.\n\
  -F\t\twrite the TLS public-key pin to a file.\n\
  -d\t\tdaemon mode.\n\
  -e\t\tscript to execute that starts slaves.\n\
  -l\t\tfile containing list of slaves to use as compute nodes.\n\
  -o\t\tset observer port number.\n\
  -O\t\tuse an opaque libpkg IPC address for observers.\n\
  -p\t\tset master port number.\n\
  -v\t\tverbose.\n\
  -b\t\tdisplay build.\n");
}


int main(int argc, char **argv) {
    int port = 0, obs_port = 0, c = 0;
    char exec[64], list[64];
    const char *worker_address = NULL;
    const char *observer_address = NULL;
    const char *tls_cert = NULL;
    const char *tls_key = NULL;
    const char *tls_fingerprint_file = NULL;
    int use_tls = 0;
    int verbose = 0;

    bu_setprogname(argv[0]);

#ifdef SIGPIPE
    /* Peer disconnects must not terminate the server. */
    (void)signal(SIGPIPE, SIG_IGN);
#endif
    signal(SIGINT, finish);

    /* Initialize strings */
    list[0] = 0;
    exec[0] = 0;
    port = TN_MASTER_PORT;
    obs_port = ADRT_PORT;

    /* Parse command line options */

    while ((c =
#ifdef HAVE_GETOPT_LONG
	    getopt_long(argc, argv, shortopts, longopts, NULL)
#else
	    bu_getopt(argc, argv, shortopts)
#endif
	       )!= -1)
    {
#ifdef HAVE_GETOPT_LONG
	bu_optarg = optarg;
	bu_optind = optind;
	bu_optopt = optopt;
#endif
	if (bu_optopt == '?') c='h';
	switch (c) {
	    case 'C':
		tls_cert = bu_optarg;
		use_tls = 1;
		break;
	    case 'F':
		tls_fingerprint_file = bu_optarg;
		use_tls = 1;
		break;
	    case 'I':
		worker_address = bu_optarg;
		break;
	    case 'O':
		observer_address = bu_optarg;
		break;
	    case 'K':
		tls_key = bu_optarg;
		use_tls = 1;
		break;
	    case 'T':
		use_tls = 1;
		break;

	    case 'd':
		go_daemon_mode = 1;
		break;

	    case 'h':
		help();
		return EXIT_SUCCESS;

	    case 'o':
		obs_port = atoi(bu_optarg);
		break;

	    case 'p':
		port = atoi(bu_optarg);
		break;

	    case 'l':
		bu_strlcpy(list, bu_optarg, 64);
		break;

	    case 'e':
		bu_strlcpy(exec, bu_optarg, 64);
		break;

	    case 'b':
		printf("adrt_master build: %s %s\n", __DATE__, __TIME__);
		return EXIT_SUCCESS;
		break;

	    case 'v':
		verbose = 1;
		break;

	    default:
		help();
		return EXIT_FAILURE;
	}
    }

    if ((tls_cert && !tls_key) || (!tls_cert && tls_key))
	bu_exit(EXIT_FAILURE, "TLS certificate and key must be specified together\n");
    if (use_tls && (worker_address || observer_address))
	bu_exit(EXIT_FAILURE, "TLS cannot be used with local IPC listeners\n");
    if (use_tls && !pkg_tls_available())
	bu_exit(EXIT_FAILURE, "TLS requested but OpenSSL support is unavailable\n");
    if (use_tls && !master_tls_init(tls_cert, tls_key,
	    tls_fingerprint_file))
	bu_exit(EXIT_FAILURE, "ADRT TLS initialization failed\n");

    master_init(port, worker_address, obs_port, observer_address, list, exec,
	verbose);
    master_tls_free();

    return EXIT_SUCCESS;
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
