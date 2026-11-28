/*                  F I E L D _ P R I V A T E . H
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
/** @file librt/field_private.h
 *
 * Private support for LIBRT field backends.
 */

#ifndef LIBRT_FIELD_PRIVATE_H
#define LIBRT_FIELD_PRIVATE_H

#include "common.h"

#include "rt/field.h"

__BEGIN_DECLS

/**
 * Operations supplied by a field backend.  The table is copied when a field
 * is created, so the caller need not retain the rt_field_ops object itself.
 * Optional operations may be NULL and are reported to public callers as
 * RT_FIELD_STATUS_UNSUPPORTED.  Calls using different cursors may run
 * concurrently; field_data is shared while cursor_data belongs to one cursor.
 * If cursor_open returns an error after assigning cursor_data, cursor_close is
 * called to release that partial state.
 */
struct rt_field_ops {
    enum rt_field_status (*cursor_open)(const void *field_data, void **cursor_data);
    void (*cursor_close)(const void *field_data, void *cursor_data);
    enum rt_field_status (*set_ray)(const void *field_data,
				    void *cursor_data,
				    size_t channel_index,
				    const struct xray *ray);
    enum rt_field_status (*next_span)(const void *field_data,
				      void *cursor_data,
				      struct rt_field_span *span);
    enum rt_field_status (*sample_scalar)(const void *field_data,
					  void *cursor_data,
					  size_t channel_index,
					  const point_t point,
					  fastf_t *value);
    enum rt_field_status (*sample_vec3)(const void *field_data,
					void *cursor_data,
					size_t channel_index,
					const point_t point,
					vect_t value);
    enum rt_field_status (*gradient_scalar)(const void *field_data,
					    void *cursor_data,
					    size_t channel_index,
					    const point_t point,
					    vect_t gradient);
    enum rt_field_status (*scalar_majorant)(const void *field_data,
					    size_t channel_index,
					    fastf_t *majorant);
    void (*destroy)(void *field_data);
};

/**
 * Allocate and initialize an opaque field for a backend.
 *
 * The operation table, channel metadata, and bounds are copied.  On success,
 * ownership of field_data transfers to the field and destroy will receive it.
 * On failure, field_data remains owned by the caller.
 */
extern enum rt_field_status rt_field_backend_create(struct rt_field **field,
						     const struct rt_field_ops *ops,
						     void *field_data,
						     const struct rt_field_channel *channels,
						     size_t channel_count,
						     const point_t bounds_min,
						     const point_t bounds_max);

__END_DECLS

#endif /* LIBRT_FIELD_PRIVATE_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
