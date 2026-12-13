/*                        C D T _ S U R F . C P P
 * BRL-CAD
 *
 * Copyright (c) 2007-2026 United States Government as represented by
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
/** @addtogroup libbrep */
/** @{ */
/** @file cdt_surf.cpp
 *
 * Constrained Delaunay Triangulation - Surface Point sampling of NURBS B-Rep
 * objects.
 */

#include "common.h"
#include "./cdt.h"
#include "./chart.h"
#include "surface.h"

#define MAX_INITIAL_SURFACE_PATCHES 65536

struct cdt_surf_info {
    std::set<ON_2dPoint *> on_surf_points;
    std::set<ON_2dPoint *> on_trim_points;
    struct ON_Brep_CDT_State *s_cdt;
    const ON_Surface *s;
    bool is_planar;
    const ON_BrepFace *f;
    RTree<void *, double, 2> *rtree_2d;
    RTree<void *, double, 2> rtree_trim_spnts_2d;
    std::map<int,ON_3dPoint *> *strim_pnts;
    std::map<int,ON_3dPoint *> *strim_norms;
    double u1, u2, v1, v2;
    fastf_t ulen;
    fastf_t u_lower_3dlen;
    fastf_t u_mid_3dlen;
    fastf_t u_upper_3dlen;
    fastf_t vlen;
    fastf_t v_lower_3dlen;
    fastf_t v_mid_3dlen;
    fastf_t v_upper_3dlen;
    fastf_t min_edge;
    fastf_t max_edge;
    fastf_t within_dist;
    fastf_t cos_within_ang;
    double surface_width;
    double surface_height;
    std::set<ON_BoundingBox *> leaf_bboxes;

    ~cdt_surf_info()
    {
	for (std::set<ON_2dPoint *>::iterator point = on_surf_points.begin();
		point != on_surf_points.end(); ++point)
	    delete *point;
	for (std::set<ON_2dPoint *>::iterator point = on_trim_points.begin();
		point != on_trim_points.end(); ++point)
	    delete *point;
	for (std::set<ON_BoundingBox *>::iterator box = leaf_bboxes.begin();
		box != leaf_bboxes.end(); ++box)
	    delete *box;
    }
};

void
cpolyedge_fdists(struct cdt_surf_info *s, cdt_mesh_t *fmesh, cpolyedge_t *pe)
{

    if (!pe->eseg) return;

    ON_3dPoint *p3d1 = fmesh->pnts[fmesh->p2d3d[pe->polygon->p2o[pe->v2d[0]]]];
    ON_3dPoint *p3d2 = fmesh->pnts[fmesh->p2d3d[pe->polygon->p2o[pe->v2d[1]]]];


    double dist = p3d1->DistanceTo(*p3d2);

    s->min_edge = (s->min_edge > dist) ? dist : s->min_edge;
    s->max_edge = (s->max_edge < dist) ? dist : s->max_edge;

    /* Pole welding can leave a broken polygon walk for chart recovery.
     * Skip neighbor-based refinement when that link is absent. */
    if (pe->eseg->edge_type != 1 || !pe->next || !pe->next->eseg || pe->next->eseg->edge_type != 1) return;

    ON_Line line3d(*p3d1, *p3d2);
    fastf_t emid = (pe->eseg->edge_start + pe->eseg->edge_end) / 2.0;
    ON_3dPoint edge_mid_3d = pe->eseg->nc->PointAt(emid);
    double wdist = edge_mid_3d.DistanceTo(line3d.ClosestPointTo(edge_mid_3d));
    s->within_dist = (s->within_dist > wdist) ? s->within_dist : wdist;
}

// Calculate edge-based tolerance information to use for surface breakdowns, based on
// the outer trimming loop's polygon.
void sinfo_tol_calc(struct cdt_surf_info *s)
{
    const ON_BrepFace *face = s->f;
    cdt_mesh_t *fmesh = &s->s_cdt->fmeshes[face->m_face_index];
    cpolygon_t *cpoly = &fmesh->outer_loop;

    s->min_edge = DBL_MAX;
    s->max_edge = -DBL_MAX;
    s->within_dist = -DBL_MAX;

    size_t ecnt = 1;
    cpolyedge_t *pe = (*cpoly->poly.begin());
    cpolyedge_t *first = pe;
    cpolyedge_t *next = pe->next;

    cpolyedge_fdists(s, fmesh, first);

    // Walk the loop
    while (first != next) {
	ecnt++;
	if (!next) break;
	cpolyedge_fdists(s, fmesh, next);
	next = next->next;
	if (ecnt > cpoly->poly.size()) {
	    std::cerr << "\nsinfo_tol_calc: ERROR! encountered infinite loop\n";
	    return;
	}
    }
}


class SPatch {

    public:
	SPatch(double u1, double u2, double v1, double v2)
	{
	    umin = u1;
	    umax = u2;
	    vmin = v1;
	    vmax = v2;
	}

	void plot(const char *filename);

	double umin;
	double umax;
	double vmin;
	double vmax;
};

void SPatch::plot(const char *filename)
{
    FILE* plot_file = fopen(filename, "w");
    struct bu_color c = BU_COLOR_INIT_ZERO;
    bu_color_rand(&c, BU_COLOR_RANDOM_LIGHTENED);
    pl_color_buc(plot_file, &c);

    ON_2dPoint p2dmin(umin, vmin);
    ON_2dPoint p2dmax(umax, vmax);
    ON_Line line(p2dmin, p2dmax);
    ON_BoundingBox bb = line.BoundingBox();
    fastf_t pt[4][3];
    VSET(pt[0], bb.Max().x, bb.Min().y, 0);
    VSET(pt[1], bb.Max().x, bb.Max().y, 0);
    VSET(pt[2], bb.Min().x, bb.Max().y, 0);
    VSET(pt[3], bb.Min().x, bb.Min().y, 0);
    pdv_3move(plot_file, pt[0]);
    pdv_3cont(plot_file, pt[1]);
    pdv_3cont(plot_file, pt[2]);
    pdv_3cont(plot_file, pt[3]);
    pdv_3cont(plot_file, pt[0]);

    fclose(plot_file);
}

