/*                           E T O . C
 * BRL-CAD
 *
 * Copyright (c) 1992-2026 United States Government as represented by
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
/** @addtogroup primitives */
/** @{ */
/** @file primitives/eto/eto.c
 *
 * Intersect a ray with an Elliptical Torus.
 *
 */

#include "common.h"

#include <stddef.h>
#include <string.h>
#include <math.h>
#include "bio.h"

#include "bu/cv.h"
#include "vmath.h"
#include "rt/db4.h"
#include "nmg.h"
#include "rt/geom.h"
#include "raytrace.h"

#include "../../librt_private.h"

static int eto_is_valid(struct rt_eto_internal *eto);

/* Resolve the cross-section direction without acos().  Parallel C and N
 * vectors are valid, but their independently rounded dot product and length
 * can otherwise put acos's input just outside [-1, 1] and inject NaNs into
 * wire plots, tessellations, labels, and ray-preparation state. */
static void
eto_frame_components(const vect_t c, const vect_t unit_n, fastf_t *horizontal,
	fastf_t *vertical, fastf_t *cosine, fastf_t *sine)
{
    const fastf_t magnitude = MAGNITUDE(c);
    const fastf_t vertical_component = VDOT(c, unit_n);
    const fastf_t horizontal_squared =
	magnitude * magnitude - vertical_component * vertical_component;
    const fastf_t horizontal_component = horizontal_squared > 0.0 ?
	sqrt(horizontal_squared) : 0.0;
    fastf_t direction_cosine = magnitude > SMALL_FASTF ?
	vertical_component / magnitude : 0.0;
    if (direction_cosine > 1.0)
	direction_cosine = 1.0;
    else if (direction_cosine < -1.0)
	direction_cosine = -1.0;

    if (horizontal)
	*horizontal = horizontal_component;
    if (vertical)
	*vertical = vertical_component;
    if (cosine)
	*cosine = direction_cosine;
    if (sine)
	*sine = magnitude > SMALL_FASTF ? horizontal_component / magnitude : 0.0;
}

/*
 * The ETO has the following input fields:
 *  V	V from origin to center.
 *  N	Normal to plane of eto.
 *  C	Semi-major axis of elliptical cross section.
 *  r	Radius of revolution.
 *  rd	Semi-minor axis of elliptical cross section.
 *
 */

/*
 * Algorithm:
 *
 * Given V, N, C, r, and rd, there is a set of points on this eto
 *
 * { (x, y, z) | (x, y, z) is on eto defined by V, N, C, r, rd }
 *
 * Through a series of Transformations, this set will be transformed
 * into a set of points on an eto centered at the origin which lies on
 * the X-Y plane (i.e., N is on the Z axis).
 *
 * { (x', y', z') | (x', y', z') is an eto at origin }
 *
 * The transformation from X to X' is accomplished by:
 *
 * X' = R(X - V)
 *
 * where R(X) =  (B/(|B|))
 *  		 (A/(|A|)) . X
 *  		  (N/(|N|))
 *
 * To find the intersection of a line with the eto, consider the
 * parametric line L:
 *
 * L : { P(n) | P + t(n) . D }
 *
 * Call W the actual point of intersection between L and the eto.  Let
 * W' be the point of intersection between L' and the unit eto.
 *
 * L' : { P'(n) | P' + t(n) . D' }
 *
 * W = invR(W') + V
 *
 * Where W' = k D' + P'.
 *
 *
 * Given a line and a ratio, alpha, finds the equation of the unit eto
 * in terms of the variable 't'.
 *
 * Given that the equation for the eto is:
 *
 *            _______                           _______
 *           / 2    2              2           / 2    2               2
 *  [Eu(+- \/ x  + y   - R) + Ev z]  + [Fu(+-\/ x  + y   - R) + Fv z ]
 * --------------------------------    -------------------------------  = 1
 *               2                                      2
 *             Rc                                     Rd
 *
 * First, find X, Y, and Z in terms of 't' for this line, then
 * substitute them into the equation above.
 *
 * Wx = Dx*t + Px
 *
 * Wx**2 = Dx**2 * t**2 +  2 * Dx * Px +  Px**2
 *
 * The real roots of the equation in 't' are the intersect points
 * along the parametric line.
 *
 * NORMALS.  Given the point W on the eto, what is the vector normal
 * to the tangent plane at that point?
 *
 * Map W onto the eto, i.e.: W' = R(W - V).  In this case, we find W'
 * by solving the parametric line given k.
 *
 * The gradient of the eto at W' is in fact the
 * normal vector.
 *
 * For f(x, y, z) = 0, the gradient of f() is (df/dx, df/dy, df/dz).
 *
 * Note that the normal vector (gradient) produced above will not have
 * unit length.  Also, to make this useful for the original eto, it
 * will have to be rotated back to the orientation of the original
 * eto.
 */

struct eto_specific {
    vect_t eto_V;		/* Vector to center of eto */
    vect_t eto_N;		/* unit normal to plane of eto */
    vect_t eto_C;		/* semi-major axis of ellipse */
    fastf_t eto_r;		/* radius of revolution */
    fastf_t eto_rc;		/* semi-major axis of ellipse */
    fastf_t eto_rd;		/* semi-minor axis of ellipse */
    mat_t eto_R;		/* Rot(vect) */
    mat_t eto_invR;		/* invRot(vect') */
    fastf_t eu, ev, fu, fv;
};


