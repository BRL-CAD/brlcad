/*                 S U R F A C E T R E E _ K N O T S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <cmath>
#include <cstdio>
#include <list>
#include <memory>
#include <vector>

#include "bu/app.h"
#include "bu/cv.h"
#include "brep.h"
#include "brep/surfacetree.h"


// The parameter aspect ratio alone would force three levels of splitting.
// Moving the fourth corner out of plane must disable the affine shortcut.
static bool
check_bilinear_patch(double lift, bool expect_single_leaf)
{
    constexpr double width = 64.0;
    constexpr int depth = 3;
    ON_NurbsSurface patch(3, false, 2, 2, 2, 2);
    if (!patch.MakeClampedUniformKnotVector(0, width) ||
	    !patch.MakeClampedUniformKnotVector(1) ||
	    !patch.SetCV(0, 0, ON_3dPoint::Origin) ||
	    !patch.SetCV(1, 0, ON_3dPoint(width, 0, 0)) ||
	    !patch.SetCV(0, 1, ON_3dPoint(0, 1, 0)) ||
	    !patch.SetCV(1, 1, ON_3dPoint(width, 1, lift)))
	return false;
    ON_Brep brep;
    ON_BrepFace *face = brep.NewFace(patch);
    if (!face)
	return false;
    // This quartic stays in the unit V interval: its height is
    // t(1-t) [2 - 7t(1-t)]. Its control box extends below zero.
    ON_NurbsCurve bottom(2, false, 5, 5);
    if (!bottom.MakeClampedUniformKnotVector(1.0))
	return false;
    const double heights[] = {0.0, 0.5, -0.5, 0.5, 0.0};
    for (int i = 0; i < bottom.CVCount(); ++i) {
	if (!bottom.SetCV(i, ON_3dPoint(width * i / bottom.Degree(), heights[i], 0)))
	    return false;
    }
    if (!brep.SetTrimCurve(brep.m_T[0], brep.AddTrimCurve(bottom.DuplicateCurve())))
	return false;
    brlcad::SurfaceTree tree(face, true, depth);
    if (!tree.Valid())
	return false;
    const auto *root = tree.getRootNode();
    return root->m_v.Min() >= patch.Domain(1).Min() &&
	(root->childCount() == 0) == expect_single_leaf &&
	root->m_ctree && root->m_node.IsPointIn(patch.PointAt(width, 1.0));
}


static bool
check_extrusion(const ON_Surface &surface, int ruling)
{
    ON_Brep brep;
    const auto *face = brep.NewFace(surface);
    if (!face)
	return false;
    constexpr int depth = 2;
    brlcad::SurfaceTree tree(face, true, depth);
    if (!tree.Valid())
	return false;
    std::list<const brlcad::BBNode *> leaves;
    tree.getLeaves(leaves);
    if (leaves.size() < 2)
	return false;
    for (const auto *leaf : leaves) {
	const ON_Interval &span = ruling ? leaf->m_v : leaf->m_u;
	if (span != surface.Domain(ruling))
	    return false;
	const ON_3dPoint seed = surface.PointAt(leaf->m_u.Mid(), leaf->m_v.Mid());
	if (!leaf->m_node.IsPointIn(seed) ||
		seed.DistanceTo(leaf->m_estimate) > ON_ZERO_TOLERANCE)
	    return false;
    }
    return true;
}


static bool
check_extrusions()
{
    // Long rulings would trigger aspect-ratio splits in the general path.
    constexpr double length = 128.0;
    ON_NurbsSurface strip(3, false, 3, 2, 4, 2);
    if (!strip.MakeClampedUniformKnotVector(0) ||
	    !strip.MakeClampedUniformKnotVector(1, length))
	return false;
    for (int i = 0; i < strip.CVCount(0); ++i) {
	const ON_3dPoint p(i, i*i, 0);
	if (!strip.SetCV(i, 0, p) ||
		!strip.SetCV(i, 1, p + length*ON_3dVector::ZAxis))
	    return false;
    }
    ON_RevSurface cylinder;
    cylinder.m_curve = new ON_LineCurve(ON_3dPoint(1, 0, 0), ON_3dPoint(1, 0, length));
    cylinder.m_axis = ON_Line(ON_3dPoint::Origin, ON_3dPoint(0, 0, 1));
    cylinder.m_t = cylinder.m_angle = ON_Interval(0, ON_PI);
    return check_extrusion(strip, 1) && strip.Transpose() &&
	check_extrusion(strip, 0) && check_extrusion(cylinder, 1) &&
	cylinder.Transpose() && check_extrusion(cylinder, 0);
}


// The line parallel to the patch lies inside its AABB throughout.
// Boundary contacts, coplanar rays and distant crossings must survive.
static bool
check_normal_slab(bool rational, double translation)
{
    const int order = rational ? 3 : 2;
    ON_NurbsSurface patch(3, rational, order, order, order, order);
    if (!patch.MakeClampedUniformKnotVector(0) ||
	    !patch.MakeClampedUniformKnotVector(1))
	return false;
    for (int i = 0; i < order; ++i) {
	for (int j = 0; j < order; ++j) {
	    const double x = (double)i / (order - 1);
	    const double y = (double)j / (order - 1);
	    const double w = rational ? 1.0 + x * y : 1.0;
	    const double X = x + translation, Z = x - translation;
	    if (!patch.SetCV(i, j, ON_4dPoint(w*X, w*y, w*Z, w)))
		return false;
	}
    }
    ON_Brep brep;
    const auto *face = brep.NewFace(patch);
    if (!face)
	return false;
    brlcad::SurfaceTree tree(face, true, 0);
    if (!tree.Valid())
	return false;
    const auto *leaf = tree.getRootNode();
    if (!leaf->isLeaf() || !leaf->m_ctree)
	return false;
    Serializer serializer;
    leaf->serialize(serializer);
    bu_external bytes = serializer.take();
    std::unique_ptr<brlcad::BBNode> cached;
    {
	Deserializer reader(bytes);
	cached.reset(brlcad::BBNode::deserializeTree(reader, *leaf->m_ctree));
    }
    bu_free_external(&bytes);
    const bool enabled = brlcad::SurfaceTree::NormalSlabsEnabled();
    const ON_3dPoint offset(translation + 0.25, 0.5, 0.75 - translation);
    const brlcad::BBNode *nodes[] = {leaf, cached.get()};
    for (const auto *node : nodes) {
	if (!node || (node->m_normal_extent > 0.0f) != enabled ||
		!node->m_node.IsPointIn(offset))
	    return false;
	const auto intersects = [node](ON_3dPoint origin, ON_3dVector direction) {
	    std::list<const brlcad::BBNode *> hits;
	    return node->intersectsHierarchy(ON_Ray(origin, direction), hits);
	};
	if (intersects(offset, ON_3dVector::YAxis) == enabled)
	    return false;
	// Move to the edge of the allowed box padding in opposite axes.
	// The signed normal displacement exceeds one axis tolerance.
	const ON_3dPoint center = patch.PointAt(0.5, 0.5);
	const double pad = BREP_EDGE_MISS_TOLERANCE;
	if (!intersects(center + ON_3dVector(pad, 0.0, -pad), ON_3dVector::YAxis))
	    return false;
	for (double u : {0.0, 0.5, 1.0}) {
	    for (double v : {0.0, 0.5, 1.0}) {
		const ON_3dPoint point = patch.PointAt(u, v);
		constexpr double distance = 1.0e10;
		for (const auto &dir : {ON_3dVector::YAxis, ON_3dVector::ZAxis,
			    ON_3dVector(1.0, 0.0, 1.0)}) {
		    if (!intersects(point, dir) ||
			    !intersects(point + distance * dir, -dir) ||
			    !intersects(point - distance * dir, dir))
			return false;
		}
	    }
	}
    }
    return true;
}


int
main(int UNUSED(argc), const char **argv)
{
    bu_setprogname(argv[0]);
    for (double translation : {0.0, 1.0e6}) {
	if (!check_normal_slab(false, translation) ||
		!check_normal_slab(true, translation)) {
	    std::printf("FAIL: projected leaf bounds at %g\n", translation);
	    return 1;
	}
    }
    if (!check_extrusions()) {
	std::printf("FAIL: extrusion and cylinder subdivision\n");
	return 1;
    }
    if (!check_bilinear_patch(0.0, true) || !check_bilinear_patch(1.0, false)) {
	std::printf("FAIL: affine and twisted patch subdivision\n");
	return 1;
    }
    ON_NurbsSurface surface(3, false, 3, 3, 8, 7);
    if (!surface.MakeClampedUniformKnotVector(0) ||
	    !surface.MakeClampedUniformKnotVector(1)) {
	std::printf("FAIL: knot vector construction\n");
	return 1;
    }
    const ON_Interval domain[2] = {surface.Domain(0), surface.Domain(1)};
    for (int u = 0; u < surface.CVCount(0); ++u) {
	for (int v = 0; v < surface.CVCount(1); ++v) {
	    const double uf = (double)u / (surface.CVCount(0) - 1);
	    const double vf = (double)v / (surface.CVCount(1) - 1);
	    const double x = domain[0].ParameterAt(uf);
	    const double y = domain[1].ParameterAt(vf);
	    const double z = 0.05 * std::sin(0.7 * u) * std::cos(0.6 * v);
	    if (!surface.SetCV(u, v, ON_3dPoint(x, y, z))) {
		std::printf("FAIL: control point construction\n");
		return 1;
	    }
	}
    }
    if (!surface.IsValid()) {
	std::printf("FAIL: invalid test surface\n");
	return 1;
    }

    ON_Brep brep;
    ON_BrepFace *face = brep.NewFace(surface);
    if (!face) {
	std::printf("FAIL: face construction\n");
	return 1;
    }
    brlcad::SurfaceTree tree(face, false, 0);
    if (!tree.Valid()) {
	std::printf("FAIL: depth-zero SurfaceTree construction reason=%d\n",
	    (int)tree.Failure());
	return 1;
    }

    const ON_Surface *tree_surface = face->SurfaceOf();
    std::vector<double> spans[2];
    size_t expected_leaves = 1;
    for (int direction = 0; direction < 2; ++direction) {
	const int span_count = tree_surface->SpanCount(direction);
	if (span_count < 2) {
	    std::printf("FAIL: direction %d has only %d spans\n", direction,
		span_count);
	    return 1;
	}
	spans[direction].resize((size_t)span_count + 1);
	if (!tree_surface->GetSpanVector(direction,
		spans[direction].data())) {
	    std::printf("FAIL: direction %d span extraction\n", direction);
	    return 1;
	}
	expected_leaves *= (size_t)span_count;
    }

    std::list<const brlcad::BBNode *> leaves;
    tree.getLeaves(leaves);
    if (leaves.size() != expected_leaves) {
	std::printf("FAIL: depth-zero leaves=%zu expected=%zu\n", leaves.size(),
	    expected_leaves);
	return 1;
    }
    for (std::list<const brlcad::BBNode *>::const_iterator leaf = leaves.begin();
	    leaf != leaves.end(); ++leaf) {
	const ON_Interval interval[2] = {(*leaf)->m_u, (*leaf)->m_v};
	for (int direction = 0; direction < 2; ++direction) {
	    for (size_t split = 1;
		    split + 1 < spans[direction].size(); ++split) {
		const double knot = spans[direction][split];
		if (knot > interval[direction].Min() &&
			knot < interval[direction].Max()) {
		    std::printf("FAIL: leaf crosses direction %d knot %.17g "
			"in [%.17g %.17g]\n", direction, knot,
			interval[direction].Min(), interval[direction].Max());
		    return 1;
		}
	    }
	}
    }
    std::printf("SurfaceTree structural knots: spans=%d/%d leaves=%zu "
	"adaptive-depth=0\n", tree_surface->SpanCount(0),
	tree_surface->SpanCount(1), leaves.size());
    return 0;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
