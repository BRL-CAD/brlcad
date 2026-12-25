/*                     C O N T O U R . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file contour.cpp
 *
 * Ray-driven manifold dual contouring for evaluated BRL-CAD geometry.
 *
 * The topology construction follows the multi-vertex cell strategy described
 * by Schaefer, Ju, and Warren, "Manifold Dual Contouring", IEEE TVCG 2007.
 * Their bottom-up vertex-clustering test is not needed here because this
 * implementation does not simplify an already contoured finest-level mesh.
 * Instead, cell-local topology tests and interior ray probes trigger octree
 * refinement before vertices are built.  If those tests prove insufficient,
 * the next step is the paper's bottom-up Euler-characteristic test during
 * octree clustering, not additional ad hoc sampling.  Unlike the historical
 * polygonizer, this implementation consumes librt partitions directly and
 * does not use libnmg for topology construction.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <utility>
#include <vector>

#include <Eigen/SVD>

#include "bu/datetime.h"
#include "bu/env.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/parallel.h"
#include "bg/pca.h"
#include "bg/sat.h"
#include "bg/trimesh.h"
#include "raytrace.h"
#include "rt/func.h"

#include "analyze/contour.h"


namespace {

constexpr int DEFAULT_TARGET_DEPTH = 6;
constexpr double ROOT_PADDING_FRACTION = 0.03125;
/* Irrational sub-cell offsets keep exact CAD seams and corners from remaining
 * coincident with every level of the dyadic contour grid. */
constexpr double GRID_PHASE_OFFSETS[3] = {
    0.381966011250105, -0.236067977499790, 0.141592653589793
};
constexpr double EDGE_PARAMETER_TOLERANCE = 1.0e-8;
constexpr double NORMAL_LENGTH_TOLERANCE = 1.0e-12;
constexpr double QEF_SINGULAR_VALUE_TOLERANCE = 1.0e-10;
constexpr double NORMAL_REFINEMENT_DOT = 0.0;
constexpr double MAX_PROXY_HIT_DISTANCE_IN_CELLS = 1.0;
constexpr double MIN_THICKNESS_INCIDENCE = 0.5;
constexpr double MIN_THICKNESS_NORMAL_OPPOSITION = 0.9;
constexpr double MIN_CELLS_PER_THICKNESS = 1.0;
constexpr double CHARACTERIZATION_TIME_FRACTION = 0.2;
constexpr double CHARACTERIZATION_MAX_TIME_MS = 5000.0;
constexpr size_t CHARACTERIZATION_MAX_RAYS = 20000;
constexpr size_t CHARACTERIZATION_RAY_DIVISOR = 5;
constexpr size_t CHARACTERIZATION_MIN_RAYS = 256;
constexpr size_t MIN_LOCAL_THICKNESS_SAMPLES = 3;
constexpr size_t LOCAL_THICKNESS_QUANTILE_DIVISOR = 4;
constexpr double ESTIMATED_RAYS_PER_SURFACE_CELL = 12.0;
constexpr size_t ESTIMATED_BYTES_PER_CONTOUR_RAY = 512;
constexpr size_t RESOURCE_CHECK_INTERVAL = 256;
constexpr int64_t PROGRESS_INTERVAL_USEC = 5000000;

enum class Axis : uint8_t {
    X = 0,
    Y = 1,
    Z = 2
};

static std::array<size_t, 2>
transverse_axes(Axis axis)
{
    switch (axis) {
	case Axis::X:
	    return {{1, 2}};
	case Axis::Y:
	    return {{0, 2}};
	case Axis::Z:
	    return {{0, 1}};
    }
    return {{0, 1}};
}

static char
axis_name(Axis axis)
{
    static const char names[] = {'X', 'Y', 'Z'};
    return names[static_cast<size_t>(axis)];
}

struct Vec3 {
    double v[3] = {0.0, 0.0, 0.0};

    double &operator[](size_t i) { return v[i]; }
    double operator[](size_t i) const { return v[i]; }
};

static Vec3
operator+(const Vec3 &a, const Vec3 &b)
{
    Vec3 result;
    for (size_t i = 0; i < 3; i++)
	result[i] = a[i] + b[i];
    return result;
}

static Vec3
operator-(const Vec3 &a, const Vec3 &b)
{
    Vec3 result;
    for (size_t i = 0; i < 3; i++)
	result[i] = a[i] - b[i];
    return result;
}

static Vec3
operator*(const Vec3 &a, double scale)
{
    Vec3 result;
    for (size_t i = 0; i < 3; i++)
	result[i] = a[i] * scale;
    return result;
}

static Vec3
operator/(const Vec3 &a, double scale)
{
    return a * (1.0 / scale);
}

