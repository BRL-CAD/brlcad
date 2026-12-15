/*                    I N T E R I O R . C P P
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
/** @file interior.cpp
 *
 * Construction of the empty space that surrounds a seed point inside
 * evaluated geometry.
 *
 * Axis-aligned rays sample the object onto a padded grid of cubic cells,
 * and every cell in which a ray finds material is solid.  A Euclidean
 * distance transform gives each empty cell its clearance from the solid
 * cells.
 *
 * The interior grows from the seed in two stages.  Its core is the empty
 * space joined to the seed that is wider than the gap closure and
 * enclosed: from each of its cells, few enough of the rays cast in every
 * direction escape the object.  About half of them escape in the plane of
 * a window, so the core stops short of windows and other wide openings.
 * A marker-controlled watershed over the clearance field then divides the
 * remaining empty cells between the core and the exterior, which starts
 * from the padded grid boundary, always extending whichever basin borders
 * the widest unclaimed space.  Because wide spaces flood before narrow
 * ones, the basins meet at the narrowest cross-section of each opening
 * between them, which caps windows, holes, and seams there.  Space wider
 * than the gap closure that the interior can reach only through a narrower
 * gap joins the exterior, which closes such gaps.
 *
 * Thin parts can cross a cell between its first sample rays, so the cells
 * the mesh can reach that border sampled material are probed again with
 * denser rays.  After trimming the few cells whose corners would pinch it,
 * the boundary of the interior cells is a closed, consistently oriented
 * 2-manifold.  It is inset from solid cells by half the denser ray spacing,
 * covering any sliver of material the denser rays could still miss, and
 * Taubin smoothing relaxes its stair steps while rejecting any vertex move
 * that would bring a triangle closer to a solid cell than that.
 */

#include "common.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <unordered_map>
#include <utility>
#include <vector>

#include "bu/datetime.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/parallel.h"
#include "bu/str.h"
#include "bg/trimesh.h"
#include "raytrace.h"

#include "analyze/interior.h"


/* Unity builds share one anonymous namespace among libanalyze's sources,
 * so these internals take a namespace of their own within it. */
