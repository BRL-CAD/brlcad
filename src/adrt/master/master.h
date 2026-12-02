/*                        M A S T E R . H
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
/** @file master.h
 *
 * Interface to the ADRT master (master_init and its listener state).
 *
 */

#ifndef ADRT_MASTER_MASTER_H
#define ADRT_MASTER_MASTER_H

#include "rt/tie.h"
#include "pkg.h"

extern void master_init(int port, const char *worker_address, int obs_port,
	const char *observer_address, char *list, char *exec, int verbose);
extern int master_tls_init(const char *certfile, const char *keyfile,
	const char *fingerprint_file);
extern void master_tls_free(void);
extern int master_tls_enabled(void);
extern int master_tls_accept_step(struct pkg_conn *connection);

extern unsigned char go_daemon_mode;
extern unsigned int master_listener_result;
extern unsigned int observer_listener_result;

#endif

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
