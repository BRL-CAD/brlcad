/*                       T O R U S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2020-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this file; see the file named COPYING for more information.
 */

#include "common.h"

#include <array>
#include <limits>
#include <map>

#include <Mathematics/LevenbergMarquardtMinimizer.h>
#include <Mathematics/LinearSystem.h>
#include <Mathematics/SingularValueDecomposition.h>

#include "brep/surfacetree.h"
#include "shape_recognition.h"

namespace {

using torus_fit_point = trimmed_face_sample;

constexpr int torus_check_grid = 61;

ON_Interval
torus_trimmed_domain(const ON_BrepFace &face, const ON_BrepLoop &loop, int direction)
{
    const auto support = face.Domain(direction);
    return ON_Interval(std::max(support.Min(), loop.m_pbox.Min()[direction]),
	std::min(support.Max(), loop.m_pbox.Max()[direction]));
}

bool
torus_trim_contains(const brlcad::BBNode &node, const ON_2dPoint &uv)
{
    if (!node.m_u.Includes(uv.x) || !node.m_v.Includes(uv.y))
	return false;
    if (node.isLeaf()) {
	const brlcad::BRNode *closest = nullptr;
	double distance = 0.0;
	return !node.isTrimmed(uv, &closest, distance, ON_ZERO_TOLERANCE);
    }
    for (const auto *child : node.get_children())
	if (torus_trim_contains(*child, uv))
	    return true;
    return false;
}

void
torus_fit_samples(std::vector<torus_fit_point> &points, const ON_BrepFace &face,
    const brlcad::SurfaceTree &tree, const ON_Interval &u, const ON_Interval &v, int count, bool boundary)
{
    const auto append = [&](const ON_2dPoint &uv, bool on_trim) {
	ON_3dPoint position;
	ON_3dVector normal;
	if (face.EvNormal(uv.x, uv.y, position, normal))
	    points.push_back({position, normal, on_trim});
    };
    const double phase = boundary ? 0.25 : 0.5;
    for (int row = 0; row < count; ++row) {
	for (int column = 0; column < count; ++column) {
	    const ON_2dPoint uv(u.ParameterAt((row + phase) / count), v.ParameterAt((column + phase) / count));
	    if (torus_trim_contains(*tree.getRootNode(), uv))
		append(uv, false);
	}
    }
    for (int loop = 0; loop < face.LoopCount(); ++loop) {
	const auto *trims = face.Loop(loop);
	for (int index = 0; index < trims->TrimCount(); ++index) {
	    const auto &trim = *trims->Trim(index);
	    for (int sample = 0; sample < count; ++sample) {
		const double fraction = (sample + (boundary ? 0.0 : 0.5)) / count;
		const auto uv = trim.PointAt(trim.Domain().ParameterAt(fraction));
		append(ON_2dPoint(uv.x, uv.y), true);
	    }
	}
    }
}

using torus_optimizer = gte::LevenbergMarquardtMinimizer<double>;

torus_face_fit
torus_parameters(const ON_Plane &frame, const torus_optimizer::DVector &params)
{
    const auto axis = (frame.zaxis + params[3] * frame.xaxis + params[4] * frame.yaxis).UnitVector();
    constexpr double radius_search_range = 6.0;
    return {ON_3dPoint(params[0], params[1], params[2]), axis,
	std::exp(std::clamp(params[5], -radius_search_range, radius_search_range)),
	std::exp(std::clamp(params[6], -radius_search_range, radius_search_range)), 0.0, 0.0, 0};
}

double
torus_residual(const torus_face_fit &fit, const ON_3dPoint &point)
{
    const auto offset = point - fit.center;
    const double height = offset * fit.axis;
    const double radial = (offset - height * fit.axis).Length();
    const double tube = std::hypot(radial - fit.ring_radius, height);
    if (fit.tube_radius > fit.ring_radius && fit.ring_radius * tube < (fit.ring_radius - radial) * fit.tube_radius) {
	const double pole = std::sqrt((fit.tube_radius - fit.ring_radius) * (fit.tube_radius + fit.ring_radius));
	return -std::hypot(radial, fabs(height) - pole);
    }
    return tube - fit.tube_radius;
}

bool
measure_torus_fit(torus_face_fit &fit, const std::vector<torus_fit_point> &points)
{
    double squared_error = 0.0;
    double peak = 0.0;
    for (const auto &point : points) {
	const double distance = fabs(torus_residual(fit, point.position));
	if (!std::isfinite(distance))
	    return false;
	peak = std::max(peak, distance);
	squared_error += distance * distance;
    }
    fit.peak = peak;
    fit.rms = std::sqrt(squared_error / static_cast<double>(points.size()));
    fit.sample_count = points.size();
    return true;
}

void
center_torus_tube(torus_face_fit &fit, const std::vector<torus_fit_point> &training,
    const std::vector<torus_fit_point> &validation)
{
    if (fit.tube_radius >= fit.ring_radius)
	return;
    double low = std::numeric_limits<double>::infinity();
    double high = -low;
    for (const auto &point : training) {
	const double error = torus_residual(fit, point.position);
	low = std::min(low, error);
	high = std::max(high, error);
    }
    auto centered = fit;
    centered.tube_radius += (low + high) / 2.0;
    if (centered.tube_radius > 0.0 && centered.tube_radius < centered.ring_radius &&
	measure_torus_fit(centered, validation) && centered.peak < fit.peak)
	fit = centered;
}

bool
torus_cylinder_seam(ON_Arc &arc, const ON_BrepTrim &trim, double tolerance)
{
    const auto *edge = trim.Edge();
    if (!edge || edge->TrimCount() != 2)
	return false;
    const auto *mate = edge->Trim(edge->Trim(0) == &trim ? 1 : 0)->Face();
    if (!mate || mate == trim.Face() || !edge->IsArc(nullptr, &arc, tolerance))
	return false;
    ON_Cylinder cylinder;
    if (GetSurfaceType(mate->SurfaceOf(), tolerance) != SURFACE_CYLINDER ||
	!mate->SurfaceOf()->IsCylinder(&cylinder, tolerance))
	return false;
    return fabs(arc.Radius() - cylinder.circle.Radius()) <= tolerance &&
	ON_CrossProduct(arc.plane.Normal(), cylinder.Axis()).Length() * arc.Radius() <= tolerance &&
	ON_CrossProduct(arc.Center() - cylinder.Center(), cylinder.Axis()).Length() <= tolerance;
}

bool
fit_torus_cylinder_seams(torus_seam_fit &seamed, const ON_BrepLoop &loop,
    const std::vector<torus_fit_point> &validation)
{
    const double tolerance = brep_support_tol / 10.0;
    std::array<ON_Arc, 2> arcs;
    size_t count = 0;
    for (int index = 0; index < loop.TrimCount(); ++index) {
	const auto &trim = *loop.Trim(index);
	ON_Arc arc;
	if (!torus_cylinder_seam(arc, trim, tolerance))
	    continue;
	if (count == arcs.size())
	    return false;
	seamed.edges[count] = trim.Edge()->m_edge_index;
	arcs[count++] = arc;
    }
    if (count != arcs.size() || fabs(arcs[0].Radius() - arcs[1].Radius()) > tolerance)
	return false;

    const auto cross = ON_CrossProduct(arcs[0].plane.Normal(), arcs[1].plane.Normal());
    if (cross.Length() <= VUNITIZE_TOL)
	return false;
    const auto axis = cross.UnitVector();
    const auto first_radial = ON_CrossProduct(axis, arcs[0].plane.Normal());
    const auto second_radial = ON_CrossProduct(axis, arcs[1].plane.Normal());
    const auto delta = arcs[1].Center() - arcs[0].Center();
    const double offset = ON_CrossProduct(delta, second_radial) * axis / cross.Length();
    const auto center = arcs[0].Center() + offset * first_radial;
    const double ring_radius = fabs(offset);
    const double tube_radius = arcs[0].Radius();
    if (ring_radius <= tolerance || fabs(delta * axis) > tolerance ||
	fabs(center.DistanceTo(arcs[1].Center()) - ring_radius) > tolerance)
	return false;
    for (const auto &arc : arcs) {
	const auto outward = (arc.Center() - center).UnitVector();
	const auto inward_point = arc.ClosestPointTo(arc.Center() - arc.Radius() * outward);
	if ((inward_point - center) * outward <= tolerance)
	    return false;
    }
    torus_face_fit fit{center, axis, ring_radius, tube_radius, 0.0, 0.0, 0};
    if (!measure_torus_fit(fit, validation))
	return false;
    seamed.fit = fit;
    return true;
}

bool
torus_circle_seed(ON_2dPoint &center, double &radius, const std::vector<ON_2dPoint> &points)
{
    gte::Matrix3x3<double> matrix{};
    gte::Vector3<double> target{};
    matrix.MakeZero();
    target.MakeZero();
    for (const auto &point : points) {
	const gte::Vector3<double> row{2.0 * point.x, 2.0 * point.y, 1.0};
	const double rhs = point.x * point.x + point.y * point.y;
	for (int i = 0; i < 3; ++i) {
	    target[i] += row[i] * rhs;
	    for (int j = 0; j < 3; ++j)
		matrix(i, j) += row[i] * row[j];
	}
    }
    gte::Vector3<double> solved;
    if (!gte::LinearSystem<double>::Solve(matrix, target, solved))
	return false;
    const double radius_squared = solved[2] + solved[0] * solved[0] + solved[1] * solved[1];
    if (!(radius_squared > 0.0) || !std::isfinite(radius_squared))
	return false;
    center.Set(solved[0], solved[1]);
    radius = std::sqrt(radius_squared);
    return true;
}

ON_3dVector
torus_normal_axis(const std::vector<torus_fit_point> &points)
{
    constexpr size_t motion_dimensions = 6;
    constexpr size_t svd_iterations = 128;
    std::array<double, motion_dimensions * motion_dimensions> matrix{};
    for (const auto &point : points) {
	const auto moment = ON_CrossProduct(point.position - ON_3dPoint::Origin, point.normal);
	const std::array<double, motion_dimensions> row{moment.x, moment.y, moment.z,
	    point.normal.x, point.normal.y, point.normal.z};
	for (size_t i = 0; i < row.size(); ++i)
	    for (size_t j = 0; j < row.size(); ++j)
		matrix[i * row.size() + j] += row[i] * row[j];
    }
    gte::SingularValueDecomposition<double> svd(motion_dimensions, motion_dimensions, svd_iterations);
    if (svd.Solve(matrix.data()) == std::numeric_limits<size_t>::max())
	return ON_3dVector::ZeroVector;
    std::array<double, motion_dimensions> motion;
    svd.GetVColumn(motion.size() - 1, motion.data());
    return ON_3dVector(motion[0], motion[1], motion[2]).UnitVector();
}

bool
torus_fit_initial(torus_optimizer::DVector &params, const ON_Plane &frame,
    const std::vector<torus_fit_point> &points, bool use_normals)
{
    std::vector<ON_2dPoint> transverse;
    gte::Matrix2x2<double> matrix{};
    gte::Vector2<double> target{};
    matrix.MakeZero();
    target.MakeZero();
    for (const auto &point : points) {
	ON_2dPoint local;
	if (!frame.ClosestPointTo(point.position, &local.x, &local.y))
	    return false;
	transverse.push_back(local);
	if (use_normals) {
	    const gte::Vector2<double> row{point.normal * frame.yaxis, -(point.normal * frame.xaxis)};
	    const double rhs = row[0] * local.x + row[1] * local.y;
	    for (int i = 0; i < 2; ++i) {
		target[i] += row[i] * rhs;
		for (int j = 0; j < 2; ++j)
		    matrix(i, j) += row[i] * row[j];
	    }
	}
    }
    ON_2dPoint center;
    if (use_normals) {
	gte::Vector2<double> solved;
	if (!gte::LinearSystem<double>::Solve(matrix, target, solved))
	    return false;
	center.Set(solved[0], solved[1]);
    } else {
	double unused_radius;
	if (!torus_circle_seed(center, unused_radius, transverse))
	    return false;
    }
    const double distance = std::hypot(center.x, center.y);
    constexpr double seed_distance_limit = 16.0;
    if (distance > seed_distance_limit)
	center *= seed_distance_limit / distance;

    std::vector<ON_2dPoint> meridian;
    for (size_t index = 0; index < points.size(); ++index)
	meridian.emplace_back(transverse[index].DistanceTo(center), frame.DistanceTo(points[index].position));
    ON_2dPoint tube;
    double radius;
    if (!torus_circle_seed(tube, radius, meridian) || tube.x <= ON_ZERO_TOLERANCE)
	return false;
    const auto origin = frame.PointAt(center.x, center.y) + tube.y * frame.zaxis;
    params[0] = origin.x;
    params[1] = origin.y;
    params[2] = origin.z;
    params[5] = std::log(tube.x);
    params[6] = std::log(radius);
    return true;
}

torus_optimizer::DVector
torus_refine(const ON_Plane &frame, const std::vector<torus_fit_point> &points,
    const torus_optimizer::DVector &initial, bool favor_peak)
{
    const auto seed = torus_parameters(frame, initial);
    double scale = ON_ZERO_TOLERANCE;
    for (const auto &point : points)
	scale = std::max(scale, fabs(torus_residual(seed, point.position)));
    const auto evaluate = [&](const auto &params, auto &residuals) {
	const auto fit = torus_parameters(frame, params);
	for (size_t index = 0; index < points.size(); ++index) {
	    const double distance = torus_residual(fit, points[index].position) / scale;
	    residuals[index] = favor_peak ? distance * distance * distance : distance;
	}
    };
    const auto differentiate = [&](const auto &params, auto &normal_matrix, auto &negative_gradient) {
	const auto count = static_cast<int32_t>(points.size());
	torus_optimizer::RVector left(count), right(count), residuals(count);
	torus_optimizer::JMatrix jacobian(count, params.GetSize());
	for (int column = 0; column < params.GetSize(); ++column) {
	    auto before = params;
	    auto after = params;
	    const double step = std::cbrt(std::numeric_limits<double>::epsilon()) * std::max(1.0, fabs(params[column]));
	    before[column] -= step;
	    after[column] += step;
	    evaluate(before, left);
	    evaluate(after, right);
	    for (size_t row = 0; row < points.size(); ++row)
		jacobian(row, column) = (right[row] - left[row]) / (2.0 * step);
	}
	evaluate(params, residuals);
	normal_matrix = gte::MultiplyATB(jacobian, jacobian);
	negative_gradient = -(residuals * jacobian);
    };
    constexpr size_t refine_iterations = 120;
    constexpr size_t damping_adjustments = 12;
    constexpr double initial_damping = 0.001;
    constexpr double damping_multiplier = 10.0;
    torus_optimizer solver(initial.GetSize(), static_cast<int32_t>(points.size()), torus_optimizer::FFunction(evaluate),
	torus_optimizer::JPlusFunction(differentiate));
    return solver(initial, refine_iterations, ON_ZERO_TOLERANCE, std::numeric_limits<double>::epsilon(),
	initial_damping, damping_multiplier, damping_adjustments).minLocation;
}

bool
sample_trimmed_grids(std::vector<trimmed_face_sample> &samples, const ON_BrepFace &face, int grid,
    std::vector<trimmed_face_sample> *training = nullptr, int train_grid = 0)
{
    const auto *loop = face.OuterLoop();
    if (!loop || !loop->m_pbox.IsValid())
	return false;
    const auto u = torus_trimmed_domain(face, *loop, 0);
    const auto v = torus_trimmed_domain(face, *loop, 1);
    if (!u.IsIncreasing() || !v.IsIncreasing())
	return false;
    const brlcad::SurfaceTree tree(&face);
    if (!tree.Valid() || tree.CurveTreeLimitReached())
	return false;
    const size_t start = samples.size();
    torus_fit_samples(samples, face, tree, u, v, grid, true);
    if (training && samples.size() > start)
	torus_fit_samples(*training, face, tree, u, v, train_grid, false);
    return samples.size() > start;
}

} // namespace