static double
surface_length_at(double parameter, const ON_Interval &domain,
	double lower, double middle, double upper)
{
    /* Interpolate between adjacent measurements.  Reversing the lower
     * weights creates a discontinuity at the middle of a tapered surface. */
    const double position = domain.NormalizedParameterAt(parameter);
    if (position < 0.5)
	return lower + 2.0 * position * (middle - lower);
    return middle + (2.0 * position - 1.0) * (upper - middle);
}

static double
uline_len_est(struct cdt_surf_info *sinfo, double u1, double u2, double v)
{
    if (sinfo->s->IsClosed(1))
	v = cdt_surface_parameter(v, sinfo->s->Domain(1));
    return (u2 - u1) / sinfo->ulen * surface_length_at(v,
	ON_Interval(sinfo->v1, sinfo->v2), sinfo->u_lower_3dlen,
	sinfo->u_mid_3dlen, sinfo->u_upper_3dlen);
}

static double
vline_len_est(struct cdt_surf_info *sinfo, double u, double v1, double v2)
{
    if (sinfo->s->IsClosed(0))
	u = cdt_surface_parameter(u, sinfo->s->Domain(0));
    return (v2 - v1) / sinfo->vlen * surface_length_at(u,
	ON_Interval(sinfo->u1, sinfo->u2), sinfo->v_lower_3dlen,
	sinfo->v_mid_3dlen, sinfo->v_upper_3dlen);
}

int
cdt_test_surface_length_estimates(void)
{
    const double lengths[2][3] = {{2.0, 6.0, 10.0}, {10.0, 6.0, 2.0}};
    for (const ON_Interval &domain : {ON_Interval(0.0, 1.0),
	    ON_Interval(-5.0, 12.0)}) {
	for (const auto &values : lengths) {
	    for (int quarter = 0; quarter <= 4; ++quarter) {
		const double fraction = (double)quarter / 4.0;
		const double expected = values[0] + fraction *
		    (values[2] - values[0]);
		const double measured = surface_length_at(
		    domain.ParameterAt(fraction), domain,
		    values[0], values[1], values[2]);
		if (!NEAR_EQUAL(measured, expected, ON_ZERO_TOLERANCE))
		    return 1;
	    }
	}
	/* An interior maximum must retain both independently measured halves. */
	if (!NEAR_EQUAL(surface_length_at(domain.ParameterAt(0.25),
		domain, 2.0, 10.0, 6.0), 6.0, ON_ZERO_TOLERANCE) ||
	    !NEAR_EQUAL(surface_length_at(domain.ParameterAt(0.75),
		domain, 2.0, 10.0, 6.0), 8.0, ON_ZERO_TOLERANCE))
	    return 2;
    }
    return 0;
}

static bool EdgeSegCallback(void *data, void *a_context) {
    cpolyedge_t *eseg = (cpolyedge_t *)data;
    std::set<cpolyedge_t *> *segs = (std::set<cpolyedge_t *> *)a_context;
    segs->insert(eseg);
    return true;
}

struct trim_seg_context {
    const ON_2dPoint *p;
    bool on_edge;
};

static bool SPntCallback(void *data, void *a_context) {
    cpolyedge_t *pe = (cpolyedge_t *)data;
    struct trim_seg_context *sc = (struct trim_seg_context *)a_context;
    ON_2dPoint p2d1(pe->polygon->pnts_2d[pe->v2d[0]].first, pe->polygon->pnts_2d[pe->v2d[0]].second);
    ON_2dPoint p2d2(pe->polygon->pnts_2d[pe->v2d[1]].first, pe->polygon->pnts_2d[pe->v2d[1]].second);
    ON_Line l(p2d1, p2d2);
    double t;
    if (l.ClosestPointTo(*sc->p, &t)) {
	// If the closest point on the line isn't in the line segment, skip
	if (t < 0 || t > 1) return true;
    }

    double mdist = l.MinimumDistanceTo(pe->spnt);
    double dist = l.MinimumDistanceTo(*sc->p);
    if (dist < mdist) {
	sc->on_edge = true;
    }
    return (sc->on_edge) ? false : true;
}

struct surface_sample_contact {
    const ON_3dPoint &point;
    bool resampling;
    bool excluded = false;
};

static bool
surface_sample_trim_contact(void *data, void *context)
{
    const auto *trim = static_cast<const cpolyedge_t *>(data);
    auto &contact = *static_cast<surface_sample_contact *>(context);
    if (!contact.resampling) {
	// Keep the clearance reserved for real boundaries.  A seam is
	// internal to a periodic surface.  Its expanded search box can
	// span the bore of a long cylinder, so test the actual chord.
	const ON_Brep *brep = trim->eseg ? trim->eseg->brep : nullptr;
	if (!brep || trim->trim_ind < 0 || trim->trim_ind >= brep->m_T.Count() ||
	    brep->m_T[trim->trim_ind].m_type != ON_BrepTrim::seam) {
	    contact.excluded = true;
	    return false;
	}
    }
    if (!trim->eseg)
	return true;

    const ON_Line chord(*trim->eseg->e_start, *trim->eseg->e_end);
    contact.excluded = chord.MinimumDistanceTo(contact.point) <= BN_TOL_DIST;
    return !contact.excluded;
}

