
/*                 T I E N E T _ M A S T E R . C
 * BRL-CAD / ADRT
 *
 * Copyright (c) 2002-2026 United States Government as represented by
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
/** @file tienet_master.c
 *
 * Comments -
 * TIE Networking Master
 *
 */

#include "common.h"

/* system headers */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* public api headers */
#include "rt/tie.h"
#include "bu/malloc.h"
#include "bu/datetime.h"
#include "bu/snooze.h"
#include "bu/str.h"
#include "pkg.h"

/* adrt headers */
#include "adrt.h"
#include "protocol.h"
#include "tienet.h"

/* local api headers */
#include "./tienet_master.h"
#include "./master.h"


typedef struct tienet_master_data_s {
    void *data;
    size_t size;	/* Current size of work in bytes */
} tienet_master_data_t;


typedef struct tienet_master_socket_s {
    int active;	/* Once a slave has completed its first work unit this becomes 1 */
    int idle;	/* When a slave has finished a work unit and there's nothing left for it to work on */
    struct pkg_conn *connection;
    int validated;
    int protocol_error;
    int tls_ready;
    int64_t tls_deadline;
    uint32_t capabilities;
    tienet_master_data_t mesg;	/* Used for a broadcast message */
    tienet_master_data_t work;	/* The work unit currently being processed */
    struct tienet_master_socket_s *prev;
    struct tienet_master_socket_s *next;
} tienet_master_socket_t;


void tienet_master_init(int port, const char *worker_address,
	void fcb_result(tienet_buffer_t *result), char *list, char *exec,
	int buffer_size, int ver_key, int verbose);
void tienet_master_free(void);
void tienet_master_push(const void *data, size_t size);
void tienet_master_shutdown(void);
int tienet_master_broadcast(const void *mesg, size_t mesg_len);

void tienet_master_begin(void);
void tienet_master_end(void);
void tienet_master_wait(void);

int tienet_master_listener(void *ptr);
void tienet_master_send_work(tienet_master_socket_t *sock);
void tienet_master_result(tienet_master_socket_t *sock, const void *data, size_t size);
void tienet_master_shutdown(void);

static int tienet_master_port;
static char *tienet_master_worker_address;

int tienet_master_active_slaves;
int tienet_master_socket_num;
static tienet_master_socket_t *tienet_master_socket_list;

int tienet_master_buffer_size;
static tienet_master_data_t *tienet_master_buffer;		/* Buffer */
static int tienet_master_pos_fill;
static int tienet_master_pos_read;

static tienet_sem_t tienet_master_sem_fill;	/* Fill Buffer Semaphore */
static tienet_sem_t tienet_master_sem_read;	/* Read Buffer Semaphore */
static tienet_sem_t tienet_master_sem_app;	/* Application Semaphore */
static tienet_sem_t tienet_master_sem_out;	/* Outstanding Semaphore */
static tienet_sem_t tienet_master_sem_shutdown; /* Shutdown Semaphore */

uint64_t tienet_master_transfer;
static char tienet_master_exec[64]; /* Something to run in order to jumpstart the slaves */
int tienet_master_verbose;
int tienet_master_endflag;
int tienet_master_shutdown_state;
int tienet_master_halt_networking;
static tienet_thread_t tienet_master_listener_thread;
static int tienet_master_listener_started;

tienet_buffer_t tienet_master_result_buffer;
static tienet_buffer_t tienet_master_wire_buffer;
static tienet_buffer_t tienet_master_decode_buffer;
static tienet_buffer_t tienet_master_payload_buffer;
static tienet_buffer_t tienet_master_unwrap_buffer;
tienet_mutex_t tienet_master_send_mut;
tienet_mutex_t tienet_master_push_mut;
tienet_mutex_t tienet_master_broadcast_mut;
/* Observer and result threads traverse workers while the listener owns their
 * lifetime, so list access must also protect each worker through dispatch. */
static tienet_mutex_t tienet_master_socket_mut;

/* result data callback */
typedef void tienet_master_fcb_result_t(tienet_buffer_t *result);
tienet_master_fcb_result_t *tienet_master_fcb_result;


