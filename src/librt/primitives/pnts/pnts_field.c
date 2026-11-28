/*                     P N T S _ F I E L D . C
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
/** @addtogroup rt_pnt */
/** @{ */
/** @file primitives/pnts/pnts_field.c
 *
 * Renderer-neutral particle-volume field view of a PNTS object.
 *
 * Each positive-radius PNTS point contributes the compact, unit-peak
 * kernel (1 - squared_distance / squared_radius)^3 within its radius.
 * The field owns canonical particle copies, so it remains immutable and
 * thread-safe after the database internal is released.  Sampling and ray
 * span construction are deliberately exact brute-force baselines.  A
 * sparse index may replace those searches without changing field values or
 * ordinary PNTS sphere-surface behavior.
 */
/** @} */

#include "pnts_field.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "bu/color.h"
#include "bu/list.h"
#include "bu/malloc.h"
#include "bu/sort.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "rt/geom.h"
#include "vmath.h"
#include "../../field_private.h"


#define PNTS_DENSITY_CHANNEL 0u
#define PNTS_COLOR_CHANNEL 1u
#define PNTS_MAX_CHANNELS 2u
#define PNTS_SAMPLES_PER_RADIUS 4.0


struct pnts_field_particle {
    point_t center;
    vect_t color;
    fastf_t radius;
    fastf_t inverse_radius;
};


struct pnts_field_data {
    struct pnts_field_particle *particles;
    size_t count;
    fastf_t nominal_step;
    int has_color;
};


struct pnts_field_interval {
    fastf_t t0;
    fastf_t t1;
    size_t contributors;
};


struct pnts_field_cursor {
    struct pnts_field_interval *intervals;
    size_t capacity;
    size_t count;
    size_t next;
};


static void
pnts_field_message(struct bu_vls *messages, const char *message)
{
    if (!messages)
	return;
    if (bu_vls_strlen(messages))
	bu_vls_strcat(messages, "; ");
    bu_vls_strcat(messages, message);
}


static void
pnts_field_index_message(struct bu_vls *messages, size_t index,
	const char *message)
{
    if (!messages)
	return;
    if (bu_vls_strlen(messages))
	bu_vls_strcat(messages, "; ");
    bu_vls_printf(messages, "PNTS point %zu %s", index, message);
}


static int
pnts_field_type_is_valid(rt_pnt_type type)
{
    switch (type) {
	case RT_PNT_TYPE_PNT:
	case RT_PNT_TYPE_COL:
	case RT_PNT_TYPE_SCA:
	case RT_PNT_TYPE_NRM:
	case RT_PNT_TYPE_COL_SCA:
	case RT_PNT_TYPE_COL_NRM:
	case RT_PNT_TYPE_SCA_NRM:
	case RT_PNT_TYPE_COL_SCA_NRM:
	    return 1;
	case RT_PNT_UNKNOWN:
	    break;
    }
    return 0;
}


static const fastf_t *
pnts_point_scale(const struct pnt *point, rt_pnt_type type)
{
    switch (type) {
	case RT_PNT_TYPE_SCA:
	    return &((const struct pnt_scale *)point)->s;
	case RT_PNT_TYPE_COL_SCA:
	    return &((const struct pnt_color_scale *)point)->s;
	case RT_PNT_TYPE_SCA_NRM:
	    return &((const struct pnt_scale_normal *)point)->s;
	case RT_PNT_TYPE_COL_SCA_NRM:
	    return &((const struct pnt_color_scale_normal *)point)->s;
	default:
	    return NULL;
    }
}


static const struct bu_color *
pnts_point_color(const struct pnt *point, rt_pnt_type type)
{
    switch (type) {
	case RT_PNT_TYPE_COL:
	    return &((const struct pnt_color *)point)->c;
	case RT_PNT_TYPE_COL_SCA:
	    return &((const struct pnt_color_scale *)point)->c;
	case RT_PNT_TYPE_COL_NRM:
	    return &((const struct pnt_color_normal *)point)->c;
	case RT_PNT_TYPE_COL_SCA_NRM:
	    return &((const struct pnt_color_scale_normal *)point)->c;
	default:
	    return NULL;
    }
}


