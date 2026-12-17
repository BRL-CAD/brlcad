/*                         T O R . C
 * BRL-CAD
 *
 * Copyright (c) 1985-2026 United States Government as represented by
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
/** @file primitives/tor/tor.c
 *
 * Intersect a ray with a Torus
 *
 * Algorithm:
 *
 * Given V, H, A, and B, there is a set of points on this torus
 *
 * { (x, y, z) | (x, y, z) is on torus defined by V, H, A, B }
 *
 * Through a series of Transformations, this set will be transformed
 * into a set of points on a unit torus (R1==1) centered at the origin
 * which lies on the X-Y plane (i.e., H is on the Z axis).
 *
 * { (x', y', z') | (x', y', z') is on unit torus at origin }
 *
 * The transformation from X to X' is accomplished by:
 *
 * X' = S(R(X - V))
 *
 * where R(X) = (A/(|A|))
 *		(B/(|B|)) . X
 *		(H/(|H|))
 *
 * and S(X) =	(1/|A|   0     0)
 *		(0    1/|A|   0) . X
 *		(0      0   1/|A|)
 * where |A| = R1
 *
 * To find the intersection of a line with the torus, consider the
 * parametric line L:
 *
 * L : { P(n) | P + t(n) . D }
 *
 * Call W the actual point of intersection between L and the torus.
 * Let W' be the point of intersection between L' and the unit torus.
 *
 * L' : { P'(n) | P' + t(n) . D' }
 *
 * W = invR(invS(W')) + V
 *
 * Where W' = k D' + P'.
 *
 * Given a line and a ratio, alpha, finds the equation of the unit
 * torus in terms of the variable 't'.
 *
 * The equation for the torus is:
 *
 * [ X**2 + Y**2 + Z**2 + (1 - alpha**2) ]**2 - 4*(X**2 + Y**2)  =  0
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
 * NORMALS.  Given the point W on the torus, what is the vector normal
 * to the tangent plane at that point?
 *
 * Map W onto the unit torus, i.e.: W' = S(R(W - V)).  In this case,
 * we find W' by solving the parametric line given k.
 *
 * The gradient of the torus at W' is in fact the normal vector.
 *
 * Given that the equation for the unit torus is:
 *
 * [ X**2 + Y**2 + Z**2 + (1 - alpha**2) ]**2 - 4*(X**2 + Y**2)  =  0
 *
 * let w = X**2 + Y**2 + Z**2 + (1 - alpha**2), then the equation becomes:
 *
 * w**2 - 4*(X**2 + Y**2)  =  0
 *
 * For f(x, y, z) = 0, the gradient of f() is (df/dx, df/dy, df/dz).
 *
 * df/dx = 2 * w * 2 * x - 8 * x	= (4 * w - 8) * x
 * df/dy = 2 * w * 2 * y - 8 * y	= (4 * w - 8) * y
 * df/dz = 2 * w * 2 * z		= 4 * w * z
 *
 * Note that the normal vector produced above will not have unit
 * length.  Also, to make this useful for the original torus, it will
 * have to be rotated back to the orientation of the original torus.
 *
 */
/** @} */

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


/*
 * The TORUS has the following input fields:
 *	V	V from origin to center
 *	H	Radius Vector, Normal to plane of torus.  |H| = R2
 *	A, B	perpendicular, to CENTER of torus.  |A|==|B|==R1
 *	F5, F6	perpendicular, for inner edge (unused)
 *	F7, F8	perpendicular, for outer edge (unused)
 *
 */

EXTERNCPP const struct bu_structparse rt_tor_parse[] = {
    {"%f", 3, "V",   bu_offsetofarray(struct rt_tor_internal, v, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL},
    {"%f", 3, "H",   bu_offsetofarray(struct rt_tor_internal, h, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL},
    {"%f", 1, "r_a", bu_offsetof(struct rt_tor_internal, r_a),  BU_STRUCTPARSE_FUNC_NULL, NULL, NULL},
    {"%f", 1, "r_h", bu_offsetof(struct rt_tor_internal, r_h),  BU_STRUCTPARSE_FUNC_NULL, NULL, NULL},
    {{'\0', '\0', '\0', '\0'}, 0, (char *)NULL, 0, BU_STRUCTPARSE_FUNC_NULL, NULL, NULL}
};

struct tor_specific {
    fastf_t tor_alpha;	/* 0 < (R2/R1) <= 1 */
    fastf_t tor_r1;	/* for inverse scaling of k values. */
    fastf_t tor_r2;	/* for curvature */
    vect_t tor_V;	/* Vector to center of torus */
    vect_t tor_N;	/* unit normal to plane of torus */
    mat_t tor_SoR;	/* Scale(Rot(vect)) */
    mat_t tor_invR;	/* invRot(vect') */
};

#ifdef USE_OPENCL
/* largest data members first */
struct clt_tor_specific {
    cl_double tor_alpha;	/* 0 < (R2/R1) <= 1 */
    cl_double tor_r1;		/* for inverse scaling of k values. */
    cl_double tor_V[3];		/* Vector to center of torus */
    cl_double tor_SoR[16];	/* Scale(Rot(vect)) */
    cl_double tor_invR[16];	/* invRot(vect') */
};

size_t
clt_tor_pack(struct bu_pool *pool, struct soltab *stp)
{
    struct tor_specific *tor =
	(struct tor_specific *)stp->st_specific;
    struct clt_tor_specific *args;

    const size_t size = sizeof(*args);
    args = (struct clt_tor_specific*)bu_pool_alloc(pool, 1, size);

    args->tor_alpha = tor->tor_alpha;
    args->tor_r1 = tor->tor_r1;
    VMOVE(args->tor_V, tor->tor_V);
    MAT_COPY(args->tor_SoR, tor->tor_SoR);
    MAT_COPY(args->tor_invR, tor->tor_invR);
    return size;
}

#endif /* USE_OPENCL */


/**
 * Compute the bounding RPP for a circular torus.
 */
C_DECL int
rt_tor_bbox(struct rt_db_internal *ip, point_t *min, point_t *max, const struct bn_tol *UNUSED(tol)) {
    vect_t P, w1;	/* for RPP calculation */
    fastf_t f;
    struct rt_tor_internal *tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);

   /* Compute the bounding RPP planes for a circular torus.
    *
    * Given a circular torus with vertex V, vector N, and radii r1
    * and r2.  A bounding plane with direction vector P will touch
    * the surface of the torus at the points:
    *
    * V +/- [r2 + r1 * |N x P|] P
    */
   /* X */
   VSET(P, 1.0, 0, 0);		/* bounding plane normal */
   VCROSS(w1, tip->h, P);	/* for sin(angle N P) */
   f = tip->r_h + tip->r_a * MAGNITUDE(w1);
   VSCALE(w1, P, f);
   f = fabs(w1[X]);
   (*min)[X] = tip->v[X] - f;
   (*max)[X] = tip->v[X] + f;

   /* Y */
   VSET(P, 0, 1.0, 0);		/* bounding plane normal */
   VCROSS(w1, tip->h, P);	/* for sin(angle N P) */
   f = tip->r_h + tip->r_a * MAGNITUDE(w1);
   VSCALE(w1, P, f);
   f = fabs(w1[Y]);
   (*min)[Y] = tip->v[Y] - f;
   (*max)[Y] = tip->v[Y] + f;

   /* Z */
   VSET(P, 0, 0, 1.0);		/* bounding plane normal */
   VCROSS(w1, tip->h, P);	/* for sin(angle N P) */
   f = tip->r_h + tip->r_a * MAGNITUDE(w1);
   VSCALE(w1, P, f);
   f = fabs(w1[Z]);
   (*min)[Z] = tip->v[Z] - f;
   (*max)[Z] = tip->v[Z] + f;

   return 0;
}


/**
 * Given a pointer to a GED database record, and a transformation
 * matrix, determine if this is a valid torus, and if so, precompute
 * various terms of the formula.
 *
 * Returns -
 * 0 TOR is OK
 * !0 Error in description
 *
 * Implicit return -
 * A struct tor_specific is created, and its address is stored in
 * stp->st_specific for use by rt_tor_shot().
 */
C_DECL int
rt_tor_prep(struct soltab *stp, struct rt_db_internal *ip, struct rt_i *rtip)
{
    register struct tor_specific *tor;
    struct rt_tor_internal *tip;

    mat_t R;
    fastf_t f;

    tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);

    /* Validate that |A| == |B| (for now) */
    if (!NEAR_EQUAL(tip->r_a, tip->r_b, 0.001)) {
	bu_log("tor(%s):  (|A|=%f) != (|B|=%f) \n",
	       stp->st_name, tip->r_a, tip->r_b);
	return 1;		/* BAD */
    }

    /* Validate that A.B == 0, B.H == 0, A.H == 0 */
    f = VDOT(tip->a, tip->b)/(tip->r_a*tip->r_b);

    if (!NEAR_ZERO(f, rtip->rti_tol.dist)) {
	bu_log("tor(%s):  A not perpendicular to B, f=%f\n",
	       stp->st_name, f);
	return 1;		/* BAD */
    }
    f = VDOT(tip->b, tip->h)/(tip->r_b);
    if (!NEAR_ZERO(f, rtip->rti_tol.dist)) {
	bu_log("tor(%s):  B not perpendicular to H, f=%f\n",
	       stp->st_name, f);
	return 1;		/* BAD */
    }
    f = VDOT(tip->a, tip->h)/(tip->r_a);
    if (!NEAR_ZERO(f, rtip->rti_tol.dist)) {
	bu_log("tor(%s):  A not perpendicular to H, f=%f\n",
	       stp->st_name, f);
	return 1;		/* BAD */
    }

    /* validate radii > 0 */
    if (!(tip->r_a > 0.0) || !(tip->r_h > 0.0)) {
	if (!(tip->r_a > 0.0)) {
	    bu_log("tor(%s):  r1 > 0 is not true\n", stp->st_name);
	}
	if (!(tip->r_h > 0.0)) {
	    bu_log("tor(%s):  r2 > 0 is not true\n", stp->st_name);
	}
	bu_log("r1 = %f, r2 = %f\n", tip->r_a, tip->r_h);
	return 1;		/* BAD */
    }

    /* Solid is OK, compute constant terms now */
    BU_GET(tor, struct tor_specific);
    stp->st_specific = (void *)tor;

    tor->tor_r1 = tip->r_a;
    tor->tor_r2 = tip->r_h;

    VMOVE(tor->tor_V, tip->v);
    tor->tor_alpha = tip->r_h/tor->tor_r1;

    /* Compute R and invR matrices */
    VMOVE(tor->tor_N, tip->h);

    MAT_IDN(R);
    VSCALE(&R[0], tip->a, 1.0/tip->r_a);
    VSCALE(&R[4], tip->b, 1.0/tip->r_b);
    VMOVE(&R[8], tor->tor_N);
    bn_mat_inv(tor->tor_invR, R);

    /* Compute SoR.  Here, S = I / r1 */
    MAT_COPY(tor->tor_SoR, R);
    tor->tor_SoR[15] *= tor->tor_r1;

    VMOVE(stp->st_center, tor->tor_V);
    stp->st_aradius = stp->st_bradius = tor->tor_r1 + tip->r_h;

    if (stp->st_meth->ft_bbox(ip, &(stp->st_min), &(stp->st_max), &(rtip->rti_tol))) {
	return 1;
    }

    return 0;			/* OK */
}


