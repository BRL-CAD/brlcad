/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#include "common.h"

#include "bu/app.h"
#include "bu/log.h"

#include "brep.h"
#include "brep/intersect.h"

#include "../brep_defines.h"


static const double EQUIVALENCE_TOLERANCE = INTERSECTION_TOL;
static const double CERTIFIED_OFFSET_SCALE = 0.125;
static const double UNCERTIFIED_OFFSET_SCALE = 2.0;
static const double CERTIFIED_OFFSET = EQUIVALENCE_TOLERANCE * CERTIFIED_OFFSET_SCALE;
static const double UNCERTIFIED_OFFSET = EQUIVALENCE_TOLERANCE * UNCERTIFIED_OFFSET_SCALE;
static const double CURVE_LENGTH = 10.0;
static const double CURVED_PATH_HEIGHT = 1.0;
static const double RETRACED_FIRST_X = 2.5;
static const double RETRACED_SECOND_X = 7.5;


static int
check_equivalence(const char *description,
		  const ON_Curve *first_curve,
		  const ON_Curve *second_curve,
		  bool reverse_second,
		  bool expected, double tolerance = EQUIVALENCE_TOLERANCE)
{
    const bool actual = ON_CurvesAreEquivalent(first_curve, second_curve,
	tolerance, reverse_second);
    if (actual != expected) {
	bu_log("%s returned %d instead of %d\n", description, actual, expected);
	return 1;
    }

    return 0;
}


// A rational weight scale changes the representation alone. A small
// relative weight change or control displacement also has a bounded
// effect on the entire curve, even below chord subdivision precision.
static int
check_rational_basis()
{
    ON_NurbsCurve reference;
    const ON_Ellipse ellipse(ON_xy_plane, CURVE_LENGTH, CURVE_LENGTH * 0.5);
    if (!ellipse.GetNurbForm(reference) ||
	!reference.Trim(ON_Interval(reference.Domain().Min(),
	    reference.Domain().ParameterAt(0.25))))
	return 1;

    int failures = 0;
    const double weight_scale = 2.0;
    for (double tolerance : {EQUIVALENCE_TOLERANCE,
	    EQUIVALENCE_TOLERANCE * ON_SQRT_EPSILON}) {
	for (bool reweight : {false, true}) {
	    for (bool reverse : {false, true}) {
		for (double offset_scale : {0.0, CERTIFIED_OFFSET_SCALE, UNCERTIFIED_OFFSET_SCALE}) {
		    ON_NurbsCurve candidate(reference);
		    for (int i = 0; i < candidate.CVCount(); ++i) {
			ON_4dPoint p;
			if (!candidate.GetCV(i, p))
			    return failures + 1;
			// Reserve space for reweighting within the same
			// quarter-tolerance certificate as the displacement.
			const double relative_weight = reweight && i == candidate.CVCount() / 2 ?
			    1.0 + CERTIFIED_OFFSET_SCALE * tolerance / CURVE_LENGTH : 1.0;
			const double scale = weight_scale * relative_weight;
			p = ON_4dPoint((p.x + p.w * offset_scale * tolerance) * scale,
			    p.y * scale, p.z * scale, p.w * scale);
			if (!candidate.SetCV(i, p))
			    return failures + 1;
		    }
		    if (!candidate.SetDomain(-CURVE_LENGTH, CURVE_LENGTH) ||
			(reverse && !candidate.Reverse()))
			return failures + 1;
		    failures += check_equivalence("rational common basis", &reference,
			&candidate, reverse, offset_scale < 1.0, tolerance);
		}
	    }
	}
    }
    return failures;
}


static int
check_knot_displacement()
{
    // An interior knot changes this curved locus while preserving
    // every control and endpoint. A fixed parameter tolerance cannot
    // certify equivalence at a finer geometric tolerance.
    ON_NurbsCurve reference(3, false, 3, 4);
    const ON_3dPoint controls[] = {
	ON_3dPoint::Origin, ON_3dPoint(0.0, CURVE_LENGTH, 0.0),
	ON_3dPoint(CURVE_LENGTH, CURVE_LENGTH, 0.0), ON_3dPoint(CURVE_LENGTH, 0.0, 0.0)
    };
    for (int i = 0; i < reference.CVCount(); ++i)
	if (!reference.SetCV(i, controls[i]))
	    return 1;
    if (!reference.MakeClampedUniformKnotVector())
	return 1;
    int failures = 0;
    for (bool resolved : {false, true}) {
	ON_NurbsCurve candidate(reference);
	const int knot = candidate.Degree();
	const double shift = resolved ? ON_ZERO_TOLERANCE : ON_EPSILON;
	if (!candidate.SetKnot(knot, candidate.Knot(knot) + shift))
	    return failures + 1;
	for (bool reverse : {false, true}) {
	    if (reverse && !candidate.Reverse())
		return failures + 1;
	    failures += check_equivalence("sub-tolerance knot displacement", &reference,
		&candidate, reverse, true);
	    failures += check_equivalence("fine knot displacement", &reference,
		&candidate, reverse, !resolved, EQUIVALENCE_TOLERANCE * ON_SQRT_EPSILON);
	}
    }
    return failures;
}


