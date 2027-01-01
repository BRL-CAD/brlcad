/*                     B R E P _ L O C A L . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
#ifndef LIBGED_BOT_BREP_LOCAL_H
#define LIBGED_BOT_BREP_LOCAL_H

#include "common.h"
#include <climits>
#include <map>
#include <set>
#include "./brep_fit.h"

// A chart boundary may run along an input edge, half an edge, or
// from a midpoint to a triangle center. Trace it on the common
// subdivision into three kites per triangle. Never infer the side
// of a thin wall from a nearest surface point.
class bot_chart_trace {
    using Side = std::pair<int,int>;
    std::vector<ON_3dPoint> points;
    std::map<Side,int> midpoints;
    std::vector<std::array<int,4>> cells;
    std::map<Side,int> left;
    ON_RTree index;

public:
    bool build(const bot_shell &mesh)
    {
	// Each triangle adds a center and at most three edge midpoints.
	if (!points.empty() || mesh.points.size() > INT_MAX || mesh.faces.size() > (INT_MAX-mesh.points.size())/4)
	    return false;
	points = mesh.points;
	for (const auto &t : mesh.faces) {
	    const int center = int(points.size());
	    points.push_back((points[t[0]] + points[t[1]] + points[t[2]]) / 3.0);
	    int mid[3];
	    for (int i = 0; i < 3; ++i) {
		const int a = t[i], b = t[(i+1)%3];
		auto [it,fresh] = midpoints.emplace(std::minmax(a,b), int(points.size()));
		if (fresh)
		    points.push_back((points[a]+points[b])/2);
		mid[i] = it->second;
	    }
	    for (int i = 0; i < 3; ++i) {
		std::array<int,4> q = {t[i], mid[i], center, mid[(i+2)%3]};
		for (int j = 0; j < 4; ++j)
		    if (!left.emplace(Side{q[j],q[(j+1)%4]},int(cells.size())).second)
			return false;
		cells.push_back(q);
	    }
	}
	for (size_t i = 0; i < points.size(); ++i)
	    if (!index.Insert(points[i], points[i], int(i)))
		return false;
	return true;
    }

private:
    int vertex(const ON_3dPoint &p, double tol) const
    {
	ON_SimpleArray<int> hits;
	const ON_3dVector delta(tol,tol,tol);
	if (!index.Search(p-delta,p+delta,hits))
	    return -1;
	int found = -1;
	for (int i = 0; i < hits.Count(); ++i) {
	    if (points[hits[i]].DistanceTo(p) > tol)
		continue;
	    if (found >= 0)
		return -1;
	    found = hits[i];
	}
	return found;
    }

    // A matched point must be unique, and the rim must be a union
    // of simple oriented loops. A pinch or curved cut requires a
    // different repair.
    bool boundary(std::set<Side> &rim, std::set<int> &ends, const ON_Brep &b,
	    const std::set<int> &remove, double tol) const
    {
	for (int i : remove) {
	    if (i < 0 || i >= b.m_F.Count())
		return false;
	    const auto &face = b.m_F[i];
	    for (int j = 0; j < face.LoopCount(); ++j) {
		const auto &loop = *face.Loop(j);
		for (int k = 0; k < loop.TrimCount(); ++k) {
		    const auto &trim = *loop.Trim(k);
		    const auto *edge = trim.Edge();
		    if (!edge || edge->TrimCount() != 2)
			return false;
		    if (remove.count(edge->Trim(edge->Trim(0) == &trim ? 1 : 0)->FaceIndexOf()))
			continue;
		    if (!edge->IsLinear(tol))
			return false;
		    int a = vertex(b.m_V[trim.m_vi[0]].point,tol);
		    int c = vertex(b.m_V[trim.m_vi[1]].point,tol);
		    if (face.m_bRev)
			std::swap(a,c);
		    if (a < 0 || c < 0 || !ends.insert(a).second)
			return false;
		    const auto it = midpoints.find(std::minmax(a,c));
		    if (it != midpoints.end()) {
			rim.emplace(a,it->second);
			rim.emplace(it->second,c);
		    } else {
			rim.emplace(a,c);
		    }
		}
	    }
	}
	return !rim.empty();
    }

    // Follow the oriented side of every cut. Reaching the reverse
    // side by another path would not define a region on this mesh.
    bool flood(std::vector<bool> &used, const std::set<Side> &rim) const
    {
	std::vector<int> region;
	auto add = [&](Side side) {
	    const auto it = left.find(side);
	    if (it == left.end())
		return false;
	    const int id = it->second;
	    if (!used[id]) {
		used[id] = true;
		region.push_back(id);
	    }
	    return true;
	};
	for (auto side : rim)
	    if (!add(side))
		return false;
	for (size_t i = 0; i < region.size(); ++i) {
	    const auto &q = cells[region[i]];
	    for (int j = 0; j < 4; ++j) {
		const int a = q[j], c = q[(j+1)%4];
		if (rim.count({c,a}) || (!rim.count({a,c}) && !add({c,a})))
		    return false;
	    }
	}
	return true;
    }

public:
    bool extract(bot_shell &part, const ON_Brep &b, const std::set<int> &remove, double tol) const
    {
	std::set<Side> rim;
	std::set<int> ends;
	std::vector<bool> used(cells.size());
	if (!boundary(rim, ends, b, remove, tol) || !flood(used, rim))
	    return false;

	// Restore whole input triangles wherever possible. At a cut
	// through a kite, both neighbors must keep its midpoints, even
	// when the cut itself ends at the triangle center.
	for (size_t i = 0; i < cells.size(); i += 3) {
	    if (used[i] && used[i+1] && used[i+2])
		continue;
	    for (int j = 0; j < 3; ++j) {
		if (used[i+j]) {
		    ends.insert(cells[i+j][1]);
		    ends.insert(cells[i+j][3]);
		}
	    }
	}
	std::map<int,int> local;
	auto emit = [&](int a, int c, int d) {
	    std::array<int,3> t = {a,c,d};
	    for (int &v : t) {
		auto [it, fresh] = local.emplace(v,int(part.points.size()));
		if (fresh)
		    part.points.push_back(points[v]);
		v = it->second;
	    }
	    part.faces.push_back(t);
	};
	for (size_t i = 0; i < cells.size(); i += 3) {
	    if (used[i] && used[i+1] && used[i+2]) {
		if (!ends.count(cells[i][1]) && !ends.count(cells[i+1][1]) && !ends.count(cells[i+2][1])) {
		    emit(cells[i][0],cells[i+1][0],cells[i+2][0]);
		    continue;
		}
		for (int j = 0; j < 3; ++j) {
		    const auto &q = cells[i+j];
		    const int next = cells[i+(j+1)%3][0];
		    if (ends.count(q[1])) {
			emit(q[0],q[1],q[2]);
			emit(q[1],next,q[2]);
		    } else {
			emit(q[0],next,q[2]);
		    }
		}
	    } else {
		for (int j = 0; j < 3; ++j) {
		    if (!used[i+j])
			continue;
		    const auto &q = cells[i+j];
		    emit(q[0],q[1],q[2]);
		    emit(q[0],q[2],q[3]);
		}
	    }
	}
	return !part.faces.empty();
    }
};

#endif

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