static double
dot(const Vec3 &a, const Vec3 &b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static Vec3
cross_product(const Vec3 &a, const Vec3 &b)
{
    return {{
	a[1] * b[2] - a[2] * b[1],
	a[2] * b[0] - a[0] * b[2],
	a[0] * b[1] - a[1] * b[0]
    }};
}

static double
magnitude_squared(const Vec3 &a)
{
    return dot(a, a);
}

static bool
finite(const Vec3 &a)
{
    return std::isfinite(a[0]) && std::isfinite(a[1]) &&
	std::isfinite(a[2]);
}

static Vec3
normalized(const Vec3 &a)
{
    double length = std::sqrt(magnitude_squared(a));
    if (!std::isfinite(length) || length <= NORMAL_LENGTH_TOLERANCE)
	return Vec3();
    return a / length;
}

struct SurfaceHit {
    double coordinate = 0.0;
    Vec3 point;
    Vec3 normal;
};

struct Interval {
    SurfaceHit in;
    SurfaceHit out;
};

struct Line {
    std::vector<Interval> intervals;
    std::vector<SurfaceHit> hits;

    bool inside(double coordinate) const
    {
	auto after = std::upper_bound(intervals.begin(), intervals.end(),
		coordinate, [](double value, const Interval &interval) {
		    return value < interval.in.coordinate;
		});
	if (after == intervals.begin())
	    return false;

	const Interval &candidate = *--after;
	/* Grid phasing avoids persistent exact-boundary samples.  Shrinking the
	 * interval by the ray tolerance can exceed a finest cell and create a
	 * topologically false sign change, so use the traced interval directly. */
	return coordinate > candidate.in.coordinate &&
	    coordinate < candidate.out.coordinate;
    }
};


static bool
local_wall_thickness(const Interval &interval, Axis axis, double &thickness)
{
    size_t coordinate_axis = static_cast<size_t>(axis);
    double in_incidence = -interval.in.normal[coordinate_axis];
    double out_incidence = interval.out.normal[coordinate_axis];
    if (in_incidence < MIN_THICKNESS_INCIDENCE ||
	out_incidence < MIN_THICKNESS_INCIDENCE ||
	dot(interval.in.normal, interval.out.normal) >
	    -MIN_THICKNESS_NORMAL_OPPOSITION)
	return false;

    double chord = interval.out.coordinate - interval.in.coordinate;
    thickness = chord * std::min(in_incidence, out_incidence);
    return std::isfinite(thickness) && thickness > SMALL_FASTF;
}

struct LineKey {
    Axis axis = Axis::X;
    int u2 = 0;
    int v2 = 0;

    bool operator<(const LineKey &other) const
    {
	if (axis != other.axis)
	    return axis < other.axis;
	if (u2 != other.u2)
	    return u2 < other.u2;
	return v2 < other.v2;
    }
};

struct GridEdge {
    Axis axis = Axis::X;
    int i = 0;
    int j = 0;
    int k = 0;
    int size = 1;

    bool operator<(const GridEdge &other) const
    {
	if (axis != other.axis)
	    return axis < other.axis;
	if (i != other.i)
	    return i < other.i;
	if (j != other.j)
	    return j < other.j;
	if (k != other.k)
	    return k < other.k;
	return size < other.size;
    }
};

struct CellKey {
    int i = 0;
    int j = 0;
    int k = 0;
    int size = 1;

    bool operator<(const CellKey &other) const
    {
	if (i != other.i)
	    return i < other.i;
	if (j != other.j)
	    return j < other.j;
	if (k != other.k)
	    return k < other.k;
	return size < other.size;
    }
};

struct GridPoint {
    int i = 0;
    int j = 0;
    int k = 0;

    bool operator<(const GridPoint &other) const
    {
	if (i != other.i)
	    return i < other.i;
	if (j != other.j)
	    return j < other.j;
	return k < other.k;
    }
};

struct AtomicEdge {
    Axis axis = Axis::X;
    int i = 0;
    int j = 0;
    int k = 0;

    bool operator<(const AtomicEdge &other) const
    {
	if (axis != other.axis)
	    return axis < other.axis;
	if (i != other.i)
	    return i < other.i;
	if (j != other.j)
	    return j < other.j;
	return k < other.k;
    }
};

enum class EdgeState {
    Empty,
    Crossing,
    Ambiguous
};

struct EdgeSample {
    EdgeState state = EdgeState::Empty;
    SurfaceHit hit;
    bool start_inside = false;
};

struct CellData {
    std::map<GridEdge, int> edge_vertices;
};

struct RayResult {
    std::vector<Interval> intervals;
};

struct ContourControl {
    const analyze_mdc_params &params;
    int64_t start_time;
    size_t ray_count = 0;
    enum analyze_mdc_status status = ANALYZE_MDC_OK;

    bool available()
    {
	if (status != ANALYZE_MDC_OK)
	    return false;

	if (params.max_rays && ray_count >= params.max_rays) {
	    status = ANALYZE_MDC_RAY_LIMIT;
	    return false;
	}

	if (params.max_time > 0 &&
		(bu_gettime() - start_time) / 1000000 >= params.max_time) {
	    status = ANALYZE_MDC_TIMEOUT;
	    return false;
	}

	if (params.minimum_free_mem &&
		ray_count % RESOURCE_CHECK_INTERVAL == 0) {
	    ssize_t available_memory = bu_mem(BU_MEM_AVAIL, NULL);
	    if (available_memory >= 0 &&
		    static_cast<size_t>(available_memory) <
		    params.minimum_free_mem) {
		status = ANALYZE_MDC_MEMORY_LIMIT;
		return false;
	    }
	}

	return true;
    }
};

static SurfaceHit
make_surface_hit(struct application *ap, const struct hit *hit,
	struct soltab *stp, int flip, bool entering, Axis axis)
{
    SurfaceHit result;

    point_t point;
    vect_t normal = VINIT_ZERO;
    VJOIN1(point, ap->a_ray.r_pt, hit->hit_dist, ap->a_ray.r_dir);

    /* Some historic TGC intersections report a bad surface number.  Their
     * boundary transition is still valid, and supplies a conservative
     * outward normal without pretending the hit belongs to a particular
     * cap or body surface. */
    bool invalid_tgc_surface = stp && stp->st_id == ID_TGC &&
	(hit->hit_surfno < 1 || hit->hit_surfno > 3);
    if (invalid_tgc_surface) {
	VSCALE(normal, ap->a_ray.r_dir, entering ? -1.0 : 1.0);
    } else {
	struct hit normal_hit = *hit;
	RT_HIT_NORMAL(normal, &normal_hit, stp, &ap->a_ray, flip);
    }

    for (size_t i = 0; i < 3; i++) {
	result.point[i] = point[i];
	result.normal[i] = normal[i];
    }
    result.normal = normalized(result.normal);
    if (!finite(result.normal) ||
	    magnitude_squared(result.normal) <= NORMAL_LENGTH_TOLERANCE) {
	result.normal[static_cast<size_t>(axis)] = entering ? -1.0 : 1.0;
    }

    result.coordinate = result.point[static_cast<size_t>(axis)];
    return result;
}

static int
contour_hit(struct application *ap, struct partition *part_head,
	struct seg *UNUSED(segments))
{
    RT_CK_APPLICATION(ap);
    RayResult *result = static_cast<RayResult *>(ap->a_uptr);
    Axis axis = static_cast<Axis>(ap->a_user);

    for (struct partition *part = part_head->pt_forw;
	    part != part_head; part = part->pt_forw) {
	if (!part->pt_inhit || !part->pt_outhit || !part->pt_inseg ||
		!part->pt_outseg)
	    continue;
	if (!std::isfinite(part->pt_inhit->hit_dist) ||
		!std::isfinite(part->pt_outhit->hit_dist))
	    continue;

	struct soltab *in_stp = part->pt_inseg->seg_stp;
	struct soltab *out_stp = part->pt_outseg->seg_stp;
	Interval interval;
	interval.in = make_surface_hit(ap, part->pt_inhit, in_stp,
		part->pt_inflip, true, axis);
	interval.out = make_surface_hit(ap, part->pt_outhit, out_stp,
		part->pt_outflip, false, axis);
	if (!std::isfinite(interval.in.coordinate) ||
		!std::isfinite(interval.out.coordinate))
	    continue;
	if (interval.out.coordinate < interval.in.coordinate)
	    std::swap(interval.in, interval.out);
	if (interval.out.coordinate > interval.in.coordinate)
	    result->intervals.push_back(interval);
    }

    return 0;
}

static int
contour_miss(struct application *ap)
{
    RT_CK_APPLICATION(ap);
    return 0;
}

static void
finalize_line(Line &line, std::vector<Interval> &raw, double tolerance)
{
    if (raw.empty())
	return;

    std::sort(raw.begin(), raw.end(),
	    [](const Interval &a, const Interval &b) {
		return a.in.coordinate < b.in.coordinate;
	    });

    for (const auto &candidate : raw) {
	if (line.intervals.empty() ||
		candidate.in.coordinate >
		line.intervals.back().out.coordinate + tolerance) {
	    line.intervals.push_back(candidate);
	    continue;
	}

	Interval &current = line.intervals.back();
	if (candidate.out.coordinate > current.out.coordinate)
	    current.out = candidate.out;
    }

    for (const auto &interval : line.intervals) {
	line.hits.push_back(interval.in);
	line.hits.push_back(interval.out);
    }
}

class ContourLineSampler {
public:
    virtual ~ContourLineSampler() = default;
    virtual double base_tolerance() const = 0;
    virtual bool has_exact_box_query() const { return false; }
    virtual bool box_intersects_surface(const Vec3 & /*bmin*/,
	    const Vec3 & /*bmax*/) const { return false; }
    virtual void sample_line(Axis axis, double ray_origin_coord, double u,
	    double v, double sampling_tol, Line &line) = 0;
};

class RtLineSampler : public ContourLineSampler {
public:
    RtLineSampler(struct rt_i *rtip, struct resource &resource) :
	m_rtip(rtip), m_resource(resource)
    {
    }

    double base_tolerance() const override
    {
	return m_rtip->rti_tol.dist;
    }

    void sample_line(Axis axis, double ray_origin_coord, double u, double v,
	    double sampling_tol, Line &line) override
    {
	RayResult result;
	struct application ap;
	RT_APPLICATION_INIT(&ap);

	ap.a_rt_i = m_rtip;
	ap.a_hit = contour_hit;
	ap.a_miss = contour_miss;
	ap.a_overlap = rt_defoverlap;
	ap.a_logoverlap = rt_silent_logoverlap;
	ap.a_onehit = 0;
	ap.a_resource = &m_resource;
	ap.a_uptr = &result;
	ap.a_user = static_cast<int>(axis);

	size_t ax = static_cast<size_t>(axis);
	std::array<size_t, 2> transverse = transverse_axes(axis);

	VSETALL(ap.a_ray.r_pt, 0.0);
	VSETALL(ap.a_ray.r_dir, 0.0);
	ap.a_ray.r_pt[ax] = ray_origin_coord;
	ap.a_ray.r_pt[transverse[0]] = u;
	ap.a_ray.r_pt[transverse[1]] = v;
	ap.a_ray.r_dir[ax] = 1.0;

	rt_shootray(&ap);
	finalize_line(line, result.intervals, sampling_tol);
    }

private:
    struct rt_i *m_rtip;
    struct resource &m_resource;
};

/* Axis-aligned ray sampler over an arbitrary triangle soup using a flat 3D BVH,
 * signed-normal crossing counts for overlapping shells, and exact generalized
 * winding number (Van Oosterom & Strackee solid angle) fallback on inconsistent
 * rays (cracks, holes, or locally inverted faces). */
class MeshLineSampler : public ContourLineSampler {
public:
    MeshLineSampler(const int *faces, size_t num_faces,
	    const point_t *vertices, size_t num_vertices,
	    double base_tol) :
	m_base_tol(base_tol)
    {
	m_tris.reserve(num_faces);
	Vec3 bmin = {{INFINITY, INFINITY, INFINITY}};
	Vec3 bmax = {{-INFINITY, -INFINITY, -INFINITY}};
	for (size_t i = 0; i < num_vertices; i++) {
	    for (size_t k = 0; k < 3; k++) {
		bmin[k] = std::min(bmin[k], static_cast<double>(vertices[i][k]));
		bmax[k] = std::max(bmax[k], static_cast<double>(vertices[i][k]));
	    }
	}
	Vec3 center = (bmin + bmax) * 0.5;
	double signed_vol6 = 0.0;

	for (size_t f = 0; f < num_faces; f++) {
	    const int i0 = faces[f * 3 + 0];
	    const int i1 = faces[f * 3 + 1];
	    const int i2 = faces[f * 3 + 2];
	    if (i0 < 0 || i1 < 0 || i2 < 0 ||
		    static_cast<size_t>(i0) >= num_vertices ||
		    static_cast<size_t>(i1) >= num_vertices ||
		    static_cast<size_t>(i2) >= num_vertices)
		continue;

	    Tri t;
	    for (size_t k = 0; k < 3; k++) {
		t.a[k] = vertices[i0][k];
		t.b[k] = vertices[i1][k];
		t.c[k] = vertices[i2][k];
		t.bmin[k] = std::min(t.a[k], std::min(t.b[k], t.c[k]));
		t.bmax[k] = std::max(t.a[k], std::max(t.b[k], t.c[k]));
		t.centroid[k] = (t.a[k] + t.b[k] + t.c[k]) / 3.0;
	    }
	    Vec3 ab = t.b - t.a;
	    Vec3 ac = t.c - t.a;
	    Vec3 cross = {{
		ab[1] * ac[2] - ab[2] * ac[1],
		ab[2] * ac[0] - ab[0] * ac[2],
		ab[0] * ac[1] - ab[1] * ac[0]
	    }};
	    t.normal = normalized(cross);
	    if (magnitude_squared(t.normal) <= NORMAL_LENGTH_TOLERANCE)
		continue;

	    Vec3 ra = t.a - center;
	    Vec3 rb = t.b - center;
	    Vec3 rc = t.c - center;
	    Vec3 rbc = {{
		rb[1] * rc[2] - rb[2] * rc[1],
		rb[2] * rc[0] - rb[0] * rc[2],
		rb[0] * rc[1] - rb[1] * rc[0]
	    }};
	    signed_vol6 += dot(ra, rbc);
	    m_tris.push_back(t);
	}

	if (signed_vol6 < 0.0) {
	    m_orient_sign = -1.0;
	    for (Tri &t : m_tris)
		t.normal = t.normal * -1.0;
	}

	m_order.resize(m_tris.size());
	for (size_t i = 0; i < m_tris.size(); i++)
	    m_order[i] = i;
	if (!m_tris.empty())
	    build_bvh(0, m_tris.size());
    }

    size_t triangle_count() const { return m_tris.size(); }
    size_t gwn_fallback_rays() const { return m_gwn_fallback_rays; }

    double base_tolerance() const override
    {
	return m_base_tol;
    }

    bool has_exact_box_query() const override
    {
	return true;
    }

    bool box_intersects_surface(const Vec3 &bmin, const Vec3 &bmax) const override
    {
	if (m_nodes.empty())
	    return false;
	std::vector<size_t> stack;
	stack.reserve(64);
	stack.push_back(0);
	while (!stack.empty()) {
	    const BvhNode &node = m_nodes[stack.back()];
	    stack.pop_back();
	    if (node.bmax[0] < bmin[0] || node.bmin[0] > bmax[0] ||
		    node.bmax[1] < bmin[1] || node.bmin[1] > bmax[1] ||
		    node.bmax[2] < bmin[2] || node.bmin[2] > bmax[2])
		continue;
	    if (node.count > 0) {
		for (size_t idx = 0; idx < node.count; idx++) {
		    if (tri_intersects_aabb(m_tris[m_order[node.first + idx]],
			    bmin, bmax))
			return true;
		}
	    } else {
		stack.push_back(node.right);
		stack.push_back(node.left);
	    }
	}
	return false;
    }

    void sample_line(Axis axis, double /*ray_origin_coord*/, double u, double v,
	    double sampling_tol, Line &line) override
    {
	if (m_nodes.empty())
	    return;

	const size_t ax = static_cast<size_t>(axis);
	const std::array<size_t, 2> transverse = transverse_axes(axis);
	const size_t t0 = transverse[0];
	const size_t t1 = transverse[1];
	const double box_eps = sampling_tol * 2.0;

	struct RawHit {
	    SurfaceHit hit;
	    int dir = 0; /* +1 entering, -1 exiting */
	};
	std::vector<RawHit> raw;

	/* Iterative BVH traversal along the 2D transverse coordinates (u, v). */
	std::vector<size_t> stack;
	stack.reserve(64);
	stack.push_back(0);
	while (!stack.empty()) {
	    const BvhNode &node = m_nodes[stack.back()];
	    stack.pop_back();
	    if (u < node.bmin[t0] - box_eps || u > node.bmax[t0] + box_eps ||
		    v < node.bmin[t1] - box_eps || v > node.bmax[t1] + box_eps)
		continue;

	    if (node.count > 0) {
		for (size_t idx = 0; idx < node.count; idx++) {
		    const Tri &tri = m_tris[m_order[node.first + idx]];
		    if (u < tri.bmin[t0] - box_eps || u > tri.bmax[t0] + box_eps ||
			    v < tri.bmin[t1] - box_eps || v > tri.bmax[t1] + box_eps)
			continue;

		    /* Project onto the two orthogonal axes rather than calling
		     * general 3D bg_isect_tri_line: grid lines are axis-aligned,
		     * so 2D barycentric coordinates avoid 3D cross products and
		     * yield the exact crossing coordinate and normal sign directly. */
		    const double e1x = tri.b[t0] - tri.a[t0];
		    const double e1y = tri.b[t1] - tri.a[t1];
		    const double e2x = tri.c[t0] - tri.a[t0];
		    const double e2y = tri.c[t1] - tri.a[t1];
		    const double area2 = e1x * e2y - e1y * e2x;
		    if (std::fabs(area2) <= 1.0e-18)
			continue;

		    const double dx = u - tri.a[t0];
		    const double dy = v - tri.a[t1];
		    const double inv_area2 = 1.0 / area2;
		    const double w1 = (dx * e2y - dy * e2x) * inv_area2;
		    const double w2 = (e1x * dy - e1y * dx) * inv_area2;
		    const double w0 = 1.0 - w1 - w2;
		    if (w0 < -1.0e-12 || w1 < -1.0e-12 || w2 < -1.0e-12)
			continue;

		    const double coord = w0 * tri.a[ax] + w1 * tri.b[ax] + w2 * tri.c[ax];
		    RawHit rh;
		    rh.hit.coordinate = coord;
		    rh.hit.point[ax] = coord;
		    rh.hit.point[t0] = u;
		    rh.hit.point[t1] = v;
		    rh.hit.normal = tri.normal;
		    rh.dir = (tri.normal[ax] < 0.0) ? 1 : -1;
		    raw.push_back(rh);
		}
	    } else {
		stack.push_back(node.right);
		stack.push_back(node.left);
	    }
	}

	if (raw.empty())
	    return;

	std::sort(raw.begin(), raw.end(),
		[](const RawHit &a, const RawHit &b) {
		    return a.hit.coordinate < b.hit.coordinate;
		});

	/* Merge duplicate grazing hits on shared triangle edges with the same
	 * crossing sign. */
	std::vector<RawHit> hits;
	hits.reserve(raw.size());
	for (const RawHit &rh : raw) {
	    if (!hits.empty() && hits.back().dir == rh.dir &&
		    std::fabs(rh.hit.coordinate - hits.back().hit.coordinate) <= sampling_tol) {
		if (std::fabs(rh.hit.normal[ax]) > std::fabs(hits.back().hit.normal[ax]))
		    hits.back() = rh;
		continue;
	    }
	    hits.push_back(rh);
	}

	/* Fast path: signed crossing count handles overlapping/self-intersecting
	 * closed shells without evaluating GWN. */
	bool signed_consistent = true;
	int depth = 0;
	std::vector<Interval> intervals;
	Interval current;
	for (const RawHit &rh : hits) {
	    const int prev_depth = depth;
	    depth += rh.dir;
	    if (depth < 0) {
		signed_consistent = false;
		break;
	    }
	    if (prev_depth == 0 && depth > 0) {
		current.in = rh.hit;
	    } else if (prev_depth > 0 && depth == 0) {
		current.out = rh.hit;
		if (current.out.coordinate > current.in.coordinate + sampling_tol)
		    intervals.push_back(current);
	    }
	}
	if (depth != 0)
	    signed_consistent = false;

	if (!signed_consistent) {
	    /* Fallback path: evaluate exact Generalized Winding Number at
	     * segment midpoints between sorted hits to recover clean intervals
	     * across seam cracks, holes, or locally inverted faces. */
	    m_gwn_fallback_rays++;
	    intervals.clear();
	    std::vector<SurfaceHit> unique_hits;
	    unique_hits.reserve(hits.size());
	    for (const RawHit &rh : hits) {
		if (!unique_hits.empty() &&
			std::fabs(rh.hit.coordinate - unique_hits.back().coordinate) <= sampling_tol)
		    continue;
		unique_hits.push_back(rh.hit);
	    }
	    bool in_solid = false;
	    for (size_t i = 0; i + 1 < unique_hits.size(); i++) {
		const double mid_coord = 0.5 * (unique_hits[i].coordinate + unique_hits[i + 1].coordinate);
		Vec3 mid;
		mid[ax] = mid_coord;
		mid[t0] = u;
		mid[t1] = v;
		const bool seg_inside = winding_number(mid) > 0.5;
		if (!in_solid && seg_inside) {
		    current.in = unique_hits[i];
		    if (current.in.normal[ax] > 0.0)
			current.in.normal = current.in.normal * -1.0;
		    in_solid = true;
		} else if (in_solid && !seg_inside) {
		    current.out = unique_hits[i];
		    if (current.out.normal[ax] < 0.0)
			current.out.normal = current.out.normal * -1.0;
		    if (current.out.coordinate > current.in.coordinate + sampling_tol)
			intervals.push_back(current);
		    in_solid = false;
		}
	    }
	    if (in_solid && !unique_hits.empty()) {
		current.out = unique_hits.back();
		if (current.out.normal[ax] < 0.0)
		    current.out.normal = current.out.normal * -1.0;
		if (current.out.coordinate > current.in.coordinate + sampling_tol)
		    intervals.push_back(current);
	    }
	}

	finalize_line(line, intervals, sampling_tol);
    }

private:
    struct Tri {
	Vec3 a;
	Vec3 b;
	Vec3 c;
	Vec3 bmin;
	Vec3 bmax;
	Vec3 centroid;
	Vec3 normal;
    };

    static bool tri_intersects_aabb(const Tri &tri, const Vec3 &bmin,
	    const Vec3 &bmax)
    {
	if (tri.bmax[0] < bmin[0] || tri.bmin[0] > bmax[0] ||
		tri.bmax[1] < bmin[1] || tri.bmin[1] > bmax[1] ||
		tri.bmax[2] < bmin[2] || tri.bmin[2] > bmax[2])
	    return false;

	point_t aabb_center;
	vect_t aabb_extent;
	point_t v0, v1, v2;
	for (size_t k = 0; k < 3; k++) {
	    aabb_center[k] = 0.5 * (bmin[k] + bmax[k]);
	    aabb_extent[k] = 0.5 * (bmax[k] - bmin[k]);
	    v0[k] = tri.a[k];
	    v1[k] = tri.b[k];
	    v2[k] = tri.c[k];
	}
	return bg_sat_tri_aabb(v0, v1, v2, aabb_center, aabb_extent) != 0;
    }

    struct BvhNode {
	Vec3 bmin;
	Vec3 bmax;
	size_t left = 0;
	size_t right = 0;
	size_t first = 0;
	size_t count = 0;
    };

    double m_base_tol = 0.0;
    double m_orient_sign = 1.0;
    size_t m_gwn_fallback_rays = 0;
    std::vector<Tri> m_tris;
    std::vector<size_t> m_order;
    std::vector<BvhNode> m_nodes;

    size_t build_bvh(size_t start, size_t end)
    {
	const size_t node_idx = m_nodes.size();
	m_nodes.emplace_back();

	Vec3 bmin = {{INFINITY, INFINITY, INFINITY}};
	Vec3 bmax = {{-INFINITY, -INFINITY, -INFINITY}};
	for (size_t i = start; i < end; i++) {
	    const Tri &t = m_tris[m_order[i]];
	    for (size_t k = 0; k < 3; k++) {
		bmin[k] = std::min(bmin[k], t.bmin[k]);
		bmax[k] = std::max(bmax[k], t.bmax[k]);
	    }
	}
	m_nodes[node_idx].bmin = bmin;
	m_nodes[node_idx].bmax = bmax;

	const size_t count = end - start;
	if (count <= 8) {
	    m_nodes[node_idx].first = start;
	    m_nodes[node_idx].count = count;
	    return node_idx;
	}

	size_t split_axis = 0;
	double max_span = bmax[0] - bmin[0];
	for (size_t k = 1; k < 3; k++) {
	    if (bmax[k] - bmin[k] > max_span) {
		max_span = bmax[k] - bmin[k];
		split_axis = k;
	    }
	}

	const size_t mid = start + count / 2;
	std::nth_element(m_order.begin() + static_cast<std::ptrdiff_t>(start),
		m_order.begin() + static_cast<std::ptrdiff_t>(mid),
		m_order.begin() + static_cast<std::ptrdiff_t>(end),
		[this, split_axis](size_t lhs, size_t rhs) {
		    return m_tris[lhs].centroid[split_axis] <
			m_tris[rhs].centroid[split_axis];
		});

	const size_t left = build_bvh(start, mid);
	const size_t right = build_bvh(mid, end);
	m_nodes[node_idx].left = left;
	m_nodes[node_idx].right = right;
	return node_idx;
    }

    double winding_number(const Vec3 &p) const
    {
	double total_solid_angle = 0.0;
	for (const Tri &t : m_tris) {
	    const Vec3 A = t.a - p;
	    const Vec3 B = t.b - p;
	    const Vec3 C = t.c - p;
	    const double la = std::sqrt(magnitude_squared(A));
	    const double lb = std::sqrt(magnitude_squared(B));
	    const double lc = std::sqrt(magnitude_squared(C));
	    if (la <= SMALL_FASTF || lb <= SMALL_FASTF || lc <= SMALL_FASTF)
		continue;
	    const Vec3 bxc = {{
		B[1] * C[2] - B[2] * C[1],
		B[2] * C[0] - B[0] * C[2],
		B[0] * C[1] - B[1] * C[0]
	    }};
	    const double det = dot(A, bxc);
	    const double denom = la * lb * lc + dot(A, B) * lc +
		dot(B, C) * la + dot(C, A) * lb;
	    total_solid_angle += 2.0 * std::atan2(det, denom);
	}
	return m_orient_sign * (total_solid_angle / (4.0 * M_PI));
    }
};

class ContourGrid {
public:
    ContourGrid(ContourLineSampler &sampler, const point_t root_min,
	    double root_size, int target_depth, int max_depth,
	    ContourControl &control, bool allow_finest_fallback = false) :
	m_sampler(sampler), m_resolution(1 << max_depth),
	m_target_size(1 << (max_depth - target_depth)),
	m_cell_size(root_size / m_resolution), m_control(control),
	m_allow_finest_fallback(allow_finest_fallback)
    {
	for (size_t i = 0; i < 3; i++)
	    m_min[i] = root_min[i];
    }

    enum analyze_mdc_status build(std::vector<Vec3> &vertices,
	    std::vector<std::array<int, 3>> &faces)
    {
	begin_phase("surface discovery");
	if (!discover_surface())
	    return m_control.status;
	if (m_active_cells.empty())
	    return ANALYZE_MDC_NO_SURFACE;
	begin_phase("surface closure");
	if (!close_surface_cells())
	    return m_control.status;
	size_t topology_revision = 0;
	do {
	    topology_revision = m_topology_revision;
	    begin_phase("2:1 leaf balancing");
	    if (!balance_surface_cells())
		return m_control.status;
	    begin_phase("transition closure");
	    if (!close_surface_cells())
		return m_control.status;
	} while (topology_revision != m_topology_revision);
	begin_phase("vertex construction");
	if (m_control.params.verbosity && m_unresolved_thickness_cells)
	    bu_log("MDC: %zu finest-depth cell(s) remain larger than the "
		    "locally sampled thickness\n",
		    m_unresolved_thickness_cells);
	if (m_control.params.verbosity && m_unresolved_topology_cells)
	    bu_log("MDC: %zu finest-depth cell(s) retain sampled "
		    "multi-crossing detail\n", m_unresolved_topology_cells);
	if (m_control.params.verbosity && m_unresolved_normal_cells)
	    bu_log("MDC: %zu finest-depth cell(s) retain high normal "
		    "variation\n", m_unresolved_normal_cells);

	/* If excess (non-manifold) edges remain and any owning cell is coarser
	 * than finest depth, split those cells and re-contour to resolve
	 * 2:1 transition pinches. */
	for (int repair_round = 0; repair_round < 3; repair_round++) {
	    vertices.clear();
	    faces.clear();
	    m_cells.clear();
	    std::vector<CellKey> vertex_owner;
	    std::vector<Vec3> face_hit_points;

	    for (const CellKey &cell : m_active_cells) {
		const size_t before_verts = vertices.size();
		enum analyze_mdc_status status = build_cell(cell, vertices);
		if (status != ANALYZE_MDC_OK)
		    return status;
		for (size_t vi = before_verts; vi < vertices.size(); vi++)
		    vertex_owner.push_back(cell);
	    }
	    begin_phase("face construction");

	    enum analyze_mdc_status status = build_faces(vertices, faces,
		    &face_hit_points, &vertex_owner);
	    if (status != ANALYZE_MDC_OK)
		return status;
	    if (vertices.empty() || faces.empty())
		return ANALYZE_MDC_NO_SURFACE;

	    if (!m_allow_finest_fallback)
		break;

	    std::map<std::pair<int, int>, int> edge_counts;
	    for (const auto &tri : faces) {
		for (int e = 0; e < 3; e++) {
		    int a = tri[e];
		    int b = tri[(e + 1) % 3];
		    if (a > b) std::swap(a, b);
		    edge_counts[{a, b}]++;
		}
	    }
	    std::set<CellKey> cells_to_split;
	    for (const auto &entry : edge_counts) {
		if (entry.second <= 2)
		    continue;
		const CellKey &ca = vertex_owner[static_cast<size_t>(entry.first.first)];
		const CellKey &cb = vertex_owner[static_cast<size_t>(entry.first.second)];
		if (ca.size > 1) cells_to_split.insert(ca);
		if (cb.size > 1) cells_to_split.insert(cb);
	    }
	    if (cells_to_split.empty()) {
		if (m_allow_finest_fallback)
		    resolve_excess_edges(vertices, faces, face_hit_points);
		break;
	    }

	    for (const CellKey &cell : cells_to_split) {
		std::vector<CellKey> activated;
		if (!split_active_leaf(cell, activated))
		    return m_control.status;
	    }
	    size_t rev = 0;
	    do {
		rev = m_topology_revision;
		if (!balance_surface_cells())
		    return m_control.status;
		if (!close_surface_cells())
		    return m_control.status;
	    } while (rev != m_topology_revision);
	}
	if (m_control.params.verbosity && m_proxy_hit_count)
	    bu_log("MDC: reconstructed %zu near-endpoint crossing sample(s) "
		    "from adjacent ray hits\n", m_proxy_hit_count);
	if (vertices.empty() || faces.empty())
	    return ANALYZE_MDC_NO_SURFACE;
	if (vertices.size() >
		static_cast<size_t>(std::numeric_limits<int>::max()) ||
		faces.size() >
		static_cast<size_t>(std::numeric_limits<int>::max()))
	    return ANALYZE_MDC_MEMORY_LIMIT;

	std::vector<fastf_t> packed_vertices(3 * vertices.size());
	std::vector<int> packed_faces(3 * faces.size());
	for (size_t i = 0; i < vertices.size(); i++) {
	    for (size_t axis = 0; axis < 3; axis++)
		packed_vertices[3 * i + axis] = vertices[i][axis];
	}
	for (size_t i = 0; i < faces.size(); i++) {
	    for (size_t corner = 0; corner < 3; corner++)
		packed_faces[3 * i + corner] = faces[i][corner];
	}
	struct bg_trimesh_solid_errors mesh_errors =
	    BG_TRIMESH_SOLID_ERRORS_INIT_NULL;
	if (bg_trimesh_solid2(static_cast<int>(vertices.size()),
		static_cast<int>(faces.size()), packed_vertices.data(),
		packed_faces.data(), &mesh_errors) != 0) {
	    if (m_control.params.verbosity)
		bu_log("MDC: %zu vertices and %zu faces did not form a "
			"closed oriented manifold (%d unmatched, %d excess, "
			"%d misoriented edges; %d degenerate faces)\n",
			vertices.size(), faces.size(),
			mesh_errors.unmatched.count, mesh_errors.excess.count,
			mesh_errors.misoriented.count,
			mesh_errors.degenerate.count);
	    bg_free_trimesh_solid_errors(&mesh_errors);
	    return ANALYZE_MDC_NOT_MANIFOLD;
	}
	bg_free_trimesh_solid_errors(&mesh_errors);

	return ANALYZE_MDC_OK;
    }

private:
    struct Node {
	int i = 0;
	int j = 0;
	int k = 0;
	int size = 0;
    };

    struct DisjointSet {
	int parent[12];

	DisjointSet()
	{
	    for (int i = 0; i < 12; i++)
		parent[i] = i;
	}

	int find(int value)
	{
	    if (parent[value] != value)
		parent[value] = find(parent[value]);
	    return parent[value];
	}

	void join(int a, int b)
	{
	    a = find(a);
	    b = find(b);
	    if (a != b)
		parent[b] = a;
	}
    };

    static constexpr int FACE_EDGES[6][4] = {
	{0, 1, 2, 3}, {4, 5, 6, 7},
	{0, 9, 4, 8}, {2, 10, 6, 11},
	{3, 11, 7, 8}, {1, 10, 5, 9}
    };

    struct Component {
	std::vector<int> local_edges;
	std::vector<SurfaceHit> hits;
	std::vector<std::pair<Vec3, Vec3>> face_pairs;
    };

    struct LeafAnalysis {
	bool has_crossing = false;
	bool needs_refinement = false;
	bool normal_refinement = false;
    };

    ContourLineSampler &m_sampler;
    Vec3 m_min;
    int m_resolution;
    int m_target_size;
    double m_cell_size;
    ContourControl &m_control;
    bool m_allow_finest_fallback = false;
    size_t m_unresolved_thickness_cells = 0;
    size_t m_unresolved_topology_cells = 0;
    size_t m_unresolved_normal_cells = 0;
    size_t m_proxy_hit_count = 0;
    size_t m_topology_revision = 0;
    std::map<LineKey, Line> m_lines;
    std::map<GridPoint, bool> m_point_signs;
    std::map<GridEdge, EdgeSample> m_edges;
    std::set<CellKey> m_active_cells;
    std::map<CellKey, CellData> m_cells;
    const char *m_phase = "initialization";
    int64_t m_last_progress_time = 0;

    void report_progress(bool force = false)
    {
	if (!m_control.params.verbosity)
	    return;
	int64_t now = bu_gettime();
	if (!force && now - m_last_progress_time < PROGRESS_INTERVAL_USEC)
	    return;
	m_last_progress_time = now;
	bu_log("MDC: %s: %zu active leaves, %zu cached rays, %.1f seconds "
		"elapsed\n", m_phase, m_active_cells.size(), m_lines.size(),
		static_cast<double>(now - m_control.start_time) / 1000000.0);
    }

    void begin_phase(const char *phase)
    {
	m_phase = phase;
	report_progress(true);
    }

    bool valid_cell(const CellKey &cell) const
    {
	return cell.i >= 0 && cell.j >= 0 && cell.k >= 0 &&
	    cell.i + cell.size <= m_resolution &&
	    cell.j + cell.size <= m_resolution &&
	    cell.k + cell.size <= m_resolution;
    }

    bool valid_unit_cell(const CellKey &cell) const
    {
	return cell.i >= 0 && cell.j >= 0 && cell.k >= 0 &&
	    cell.i < m_resolution && cell.j < m_resolution &&
	    cell.k < m_resolution;
    }

    double world(size_t axis, int doubled_index) const
    {
	return m_min[axis] + 0.5 * doubled_index * m_cell_size;
    }

    double sampling_tolerance() const
    {
	return std::max(m_sampler.base_tolerance(),
		m_cell_size * EDGE_PARAMETER_TOLERANCE);
    }

    bool cast_line(const LineKey &key, Line &line)
    {
	if (!m_control.available())
	    return false;

	size_t axis = static_cast<size_t>(key.axis);
	std::array<size_t, 2> transverse = transverse_axes(key.axis);
	m_sampler.sample_line(key.axis, m_min[axis] - m_cell_size,
		world(transverse[0], key.u2),
		world(transverse[1], key.v2),
		sampling_tolerance(), line);
	m_control.ray_count++;
	report_progress();
	return true;
    }

    Line *line(const LineKey &key)
    {
	auto found = m_lines.find(key);
	if (found != m_lines.end())
	    return &found->second;

	auto inserted = m_lines.emplace(key, Line());
	if (!cast_line(key, inserted.first->second)) {
	    m_lines.erase(inserted.first);
	    return NULL;
	}
	return &inserted.first->second;
    }

    bool segment_has_hit(const LineKey &key, Axis axis, int low_index,
	    int size, bool &evidence, bool &multiple_crossings,
	    std::vector<double> &thicknesses)
    {
	Line *sample_line = line(key);
	if (!sample_line)
	    return false;

	size_t coordinate_axis = static_cast<size_t>(axis);
	double low = world(coordinate_axis, 2 * low_index);
	double high = world(coordinate_axis, 2 * (low_index + size));
	double tolerance = sampling_tolerance();
	auto hit = std::lower_bound(sample_line->hits.begin(),
		sample_line->hits.end(), low - tolerance,
		[](const SurfaceHit &candidate, double coordinate) {
		    return candidate.coordinate < coordinate;
		});
	const SurfaceHit *previous_reliable_hit = NULL;
	for (; hit != sample_line->hits.end() &&
		hit->coordinate <= high + tolerance; ++hit) {
	    evidence = true;
	    if (hit->coordinate <= low + tolerance ||
		    hit->coordinate >= high - tolerance ||
		    std::fabs(hit->normal[coordinate_axis]) <
		    MIN_THICKNESS_INCIDENCE)
		continue;
	    if (previous_reliable_hit &&
		    dot(previous_reliable_hit->normal, hit->normal) <=
		    -MIN_THICKNESS_NORMAL_OPPOSITION)
		multiple_crossings = true;
	    previous_reliable_hit = &*hit;
	}

	for (const Interval &interval : sample_line->intervals) {
	    if (interval.out.coordinate < low - tolerance ||
		    interval.in.coordinate > high + tolerance)
		continue;
	    double thickness = 0.0;
	    if (local_wall_thickness(interval, axis, thickness))
		thicknesses.push_back(thickness);
	}
	return true;
    }

    bool probe_node(const Node &node, bool &edge_evidence,
	    bool &interior_evidence, bool &multiple_crossings,
	    double &local_thickness)
    {
	edge_evidence = false;
	interior_evidence = false;
	multiple_crossings = false;
	local_thickness = 0.0;
	std::vector<double> thicknesses;
	std::array<int, 3> low = {{node.i, node.j, node.k}};

	for (int axis_value = 0; axis_value < 3; axis_value++) {
	    Axis axis = static_cast<Axis>(axis_value);
	    std::array<size_t, 2> transverse = transverse_axes(axis);
	    for (int u_side = 0; u_side < 2; u_side++) {
		for (int v_side = 0; v_side < 2; v_side++) {
		    int u = low[transverse[0]] +
			(u_side ? node.size : 0);
		    int v = low[transverse[1]] +
			(v_side ? node.size : 0);
		    if (!segment_has_hit({axis, 2 * u, 2 * v}, axis,
			    low[axis_value], node.size, edge_evidence,
			    multiple_crossings, thicknesses))
			return false;
		}
	    }
	}

	/* Corner signs and edge intersections cannot reveal a tunnel that enters
	 * and leaves through cell-face interiors.  Quarter and center chords give
	 * each octree node independent evidence of those closed excursions.  A
	 * finite probe set cannot guarantee discovery below the finest sampling
	 * scale.  Observed excursions drive refinement to the configured limit;
	 * unresolved interior-only surfaces fail, and the completed mesh receives
	 * a separate oriented-manifold check. */
	int interior_samples = (node.size == 1) ? 1 : 2;
	for (int axis_value = 0; axis_value < 3; axis_value++) {
	    Axis axis = static_cast<Axis>(axis_value);
	    std::array<size_t, 2> transverse = transverse_axes(axis);
	    for (int u_sample = 0; u_sample < interior_samples; u_sample++) {
		int u2 = 2 * low[transverse[0]] +
		    ((node.size == 1) ? 1 : (u_sample ?
		    3 * node.size / 2 : node.size / 2));
		for (int v_sample = 0; v_sample < interior_samples;
			v_sample++) {
		    int v2 = 2 * low[transverse[1]] +
			((node.size == 1) ? 1 : (v_sample ?
			3 * node.size / 2 : node.size / 2));
		    if (!segment_has_hit({axis, u2, v2}, axis,
			    low[axis_value], node.size, interior_evidence,
			    multiple_crossings, thicknesses))
			return false;
		}
	    }

	    if (node.size > 1) {
		int center_u2 = 2 * low[transverse[0]] + node.size;
		int center_v2 = 2 * low[transverse[1]] + node.size;
		if (!segment_has_hit({axis, center_u2, center_v2}, axis,
			low[axis_value], node.size, interior_evidence,
			multiple_crossings, thicknesses))
		    return false;
	    }
	}

	if (thicknesses.size() >= MIN_LOCAL_THICKNESS_SAMPLES) {
	    std::sort(thicknesses.begin(), thicknesses.end());
	    local_thickness = thicknesses[
		thicknesses.size() / LOCAL_THICKNESS_QUANTILE_DIVISOR];
	}
	return true;
    }

    GridEdge local_edge(const CellKey &cell, int edge) const
    {
	const int size = cell.size;
	switch (edge) {
	    case 0: return {Axis::X, cell.i, cell.j, cell.k, size};
	    case 1: return {Axis::Y, cell.i + size, cell.j, cell.k, size};
	    case 2: return {Axis::X, cell.i, cell.j + size, cell.k, size};
	    case 3: return {Axis::Y, cell.i, cell.j, cell.k, size};
	    case 4: return {Axis::X, cell.i, cell.j, cell.k + size, size};
	    case 5: return {Axis::Y, cell.i + size, cell.j,
		cell.k + size, size};
	    case 6: return {Axis::X, cell.i, cell.j + size,
		cell.k + size, size};
	    case 7: return {Axis::Y, cell.i, cell.j,
		cell.k + size, size};
	    case 8: return {Axis::Z, cell.i, cell.j, cell.k, size};
	    case 9: return {Axis::Z, cell.i + size, cell.j,
		cell.k, size};
	    case 10: return {Axis::Z, cell.i + size, cell.j + size,
		cell.k, size};
	    default: return {Axis::Z, cell.i, cell.j + size,
		cell.k, size};
	}
    }

    LineKey edge_line(const GridEdge &edge) const
    {
	if (edge.axis == Axis::X)
	    return {Axis::X, 2 * edge.j, 2 * edge.k};
	if (edge.axis == Axis::Y)
	    return {Axis::Y, 2 * edge.i, 2 * edge.k};
	return {Axis::Z, 2 * edge.i, 2 * edge.j};
    }

    int edge_segment(const GridEdge &edge) const
    {
	if (edge.axis == Axis::X)
	    return edge.i;
	if (edge.axis == Axis::Y)
	    return edge.j;
	return edge.k;
    }

    bool point_inside(const GridPoint &point, bool &inside)
    {
	auto found = m_point_signs.find(point);
	if (found != m_point_signs.end()) {
	    inside = found->second;
	    return true;
	}

	/* A contour vertex must have one sign shared by every incident edge.
	 * Fixed-direction parity provides that invariant; mixing independent
	 * per-axis classifications can give a shared corner contradictory signs
	 * near a tangency.  The deterministic grid phase keeps exact boundary
	 * coincidences from persisting through octree levels. */
	Line *x_line = line({Axis::X, 2 * point.j, 2 * point.k});
	if (!x_line)
	    return false;
	inside = x_line->inside(world(0, 2 * point.i));
	m_point_signs.emplace(point, inside);
	return true;
    }

    EdgeSample sample_edge(const GridEdge &edge)
    {
	auto found = m_edges.find(edge);
	if (found != m_edges.end())
	    return found->second;

	EdgeSample sample;
	Line *sample_line = line(edge_line(edge));
	if (!sample_line) {
	    sample.state = EdgeState::Ambiguous;
	    return sample;
	}

	int segment = edge_segment(edge);
	size_t axis = static_cast<size_t>(edge.axis);
	double low = world(axis, 2 * segment);
	double high = world(axis, 2 * (segment + edge.size));
	double tolerance = sampling_tolerance();
	GridPoint start = {edge.i, edge.j, edge.k};
	GridPoint end = start;
	if (edge.axis == Axis::X)
	    end.i += edge.size;
	else if (edge.axis == Axis::Y)
	    end.j += edge.size;
	else
	    end.k += edge.size;
	bool start_inside = false;
	bool end_inside = false;
	if (!point_inside(start, start_inside) ||
		!point_inside(end, end_inside)) {
	    sample.state = EdgeState::Ambiguous;
	    return sample;
	}
	sample.start_inside = start_inside;
	std::vector<SurfaceHit> hits;
	auto hit = std::lower_bound(sample_line->hits.begin(),
		sample_line->hits.end(), low - tolerance,
		[](const SurfaceHit &candidate, double coordinate) {
		    return candidate.coordinate < coordinate;
		});
	for (; hit != sample_line->hits.end() &&
		hit->coordinate <= high + tolerance; ++hit)
	    hits.push_back(*hit);

	if (start_inside == end_inside) {
	    /* Dual edges are defined by their shared endpoint signs.  Hits on a
	     * same-sign segment are either a sub-cell excursion, handled by node
	     * probes, or an isolated tangency and do not emit a contour face. */
	    sample.state = EdgeState::Empty;
	} else if (hits.size() == 1) {
	    sample.state = EdgeState::Crossing;
	    sample.hit = hits.front();
	} else if (hits.empty()) {
	    /* High-aspect analytic surfaces can place directionally equivalent
	     * ray intersections on opposite sides of a grid endpoint.  Preserve
	     * the topology defined by the shared vertex signs only when the edge
	     * ray supplies nearby Hermite data; a larger disagreement remains a
	     * hard ambiguity. */
	    const SurfaceHit *nearest_hit = NULL;
	    double nearest_distance = std::numeric_limits<double>::infinity();
	    for (const SurfaceHit &candidate : sample_line->hits) {
		double distance = candidate.coordinate < low ?
		    low - candidate.coordinate : (candidate.coordinate > high ?
		    candidate.coordinate - high : 0.0);
		if (distance < nearest_distance) {
		    nearest_distance = distance;
		    nearest_hit = &candidate;
		}
	    }
	    if (nearest_hit && nearest_distance <=
		    MAX_PROXY_HIT_DISTANCE_IN_CELLS * m_cell_size) {
		sample.state = EdgeState::Crossing;
		sample.hit = *nearest_hit;
		sample.hit.coordinate =
		    std::max(low, std::min(high, sample.hit.coordinate));
		sample.hit.point[axis] = sample.hit.coordinate;
		m_proxy_hit_count++;
	    } else if (m_allow_finest_fallback && edge.size == 1) {
		/* At finest depth, preserve the sign-change topology defined by
		 * the shared corner signs so every cell face keeps an even
		 * crossing count instead of aborting on a sub-cell seam gap. */
		sample.state = EdgeState::Crossing;
		if (nearest_hit && nearest_distance <= 4.0 * m_cell_size) {
		    sample.hit = *nearest_hit;
		    sample.hit.coordinate =
			std::max(low, std::min(high, sample.hit.coordinate));
		    sample.hit.point[axis] = sample.hit.coordinate;
		} else {
		    sample.hit.coordinate = 0.5 * (low + high);
		    std::array<size_t, 2> transverse = transverse_axes(edge.axis);
		    sample.hit.point[axis] = sample.hit.coordinate;
		    sample.hit.point[transverse[0]] =
			world(transverse[0], 2 * (edge.axis == Axis::X ? edge.j : edge.i));
		    sample.hit.point[transverse[1]] =
			world(transverse[1], 2 * (edge.axis == Axis::Z ? edge.j : edge.k));
		    sample.hit.normal = Vec3();
		    sample.hit.normal[axis] = start_inside ? 1.0 : -1.0;
		}
		m_proxy_hit_count++;
	    } else {
		sample.state = EdgeState::Ambiguous;
	    }
	} else if (m_allow_finest_fallback && edge.size == 1) {
	    /* Multiple hits on a finest-depth sign-changing edge (e.g. a thin
	     * sub-cell fold): pick the crossing whose normal agrees with the
	     * endpoint sign transition and lies closest to the edge midpoint. */
	    const double mid = 0.5 * (low + high);
	    const double desired_sign = start_inside ? 1.0 : -1.0;
	    const SurfaceHit *best = &hits.front();
	    double best_score = std::numeric_limits<double>::infinity();
	    for (const SurfaceHit &candidate : hits) {
		const bool sign_ok = (candidate.normal[axis] * desired_sign) > 0.0;
		const double score = std::fabs(candidate.coordinate - mid) +
		    (sign_ok ? 0.0 : m_cell_size);
		if (score < best_score) {
		    best_score = score;
		    best = &candidate;
		}
	    }
	    sample.state = EdgeState::Crossing;
	    sample.hit = *best;
	    m_proxy_hit_count++;
	} else {
	    sample.state = EdgeState::Ambiguous;
	}

	if (sample.state == EdgeState::Ambiguous &&
		m_control.params.verbosity > 1) {
	    double nearest = std::numeric_limits<double>::infinity();
	    for (const SurfaceHit &candidate : sample_line->hits) {
		double distance = candidate.coordinate < low ?
		    low - candidate.coordinate : (candidate.coordinate > high ?
		    candidate.coordinate - high : 0.0);
		nearest = std::min(nearest, distance);
	    }
	    bu_log("MDC: %c edge (%d,%d,%d size %d) has %zu interior "
		    "hit(s), endpoint states %d/%d, nearest hit %.6g cells\n",
		    axis_name(edge.axis), edge.i, edge.j, edge.k, edge.size,
		    hits.size(), start_inside ? 1 : 0, end_inside ? 1 : 0,
		    nearest / m_cell_size);
	}

	m_edges.emplace(edge, sample);
	return sample;
    }

    LeafAnalysis analyze_leaf(const CellKey &cell)
    {
	LeafAnalysis analysis;
	bool active_edges[12] = {};
	std::vector<Vec3> crossing_normals;

	for (int edge = 0; edge < 12; edge++) {
	    EdgeSample sample = sample_edge(local_edge(cell, edge));
	    if (sample.state == EdgeState::Ambiguous)
		analysis.needs_refinement = true;
	    active_edges[edge] = sample.state == EdgeState::Crossing;
	    analysis.has_crossing =
		analysis.has_crossing || active_edges[edge];
	    if (active_edges[edge])
		crossing_normals.push_back(sample.hit.normal);
	}

	/* A cell whose Hermite normals turn through more than 90 degrees can
	 * collapse opposite sides of a curved or thin feature onto the same dual
	 * edge.  Refine before constructing vertices; the configured depth and
	 * resource budgets bound this local curvature criterion.  Orthogonal
	 * feature normals are intentionally retained so CAD corners do not refine
	 * indefinitely. */
	for (size_t i = 0; i < crossing_normals.size(); i++) {
	    for (size_t j = i + 1; j < crossing_normals.size(); j++) {
		if (dot(crossing_normals[i], crossing_normals[j]) <
			NORMAL_REFINEMENT_DOT) {
		    analysis.normal_refinement = true;
		    break;
		}
	    }
	    if (analysis.normal_refinement)
		break;
	}

	/* The cell boundary graph must pair every edge crossing on each face.
	 * Odd counts cannot form the disk-like surface sections required by
	 * manifold dual contouring and therefore request local refinement.  Four
	 * crossings are retained here: build_cell resolves their two possible
	 * pairings with a face-center sign sample. */
	for (int face = 0; face < 6; face++) {
	    int crossing_count = 0;
	    for (int position = 0; position < 4; position++)
		if (active_edges[FACE_EDGES[face][position]])
		    crossing_count++;
	    if (crossing_count != 0 && crossing_count != 2 &&
		    crossing_count != 4) {
		analysis.needs_refinement = true;
		if (cell.size == 1 && m_control.params.verbosity > 1) {
		    bu_log("MDC: cell (%d,%d,%d) face %d has %d crossings:",
			    cell.i, cell.j, cell.k, face, crossing_count);
		    for (int position = 0; position < 4; position++) {
			int edge = FACE_EDGES[face][position];
			bu_log(" %d=%d/%d", edge,
				active_edges[edge] ? 1 : 0,
				sample_edge(local_edge(cell, edge)).start_inside ?
				1 : 0);
		    }
		    bu_log("\n");
		}
	    }
	}

	return analysis;
    }

    void activate_cell(const CellKey &cell,
	    std::vector<CellKey> *activated = NULL)
    {
	auto inserted = m_active_cells.insert(cell);
	if (inserted.second) {
	    m_topology_revision++;
	    if (activated)
		activated->push_back(cell);
	}
    }

    bool refine_node(const Node &node,
	    std::vector<CellKey> *activated = NULL)
    {
	bool has_tri_hit = false;
	if (!activated && m_sampler.has_exact_box_query()) {
	    const double pad = m_cell_size * 0.5;
	    Vec3 nmin = {{
		world(0, 2 * node.i) - pad,
		world(1, 2 * node.j) - pad,
		world(2, 2 * node.k) - pad
	    }};
	    Vec3 nmax = {{
		world(0, 2 * (node.i + node.size)) + pad,
		world(1, 2 * (node.j + node.size)) + pad,
		world(2, 2 * (node.k + node.size)) + pad
	    }};
	    has_tri_hit = m_sampler.box_intersects_surface(nmin, nmax);
	    if (!has_tri_hit)
		return true;
	    /* Above target depth, subdivide directly to surface-bearing cells
	     * without shooting coarse probe rays that could miss thin walls. */
	    if (node.size > m_target_size) {
		int child_size = node.size / 2;
		for (int z_child = 0; z_child < 2; z_child++) {
		    for (int y_child = 0; y_child < 2; y_child++) {
			for (int x_child = 0; x_child < 2; x_child++) {
			    Node child = {
				node.i + x_child * child_size,
				node.j + y_child * child_size,
				node.k + z_child * child_size,
				child_size
			    };
			    if (!refine_node(child, activated))
				return false;
			}
		    }
		}
		return true;
	    }
	}

	bool edge_evidence = false;
	bool interior_evidence = false;
	bool multiple_crossings = false;
	double local_thickness = 0.0;
	if (!probe_node(node, edge_evidence, interior_evidence,
		multiple_crossings, local_thickness))
	    return false;
	if (!edge_evidence && !interior_evidence) {
	    if (activated && m_allow_finest_fallback) {
		/* During surface closure, a neighbor cell may share a
		 * sign-changing edge whose ray missed a seam crack.  Check
		 * corner-sign crossings directly so closure never drops an
		 * incident leaf. */
		CellKey cell = {node.i, node.j, node.k, node.size};
		LeafAnalysis closure_analysis = analyze_leaf(cell);
		if (m_control.status != ANALYZE_MDC_OK)
		    return false;
		if (closure_analysis.has_crossing) {
		    if (node.size == 1 || !closure_analysis.needs_refinement) {
			activate_cell(cell, activated);
			return true;
		    }
		    /* Subdivide to resolve the crossing. */
		    int child_size = node.size / 2;
		    for (int z_child = 0; z_child < 2; z_child++) {
			for (int y_child = 0; y_child < 2; y_child++) {
			    for (int x_child = 0; x_child < 2; x_child++) {
				Node child = {
				    node.i + x_child * child_size,
				    node.j + y_child * child_size,
				    node.k + z_child * child_size,
				    child_size
				};
				if (!refine_node(child, activated))
				    return false;
			    }
			}
		    }
		    return true;
		}
	    }
	    if (!has_tri_hit || node.size <= 1)
		return true;
	    /* A triangle genuinely intersects this cell, yet probe rays missed
	     * it (thin wall between rays): subdivide down to discover it. */
	    int child_size = node.size / 2;
	    for (int z_child = 0; z_child < 2; z_child++) {
		for (int y_child = 0; y_child < 2; y_child++) {
		    for (int x_child = 0; x_child < 2; x_child++) {
			Node child = {
			    node.i + x_child * child_size,
			    node.j + y_child * child_size,
			    node.k + z_child * child_size,
			    child_size
			};
			if (!refine_node(child, activated))
			    return false;
		    }
		}
	    }
	    return true;
	}

	CellKey cell = {node.i, node.j, node.k, node.size};
	LeafAnalysis analysis;
	bool requires_analysis = node.size <= m_target_size;
	if (requires_analysis)
	    analysis = analyze_leaf(cell);
	if (m_control.status != ANALYZE_MDC_OK)
	    return false;

	/* A sign-changing dual edge represents one boundary crossing.  Refine
	 * until an axis chord through a thin wall spans at least one cell, which
	 * prevents its entry and exit from collapsing into the same edge segment.
	 * Requiring multiple cells here would also oversample the tangent
	 * directions of large flat sheets; geometric detail is handled separately
	 * by the contour topology and Hermite QEF. */
	bool thickness_refinement = local_thickness > 0.0 &&
	    m_cell_size * node.size >
	    local_thickness / MIN_CELLS_PER_THICKNESS;
	bool interior_only_surface = interior_evidence && !edge_evidence;
	bool needs_refinement = node.size > m_target_size ||
	    thickness_refinement || multiple_crossings ||
	    interior_only_surface || analysis.needs_refinement ||
	    analysis.normal_refinement;
	if (!needs_refinement) {
	    if (analysis.has_crossing)
		activate_cell(cell, activated);
	    return true;
	}

	if (node.size == 1) {
	    if (thickness_refinement)
		m_unresolved_thickness_cells++;
	    if (analysis.normal_refinement)
		m_unresolved_normal_cells++;
	    if (interior_only_surface && !analysis.has_crossing) {
		if (m_allow_finest_fallback) {
		    m_unresolved_topology_cells++;
		    return true;
		}
		if (m_control.params.verbosity)
		    bu_log("MDC: unresolved interior-only surface at maximum "
			    "depth near cell (%d,%d,%d)\n", node.i, node.j,
			    node.k);
		m_control.status = ANALYZE_MDC_AMBIGUOUS;
		return false;
	    }
	    /* Opposed crossings make the node refine, but at maximum depth they
	     * do not alone prove the represented boundary is non-manifold: a
	     * sharp concavity may cross one interior chord twice while its
	     * sign-changing edges still define valid topology.  Record these
	     * cases for diagnostics and rely on the final mesh validation. */
	    if (multiple_crossings)
		m_unresolved_topology_cells++;
	    if (!analysis.needs_refinement) {
		if (analysis.has_crossing)
		    activate_cell(cell, activated);
		return true;
	    }
	    /* An isolated tangential hit does not bound a volume to contour when
	     * the cell has no sign-changing edge.  Opposed closed excursions were
	     * handled separately above. */
	    if (!analysis.has_crossing)
		return true;
	    if (m_control.params.verbosity)
		bu_log("MDC: local surface ambiguity remains at maximum "
			"depth near cell (%d,%d,%d)\n", node.i, node.j,
			node.k);
	    m_control.status = ANALYZE_MDC_AMBIGUOUS;
	    return false;
	}

	int child_size = node.size / 2;
	for (int z_child = 0; z_child < 2; z_child++) {
	    for (int y_child = 0; y_child < 2; y_child++) {
		for (int x_child = 0; x_child < 2; x_child++) {
		    Node child = {
			node.i + x_child * child_size,
			node.j + y_child * child_size,
			node.k + z_child * child_size,
			child_size
		    };
		    if (!refine_node(child, activated))
			return false;
		}
	    }
	}
	return true;
    }

    bool discover_surface()
    {
	int baseline_size = m_resolution >> m_control.params.min_depth;
	for (int k = 0; k < m_resolution; k += baseline_size) {
	    for (int j = 0; j < m_resolution; j += baseline_size) {
		for (int i = 0; i < m_resolution; i += baseline_size) {
		    if (!refine_node({i, j, k, baseline_size}))
			return false;
		}
	    }
	}
	return true;
    }

    std::set<CellKey>::const_iterator
    find_active_leaf(const CellKey &unit_cell) const
    {
	if (!valid_unit_cell(unit_cell))
	    return m_active_cells.end();

	for (int size = 1; size <= m_resolution; size *= 2) {
	    CellKey key = {
		(unit_cell.i / size) * size,
		(unit_cell.j / size) * size,
		(unit_cell.k / size) * size,
		size
	    };
	    auto found = m_active_cells.find(key);
	    if (found != m_active_cells.end())
		return found;
	}
	return m_active_cells.end();
    }

    bool overlaps_active_leaf(const CellKey &candidate) const
    {
	CellKey origin = {candidate.i, candidate.j, candidate.k, 1};
	if (find_active_leaf(origin) != m_active_cells.end())
	    return true;

	/* Dyadic leaves are either disjoint or one contains the other.  An
	 * ancestor containing candidate's origin was checked above, so any
	 * remaining overlap must be a descendant whose origin is inside the
	 * candidate.  Restrict the ordered-set scan to its i extent instead of
	 * scanning the entire active surface. */
	CellKey lower = {candidate.i, 0, 0, 1};
	for (auto active = m_active_cells.lower_bound(lower);
		active != m_active_cells.end() &&
		active->i < candidate.i + candidate.size; ++active) {
	    if (active->j >= candidate.j &&
		    active->j < candidate.j + candidate.size &&
		    active->k >= candidate.k &&
		    active->k < candidate.k + candidate.size)
		return true;
	}
	return false;
    }

    CellKey nonoverlapping_neighbor(const CellKey &unit_cell,
	    int preferred_size) const
    {
	int size = preferred_size;
	while (size > 1) {
	    CellKey candidate = {
		(unit_cell.i / size) * size,
		(unit_cell.j / size) * size,
		(unit_cell.k / size) * size,
		size
	    };
	    if (!overlaps_active_leaf(candidate))
		return candidate;
	    size /= 2;
	}
	return {unit_cell.i, unit_cell.j, unit_cell.k, 1};
    }

    bool close_surface_cells()
    {
	std::deque<CellKey> pending(m_active_cells.begin(),
		m_active_cells.end());
	while (!pending.empty()) {
	    CellKey cell = pending.front();
	    pending.pop_front();
	    if (m_active_cells.find(cell) == m_active_cells.end())
		continue;

	    if (m_control.status != ANALYZE_MDC_OK)
		return false;

	    std::vector<std::pair<AtomicEdge, EdgeSample>> crossings;
	    bool requires_refinement = false;
	    if (!collect_atomic_crossings(cell, crossings,
		    &requires_refinement))
		return false;
	    if (requires_refinement && cell.size > 1) {
		std::vector<CellKey> activated;
		if (!split_active_leaf(cell, activated))
		    return false;
		pending.insert(pending.end(), activated.begin(),
			activated.end());
		continue;
	    }
	    for (const auto &crossing : crossings) {
		for (const CellKey &incident :
			incident_cells(crossing.first)) {
		    if (!valid_unit_cell(incident) ||
			    find_active_leaf(incident) !=
			    m_active_cells.end())
			continue;

		    CellKey neighbor = nonoverlapping_neighbor(incident,
			    cell.size);
		    if (!valid_cell(neighbor))
			continue;
		    std::vector<CellKey> activated;
		    if (!refine_node({neighbor.i, neighbor.j,
			    neighbor.k, neighbor.size}, &activated))
			return false;
		    pending.insert(pending.end(), activated.begin(),
			    activated.end());
		}
	    }
	}
	return true;
    }
    bool split_active_leaf(const CellKey &cell,
	    std::vector<CellKey> &activated)
    {
	if (cell.size <= 1)
	    return true;
	if (m_active_cells.erase(cell))
	    m_topology_revision++;
	int child_size = cell.size / 2;
	for (int z_child = 0; z_child < 2; z_child++) {
	    for (int y_child = 0; y_child < 2; y_child++) {
		for (int x_child = 0; x_child < 2; x_child++) {
		    Node child = {
			cell.i + x_child * child_size,
			cell.j + y_child * child_size,
			cell.k + z_child * child_size,
			child_size
		    };
		    if (!refine_node(child, &activated))
			return false;
		}
	    }
	}
	return true;
    }

    bool balance_surface_cells()
    {
	std::deque<CellKey> pending(m_active_cells.begin(),
		m_active_cells.end());
	std::set<CellKey> queued(m_active_cells.begin(), m_active_cells.end());
	auto enqueue = [&](const CellKey &cell) {
	    if (m_active_cells.find(cell) != m_active_cells.end() &&
		    queued.insert(cell).second)
		pending.push_back(cell);
	};

	while (!pending.empty()) {
	    CellKey cell = pending.front();
	    pending.pop_front();
	    queued.erase(cell);
	    if (m_active_cells.find(cell) == m_active_cells.end())
		continue;

	    if (m_control.status != ANALYZE_MDC_OK)
		return false;

	    std::vector<std::pair<AtomicEdge, EdgeSample>> crossings;
	    if (!collect_atomic_crossings(cell, crossings))
		return false;
	    for (const auto &crossing : crossings) {
		std::array<CellKey, 4> incident =
		    incident_cells(crossing.first);
		int smallest = m_resolution;
		CellKey largest;
		largest.size = 0;
		for (const CellKey &unit : incident) {
		    auto leaf = find_active_leaf(unit);
		    if (leaf == m_active_cells.end())
			continue;
		    smallest = std::min(smallest, leaf->size);
		    if (leaf->size > largest.size)
			largest = *leaf;
		}
		if (largest.size > 2 * smallest) {
		    std::vector<CellKey> activated;
		    if (!split_active_leaf(largest, activated))
			return false;
		    for (const CellKey &leaf : activated)
			enqueue(leaf);
		    for (const CellKey &unit : incident) {
			auto leaf = find_active_leaf(unit);
			if (leaf != m_active_cells.end())
			    enqueue(*leaf);
		    }
		    break;
		}
	    }
	}
	return true;
    }
    bool face_center_inside(const CellKey &cell, int face)
    {
	int x2 = 2 * cell.i + cell.size;
	int y2 = 2 * cell.j + cell.size;
	int z2 = 2 * cell.k + cell.size;
	LineKey key;
	double coordinate = 0.0;

	if (face == 0 || face == 1) {
	    key = {Axis::X, y2,
		2 * (cell.k + ((face == 1) ? cell.size : 0))};
	    coordinate = world(0, x2);
	} else if (face == 2 || face == 3) {
	    key = {Axis::X,
		2 * (cell.j + ((face == 3) ? cell.size : 0)), z2};
	    coordinate = world(0, x2);
	} else {
	    key = {Axis::Y,
		2 * (cell.i + ((face == 5) ? cell.size : 0)), z2};
	    coordinate = world(1, y2);
	}

	Line *sample_line = line(key);
	if (!sample_line)
	    return false;
	return sample_line->inside(coordinate);
    }

    Vec3 solve_qef(const std::vector<SurfaceHit> &hits,
	    const std::vector<std::pair<Vec3, Vec3>> &face_pairs,
	    const CellKey &cell) const
    {
	/* Ju, Losasso, Schaefer, and Warren, "Dual Contouring of Hermite
	 * Data", SIGGRAPH 2002, place a dual vertex by minimizing the planes
	 * defined by edge-intersection points and normals.  Following Ju and
	 * Udeshi, "Intersection-Free Contouring on an Octree Grid", PG 2006,
	 * clamp the QEF solution along [mass, candidate] so it remains inside
	 * both the owning cell and the star-shaped visibility kernel of the
	 * cell's face-crossing segments (preventing folded cell triangles). */
	Vec3 mass;
	for (const auto &hit : hits)
	    mass = mass + hit.point;
	mass = mass / static_cast<double>(hits.size());

	Eigen::Matrix3d ata = Eigen::Matrix3d::Zero();
	Eigen::Vector3d atb = Eigen::Vector3d::Zero();
	for (const auto &hit : hits) {
	    Eigen::Vector3d normal(hit.normal[0], hit.normal[1], hit.normal[2]);
	    Eigen::Vector3d delta(hit.point[0] - mass[0],
		    hit.point[1] - mass[1], hit.point[2] - mass[2]);
	    ata += normal * normal.transpose();
	    atb += normal * normal.dot(delta);
	}

	Eigen::JacobiSVD<Eigen::Matrix3d> svd(ata,
		Eigen::ComputeFullU | Eigen::ComputeFullV);
	svd.setThreshold(QEF_SINGULAR_VALUE_TOLERANCE);
	Eigen::Vector3d displacement = svd.solve(atb);
	Vec3 candidate = mass;
	for (size_t i = 0; i < 3; i++)
	    candidate[i] += displacement[static_cast<Eigen::Index>(i)];

	Vec3 cell_min;
	Vec3 cell_max;
	const int cell_index[3] = {cell.i, cell.j, cell.k};
	for (size_t i = 0; i < 3; i++) {
	    cell_min[i] = world(i, 2 * cell_index[i]);
	    cell_max[i] = cell_min[i] + m_cell_size * cell.size;
	}

	if (!finite(candidate))
	    return mass;

	const auto valid_kernel_point = [&](const Vec3 &v) -> bool {
	    for (size_t i = 0; i < 3; i++) {
		if (v[i] < cell_min[i] || v[i] > cell_max[i])
		    return false;
	    }
	    for (const auto &seg : face_pairs) {
		const Vec3 ref_n = cross_product(seg.first - mass,
			seg.second - mass);
		if (magnitude_squared(ref_n) <= 1.0e-24)
		    continue;
		const Vec3 cand_n = cross_product(seg.first - v,
			seg.second - v);
		if (dot(cand_n, ref_n) <= 0.0)
		    return false;
	    }
	    return true;
	};

	if (valid_kernel_point(candidate))
	    return candidate;

	/* Bisect back toward mass to retain as much sharp-feature placement as
	 * possible without leaving the cell or folding a crossing fan. */
	double lo = 0.0;
	double hi = 1.0;
	const Vec3 delta = candidate - mass;
	for (int iter = 0; iter < 6; iter++) {
	    const double mid = 0.5 * (lo + hi);
	    if (valid_kernel_point(mass + delta * mid))
		lo = mid;
	    else
		hi = mid;
	}
	return mass + delta * lo;
    }

    enum analyze_mdc_status build_cell(const CellKey &cell,
	    std::vector<Vec3> &vertices)
    {
	bool active_edges[12] = {};
	EdgeSample samples[12];
	if (m_control.status != ANALYZE_MDC_OK)
	    return m_control.status;

	int crossing_count = 0;
	for (int edge = 0; edge < 12; edge++) {
	    GridEdge grid_edge = local_edge(cell, edge);
	    samples[edge] = sample_edge(grid_edge);
	    if (samples[edge].state == EdgeState::Ambiguous) {
		if (m_control.params.verbosity)
		    bu_log("MDC: ambiguous %c edge (%d,%d,%d size %d) "
			    "in cell (%d,%d,%d size %d)\n",
			    axis_name(grid_edge.axis), grid_edge.i,
			    grid_edge.j, grid_edge.k, grid_edge.size,
			    cell.i, cell.j, cell.k, cell.size);
		return ANALYZE_MDC_AMBIGUOUS;
	    }
	    active_edges[edge] =
		samples[edge].state == EdgeState::Crossing;
	    if (active_edges[edge])
		crossing_count++;
	}

	if (!crossing_count)
	    return ANALYZE_MDC_OK;

	DisjointSet components;
	std::vector<std::pair<int, int>> face_edge_pairs;
	for (int face = 0; face < 6; face++) {
	    int crossings[4] = {};
	    int count = 0;
	    for (int position = 0; position < 4; position++) {
		int edge = FACE_EDGES[face][position];
		if (active_edges[edge])
		    crossings[count++] = position;
	    }

	    if (count == 2) {
		int ea = FACE_EDGES[face][crossings[0]];
		int eb = FACE_EDGES[face][crossings[1]];
		components.join(ea, eb);
		face_edge_pairs.emplace_back(ea, eb);
	    } else if (count == 4) {
		bool center_inside = face_center_inside(cell, face);
		if (m_control.status != ANALYZE_MDC_OK)
		    return m_control.status;
		bool corner0_inside = samples[FACE_EDGES[face][0]].start_inside;
		if (center_inside == corner0_inside) {
		    components.join(FACE_EDGES[face][0],
			    FACE_EDGES[face][1]);
		    components.join(FACE_EDGES[face][2],
			    FACE_EDGES[face][3]);
		    face_edge_pairs.emplace_back(FACE_EDGES[face][0],
			    FACE_EDGES[face][1]);
		    face_edge_pairs.emplace_back(FACE_EDGES[face][2],
			    FACE_EDGES[face][3]);
		} else {
		    components.join(FACE_EDGES[face][3],
			    FACE_EDGES[face][0]);
		    components.join(FACE_EDGES[face][1],
			    FACE_EDGES[face][2]);
		    face_edge_pairs.emplace_back(FACE_EDGES[face][3],
			    FACE_EDGES[face][0]);
		    face_edge_pairs.emplace_back(FACE_EDGES[face][1],
			    FACE_EDGES[face][2]);
		}
	    } else if (count != 0) {
		if (m_control.params.verbosity)
		    bu_log("MDC: cell (%d,%d,%d size %d) face %d has %d "
			    "edge crossings\n", cell.i, cell.j, cell.k,
			    cell.size, face, count);
		return ANALYZE_MDC_AMBIGUOUS;
	    }
	}

	std::map<int, Component> grouped;
	for (int edge = 0; edge < 12; edge++) {
	    if (!active_edges[edge])
		continue;
	    int root = components.find(edge);
	    grouped[root].local_edges.push_back(edge);
	    grouped[root].hits.push_back(samples[edge].hit);
	}
	for (const auto &pair : face_edge_pairs) {
	    int root = components.find(pair.first);
	    grouped[root].face_pairs.emplace_back(
		    samples[pair.first].hit.point,
		    samples[pair.second].hit.point);
	}

	CellData data;
	for (const auto &entry : grouped) {
	    if (vertices.size() >=
		    static_cast<size_t>(std::numeric_limits<int>::max()))
		return ANALYZE_MDC_MEMORY_LIMIT;
	    const Component &component = entry.second;
	    Vec3 vertex = solve_qef(component.hits, component.face_pairs, cell);
	    int vertex_index = static_cast<int>(vertices.size());
	    vertices.push_back(vertex);
	    for (int local : component.local_edges)
		data.edge_vertices.emplace(local_edge(cell, local),
			vertex_index);
	}
	m_cells.emplace(cell, std::move(data));
	return ANALYZE_MDC_OK;
    }

    EdgeSample sample_atomic_edge(const AtomicEdge &edge)
    {
	/* Adaptive dual-contouring faces are owned by finest-grid (atomic)
	 * sign-changing edges.  Re-sampling here prevents a crossing observed on
	 * a coarse edge from being assigned to an atomic segment whose endpoints
	 * do not actually bracket that crossing. */
	GridEdge minimal = {edge.axis, edge.i, edge.j, edge.k, 1};
	return sample_edge(minimal);
    }

    /* Closure, balancing, and face emission must see the same minimal edge
     * set.  Enumerating each leaf edge at finest-grid resolution also reveals
     * coarse edges that contain multiple crossings; those leaves refine until
     * their cell vertices can represent the atomic boundary topology. */
    bool collect_atomic_crossings(const CellKey &cell,
	    std::vector<std::pair<AtomicEdge, EdgeSample>> &crossings,
	    bool *requires_refinement = NULL)
    {
	if (requires_refinement)
	    *requires_refinement = false;

	for (int local = 0; local < 12; local++) {
	    GridEdge edge = local_edge(cell, local);
	    size_t first_crossing = crossings.size();
	    for (int offset = 0; offset < edge.size; offset++) {
		AtomicEdge key = {edge.axis, edge.i, edge.j, edge.k};
		if (edge.axis == Axis::X)
		    key.i += offset;
		else if (edge.axis == Axis::Y)
		    key.j += offset;
		else
		    key.k += offset;
		EdgeSample sample = sample_atomic_edge(key);
		if (sample.state == EdgeState::Ambiguous) {
		    if (m_control.status == ANALYZE_MDC_OK)
			m_control.status = ANALYZE_MDC_AMBIGUOUS;
		    return false;
		}
		if (sample.state == EdgeState::Crossing)
		    crossings.emplace_back(key, sample);
	    }

	    if (requires_refinement) {
		EdgeSample coarse = sample_edge(edge);
		if (m_control.status != ANALYZE_MDC_OK)
		    return false;
		size_t atomic_count = crossings.size() - first_crossing;
		size_t coarse_count =
		    coarse.state == EdgeState::Crossing ? 1 : 0;
		if (coarse.state == EdgeState::Ambiguous ||
			atomic_count != coarse_count)
		    *requires_refinement = true;
	    }
	}
	return true;
    }

    std::array<CellKey, 4> incident_cells(const AtomicEdge &edge) const
    {
	if (edge.axis == Axis::X)
	    return {{{edge.i, edge.j - 1, edge.k - 1, 1},
		{edge.i, edge.j, edge.k - 1, 1},
		{edge.i, edge.j, edge.k, 1},
		{edge.i, edge.j - 1, edge.k, 1}}};
	if (edge.axis == Axis::Y)
	    return {{{edge.i - 1, edge.j, edge.k - 1, 1},
		{edge.i - 1, edge.j, edge.k, 1},
		{edge.i, edge.j, edge.k, 1},
		{edge.i, edge.j, edge.k - 1, 1}}};
	return {{{edge.i - 1, edge.j - 1, edge.k, 1},
	    {edge.i, edge.j - 1, edge.k, 1},
	    {edge.i, edge.j, edge.k, 1},
	    {edge.i - 1, edge.j, edge.k, 1}}};
    }

    std::map<CellKey, CellData>::const_iterator
    find_leaf(const CellKey &unit_cell) const
    {
	if (!valid_unit_cell(unit_cell))
	    return m_cells.end();

	for (int size = 1; size <= m_resolution; size *= 2) {
	    CellKey key = {
		(unit_cell.i / size) * size,
		(unit_cell.j / size) * size,
		(unit_cell.k / size) * size,
		size
	    };
	    auto found = m_cells.find(key);
	    if (found != m_cells.end())
		return found;
	}
	return m_cells.end();
    }

    bool same_line(const GridEdge &edge, const AtomicEdge &atomic) const
    {
	if (edge.axis != atomic.axis)
	    return false;
	if (edge.axis == Axis::X)
	    return edge.j == atomic.j && edge.k == atomic.k;
	if (edge.axis == Axis::Y)
	    return edge.i == atomic.i && edge.k == atomic.k;
	return edge.i == atomic.i && edge.j == atomic.j;
    }

    bool vertex_for_edge(
	    const std::map<CellKey, CellData>::const_iterator &cell,
	    const AtomicEdge &edge, const SurfaceHit &hit,
	    const std::vector<Vec3> &vertices, int &vertex) const
    {
	int segment = edge.axis == Axis::X ? edge.i :
	    (edge.axis == Axis::Y ? edge.j : edge.k);
	for (int local = 0; local < 12; local++) {
	    GridEdge candidate = local_edge(cell->first, local);
	    int start = edge_segment(candidate);
	    if (!same_line(candidate, edge) || segment < start ||
		    segment >= start + candidate.size)
		continue;
	    auto found = cell->second.edge_vertices.find(candidate);
	    if (found == cell->second.edge_vertices.end())
		return false;
	    vertex = found->second;
	    return true;
	}

	/* A coarse leaf may span two quadrants around an edge owned by a finer
	 * neighbor.  Its cell vertex still participates in the transition face;
	 * choose the nearest component when the fine edge is internal to a
	 * coarse face rather than one of the coarse cell's twelve edges. */
	std::set<int> candidates;
	for (const auto &entry : cell->second.edge_vertices)
	    candidates.insert(entry.second);
	double nearest_distance = std::numeric_limits<double>::infinity();
	for (int candidate : candidates) {
	    double distance = magnitude_squared(vertices[candidate] - hit.point);
	    if (distance < nearest_distance) {
		nearest_distance = distance;
		vertex = candidate;
	    }
	}
	return std::isfinite(nearest_distance);
    }

    static void add_triangle(std::vector<std::array<int, 3>> &faces,
	    int a, int b, int c, std::vector<Vec3> *face_hit_points = NULL,
	    const Vec3 *hit_pt = NULL)
    {
	if (a == b || b == c || a == c)
	    return;
	faces.push_back({{a, b, c}});
	if (face_hit_points)
	    face_hit_points->push_back(hit_pt ? *hit_pt : Vec3());
    }

    /* Separate non-manifold saddle/pinch edges (where 2k oriented triangles
     * share a single undirected edge {u,v}) by pairing incoming/outgoing
     * triangles by nearest Hermite crossing point and splitting each pair
     * through a dedicated face-crossing midpoint vertex. */
    static void resolve_excess_edges(std::vector<Vec3> &vertices,
	    std::vector<std::array<int, 3>> &faces,
	    std::vector<Vec3> &face_hit_points)
    {
	for (int pass = 0; pass < 4; pass++) {
	    std::map<std::pair<int, int>, std::vector<size_t>> edge_tris;
	    for (size_t ti = 0; ti < faces.size(); ti++) {
		const auto &t = faces[ti];
		for (int e = 0; e < 3; e++) {
		    int a = t[e];
		    int b = t[(e + 1) % 3];
		    if (a > b) std::swap(a, b);
		    edge_tris[{a, b}].push_back(ti);
		}
	    }

	    std::vector<std::pair<int, int>> excess_edges;
	    for (const auto &entry : edge_tris) {
		if (entry.second.size() > 2)
		    excess_edges.push_back(entry.first);
	    }
	    if (excess_edges.empty())
		return;

	    std::vector<bool> retired(faces.size(), false);
	    std::vector<std::array<int, 3>> new_faces;
	    std::vector<Vec3> new_hits;
	    bool changed = false;

	    for (const auto &ekey : excess_edges) {
		const int u = ekey.first;
		const int v = ekey.second;
		struct SideTri {
		    size_t ti;
		    int opp;
		    Vec3 hit;
		};
		std::vector<SideTri> fwd; /* directed u -> v */
		std::vector<SideTri> rev; /* directed v -> u */
		for (size_t ti : edge_tris[ekey]) {
		    if (retired[ti])
			continue;
		    const auto &t = faces[ti];
		    for (int e = 0; e < 3; e++) {
			int a = t[e];
			int b = t[(e + 1) % 3];
			int c = t[(e + 2) % 3];
			if (a == u && b == v) {
			    fwd.push_back({ti, c, face_hit_points[ti]});
			    break;
			}
			if (a == v && b == u) {
			    rev.push_back({ti, c, face_hit_points[ti]});
			    break;
			}
		    }
		}
		if (fwd.size() < 2 || fwd.size() != rev.size())
		    continue;

		/* Greedily pair each forward triangle with its nearest reverse
		 * triangle by Hermite crossing point. */
		std::vector<bool> rev_used(rev.size(), false);
		for (size_t fi = 0; fi < fwd.size(); fi++) {
		    size_t best_ri = rev.size();
		    double best_d2 = std::numeric_limits<double>::infinity();
		    for (size_t ri = 0; ri < rev.size(); ri++) {
			if (rev_used[ri])
			    continue;
			const double d2 = magnitude_squared(fwd[fi].hit - rev[ri].hit);
			if (d2 < best_d2) {
			    best_d2 = d2;
			    best_ri = ri;
			}
		    }
		    if (best_ri >= rev.size())
			continue;
		    rev_used[best_ri] = true;
		    retired[fwd[fi].ti] = true;
		    retired[rev[best_ri].ti] = true;

		    const Vec3 mid = (fwd[fi].hit + rev[best_ri].hit) * 0.5;
		    const int m_idx = static_cast<int>(vertices.size());
		    vertices.push_back(mid);

		    /* Split (u, v, opp_f) -> (u, m, opp_f), (m, v, opp_f)
		     * and   (v, u, opp_r) -> (v, m, opp_r), (m, u, opp_r). */
		    add_triangle(new_faces, u, m_idx, fwd[fi].opp, &new_hits, &fwd[fi].hit);
		    add_triangle(new_faces, m_idx, v, fwd[fi].opp, &new_hits, &fwd[fi].hit);
		    add_triangle(new_faces, v, m_idx, rev[best_ri].opp, &new_hits, &rev[best_ri].hit);
		    add_triangle(new_faces, m_idx, u, rev[best_ri].opp, &new_hits, &rev[best_ri].hit);
		    changed = true;
		}
	    }

	    if (!changed)
		return;

	    std::vector<std::array<int, 3>> merged_faces;
	    std::vector<Vec3> merged_hits;
	    merged_faces.reserve(faces.size() + new_faces.size());
	    merged_hits.reserve(faces.size() + new_faces.size());
	    for (size_t ti = 0; ti < faces.size(); ti++) {
		if (!retired[ti]) {
		    merged_faces.push_back(faces[ti]);
		    merged_hits.push_back(face_hit_points[ti]);
		}
	    }
	    merged_faces.insert(merged_faces.end(), new_faces.begin(), new_faces.end());
	    merged_hits.insert(merged_hits.end(), new_hits.begin(), new_hits.end());
	    faces.swap(merged_faces);
	    face_hit_points.swap(merged_hits);
	}
    }

    static bool quad_split_valid(const std::vector<Vec3> &vertices,
	    int a, int b, int c, int d, const Vec3 &ref_normal)
    {
	const Vec3 n1 = cross_product(vertices[b] - vertices[a],
		vertices[c] - vertices[a]);
	const Vec3 n2 = cross_product(vertices[c] - vertices[a],
		vertices[d] - vertices[a]);
	const double l1 = magnitude_squared(n1);
	const double l2 = magnitude_squared(n2);
	if (l1 <= 1.0e-24 || l2 <= 1.0e-24)
	    return false;
	if (dot(n1, ref_normal) <= 0.0 || dot(n2, ref_normal) <= 0.0)
	    return false;
	return dot(n1, n2) > -0.25 * std::sqrt(l1 * l2);
    }

    enum analyze_mdc_status build_faces(std::vector<Vec3> &vertices,
	    std::vector<std::array<int, 3>> &faces,
	    std::vector<Vec3> *face_hit_points = NULL,
	    std::vector<CellKey> *vertex_owner = NULL)
    {
	std::map<AtomicEdge, EdgeSample> crossings;
	for (const auto &cell : m_cells) {
	    std::vector<std::pair<AtomicEdge, EdgeSample>> cell_crossings;
	    if (!collect_atomic_crossings(cell.first, cell_crossings))
		return m_control.status;
	    crossings.insert(cell_crossings.begin(), cell_crossings.end());
	}

	for (const auto &crossing : crossings) {
	    const AtomicEdge &edge = crossing.first;
	    std::array<CellKey, 4> incident = incident_cells(edge);
	    int quad[4] = {};
	    for (size_t i = 0; i < incident.size(); i++) {
		auto cell = find_leaf(incident[i]);
		if (cell == m_cells.end() ||
			!vertex_for_edge(cell, edge, crossing.second.hit,
			    vertices, quad[i])) {
		    if (m_control.params.verbosity) {
			auto active = find_active_leaf(incident[i]);
			bu_log("MDC: adaptive %c edge (%d,%d,%d) is "
				"missing incident leaf %zu",
				axis_name(edge.axis), edge.i, edge.j,
				edge.k, i);
			if (active != m_active_cells.end())
			    bu_log("; active cell is (%d,%d,%d size %d)",
				    active->i, active->j, active->k,
				    active->size);
			bu_log("\n");
		    }
		    return ANALYZE_MDC_AMBIGUOUS;
		}
	    }

	    /* The incident-cell order has a +axis normal.  A ray leaving the
	     * solid therefore uses that order; a ray entering it reverses the
	     * winding.  This remains stable for collapsed transition quads. */
	    if (!crossing.second.start_inside)
		std::swap(quad[1], quad[3]);

	    const bool four_distinct =
		quad[0] != quad[1] && quad[1] != quad[2] &&
		quad[2] != quad[3] && quad[3] != quad[0] &&
		quad[0] != quad[2] && quad[1] != quad[3];
	    const Vec3 &hit_normal = crossing.second.hit.normal;
	    const bool has_normal =
		magnitude_squared(hit_normal) > NORMAL_LENGTH_TOLERANCE;
	    bool split02_ok = true;
	    bool split13_ok = true;
	    if (four_distinct && has_normal) {
		split02_ok = quad_split_valid(vertices, quad[0], quad[1],
			quad[2], quad[3], hit_normal);
		split13_ok = quad_split_valid(vertices, quad[1], quad[2],
			quad[3], quad[0], hit_normal);
	    }

	    if (four_distinct && has_normal && !split02_ok && !split13_ok &&
		    vertices.size() <
		    static_cast<size_t>(std::numeric_limits<int>::max())) {
		/* Neither diagonal avoids folding this twisted quad; split it
		 * into 4 triangles around the edge's Hermite crossing point
		 * (Ju & Udeshi 2006), preserving all 4 boundary edges. */
		const int c_idx = static_cast<int>(vertices.size());
		vertices.push_back(crossing.second.hit.point);
		if (vertex_owner)
		    vertex_owner->push_back({0, 0, 0, 1});
		add_triangle(faces, quad[0], quad[1], c_idx, face_hit_points,
			&crossing.second.hit.point);
		add_triangle(faces, quad[1], quad[2], c_idx, face_hit_points,
			&crossing.second.hit.point);
		add_triangle(faces, quad[2], quad[3], c_idx, face_hit_points,
			&crossing.second.hit.point);
		add_triangle(faces, quad[3], quad[0], c_idx, face_hit_points,
			&crossing.second.hit.point);
	    } else {
		double diagonal02 = magnitude_squared(
			vertices[quad[0]] - vertices[quad[2]]);
		double diagonal13 = magnitude_squared(
			vertices[quad[1]] - vertices[quad[3]]);
		const bool use_02 = (split02_ok != split13_ok) ?
		    split02_ok : (diagonal02 <= diagonal13);
		if (use_02) {
		    add_triangle(faces, quad[0], quad[1], quad[2],
			    face_hit_points, &crossing.second.hit.point);
		    add_triangle(faces, quad[0], quad[2], quad[3],
			    face_hit_points, &crossing.second.hit.point);
		} else {
		    add_triangle(faces, quad[0], quad[1], quad[3],
			    face_hit_points, &crossing.second.hit.point);
		    add_triangle(faces, quad[1], quad[2], quad[3],
			    face_hit_points, &crossing.second.hit.point);
		}
	    }
	}
	return ANALYZE_MDC_OK;
    }
};

constexpr int ContourGrid::FACE_EDGES[6][4];

static bool
finite_bounds(const point_t minimum, const point_t maximum)
{
    for (size_t i = 0; i < 3; i++) {
	if (!std::isfinite(minimum[i]) || !std::isfinite(maximum[i]) ||
		maximum[i] <= minimum[i])
	    return false;
    }
    return true;
}

static int
target_depth(const point_t minimum, const point_t maximum,
	const analyze_mdc_params &params)
{
    double extent = 0.0;
    for (size_t i = 0; i < 3; i++)
	extent = std::max(extent, maximum[i] - minimum[i]);
    extent *= 1.0 + 2.0 * ROOT_PADDING_FRACTION;

    int depth = std::max(params.min_depth, DEFAULT_TARGET_DEPTH);
    if (params.feature_size > 0.0) {
	depth = params.min_depth;
	while (depth < params.max_depth &&
		extent / static_cast<double>(1 << depth) >
		params.feature_size)
	    depth++;
    }
    return std::min(depth, params.max_depth);
}


struct AutomaticRayBudget {
    size_t effective = 1;
    size_t estimated = 1;
    size_t grid_limit = 1;
    size_t memory_limit = std::numeric_limits<size_t>::max();
};


static size_t
bounded_size(long double value)
{
    if (!std::isfinite(value) ||
	value >= static_cast<long double>(
	    std::numeric_limits<size_t>::max()))
	return std::numeric_limits<size_t>::max();
    return value <= 1.0 ? 1 : static_cast<size_t>(std::ceil(value));
}


static AutomaticRayBudget
automatic_ray_budget(const analyze_mdc_params &params, double root_size,
    int initial_depth, double surface_area, size_t characterization_rays)
{
    AutomaticRayBudget budget;
    const int finest_resolution = 1 << params.max_depth;
    const int initial_resolution = 1 << initial_depth;
    const double finest_cell_size =
	root_size / static_cast<double>(finest_resolution);
    double target_cell_size =
	root_size / static_cast<double>(initial_resolution);
    if (params.feature_size > 0.0)
	target_cell_size = std::min(target_cell_size, params.feature_size);
    target_cell_size = std::max(target_cell_size, finest_cell_size);

    long double estimated_contour_rays = 3.0L *
	static_cast<long double>(2 * initial_resolution + 1) *
	static_cast<long double>(2 * initial_resolution + 1);
    if (std::isfinite(surface_area) && surface_area > 0.0) {
	long double surface_estimate = ESTIMATED_RAYS_PER_SURFACE_CELL *
	    static_cast<long double>(surface_area) /
	    static_cast<long double>(target_cell_size * target_cell_size);
	estimated_contour_rays =
	    std::max(estimated_contour_rays, surface_estimate);
    }
    budget.estimated = bounded_size(
	static_cast<long double>(characterization_rays) +
	estimated_contour_rays);

    long double grid_lines = 3.0L *
	static_cast<long double>(2 * finest_resolution + 1) *
	static_cast<long double>(2 * finest_resolution + 1);
    budget.grid_limit = bounded_size(
	static_cast<long double>(characterization_rays) + grid_lines);

    ssize_t available_memory = bu_mem(BU_MEM_AVAIL, NULL);
    if (available_memory >= 0) {
	size_t available = static_cast<size_t>(available_memory);
	size_t usable = available > params.minimum_free_mem ?
	    available - params.minimum_free_mem : 0;
	budget.memory_limit = std::max<size_t>(1,
		usable / ESTIMATED_BYTES_PER_CONTOUR_RAY);
    }

    budget.effective = std::min(budget.grid_limit, budget.memory_limit);
    if (params.max_rays)
	budget.effective = std::min(budget.effective, params.max_rays);
    return budget;
}


static bool
valid_params(const analyze_mdc_params &params)
{
    return std::isfinite(params.feature_size) && params.feature_size >= 0.0 &&
	params.min_depth >= 1 && params.max_time >= 0 &&
	params.max_depth >= params.min_depth &&
	params.max_depth <= ANALYZE_MDC_MAX_DEPTH;
}

static void
copy_mdc_mesh_output(int **faces, size_t *num_faces, point_t **vertices,
	size_t *num_vertices, const std::vector<Vec3> &mesh_vertices,
	const std::vector<std::array<int, 3>> &mesh_faces)
{
    *vertices = static_cast<point_t *>(bu_calloc(
	    mesh_vertices.size(), sizeof(point_t), "MDC vertices"));
    *faces = static_cast<int *>(bu_calloc(
	    3 * mesh_faces.size(), sizeof(int), "MDC faces"));
    for (size_t i = 0; i < mesh_vertices.size(); i++) {
	for (size_t axis = 0; axis < 3; axis++)
	    (*vertices)[i][axis] = mesh_vertices[i][axis];
    }
    for (size_t i = 0; i < mesh_faces.size(); i++) {
	for (size_t corner = 0; corner < 3; corner++)
	    (*faces)[3 * i + corner] = mesh_faces[i][corner];
    }
    *num_vertices = mesh_vertices.size();
    *num_faces = mesh_faces.size();
}

} /* namespace */


