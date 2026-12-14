/*                      I N T E R I O R . H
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
/** @addtogroup libanalyze
 * @{ */
/** @file analyze/interior.h
 *
 * Ray-sampled construction of the empty space enclosed by evaluated
 * BRL-CAD geometry around a seed point, such as the air inside a vehicle
 * compartment.
 */

#ifndef ANALYZE_INTERIOR_H
#define ANALYZE_INTERIOR_H

#include "common.h"

#include <stddef.h>

#include "vmath.h"
#include "analyze/defines.h"

__BEGIN_DECLS

#define ANALYZE_INTERIOR_DEFAULT_MAX_ESCAPE 0.25
#define ANALYZE_INTERIOR_DEFAULT_MAX_VOXELS 16777216
#define ANALYZE_INTERIOR_DEFAULT_SAMPLES 2
#define ANALYZE_INTERIOR_DEFAULT_SMOOTHING 10

struct db_i;

/** Sampling and closure controls for analyze_interior(). */
struct analyze_interior_params {
    /** Edge length (mm) of the cubic sampling cells.  Zero selects the
     * smallest size that keeps the grid within max_voxels. */
    fastf_t voxel_size;

    /** Width (mm) of the widest gap, hole, or seam to close.  The interior
     * does not grow through such an opening into wider space beyond it,
     * and caps it where it is narrowest.  Values below two cells are raised
     * to two cells, the narrowest opening sampling can tell apart from a
     * leak where sampled walls meet.  Zero selects that minimum. */
    fastf_t gap_size;

    /** Largest fraction, between zero and one, of the rays cast in every
     * direction from a point that may escape the object for the point to
     * count as enclosed.  The enclosed space joined to the seed is the
     * interior's core; windows and other wide openings, where about half
     * of the rays escape, are capped where narrowest between the core and
     * the exterior. */
    fastf_t max_escape;

    /** Upper bound on the number of sampling cells. */
    size_t max_voxels;

    /** Rays per cell edge along each axis; each cell column is sampled by
     * samples * samples rays per axis. */
    int samples;

    /** Constrained smoothing passes.  Zero returns the exact cell boundary. */
    int smoothing;

    /** Treat air regions as obstacles rather than empty space. */
    int use_air;

    /** Emit progress diagnostics when non-zero. */
    int verbosity;
};

#define ANALYZE_INTERIOR_PARAMS_DEFAULT { \
    0.0, \
    0.0, \
    ANALYZE_INTERIOR_DEFAULT_MAX_ESCAPE, \
    ANALYZE_INTERIOR_DEFAULT_MAX_VOXELS, \
    ANALYZE_INTERIOR_DEFAULT_SAMPLES, \
    ANALYZE_INTERIOR_DEFAULT_SMOOTHING, \
    0, \
    0 \
}

enum analyze_interior_status {
    ANALYZE_INTERIOR_OK = 0,
    ANALYZE_INTERIOR_INVALID_INPUT = 1,
    ANALYZE_INTERIOR_PREP_FAILED = 2,
    /** The seed lies outside the object's bounding box. */
    ANALYZE_INTERIOR_SEED_OUTSIDE = 3,
    /** The seed lies within material. */
    ANALYZE_INTERIOR_SEED_SOLID = 4,
    /** The space around the seed is not enclosed: more than max_escape of
     * the rays from it escape the object. */
    ANALYZE_INTERIOR_ESCAPED = 5,
    /** The grid would exceed max_voxels, or allocation failed. */
    ANALYZE_INTERIOR_MEMORY_LIMIT = 6,
    /** No enclosed space around the seed is wider than the gap closure,
     * or wide enough to represent. */
    ANALYZE_INTERIOR_NO_VOLUME = 7
};

/** Output of analyze_interior(). */
struct analyze_interior_result {
    /** Closed, outward-oriented triangle mesh of the interior space. */
    point_t *vertices;
    size_t num_vertices;
    int *faces;
    size_t num_faces;

    /** Volume (mm^3) enclosed by the mesh. */
    fastf_t volume;

    /** Cell size (mm) and gap closure (mm) actually applied. */
    fastf_t voxel_size;
    fastf_t gap_size;

    /** Fraction of the rays cast in every direction from the seed that
     * escape the object. */
    fastf_t escape;

    /** Approximate width (mm) and location of the widest opening capped
     * between the interior and the exterior, zero when it is sealed. */
    fastf_t opening;
    point_t opening_point;

    /** On ANALYZE_INTERIOR_SEED_SOLID, the region containing the seed. */
    char *seed_region;
};

#define ANALYZE_INTERIOR_RESULT_INIT { NULL, 0, NULL, 0, 0.0, 0.0, 0.0, 0.0, 0.0, VINIT_ZERO, NULL }

/**
 * Construct the empty space of @p object that contains @p seed.
 *
 * The object is sampled with axis-aligned rays onto a grid of cubic cells.
 * The enclosed space around the seed is grown in competition with the
 * space outside the object, so that every opening between them is capped
 * at its narrowest cross-section.  The mesh stays clear of every cell in
 * which sampling found material, so it does not overlap the object.
 *
 * On return, @p result holds the applied cell size and gap closure, the
 * seed's escape fraction, and the widest opening capped; on success it
 * also holds the mesh, which the caller releases with
 * analyze_interior_result_free().
 */
ANALYZE_EXPORT extern enum analyze_interior_status
analyze_interior(struct analyze_interior_result *result, const char *object,
		 struct db_i *dbip, const point_t seed,
		 const struct analyze_interior_params *params);

/** Release memory held by @p result and reset it to empty. */
ANALYZE_EXPORT extern void
analyze_interior_result_free(struct analyze_interior_result *result);

__END_DECLS

#endif /* ANALYZE_INTERIOR_H */

/** @} */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