C_DECL void
rt_tor_print(register const struct soltab *stp)
{
    register const struct tor_specific *tor =
	(struct tor_specific *)stp->st_specific;

    bu_log("r2/r1 (alpha) = %f\n", tor->tor_alpha);
    bu_log("r1 = %f\n", tor->tor_r1);
    bu_log("r2 = %f\n", tor->tor_r2);
    VPRINT("V", tor->tor_V);
    VPRINT("N", tor->tor_N);
    bn_mat_print("S o R", tor->tor_SoR);
    bn_mat_print("invR", tor->tor_invR);
}


void matXvec(double result[3], const mat_t mat, const double vec[3]) {
    for (int i = 0; i < 3; i++) {
	result[i] = mat[i] * vec[0] + mat[i + 4] * vec[1] + mat[i + 8] * vec[2];
    }
}


static int
inside_overlapping_region(struct tor_specific *tor, point_t hp)
{
    fastf_t sq_dist = DIST_PNT_PNT_SQ(tor->tor_V, hp);
    fastf_t sq_overlap_size = (tor->tor_r2 * tor->tor_r2) - (tor->tor_r1 * tor->tor_r1);

    /* inside overlapping region's bounding sphere? */
    if (sq_dist < sq_overlap_size) {
	return 1;
    }

    return 0;
}


