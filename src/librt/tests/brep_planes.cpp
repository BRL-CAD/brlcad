/*                 B R E P _ P L A N E S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

/** @file brep_planes.cpp
 *
 * Diagnostic line intersections via moving planes (Xiao, Buse and Cirak,
 * arXiv:1902.01814; homogeneous Bernstein construction from Xiao, Sabin
 * and Cirak, arXiv:1810.07982, section 2.2.2).  Numerical ranks are
 * hypotheses.  Neither an empty spectrum nor a small residual proves
 * completeness of a ray partition.
 */

#include "common.h"

#include <Eigen/Eigenvalues>
#include <Eigen/SVD>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

#include "brep.h"
#include "raytrace.h"
#include "../librt_private.h"
#include "../primitives/brep/brep_local.h"
#include "brep_planes.h"

using Eigen::MatrixXd;
using Eigen::Vector4d;
using SVD = Eigen::JacobiSVD<MatrixXd>;

namespace {

// Bound dense work by the product, so high-degree ruled spans still fit.
// At this limit the coefficient matrix is 384 x 512.
constexpr int max_degree_product = 64;
constexpr double rank_tol = 1.e-12;
// Admit nearly real split roots for geometric validation near a double root.
constexpr double candidate_tol = 1.e-7;
constexpr double residual_tol = 1.e-9;
constexpr double linear_tol = residual_tol / 10;
constexpr double roundoff_ulps = 128;
constexpr double max_certificate_radius = 0.5;

double
choose(int n, int k)
{
    double c = 1.0;
    for (int i = 1; i <= k; ++i)
	c *= double(n + 1 - i) / i;
    return c;
}


double
product(int p, int i, int a, int k)
{
    return choose(p, i) * choose(a, k) / choose(p + a, i + k);
}


// Eliminate columns in ker(B).  A left solution must annihilate A ker(B),
// so project onto its orthogonal complement before reducing B again.
// This also handles the rectangular parameter-shift problems.
bool
spectrum(MatrixXd A, MatrixXd B, std::vector<double> &values)
{
    if (!A.allFinite() || !B.allFinite())
	return false;
    while (A.rows() && A.cols() >= A.rows()) {
	SVD b(B, Eigen::ComputeFullV);
	if (b.info() != Eigen::Success)
	    return false;
	b.setThreshold(rank_tol);
	const auto rank = b.rank();
	if (rank == B.cols())
	    break;
	const MatrixXd constraints = A * b.matrixV().rightCols(B.cols() - rank);
	SVD c(constraints, Eigen::ComputeFullU);
	if (c.info() != Eigen::Success)
	    return false;
	// The constrained block itself can consist entirely of roundoff.
	const auto used = (c.singularValues().array() > rank_tol * A.norm()).count();
	const auto remaining = A.rows() - used;
	if (!remaining)
	    return true;
	if (remaining > rank)
	    return false;
	const auto left = c.matrixU().rightCols(remaining).transpose();
	const auto right = b.matrixV().leftCols(rank);
	A = (left * A * right).eval();
	B = (left * B * right).eval();
    }
    if (!A.rows() || A.rows() != A.cols() || !A.allFinite() || !B.allFinite())
	return false;
    Eigen::GeneralizedEigenSolver<MatrixXd> solver;
    solver.compute(A, B, false);
    if (solver.info() != Eigen::Success)
	return false;
    for (Eigen::Index i = 0; i < A.rows(); ++i) {
	const double beta = solver.betas()[i];
	if (!std::isfinite(beta) || ZERO(beta))
	    return false;
	const auto value = solver.alphas()[i] / beta;
	if (!std::isfinite(value.real()) || !std::isfinite(value.imag()))
	    return false;
	if (std::abs(value.imag()) <= candidate_tol)
	    values.push_back(value.real());
    }
    return true;
}


// On Bernstein basis vectors, (k+1) B_{k+1} = u ((d-k) B_k + (k+1) B_{k+1}).
// Apply this shift to the entire left kernel, including multiple preimages.
// The two coordinate lists are paired only by re-evaluation on the patch.
bool
parameters(const MatrixXd &basis, int degree, int stride, std::vector<double> &values)
{
    const auto rows = basis.rows() / (degree + 1) * degree;
    MatrixXd numerator(rows, basis.cols()), denominator(rows, basis.cols());
    Eigen::Index row = 0;
    for (Eigen::Index i = 0; i < basis.rows(); ++i) {
	const int k = int(i / stride % (degree + 1));
	if (k == degree)
	    continue;
	numerator.row(row) = (k + 1) * basis.row(i + stride);
	denominator.row(row) = (degree - k) * basis.row(i) + numerator.row(row);
	++row;
    }
    if (basis.cols() == 1) {
	const double norm = denominator.squaredNorm();
	if (norm <= rank_tol * rank_tol)
	    return false;
	values.push_back(numerator.cwiseProduct(denominator).sum() / norm);
	return true;
    }
    return spectrum(numerator.transpose(), denominator.transpose(), values);
}

} // namespace