extern "C" enum analyze_mdc_status
analyze_mdc(int **faces, size_t *num_faces, point_t **vertices,
	size_t *num_vertices, const char *object, struct db_i *dbip,
	const struct analyze_mdc_params *parameters)
{
    if (faces)
	*faces = NULL;
    if (num_faces)
	*num_faces = 0;
    if (vertices)
	*vertices = NULL;
    if (num_vertices)
	*num_vertices = 0;

    if (!faces || !num_faces || !vertices || !num_vertices || !object ||
	    !object[0] || !dbip)
	return ANALYZE_MDC_INVALID_INPUT;

    const analyze_mdc_params defaults = ANALYZE_MDC_PARAMS_DEFAULT;
    analyze_mdc_params params = parameters ? *parameters : defaults;
    if (!valid_params(params))
	return ANALYZE_MDC_INVALID_INPUT;

    struct rt_i *rtip = rt_i_create(dbip);
    if (!rtip)
	return ANALYZE_MDC_PREP_FAILED;
    if (rt_gettree(rtip, object) < 0) {
	rt_i_destroy(rtip);
	return ANALYZE_MDC_PREP_FAILED;
    }
    rt_prep_parallel(rtip, 1);
    if (!rtip->stats.nsolids || !rtip->stats.nregions ||
	    !finite_bounds(rtip->mdl_min, rtip->mdl_max)) {
	rt_i_destroy(rtip);
	return ANALYZE_MDC_PREP_FAILED;
    }

    point_t root_min;
    double extent = 0.0;
    for (size_t i = 0; i < 3; i++)
	extent = std::max(extent, rtip->mdl_max[i] - rtip->mdl_min[i]);
    double root_size = extent * (1.0 + 2.0 * ROOT_PADDING_FRACTION);
    if (!std::isfinite(root_size) || root_size <= 0.0) {
	rt_i_destroy(rtip);
	return ANALYZE_MDC_PREP_FAILED;
    }
    const double finest_cell_size =
	root_size / static_cast<double>(1 << params.max_depth);
    for (size_t i = 0; i < 3; i++) {
	double center = rtip->mdl_min[i] +
	    0.5 * (rtip->mdl_max[i] - rtip->mdl_min[i]);
	root_min[i] = center - 0.5 * root_size +
	    GRID_PHASE_OFFSETS[i] * finest_cell_size;
    }

    int initial_depth = target_depth(rtip->mdl_min, rtip->mdl_max, params);

    const size_t requested_ray_ceiling = params.max_rays;
    ContourControl control = {params, bu_gettime()};
    double sampled_surface_area = 0.0;
    size_t characterization_rays = CHARACTERIZATION_MAX_RAYS;
    if (requested_ray_ceiling)
	characterization_rays = std::min(characterization_rays,
		requested_ray_ceiling / CHARACTERIZATION_RAY_DIVISOR);
    int64_t crofton_us = 0;
    if (characterization_rays >= CHARACTERIZATION_MIN_RAYS) {
	struct rt_crofton_params crofton_params = {};
	crofton_params.n_rays = characterization_rays;
	if (params.max_time > 0)
	    crofton_params.time_ms = std::min(
		    CHARACTERIZATION_MAX_TIME_MS,
		    1000.0 * params.max_time *
		    CHARACTERIZATION_TIME_FRACTION);
	struct rt_crofton_result samples = RT_CROFTON_RESULT_INIT;
	const int64_t crofton_start = bu_gettime();
	int sample_status = rt_crofton_collect(&samples, rtip,
		&crofton_params, 0, rtip->mdl_min, rtip->mdl_max);
	crofton_us = bu_gettime() - crofton_start;
	control.ray_count += samples.ray_count;
	characterization_rays = samples.ray_count;
	if (sample_status > 0)
	    sampled_surface_area = samples.surface_area;
	rt_crofton_result_free(&samples);
    } else {
	characterization_rays = 0;
    }

    /* When a wall-clock time limit is active and the caller did not pin an
     * explicit feature_size, scale initial_depth (and local refinement cap)
     * to the single-threaded ray rate measured during Crofton characterization
     * so slow primitives (e.g. NURBS B-Reps) produce a bounded coarse mesh
     * instead of timing out in depth-6 surface discovery. */
    if (params.max_time > 0 && params.feature_size <= 0.0 &&
	    characterization_rays >= CHARACTERIZATION_MIN_RAYS &&
	    crofton_us > 0) {
	const double crofton_sec = static_cast<double>(crofton_us) / 1000000.0;
	const size_t cpus = std::max<size_t>(1, bu_avail_cpus());
	const double single_thread_rate =
	    (static_cast<double>(characterization_rays) / crofton_sec) /
	    static_cast<double>(cpus);
	const double elapsed_sec =
	    static_cast<double>(bu_gettime() - control.start_time) / 1000000.0;
	const double remaining_sec =
	    std::max(0.0, static_cast<double>(params.max_time) - elapsed_sec);
	const double time_ray_budget = remaining_sec * single_thread_rate;
	const int orig_initial_depth = initial_depth;
	while (initial_depth > params.min_depth) {
	    const double init_res = static_cast<double>(1 << initial_depth);
	    const double init_rays = 3.0 * (2.0 * init_res + 1.0) * (2.0 * init_res + 1.0);
	    if (init_rays <= time_ray_budget * 0.6)
		break;
	    initial_depth--;
	}
	if (initial_depth < orig_initial_depth) {
	    const int capped_max = std::min(params.max_depth,
		std::max(initial_depth, params.min_depth) + 1);
	    if (params.verbosity)
		bu_log("MDC: time-bounded depth adjustment for %s (rate=%.1f rays/s, budget=%.0f rays): depth %d..%d -> %d..%d\n",
		    object, single_thread_rate, time_ray_budget,
		    orig_initial_depth, params.max_depth,
		    initial_depth, capped_max);
	    params.max_depth = capped_max;
	}
    }

    AutomaticRayBudget ray_budget = automatic_ray_budget(params, root_size,
	    initial_depth, sampled_surface_area, characterization_rays);
    params.max_rays = ray_budget.effective;
    if (params.verbosity) {
	bu_log("MDC: Crofton characterization used %zu rays; estimated "
		"surface area %.6g mm^2\n", characterization_rays,
		sampled_surface_area);
	bu_log("MDC: ray budget %zu (geometry estimate %zu, grid bound %zu, "
		"memory bound %zu%s)\n", ray_budget.effective,
		ray_budget.estimated, ray_budget.grid_limit,
		ray_budget.memory_limit,
		requested_ray_ceiling ? ", user ceiling applied" : "");
    }

    struct resource resource = RT_RESOURCE_INIT_ZERO;
    rt_init_resource(&resource, 0, rtip);
    enum analyze_mdc_status status = ANALYZE_MDC_NO_SURFACE;
    try {
	if (params.verbosity)
	    bu_log("MDC: adaptive contour for %s starts at depth %d and "
		    "refines locally through depth %d\n", object,
		    initial_depth, params.max_depth);

	std::vector<Vec3> mesh_vertices;
	std::vector<std::array<int, 3>> mesh_faces;
	RtLineSampler sampler(rtip, resource);
	ContourGrid grid(sampler, root_min, root_size, initial_depth,
		params.max_depth, control, /*allow_finest_fallback=*/true);
	status = grid.build(mesh_vertices, mesh_faces);
	if (status == ANALYZE_MDC_OK)
	    copy_mdc_mesh_output(faces, num_faces, vertices, num_vertices,
		    mesh_vertices, mesh_faces);
    } catch (const std::bad_alloc &) {
	status = ANALYZE_MDC_MEMORY_LIMIT;
    }

    rt_clean_resource_basic(rtip, &resource);
    BU_PTBL_SET(&rtip->rti_resources, 0, NULL);
    rt_i_destroy(rtip);
    return status;
}