/**
 * Intersect a ray with an torus, where all constant terms have been
 * precomputed by rt_tor_prep().  If an intersection occurs, one or
 * two struct seg(s) will be acquired and filled in.
 *
 * NOTE: All lines in this function are represented parametrically by
 * a point, P(x0, y0, z0) and a direction normal, D = ax + by + cz.
 * Any point on a line can be expressed by one variable 't', where
 *
 * X = a*t + x0,	e.g., X = Dx*t + Px
 * Y = b*t + y0,
 * Z = c*t + z0.
 *
 * First, convert the line to the coordinate system of a "standard"
 * torus.  This is a torus which lies in the X-Y plane, circles the
 * origin, and whose primary radius is one.  The secondary radius is
 * alpha = (R2/R1) of the original torus where (0 < alpha <= 1).
 *
 * Then find the equation of that line and the standard torus, which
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
rt_tor_shot(struct soltab *stp, register struct xray *rp, struct application *ap, struct seg *seghead)
{
    register struct tor_specific *tor =
	(struct tor_specific *)stp->st_specific;
    register struct seg *segp;
    vect_t dprime;		/* D' */
    vect_t pprime;		/* P' */
    vect_t work;		/* temporary vector */
    bn_poly_t C;		/* The final equation */
    bn_complex_t val[4];		/* The complex roots */
    double k[4];		/* The real roots */
    register int i;
    int j;
    bn_poly_t A, Asqr;
    bn_poly_t X2_Y2;		/* X**2 + Y**2 */
    vect_t cor_pprime;	/* new ray origin */
    fastf_t cor_proj;

    /* Convert vector into the space of the unit torus */
    MAT4X3VEC(dprime, tor->tor_SoR, rp->r_dir);
    VUNITIZE(dprime);

    VSUB2(work, rp->r_pt, tor->tor_V);
    MAT4X3VEC(pprime, tor->tor_SoR, work);

    /* normalize distance from torus.  substitute corrected pprime
     * which contains a translation along ray direction to closest
     * approach to vertex of torus.  Translating ray origin along
     * direction of ray to closest pt. to origin of solid's coordinate
     * system, new ray origin is 'cor_pprime'.
     */
    cor_proj = VDOT(pprime, dprime);
    VSCALE(cor_pprime, dprime, cor_proj);
    VSUB2(cor_pprime, pprime, cor_pprime);

    /* Given a line and a ratio, alpha, finds the equation of the unit
     * torus in terms of the variable 't'.
     *
     * The equation for the torus is:
     *
     * [ X**2 + Y**2 + Z**2 + (1 - alpha**2) ]**2 - 4*(X**2 + Y**2) = 0
     *
     * First, find X, Y, and Z in terms of 't' for this line, then
     * substitute them into the equation above.
     *
     * Wx = Dx*t + Px
     *
     * Wx**2 = Dx**2 * t**2  +  2 * Dx * Px  +  Px**2
     *		[0]                [1]           [2]    dgr=2
     */
    X2_Y2.dgr = 2;
    X2_Y2.cf[0] = dprime[X] * dprime[X] + dprime[Y] * dprime[Y];
    X2_Y2.cf[1] = 2.0 * (dprime[X] * cor_pprime[X] +
			 dprime[Y] * cor_pprime[Y]);
    X2_Y2.cf[2] = cor_pprime[X] * cor_pprime[X] +
	cor_pprime[Y] * cor_pprime[Y];

    /* A = X2_Y2 + Z2 */
    A.dgr = 2;
    A.cf[0] = X2_Y2.cf[0] + dprime[Z] * dprime[Z];
    A.cf[1] = X2_Y2.cf[1] + 2.0 * dprime[Z] * cor_pprime[Z];
    A.cf[2] = X2_Y2.cf[2] + cor_pprime[Z] * cor_pprime[Z] +
	1.0 - tor->tor_alpha * tor->tor_alpha;

    /* Inline expansion of (void) bn_poly_mul(&Asqr, &A, &A) */
    /* Both polys have degree two */
    Asqr.dgr = 4;
    Asqr.cf[0] = A.cf[0] * A.cf[0];
    Asqr.cf[1] = A.cf[0] * A.cf[1] + A.cf[1] * A.cf[0];
    Asqr.cf[2] = A.cf[0] * A.cf[2] + A.cf[1] * A.cf[1] + A.cf[2] * A.cf[0];
    Asqr.cf[3] = A.cf[1] * A.cf[2] + A.cf[2] * A.cf[1];
    Asqr.cf[4] = A.cf[2] * A.cf[2];

    /* Inline expansion of bn_poly_scale(&X2_Y2, 4.0) and
     * bn_poly_sub(&C, &Asqr, &X2_Y2).
     */
    C.dgr   = 4;
    C.cf[0] = Asqr.cf[0];
    C.cf[1] = Asqr.cf[1];
    C.cf[2] = Asqr.cf[2] - X2_Y2.cf[0] * 4.0;
    C.cf[3] = Asqr.cf[3] - X2_Y2.cf[1] * 4.0;
    C.cf[4] = Asqr.cf[4] - X2_Y2.cf[2] * 4.0;

    /* It is known that the equation is 4th order.  Therefore, if the
     * root finder returns other than 4 roots, error.
     */
    if ((i = rt_poly_roots(&C, val, stp->st_dp->d_namep)) != 4) {
	if (i > 0) {
	    bu_log("tor:  rt_poly_roots() 4!=%d\n", i);
	    bn_pr_roots(stp->st_name, val, i);
	} else if (i < 0) {
	    static int reported=0;
	    bu_log("LIBRT: The root solver failed to converge on a solution for %s\n", stp->st_dp->d_namep);
	    if (!reported) {
		VPRINT("while shooting from:\t", rp->r_pt);
		VPRINT("while shooting at:\t", rp->r_dir);
		bu_log("Additional torus convergence failure details will be suppressed.\n");
		reported=1;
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
    for (j=0, i=0; j < 4; j++) {
	if (NEAR_ZERO(val[j].im, ap->a_rt_i->rti_tol.dist))
	    k[i++] = val[j].re;
    }

    /* reverse above translation by adding distance to all 'k' values.
     */
    for (j = 0; j < i; ++j)
	k[j] -= cor_proj;

    /* Here, 'i' is number of points found */
    switch (i) {
	case 0:
	    return 0;		/* No hit */

	default:
	    bu_log("rt_tor_shot: reduced 4 to %d roots\n", i);
	    bn_pr_roots(stp->st_name, val, 4);
	    return 0;		/* No hit */

	case 2:
	    {
		/* Sort most distant to least distant. */
		fastf_t u;
		if ((u=k[0]) < k[1]) {
		    /* bubble larger towards [0] */
		    k[0] = k[1];
		    k[1] = u;
		}
	    }
	    break;
	case 4:
	    {
		register short n;
		register short lim;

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

    /* torus self-intersects, eliminate interior points */
    if (tor->tor_r2 > tor->tor_r1) {
	point_t hp = VINIT_ZERO;
	VJOIN1(hp, rp->r_pt, k[1]*tor->tor_r1, rp->r_dir);
	if (inside_overlapping_region(tor, hp)) {
	    k[1] = k[3];
	    i = 2;
	}
    }

    /* Now, t[0] > t[npts-1] */
    /* k[1] is entry point, and k[0] is next exit point */
    RT_GET_SEG(segp, ap->a_resource);
    segp->seg_stp = stp;
    segp->seg_in.hit_dist = k[1]*tor->tor_r1;
    segp->seg_out.hit_dist = k[0]*tor->tor_r1;
    segp->seg_in.hit_surfno = segp->seg_out.hit_surfno = 0;
    /* Set aside vector for rt_tor_norm() later */
    VJOIN1(segp->seg_in.hit_vpriv, pprime, k[1], dprime);
    VJOIN1(segp->seg_out.hit_vpriv, pprime, k[0], dprime);
    BU_LIST_INSERT(&(seghead->l), &(segp->l));

    if (i == 2)
	return 2;			/* HIT */

    /* 4 points */
    /* k[3] is entry point, and k[2] is last exit point */
    RT_GET_SEG(segp, ap->a_resource);
    segp->seg_stp = stp;
    segp->seg_in.hit_dist = k[3]*tor->tor_r1;
    segp->seg_out.hit_dist = k[2]*tor->tor_r1;
    segp->seg_in.hit_surfno = segp->seg_out.hit_surfno = 1;
    VJOIN1(segp->seg_in.hit_vpriv, pprime, k[3], dprime);
    VJOIN1(segp->seg_out.hit_vpriv, pprime, k[2], dprime);
    BU_LIST_INSERT(&(seghead->l), &(segp->l));
    return 4;			/* HIT */
}


#define RT_TOR_SEG_MISS(SEG)		(SEG).seg_stp=(struct soltab *) 0;
/**
 * This is the Becker vector version
 */
C_DECL void
rt_tor_vshot(struct soltab **stp, struct xray **rp, struct seg *segp, int n, struct application *ap)
    /* An array of solid pointers */
    /* An array of ray pointers */
    /* array of segs (results returned) */
    /* Number of ray/object pairs */

{
    register int i;
    register struct tor_specific *tor;
    vect_t dprime;		/* D' */
    vect_t pprime;		/* P' */
    vect_t work;		/* temporary vector */
    bn_poly_t *C;		/* The final equation */
    bn_complex_t (*val)[4];	/* The complex roots */
    int num_roots;
    int num_zero;
    bn_poly_t A, Asqr;
    bn_poly_t X2_Y2;		/* X**2 + Y**2 */
    vect_t cor_pprime;	/* new ray origin */
    fastf_t *cor_proj;

    if (!stp || !(*stp) || !rp || !segp || !ap)
	return;

    /* Allocate space for polys and roots */
    C = (bn_poly_t *)bu_malloc(n * sizeof(bn_poly_t), "tor bn_poly_t");
    val = (bn_complex_t (*)[4])bu_malloc(n * sizeof(bn_complex_t) * 4,
					 "tor bn_complex_t");
    cor_proj = (fastf_t *)bu_malloc(n * sizeof(fastf_t), "tor proj");

    /* Initialize seg_stp to assume hit (zero will then flag miss) */
    for (i = 0; i < n; i++) segp[i].seg_stp = stp[i];

    /* for each ray/torus pair */
    for (i = 0; i < n; i++) {
	if (segp[i].seg_stp == 0) continue;	/* Skip */
	tor = (struct tor_specific *)stp[i]->st_specific;

	/* Convert vector into the space of the unit torus */
	MAT4X3VEC(dprime, tor->tor_SoR, rp[i]->r_dir);
	VUNITIZE(dprime);

	/* Use segp[i].seg_in.hit_normal as tmp to hold dprime */
	VMOVE(segp[i].seg_in.hit_normal, dprime);

	VSUB2(work, rp[i]->r_pt, tor->tor_V);
	MAT4X3VEC(pprime, tor->tor_SoR, work);

	/* Use segp[i].seg_out.hit_normal as tmp to hold pprime */
	VMOVE(segp[i].seg_out.hit_normal, pprime);

	/* normalize distance from torus.  substitute corrected pprime
	 * which contains a translation along ray direction to closest
	 * approach to vertex of torus.  Translating ray origin along
	 * direction of ray to closest pt. to origin of solid's
	 * coordinate system, new ray origin is 'cor_pprime'.
	 */
	cor_proj[i] = VDOT(pprime, dprime);
	VSCALE(cor_pprime, dprime, cor_proj[i]);
	VSUB2(cor_pprime, pprime, cor_pprime);

	/*
	 * Given a line and a ratio, alpha, finds the equation of the
	 * unit torus in terms of the variable 't'.
	 *
	 * The equation for the torus is:
	 *
	 * [X**2 + Y**2 + Z**2 + (1 - alpha**2)]**2 - 4*(X**2 + Y**2) =0
	 *
	 * First, find X, Y, and Z in terms of 't' for this line, then
	 * substitute them into the equation above.
	 *
	 * Wx = Dx*t + Px
	 *
	 * Wx**2 = Dx**2 * t**2  +  2 * Dx * Px  +  Px**2
	 *		[0]             [1]           [2]    dgr=2
	 */
	X2_Y2.dgr = 2;
	X2_Y2.cf[0] = dprime[X] * dprime[X] + dprime[Y] * dprime[Y];
	X2_Y2.cf[1] = 2.0 * (dprime[X] * cor_pprime[X] +
			     dprime[Y] * cor_pprime[Y]);
	X2_Y2.cf[2] = cor_pprime[X] * cor_pprime[X] +
	    cor_pprime[Y] * cor_pprime[Y];

	/* A = X2_Y2 + Z2 */
	A.dgr = 2;
	A.cf[0] = X2_Y2.cf[0] + dprime[Z] * dprime[Z];
	A.cf[1] = X2_Y2.cf[1] + 2.0 * dprime[Z] * cor_pprime[Z];
	A.cf[2] = X2_Y2.cf[2] + cor_pprime[Z] * cor_pprime[Z] +
	    1.0 - tor->tor_alpha * tor->tor_alpha;

	/* Inline expansion of (void) bn_poly_mul(&Asqr, &A, &A) */
	/* Both polys have degree two */
	Asqr.dgr = 4;
	Asqr.cf[0] = A.cf[0] * A.cf[0];
	Asqr.cf[1] = A.cf[0] * A.cf[1] +
	    A.cf[1] * A.cf[0];
	Asqr.cf[2] = A.cf[0] * A.cf[2] +
	    A.cf[1] * A.cf[1] +
	    A.cf[2] * A.cf[0];
	Asqr.cf[3] = A.cf[1] * A.cf[2] +
	    A.cf[2] * A.cf[1];
	Asqr.cf[4] = A.cf[2] * A.cf[2];

	/* Inline expansion of (void) bn_poly_scale(&X2_Y2, 4.0) */
	X2_Y2.cf[0] *= 4.0;
	X2_Y2.cf[1] *= 4.0;
	X2_Y2.cf[2] *= 4.0;

	/* Inline expansion of (void) bn_poly_sub(&C, &Asqr, &X2_Y2) */
	/* offset is known to be 2 */
	C[i].dgr	= 4;
	C[i].cf[0] = Asqr.cf[0];
	C[i].cf[1] = Asqr.cf[1];
	C[i].cf[2] = Asqr.cf[2] - X2_Y2.cf[0];
	C[i].cf[3] = Asqr.cf[3] - X2_Y2.cf[1];
	C[i].cf[4] = Asqr.cf[4] - X2_Y2.cf[2];
    }

    /* Unfortunately finding the 4th order roots are too ugly to
     * expand the root solving manually.
     */
    for (i = 0; i < n; i++) {
	if (segp[i].seg_stp == 0) continue;	/* Skip */

	/* It is known that the equation is 4th order.  Therefore, if
	 * the root finder returns other than 4 roots, error.
	 */
	if ((num_roots = rt_poly_roots(&(C[i]), &(val[i][0]), (*stp)->st_dp->d_namep)) != 4) {
	    if (num_roots > 0) {
		bu_log("tor:  rt_poly_roots() 4!=%d\n", num_roots);
		bn_pr_roots("tor", val[i], num_roots);
	    } else if (num_roots < 0) {
		static int reported=0;
		bu_log("LIBRT: The root solver failed to converge on a solution for %s\n", stp[i]->st_dp->d_namep);
		if (!reported) {
		    VPRINT("while shooting from:\t", rp[i]->r_pt);
		    VPRINT("while shooting at:\t", rp[i]->r_dir);
		    bu_log("Additional torus convergence failure details will be suppressed.\n");
		    reported=1;
		}
	    }
	    RT_TOR_SEG_MISS(segp[i]);		/* MISS */
	}
    }

    /* for each ray/torus pair */
    for (i = 0; i < n; i++) {
	if (segp[i].seg_stp == 0) continue; /* Skip */

	/* Only real roots indicate an intersection in real space.
	 *
	 * Look at each root returned; if the imaginary part is zero
	 * or sufficiently close, then use the real part as one value
	 * of 't' for the intersections
	 */
	/* Also reverse translation by adding distance to all 'k' values. */
	/* Reuse C to hold k values */
	num_zero = 0;
	if (NEAR_ZERO(val[i][0].im, ap->a_rt_i->rti_tol.dist))
	    C[i].cf[num_zero++] = val[i][0].re - cor_proj[i];
	if (NEAR_ZERO(val[i][1].im, ap->a_rt_i->rti_tol.dist)) {
	    C[i].cf[num_zero++] = val[i][1].re - cor_proj[i];
	}
	if (NEAR_ZERO(val[i][2].im, ap->a_rt_i->rti_tol.dist)) {
	    C[i].cf[num_zero++] = val[i][2].re - cor_proj[i];
	}
	if (NEAR_ZERO(val[i][3].im, ap->a_rt_i->rti_tol.dist)) {
	    C[i].cf[num_zero++] = val[i][3].re - cor_proj[i];
	}
	C[i].dgr   = num_zero;

	/* Here, 'i' is number of points found */
	if (num_zero == 0) {
	    RT_TOR_SEG_MISS(segp[i]);		/* MISS */
	} else if (num_zero != 2 && num_zero != 4) {
	    RT_TOR_SEG_MISS(segp[i]);		/* MISS */
	}
    }

    /* Process each one segment hit */
    for (i = 0; i < n; i++) {
	if (segp[i].seg_stp == 0) continue; /* Skip */
	if (C[i].dgr != 2) continue;  /* Not one segment */

	tor = (struct tor_specific *)stp[i]->st_specific;

	/* segp[i].seg_in.hit_normal holds dprime */
	/* segp[i].seg_out.hit_normal holds pprime */
	if (C[i].cf[1] < C[i].cf[0]) {
	    /* C[i].cf[1] is entry point */
	    segp[i].seg_in.hit_dist = C[i].cf[1]*tor->tor_r1;
	    segp[i].seg_out.hit_dist = C[i].cf[0]*tor->tor_r1;
	    /* Set aside vector for rt_tor_norm() later */
	    VJOIN1(segp[i].seg_in.hit_vpriv,
		   segp[i].seg_out.hit_normal,
		   C[i].cf[1], segp[i].seg_in.hit_normal);
	    VJOIN1(segp[i].seg_out.hit_vpriv,
		   segp[i].seg_out.hit_normal,
		   C[i].cf[0], segp[i].seg_in.hit_normal);
	} else {
	    /* C[i].cf[0] is entry point */
	    segp[i].seg_in.hit_dist = C[i].cf[0]*tor->tor_r1;
	    segp[i].seg_out.hit_dist = C[i].cf[1]*tor->tor_r1;
	    /* Set aside vector for rt_tor_norm() later */
	    VJOIN1(segp[i].seg_in.hit_vpriv,
		   segp[i].seg_out.hit_normal,
		   C[i].cf[0], segp[i].seg_in.hit_normal);
	    VJOIN1(segp[i].seg_out.hit_vpriv,
		   segp[i].seg_out.hit_normal,
		   C[i].cf[1], segp[i].seg_in.hit_normal);
	}
    }

    /* Process each two segment hit */
    for (i = 0; i < n; i++) {

	if (segp[i].seg_stp == 0) continue;	/* Skip */
	if (C[i].dgr != 4) continue;  /* Not two segment */

	tor = (struct tor_specific *)stp[i]->st_specific;

	/* Sort most distant to least distant. */
	rt_pnt_sort(C[i].cf, 4);
	/* Now, t[0] > t[npts-1] */

	/* segp[i].seg_in.hit_normal holds dprime */
	VMOVE(dprime, segp[i].seg_in.hit_normal);
	/* segp[i].seg_out.hit_normal holds pprime */
	VMOVE(pprime, segp[i].seg_out.hit_normal);

	/* C[i].cf[1] is entry point */
	segp[i].seg_in.hit_dist =  C[i].cf[1]*tor->tor_r1;
	segp[i].seg_out.hit_dist = C[i].cf[0]*tor->tor_r1;
	/* Set aside vector for rt_tor_norm() later */
	VJOIN1(segp[i].seg_in.hit_vpriv, pprime, C[i].cf[1], dprime);
	VJOIN1(segp[i].seg_out.hit_vpriv, pprime, C[i].cf[0], dprime);
    }

    /* Free tmp space used */
    bu_free((char *)C, "tor C");
    bu_free((char *)val, "tor val");
    bu_free((char *)cor_proj, "tor cor_proj");
}


/**
 * Compute the normal to the torus, given a point on the UNIT TORUS
 * centered at the origin on the X-Y plane.  The gradient of the torus
 * at that point is in fact the normal vector, which will have to be
 * given unit length.  To make this useful for the original torus, it
 * will have to be rotated back to the orientation of the original
 * torus.
 *
 * Given that the equation for the unit torus is:
 *
 *	[ X**2 + Y**2 + Z**2 + (1 - alpha**2) ]**2 - 4*(X**2 + Y**2)  =  0
 *
 * let w = X**2 + Y**2 + Z**2 + (1 - alpha**2), then the equation becomes:
 *
 *	w**2 - 4*(X**2 + Y**2)  =  0
 *
 * For f(x, y, z) = 0, the gradient of f() is (df/dx, df/dy, df/dz).
 *
 *	df/dx = 2 * w * 2 * x - 8 * x	= (4 * w - 8) * x
 *	df/dy = 2 * w * 2 * y - 8 * y	= (4 * w - 8) * y
 *	df/dz = 2 * w * 2 * z		= 4 * w * z
 *
 * Since we rescale the gradient (normal) to unity, we divide the
 * above equations by four here.
 */
C_DECL void
rt_tor_norm(register struct hit *hitp, struct soltab *stp, register struct xray *rp)
{
    register struct tor_specific *tor =
	(struct tor_specific *)stp->st_specific;

    fastf_t w;
    vect_t work;

    VJOIN1(hitp->hit_point, rp->r_pt, hitp->hit_dist, rp->r_dir);
    w = hitp->hit_vpriv[X]*hitp->hit_vpriv[X] +
	hitp->hit_vpriv[Y]*hitp->hit_vpriv[Y] +
	hitp->hit_vpriv[Z]*hitp->hit_vpriv[Z] +
	1.0 - tor->tor_alpha*tor->tor_alpha;
    VSET(work,
	 (w - 2.0) * hitp->hit_vpriv[X],
	 (w - 2.0) * hitp->hit_vpriv[Y],
	 w * hitp->hit_vpriv[Z]);
    VUNITIZE(work);

    MAT3X3VEC(hitp->hit_normal, tor->tor_invR, work);
}


/**
 * Return the curvature of the torus.
 */
C_DECL void
rt_tor_curve(register struct curvature *cvp, register struct hit *hitp, struct soltab *stp)
{
    register struct tor_specific *tor =
	(struct tor_specific *)stp->st_specific;
    vect_t w4, w5;
    fastf_t nx, ny, nz, x_1, y_1, z_1;
    fastf_t d;

    nx = tor->tor_N[X];
    ny = tor->tor_N[Y];
    nz = tor->tor_N[Z];

    /* vector from V to hit point */
    VSUB2(w4, hitp->hit_point, tor->tor_V);

    if (!NEAR_ZERO(nz, 0.00001)) {
	z_1 = w4[Z]*nx*nx + w4[Z]*ny*ny - w4[X]*nx*nz - w4[Y]*ny*nz;
	x_1 = (nx*(z_1-w4[Z])/nz) + w4[X];
	y_1 = (ny*(z_1-w4[Z])/nz) + w4[Y];
    } else if (!NEAR_ZERO(ny, 0.00001)) {
	y_1 = w4[Y]*nx*nx + w4[Y]*nz*nz - w4[X]*nx*ny - w4[Z]*ny*nz;
	x_1 = (nx*(y_1-w4[Y])/ny) + w4[X];
	z_1 = (nz*(y_1-w4[Y])/ny) + w4[Z];
    } else {
	x_1 = w4[X]*ny*ny + w4[X]*nz*nz - w4[Y]*nx*ny - w4[Z]*nz*nx;
	y_1 = (ny*(x_1-w4[X])/nx) + w4[Y];
	z_1 = (nz*(x_1-w4[X])/nx) + w4[Z];
    }
    d = sqrt(x_1*x_1 + y_1*y_1 + z_1*z_1);

    cvp->crv_c1 = (tor->tor_r1 - d) / (d * tor->tor_r2);
    cvp->crv_c2 = -1.0 / tor->tor_r2;

    w4[X] = x_1 / d;
    w4[Y] = y_1 / d;
    w4[Z] = z_1 / d;
    VCROSS(w5, tor->tor_N, w4);
    VCROSS(cvp->crv_pdir, w5, hitp->hit_normal);
    VUNITIZE(cvp->crv_pdir);
}


C_DECL void
rt_tor_uv(struct application *ap, struct soltab *stp, struct hit *hitp, struct uvcoord *uvp)
{
    struct tor_specific *tor = (struct tor_specific *) stp->st_specific;
    vect_t work;
    vect_t pprime;
    vect_t pprime2;
    fastf_t costheta;

    if (ap) RT_CK_APPLICATION(ap);
    if (stp) RT_CK_SOLTAB(stp);
    if (!hitp || !uvp)
	return;
    RT_CK_HIT(hitp);

    VSUB2(work, hitp->hit_point, tor->tor_V);
    MAT4X3VEC(pprime, tor->tor_SoR, work);
    /*
     * -pi/2 <= atan2(x, y) <= pi/2
     */
    uvp->uv_u = atan2(pprime[Y], pprime[X]) * M_1_2PI + 0.5;

    VSET(work, pprime[X], pprime[Y], 0.0);
    VUNITIZE(work);
    VSUB2(pprime2, pprime, work);
    VUNITIZE(pprime2);
    costheta = VDOT(pprime2, work);
    uvp->uv_v = atan2(pprime2[Z], costheta) * M_1_2PI + 0.5;
}


C_DECL void
rt_tor_free(struct soltab *stp)
{
    register struct tor_specific *tor =
	(struct tor_specific *)stp->st_specific;

    BU_PUT(tor, struct tor_specific);
}


/**
 * Given a circle with a specified radius, determine the minimum
 * number of straight line segments that the circle can be
 * approximated with, while still meeting the given maximum
 * permissible error distance.  Form a chord (straight line) by
 * connecting the start and end points found when sweeping a 'radius'
 * arc through angle 'theta'.
 *
 * The error distance is the distance between where a radius line at
 * angle theta/2 hits the chord, and where it hits the circle (at
 * 'radius' distance).
 *
 * error_distance = radius * (1 - cos(theta/2))
 *
 * or
 *
 * theta = 2 * acos(1 - error_distance / radius)
 *
 * Returns -
 * number of segments.  Always at least 6.
 */
int
rt_num_circular_segments(double maxerr, double radius)
{
    register fastf_t cos_half_theta;
    register fastf_t half_theta;
    int n;

    if (radius <= SMALL_FASTF || maxerr <= SMALL_FASTF || maxerr >= radius) {
	/* Return a default number of segments */
	return 6;
    }
    cos_half_theta = 1.0 - maxerr / radius;

    /* There does not seem to be any reasonable way to express the
     * acos in terms of an atan2(), so extra checking is done.  only
     * proceed if the cosine is between 0 and 1.
     */
    if (cos_half_theta <= SMALL_FASTF || cos_half_theta-1.0 >= -SMALL_FASTF) {
	/* Return a default number of segments */
	return 6;
    }

    half_theta = acos(cos_half_theta);

    if (half_theta <= SMALL_FASTF) {
	/* A very large number of segments will be needed.  Impose an
	 * upper bound here
	 */
	return 360*10;
    }
    n = (M_PI / half_theta) + 0.99;

    /* Impose the limits again */
    if (n <= 6) return 6;
    if (n >= 360*10) return 360*10;
    return n;
}

static int
tor_ellipse_points(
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
rt_tor_adaptive_plot(struct bu_list *vhead, struct rt_db_internal *ip, const struct bn_tol *tol, const struct bview *v, fastf_t s_size)
{
    vect_t a, b, tor_a, tor_b, tor_h, center;
    fastf_t mag_a, mag_b, mag_h;
    struct rt_tor_internal *tor;
    fastf_t radian, radian_step;
    int i, num_ellipses, points_per_ellipse;

    BU_CK_LIST_HEAD(vhead);
    RT_CK_DB_INTERNAL(ip);
    struct bu_list *vlfree = &rt_vlfree;
    tor = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tor);

    fastf_t point_spacing = solid_point_spacing(v, s_size);

    VMOVE(tor_a, tor->a);
    mag_a = tor->r_a;

    VSCALE(tor_h, tor->h, tor->r_h);
    mag_h = tor->r_h;

    VCROSS(tor_b, tor_a, tor_h);
    VUNITIZE(tor_b);
    VSCALE(tor_b, tor_b, mag_a);
    mag_b = mag_a;

    /* plot outer circular contour */
    VJOIN1(a, tor_a, mag_h / mag_a, tor_a);
    VJOIN1(b, tor_b, mag_h / mag_b, tor_b);

    points_per_ellipse = tor_ellipse_points(a, b, point_spacing);
    if (points_per_ellipse < 6) {
	points_per_ellipse = 6;
    }

    plot_ellipse(vlfree, vhead, tor->v, a, b, points_per_ellipse);

    /* plot inner circular contour */
    VJOIN1(a, tor_a, -1.0 * mag_h / mag_a, tor_a);
    VJOIN1(b, tor_b, -1.0 * mag_h / mag_b, tor_b);

    points_per_ellipse = tor_ellipse_points(a, b, point_spacing);
    if (points_per_ellipse < 6) {
	points_per_ellipse = 6;
    }

    plot_ellipse(vlfree, vhead, tor->v, a, b, points_per_ellipse);

    /* Draw parallel circles to show the primitive's most extreme points along
     * +h/-h.
     */
    points_per_ellipse = tor_ellipse_points(tor_a, tor_b, point_spacing);
    if (points_per_ellipse < 6) {
	points_per_ellipse = 6;
    }

    VADD2(center, tor->v, tor_h);
    plot_ellipse(vlfree, vhead, center, tor_a, tor_b, points_per_ellipse);

    VJOIN1(center, tor->v, -1.0, tor_h);
    plot_ellipse(vlfree, vhead, center, tor_a, tor_b, points_per_ellipse);

    /* draw circular radial cross sections */
    VMOVE(b, tor_h);

    num_ellipses = primitive_curve_count(ip, tol, v->gv_s->curve_scale, s_size);
    if (num_ellipses < 3) {
	num_ellipses = 3;
    }

    radian_step = M_2PI / num_ellipses;
    radian = 0;
    for (i = 0; i < num_ellipses; ++i) {
	ellipse_point_at_radian(center, tor->v, tor_a, tor_b, radian);

	VJOIN1(a, center, -1.0, tor->v);
	VUNITIZE(a);
	VSCALE(a, a, mag_h);

	plot_ellipse(vlfree, vhead, center, a, b, points_per_ellipse);

	radian += radian_step;
    }

    return 0;
}

/**
 * The TORUS has the following input fields:
 * ti.v V from origin to center
 * ti.h Radius Vector, Normal to plane of torus
 * ti.a, ti.b perpendicular, to CENTER of torus (for top, bottom)
 */
C_DECL int
rt_tor_plot(struct bu_list *vhead, struct rt_db_internal *ip, const struct bg_tess_tol *ttol, const struct bn_tol *UNUSED(tol), const struct bview *UNUSED(info))
{
    fastf_t alpha;
    fastf_t beta;
    fastf_t cos_alpha, sin_alpha;
    fastf_t cos_beta, sin_beta;
    fastf_t dist_to_rim;
    struct rt_tor_internal *tip;
    int w;
    int nw = 8;
    int len;
    int nlen = 16;
    fastf_t *pts;
    vect_t G;
    vect_t radius;
    vect_t edge;
    fastf_t rel;

    BU_CK_LIST_HEAD(vhead);
    RT_CK_DB_INTERNAL(ip);
    struct bu_list *vlfree = &rt_vlfree;
    tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);

    /* Use abs(r_h) so negative r_h (same surface, opposite orientation)
     * yields the correct segment count. */
    {
	fastf_t r_h_abs = fabs(tip->r_h);

	/* Uniformly select the tighter of abs/rel tolerance, falling back to
	 * 10 % of the outer torus diameter when neither is specified.
	 * This matches the behaviour of all other curved primitives. */
	rel = primitive_get_absolute_tolerance(ttol, 2.0 * (tip->r_a + r_h_abs));
	nlen = rt_num_circular_segments(rel, tip->r_a);
	nw   = rt_num_circular_segments(rel, r_h_abs);

	/* Apply surface-normal tolerance if it demands more segments.
	 * For a facet subtending angle theta the normal deviates by theta/2
	 * at the edges; note 1-degree tolerance requires ~180 segs/circle. */
	if (ttol->norm > 0.0) {
	    register int nseg;
	    fastf_t min_ntol = prim_min_norm_tol();
	    fastf_t ntol_eff = (ttol->norm < min_ntol) ? min_ntol : ttol->norm;
	    nseg = (int)(M_PI / ntol_eff + 0.99);
	    if (nseg > nlen) nlen = nseg;
	    if (nseg > nw)   nw   = nseg;
	}
    }

    /* Compute the points on the surface of the torus */
    dist_to_rim = tip->r_h/tip->r_a;
    pts = (fastf_t *)bu_malloc(nw * nlen * sizeof(point_t),
			       "rt_tor_plot pts[]");

#define TOR_PT(www, lll)	((((www)%nw)*nlen)+((lll)%nlen))
#define TOR_PTA(ww, ll)	(&pts[TOR_PT(ww, ll)*3])
#define TOR_NORM_A(ww, ll)	(&norms[TOR_PT(ww, ll)*3])

    for (len = 0; len < nlen; len++) {
	beta = M_2PI * len / nlen;
	cos_beta = cos(beta);
	sin_beta = sin(beta);
	/* G always points out to rim, along radius vector */
	VCOMB2(radius, cos_beta, tip->a, sin_beta, tip->b);
	/* We assume that |radius| = |A|.  Circular */
	VSCALE(G, radius, dist_to_rim);
	for (w = 0; w < nw; w++) {
	    alpha = M_2PI * w / nw;
	    cos_alpha = cos(alpha);
	    sin_alpha = sin(alpha);
	    VCOMB2(edge, cos_alpha, G, sin_alpha*tip->r_h, tip->h);
	    VADD3(TOR_PTA(w, len), tip->v, edge, radius);
	}
    }

    /* Draw lengthwise (around outside rim) */
    for (w = 0; w < nw; w++) {
	len = nlen-1;
	BV_ADD_VLIST(vlfree, vhead, TOR_PTA(w, len), BV_VLIST_LINE_MOVE);
	for (len = 0; len < nlen; len++) {
	    BV_ADD_VLIST(vlfree, vhead, TOR_PTA(w, len), BV_VLIST_LINE_DRAW);
	}
    }
    /* Draw around the "width" (1 cross section) */
    for (len = 0; len < nlen; len++) {
	w = nw-1;
	BV_ADD_VLIST(vlfree, vhead, TOR_PTA(w, len), BV_VLIST_LINE_MOVE);
	for (w = 0; w < nw; w++) {
	    BV_ADD_VLIST(vlfree, vhead, TOR_PTA(w, len), BV_VLIST_LINE_DRAW);
	}
    }

    bu_free((char *)pts, "rt_tor_plot pts[]");
    return 0;
}


/**
 * Tessellate the OUTER surface of a spindle torus (r_h > r_a).
 *
 * When the tube radius r_h exceeds the ring radius r_a the tube passes
 * through the torus symmetry axis and the surface self-intersects.  The
 * OUTER portion of that surface – i.e. the part where the radial distance
 * from the axis is non-negative – is itself a closed, genus-0 manifold
 * (sphere topology).  It spans the alpha range [-alpha_max, +alpha_max]
 * where alpha_max = acos(-r_a/r_h), and terminates at two "pinch-point"
 * poles on the symmetry axis.
 */
static int
rt_tor_spindle_tess(struct nmgregion **r, struct model *m,
		    const struct rt_tor_internal *tip, fastf_t r_h,
		    int nw, int nlen, const struct bn_tol *tol)
{
    int w, len, i, nfaces;
    fastf_t alpha, beta, cos_alpha, sin_alpha, cos_beta, sin_beta;
    fastf_t r_a = tip->r_a;
    fastf_t alpha_max, sin_alpha_max, pole_z, alpha_step, dist_to_rim;
    vect_t G, radius, edge;
    fastf_t *pts, *norms;
    point_t pole_bot_pt, pole_top_pt;
    struct vertex *vpole_bot = NULL, *vpole_top = NULL;
    struct vertex **verts;
    struct faceuse **faces;
    struct shell *s;
    struct vertex **vertp3[3];
    struct vertex **vertp4[4];
    int nfaces_max;

    /* Alpha range of the outer surface */
    alpha_max = acos(-r_a / r_h);
    sin_alpha_max = sqrt(1.0 - (r_a / r_h) * (r_a / r_h));
    pole_z = r_h * sin_alpha_max;	/* = sqrt(r_h^2 - r_a^2) */
    dist_to_rim = r_h / r_a;	/* scale factor: G = dist_to_rim * radius (same as normal torus) */

    /* Pole positions on the torus symmetry axis */
    VJOIN1(pole_bot_pt, tip->v, -pole_z, tip->h);
    VJOIN1(pole_top_pt, tip->v, +pole_z, tip->h);

    /* Allocate point/normal storage for nw x nlen grid (no poles in array) */
    pts   = (fastf_t *)bu_malloc(nw * nlen * sizeof(point_t), "spindle pts");
    norms = (fastf_t *)bu_malloc(nw * nlen * sizeof(vect_t),  "spindle norms");

/* Index into grid (alpha row w, beta column len). beta wraps around. */
#define SPTS(ww, ll)   (((ww) * nlen) + ((ll) % nlen))
#define SPTA(ww, ll)   (&pts[SPTS(ww, ll) * 3])
#define SNORM(ww, ll)  (&norms[SPTS(ww, ll) * 3])

    /* alpha rows span (-alpha_max, +alpha_max) exclusive of poles */
    alpha_step = 2.0 * alpha_max / (nw + 1);
    for (w = 0; w < nw; w++) {
	alpha = -alpha_max + (w + 1) * alpha_step;
	cos_alpha = cos(alpha);
	sin_alpha = sin(alpha);
	for (len = 0; len < nlen; len++) {
	    beta = M_2PI * len / nlen;
	    cos_beta = cos(beta);
	    sin_beta = sin(beta);
	    VCOMB2(radius, cos_beta, tip->a, sin_beta, tip->b);
	    VSCALE(G, radius, dist_to_rim);
	    VCOMB2(edge, cos_alpha, G, sin_alpha * r_h, tip->h);
	    VADD3(SPTA(w, len), tip->v, edge, radius);
	    VMOVE(SNORM(w, len), edge);
	    VUNITIZE(SNORM(w, len));
	}
    }

    /* Build NMG model */
    *r = nmg_mrsv(m);
    s  = BU_LIST_FIRST(shell, &(*r)->s_hd);

    verts = (struct vertex **)bu_calloc(nw * nlen, sizeof(struct vertex *),
					"spindle verts");
    nfaces_max = 2 * nlen + (nw - 1) * nlen;   /* 2 fans + middle quads */
    faces = (struct faceuse **)bu_calloc(nfaces_max, sizeof(struct faceuse *),
					 "spindle faces");
    nfaces = 0;

    /* Bottom fan: pole_bot → ring 0
     * winding (pole, ring[j+1], ring[j]) gives outward (downward) normal */
    for (len = 0; len < nlen; len++) {
	vertp3[0] = &vpole_bot;
	vertp3[1] = &verts[SPTS(0, len + 1)];
	vertp3[2] = &verts[SPTS(0, len)];
	if ((faces[nfaces++] = nmg_cmface(s, vertp3, 3)) == (struct faceuse *)0) {
	    bu_log("rt_tor_spindle_tess: nmg_cmface failed (bottom fan len=%d)\n", len);
	    nfaces--;
	}
    }

    /* Middle quads: same winding convention as the normal torus */
    for (w = 0; w < nw - 1; w++) {
	for (len = 0; len < nlen; len++) {
	    vertp4[0] = &verts[SPTS(w,     len)];
	    vertp4[1] = &verts[SPTS(w,     len + 1)];
	    vertp4[2] = &verts[SPTS(w + 1, len + 1)];
	    vertp4[3] = &verts[SPTS(w + 1, len)];
	    if ((faces[nfaces++] = nmg_cmface(s, vertp4, 4)) == (struct faceuse *)0) {
		bu_log("rt_tor_spindle_tess: nmg_cmface failed (mid w=%d len=%d)\n", w, len);
		nfaces--;
	    }
	}
    }

    /* Top fan: ring nw-1 → pole_top
     * winding (pole, ring[j], ring[j+1]) gives outward (upward) normal */
    for (len = 0; len < nlen; len++) {
	vertp3[0] = &vpole_top;
	vertp3[1] = &verts[SPTS(nw - 1, len)];
	vertp3[2] = &verts[SPTS(nw - 1, len + 1)];
	if ((faces[nfaces++] = nmg_cmface(s, vertp3, 3)) == (struct faceuse *)0) {
	    bu_log("rt_tor_spindle_tess: nmg_cmface failed (top fan len=%d)\n", len);
	    nfaces--;
	}
    }

    /* Assign vertex geometry */
    nmg_vertex_gv(vpole_bot, pole_bot_pt);
    nmg_vertex_gv(vpole_top, pole_top_pt);
    for (w = 0; w < nw; w++)
	for (len = 0; len < nlen; len++)
	    nmg_vertex_gv(verts[SPTS(w, len)], SPTA(w, len));

    /* Compute plane equations for all faces */
    for (i = 0; i < nfaces; i++) {
	if (nmg_fu_planeeqn(faces[i], tol) < 0) {
	    bu_free((char *)pts,   "spindle pts");
	    bu_free((char *)norms, "spindle norms");
	    bu_free((char *)verts, "spindle verts");
	    bu_free((char *)faces, "spindle faces");
	    return -1;
	}
    }

    /* Assign vertexuse normals for grid vertices */
    for (w = 0; w < nw; w++) {
	for (len = 0; len < nlen; len++) {
	    struct vertexuse *vu;
	    vect_t rev_norm;
	    VREVERSE(rev_norm, SNORM(w, len));
	    for (BU_LIST_FOR(vu, vertexuse, &verts[SPTS(w, len)]->vu_hd)) {
		struct faceuse *fu = nmg_find_fu_of_vu(vu);
		NMG_CK_FACEUSE(fu);
		if (fu->orientation == OT_SAME)
		    nmg_vertexuse_nv(vu, SNORM(w, len));
		else if (fu->orientation == OT_OPPOSITE)
		    nmg_vertexuse_nv(vu, rev_norm);
	    }
	}
    }

#undef SPTS
#undef SPTA
#undef SNORM

    nmg_keu_zl(s, tol);
    nmg_region_a(*r, tol);

    bu_free((char *)pts,   "spindle pts");
    bu_free((char *)norms, "spindle norms");
    bu_free((char *)verts, "spindle verts");
    bu_free((char *)faces, "spindle faces");
    return 0;
}


C_DECL int
rt_tor_tess(struct nmgregion **r, struct model *m, struct rt_db_internal *ip, const struct bg_tess_tol *ttol, const struct bn_tol *tol)
{
    fastf_t alpha;
    fastf_t beta;
    fastf_t cos_alpha, sin_alpha;
    fastf_t cos_beta, sin_beta;
    fastf_t dist_to_rim;
    fastf_t r_h_eff;	/**< @brief effective tube radius (absolute value of r_h) */
    struct rt_tor_internal *tip;
    int w;
    int nw = 6;
    int len;
    int nlen = 6;
    fastf_t *pts;
    vect_t G;
    vect_t radius;
    vect_t edge;
    struct shell *s;
    struct vertex **verts;
    struct faceuse **faces;
    fastf_t *norms;
    struct vertex **vertp[4];
    int nfaces;
    int i;

    RT_CK_DB_INTERNAL(ip);
    BG_CK_TESS_TOL(ttol);
    BN_CK_TOL(tol);
    tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);

    /* validate r_a */
    if (tip->r_a <= 0.0) {
	bu_log("rt_tor_tess: r1 (r_a=%g) must be > 0\n", tip->r_a);
	return -1;
    }

    /* Accept negative r_h by using its absolute value: the resulting surface
     * is geometrically identical to |r_h| (the parametric surface is the same
     * shape regardless of sign, since the tube sweeps a full 2*pi).      */
    r_h_eff = tip->r_h;
    if (r_h_eff < 0.0) {
	bu_log("rt_tor_tess: r_h (%g) is negative; using |r_h| = %g\n",
	       tip->r_h, -tip->r_h);
	r_h_eff = -tip->r_h;
    }
    if (r_h_eff <= 0.0) {
	bu_log("rt_tor_tess: r2 (r_h=%g) must be != 0\n", tip->r_h);
	return -1;
    }

    /* A tube radius below the calculational tolerance is a zero-volume object.
     * Return an empty (zero-face) mesh so that CSG facetization can treat this
     * primitive as a no-op and keep going rather than failing. */
    if (r_h_eff < tol->dist) {
	bu_log("rt_tor_tess: tube radius (%g) smaller than calculational tolerance (%g); returning empty mesh\n",
	       r_h_eff, tol->dist);
	*r = nmg_mrsv(m);
	return 0;
    }

    /* Compute segment counts for the major circle (nlen, radius r_a) and the
     * minor circle (nw, radius r_h_eff) independently, using each circle's
     * own radius as the characteristic length.  Using the full bbox diameter
     * for both underestimates nw for thin tori (r_a >> r_h), which leads to
     * coarse tessellation and large SA errors at typical tolerances.       */
    {
	fastf_t abs_len = primitive_get_absolute_tolerance(ttol, 2.0 * tip->r_a);
	fastf_t abs_w   = primitive_get_absolute_tolerance(ttol, 2.0 * r_h_eff);
	fastf_t ntol_dummy = M_PI;
	fastf_t bbox_diag  = 2.0 * (tip->r_a + r_h_eff);
	primitive_clamp_tess_tol(&abs_len, &ntol_dummy, bbox_diag);
	ntol_dummy = M_PI;
	primitive_clamp_tess_tol(&abs_w,   &ntol_dummy, bbox_diag);
	nlen = rt_num_circular_segments(abs_len, tip->r_a);
	nw   = rt_num_circular_segments(abs_w,   r_h_eff);
    }

    /* Apply surface-normal tolerance if it demands more segments.
     * For a facet subtending angle theta the normal deviates by theta/2
     * at the edges; note 1-degree tolerance requires ~180 segs/circle. */
    if (ttol->norm > 0.0) {
	register int nseg;
	fastf_t min_ntol = prim_min_norm_tol();
	fastf_t ntol_eff = (ttol->norm < min_ntol) ? min_ntol : ttol->norm;
	nseg = (int)(M_PI / ntol_eff) + 1;
	if (nseg > nlen) nlen = nseg;
	if (nseg > nw)   nw   = nseg;
    }

    /* Spindle torus: r_h > r_a means the tube passes through the symmetry
     * axis.  Produce the OUTER surface as a closed manifold (sphere topology)
     * rather than the self-intersecting full tube. */
    if (r_h_eff > tip->r_a) {
	return rt_tor_spindle_tess(r, m, tip, r_h_eff, nw, nlen, tol);
    }

    /* Compute the points on the surface of the torus */
    dist_to_rim = r_h_eff / tip->r_a;
    pts = (fastf_t *)bu_malloc(nw * nlen * sizeof(point_t),
			       "rt_tor_tess pts[]");
    norms = (fastf_t *)bu_malloc(nw * nlen * sizeof(vect_t), "rt_tor_tess: norms[]");

    for (len = 0; len < nlen; len++) {
	beta = M_2PI * len / nlen;
	cos_beta = cos(beta);
	sin_beta = sin(beta);
	/* G always points out to rim, along radius vector */
	VCOMB2(radius, cos_beta, tip->a, sin_beta, tip->b);
	/* We assume that |radius| = |A|.  Circular */
	VSCALE(G, radius, dist_to_rim);
	for (w = 0; w < nw; w++) {
	    alpha = M_2PI * w / nw;
	    cos_alpha = cos(alpha);
	    sin_alpha = sin(alpha);
	    VCOMB2(edge, cos_alpha, G, sin_alpha * r_h_eff, tip->h);
	    VADD3(TOR_PTA(w, len), tip->v, edge, radius);

	    VMOVE(TOR_NORM_A(w, len), edge);
	    VUNITIZE(TOR_NORM_A(w, len));
	}
    }

    *r = nmg_mrsv(m);	/* Make region, empty shell, vertex */
    s = BU_LIST_FIRST(shell, &(*r)->s_hd);

    verts = (struct vertex **)bu_calloc(nw*nlen, sizeof(struct vertex *),
					"rt_tor_tess *verts[]");
    faces = (struct faceuse **)bu_calloc(nw*nlen, sizeof(struct faceuse *),
					 "rt_tor_tess *faces[]");

    /* Build the topology of the torus */
    /* Note that increasing 'w' goes to the left (alpha goes ccw) */
    nfaces = 0;
    for (w = 0; w < nw; w++) {
	for (len = 0; len < nlen; len++) {
	    vertp[0] = &verts[ TOR_PT(w+0, len+0) ];
	    vertp[1] = &verts[ TOR_PT(w+0, len+1) ];
	    vertp[2] = &verts[ TOR_PT(w+1, len+1) ];
	    vertp[3] = &verts[ TOR_PT(w+1, len+0) ];
	    if ((faces[nfaces++] = nmg_cmface(s, vertp, 4)) == (struct faceuse *)0) {
		bu_log("rt_tor_tess() nmg_cmface failed, w=%d/%d, len=%d/%d\n",
		       w, nw, len, nlen);
		nfaces--;
	    }
	}
    }

    /* Associate vertex geometry */
    for (w = 0; w < nw; w++) {
	for (len = 0; len < nlen; len++) {
	    nmg_vertex_gv(verts[TOR_PT(w, len)], TOR_PTA(w, len));
	}
    }

    /* Associate face geometry */
    for (i=0; i < nfaces; i++) {
	if (nmg_fu_planeeqn(faces[i], tol) < 0)
	    return -1;		/* FAIL */
    }

    /* Associate vertexuse normals */
    for (w=0; w<nw; w++) {
	for (len=0; len<nlen; len++) {
	    struct vertexuse *vu;
	    vect_t rev_norm;

	    VREVERSE(rev_norm, TOR_NORM_A(w, len));

	    for (BU_LIST_FOR(vu, vertexuse, &verts[TOR_PT(w, len)]->vu_hd)) {
		struct faceuse *fu;

		NMG_CK_VERTEXUSE(vu);

		fu = nmg_find_fu_of_vu(vu);
		NMG_CK_FACEUSE(fu);

		if (fu->orientation == OT_SAME)
		    nmg_vertexuse_nv(vu, TOR_NORM_A(w, len));
		else if (fu->orientation == OT_OPPOSITE)
		    nmg_vertexuse_nv(vu, rev_norm);
	    }
	}
    }

    /* kill zero length edgeuse */
    (void)nmg_keu_zl(s, tol);

    /* Compute "geometry" for region and shell */
    nmg_region_a(*r, tol);

    bu_free((char *)pts, "rt_tor_tess pts[]");
    bu_free((char *)verts, "rt_tor_tess *verts[]");
    bu_free((char *)faces, "rt_tor_tess *faces[]");
    bu_free((char *)norms, "rt_tor_tess norms[]");
    return 0;
}


/**
 * Import a torus from the database format to the internal format.
 * Apply modeling transformations at the same time.
 */
C_DECL int
rt_tor_import4(struct rt_db_internal *ip, const struct bu_external *ep, register const fastf_t *mat, const struct db_i *dbip)
{
    struct rt_tor_internal *tip;
    union record *rp;
    fastf_t vec[3*4];
    vect_t axb;
    register fastf_t f;

    if (dbip) RT_CK_DBI(dbip);

    BU_CK_EXTERNAL(ep);
    rp = (union record *)ep->ext_buf;
    /* Check record type */
    if (rp->u_id != ID_SOLID) {
	bu_log("rt_tor_import4: defective record\n");
	return -1;
    }

    RT_CK_DB_INTERNAL(ip);
    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_TOR;
    ip->idb_meth = &OBJ[ID_TOR];
    BU_ALLOC(ip->idb_ptr, struct rt_tor_internal);

    tip = (struct rt_tor_internal *)ip->idb_ptr;
    tip->magic = RT_TOR_INTERNAL_MAGIC;

    /* Convert from database to internal format */
    flip_fastf_float(vec, rp->s.s_values, 4, (dbip && dbip->i->dbi_version < 0) ? 1 : 0);

    /* Apply modeling transformations */
    if (mat == NULL) mat = bn_mat_identity;
    MAT4X3PNT(tip->v, mat, &vec[0*3]);
    MAT4X3VEC(tip->h, mat, &vec[1*3]);
    MAT4X3VEC(tip->a, mat, &vec[2*3]);
    MAT4X3VEC(tip->b, mat, &vec[3*3]);

    /* Make the vectors unit length */
    tip->r_a = MAGNITUDE(tip->a);
    tip->r_b = MAGNITUDE(tip->b);
    tip->r_h = MAGNITUDE(tip->h);
    if (tip->r_a <= SMALL_FASTF || tip->r_b <= SMALL_FASTF || tip->r_h <= SMALL_FASTF) {
	bu_log("rt_tor_import4:  zero length A, B, or H vector\n");
	return -1;
    }
    /* In memory, the H vector is unit length */
    f = 1.0/tip->r_h;
    VSCALE(tip->h, tip->h, f);

    /* If H does not point in the direction of A cross B, reverse H. */
    /* Somehow, database records have been written with this problem. */
    VCROSS(axb, tip->a, tip->b);
    if (VDOT(axb, tip->h) < 0) {
	VREVERSE(tip->h, tip->h);
    }

    return 0;		/* OK */
}


C_DECL int
rt_tor_export5(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip)
{
    struct rt_tor_internal *tip;

    /* must be double for export */
    double vec[2*3+2];

    if (dbip) RT_CK_DBI(dbip);

    RT_CK_DB_INTERNAL(ip);
    if (ip->idb_type != ID_TOR) return -1;
    tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);

    BU_CK_EXTERNAL(ep);
    ep->ext_nbytes = SIZEOF_NETWORK_DOUBLE * (2*3+2);
    ep->ext_buf = (uint8_t *)bu_malloc(ep->ext_nbytes, "tor external");

    /* scale values into local buffer */
    VSCALE(&vec[0*3], tip->v, local2mm);
    VMOVE(&vec[1*3], tip->h);		/* UNIT vector, not scaled */
    vec[2*3+0] = tip->r_a*local2mm;		/* r1 */
    vec[2*3+1] = tip->r_h*local2mm;		/* r2 */

    /* convert from internal (host) to database (network) format */
    bu_cv_htond(ep->ext_buf, (unsigned char *)vec, 2*3+2);

    return 0;
}


/**
 * The name will be added by the caller.
 */
C_DECL int
rt_tor_export4(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip)
{
    struct rt_tor_internal *tip;
    union record *rec;
    vect_t norm;
    vect_t cross1, cross2;
    fastf_t r1, r2;
    fastf_t r3, r4;
    double m2;

    if (dbip) RT_CK_DBI(dbip);

    RT_CK_DB_INTERNAL(ip);
    if (ip->idb_type != ID_TOR) return -1;
    tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);

    BU_CK_EXTERNAL(ep);
    ep->ext_nbytes = sizeof(union record);
    ep->ext_buf = (uint8_t *)bu_calloc(1, ep->ext_nbytes, "tor external");
    rec = (union record *)ep->ext_buf;

    rec->s.s_id = ID_SOLID;
    rec->s.s_type = TOR;

    r1 = tip->r_a;
    r2 = tip->r_h;

    /* Validate that 0 < r2 <= r1 */
    if (r2 <= 0.0) {
	bu_log("rt_tor_export4:  illegal r2=%.12e <= 0\n", r2);
	return -1;
    }
    if (r2 > r1) {
	bu_log("rt_tor_export4:  illegal r2=%.12e > r1=%.12e\n",
	       r2, r1);
	return -1;
    }

    r1 *= local2mm;
    r2 *= local2mm;
    VSCALE(&rec->s.s_values[0*3], tip->v, local2mm);

    VMOVE(norm, tip->h);
    m2 = MAGNITUDE(norm);		/* F2 is NORMAL to torus */
    if (m2 <= SQRT_SMALL_FASTF) {
	bu_log("rt_tor_export4: normal magnitude is zero!\n");
	return -1;		/* failure */
    }
    m2 = 1.0/m2;
    VSCALE(norm, norm, m2);	/* Give normal unit length */
    VSCALE(&rec->s.s_values[1*3], norm, r2); /* F2: normal radius len */

    /* Create two mutually perpendicular vectors, perpendicular to Norm */
    /* Ensure that AxB points in direction of N */
    bn_vec_ortho(cross1, norm);
    VCROSS(cross2, norm, cross1);
    VUNITIZE(cross2);

    /* F3, F4 are perpendicular, goto center of solid part */
    VSCALE(&rec->s.s_values[2*3], cross1, r1);
    VSCALE(&rec->s.s_values[3*3], cross2, r1);

    /*
     * The rest of these provide no real extra information,
     * and exist for compatibility with old versions of MGED.
     */
    r3=r1-r2;	/* Radius to inner circular edge */
    r4=r1+r2;	/* Radius to outer circular edge */

    /* F5, F6 are perpendicular, goto inner edge of ellipse */
    VSCALE(&rec->s.s_values[4*3], cross1, r3);
    VSCALE(&rec->s.s_values[5*3], cross2, r3);

    /* F7, F8 are perpendicular, goto outer edge of ellipse */
    VSCALE(&rec->s.s_values[6*3], cross1, r4);
    VSCALE(&rec->s.s_values[7*3], cross2, r4);

    return 0;
}