void tienet_master_init(int port, const char *worker_address,
	void fcb_result(tienet_buffer_t *result), char *UNUSED(list),
	char *exec, int buffer_size, int UNUSED(ver_key), int verbose)
{
    int i;

    tienet_master_port = port;
    tienet_master_worker_address = worker_address ? bu_strdup(worker_address) : NULL;
    tienet_master_verbose = verbose;
    tienet_master_buffer_size = buffer_size;

    tienet_master_buffer = (tienet_master_data_t *)bu_calloc(
	(size_t)buffer_size, sizeof(tienet_master_data_t), "master work buffer");

    tienet_master_fcb_result = fcb_result;
    tienet_master_active_slaves = 0;
    tienet_master_socket_num = 0;
    tienet_master_socket_list = NULL;

    tienet_master_transfer = 0;
    tienet_master_endflag = 0;
    tienet_master_shutdown_state = 0;
    tienet_master_halt_networking = 0;
    tienet_master_listener_started = 0;

    tienet_master_pos_fill = 0;
    tienet_master_pos_read = 0;

    TIENET_BUFFER_INIT(tienet_master_result_buffer);
    TIENET_BUFFER_INIT(tienet_master_wire_buffer);
    TIENET_BUFFER_INIT(tienet_master_decode_buffer);
    TIENET_BUFFER_INIT(tienet_master_payload_buffer);
    TIENET_BUFFER_INIT(tienet_master_unwrap_buffer);

    bu_strlcpy(tienet_master_exec, exec, sizeof(tienet_master_exec));

    /* Force the first slave that connects to perform a Fill Buffer -> Read Buffer Move */
    tienet_sem_init(&tienet_master_sem_fill, 0);
    tienet_sem_init(&tienet_master_sem_read, 0);

    /* Allow the application to fill the buffer with tienet_master_buffer_size */
    for (i = 0; i < tienet_master_buffer_size; i++) {
	tienet_master_buffer[i].data = NULL;
	tienet_master_buffer[i].size = 0;
	tienet_sem_post(&tienet_master_sem_fill);
    }

    tienet_sem_init(&tienet_master_sem_app, 0);
    tienet_sem_init(&tienet_master_sem_out, 0);
    tienet_sem_init(&tienet_master_sem_shutdown, 0);
    tienet_mutex_init(&tienet_master_send_mut);
    tienet_mutex_init(&tienet_master_push_mut);
    tienet_mutex_init(&tienet_master_broadcast_mut);
    tienet_mutex_init(&tienet_master_socket_mut);

    /* Start the Listener as a Thread */
    if (tienet_thread_start(&tienet_master_listener_thread,
	tienet_master_listener, NULL)) {
	fprintf(stderr, "unable to start listener thread, exiting.\n");
	exit(1);
    }
    tienet_master_listener_started = 1;
}


void tienet_master_free(void)
{
    int i;
    tienet_master_socket_t *sock, *next;

    tienet_sem_free(&tienet_master_sem_fill);
    tienet_sem_free(&tienet_master_sem_read);
    tienet_sem_free(&tienet_master_sem_app);
    tienet_sem_free(&tienet_master_sem_out);
    tienet_sem_free(&tienet_master_sem_shutdown);
    tienet_mutex_free(&tienet_master_send_mut);
    tienet_mutex_free(&tienet_master_push_mut);
    tienet_mutex_free(&tienet_master_broadcast_mut);
    tienet_mutex_free(&tienet_master_socket_mut);

    TIENET_BUFFER_FREE(tienet_master_result_buffer);
    TIENET_BUFFER_FREE(tienet_master_wire_buffer);
    TIENET_BUFFER_FREE(tienet_master_decode_buffer);
    TIENET_BUFFER_FREE(tienet_master_payload_buffer);
    TIENET_BUFFER_FREE(tienet_master_unwrap_buffer);

    for (i = 0; i < tienet_master_buffer_size; i++)
	bu_free(tienet_master_buffer[i].data, "tienet master buffer data");

    bu_free(tienet_master_buffer, "tienet master buffer");
    if (tienet_master_worker_address)
	bu_free(tienet_master_worker_address, "worker address");
    tienet_master_worker_address = NULL;

    /* Free every node exactly once.  The previous loop freed each node's
     * ->prev, which leaked the tail node and left the list head dangling. */
    for (sock = tienet_master_socket_list; sock; sock = next) {
	next = sock->next;
	bu_free(sock->work.data, "work data");
	bu_free(sock->mesg.data, "message data");
	bu_free(sock, "master socket");
    }
    tienet_master_socket_list = NULL;
}


