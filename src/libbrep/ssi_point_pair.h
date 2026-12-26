/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_SSI_POINT_PAIR_H
#define LIBBREP_SSI_POINT_PAIR_H

#include "common.h"

#include <algorithm>
#include <tuple>
#include <vector>


struct SSIPointPair {
    int indexA;
    int indexB;
    double distance3d;
    double parameter_distance;

    static bool parameter_order(const SSIPointPair &a, const SSIPointPair &b)
    {
	return std::tie(a.parameter_distance, a.distance3d, a.indexA, a.indexB) <
	    std::tie(b.parameter_distance, b.distance3d, b.indexA, b.indexB);
    }
};


// Closeness within a tolerance is not transitive. Sort by model
// distance first, then prefer short steps in both parameter spaces
// within one tolerance of the nearest remaining pair.
static void
order_ssi_point_pairs(std::vector<SSIPointPair> &pairs, double tolerance)
{
    std::sort(pairs.begin(), pairs.end(),
	[](const SSIPointPair &a, const SSIPointPair &b) {
	    return a.distance3d < b.distance3d;
	});
    for (auto first = pairs.begin(); first != pairs.end();) {
	auto last = first + 1;
	while (last != pairs.end() && last->distance3d - first->distance3d <= tolerance)
	    ++last;
	std::sort(first, last, SSIPointPair::parameter_order);
	first = last;
    }
}


#endif /* LIBBREP_SSI_POINT_PAIR_H */