C_DECL int
rt_tor_mat(struct rt_db_internal *rop, const mat_t mat, const struct rt_db_internal *ip)
{
    if (!rop || !ip || !mat)
	return BRLCAD_OK;

    struct rt_tor_internal *tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);
    struct rt_tor_internal *top = (struct rt_tor_internal *)rop->idb_ptr;
    RT_TOR_CK_MAGIC(top);

    double r_a, r_h;
    vect_t v, h;
    VMOVE(v, tip->v);
    VMOVE(h, tip->h);
    r_a = tip->r_a;
    r_h = tip->r_h;

    /* Apply modeling transformations */
    MAT4X3PNT(top->v, mat, v);
    MAT4X3VEC(top->h, mat, h);
    VUNITIZE(top->h);			/* just to be sure */

    top->r_a = r_a / mat[15];
    top->r_h = r_h / mat[15];

    /* Prepare the extra information */
    top->r_b = top->r_a;

    /* Calculate two mutually perpendicular vectors, perpendicular to N */
    bn_vec_ortho(top->a, top->h);	 /* a has unit length */
    VCROSS(top->b, top->h, top->a); /* |A| = |H| = 1, so |B|=1 */

    VSCALE(top->a, top->a, top->r_a);
    VSCALE(top->b, top->b, top->r_b);

    return BRLCAD_OK;
}


