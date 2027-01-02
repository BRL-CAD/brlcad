/*                         F I E L D . H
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
/** @addtogroup rt_field
 * @brief Renderer-neutral access to spatial scalar and vector fields.
 */
/** @{ */
/** @file rt/field.h */

#ifndef RT_FIELD_H
#define RT_FIELD_H

#include "common.h"

#include <stddef.h>

#include "vmath.h"
#include "rt/defines.h"
#include "rt/xray.h"

__BEGIN_DECLS

/** Maximum number of characters in a field channel name. */
#define RT_FIELD_CHANNEL_NAME_MAX 63

/** Supported channel component counts. */
#define RT_FIELD_COMPONENTS_SCALAR 1
#define RT_FIELD_COMPONENTS_VEC3 3

/** Canonical value indicating that a span has no available majorant. */
#define RT_FIELD_MAJORANT_UNAVAILABLE ((fastf_t)-1.0)

/**
 * Status values returned by field operations.  RT_FIELD_STATUS_END is
 * successful iterator exhaustion, not an error.
 */
enum rt_field_status {
    RT_FIELD_STATUS_BACKEND = -4,      /**< Backend or I/O failure. */
    RT_FIELD_STATUS_UNSUPPORTED = -3,  /**< Backend does not provide the operation. */
    RT_FIELD_STATUS_RANGE = -2,        /**< Index or numeric value is outside the supported range. */
    RT_FIELD_STATUS_INVALID = -1,      /**< Invalid handle, argument, or channel type. */
    RT_FIELD_STATUS_OK = 0,            /**< Operation completed successfully. */
    RT_FIELD_STATUS_END = 1            /**< Sparse-span iteration is exhausted. */
};

/** Describes the physical or mathematical meaning of a channel. */
enum rt_field_semantic {
    RT_FIELD_SEMANTIC_UNSPECIFIED = 0,
    RT_FIELD_SEMANTIC_DENSITY,
    RT_FIELD_SEMANTIC_TEMPERATURE,
    RT_FIELD_SEMANTIC_COLOR,
    RT_FIELD_SEMANTIC_EMISSION,
    RT_FIELD_SEMANTIC_VELOCITY,
    RT_FIELD_SEMANTIC_SIGNED_DISTANCE
};

/** Immutable metadata for one field channel. */
struct rt_field_channel {
    char name[RT_FIELD_CHANNEL_NAME_MAX + 1];
    unsigned int components;          /**< RT_FIELD_COMPONENTS_SCALAR or RT_FIELD_COMPONENTS_VEC3. */
    enum rt_field_semantic semantic;
};

/**
 * A candidate interval reported by sparse traversal.
 *
 * t0 and t1 use the parameterization of the xray supplied to
 * rt_field_cursor_set_ray().  nominal_step is a recommended positive sample
 * spacing in model coordinates.  A non-negative majorant is an upper bound
 * on the selected scalar channel over the interval; a negative value means
 * that the backend cannot provide one.  Backends may omit regions represented
 * by a uniform implicit background; an interval therefore identifies stored
 * or procedurally varying support, not necessarily nonzero scalar values.
 */
struct rt_field_span {
    fastf_t t0;
    fastf_t t1;
    fastf_t nominal_step;
    fastf_t majorant;
};

/** Field and per-thread traversal handles are intentionally opaque. */
struct rt_field;
struct rt_field_cursor;
struct bu_vls;
struct db_i;
struct rt_db_internal;

/**
 * Open a renderer-neutral field view of a database object.
 *
 * The returned field owns any backend state it creates but does not own
 * intern or dbip.  Relative external-data references are resolved against
 * dbip when it is available.  Optional diagnostics are appended to messages.
 * Non-field object types and field backends omitted from the build return
 * RT_FIELD_STATUS_UNSUPPORTED.
 */
RT_EXPORT extern enum rt_field_status rt_field_open(struct rt_field **field,
					     const struct rt_db_internal *intern,
					     const struct db_i *dbip,
					     struct bu_vls *messages);

