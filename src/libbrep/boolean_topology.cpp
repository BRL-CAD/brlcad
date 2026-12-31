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
#include <limits>
#include <map>
#include <vector>
#include "boolean_source.h"
#include "boolean_topology.h"
#include "brep_except.h"


// OpenNURBS moves and renumbers topology on Compact(). The second word
// travels with each element. The first word remains available to the
// assembler for its face indices and certified edge flags. Only private
// conversion solids use these slots, and they are cleared before return.
class BooleanTopologyData : public ON_UserData {
    ON_OBJECT_DECLARE(BooleanTopologyData);
public:
    BooleanTopologyScope keys;
    std::vector<BooleanTrimOrigin> origins;

    BooleanTopologyData()
    {
	m_userdata_uuid = ON_CLASS_ID(BooleanTopologyData);
	m_userdata_copycount = 1;
    }

    bool Transform(const ON_Xform &transform) override
    {
	std::map<const BooleanBoundarySource *, std::shared_ptr<const BooleanBoundarySource>> transformed;
	for (auto &origin : origins) {
	    if (!origin.boundary)
		continue;
	    auto known = transformed.find(origin.boundary.get());
	    if (known == transformed.end()) {
		auto source = std::make_shared<BooleanBoundarySource>(*origin.boundary);
		source->to_world = transform * source->to_world;
		known = transformed.emplace(origin.boundary.get(), source).first;
	    }
	    origin.boundary = known->second;
	}
	return ON_UserData::Transform(transform);
    }

    static BooleanTopologyData *Get(const ON_Brep &brep)
    {
	return Cast(brep.GetUserData(ON_CLASS_ID(BooleanTopologyData)));
    }

    static BooleanTopologyData &Attach(ON_Brep &brep, const BooleanTopologyScope &scope)
    {
	std::unique_ptr<BooleanTopologyData> data(new BooleanTopologyData);
	data->keys = scope;
	if (!brep.AttachUserData(data.get()))
	    throw GeometryGenerationError("Cannot track Boolean topology.\n");
	return *data.release();
    }

    int NewKey()
    {
	if (keys->next == std::numeric_limits<int>::max())
	    throw GeometryGenerationError("Boolean topology key space exhausted.\n");
	return keys->next++;
    }

    BooleanTrimOrigin *Origin(const ON_BrepTrim &trim)
    {
	const int slot = trim.m_trim_user.j[1];
	return slot > 0 && (size_t)slot <= origins.size() ? &origins[slot - 1] : nullptr;
    }

    void Record(ON_BrepTrim &trim, const BooleanTrimOrigin &origin)
    {
	if (origins.size() >= (size_t)std::numeric_limits<int>::max())
	    throw GeometryGenerationError("Too many Boolean trim intervals.\n");
	origins.push_back(origin);
	trim.m_trim_user.j[1] = (int)origins.size();
    }
};

ON_OBJECT_IMPLEMENT(BooleanTopologyData, ON_UserData, "ce194ec4-5d57-430e-b715-d0635a8b5246");


void
brep_boolean_forget(ON_Brep &brep)
{
    auto *data = BooleanTopologyData::Get(brep);
    if (!data)
	return;
    for (int i = 0; i < brep.m_V.Count(); ++i)
	brep.m_V[i].m_vertex_user.j[1] = 0;
    for (int i = 0; i < brep.m_E.Count(); ++i)
	brep.m_E[i].m_edge_user.j[1] = 0;
    for (int i = 0; i < brep.m_F.Count(); ++i)
	brep.m_F[i].m_face_user.j[1] = 0;
    for (int i = 0; i < brep.m_T.Count(); ++i)
	brep.m_T[i].m_trim_user.j[1] = 0;
    delete data;
}


