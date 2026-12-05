/*                Q G F B S E R V E R . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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

#include <limits.h>

#include <QHostAddress>

#include "bio.h"
#include "bsocket.h"
#include "qtcad/QgFbServer.h"

static const int qg_fb_ipc_poll_interval_ms = 10;

static void
qg_fb_close_socket(qintptr descriptor)
{
#ifdef _WIN32
    (void)closesocket((SOCKET)descriptor);
#else
    (void)::close((int)descriptor);
#endif
}

QgFbClient::QgFbClient(QObject *parent) : QObject(parent)
{
}

void
QgFbClient::start(struct fbserv_obj *fbsp, int client_id)
{
    m_fbsp = fbsp;
    m_client_id = client_id;
    m_notifier = new QSocketNotifier(fbsp->fbs_clients[client_id].fbsc_fd,
	    QSocketNotifier::Read, this);
    QObject::connect(m_notifier, &QSocketNotifier::activated,
	    this, &QgFbClient::process_input, Qt::DirectConnection);

    if (fbsp->fbs_clients[client_id].fbsc_tls_state == FBS_TLS_PLAIN)
	return;

    m_tls_timer = new QTimer(this);
    m_tls_timer->setInterval(PKG_TLS_HANDSHAKE_POLL_MS);
    QObject::connect(m_tls_timer, &QTimer::timeout,
	    this, &QgFbClient::process_tls, Qt::DirectConnection);
    m_tls_timer->start();
}

void
QgFbClient::stop()
{
    if (m_notifier)
	m_notifier->setEnabled(false);
    if (m_tls_timer)
	m_tls_timer->stop();
}

void
QgFbClient::process_input()
{
    QTCAD_SLOT("QgFbClient::process_input", 1);

    if (!m_fbsp || m_client_id < 0 || m_client_id >= MAX_CLIENTS)
	return;

    struct fbserv_client *client = &m_fbsp->fbs_clients[m_client_id];
    if (!client->fbsc_pkg)
	return;

    m_notifier->setEnabled(false);
    fbs_existing_client_handler((void *)client, 0);
    Q_EMIT updated();

    if (client->fbsc_pkg && client->fbsc_chan == (void *)this &&
	    client->fbsc_tls_state != FBS_TLS_HANDSHAKING)
	m_notifier->setEnabled(true);
}

void
QgFbClient::process_tls()
{
    int status = fbs_client_tls_step(m_fbsp, m_client_id);
    if (status == PKG_TLS_ERR) {
	fbs_drop_client(m_fbsp, m_client_id);
    } else if (status == PKG_TLS_OK) {
	m_tls_timer->stop();
	if (m_notifier)
	    m_notifier->setEnabled(true);
    }
}

QgFbIpcClient::QgFbIpcClient(struct fbserv_obj *fbsp, int client_id,
	QObject *parent) : QObject(parent), m_fbsp(fbsp), m_client_id(client_id)
{
#ifdef _WIN32
    m_notifier = new QTimer(this);
    m_notifier->setInterval(qg_fb_ipc_poll_interval_ms);
    QObject::connect(m_notifier, &QTimer::timeout,
	    this, &QgFbIpcClient::process_input, Qt::DirectConnection);
#else
    m_notifier = new QSocketNotifier(
	    fbsp->fbs_clients[client_id].fbsc_fd,
	    QSocketNotifier::Read, this);
    QObject::connect(m_notifier, &QSocketNotifier::activated,
	    this, &QgFbIpcClient::process_input, Qt::DirectConnection);
#endif
    fbsp->fbs_clients[client_id].fbsc_chan = (void *)this;
    set_enabled(true);
}

void
QgFbIpcClient::set_enabled(bool enabled)
{
#ifdef _WIN32
    if (enabled)
	m_notifier->start();
    else
	m_notifier->stop();
#else
    m_notifier->setEnabled(enabled);
#endif
}

void
QgFbIpcClient::stop()
{
    set_enabled(false);
}

void
QgFbIpcClient::process_input()
{
    QTCAD_SLOT("QgFbIpcClient::process_input", 1);

    struct fbserv_client *client = &m_fbsp->fbs_clients[m_client_id];
    if (!client->fbsc_pkg)
	return;

#ifdef _WIN32
    if (pkg_conn_poll(client->fbsc_pkg) == 0)
	return;
#endif

    set_enabled(false);
    fbs_existing_client_handler((void *)client, 0);
    Q_EMIT updated();

    if (client->fbsc_pkg && client->fbsc_chan == (void *)this)
	set_enabled(true);
}

QgFbServer::QgFbServer(struct fbserv_obj *fbsp, QObject *parent) :
    QTcpServer(parent), m_fbsp(fbsp)
{
}

int
QgFbServer::listen_loopback(int port)
{
    if (!listen(QHostAddress::LocalHost, port))
	return -1;

    qintptr descriptor = socketDescriptor();
    if (descriptor < 0 || descriptor > INT_MAX) {
	close();
	return -1;
    }

    return (int)descriptor;
}

bool
QgFbServer::is_listening() const
{
    return isListening();
}

void
QgFbServer::incomingConnection(qintptr socket_descriptor)
{
    QTCAD_SLOT("QgFbServer::incomingConnection", 1);

    if (socket_descriptor < 0 || socket_descriptor > INT_MAX) {
	qg_fb_close_socket(socket_descriptor);
	return;
    }

    QgFbClient *client = new QgFbClient;
    int fd = (int)socket_descriptor;
    struct pkg_conn *connection = pkg_borrow_socket(fd, fbs_pkg_switch(), 0);
    if (connection == PKC_ERROR) {
	qg_fb_close_socket(socket_descriptor);
	delete client;
	return;
    }

    if (fbs_new_client(m_fbsp, connection, (void *)client) == -1)
	delete client;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