/** Return the number of channels in field. */
RT_EXPORT extern enum rt_field_status rt_field_channel_count(const struct rt_field *field,
						      size_t *channel_count);

/** Copy metadata for channel_index into channel. */
RT_EXPORT extern enum rt_field_status rt_field_channel_get(const struct rt_field *field,
						    size_t channel_index,
						    struct rt_field_channel *channel);

/**
 * Copy the axis-aligned model-space bounds of the space that the field covers,
 * which is the same for all of its channels.  Sampling outside of it returns
 * whatever the backend has there, such as a background value or values that
 * the object leaves out.  Backends are responsible for converting any native
 * index or world coordinates to BRL-CAD model coordinates.
 */
RT_EXPORT extern enum rt_field_status rt_field_bounds(const struct rt_field *field,
						      point_t bounds_min,
						      point_t bounds_max);

/**
 * Return a finite, non-negative conservative upper bound for a scalar
 * channel over the complete field.  Backends without such a bound return
 * RT_FIELD_STATUS_UNSUPPORTED.  This query does not require a cursor.
 */
RT_EXPORT extern enum rt_field_status rt_field_scalar_majorant(const struct rt_field *field,
						       size_t channel_index,
						       fastf_t *majorant);

/**
 * Open a cursor for field.  A field may be shared by multiple threads, but
 * each thread must use its own cursor.  A cursor must not be used
 * concurrently and must be closed before its field is destroyed.
 */
RT_EXPORT extern enum rt_field_status rt_field_cursor_open(const struct rt_field *field,
						   struct rt_field_cursor **cursor);

/**
 * Select a scalar channel and initialize sparse traversal over ray->r_min
 * through ray->r_max.  Intervals are the same for every channel, except for
 * their step and majorant.  The backend copies any ray state it needs; ray
 * remains owned by the caller.  Span parameters subsequently satisfy
 * point = ray->r_pt + t * ray->r_dir.  The API does not require r_dir to be a
 * unit vector.
 */
RT_EXPORT extern enum rt_field_status rt_field_cursor_set_ray(struct rt_field_cursor *cursor,
						      size_t channel_index,
						      const struct xray *ray);

/**
 * Return the next candidate interval for the selected scalar channel.
 * Renderers must still sample within the interval and apply their transfer
 * function or feature test.
 * RT_FIELD_STATUS_END reports successful exhaustion.
 */
RT_EXPORT extern enum rt_field_status rt_field_cursor_next(struct rt_field_cursor *cursor,
						   struct rt_field_span *span);

/** Sample a scalar channel at a model-space point. */
RT_EXPORT extern enum rt_field_status rt_field_sample_scalar(struct rt_field_cursor *cursor,
						     size_t channel_index,
						     const point_t point,
						     fastf_t *value);

/** Sample a three-component channel at a model-space point. */
RT_EXPORT extern enum rt_field_status rt_field_sample_vec3(struct rt_field_cursor *cursor,
						   size_t channel_index,
						   const point_t point,
						   vect_t value);

/**
 * Evaluate a scalar channel's model-space gradient.  Backends that cannot
 * provide gradients return RT_FIELD_STATUS_UNSUPPORTED.
 */
RT_EXPORT extern enum rt_field_status rt_field_gradient_scalar(struct rt_field_cursor *cursor,
						       size_t channel_index,
						       const point_t point,
						       vect_t gradient);

/** Close and release a cursor.  A NULL cursor is ignored. */
RT_EXPORT extern void rt_field_cursor_close(struct rt_field_cursor *cursor);

/**
 * Destroy a field and its backend state.  All cursors for field must already
 * be closed.  A NULL field is ignored.
 */
RT_EXPORT extern void rt_field_destroy(struct rt_field *field);

__END_DECLS

#endif /* RT_FIELD_H */
/** @} */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