bool
sample_trimmed_face(std::vector<trimmed_face_sample> &samples, const ON_BrepFace &face, int grid)
{
    return sample_trimmed_grids(samples, face, grid);
}

bool
fit_torus_face(torus_face_fit *fit, torus_seam_fit &seamed, const ON_BrepFace &face)
{
    constexpr int train_grid = 14;
    constexpr int parameters = 7;
    const auto *loop = face.OuterLoop();
    std::vector<torus_fit_point> training, validation;
    if (!sample_trimmed_grids(validation, face, torus_check_grid, fit ? &training : nullptr, train_grid))
	return false;
    const bool have_seams = fit_torus_cylinder_seams(seamed, *loop, validation);
    if (!fit)
	return have_seams;
    if (training.size() < parameters)
	return false;
    ON_BoundingBox bounds;
    for (const auto &point : training)
	if (!bounds.Set(point.position, bounds.IsValid()))
	    return false;
    const auto center = bounds.Center();
    const double scale = bounds.Diagonal().MaximumCoordinate();
    if (!(scale > ON_ZERO_TOLERANCE))
	return false;
    for (auto *points : {&training, &validation})
	for (auto &point : *points)
	    point.position = ON_3dPoint::Origin + (point.position - center) / scale;
    fit->peak = std::numeric_limits<double>::infinity();
    for (const auto &axis : {torus_normal_axis(training), ON_3dVector::XAxis, ON_3dVector::YAxis, ON_3dVector::ZAxis}) {
	if (!axis.IsUnitVector())
	    continue;
	const ON_Plane frame(ON_3dPoint::Origin, axis);
	for (bool use_normals : {true, false}) {
	    torus_optimizer::DVector initial(parameters);
	    initial.MakeZero();
	    if (!torus_fit_initial(initial, frame, training, use_normals))
		continue;
	    const auto least_squares = torus_refine(frame, training, initial, false);
	    const auto peak_fit = torus_refine(frame, training, least_squares, true);
	    for (const auto &params : {least_squares, peak_fit}) {
		auto candidate = torus_parameters(frame, params);
		if (!candidate.axis.IsUnitVector() || !candidate.center.IsValid() ||
		    !std::isfinite(candidate.ring_radius) || !std::isfinite(candidate.tube_radius))
		    continue;
		if (!measure_torus_fit(candidate, validation))
		    continue;
		center_torus_tube(candidate, training, validation);
		if (candidate.peak * scale >= fit->peak)
		    continue;
		candidate.center = center + scale * (candidate.center - ON_3dPoint::Origin);
		candidate.ring_radius *= scale;
		candidate.tube_radius *= scale;
		candidate.rms *= scale;
		candidate.peak *= scale;
		*fit = candidate;
	    }
	}
    }
    return std::isfinite(fit->peak);
}