static bool
surface_sample_near_trim(RTree<void *, double, 3> &index,
    const ON_3dPoint &point, bool resampling)
{
    const double tolerance = resampling ? BN_TOL_DIST : ON_ZERO_TOLERANCE;
    const double minimum[3] = {point.x - tolerance,
	point.y - tolerance, point.z - tolerance};
    const double maximum[3] = {point.x + tolerance,
	point.y + tolerance, point.z + tolerance};
    surface_sample_contact contact{point, resampling};
    index.Search(minimum, maximum, surface_sample_trim_contact, &contact);
    return contact.excluded;
}

int
cdt_test_surface_seam_samples(void)
{
    // The edge index pads a straight segment by a quarter of its length.
    // A sample well inside that box can still be far from the seam.
    ON_Brep brep;
    ON_BrepTrim &trim = brep.NewTrim();
    trim.m_type = ON_BrepTrim::seam;
    ON_3dPoint start(0.0, 0.0, -8.0), end(0.0, 0.0, 8.0);
    bedge_seg_t segment;
    segment.brep = &brep;
    segment.e_start = &start;
    segment.e_end = &end;
    cpolyedge_t edge;
    edge.trim_ind = trim.m_trim_index;
    edge.eseg = &segment;
    RTree<void *, double, 3> index;
    const double minimum[3] = {-4.0, -4.0, start.z};
    const double maximum[3] = {4.0, 4.0, end.z};
    index.Insert(minimum, maximum, &edge);

    const ON_3dPoint interior(2.0, 0.0, 0.0);
    if (surface_sample_near_trim(index, interior, false))
	return 1;
    if (!surface_sample_near_trim(index, ON_3dPoint::Origin, false))
	return 2;
    trim.m_type = ON_BrepTrim::boundary;
    if (!surface_sample_near_trim(index, interior, false))
	return 3;
    if (surface_sample_near_trim(index, interior, true))
	return 4;
    return 0;
}

/* If we've got trimming curves involved, we need to be more careful about respecting
 * the min edge distance. */
static bool involves_trims(double *min_edge, struct cdt_surf_info *sinfo, ON_3dPoint &p1, ON_3dPoint &p2)
{
    double min_edge_dist = sinfo->max_edge;

    // Bump out the intersection box a bit - we want to be aggressive when adapting to local
    // trimming curve segments
    ON_3dPoint wpc = (p1+p2) * 0.5;
    ON_3dVector vec1 = p1 - wpc;
    ON_3dVector vec2 = p2 - wpc;
    ON_3dPoint wp1 = wpc + (vec1 * 1.1);
    ON_3dPoint wp2 = wpc + (vec2 * 1.1);

    ON_BoundingBox uvbb;
    uvbb.Set(wp1, true);
    uvbb.Set(wp2, true);

    // A trim segment has padded entries for both its chord and its start
    // point.  Counting hits can force an entire thin face to the shortest
    // edge length.  Measure only the distinct chords local to this patch.
    double fMin[3] = {wp1.x, wp1.y, wp1.z};
    double fMax[3] = {wp2.x, wp2.y, wp2.z};
    std::set<cpolyedge_t *> segs;
    sinfo->s_cdt->face_rtrees_3d[sinfo->f->m_face_index].Search(fMin, fMax, EdgeSegCallback, &segs);
    if (segs.empty())
	return false;

    for (const auto *seg : segs) {
	ON_BoundingBox lbb;
	lbb.Set(*seg->eseg->e_start, true);
	lbb.Set(*seg->eseg->e_end, true);
	if (!uvbb.IsDisjoint(lbb)) {
	    fastf_t dist = lbb.Diagonal().Length();
	    if ((dist > BN_TOL_DIST) && (dist < min_edge_dist))  {
		min_edge_dist = dist;
	    }
	}
    }
    (*min_edge) = std::max(min_edge_dist, sinfo->within_dist);

    return true;
}

/* flags identifying which side of the surface we're calculating
 *
 *                        u_upper
 *                        (2,0)
 *
 *               u1v2---------------- u2v2
 *                |          |         |
 *                |          |         |
 *                |  u_lmid  |         |
 *    v_lower     |----------|---------|     v_upper
 *     (0,1)      |  (1,0)   |         |      (2,1)
 *                |         v|lmid     |
 *                |          |(1,1)    |
 *               u1v1-----------------u2v1
 *
 *                        u_lower
 *                         (0,0)
 */
