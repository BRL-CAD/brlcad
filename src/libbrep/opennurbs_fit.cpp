/** @file opennurbs_fit.cpp
 *
 * Extensions to the openNURBS library, based off of Thomas Mörwald's
 * surface fitting code in the Point Cloud Library (pcl). His code is
 * BSD licensed:
 *
 *  Copyright (c) 2011, Thomas Mörwald, Jonathan Balzer, Inc.
 *  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions
 *  are met:
 *
 *   * Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *   * Redistributions in binary form must reproduce the above
 *     copyright notice, this list of conditions and the following
 *     disclaimer in the documentation and/or other materials provided
 *     with the distribution.
 *   * Neither the name of Thomas Mörwald or Jonathan Balzer nor the names of its
 *     contributors may be used to endorse or promote products derived
 *     from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 *  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 *  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 *  FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 *  COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 *  INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 *  BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 *  LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 *  CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN
 *  ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 *  POSSIBILITY OF SUCH DAMAGE.
 *
 */

/* Sparse assembly and separate factorization adapted from OpenNurbsFit,
 * NurbsFit/patch.cpp, revision d1ca01437a6da6bbf921466013ff969def5dfe65.
 * https://github.com/OpenNurbsFit/OpenNurbsFit
 *
 * The network formulation was inspired by Matthias Eck and Hugues Hoppe,
 * Automatic Reconstruction of B-Spline Surfaces of Arbitrary Topological
 * Type (SIGGRAPH 1996), https://hhoppe.com/proj/bspline/. Here the caller
 * supplies the charts and the linear map from shared unknowns to controls.
 * Identifying boundary controls alone does not impose matching tangents.
 */
/*
 * Software License Agreement (BSD License)
 *
 *  Copyright (c) 2015, Thomas Mörwald
 *  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions
 *  are met:
 *
 *   * Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *   * Redistributions in binary form must reproduce the above
 *     copyright notice, this list of conditions and the following
 *     disclaimer in the documentation and/or other materials provided
 *     with the distribution.
 *   * Neither the name of the copyright holder(s) nor the names of its
 *     contributors may be used to endorse or promote products derived
 *     from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 *  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 *  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 *  FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 *  COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 *  INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 *  BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 *  LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 *  CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN
 *  ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 *  POSSIBILITY OF SUCH DAMAGE.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "bg/pca.h"
#include "brep/opennurbs_fit.h"
#include "brep/pullback.h"

#include <Eigen/SparseQR>

namespace on_fit {

using Matrix = Eigen::SparseMatrix<double>;
struct Equations {
    std::vector<Eigen::Triplet<double>> terms;
    std::vector<ON_3dVector> fixed;
};

struct NurbsSolve::Impl {
    std::vector<Patch> patches;
    std::vector<Sample> samples;
    std::vector<int> sample_rows;
    Eigen::MatrixXd rhs;
    Eigen::SparseQR<Matrix, Eigen::COLAMDOrdering<int>> qr;
};

NurbsSolve::NurbsSolve() = default;
NurbsSolve::~NurbsSolve() = default;

namespace {

bool
valid_weight(double weight)
{
    return ON_IsValid(weight) && weight > 0.0;
}

/* Numbering is local to each tensor product. Substitution of the
 * control map here makes seam constraints exact in every equation,
 * including the smoothing rows. */
void
add_control(Equations &entries, int row, const Patch &patch, int i, int j, double scale)
{
    const auto &terms = patch.controls[i * patch.surface.CVCount(1) + j];
    if (terms.empty()) {
	ON_3dPoint p;
	patch.surface.GetCV(i, j, p);
	if (entries.fixed.size() <= size_t(row))
	    entries.fixed.resize(size_t(row)+1, ON_3dVector::ZeroVector);
	entries.fixed[row] += ON_3dVector(p)*scale;
    }
    for (const auto &term : terms)
	entries.terms.emplace_back(row, term.index, scale * term.coefficient);
}