bool
fit_torus_corner(torus_corner_fit &fit, const ON_BrepFace &wall,
    const ON_BrepEdge &bottom_seam, const torus_face_fit &bottom,
    const ON_BrepEdge &top_seam, const torus_face_fit &top)
{
    const auto centers = top.center - bottom.center;
    const double separation = centers.Length();
    if (separation <= brep_support_tol || top.ring_radius <= top.tube_radius ||
	top.ring_radius <= bottom.ring_radius)
	return false;
    const auto axis = centers / separation;
    if (ON_CrossProduct(centers, bottom.axis).Length() > brep_support_tol ||
	ON_CrossProduct(centers, top.axis).Length() > brep_support_tol)
	return false;
    const double radial_gap = top.ring_radius - bottom.ring_radius;
    const double tube_sum = top.tube_radius + bottom.tube_radius;
    const double center_distance = std::hypot(radial_gap, separation);
    if (center_distance - tube_sum <= brep_support_tol)
	return false;
    const double slope_angle = std::acos(tube_sum / center_distance) - std::atan2(separation, radial_gap);
    const double rise = std::sin(slope_angle);
    const double run = std::cos(slope_angle);
    const double base_station = -bottom.tube_radius * rise;
    const double top_station = separation + top.tube_radius * rise;
    const double height = top_station - base_station;
    const double base_radius = bottom.ring_radius + bottom.tube_radius * run;
    const double top_radius = top.ring_radius - top.tube_radius * run;
    if (run <= VUNITIZE_TOL || height <= brep_support_tol || top_radius <= brep_support_tol)
	return false;

    const auto *loop = wall.OuterLoop();
    if (!loop || !loop->m_pbox.IsValid())
	return false;
    const auto u = torus_trimmed_domain(wall, *loop, 0);
    const auto v = torus_trimmed_domain(wall, *loop, 1);
    if (!u.IsIncreasing() || !v.IsIncreasing())
	return false;
    const brlcad::SurfaceTree tree(&wall);
    if (!tree.Valid() || tree.CurveTreeLimitReached())
	return false;
    std::vector<torus_fit_point> validation;
    torus_fit_samples(validation, wall, tree, u, v, torus_check_grid, true);
    if (validation.empty())
	return false;

    const auto meridian = [&](const ON_3dPoint &point) {
	const auto offset = point - bottom.center;
	const double station = offset * axis;
	return ON_2dPoint(station, (offset - station * axis).Length());
    };
    const ON_2dPoint base(base_station, base_radius);
    const ON_2dPoint end(top_station, top_radius);
    const auto span = end - base;
    double wall_peak = 0.0;
    for (const auto &point : validation) {
	const auto position = meridian(point.position);
	const double fraction = std::clamp(((position - base) * span) / span.LengthSquared(), 0.0, 1.0);
	const double distance = position.DistanceTo(base + fraction * span);
	if (!std::isfinite(distance))
	    return false;
	wall_peak = std::max(wall_peak, distance);
    }
    double seam_peak = 0.0;
    for (const auto *edge : {&bottom_seam, &top_seam}) {
	const auto &target = edge == &bottom_seam ? base : end;
	for (int index = 0; index <= torus_check_grid; ++index) {
	    const auto parameter = edge->Domain().ParameterAt(static_cast<double>(index) / torus_check_grid);
	    const double distance = meridian(edge->PointAt(parameter)).DistanceTo(target);
	    if (!std::isfinite(distance))
		return false;
	    seam_peak = std::max(seam_peak, distance);
	}
    }
    fit = {bottom.center + base_station * axis, height * axis, base_radius, top_radius,
	wall_peak, seam_peak, validation.size()};
    return true;
}

