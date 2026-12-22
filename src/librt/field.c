/*                         F I E L D . C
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
/** @addtogroup rt_field */
/** @{ */
/** @file librt/field.c
 *
 * Backend-independent field handle and cursor dispatch.
 */
/** @} */

#include "common.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "bu/malloc.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "vmath.h"
#include "rt/db_internal.h"
#include "rt/field.h"
#include "rt/primitives/vdb.h"
#include "./field_private.h"
#include "./primitives/pnts/pnts_field.h"

struct rt_field {
    struct rt_field_ops ops;
    void *data;
    struct rt_field_channel *channels;
    size_t channel_count;
    point_t bounds_min;
    point_t bounds_max;
};

struct rt_field_cursor {
    const struct rt_field *field;
    void *data;
    int ray_is_set;
};


static int
field_channel_name_is_valid(const char *name)
{
    size_t i;

    if (!name || name[0] == '\0')
	return 0;

    for (i = 1; i <= RT_FIELD_CHANNEL_NAME_MAX; i++) {
	if (name[i] == '\0')
	    return 1;
    }

    return 0;
}


static int
field_semantic_is_valid(enum rt_field_semantic semantic)
{
    switch (semantic) {
	case RT_FIELD_SEMANTIC_UNSPECIFIED:
	case RT_FIELD_SEMANTIC_DENSITY:
	case RT_FIELD_SEMANTIC_TEMPERATURE:
	case RT_FIELD_SEMANTIC_COLOR:
	case RT_FIELD_SEMANTIC_EMISSION:
	case RT_FIELD_SEMANTIC_VELOCITY:
	case RT_FIELD_SEMANTIC_SIGNED_DISTANCE:
	    return 1;
    }

    return 0;
}


static int
field_channel_is_valid(const struct rt_field_channel *channel)
{
    if (!channel || !field_channel_name_is_valid(channel->name))
	return 0;

    if (channel->components != RT_FIELD_COMPONENTS_SCALAR &&
	channel->components != RT_FIELD_COMPONENTS_VEC3)
	return 0;

    return field_semantic_is_valid(channel->semantic);
}


static enum rt_field_status
field_channel_check(const struct rt_field *field, size_t channel_index, unsigned int components)
{
    if (!field)
	return RT_FIELD_STATUS_INVALID;
    if (channel_index >= field->channel_count)
	return RT_FIELD_STATUS_RANGE;
    if (field->channels[channel_index].components != components)
	return RT_FIELD_STATUS_INVALID;

    return RT_FIELD_STATUS_OK;
}


enum rt_field_status
rt_field_open(struct rt_field **field,
	      const struct rt_db_internal *intern,
	      const struct db_i *dbip,
	      struct bu_vls *messages)
{
    if (!field)
	return RT_FIELD_STATUS_INVALID;
    *field = NULL;

    if (messages)
	BU_CK_VLS(messages);
    if (!intern || intern->idb_magic != RT_DB_INTERNAL_MAGIC || !intern->idb_ptr) {
	if (messages)
	    bu_vls_strcat(messages, "invalid database object");
	return RT_FIELD_STATUS_INVALID;
    }

    switch (intern->idb_type) {
	case ID_PNTS:
	    return rt_pnts_field_open(field,
		    (const struct rt_pnts_internal *)intern->idb_ptr,
		    messages);
	case ID_VDB:
	    return rt_vdb_field_open(field,
		    (const struct rt_vdb_internal *)intern->idb_ptr,
		    dbip, messages);
	default:
	    if (messages)
		bu_vls_printf(messages, "object type %d has no field backend", intern->idb_type);
	    return RT_FIELD_STATUS_UNSUPPORTED;
    }
}


enum rt_field_status
rt_field_backend_create(struct rt_field **field,
			const struct rt_field_ops *ops,
			void *field_data,
			const struct rt_field_channel *channels,
			size_t channel_count,
			const point_t bounds_min,
			const point_t bounds_max)
{
    struct rt_field *new_field;
    size_t i;

    if (!field)
	return RT_FIELD_STATUS_INVALID;
    *field = NULL;

    if (!ops || !channels || channel_count == 0 || !bounds_min || !bounds_max)
	return RT_FIELD_STATUS_INVALID;
    if (channel_count > ((size_t)-1) / sizeof(struct rt_field_channel))
	return RT_FIELD_STATUS_RANGE;

    for (i = 0; i < 3; i++) {
	if (!(bounds_min[i] <= bounds_max[i]))
	    return RT_FIELD_STATUS_INVALID;
    }

    for (i = 0; i < channel_count; i++) {
	if (!field_channel_is_valid(&channels[i]))
	    return RT_FIELD_STATUS_INVALID;
    }

    new_field = (struct rt_field *)bu_calloc(1, sizeof(struct rt_field), "rt_field");
    new_field->channels = (struct rt_field_channel *)bu_calloc(channel_count,
							       sizeof(struct rt_field_channel),
							       "rt_field channels");
    new_field->ops = *ops;
    new_field->data = field_data;
    new_field->channel_count = channel_count;
    VMOVE(new_field->bounds_min, bounds_min);
    VMOVE(new_field->bounds_max, bounds_max);

    for (i = 0; i < channel_count; i++) {
	bu_strlcpy(new_field->channels[i].name, channels[i].name,
		    sizeof(new_field->channels[i].name));
	new_field->channels[i].components = channels[i].components;
	new_field->channels[i].semantic = channels[i].semantic;
    }

    *field = new_field;
    return RT_FIELD_STATUS_OK;
}