static int
pnts_finite_vec3(const fastf_t value[3])
{
    return isfinite(value[X]) && isfinite(value[Y]) &&
	isfinite(value[Z]);
}


static enum rt_field_status
pnts_validate_list(const struct rt_pnts_internal *pnts, size_t count,
	size_t *renderable_count, struct bu_vls *messages)
{
    const struct bu_list *head;
    const struct bu_list *link;
    const struct bu_list *previous;
    size_t i;

    *renderable_count = 0;
    if (!pnts->point) {
	pnts_field_message(messages, "non-empty PNTS object has no point list");
	return RT_FIELD_STATUS_INVALID;
    }

    head = &((const struct pnt *)pnts->point)->l;
    if (head->magic != BU_LIST_HEAD_MAGIC || !head->forw || !head->back) {
	pnts_field_message(messages, "PNTS point-list head is invalid");
	return RT_FIELD_STATUS_INVALID;
    }

    link = head->forw;
    previous = head;
    for (i = 0; i < count; i++) {
	const struct pnt *point;
	const fastf_t *point_scale;
	fastf_t radius;

	if (!link || link == head || link->back != previous) {
	    pnts_field_message(messages,
		    "PNTS point list does not match its declared count");
	    return RT_FIELD_STATUS_INVALID;
	}
	point = (const struct pnt *)link;
	if (!pnts_finite_vec3(point->v)) {
	    pnts_field_index_message(messages, i,
		    "has a non-finite position");
	    return RT_FIELD_STATUS_INVALID;
	}

	point_scale = pnts_point_scale(point, pnts->type);
	radius = point_scale ? *point_scale : (fastf_t)pnts->scale;
	if (!isfinite(radius)) {
	    pnts_field_index_message(messages, i,
		    "has a non-finite radius");
	    return RT_FIELD_STATUS_INVALID;
	}
	if (radius > 0.0)
	    (*renderable_count)++;

	previous = link;
	link = link->forw;
    }

    if (link != head || head->back != previous) {
	pnts_field_message(messages,
		"PNTS point list does not match its declared count");
	return RT_FIELD_STATUS_INVALID;
    }

    return RT_FIELD_STATUS_OK;
}