static int
torus_cylinder_orientation(const struct subbrep_shoal_data *data, const ON_BrepFace *face, const ON_Torus &torus)
{
    const double inner_radius = torus.major_radius - torus.minor_radius;
    const double outer_radius = torus.major_radius + torus.minor_radius;

    for (int loop_index = 0; loop_index < data->shoal_loops_cnt; ++loop_index) {
	const ON_BrepLoop *loop = &(data->i->brep->m_L[data->shoal_loops[loop_index]]);
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const ON_BrepEdge *edge = loop->Trim(trim_index)->Edge();
	    if (!edge)
		continue;
	    for (int edge_trim_index = 0; edge_trim_index < edge->TrimCount(); ++edge_trim_index) {
		const ON_BrepTrim *adjacent_trim = edge->Trim(edge_trim_index);
		const ON_BrepFace *adjacent_face = adjacent_trim ? adjacent_trim->Face() : NULL;
		if (!adjacent_face || adjacent_face == face)
		    continue;
		ON_Cylinder cylinder;
		if (!adjacent_face->SurfaceOf()->IsCylinder(&cylinder, BREP_CYLINDRICAL_TOL))
		    continue;
		if (fabs(cylinder.circle.radius - inner_radius) <= BREP_CYLINDRICAL_TOL)
		    return -1;
		if (fabs(cylinder.circle.radius - outer_radius) <= BREP_CYLINDRICAL_TOL)
		    return 1;
	    }
	}
    }

    return 0;
}