C_DECL int
rt_tor_canonicalize(struct rt_db_internal *canonical,
		    mat_t canonical_to_input,
		    const struct rt_db_internal *input,
		    const struct bn_tol *tol,
		    enum rt_canonicalize_mode mode)
{
    const struct rt_tor_internal *tip;
    struct rt_tor_internal *ctip;
    vect_t normal;
    vect_t zaxis = VINIT_ZERO;
    mat_t rotate;
    mat_t scale_mat;
    mat_t rotated_scale;
    mat_t translate;
    fastf_t normal_mag;
    fastf_t uniform_scale = 1.0;

    if (!canonical || !canonical_to_input || !input || !tol)
	return RT_CANONICALIZE_ERROR;
    if (mode < RT_CANONICALIZE_RIGID || mode > RT_CANONICALIZE_AFFINE)
	return RT_CANONICALIZE_ERROR;
    if (input->idb_type != ID_TOR)
	return RT_CANONICALIZE_ERROR;

    tip = (const struct rt_tor_internal *)input->idb_ptr;
    RT_TOR_CK_MAGIC(tip);
    normal_mag = MAGNITUDE(tip->h);
    if (normal_mag <= tol->dist || tip->r_a <= tol->dist || tip->r_h <= tol->dist)
	return RT_CANONICALIZE_ERROR;

