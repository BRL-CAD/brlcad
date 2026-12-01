/*                        R E N D E R . H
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

#ifndef RTWIZARD_RENDER_H
#define RTWIZARD_RENDER_H

#include "common.h"

struct rtwizard_settings;
struct rtwizard_preview;

__BEGIN_DECLS

struct rtwizard_render_callbacks {
    void (*log)(void *data, const char *message);
    void (*progress)(void *data, int completed, int total);
    void (*frame)(void *data, const char *filename, int frame, int total);
    int (*cancelled)(void *data);
};

int rtwizard_render(const struct rtwizard_settings *settings, char picture_type,
    const struct rtwizard_render_callbacks *callbacks, void *callback_data,
    char **errmsg);

struct rtwizard_preview *rtwizard_preview_start(const struct rtwizard_settings *settings,
    char picture_type, int full_render, char **errmsg);
int rtwizard_preview_poll(struct rtwizard_preview *preview, int *running, int *ready,
    int *total, char **errmsg);
const char *rtwizard_preview_directory(const struct rtwizard_preview *preview);
int rtwizard_preview_cancel(struct rtwizard_preview *preview, char **errmsg);
int rtwizard_preview_save(struct rtwizard_preview *preview, const char *filename,
    char **errmsg);
int rtwizard_preview_save_cancel(struct rtwizard_preview *preview, char **errmsg);
int rtwizard_preview_save_poll(struct rtwizard_preview *preview, int *running,
    char **errmsg);
void rtwizard_preview_destroy(struct rtwizard_preview *preview);
int rtwizard_temp_cleanup(int *removed, int *active, int *failed, char **errmsg);

int rtwizard_fbserv_start(char *target, size_t target_size, int width,
    int height, const char *device, int port, char **errmsg);
void rtwizard_fbserv_stop(void);

__END_DECLS

#endif /* RTWIZARD_RENDER_H */