static int
torus_planar_join(const struct subbrep_shoal_data *data, const ON_BrepFace *face, const ON_Torus &torus, double *height, double *radius)
{
    for (int loop_index = 0; loop_index < data->shoal_loops_cnt; ++loop_index) {
	const ON_BrepLoop *loop = &(data->i->brep->m_L[data->shoal_loops[loop_index]]);
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const ON_BrepEdge *edge = loop->Trim(trim_index)->Edge();
	    if (!edge)
		continue;
	    for (int edge_trim_index = 0; edge_trim_index < edge->TrimCount(); ++edge_trim_index) {
		const ON_BrepTrim *adjacent_trim = edge->Trim(edge_trim_index);
		const ON_BrepFace *adjacent_face = adjacent_trim ? adjacent_trim->Face() : NULL;
		if (!adjacent_face || adjacent_face == face || !adjacent_face->SurfaceOf()->IsPlanar(NULL, BREP_PLANAR_TOL))
		    continue;
		const ON_3dPoint point = edge->PointAt(edge->Domain().Mid());
		ON_3dVector radial = point - torus.Center();
		*height = radial * torus.plane.Normal();
		radial -= *height * torus.plane.Normal();
		*radius = radial.Length();
		return 1;
	    }
	}
    }

    return 0;
}