bool
add_point_constraint(Equations &entries, int row, const Patch &patch, const Sample &sample)
{
    const ON_NurbsSurface &s = patch.surface;
    if (!sample.uv.IsValid() || !valid_weight(sample.weight))
	return false;

    int span[2];
    std::vector<double> basis[2];
    for (int d = 0; d < 2; ++d) {
	const int order = s.Order(d);
	const double t = sample.uv[d];
	if (!s.Domain(d).Includes(t))
	    return false;
	span[d] = ON_NurbsSpanIndex(order, s.CVCount(d), s.Knot(d), t, 0, 0);
	basis[d].resize(size_t(order) * order);
	if (span[d] < 0 || span[d] > s.CVCount(d) - order ||
		!ON_EvaluateNurbsBasis(order, s.Knot(d) + span[d], t, basis[d].data()))
	    return false;
    }

    /* Fixed rational weights leave the XYZ solve linear. */
    auto coefficient = [&](int i, int j) {
	return basis[0][i] * basis[1][j] * s.Weight(span[0]+i, span[1]+j);
    };
    double denominator = 0.0;
    for (int i = 0; i < s.Order(0); ++i)
	for (int j = 0; j < s.Order(1); ++j)
	    denominator += coefficient(i, j);
    if (!valid_weight(denominator))
	return false;
    for (int i = 0; i < s.Order(0); ++i) {
	for (int j = 0; j < s.Order(1); ++j) {
	    const double scale = sample.weight * (coefficient(i, j) / denominator);
	    if (!ZERO(scale))
		add_control(entries, row, patch, span[0]+i, span[1]+j, scale);
	}
    }
    return true;
}

/* Interior CVs use the four-neighbor Laplacian. At a boundary
 * follow the cage perimeter, including both sides of each corner. */
void
add_cage_regularisation(Equations &entries, int &row, const Patch &patch, double interior, double boundary)
{
    const int last_u = patch.surface.CVCount(0) - 1;
    const int last_v = patch.surface.CVCount(1) - 1;
    for (int i = 0; i <= last_u; ++i) {
	for (int j = 0; j <= last_v; ++j) {
	    const bool end_u = i == 0 || i == last_u;
	    const bool end_v = j == 0 || j == last_v;
	    const double weight = end_u || end_v ? boundary : interior;
	    if (ZERO(weight))
		continue;
	    int count = 0;
	    auto neighbor = [&](int u, int v) {
		add_control(entries, row, patch, u, v, weight);
		++count;
	    };
	    if (!end_u || end_v) {
		if (i > 0) neighbor(i-1, j);
		if (i < last_u) neighbor(i+1, j);
	    }
	    if (!end_v || end_u) {
		if (j > 0) neighbor(i, j-1);
		if (j < last_v) neighbor(i, j+1);
	    }
	    add_control(entries, row++, patch, i, j, -count * weight);
	}
    }
}

bool
set_control(ON_NurbsSurface &s, int i, int j, const ON_3dPoint &p)
{
    const double w = s.Weight(i, j);
    return p.IsValid() && s.SetCV(i, j, ON_4dPoint(w*p.x, w*p.y, w*p.z, w));
}

} // namespace

bool
NurbsSolve::assemble(const std::vector<Patch> &patches, const std::vector<Sample> &samples,
	double interior_smoothness, double boundary_smoothness)
{
    impl.reset();
    constexpr int max_index = std::numeric_limits<int>::max();
    if (patches.empty() || samples.empty() || samples.size() > size_t(max_index) ||
	    !ON_IsValid(interior_smoothness) || interior_smoothness < 0.0 ||
	    !ON_IsValid(boundary_smoothness) || boundary_smoothness < 0.0)
	return false;

    auto fit = std::make_unique<Impl>();
    fit->patches = patches;
    int cols = 0;
    int rows = static_cast<int>(samples.size());
    Equations entries;
    for (auto &patch : fit->patches) {
	const ON_NurbsSurface &s = patch.surface;
	if (!s.IsValid() || s.Dimension() != 3 || s.CVCount(0) > (max_index-rows) / s.CVCount(1))
	    return false;
	const int count = s.CVCount(0) * s.CVCount(1);
	if (patch.controls.empty() && patches.size() == 1) {
	    patch.controls.resize(count);
	    for (int k = 0; k < count; ++k)
		patch.controls[k].push_back({k});
	}
	if (patch.controls.size() != size_t(count))
	    return false;
	for (int k = 0; k < count; ++k) {
	    if (!valid_weight(s.Weight(k / s.CVCount(1), k % s.CVCount(1))))
		return false;
	    if (patch.controls[k].empty()) {
		ON_3dPoint p;
		if (!s.GetCV(k / s.CVCount(1), k % s.CVCount(1), p) || !p.IsValid())
		    return false;
		continue;
	    }
	    double sum = 0.0;
	    for (const auto &term : patch.controls[k]) {
		if (term.index < 0 || term.index >= max_index || !ON_IsValid(term.coefficient))
		    return false;
		cols = std::max(cols, term.index + 1);
		sum += term.coefficient;
	    }
	    if (!NEAR_EQUAL(sum, 1.0, ON_ZERO_TOLERANCE))
		return false;
	}
	add_cage_regularisation(entries, rows, patch, interior_smoothness, boundary_smoothness);
    }
    if (!cols || cols > rows)
	return false;
    for (size_t k = 0; k < samples.size(); ++k) {
	const Sample &sample = samples[k];
	if (sample.patch >= patches.size() ||
		!add_point_constraint(entries, static_cast<int>(k), fit->patches[sample.patch], sample))
	    return false;
    }

    /* Omit constant residuals (e.g. samples on a pinned boundary).
     * SparseQR requires structurally nonempty rows. */
    std::vector<int> active(rows, -1);
    int count = 0;
    for (auto &term : entries.terms) {
	if (!ON_IsValid(term.value()))
	    return false;
	int &index = active[term.row()];
	if (index < 0)
	    index = count++;
	term = Eigen::Triplet<double>(index, term.col(), term.value());
    }
    if (count < cols)
	return false;
    fit->rhs = Eigen::MatrixXd::Zero(count, 3);
    for (size_t k = 0; k < entries.fixed.size(); ++k)
	if (active[k] >= 0)
	    for (int d = 0; d < 3; ++d)
		fit->rhs(active[k], d) = -entries.fixed[k][d];
    active.resize(samples.size());
    fit->sample_rows.swap(active);
    Matrix matrix(count, cols);
    matrix.setFromTriplets(entries.terms.begin(), entries.terms.end());
    /* Reuse the factorization across coordinates and target sets. */
    fit->qr.compute(matrix);
    if (fit->qr.info() != Eigen::Success || fit->qr.rank() != cols)
	return false;
    fit->samples = samples;
    impl = std::move(fit);
    return true;
}