void
brep_boolean_track(ON_Brep &brep, const BooleanTopologyScope &scope)
{
    auto *data = BooleanTopologyData::Get(brep);
    if (!data)
	data = &BooleanTopologyData::Attach(brep, scope);

    const auto identify = [&](ON_U &user) {
	if (user.j[1] <= 0)
	    user.j[1] = data->NewKey();
    };
    for (int i = 0; i < brep.m_V.Count(); ++i)
	identify(brep.m_V[i].m_vertex_user);
    for (int i = 0; i < brep.m_E.Count(); ++i)
	identify(brep.m_E[i].m_edge_user);
    for (int i = 0; i < brep.m_F.Count(); ++i)
	identify(brep.m_F[i].m_face_user);

    // Repack once at the call boundary. A repair may have deleted uses
    // or made new ones without a trustworthy pullback to an old interval.
    std::vector<BooleanTrimOrigin> live;
    live.reserve(brep.m_T.Count());
    std::map<int, std::shared_ptr<const BooleanBoundarySource>> boundaries;
    for (int i = 0; i < brep.m_T.Count(); ++i) {
	ON_BrepTrim &trim = brep.m_T[i];
	BooleanTrimOrigin origin;
	if (const auto *known = data->Origin(trim)) {
	    origin = *known;
	} else {
	    origin.source = trim.Edge() ? trim.Edge()->m_edge_user.j[1] : data->NewKey();
	    if (trim.m_bRev3d)
		origin.span.Swap();
	}
	if (!origin.boundary && trim.Edge() && trim.Edge()->TrimCount() == 2) {
	    const ON_BrepEdge &edge = *trim.Edge();
	    auto found = boundaries.find(edge.m_edge_index);
	    if (found == boundaries.end())
		found = boundaries.emplace(edge.m_edge_index, boolean_boundary_source(edge)).first;
	    origin.boundary = found->second;
	    origin.boundary_side = edge.Trim(0) == &trim ? 0 : 1;
	    origin.trace_span = trim.Domain();
	}
	live.push_back(origin);
	trim.m_trim_user.j[1] = i + 1;
    }
    data->origins.swap(live);
}


BooleanTrimOrigin
brep_boolean_trim_origin(const ON_BrepTrim &trim)
{
    const ON_Brep *brep = trim.Brep();
    auto *data = brep ? BooleanTopologyData::Get(*brep) : nullptr;
    const auto *origin = data ? data->Origin(trim) : nullptr;
    return origin ? *origin : BooleanTrimOrigin();
}


std::shared_ptr<const BooleanBoundaryJunction>
brep_boolean_boundary_junction(const BooleanTrimOrigin &origin, int end)
{
    if (!origin.boundary || origin.boundary_side < 0 || origin.boundary_side > 1 ||
	(end != 0 && end != 1) || !origin.trace_span.IsValid())
	return nullptr;
    return brep_boolean_boundary_junction(*origin.boundary, origin.boundary_side, origin.trace_span[end]);
}


std::shared_ptr<const BooleanBoundaryJunction>
brep_boolean_boundary_junction(const BooleanBoundarySource &source, int side, double parameter)
{
    bool identified = false;
    return brep_boolean_boundary_junction(source, side, parameter, identified);
}


std::shared_ptr<const BooleanBoundaryJunction>
brep_boolean_boundary_junction(const BooleanBoundarySource &source, int side, double parameter,
    bool &identified)
{
    identified = false;
    if (side < 0 || side > 1 || !ON_IsValid(parameter))
	return nullptr;
    const auto &curve = source.traces[side];
    if (!curve)
	return nullptr;
    const ON_Interval domain = curve->Domain();
    const double roundoff = BOOLEAN_SPAN_ROUNDOFF * std::max({1.0,
	std::fabs(domain.Min()), std::fabs(domain.Max())});
    std::shared_ptr<const BooleanBoundaryJunction> found;
    for (const auto &use : source.junctions) {
	if (!use.junction || !ON_IsValid(use.parameters[side + 1]) ||
	    std::fabs(use.parameters[side + 1] - parameter) > roundoff)
	    continue;
	identified = true;
	if (found && found != use.junction)
	    return nullptr;
	found = use.junction;
    }
    return found;
}


int
boolean_topology_key(const ON_Brep &brep)
{
    auto *data = BooleanTopologyData::Get(brep);
    return data ? data->NewKey() : 0;
}


void
boolean_start_topology(ON_Brep &dest, const ON_Brep &left, const ON_Brep &right)
{
    const auto *a = BooleanTopologyData::Get(left);
    const auto *b = BooleanTopologyData::Get(right);
    if (a && b && a->keys != b->keys)
	throw GeometryGenerationError("Unrelated Boolean topology scopes.\n");
    if (a || b)
	BooleanTopologyData::Attach(dest, (a ? a : b)->keys);
}