static enum rt_field_status
pnts_copy_particles(struct pnts_field_data *data,
	const struct rt_pnts_internal *pnts, point_t bounds_min,
	point_t bounds_max, struct bu_vls *messages)
{
    const struct bu_list *head = &((const struct pnt *)pnts->point)->l;
    const struct bu_list *link;
    fastf_t minimum_radius = INFINITY;
    size_t output_index = 0;
    size_t input_index = 0;

    VSETALL(bounds_min, INFINITY);
    VSETALL(bounds_max, -INFINITY);

    for (link = head->forw; link != head; link = link->forw, input_index++) {
	const struct pnt *point = (const struct pnt *)link;
	const fastf_t *point_scale = pnts_point_scale(point, pnts->type);
	const struct bu_color *point_color;
	struct pnts_field_particle *particle;
	fastf_t radius = point_scale ? *point_scale : (fastf_t)pnts->scale;
	fastf_t radius_squared;
	size_t axis;

	if (!(radius > 0.0))
	    continue;

	radius_squared = radius * radius;
	if (!(radius_squared > 0.0) || !isfinite(radius_squared) ||
		!isfinite(1.0 / radius_squared)) {
	    pnts_field_index_message(messages, input_index,
		    "radius is outside the supported numeric range");
	    return RT_FIELD_STATUS_RANGE;
	}

	particle = &data->particles[output_index];
	VMOVE(particle->center, point->v);
	particle->radius = radius;
	particle->inverse_radius = 1.0 / radius;
	VSETALL(particle->color, 0.0);

	point_color = pnts_point_color(point, pnts->type);
	if (point_color) {
	    for (axis = 0; axis < 3; axis++) {
		const fastf_t component = point_color->buc_rgb[axis];
		if (!isfinite(component) || component < 0.0 || component > 1.0) {
		    pnts_field_index_message(messages, input_index,
			    "has an invalid color");
		    return RT_FIELD_STATUS_INVALID;
		}
		particle->color[axis] = component;
	    }
	}

	for (axis = 0; axis < 3; axis++) {
	    const fastf_t low = particle->center[axis] - radius;
	    const fastf_t high = particle->center[axis] + radius;
	    if (!isfinite(low) || !isfinite(high)) {
		pnts_field_index_message(messages, input_index,
			"support bounds are outside the supported numeric range");
		return RT_FIELD_STATUS_RANGE;
	    }
	    if (low < bounds_min[axis])
		bounds_min[axis] = low;
	    if (high > bounds_max[axis])
		bounds_max[axis] = high;
	}

	if (radius < minimum_radius)
	    minimum_radius = radius;
	output_index++;
    }

    if (output_index != data->count) {
	pnts_field_message(messages,
		"PNTS renderable-point count changed while opening field");
	return RT_FIELD_STATUS_BACKEND;
    }

    data->nominal_step = minimum_radius / PNTS_SAMPLES_PER_RADIUS;
    if (!(data->nominal_step > 0.0) || !isfinite(data->nominal_step))
	data->nominal_step = minimum_radius;
    return RT_FIELD_STATUS_OK;
}


static void
pnts_field_data_destroy(void *field_data)
{
    struct pnts_field_data *data = (struct pnts_field_data *)field_data;

    if (!data)
	return;
    if (data->particles)
	bu_free(data->particles, "PNTS field particles");
    bu_free(data, "PNTS field data");
}


static enum rt_field_status
pnts_cursor_open(const void *field_data, void **cursor_data)
{
    const struct pnts_field_data *data =
	(const struct pnts_field_data *)field_data;
    struct pnts_field_cursor *cursor;

    if (!data || !cursor_data)
	return RT_FIELD_STATUS_INVALID;
    *cursor_data = NULL;
    if (data->count > SIZE_MAX / sizeof(struct pnts_field_interval))
	return RT_FIELD_STATUS_RANGE;

    cursor = (struct pnts_field_cursor *)bu_calloc(1,
	    sizeof(struct pnts_field_cursor), "PNTS field cursor");
    cursor->intervals = (struct pnts_field_interval *)bu_calloc(
	    data->count, sizeof(struct pnts_field_interval),
	    "PNTS field ray intervals");
    cursor->capacity = data->count;
    *cursor_data = cursor;
    return RT_FIELD_STATUS_OK;
}


static void
pnts_cursor_close(const void *UNUSED(field_data), void *cursor_data)
{
    struct pnts_field_cursor *cursor =
	(struct pnts_field_cursor *)cursor_data;

    if (!cursor)
	return;
    if (cursor->intervals)
	bu_free(cursor->intervals, "PNTS field ray intervals");
    bu_free(cursor, "PNTS field cursor");
}


static int
pnts_interval_compare(const void *a, const void *b, void *UNUSED(context))
{
    const struct pnts_field_interval *left =
	(const struct pnts_field_interval *)a;
    const struct pnts_field_interval *right =
	(const struct pnts_field_interval *)b;

    if (left->t0 < right->t0)
	return -1;
    if (left->t0 > right->t0)
	return 1;
    if (left->t1 < right->t1)
	return -1;
    if (left->t1 > right->t1)
	return 1;
    return 0;
}


