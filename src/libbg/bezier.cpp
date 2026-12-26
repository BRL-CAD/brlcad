/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"
#include <algorithm>
#include <array>
#include <cfenv>
#include <cmath>
#include <limits>
#include <memory>
#include "bg/bezier.h"
#include "geogram/numerics/multi_precision.h"
namespace {
namespace bg_conic {
struct Interval {
    long double lo, hi;
    Interval(long double value = 0.0L)
      : lo(value)
      , hi(value)
    {
    }
    Interval(long double lower, long double upper)
      : lo(lower)
      , hi(upper)
    {
    }
};

inline long double
down(long double value)
{
    return std::nextafter(value, -std::numeric_limits<long double>::infinity());
}
inline long double
up(long double value)
{
    return std::nextafter(value, std::numeric_limits<long double>::infinity());
}
inline Interval
operator+(const Interval &a, const Interval &b)
{
    return {down(a.lo + b.lo), up(a.hi + b.hi)};
}
inline Interval
operator-(const Interval &a, const Interval &b)
{
    return {down(a.lo - b.hi), up(a.hi - b.lo)};
}
inline Interval
operator*(const Interval &a, const Interval &b)
{
    const long double values[] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
    return {down(*std::min_element(values, values + 4)), up(*std::max_element(values, values + 4))};
}
inline int
sign(const Interval &value)
{
    return value.lo > 0.0L ? 1 : value.hi < 0.0L ? -1 : 0;
}
inline Interval
operator/(const Interval &a, const Interval &b)
{
    if (!sign(b)) {
	const auto infinity = std::numeric_limits<long double>::infinity();
	return {-infinity, infinity};
    }
    return a * Interval(down(1.0L / b.hi), up(1.0L / b.lo));
}
inline long double
midpoint(const Interval &value)
{
    return 0.5L * (value.lo + value.hi);
}
inline bool
exact_zero(const Interval &value)
{
    return std::fpclassify(value.lo) == FP_ZERO && std::fpclassify(value.hi) == FP_ZERO;
}
inline bool
parameter_bounds(const Interval &l0, const Interval &l1, const Interval &l2, Interval &parameter)
{
    if (exact_zero(l1) && exact_zero(l2) && sign(l0)) {
	parameter = Interval(0);
	return true;
    }
    if (exact_zero(l0) && exact_zero(l1) && sign(l2)) {
	parameter = Interval(1);
	return true;
    }
    const auto denominator0 = Interval(2) * l0 + l1, denominator1 = l1 + Interval(2) * l2;
    if (sign(denominator0) &&
        (!sign(denominator1) || fabsl(midpoint(denominator0)) > fabsl(midpoint(denominator1))))
	parameter = l1 / denominator0;
    else if (sign(denominator1))
	parameter = Interval(2) * l2 / denominator1;
    else
	return false;
    return true;
}
using Quadratic = std::array<Interval, 3>;
using Quartic = std::array<Interval, 5>;

template<size_t Count>
inline Interval
evaluate(const std::array<Interval, Count> &coefficients, const Interval &t)
{
    auto work = coefficients;
    for (size_t degree = Count - 1; degree; --degree)
	for (size_t i = 0; i < degree; ++i)
	    work[i] = (Interval(1) - t) * work[i] + t * work[i + 1];
    return work[0];
}

struct Point {
    long double x, y;
    bool valid() const
    {
	return std::isfinite(x) && std::isfinite(y);
    }
    long double distance(const Point &other) const
    {
	return std::hypot(x - other.x, y - other.y);
    }
};
struct Curve {
    const double (*controls)[3];
    int degree;
    Point point(long double parameter) const
    {
	long double work[3][3]{};
	for (int i = 0; i <= degree; ++i)
	    for (int coordinate : {0, 1, 2})
		work[i][coordinate] = controls[i][coordinate];
	for (int level = degree; level; --level)
	    for (int i = 0; i < level; ++i)
		for (int coordinate : {0, 1, 2})
		    work[i][coordinate] =
		        (1.0L - parameter) * work[i][coordinate] + parameter * work[i + 1][coordinate];
	return {work[0][0] / work[0][2], work[0][1] / work[0][2]};
    }
};

}
namespace exact_conic_coefficients {
using Expansion = GEOBRL::expansion;
struct Destroy {
    void operator()(Expansion *value) const
    {
	Expansion::delete_expansion_on_heap(value);
    }
};
using Exact = std::unique_ptr<Expansion, Destroy>;
using Point = std::array<const Expansion *, 3>;
inline Exact
number(double value)
{
    Exact result(Expansion::new_expansion_on_heap(1));
    result->assign(value);
    return result;
}
inline Exact
product(const Expansion &a, const Expansion &b)
{
    Exact result(Expansion::new_expansion_on_heap(Expansion::product_capacity(a, b)));
    result->assign_product(a, b);
    return result;
}
inline Exact
scaled(const Expansion &a, double b)
{
    Exact result(Expansion::new_expansion_on_heap(Expansion::product_capacity(a, b)));
    result->assign_product(a, b);
    return result;
}
inline Exact
sum(const Expansion &a, const Expansion &b)
{
    Exact result(Expansion::new_expansion_on_heap(Expansion::sum_capacity(a, b)));
    result->assign_sum(a, b);
    return result;
}
inline Exact
difference(const Expansion &a, const Expansion &b)
{
    Exact result(Expansion::new_expansion_on_heap(Expansion::diff_capacity(a, b)));
    result->assign_diff(a, b);
    return result;
}
inline Exact
determinant(const Point &a, const Point &b, const Point &c)
{
    Exact result(Expansion::new_expansion_on_heap(
        Expansion::det3x3_capacity(*a[0], *a[1], *a[2], *b[0], *b[1], *b[2], *c[0], *c[1], *c[2])));
    result->assign_det3x3(*a[0], *a[1], *a[2], *b[0], *b[1], *b[2], *c[0], *c[1], *c[2]);
    return result;
}
inline bg_conic::Interval
enclosure(const Expansion &value)
{
    if (!value.sign())
	return bg_conic::Interval(0);
    bg_conic::Interval out;
    for (GEOBRL::index_t i = 0; i < value.length(); ++i)
	out = out + bg_conic::Interval(value[i]);
    return out;
}
inline bool
build(const double first[3][3],
    const double second[3][3],
    int second_degree,
    bg_conic::Quadratic (&dual)[3],
    bg_conic::Quartic &coefficients)
{
    std::array<std::array<std::array<double, 3>, 3>, 2> controls{};
    const int counts[] = {3, second_degree + 1};
    const double (*inputs[])[3] = {first, second};
    for (int side : {0, 1}) {
	for (int i = 0; i < counts[side]; ++i) {
	    if (!(inputs[side][i][2] > 0.0))
		return false;
	    for (int coordinate : {0, 1, 2})
		controls[side][i][coordinate] = inputs[side][i][coordinate];
	}
    }
    // Common positive powers of two preserve the projective conics
    // exactly. Each final coefficient has degree six in these inputs.
    // Bounding their exponent spread keeps even the least significant
    // product bits normal, including the 53-bit input significands.
    constexpr int maximum_exponent_spread = 64;
    for (int coordinate : {0, 1, 2}) {
	int lowest = std::numeric_limits<int>::max();
	int highest = std::numeric_limits<int>::min();
	for (int side : {0, 1}) {
	    for (int i = 0; i < counts[side]; ++i) {
		const double value = controls[side][i][coordinate];
		if (!std::isfinite(value))
		    return false;
		if (std::fpclassify(value) == FP_ZERO)
		    continue;
		int exponent;
		std::frexp(value, &exponent);
		lowest = std::min(lowest, exponent);
		highest = std::max(highest, exponent);
	    }
	}
	if (lowest == std::numeric_limits<int>::max() || highest - lowest > maximum_exponent_spread)
	    return false;
	for (int side : {0, 1})
	    for (int i = 0; i < counts[side]; ++i)
		controls[side][i][coordinate] = std::scalbn(controls[side][i][coordinate], -highest);
    }
    std::array<std::array<std::array<Exact, 3>, 3>, 2> owned;
    Point points[2][3];
    for (int side : {0, 1}) {
	const bool linear = side && second_degree == 1;
	for (int i = 0; i < 3; ++i) {
	    const int index = linear ? i / 2 : i;
	    for (int j = 0; j < 3; ++j) {
		const auto value = number(controls[side][index][j]);
		if (linear && i == 1) {
		    const auto finish = number(controls[side][1][j]);
		    owned[side][i][j] = sum(*value, *finish);
		}
		else if (linear) {
		    owned[side][i][j] = scaled(*value, 2.0);
		}
		else {
		    owned[side][i][j] = number(controls[side][index][j]);
		}
		points[side][i][j] = owned[side][i][j].get();
	    }
	}
    }
    const auto rank = determinant(points[0][0], points[0][1], points[0][2]);
    if (!rank->sign())
	return false;
    std::array<std::array<Exact, 3>, 3> exact;
    for (int i = 0; i < 3; ++i) {
	exact[0][i] = determinant(points[1][i], points[0][1], points[0][2]);
	exact[1][i] = determinant(points[0][0], points[1][i], points[0][2]);
	exact[2][i] = determinant(points[0][0], points[0][1], points[1][i]);
	for (int j = 0; j < 3; ++j)
	    dual[j][i] = enclosure(*exact[j][i]);
    }
    constexpr int quadratic[] = {1, 2, 1};
    constexpr int quartic[] = {1, 4, 6, 4, 1};
    // Twelve clears every Bernstein product denominator, so the
    // complete coefficient expression remains exact binary arithmetic.
    constexpr int common_denominator = 12;
    for (int k = 0; k < 5; ++k) {
	auto total = number(0.0);
	for (int i = 0; i < 3; ++i) {
	    const int j = k - i;
	    if (j < 0 || j > 2)
		continue;
	    const auto middle_product = product(*exact[1][i], *exact[1][j]);
	    const auto outer_product = product(*exact[0][i], *exact[2][j]);
	    const auto four_second = scaled(*outer_product, 4.0);
	    const auto value = difference(*middle_product, *four_second);
	    const auto term = scaled(*value, common_denominator / quartic[k] * quadratic[i] * quadratic[j]);
	    total = sum(*total, *term);
	}
	coefficients[k] = enclosure(*total);
    }
    return true;
}
}

}