bool
NurbsSolve::solve(const std::vector<ON_3dPoint> &points, std::vector<ON_NurbsSurface> &surfaces,
	std::vector<double> *errors) const
{
    if (!impl || points.size() != impl->samples.size())
	return false;
    Eigen::MatrixXd rhs = impl->rhs;
    for (size_t i = 0; i < points.size(); ++i) {
	if (!points[i].IsValid())
	    return false;
	const int row = impl->sample_rows[i];
	if (row < 0)
	    continue;
	for (int d = 0; d < 3; ++d)
	    rhs(row, d) += points[i][d] * impl->samples[i].weight;
    }
    if (!rhs.allFinite())
	return false;
    const Eigen::MatrixXd x = impl->qr.solve(rhs);
    if (impl->qr.info() != Eigen::Success || !x.allFinite())
	return false;

    std::vector<ON_NurbsSurface> result;
    result.reserve(impl->patches.size());
    for (const auto &patch : impl->patches) {
	result.push_back(patch.surface);
	auto &s = result.back();
	for (int i = 0; i < s.CVCount(0); ++i) {
	    for (int j = 0; j < s.CVCount(1); ++j) {
		const auto &terms = patch.controls[i * s.CVCount(1) + j];
		if (terms.empty())
		    continue;
		ON_3dPoint point(0, 0, 0);
		for (const auto &term : terms)
		    for (int d = 0; d < 3; ++d)
			point[d] += term.coefficient * x(term.index, d);
		if (!set_control(s, i, j, point))
		    return false;
	    }
	}
	s.DestroyRuntimeCache();
	if (!s.IsValid())
	    return false;
    }
    if (errors) {
	std::vector<double> residuals;
	residuals.reserve(points.size());
	for (size_t i = 0; i < points.size(); ++i) {
	    const auto &sample = impl->samples[i];
	    ON_3dPoint p;
	    if (!result[sample.patch].EvPoint(sample.uv.x, sample.uv.y, p) || !p.IsValid())
		return false;
	    const double error = points[i].DistanceTo(p);
	    if (!ON_IsValid(error))
		return false;
	    residuals.push_back(error);
	}
	errors->swap(residuals);
    }
    surfaces.swap(result);
    return true;
}

FittingSurface::FittingSurface(NurbsDataSurface *data, const ON_NurbsSurface &surface)
    : m_nurbs(surface), m_data(data)
{
}

FittingSurface::FittingSurface(int order, NurbsDataSurface *data, ON_3dVector z)
    : FittingSurface(data, initNurbsPCABoundingBox(order, data, z))
{
}