static enum rt_field_status
pnts_cursor_set_ray(const void *field_data, void *cursor_data,
	size_t channel_index, const struct xray *ray)
{
    const struct pnts_field_data *data =
	(const struct pnts_field_data *)field_data;
    struct pnts_field_cursor *cursor =
	(struct pnts_field_cursor *)cursor_data;
    fastf_t direction_squared;
    fastf_t direction_length;
    vect_t unit_direction;
    size_t i;
    size_t merged_count;

    if (!data || !cursor || !ray ||
	channel_index != PNTS_DENSITY_CHANNEL)
	return RT_FIELD_STATUS_INVALID;

    cursor->count = 0;
    cursor->next = 0;
    if (!pnts_finite_vec3(ray->r_pt) ||
	!pnts_finite_vec3(ray->r_dir) || isnan(ray->r_min) ||
	isnan(ray->r_max) || ray->r_min > ray->r_max)
	return RT_FIELD_STATUS_INVALID;

    direction_squared = VDOT(ray->r_dir, ray->r_dir);
    if (!(direction_squared > 0.0) || !isfinite(direction_squared))
	return RT_FIELD_STATUS_INVALID;
    direction_length = sqrt(direction_squared);
    VSCALE(unit_direction, ray->r_dir, 1.0 / direction_length);
    if (!(ray->r_min < ray->r_max))
	return RT_FIELD_STATUS_OK;

    for (i = 0; i < data->count; i++) {
	const struct pnts_field_particle *particle = &data->particles[i];
	vect_t offset;
	vect_t scaled_offset;
	vect_t scaled_cross;
	fastf_t offset_length;
	fastf_t offset_scale;
	fastf_t perpendicular_scaled;
	fastf_t radius_scaled;
	fastf_t perpendicular_ratio;
	fastf_t half_chord;
	fastf_t linear;
	fastf_t root;
	fastf_t stable_root;
	fastf_t t0;
	fastf_t t1;
	size_t axis;

	VSUB2(offset, ray->r_pt, particle->center);
	offset_scale = particle->radius;
	for (axis = 0; axis < 3; axis++) {
	    const fastf_t magnitude = fabs(offset[axis]);
	    if (magnitude > offset_scale)
		offset_scale = magnitude;
	}
	VSCALE(scaled_offset, offset, 1.0 / offset_scale);
	/*
	 * Use a scaled perpendicular-distance test instead of evaluating
	 * b*b-a*c.  The latter loses the entire sphere radius when a ray starts
	 * far away and is nearly parallel to the center line.  fma also avoids
	 * one rounding in each cross-product subtraction.
	 */
	scaled_cross[X] = fma(scaled_offset[Y], unit_direction[Z],
		-scaled_offset[Z] * unit_direction[Y]);
	scaled_cross[Y] = fma(scaled_offset[Z], unit_direction[X],
		-scaled_offset[X] * unit_direction[Z]);
	scaled_cross[Z] = fma(scaled_offset[X], unit_direction[Y],
		-scaled_offset[Y] * unit_direction[X]);
	perpendicular_scaled = hypot(hypot(scaled_cross[X],
		scaled_cross[Y]), scaled_cross[Z]);
	radius_scaled = particle->radius / offset_scale;
	if (!isfinite(perpendicular_scaled) || !isfinite(radius_scaled)) {
	    cursor->count = 0;
	    return RT_FIELD_STATUS_RANGE;
	}
	if (radius_scaled == 0.0) {
	    /* A nonzero scaled miss is wider than an underflowed radius. */
	    if (perpendicular_scaled != 0.0)
		continue;
	    perpendicular_ratio = 0.0;
	} else {
	    if (!(perpendicular_scaled < radius_scaled))
		continue;
	    perpendicular_ratio = perpendicular_scaled / radius_scaled;
	}
	half_chord = particle->radius * sqrt(
		(1.0 - perpendicular_ratio) *
		(1.0 + perpendicular_ratio));
	offset_length = hypot(hypot(offset[X], offset[Y]), offset[Z]);
	linear = VDOT(offset, ray->r_dir);
	root = direction_length * half_chord;
	if (!isfinite(offset_length) || !isfinite(linear) ||
		!isfinite(root)) {
	    cursor->count = 0;
	    return RT_FIELD_STATUS_RANGE;
	}
	if (!(root > 0.0))
	    continue;

	stable_root = -(linear + copysign(root, linear));
	t0 = stable_root / direction_squared;
	/* Evaluate (|offset|^2-r^2)/stable_root without first forming the
	 * cancellation- and overflow-prone difference of squares. */
	t1 = ((offset_length - particle->radius) / stable_root) *
	    (offset_length + particle->radius);
	if (!isfinite(t0) || !isfinite(t1)) {
	    cursor->count = 0;
	    return RT_FIELD_STATUS_RANGE;
	}
	if (t0 > t1) {
	    const fastf_t swap = t0;
	    t0 = t1;
	    t1 = swap;
	}
	if (t0 < ray->r_min)
	    t0 = ray->r_min;
	if (t1 > ray->r_max)
	    t1 = ray->r_max;
	if (!(t0 < t1))
	    continue;

	if (cursor->count >= cursor->capacity) {
	    cursor->count = 0;
	    return RT_FIELD_STATUS_BACKEND;
	}
	cursor->intervals[cursor->count].t0 = t0;
	cursor->intervals[cursor->count].t1 = t1;
	cursor->intervals[cursor->count].contributors = 1;
	cursor->count++;
    }

    if (!cursor->count)
	return RT_FIELD_STATUS_OK;

    bu_sort(cursor->intervals, cursor->count,
	    sizeof(struct pnts_field_interval), pnts_interval_compare, NULL);
    merged_count = 1;
    for (i = 1; i < cursor->count; i++) {
	struct pnts_field_interval *previous =
	    &cursor->intervals[merged_count - 1];
	const struct pnts_field_interval *current = &cursor->intervals[i];

	if (current->t0 > previous->t1) {
	    cursor->intervals[merged_count] = *current;
	    merged_count++;
	    continue;
	}
	if (current->t1 > previous->t1)
	    previous->t1 = current->t1;
	previous->contributors++;
    }
    cursor->count = merged_count;
    return RT_FIELD_STATUS_OK;
}