void
boolean_record_trim(ON_BrepTrim &trim, const BooleanTrimOrigin &origin,
    const ON_BrepTrim *parent, const ON_Interval &span)
{
    if (!origin.source)
	return;
    auto *data = BooleanTopologyData::Get(*trim.Brep());
    if (!data)
	return;
    auto retained = origin;
    if (parent) {
	const auto previous = brep_boolean_trim_origin(*parent);
	if (retained.boundary && retained.boundary == previous.boundary && previous.trace_span.IsValid())
	    retained.trace_span = boolean_subdomain(previous.trace_span, span);
    }
    data->Record(trim, retained);
    if (!parent)
	return;

    // Inherit a corner only at an actual end of the parent. A junction
    // made by merging distinct corners needs a new name at completion.
    const auto inherit = [](ON_U &target, const ON_U &source) {
	if (source.j[1])
	    target.j[1] = target.j[1] && target.j[1] != source.j[1] ? -1 : source.j[1];
    };
    for (int end : {0, 1}) {
	const double t = span[end];
	if (!ZERO(t) && !EQUAL(t, 1.0))
	    continue;
	const ON_BrepVertex *corner = parent->Vertex(ZERO(t) ? 0 : 1);
	if (corner && trim.Vertex(end))
	    inherit(trim.Vertex(end)->m_vertex_user, corner->m_vertex_user);
    }
    if (trim.Edge() && parent->Edge() && ZERO(span.Min()) && EQUAL(span.Max(), 1.0))
	inherit(trim.Edge()->m_edge_user, parent->Edge()->m_edge_user);
}


void
brep_boolean_flip_loop(ON_Brep &brep, ON_BrepLoop &loop)
{
    brep.FlipLoop(loop);
    if (auto *data = BooleanTopologyData::Get(brep)) {
	for (int i = 0; i < loop.TrimCount(); ++i) {
	    if (auto *origin = data->Origin(*loop.Trim(i))) {
		origin->span.Swap();
		origin->input_span.Swap();
		origin->trace_span.Swap();
	    }
	}
    }
}


// DuplicateFaces leaves the source indices in the first user words.
void
boolean_copy_component_topology(ON_Brep &dest, const ON_Brep &src)
{
    auto *old = BooleanTopologyData::Get(src);
    if (!old)
	return;
    auto &data = BooleanTopologyData::Attach(dest, old->keys);
    for (int i = 0; i < dest.m_V.Count(); ++i) {
	auto &tag = dest.m_V[i].m_vertex_user;
	tag.j[1] = src.m_V[tag.i].m_vertex_user.j[1];
    }
    for (int i = 0; i < dest.m_E.Count(); ++i) {
	auto &tag = dest.m_E[i].m_edge_user;
	tag.j[1] = src.m_E[tag.i].m_edge_user.j[1];
    }
    for (int i = 0; i < dest.m_T.Count(); ++i) {
	ON_BrepTrim &trim = dest.m_T[i];
	if (const auto *origin = old->Origin(src.m_T[trim.m_trim_user.i]))
	    data.Record(trim, *origin);
    }
}


void
brep_boolean_append(ON_Brep &dest, const ON_Brep &src)
{
    const int start = dest.m_T.Count();
    dest.Append(src);
    auto *old = BooleanTopologyData::Get(src);
    if (!old)
	return;
    auto *data = BooleanTopologyData::Get(dest);
    if (!data)
	data = &BooleanTopologyData::Attach(dest, old->keys);
    for (int i = 0; i < src.m_T.Count(); ++i) {
	if (const auto *origin = old->Origin(src.m_T[i]))
	    data->Record(dest.m_T[start + i], *origin);
    }
}

void
copy_boolean_face_source(ON_BrepFace &dest, const ON_BrepFace &source)
{
    if (source.Brep() && BooleanTopologyData::Get(*source.Brep()))
	dest.m_face_user.j[1] = source.m_face_user.j[1];
    if (const char *label = brep_boolean_face_source(source))
	brep_boolean_set_face_source(dest, label);
}