ON_NurbsSurface
FittingSurface::initNurbs4Corners(int order, ON_3dPoint ll, ON_3dPoint lr, ON_3dPoint ur, ON_3dPoint ul)
{
    if (order < 2 || !ll.IsValid() || !lr.IsValid() || !ur.IsValid() || !ul.IsValid())
	return {};
    ON_NurbsSurface nurbs(3, false, order, order, order, order);
    if (!nurbs.MakeClampedUniformKnotVector(0, 1.0) || !nurbs.MakeClampedUniformKnotVector(1, 1.0))
	return {};
    for (int i = 0; i < order; ++i) {
	const double u = double(i)/(order-1);
	const ON_3dPoint bottom = ll + (lr-ll)*u;
	const ON_3dPoint top = ul + (ur-ul)*u;
	for (int j = 0; j < order; ++j) {
	    if (!nurbs.SetCV(i, j, bottom + (top-bottom)*(double(j)/(order-1))))
		return {};
	}
    }
    return nurbs;
}

ON_NurbsSurface
FittingSurface::initNurbsPCABoundingBox(int order, NurbsDataSurface *data, ON_3dVector z)
{
    if (order < 2 || !data || data->interior.size() < 3 || !z.Unitize())
	return {};
    const size_t count = data->interior.size();
    std::unique_ptr<point_t[]> points(new point_t[count]);
    for (size_t i = 0; i < count; ++i) {
	if (!data->interior[i].IsValid())
	    return {};
	VMOVE(points[i], data->interior[i]);
    }
    struct bg_pca_frame frame;
    if (bg_pca_get_frame(&frame, count, points.get()) != BRLCAD_OK ||
	    frame.singular_values[1] <= ON_SQRT_EPSILON * frame.singular_values[0])
	return {};

    const ON_3dPoint center(frame.center);
    const ON_3dVector x(frame.xaxis);
    ON_3dVector y(frame.yaxis);
    /* Orient the frame before projecting so the UV hints and
     * initial control points use exactly the same handedness. */
    if (ON_3dVector(frame.zaxis) * z < 0.0)
	y.Reverse();
    ON_Interval u, v;
    std::vector<ON_2dPoint> hints;
    hints.reserve(count);
    for (const auto &point : data->interior) {
	const ON_3dVector d = ON_3dPoint(point) - center;
	hints.emplace_back(d*x, d*y);
	u.Union(hints.back().x);
	v.Union(hints.back().y);
    }
    if (!u.IsIncreasing() || !v.IsIncreasing())
	return {};
    for (auto &uv : hints) {
	uv.x = u.NormalizedParameterAt(uv.x);
	uv.y = v.NormalizedParameterAt(uv.y);
    }
    auto corner = [&](int i, int j) { return center + x*u[i] + y*v[j]; };
    ON_NurbsSurface surface = initNurbs4Corners(order, corner(0, 0), corner(1, 0), corner(1, 1), corner(0, 1));
    if (surface.IsValid())
	data->interior_param.swap(hints);
    return surface;
}

bool
FittingSurface::refine(int dim)
{
    if ((dim != 0 && dim != 1) || !m_nurbs.IsValid())
	return false;
    ON_NurbsSurface refined(m_nurbs);
    std::vector<double> spans(m_nurbs.SpanCount(dim)+1);
    if (!m_nurbs.GetSpanVector(dim, spans.data()))
	return false;
    for (size_t i = 1; i < spans.size(); ++i) {
	const ON_Interval span(spans[i-1], spans[i]);
	if (!refined.InsertKnot(dim, span.Mid(), 1))
	    return false;
    }
    targets.clear();
    m_nurbs = refined;
    return true;
}