void tienet_master_push(const void *data, size_t size)
{
    tienet_master_socket_t *tsocket;

    tienet_mutex_lock(&tienet_master_push_mut);

    /* Decrement semaphore */
    tienet_sem_wait(&tienet_master_sem_fill);

    /* Fill buffer, Grow if necessary */

    if (size > (size_t)tienet_master_buffer[tienet_master_pos_fill].size) {
	tienet_master_buffer[tienet_master_pos_fill].size = size;
	tienet_master_buffer[tienet_master_pos_fill].data = bu_realloc(
	    tienet_master_buffer[tienet_master_pos_fill].data,
	    tienet_master_buffer[tienet_master_pos_fill].size,
	    "master buffer data");
    }
    memcpy(tienet_master_buffer[tienet_master_pos_fill].data, data, size);
    tienet_master_buffer[tienet_master_pos_fill].size = size;

    /* Circular Increment */
    tienet_master_pos_fill = (tienet_master_pos_fill + 1) % tienet_master_buffer_size;
    tienet_sem_post(&tienet_master_sem_read);

    /*
     * Tell any idle slaves to get back to work.
     * This is the case where slaves have exhausted the work buffer,
     * then new work becomes available.
     */
    tienet_mutex_lock(&tienet_master_socket_mut);
    for (tsocket = tienet_master_socket_list; tsocket; tsocket = tsocket->next) {
	/* Only if not master socket do we send data to slave */
	if (tsocket->next && tsocket->idle)
	    tienet_master_send_work(tsocket);
    }
    tienet_mutex_unlock(&tienet_master_socket_mut);

    tienet_mutex_unlock(&tienet_master_push_mut);
}


void tienet_master_begin(void)
{
    if (!tienet_sem_value(&tienet_master_sem_app))
	tienet_master_endflag = 0;
}


void tienet_master_end(void)
{
    tienet_master_endflag = 1;
}


void tienet_master_wait(void)
{
    tienet_sem_wait(&tienet_master_sem_app);
}


static void
tienet_master_hello(struct pkg_conn *connection, char *buffer)
{
    tienet_master_socket_t *sock = (tienet_master_socket_t *)connection->pkc_server_data;
    char hello[ADRT_PROTOCOL_HELLO_SIZE];
    uint32_t requested_capabilities = 0;
    int acknowledged;

    acknowledged = adrt_protocol_validate_hello(buffer, connection->pkc_len,
	ADRT_ROLE_WORKER, &requested_capabilities);
    free(buffer);
    if (!acknowledged) {
	(void)pkg_send(ADRT_WORKER_COMPLETE, NULL, 0, connection);
	return;
    }

    tienet_mutex_lock(&tienet_master_socket_mut);
    sock->capabilities = requested_capabilities & ADRT_PROTOCOL_CAPABILITIES;
    adrt_protocol_pack_hello(hello, ADRT_ROLE_WORKER, sock->capabilities);

    acknowledged = pkg_send(ADRT_WORKER_HELLO_ACK, hello, sizeof(hello),
	connection) == (int)sizeof(hello);
    sock->validated = acknowledged;
    tienet_mutex_unlock(&tienet_master_socket_mut);
    if (acknowledged)
	tienet_master_send_work(sock);
}


static void
tienet_master_result_message(struct pkg_conn *connection, char *buffer)
{
    tienet_master_socket_t *sock = (tienet_master_socket_t *)connection->pkc_server_data;

    if (sock->validated) {
	if (adrt_protocol_unwrap_payload(&tienet_master_unwrap_buffer,
		buffer, connection->pkc_len, sock->capabilities) &&
	    adrt_protocol_decode_result(&tienet_master_decode_buffer,
		tienet_master_unwrap_buffer.data,
		tienet_master_unwrap_buffer.ind)) {
	    tienet_master_result(sock, tienet_master_decode_buffer.data,
		tienet_master_decode_buffer.ind);
	} else {
	    sock->protocol_error = 1;
	}
    }
    free(buffer);
}


