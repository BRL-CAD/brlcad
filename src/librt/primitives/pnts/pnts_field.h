/*                     P N T S _ F I E L D . H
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
/** @file primitives/pnts/pnts_field.h
 *
 * Private renderer-neutral field adapter for PNTS objects.
 */

#ifndef LIBRT_PRIMITIVES_PNTS_FIELD_H
#define LIBRT_PRIMITIVES_PNTS_FIELD_H

#include "common.h"

#include "rt/field.h"

__BEGIN_DECLS

struct bu_vls;
struct rt_pnts_internal;

/**
 * Open an immutable volumetric view of a PNTS object.
 *
 * Each positive-radius point contributes the unit-peak compact kernel
 * (1 - squared_distance / squared_radius)^3 inside its support sphere.
 * Point colors, when present, form a kernel-weighted color channel.  The
 * field copies the canonical position, effective radius, and color of every
 * contributing point; pnts is read only during this call and may be released
 * after success.  This adapter is opt-in through the field API and does not
 * alter ordinary PNTS sphere-surface tracing.
 */
extern enum rt_field_status rt_pnts_field_open(struct rt_field **field,
	const struct rt_pnts_internal *pnts, struct bu_vls *messages);

__END_DECLS

#endif /* LIBRT_PRIMITIVES_PNTS_FIELD_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
