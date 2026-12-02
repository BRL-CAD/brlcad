/*                  Q G F B S E R V E R . H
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

#ifndef QTCAD_QGFBSERVER_H
#define QTCAD_QGFBSERVER_H

#include "common.h"

#include <QObject>
#include <QSocketNotifier>
#include <QTimer>
#include <QTcpServer>

#include "dm/fbserv.h"
#include "qtcad/defines.h"

class QTCAD_EXPORT QgFbClient : public QObject
{
    Q_OBJECT

    public:
	QgFbClient(QObject *parent = nullptr);
	void start(struct fbserv_obj *fbsp, int client_id);
	void stop();

    Q_SIGNALS:
	void updated();

    private Q_SLOTS:
	void process_input();
	void process_tls();

    private:
	QSocketNotifier *m_notifier = nullptr;
	QTimer *m_tls_timer = nullptr;
	struct fbserv_obj *m_fbsp = nullptr;
	int m_client_id = -1;
};

class QTCAD_EXPORT QgFbIpcClient : public QObject
{
    Q_OBJECT

    public:
	QgFbIpcClient(struct fbserv_obj *fbsp, int client_id,
		QObject *parent = nullptr);
	void stop();

    Q_SIGNALS:
	void updated();

    private Q_SLOTS:
	void process_input();

    private:
	void set_enabled(bool enabled);
#ifdef _WIN32
	QTimer *m_notifier = nullptr;
#else
	QSocketNotifier *m_notifier = nullptr;
#endif
	struct fbserv_obj *m_fbsp = nullptr;
	int m_client_id = -1;
};

class QTCAD_EXPORT QgFbServer : public QTcpServer
{
    Q_OBJECT

    public:
	QgFbServer(struct fbserv_obj *fbsp, QObject *parent = nullptr);
	int listen_loopback(int port);
	bool is_listening() const;

    protected:
	void incomingConnection(qintptr socket_descriptor) override;

    private:
	struct fbserv_obj *m_fbsp = nullptr;
};

#endif /* QTCAD_QGFBSERVER_H */

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