static double
_cdt_get_uv_edge_3d_len(struct cdt_surf_info *sinfo, int c1, int c2)
{
    int line_set = 0;
    double wu1 = 0.0;
    double wv1 = 0.0;
    double wu2 = 0.0;
    double wv2 = 0.0;
    double umid = 0.0;
    double vmid = 0.0;
    const double domain_umid = sinfo->u1 +
	(sinfo->u2 - sinfo->u1) / 2.0;
    const double domain_vmid = sinfo->v1 +
	(sinfo->v2 - sinfo->v1) / 2.0;

    /* u_lower */
    if (c1 == 0 && c2 == 0) {
	wu1 = sinfo->u1;
	wu2 = sinfo->u2;
	wv1 = sinfo->v1;
	wv2 = sinfo->v1;
	umid = domain_umid;
	vmid = sinfo->v1;
	line_set = 1;
    }

    /* u_lmid */
    if (c1 == 1 && c2 == 0) {
	wu1 = sinfo->u1;
	wu2 = sinfo->u2;
	wv1 = domain_vmid;
	wv2 = domain_vmid;
	umid = domain_umid;
	vmid = domain_vmid;
	line_set = 1;
    }

    /* u_upper */
    if (c1 == 2 && c2 == 0) {
	wu1 = sinfo->u1;
	wu2 = sinfo->u2;
	wv1 = sinfo->v2;
	wv2 = sinfo->v2;
	umid = domain_umid;
	vmid = sinfo->v2;
	line_set = 1;
    }

    /* v_lower */
    if (c1 == 0 && c2 == 1) {
	wu1 = sinfo->u1;
	wu2 = sinfo->u1;
	wv1 = sinfo->v1;
	wv2 = sinfo->v2;
	umid = sinfo->u1;
	vmid = domain_vmid;
	line_set = 1;
    }

    /* v_lmid */
    if (c1 == 1 && c2 == 1) {
	wu1 = domain_umid;
	wu2 = domain_umid;
	wv1 = sinfo->v1;
	wv2 = sinfo->v2;
	umid = domain_umid;
	vmid = domain_vmid;
	line_set = 1;
    }

    /* v_upper */
    if (c1 == 2 && c2 == 1) {
	wu1 = sinfo->u2;
	wu2 = sinfo->u2;
	wv1 = sinfo->v1;
	wv2 = sinfo->v2;
	umid = sinfo->u2;
	vmid = domain_vmid;
	line_set = 1;
    }

    if (!line_set) {
	bu_log("Invalid edge %d, %d specified\n", c1, c2);
	return DBL_MAX;
    }

    // 1st 3d point
    ON_3dPoint p1 = sinfo->s->PointAt(wu1, wv1);

    // middle 3d point
    ON_3dPoint pmid = sinfo->s->PointAt(umid, vmid);

    // last 3d point
    ON_3dPoint p2 = sinfo->s->PointAt(wu2, wv2);

    // length
    double d1 = pmid.DistanceTo(p1);
    double d2 = p2.DistanceTo(pmid);
    return d1+d2;
}

struct rtree_trimpnt_context {
    struct ON_Brep_CDT_State *s_cdt;
    cpolyedge_t *cseg;
    bool *use;
};

#if 1
static bool UseTrimPntCallback(void *data, void *a_context) {
    cpolyedge_t *tseg = (cpolyedge_t *)data;
    struct rtree_trimpnt_context *context= (struct rtree_trimpnt_context *)a_context;

    // Our own bbox isn't a problem
    if (tseg == context->cseg) return true;

    // If this is a foreign box overlap, see if spnt is inside tseg's bbox.  If it is,
    // we can't use spnt
    ON_BoundingBox bb(context->cseg->spnt, context->cseg->spnt);
    if (tseg->bb.Includes(bb)) {
	*(context->use) = false;
	return false;
    }

    return true;
}
#endif


static void
sinfo_init(struct cdt_surf_info *sinfo, struct ON_Brep_CDT_State *s_cdt,
	int face_index, double relative_scale)
{
    ON_BrepFace &face = s_cdt->brep->m_F[face_index];
    const ON_Surface *s = face.SurfaceOf();
    const ON_Brep *brep = face.Brep();

    sinfo->s_cdt = s_cdt;
    sinfo->s = s;

    double ptol = s->BoundingBox().Diagonal().Length()*0.001;
    ptol = (ptol < BREP_PLANAR_TOL) ? ptol : BREP_PLANAR_TOL;
    sinfo->is_planar = s->IsPlanar(NULL, ptol);

    sinfo->f = &face;
    sinfo->rtree_2d = &(s_cdt->face_rtrees_2d[face_index]);
    sinfo->strim_pnts = &(s_cdt->strim_pnts[face_index]);
    sinfo->strim_norms = &(s_cdt->strim_norms[face_index]);
    double t1, t2;
    s->GetDomain(0, &t1, &t2);
    sinfo->ulen = fabs(t2 - t1);
    s->GetDomain(1, &t1, &t2);
    sinfo->vlen = fabs(t2 - t1);
    s->GetDomain(0, &sinfo->u1, &sinfo->u2);
    s->GetDomain(1, &sinfo->v1, &sinfo->v2);
    sinfo->u_lower_3dlen = _cdt_get_uv_edge_3d_len(sinfo, 0, 0);
    sinfo->u_mid_3dlen   = _cdt_get_uv_edge_3d_len(sinfo, 1, 0);
    sinfo->u_upper_3dlen = _cdt_get_uv_edge_3d_len(sinfo, 2, 0);
    sinfo->v_lower_3dlen = _cdt_get_uv_edge_3d_len(sinfo, 0, 1);
    sinfo->v_mid_3dlen   = _cdt_get_uv_edge_3d_len(sinfo, 1, 1);
    sinfo->v_upper_3dlen = _cdt_get_uv_edge_3d_len(sinfo, 2, 1);
    sinfo->min_edge = (*s_cdt->min_edge_seg_len)[face_index];
    sinfo->max_edge = (*s_cdt->max_edge_seg_len)[face_index];

    // If the trims will be contributing points, we need to figure out which ones
    // and assemble an rtree for them.  We can't insert points from the general
    // build too close to them or we run the risk of duplicate points and very small
    // triangles.
    const bool topology_chart = cdt_face_uses_topology_chart(face);
    const bool polar_seam_chart = cdt_face_uses_polar_chart(face) &&
	cdt_face_has_seam(face);
    std::vector<cpolyedge_t *> ws = cdt_face_polyedges(s_cdt, face.m_face_index);
    std::vector<cpolyedge_t *>::iterator w_it;
    for (w_it = ws.begin(); w_it != ws.end(); w_it++) {
	cpolyedge_t *tseg = *w_it;
	if (!tseg->defines_spnt) continue;
	bool include_pnt = true;

	struct rtree_trimpnt_context a_context;
	a_context.s_cdt = s_cdt;
	a_context.cseg = tseg;
	a_context.use = &include_pnt;

	double px = tseg->spnt.x;
	double py = tseg->spnt.y;
	if (topology_chart) {
	    const double parameter[2] = {px, py};
	    for (int direction = 0; direction < 2; ++direction) {
		if (s->IsClosed(direction))
		    continue;
		const ON_Interval domain = s->Domain(direction);
		const double magnitude = std::max(std::fabs(domain.Min()),
		    std::fabs(domain.Max()));
		const double tolerance = 256.0 *
		    std::numeric_limits<double>::epsilon() *
		    std::max(magnitude, domain.Length());
		if (parameter[direction] < domain.Min() - tolerance ||
			parameter[direction] > domain.Max() + tolerance)
		    include_pnt = false;
	    }
	}

	double tMin[2];
	tMin[0] = px - ON_ZERO_TOLERANCE;
	tMin[1] = py - ON_ZERO_TOLERANCE;
	double tMax[2];
	tMax[0] = px + ON_ZERO_TOLERANCE;
	tMax[1] = py + ON_ZERO_TOLERANCE;

	s_cdt->face_rtrees_2d[face.m_face_index].Search(tMin, tMax, UseTrimPntCallback, (void *)&a_context);

	/* A one-pole periodic chart supplies explicit pole rays.  A legacy
	 * raw-UV normal offset from its seam boundary has no unambiguous chart
	 * image and can fold those rays across the pole. */
	if (include_pnt && !polar_seam_chart) {
	    //std::cout << "Accept\n";
	    sinfo->rtree_trim_spnts_2d.Insert(tMin, tMax, (void *)tseg);

	    sinfo->on_trim_points.insert(new ON_2dPoint(px, py));
	}

	// While we're at it, put boxes around the trim points too
	const ON_BrepTrim &trim = brep->m_T[tseg->trim_ind];
	ON_2dPoint pstart = trim.PointAt(tseg->trim_start);
	double dlen = 0.25*tseg->bb.Diagonal().Length();
    	tMin[0] = pstart.x - dlen;
	tMin[1] = pstart.y - dlen;
	tMax[0] = pstart.x + dlen;
	tMax[1] = pstart.y + dlen;
	sinfo->rtree_trim_spnts_2d.Insert(tMin, tMax, (void *)tseg);

    }
#if 0
    struct bu_vls fname = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&fname, "%d-rtree_2d_trim_pnts.plot3", sinfo->f->m_face_index);
    plot_rtree_2d2(sinfo->rtree_trim_spnts_2d, bu_vls_cstr(&fname));
    bu_vls_free(&fname);