static const struct pkg_switch tienet_master_callbacks[] = {
    {ADRT_WORKER_HELLO, tienet_master_hello, "ADRT worker hello", NULL},
    {ADRT_WORKER_RESULT, tienet_master_result_message, "ADRT result", NULL},
    {0, NULL, NULL, NULL}
};


static void
tienet_master_drop_worker(pkg_mux_t *mux, tienet_master_socket_t *sock)
{
    if (!sock || !sock->connection)
	return;

    tienet_mutex_lock(&tienet_master_socket_mut);
    pkg_mux_remove_fd(mux, pkg_get_read_fd(sock->connection));
    pkg_close(sock->connection);
    sock->connection = NULL;

    if (sock->prev)
	sock->prev->next = sock->next;
    if (sock->next)
	sock->next->prev = sock->prev;
    if (sock == tienet_master_socket_list)
	tienet_master_socket_list = sock->next;
    tienet_mutex_unlock(&tienet_master_socket_mut);

    if (!sock->idle && sock->work.data) {
	tienet_sem_wait(&tienet_master_sem_out);
	tienet_master_push(sock->work.data, sock->work.size);
    }
    if (sock->active)
	tienet_master_active_slaves--;
    tienet_master_socket_num--;
    bu_free(sock->work.data, "work data");
    bu_free(sock->mesg.data, "message data");
    bu_free(sock, "worker connection");
}


static void
tienet_master_accept_worker(pkg_listener_t *listener, pkg_mux_t *mux)
{
    struct pkg_conn *connection = pkg_accept(listener,
	tienet_master_callbacks, NULL, 1);

    if (connection != PKC_NULL && connection != PKC_ERROR) {
	tienet_master_socket_t *head;
	tienet_master_socket_t *sock;

	BU_ALLOC(sock, tienet_master_socket_t);
	sock->connection = connection;
	sock->idle = 1;
	sock->tls_ready = !master_tls_enabled();
	sock->tls_deadline = bu_gettime() +
	    (int64_t)PKG_TLS_HANDSHAKE_TIMEOUT_MS * 1000;
	tienet_mutex_lock(&tienet_master_socket_mut);
	head = tienet_master_socket_list;
	sock->next = head;
	head->prev = sock;
	tienet_master_socket_list = sock;
	tienet_mutex_unlock(&tienet_master_socket_mut);
	connection->pkc_server_data = sock;
	tienet_master_socket_num++;
	if (pkg_mux_add_conn(mux, connection) < 0)
	    tienet_master_drop_worker(mux, sock);
    }
}