    VSCALE(normal, tip->h, 1.0 / normal_mag);
    VSET(zaxis, 0.0, 0.0, 1.0);
    bn_mat_fromto(rotate, zaxis, normal, tol);

    if (mode != RT_CANONICALIZE_RIGID)
	uniform_scale = tip->r_a;
    MAT_IDN(scale_mat);
    scale_mat[15] = 1.0 / uniform_scale;
    bn_mat_mul(rotated_scale, rotate, scale_mat);
    MAT_IDN(translate);
    MAT_DELTAS_VEC(translate, tip->v);
    bn_mat_mul(canonical_to_input, translate, rotated_scale);

    canonical->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    canonical->idb_minor_type = ID_TOR;
    canonical->idb_meth = &OBJ[ID_TOR];
    BU_ALLOC(canonical->idb_ptr, struct rt_tor_internal);
    ctip = (struct rt_tor_internal *)canonical->idb_ptr;
    ctip->magic = RT_TOR_INTERNAL_MAGIC;
    VSETALL(ctip->v, 0.0);
    VSET(ctip->h, 0.0, 0.0, 1.0);
    ctip->r_a = tip->r_a / uniform_scale;
    ctip->r_h = tip->r_h / uniform_scale;
    VSET(ctip->a, ctip->r_a, 0.0, 0.0);
    VSET(ctip->b, 0.0, ctip->r_a, 0.0);
    ctip->r_b = ctip->r_a;