enum rt_field_status
rt_field_channel_count(const struct rt_field *field, size_t *channel_count)
{
    if (!channel_count)
	return RT_FIELD_STATUS_INVALID;
    *channel_count = 0;

    if (!field)
	return RT_FIELD_STATUS_INVALID;

    *channel_count = field->channel_count;
    return RT_FIELD_STATUS_OK;
}


enum rt_field_status
rt_field_channel_get(const struct rt_field *field, size_t channel_index, struct rt_field_channel *channel)
{
    if (!channel)
	return RT_FIELD_STATUS_INVALID;
    memset(channel, 0, sizeof(struct rt_field_channel));

    if (!field)
	return RT_FIELD_STATUS_INVALID;
    if (channel_index >= field->channel_count)
	return RT_FIELD_STATUS_RANGE;

    *channel = field->channels[channel_index];
    return RT_FIELD_STATUS_OK;
}


enum rt_field_status
rt_field_bounds(const struct rt_field *field, point_t bounds_min, point_t bounds_max)
{
    if (bounds_min)
	VSETALL(bounds_min, 0.0);
    if (bounds_max)
	VSETALL(bounds_max, 0.0);
    if (!field || !bounds_min || !bounds_max)
	return RT_FIELD_STATUS_INVALID;

    VMOVE(bounds_min, field->bounds_min);
    VMOVE(bounds_max, field->bounds_max);
    return RT_FIELD_STATUS_OK;
}


enum rt_field_status
rt_field_scalar_majorant(const struct rt_field *field, size_t channel_index,
	fastf_t *majorant)
{
    enum rt_field_status status;

    if (majorant)
	*majorant = RT_FIELD_MAJORANT_UNAVAILABLE;
    if (!field || !majorant)
	return RT_FIELD_STATUS_INVALID;

    status = field_channel_check(field, channel_index,
	    RT_FIELD_COMPONENTS_SCALAR);
    if (status != RT_FIELD_STATUS_OK)
	return status;
    if (!field->ops.scalar_majorant)
	return RT_FIELD_STATUS_UNSUPPORTED;

    status = field->ops.scalar_majorant(field->data, channel_index, majorant);
    if (status != RT_FIELD_STATUS_OK) {
	*majorant = RT_FIELD_MAJORANT_UNAVAILABLE;
	return status;
    }
    if (!isfinite(*majorant) || *majorant < 0.0) {
	*majorant = RT_FIELD_MAJORANT_UNAVAILABLE;
	return RT_FIELD_STATUS_BACKEND;
    }
    return RT_FIELD_STATUS_OK;
}


enum rt_field_status
rt_field_cursor_open(const struct rt_field *field, struct rt_field_cursor **cursor)
{
    struct rt_field_cursor *new_cursor;
    enum rt_field_status status;

    if (!cursor)
	return RT_FIELD_STATUS_INVALID;
    *cursor = NULL;

    if (!field)
	return RT_FIELD_STATUS_INVALID;

    new_cursor = (struct rt_field_cursor *)bu_calloc(1, sizeof(struct rt_field_cursor),
						     "rt_field cursor");
    new_cursor->field = field;

    if (field->ops.cursor_open) {
	status = field->ops.cursor_open(field->data, &new_cursor->data);
	if (status != RT_FIELD_STATUS_OK) {
	    if (new_cursor->data && field->ops.cursor_close)
		field->ops.cursor_close(field->data, new_cursor->data);
	    bu_free(new_cursor, "rt_field cursor");
	    return status;
	}
    }

    *cursor = new_cursor;
    return RT_FIELD_STATUS_OK;
}