extern "C" enum analyze_mdc_status
analyze_mdc_mesh(int **faces, size_t *num_faces, point_t **vertices,
	size_t *num_vertices, const int *in_faces, size_t in_num_faces,
	const point_t *in_vertices, size_t in_num_vertices,
	const struct analyze_mdc_params *parameters)
{
    if (faces)
	*faces = NULL;
    if (num_faces)
	*num_faces = 0;
    if (vertices)
	*vertices = NULL;
    if (num_vertices)
	*num_vertices = 0;

    if (!faces || !num_faces || !vertices || !num_vertices || !in_faces ||
	    !in_vertices || !in_num_faces || !in_num_vertices)
	return ANALYZE_MDC_INVALID_INPUT;

    const analyze_mdc_params defaults = ANALYZE_MDC_PARAMS_DEFAULT;
    analyze_mdc_params params = parameters ? *parameters : defaults;
    if (!valid_params(params))
	return ANALYZE_MDC_INVALID_INPUT;

    point_t bmin = {INFINITY, INFINITY, INFINITY};
    point_t bmax = {-INFINITY, -INFINITY, -INFINITY};
    for (size_t i = 0; i < in_num_vertices; i++) {
	VMIN(bmin, in_vertices[i]);
	VMAX(bmax, in_vertices[i]);
    }
    if (!finite_bounds(bmin, bmax))
	return ANALYZE_MDC_INVALID_INPUT;

    /* For high-aspect-ratio shapes without an explicit feature_size, transform
     * into a right-handed PCA frame with capped anisotropic scaling so octree
     * cells resolve thin cross-sections without needing extreme depth along the
     * long axis. */
    bool aniso = false;
    Vec3 pca_center;
    Vec3 pca_axes[3] = {{{1.0, 0.0, 0.0}}, {{0.0, 1.0, 0.0}}, {{0.0, 0.0, 1.0}}};
    double pca_scale[3] = {1.0, 1.0, 1.0};
    std::vector<std::array<fastf_t, 3>> scaled_in_verts;
    const point_t *active_verts = in_vertices;

    if (params.feature_size <= 0.0 && in_num_vertices >= 4) {
	point_t c;
	vect_t ax0, ax1, ax2;
	if (bg_pca(&c, &ax0, &ax1, &ax2, in_num_vertices, in_vertices) == BRLCAD_OK) {
	    pca_center = {{c[0], c[1], c[2]}};
	    pca_axes[0] = {{ax0[0], ax0[1], ax0[2]}};
	    pca_axes[1] = {{ax1[0], ax1[1], ax1[2]}};
	    pca_axes[2] = {{ax2[0], ax2[1], ax2[2]}};
	    if (dot(cross_product(pca_axes[0], pca_axes[1]), pca_axes[2]) < 0.0)
		pca_axes[2] = pca_axes[2] * -1.0;

	    double emin[3] = {INFINITY, INFINITY, INFINITY};
	    double emax[3] = {-INFINITY, -INFINITY, -INFINITY};
	    for (size_t i = 0; i < in_num_vertices; i++) {
		Vec3 d = {{
		    in_vertices[i][0] - pca_center[0],
		    in_vertices[i][1] - pca_center[1],
		    in_vertices[i][2] - pca_center[2]
		}};
		for (int k = 0; k < 3; k++) {
		    const double p = dot(d, pca_axes[k]);
		    emin[k] = std::min(emin[k], p);
		    emax[k] = std::max(emax[k], p);
		}
	    }
	    double ext[3] = {emax[0] - emin[0], emax[1] - emin[1], emax[2] - emin[2]};
	    const double max_ext = std::max(ext[0], std::max(ext[1], ext[2]));
	    if (max_ext > SMALL_FASTF) {
		for (int k = 0; k < 3; k++) {
		    if (ext[k] > SMALL_FASTF && (max_ext / ext[k]) > 4.0) {
			pca_scale[k] = std::min(max_ext / ext[k], 16.0);
			aniso = true;
		    }
		}
	    }
	}
	if (aniso) {
	    scaled_in_verts.resize(in_num_vertices);
	    for (size_t i = 0; i < in_num_vertices; i++) {
		Vec3 d = {{
		    in_vertices[i][0] - pca_center[0],
		    in_vertices[i][1] - pca_center[1],
		    in_vertices[i][2] - pca_center[2]
		}};
		for (int k = 0; k < 3; k++)
		    scaled_in_verts[i][k] = dot(d, pca_axes[k]) * pca_scale[k];
	    }
	    active_verts = reinterpret_cast<const point_t *>(scaled_in_verts.data());
	    VSETALL(bmin, INFINITY);
	    VSETALL(bmax, -INFINITY);
	    for (size_t i = 0; i < in_num_vertices; i++) {
		VMIN(bmin, active_verts[i]);
		VMAX(bmax, active_verts[i]);
	    }
	}
    }

    double extent = 0.0;
    for (size_t i = 0; i < 3; i++)
	extent = std::max(extent, bmax[i] - bmin[i]);
    const double root_size = extent * (1.0 + 2.0 * ROOT_PADDING_FRACTION);
    if (!std::isfinite(root_size) || root_size <= 0.0)
	return ANALYZE_MDC_INVALID_INPUT;

    const double finest_cell_size =
	root_size / static_cast<double>(1 << params.max_depth);
    point_t root_min;
    for (size_t i = 0; i < 3; i++) {
	const double center = bmin[i] + 0.5 * (bmax[i] - bmin[i]);
	root_min[i] = center - 0.5 * root_size +
	    GRID_PHASE_OFFSETS[i] * finest_cell_size;
    }

    const int initial_depth = target_depth(bmin, bmax, params);
    const double surface_area = bg_trimesh_area(in_faces, in_num_faces,
	    active_verts, in_num_vertices);
    AutomaticRayBudget ray_budget = automatic_ray_budget(params, root_size,
	    initial_depth, surface_area, 0);
    params.max_rays = ray_budget.effective;

    ContourControl control = {params, bu_gettime()};
    enum analyze_mdc_status status = ANALYZE_MDC_NO_SURFACE;
    try {
	MeshLineSampler sampler(in_faces, in_num_faces, active_verts,
		in_num_vertices, std::max(SMALL_FASTF, extent * 1.0e-9));
	if (!sampler.triangle_count())
	    return ANALYZE_MDC_NO_SURFACE;

	std::vector<Vec3> mesh_vertices;
	std::vector<std::array<int, 3>> mesh_faces;
	ContourGrid grid(sampler, root_min, root_size, initial_depth,
		params.max_depth, control, /*allow_finest_fallback=*/true);
	status = grid.build(mesh_vertices, mesh_faces);
	if (params.verbosity)
	    bu_log("MDC-mesh: status=%d rays=%zu gwn_fallback_rays=%zu "
		    "verts=%zu faces=%zu\n", static_cast<int>(status),
		    control.ray_count, sampler.gwn_fallback_rays(),
		    mesh_vertices.size(), mesh_faces.size());
	if (status == ANALYZE_MDC_OK) {
	    if (aniso) {
		for (Vec3 &v : mesh_vertices) {
		    const double p0 = v[0] / pca_scale[0];
		    const double p1 = v[1] / pca_scale[1];
		    const double p2 = v[2] / pca_scale[2];
		    v = pca_center + pca_axes[0] * p0 + pca_axes[1] * p1 +
			pca_axes[2] * p2;
		}
	    }
	    copy_mdc_mesh_output(faces, num_faces, vertices, num_vertices,
		    mesh_vertices, mesh_faces);
	}
    } catch (const std::bad_alloc &) {
	status = ANALYZE_MDC_MEMORY_LIMIT;
    }
    return status;
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * c-basic-offset: 4
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
