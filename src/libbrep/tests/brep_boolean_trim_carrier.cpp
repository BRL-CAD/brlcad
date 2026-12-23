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
#include <cmath>
#include <initializer_list>
#include <memory>
#include <vector>

#include "bu/app.h"
#include "bu/log.h"

#include "brep.h"
#include "brep/boolean.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "wdb.h"

#include "../boolean_topology.h"
#include "../boolean_section.h"


using Database = std::unique_ptr<struct db_i, decltype(&db_close)>;
using Instance = std::unique_ptr<struct rt_i, decltype(&rt_i_destroy)>;

struct MaterialInterval {
    ON_Interval distance;
    std::array<double, 2> normal_projection;
};


static std::unique_ptr<ON_Brep>
read_brep(struct db_i *db, const char *name)
{
    struct rt_db_internal input;
    RT_DB_INTERNAL_INIT(&input);
    const auto *entry = db_lookup(db, name, LOOKUP_QUIET);
    const int type = entry ? rt_db_get_internal(&input, entry, db, bn_mat_identity) : -1;
    std::unique_ptr<ON_Brep> result;
    if (type < 0)
	return result;
    if (type == ID_BREP) {
	const auto *shape = static_cast<const struct rt_brep_internal *>(input.idb_ptr)->brep;
	if (shape)
	    result.reset(ON_Brep::New(*shape));
    }
    rt_db_free_internal(&input);
    return result;
}


static Instance
prepare(struct db_i *db, const char *name)
{
    Instance instance(rt_i_create(db), rt_i_destroy);
    if (!instance)
	return instance;
    // Resolve the nanometer-scale clearance before prep; the acceptance
    // tolerance below remains independent of raytrace hit filtering.
    const double ray_tolerance = 1.0e-7;
    instance->useair = 1;
    instance->rti_tol.dist = ray_tolerance;
    instance->rti_tol.dist_sq = ray_tolerance * ray_tolerance;
    if (rt_gettree(instance.get(), name))
	return Instance(nullptr, rt_i_destroy);
    rt_prep_parallel(instance.get(), 1);
    return instance;
}


static std::vector<MaterialInterval>
shoot(struct rt_i *instance, const ON_3dPoint &origin)
{
    std::vector<MaterialInterval> intervals;
    struct application ray;
    RT_APPLICATION_INIT(&ray);
    ray.a_rt_i = instance;
    VMOVE(ray.a_ray.r_pt, origin);
    VSET(ray.a_ray.r_dir, 0.0, 1.0, 0.0);
    ray.a_uptr = &intervals;
    ray.a_miss = [](struct application *) { return 0; };
    ray.a_hit = [](struct application *app, struct partition *head, struct seg *) {
	auto &hits = *static_cast<std::vector<MaterialInterval> *>(app->a_uptr);
	for (const auto *part = head->pt_forw; part != head; part = part->pt_forw) {
	    vect_t entry_normal, exit_normal;
	    RT_HIT_NORMAL(entry_normal, part->pt_inhit, part->pt_inseg->seg_stp,
		&app->a_ray, part->pt_inflip);
	    RT_HIT_NORMAL(exit_normal, part->pt_outhit, part->pt_outseg->seg_stp,
		&app->a_ray, part->pt_outflip);
	    hits.push_back({ON_Interval(part->pt_inhit->hit_dist, part->pt_outhit->hit_dist),
		{std::fabs(VDOT(entry_normal, app->a_ray.r_dir)),
		    std::fabs(VDOT(exit_normal, app->a_ray.r_dir))}});
	}
	return 1;
    };
    rt_shootray(&ray);
    return intervals;
}


