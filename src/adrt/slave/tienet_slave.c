/*                  T I E N E T _ S L A V E . C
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
/** @file tienet_slave.c
 *
 * ADRT worker protocol client.
 */

#include "common.h"

#include <stdlib.h>

#include "pkg.h"
#include "rt/tie.h"

#include "adrt.h"
#include "protocol.h"
#include "tienet.h"

#include "./tienet_slave.h"


typedef void tienet_slave_fcb_work_t(tienet_buffer_t *work, tienet_buffer_t *result);
static tienet_slave_fcb_work_t *tienet_slave_fcb_work;

struct tienet_slave_state {
    tienet_buffer_t work;
    tienet_buffer_t result;
    tienet_buffer_t wire_result;
    tienet_buffer_t payload;
    tienet_buffer_t wire_work;
    uint32_t capabilities;
    int accepted;
    int running;
};


static void
tienet_slave_hello_ack(struct pkg_conn *connection, char *buffer)
{
    struct tienet_slave_state *state = (struct tienet_slave_state *)connection->pkc_server_data;
    uint32_t capabilities = 0;

    state->accepted = adrt_protocol_validate_hello(buffer, connection->pkc_len,
	ADRT_ROLE_WORKER, &capabilities);
    state->capabilities = capabilities & ADRT_PROTOCOL_CAPABILITIES;
    state->running = state->accepted;
    free(buffer);
}


static void
tienet_slave_work(struct pkg_conn *connection, char *buffer)
{
    struct tienet_slave_state *state = (struct tienet_slave_state *)connection->pkc_server_data;

    if (!state->accepted) {
	state->running = 0;
	free(buffer);
	return;
    }

    if (!adrt_protocol_unwrap_payload(&state->wire_work, buffer,
	    connection->pkc_len, state->capabilities) ||
	!adrt_protocol_decode_work(&state->work, state->wire_work.data,
	    state->wire_work.ind)) {
	state->running = 0;
    } else {
	tienet_slave_fcb_work(&state->work, &state->result);
	if (state->result.ind) {
	    if (!adrt_protocol_encode_result(&state->wire_result,
		    state->result.data, state->result.ind) ||
		!adrt_protocol_wrap_payload(&state->payload,
		    state->wire_result.data, state->wire_result.ind,
		    state->capabilities) ||
		pkg_send(ADRT_WORKER_RESULT,
		    (const char *)state->payload.data,
		    state->payload.ind, connection) !=
		(int)state->payload.ind)
		state->running = 0;
	}
    }
    free(buffer);
}


static void
tienet_slave_complete(struct pkg_conn *connection, char *buffer)
{
    struct tienet_slave_state *state = (struct tienet_slave_state *)connection->pkc_server_data;

    state->running = 0;
    free(buffer);
}


static void
tienet_slave_worker(int port, const char *host, const char *worker_address,
	const char *tls_fingerprint)
{
    static const struct pkg_switch callbacks[] = {
	{ADRT_WORKER_HELLO_ACK, tienet_slave_hello_ack, "ADRT worker hello", NULL},
	{ADRT_WORKER_WORK, tienet_slave_work, "ADRT work", NULL},
	{ADRT_WORKER_COMPLETE, tienet_slave_complete, "ADRT completion", NULL},
	{0, NULL, NULL, NULL}
    };
    struct tienet_slave_state state = {0};
    struct pkg_conn *connection;
    char hello[ADRT_PROTOCOL_HELLO_SIZE];
    char service[16];

    if (worker_address) {
	connection = pkg_connect_addr(worker_address, callbacks, NULL);
    } else {
	snprintf(service, sizeof(service), "%d", port);
	connection = pkg_open(host, service, "tcp", NULL, NULL, callbacks, NULL);
    }
    if (connection == PKC_ERROR || connection == PKC_NULL) {
	fprintf(stderr, "cannot connect to master, exiting.\n");
	return;
    }
    if (tls_fingerprint) {
	static const char tls_request[] = "ADTLS1\r\n";
	static const char tls_response[] = "ADTLS1OK";
	pkg_tls_ctx_t *tls_context = pkg_tls_client_ctx();

	if (!tls_context || pkg_tls_connect(tls_context, connection,
		tls_fingerprint, tls_request, tls_response,
		sizeof(tls_request) - 1) != PKG_TLS_OK) {
	    fprintf(stderr, "TLS negotiation with master failed.\n");
	    pkg_tls_ctx_free(tls_context);
	    pkg_close(connection);
	    return;
	}
	pkg_tls_ctx_free(tls_context);
    }
    connection->pkc_server_data = &state;
    state.running = 1;

    adrt_protocol_pack_hello(hello, ADRT_ROLE_WORKER,
	ADRT_PROTOCOL_CAPABILITIES);
    if (pkg_send(ADRT_WORKER_HELLO, hello, sizeof(hello), connection) != (int)sizeof(hello))
	state.running = 0;

    while (state.running && pkg_block(connection) >= 0)
	;

    pkg_close(connection);
    TIENET_BUFFER_FREE(state.work);
    TIENET_BUFFER_FREE(state.result);
    TIENET_BUFFER_FREE(state.wire_result);
    TIENET_BUFFER_FREE(state.payload);
    TIENET_BUFFER_FREE(state.wire_work);
}


void
tienet_slave_init(int port, char *host, const char *worker_address,
	const char *tls_fingerprint,
	void fcb_work(tienet_buffer_t *work, tienet_buffer_t *result),
	void fcb_free(void), int UNUSED(ver_key))
{
    (void)fcb_free;
    tienet_slave_fcb_work = fcb_work;

    if (worker_address || host[0]) {
	tienet_slave_worker(port, host, worker_address, tls_fingerprint);
    } else {
	fprintf(stdout, "missing hostname, exiting.\n");
	exit(1);
    }
}


void
tienet_slave_free(void)
{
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