namespace {

/* Gauss-Newton in the local tangent plane. Clamp each trial to the
 * domain and backtrack if curvature makes the full step worse. */
bool
inverse_mapping(const ON_NurbsSurface &s, const ON_3dPoint &target, ON_2dPoint &uv)
{
    constexpr int max_steps = 100;
    constexpr int max_halvings = 12;
    const ON_Interval u = s.Domain(0), v = s.Domain(1);
    if (!uv.IsValid() || !u.Includes(uv.x) || !v.Includes(uv.y))
	return false;
    for (int k = 0; k < max_steps; ++k) {
	ON_3dPoint p;
	ON_3dVector du, dv;
	if (!s.Ev1Der(uv.x, uv.y, p, du, dv))
	    return false;
	ON_3dVector normal = ON_CrossProduct(du, dv);
	double a, b, h;
	if (!normal.Unitize() || !(target-p).Decompose(du, dv, normal, &a, &b, &h))
	    return false;
	const ON_2dPoint next(std::clamp(uv.x+a, u.Min(), u.Max()), std::clamp(uv.y+b, v.Min(), v.Max()));
	if (!next.IsValid())
	    return false;
	const ON_2dVector delta = next-uv;
	if (std::abs(delta.x) <= ON_SQRT_EPSILON*u.Length() && std::abs(delta.y) <= ON_SQRT_EPSILON*v.Length())
	    return true;
	double fraction = 1.0;
	int j = 0;
	for (; j <= max_halvings; ++j, fraction *= 0.5) {
	    const ON_2dPoint trial = uv + delta*fraction;
	    ON_3dPoint q;
	    if (s.EvPoint(trial.x, trial.y, q) && q.DistanceTo(target) <= p.DistanceTo(target)) {
		uv = trial;
		break;
	    }
	}
	if (j > max_halvings)
	    return false;
    }
    return false;
}

bool
boundary_mapping(const ON_NurbsSurface &s, const ON_3dPoint &target, ON_2dPoint &uv)
{
    double best = std::numeric_limits<double>::max();
    for (int dir = 0; dir < 2; ++dir) {
	for (int end = 0; end < 2; ++end) {
	    const double fixed = s.Domain(1-dir)[end];
	    std::unique_ptr<ON_Curve> side(s.IsoCurve(dir, fixed));
	    ON_NurbsCurve nc;
	    double t = s.Domain(dir).Mid();
	    if (!side || !side->GetNurbForm(nc) || !ON_NurbsCurve_GetClosestPoint(&t, &nc, target))
		return false;
	    const double distance = target.DistanceTo(nc.PointAt(t));
	    if (distance < best) {
		best = distance;
		uv[dir] = t;
		uv[1-dir] = fixed;
	    }
	}
    }
    return best < std::numeric_limits<double>::max();
}

} // namespace

bool
FittingSurface::assemble(const Parameter &param)
{
    targets.clear();
    if (!m_data || !m_nurbs.IsValid() || m_nurbs.Dimension() != 3)
	return false;
    std::vector<Sample> samples;
    std::vector<ON_3dPoint> points;
    std::vector<ON_2dPoint> interior_uv, boundary_uv;
    auto add_samples = [&](bool boundary, double scale, std::vector<ON_2dPoint> &params) {
	if (!ON_IsValid(scale) || scale < 0.0)
	    return false;
	if (ZERO(scale))
	    return true;
	const auto &group = boundary ? m_data->boundary : m_data->interior;
	const auto &weights = boundary ? m_data->boundary_weight : m_data->interior_weight;
	if (!weights.empty() && weights.size() != group.size())
	    return false;
	for (size_t i = 0; i < group.size(); ++i) {
	    const ON_3dPoint point(group[i]);
	    if (!point.IsValid())
		return false;
	    ON_2dPoint uv(m_nurbs.Domain(0).Mid(), m_nurbs.Domain(1).Mid());
	    if (!boundary && i < m_data->interior_param.size())
		uv = m_data->interior_param[i];
	    if (boundary ? !boundary_mapping(m_nurbs, point, uv) : !inverse_mapping(m_nurbs, point, uv))
		return false;
	    const double weight = weights.empty() ? scale : scale * weights[i];
	    samples.push_back({0, uv, weight});
	    params.push_back(uv);
	    points.push_back(point);
	}
	return true;
    };
    if (!add_samples(false, param.interior_weight, interior_uv) ||
	    !add_samples(true, param.boundary_weight, boundary_uv) ||
	    !solver.assemble({Patch{m_nurbs, {}}}, samples, param.interior_smoothness, param.boundary_smoothness))
	return false;
    m_data->interior_param.swap(interior_uv);
    m_data->boundary_param.swap(boundary_uv);
    targets.swap(points);
    return true;
}

bool
FittingSurface::solve(double damping)
{
    std::vector<ON_NurbsSurface> surfaces;
    if (!valid_weight(damping) || damping > 1.0 || targets.empty() || !solver.solve(targets, surfaces))
	return false;
    ON_NurbsSurface &candidate = surfaces.front();
    for (int i = 0; i < candidate.CVCount(0); ++i) {
	for (int j = 0; j < candidate.CVCount(1); ++j) {
	    ON_3dPoint old, fitted;
	    if (!m_nurbs.GetCV(i, j, old) || !candidate.GetCV(i, j, fitted) ||
		    !set_control(candidate, i, j, old + (fitted-old)*damping))
		return false;
	}
    }
    candidate.DestroyRuntimeCache();
    if (!candidate.IsValid())
	return false;
    m_nurbs = candidate;
    targets.clear();
    return true;
}

} // namespace on_fit