static bool
check_material(struct rt_i *source, struct rt_i *candidate)
{
    // These samples straddle the close planar and curved boundaries.
    // Losing a short rim interval fills about 200 mm of cavity here.
    const ON_3dPoint center(8884.8079204496717, -130.0, 2164.8654810569997);
    const double offsets[] = {-1.0e-5, -1.0e-6, -1.0e-7, 0.0, 1.0e-7, 1.0e-6, 1.0e-5};
    const double normal_tolerance = 5.0e-6;
    for (double dx : offsets) {
	for (double dz : offsets) {
	    const ON_3dPoint origin = center + ON_3dVector(dx, 0.0, dz);
	    const auto expected = shoot(source, origin), actual = shoot(candidate, origin);
	    if (expected.empty() || expected.size() != actual.size()) {
		bu_log("Planar rim changed material at offset %.17g, %.17g: %zu/%zu intervals\n",
		    dx, dz, expected.size(), actual.size());
		return false;
	    }
	    for (size_t i = 0; i < expected.size(); ++i) {
		if (!expected[i].distance.IsIncreasing() || !actual[i].distance.IsIncreasing())
		    return false;
		for (int end : {0, 1}) {
		    const double a = expected[i].normal_projection[end];
		    const double b = actual[i].normal_projection[end];
		    // Grazing rays amplify tiny surface errors along the
		    // ray. Keep the full partition count and compare the
		    // displacement normal to both observed boundaries.
		    const double error = std::fabs(expected[i].distance[end] - actual[i].distance[end]) *
			std::max(a, b);
		    if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(error) ||
			error > normal_tolerance) {
			bu_log("Planar rim moved material at offset %.17g, %.17g: error %.17g\n",
			    dx, dz, error);
			return false;
		    }
		}
	    }
	}
    }
    return true;
}


enum class StraightCarrierCase { SupportedRange, UnsupportedRange, NormalOffset };

static bool
replace_model_edge(ON_Brep &brep, ON_BrepEdge &edge, const ON_3dPoint &first,
    const ON_3dPoint &last, double input_fit)
{
    std::unique_ptr<ON_Curve> model(edge.DuplicateCurve());
    if (!model || !model->SetStartPoint(first) || !model->SetEndPoint(last) ||
	!model->SetDomain(edge.Domain()[0], edge.Domain()[1]))
	return false;
    const int curve_index = brep.AddEdgeCurve(model.release());
    if (!edge.ChangeEdgeCurve(curve_index))
	return false;
    edge.m_tolerance = input_fit;
    return true;
}

static bool
check_straight_carrier(StraightCarrierCase scenario, bool end)
{
    const ON_BoundingBox box(ON_3dPoint(10320.0, -585.0, 31.0),
	ON_3dPoint(10321.0, -584.0, 32.0));
    ON_3dPoint corners[8];
    box.GetCorners(corners);
    std::unique_ptr<ON_Brep> brep(ON_BrepBox(corners));
    if (!brep || !brep->IsValid() || !brep->IsSolid())
	return false;
    auto &edge = brep->m_E[0];
    const ON_3dPoint original_start = edge.PointAtStart();
    const ON_3dPoint original_end = edge.PointAtEnd();
    ON_3dVector axis = original_end - original_start;
    if (!axis.Unitize())
	return false;
    // A twenty-nanometer range error is smaller than the stored fit,
    // but large enough to select the wrong interval after a later cut.
    const double displacement = 0.00002, input_fit = 0.0001;
    const bool normal = scenario == StraightCarrierCase::NormalOffset;
    ON_3dVector offset = axis;
    if (normal) {
	offset = ON_CrossProduct(axis, ON_3dVector::ZAxis);
	if (!offset.Unitize()) {
	    offset = ON_CrossProduct(axis, ON_3dVector::XAxis);
	    if (!offset.Unitize())
		return false;
	}
    }
    const ON_3dPoint first = end ? original_start : original_start + displacement * offset;
    const ON_3dPoint last = end ?
	original_end + (normal ? displacement : -displacement) * offset : original_end;
    if (!replace_model_edge(*brep, edge, first, last, input_fit) ||
	!edge.Vertex(0)->SetPoint(first) || !edge.Vertex(1)->SetPoint(last))
	return false;
    edge.Vertex(0)->m_tolerance = edge.Vertex(1)->m_tolerance = input_fit;

    if (scenario == StraightCarrierCase::UnsupportedRange) {
	// Remove the independent model-edge evidence without changing
	// the surface traces or their declared shared vertex.
	for (int endpoint : {0, 1}) {
	    const auto &vertex = *edge.Vertex(endpoint);
	    for (int i = 0; i < vertex.EdgeCount(); ++i) {
		const int index = vertex.m_ei[i];
		if (index == edge.m_edge_index)
		    continue;
		auto &other = brep->m_E[index];
		const bool other_end = other.m_vi[1] == vertex.m_vertex_index;
		if (!replace_model_edge(*brep, other,
			other_end ? other.PointAtStart() : vertex.Point(),
			other_end ? vertex.Point() : other.PointAtEnd(), input_fit))
		    return false;
	    }
	}
    }
    if (!brep->IsValid() || !brep->IsSolid())
	return false;
    const double roundoff = boolean_coordinate_roundoff_tolerance(brep->BoundingBox());
    bool ok = true;
    for (int side = 0; side < edge.TrimCount(); ++side) {
	const auto &source = *edge.Trim(side);
	const ON_Interval span(0.25, 0.75);
	const ON_Interval native = source.Domain().ParameterAt(span);
	std::unique_ptr<ON_Curve> part(boolean_trim_exact_domain(source, native));
	if (!part)
	    return false;
	std::unique_ptr<ON_Curve> retained(
	    brep_boolean_retained_curve(*source.SurfaceOf(), *part, source, span));
	if (!retained)
	    retained.reset(brep_boolean_lift_curve(source.SurfaceOf(), *part));
	if (!retained)
	    return false;
	double error = 0.0;
	const int samples = 16;
	for (int i = 0; i <= samples; ++i) {
	    const double fraction = static_cast<double>(i) / samples;
	    const double t = part->Domain().ParameterAt(fraction);
	    ON_3dPoint expected;
	    if (scenario == StraightCarrierCase::SupportedRange) {
		const auto uv = part->PointAt(t);
		expected = source.SurfaceOf()->PointAt(uv.x, uv.y);
	    } else {
		const double normalized = span.ParameterAt(fraction);
		expected = edge.PointAt(edge.Domain().ParameterAt(
		    source.m_bRev3d ? 1.0 - normalized : normalized));
	    }
	    error = std::max(error, expected.DistanceTo(retained->PointAt(t)));
	}
	const bool passed = error <= roundoff;
	if (!passed)
	    bu_log("Straight carrier interval changed: case %d, end %d, side %d, error %.17g\n",
		static_cast<int>(scenario), end, side, error);
	ok = ok && passed;
    }
    return ok;
}