static int
torus_normal_orientation(const ON_BrepFace *face, const ON_Torus &torus)
{
    const ON_Surface *surface = face->SurfaceOf();
    const double u = surface->Domain(0).Mid();
    const double v = surface->Domain(1).Mid();
    ON_3dPoint point;
    ON_3dVector normal;
    if (!surface->EvNormal(u, v, point, normal))
	return 0;

    ON_3dVector radial = point - torus.Center();
    radial -= (radial * torus.plane.Normal()) * torus.plane.Normal();
    if (!radial.Unitize())
	return 0;
    const ON_3dPoint tube_center = torus.Center() + torus.major_radius * radial;
    const double orientation = (point - tube_center) * normal;
    if (NEAR_ZERO(orientation, VUNITIZE_TOL))
	return 0;

    int sign = (orientation < 0.0) ? -1 : 1;
    if (face->m_bRev)
	sign = -sign;
    return sign;
}

struct torus_end_ring {
    double height = 0.0;
    double radius = 0.0;
    double sweep = 0.0;
    int sense = 0;
    std::map<int, int> vertex_degree;
};

/* Two complete coaxial rings with the inner branch on their trimmed
 * side bound a radial core. A major-radius cylinder minus the tube
 * leaves that core; a larger backing cylinder leaves an extra outer ring. */
