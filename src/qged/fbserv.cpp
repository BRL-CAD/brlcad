/*                      F B S E R V . C P P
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

#include "common.h"

#include "bu/log.h"
#include "dm.h"
#include "qtcad/QgFbServer.h"
#ifdef BRLCAD_OPENGL
#  include "qtcad/QgGL.h"
#endif
#include "qtcad/QgSW.h"
#include "./fbserv.h"

int
qdm_is_listening(struct fbserv_obj *fbsp)
{
    return fbsp->fbs_listener.fbsl_fd >= 0;
}

int
qdm_listen_on_port(struct fbserv_obj *fbsp, int available_port)
{
    QgFbServer *listener = new QgFbServer(fbsp);
    int descriptor = listener->listen_loopback(available_port);
    if (descriptor < 0) {
	bu_log("Failed to start listening on %d\n", available_port);
	delete listener;
	return 0;
    }

    fbsp->fbs_listener.fbsl_chan = (void *)listener;
    fbsp->fbs_listener.fbsl_fd = descriptor;
    return 1;
}

void
qdm_open_server_handler(struct fbserv_obj *fbsp)
{
    QgFbServer *listener = (QgFbServer *)fbsp->fbs_listener.fbsl_chan;
    if (!listener->is_listening())
	bu_log("framebuffer server is not listening\n");
}

void
qdm_close_server_handler(struct fbserv_obj *fbsp)
{
    QgFbServer *listener = (QgFbServer *)fbsp->fbs_listener.fbsl_chan;
    delete listener;
    fbsp->fbs_listener.fbsl_chan = NULL;
    fbsp->fbs_listener.fbsl_fd = -1;
}

#ifdef BRLCAD_OPENGL
void
qdm_open_client_handler(struct fbserv_obj *fbsp, int client_id, void *data)
{
    QgFbClient *client = (QgFbClient *)data;
    fbsp->fbs_clients[client_id].fbsc_chan = data;
    client->start(fbsp, client_id);

    QgGL *widget = (QgGL *)dm_get_ctx(fb_get_dm(fbsp->fbs_fbp));
    if (widget) {
	QObject::connect(client, &QgFbClient::updated,
		widget, &QgGL::need_update, Qt::QueuedConnection);
    }
}
#endif

void
qdm_open_sw_client_handler(struct fbserv_obj *fbsp, int client_id, void *data)
{
    QgFbClient *client = (QgFbClient *)data;
    fbsp->fbs_clients[client_id].fbsc_chan = data;
    client->start(fbsp, client_id);

    QgSW *widget = (QgSW *)dm_get_udata(fb_get_dm(fbsp->fbs_fbp));
    if (widget) {
	QObject::connect(client, &QgFbClient::updated,
		widget, &QgSW::need_update, Qt::QueuedConnection);
    }
}

void
qdm_close_client_handler(struct fbserv_obj *fbsp, int client_id)
{
    QgFbClient *client =
	(QgFbClient *)fbsp->fbs_clients[client_id].fbsc_chan;
    fbsp->fbs_clients[client_id].fbsc_chan = NULL;
    if (!client)
	return;

    client->stop();
    client->deleteLater();
}

#ifdef BRLCAD_OPENGL
void
qdm_open_ipc_client_handler(struct fbserv_obj *fbsp, int client_id,
	void *UNUSED(data))
{
    QgFbIpcClient *client = new QgFbIpcClient(fbsp, client_id);
    fbsp->fbs_clients[client_id].fbsc_chan = (void *)client;
    QgGL *widget = (QgGL *)dm_get_ctx(fb_get_dm(fbsp->fbs_fbp));
    if (widget) {
	QObject::connect(client, &QgFbIpcClient::updated,
		widget, &QgGL::need_update, Qt::QueuedConnection);
    }
}
#endif

void
qdm_open_ipc_sw_client_handler(struct fbserv_obj *fbsp, int client_id,
	void *UNUSED(data))
{
    QgFbIpcClient *client = new QgFbIpcClient(fbsp, client_id);
    fbsp->fbs_clients[client_id].fbsc_chan = (void *)client;
    QgSW *widget = (QgSW *)dm_get_udata(fb_get_dm(fbsp->fbs_fbp));
    if (widget) {
	QObject::connect(client, &QgFbIpcClient::updated,
		widget, &QgSW::need_update, Qt::QueuedConnection);
    }
}

void
qdm_close_ipc_client_handler(struct fbserv_obj *fbsp, int client_id)
{
    QgFbIpcClient *client =
	(QgFbIpcClient *)fbsp->fbs_clients[client_id].fbsc_chan;
    fbsp->fbs_clients[client_id].fbsc_chan = NULL;
    if (!client)
	return;

    client->stop();
    client->deleteLater();
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