int
main(int argc, char *argv[])
{
    bu_setprogname(argv[0]);
    if (argc != 2)
	return 1;
    for (const auto scenario : {StraightCarrierCase::SupportedRange,
	    StraightCarrierCase::UnsupportedRange, StraightCarrierCase::NormalOffset}) {
	for (bool end : {false, true}) {
	    if (!check_straight_carrier(scenario, end))
		return 1;
	}
    }
    Database db(db_open(argv[1], DB_OPEN_READONLY), db_close);
    if (!db || db_dirbuild(db.get()) < 0)
	return 1;
    const auto first = read_brep(db.get(), "left.brep");
    const auto second = read_brep(db.get(), "right.brep");
    if (!first || !second || !first->IsValid() || !first->IsSolid() ||
	!second->IsValid() || !second->IsSolid())
	return 1;
    const auto source = prepare(db.get(), "truth.r");
    if (!source)
	return 1;
    for (bool reverse : {false, true}) {
	ON_Brep left(*first), right(*second), result;
	const auto scope = std::make_shared<BooleanTopologyKeys>();
	brep_boolean_track(left, scope);
	brep_boolean_track(right, scope);
	const int status = ON_Boolean(&result, reverse ? &right : &left,
	    reverse ? &left : &right, BOOLEAN_UNION);
	bool oriented = false, boundary = true;
	if (status != BREP_BOOLEAN_SUCCESS || !result.IsValid() || !result.IsSolid() ||
	    !result.IsManifold(&oriented, &boundary) || !oriented || boundary) {
	    bu_log("Planar rim union failed in %s order: %d\n", reverse ? "reverse" : "forward", status);
	    return 1;
	}
	Database output(db_create_inmem(), db_close);
	auto *writer = output ? wdb_dbopen(output.get(), RT_WDB_TYPE_DB_INMEM) : nullptr;
	if (!writer || mk_brep(writer, "candidate", &result) < 0)
	    return 1;
	db_update_nref(output.get());
	const auto candidate = prepare(output.get(), "candidate");
	if (!candidate || !check_material(source.get(), candidate.get()))
	    return 1;
    }
    return 0;
}

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