static enum rt_field_status
pnts_cursor_next_span(const void *field_data, void *cursor_data,
	struct rt_field_span *span)
{
    const struct pnts_field_data *data =
	(const struct pnts_field_data *)field_data;
    struct pnts_field_cursor *cursor =
	(struct pnts_field_cursor *)cursor_data;
    const struct pnts_field_interval *interval;

    if (!data || !cursor || !span)
	return RT_FIELD_STATUS_INVALID;
    if (cursor->next >= cursor->count)
	return RT_FIELD_STATUS_END;

    interval = &cursor->intervals[cursor->next++];
    span->t0 = interval->t0;
    span->t1 = interval->t1;
    span->nominal_step = data->nominal_step;
    span->majorant = nextafter((fastf_t)interval->contributors, INFINITY);
    return RT_FIELD_STATUS_OK;
}


static fastf_t
pnts_particle_weight(const struct pnts_field_particle *particle,
	const point_t point)
{
    vect_t offset;
    vect_t normalized_offset;
    fastf_t normalized_squared;
    fastf_t base;

    VSUB2(offset, point, particle->center);
    VSCALE(normalized_offset, offset, particle->inverse_radius);
    normalized_squared = VDOT(normalized_offset, normalized_offset);
    if (!(normalized_squared < 1.0))
	return 0.0;
    base = 1.0 - normalized_squared;
    return base * base * base;
}


static enum rt_field_status
pnts_sample_scalar(const void *field_data, void *UNUSED(cursor_data),
	size_t channel_index, const point_t point, fastf_t *value)
{
    const struct pnts_field_data *data =
	(const struct pnts_field_data *)field_data;
    size_t i;

    if (!data || !point || !value ||
	channel_index != PNTS_DENSITY_CHANNEL)
	return RT_FIELD_STATUS_INVALID;
    *value = 0.0;
    if (!pnts_finite_vec3(point))
	return RT_FIELD_STATUS_INVALID;

    for (i = 0; i < data->count; i++) {
	*value += pnts_particle_weight(&data->particles[i], point);
    }
    return isfinite(*value) ? RT_FIELD_STATUS_OK : RT_FIELD_STATUS_RANGE;
}