EXTERNCPP const struct bu_structparse rt_eto_parse[] = {
    { "%f", 3, "V",   bu_offsetofarray(struct rt_eto_internal, eto_V, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "N",   bu_offsetofarray(struct rt_eto_internal, eto_N, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "C",   bu_offsetofarray(struct rt_eto_internal, eto_C, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 1, "r",   bu_offsetof(struct rt_eto_internal, eto_r),    BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 1, "r_d", bu_offsetof(struct rt_eto_internal, eto_rd),   BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { {'\0', '\0', '\0', '\0'}, 0, (char *)NULL, 0, BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};


#ifdef USE_OPENCL
/* largest data members first */
struct clt_eto_specific {
    cl_double eto_V[3];        /* Vector to center of eto */
    cl_double eto_r;       /* radius of revolution */
    cl_double eto_rc;      /* semi-major axis of ellipse */
    cl_double eto_rd;      /* semi-minor axis of ellipse */
    cl_double eto_R[16];       /* Rot(vect) */
    cl_double eto_invR[16];    /* invRot(vect') */
    cl_double eu, ev, fu, fv;
};

size_t
clt_eto_pack(struct bu_pool *pool, struct soltab *stp)
{
    struct eto_specific *eto =
	(struct eto_specific *)stp->st_specific;
    struct clt_eto_specific *args;

    const size_t size = sizeof(*args);
    args = (struct clt_eto_specific*)bu_pool_alloc(pool, 1, size);

    VMOVE(args->eto_V, eto->eto_V);
    MAT_COPY(args->eto_R, eto->eto_R);
    MAT_COPY(args->eto_invR, eto->eto_invR);
    args->eto_r = eto->eto_r;
    args->eto_rc = eto->eto_rc;
    args->eto_rd = eto->eto_rd;
    args->eu = eto->eu;
    args->ev = eto->ev;
    args->fu = eto->fu;
    args->fv = eto->fv;
    return size;
}

#endif /* USE_OPENCL */


static int
eto_root_is_valid(fastf_t root, fastf_t A4, fastf_t A5, fastf_t A6,
	fastf_t A7, fastf_t A8)
{
    const fastf_t p = (A6 * root + A5) * root + A4;
    const fastf_t q = A8 * root + A7;
    const fastf_t p_tol = RT_PCOEF_TOL *
	(fabs(A6 * root * root) + fabs(A5 * root) + fabs(A4));
    const fastf_t q_tol = RT_PCOEF_TOL *
	(fabs(A8 * root) + fabs(A7));

    /* Squaring the ETO equation also admits p and q with the same sign.
     * Keep roots whose signs are ambiguous under roundoff. */
    return !((p > p_tol && q > q_tol) ||
	(p < -p_tol && q < -q_tol));
}


/**
 * Calculate bounding RPP of elliptical torus
 */
C_DECL int
rt_eto_bbox(struct rt_db_internal *ip, point_t *min, point_t *max, const struct bn_tol *UNUSED(tol))
{
    vect_t P, Nu, w1;	/* for RPP calculation */
    fastf_t f, eto_rc;
    struct rt_eto_internal *tip;
    tip = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(tip);

    /*
     * Compute the bounding RPP planes for a circular eto.
     *
     * Given a circular eto with vertex V, vector N, and radii r and
     * |C|.  A bounding plane with direction vector P will touch the
     * surface of the eto at the points: V +/- [|C| + r * |N x P|] P
     */
    VMOVE(Nu, tip->eto_N);
    VUNITIZE(Nu);		/* z axis of coord sys */
    eto_rc = MAGNITUDE(tip->eto_C);

    /* X */
    VSET(P, 1.0, 0, 0);	/* bounding plane normal */
    VCROSS(w1, Nu, P);	/* for sin(angle N P) */
    f = eto_rc + tip->eto_r * MAGNITUDE(w1);
    VSCALE(w1, P, f);
    f = fabs(w1[X]);
    (*min)[X] = tip->eto_V[X] - f;
    (*max)[X] = tip->eto_V[X] + f;

    /* Y */
    VSET(P, 0, 1.0, 0);	/* bounding plane normal */
    VCROSS(w1, Nu, P);	/* for sin(angle N P) */
    f = eto_rc + tip->eto_r * MAGNITUDE(w1);
    VSCALE(w1, P, f);
    f = fabs(w1[Y]);
    (*min)[Y] = tip->eto_V[Y] - f;
    (*max)[Y] = tip->eto_V[Y] + f;

    /* Z */
    VSET(P, 0, 0, 1.0);	/* bounding plane normal */
    VCROSS(w1, Nu, P);	/* for sin(angle N P) */
    f = eto_rc + tip->eto_r * MAGNITUDE(w1);
    VSCALE(w1, P, f);
    f = fabs(w1[Z]);
    (*min)[Z] = tip->eto_V[Z] - f;
    (*max)[Z] = tip->eto_V[Z] + f;

    return 0;
}


/**
 * Given a pointer to a GED database record, and a transformation
 * matrix, determine if this is a valid eto, and if so, precompute
 * various terms of the formula.
 *
 * Returns -
 * 0 ETO is OK
 * !0 Error in description
 *
 * Implicit return -
 * A struct eto_specific is created, and its address is stored in
 * stp->st_specific for use by rt_eto_shot().
 */
C_DECL int
rt_eto_prep(struct soltab *stp, struct rt_db_internal *ip, struct rt_i *rtip)
{
    struct eto_specific *eto;

    vect_t Au, Bu, Nu;
    fastf_t ch, cv, dh, cos_phi, sin_phi;
    struct rt_eto_internal *tip;

    if (rtip) RT_CK_RTI(rtip);

    tip = (struct rt_eto_internal *)ip->idb_ptr;
    if (!eto_is_valid(tip)) {
	return 1;
    }

    /* Solid is OK, compute constant terms now */
    BU_GET(eto, struct eto_specific);
    stp->st_specific = (void *)eto;

    eto->eto_r = tip->eto_r;
    eto->eto_rd = tip->eto_rd;
    eto->eto_rc = MAGNITUDE(tip->eto_C);

    VMOVE(eto->eto_V, tip->eto_V);
    VMOVE(eto->eto_N, tip->eto_N);
    VMOVE(eto->eto_C, tip->eto_C);
    VMOVE(Nu, tip->eto_N);
    VUNITIZE(Nu);		/* z axis of coord sys */
    bn_vec_ortho(Bu, Nu);	/* x axis */
    VUNITIZE(Bu);
    VCROSS(Au, Nu, Bu);	/* y axis */
    /* get horizontal and vertical components of C and Rd */
    eto_frame_components(eto->eto_C, Nu, &ch, &cv, &cos_phi, &sin_phi);
    dh = eto->eto_rd * cos_phi;
    /* make sure ellipse doesn't overlap itself when revolved */
    if (ch > eto->eto_r || dh > eto->eto_r) {
	bu_log("eto(%s): revolved ellipse overlaps itself\n",
	       stp->st_name);
	return 1;
    }

    eto->ev = fabs(cos_phi);	/* vertical component of Cu */
    eto->eu = sin_phi;		/* horizontal component */
    eto->fu = -eto->ev;
    eto->fv =  eto->eu;

    /* Compute R and invR matrices */
    MAT_IDN(eto->eto_R);
    VMOVE(&eto->eto_R[0], Bu);
    VMOVE(&eto->eto_R[4], Au);
    VMOVE(&eto->eto_R[8], Nu);
    bn_mat_inv(eto->eto_invR, eto->eto_R);

    stp->st_aradius = stp->st_bradius = eto->eto_r + eto->eto_rc;

    if (rt_eto_bbox(ip, &(stp->st_min), &(stp->st_max), &rtip->rti_tol)) return 1;

    return 0;			/* OK */
}


C_DECL void
rt_eto_print(const struct soltab *stp)
{
    const struct eto_specific *eto =
	(struct eto_specific *)stp->st_specific;

    VPRINT("V", eto->eto_V);
    VPRINT("N", eto->eto_N);
    VPRINT("C", eto->eto_C);
    bu_log("r = %f\n", eto->eto_r);
    bu_log("rc = %f\n", eto->eto_rc);
    bu_log("rd = %f\n", eto->eto_rd);
    bn_mat_print("R", eto->eto_R);
    bn_mat_print("invR", eto->eto_invR);
    bu_log("rpp: (%g, %g, %g) to (%g, %g, %g)\n",
	   stp->st_min[X], stp->st_min[Y], stp->st_min[Z],
	   stp->st_max[X], stp->st_max[Y], stp->st_max[Z]);
}


/**
 * Intersect a ray with an eto, where all constant terms have been
 * precomputed by rt_eto_prep().  If an intersection occurs, one or
 * two struct seg(s) will be acquired and filled in.
 *
 * NOTE: All lines in this function are represented parametrically by
 * a point, P(x0, y0, z0) and a direction normal, D = ax + by + cz.
 * Any point on a line can be expressed by one variable 't', where
 *
 * X = a*t + x0,	e.g.,  X = Dx*t + Px
 * Y = b*t + y0,
 * Z = c*t + z0.
 *
 * First, convert the line to the coordinate system of a "stan- dard"
 * eto.  This is a eto which lies in the X-Y plane and circles the
 * origin.  The semimajor axis is C.
 *
 * Then find the equation of that line and the standard eto, which
 * turns out to be a quartic equation in 't'.  Solve the equation
 * using a general polynomial root finder.  Use those values of 't' to
 * compute the points of intersection in the original coordinate
 * system.
 *
 * Returns -
 * 0 MISS
 * >0 HIT
 */
C_DECL int
rt_eto_shot(struct soltab *stp, struct xray *rp, struct application *ap, struct seg *seghead)
{
    struct eto_specific *eto =
	(struct eto_specific *)stp->st_specific;
    struct seg *segp;
    vect_t dprime;		/* D' */
    vect_t pprime;		/* P' */
    vect_t work;		/* temporary vector */
    bn_poly_t C;		/* The final equation */
    bn_complex_t val[4];	/* The complex roots */
    double k[4];		/* The real roots */
    int i;
    int j;
    vect_t cor_pprime;	/* new ray origin */
    fastf_t cor_proj;
    fastf_t A1, A2, A3, A4, A5, A6, A7, A8, B1, B2, B3, C1, C2, C3, D1, term;

    /* Convert vector into the space of the unit eto */
    MAT4X3VEC(dprime, eto->eto_R, rp->r_dir);
    VUNITIZE(dprime);

    VSUB2(work, rp->r_pt, eto->eto_V);
    MAT4X3VEC(pprime, eto->eto_R, work);

    /* normalize distance from eto.  substitute corrected pprime which
     * contains a translation along ray direction to closest approach
     * to vertex of eto.  Translating ray origin along direction of
     * ray to closest pt. to origin of solid's coordinate system, new
     * ray origin is 'cor_pprime'.
     */
    cor_proj = VDOT(pprime, dprime);
    VSCALE(cor_pprime, dprime, cor_proj);
    VSUB2(cor_pprime, pprime, cor_pprime);

    /*
     * NOTE: The following code is based on code in eto.f by ERIM for
     * GIFT.
     *
     * Given a line, finds the equation of the eto in terms of the
     * variable 't'.
     *
     * The equation for the eto is:
     *
     _______                           ________
     / 2    2              2           / 2    2               2
     [Eu(+- \/ x  + y   - R) + Ev z]  + [Fu(+-\/ x  + y   - R) + Fv z ]
     --------------------------------    -------------------------------  = 1
     2                                      2
     Rc                                     Rd
     *
     *                  ^   ^
     *       where Ev = C . N
     *
     *                  ^   ^
     *             Eu = C . A
     *
     *                  ^   ^
     *             Fv = C . A
     *
     *                  ^   ^
     *             Fu =-C . N.
     *
     * First, find X, Y, and Z in terms of 't' for this line, then
     * substitute them into the equation above.
     *
     * Wx = Dx*t + Px, etc.
     *
     * Regrouping coefficients and constants, the equation can then be
     * rewritten as:
     *
     * [A1*sqrt(C1 + C2*t + C3*t^2) + A2 + A3*t]^2 +
     * [B1*sqrt(C1 + C2*t + C3*t^2) + B2 + B3*t]^2 - D1 = 0
     *
     * where, (variables defined in code below)
     */
    A1 = eto->eto_rd * eto->eu;
    B1 = eto->eto_rc * eto->fu;
    C1 = cor_pprime[X] * cor_pprime[X] + cor_pprime[Y] * cor_pprime[Y];
    C2 = 2 * (dprime[X] * cor_pprime[X] + dprime[Y] * cor_pprime[Y]);
    C3 = dprime[X] * dprime[X] + dprime[Y] * dprime[Y];
    A2 = -eto->eto_rd * eto->eto_r * eto->eu + eto->eto_rd * eto->ev * cor_pprime[Z];
    B2 = -eto->eto_rc * eto->eto_r * eto->fu + eto->eto_rc * eto->fv * cor_pprime[Z];
    A3 = eto->eto_rd * eto->ev * dprime[Z];
    B3 = eto->eto_rc * eto->fv * dprime[Z];
    D1 = eto->eto_rc * eto->eto_rc * eto->eto_rd * eto->eto_rd;

    /*
     * Squaring the two terms above and again regrouping coefficients
     * the equation now becomes:
     *
     * A6*t^2 + A5*t + A4 = -(A8*t + A7)*sqrt(C1 + C2*t + C3*t^2)
     *
     * where, (variables defined in code)
     */
    A4 = A1*A1*C1 + B1*B1*C1 + A2*A2 + B2*B2 - D1;
    A5 = A1*A1*C2 + B1*B1*C2 + 2*A2*A3 + 2*B2*B3;
    A6 = A1*A1*C3 + B1*B1*C3 + A3*A3 + B3*B3;
    A7 = 2*(A1*A2 + B1*B2);
    A8 = 2*(A1*A3 + B1*B3);
    term = A6*A6 - A8*A8*C3;

    /*
     * Squaring both sides and subtracting RHS from LHS yields:
     */
    C.dgr=4;
    C.cf[4] = (A4*A4 - A7*A7*C1);			/* t^0 */
    C.cf[3] = (2*A4*A5 - A7*A7*C2 - 2*A7*A8*C1);	/* t^1 */
    C.cf[2] = (2*A4*A6 + A5*A5 - A7*A7*C3 - 2*A7*A8*C2 - A8*A8*C1);	/* t^2 */
    C.cf[1] = (2*A5*A6 - 2*A7*A8*C3 - A8*A8*C2);	/* t^3 */
    C.cf[0] = term;					/* t^4 */
    /* NOTE: End of ERIM based code */

    /* It is known that the equation is 4th order.  Therefore, if the
     * root finder returns other than 4 roots, error.
     */
    if ((i = rt_poly_roots(&C, val, stp->st_dp->d_namep)) != 4) {
	if (i > 0) {
	    bu_log("eto:  rt_poly_roots() 4!=%d\n", i);
	    bn_pr_roots(stp->st_name, val, i);
	} else if (i < 0) {
	    static int reported = 0;
	    bu_log("LIBRT: The root solver failed to converge on a solution for %s\n", stp->st_dp->d_namep);
	    if (!reported) {
		VPRINT("while shooting from:\t", rp->r_pt);
		VPRINT("while shooting at:\t", rp->r_dir);
		bu_log("Additional elliptical torus convergence failure details will be suppressed.\n");
		reported = 1;
	    }
	}
	return 0;		/* MISS */
    }

    /* Only real roots indicate an intersection in real space.
     *
     * Look at each root returned; if the imaginary part is zero or
     * sufficiently close, then use the real part as one value of 't'
     * for the intersections
     */
    for (j = 0, i = 0; j < 4; j++) {
	if (NEAR_ZERO(val[j].im, 0.0001)) {
	    const fastf_t root = val[j].re;
	    if (!eto_root_is_valid(root, A4, A5, A6, A7, A8))
		continue;
	    k[i++] = root;
	}
    }

    /* reverse above translation by adding distance to all 'k' values. */
    for (j = 0; j < i; ++j)
	k[j] -= cor_proj;

    /* Here, 'i' is number of points found */
    switch (i) {
	case 0:
	    return 0;		/* No hit */

	default:
	    bu_log("rt_eto_shot: reduced 4 to %d roots\n", i);
	    bn_pr_roots(stp->st_name, val, 4);
	    return 0;		/* No hit */

	case 2: {
	    /* Sort most distant to least distant. */
	    fastf_t u;
	    if ((u=k[0]) < k[1]) {
		/* bubble larger towards [0] */
		k[0] = k[1];
		k[1] = u;
	    }
	}
	    break;
	case 4: {
	    short n;
	    short lim;

	    /* Inline rt_pnt_sort().  Sorts k[] into descending order. */
	    for (lim = i-1; lim > 0; lim--) {
		for (n = 0; n < lim; n++) {
		    fastf_t u;
		    if ((u=k[n]) < k[n+1]) {
			/* bubble larger towards [0] */
			k[n] = k[n+1];
			k[n+1] = u;
		    }
		}
	    }
	}
	    break;
    }

    /* Now, t[0] > t[npts-1] */
    /* k[1] is entry point, and k[0] is farthest exit point */
    RT_GET_SEG(segp, ap->a_resource);
    segp->seg_stp = stp;
    segp->seg_in.hit_dist = k[1];
    segp->seg_out.hit_dist = k[0];
    segp->seg_in.hit_surfno = 0;
    segp->seg_out.hit_surfno = 0;
    /* Set aside vector for rt_eto_norm() later */
    VJOIN1(segp->seg_in.hit_vpriv, pprime, k[1], dprime);
    VJOIN1(segp->seg_out.hit_vpriv, pprime, k[0], dprime);
    BU_LIST_INSERT(&(seghead->l), &(segp->l));

    if (i == 2)
	return 2;			/* HIT */

    /* 4 points */
    /* k[3] is entry point, and k[2] is exit point */
    RT_GET_SEG(segp, ap->a_resource);
    segp->seg_stp = stp;
    segp->seg_in.hit_dist = k[3];
    segp->seg_out.hit_dist = k[2];
    segp->seg_in.hit_surfno = 0;
    segp->seg_out.hit_surfno = 0;
    VJOIN1(segp->seg_in.hit_vpriv, pprime, k[3], dprime);
    VJOIN1(segp->seg_out.hit_vpriv, pprime, k[2], dprime);
    BU_LIST_INSERT(&(seghead->l), &(segp->l));
    return 4;			/* HIT */
}


/**
 * Vectorized counterpart to rt_eto_shot().
 *
 * Batch-intersect n rays, one seg per ray written into the flat segp[]
 * array (no seg-list allocation).  An eto is a quartic and a ray may
 * pierce it as two disjoint segments (4 real roots); following the
 * rt_tor_vshot() convention the single returned seg spans the OUTER
 * extent (nearest entry to farthest exit).  The polynomial setup and
 * root extraction mirror rt_eto_shot() exactly; hit_vpriv is preserved
 * (hit_surfno=0) for rt_eto_norm().
 */
void
rt_eto_vshot(struct soltab **stp, struct xray **rp, struct seg *segp, int n, struct application *ap)
/* An array of solid pointers */
/* An array of ray pointers */
/* array of segs (results returned) */
/* Number of ray/object pairs */
{
    int idx;

    if (ap) RT_CK_APPLICATION(ap);

    for (idx = 0; idx < n; idx++) {
	struct eto_specific *eto;
	vect_t dprime;		/* D' */
	vect_t pprime;		/* P' */
	vect_t work;		/* temporary vector */
	bn_poly_t C;		/* The final equation */
	bn_complex_t val[4];	/* The complex roots */
	double k[4];		/* The real roots */
	int i, j;
	vect_t cor_pprime;	/* new ray origin */
	fastf_t cor_proj;
	fastf_t A1, A2, A3, A4, A5, A6, A7, A8, B1, B2, B3, C1, C2, C3, D1, term;

	if (stp[idx] == 0) continue;			/* skip this ray */
	segp[idx].seg_stp = (struct soltab *)0;		/* assume MISS */

	eto = (struct eto_specific *)stp[idx]->st_specific;

	/* Convert vector into the space of the unit eto */
	MAT4X3VEC(dprime, eto->eto_R, rp[idx]->r_dir);
	VUNITIZE(dprime);

	VSUB2(work, rp[idx]->r_pt, eto->eto_V);
	MAT4X3VEC(pprime, eto->eto_R, work);

	cor_proj = VDOT(pprime, dprime);
	VSCALE(cor_pprime, dprime, cor_proj);
	VSUB2(cor_pprime, pprime, cor_pprime);

	A1 = eto->eto_rd * eto->eu;
	B1 = eto->eto_rc * eto->fu;
	C1 = cor_pprime[X] * cor_pprime[X] + cor_pprime[Y] * cor_pprime[Y];
	C2 = 2 * (dprime[X] * cor_pprime[X] + dprime[Y] * cor_pprime[Y]);
	C3 = dprime[X] * dprime[X] + dprime[Y] * dprime[Y];
	A2 = -eto->eto_rd * eto->eto_r * eto->eu + eto->eto_rd * eto->ev * cor_pprime[Z];
	B2 = -eto->eto_rc * eto->eto_r * eto->fu + eto->eto_rc * eto->fv * cor_pprime[Z];
	A3 = eto->eto_rd * eto->ev * dprime[Z];
	B3 = eto->eto_rc * eto->fv * dprime[Z];
	D1 = eto->eto_rc * eto->eto_rc * eto->eto_rd * eto->eto_rd;

	A4 = A1*A1*C1 + B1*B1*C1 + A2*A2 + B2*B2 - D1;
	A5 = A1*A1*C2 + B1*B1*C2 + 2*A2*A3 + 2*B2*B3;
	A6 = A1*A1*C3 + B1*B1*C3 + A3*A3 + B3*B3;
	A7 = 2*(A1*A2 + B1*B2);
	A8 = 2*(A1*A3 + B1*B3);
	term = A6*A6 - A8*A8*C3;

	C.dgr=4;
	C.cf[4] = (A4*A4 - A7*A7*C1);			/* t^0 */
	C.cf[3] = (2*A4*A5 - A7*A7*C2 - 2*A7*A8*C1);	/* t^1 */
	C.cf[2] = (2*A4*A6 + A5*A5 - A7*A7*C3 - 2*A7*A8*C2 - A8*A8*C1);	/* t^2 */
	C.cf[1] = (2*A5*A6 - 2*A7*A8*C3 - A8*A8*C2);	/* t^3 */
	C.cf[0] = term;					/* t^4 */

	if ((i = rt_poly_roots(&C, val, stp[idx]->st_dp->d_namep)) != 4) {
	    /* root finder failed / degenerate; treat as MISS (scalar logs) */
	    continue;
	}

	/* Only real roots indicate an intersection in real space. */
	for (j = 0, i = 0; j < 4; j++) {
	    if (NEAR_ZERO(val[j].im, 0.0001)) {
		const fastf_t root = val[j].re;
		if (!eto_root_is_valid(root, A4, A5, A6, A7, A8))
		    continue;
		k[i++] = root;
	    }
	}

	/* reverse above translation by adding distance to all 'k' values. */
	for (j = 0; j < i; ++j)
	    k[j] -= cor_proj;

	if (i != 2 && i != 4)
	    continue;		/* 0 (or reduced) roots -> MISS */

	/* Sort k[] into descending order (k[0] = farthest, k[i-1] = nearest). */
	{
	    short lim, m;
	    for (lim = (short)i - 1; lim > 0; lim--) {
		for (m = 0; m < lim; m++) {
		    if (k[m] < k[m+1]) {
			fastf_t u = k[m];
			k[m] = k[m+1];
			k[m+1] = u;
		    }
		}
	    }
	}

	/* Outer span: nearest entry k[i-1], farthest exit k[0]. */
	segp[idx].seg_stp = stp[idx];
	segp[idx].seg_in.hit_magic = RT_HIT_MAGIC;
	segp[idx].seg_in.hit_dist = k[i-1];
	segp[idx].seg_in.hit_surfno = 0;
	VJOIN1(segp[idx].seg_in.hit_vpriv, pprime, k[i-1], dprime);
	segp[idx].seg_out.hit_magic = RT_HIT_MAGIC;
	segp[idx].seg_out.hit_dist = k[0];
	segp[idx].seg_out.hit_surfno = 0;
	VJOIN1(segp[idx].seg_out.hit_vpriv, pprime, k[0], dprime);
    }
}


/**
 * Compute the normal to the eto, given a point on the eto centered at
 * the origin on the X-Y plane.  The gradient of the eto at that point
 * is in fact the normal vector, which will have to be given unit
 * length.  To make this useful for the original eto, it will have to
 * be rotated back to the orientation of the original eto.  The
 * equation for the eto is:
 *
 *            _______                           ________
 *           / 2    2              2           / 2    2               2
 *  [Eu(+- \/ x  + y   - R) + Ev z]  + [Fu(+-\/ x  + y   - R) + Fv z ]
 * --------------------------------    -------------------------------  = 1
 *               2                                      2
 *             Rc                                     Rd
 *
 * The normal is the gradient of f(x, y, z) = 0 or
 *
 * (df/dx, df/dy, df/dz)
 */
C_DECL void
rt_eto_norm(struct hit *hitp, struct soltab *stp, struct xray *rp)
{
    struct eto_specific *eto =
	(struct eto_specific *)stp->st_specific;
    fastf_t sqrt_x2y2, efact, ffact, xcomp, ycomp, zcomp;
    vect_t normp;

    VJOIN1(hitp->hit_point, rp->r_pt, hitp->hit_dist, rp->r_dir);

    sqrt_x2y2 = sqrt(hitp->hit_vpriv[X] * hitp->hit_vpriv[X]
		     + hitp->hit_vpriv[Y] * hitp->hit_vpriv[Y]);

    efact = 2 * eto->eto_rd * eto->eto_rd * (eto->eu *
					     (sqrt_x2y2 - eto->eto_r) + eto->ev * hitp->hit_vpriv[Z]);

    ffact = 2 * eto->eto_rc * eto->eto_rc * (eto->fu *
					     (sqrt_x2y2 - eto->eto_r) + eto->fv * hitp->hit_vpriv[Z]);

    xcomp = (efact * eto->eu + ffact * eto->fu) / sqrt_x2y2;

    ycomp = hitp->hit_vpriv[Y] * xcomp;
    xcomp = hitp->hit_vpriv[X] * xcomp;
    zcomp = efact * eto->ev + ffact * eto->fv;

    VSET(normp, xcomp, ycomp, zcomp);
    VUNITIZE(normp);
    MAT3X3VEC(hitp->hit_normal, eto->eto_invR, normp);
}


/**
 * Return the curvature of the eto.
 */
C_DECL void
rt_eto_curve(struct curvature *cvp, struct hit *hitp, struct soltab *stp)
{
    fastf_t a, b, ch, cv, dh, dv, cos_phi, sin_phi, k_circ, k_ell, rad, xp,
	yp1, yp2, work;
    struct eto_specific *eto =
	(struct eto_specific *)stp->st_specific;
    vect_t Cp, Dp, Hit_Ell, Nu, Radius, Ru;

    a = eto->eto_rc;
    b = eto->eto_rd;
    VMOVE(Nu, eto->eto_N);
    VUNITIZE(Nu);

    /* take elliptical slice of eto at hit point */
    VSET(Ru, hitp->hit_vpriv[X], hitp->hit_vpriv[Y], 0.);
    VUNITIZE(Ru);
    VSCALE(Radius, Ru, eto->eto_r);

    /* get horizontal and vertical components of C and Rd */
    eto_frame_components(eto->eto_C, Nu, &ch, &cv, &cos_phi, &sin_phi);
    dv = eto->eto_rd * sin_phi;
    dh = -eto->eto_rd * cos_phi;

    /* build coord system for ellipse: x, y directions are Dp, Cp */
    VCOMB2(Cp, ch, Ru, cv, Nu);
    VCOMB2(Dp, dh, Ru, dv, Nu);
    VUNITIZE(Cp);
    VUNITIZE(Dp);

    /* put hit point in cross sectional coordinates */
    VSUB2(Hit_Ell, hitp->hit_vpriv, Radius);
    xp = VDOT(Hit_Ell, Dp);
    /* yp = VDOT(Hit_Ell, Cp); */

    /* calculate curvature along ellipse */
    /* k = y'' / (1 + y'^2) ^ 3/2 */
    rad = 1.0 / sqrt(1.0 - xp*xp/(a*a));
    yp1 = -b/(a*a)*xp*rad;
    yp2 = -b/(a*a)*rad*(xp*xp*rad*rad + 1.);
    work = 1 + yp1*yp1;
    k_ell = yp2 / (work*sqrt(work));

    /* calculate curvature along radial circle */
    k_circ = -1.0 / MAGNITUDE(Radius);

    if (fabs(k_ell) < fabs(k_circ)) {
	/* use 1st deriv for principle dir of curvature */
	VCOMB2(cvp->crv_pdir, xp, Dp, yp1, Cp);
	cvp->crv_c1 = k_ell;
	cvp->crv_c2 = k_circ;
    } else {
	VCROSS(cvp->crv_pdir, hitp->hit_normal, Radius);
	cvp->crv_c1 = k_circ;
	cvp->crv_c2 = k_ell;
    }
    VUNITIZE(cvp->crv_pdir);
}


C_DECL void
rt_eto_uv(struct application *ap, struct soltab *stp, struct hit *hitp, struct uvcoord *uvp)
{
    fastf_t horz, theta_u, theta_v, vert;
    vect_t Hit_Ell, Nu, Radius, Ru;

    struct eto_specific *eto =
	(struct eto_specific *)stp->st_specific;

    if (ap) RT_CK_APPLICATION(ap);

    /* take elliptical slice of eto at hit point */
    VSET(Ru, hitp->hit_vpriv[X], hitp->hit_vpriv[Y], 0.);
    VUNITIZE(Ru);
    VSCALE(Radius, Ru, eto->eto_r);
    /* put cross sectional ellipse at origin */
    VSUB2(Hit_Ell, hitp->hit_vpriv, Radius);

    /* find angle between Ru and Hit_Ell
       (better for circle than ellipse...) */
    VMOVE(Nu, eto->eto_N);
    VUNITIZE(Nu);
    vert = VDOT(Hit_Ell, Nu);
    horz = VDOT(Hit_Ell, Ru);
    theta_u = atan2(vert, -horz);	/* tuck seam on eto inner diameter */

    /* find angle between hitp and x axis */
    theta_v = atan2(hitp->hit_vpriv[Y], hitp->hit_vpriv[X]);

    /* normalize to [0, 2pi] */
    if (theta_u < 0.)
	theta_u += M_2PI;
    if (theta_v < 0.)
	theta_v += M_2PI;

    /* normalize to [0, 1] */
    uvp->uv_u = theta_u/M_2PI;
    uvp->uv_v = theta_v/M_2PI;
    uvp->uv_du = uvp->uv_dv = 0;
}


C_DECL void
rt_eto_free(struct soltab *stp)
{
    struct eto_specific *eto =
	(struct eto_specific *)stp->st_specific;

    BU_PUT(eto, struct eto_specific);
}


/**
 * Approximate one fourth (1st quadrant) of an ellipse with line
 * segments.  The initial single segment is broken at the point
 * farthest from the ellipse if that point is not already within the
 * distance and normal error tolerances.  The two resulting segments
 * are passed recursively to this routine until each segment is within
 * tolerance.
 *
 * min_chord_sq is the square of the minimum permitted chord length.
 * Subdivision stops when the chord shrinks below this floor regardless
 * of the dist/normal conditions.
 *
 * NOTE on the normal (angle) check: the norm_ell formula
 * (b²·p[Y], a²·p[X]) computes a vector that does NOT correspond to
 * the outward ellipse normal (which would be (a²·p[X], b²·p[Y])).
 * As a result, theta (the angle between norm_line and norm_ell) is
 * geometrically close to π/2 or larger at nearly every point on the
 * first quadrant, so the angle condition "theta > ntol" fires for
 * ANY ntol < π/2.  In practice this means the angle condition alone
 * would recurse to min_chord_sq everywhere — generating thousands of
 * extra near-coincident points — regardless of the desired mesh density.
 *
 * The distance condition (dist > dtol) is therefore the SOLE
 * subdivision criterion used here.  The ntol norm tolerance is already
 * accounted for by the caller: rt_eto_tess computes dtol as the
 * sagitta that corresponds to ntol on the largest cross-section
 * semi-axis, so the distance check fires at exactly the right angular
 * density without the broken angle formula.  The min_chord_sq floor
 * (derived from the caller's tol->dist so that no two generated points
 * can land within NMG's coincidence threshold of each other) is the
 * final backstop against runaway near the axis tips.
 */
static int
make_ellipse4(struct rt_pnt_node *pts, fastf_t a, fastf_t b, fastf_t dtol, fastf_t ntol, size_t recursions, fastf_t min_chord_sq)
{
    fastf_t dist, intr, m;
    int n;
    point_t mpt, p0, p1;
    struct rt_pnt_node *newpt;

    /* ntol is kept in the signature for historical compatibility (the
     * plot path passes it) but is NOT used to drive recursion — see the
     * comment on the distance-only subdivision decision below. */
    (void)ntol;

    /* arbitrary limit */
    static const size_t MAX_RECURSIONS = 2048;

    /* endpoints of segment approximating ellipse */
    VMOVE(p0, pts->p);
    VMOVE(p1, pts->next->p);

    /* Stop subdividing once the chord falls below the minimum length.
     * This is the primary guard against runaway recursion near ellipse
     * tips where the distance formula produces unreliable results. */
    if (DIST_PNT_PNT_SQ(p0, p1) <= min_chord_sq)
	return 0;

    /* slope and intercept of segment */
    m = (p1[X] - p0[X]) / (p1[Y] - p0[Y]);
    intr = p0[X] - m * p0[Y];
    /* point on ellipse with max dist between ellipse and line */
    mpt[Y] = a / sqrt(b*b / (m*m*a*a) + 1);
    mpt[X] = b * sqrt(1 - mpt[Y] * mpt[Y] / (a*a));
    mpt[Z] = 0;
    /* max distance between that point and line */
    dist = fabs(m * mpt[Y] - mpt[X] + intr) / sqrt(m * m + 1);
    /* Split segment at widest point if the chord-to-ellipse sagitta
     * exceeds the distance tolerance.  The angle-based check
     * (theta0/theta1 > ntol) has been intentionally removed: the
     * norm_ell formula (b²Y, a²X) does not compute the outward ellipse
     * normal — it computes something closer to the tangent — so the
     * resulting theta is always ≥ π/2 for well-approximated segments
     * and the condition fires everywhere, driving runaway recursion to
     * min_chord_sq regardless of mesh quality.  The ntol tolerance is
     * instead encoded in dtol by the caller (rt_eto_tess computes dtol
     * as the sagitta corresponding to ntol on the largest semi-axis)
     * so the distance check alone produces a norm-governed mesh. */
    if (dist > dtol && recursions++ < MAX_RECURSIONS) {
	/* split segment */
	BU_ALLOC(newpt, struct rt_pnt_node);
	VMOVE(newpt->p, mpt);
	newpt->next = pts->next;
	pts->next = newpt;
	/* keep track of number of pts added */
	n = 1;
	/* recurse on first new segment */
	n += make_ellipse4(pts, a, b, dtol, ntol, recursions, min_chord_sq);
	/* recurse on second new segment */
	n += make_ellipse4(newpt, a, b, dtol, ntol, recursions, min_chord_sq);
    } else
	n  = 0;
    return n;
}


/**
 * Return pointer an array of points approximating an ellipse with
 * semi-major and semi-minor axes a and b.  The line segments fall
 * within the normal and distance tolerances of ntol and dtol.
 *
 * tol_dist is the caller's geometric coincidence threshold (tol->dist).
 * It is used as an additional floor for the minimum chord length so
 * that no two generated points can be closer than tol_dist in 3D and
 * thereby appear coincident to NMG routines (e.g. nmg_fu_planeeqn).
 */
static point_t *
make_ellipse(int *n, fastf_t a, fastf_t b, fastf_t dtol, fastf_t ntol,
	     fastf_t tol_dist)
{
    int i;
    point_t *ell;
    struct rt_pnt_node *ell_quad, *oldpos, *pos;
    fastf_t min_chord, min_chord_sq;

    /* Minimum chord: use prim_min_abs_tol() for normal-size shapes, or
     * 1% of the bounding-box diagonal (2 * longer semi-axis) for very
     * small shapes (bbox_diag < 1 mm).  This matches the logic used by
     * primitive_clamp_tess_tol() so that the env-var override
     * RT_PRIM_MIN_ABS_TOL is honoured here too.
     *
     * Critically, the floor is also raised to tol_dist (the caller's
     * NMG coincidence threshold, i.e. tol->dist).  The angle check in
     * make_ellipse4 has a known anomaly near the ellipse axis tips where
     * the computed theta stays near π regardless of chord length, so
     * recursion continues all the way to min_chord_sq.  Without this
     * floor the generated points can pile up within tol->dist of each
     * other and then fail nmg_fu_planeeqn with "Cannot find three
     * distinct vertices".  Using max(prim_min_abs_tol(), tol_dist)
     * guarantees that all generated cross-section points are at least
     * tol_dist apart in 3D (since Dp and Cp are unit orthogonal vectors). */
    {
	fastf_t bbox_diag_cs = 2.0 * (a > b ? a : b);
	if (bbox_diag_cs > SMALL_FASTF && bbox_diag_cs < 1.0)
	    min_chord = bbox_diag_cs * 0.01;
	else
	    min_chord = prim_min_abs_tol();
    }
    if (min_chord < BN_TOL_DIST)
	min_chord = BN_TOL_DIST;
    if (tol_dist > min_chord)
	min_chord = tol_dist;
    min_chord_sq = min_chord * min_chord;

    BU_ALLOC(ell_quad, struct rt_pnt_node);
    VSET(ell_quad->p, b, 0., 0.);

    BU_ALLOC(ell_quad->next, struct rt_pnt_node);
    VSET(ell_quad->next->p, 0., a, 0.);
    ell_quad->next->next = NULL;

    *n = make_ellipse4(ell_quad, a, b, dtol, ntol, 0, min_chord_sq);
    ell = (point_t *)bu_malloc(4*(*n+1)*sizeof(point_t), "make_ellipse pts");

    /* put 1st quad of ellipse into an array */
    pos = ell_quad;
    for (i = 0; i < *n+2; i++) {
	VMOVE(ell[i], pos->p);
	oldpos = pos;
	pos = pos->next;
	bu_free((char *)oldpos, "rt_pnt_node");
    }
    /* mirror 1st quad to make 2nd */
    for (i = (*n+1)+1; i < 2*(*n+1); i++) {
	VMOVE(ell[i], ell[(*n*2+2)-i]);
	ell[i][X] = -ell[i][X];
    }
    /* mirror 2nd quad to make 3rd */
    for (i = 2*(*n+1); i < 3*(*n+1); i++) {
	VMOVE(ell[i], ell[i-(*n*2+2)]);
	ell[i][X] = -ell[i][X];
	ell[i][Y] = -ell[i][Y];
    }
    /* mirror 3rd quad to make 4th */
    for (i = 3*(*n+1); i < 4*(*n+1); i++) {
	VMOVE(ell[i], ell[i-(*n*2+2)]);
	ell[i][X] = -ell[i][X];
	ell[i][Y] = -ell[i][Y];
    }
    *n = 4*(*n + 1);
    return ell;
}

/* Calculate axis vectors for the circular contour which shows the extent of
 * the vector with the given projection onto A.
 */
static void
eto_contour_axes(
	vect_t contour_A,
	vect_t contour_B,
	vect_t eto_A,
	vect_t eto_B,
	fastf_t proj_A)
{
    fastf_t c;

    c = 1.0 + proj_A / MAGNITUDE(eto_A);
    VSCALE(contour_A, eto_A, c);
    VSCALE(contour_B, eto_B, c);
}

static int
eto_ellipse_points(
	vect_t ellipse_A,
	vect_t ellipse_B,
	fastf_t point_spacing)
{
    fastf_t avg_radius, circumference;

    avg_radius = (MAGNITUDE(ellipse_A) + MAGNITUDE(ellipse_B)) / 2.0;
    circumference = M_2PI * avg_radius;

    return circumference / point_spacing;
}

C_DECL int
rt_eto_adaptive_plot(struct bu_list *vhead, struct rt_db_internal *ip, const struct bn_tol *tol, const struct bview *v, fastf_t s_size)
{
    struct rt_eto_internal *eto;
    fastf_t radian, radian_step;
    vect_t ellipse_A, ellipse_B, contour_A, contour_B, I, J;
    vect_t center, eto_V, eto_A, eto_B;
    fastf_t mag_ai, mag_aj, mag_bi, mag_bj;
    int i, num_cross_sections, points_per_ellipse;

    BU_CK_LIST_HEAD(vhead);
    RT_CK_DB_INTERNAL(ip);
    struct bu_list *vlfree = &rt_vlfree;

    eto = (struct rt_eto_internal *)ip->idb_ptr;
    if (!eto_is_valid(eto)) {
	return -1;
    }

    fastf_t point_spacing = solid_point_spacing(v, s_size);

    VMOVE(eto_V, eto->eto_V);

    VMOVE(ellipse_A, eto->eto_C);

    /* We want to be able to plot any of the ellipses that result from
     * intersecting the eto with a plane containing N. The center point of any
     * such ellipse lies on a vector (R) orthogonal to N, so we can think of
     * the ellipse as lying in a vector space formed by the unit component
     * vectors I and J which correspond to to R and N respectively.
     *
     * The A and B axis vectors of the ellipse can then be expressed as a
     * combination of I and J:
     *
     *     A = (ai)I + (aj)J
     *     B = (bi)I + (bj)J
     *
     * The scalars ai, aj, bi, and bj are the scalar projections of A onto I,
     * A onto J,and B onto I, and B onto J respectively.
     */
    VMOVE(J, eto->eto_N);
    VUNITIZE(J);

    eto_frame_components(ellipse_A, J, &mag_ai, &mag_aj, NULL, NULL);
    VJOIN1(I, ellipse_A, -mag_aj, J);
    if (MAGNITUDE(I) <= SMALL_FASTF)
	bn_vec_ortho(I, J);
    VUNITIZE(I);

    VSCALE(eto_A, I, eto->eto_r);
    VCROSS(eto_B, J, I);
    VUNITIZE(eto_B);
    VSCALE(eto_B, eto_B, eto->eto_r);

    /* The minor cross-section axis lies in the radial/normal plane and is
     * perpendicular to C.  Constructing it from scalar components remains
     * defined when C is exactly parallel to N, unlike C x (C x N). */
    VCOMB2(ellipse_B, mag_aj, I, -mag_ai, J);
    VUNITIZE(ellipse_B);
    VSCALE(ellipse_B, ellipse_B, eto->eto_rd);
    mag_bi = VDOT(ellipse_B, I);
    mag_bj = VDOT(ellipse_B, J);


    /* plot elliptical contour showing extent of ellipse +A/-A */
    eto_contour_axes(contour_A, contour_B, eto_A, eto_B, mag_ai);

    points_per_ellipse = eto_ellipse_points(contour_A, contour_B, point_spacing);

    if (points_per_ellipse < 6) {
	points_per_ellipse = 6;
    }

    VJOIN1(center, eto_V, mag_aj, J);
    plot_ellipse(vlfree, vhead, center, contour_A,
		contour_B, points_per_ellipse);

    eto_contour_axes(contour_A, contour_B, eto_A, eto_B, -mag_ai);
    VJOIN1(center, eto_V, -mag_aj, J);
    plot_ellipse(vlfree, vhead, center, contour_A,
		contour_B, points_per_ellipse);

    /* plot elliptical contour showing extent of ellipse +B/-B */
    eto_contour_axes(contour_A, contour_B, eto_A, eto_B, mag_bi);

    points_per_ellipse = eto_ellipse_points(contour_A, contour_B, point_spacing);

    if (points_per_ellipse < 6) {
	points_per_ellipse = 6;
    }

    VJOIN1(center, eto_V, mag_bj, J);
    plot_ellipse(vlfree, vhead, center, contour_A,
		contour_B, points_per_ellipse);

    eto_contour_axes(contour_A, contour_B, eto_A, eto_B, -mag_bi);
    VJOIN1(center, eto_V, -mag_bj, J);
    plot_ellipse(vlfree, vhead, center, contour_A,
		contour_B, points_per_ellipse);

    /* draw elliptical radial cross sections */
    num_cross_sections = primitive_curve_count(ip, tol, v->gv_s->curve_scale, s_size);

    if (num_cross_sections < 3) {
	num_cross_sections = 3;
    }

    points_per_ellipse = eto_ellipse_points(eto_A, eto_B, point_spacing);

    if (points_per_ellipse < 6) {
	points_per_ellipse = 6;
    }

    radian_step = M_2PI / num_cross_sections;
    radian = 0;
    for (i = 0; i < num_cross_sections; ++i) {
	ellipse_point_at_radian(center, eto->eto_V, eto_A, eto_B, radian);

	VMOVE(I, center);
	VJOIN1(I, I, -1.0, eto->eto_V);
	VUNITIZE(I);

	VCOMB2(ellipse_A, mag_ai, I, mag_aj, J);
	VCOMB2(ellipse_B, mag_bi, I, mag_bj, J);

	plot_ellipse(vlfree, vhead, center, ellipse_A,
		    ellipse_B, points_per_ellipse);

	radian += radian_step;
    }

    return 0;
}

/**
 * The ETO has the following input fields:
 *
 * eto_V V from origin to center
 * eto_r Radius scalar
 * eto_N Normal to plane of eto
 * eto_C Semimajor axis (vector) of eto cross section
 * eto_rd Semiminor axis length (scalar) of eto cross section
 */
C_DECL int
rt_eto_plot(struct bu_list *vhead, struct rt_db_internal *ip, const struct bg_tess_tol *ttol, const struct bn_tol *UNUSED(tol), const struct bview *UNUSED(info))
{
    fastf_t a, b;	/* axis lengths of ellipse */
    fastf_t ang, ch, cv, dh, dv, cos_phi, sin_phi, ntol, dtol, theta;
    fastf_t *eto_ells;
    int i, j, npts, nells;
    point_t *ell;	/* array of ellipse points */
    point_t Ell_V;	/* vertex of an ellipse */
    struct rt_eto_internal *tip;
    vect_t Au, Bu, Nu, Cp, Dp, Xu;

    BU_CK_LIST_HEAD(vhead);
    RT_CK_DB_INTERNAL(ip);

    struct bu_list *vlfree = &rt_vlfree;
    tip = (struct rt_eto_internal *)ip->idb_ptr;
    if (!eto_is_valid(tip)) {
	return -1;
    }

    a = MAGNITUDE(tip->eto_C);
    b = tip->eto_rd;

    if (tip->eto_r < b) {
	dtol = primitive_get_absolute_tolerance(ttol, 2.0 * tip->eto_r);
    } else {
	dtol = primitive_get_absolute_tolerance(ttol, 2.0 * b);
    }

    /* To ensure normal tolerance, remain below this angle.
     * Clamp to the minimum norm tolerance to prevent excessively dense plots. */
    if (ttol->norm > 0.0) {
	fastf_t min_ntol = prim_min_norm_tol();
	ntol = (ttol->norm < min_ntol) ? min_ntol : ttol->norm;
	if (ttol->norm < min_ntol)
	    bu_log("Warning: eto plot norm tolerance clamped from %g rad to %g rad "
		   "to prevent excessively dense plot\n", ttol->norm, ntol);
    } else
	/* tolerate everything */
	ntol = M_PI;

    /* Clamp dtol for the cross-section ellipse using the ellipse bbox diagonal.
     * This honours the prim_min_abs_tol() / RT_PRIM_MIN_ABS_TOL override and
     * uses 1% of bbox diagonal for very small shapes (< 1 mm). */
    {
	fastf_t bbox_cs = 2.0 * (a > b ? a : b);
	primitive_clamp_tess_tol(&dtol, &ntol, bbox_cs);
    }

    /* (x, y) coords for an ellipse.  For plot (wireframe) there is no
     * bn_tol available; use BN_TOL_DIST as a conservative chord floor. */
    ell = make_ellipse(&npts, a, b, dtol, ntol, BN_TOL_DIST);
    /* generate coordinate axes */
    VMOVE(Nu, tip->eto_N);
    VUNITIZE(Nu);			/* z axis of coord sys */
    bn_vec_ortho(Bu, Nu);		/* x axis */
    VUNITIZE(Bu);
    VCROSS(Au, Nu, Bu);		/* y axis */

    /* number of segments required in eto circles.
     * Re-clamp dtol using the full eto bbox diagonal before computing ring count. */
    {
	fastf_t ntol_dummy = M_PI;
	fastf_t bbox_diag = 2.0 * (tip->eto_r + a);
	primitive_clamp_tess_tol(&dtol, &ntol_dummy, bbox_diag);
    }
    nells = rt_num_circular_segments(dtol, tip->eto_r);
    theta = M_2PI / nells;	/* put ellipse every theta rads */
    /* get horizontal and vertical components of C and Rd */
    eto_frame_components(tip->eto_C, Nu, &ch, &cv, &cos_phi, &sin_phi);
    dv = tip->eto_rd * sin_phi;
    dh = -tip->eto_rd * cos_phi;

    /* make sure ellipse doesn't overlap itself when revolved */
    if (ch > tip->eto_r || dh > tip->eto_r) {
	bu_log("eto_plot: revolved ellipse overlaps itself\n");
	return -1;
    }

    /* get memory for nells ellipses */
    eto_ells = (fastf_t *)bu_malloc(nells * npts * sizeof(point_t), "ells[]");

    /* place each ellipse properly to make eto */
    for (i = 0, ang = 0.; i < nells; i++, ang += theta) {
	/* direction of current ellipse */
	VCOMB2(Xu, cos(ang), Bu, sin(ang), Au);
	VUNITIZE(Xu);
	/* vertex of ellipse */
	VJOIN1(Ell_V, tip->eto_V, tip->eto_r, Xu);
	/* coord system for ellipse: x, y directions are Dp, Cp */
	VCOMB2(Cp, ch, Xu, cv, Nu);
	VCOMB2(Dp, dh, Xu, dv, Nu);
	VUNITIZE(Cp);
	VUNITIZE(Dp);

/* convert 2D address to index into 1D array */
#define ETO_PT(www, lll)	((((www)%nells)*npts)+((lll)%npts))
#define ETO_PTA(ww, ll)	(&eto_ells[ETO_PT(ww, ll)*3])
#define ETO_NMA(ww, ll)	(norms[ETO_PT(ww, ll)])

	/* make ellipse */
	for (j = 0; j < npts; j++) {
	    VJOIN2(ETO_PTA(i, j),
		   Ell_V, ell[j][X], Dp, ell[j][Y], Cp);
	}
    }

    /* draw ellipses */
    for (i = 0; i < nells; i++) {
	BV_ADD_VLIST(vlfree, vhead, ETO_PTA(i, npts-1), BV_VLIST_LINE_MOVE);
	for (j = 0; j < npts; j++)
	    BV_ADD_VLIST(vlfree, vhead, ETO_PTA(i, j), BV_VLIST_LINE_DRAW);
    }

    /* draw connecting circles */
    for (i = 0; i < npts; i++) {
	BV_ADD_VLIST(vlfree, vhead, ETO_PTA(nells-1, i), BV_VLIST_LINE_MOVE);
	for (j = 0; j < nells; j++)
	    BV_ADD_VLIST(vlfree, vhead, ETO_PTA(j, i), BV_VLIST_LINE_DRAW);
    }

    bu_free((char *)eto_ells, "ells[]");
    return 0;
}


C_DECL int
rt_eto_tess(struct nmgregion **r, struct model *m, struct rt_db_internal *ip, const struct bg_tess_tol *ttol, const struct bn_tol *tol)
{
    fastf_t a, b;	/* axis lengths of ellipse */
    fastf_t eto_r_eff;	/* effective rotation radius (fabs of eto_r) */
    fastf_t ang, ch, cv, dh, dv, cos_phi, sin_phi, ntol, dtol, theta;
    fastf_t *eto_ells = NULL;
    int i, j, k, nfaces, npts, nells;
    point_t *ell = NULL;	/* array of ellipse points */
    point_t Ell_V;	/* vertex of an ellipse */
    struct rt_eto_internal *tip;
    struct shell *s;
    struct vertex **verts = NULL;
    struct faceuse **faces = NULL;
    struct vertex **vertp[3];
    int *vid = NULL;	/* canonical vertex index map for self-intersecting case */
    vect_t Au, Bu, Nu, Cp, Dp, Xu;
    vect_t *norms = NULL;	/* normal vectors for each vertex */
    int fail = 0;

    RT_CK_DB_INTERNAL(ip);
    BG_CK_TESS_TOL(ttol);
    BN_CK_TOL(tol);
    tip = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(tip);

    a = MAGNITUDE(tip->eto_C);
    b = tip->eto_rd;

    /* Accept negative eto_r by using its absolute value: revolving the
     * ellipse at radius |eto_r| vs -|eto_r| produces the same surface
     * because the revolution covers a full 2*pi.                        */
    if (tip->eto_r < 0.0) {
	bu_log("rt_eto_tess: eto_r (%g) is negative; using |eto_r| = %g\n",
	       tip->eto_r, -tip->eto_r);
	eto_r_eff = -tip->eto_r;
    } else {
	eto_r_eff = tip->eto_r;
    }

    if (NEAR_ZERO(eto_r_eff, 0.0001) || NEAR_ZERO(b, 0.0001)
	|| NEAR_ZERO(a, 0.0001)) {
	bu_log("eto_tess: r, rd, or rc zero length\n");
	fail = (-2);
	goto failure;
    }

    /* ---------------------------------------------------------------
     * Tolerance classification and segment-count computation.
     *
     * Three modes:
     *   abs_or_rel_set  – ttol->abs or ttol->rel is active.  Derive a
     *                     distance tolerance (dtol) and use it as the
     *                     primary driver; ntol bumps the count if needed.
     *   norm_set only   – Only ttol->norm is active.  Skip the hidden
     *                     10 % rel fallback from primitive_get_absolute_-
     *                     tolerance().  Let ntol govern both the cross-
     *                     section subdivision and the ring count.
     *   neither set     – Truly "no tolerance": use the 10 % rel fallback
     *                     for a backward-compatible coarse mesh.
     *
     * Explosion guard for tight norm settings
     * ----------------------------------------
     * Unboundedly tight norm values (e.g. 0.001 rad) would produce
     * thousands of segments per circle.  Two independent guards prevent
     * this in ALL modes:
     *
     *   (A) ntol is hard-clamped to prim_min_norm_tol() (default
     *       π/3600 ≈ 0.05°) immediately after it is read from ttol.
     *       This is the primary quantitative cap; it bounds nells to at
     *       most ⌈π / prim_min_norm_tol()⌉ + 1 ≈ 3601 rings.
     *
     *   (B) primitive_clamp_tess_tol() is called on dtol (and ntol,
     *       already guarded) in every path – including the norm-only
     *       path where dtol is a large sentinel – providing defence-in-
     *       depth and consistent logging if the env-var floor is violated.
     *
     *   (C) make_ellipse4 itself enforces a min_chord_sq floor that stops
     *       recursion when the chord shrinks below a safe threshold near
     *       the ellipse axis tips, regardless of ntol.
     * --------------------------------------------------------------- */
    {
	int abs_or_rel_set = (ttol->abs > 0.0 ||
			      (ttol->rel > 0.0 && ttol->rel < 1.0));
	int norm_set = (ttol->norm > 0.0);

	/* ------ (A) norm tolerance – primary explosion guard -------- */
	if (norm_set) {
	    fastf_t min_ntol = prim_min_norm_tol();
	    ntol = (ttol->norm < min_ntol) ? min_ntol : ttol->norm;
	    if (ttol->norm < min_ntol)
		bu_log("Warning: eto tessellation norm tolerance clamped from %g rad to %g rad "
		       "to prevent excessively dense mesh\n", ttol->norm, ntol);
	} else {
	    ntol = M_PI;	/* tolerate everything */
	}

	/* ------ cross-section dtol ---------------------------------- */
	{
	    fastf_t bbox_cs = 2.0 * (a > b ? a : b);

	    if (abs_or_rel_set || !norm_set) {
		/* abs/rel is set, or truly "no tolerance": derive dtol from
		 * the standard helper (applies 10 % rel fallback when needed). */
		if (eto_r_eff < b)
		    dtol = primitive_get_absolute_tolerance(ttol, 2.0 * eto_r_eff);
		else
		    dtol = primitive_get_absolute_tolerance(ttol, 2.0 * b);
	    } else {
		/* norm-only: derive dtol from the sagitta that corresponds to
		 * angular step ntol on the maximum ellipse semi-axis.
		 *
		 * For a circular arc of radius R and angular step θ the
		 * chord-to-arc sagitta is R*(1-cos(θ/2)).  Using
		 * R = max(a, b) and θ = ntol gives a dtol that is geometrically
		 * consistent with the norm tolerance: the distance and angle
		 * conditions in make_ellipse4 fire at the same angular resolution
		 * on a circle of that radius, keeping the mesh resolution norm-
		 * governed without allowing runaway recursion at ellipse tips.
		 *
		 * Contrast with the old sentinel (a+b+1): the sentinel left the
		 * distance condition dormant, so near the axis tips where the
		 * ellipse tangent swings sharply the angle condition fired
		 * repeatedly all the way down to min_chord_sq, generating
		 * thousands of near-coincident points and an NMG failure. */
		fastf_t r_max = (a > b) ? a : b;
		dtol = r_max * (1.0 - cos(ntol * 0.5));
		if (dtol < BN_TOL_DIST)
		    dtol = BN_TOL_DIST;
	    }

	    /* (B) Defence-in-depth: clamp dtol and ntol against the
	     * cross-section bbox.  For the norm-only sagitta-derived dtol
	     * this catches the case where ntol is so tight that the sagitta
	     * undercuts the absolute minimum tessellation resolution.  For
	     * ntol already at the prim_min_norm_tol() floor the clamp is a
	     * no-op.  In both cases this call provides a consistent
	     * second-pass guard and emits the standard warning if either
	     * value is below its floor for any reason. */
	    primitive_clamp_tess_tol(&dtol, &ntol, bbox_cs);
	}

	/* (x, y) coords for cross-section ellipse.
	 * In abs/rel mode: dtol is the clamped distance tolerance; ntol
	 *   bumps subdivision where the surface curves sharply.
	 * In norm-only mode: dtol is the sagitta derived from ntol and
	 *   max(a,b), so both conditions fire at the same angular resolution
	 *   and the mesh is norm-governed without tip-runaway risk.
	 *
	 * tol->dist is passed so make_ellipse can set its min_chord floor
	 * high enough that no two points end up within NMG's coincidence
	 * threshold of each other (see make_ellipse comment for details). */
	ell = make_ellipse(&npts, a, b, dtol, ntol, tol->dist);

	/* generate coordinate axes */
	VMOVE(Nu, tip->eto_N);
	VUNITIZE(Nu);			/* z axis of coord sys */
	bn_vec_ortho(Bu, Nu);		/* x axis */
	VUNITIZE(Bu);
	VCROSS(Au, Nu, Bu);		/* y axis */

	/* ------ ring count (nells) ---------------------------------- */
	/* Start from the minimum; each active tolerance bumps it upward. */
	nells = 3;

	if (abs_or_rel_set || !norm_set) {
	    /* Derive a separate ring_dtol by re-clamping dtol (already
	     * clamped for the cross-section) against the full revolution
	     * bbox, then use it for the ring segment count.  The sentinel
	     * is never the active dtol here (abs_or_rel_set || !norm_set). */
	    fastf_t ring_dtol = dtol;
	    {
		fastf_t ntol_dummy = M_PI;
		fastf_t bbox_diag = 2.0 * (eto_r_eff + MAGNITUDE(tip->eto_C));
		primitive_clamp_tess_tol(&ring_dtol, &ntol_dummy, bbox_diag);
	    }
	    nells = rt_num_circular_segments(ring_dtol, eto_r_eff);
	}

	/* Bump ring count to satisfy norm tolerance (both abs/rel+norm and
	 * pure norm-only paths land here).  ntol is already hard-clamped to
	 * prim_min_norm_tol() (guard A), so nells is bounded above. */
	if (ntol < M_PI) {
	    int nells_ntol = (int)(M_PI / ntol) + 1;
	    if (nells_ntol > nells) nells = nells_ntol;
	}

	if (RT_G_DEBUG & RT_DEBUG_MESHING)
	    bu_log("rt_eto_tess: dtol=%.6g ntol=%.6g abs_or_rel=%d norm=%d "
		   "npts=%d nells=%d min_chord=%.6g\n",
		   dtol, ntol, abs_or_rel_set, norm_set, npts, nells, tol->dist);
    }
    theta = M_2PI / nells;	/* put ellipse every theta rads */
    /* get horizontal and vertical components of C and Rd */
    eto_frame_components(tip->eto_C, Nu, &ch, &cv, &cos_phi, &sin_phi);
    dv = tip->eto_rd * sin_phi;
    dh = -tip->eto_rd * cos_phi;

    /* When the cross-section ellipse overlaps the symmetry axis during
     * revolution (self-intersecting case), generate only the outer surface
     * rather than failing.  Inner points are clamped to the axis below;
     * the canonical vertex map collapses all rings at a clamped j-index to
     * a single pole vertex so the resulting fan triangles produce a closed
     * manifold with no topological holes.
     *
     * The correct self-intersection test uses the exact minimum ring radius:
     *   r_min = eto_r_eff - sqrt(dh^2 + ch^2)
     *
     * make_ellipse generates 2D points (X,Y) on the ellipse (X/b)^2+(Y/a)^2=1,
     * with x semi-axis b (Dp direction) and y semi-axis a (Cp direction).
     * Since Dp and Cp are unit vectors, the 3D cross-section point is:
     *   P = Ell_V + X*Dp_hat + Y*Cp_hat
     * The radial distance from the symmetry axis is:
     *   r_j = eto_r + X*(dh/b) + Y*(ch/a)
     * Substituting u=X/b, v=Y/a (unit circle parameterization, u^2+v^2=1):
     *   r_j = eto_r + u*dh + v*ch
     * By Cauchy-Schwarz, min(u*dh + v*ch) = -sqrt(dh^2+ch^2), so:
     *   r_min = eto_r_eff - sqrt(dh^2 + ch^2) */
    {
	fastf_t r_min_reach = sqrt(dh*dh + ch*ch);
	if (r_min_reach > eto_r_eff)
	    bu_log("rt_eto_tess: revolved ellipse overlaps itself; generating outer surface only\n");
    }

    /* get memory for nells ellipses */
    eto_ells = (fastf_t *)bu_malloc(nells * npts * sizeof(point_t), "ells[]");
    norms = (vect_t *)bu_calloc(nells*npts, sizeof(vect_t), "rt_eto_tess: norms");

    /* place each ellipse properly to make eto */
    for (i = 0, ang = 0.; i < nells; i++, ang += theta) {
	/* direction of current ellipse */
	VCOMB2(Xu, cos(ang), Bu, sin(ang), Au);
	VUNITIZE(Xu);
	/* vertex of ellipse */
	VJOIN1(Ell_V, tip->eto_V, eto_r_eff, Xu);
	/* coord system for ellipse: x, y directions are Dp, Cp */
	VCOMB2(Cp, ch, Xu, cv, Nu);
	VCOMB2(Dp, dh, Xu, dv, Nu);
	VUNITIZE(Cp);
	VUNITIZE(Dp);
	/* make ellipse */
	for (j = 0; j < npts; j++) {
	    VJOIN2(ETO_PTA(i, j),
		   Ell_V, ell[j][X], Dp, ell[j][Y], Cp);
	    VBLEND2(ETO_NMA(i, j),
		    a*a*ell[j][X], Dp, b*b*ell[j][Y], Cp);
	    VUNITIZE(ETO_NMA(i, j));
	}
    }

    /* Build the canonical vertex index map.
     *
     * For each cross-section j-index whose radial distance from the
     * symmetry axis is below the distance tolerance, all nells rings
     * collapse to a single pole vertex stored at ring 0.  For all other
     * j-indices every ring keeps its own independent vertex.
     *
     * make_ellipse generates 2D points (X,Y) on the ellipse (X/b)^2+(Y/a)^2=1
     * where x semi-axis b corresponds to the Dp direction and y semi-axis a
     * corresponds to the Cp direction.  Since Dp and Cp are unit vectors, the
     * radial distance and axial height of cross-section point j are:
     *   r_j = eto_r_eff + ell[j][X]*(dh/b) + ell[j][Y]*(ch/a)
     *   n_j = ell[j][X]*(dv/b) + ell[j][Y]*(cv/a)
     * (Both quantities are independent of the revolution angle i.)
     *
     * Clamped j-values only arise in the self-intersecting case.  For
     * a normal ETO every r_j > tol->dist and no clamping occurs. */
    vid = (int *)bu_malloc(nells * npts * sizeof(int), "rt_eto_tess vid[]");
    for (k = 0; k < nells * npts; k++) vid[k] = k;

    for (j = 0; j < npts; j++) {
	fastf_t r_j = eto_r_eff + ell[j][X]*dh/b + ell[j][Y]*ch/a;
	if (r_j < tol->dist) {
	    /* Compute the single axis point that all rings at this j share */
	    fastf_t n_j = ell[j][X]*dv/b + ell[j][Y]*cv/a;
	    point_t axis_pt;
	    VJOIN1(axis_pt, tip->eto_V, n_j, Nu);
	    /* Ring 0 is the canonical vertex; update its coordinate */
	    VMOVE(ETO_PTA(0, j), axis_pt);
	    /* Map all other rings to ring 0 */
	    for (i = 1; i < nells; i++)
		vid[ETO_PT(i, j)] = ETO_PT(0, j);
	}
    }

    *r = nmg_mrsv(m);	/* Make region, empty shell, vertex */
    s = BU_LIST_FIRST(shell, &(*r)->s_hd);

    verts = (struct vertex **)bu_calloc(npts*nells, sizeof(struct vertex *),
				"rt_eto_tess *verts[]");
    /* Two triangles per grid quad (upper bound; degenerate quads use fewer) */
    faces = (struct faceuse **)bu_calloc(2*npts*nells, sizeof(struct faceuse *),
				 "rt_eto_tess *faces[]");

    /* Build the topology of the ETO using triangles only.
     *
     * Each grid quad (i,j)->(i,j+1)->(i+1,j+1)->(i+1,j) is split along
     * the B-D diagonal into two CCW triangles:
     *   Tri-1:  A(i,j),    B(i,j+1),   D(i+1,j)
     *   Tri-2:  B(i,j+1),  C(i+1,j+1), D(i+1,j)
     *
     * Canonical indices from vid[] are used so that coincident vertices
     * (clamped axis poles in the self-intersecting case) share a single
     * NMG vertex object.  A triangle is emitted only when all three of
     * its canonical indices are distinct; equal indices mean the face
     * degenerates to a line or point and must be dropped.
     *
     * Because the canonical map merges exactly the right sets of vertices
     * (all rings at a given clamped j become one pole), the resulting
     * mesh is a closed manifold: every non-degenerate edge is shared by
     * exactly two faces. */
    nfaces = 0;
    for (i = 0; i < nells; i++) {
	for (j = 0; j < npts; j++) {
	    int va = vid[ETO_PT(i+0, j+0)];
	    int vb = vid[ETO_PT(i+0, j+1)];
	    int vc = vid[ETO_PT(i+1, j+1)];
	    int vd = vid[ETO_PT(i+1, j+0)];

	    /* Triangle 1: A, B, D */
	    if (va != vb && vb != vd && vd != va) {
		vertp[0] = &verts[va];
		vertp[1] = &verts[vb];
		vertp[2] = &verts[vd];
		if ((faces[nfaces++] = nmg_cmface(s, vertp, 3)) == (struct faceuse *)0) {
		    bu_log("rt_eto_tess() nmg_cmface failed, i=%d/%d, j=%d/%d (tri1)\n",
			   i, nells, j, npts);
		    nfaces--;
		}
	    }

	    /* Triangle 2: B, C, D */
	    if (vb != vc && vc != vd && vd != vb) {
		vertp[0] = &verts[vb];
		vertp[1] = &verts[vc];
		vertp[2] = &verts[vd];
		if ((faces[nfaces++] = nmg_cmface(s, vertp, 3)) == (struct faceuse *)0) {
		    bu_log("rt_eto_tess() nmg_cmface failed, i=%d/%d, j=%d/%d (tri2)\n",
			   i, nells, j, npts);
		    nfaces--;
		}
	    }
	}
    }

    /* Associate vertex geometry.  Only canonical vertices (vid[k]==k) that
     * were actually used in at least one triangle (verts[k] != NULL) get
     * coordinates assigned.  Non-canonical slots were never passed to
     * nmg_cmface so their verts[] entry remains NULL. */
    for (i = 0; i < nells; i++) {
	for (j = 0; j < npts; j++) {
	    int idx = ETO_PT(i, j);
	    if (vid[idx] == idx && verts[idx] != NULL)
		nmg_vertex_gv(verts[idx], ETO_PTA(i, j));
	}
    }

    if (RT_G_DEBUG & RT_DEBUG_MESHING)
	bu_log("rt_eto_tess: built nfaces=%d (nells=%d npts=%d grid=%d)\n",
	       nfaces, nells, npts, nells * npts);

    /* Associate face geometry */
    for (i = 0; i < nfaces; i++) {
	if (nmg_fu_planeeqn(faces[i], tol) < 0) {
	    /* Dump vertex positions for the failed face so we can see
	     * whether the issue is coincident or collinear vertices.
	     * Always emit this — a planeeqn failure is always an error. */
	    struct loopuse *lu = BU_LIST_FIRST(loopuse, &faces[i]->lu_hd);
	    if (lu && BU_LIST_FIRST_MAGIC(&lu->down_hd) == NMG_EDGEUSE_MAGIC) {
		struct edgeuse *eu;
		int vi = 0;
		bu_log("rt_eto_tess: planeeqn FAIL face[%d] vertices:\n", i);
		for (BU_LIST_FOR(eu, edgeuse, &lu->down_hd)) {
		    if (eu->vu_p && eu->vu_p->v_p && eu->vu_p->v_p->vg_p) {
			fastf_t *c = eu->vu_p->v_p->vg_p->coord;
			bu_log("  v[%d]=(%g %g %g)\n", vi++, c[0], c[1], c[2]);
		    }
		}
	    }
	    fail = (-1);
	    goto failure;
	}
    }

    /* Associate vertexuse normals.  Same canonical/null guards as above. */
    for (i = 0; i < nells; i++) {
	for (j = 0; j < npts; j++) {
	    struct vertexuse *vu;
	    vect_t rev_norm;
	    int idx = ETO_PT(i, j);

	    if (vid[idx] != idx || verts[idx] == NULL)
		continue;

	    VREVERSE(rev_norm, ETO_NMA(i, j));

	    NMG_CK_VERTEX(verts[idx]);

	    for (BU_LIST_FOR(vu, vertexuse, &verts[idx]->vu_hd)) {
		struct faceuse *fu;

		NMG_CK_VERTEXUSE(vu);

		fu = nmg_find_fu_of_vu(vu);
		NMG_CK_FACEUSE(fu);

		if (fu->orientation == OT_SAME)
		    nmg_vertexuse_nv(vu, ETO_NMA(i, j));
		else if (fu->orientation == OT_OPPOSITE)
		    nmg_vertexuse_nv(vu, rev_norm);
	    }
	}
    }

    /* Compute "geometry" for region and shell */
    nmg_region_a(*r, tol);

 failure:
    bu_free((char *)ell, "make_ellipse pts");
    bu_free((char *)eto_ells, "ells[]");
    bu_free((char *)vid, "rt_eto_tess vid[]");
    bu_free((char *)verts, "rt_eto_tess *verts[]");
    bu_free((char *)faces, "rt_eto_tess *faces[]");
    bu_free((char *)norms, "rt_eto_tess: norms[]");

    return fail;
}


/**
 * Import a eto from the database format to the internal format.
 * Apply modeling transformations at the same time.
 */
C_DECL int
rt_eto_import4(struct rt_db_internal *ip, const struct bu_external *ep, const fastf_t *mat, const struct db_i *dbip)
{
    struct rt_eto_internal *tip;
    union record *rp;
    vect_t v1, v2, v3;

    if (dbip) RT_CK_DBI(dbip);

    BU_CK_EXTERNAL(ep);
    rp = (union record *)ep->ext_buf;
    /* Check record type */
    if (rp->u_id != ID_SOLID) {
	bu_log("rt_eto_import4: defective record\n");
	return -1;
    }

    RT_CK_DB_INTERNAL(ip);
    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_ETO;
    ip->idb_meth = &OBJ[ID_ETO];
    BU_ALLOC(ip->idb_ptr, struct rt_eto_internal);

    tip = (struct rt_eto_internal *)ip->idb_ptr;
    tip->eto_magic = RT_ETO_INTERNAL_MAGIC;

    /* Apply modeling transformations */
    if (mat == NULL) mat = bn_mat_identity;

    if (dbip && dbip->i->dbi_version < 0) {
	flip_fastf_float(v1, &rp->s.s_values[0*3], 1, 1);
	flip_fastf_float(v2, &rp->s.s_values[1*3], 1, 1);
	flip_fastf_float(v3, &rp->s.s_values[2*3], 1, 1);
    } else {
	VMOVE(v1, &rp->s.s_values[0*3]);
	VMOVE(v2, &rp->s.s_values[1*3]);
	VMOVE(v3, &rp->s.s_values[2*3]);
    }

    MAT4X3PNT(tip->eto_V, mat, v1);
    MAT4X3VEC(tip->eto_N, mat, v2);
    MAT4X3VEC(tip->eto_C, mat, v3);

    if (dbip && dbip->i->dbi_version < 0) {
	v1[X] = flip_dbfloat(rp->s.s_values[3*3+0]);
	v1[Y] = flip_dbfloat(rp->s.s_values[3*3+1]);
    } else {
	v1[X] = rp->s.s_values[3*3+0];
	v1[Y] = rp->s.s_values[3*3+1];
    }

    tip->eto_r  = v1[X] / mat[15];
    tip->eto_rd = v1[Y] / mat[15];

    if (tip->eto_r <= SQRT_SMALL_FASTF || tip->eto_rd <= SQRT_SMALL_FASTF) {
	bu_log("rt_eto_import4:  zero length R or Rd vector\n");
	return -1;
    }

    return 0;		/* OK */
}


/**
 * The name will be added by the caller.
 */
C_DECL int
rt_eto_export4(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip)
{
    struct rt_eto_internal *tip;
    union record *eto;

    if (dbip) RT_CK_DBI(dbip);

    RT_CK_DB_INTERNAL(ip);
    if (ip->idb_type != ID_ETO) return -1;

    tip = (struct rt_eto_internal *)ip->idb_ptr;
    if (!eto_is_valid(tip)) {
	return -1;
    }

    BU_CK_EXTERNAL(ep);
    ep->ext_nbytes = sizeof(union record);
    ep->ext_buf = (uint8_t *)bu_calloc(1, ep->ext_nbytes, "eto external");
    eto = (union record *)ep->ext_buf;

    eto->s.s_id = ID_SOLID;
    eto->s.s_type = ETO;

    /* Warning:  type conversion */
    VSCALE(&eto->s.s_values[0*3], tip->eto_V, local2mm);
    VSCALE(&eto->s.s_values[1*3], tip->eto_N, local2mm);
    VSCALE(&eto->s.s_values[2*3], tip->eto_C, local2mm);
    eto->s.s_values[3*3] = tip->eto_r * local2mm;
    eto->s.s_values[3*3+1] = tip->eto_rd * local2mm;

    return 0;
}

C_DECL int
rt_eto_mat(struct rt_db_internal *rop, const mat_t mat, const struct rt_db_internal *ip)
{
    if (!rop || !ip || !mat)
	return BRLCAD_OK;

    struct rt_eto_internal *tip = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(tip);
    struct rt_eto_internal *top = (struct rt_eto_internal *)rop->idb_ptr;
    RT_ETO_CK_MAGIC(top);

    vect_t eV, eN, eC;
    double er, erd;
    VMOVE(eV, tip->eto_V);
    VMOVE(eN, tip->eto_N);
    VMOVE(eC, tip->eto_C);
    er = tip->eto_r;
    erd = tip->eto_rd;

    MAT4X3PNT(top->eto_V, mat, eV);
    MAT4X3VEC(top->eto_N, mat, eN);
    MAT4X3VEC(top->eto_C, mat, eC);
    top->eto_r  = er / mat[15];
    top->eto_rd = erd / mat[15];

    return BRLCAD_OK;
}


C_DECL int
rt_eto_canonicalize(struct rt_db_internal *canonical,
		    mat_t canonical_to_input,
		    const struct rt_db_internal *input,
		    const struct bn_tol *tol,
		    enum rt_canonicalize_mode mode)
{
    const struct rt_eto_internal *eip;
    struct rt_eto_internal *ceip;
    vect_t normal, horizontal, xaxis, yaxis;
    mat_t orientation;
    mat_t scale_mat;
    mat_t oriented_scale;
    mat_t translate;
    fastf_t normal_mag;
    fastf_t major_mag;
    fastf_t vertical_mag;
    fastf_t horizontal_mag;
    fastf_t horizontal_sq;
    fastf_t uniform_scale = 1.0;

    if (!canonical || !canonical_to_input || !input || !tol)
	return RT_CANONICALIZE_ERROR;
    if (mode < RT_CANONICALIZE_RIGID || mode > RT_CANONICALIZE_AFFINE)
	return RT_CANONICALIZE_ERROR;
    if (input->idb_type != ID_ETO)
	return RT_CANONICALIZE_ERROR;

    eip = (const struct rt_eto_internal *)input->idb_ptr;
    RT_ETO_CK_MAGIC(eip);
    normal_mag = MAGNITUDE(eip->eto_N);
    major_mag = MAGNITUDE(eip->eto_C);
    if (!isfinite(eip->eto_V[X]) || !isfinite(eip->eto_V[Y]) ||
	!isfinite(eip->eto_V[Z]) || !isfinite(normal_mag) ||
	!isfinite(major_mag) || !isfinite(eip->eto_r) ||
	!isfinite(eip->eto_rd) || normal_mag <= tol->dist ||
	major_mag <= tol->dist || eip->eto_r <= tol->dist ||
	eip->eto_rd <= tol->dist || eip->eto_rd > major_mag)
	return RT_CANONICALIZE_ERROR;

    VSCALE(normal, eip->eto_N, 1.0 / normal_mag);
    vertical_mag = VDOT(eip->eto_C, normal);
    if (vertical_mag < 0.0) {
	VREVERSE(normal, normal);
	vertical_mag = -vertical_mag;
    }
    VJOIN1(horizontal, eip->eto_C, -vertical_mag, normal);
    horizontal_sq = MAGSQ(horizontal);
    horizontal_mag = sqrt(fmax(0.0, horizontal_sq));

    if (horizontal_mag > SMALL_FASTF) {
	VSCALE(xaxis, horizontal, 1.0 / horizontal_mag);
    } else {
	/* A vertical C leaves rotation around N unconstrained.  Project the
	 * least-aligned world axis so canonical input still produces an identity
	 * placement while other orientations remain numerically stable. */
	vect_t reference = VINIT_ZERO;
	if (fabs(normal[X]) <= fabs(normal[Y]) && fabs(normal[X]) <= fabs(normal[Z]))
	    reference[X] = 1.0;
	else if (fabs(normal[Y]) <= fabs(normal[Z]))
	    reference[Y] = 1.0;
	else
	    reference[Z] = 1.0;
	VJOIN1(xaxis, reference, -VDOT(reference, normal), normal);
	VUNITIZE(xaxis);
	VSETALL(horizontal, 0.0);
	horizontal_mag = 0.0;
    }
    VCROSS(yaxis, normal, xaxis);
    VUNITIZE(yaxis);

    /* rt_eto_mat can apply only rigid and uniform-scale placements to r and
	 * rd.  AFFINE therefore intentionally uses the strongest transform that
	 * this primitive can reconstruct exactly: a similarity. */
    if (mode != RT_CANONICALIZE_RIGID)
	uniform_scale = eip->eto_r;

    MAT_IDN(orientation);
    orientation[0] = xaxis[X];
    orientation[4] = xaxis[Y];
    orientation[8] = xaxis[Z];
    orientation[1] = yaxis[X];
    orientation[5] = yaxis[Y];
    orientation[9] = yaxis[Z];
    orientation[2] = normal[X];
    orientation[6] = normal[Y];
    orientation[10] = normal[Z];
    MAT_IDN(scale_mat);
    scale_mat[15] = 1.0 / uniform_scale;
    bn_mat_mul(oriented_scale, orientation, scale_mat);
    MAT_IDN(translate);
    MAT_DELTAS_VEC(translate, eip->eto_V);
    bn_mat_mul(canonical_to_input, translate, oriented_scale);

    canonical->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    canonical->idb_minor_type = ID_ETO;
    canonical->idb_meth = &OBJ[ID_ETO];
    BU_ALLOC(canonical->idb_ptr, struct rt_eto_internal);
    ceip = (struct rt_eto_internal *)canonical->idb_ptr;
    ceip->eto_magic = RT_ETO_INTERNAL_MAGIC;
    VSETALL(ceip->eto_V, 0.0);
    VSET(ceip->eto_N, 0.0, 0.0, 1.0);
    VSET(ceip->eto_C, horizontal_mag / uniform_scale, 0.0,
	vertical_mag / uniform_scale);
    ceip->eto_r = eip->eto_r / uniform_scale;
    ceip->eto_rd = eip->eto_rd / uniform_scale;

    return RT_CANONICALIZE_OK;
}


/**
 * Import a eto from the database format to the internal format.
 * Apply modeling transformations at the same time.
 */
C_DECL int
rt_eto_import5(struct rt_db_internal *ip, const struct bu_external *ep, const fastf_t *mat, const struct db_i *dbip)
{
    struct rt_eto_internal *tip;

    /* must be double for import and export */
    double vec[11];

    if (dbip) RT_CK_DBI(dbip);
    BU_CK_EXTERNAL(ep);

    BU_ASSERT(ep->ext_nbytes == SIZEOF_NETWORK_DOUBLE * 11);

    RT_CK_DB_INTERNAL(ip);
    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_ETO;
    ip->idb_meth = &OBJ[ID_ETO];
    BU_ALLOC(ip->idb_ptr, struct rt_eto_internal);

    tip = (struct rt_eto_internal *)ip->idb_ptr;
    tip->eto_magic = RT_ETO_INTERNAL_MAGIC;

    /* Convert from database (network) to internal (host) format */
    bu_cv_ntohd((unsigned char *)vec, ep->ext_buf, 11);

    /* Assign values */
    VMOVE(tip->eto_V, &vec[0*3]);
    VMOVE(tip->eto_N, &vec[1*3]);
    VMOVE(tip->eto_C, &vec[2*3]);
    tip->eto_r  = vec[3*3];
    tip->eto_rd = vec[3*3+1];

    /* Apply modeling transformations */
    if (mat == NULL) mat = bn_mat_identity;
    rt_eto_mat(ip, mat, ip);

    if (!eto_is_valid(tip))
	return -1;

    return 0;		/* OK */
}


/**
 * The name will be added by the caller.
 */
C_DECL int
rt_eto_export5(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip)
{
    struct rt_eto_internal *tip;

    /* must be double for import and export */
    double vec[11];

    if (dbip) RT_CK_DBI(dbip);

    RT_CK_DB_INTERNAL(ip);
    if (ip->idb_type != ID_ETO) return -1;

    tip = (struct rt_eto_internal *)ip->idb_ptr;
    if (!eto_is_valid(tip)) {
	return -1;
    }

    BU_CK_EXTERNAL(ep);
    ep->ext_nbytes = SIZEOF_NETWORK_DOUBLE * 11;
    ep->ext_buf = (uint8_t *)bu_malloc(ep->ext_nbytes, "eto external");

    /* scale 'em into local buffer */
    VSCALE(&vec[0*3], tip->eto_V, local2mm);
    VSCALE(&vec[1*3], tip->eto_N, local2mm);
    VSCALE(&vec[2*3], tip->eto_C, local2mm);
    vec[3*3] = tip->eto_r * local2mm;
    vec[3*3+1] = tip->eto_rd * local2mm;

    /* Convert from internal (host) to database (network) format */
    bu_cv_htond(ep->ext_buf, (unsigned char *)vec, 11);

    return 0;
}


/**
 * Make human-readable formatted presentation of this solid.  First
 * line describes type of solid.  Additional lines are indented one
 * tab, and give parameter values.
 */
C_DECL int
rt_eto_describe(struct bu_vls *str, const struct rt_db_internal *ip, int verbose, double mm2local)
{
    struct rt_eto_internal *tip =
	(struct rt_eto_internal *)ip->idb_ptr;
    char buf[256];

    RT_ETO_CK_MAGIC(tip);
    bu_vls_strcat(str, "Elliptical Torus (ETO)\n");

    sprintf(buf, "\tV (%g, %g, %g)\n",
	    INTCLAMP(tip->eto_V[X] * mm2local),
	    INTCLAMP(tip->eto_V[Y] * mm2local),
	    INTCLAMP(tip->eto_V[Z] * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tN=(%g, %g, %g)\n",
	    INTCLAMP(tip->eto_N[X] * mm2local),
	    INTCLAMP(tip->eto_N[Y] * mm2local),
	    INTCLAMP(tip->eto_N[Z] * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tC=(%g, %g, %g) mag=%g\n",
	    INTCLAMP(tip->eto_C[X] * mm2local),
	    INTCLAMP(tip->eto_C[Y] * mm2local),
	    INTCLAMP(tip->eto_C[Z] * mm2local),
	    INTCLAMP(MAGNITUDE(tip->eto_C) * mm2local));
    bu_vls_strcat(str, buf);

    if (!verbose)
	return 0;

    sprintf(buf, "\tr=%g\n", INTCLAMP(tip->eto_r * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\td=%g\n", INTCLAMP(tip->eto_rd * mm2local));
    bu_vls_strcat(str, buf);

    return 0;
}


/**
 * Free the storage associated with the rt_db_internal version of this solid.
 */
C_DECL void
rt_eto_ifree(struct rt_db_internal *ip)
{
    struct rt_eto_internal *tip;

    RT_CK_DB_INTERNAL(ip);

    tip = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(tip);

    bu_free((char *)tip, "eto ifree");
    ip->idb_ptr = ((void *)0);	/* sanity */
}

C_DECL int
rt_eto_make(const struct rt_functab *ftp, struct rt_db_internal *intern, const char* UNUSED(variant), const point_t origin, double scale)
{
    struct rt_eto_internal* eto_ip;
    fastf_t mag;

    intern->idb_type = ID_ETO;
    intern->idb_major_type = DB5_MAJORTYPE_BRLCAD;

    BU_ASSERT(&OBJ[intern->idb_type] == ftp);
    intern->idb_meth = ftp;

    BU_ALLOC(eto_ip, struct rt_eto_internal);
    intern->idb_ptr = (void *)eto_ip;

    eto_ip->eto_magic = RT_ETO_INTERNAL_MAGIC;
    VSET(eto_ip->eto_V, origin[X], origin[Y], origin[Z]);
    VSET(eto_ip->eto_N, 0.0, 0.0, 1.0);
    VSET(eto_ip->eto_C, scale*0.1, 0.0, scale*0.1);
    mag = MAGNITUDE(eto_ip->eto_C);
    /* Close enough for now.*/
    eto_ip->eto_r = scale*0.5 - mag*cos(M_PI_4);
    eto_ip->eto_rd = scale*0.05;
    return BRLCAD_OK;
}


C_DECL int
rt_eto_params(struct pc_pc_set *ps, const struct rt_db_internal *ip)
{
    if (!ps) return 0;
    if (ip) RT_CK_DB_INTERNAL(ip);

    return 0;			/* OK */
}


/* Helper: compute the maximum radial reach of the ETO cross-section ellipse.
 * The cross-section ellipse has semi-major axis eto_C (magnitude mag_c) and
 * semi-minor axis eto_rd.  The "reach" in the radial (horizontal) direction
 * from the rotation axis is:
 *   r_min_reach = sqrt(dh² + ch²)
 * where ch = horizontal component of eto_C and dh = rd * |cos(phi)|,
 * phi = angle of eto_C from the normal direction eto_N.
 * Returns 1 if the ETO is self-intersecting (tube overlaps the axis).      */
static int
eto_is_self_intersecting(const struct rt_eto_internal *tip)
{
    fastf_t Nu[3], ch, cos_phi, dh, r_min_reach;

    VMOVE(Nu, tip->eto_N);
    VUNITIZE(Nu);
    eto_frame_components(tip->eto_C, Nu, &ch, NULL, &cos_phi, NULL);
    cos_phi = fabs(cos_phi);
    dh = tip->eto_rd * cos_phi;
    r_min_reach = sqrt(dh * dh + ch * ch);
    return (r_min_reach > tip->eto_r) ? 1 : 0;
}


C_DECL void
rt_eto_volume(fastf_t *vol, const struct rt_db_internal *ip)
{
    fastf_t mag_c;
    struct rt_eto_internal *tip = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(tip);

    /* For self-intersecting ETO the tube overlaps the symmetry axis and the
     * tessellator only produces the outer envelope.  The Pappus formula
     * counts the full self-intersecting volume; use Crofton instead.        */
    if (eto_is_self_intersecting(tip)) {
	struct rt_db_internal ip_meth = *ip;
	ip_meth.idb_meth = &OBJ[ID_ETO];
	do {
	    static const struct rt_crofton_params params = {
		50000u, 0.0, 0.0, RT_CROFTON_STABILITY_DEFAULT, NULL, NULL, RT_CROFTON_DOMAIN_SPHERE };
	    rt_crofton_sample(NULL, vol, &ip_meth, &params);
	} while (0);
	return;
    }

    mag_c = MAGNITUDE(tip->eto_C);
    *vol = 2.0 * M_PI * M_PI * tip->eto_r * tip->eto_rd * mag_c;
}


C_DECL void
rt_eto_centroid(point_t *cent, const struct rt_db_internal *ip)
{
    struct rt_eto_internal *tip = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(tip);
    VMOVE(*cent, tip->eto_V);
}


C_DECL void
rt_eto_surf_area(fastf_t *area, const struct rt_db_internal *ip)
{
    fastf_t circum, mag_c;
    struct rt_eto_internal *tip = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(tip);

    /* For self-intersecting ETO the tessellator only produces the outer
     * envelope; the Pappus/ellipse-circumference formula counts the full
     * self-intersecting surface.  Use Crofton to match the raytrace answer.*/
    if (eto_is_self_intersecting(tip)) {
	struct rt_db_internal ip_meth = *ip;
	ip_meth.idb_meth = &OBJ[ID_ETO];
	do {
	    static const struct rt_crofton_params params = {
		50000u, 0.0, 0.0, RT_CROFTON_STABILITY_DEFAULT, NULL, NULL, RT_CROFTON_DOMAIN_SPHERE };
	    rt_crofton_sample(area, NULL, &ip_meth, &params);
	} while (0);
	return;
    }

    mag_c = MAGNITUDE(tip->eto_C);
    /* approximation */
    circum = ELL_CIRCUMFERENCE(mag_c, tip->eto_rd);
    *area = M_2PI * tip->eto_r * circum;
}

static int
eto_is_valid(struct rt_eto_internal *eto)
{
    RT_ETO_CK_MAGIC(eto);

    /* check all vector magnitudes are positive */
    if (MAGNITUDE(eto->eto_N) < RT_LEN_TOL
	|| MAGNITUDE(eto->eto_C) < RT_LEN_TOL
	|| eto->eto_r < RT_LEN_TOL
	|| eto->eto_rd < RT_LEN_TOL)
    {
	return 0;
    }

    /* require major axis to be longer than minor axis */
    if (eto->eto_rd > MAGNITUDE(eto->eto_C)) {
	return 0;
    }

    return 1;
}

C_DECL int
rt_eto_labels(struct rt_point_labels *pl, int pl_max, const mat_t xform, const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    int lcnt = 4;
    if (!pl || pl_max < lcnt || !ip)
	return 0;

    struct rt_eto_internal *eto = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(eto);

    point_t work, pos_view;
    int npl = 0;

#define POINT_LABEL(_pt, _char) { \
    VMOVE(pl[npl].pt, _pt); \
    pl[npl].str[0] = _char; \
    pl[npl++].str[1] = '\0'; }

    fastf_t ch, cv, dh, dv, cos_phi, sin_phi;
    vect_t Au, Nu;

    MAT4X3PNT(pos_view, xform, eto->eto_V);
    POINT_LABEL(pos_view, 'V');

    VMOVE(Nu, eto->eto_N);
    VUNITIZE(Nu);
    bn_vec_ortho(Au, Nu);
    VUNITIZE(Au);

    /* get horizontal and vertical components of C and Rd */
    eto_frame_components(eto->eto_C, Nu, &ch, &cv, &cos_phi, &sin_phi);
    dv = -eto->eto_rd * sin_phi;
    dh = eto->eto_rd * cos_phi;

    VJOIN2(work, eto->eto_V, eto->eto_r+ch, Au, cv, Nu);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'C');

    VJOIN2(work, eto->eto_V, eto->eto_r+dh, Au, dv, Nu);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'D');

    VJOIN1(work, eto->eto_V, eto->eto_r, Au);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'r');

    return lcnt;
}

C_DECL const char *
rt_eto_keypoint(point_t *pt, const char *keystr, const mat_t mat, const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    if (!pt || !ip)
	return NULL;

    point_t mpt = VINIT_ZERO;
    struct rt_eto_internal *eto = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(eto);

    static const char *default_keystr = "V";
    const char *k = (keystr) ? keystr : default_keystr;

    if (BU_STR_EQUAL(k, default_keystr)) {
	VMOVE(mpt, eto->eto_V);
	goto eto_kpt_end;
    }

    // No keystr matches - failed
    return NULL;

eto_kpt_end:

    MAT4X3PNT(*pt, mat, mpt);

    return k;
}


C_DECL int
rt_eto_perturb(struct rt_db_internal **oip, const struct rt_db_internal *ip, int UNUSED(planar_only), fastf_t val)
{
    if (NEAR_ZERO(val, SMALL_FASTF))
	return BRLCAD_OK;

    if (!oip || !ip)
	return BRLCAD_ERROR;

    struct rt_eto_internal *oeto = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(oeto);

    struct rt_db_internal *nip;
    BU_GET(nip, struct rt_db_internal);
    RT_DB_INTERNAL_INIT(nip);
    nip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    nip->idb_type = ID_ETO;
    nip->idb_meth = &OBJ[ID_ETO];
    struct rt_eto_internal *eto = NULL;
    BU_ALLOC(eto, struct rt_eto_internal);
    nip->idb_ptr = eto;
    eto->eto_magic = RT_ETO_INTERNAL_MAGIC;
    VMOVE(eto->eto_V, oeto->eto_V);
    VMOVE(eto->eto_N, oeto->eto_N);
    VMOVE(eto->eto_C, oeto->eto_C);
    eto->eto_r  = oeto->eto_r;
    eto->eto_rd = oeto->eto_rd;

    /* Expand the revolution radius and the elliptical cross-section.  There
     * are no planar faces, so planar_only is ignored. */
    eto->eto_r  += val;
    eto->eto_rd += val;
    vect_t cvec;
    VMOVE(cvec, eto->eto_C);
    VUNITIZE(cvec);
    VSCALE(cvec, cvec, val);
    VADD2(eto->eto_C, eto->eto_C, cvec);

    *oip = nip;
    return BRLCAD_OK;
}

int
rt_eto_functab_validate(struct bu_vls *error_msg, const struct rt_db_internal *ip, const struct bn_tol *tol)
{
    struct rt_eto_internal *eto;
    int issues = 0;
    const char *comma = "";

    RT_CK_DB_INTERNAL(ip);
    eto = (struct rt_eto_internal *)ip->idb_ptr;
    RT_ETO_CK_MAGIC(eto);

    if (!tol) {
        static const struct bn_tol default_tol = BN_TOL_INIT_TOL;
        tol = &default_tol;
    }

    bu_vls_printf(error_msg, "[");

    if (MAGNITUDE(eto->eto_N) < tol->dist) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"zero_length_n_vector\"}", comma);
        comma = ",";
        issues++;
    } else if (!NEAR_EQUAL(MAGSQ(eto->eto_N), 1.0, tol->dist)) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"n_not_unit_length\"}", comma);
        comma = ",";
        issues++;
    }

    if (MAGNITUDE(eto->eto_C) < tol->dist) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"zero_length_c_vector\"}", comma);
        comma = ",";
        issues++;
    }

    if (eto->eto_r < tol->dist) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"zero_length_r_value\"}", comma);
        comma = ",";
        issues++;
    }

    if (eto->eto_rd < tol->dist) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"zero_length_rd_value\"}", comma);
        comma = ",";
        issues++;
    }

    if (eto->eto_rd > MAGNITUDE(eto->eto_C)) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"rd_greater_than_c\"}", comma);
        comma = ",";
        issues++;
    }

    if (MAGNITUDE(eto->eto_N) > SQRT_SMALL_FASTF && MAGNITUDE(eto->eto_C) > SQRT_SMALL_FASTF) {
        fastf_t f = VDOT(eto->eto_N, eto->eto_C) / MAGNITUDE(eto->eto_C);
        if (!NEAR_ZERO(f, tol->perp)) {
            bu_vls_printf(error_msg, "%s{\"problem_type\":\"n_not_perp_c\"}", comma);
            issues++;
        }
    }

    bu_vls_printf(error_msg, "]");
    return issues;
}


/** @} */
/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