    return RT_CANONICALIZE_OK;
}

/**
 * Taken from the database record:
 * v vertex (point) of center of torus.
 * h unit vector in the normal direction of the torus
 * major radius of ring from 'v' to center of ring
 * minor radius of the ring
 *
 * Calculate:
 * 2nd radius of ring (==1st radius)
 * ring unit vector 1
 * ring unit vector 2
 */
C_DECL int
rt_tor_import5(struct rt_db_internal *ip, const struct bu_external *ep, register const fastf_t *mat, const struct db_i *dbip)
{
    struct rt_tor_internal *tip;

    /* must be double for import and export */
    struct rec {
	double v[3];
	double h[3];
	double ra;	/* r1 */
	double rh;	/* r2 */
    } rec;

    if (dbip) RT_CK_DBI(dbip);

    BU_CK_EXTERNAL(ep);
    BU_ASSERT(ep->ext_nbytes == SIZEOF_NETWORK_DOUBLE * (2*3+2));

    RT_CK_DB_INTERNAL(ip);

    if (mat == NULL) mat = bn_mat_identity;
    if (bn_mat_is_non_unif (mat)) {
	bu_log("------------------ WARNING ----------------\nNon-uniform matrix transform on torus.  Ignored\n");
    }

    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_TOR;
    ip->idb_meth = &OBJ[ID_TOR];
    BU_ALLOC(ip->idb_ptr, struct rt_tor_internal);

    tip = (struct rt_tor_internal *)ip->idb_ptr;
    tip->magic = RT_TOR_INTERNAL_MAGIC;

    bu_cv_ntohd((unsigned char *)&rec, ep->ext_buf, 2*3+2);

    /* Set up initial data */
    VMOVE(tip->v, rec.v);
    VMOVE(tip->h, rec.h);
    tip->r_a = rec.ra;
    tip->r_h = rec.rh;

    /* Apply modeling transformations */
    return rt_tor_mat(ip, mat, ip);
}