static enum rt_field_status
pnts_sample_vec3(const void *field_data, void *UNUSED(cursor_data),
	size_t channel_index, const point_t point, vect_t value)
{
    const struct pnts_field_data *data =
	(const struct pnts_field_data *)field_data;
    fastf_t weight_sum = 0.0;
    size_t i;

    if (!data || !point || !value || !data->has_color ||
	channel_index != PNTS_COLOR_CHANNEL)
	return RT_FIELD_STATUS_INVALID;
    VSETALL(value, 0.0);
    if (!pnts_finite_vec3(point))
	return RT_FIELD_STATUS_INVALID;

    for (i = 0; i < data->count; i++) {
	const struct pnts_field_particle *particle = &data->particles[i];
	const fastf_t weight = pnts_particle_weight(particle, point);

	if (!(weight > 0.0))
	    continue;
	VJOIN1(value, value, weight, particle->color);
	weight_sum += weight;
    }

    if (!isfinite(weight_sum) || !pnts_finite_vec3(value)) {
	VSETALL(value, 0.0);
	return RT_FIELD_STATUS_RANGE;
    }
    if (weight_sum > 0.0)
	VSCALE(value, value, 1.0 / weight_sum);
    return RT_FIELD_STATUS_OK;
}


static enum rt_field_status
pnts_gradient_scalar(const void *field_data, void *UNUSED(cursor_data),
	size_t channel_index, const point_t point, vect_t gradient)
{
    const struct pnts_field_data *data =
	(const struct pnts_field_data *)field_data;
    size_t i;

    if (!data || !point || !gradient ||
	channel_index != PNTS_DENSITY_CHANNEL)
	return RT_FIELD_STATUS_INVALID;
    VSETALL(gradient, 0.0);
    if (!pnts_finite_vec3(point))
	return RT_FIELD_STATUS_INVALID;

    for (i = 0; i < data->count; i++) {
	const struct pnts_field_particle *particle = &data->particles[i];
	vect_t offset;
	vect_t normalized_offset;
	fastf_t normalized_squared;
	fastf_t base;
	fastf_t factor;

	VSUB2(offset, point, particle->center);
	VSCALE(normalized_offset, offset, particle->inverse_radius);
	normalized_squared = VDOT(normalized_offset, normalized_offset);
	if (!(normalized_squared < 1.0))
	    continue;
	base = 1.0 - normalized_squared;
	factor = -6.0 * base * base * particle->inverse_radius;
	VJOIN1(gradient, gradient, factor, normalized_offset);
    }
    if (!pnts_finite_vec3(gradient)) {
	VSETALL(gradient, 0.0);
	return RT_FIELD_STATUS_RANGE;
    }
    return RT_FIELD_STATUS_OK;
}


static enum rt_field_status
pnts_scalar_majorant(const void *field_data, size_t channel_index,
	fastf_t *majorant)
{
    const struct pnts_field_data *data =
	(const struct pnts_field_data *)field_data;

    if (!data || !majorant || channel_index != PNTS_DENSITY_CHANNEL)
	return RT_FIELD_STATUS_INVALID;
    *majorant = nextafter((fastf_t)data->count, INFINITY);
    return isfinite(*majorant) ? RT_FIELD_STATUS_OK : RT_FIELD_STATUS_RANGE;
}


static const struct rt_field_ops *
pnts_field_operations(void)
{
    static const struct rt_field_ops operations = {
	pnts_cursor_open,
	pnts_cursor_close,
	pnts_cursor_set_ray,
	pnts_cursor_next_span,
	pnts_sample_scalar,
	pnts_sample_vec3,
	pnts_gradient_scalar,
	pnts_scalar_majorant,
	pnts_field_data_destroy
    };
    return &operations;
}