int
tienet_master_listener(void *UNUSED(ptr))
{
    static const int ipc_poll_interval_usec = 10000;
    pkg_listener_t *listener;
    pkg_mux_t *mux;
    tienet_master_socket_t *sock;
    char service[16];
    const char *listener_address = tienet_master_worker_address;
    int listener_muxed;

    if (!listener_address) {
	snprintf(service, sizeof(service), "%d", tienet_master_port);
	listener_address = service;
    }
    listener = pkg_listen(listener_address, NULL, 3, NULL);
    if (!listener) {
	fprintf(stderr, "cannot create worker listener, exiting.\n");
	return 1;
    }
    master_listener_result = 0;

    mux = pkg_mux_create();
    listener_muxed = pkg_get_listener_fd(listener) >= 0;
    if (!mux || (listener_muxed && pkg_mux_add_listener(mux, listener) < 0)) {
	pkg_mux_destroy(mux);
	pkg_listener_close(listener);
	return 1;
    }

    BU_ALLOC(tienet_master_socket_list, tienet_master_socket_t);
    tienet_master_socket_list->idle = 1;

    if (system(tienet_master_exec) == -1)
	fprintf(stderr, "worker launch command failed.\n");

    while (!tienet_master_halt_networking) {
	int ready;

	if (!listener_muxed)
	    tienet_master_accept_worker(listener, mux);

	ready = pkg_mux_wait(mux, master_tls_enabled() ?
	    PKG_TLS_HANDSHAKE_POLL_MS : 100);
	if (ready < 0)
	    break;
	if (ready == 0) {
	    if (!listener_muxed)
		bu_snooze(ipc_poll_interval_usec);
	}

	if (listener_muxed && pkg_mux_is_ready_listener(mux, listener))
	    tienet_master_accept_worker(listener, mux);

	for (sock = tienet_master_socket_list; sock && sock->next;) {
	    tienet_master_socket_t *next = sock->next;
	    if (!sock->tls_ready && bu_gettime() >= sock->tls_deadline) {
		tienet_master_drop_worker(mux, sock);
		sock = next;
		continue;
	    }
	    if (!sock->tls_ready) {
		int status = master_tls_accept_step(sock->connection);
		if (status == PKG_TLS_OK)
		    sock->tls_ready = 1;
		else if (status == PKG_TLS_ERR)
		    tienet_master_drop_worker(mux, sock);
		sock = next;
		continue;
	    }
	    if (pkg_mux_is_ready_conn(mux, sock->connection)) {
		int status;
		status = pkg_suckin(sock->connection);
		if (status <= 0) {
		    tienet_master_drop_worker(mux, sock);
		} else {
		    while ((status = pkg_process(sock->connection)) > 0)
			;
		    if (status < 0 || sock->protocol_error)
			tienet_master_drop_worker(mux, sock);
		}
	    }
	    sock = next;
	}
    }

    for (sock = tienet_master_socket_list; sock; sock = sock->next) {
	if (sock->connection) {
	    (void)pkg_send(ADRT_WORKER_COMPLETE, NULL, 0, sock->connection);
	    pkg_mux_remove_fd(mux, pkg_get_read_fd(sock->connection));
	    pkg_close(sock->connection);
	    sock->connection = NULL;
	}
    }
    pkg_mux_destroy(mux);
    pkg_listener_close(listener);
    return 0;
}

static int
tienet_master_send_payload(tienet_master_socket_t *sock)
{
    if (!adrt_protocol_wrap_payload(&tienet_master_payload_buffer,
	    tienet_master_wire_buffer.data, tienet_master_wire_buffer.ind,
	    sock->capabilities))
	return 0;
    return pkg_send(ADRT_WORKER_WORK,
	(const char *)tienet_master_payload_buffer.data,
	tienet_master_payload_buffer.ind, sock->connection) ==
	(int)tienet_master_payload_buffer.ind;
}


void tienet_master_send_work(tienet_master_socket_t *sock)
{
    size_t size;

    /* Serialize work claims from the producer and network threads. */
    tienet_mutex_lock(&tienet_master_send_mut);

    /*
     * If shutdown has been initiated, do not send any data to the slaves,
     * instead they need to wait for a shutdown message.
     */
    if (tienet_master_shutdown_state) {
	/* if no work units are out, allow the shutdown to proceed. */
	if (!tienet_sem_value(&tienet_master_sem_out))
	    tienet_sem_post(&tienet_master_sem_shutdown);
	tienet_mutex_unlock(&tienet_master_send_mut);
	return;
    }


    /*
     * Check to see if a broadcast message is sitting in the queue.
     * The mutex prevents a read and write from occurring at the same time.
     */
    tienet_mutex_lock(&tienet_master_broadcast_mut);
    if (sock->mesg.size) {
	if (adrt_protocol_encode_work(&tienet_master_wire_buffer,
		sock->mesg.data, sock->mesg.size))
	    sock->protocol_error = !tienet_master_send_payload(sock);

	bu_free(sock->mesg.data, "message data");
	sock->mesg.data = NULL;
	sock->mesg.size = 0;

	tienet_mutex_unlock(&tienet_master_broadcast_mut);
	tienet_mutex_unlock(&tienet_master_send_mut);
	return;
    }
    tienet_mutex_unlock(&tienet_master_broadcast_mut);


    /* Check to see if work is available */
    if (tienet_sem_trywait(&tienet_master_sem_read)) {
	sock->idle = 0;

	/* Increment counter for work units out */
	tienet_sem_post(&tienet_master_sem_out);

	/* Send Work Unit */
	size = tienet_master_buffer[tienet_master_pos_read].size;
	if (adrt_protocol_encode_work(&tienet_master_wire_buffer,
		tienet_master_buffer[tienet_master_pos_read].data, size))
	    sock->protocol_error = !tienet_master_send_payload(sock);

	if (size > sock->work.size) {
	    sock->work.size = size;
	    sock->work.data = bu_realloc(sock->work.data, sock->work.size, "work data");
	}

	/* Make a copy of this data in the slave list */
	memcpy(sock->work.data, tienet_master_buffer[tienet_master_pos_read].data, size);
	sock->work.size = size;

	/* Circular Increment */
	tienet_master_pos_read = (tienet_master_pos_read + 1) % tienet_master_buffer_size;

	/* Application is free to push another work unit into the buffer */
	tienet_sem_post(&tienet_master_sem_fill);

	tienet_master_transfer += size;
    } else {
	/* no work was available, socket is entering an active idle state. */
	sock->idle = 1;
    }

    tienet_mutex_unlock(&tienet_master_send_mut);
}