static bool
inner_torus_band(struct subbrep_shoal_data *data, const ON_Torus &torus,
    const std::set<int> &boundary_edges, int orientation)
{
    const ON_Brep &brep = *data->i->brep;
    const ON_3dVector axis = torus.plane.Normal();
    const ON_Line centerline(torus.Center(), torus.Center() + axis);
    const double tolerance = BN_TOL_DIST;
    torus_end_ring rings[2];
    size_t ring_count = 0;
    if (torus.major_radius - torus.minor_radius <= tolerance)
	return false;

    std::set<int> shoal_loops;
    array_to_set(&shoal_loops, data->shoal_loops, data->shoal_loops_cnt);
    for (int loop_index : shoal_loops) {
	const ON_BrepLoop &loop = brep.m_L[loop_index];
	const ON_BrepFace *face = loop.Face();
	ON_Torus support;
	if (loop.m_type != ON_BrepLoop::outer || face->LoopCount() != 1 ||
		!face->SurfaceOf()->IsTorus(&support, tolerance) ||
		support.Center().DistanceTo(torus.Center()) > tolerance ||
		!support.plane.Normal().IsParallelTo(axis, VUNITIZE_TOL) ||
		!NEAR_EQUAL(support.major_radius, torus.major_radius, tolerance) ||
		!NEAR_EQUAL(support.minor_radius, torus.minor_radius, tolerance) ||
		torus_normal_orientation(face, torus) != orientation)
	    return false;
    }
    for (int edge_index : boundary_edges) {
	const ON_BrepEdge &edge = brep.m_E[edge_index];
	ON_Arc arc;
	if (edge.TrimCount() != 2 || !edge.IsArc(nullptr, &arc, tolerance) ||
		centerline.DistanceTo(arc.Center()) > tolerance ||
		arc.Radius() <= tolerance || arc.Radius() > torus.major_radius + tolerance)
	    return false;
	const int parallel = arc.plane.Normal().IsParallelTo(axis, VUNITIZE_TOL);
	if (!parallel)
	    return false;
	const ON_BrepTrim *trim = edge.Trim(0);
	if (!shoal_loops.count(trim->m_li))
	    trim = edge.Trim(1);
	if (!shoal_loops.count(trim->m_li))
	    return false;
	const int sense = (trim->m_bRev3d ^ trim->Face()->m_bRev) ? -parallel : parallel;
	const double height = (arc.Center() - torus.Center()) * axis;
	const double radius = arc.Radius();
	if (!NEAR_EQUAL(hypot(radius - torus.major_radius, height),
		torus.minor_radius, tolerance))
	    return false;
	size_t ring_index = 0;
	while (ring_index < ring_count &&
		!NEAR_EQUAL(rings[ring_index].height, height, tolerance))
	    ++ring_index;
	if (ring_index == ring_count) {
	    if (ring_count == sizeof(rings) / sizeof(rings[0]))
		return false;
	    rings[ring_count].height = height;
	    rings[ring_count].radius = radius;
	    rings[ring_count].sense = sense;
	    ++ring_count;
	}
	torus_end_ring &ring = rings[ring_index];
	if (sense != ring.sense || !NEAR_EQUAL(radius, ring.radius, tolerance))
	    return false;
	ring.sweep += arc.AngleRadians();
	++ring.vertex_degree[edge.m_vi[0]];
	++ring.vertex_degree[edge.m_vi[1]];
    }
    if (ring_count != sizeof(rings) / sizeof(rings[0]))
	return false;
    for (const torus_end_ring &ring : rings) {
	if (!NEAR_EQUAL(ring.sweep, M_2PI, tolerance / ring.radius))
	    return false;
	for (const auto &vertex : ring.vertex_degree) {
	    if (vertex.second != 2)
		return false;
	}
    }

    if (rings[1].height < rings[0].height)
	std::swap(rings[0], rings[1]);
    if (rings[0].sense != -orientation || rings[1].sense != orientation)
	return false;
    const double bottom = rings[0].height;
    const double top = rings[1].height;

    struct csg_object_params *tube;
    BU_GET(tube, struct csg_object_params);
    csg_object_params_init(tube, data);
    tube->csg_id = (*(data->i->obj_cnt))++;
    tube->csg_type = TORUS;
    tube->bool_op = orientation < 0 ? CSG_BOOL_SUBTRACT : CSG_BOOL_UNION;
    BN_VMOVE(tube->origin, torus.Center());
    BN_VMOVE(tube->hv, axis);
    tube->radius = torus.major_radius;
    tube->r2 = torus.minor_radius;
    bu_ptbl_ins(data->shoal_children, (long *)tube);

    data->params->csg_type = CYLINDER;
    data->params->negative = -orientation;
    data->params->bool_op = orientation < 0 ? CSG_BOOL_UNION : CSG_BOOL_SUBTRACT;
    VJOIN1(data->params->origin, torus.Center(), bottom, axis);
    VSCALE(data->params->hv, axis, top - bottom);
    data->params->height = top - bottom;
    data->params->radius = torus.major_radius;
    return true;
}

