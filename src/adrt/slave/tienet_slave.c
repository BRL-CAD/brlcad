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
 *  Comments -
 *      TIE Networking Slave
 *
 */

#include "common.h"

/* system headers */
#include "bio.h"
#include "bsocket.h"
#include "bnetwork.h"
#include <stdlib.h>
#include <string.h>

/* public api headers */
#include "rt/tie.h"

/* adrt headers */
#include "adrt.h"
#include "tienet.h"

/* local api headers */
#include "./tienet_slave.h"


void	tienet_slave_worker(int port, char *host);

int	tienet_slave_ver_key;


/* work function callback */
typedef void tienet_slave_fcb_work_t(tienet_buffer_t *work, tienet_buffer_t *result);
tienet_slave_fcb_work_t	*tienet_slave_fcb_work;

/* free function callback */
typedef void tienet_slave_fcb_free_t(void);
tienet_slave_fcb_free_t	*tienet_slave_fcb_free;

void tienet_slave_init(int port, char *host,
		       void fcb_work(tienet_buffer_t *work, tienet_buffer_t *result),
		       void fcb_free(void),
		       int ver_key)
{
    if (tienet_init() != 0) {
	fprintf(stderr, "unable to initialize networking, exiting.\n");
	exit(1);
    }

    tienet_slave_fcb_work = fcb_work;
    tienet_slave_fcb_free = fcb_free;


    /* Store version key for comparison with version key on master */
    tienet_slave_ver_key = ver_key;

    /*
     * If host is specified, connect to master, do work, shutdown.
     */

    if (host[0]) {
	tienet_slave_worker(port, host);
    } else {
	fprintf(stdout, "missing hostname, exiting.\n");
	exit(1);
    }
}


void tienet_slave_free(void)
{
}


void tienet_slave_worker(int port, char *host) {
    tienet_buffer_t result;
    TIENET_BUFFER_INIT(result);
    tienet_buffer_t buffer;
    TIENET_BUFFER_INIT(buffer);
#ifdef __cplusplus
    struct sockaddr_in master = {};
    struct sockaddr_in slave = {};
#else
    struct sockaddr_in master = {0};
    struct sockaddr_in slave = {0};
#endif
    uint32_t master_address;
    short op = 0;
    uint32_t size = 0;
    int slave_socket = 0;


    /* Initialize res_buf to NULL for realloc'ing */
    TIENET_BUFFER_INIT(result);
    TIENET_BUFFER_INIT(buffer);

    if (tienet_resolve(host, &master_address) != 0) {
	fprintf(stderr, "unknown host: %s\n", host);
	exit(1);
    }

    master.sin_family = AF_INET;
    master.sin_addr.s_addr = master_address;
    master.sin_port = htons(port);

    /* Create a socket */
    if ((slave_socket = socket(AF_INET, SOCK_STREAM, 0)) < 0) {
	fprintf(stderr, "unable to create socket, exiting.\n");
	exit(1);
    }

    /* Bind any available port number */
    slave.sin_family = AF_INET;
    slave.sin_addr.s_addr = htonl(INADDR_ANY);
    slave.sin_port = htons(0);

    if (bind(slave_socket, (struct sockaddr *)&slave, sizeof(slave)) < 0) {
	fprintf(stderr, "unable to bind socket, exiting\n");
	exit(1);
    }

    /* connect to master and request work */
    if (connect(slave_socket, (struct sockaddr *)&master, sizeof(master)) < 0) {
	fprintf(stderr, "cannot connect to master, exiting.\n");
	exit(1);
    }

    /* receive endian of master (currently unused, kept for protocol compatibility) */
    {
	short tienet_endian;
	if (tienet_recv(slave_socket, &tienet_endian, sizeof(short)))
	    goto cleanup;
    }

    /* send version key, master will respond whether to continue or not */
    if (tienet_send(slave_socket, &tienet_slave_ver_key, sizeof(int)))
	goto cleanup;

    /* If version mismatch then exit */
    if (tienet_recv(slave_socket, &op, sizeof(short)))
	goto cleanup;
    if (op == TN_OP_COMPLETE)
	goto cleanup;

    while (1) {
	if (tienet_recv(slave_socket, &op, sizeof(short)))
	    break;
	if (op == TN_OP_SHUTDOWN || op == TN_OP_COMPLETE) {
	    break;
	} else {
	    if (tienet_recv(slave_socket, &size, sizeof(uint32_t)))
		break;
	    TIENET_BUFFER_SIZE(buffer, size);
	    if (tienet_recv(slave_socket, buffer.data, size))
		break;
	    buffer.ind = size;

	    /* Process work and Generate Results */
	    tienet_slave_fcb_work(&buffer, &result);

	    if (!result.ind)
		continue;

	    /* Send the operation, result length, and result data. */
	    TIENET_BUFFER_SIZE(buffer, result.ind + sizeof(short) + sizeof(uint32_t));

	    buffer.ind = 0;

	    /* Pack Operation Code */
	    op = TN_OP_RESULT;
	    TCOPY(short, &op, 0, buffer.data, buffer.ind);
	    buffer.ind += sizeof(short);

	    /* Pack Result Length */
	    TCOPY(uint32_t, &result.ind, 0, buffer.data, buffer.ind);
	    buffer.ind += sizeof(uint32_t);

	    /* Pack Result Data */
	    memcpy(&((char *)buffer.data)[buffer.ind], result.data, result.ind);
	    buffer.ind += result.ind;
	    if (tienet_send(slave_socket, buffer.data, buffer.ind))
		break;
	}
    }

cleanup:
    tienet_close(slave_socket);
    TIENET_BUFFER_FREE(result);
    TIENET_BUFFER_FREE(buffer);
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