#endif

    // Calculate edge-based tolerance information to use for surface breakdowns -
    // we want the surface interiors to reflect the edges so they aren't too
    // dissimilar.
    sinfo_tol_calc(sinfo);

    /* Edge samples establish the shared boundary, but the smallest edge
     * segment must not become an implicit global surface-error tolerance.
     * Digest the caller's explicit tolerance at the face scale and retain
     * edge-derived values only when they permit a coarser interior. */
    const double face_scale = s->BoundingBox().Diagonal().Length();
    const double edge_within_dist = sinfo->within_dist;
    struct brep_cdt_tol face_tolerance = BREP_CDT_TOL_ZERO;
    CDT_Tol_Set(&face_tolerance, face_scale, sinfo->max_edge,
	s_cdt->tol.abs, s_cdt->tol.rel * relative_scale, s_cdt->absmin);
    sinfo->min_edge = face_tolerance.min_dist;
    sinfo->max_edge = face_tolerance.max_dist;
    sinfo->within_dist = std::max(edge_within_dist,
	face_tolerance.within_dist);
}


static void
filter_near_trim_offsets(struct cdt_surf_info &sinfo)
{
    auto point = sinfo.on_surf_points.begin();
    while (point != sinfo.on_surf_points.end()) {
	const ON_2dPoint &uv = **point;
	const double minimum[2] = {uv.x - ON_ZERO_TOLERANCE,
	    uv.y - ON_ZERO_TOLERANCE};
	const double maximum[2] = {uv.x + ON_ZERO_TOLERANCE,
	    uv.y + ON_ZERO_TOLERANCE};
	struct trim_seg_context nearby = {&uv, false};
	if (sinfo.rtree_trim_spnts_2d.Search(minimum, maximum, NULL, NULL))
	    nearby.on_edge = true;
	else
	    sinfo.rtree_2d->Search(minimum, maximum, SPntCallback, &nearby);
	if (nearby.on_edge) {
	    delete *point;
	    point = sinfo.on_surf_points.erase(point);
	} else {
	    ++point;
	}
    }
}