int
tor_implicit_params(struct subbrep_shoal_data *data, int face_index,
    const std::set<int> &boundary_edges)
{
    const ON_BrepFace *face = &(data->i->brep->m_F[face_index]);
    ON_Torus torus;

    if (face->SurfaceOf()->IsTorus(&torus, BN_TOL_DIST)) {
	const int orientation = torus_normal_orientation(face, torus);
	if (orientation && inner_torus_band(data, torus, boundary_edges, orientation))
	    return 0;
    }

    if (!face->SurfaceOf()->IsTorus(&torus, BREP_TOROIDAL_TOL))
	return -1;
    int orientation = torus_cylinder_orientation(data, face, torus);
    if (!orientation)
	orientation = torus_normal_orientation(face, torus);
    if (!orientation)
	return -1;

    data->params->csg_type = TORUS;
    data->params->negative = orientation;
    data->params->bool_op = (orientation == -1) ? '-' : 'u';
    BN_VMOVE(data->params->origin, torus.Center());
    BN_VMOVE(data->params->hv, torus.plane.Normal());
    data->params->radius = torus.major_radius;
    data->params->r2 = torus.minor_radius;

    const int sample_intervals = 16;
    double minimum_height = std::numeric_limits<double>::max();
    double maximum_height = std::numeric_limits<double>::lowest();
    for (int loop_index = 0; loop_index < data->shoal_loops_cnt; ++loop_index) {
	const ON_BrepLoop *loop = &(data->i->brep->m_L[data->shoal_loops[loop_index]]);
	const ON_BrepFace *sample_face = loop->Face();
	double minimum_u = std::numeric_limits<double>::max();
	double maximum_u = std::numeric_limits<double>::lowest();
	double minimum_v = std::numeric_limits<double>::max();
	double maximum_v = std::numeric_limits<double>::lowest();
	for (int trim_index = 0; trim_index < loop->TrimCount(); ++trim_index) {
	    const ON_BrepTrim *trim = loop->Trim(trim_index);
	    const ON_3dPoint trim_points[] = {
		trim->PointAtStart(),
		trim->PointAt(trim->Domain().Mid()),
		trim->PointAtEnd()
	    };
	    for (const ON_3dPoint &trim_point : trim_points) {
		minimum_u = std::min(minimum_u, trim_point.x);
		maximum_u = std::max(maximum_u, trim_point.x);
		minimum_v = std::min(minimum_v, trim_point.y);
		maximum_v = std::max(maximum_v, trim_point.y);
	    }
	}
	for (int u_index = 0; u_index <= sample_intervals; ++u_index) {
	    const double u = minimum_u + (maximum_u - minimum_u) * u_index / sample_intervals;
	    for (int v_index = 0; v_index <= sample_intervals; ++v_index) {
		const double v = minimum_v + (maximum_v - minimum_v) * v_index / sample_intervals;
		const double height = (sample_face->PointAt(u, v) - torus.Center()) * torus.plane.Normal();
		minimum_height = std::min(minimum_height, height);
		maximum_height = std::max(maximum_height, height);
	    }
        }
    }

    if (maximum_height - minimum_height > BREP_TOROIDAL_TOL &&
	(minimum_height > -torus.minor_radius + BREP_TOROIDAL_TOL ||
	 maximum_height < torus.minor_radius - BREP_TOROIDAL_TOL)) {
	const ON_3dPoint clip_origin = torus.Center() + minimum_height * torus.plane.Normal();
	const ON_3dVector clip_height = (maximum_height - minimum_height) * torus.plane.Normal();
	double join_height = 0.0;
	double join_radius = 0.0;
	const int has_planar_join = torus_planar_join(data, face, torus, &join_height, &join_radius);
	if (orientation == -1) {
	    const double backing_minimum = (has_planar_join &&
		join_height > minimum_height + BREP_PLANAR_TOL &&
		join_height < maximum_height - BREP_PLANAR_TOL) ? join_height : minimum_height;
	    struct csg_object_params *torus_child;
	    BU_GET(torus_child, struct csg_object_params);
	    csg_object_params_init(torus_child, data);
	    torus_child->csg_id = (*(data->i->obj_cnt))++;
	    torus_child->csg_type = TORUS;
	    torus_child->bool_op = 'u';
	    BN_VMOVE(torus_child->origin, torus.Center());
	    BN_VMOVE(torus_child->hv, torus.plane.Normal());
	    torus_child->radius = torus.major_radius;
	    torus_child->r2 = torus.minor_radius;
	    bu_ptbl_ins(data->shoal_children, (long *)torus_child);

	    data->params->csg_type = CYLINDER;
	    VJOIN1(data->params->origin, torus.Center(), backing_minimum, torus.plane.Normal());
	    VSCALE(data->params->hv, torus.plane.Normal(), maximum_height - backing_minimum);
	    data->params->radius = torus.major_radius + torus.minor_radius;
	    data->params->r2 = 0.0;
	} else {
	    struct csg_object_params *clip;
	    BU_GET(clip, struct csg_object_params);
	    csg_object_params_init(clip, data);
	    clip->csg_id = (*(data->i->obj_cnt))++;
	    clip->csg_type = CYLINDER;
	    clip->bool_op = '+';
	    BN_VMOVE(clip->origin, clip_origin);
	    BN_VMOVE(clip->hv, clip_height);
	    clip->radius = torus.major_radius + torus.minor_radius;
	    bu_ptbl_ins(data->shoal_children, (long *)clip);

	    if (has_planar_join &&
		join_height > minimum_height + BREP_PLANAR_TOL &&
		join_height < maximum_height - BREP_PLANAR_TOL) {
		struct csg_object_params *middle;
		BU_GET(middle, struct csg_object_params);
		csg_object_params_init(middle, data);
		middle->csg_id = (*(data->i->obj_cnt))++;
		middle->csg_type = CYLINDER;
		middle->bool_op = 'u';
		BN_VMOVE(middle->origin, clip_origin);
		VSCALE(middle->hv, torus.plane.Normal(), join_height - minimum_height);
		middle->radius = join_radius;
		bu_ptbl_ins(data->shoal_children, (long *)middle);
	    }
	}
    }

    return 1;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
