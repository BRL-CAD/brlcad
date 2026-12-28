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

struct moving_plane_patch;
struct rt_brep_shot_trace;
struct soltab;

// The cache belongs to one replay of one prepared solid.
class moving_plane_audit {
    std::map<size_t, std::shared_ptr<moving_plane_patch>> patches;
public:
    bool report(const struct soltab *solid, const point_t origin,
	    const vect_t direction, const rt_brep_shot_trace &trace);
};

int moving_plane_test();

#endif