struct moving_plane_patch {
    ON_3dPoint center;
    double scale;
    int p, q;
    int a = 0, b = 0;
    MatrixXd planes;

    moving_plane_patch(const ON_BezierSurface &patch, const ON_BoundingBox &box)
	: center(box.Center()), scale(box.Diagonal().Length()),
	  p(patch.Degree(0)), q(patch.Degree(1))
    {
	if (p < 1 || q < 1 || !std::isfinite(scale) || !(scale > 0.0))
	    return;
	std::vector<Vector4d> controls((p + 1) * (q + 1));
	for (int i = 0; i <= p; ++i) {
	    for (int j = 0; j <= q; ++j) {
		ON_4dPoint cv;
		if (!patch.GetCV(i, j, cv) || !(cv.w > 0.0))
		    return;
		controls[i * (q + 1) + j] = Vector4d((cv.x - center.x * cv.w) / scale,
		    (cv.y - center.y * cv.w) / scale,
		    (cv.z - center.z * cv.w) / scale, cv.w);
	    }
	}
	// STEP often stores affine rulings as rounded cubic control rows.
	// Treat them as linear only for candidate discovery. Always evaluate
	// and certify against the unreduced geometry below.
	const auto affine = [&](int degree, int stride, int count, int step) {
	    for (int row = 0; row < count; ++row) {
		const auto *base = &controls[row * step];
		for (int i = 1; i < degree; ++i) {
		    const double t = double(i) / degree;
		    const Vector4d expected = (1 - t) * base[0] + t * base[degree * stride];
		    if ((base[i * stride] - expected).norm() > linear_tol * expected.w())
			return false;
		}
	    }
	    return true;
	};
	const int u_step = affine(p, q + 1, q + 1, 1) ? p : 1;
	const int v_step = affine(q, 1, p + 1, q + 1) ? q : 1;
	const int row_step = u_step * (q + 1);
	p /= u_step;
	q /= v_step;
	if (p * q > max_degree_product)
	    return;
	// Choose the orientation retaining both parameter shifts. A bilinear
	// span needs one extra degree to recover both coordinates.
	a = q == 1 ? std::max(1, p - 1) : 2 * p - 1;
	b = std::max(1, q - 1);
	const int n = (a + 1) * (b + 1);
	MatrixXd C = MatrixXd::Zero((p + a + 1) * (q + b + 1), 4 * n);
	for (int i = 0; i <= p; ++i) {
	    for (int j = 0; j <= q; ++j) {
		const auto &h = controls[i * row_step + j * v_step];
		for (int k = 0; k <= a; ++k) {
		    for (int l = 0; l <= b; ++l) {
			const int row = (i + k) * (q + b + 1) + j + l;
			const int col = 4 * (k * (b + 1) + l);
			C.block<1, 4>(row, col) += product(p, i, a, k) *
			    product(q, j, b, l) * h.transpose();
		    }
		}
	    }
	}
	if (!C.allFinite())
	    return;
	SVD svd(C, Eigen::ComputeFullV);
	if (svd.info() != Eigen::Success)
	    return;
	svd.setThreshold(rank_tol);
	planes = svd.matrixV().rightCols(C.cols() - svd.rank());
    }

