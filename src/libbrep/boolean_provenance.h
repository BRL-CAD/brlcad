/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_PROVENANCE_H
#define LIBBREP_BOOLEAN_PROVENANCE_H

#include "brep.h"
#include "brep_except.h"
#include "boolean_topology.h"


// A working trim can pass through several copies and loop reversals before
// assembly.  Store the directed, normalized interval on the curve itself:
// an address table would silently lose the association on Duplicate().
// OpenNURBS copies this data but never archives it.  Strip it before
// handing a curve to the output B-Rep.
#ifdef _MSC_VER
// This internal class shares transient boundary data with libbrep tests.
// The shared_ptr specialization has no DLL export of its own.
#  pragma warning(push)
#  pragma warning(disable: 4251)
#endif
class BREP_EXPORT BooleanSectionData : public ON_UserData {
    ON_OBJECT_DECLARE(BooleanSectionData);
public:
    // Source trims live on the immutable operands for the duration
    // of the operation. The two sides of a seam are distinct trims.
    const ON_BrepTrim *source = nullptr;
    int index = -1;
    ON_Interval span;
    std::shared_ptr<const BooleanBoundarySource> boundary;
    int boundary_side = -1;

    BooleanSectionData()
    {
	m_userdata_uuid = ON_CLASS_ID(BooleanSectionData);
	m_userdata_copycount = 1;
    }

    static BooleanSectionData *Get(const ON_Curve &curve)
    {
	return Cast(curve.GetUserData(ON_CLASS_ID(BooleanSectionData)));
    }

    static void Copy(const ON_Curve &source, ON_Curve &destination)
    {
	if (const BooleanSectionData *data = Get(source))
	    Set(destination, data->index, data->span, data->source,
		data->boundary, data->boundary_side, data->m_userdata_xform);
    }

    static void Set(ON_Curve &curve, int id, const ON_Interval &range,
	const ON_BrepTrim *source = nullptr,
	const std::shared_ptr<const BooleanBoundarySource> &boundary = {}, int side = -1,
	const ON_Xform &chart = ON_Xform::IdentityTransformation)
    {
	BooleanSectionData *data = Get(curve);
	if (!data) {
	    std::unique_ptr<BooleanSectionData> added(new BooleanSectionData);
	    if (!curve.AttachUserData(added.get()))
		throw GeometryGenerationError("Cannot identify an intersection trim.\n");
	    data = added.release();
	}
	data->source = source;
	data->index = id;
	data->span = range;
	data->boundary = boundary;
	data->boundary_side = side;
	data->m_userdata_xform = chart;

	// Linking flattens nested polycurves.  Preserve the parent interval
	// on each constituent even if its own parameter domain differs.
	ON_PolyCurve *poly = ON_PolyCurve::Cast(&curve);
	if (poly) {
	    for (int i = 0; i < poly->Count(); ++i) {
		ON_Interval part = poly->Domain().NormalizedParameterAt(poly->SegmentDomain(i));
		Set(*poly->SegmentCurve(i), id, boolean_subdomain(range, part), source, boundary, side, chart);
	    }
	}
    }

    double NativeParameter(const ON_Curve &curve, double parameter) const
    {
	if (!boundary || boundary_side < 0 || boundary_side > 1 ||
	    !boundary->traces[boundary_side] || !span.IsValid() ||
	    !curve.Domain().IsIncreasing())
	    return ON_UNSET_VALUE;
	const double fraction = boolean_span_parameter(span, curve.Domain().NormalizedParameterAt(parameter));
	return boolean_span_parameter(boundary->traces[boundary_side]->Domain(), fraction);
    }

    std::shared_ptr<const BooleanBoundaryJunction>
    Junction(const ON_Curve &curve, double parameter) const
    {
	const double native = NativeParameter(curve, parameter);
	return ON_IsValid(native) ?
	    brep_boolean_boundary_junction(*boundary, boundary_side, native) : nullptr;
    }

    static void Clear(ON_Curve &curve)
    {
	delete Get(curve);
	ON_PolyCurve *poly = ON_PolyCurve::Cast(&curve);
	if (poly) {
	    for (int i = 0; i < poly->Count(); ++i)
		Clear(*poly->SegmentCurve(i));
	}
    }

    static void ReverseSpan(ON_Curve &curve)
    {
	if (BooleanSectionData *data = Get(curve))
	    data->span.Swap();
	ON_PolyCurve *poly = ON_PolyCurve::Cast(&curve);
	if (poly) {
	    for (int i = 0; i < poly->Count(); ++i)
		ReverseSpan(*poly->SegmentCurve(i));
	}
    }
};
#ifdef _MSC_VER
#  pragma warning(pop)
#endif


#endif