static int
check_curved_paths_are_not_equivalent()
{
    ON_NurbsCurve upper_curve(3, false, 3, 3);
    ON_NurbsCurve lower_curve(3, false, 3, 3);
    if (!upper_curve.SetCV(0, ON_3dPoint::Origin) ||
	!upper_curve.SetCV(1, ON_3dPoint(CURVE_LENGTH * 0.5,
	    CURVED_PATH_HEIGHT, 0.0)) ||
	!upper_curve.SetCV(2, ON_3dPoint(CURVE_LENGTH, 0.0, 0.0)) ||
	!upper_curve.MakeClampedUniformKnotVector() ||
	!lower_curve.SetCV(0, ON_3dPoint::Origin) ||
	!lower_curve.SetCV(1, ON_3dPoint(CURVE_LENGTH * 0.5,
	    -CURVED_PATH_HEIGHT, 0.0)) ||
	!lower_curve.SetCV(2, ON_3dPoint(CURVE_LENGTH, 0.0, 0.0)) ||
	!lower_curve.MakeClampedUniformKnotVector() || !lower_curve.Reverse())
    {
	return 1;
    }

    return check_equivalence("different curved paths", &upper_curve,
	&lower_curve, true, false);
}


static int
check_retraced_path_is_not_equivalent()
{
    ON_LineCurve line(ON_3dPoint::Origin,
	ON_3dPoint(CURVE_LENGTH, 0.0, 0.0));
    ON_3dPointArray retraced_points;
    retraced_points.Append(ON_3dPoint(CURVE_LENGTH, 0.0, 0.0));
    retraced_points.Append(ON_3dPoint(RETRACED_FIRST_X, 0.0, 0.0));
    retraced_points.Append(ON_3dPoint(RETRACED_SECOND_X, 0.0, 0.0));
    retraced_points.Append(ON_3dPoint::Origin);
    ON_PolylineCurve retraced_curve(retraced_points);

    return check_equivalence("retraced path", &line, &retraced_curve,
	true, false);
}


// A box around a diagonal stays wider than the coincidence tolerance
// even after the maximum number of subdivisions. The curve itself is
// straight, including when its parameter speed varies.
static int
check_oblique_chord()
{
    const ON_3dPoint end(CURVE_LENGTH, -CURVE_LENGTH, CURVE_LENGTH);
    const ON_LineCurve chord(ON_3dPoint::Origin, end);
    const ON_3dPoint middle = chord.PointAt(chord.Domain().Mid());
    ON_3dPointArray points;
    points.Append(end);
    points.Append(middle);
    points.Append(ON_3dPoint::Origin);
    const ON_PolylineCurve segmented(points);

    const double weight = 0.5;
    ON_NurbsCurve rational(3, true, 3, 3);
    if (!rational.SetCV(0, ON_3dPoint::Origin) ||
	!rational.SetCV(1, ON_4dPoint(middle.x * weight, middle.y * weight,
	    middle.z * weight, weight)) ||
	!rational.SetCV(2, end) || !rational.MakeClampedUniformKnotVector())
	return 1;
    return check_equivalence("segmented oblique chord", &chord, &segmented, true, true) +
	check_equivalence("rational oblique chord", &chord, &rational, false, true);
}


int
main(int, char *argv[])
{
    bu_setprogname(argv[0]);

    ON_LineCurve forward_line(ON_3dPoint::Origin,
	ON_3dPoint(CURVE_LENGTH, 0.0, 0.0));
    ON_LineCurve reverse_line(ON_3dPoint(CURVE_LENGTH, 0.0, 0.0),
	ON_3dPoint::Origin);
    ON_3dPointArray segmented_reverse_points;
    segmented_reverse_points.Append(ON_3dPoint(CURVE_LENGTH, 0.0, 0.0));
    segmented_reverse_points.Append(ON_3dPoint(RETRACED_SECOND_X, 0.0, 0.0));
    segmented_reverse_points.Append(ON_3dPoint(RETRACED_FIRST_X, 0.0, 0.0));
    segmented_reverse_points.Append(ON_3dPoint::Origin);
    ON_PolylineCurve segmented_reverse_curve(segmented_reverse_points);
    ON_LineCurve nearby_reverse_line(
	ON_3dPoint(CURVE_LENGTH, CERTIFIED_OFFSET, 0.0),
	ON_3dPoint(0.0, CERTIFIED_OFFSET, 0.0));
    ON_LineCurve separate_reverse_line(
	ON_3dPoint(CURVE_LENGTH, UNCERTIFIED_OFFSET, 0.0),
	ON_3dPoint(0.0, UNCERTIFIED_OFFSET, 0.0));

    return check_equivalence("exact reverse line", &forward_line,
	&reverse_line, true, true) +
	check_equivalence("opposite direction", &forward_line, &reverse_line,
	false, false) +
	check_equivalence("segmented reverse line", &forward_line,
	&segmented_reverse_curve, true, true) +
	check_equivalence("nearby reverse line", &forward_line,
	&nearby_reverse_line, true, true) +
	check_equivalence("separate reverse line", &forward_line,
	&separate_reverse_line, true, false) +
	check_oblique_chord() + check_rational_basis() + check_knot_displacement() +
	check_curved_paths_are_not_equivalent() +
	check_retraced_path_is_not_equivalent();
}