    MatrixXd evaluate(const Vector4d &point) const
    {
	MatrixXd M(planes.rows() / 4, planes.cols());
	for (Eigen::Index i = 0; i < M.rows(); ++i)
	    M.row(i) = point.transpose() * planes.middleRows<4>(4 * i);
	return M;
    }

    bool intersect(const ON_Ray &ray, std::vector<moving_plane_candidate> &roots) const
    {
	if (!planes.size())
	    return false;
	const auto &d = ray.m_dir;
	const double shift = (center - ray.m_origin) * d;
	const ON_3dVector o = (ray.PointAt(shift) - center) / scale;
	const MatrixXd A = evaluate(Vector4d(o.x, o.y, o.z, 1.0));
	const MatrixXd B = evaluate(Vector4d(-d.x, -d.y, -d.z, 0.0));
	std::vector<double> distances;
	if (A.cols() > A.rows()) {
	    // A numerically insignificant extra constraint can eliminate a
	    // true root in a nearly rank-deficient patch. Choose a square
	    // projection using the row space one diagonal away from the
	    // center, outside the patch. Reject artificial roots using the
	    // full matrix and the original surface, never the projection.
	    SVD anchor(A - B, Eigen::ComputeThinV);
	    if (anchor.info() != Eigen::Success ||
		    !spectrum(A * anchor.matrixV(), B * anchor.matrixV(), distances))
		return false;
	} else if (!spectrum(A, B, distances)) {
	    return false;
	}
	bool complete = true;
	for (double t : distances) {
	    // The whole control box lies inside the half-diagonal sphere.
	    if (std::abs(t) > 0.5 + candidate_tol)
		continue;
	    SVD point(A - t * B, Eigen::ComputeFullU);
	    if (point.info() != Eigen::Success)
		return false;
	    const double smallest = point.singularValues().minCoeff();
	    if (smallest > candidate_tol)
		continue;
	    const double cutoff = std::max(rank_tol, 2 * smallest);
	    const auto nullity = (point.singularValues().array() <= cutoff).count();
	    const MatrixXd basis = point.matrixU().rightCols(nullity);
	    std::vector<double> us, vs;
	    if (!parameters(basis, a, b + 1, us) || !parameters(basis, b, 1, vs)) {
		complete = false;
		continue;
	    }
	    for (double u : us)
		for (double v : vs)
		    if (u >= -candidate_tol && u <= 1.0 + candidate_tol &&
			    v >= -candidate_tol && v <= 1.0 + candidate_tol)
			roots.push_back({shift + scale * t, std::clamp(u, 0.0, 1.0),
			    std::clamp(v, 0.0, 1.0)});
	}
	return complete;
    }
};


const moving_plane_patch &
moving_plane_audit::patch_for(const brep_surface_span &span)
{
    auto &patch = patches[span.span_index];
    if (!patch)
	patch = std::make_shared<moving_plane_patch>(span.surface, span.bbox);
    return *patch;
}


bool
moving_plane_guide::seed(const brep_surface_span &span, const ON_Ray &ray,
    const double *lower, const double *upper, double *uv)
{
    auto entry = roots.try_emplace(span.span_index);
    if (entry.second) {
	// A partial eigensolve may still supply useful points. Every point
	// must independently pass the interval test on the original net.
	audit.patch_for(span).intersect(ray, entry.first->second);
    }
    for (const auto &root : entry.first->second) {
	if (root.u > lower[0] && root.u < upper[0] &&
		root.v > lower[1] && root.v < upper[1]) {
	    uv[0] = root.u;
	    uv[1] = root.v;
	    return true;
	}
    }
    return false;
}