enum rt_field_status
rt_field_cursor_set_ray(struct rt_field_cursor *cursor, size_t channel_index, const struct xray *ray)
{
    enum rt_field_status status;

    if (!cursor || !ray)
	return RT_FIELD_STATUS_INVALID;

    cursor->ray_is_set = 0;
    status = field_channel_check(cursor->field, channel_index, RT_FIELD_COMPONENTS_SCALAR);
    if (status != RT_FIELD_STATUS_OK)
	return status;
    if (!(ray->r_min <= ray->r_max))
	return RT_FIELD_STATUS_INVALID;
    if (!cursor->field->ops.set_ray)
	return RT_FIELD_STATUS_UNSUPPORTED;

    status = cursor->field->ops.set_ray(cursor->field->data, cursor->data,
					       channel_index, ray);
    if (status == RT_FIELD_STATUS_OK)
	cursor->ray_is_set = 1;

    return status;
}


enum rt_field_status
rt_field_cursor_next(struct rt_field_cursor *cursor, struct rt_field_span *span)
{
    struct rt_field_span next_span;
    enum rt_field_status status;

    if (!span)
	return RT_FIELD_STATUS_INVALID;
    memset(span, 0, sizeof(struct rt_field_span));

    if (!cursor || !cursor->ray_is_set)
	return RT_FIELD_STATUS_INVALID;
    if (!cursor->field->ops.next_span)
	return RT_FIELD_STATUS_UNSUPPORTED;

    memset(&next_span, 0, sizeof(struct rt_field_span));
    next_span.majorant = RT_FIELD_MAJORANT_UNAVAILABLE;
    status = cursor->field->ops.next_span(cursor->field->data, cursor->data, &next_span);
    if (status != RT_FIELD_STATUS_OK)
	return status;
    if (!(next_span.t0 < next_span.t1) || !(next_span.nominal_step > 0.0))
	return RT_FIELD_STATUS_BACKEND;

    *span = next_span;
    return RT_FIELD_STATUS_OK;
}


enum rt_field_status
rt_field_sample_scalar(struct rt_field_cursor *cursor,
		       size_t channel_index,
		       const point_t point,
		       fastf_t *value)
{
    enum rt_field_status status;

    if (value)
	*value = 0.0;
    if (!cursor || !point || !value)
	return RT_FIELD_STATUS_INVALID;

    status = field_channel_check(cursor->field, channel_index, RT_FIELD_COMPONENTS_SCALAR);
    if (status != RT_FIELD_STATUS_OK)
	return status;
    if (!cursor->field->ops.sample_scalar)
	return RT_FIELD_STATUS_UNSUPPORTED;

    return cursor->field->ops.sample_scalar(cursor->field->data, cursor->data,
					    channel_index, point, value);
}


enum rt_field_status
rt_field_sample_vec3(struct rt_field_cursor *cursor,
		     size_t channel_index,
		     const point_t point,
		     vect_t value)
{
    enum rt_field_status status;

    if (value)
	VSETALL(value, 0.0);
    if (!cursor || !point || !value)
	return RT_FIELD_STATUS_INVALID;

    status = field_channel_check(cursor->field, channel_index, RT_FIELD_COMPONENTS_VEC3);
    if (status != RT_FIELD_STATUS_OK)
	return status;
    if (!cursor->field->ops.sample_vec3)
	return RT_FIELD_STATUS_UNSUPPORTED;

    return cursor->field->ops.sample_vec3(cursor->field->data, cursor->data,
					  channel_index, point, value);
}


enum rt_field_status
rt_field_gradient_scalar(struct rt_field_cursor *cursor,
			 size_t channel_index,
			 const point_t point,
			 vect_t gradient)
{
    enum rt_field_status status;

    if (gradient)
	VSETALL(gradient, 0.0);
    if (!cursor || !point || !gradient)
	return RT_FIELD_STATUS_INVALID;

    status = field_channel_check(cursor->field, channel_index, RT_FIELD_COMPONENTS_SCALAR);
    if (status != RT_FIELD_STATUS_OK)
	return status;
    if (!cursor->field->ops.gradient_scalar)
	return RT_FIELD_STATUS_UNSUPPORTED;

    return cursor->field->ops.gradient_scalar(cursor->field->data, cursor->data,
					      channel_index, point, gradient);
}


void
rt_field_cursor_close(struct rt_field_cursor *cursor)
{
    if (!cursor)
	return;

    if (cursor->field->ops.cursor_close)
	cursor->field->ops.cursor_close(cursor->field->data, cursor->data);
    bu_free(cursor, "rt_field cursor");
}


void
rt_field_destroy(struct rt_field *field)
{
    if (!field)
	return;

    if (field->ops.destroy)
	field->ops.destroy(field->data);
    bu_free(field->channels, "rt_field channels");
    bu_free(field, "rt_field");
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