static void
filter_surface_pnts(struct cdt_surf_info *sinfo, size_t additional_points)
{

    cdt_mesh_t *fmesh =
	&sinfo->s_cdt->fmeshes[sinfo->f->m_face_index];

    /* Patch centers and edge-derived candidates are generated from a UV
     * envelope, not from the trimmed region itself.  Keep only points inside
     * the outer loop and outside every hole before evaluating the surface.
     * This is especially important for periodic faces, where a single trim
     * segment can cover a complete parameter period. */
    /* A topology chart performs this test after periodic lifting.  Its raw UV
     * boundary need not be a simple polygon when equivalent seam images are
     * mixed in the stored p-curves. */
    if (!cdt_face_uses_topology_chart(*sinfo->f)) {
	fmesh->outer_loop.rm_points_in_polygon(&sinfo->on_surf_points, true,
	    true);
	fmesh->outer_loop.rm_points_in_polygon(&sinfo->on_trim_points, true,
	    true);
	for (const auto &inner : fmesh->inner_loops) {
	    inner.second->rm_points_in_polygon(&sinfo->on_surf_points,
		false, true);
	    inner.second->rm_points_in_polygon(&sinfo->on_trim_points,
		false, true);
	}
    }

    /* Shared-boundary refinement resamples the face. Reuse existing
     * evaluations so each retry adds only newly sampled UV locations. */
    std::set<std::pair<double, double>> existing;
    for (long point : fmesh->m_interior_pnts)
	existing.insert(fmesh->m_pnts_2d[(size_t)point]);
    if (!additional_points)
	filter_near_trim_offsets(*sinfo);

    const size_t initial_points = fmesh->m_interior_pnts.size();
    const int face = sinfo->f->m_face_index;
    auto &trim_index = sinfo->s_cdt->face_rtrees_3d[face];
    const auto add_sample = [&](ON_2dPoint uv, bool check_trim) {
	const auto key = std::make_pair(uv.x, uv.y);
	if (additional_points ? !existing.insert(key).second :
		existing.find(key) != existing.end())
	    return;

	ON_3dPoint point;
	ON_3dVector normal = ON_3dVector::UnsetVector;
	if (!cdt_surface_normal(sinfo->s, uv, point, normal))
	    point = cdt_surface_point(sinfo->s, uv);
	if (!point.IsValid())
	    return;

	if (check_trim && surface_sample_near_trim(trim_index, point, additional_points != 0))
	    return;

	const long native = fmesh->add_point(uv);
	fmesh->m_interior_pnts.insert(native);
	if (fmesh->m_bRev)
	    normal = -normal;

	auto *point_3d = new ON_3dPoint(point);
	auto *normal_3d = new ON_3dPoint(normal);
	const long model = fmesh->add_point(point_3d);
	const long normal_index = fmesh->add_normal(normal_3d);
	CDT_Add3DPnt(sinfo->s_cdt, point_3d, face, -1, -1, -1, uv.x, uv.y);
	CDT_Add3DNorm(sinfo->s_cdt, normal_3d, point_3d,
	    face, -1, -1, -1, uv.x, uv.y);
	fmesh->p2d3d[native] = model;
	fmesh->nmap[model] = normal_index;
    };

    for (const ON_2dPoint *point : sinfo->on_surf_points) {
	if (additional_points && fmesh->m_interior_pnts.size() -
		initial_points >= additional_points)
	    break;
	add_sample(*point, true);
    }

    /* The original pass already supplies trim offsets for a resampled face. */
    if (!additional_points) {
	for (const ON_2dPoint *point : sinfo->on_trim_points)
	    add_sample(*point, false);
    }
}


static bool
getSurfacePoint(
	         struct cdt_surf_info *sinfo,
		 SPatch &sp,
		 std::queue<SPatch> &nq,
		 int depth
		 )
{
    fastf_t u1 = sp.umin;
    fastf_t u2 = sp.umax;
    fastf_t v1 = sp.vmin;
    fastf_t v2 = sp.vmax;
    int split_u = 0;
    int split_v = 0;
    ON_2dPoint p2d(0.0, 0.0);
    fastf_t u = (u1 + u2) / 2.0;
    fastf_t v = (v1 + v2) / 2.0;

    //sp.plot("spatch.p3");

    double est1 = uline_len_est(sinfo, u1, u2, v1);
    double est2 = uline_len_est(sinfo, u1, u2, v2);
    double est3 = vline_len_est(sinfo, u1, v1, v2);
    double est4 = vline_len_est(sinfo, u2, v1, v2);
    const double umid_est = uline_len_est(sinfo, u1, u2, v);
    const double vmid_est = vline_len_est(sinfo, u, v1, v2);

    double uavg = (est1+est2)/2.0;
    double vavg = (est3+est4)/2.0;

    /* Opposite parameter-space sides can both collapse at singularities
     * while the patch interior still spans a substantial surface.  A sphere
     * from pole to pole is the canonical example.  Only discard the patch as
     * dimensionally degenerate when its middle iso is short as well. */
    if (est1 < 0.01*sinfo->within_dist &&
	    est2 < 0.01*sinfo->within_dist &&
	    umid_est < 0.01*sinfo->within_dist) {
	return false;
    }
    if (est3 < 0.01*sinfo->within_dist &&
	    est4 < 0.01*sinfo->within_dist &&
	    vmid_est < 0.01*sinfo->within_dist) {
	return false;
    }

    if (uavg < sinfo->min_edge && vavg < sinfo->min_edge) {
	return false;
    }

    if (depth == 0 && !sinfo->is_planar) {
	split_u = 1;
	split_v = 1;
    }

    if (depth < 2 && sinfo->s->IsClosed(0)) {
	split_u = 1;
    }

    if (depth < 2 && sinfo->s->IsClosed(1)) {
	split_v = 1;

    }

    double ldfactor = 2.0;
    if (uavg > ldfactor * vavg) {
	split_u = 1;
    }

    if (vavg > ldfactor * uavg) {
	split_v = 1;
    }

    double min_edge_len = -1.0;

    if (!split_u || !split_v) {
	// If we're dealing with a curved surface, don't get bigger than max_edge
	if (!sinfo->is_planar) {
	    min_edge_len = sinfo->max_edge;
	    if (uavg > min_edge_len && vavg > min_edge_len) {
		split_u = 1;
	    }

	    if (uavg > min_edge_len && vavg > min_edge_len) {
		split_v = 1;
	    }
	}
    }

    if (!split_u || !split_v) {
	// Don't know if we're splitting in at least one direction - check if we're close
	// enough to trims to need to worry about edges
	ON_3dPoint p[4] = {ON_3dPoint(), ON_3dPoint(), ON_3dPoint(), ON_3dPoint()};
	ON_3dVector norm[4] = {ON_3dVector(), ON_3dVector(), ON_3dVector(), ON_3dVector()};

	if ((cdt_surface_normal(sinfo->s, ON_2dPoint(u1, v1), p[0], norm[0]))
		&& (cdt_surface_normal(sinfo->s, ON_2dPoint(u2, v1), p[1], norm[1]))
		&& (cdt_surface_normal(sinfo->s, ON_2dPoint(u2, v2), p[2], norm[2]))
		&& (cdt_surface_normal(sinfo->s, ON_2dPoint(u1, v2), p[3], norm[3]))) {


	    ON_BoundingBox uvbb;
	    for (int i = 0; i < 4; i++) {
		uvbb.Set(p[i], true);
	    }
	    //plot_on_bbox(uvbb, "uvbb.plot3");

	    ON_3dPoint pmin = uvbb.Min();
	    ON_3dPoint pmax = uvbb.Max();
	    if (involves_trims(&min_edge_len, sinfo, pmin, pmax)) {

		if (min_edge_len > 0 && uavg > min_edge_len && vavg > min_edge_len) {
		    split_u = 1;
		}

		if (min_edge_len > 0 && uavg > min_edge_len && vavg > min_edge_len) {
		    split_v = 1;
		}
	    }
	}
    }

    // If we still don't completely know what we're doing, check how far in U and V our
    // midpoint is from the line between the midpoints in that direction.
    if (!sinfo->is_planar && (!split_u || !split_v)) {
	ON_3dPoint p[5] = {ON_3dPoint(), ON_3dPoint(), ON_3dPoint(), ON_3dPoint(), ON_3dPoint()};
	ON_3dVector norm[5] = {ON_3dVector(), ON_3dVector(), ON_3dVector(), ON_3dVector(), ON_3dVector()};

	if ((cdt_surface_normal(sinfo->s, ON_2dPoint(u, v1), p[0], norm[0]))
		&& (cdt_surface_normal(sinfo->s, ON_2dPoint(u, v2), p[1], norm[1]))
		&& (cdt_surface_normal(sinfo->s, ON_2dPoint(u1, v), p[2], norm[2]))
		&& (cdt_surface_normal(sinfo->s, ON_2dPoint(u2, v), p[3], norm[3]))
		&& (cdt_surface_normal(sinfo->s, ON_2dPoint(u, v), p[4], norm[4]))
		) {
	    ON_Line uline(p[2], p[3]);
	    ON_Line vline(p[0], p[1]);
	    double uldist = p[4].DistanceTo(uline.ClosestPointTo(p[4]));
	    double vldist = p[4].DistanceTo(vline.ClosestPointTo(p[4]));

	    if (uldist > sinfo->within_dist) {
		split_u = 1;
	    }

	    if (vldist > sinfo->within_dist) {
		split_v = 1;
	    }
	}
    }

    if (split_u && split_v) {
	nq.push(SPatch(u1, u, v1, v));
	nq.push(SPatch(u1, u, v, v2));
	nq.push(SPatch(u, u2, v1, v));
	nq.push(SPatch(u, u2, v, v2));
	return true;
    }
    if (split_u) {
	nq.push(SPatch(u1, u, v1, v2));
	nq.push(SPatch(u, u2, v1, v2));
	return true;
    }
    if (split_v) {
	nq.push(SPatch(u1, u2, v1, v));
	nq.push(SPatch(u1, u2, v, v2));
	return true;
    }

    return false;
}