enum rt_field_status
rt_pnts_field_open(struct rt_field **field,
	const struct rt_pnts_internal *pnts, struct bu_vls *messages)
{
    struct pnts_field_data *data;
    struct rt_field_channel channels[PNTS_MAX_CHANNELS];
    point_t bounds_min;
    point_t bounds_max;
    size_t declared_count;
    size_t renderable_count;
    size_t channel_count = 1;
    enum rt_field_status status;

    if (!field)
	return RT_FIELD_STATUS_INVALID;
    *field = NULL;
    if (!pnts || pnts->magic != RT_PNTS_INTERNAL_MAGIC) {
	pnts_field_message(messages, "invalid PNTS field source");
	return RT_FIELD_STATUS_INVALID;
    }
    if (!pnts_field_type_is_valid(pnts->type)) {
	pnts_field_message(messages, "PNTS field source has an unknown point type");
	return RT_FIELD_STATUS_INVALID;
    }
    if (!pnts->count) {
	pnts_field_message(messages, "PNTS field source has no points");
	return RT_FIELD_STATUS_INVALID;
    }
    if ((uintmax_t)pnts->count > (uintmax_t)SIZE_MAX) {
	pnts_field_message(messages, "PNTS point count exceeds addressable memory");
	return RT_FIELD_STATUS_RANGE;
    }
    declared_count = (size_t)pnts->count;

    status = pnts_validate_list(pnts, declared_count, &renderable_count,
	    messages);
    if (status != RT_FIELD_STATUS_OK)
	return status;
    if (!renderable_count) {
	pnts_field_message(messages,
		"PNTS field source has no positive-radius points");
	return RT_FIELD_STATUS_INVALID;
    }
    if (renderable_count > SIZE_MAX / sizeof(struct pnts_field_particle)) {
	pnts_field_message(messages, "PNTS particle field is too large");
	return RT_FIELD_STATUS_RANGE;
    }

    data = (struct pnts_field_data *)bu_calloc(1,
	    sizeof(struct pnts_field_data), "PNTS field data");
    data->particles = (struct pnts_field_particle *)bu_calloc(
	    renderable_count, sizeof(struct pnts_field_particle),
	    "PNTS field particles");
    data->count = renderable_count;
    data->has_color = (pnts->type & RT_PNT_TYPE_COL) != 0;

    status = pnts_copy_particles(data, pnts, bounds_min, bounds_max,
	    messages);
    if (status != RT_FIELD_STATUS_OK) {
	pnts_field_data_destroy(data);
	return status;
    }

    memset(channels, 0, sizeof(channels));
    bu_strlcpy(channels[PNTS_DENSITY_CHANNEL].name, "density",
	    sizeof(channels[PNTS_DENSITY_CHANNEL].name));
    channels[PNTS_DENSITY_CHANNEL].components = RT_FIELD_COMPONENTS_SCALAR;
    channels[PNTS_DENSITY_CHANNEL].semantic = RT_FIELD_SEMANTIC_DENSITY;
    if (data->has_color) {
	bu_strlcpy(channels[PNTS_COLOR_CHANNEL].name, "color",
		sizeof(channels[PNTS_COLOR_CHANNEL].name));
	channels[PNTS_COLOR_CHANNEL].components = RT_FIELD_COMPONENTS_VEC3;
	channels[PNTS_COLOR_CHANNEL].semantic = RT_FIELD_SEMANTIC_COLOR;
	channel_count++;
    }

    status = rt_field_backend_create(field, pnts_field_operations(), data,
	    channels, channel_count, bounds_min, bounds_max);
    if (status != RT_FIELD_STATUS_OK) {
	pnts_field_data_destroy(data);
	pnts_field_message(messages,
		"renderer-neutral field wrapper rejected the PNTS backend");
	return status;
    }
    return RT_FIELD_STATUS_OK;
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