bool
moving_plane_audit::report(const struct soltab *solid, const point_t origin,
    const vect_t direction, const rt_brep_shot_trace &trace)
{
    const auto *bs = static_cast<const brep_specific *>(solid->st_specific);
    if (!bs || !bs->brep || bs->surface_spans.empty()) {
	bu_log("Moving-plane replay needs eager prepared B-Rep data\n");
	return false;
    }
    ON_3dPoint start(origin);
    ON_3dVector dir(direction);
    const ON_Ray ray(start, dir);
    const ON_Line line(start, start + dir);
    std::map<int, std::vector<const rt_brep_trace_surface_box *>> failures;
    for (size_t i = 0; i < trace.stored_surface_boxes; ++i) {
	const auto &box = trace.surface_boxes[i];
	if (box.uncertified_reason == RT_BREP_PREPARED_UNCERTIFIED_CORRECTOR)
	    failures[box.span_index].push_back(&box);
    }
    for (size_t index = 0; index < bs->surface_spans.size(); ++index) {
	const auto &span = bs->surface_spans[index];
	const int face = span.face_index;
	const auto failed = failures.find(span.span_index);
	if (failed == failures.end() && !ON_Intersect(span.bbox, line, ON_ZERO_TOLERANCE, nullptr))
	    continue;
	const auto &patch = patch_for(span);
	std::vector<moving_plane_candidate> roots;
	const bool solved = patch.intersect(ray, roots);
	const auto *surface = bs->brep->m_F[face].SurfaceOf();
	const auto prefix = [&]() {
	    std::cout << face << ' ' << index << ' ' << span.surface.Degree(0)
		<< ' ' << span.surface.Degree(1) << ' ' << patch.p << ' ' << patch.q
		<< ' ' << patch.planes.cols() << ' '
		<< (failed == failures.end() ? 0 : failed->second.size())
		<< ' ' << solved << ' ' << roots.size() << ' ';
	};
	size_t accepted = 0;
	for (const auto &root : roots) {
	    const double uv[2] = {span.surface_domain[0].ParameterAt(root.u),
		span.surface_domain[1].ParameterAt(root.v)};
	    ON_2dPoint mapped(uv[0], uv[1]);
	    if (bs->face_records[face].nurb_form_status == 2 &&
		    !surface->GetSurfaceParameterFromNurbFormParameter(uv[0], uv[1],
			&mapped.x, &mapped.y))
		continue;
	    ON_3dPoint point;
	    if (!mapped.IsValid() || !surface->EvPoint(mapped.x, mapped.y, point) ||
		    !point.IsValid())
		continue;
	    const double error = point.DistanceTo(ray.PointAt(root.t));
	    const double roundoff = roundoff_ulps * std::numeric_limits<double>::epsilon() *
		std::max(start.MaximumCoordinate(), point.MaximumCoordinate());
	    if (!(error <= residual_tol * patch.scale + roundoff))
		continue;
	    const brlcad::BRNode *closest = nullptr;
	    double distance = -1.0;
	    int trimmed = -1;
	    if ((size_t)face < bs->ctrees.size() && bs->ctrees[face])
		trimmed = bs->ctrees[face]->isTrimmed(mapped, &closest, distance,
		    BREP_EDGE_MISS_TOLERANCE);
	    struct rt_brep_local_root_test_result proof = {};
	    const bool certified = _rt_brep_surface_local_root_test(solid, origin,
		direction, face, (int)index, uv, max_certificate_radius, &proof) &&
		proof.certified;
	    size_t contained = 0;
	    double gap = -1.0;
	    if (failed != failures.end()) {
		for (const auto *box : failed->second) {
		    const double separation = std::max({0.0, box->t_min - root.t,
			root.t - box->t_max});
		    if (gap < 0.0 || separation < gap)
			gap = separation;
		    if (uv[0] >= box->uv_min[0] && uv[0] <= box->uv_max[0] &&
			    uv[1] >= box->uv_min[1] && uv[1] <= box->uv_max[1] &&
			    root.t >= box->t_min && root.t <= box->t_max)
			++contained;
		}
	    }
	    prefix();
	    std::cout << root.t << ' ' << mapped.x << ' ' << mapped.y << ' '
		<< error << ' ' << trimmed << ' ' << certified << ' ' << contained
		<< ' ' << gap << '\n';
	    ++accepted;
	}
	if (!accepted) {
	    prefix();
	    std::cout << "-\n";
	}
    }
    std::cout << "end " << trace.surface_box_overflow << ' '
	<< bs->face_records.size() - bs->prepared_supported_faces << '\n';
    return std::cout.good();
}