int
bg_bezier2d_conic_intersect(struct bg_conic_contacts *contacts,
    const double first[3][3],
    const double second[3][3],
    int second_degree,
    double tolerance)
{
    using namespace bg_conic;
    if (!contacts || !first || !second || (second_degree != 1 && second_degree != 2) || !(tolerance > 0.0) ||
        !std::isfinite(tolerance) || std::fegetround() != FE_TONEAREST)
	return 0;
    const Curve a{first, 2}, b{second, second_degree};
    bg_conic_contacts staged{};
    const auto append = [&](double ta, double tb) {
	// Only identical native parameters are duplicates. A proximity
	// test here could erase a second topological cut.
	for (size_t i = 0; i < staged.count; ++i)
	    if (std::fpclassify(staged.parameters[i][0] - ta) == FP_ZERO &&
	        std::fpclassify(staged.parameters[i][1] - tb) == FP_ZERO)
		return;
	staged.parameters[staged.count][0] = ta;
	staged.parameters[staged.count][1] = tb;
	++staged.count;
    };
    const auto finish = [&]() {
	for (int i : {0, 1}) {
	    for (int j : {0, 1}) {
		const auto pa = a.point(i), pb = b.point(j);
		if (!pa.valid() || !pb.valid())
		    return 0;
		if (pa.distance(pb) <= tolerance)
		    append(i, j);
	    }
	}
	*contacts = staged;
	return 1;
    };
    long double minimum_weight = std::numeric_limits<long double>::infinity();
    long double maximum_weight = 0.0L;
    long double lower[2] = {minimum_weight, minimum_weight};
    long double upper[2] = {-minimum_weight, -minimum_weight};
    const double (*inputs[])[3] = {first, second};
    for (int side : {0, 1}) {
	const int count = side ? second_degree + 1 : 3;
	for (int i = 0; i < count; ++i) {
	    const double *p = inputs[side][i];
	    if (!(p[2] > 0.0) || !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
		return 0;
	    if (side) {
		minimum_weight = std::min(minimum_weight, static_cast<long double>(p[2]));
		maximum_weight = std::max(maximum_weight, static_cast<long double>(p[2]));
		for (int coordinate : {0, 1}) {
		    const auto value = Interval(p[coordinate]) / Interval(p[2]);
		    lower[coordinate] = std::min(lower[coordinate], value.lo);
		    upper[coordinate] = std::max(upper[coordinate], value.hi);
		}
	    }
	}
    }
    Quadratic dual[3];
    Quartic coefficients;
    if (!exact_conic_coefficients::build(first, second, second_degree, dual, coefficients))
	return false;
    int previous = 0, variations = 0, initial_sign = 0;
    for (size_t i = 0; i < coefficients.size(); ++i) {
	const int current = sign(coefficients[i]);
	if (!current) {
	    if (exact_zero(coefficients[i]))
		continue;
	    return false;
	}
	if (!initial_sign)
	    initial_sign = current;
	if (previous && current != previous)
	    ++variations;
	previous = current;
    }
    if (!initial_sign)
	return false;
    if (variations > 1 || (variations && initial_sign == previous))
	return false;
    // Sign variation counts roots only in the open interval. Recover
    // endpoint roots through the same projective coordinates as proper
    // crossings, including endpoints that meet the other arc's interior.
    for (int end : {0, 1}) {
	if (!exact_zero(coefficients[end ? 4 : 0]))
	    continue;
	const int index = end ? 2 : 0;
	Interval parameter;
	if (!parameter_bounds(dual[0][index], dual[1][index], dual[2][index], parameter))
	    return false;
	if (parameter.hi < 0.0L || parameter.lo > 1.0L)
	    continue;
	if (parameter.lo < 0.0L || parameter.hi > 1.0L)
	    return false;
	const double ta = static_cast<double>(midpoint(parameter));
	const auto pa = a.point(ta), pb = b.point(end);
	if (!pa.valid() || !pb.valid() || pa.distance(pb) > 0.5 * tolerance)
	    return false;
	append(ta, end);
    }
    if (!variations)
	return finish();

    // The L1 norm of the degree-n Bernstein derivative is at most
    // 2*n. The weight ratio and control diameter bound the rational
    // quotient derivative everywhere on the original interval.
    const auto ratio = Interval(maximum_weight) / Interval(minimum_weight);
    const long double diameter = up(std::hypot(up(upper[0] - lower[0]), up(upper[1] - lower[1])));
    const long double speed = (Interval(4) * ratio * ratio * Interval(diameter)).hi;
    if (!(speed > 0.0L) || !std::isfinite(speed))
	return false;
    long double low = 0.0L, high = 1.0L;
    const long double precision = down(static_cast<long double>(tolerance) / 4.0L);
    constexpr int maximum_iterations = 2 * std::numeric_limits<long double>::digits;
    int iteration = 0;
    while (up(speed * up(high - low)) > precision) {
	if (++iteration > maximum_iterations)
	    return false;
	const long double middle = 0.5L * (low + high);
	const auto advance = [&](long double parameter) {
	    if (!(parameter > low && parameter < high))
		return false;
	    const int side = sign(evaluate(coefficients, Interval(parameter)));
	    if (!side)
		return false;
	    if (side == initial_sign)
		low = parameter;
	    else
		high = parameter;
	    return true;
	};
	if (advance(middle))
	    continue;
	const long double left = 0.5L * (low + middle), right = 0.5L * (middle + high);
	const bool left_advanced = advance(left), right_advanced = advance(right);
	if (!left_advanced && !right_advanced)
	    return false;
    }
    const Interval root(low, high);
    const auto l0 = evaluate(dual[0], root), l1 = evaluate(dual[1], root), l2 = evaluate(dual[2], root);
    Interval parameter;
    if (!parameter_bounds(l0, l1, l2, parameter))
	return false;
    if (parameter.hi < 0.0L || parameter.lo > 1.0L)
	return finish();
    if (!(parameter.lo > 0.0L && parameter.hi < 1.0L))
	return false;
    const double ta = static_cast<double>(midpoint(parameter));
    const double tb = static_cast<double>(midpoint(root));
    const auto pa = a.point(ta), pb = b.point(tb);
    if (!pa.valid() || !pb.valid() || pa.distance(pb) > 0.5 * tolerance)
	return false;
    append(ta, tb);
    return finish();
}