/**
 * Make human-readable formatted presentation of this solid.  First
 * line describes type of solid.  Additional lines are indented one
 * tab, and give parameter values.
 */
C_DECL int
rt_tor_describe(struct bu_vls *str, const struct rt_db_internal *ip, int verbose, double mm2local)
{
    register struct rt_tor_internal *tip =
	(struct rt_tor_internal *)ip->idb_ptr;
    double r3, r4;

    RT_TOR_CK_MAGIC(tip);
    bu_vls_strcat(str, "torus (TOR)\n");

    bu_vls_printf(str, "\tV (%g, %g, %g), r1=%g (A), r2=%g (H)\n",
		  INTCLAMP(tip->v[X] * mm2local),
		  INTCLAMP(tip->v[Y] * mm2local),
		  INTCLAMP(tip->v[Z] * mm2local),
		  INTCLAMP(tip->r_a * mm2local),
		  INTCLAMP(tip->r_h * mm2local));

    bu_vls_printf(str, "\tN=(%g, %g, %g)\n",
		  INTCLAMP(tip->h[X] * mm2local),
		  INTCLAMP(tip->h[Y] * mm2local),
		  INTCLAMP(tip->h[Z] * mm2local));

    if (!verbose) return 0;

    bu_vls_printf(str, "\tA=(%g, %g, %g)\n",
		  INTCLAMP(tip->a[X] * mm2local / tip->r_a),
		  INTCLAMP(tip->a[Y] * mm2local / tip->r_a),
		  INTCLAMP(tip->a[Z] * mm2local / tip->r_a));

    bu_vls_printf(str, "\tB=(%g, %g, %g)\n",
		  INTCLAMP(tip->b[X] * mm2local / tip->r_b),
		  INTCLAMP(tip->b[Y] * mm2local / tip->r_b),
		  INTCLAMP(tip->b[Z] * mm2local / tip->r_b));

    r3 = tip->r_a - tip->r_h;
    bu_vls_printf(str, "\tvector to inner edge = (%g, %g, %g)\n",
		  INTCLAMP(tip->a[X] * mm2local / tip->r_a * r3),
		  INTCLAMP(tip->a[Y] * mm2local / tip->r_a * r3),
		  INTCLAMP(tip->a[Z] * mm2local / tip->r_a * r3));

    r4 = tip->r_a + tip->r_h;
    bu_vls_printf(str, "\tvector to outer edge = (%g, %g, %g)\n",
		  INTCLAMP(tip->a[X] * mm2local / tip->r_a * r4),
		  INTCLAMP(tip->a[Y] * mm2local / tip->r_a * r4),
		  INTCLAMP(tip->a[Z] * mm2local / tip->r_a * r4));

    return 0;
}


/**
 * Free the storage associated with the rt_db_internal version of this
 * solid.
 */
C_DECL void
rt_tor_ifree(struct rt_db_internal *ip)
{
    register struct rt_tor_internal *tip;

    RT_CK_DB_INTERNAL(ip);

    tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);

    bu_free((char *)tip, "rt_tor_internal");
    ip->idb_ptr = ((void *)0);	/* sanity */
}


C_DECL int
rt_tor_make(const struct rt_functab *ftp, struct rt_db_internal *intern, const char* UNUSED(variant), const point_t origin, double scale)
{
    struct rt_tor_internal *tor_ip;

    intern->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern->idb_type = ID_TOR;
    BU_ASSERT(&OBJ[intern->idb_type] == ftp);
    intern->idb_meth = ftp;

    BU_ALLOC(tor_ip, struct rt_tor_internal);
    intern->idb_ptr = (void *)tor_ip;
    tor_ip->magic = RT_TOR_INTERNAL_MAGIC;

    VSET(tor_ip->v, origin[X], origin[Y], origin[Z]);
    VSET(tor_ip->h, 1.0, 0.0, 0.0);	/* unit normal */
    tor_ip->r_h = 0.1 * scale;
    tor_ip->r_a = 0.4 * scale;
    tor_ip->r_b = tor_ip->r_a;
    VSET(tor_ip->a, 0.0, 1, 0.0);
    VSET(tor_ip->b, 0.0, 0.0, 1);

    return BRLCAD_OK;
}


C_DECL int
rt_tor_params(struct pc_pc_set *UNUSED(ps), const struct rt_db_internal *ip)
{
    if (ip) RT_CK_DB_INTERNAL(ip);

    return 0;			/* OK */
}


C_DECL void
rt_tor_surf_area(fastf_t *area, const struct rt_db_internal *ip)
{
    struct rt_tor_internal *tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);

    /* For spindle tori (r_h > r_a) the tube self-intersects and
     * rt_tor_spindle_tess / the raytracer only produce the outer
     * envelope.  The mathematical 4π²r_a·r_h formula counts the
     * full self-intersecting surface area, which does not match the
     * tessellation.  Use Crofton to estimate the raytrace-visible SA. */
    if (tip->r_h > tip->r_a) {
	struct rt_db_internal ip_meth = *ip;
	ip_meth.idb_meth = &OBJ[ID_TOR];
	do {
	    static const struct rt_crofton_params params = {
		50000u, 0.0, 0.0, RT_CROFTON_STABILITY_DEFAULT, NULL, NULL, RT_CROFTON_DOMAIN_SPHERE };
	    rt_crofton_sample(area, NULL, &ip_meth, &params);
	} while (0);
	return;
    }

    /* r_h: radius of torus tube
     * r_a: radius from axis of rotation to center of tube
     */
    *area = 4.0 * M_PI * M_PI * tip->r_h * tip->r_a;
}


C_DECL void
rt_tor_volume(fastf_t *vol, const struct rt_db_internal *ip)
{
    struct rt_tor_internal *tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);

    /* For spindle tori use Crofton to match the raytraced volume. */
    if (tip->r_h > tip->r_a) {
	struct rt_db_internal ip_meth = *ip;
	ip_meth.idb_meth = &OBJ[ID_TOR];
	do {
	    static const struct rt_crofton_params params = {
		50000u, 0.0, 0.0, RT_CROFTON_STABILITY_DEFAULT, NULL, NULL, RT_CROFTON_DOMAIN_SPHERE };
	    rt_crofton_sample(NULL, vol, &ip_meth, &params);
	} while (0);
	return;
    }

    *vol = 2.0 * M_PI * M_PI * (tip->r_h * tip->r_h) * tip->r_a;
}


C_DECL void
rt_tor_centroid(point_t *cent, const struct rt_db_internal *ip)
{
    struct rt_tor_internal *tip = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tip);
    VMOVE(*cent,tip->v);
}

C_DECL int
rt_tor_labels(struct rt_point_labels *pl, int pl_max, const mat_t xform, const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    int lcnt = 4;
    if (!pl || pl_max < 4 || !ip)
	return 0;

    struct rt_tor_internal *tor = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tor);

    point_t work, pos_view;
    fastf_t r3, r4;
    vect_t adir;
    int npl = 0;

#define POINT_LABEL(_pt, _char) { \
    VMOVE(pl[npl].pt, _pt); \
    pl[npl].str[0] = _char; \
    pl[npl++].str[1] = '\0'; }

    bn_vec_ortho(adir, tor->h);

    MAT4X3PNT(pos_view, xform, tor->v);
    POINT_LABEL(pos_view, 'V');

    r3 = tor->r_a - tor->r_h;
    VJOIN1(work, tor->v, r3, adir);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'I');

    r4 = tor->r_a + tor->r_h;
    VJOIN1(work, tor->v, r4, adir);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'O');

    VJOIN1(work, tor->v, tor->r_a, adir);
    VADD2(work, work, tor->h);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'H');

    return lcnt;
}

C_DECL const char *
rt_tor_keypoint(point_t *pt, const char *keystr, const mat_t mat, const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    if (!pt || !ip)
	return NULL;

    point_t mpt = VINIT_ZERO;
    struct rt_tor_internal *tor = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(tor);

    static const char *default_keystr = "V";
    const char *k = (keystr) ? keystr : default_keystr;

    if (BU_STR_EQUAL(k, default_keystr)) {
	VMOVE(mpt, tor->v);
	goto tor_kpt_end;
    }

    // No keystr matches - failed
    return NULL;

tor_kpt_end:

    MAT4X3PNT(*pt, mat, mpt);

    return k;
}


/**
 * Perturb a torus by expanding both the major radius @a r_a and the minor
 * radius @a r_h by @a val.  This moves all surface points uniformly outward,
 * breaking exact coplanarity with adjacent solids.  @a planar_only is ignored
 * because a torus has no planar faces.
 */
C_DECL int
rt_tor_perturb(struct rt_db_internal **oip, const struct rt_db_internal *ip,
	       int UNUSED(planar_only), fastf_t val)
{
    if (NEAR_ZERO(val, SMALL_FASTF))
	return BRLCAD_OK;

    if (!oip || !ip)
	return BRLCAD_ERROR;

    struct rt_tor_internal *otor = (struct rt_tor_internal *)ip->idb_ptr;
    RT_TOR_CK_MAGIC(otor);

    struct rt_db_internal *nip;
    BU_GET(nip, struct rt_db_internal);
    RT_DB_INTERNAL_INIT(nip);
    nip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    nip->idb_type = ID_TOR;
    nip->idb_meth = &OBJ[ID_TOR];

    struct rt_tor_internal *tor = NULL;
    BU_ALLOC(tor, struct rt_tor_internal);
    nip->idb_ptr = tor;
    tor->magic = RT_TOR_INTERNAL_MAGIC;
    VMOVE(tor->v, otor->v);
    VMOVE(tor->h, otor->h);
    tor->r_a = otor->r_a + val;
    tor->r_h = otor->r_h + val;

    *oip = nip;
    return BRLCAD_OK;
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