int
moving_plane_test()
{
    // At v=1/2 the homogeneous controls give (2u-1, 0,
    // (u-.2)(u-.5)(u-.8), 1).  Keep the rest of this rational patch
    // asymmetric so a swapped basis direction cannot pass the test.
    ON_BezierSurface patch(3, true, 4, 4);
    const double z[] = {-0.08, 0.14, -0.14, 0.08};
    for (int i = 0; i < 4; ++i) {
	for (int j = 0; j < 4; ++j) {
	    const double y = 2.0 * j / 3.0 - 1.0;
	    const double x = 2.0 * i / 3.0 - 1.0;
	    if (!patch.SetCV(i, j, ON_4dPoint(x + y * y * y / (i + 1),
			y, z[i] + x * y, 1.0 + y / (i + 2))))
		return 1;
	}
    }
    const moving_plane_patch planes(patch, patch.BoundingBox());
    for (double sign : {-1.0, 1.0}) {
	ON_3dPoint origin(-2 * sign, 0, 0);
	ON_3dVector direction(sign, 0, 0);
	ON_Ray ray(origin, direction);
	std::vector<moving_plane_candidate> roots;
	if (!planes.intersect(ray, roots))
	    return 1;
	for (double u : {0.2, 0.5, 0.8}) {
	    const auto matches = [&](const moving_plane_candidate &root) {
		return NEAR_EQUAL(u, root.u, residual_tol) &&
		    NEAR_EQUAL(0.5, root.v, residual_tol) &&
		    NEAR_EQUAL(2 + sign * (2 * u - 1), root.t, residual_tol);
	    };
	    if (std::none_of(roots.begin(), roots.end(), matches)) {
		bu_log("Missing moving-plane intersection at u=%g, direction=%g\n", u, sign);
		return 1;
	    }
	}
    }

    // An elevated quarter-cylinder has a rectangular pencil. The line
    // x+y=1.4 cuts it twice, whereas x+y=1.6 misses the entire cylinder.
    ON_BezierSurface cylinder(3, true, 3, 4);
    const double weight = std::sqrt(0.5);
    for (int i = 0; i < 3; ++i) {
	const double w = i == 1 ? weight : 1.0;
	for (int j = 0; j < 4; ++j) {
	    if (!cylinder.SetCV(i, j, ON_4dPoint(i == 2 ? 0.0 : w,
			    i == 0 ? 0.0 : w, w * j / 3.0, w)))
		return 1;
	}
    }
    const moving_plane_patch ruled(cylinder, cylinder.BoundingBox());
    if (ruled.q != 1 || ruled.planes.cols() <= ruled.planes.rows() / 4)
	return 1;
    for (bool miss : {false, true}) {
	const double offset = miss ? 0.8 : 0.7;
	ON_3dPoint origin(offset, offset, 0.5);
	ON_3dVector direction(weight, -weight, 0);
	ON_Ray ray(origin, direction);
	std::vector<moving_plane_candidate> roots;
	if (!ruled.intersect(ray, roots))
	    return 1;
	bool negative = false, positive = false;
	for (const auto &root : roots) {
	    if (ray.PointAt(root.t).DistanceTo(cylinder.PointAt(root.u, root.v)) > residual_tol)
		continue;
	    if (miss || !NEAR_EQUAL(std::abs(root.t), std::sqrt(0.02), residual_tol))
		return 1;
	    negative |= root.t < 0.0;
	    positive |= root.t > 0.0;
	}
	if (!miss && !(negative && positive))
	    return 1;
    }
    return 0;
}