bool
GetInteriorPoints(struct ON_Brep_CDT_State *s_cdt, int face_index,
	size_t additional_points, double relative_scale)
{
    ON_BrepFace &face = s_cdt->brep->m_F[face_index];
    const ON_Surface *s = face.SurfaceOf();
    struct cdt_surf_info sinfo;

    if (s->GetSurfaceSize(&sinfo.surface_width, &sinfo.surface_height)) {

	if ((sinfo.surface_width < ON_ZERO_TOLERANCE) || (sinfo.surface_height < ON_ZERO_TOLERANCE)) {
	    return true;
	}

	sinfo_init(&sinfo, s_cdt, face_index, relative_scale);

	// Get the min and max dimensions in UV that will kick off the sampling
	// process.  May be a smaller trimmed subset of surface so worth
	// getting face boundary
	ON_BoundingBox lbox;
	face.OuterLoop()->GetBoundingBox(lbox);
	ON_3dPoint min = lbox.Min();
	ON_3dPoint max = lbox.Max();
	/* Some importers encode an untrimmed two-pole surface with two seam
	 * trims whose p-curves occupy the same periodic image.  Those two trims
	 * are a topological cut, not a boundary of a partial surface. */
	bool seam_only_polar = cdt_face_uses_polar_chart(face) &&
	    face.LoopCount() == 1;
	const ON_BrepLoop *outer = face.OuterLoop();
	if (!outer || outer->TrimCount() < 2)
	    seam_only_polar = false;
	for (int trim_index = 0; seam_only_polar &&
		trim_index < outer->TrimCount(); ++trim_index) {
	    const ON_BrepTrim *trim = outer->Trim(trim_index);
	    if (!trim || trim->m_type != ON_BrepTrim::seam)
		seam_only_polar = false;
	}
	/* Periodic p-curves may mix equivalent images and make their raw UV
	 * envelope span several periods.  Sampling that envelope duplicates one
	 * physical region and can leave another with no interior support.  Use one
	 * native period when the trim envelope is wider than the surface domain.
	 * Sample one complete period only for this seam-only polar case when its
	 * trim envelope has collapsed in the closed direction. */
	const double parameter_min[2] = {sinfo.u1, sinfo.v1};
	const double parameter_max[2] = {sinfo.u2, sinfo.v2};
	for (int direction = 0; direction < 2; ++direction) {
	    double &lower = direction ? min.y : min.x;
	    double &upper = direction ? max.y : max.x;
	    const double domain_length = parameter_max[direction] -
		parameter_min[direction];
	    const double tolerance = 256.0 *
		std::numeric_limits<double>::epsilon() *
		std::max(std::max(std::fabs(parameter_min[direction]),
		    std::fabs(parameter_max[direction])), domain_length);
	    if (s->IsClosed(direction) &&
		    (upper - lower > domain_length + tolerance ||
		    (seam_only_polar && upper - lower <= tolerance))) {
		lower = parameter_min[direction];
		upper = parameter_max[direction];
	    } else if (!s->IsClosed(direction)) {
		lower = std::max(lower, parameter_min[direction]);
		upper = std::min(upper, parameter_max[direction]);
	    }
	}
	if (!(max.x > min.x) || !(max.y > min.y))
	    return false;

	std::queue<SPatch> spq1, spq2;

	/**
	 * Sample portions of the surface to collect sufficient points
	 * to capture the surface shape according to the settings
	 *
	 * M = max
	 * m = min
	 * o = mid
	 *
	 *    umvM------uovM-------uMvM
	 *     |          |         |
	 *     |          |         |
	 *     |          |         |
	 *    umvo------uovo-------uMvo
	 *     |          |         |
	 *     |          |         |
	 *     |          |         |
	 *    umvm------uovm-------uMvm
	 *
	 * left bottom  = umvm
	 * left midy    = umvo
	 * left top     = umvM
	 * midx bottom  = uovm
	 * midx midy    = uovo
	 * midx top     = uovM
	 * right bottom = uMvm
	 * right midy   = uMvo
	 * right top    = uMvM
	 */

	bool uclosed = s->IsClosed(0);
	bool vclosed = s->IsClosed(1);
	double midx = (min.x + max.x) / 2.0;
	double midy = (min.y + max.y) / 2.0;

	if (uclosed && vclosed) {
	    /*
	     *     #--------------------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *    umvo------uovo--------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *    umvm------uovm--------#
	     */
	    spq1.push(SPatch(min.x, midx, min.y, midy));

	    /*
	     *     #----------#---------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #--------uovo-------uMvo
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #--------uovm-------uMvm
	     */
	    spq1.push(SPatch(midx, max.x, min.y, midy));

	    /*
	     *    umvM------uovM--------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *    umvo------uovo--------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #----------#---------#
	     */
	    spq1.push(SPatch(min.x, midx, midy, max.y));

	    /*
	     *     #--------uovM------ uMvM
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #--------uovo-------uMvo
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #----------#---------#
	     */
	    spq1.push(SPatch(midx, max.x, midy, max.y));

	} else if (uclosed) {

	    /*
	     *    umvM------uovM--------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #----------#---------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *    umvm------uovm--------#
	     */
	    spq1.push(SPatch(min.x, midx, min.y, max.y));

	    /*
	     *     #--------uovM------ uMvM
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #----------#---------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #--------uovm-------uMvm
	     */
	    spq1.push(SPatch(midx, max.x, min.y, max.y));

	} else if (vclosed) {

	    /*
	     *     #----------#---------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *    umvo--------#--------uMvo
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *    umvm--------#--------uMvm
	     */
	    spq1.push(SPatch(min.x, max.x, min.y, midy));

	    /*
	     *    umvM--------#------- uMvM
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *    umvo--------#--------uMvo
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #----------#---------#
	     */
	    spq1.push(SPatch(min.x, max.x, midy, max.y));

	} else {

	    /*
	     *    umvM--------#------- uMvM
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *     #----------#---------#
	     *     |          |         |
	     *     |          |         |
	     *     |          |         |
	     *    umvm--------#--------uMvm
	     */
	    spq1.push(SPatch(min.x, max.x, min.y, max.y));
	}

	std::queue<SPatch> *wq = &spq1;
	std::queue<SPatch> *nq = &spq2;
	int split_depth = 0;


	while (!wq->empty()) {
	    SPatch sp = wq->front();
	    wq->pop();
	    if (!getSurfacePoint(&sinfo, sp, *nq, split_depth)) {
		ON_BoundingBox bb(ON_2dPoint(sp.umin,sp.vmin),ON_2dPoint(sp.umax, sp.vmax));
		sinfo.leaf_bboxes.insert(new ON_BoundingBox(bb));
	    }

	    // Once we've processed the current level,
	    // work on the next if we need to
	    if (wq->empty() && !nq->empty()) {
		std::queue<SPatch> *tq = wq;
		wq = nq;
		nq = tq;
		// Let the counter know we're going deeper
		split_depth++;
		//std::cout << "split_depth: " << split_depth << "\n";
	    }
	    if (sinfo.leaf_bboxes.size() + wq->size() + nq->size() >
		    MAX_INITIAL_SURFACE_PATCHES)
		return false;
	}

	std::set<ON_BoundingBox *>::iterator b_it;
	for (b_it = sinfo.leaf_bboxes.begin(); b_it != sinfo.leaf_bboxes.end(); b_it++) {
	    ON_3dPoint p2d = (*b_it)->Center();
	    double px = p2d.x;
	    double py = p2d.y;

	    double tMin[2];
	    tMin[0] = (*b_it)->Min().x;
	    tMin[1] = (*b_it)->Min().y;
	    double tMax[2];
	    tMax[0] = (*b_it)->Max().x;
	    tMax[1] = (*b_it)->Max().y;
	    size_t nhits = sinfo.rtree_trim_spnts_2d.Search(tMin, tMax, NULL, NULL);

	    if (!nhits || additional_points) {
		sinfo.on_surf_points.insert(new ON_2dPoint(px,py));
	    }
	}

	// Strip out points from the surface that are too close to the trimming curves.
	filter_surface_pnts(&sinfo, additional_points);

    }
    return true;
}


/** @} */

// Local Variables:
// mode: C++
// tab-width: 8
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
