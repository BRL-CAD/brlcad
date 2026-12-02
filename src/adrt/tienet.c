/*                        T I E N E T . C
 * BRL-CAD
 *
 * Copyright (c) 2016-2026 United States Government as represented by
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

#include "tienet.h"

#include <limits.h>

#include "bio.h"
#include "bresource.h"
#include "bsocket.h"
#include "bnetwork.h"
#ifdef HAVE_NETDB_H
#  include <netdb.h>
#endif

static int tienet_initialized = 0;


static int
tienet_transfer_size(size_t remaining)
{
    return remaining > INT_MAX ? INT_MAX : (int)remaining;
}


int
tienet_init(void)
{
    if (tienet_initialized)
	return 0;

#if defined(_WIN32) && !defined(__CYGWIN__)
    {
	WSADATA winsock_data;
	if (WSAStartup(MAKEWORD(2, 2), &winsock_data) != 0)
	    return -1;
    }
#endif

    tienet_initialized = 1;
    return 0;
}


int
tienet_resolve(const char *host, uint32_t *address)
{
    struct addrinfo hints = {0};
    struct addrinfo *result = NULL;
    int status;

    if (!host || !address)
	return -1;

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    status = getaddrinfo(host, NULL, &hints, &result);
    if (status != 0 || !result)
	return -1;

    *address = ((struct sockaddr_in *)result->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(result);
    return 0;
}


int
tienet_ntop(uint32_t address, char *buffer, size_t buffer_size)
{
    struct in_addr network_address;

    if (!buffer || buffer_size < TIENET_ADDRSTRLEN)
	return -1;

    network_address.s_addr = address;
    return inet_ntop(AF_INET, &network_address, buffer, TIENET_ADDRSTRLEN) ? 0 : -1;
}


int
tienet_close(int socket)
{
#if defined(_WIN32) && !defined(__CYGWIN__)
    return closesocket((SOCKET)socket);
#else
    return close(socket);
#endif
}

int
tienet_send(int tsocket, void* data, size_t size)
{
    fd_set set;
    size_t ind = 0;
    int r;

    FD_ZERO(&set);
    FD_SET(tsocket, &set);

    do {
	select(tsocket+1, NULL, &set, NULL, NULL);
	r = send(tsocket, &((char *)data)[ind], tienet_transfer_size(size-ind), 0);
	if (r <= 0)
	    return 1;	/* Error, socket is probably dead */
	ind += r;
    } while (ind < size);

    return 0;
}

int
tienet_recv(int tsocket, void* data, size_t size)
{
    fd_set	 set;
    size_t ind = 0;
    int		 r;

    FD_ZERO(&set);
    FD_SET(tsocket, &set);

    do {
	select(tsocket+1, NULL, &set, NULL, NULL);
	r = recv(tsocket, &((char *)data)[ind], tienet_transfer_size(size-ind), 0);
	if (r <= 0) return 1;	/* Error, socket is probably dead */
	ind += r;		/* only advance after confirming a good read */
    } while (ind < size);

    return 0;
}


void tienet_sem_init(tienet_sem_t *sem, int val)
{
    bu_mtx_init(&sem->mut);
    bu_cnd_init(&sem->cond);
    bu_mtx_lock(&sem->mut);
    sem->val = val;
    bu_mtx_unlock(&sem->mut);
}


void tienet_sem_free(tienet_sem_t *sem)
{
    bu_mtx_destroy(&sem->mut);
    bu_cnd_destroy(&sem->cond);
}


void tienet_sem_post(tienet_sem_t *sem)
{
    bu_mtx_lock(&sem->mut);
    sem->val++;
    bu_cnd_signal(&sem->cond);
    bu_mtx_unlock(&sem->mut);
}


void tienet_sem_wait(tienet_sem_t *sem)
{
    bu_mtx_lock(&sem->mut);
    if (!sem->val)
	bu_cnd_wait(&sem->cond, &sem->mut);
    sem->val--;
    bu_mtx_unlock(&sem->mut);
}


/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
