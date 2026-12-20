/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BEZIER_LIFT_H
#define LIBBREP_BEZIER_LIFT_H

#include <array>
#include <memory>
#include <vector>

#include "brep.h"


// Use the same model-curve construction as Boolean assembly and trim
// validation. The caller owns the returned curve.
BREP_EXPORT ON_Curve *brep_boolean_lift_curve(const ON_Surface *, const ON_Curve &);


// Retain an unchanged source interval only when the input's model fit
// also bounds the replacement. The caller owns the returned curve.
BREP_EXPORT ON_Curve *brep_boolean_retained_curve(const ON_Surface &, const ON_Curve &,
    const ON_BrepTrim &, const ON_Interval &);


// Compose a rational Bezier patch with a Bezier trim in homogeneous
// coordinates. Keep the trim parameter, so later cuts can restrict
// the model edge and both endpoints without projecting a polyline.
inline std::unique_ptr<ON_NurbsCurve>
boolean_bezier_lift(const ON_Surface &surface, const ON_Curve &trim)
{
    const ON_NurbsSurface *patch = ON_NurbsSurface::Cast(&surface);
    if (!patch || patch->Dimension() != 3 || trim.Dimension() != 2 ||
	trim.SpanCount() != 1 ||
	patch->SpanCount(0) != 1 || patch->SpanCount(1) != 1 ||
	!patch->IsClamped(0) || !patch->IsClamped(1))
	return nullptr;

    // A quartic plane section on a quadratic ruled wall needs degree
    // twelve. Bound both the control net work and the order passed on
    // to subsequent intersection and projection routines.
    constexpr int max_degree = 12;
    const int degree_sum = patch->Degree(0) + patch->Degree(1);
    ON_NurbsCurve uv;
    if (degree_sum < 2 || trim.Degree() > max_degree / degree_sum ||
	trim.GetNurbForm(uv) != 1 || !uv.IsValid() || !uv.IsClamped() ||
	uv.SpanCount() != 1 || uv.Degree() > max_degree / degree_sum)
	return nullptr;

    // Store Bernstein coefficients multiplied by their binomial
    // factors. Products then become simple convolutions. The two
    // factors for each direction are w*(1-t) and w*t on the patch.
    const int n = uv.Degree();
    using Factors = std::vector<std::array<double, 2>>;
    Factors factors[2] = {Factors(n + 1), Factors(n + 1)};
    for (int i = 0; i <= n; ++i) {
	ON_3dPoint p;
	if (!uv.GetCV(i, p) || !(uv.Weight(i) > 0.0))
	    return nullptr;
	const double w = ON_BinomialCoefficient(i, n - i) * uv.Weight(i);
	for (int dir : {0, 1}) {
	    const ON_Interval d = patch->Domain(dir);
	    if (!d.Includes(p[dir]))
		return nullptr;
	    const double t = d.NormalizedParameterAt(p[dir]);
	    factors[dir][i] = {{w * (1.0 - t), w * t}};
	}
    }

    // Apply de Casteljau first along each row, then to the resulting
    // column. Each interpolation increases the degree by n.
    using Polynomial = std::vector<std::array<double, 4>>;
    const auto reduce = [n](std::vector<Polynomial> &row, const Factors &factor) {
	for (size_t count = row.size(); count > 1; --count) {
	    for (size_t i = 0; i + 1 < count; ++i) {
		Polynomial next(row[i].size() + n);
		for (size_t j = 0; j < row[i].size(); ++j) {
		    for (int k = 0; k <= n; ++k) {
			for (int c = 0; c < 4; ++c)
			    next[j+k][c] += row[i][j][c] * factor[k][0] +
				row[i+1][j][c] * factor[k][1];
		    }
		}
		row[i].swap(next);
	    }
	}
    };
    std::vector<Polynomial> column(patch->CVCount(0));
    for (int i = 0; i < patch->CVCount(0); ++i) {
	std::vector<Polynomial> row(patch->CVCount(1));
	for (int j = 0; j < patch->CVCount(1); ++j) {
	    ON_4dPoint p;
	    if (!patch->GetCV(i, j, p) || !(p.w > 0.0))
		return nullptr;
	    row[j].push_back({{p.x, p.y, p.z, p.w}});
	}
	reduce(row, factors[1]);
	column[i].swap(row.front());
    }
    reduce(column, factors[0]);

    const int degree = n * degree_sum;
    std::unique_ptr<ON_NurbsCurve> model(new ON_NurbsCurve(3, true, degree + 1, degree + 1));
    if (!model->MakeClampedUniformKnotVector(1.0) ||
	!model->SetDomain(trim.Domain().Min(), trim.Domain().Max()))
	return nullptr;
    for (int i = 0; i <= degree; ++i) {
	const double divisor = ON_BinomialCoefficient(i, degree - i);
	auto &cv = column.front()[i];
	for (double &coordinate : cv)
	    coordinate /= divisor;
	if (!(cv[3] > 0.0) || !model->SetCV(i, ON_4dPoint(cv.data())))
	    return nullptr;
    }
    if (!model->IsValid())
	return nullptr;
    return model;
}


#endif