void tienet_master_result(tienet_master_socket_t *sock, const void *data, size_t size)
{
    /* A work unit has come in, this slave is officially active */
    if (!sock->active) {
	sock->active = 1;
	tienet_master_active_slaves++;
    }

    /* Decrement counter for work units out */
    tienet_sem_wait(&tienet_master_sem_out);

    tienet_master_result_buffer.ind = (uint32_t)size;

    /* allocate memory for result buffer if more is needed */
    TIENET_BUFFER_SIZE(tienet_master_result_buffer, tienet_master_result_buffer.ind);

    memcpy(tienet_master_result_buffer.data, data, size);
    tienet_master_transfer += tienet_master_result_buffer.ind;

    /* Send the next unit before processing this result so the slave does not
     * wait while the result is handled. */
    tienet_master_send_work(sock);

    /* Application level result callback function to process results. */
    tienet_master_fcb_result(&tienet_master_result_buffer);

    /*
     * If there's no units still out, the application has indicated it's done generating work,
     * and there's no available work left in the buffer, we're done.
     */

    if (!tienet_sem_value(&tienet_master_sem_out) && tienet_master_endflag &&
	!tienet_sem_value(&tienet_master_sem_read)) {
	/* Release the wait semaphore, we're all done. */
	tienet_sem_post(&tienet_master_sem_shutdown);
	tienet_sem_post(&tienet_master_sem_app);
    }
}


void tienet_master_shutdown(void)
{
    tienet_master_shutdown_state = 1;
    printf("Master is shutting down, standby.\n");
    tienet_sem_wait(&tienet_master_sem_shutdown);
    tienet_master_halt_networking = 1;

    if (tienet_master_listener_started) {
	tienet_thread_join(&tienet_master_listener_thread);
	tienet_master_listener_started = 0;
    }

    printf("Total data transferred: %.1f MiB\n",
	(TFLOAT)tienet_master_transfer / (TFLOAT)(1024 * 1024));
}

/* This function does not support message queuing right now, so don't try it. */
int tienet_master_broadcast(const void *mesg, size_t mesg_len)
{
    tienet_master_socket_t *tsocket;
    int recipients = 0;

    tienet_mutex_lock(&tienet_master_socket_mut);
    /* Prevent a Read and Write of the broadcast from occurring at the same time */
    tienet_mutex_lock(&tienet_master_broadcast_mut);

    /* Send a message to each available socket */
    for (tsocket = tienet_master_socket_list; tsocket; tsocket = tsocket->next) {
	/* Only if not master socket */
	if (tsocket->next && tsocket->validated) {
	    tsocket->mesg.size = mesg_len;
	    tsocket->mesg.data = bu_malloc(mesg_len, "message data");
	    memcpy(tsocket->mesg.data, mesg, mesg_len);
	    recipients++;
	}
    }
    tienet_mutex_unlock(&tienet_master_broadcast_mut);

    /*
     * Tell any idle slaves to get back to work.  This is the case
     * where slaves have exhausted the work buffer, then new work
     * becomes available.
     */
    for (tsocket = tienet_master_socket_list; tsocket; tsocket = tsocket->next) {
	/* Only if not master socket do we send data to slave */
	if (tsocket->next && tsocket->idle)
	    tienet_master_send_work(tsocket);
    }
    tienet_mutex_unlock(&tienet_master_socket_mut);

    return recipients;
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
