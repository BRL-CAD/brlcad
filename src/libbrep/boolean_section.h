/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_SECTION_H
#define LIBBREP_BOOLEAN_SECTION_H

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <vector>

#include "brep.h"


// IsValid accepts the tolerances recorded by the builder.  Measure the
// physical gap independently on valid solids, including reversed trims.
inline double
boolean_maximum_trim_gap(const ON_Brep &solid)
{
    double worst = 0.0;
    for (int i = 0; i < solid.m_T.Count(); ++i) {
	const ON_BrepTrim &trim = solid.m_T[i];
	const ON_BrepEdge *edge = trim.Edge();
	if (!edge)
	    continue; // Singular trims have no corresponding model edge.
	const ON_Surface *surface = trim.Face()->SurfaceOf();
	for (int end = 0; end < 2; ++end) {
	    const ON_3dPoint uv = trim.PointAt(trim.Domain()[end]);
	    const ON_3dPoint model = surface->PointAt(uv.x, uv.y);
	    const int edge_end = trim.m_bRev3d ? 1 - end : end;
	    worst = std::max(worst, model.DistanceTo(edge->PointAt(edge->Domain()[edge_end])));
	}
    }
    return worst;
}


// Each face can introduce additional vertices when it clips a section.
// Agree on their order in the original model curve's normalized domain
// before either face creates output edges.
class BooleanSectionPartition {
    struct Break {
	unsigned starts = 0;
	unsigned ends = 0;
	double parameter = 0.0;

	unsigned Sides() const { return starts | ends; }
    };
    std::map<double, Break> m_breaks;

public:
    void Add(int side, const ON_Interval &span)
    {
	m_breaks[span.Min()].starts |= 1u << side;
	m_breaks[span.Max()].ends |= 1u << side;
    }

    void Resolve(const ON_Curve &curve, double tolerance, double fraction)
    {
	if (m_breaks.size() < 2)
	    return;

	const ON_Interval domain = curve.Domain();
	const double limit = std::min(tolerance,
	    fraction * curve.BoundingBox().Diagonal().Length());
	auto close = [&](double a, double b, double clearance) {
	    return b - a < fraction * clearance &&
		curve.PointAt(domain.ParameterAt(a)).DistanceTo(
		    curve.PointAt(domain.ParameterAt(b))) <= limit;
	};

	// Only reconcile isolated pairs from opposite sides.  Two distinct
	// vertices on one face bound a real interval, however small it is.
	for (auto it = m_breaks.begin(); it != m_breaks.end(); ) {
	    auto first = it++;
	    const double left = first == m_breaks.begin() ?
		1.0 : first->first - std::prev(first)->first;
	    if (it != m_breaks.end() && !(first->second.Sides() & it->second.Sides())) {
		const auto after = std::next(it);
		const double right = after == m_breaks.end() ?
		    1.0 : after->first - it->first;
		if (close(first->first, it->first, std::min(left, right)))
		    ++it;
	    }

	    // A near-complete cut can terminate a little short of its
	    // endpoint after numerical clipping.  Retain a true endpoint
	    // when present, and never extend past another retained cut.
	    const auto last = std::prev(it);
	    double t = ON_Interval(first->first, last->first).Mid();
	    if (first == m_breaks.begin() && it != m_breaks.end() &&
		close(0.0, first->first, it->first - last->first))
		t = 0.0;
	    else if (it == m_breaks.end() && first != m_breaks.begin() &&
		close(last->first, 1.0, left))
		t = 1.0;
	    first->second.parameter = last->second.parameter = t;
	}
    }

    std::vector<double> Parameters(const ON_Interval &span) const
    {
	std::vector<double> cuts;
	for (auto it = m_breaks.lower_bound(span.Min());
	     it != m_breaks.end() && it->first <= span.Max(); ++it) {
	    // Only propagate interior subdivisions.  An unmatched end of
	    // coverage may need a separate connection to a source edge.
	    if (it->first > span.Min() && it->first < span.Max() &&
		!(it->second.starts & it->second.ends))
		continue;
	    const double t = it->second.parameter;
	    if (cuts.empty() || t > cuts.back())
		cuts.push_back(t);
	}
	if (span.IsDecreasing())
	    std::reverse(cuts.begin(), cuts.end());
	return cuts;
    }
};

#endif