namespace {
namespace interior {

/* Empty cells between the object's bounds and the grid boundary.  The
 * outermost layer stops the flood so neighbor lookups need no range checks,
 * and the next layer seeds the exterior basin on every side. */
constexpr size_t GRID_PADDING = 2;

/* The grid never shrinks below one cell of object between its padding. */
constexpr size_t MIN_CELLS_PER_AXIS = 2 * GRID_PADDING + 2;
constexpr size_t MIN_GRID_CELLS =
    MIN_CELLS_PER_AXIS * MIN_CELLS_PER_AXIS * MIN_CELLS_PER_AXIS;

/* Flood queues index cells with 32-bit integers. */
constexpr size_t MAX_GRID_CELLS = std::numeric_limits<uint32_t>::max();

/* Smallest factor by which automatic sizing enlarges cells per attempt, so
 * sizing always progresses even when padding dominates the cell count. */
constexpr double MIN_CELL_GROWTH = 1.001;

/* Irrational sub-cell offsets of the grid origin keep axis-aligned CAD
 * faces from coinciding with sampling rays and cell boundaries. */
constexpr double GRID_PHASE[3] = {
    0.381966011250105, 0.763932022500210, 0.141592653589793
};

/* Openings narrower than this many cells are indistinguishable from the
 * leaks that sampling leaves where thin walls meet, so they always close. */
constexpr double MIN_GAP_CELLS = 2.0;

/* A seed whose cell holds material but whose point is empty lies within a
 * cell of a surface; the nearest empty cell this close stands in for it. */
constexpr int SEED_SEARCH_RADIUS = 2;

/* A seed in space too narrow or open for the core, such as beside a wall
 * or near a window, starts the core from the nearest suitable cell this
 * many cells away or closer. */
constexpr size_t CORE_SEARCH_RADIUS = 4;

/* Directions sampled from a point to estimate the fraction of rays that
 * escape the object, enough to resolve the escape limit to a few percent. */
constexpr size_t ENCLOSURE_RAYS = 64;

/* Half of the rays from a point in the plane of an opening escape, and
 * more than half beyond its outer face, which is not interior space. */
constexpr double OPEN_ESCAPE_FRACTION = 0.5;

/* Cells beside the interior's boundary and sampled material are probed
 * again with this many times as many rays per cell edge, catching thin
 * parts whose edges cross a cell between its first sample rays. */
constexpr int RESAMPLE_FACTOR = 2;

/* Stand-in for an infinite squared distance in the distance transform:
 * finite so parabola intersections stay defined, and far above any
 * squared distance a grid holds. */
constexpr float FAR_SQUARED_DISTANCE = 1.0e20f;

/* Flood levels quantize clearance to quarter cells, fine enough to order
 * openings that differ in width by less than a cell. */
constexpr double LEVELS_PER_CELL = 4.0;
constexpr uint16_t MARKER_LEVEL = std::numeric_limits<uint16_t>::max();
constexpr uint16_t MAX_CLEARANCE_LEVEL = MARKER_LEVEL - 1;

/* Taubin lambda|mu smoothing factors (Taubin, "A Signal Processing Approach
 * to Fair Surface Design", SIGGRAPH 1995): the negative mu step undoes the
 * shrinkage of the positive lambda step. */
constexpr double SMOOTHING_LAMBDA = 0.5;
constexpr double SMOOTHING_MU = -0.53;

/* Smoothed vertices stay within this many cells of their grid corner on
 * every axis.  Keeping each vertex in its own corner's box keeps vertices
 * distinct and stops nearby sheets of the surface from crossing. */
constexpr double MAX_SMOOTHING_DISPLACEMENT = 0.45;

/* Fraction of a cell by which the clearance around solid cells shrinks for
 * the overlap test, so triangles exactly at that clearance, as the inset
 * boundary is, do not count as touching it. */
constexpr double CONTACT_TOLERANCE = 1.0e-6;

/* A smoothing move may not turn a triangle more than about 84 degrees from
 * its original orientation, or shrink it below 1% of its original area,
 * which rules out folds and slivers. */
constexpr double MIN_NORMAL_ALIGNMENT = 0.1;
constexpr double MIN_AREA_FRACTION = 0.01;

enum CellState : uint8_t {
    CELL_EMPTY = 0,	/* empty space not yet flooded */
    CELL_SOLID,		/* material found by sampling */
    CELL_BOUNDARY,	/* outermost layer, never flooded */
    CELL_INTERIOR,	/* flooded from the seed */
    CELL_EXTERIOR,	/* flooded from the grid boundary */
    CELL_TRIMMED	/* interior cell removed to keep the boundary manifold */
};

typedef std::array<double, 3> Vec3;

static Vec3
sub(const Vec3 &a, const Vec3 &b)
{
    return {{a[0] - b[0], a[1] - b[1], a[2] - b[2]}};
}

static double
dot(const Vec3 &a, const Vec3 &b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static Vec3
cross(const Vec3 &a, const Vec3 &b)
{
    return {{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
	    a[0] * b[1] - a[1] * b[0]}};
}

static double
length(const Vec3 &a)
{
    return std::sqrt(dot(a, a));
}


struct Grid {
    std::array<size_t, 3> n = {{0, 0, 0}};
    Vec3 origin = {{0.0, 0.0, 0.0}};	/* minimum corner of cell (0, 0, 0) */
    double h = 0.0;			/* cell edge length */

    size_t count() const { return n[0] * n[1] * n[2]; }

    size_t stride(size_t axis) const
    {
	return axis == 0 ? 1 : (axis == 1 ? n[0] : n[0] * n[1]);
    }

    size_t index(const std::array<size_t, 3> &c) const
    {
	return c[0] + n[0] * (c[1] + n[1] * c[2]);
    }

    std::array<size_t, 3> coordinates(size_t cell) const
    {
	return {{cell % n[0], (cell / n[0]) % n[1], cell / (n[0] * n[1])}};
    }

    Vec3 corner(const std::array<size_t, 3> &c) const
    {
	return {{origin[0] + double(c[0]) * h, origin[1] + double(c[1]) * h,
		origin[2] + double(c[2]) * h}};
    }

    Vec3 center(size_t cell) const
    {
	std::array<size_t, 3> c = coordinates(cell);
	Vec3 p = corner(c);
	for (size_t axis = 0; axis < 3; axis++)
	    p[axis] += 0.5 * h;
	return p;
    }

    /* Lines of cells parallel to axis, enumerated over the plane normal to
     * axis: line_start() gives the first cell of each. */
    size_t lines(size_t axis) const { return count() / n[axis]; }

    size_t line_start(size_t axis, size_t line) const
    {
	size_t u = (axis + 1) % 3;
	size_t v = (axis + 2) % 3;
	return (line % n[u]) * stride(u) + (line / n[u]) * stride(v);
    }
};


/* Run fn(item, slot) for every item in [0, count) on up to `workers`
 * bu_parallel threads.  Each thread claims a distinct slot in [0, workers)
 * for per-thread state, then claims items until none remain. */
template <typename Function>
void
parallel_for(size_t workers, size_t count, const Function &fn)
{
    struct Dispatch {
	const Function *fn;
	size_t count;
	std::atomic<size_t> next_slot;
	std::atomic<size_t> next_item;
    };
    Dispatch dispatch;
    dispatch.fn = &fn;
    dispatch.count = count;
    dispatch.next_slot = 0;
    dispatch.next_item = 0;

    auto worker = [](int UNUSED(cpu), void *data) {
	Dispatch *d = static_cast<Dispatch *>(data);
	size_t slot = d->next_slot.fetch_add(1);
	for (size_t item = d->next_item.fetch_add(1); item < d->count;
		item = d->next_item.fetch_add(1))
	    (*d->fn)(item, slot);
    };
    bu_parallel(worker, workers, &dispatch);
}


/* Owns a prepared raytrace instance and one librt resource per worker. */
class Raytrace {
public:
    explicit Raytrace(struct db_i *dbip) : m_rtip(rt_i_create(dbip)) {}

    ~Raytrace()
    {
	/* rt_i_destroy() cleans every resource still registered with the
	 * instance, so release ours and clear their slots first. */
	for (size_t i = 0; i < m_resources.size(); i++) {
	    rt_clean_resource_basic(m_rtip, &m_resources[i]);
	    BU_PTBL_SET(&m_rtip->rti_resources, i, NULL);
	}
	if (m_rtip)
	    rt_i_destroy(m_rtip);
    }

    Raytrace(const Raytrace &) = delete;
    Raytrace &operator=(const Raytrace &) = delete;

    bool prepare(const char *object, int use_air, size_t workers)
    {
	if (!m_rtip)
	    return false;
	m_rtip->useair = use_air;
	if (rt_gettree(m_rtip, object) < 0)
	    return false;
	rt_prep_parallel(m_rtip, int(workers));
	if (!m_rtip->stats.nsolids || !m_rtip->stats.nregions)
	    return false;
	for (size_t axis = 0; axis < 3; axis++) {
	    if (!std::isfinite(m_rtip->mdl_min[axis]) ||
		    !std::isfinite(m_rtip->mdl_max[axis]) ||
		    m_rtip->mdl_max[axis] < m_rtip->mdl_min[axis])
		return false;
	}

	/* Resources hold list heads that point into themselves, so the
	 * vector is sized once and never reallocated. */
	m_resources.resize(workers);
	for (size_t i = 0; i < workers; i++)
	    rt_init_resource(&m_resources[i], int(i), m_rtip);
	return true;
    }

    struct rt_i *rtip() const { return m_rtip; }
    size_t workers() const { return m_resources.size(); }

    /* Application template for shooting from worker `slot`. */
    struct application ray_application(size_t slot,
	    int (*hit)(struct application *, struct partition *, struct seg *),
	    void *data)
    {
	struct application ap;
	RT_APPLICATION_INIT(&ap);
	ap.a_rt_i = m_rtip;
	ap.a_hit = hit;
	ap.a_miss = ignore_miss;
	ap.a_overlap = rt_defoverlap;
	ap.a_logoverlap = rt_silent_logoverlap;
	ap.a_onehit = 0;
	ap.a_resource = &m_resources[slot];
	ap.a_uptr = data;
	return ap;
    }

private:
    static int ignore_miss(struct application *UNUSED(ap)) { return 0; }

    struct rt_i *m_rtip;
    std::vector<struct resource> m_resources;
};


/* Offset across a cell face of the index'th of count rays spread evenly
 * over it in one direction. */
static double
ray_offset(int index, int count, double h)
{
    return (index + 0.5) / count * h;
}


/* One line of cells receiving the solid spans of the rays shot along it. */
struct LineTrace {
    const Grid *grid;
    uint8_t *cells;
    size_t axis;
    size_t start;
};

static int
mark_solid(struct application *ap, struct partition *head,
	struct seg *UNUSED(segs))
{
    const LineTrace *trace = static_cast<const LineTrace *>(ap->a_uptr);
    const Grid &grid = *trace->grid;
    const size_t axis = trace->axis;
    const double cells_on_line = double(grid.n[axis]);
    const size_t stride = grid.stride(axis);

    for (struct partition *pp = head->pt_forw; pp != head; pp = pp->pt_forw) {
	/* Rays run along +axis, so hit distances offset the start. */
	double in = (ap->a_ray.r_pt[axis] + pp->pt_inhit->hit_dist -
		grid.origin[axis]) / grid.h;
	double out = (ap->a_ray.r_pt[axis] + pp->pt_outhit->hit_dist -
		grid.origin[axis]) / grid.h;
	if (!(in <= out) || out < 0.0 || in >= cells_on_line)
	    continue;
	size_t first = size_t(std::max(0.0, std::floor(in)));
	size_t last = size_t(std::min(cells_on_line - 1.0, std::floor(out)));
	for (size_t i = first; i <= last; i++)
	    trace->cells[trace->start + i * stride] = CELL_SOLID;
    }
    return 1;
}

/* Mark every cell in which any of samples^2 rays per cell line along each
 * axis finds material. */
static void
sample_solids(Raytrace &rt, const Grid &grid, int samples,
	std::vector<uint8_t> &cells)
{
    for (size_t axis = 0; axis < 3; axis++) {
	const size_t u = (axis + 1) % 3;
	const size_t v = (axis + 2) % 3;
	parallel_for(rt.workers(), grid.lines(axis),
		[&](size_t line, size_t slot) {
	    LineTrace trace = {&grid, cells.data(), axis,
		grid.line_start(axis, line)};
	    struct application ap = rt.ray_application(slot, mark_solid, &trace);
	    const double line_u = double(line % grid.n[u]);
	    const double line_v = double(line / grid.n[u]);
	    for (int su = 0; su < samples; su++) {
		for (int sv = 0; sv < samples; sv++) {
		    VSETALL(ap.a_ray.r_dir, 0.0);
		    ap.a_ray.r_dir[axis] = 1.0;
		    ap.a_ray.r_pt[axis] = grid.origin[axis] - grid.h;
		    ap.a_ray.r_pt[u] = grid.origin[u] + line_u * grid.h +
			ray_offset(su, samples, grid.h);
		    ap.a_ray.r_pt[v] = grid.origin[v] + line_v * grid.h +
			ray_offset(sv, samples, grid.h);
		    rt_shootray(&ap);
		}
	    }
	});
    }
}


/* Whether a short ray finds material within the cell it starts on. */
struct CellRay {
    double length;
    bool found;
};

static int
note_material_within(struct application *ap, struct partition *head,
	struct seg *UNUSED(segs))
{
    CellRay *ray = static_cast<CellRay *>(ap->a_uptr);
    for (struct partition *pp = head->pt_forw; pp != head; pp = pp->pt_forw) {
	if (pp->pt_outhit->hit_dist > 0.0 &&
		pp->pt_inhit->hit_dist < ray->length) {
	    ray->found = true;
	    break;
	}
    }
    return 1;
}

/* Whether rays across a cell, density per cell edge along each axis, find
 * material within it. */
static bool
cell_holds_material(Raytrace &rt, const Grid &grid, size_t cell, int density,
	size_t slot)
{
    const Vec3 low = grid.corner(grid.coordinates(cell));
    CellRay ray = {grid.h, false};
    struct application ap = rt.ray_application(slot, note_material_within,
	    &ray);
    ap.a_onehit = 1;
    for (size_t axis = 0; axis < 3; axis++) {
	const size_t u = (axis + 1) % 3;
	const size_t v = (axis + 2) % 3;
	for (int su = 0; su < density; su++) {
	    for (int sv = 0; sv < density; sv++) {
		VMOVE(ap.a_ray.r_pt, low);
		ap.a_ray.r_pt[u] += ray_offset(su, density, grid.h);
		ap.a_ray.r_pt[v] += ray_offset(sv, density, grid.h);
		VSETALL(ap.a_ray.r_dir, 0.0);
		ap.a_ray.r_dir[axis] = 1.0;
		rt_shootray(&ap);
		if (ray.found)
		    return true;
	    }
	}
    }
    return false;
}


/* Material along one ray, as distances from the ray start. */
struct Span {
    double in;
    double out;
    const char *region;
};

static int
record_spans(struct application *ap, struct partition *head,
	struct seg *UNUSED(segs))
{
    std::vector<Span> *spans = static_cast<std::vector<Span> *>(ap->a_uptr);
    for (struct partition *pp = head->pt_forw; pp != head; pp = pp->pt_forw)
	spans->push_back({pp->pt_inhit->hit_dist, pp->pt_outhit->hit_dist,
		pp->pt_regionp->reg_name});
    return 1;
}

static std::vector<Span>
trace_spans(Raytrace &rt, const Vec3 &start, const Vec3 &direction)
{
    std::vector<Span> spans;
    struct application ap = rt.ray_application(0, record_spans, &spans);
    VMOVE(ap.a_ray.r_pt, start);
    VMOVE(ap.a_ray.r_dir, direction);
    rt_shootray(&ap);
    return spans;
}

/* Name of the region whose material contains point, or NULL. */
static const char *
region_containing(Raytrace &rt, const Grid &grid, const Vec3 &point)
{
    Vec3 start = point;
    start[X] = grid.origin[X] - grid.h;
    const Vec3 along_x = {{1.0, 0.0, 0.0}};
    const double depth = point[X] - start[X];
    for (const Span &span : trace_spans(rt, start, along_x)) {
	if (span.in <= depth && depth <= span.out)
	    return span.region;
    }
    return NULL;
}

/* Whether the segment between two empty points crosses no material. */
static bool
segment_is_clear(Raytrace &rt, const Vec3 &from, const Vec3 &to)
{
    Vec3 direction = sub(to, from);
    const double distance = length(direction);
    if (distance <= 0.0)
	return true;
    for (size_t axis = 0; axis < 3; axis++)
	direction[axis] /= distance;
    for (const Span &span : trace_spans(rt, from, direction)) {
	if (span.out > 0.0 && span.in < distance)
	    return false;
    }
    return true;
}

/* Estimates of how enclosed points are: the fraction of rays cast from a
 * point, in nearly uniform directions, that find no material and so escape
 * the object. */
class EnclosureProbe {
public:
    explicit EnclosureProbe(Raytrace &rt) : m_rt(rt)
    {
	/* Fibonacci sphere directions (Gonzalez, "Measurement of Areas on a
	 * Sphere Using Fibonacci and Latitude-Longitude Lattices", 2010). */
	const double golden_angle = M_PI * (3.0 - std::sqrt(5.0));
	for (size_t i = 0; i < ENCLOSURE_RAYS; i++) {
	    const double z = 1.0 - (2.0 * double(i) + 1.0) /
		double(ENCLOSURE_RAYS);
	    const double radius = std::sqrt(1.0 - z * z);
	    const double angle = golden_angle * double(i);
	    m_directions[i] = {{radius * std::cos(angle),
		radius * std::sin(angle), z}};
	}
    }

    /* Whether no more than max_escape of the rays from point escape,
     * shooting only until the remaining rays cannot change the answer. */
    bool enclosed(const Vec3 &point, double max_escape, size_t slot) const
    {
	const size_t max_escapes = size_t(max_escape * double(ENCLOSURE_RAYS));
	size_t escapes = 0;
	for (size_t i = 0; i < ENCLOSURE_RAYS; i++) {
	    escapes += escapes_along(point, m_directions[i], slot);
	    if (escapes > max_escapes)
		return false;
	    if (escapes + (ENCLOSURE_RAYS - 1 - i) <= max_escapes)
		return true;
	}
	return true;
    }

    double escape_fraction(const Vec3 &point, size_t slot) const
    {
	size_t escapes = 0;
	for (const Vec3 &direction : m_directions)
	    escapes += escapes_along(point, direction, slot);
	return double(escapes) / double(ENCLOSURE_RAYS);
    }

private:
    static int note_material(struct application *ap, struct partition *head,
	    struct seg *UNUSED(segs))
    {
	bool *blocked = static_cast<bool *>(ap->a_uptr);
	for (struct partition *pp = head->pt_forw; pp != head;
		pp = pp->pt_forw) {
	    if (pp->pt_outhit->hit_dist > 0.0) {
		*blocked = true;
		break;
	    }
	}
	return 1;
    }

    bool escapes_along(const Vec3 &point, const Vec3 &direction,
	    size_t slot) const
    {
	bool blocked = false;
	struct application ap = m_rt.ray_application(slot, note_material,
		&blocked);
	ap.a_onehit = 1;
	VMOVE(ap.a_ray.r_pt, point);
	VMOVE(ap.a_ray.r_dir, direction);
	rt_shootray(&ap);
	return !blocked;
    }

    Raytrace &m_rt;
    std::array<Vec3, ENCLOSURE_RAYS> m_directions;
};


/* Empty cell standing in for an empty seed point: its own cell, or else
 * the nearest empty cell reachable from it without crossing material. */
static bool
seed_cell(Raytrace &rt, const Grid &grid, const std::vector<uint8_t> &cells,
	const Vec3 &seed, size_t &cell)
{
    std::array<long, 3> base;
    for (size_t axis = 0; axis < 3; axis++)
	base[axis] = long(std::floor((seed[axis] - grid.origin[axis]) / grid.h));

    std::vector<std::pair<double, size_t>> candidates;
    for (int dz = -SEED_SEARCH_RADIUS; dz <= SEED_SEARCH_RADIUS; dz++) {
	for (int dy = -SEED_SEARCH_RADIUS; dy <= SEED_SEARCH_RADIUS; dy++) {
	    for (int dx = -SEED_SEARCH_RADIUS; dx <= SEED_SEARCH_RADIUS; dx++) {
		std::array<long, 3> c = {{base[0] + dx, base[1] + dy,
		    base[2] + dz}};
		/* The flood fences the padding off, so stay within it. */
		bool inside = true;
		for (size_t axis = 0; axis < 3; axis++)
		    inside = inside && c[axis] >= long(GRID_PADDING) &&
			size_t(c[axis]) < grid.n[axis] - GRID_PADDING;
		if (!inside)
		    continue;
		size_t candidate = grid.index({{size_t(c[0]), size_t(c[1]),
		    size_t(c[2])}});
		if (cells[candidate] != CELL_EMPTY)
		    continue;
		Vec3 offset = sub(grid.center(candidate), seed);
		candidates.push_back({dot(offset, offset), candidate});
	    }
	}
    }
    std::sort(candidates.begin(), candidates.end());

    for (const auto &candidate : candidates) {
	if (segment_is_clear(rt, seed, grid.center(candidate.second))) {
	    cell = candidate.second;
	    return true;
	}
    }
    return false;
}


/* Scratch storage for the squared distance transform of one line of cells,
 * the lower envelope of parabolas rooted at each sample (Felzenszwalb and
 * Huttenlocher, "Distance Transforms of Sampled Functions", Theory of
 * Computing 8, 2012). */
struct DistanceLine {
    std::vector<double> f;	/* input samples */
    std::vector<double> d;	/* output squared distances */
    std::vector<double> z;	/* envelope breakpoints */
    std::vector<long> v;	/* envelope parabola roots */

    explicit DistanceLine(size_t n) : f(n), d(n), z(n + 1), v(n) {}

    void transform(long n)
    {
	auto meet = [this](long q, long p) {
	    return ((f[q] + double(q) * double(q)) -
		    (f[p] + double(p) * double(p))) / (2.0 * double(q - p));
	};
	const double infinity = std::numeric_limits<double>::infinity();
	long k = 0;
	v[0] = 0;
	z[0] = -infinity;
	z[1] = infinity;
	for (long q = 1; q < n; q++) {
	    double s = meet(q, v[k]);
	    while (s <= z[k]) {
		k--;
		s = meet(q, v[k]);
	    }
	    k++;
	    v[k] = q;
	    z[k] = s;
	    z[k + 1] = infinity;
	}
	k = 0;
	for (long q = 0; q < n; q++) {
	    while (z[k + 1] < double(q))
		k++;
	    const double offset = double(q - v[k]);
	    d[q] = offset * offset + f[v[k]];
	}
    }
};

static uint16_t
clearance_level(float squared)
{
    const double level = std::sqrt(double(squared)) * LEVELS_PER_CELL;
    if (level >= double(MAX_CLEARANCE_LEVEL))
	return MAX_CLEARANCE_LEVEL;
    return uint16_t(level);
}

/* Each cell's clearance, the distance from its center to the nearest solid
 * cell center, as a flood level. */
static std::vector<uint16_t>
clearance_levels(const Grid &grid, const std::vector<uint8_t> &cells,
	size_t workers)
{
    std::vector<float> squared(cells.size());
    for (size_t i = 0; i < cells.size(); i++)
	squared[i] = cells[i] == CELL_SOLID ? 0.0f : FAR_SQUARED_DISTANCE;

    const size_t longest = *std::max_element(grid.n.begin(), grid.n.end());
    std::vector<DistanceLine> scratch(workers, DistanceLine(longest));
    for (size_t axis = 0; axis < 3; axis++) {
	const size_t n = grid.n[axis];
	const size_t stride = grid.stride(axis);
	parallel_for(workers, grid.lines(axis), [&](size_t line, size_t slot) {
	    DistanceLine &distances = scratch[slot];
	    const size_t start = grid.line_start(axis, line);
	    for (size_t i = 0; i < n; i++)
		distances.f[i] = squared[start + i * stride];
	    distances.transform(long(n));
	    for (size_t i = 0; i < n; i++)
		squared[start + i * stride] = float(distances.d[i]);
	});
    }

    std::vector<uint16_t> levels(cells.size());
    std::transform(squared.begin(), squared.end(), levels.begin(),
	    clearance_level);
    return levels;
}

/* Approximate width of an opening whose narrowest cross-section holds
 * cells with the given flood level, in cells: twice the clearance. */
static double
opening_cells(uint16_t level)
{
    return 2.0 * double(level) / LEVELS_PER_CELL;
}


/* Widest contact between the interior and exterior basins. */
struct Opening {
    bool found = false;
    uint16_t level = 0;
    size_t interior = 0;	/* cell on the interior side */
    size_t exterior = 0;	/* cell on the exterior side */
};

/* Face neighbor offsets of a cell. */
static std::array<ptrdiff_t, 6>
face_offsets(const Grid &grid)
{
    const ptrdiff_t rows = ptrdiff_t(grid.stride(1));
    const ptrdiff_t slices = ptrdiff_t(grid.stride(2));
    return {{1, -1, rows, -rows, slices, -slices}};
}

/* Fence the grid with boundary cells, and claim the empty cells just
 * inside the fence for the exterior, returning them. */
static std::vector<uint32_t>
fence_grid(const Grid &grid, std::vector<uint8_t> &cells)
{
    std::vector<uint32_t> exterior;
    for (size_t k = 0; k < grid.n[2]; k++) {
	for (size_t j = 0; j < grid.n[1]; j++) {
	    for (size_t i = 0; i < grid.n[0]; i++) {
		const size_t depth = std::min({i, j, k, grid.n[0] - 1 - i,
			grid.n[1] - 1 - j, grid.n[2] - 1 - k});
		const size_t cell = grid.index({{i, j, k}});
		if (depth == 0) {
		    cells[cell] = CELL_BOUNDARY;
		} else if (depth == 1 && cells[cell] == CELL_EMPTY) {
		    cells[cell] = CELL_EXTERIOR;
		    exterior.push_back(uint32_t(cell));
		}
	    }
	}
    }
    return exterior;
}

/* The nearest empty cell to the seed, among those joined to it through
 * empty cells within CORE_SEARCH_RADIUS, that is wider than the gap
 * closure and enclosed. */
static bool
find_core_start(const Grid &grid, const std::vector<uint8_t> &cells,
	const std::vector<uint16_t> &clearance, uint16_t gap_level,
	const EnclosureProbe &probe, double max_escape, size_t seed,
	size_t &start)
{
    const std::array<size_t, 3> origin = grid.coordinates(seed);
    auto within_reach = [&](size_t cell) {
	const std::array<size_t, 3> c = grid.coordinates(cell);
	for (size_t axis = 0; axis < 3; axis++) {
	    const size_t offset = c[axis] > origin[axis] ?
		c[axis] - origin[axis] : origin[axis] - c[axis];
	    if (offset > CORE_SEARCH_RADIUS)
		return false;
	}
	return true;
    };

    std::vector<size_t> visited = {seed};
    for (size_t i = 0; i < visited.size(); i++) {
	const size_t cell = visited[i];
	if (clearance[cell] > gap_level &&
		probe.enclosed(grid.center(cell), max_escape, 0)) {
	    start = cell;
	    return true;
	}
	for (ptrdiff_t offset : face_offsets(grid)) {
	    const size_t next = size_t(ptrdiff_t(cell) + offset);
	    if (cells[next] == CELL_EMPTY && within_reach(next) &&
		    std::find(visited.begin(), visited.end(), next) ==
		    visited.end())
		visited.push_back(next);
	}
    }
    return false;
}

/* Grow the core from start, one layer of face neighbors at a time, through
 * empty cells wider than the gap closure that are enclosed; the cells of
 * each layer are probed in parallel.  Returns the core's cells, which are
 * claimed for the interior. */
static std::vector<uint32_t>
grow_core(const Grid &grid, std::vector<uint8_t> &cells,
	const std::vector<uint16_t> &clearance, uint16_t gap_level,
	const EnclosureProbe &probe, double max_escape, size_t workers,
	size_t start)
{
    std::vector<uint8_t> considered(cells.size(), 0);
    std::vector<uint32_t> core = {uint32_t(start)};
    cells[start] = CELL_INTERIOR;
    considered[start] = 1;

    const std::array<ptrdiff_t, 6> offsets = face_offsets(grid);
    std::vector<uint32_t> candidates;
    std::vector<uint8_t> enclosed;
    for (size_t layer = 0; layer < core.size();) {
	const size_t layer_end = core.size();
	candidates.clear();
	for (size_t i = layer; i < layer_end; i++) {
	    for (ptrdiff_t offset : offsets) {
		const size_t next = size_t(ptrdiff_t(core[i]) + offset);
		if (considered[next] || cells[next] != CELL_EMPTY)
		    continue;
		considered[next] = 1;
		if (clearance[next] > gap_level)
		    candidates.push_back(uint32_t(next));
	    }
	}

	enclosed.assign(candidates.size(), 0);
	parallel_for(workers, candidates.size(), [&](size_t i, size_t slot) {
	    enclosed[i] = probe.enclosed(grid.center(candidates[i]),
		    max_escape, slot);
	});
	for (size_t i = 0; i < candidates.size(); i++) {
	    if (!enclosed[i])
		continue;
	    cells[candidates[i]] = CELL_INTERIOR;
	    core.push_back(candidates[i]);
	}
	layer = layer_end;
    }
    return core;
}

/* Marker-controlled watershed over the clearance field from the core and
 * the exterior markers.  Each empty cell joins the basin offering the
 * widest path to it, so the basins meet at the narrowest cross-section of
 * the openings between them.  Where clearance is level across an opening,
 * as it is through a wall's thickness, the exterior advances first, which
 * caps the opening at its inner end rather than beyond the wall.  Once
 * every cell wider than the gap closure that either basin reaches through
 * wider cells is claimed, the wide space left over lies beyond gaps no
 * wider than the closure, so it joins the exterior before the narrow cells
 * are divided.  Returns the widest contact between the basins. */
static Opening
flood(const Grid &grid, std::vector<uint8_t> &cells,
	const std::vector<uint16_t> &clearance, uint16_t gap_level,
	const std::vector<uint32_t> &core, const std::vector<uint32_t> &exterior)
{
    std::vector<uint16_t> levels(cells.size(), 0);
    /* Each basin queues its cells by level, the exterior's first. */
    std::array<std::vector<std::vector<uint32_t>>, 2> queues;
    for (std::vector<std::vector<uint32_t>> &queue : queues)
	queue.resize(size_t(MARKER_LEVEL) + 1);
    auto queue_of = [&](uint8_t basin) -> std::vector<std::vector<uint32_t>> & {
	return queues[basin == CELL_INTERIOR];
    };
    for (const std::vector<uint32_t> *markers : {&core, &exterior}) {
	for (uint32_t marker : *markers) {
	    levels[marker] = MARKER_LEVEL;
	    queue_of(cells[marker])[MARKER_LEVEL].push_back(marker);
	}
    }

    const std::array<ptrdiff_t, 6> offsets = face_offsets(grid);
    Opening widest;
    for (long level = MARKER_LEVEL; level >= 0; level--) {
	if (level == gap_level) {
	    for (size_t cell = 0; cell < cells.size(); cell++) {
		if (cells[cell] == CELL_EMPTY && clearance[cell] > gap_level) {
		    cells[cell] = CELL_EXTERIOR;
		    levels[cell] = gap_level;
		    queue_of(CELL_EXTERIOR)[gap_level].push_back(uint32_t(cell));
		}
	    }
	}
	for (std::vector<std::vector<uint32_t>> &queue : queues) {
	    /* Claims at this level append to the bucket while it is read. */
	    std::vector<uint32_t> &pending = queue[size_t(level)];
	    for (size_t position = 0; position < pending.size(); position++) {
		const size_t cell = pending[position];
		const uint8_t basin = cells[cell];
		const uint8_t rival =
		    basin == CELL_INTERIOR ? CELL_EXTERIOR : CELL_INTERIOR;
		for (ptrdiff_t offset : offsets) {
		    const size_t next = size_t(ptrdiff_t(cell) + offset);
		    if (cells[next] == CELL_EMPTY) {
			const uint16_t next_level =
			    std::min(uint16_t(level), clearance[next]);
			cells[next] = basin;
			levels[next] = next_level;
			queue[next_level].push_back(uint32_t(next));
		    } else if (cells[next] == rival) {
			const uint16_t contact =
			    std::min(uint16_t(level), levels[next]);
			if (!widest.found || contact > widest.level) {
			    widest.found = true;
			    widest.level = contact;
			    widest.interior =
				basin == CELL_INTERIOR ? cell : next;
			    widest.exterior =
				basin == CELL_INTERIOR ? next : cell;
			}
		    }
		}
	    }
	    std::vector<uint32_t>().swap(pending);
	}
    }
    return widest;
}


/* Return to the exterior, layer by layer, the interior cells bordering it
 * from which more than half of the rays escape: open space that the
 * watershed reached before the exterior did. */
static size_t
peel_open_cells(const Grid &grid, std::vector<uint8_t> &cells,
	const EnclosureProbe &probe, size_t workers)
{
    const std::array<ptrdiff_t, 6> offsets = face_offsets(grid);
    auto borders_exterior = [&](size_t cell) {
	for (ptrdiff_t offset : offsets) {
	    if (cells[size_t(ptrdiff_t(cell) + offset)] == CELL_EXTERIOR)
		return true;
	}
	return false;
    };

    std::vector<uint32_t> frontier;
    for (size_t cell = 0; cell < cells.size(); cell++) {
	if (cells[cell] == CELL_INTERIOR && borders_exterior(cell))
	    frontier.push_back(uint32_t(cell));
    }

    size_t peeled = 0;
    std::vector<uint8_t> open;
    while (!frontier.empty()) {
	open.assign(frontier.size(), 0);
	parallel_for(workers, frontier.size(), [&](size_t i, size_t slot) {
	    open[i] = !probe.enclosed(grid.center(frontier[i]),
		    OPEN_ESCAPE_FRACTION, slot);
	});
	for (size_t i = 0; i < frontier.size(); i++) {
	    if (open[i])
		cells[frontier[i]] = CELL_EXTERIOR;
	}

	std::vector<uint32_t> next;
	for (size_t i = 0; i < frontier.size(); i++) {
	    if (!open[i])
		continue;
	    peeled++;
	    for (ptrdiff_t offset : offsets) {
		const uint32_t neighbor =
		    uint32_t(ptrdiff_t(frontier[i]) + offset);
		if (cells[neighbor] == CELL_INTERIOR)
		    next.push_back(neighbor);
	    }
	}
	std::sort(next.begin(), next.end());
	next.erase(std::unique(next.begin(), next.end()), next.end());
	frontier.swap(next);
    }
    return peeled;
}


/* Offsets of the 26 cells sharing a face, edge, or corner with a cell. */
static std::vector<ptrdiff_t>
adjacent_offsets(const Grid &grid)
{
    std::vector<ptrdiff_t> offsets;
    for (int dz = -1; dz <= 1; dz++) {
	for (int dy = -1; dy <= 1; dy++) {
	    for (int dx = -1; dx <= 1; dx++) {
		if (dx || dy || dz)
		    offsets.push_back(dx + dy * ptrdiff_t(grid.stride(1)) +
			    dz * ptrdiff_t(grid.stride(2)));
	    }
	}
    }
    return offsets;
}

/* Cells with the given state or sharing a face, edge, or corner with one,
 * found by separable passes along each axis. */
static std::vector<uint8_t>
within_one_cell(const Grid &grid, const std::vector<uint8_t> &cells,
	uint8_t state)
{
    std::vector<uint8_t> nearby(cells.size());
    for (size_t i = 0; i < cells.size(); i++)
	nearby[i] = cells[i] == state;
    std::vector<uint8_t> pass(cells.size());
    for (size_t axis = 0; axis < 3; axis++) {
	const size_t stride = grid.stride(axis);
	const size_t n = grid.n[axis];
	for (size_t line = 0; line < grid.lines(axis); line++) {
	    const size_t start = grid.line_start(axis, line);
	    for (size_t i = 0; i < n; i++) {
		const size_t cell = start + i * stride;
		pass[cell] = nearby[cell] ||
		    (i > 0 && nearby[cell - stride]) ||
		    (i + 1 < n && nearby[cell + stride]);
	    }
	}
	nearby.swap(pass);
    }
    return nearby;
}

/* Probe again, with RESAMPLE_FACTOR times the rays per cell edge, the cells
 * the mesh can reach that border sampled material: the interior's cells and
 * their neighbors.  Material found makes a cell solid and queues its own
 * neighbors.  Returns the number of cells found to hold material. */
static size_t
resample_near_material(Raytrace &rt, const Grid &grid,
	std::vector<uint8_t> &cells, int samples, size_t workers)
{
    const std::vector<uint8_t> near_interior =
	within_one_cell(grid, cells, CELL_INTERIOR);
    const std::vector<uint8_t> near_solid =
	within_one_cell(grid, cells, CELL_SOLID);
    auto reachable = [&](size_t cell) {
	return near_interior[cell] && cells[cell] != CELL_SOLID &&
	    cells[cell] != CELL_BOUNDARY;
    };

    std::vector<uint8_t> queued(cells.size(), 0);
    std::vector<uint32_t> pending;
    for (size_t cell = 0; cell < cells.size(); cell++) {
	if (near_solid[cell] && reachable(cell)) {
	    queued[cell] = 1;
	    pending.push_back(uint32_t(cell));
	}
    }

    const std::vector<ptrdiff_t> offsets = adjacent_offsets(grid);
    const int density = samples * RESAMPLE_FACTOR;
    size_t found = 0;
    std::vector<uint8_t> material;
    while (!pending.empty()) {
	material.assign(pending.size(), 0);
	parallel_for(workers, pending.size(), [&](size_t i, size_t slot) {
	    material[i] = cell_holds_material(rt, grid, pending[i], density,
		    slot);
	});
	std::vector<uint32_t> next;
	for (size_t i = 0; i < pending.size(); i++) {
	    if (!material[i])
		continue;
	    cells[pending[i]] = CELL_SOLID;
	    found++;
	    for (ptrdiff_t offset : offsets) {
		const size_t neighbor = size_t(ptrdiff_t(pending[i]) + offset);
		if (!queued[neighbor] && reachable(neighbor)) {
		    queued[neighbor] = 1;
		    next.push_back(uint32_t(neighbor));
		}
	    }
	}
	pending.swap(next);
    }
    return found;
}


/* Whether the boundary of a union of cubes stays a 2-manifold at a vertex
 * shared by the 2x2x2 cells of `mask`, in which bit dx + 2dy + 4dz is set
 * for interior cells.  The interior cells and the others must each be
 * face-connected within the block, or the surface pinches at the vertex or
 * along one of its edges. */
static std::array<bool, 256>
manifold_corner_table()
{
    auto face_connected = [](unsigned cells) {
	if (!cells)
	    return true;
	unsigned reached = cells & (~cells + 1);
	unsigned frontier = reached;
	while (frontier) {
	    unsigned grown = 0;
	    for (unsigned cell = 0; cell < 8; cell++) {
		if (!(frontier & (1u << cell)))
		    continue;
		for (unsigned axis = 0; axis < 3; axis++)
		    grown |= 1u << (cell ^ (1u << axis));
	    }
	    frontier = grown & cells & ~reached;
	    reached |= frontier;
	}
	return reached == cells;
    };

    std::array<bool, 256> table;
    for (unsigned mask = 0; mask < table.size(); mask++)
	table[mask] = face_connected(mask) && face_connected(~mask & 0xffu);
    return table;
}

/* Remove interior cells until no corner of the interior pinches its
 * boundary.  At each pinched corner the block's interior cell with the
 * fewest interior neighbors goes, which trims thin protrusions first. */
static size_t
trim_nonmanifold(const Grid &grid, std::vector<uint8_t> &cells)
{
    static const std::array<bool, 256> manifold = manifold_corner_table();
    const std::array<size_t, 3> strides = {{grid.stride(0), grid.stride(1),
	grid.stride(2)}};

    auto interior_neighbors = [&](size_t cell) {
	int count = 0;
	for (size_t axis = 0; axis < 3; axis++) {
	    count += cells[cell + strides[axis]] == CELL_INTERIOR;
	    count += cells[cell - strides[axis]] == CELL_INTERIOR;
	}
	return count;
    };

    size_t trimmed = 0;
    bool changed = true;
    while (changed) {
	changed = false;
	for (size_t cell = 0; cell < cells.size(); cell++) {
	    if (cells[cell] != CELL_INTERIOR)
		continue;
	    /* Interior cells keep clear of the boundary layers, so every
	     * block around their corners lies within the grid. */
	    for (unsigned corner = 0; corner < 8 &&
		    cells[cell] == CELL_INTERIOR; corner++) {
		size_t block = cell;
		for (size_t axis = 0; axis < 3; axis++) {
		    if (!(corner & (1u << axis)))
			block -= strides[axis];
		}
		unsigned mask = 0;
		std::array<size_t, 8> members;
		for (unsigned octant = 0; octant < 8; octant++) {
		    size_t member = block;
		    for (size_t axis = 0; axis < 3; axis++) {
			if (octant & (1u << axis))
			    member += strides[axis];
		    }
		    members[octant] = member;
		    if (cells[member] == CELL_INTERIOR)
			mask |= 1u << octant;
		}
		if (manifold[mask])
		    continue;

		size_t victim = 0;
		int fewest = std::numeric_limits<int>::max();
		for (unsigned octant = 0; octant < 8; octant++) {
		    if (!(mask & (1u << octant)))
			continue;
		    const int neighbors = interior_neighbors(members[octant]);
		    if (neighbors < fewest) {
			fewest = neighbors;
			victim = members[octant];
		    }
		}
		cells[victim] = CELL_TRIMMED;
		trimmed++;
		changed = true;
	    }
	}
    }
    return trimmed;
}


struct Mesh {
    std::vector<Vec3> vertices;
    std::vector<std::array<size_t, 3>> corners;	/* grid corner of each vertex */
    std::vector<std::array<int, 3>> faces;
    std::vector<std::array<int, 4>> quads;	/* boundary cell faces */
};

/* Faces between interior cells and the rest, wound counterclockwise seen
 * from outside the interior, with vertices shared at cell corners. */
static Mesh
boundary_mesh(const Grid &grid, const std::vector<uint8_t> &cells)
{
    Mesh mesh;
    std::unordered_map<uint64_t, int> corner_vertices;
    auto vertex = [&](const std::array<size_t, 3> &c) {
	const uint64_t key = c[0] + uint64_t(grid.n[0] + 1) *
	    (c[1] + uint64_t(grid.n[1] + 1) * c[2]);
	auto found = corner_vertices.find(key);
	if (found != corner_vertices.end())
	    return found->second;
	const int id = int(mesh.vertices.size());
	mesh.vertices.push_back(grid.corner(c));
	mesh.corners.push_back(c);
	corner_vertices.emplace(key, id);
	return id;
    };

    /* Corners of the face normal to an axis, counterclockwise about +axis
     * in the (axis + 1, axis + 2) plane; the -axis face reverses them. */
    static const int square[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};

    for (size_t cell = 0; cell < cells.size(); cell++) {
	if (cells[cell] != CELL_INTERIOR)
	    continue;
	const std::array<size_t, 3> c = grid.coordinates(cell);
	for (size_t axis = 0; axis < 3; axis++) {
	    const size_t u = (axis + 1) % 3;
	    const size_t v = (axis + 2) % 3;
	    for (size_t positive = 0; positive < 2; positive++) {
		const size_t neighbor = positive ? cell + grid.stride(axis) :
		    cell - grid.stride(axis);
		if (cells[neighbor] == CELL_INTERIOR)
		    continue;
		std::array<int, 4> quad;
		for (size_t corner = 0; corner < 4; corner++) {
		    const int *uv = square[positive ? corner : (4 - corner) % 4];
		    std::array<size_t, 3> at = c;
		    at[axis] += positive;
		    at[u] += size_t(uv[0]);
		    at[v] += size_t(uv[1]);
		    quad[corner] = vertex(at);
		}
		mesh.quads.push_back(quad);
		/* Alternate the diagonal between neighboring cells so
		 * smoothing has no preferred direction. */
		if ((c[0] + c[1] + c[2]) & 1) {
		    mesh.faces.push_back({{quad[0], quad[1], quad[2]}});
		    mesh.faces.push_back({{quad[0], quad[2], quad[3]}});
		} else {
		    mesh.faces.push_back({{quad[0], quad[1], quad[3]}});
		    mesh.faces.push_back({{quad[1], quad[2], quad[3]}});
		}
	    }
	}
    }
    return mesh;
}


/* Separating axis test of a triangle against a cube (Akenine-Moller, "Fast
 * 3D Triangle-Box Overlap Testing", Journal of Graphics Tools 6(1), 2001). */
static bool
triangle_overlaps_cube(const Vec3 &center, double half,
	const std::array<Vec3, 3> &triangle)
{
    std::array<Vec3, 3> p;
    for (size_t i = 0; i < 3; i++)
	p[i] = sub(triangle[i], center);

    for (size_t axis = 0; axis < 3; axis++) {
	if (std::min({p[0][axis], p[1][axis], p[2][axis]}) > half ||
		std::max({p[0][axis], p[1][axis], p[2][axis]}) < -half)
	    return false;
    }

    const std::array<Vec3, 3> edges = {{sub(p[1], p[0]), sub(p[2], p[1]),
	sub(p[0], p[2])}};
    auto separates = [&](const Vec3 &direction) {
	const double reach = half * (std::fabs(direction[0]) +
		std::fabs(direction[1]) + std::fabs(direction[2]));
	const double a = dot(direction, p[0]);
	const double b = dot(direction, p[1]);
	const double c = dot(direction, p[2]);
	return std::min({a, b, c}) > reach || std::max({a, b, c}) < -reach;
    };

    if (separates(cross(edges[0], edges[1])))
	return false;
    for (const Vec3 &edge : edges) {
	for (size_t axis = 0; axis < 3; axis++) {
	    Vec3 unit = {{0.0, 0.0, 0.0}};
	    unit[axis] = 1.0;
	    if (separates(cross(unit, edge)))
		return false;
	}
    }
    return true;
}

/* Whether a triangle comes within margin of a solid cell. */
static bool
triangle_touches_solid(const Grid &grid, const std::vector<uint8_t> &cells,
	double margin, const std::array<Vec3, 3> &triangle)
{
    std::array<size_t, 3> low;
    std::array<size_t, 3> high;
    for (size_t axis = 0; axis < 3; axis++) {
	const double lowest = std::min({triangle[0][axis], triangle[1][axis],
		triangle[2][axis]}) - margin;
	const double highest = std::max({triangle[0][axis],
		triangle[1][axis], triangle[2][axis]}) + margin;
	const double last = double(grid.n[axis] - 1);
	low[axis] = size_t(std::clamp(std::floor((lowest - grid.origin[axis]) /
			grid.h), 0.0, last));
	high[axis] = size_t(std::clamp(std::floor((highest - grid.origin[axis]) /
			grid.h), 0.0, last));
    }

    const double half = 0.5 * grid.h + margin - CONTACT_TOLERANCE * grid.h;
    std::array<size_t, 3> c;
    for (c[2] = low[2]; c[2] <= high[2]; c[2]++) {
	for (c[1] = low[1]; c[1] <= high[1]; c[1]++) {
	    for (c[0] = low[0]; c[0] <= high[0]; c[0]++) {
		const size_t cell = grid.index(c);
		if (cells[cell] == CELL_SOLID &&
			triangle_overlaps_cube(grid.center(cell), half, triangle))
		    return true;
	    }
	}
    }
    return false;
}

/* Compressed adjacency: entries offsets[i] .. offsets[i + 1] - 1 of
 * `items` belong to vertex i. */
struct Adjacency {
    std::vector<size_t> offsets;
    std::vector<int> items;

    Adjacency(size_t vertices, std::vector<std::pair<int, int>> &pairs) :
	offsets(vertices + 1, 0)
    {
	std::sort(pairs.begin(), pairs.end());
	pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
	items.reserve(pairs.size());
	for (const auto &pair : pairs) {
	    offsets[size_t(pair.first) + 1]++;
	    items.push_back(pair.second);
	}
	for (size_t i = 0; i < vertices; i++)
	    offsets[i + 1] += offsets[i];
    }
};

/* Move each vertex beside a solid cell by margin, along each axis toward
 * the side of its grid corner holding more interior and fewer solid
 * cells.  The boundary then keeps clear of slivers of material that
 * sampling missed beside a solid cell, including where a wall crosses a
 * corner diagonally and solid cells lie on both sides of it. */
static void
inset_from_material(Mesh &mesh, const Grid &grid,
	const std::vector<uint8_t> &cells, double margin)
{
    for (size_t vertex = 0; vertex < mesh.vertices.size(); vertex++) {
	const std::array<size_t, 3> &corner = mesh.corners[vertex];
	bool beside_solid = false;
	std::array<int, 3> pull = {{0, 0, 0}};
	for (unsigned octant = 0; octant < 8; octant++) {
	    std::array<size_t, 3> cell;
	    for (size_t axis = 0; axis < 3; axis++)
		cell[axis] = corner[axis] - 1 + ((octant >> axis) & 1u);
	    const uint8_t state = cells[grid.index(cell)];
	    int weight = 0;
	    if (state == CELL_INTERIOR) {
		weight = 1;
	    } else if (state == CELL_SOLID) {
		weight = -1;
		beside_solid = true;
	    }
	    for (size_t axis = 0; axis < 3; axis++)
		pull[axis] += ((octant >> axis) & 1u) ? weight : -weight;
	}
	if (!beside_solid)
	    continue;
	for (size_t axis = 0; axis < 3; axis++) {
	    if (pull[axis] > 0)
		mesh.vertices[vertex][axis] += margin;
	    else if (pull[axis] < 0)
		mesh.vertices[vertex][axis] -= margin;
	}
    }
}

/* Taubin smoothing in which each vertex keeps to its grid corner's box and
 * any move that would fold an incident triangle or bring it within margin
 * of a solid cell is rejected.  Vertices whose corners have the same
 * coordinate parities share no triangle, so each of those eight classes
 * moves in parallel, in a fixed order that keeps results repeatable. */
static void
smooth_mesh(Mesh &mesh, const Grid &grid, const std::vector<uint8_t> &cells,
	double margin, int passes, size_t workers)
{
    const size_t count = mesh.vertices.size();
    std::vector<std::pair<int, int>> pairs;
    pairs.reserve(8 * mesh.quads.size());
    for (const auto &quad : mesh.quads) {
	for (size_t corner = 0; corner < 4; corner++) {
	    const int a = quad[corner];
	    const int b = quad[(corner + 1) % 4];
	    pairs.push_back({a, b});
	    pairs.push_back({b, a});
	}
    }
    const Adjacency neighbors(count, pairs);

    pairs.clear();
    for (size_t face = 0; face < mesh.faces.size(); face++) {
	for (int corner : mesh.faces[face])
	    pairs.push_back({corner, int(face)});
    }
    const Adjacency incident(count, pairs);

    std::vector<Vec3> rest_normals(mesh.faces.size());
    for (size_t face = 0; face < mesh.faces.size(); face++) {
	const std::array<int, 3> &f = mesh.faces[face];
	rest_normals[face] = cross(
		sub(mesh.vertices[f[1]], mesh.vertices[f[0]]),
		sub(mesh.vertices[f[2]], mesh.vertices[f[0]]));
    }
    const double min_area = MIN_AREA_FRACTION * grid.h * grid.h;
    const double reach = MAX_SMOOTHING_DISPLACEMENT * grid.h;

    auto move_is_clear = [&](size_t vertex, const Vec3 &target) {
	for (size_t i = incident.offsets[vertex];
		i < incident.offsets[vertex + 1]; i++) {
	    const size_t face = size_t(incident.items[i]);
	    std::array<Vec3, 3> triangle;
	    for (size_t corner = 0; corner < 3; corner++) {
		const int id = mesh.faces[face][corner];
		triangle[corner] = size_t(id) == vertex ? target :
		    mesh.vertices[size_t(id)];
	    }
	    const Vec3 normal = cross(sub(triangle[1], triangle[0]),
		    sub(triangle[2], triangle[0]));
	    const double area = length(normal);
	    if (area < min_area || dot(normal, rest_normals[face]) <
		    MIN_NORMAL_ALIGNMENT * area * length(rest_normals[face]))
		return false;
	    if (triangle_touches_solid(grid, cells, margin, triangle))
		return false;
	}
	return true;
    };

    std::array<std::vector<size_t>, 8> parity_classes;
    for (size_t vertex = 0; vertex < count; vertex++) {
	const std::array<size_t, 3> &corner = mesh.corners[vertex];
	parity_classes[(corner[0] & 1) | ((corner[1] & 1) << 1) |
	    ((corner[2] & 1) << 2)].push_back(vertex);
    }

    auto relax = [&](size_t vertex, double factor) {
	const size_t first = neighbors.offsets[vertex];
	const size_t last = neighbors.offsets[vertex + 1];
	if (first == last)
	    return;
	Vec3 average = {{0.0, 0.0, 0.0}};
	for (size_t i = first; i < last; i++) {
	    const Vec3 &p = mesh.vertices[size_t(neighbors.items[i])];
	    for (size_t axis = 0; axis < 3; axis++)
		average[axis] += p[axis];
	}
	Vec3 target = mesh.vertices[vertex];
	for (size_t axis = 0; axis < 3; axis++) {
	    average[axis] /= double(last - first);
	    target[axis] += factor * (average[axis] - target[axis]);
	    const double home = grid.origin[axis] +
		double(mesh.corners[vertex][axis]) * grid.h;
	    target[axis] = std::clamp(target[axis], home - reach, home + reach);
	}
	/* A move blocked near material may still clear halfway there. */
	if (move_is_clear(vertex, target)) {
	    mesh.vertices[vertex] = target;
	    return;
	}
	for (size_t axis = 0; axis < 3; axis++)
	    target[axis] = 0.5 * (target[axis] + mesh.vertices[vertex][axis]);
	if (move_is_clear(vertex, target))
	    mesh.vertices[vertex] = target;
    };

    const double factors[2] = {SMOOTHING_LAMBDA, SMOOTHING_MU};
    for (int pass = 0; pass < passes; pass++) {
	for (double factor : factors) {
	    for (const std::vector<size_t> &parity_class : parity_classes) {
		parallel_for(workers, parity_class.size(),
			[&](size_t i, size_t UNUSED(slot)) {
		    relax(parity_class[i], factor);
		});
	    }
	}
    }
}


struct Settings {
    struct analyze_interior_params params;
    size_t workers;
};

static bool
valid_params(const struct analyze_interior_params &params)
{
    return std::isfinite(params.voxel_size) && params.voxel_size >= 0.0 &&
	std::isfinite(params.gap_size) && params.gap_size >= 0.0 &&
	params.max_escape > 0.0 && params.max_escape < 1.0 &&
	params.max_voxels >= MIN_GRID_CELLS && params.samples >= 1 &&
	params.smoothing >= 0;
}

/* Choose the cell size, cell counts, and origin of a grid that pads the
 * object's bounds.  An automatic size is the smallest that fits within
 * max_cells; a requested size fails if the grid would exceed it. */
static bool
size_grid(Grid &grid, const point_t min, const point_t max, double requested,
	size_t max_cells)
{
    Vec3 extent;
    for (size_t axis = 0; axis < 3; axis++)
	extent[axis] = max[axis] - min[axis];

    auto cells_for = [&](double h) {
	double total = 1.0;
	for (size_t axis = 0; axis < 3; axis++) {
	    /* One more cell than the padding absorbs the phase offset. */
	    grid.n[axis] = size_t(std::ceil(extent[axis] / h)) +
		2 * GRID_PADDING + 1;
	    total *= double(grid.n[axis]);
	}
	return total;
    };

    double h = requested;
    if (h > 0.0) {
	if (cells_for(h) > double(max_cells))
	    return false;
    } else {
	const double largest = std::max({extent[0], extent[1], extent[2]});
	if (!(largest > 0.0))
	    return false;
	h = largest / double(max_cells);
	for (double total = cells_for(h); total > double(max_cells);
		total = cells_for(h))
	    h *= std::max(MIN_CELL_GROWTH, std::cbrt(total / double(max_cells)));
    }

    grid.h = h;
    for (size_t axis = 0; axis < 3; axis++)
	grid.origin[axis] = min[axis] -
	    (double(GRID_PADDING) + GRID_PHASE[axis]) * h;
    return true;
}

static double
elapsed_seconds(int64_t start)
{
    return double(bu_gettime() - start) / 1.0e6;
}

static enum analyze_interior_status
build_interior(struct analyze_interior_result &result, const char *object,
	struct db_i *dbip, const Vec3 &seed, const Settings &settings)
{
    const struct analyze_interior_params &params = settings.params;
    const int64_t start = bu_gettime();

    Raytrace rt(dbip);
    if (!rt.prepare(object, params.use_air, settings.workers))
	return ANALYZE_INTERIOR_PREP_FAILED;
    struct rt_i *rtip = rt.rtip();

    for (size_t axis = 0; axis < 3; axis++) {
	if (seed[axis] < rtip->mdl_min[axis] ||
		seed[axis] > rtip->mdl_max[axis])
	    return ANALYZE_INTERIOR_SEED_OUTSIDE;
    }

    Grid grid;
    if (!size_grid(grid, rtip->mdl_min, rtip->mdl_max, params.voxel_size,
		std::min(params.max_voxels, MAX_GRID_CELLS)))
	return ANALYZE_INTERIOR_MEMORY_LIMIT;
    result.voxel_size = grid.h;
    result.gap_size = std::max(params.gap_size, MIN_GAP_CELLS * grid.h);
    if (params.verbosity)
	bu_log("interior: %zu x %zu x %zu cells of %g mm, closing gaps up to "
		"%g mm\n", grid.n[0], grid.n[1], grid.n[2], grid.h,
		result.gap_size);

    std::vector<uint8_t> cells(grid.count(), CELL_EMPTY);
    sample_solids(rt, grid, params.samples, cells);
    if (params.verbosity)
	bu_log("interior: sampled material with %d rays per cell line "
		"(%.2f s)\n", params.samples * params.samples,
		elapsed_seconds(start));

    const char *region = region_containing(rt, grid, seed);
    if (region) {
	result.seed_region = bu_strdup(region);
	return ANALYZE_INTERIOR_SEED_SOLID;
    }
    /* Otherwise the seed is in a gap narrower than a cell. */
    size_t seed_index = 0;
    if (!seed_cell(rt, grid, cells, seed, seed_index))
	return ANALYZE_INTERIOR_SEED_SOLID;

    std::vector<uint16_t> clearance = clearance_levels(grid, cells,
	    settings.workers);
    const std::vector<uint32_t> exterior = fence_grid(grid, cells);

    /* Clearance levels of the cells within openings no wider than the gap
     * closure, whose clearance is at most half its width. */
    const uint16_t gap_level = uint16_t(std::min(std::floor(
		    0.5 * result.gap_size / grid.h * LEVELS_PER_CELL),
		double(MAX_CLEARANCE_LEVEL)));

    const EnclosureProbe probe(rt);
    result.escape = probe.escape_fraction(grid.center(seed_index), 0);
    size_t core_start = 0;
    if (!find_core_start(grid, cells, clearance, gap_level, probe,
		params.max_escape, seed_index, core_start))
	return result.escape > params.max_escape ? ANALYZE_INTERIOR_ESCAPED :
	    ANALYZE_INTERIOR_NO_VOLUME;
    const std::vector<uint32_t> core = grow_core(grid, cells, clearance,
	    gap_level, probe, params.max_escape, settings.workers, core_start);
    if (params.verbosity)
	bu_log("interior: %.0f%% of rays escape from the seed; enclosed core "
		"of %zu cells (%.2f s)\n", 100.0 * result.escape, core.size(),
		elapsed_seconds(start));

    const Opening opening = flood(grid, cells, clearance, gap_level, core,
	    exterior);
    std::vector<uint16_t>().swap(clearance);
    if (opening.found) {
	result.opening = opening_cells(opening.level) * grid.h;
	const Vec3 a = grid.center(opening.interior);
	const Vec3 b = grid.center(opening.exterior);
	for (size_t axis = 0; axis < 3; axis++)
	    result.opening_point[axis] = 0.5 * (a[axis] + b[axis]);
    }
    const size_t peeled = peel_open_cells(grid, cells, probe,
	    settings.workers);
    if (params.verbosity)
	bu_log("interior: divided the rest between interior and exterior, "
		"returning %zu open cells to the exterior (%.2f s)\n", peeled,
		elapsed_seconds(start));

    const size_t resampled = resample_near_material(rt, grid, cells,
	    params.samples, settings.workers);
    if (params.verbosity)
	bu_log("interior: resampling found material in %zu more cells "
		"(%.2f s)\n", resampled, elapsed_seconds(start));

    const size_t trimmed = trim_nonmanifold(grid, cells);
    const size_t interior_cells = size_t(std::count(cells.begin(),
		cells.end(), CELL_INTERIOR));
    if (!interior_cells)
	return ANALYZE_INTERIOR_NO_VOLUME;

    /* Half the resampling ray spacing: the widest sliver of material beside
     * a solid cell that resampling can miss. */
    const double margin = 0.5 * grid.h / double(params.samples *
	    RESAMPLE_FACTOR);
    Mesh mesh = boundary_mesh(grid, cells);
    inset_from_material(mesh, grid, cells, margin);
    smooth_mesh(mesh, grid, cells, margin, params.smoothing,
	    settings.workers);
    if (params.verbosity)
	bu_log("interior: %zu interior cells (%zu trimmed), %zu triangles "
		"(%.2f s)\n", interior_cells, trimmed, mesh.faces.size(),
		elapsed_seconds(start));

    result.num_vertices = mesh.vertices.size();
    result.num_faces = mesh.faces.size();
    result.vertices = static_cast<point_t *>(bu_malloc(
		result.num_vertices * sizeof(point_t), "interior vertices"));
    result.faces = static_cast<int *>(bu_malloc(
		3 * result.num_faces * sizeof(int), "interior faces"));
    for (size_t i = 0; i < result.num_vertices; i++)
	VMOVE(result.vertices[i], mesh.vertices[i]);
    for (size_t i = 0; i < result.num_faces; i++) {
	for (size_t corner = 0; corner < 3; corner++)
	    result.faces[3 * i + corner] = mesh.faces[i][corner];
    }
    result.volume = bg_trimesh_volume(result.faces, result.num_faces,
	    result.vertices, result.num_vertices);
    return ANALYZE_INTERIOR_OK;
}

} /* namespace interior */
} /* namespace */


extern "C" void
analyze_interior_result_free(struct analyze_interior_result *result)
{
    if (!result)
	return;
    if (result->vertices)
	bu_free(result->vertices, "interior vertices");
    if (result->faces)
	bu_free(result->faces, "interior faces");
    if (result->seed_region)
	bu_free(result->seed_region, "interior seed region");
    const struct analyze_interior_result empty = ANALYZE_INTERIOR_RESULT_INIT;
    *result = empty;
}


extern "C" enum analyze_interior_status
analyze_interior(struct analyze_interior_result *result, const char *object,
	struct db_i *dbip, const point_t seed,
	const struct analyze_interior_params *params)
{
    if (!result)
	return ANALYZE_INTERIOR_INVALID_INPUT;
    const struct analyze_interior_result empty = ANALYZE_INTERIOR_RESULT_INIT;
    *result = empty;

    const struct analyze_interior_params defaults =
	ANALYZE_INTERIOR_PARAMS_DEFAULT;
    interior::Settings settings = {params ? *params : defaults, 0};
    if (!object || !object[0] || !dbip || !seed ||
	    !interior::valid_params(settings.params))
	return ANALYZE_INTERIOR_INVALID_INPUT;
    const interior::Vec3 seed_point = {{seed[X], seed[Y], seed[Z]}};
    for (double coordinate : seed_point) {
	if (!std::isfinite(coordinate))
	    return ANALYZE_INTERIOR_INVALID_INPUT;
    }
    settings.workers = std::min(std::max(bu_avail_cpus(), size_t(1)),
	    size_t(MAX_PSW));

    /* The mesh is copied out only on success, so a failure leaves none. */
    try {
	return interior::build_interior(*result, object, dbip, seed_point,
		settings);
    } catch (const std::bad_alloc &) {
	return ANALYZE_INTERIOR_MEMORY_LIMIT;
    }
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
