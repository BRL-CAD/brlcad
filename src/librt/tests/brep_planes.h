/*                    B R E P _ P L A N E S . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#ifndef LIBRT_TESTS_BREP_PLANES_H
#define LIBRT_TESTS_BREP_PLANES_H

#include <map>
#include <memory>
#include <vector>

#include "../librt_private.h"

struct moving_plane_patch;

struct moving_plane_candidate {
    double t, u, v;
};

// The cache belongs to one replay of one prepared solid.
class moving_plane_audit {
    std::map<int, std::shared_ptr<moving_plane_patch>> patches;
public:
    const moving_plane_patch &patch_for(const brep_surface_span &span);
    bool report(const struct soltab *solid, const point_t origin,
	    const vect_t direction, const rt_brep_shot_trace &trace);
};

// Roots are valid for one shot, including any deferred fold retry.
class moving_plane_guide final : public rt_brep_isolation_guide {
    moving_plane_audit &audit;
    std::map<int, std::vector<moving_plane_candidate>> roots;
public:
    explicit moving_plane_guide(moving_plane_audit &cache) : audit(cache) {}
    size_t spans() const { return roots.size(); }
    bool seed(const brep_surface_span &span, const ON_Ray &ray,
	    const double *lower, const double *upper, double *uv) override;
};

int moving_plane_test();

#endif
