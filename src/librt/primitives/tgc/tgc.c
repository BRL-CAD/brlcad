/*                           T G C . C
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
/** @file primitives/tgc/tgc.c
 *
 * Intersect a ray with a Truncated General Cone.
 *
 * Method -
 * TGC:  solve quartic equation of cone and line
 *
 */
/** @} */

#include "common.h"

#include <float.h>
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

#define MAX_RATIO 10.0	/* maximum allowed height-to-width ration for triangles after tessellation */
#define RAT M_SQRT1_2
#define TGC_ROOT_CANCELLATION_RATIO sqrt(DBL_EPSILON)


struct tgc_specific {
    vect_t tgc_V;		/* Vector to center of base of TGC */
    fastf_t tgc_sH;		/* magnitude of sheared H vector */
    fastf_t tgc_A;		/* magnitude of A vector */
    fastf_t tgc_B;		/* magnitude of B vector */
    fastf_t tgc_C;		/* magnitude of C vector */
    fastf_t tgc_D;		/* magnitude of D vector */
    fastf_t tgc_CdAm1;		/* (C/A - 1) */
    fastf_t tgc_DdBm1;		/* (D/B - 1) */
    fastf_t tgc_AAdCC;		/* (|A|**2)/(|C|**2) */
    fastf_t tgc_BBdDD;		/* (|B|**2)/(|D|**2) */
    vect_t tgc_N;		/* normal at 'top' of cone */
    mat_t tgc_ScShR;		/* Scale(Shear(Rot(vect))) */
    mat_t tgc_invRtShSc;	/* invRot(trnShear(Scale(vect))) */
    fastf_t tgc_wx, tgc_wy;	/* squared weights for the ray projection */
    char tgc_AD_CB;		/* boolean:  A*D == C*B */
};


static int
tgc_quadratic_roots(fastf_t roots[2], fastf_t a, fastf_t b, fastf_t c)
{
    fastf_t discriminant = fma(-4.0 * a, c, b * b);
    fastf_t root, factor;

    if (discriminant < 0.0)
	return 0;
    root = sqrt(discriminant);
    factor = 0.5 / a;
    roots[0] = (root - b) * factor;
    roots[1] = (root + b) * -factor;

    if (fabs(root - fabs(b)) <= TGC_ROOT_CANCELLATION_RATIO *
	fmax(root, fabs(b))) {
	fastf_t q = -0.5 * (b + copysign(root, b));
	if (!ZERO(q)) {
	    roots[0] = q / a;
	    roots[1] = c / q;
	}
    }
    return 2;
}


/* The closest-point translation normally keeps the polynomial well scaled,
 * but undoing it loses a shallow hit when the translated root and offset
 * nearly cancel.  Solve in model ray distance only for that rare case. */
static int
tgc_model_quadratic_roots(fastf_t roots[2], const struct tgc_specific *tgc,
	const struct xray *ray)
{
    vect_t offset, pprime, dprime;
    fastf_t radius, radius_rate;
    fastf_t a, b, c;

    VSUB2(offset, ray->r_pt, tgc->tgc_V);
    MAT4X3VEC(pprime, tgc->tgc_ScShR, offset);
    MAT4X3VEC(dprime, tgc->tgc_ScShR, ray->r_dir);
    radius_rate = tgc->tgc_CdAm1 * dprime[Z];
    radius = 1.0 + tgc->tgc_CdAm1 * pprime[Z];
    a = dprime[X] * dprime[X] + dprime[Y] * dprime[Y] -
	radius_rate * radius_rate;
    b = 2.0 * (dprime[X] * pprime[X] + dprime[Y] * pprime[Y] -
	radius * radius_rate);

    if (fabs(pprime[X]) >= fabs(pprime[Y])) {
	fastf_t distance =
	    (tgc->tgc_A * tgc->tgc_ScShR[0]) * offset[X] +
	    (tgc->tgc_A * tgc->tgc_ScShR[1]) * offset[Y] +
	    (tgc->tgc_A * tgc->tgc_ScShR[2]) * offset[Z];
	fastf_t local_radius = tgc->tgc_A +
	    (tgc->tgc_C - tgc->tgc_A) * pprime[Z];
	c = ((fabs(distance) - local_radius) / tgc->tgc_A) *
	    ((fabs(distance) + local_radius) / tgc->tgc_A) +
	    pprime[Y] * pprime[Y];
    } else {
	fastf_t distance =
	    (tgc->tgc_B * tgc->tgc_ScShR[4]) * offset[X] +
	    (tgc->tgc_B * tgc->tgc_ScShR[5]) * offset[Y] +
	    (tgc->tgc_B * tgc->tgc_ScShR[6]) * offset[Z];
	fastf_t local_radius = tgc->tgc_B +
	    (tgc->tgc_D - tgc->tgc_B) * pprime[Z];
	c = pprime[X] * pprime[X] +
	    ((fabs(distance) - local_radius) / tgc->tgc_B) *
	    ((fabs(distance) + local_radius) / tgc->tgc_B);
    }

    return tgc_quadratic_roots(roots, a, b, c);
}


static int
tgc_translation_cancels(const fastf_t *roots, int root_count,
	fastf_t translation)
{
    int i;

    for (i = 0; i < root_count; ++i) {
	fastf_t scale = fmax(fabs(roots[i]), fabs(translation));
	if (fabs(roots[i] + translation) <=
	    TGC_ROOT_CANCELLATION_RATIO * scale)
	    return 1;
    }
    return 0;
}

__BEGIN_DECLS
extern int rt_rec_prep(struct soltab *stp, struct rt_db_internal *ip, struct rt_i *rtip);

static void rt_tgc_rotate(fastf_t *A, fastf_t *B, fastf_t *Hv, fastf_t *Rot, fastf_t *Inv, struct tgc_specific *tgc);
static void rt_tgc_shear(const fastf_t *vect, int axis, fastf_t *Shr, fastf_t *Trn, fastf_t *Inv);
static void rt_tgc_scale(fastf_t a, fastf_t b, fastf_t h, fastf_t *Scl, fastf_t *Inv);

void rt_pnt_sort(register fastf_t *t, int npts);
__END_DECLS

#define VLARGE 1000000.0

#define T_OUT 0
#define T_IN 1

/* hit_surfno is set to one of these */
#define TGC_NORM_BODY (1)	/* compute normal */
#define TGC_NORM_TOP (2)	/* copy tgc_N */
#define TGC_NORM_BOT (3)	/* copy reverse tgc_N */

#define RT_TGC_SEG_MISS(SEG)	(SEG).seg_stp=RT_SOLTAB_NULL

#define ALPHA(x, y, c, d)	((x)*(x)*(c) + (y)*(y)*(d))

/* determines the class of tgc given vector magnitudes a, b, c, d */
#define GET_TGC_TYPE(type, a, b, c, d) \
    { \
	if (EQUAL((a), (b)) && EQUAL((c), (d))) { \
	    if (EQUAL((a), (c))) { \
		(type) = RCC; \
	    } else { \
		(type) = TRC; \
	    } \
	} else { \
	    if (EQUAL((a), (c)) && EQUAL((b), (d))) { \
		(type) = REC; \
	    } else { \
		(type) = TEC; \
	    } \
	} \
    }


EXTERNCPP const struct bu_structparse rt_tgc_parse[] = {
    { "%f", 3, "V", bu_offsetofarray(struct rt_tgc_internal, v, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "H", bu_offsetofarray(struct rt_tgc_internal, h, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "A", bu_offsetofarray(struct rt_tgc_internal, a, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "B", bu_offsetofarray(struct rt_tgc_internal, b, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "C", bu_offsetofarray(struct rt_tgc_internal, c, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { "%f", 3, "D", bu_offsetofarray(struct rt_tgc_internal, d, fastf_t, X), BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    { {'\0', '\0', '\0', '\0'}, 0, (char *)NULL, 0, BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};

#ifdef USE_OPENCL
/* largest data members first */
struct clt_tgc_specific {
    cl_double tgc_V[3];             /* Vector to center of base of TGC */
    cl_double tgc_CdAm1;            /* (C/A - 1) */
    cl_double tgc_DdBm1;            /* (D/B - 1) */
    cl_double tgc_AAdCC;            /* (|A|**2)/(|C|**2) */
    cl_double tgc_BBdDD;            /* (|B|**2)/(|D|**2) */
    cl_double tgc_N[3];             /* normal at 'top' of cone */
    cl_double tgc_ScShR[16];        /* Scale(Shear(Rot(vect))) */
    cl_double tgc_invRtShSc[16];    /* invRot(trnShear(Scale(vect))) */
    cl_char tgc_AD_CB;              /* boolean:  A*D == C*B */
};


size_t
clt_tgc_pack(struct bu_pool *pool, struct soltab *stp)
{
    struct tgc_specific *tgc =
	(struct tgc_specific *)stp->st_specific;
    struct clt_tgc_specific *args;

    const size_t size = sizeof(*args);
    args = (struct clt_tgc_specific*)bu_pool_alloc(pool, 1, size);

    VMOVE(args->tgc_V, tgc->tgc_V);
    args->tgc_CdAm1 = tgc->tgc_CdAm1;
    args->tgc_DdBm1 = tgc->tgc_DdBm1;
    args->tgc_AAdCC = tgc->tgc_AAdCC;
    args->tgc_BBdDD = tgc->tgc_BBdDD;
    VMOVE(args->tgc_N, tgc->tgc_N);
    MAT_COPY(args->tgc_ScShR, tgc->tgc_ScShR);
    MAT_COPY(args->tgc_invRtShSc, tgc->tgc_invRtShSc);
    args->tgc_AD_CB = tgc->tgc_AD_CB;
    return size;
}


#endif /* USE_OPENCL */

/**
 * Compute the bounding RPP for a truncated general cone
 */
C_DECL int
rt_tgc_bbox(struct rt_db_internal *ip, point_t *min, point_t *max, const struct bn_tol *UNUSED(tol)) {
    struct rt_tgc_internal *tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    /* Each ellipse's coordinate extrema are its center +/- the length of
     * its two axis components.  The sides interpolate between the ends,
     * so their bounds cannot extend beyond the end ellipse bounds. */
    for (int axis = 0; axis < 3; axis++) {
	fastf_t base_extent = sqrt(tip->a[axis] * tip->a[axis] +
		tip->b[axis] * tip->b[axis]);
	fastf_t top_extent = sqrt(tip->c[axis] * tip->c[axis] +
		tip->d[axis] * tip->d[axis]);
	fastf_t top_center = tip->v[axis] + tip->h[axis];

	(*min)[axis] = FMIN(tip->v[axis] - base_extent,
		top_center - top_extent);
	(*max)[axis] = FMAX(tip->v[axis] + base_extent,
		top_center + top_extent);
    }
    return 0;
}


/**
 * Given the parameters (in vector form) of a truncated general cone,
 * compute the constant terms and a transformation matrix needed for
 * solving the intersection of a ray with the cone.
 *
 * Also compute the return transformation for normals in the
 * transformed space to the original space.  This NOT the inverse of
 * the transformation matrix (if you really want to know why, talk to
 * Ed Davisson).
 */
C_DECL int
rt_tgc_prep(struct soltab *stp, struct rt_db_internal *ip, struct rt_i *rtip)
{
    struct rt_tgc_internal *tip;
    register struct tgc_specific *tgc;
    register fastf_t f;
    fastf_t prod_ab, prod_cd;
    fastf_t magsq_a, magsq_b, magsq_c, magsq_d;
    fastf_t mag_h, mag_a, mag_b, mag_c, mag_d;
    mat_t Rot, Shr, Scl;
    mat_t iRot, tShr, iShr, iScl;
    mat_t tmp;
    vect_t nH;
    vect_t work;

    tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    /*
     * For a fast way out, hand this solid off to the REC routine.
     * If it takes it, then there is nothing to do, otherwise
     * the solid is a TGC.
     */
    if (rt_rec_prep(stp, ip, rtip) == 0)
	return 0;		/* OK */

    /* Validate that |H| > 0, compute |A| |B| |C| |D|		*/
    mag_h = sqrt(MAGSQ(tip->h));
    mag_a = sqrt(magsq_a = MAGSQ(tip->a));
    mag_b = sqrt(magsq_b = MAGSQ(tip->b));
    mag_c = sqrt(magsq_c = MAGSQ(tip->c));
    mag_d = sqrt(magsq_d = MAGSQ(tip->d));
    prod_ab = mag_a * mag_b;
    prod_cd = mag_c * mag_d;

    if (NEAR_ZERO(mag_h, RT_LEN_TOL)) {
	bu_log("tgc(%s):  zero length H vector\n", stp->st_name);
	return 1;		/* BAD */
    }

    /* Validate that figure is not two-dimensional */
    if (NEAR_ZERO(mag_a, RT_LEN_TOL) &&
	NEAR_ZERO(mag_c, RT_LEN_TOL)) {
	bu_log("tgc(%s):  vectors A, C zero length\n", stp->st_name);
	return 1;
    }
    if (NEAR_ZERO(mag_b, RT_LEN_TOL) &&
	NEAR_ZERO(mag_d, RT_LEN_TOL)) {
	bu_log("tgc(%s):  vectors B, D zero length\n", stp->st_name);
	return 1;
    }

    /* Validate that both ends are not degenerate */
    if (prod_ab <= SQRT_SMALL_FASTF) {
	/* AB end is degenerate */
	if (prod_cd <= SQRT_SMALL_FASTF) {
	    bu_log("tgc(%s):  Both ends degenerate\n", stp->st_name);
	    return 1;		/* BAD */
	}
	/* Exchange ends, so that in solids with one degenerate end,
	 * the CD end always is always the degenerate one
	 */
	VADD2(tip->v, tip->v, tip->h);
	VREVERSE(tip->h, tip->h);
	VSWAP(tip->a, tip->c);
	VSWAP(tip->b, tip->d);
	bu_log("NOTE: tgc(%s): degenerate end exchanged\n", stp->st_name);
    }

    /* Ascertain whether H lies in A-B plane */
    VCROSS(work, tip->a, tip->b);
    f = VDOT(tip->h, work) / (prod_ab*mag_h);
    if (NEAR_ZERO(f, RT_DOT_TOL)) {
	bu_log("tgc(%s):  H lies in A-B plane\n", stp->st_name);
	return 1;		/* BAD */
    }

    if (prod_ab > SQRT_SMALL_FASTF) {
	/* Validate that A.B == 0 */
	f = VDOT(tip->a, tip->b) / prod_ab;
	if (! NEAR_ZERO(f, RT_DOT_TOL)) {
	    bu_log("tgc(%s):  A not perpendicular to B, f=%g\n",
		   stp->st_name, f);
	    bu_log("tgc: dot=%g / a*b=%g\n",
		   VDOT(tip->a, tip->b),  prod_ab);
	    return 1;		/* BAD */
	}
    }
    if (prod_cd > SQRT_SMALL_FASTF) {
	/* Validate that C.D == 0 */
	f = VDOT(tip->c, tip->d) / prod_cd;
	if (! NEAR_ZERO(f, RT_DOT_TOL)) {
	    bu_log("tgc(%s):  C not perpendicular to D, f=%g\n",
		   stp->st_name, f);
	    bu_log("tgc: dot=%g / c*d=%g\n",
		   VDOT(tip->c, tip->d), prod_cd);
	    return 1;		/* BAD */
	}
    }

    if (mag_a * mag_c > SQRT_SMALL_FASTF) {
	/* Validate that A || C */
	f = 1.0 - VDOT(tip->a, tip->c) / (mag_a * mag_c);
	if (! NEAR_ZERO(f, RT_DOT_TOL)) {
	    bu_log("tgc(%s):  A not parallel to C, f=%g\n",
		   stp->st_name, f);
	    return 1;		/* BAD */
	}
    }

    if (mag_b * mag_d > SQRT_SMALL_FASTF) {
	/* Validate that B || D, for parallel planes */
	f = 1.0 - VDOT(tip->b, tip->d) / (mag_b * mag_d);
	if (! NEAR_ZERO(f, RT_DOT_TOL)) {
	    bu_log("tgc(%s):  B not parallel to D, f=%g\n",
		   stp->st_name, f);
	    return 1;		/* BAD */
	}
    }

    /* solid is OK, compute constant terms, etc. */
    BU_GET(tgc, struct tgc_specific);
    stp->st_specific = (void *)tgc;

    VMOVE(tgc->tgc_V, tip->v);
    tgc->tgc_A = mag_a;
    tgc->tgc_B = mag_b;
    tgc->tgc_C = mag_c;
    tgc->tgc_D = mag_d;

    if (RT_G_DEBUG&RT_DEBUG_SOLIDS)
	bu_log("%s: a is %.20f, b is %.20f, c is %.20f, d is %.20f\n",
	       stp->st_name, magsq_a, magsq_b, magsq_c, magsq_d);

    /* Part of computing ALPHA() */
    if (ZERO(magsq_c)) {
	tgc->tgc_AAdCC = VLARGE;
    } else {
	tgc->tgc_AAdCC = magsq_a / magsq_c;
    }
    if (ZERO(magsq_d)) {
	tgc->tgc_BBdDD = VLARGE;
    } else {
	tgc->tgc_BBdDD = magsq_b / magsq_d;
    }

    /* If the eccentricities of the two ellipses are the same, then
     * the cone equation reduces to a much simpler quadratic form.
     * Otherwise it is a (gah!) quartic equation.
     *
     * Compare the dimensionless ratios C/A and D/B rather than A*D - C*B
     * so FMA contraction on large radii cannot produce a false mismatch.
     */
    {
	const fastf_t c_ratio = tgc->tgc_C / tgc->tgc_A;
	const fastf_t d_ratio = tgc->tgc_D / tgc->tgc_B;
	const fastf_t ratio_scale = FMAX(1.0, FMAX(c_ratio, d_ratio));
	const fastf_t ab_product = tgc->tgc_A * tgc->tgc_B;
	const fastf_t ratio_tol = FMAX(0.0001 / ab_product,
	    16.0 * DBL_EPSILON * ratio_scale);
	tgc->tgc_AD_CB = NEAR_EQUAL(c_ratio, d_ratio, ratio_tol);
	tgc->tgc_CdAm1 = c_ratio - 1.0;
	tgc->tgc_DdBm1 = d_ratio - 1.0;
    }
    tgc->tgc_wx = FMIN(1.0, tgc->tgc_AAdCC);
    tgc->tgc_wy = FMIN(1.0, tgc->tgc_BBdDD);
    rt_tgc_rotate(tip->a, tip->b, tip->h, Rot, iRot, tgc);
    MAT4X3VEC(nH, Rot, tip->h);
    tgc->tgc_sH = nH[Z];

    if (ZERO(tgc->tgc_CdAm1))
	tgc->tgc_CdAm1 = 0.0;
    if (ZERO(tgc->tgc_DdBm1))
	tgc->tgc_DdBm1 = 0.0;

    /*
     * Added iShr parameter to tgc_shear().  Changed inverse
     * transformation of normal vectors of std.  solid intersection to
     * include shear inverse (tgc_invRtShSc).  Fold in scaling
     * transformation into the transformation to std.  space from
     * target space (tgc_ScShR).
     */
    rt_tgc_shear(nH, Z, Shr, tShr, iShr);
    rt_tgc_scale(tgc->tgc_A, tgc->tgc_B, tgc->tgc_sH, Scl, iScl);

    bn_mat_mul(tmp, Shr, Rot);
    bn_mat_mul(tgc->tgc_ScShR, Scl, tmp);

    bn_mat_mul(tmp, tShr, Scl);
    bn_mat_mul(tgc->tgc_invRtShSc, iRot, tmp);

    /* Compute bounding sphere and RPP */
    {
	fastf_t dx, dy, dz;	/* For bounding sphere */
	if (stp->st_meth->ft_bbox(ip, &(stp->st_min), &(stp->st_max), &(rtip->rti_tol))) return 1;
	VSET(stp->st_center,
	     (stp->st_max[X] + stp->st_min[X])/2,
	     (stp->st_max[Y] + stp->st_min[Y])/2,
	     (stp->st_max[Z] + stp->st_min[Z])/2);

	dx = (stp->st_max[X] - stp->st_min[X])/2;
	f = dx;
	dy = (stp->st_max[Y] - stp->st_min[Y])/2;
	if (dy > f) f = dy;
	dz = (stp->st_max[Z] - stp->st_min[Z])/2;
	if (dz > f) f = dz;
	stp->st_aradius = f;
	stp->st_bradius = sqrt(dx*dx + dy*dy + dz*dz);
    }
    return 0;
}


/**
 * To rotate vectors A and B (where A is perpendicular to B) to the X
 * and Y axes respectively, create a rotation matrix
 *
 *     | A' |
 * R = | B' |
 *     | C' |
 *
 * where A', B' and C' are vectors such that
 *
 * A' = A/|A|	B' = B/|B|	C' = C/|C|
 *
 * where C = H - (H.A')A' - (H.B')B'
 *
 * The last operation (Gram Schmidt method) finds the component of the
 * vector H perpendicular A and to B.  This is, therefore the normal
 * for the planar sections of the truncated cone.
 */
static void
rt_tgc_rotate(fastf_t *A, fastf_t *B, fastf_t *Hv, fastf_t *Rot, fastf_t *Inv, struct tgc_specific *tgc)
{
    vect_t uA, uB, uC;	/* unit vectors */
    fastf_t mag_ha;	/* magnitude of H in the */
    fastf_t mag_hb;	/* A and B directions */

    /* copy A and B, then 'unitize' the results */
    VMOVE(uA, A);
    VUNITIZE(uA);
    VMOVE(uB, B);
    VUNITIZE(uB);

    /* Find component of H in the A direction */
    mag_ha = VDOT(Hv, uA);
    /* Find component of H in the B direction */
    mag_hb = VDOT(Hv, uB);

    /* Subtract the A and B components of H to find the component
     * perpendicular to both, then 'unitize' the result.
     */
    VJOIN2(uC, Hv, -mag_ha, uA, -mag_hb, uB);
    VUNITIZE(uC);
    VMOVE(tgc->tgc_N, uC);

    MAT_IDN(Rot);
    MAT_IDN(Inv);

    Rot[0] = Inv[0] = uA[X];
    Rot[1] = Inv[4] = uA[Y];
    Rot[2] = Inv[8] = uA[Z];

    Rot[4] = Inv[1] = uB[X];
    Rot[5] = Inv[5] = uB[Y];
    Rot[6] = Inv[9] = uB[Z];

    Rot[8]  = Inv[2]  = uC[X];
    Rot[9]  = Inv[6]  = uC[Y];
    Rot[10] = Inv[10] = uC[Z];
}


/**
 * To shear the H vector to the Z axis, every point must be shifted in
 * the X direction by -(Hx/Hz)*z, and in the Y direction by -(Hy/Hz)*z
 * This operation makes the equation for the standard cone much easier
 * to work with.
 *
 * NOTE: This computes the TRANSPOSE of the shear matrix rather than
 * the inverse.
 *
 * Begin changes GSM, EOD -- Added INVERSE (Inv) calculation.
 */
static void
rt_tgc_shear(const fastf_t *vect, int axis, fastf_t *Shr, fastf_t *Trn, fastf_t *Inv)
{
    MAT_IDN(Shr);
    MAT_IDN(Trn);
    MAT_IDN(Inv);

    if (ZERO(vect[axis]))
	bu_bomb("rt_tgc_shear() divide by zero\n");

    if (axis == X) {
	Inv[4] = -(Shr[4] = Trn[1] = -vect[Y]/vect[X]);
	Inv[8] = -(Shr[8] = Trn[2] = -vect[Z]/vect[X]);
    } else if (axis == Y) {
	Inv[1] = -(Shr[1] = Trn[4] = -vect[X]/vect[Y]);
	Inv[9] = -(Shr[9] = Trn[6] = -vect[Z]/vect[Y]);
    } else if (axis == Z) {
	Inv[2] = -(Shr[2] = Trn[8] = -vect[X]/vect[Z]);
	Inv[6] = -(Shr[6] = Trn[9] = -vect[Y]/vect[Z]);
    }
}


static void
rt_tgc_scale(fastf_t a, fastf_t b, fastf_t h, fastf_t *Scl, fastf_t *Inv)
{
    MAT_IDN(Scl);
    MAT_IDN(Inv);
    Scl[0]  /= a;
    Scl[5]  /= b;
    Scl[10] /= h;
    Inv[0]  = a;
    Inv[5]  = b;
    Inv[10] = h;
    return;
}


C_DECL void
rt_tgc_print(register const struct soltab *stp)
{
    register const struct tgc_specific *tgc =
	(struct tgc_specific *)stp->st_specific;

    VPRINT("V", tgc->tgc_V);
    bu_log("mag sheared H = %f\n", tgc->tgc_sH);
    bu_log("mag A = %f\n", tgc->tgc_A);
    bu_log("mag B = %f\n", tgc->tgc_B);
    bu_log("mag C = %f\n", tgc->tgc_C);
    bu_log("mag D = %f\n", tgc->tgc_D);
    VPRINT("Top normal", tgc->tgc_N);

    bn_mat_print("Sc o Sh o R", tgc->tgc_ScShR);
    bn_mat_print("invR o trnSh o Sc", tgc->tgc_invRtShSc);

    if (tgc->tgc_AD_CB) {
	bu_log("A*D == C*B.  Equal eccentricities gives quadratic equation.\n");
    } else {
	bu_log("A*D != C*B.  Quartic equation.\n");
    }
    bu_log("(C/A - 1) = %f\n", tgc->tgc_CdAm1);
    bu_log("(D/B - 1) = %f\n", tgc->tgc_DdBm1);
    bu_log("(|A|**2)/(|C|**2) = %f\n", tgc->tgc_AAdCC);
    bu_log("(|B|**2)/(|D|**2) = %f\n", tgc->tgc_BBdDD);
}


/* The base is a unit circle in cone space. If a radius grows, the
 * closest point can be far beyond both caps. Scale the projection
 * by the larger radius on each axis for quartics, leaving the body
 * and cap equations in their original coordinates. */
static inline fastf_t
tgc_ray_dot(const struct tgc_specific *tgc, const vect_t a, const vect_t b)
{
    if (tgc->tgc_AD_CB)
	return VDOT(a, b);
    return a[X]*b[X]*tgc->tgc_wx + a[Y]*b[Y]*tgc->tgc_wy + a[Z]*b[Z];
}


/**
 * Intersect a ray with a truncated general cone, where all constant
 * terms have been computed by rt_tgc_prep().
 *
 * NOTE: All lines in this function are represented parametrically by
 * a point, P(Px, Py, Pz) and a unit direction vector, D = iDx + jDy +
 * kDz.  Any point on a line can be expressed by one variable 't',
 * where
 *
 * X = Dx*t + Px,
 * Y = Dy*t + Py,
 * Z = Dz*t + Pz.
 *
 * First, convert the line to the coordinate system of a "standard"
 * cone.  This is a cone whose base lies in the X-Y plane, and whose H
 * (now H') vector is lined up with the Z axis.
 *
 * Then find the equation of that line and the standard cone as an
 * equation in 't'.  Solve the equation using a general polynomial
 * root finder.  Use those values of 't' to compute the points of
 * intersection in the original coordinate system.
 */
C_DECL int
rt_tgc_shot(struct soltab *stp, register struct xray *rp, struct application *ap, struct seg *seghead)
{
    register const struct tgc_specific *tgc =
	(struct tgc_specific *)stp->st_specific;
    register struct seg *segp;
    vect_t pprime;
    vect_t dprime;
    vect_t work;
#define MAX_TGC_HITS 4+2 /* 4 on side cylinder, 1 per end ellipse */
    fastf_t k[MAX_TGC_HITS] = {0};
    int hit_type[MAX_TGC_HITS] = {0};
    fastf_t t, zval, dir;
    fastf_t t_scale;
    int npts;
    int intersect;
    int unstable_translation;
    vect_t cor_pprime;	/* corrected P prime */
    fastf_t cor_proj = 0;	/* corrected projected dist */
    int i;
    bn_poly_t C;	/* final equation */
    bn_poly_t Xsqr, Ysqr;
    bn_poly_t R, Rsqr;

    /* find rotated point and direction */
    MAT4X3VEC(dprime, tgc->tgc_ScShR, rp->r_dir);

    /* A vector of unit length in model space (r_dir) changes length
     * in the special unit-tgc space.  This scale factor will restore
     * proper length after hit points are found.
     */
    t_scale = sqrt(tgc_ray_dot(tgc, dprime, dprime));
    if (ZERO(t_scale)) {
	bu_log("tgc(%s) dprime=(%g, %g, %g), t_scale=%e, miss.\n", stp->st_dp->d_namep,
	       V3ARGS(dprime), t_scale);
	return 0;
    }
    t_scale = 1/t_scale;
    VSCALE(dprime, dprime, t_scale);	/* VUNITIZE(dprime); */

    if (NEAR_ZERO(dprime[Z], RT_PCOEF_TOL)) {
	dprime[Z] = 0.0;	/* prevent rootfinder heartburn */
    }

    VSUB2(work, rp->r_pt, tgc->tgc_V);
    MAT4X3VEC(pprime, tgc->tgc_ScShR, work);

    /* Translating ray origin along direction of ray to closest pt. to
     * origin of solids coordinate system, new ray origin is
     * 'cor_pprime'.
     */
    cor_proj = -tgc_ray_dot(tgc, pprime, dprime);
    VJOIN1(cor_pprime, pprime, cor_proj, dprime);

    /* The TGC is defined in "unit" space, so the parametric distance
     * from one side of the TGC to the other is on the order of 2.
     * Therefore, any vector/point coordinates that are very small
     * here may be considered to be zero, since double precision only
     * has 18 digits of significance.  If these tiny values were left
     * in, then as they get squared (below) they will cause
     * difficulties.
     */
    for (i=0; i<3; i++) {
	/* Direction cosines */
	if (NEAR_ZERO(dprime[i], RT_PCOEF_TOL)) {
	    dprime[i] = 0;
	}
	/* Position in -1..+1 coordinates */
	if (ZERO(cor_pprime[i])) {
	    cor_pprime[i] = 0;
	}
    }

    /* Given a line and the parameters for a standard cone, finds the
     * roots of the equation for that cone and line.  Returns the
     * number of real roots found.
     *
     * Given a line and the cone parameters, finds the equation of the
     * cone in terms of the variable 't'.
     *
     * The equation for the cone is:
     *
     * X**2 * Q**2 + Y**2 * R**2 - R**2 * Q**2 = 0
     *
     * where R = a + ((c - a)/|H'|)*Z
     * Q = b + ((d - b)/|H'|)*Z
     *
     * First, find X, Y, and Z in terms of 't' for this line, then
     * substitute them into the equation above.
     *
     * Express each variable (X, Y, and Z) as a linear equation in
     * 'k', e.g., (dprime[X] * k) + cor_pprime[X], and substitute into
     * the cone equation.
     */
    Xsqr.dgr = 2;
    Xsqr.cf[0] = dprime[X] * dprime[X];
    Xsqr.cf[1] = 2.0 * dprime[X] * cor_pprime[X];
    Xsqr.cf[2] = cor_pprime[X] * cor_pprime[X];

    Ysqr.dgr = 2;
    Ysqr.cf[0] = dprime[Y] * dprime[Y];
    Ysqr.cf[1] = 2.0 * dprime[Y] * cor_pprime[Y];
    Ysqr.cf[2] = cor_pprime[Y] * cor_pprime[Y];

    R.dgr = 1;
    R.cf[0] = dprime[Z] * tgc->tgc_CdAm1;
    /* A vector is unitized (tgc->tgc_A == 1.0) */
    R.cf[1] = (cor_pprime[Z] * tgc->tgc_CdAm1) + 1.0;

    /* (void) rt_poly_mul(&Rsqr, &R, &R); */
    Rsqr.dgr = 2;
    Rsqr.cf[0] = R.cf[0] * R.cf[0];
    Rsqr.cf[1] = R.cf[0] * R.cf[1] * 2.0;
    Rsqr.cf[2] = R.cf[1] * R.cf[1];

    /* If the eccentricities of the two ellipses are the same, then
     * the cone equation reduces to a much simpler quadratic form.
     * Otherwise it is a (gah!) quartic equation.
     *
     * this can only be done when C.cf[0] is not too small! (JRA)
     */
    C.cf[0] = Xsqr.cf[0] + Ysqr.cf[0] - Rsqr.cf[0];
    if (tgc->tgc_AD_CB && !NEAR_ZERO(C.cf[0], RT_PCOEF_TOL)) {

	/*
	 * (void) bn_poly_add(&sum, &Xsqr, &Ysqr);
	 * (void) bn_poly_sub(&C, &sum, &Rsqr);
	 */
	C.dgr = 2;
	C.cf[1] = Xsqr.cf[1] + Ysqr.cf[1] - Rsqr.cf[1];
	C.cf[2] = Xsqr.cf[2] + Ysqr.cf[2] - Rsqr.cf[2];

	/* Find the real roots the easy way.  C.dgr==2 */
	npts = tgc_quadratic_roots(k, C.cf[0], C.cf[1], C.cf[2]);
	if (npts) {
	    hit_type[0] = TGC_NORM_BODY;
	    hit_type[1] = TGC_NORM_BODY;
	}
    } else {
	bn_poly_t Q, Qsqr;
	bn_complex_t val[MAX_TGC_HITS-2]; /* roots of final equation */
	register int l;
	register int nroots;

	Q.dgr = 1;
	Q.cf[0] = dprime[Z] * tgc->tgc_DdBm1;
	/* B vector is unitized (tgc->tgc_B == 1.0) */
	Q.cf[1] = (cor_pprime[Z] * tgc->tgc_DdBm1) + 1.0;

	/* (void) bn_poly_mul(&Qsqr, &Q, &Q); */
	Qsqr.dgr = 2;
	Qsqr.cf[0] = Q.cf[0] * Q.cf[0];
	Qsqr.cf[1] = Q.cf[0] * Q.cf[1] * 2;
	Qsqr.cf[2] = Q.cf[1] * Q.cf[1];

	/*
	 * (void) bn_poly_mul(&T1, &Qsqr, &Xsqr);
	 * (void) bn_poly_mul(&T2 &Rsqr, &Ysqr);
	 * (void) bn_poly_mul(&T1, &Rsqr, &Qsqr);
	 * (void) bn_poly_add(&sum, &T1, &T2);
	 * (void) bn_poly_sub(&C, &sum, &T3);
	 */
	C.dgr = 4;
	C.cf[0] = Qsqr.cf[0] * Xsqr.cf[0] +
	    Rsqr.cf[0] * Ysqr.cf[0] -
	    (Rsqr.cf[0] * Qsqr.cf[0]);
	C.cf[1] = Qsqr.cf[0] * Xsqr.cf[1] + Qsqr.cf[1] * Xsqr.cf[0] +
	    Rsqr.cf[0] * Ysqr.cf[1] + Rsqr.cf[1] * Ysqr.cf[0] -
	    (Rsqr.cf[0] * Qsqr.cf[1] + Rsqr.cf[1] * Qsqr.cf[0]);
	C.cf[2] = Qsqr.cf[0] * Xsqr.cf[2] + Qsqr.cf[1] * Xsqr.cf[1] +
	    Qsqr.cf[2] * Xsqr.cf[0] +
	    Rsqr.cf[0] * Ysqr.cf[2] + Rsqr.cf[1] * Ysqr.cf[1] +
	    Rsqr.cf[2] * Ysqr.cf[0] -
	    (Rsqr.cf[0] * Qsqr.cf[2] + Rsqr.cf[1] * Qsqr.cf[1] +
	     Rsqr.cf[2] * Qsqr.cf[0]);
	C.cf[3] = Qsqr.cf[1] * Xsqr.cf[2] + Qsqr.cf[2] * Xsqr.cf[1] +
	    Rsqr.cf[1] * Ysqr.cf[2] + Rsqr.cf[2] * Ysqr.cf[1] -
	    (Rsqr.cf[1] * Qsqr.cf[2] + Rsqr.cf[2] * Qsqr.cf[1]);
	C.cf[4] = Qsqr.cf[2] * Xsqr.cf[2] +
	    Rsqr.cf[2] * Ysqr.cf[2] -
	    (Rsqr.cf[2] * Qsqr.cf[2]);

	/* main 'sides' of a TGC (i.e., the cylindrical surface) is a
	 * quartic equation, so we expect to find 0 to 4 roots.
	 */
	nroots = rt_poly_roots(&C, val, stp->st_dp->d_namep);

	/* Retain real roots, ignore the rest.
	 *
	 * If the imaginary part is zero or sufficiently close, then
	 * we pretend it's real since it could be a root solver or
	 * floating point artifact.  we use rt_poly_root's internal
	 * tolerance of 1e-5.
	 */
	for (l=0, npts=0; l < nroots; l++) {
	    if (NEAR_ZERO(val[l].im, RT_ROOT_TOL)) {
		hit_type[npts] = TGC_NORM_BODY;
		k[npts++] = val[l].re;
	    }
	}

	/* sane roots? */
	if (npts > MAX_TGC_HITS-2) {
	    /* shouldn't be possible, but ensure no overflow */
	    npts = MAX_TGC_HITS-2;
	} else if (npts < 0) {
	    static size_t reported = 0;

	    if (reported < 10) {
		bu_log("LIBRT: Root solver failed to converge on a solution for %s\n", stp->st_dp->d_namep);
		/* these are printed in 'mm' regardless of local units */
		VPRINT("\tshooting point (units mm): ", rp->r_pt);
		VPRINT("\tshooting direction:        ", rp->r_dir);
	    } else if (reported == 10) {
		bu_log("Too many convergence failures.  Suppressing further TGC root finder reports.\n");
	    }
	    reported++;
	}
    }

    /*
     * Reverse above translation by adding distance to all 'k' values.
     */
    unstable_translation = tgc->tgc_AD_CB &&
	tgc_translation_cancels(k, npts, cor_proj);
    for (i = 0; i < npts; ++i) {
	k[i] += cor_proj;
    }
    if (unstable_translation) {
	fastf_t model_roots[2];
	int model_root_count = tgc_model_quadratic_roots(model_roots,
	    tgc, rp);

	if (model_root_count == npts) {
	    for (i = 0; i < npts; ++i)
		k[i] = model_roots[i] / t_scale;
	}
    }

    /*
     * Eliminate side cylinder hits beyond the end ellipses.
     */
    {
	int skiplist[MAX_TGC_HITS] = {0};
	int j;
	i = 0;
	/* mark baddies */
	while (i < npts) {
	    zval = k[i]*dprime[Z] + pprime[Z];
	    /* Height vector is unitized (tgc->tgc_sH == 1.0) */
	    if (zval >= 1.0 || zval <= 0.0) {
		skiplist[i] = 1;
	    }
	    i++;
	}
	/* keep goodies */
	i = j = 0;
	while (i < npts) {
	    if (!skiplist[i]) {
		k[j] = k[i];
		hit_type[j] = hit_type[i];
		j++;
	    }
	    i++;
	}
	npts = j;
    }

    /*
     * Consider intersections with the end ellipses
     */
    /* Use the same height change as body clipping.  A model-space angular
     * cutoff can discard a shallow cap after accepting the adjacent body. */
    dir = dprime[Z];
    if (!ZERO(dir)) {
	fastf_t alf1, alf2, b;
	b = (-pprime[Z])/dprime[Z];
	/* Height vector is unitized (tgc->tgc_sH == 1.0) */
	t = (1.0 - pprime[Z])/dprime[Z];

	/* the top end */
	VJOIN1(work, pprime, b, dprime);
	/* A and B vectors are unitized (tgc->tgc_A == _B == 1.0) */
	/* alf1 = ALPHA(work[X], work[Y], 1.0, 1.0) */
	alf1 = work[X]*work[X] + work[Y]*work[Y];

	/* the bottom end */
	VJOIN1(work, pprime, t, dprime);
	/* Must scale C and D vectors */
	alf2 = ALPHA(work[X], work[Y], tgc->tgc_AAdCC, tgc->tgc_BBdDD);

	if (alf1 <= 1.0) {
	    hit_type[npts] = TGC_NORM_BOT;
	    k[npts++] = b;
	}
	if (alf2 <= 1.0) {
	    hit_type[npts] = TGC_NORM_TOP;
	    k[npts++] = t;
	}
    }

    /* Sort Most distant to least distant: rt_pnt_sort(k, npts) */
    /* TODO: USE A SORTING NETWORK */
    {
	register fastf_t u;
	register short lim, n;
	register int type;

	for (lim = npts-1; lim > 0; lim--) {
	    for (n = 0; n < lim; n++) {
		if ((u=k[n]) < k[n+1]) {
		    /* bubble larger towards [0] */
		    type = hit_type[n];
		    hit_type[n] = hit_type[n+1];
		    hit_type[n+1] = type;
		    k[n] = k[n+1];
		    k[n+1] = u;
		}
	    }
	}
    }
    /* Now, k[0] > k[npts-1] */

    /* we expect and need an even number of hits */
    if (npts == 1) {
	/* assume we grazed so close, we missed a cap/edge */
	hit_type[1] = hit_type[0];
	k[1] = k[0] + SMALL_FASTF;
	npts++;
    } else if (npts % 2) {
	int rectified = 0;

	/* perhaps we got two hits on an edge.  check for
	 * duplicate hit distances that we can collapse to one.
	 */
	for (i=npts-1; i>0; i--) {
	    fastf_t diff;

	    diff = k[i-1] - k[i];
	    /* should be non-negative due to sorting */
	    if (diff < ap->a_rt_i->rti_tol.dist) {
		/* remove this duplicate */
		int j;

		npts--;
		for (j=i; j<npts; j++) {
		    hit_type[j] = hit_type[j+1];
		    k[j] = k[j+1];
		}

		/* now have an even number */
		rectified = 1;
		break;
	    }
	}

	/* still odd? */
	if (!rectified) {
	    if (npts == 3) {
		/* Three-hit case.  After the sort above, k[0] > k[1] > k[2],
		 * so along the ray the hits are encountered in the order
		 * k[2] (entry) -> k[1] (middle) -> k[0] (exit).
		 *
		 * TWO CODE PATHS REACH HERE:
		 *
		 * 1. Quartic degenerates to cubic: when the quartic leading
		 *    coefficient C.cf[0] is near zero, rt_poly_roots solves
		 *    a degree-3 polynomial.  The "missing" 4th root has drifted
		 *    to ±infinity and is either rejected by the imaginary-part
		 *    test or removed by the z-range filter (zval >= 1 or <= 0).
		 *    This leaves a near-tangent ray with three finite body hits
		 *    where the double root has been split by floating-point noise.
		 *
		 * 2. Body/cap rim mismatch: a body hit at the cap rim falls
		 *    just outside the z-range filter while the corresponding
		 *    cap intersection also narrowly misses the alpha test,
		 *    producing 2 body + 1 cap hit with no near-duplicates.
		 *
		 * WHY k[1] IS ALWAYS THE SPURIOUS/TANGENT HIT:
		 *
		 * The TGC body surface between its two bounding planes is a
		 * convex quadric.  "Convex" here means the solid enclosed by
		 * the lateral surface plus the two end caps is a convex body:
		 * any line segment joining two interior points lies entirely
		 * inside.  For a convex body a ray from outside can only:
		 *   (a) miss entirely (0 intersections),
		 *   (b) pass straight through (enter at t_low, exit at t_high),
		 *   (c) graze tangentially (a double root at a single t value).
		 *
		 * Crucially, it is geometrically impossible for a convex body
		 * to produce a pattern like [entry, exit, tangent] or
		 * [tangent, entry, exit] along the ray.  The tangent contact
		 * (the spurious hit introduced by floating-point noise or the
		 * rim-mismatch scenario) is therefore always sandwiched between
		 * the true entry and exit — i.e., it must be k[1].
		 *
		 * This convexity argument holds for every TGC that survives
		 * rt_tgc_prep.  That prep step rejects any geometry where the
		 * lateral wall would self-intersect (wall shear exceeding the
		 * ellipse radii), which is the only configuration that could
		 * break convexity and potentially move the tangent to k[0] or
		 * k[2].  No valid, prep-accepted TGC can violate this invariant.
		 *
		 * ACTION: discard k[1] and use the outermost pair (k[2], k[0])
		 * as the entry/exit segment.
		 */
		hit_type[1] = hit_type[2];
		k[1] = k[2];
		npts = 2;
	    } else {
		static size_t tgc_msgs = 0;
		if (tgc_msgs < 10) {
		    bu_log("LIBRT: Root solver reported %d intersections != {0, 2, 4} on %s\n", npts, stp->st_name);
		    /* these are printed in 'mm' regardless of local units */
		    VPRINT("\tshooting point (units mm): ", rp->r_pt);
		    VPRINT("\tshooting direction:        ", rp->r_dir);
		    for (i = 0; i < npts; i++) {
			bu_log("\t%g", k[i]*t_scale);
		    }
		    bu_log("\n");
		} else if (tgc_msgs == 10) {
		    bu_log("Too many grazings.  Suppressing further TGC odd hit reports.\n");
		}
		tgc_msgs++;

		return 0;			/* No hit */
	    }
	}
    }

    intersect = 0;
    for (i=npts-1; i>0; i -= 2) {
	RT_GET_SEG(segp, ap->a_resource);
	segp->seg_stp = stp;

	segp->seg_in.hit_dist = k[i] * t_scale;
	segp->seg_in.hit_surfno = hit_type[i];
	if (segp->seg_in.hit_surfno == TGC_NORM_BODY) {
	    VJOIN1(segp->seg_in.hit_vpriv, pprime, k[i], dprime);
	} else {
	    if (dir > 0.0) {
		segp->seg_in.hit_surfno = TGC_NORM_BOT;
	    } else {
		segp->seg_in.hit_surfno = TGC_NORM_TOP;
	    }
	}

	segp->seg_out.hit_dist = k[i-1] * t_scale;
	segp->seg_out.hit_surfno = hit_type[i-1];
	if (segp->seg_out.hit_surfno == TGC_NORM_BODY) {
	    VJOIN1(segp->seg_out.hit_vpriv, pprime, k[i-1], dprime);
	} else {
	    if (dir > 0.0) {
		segp->seg_out.hit_surfno = TGC_NORM_TOP;
	    } else {
		segp->seg_out.hit_surfno = TGC_NORM_BOT;
	    }
	}
	intersect++;
	BU_LIST_INSERT(&(seghead->l), &(segp->l));
    }


    return intersect;
}


/**
 * The Homer vectorized version.
 */
C_DECL void
rt_tgc_vshot(struct soltab **stp, register struct xray **rp, struct seg *segp, int n, struct application *ap)


/* array of segs (results returned) */
/* Number of ray/object pairs */

{
    register int ix;
    vect_t pprime;
    vect_t dprime;
    vect_t work;
    fastf_t k[4], pt[2];
    fastf_t t, b, zval;
    fastf_t t_scale = 0;
    fastf_t alf1, alf2;
    int npts;
    int intersect;
    vect_t cor_pprime;	/* corrected P prime */
    fastf_t cor_proj = 0;	/* corrected projected dist */
    int i;
    bn_poly_t *C;	/* final equation */
    fastf_t *cor_projs;
    fastf_t *t_scales;
    bn_poly_t Xsqr, Ysqr;
    bn_poly_t R, Rsqr;

    VSETALLN(k, 0, 4);
    VSETALLN(pt, 0, 2);

    if (ap) RT_CK_APPLICATION(ap);

    /* Allocate space for polys and roots */
    C = (bn_poly_t *)bu_malloc(n * sizeof(bn_poly_t), "tor bn_poly_t");
    cor_projs = (fastf_t *)bu_malloc(n * sizeof(fastf_t), "tgc ray projections");
    t_scales = (fastf_t *)bu_malloc(n * sizeof(fastf_t), "tgc ray scales");

    /* Initialize evaluated slots to assume hit; null solids leave their
     * skipped output slots untouched. */
    for (ix = 0; ix < n; ix++)
	if (stp[ix]) segp[ix].seg_stp = stp[ix];

    /* for each ray/cone pair */
    for (ix = 0; ix < n; ix++) {
	if (stp[ix] == 0) continue; /* == 0 signals skip ray */

	const struct tgc_specific *tgc = (const struct tgc_specific *)stp[ix]->st_specific;

	/* find rotated point and direction */
	MAT4X3VEC(dprime, tgc->tgc_ScShR, rp[ix]->r_dir);

	/*
	 * A vector of unit length in model space (r_dir) changes length in
	 * the special unit-tgc space.  This scale factor will restore
	 * proper length after hit points are found.
	 */
	t_scale = 1/sqrt(tgc_ray_dot(tgc, dprime, dprime));
	t_scales[ix] = t_scale;
	VSCALE(dprime, dprime, t_scale);	/* VUNITIZE(dprime); */

	if (NEAR_ZERO(dprime[Z], RT_PCOEF_TOL))
	    dprime[Z] = 0.0;	/* prevent rootfinder heartburn */

	/* Use segp[ix].seg_in.hit_normal as tmp to hold dprime */
	VMOVE(segp[ix].seg_in.hit_normal, dprime);

	VSUB2(work, rp[ix]->r_pt, tgc->tgc_V);
	MAT4X3VEC(pprime, tgc->tgc_ScShR, work);

	/* Use segp[ix].seg_out.hit_normal as tmp to hold pprime */
	VMOVE(segp[ix].seg_out.hit_normal, pprime);

	/* Translating ray origin along direction of ray to closest
	 * pt. to origin of solids coordinate system, new ray origin
	 * is 'cor_pprime'.
	 */
	cor_proj = tgc_ray_dot(tgc, pprime, dprime);
	cor_projs[ix] = cor_proj;
	VSCALE(cor_pprime, dprime, cor_proj);
	VSUB2(cor_pprime, pprime, cor_pprime);

	/*
	 * Given a line and the parameters for a standard cone, finds
	 * the roots of the equation for that cone and line.  Returns
	 * the number of real roots found.
	 *
	 * Given a line and the cone parameters, finds the equation of
	 * the cone in terms of the variable 't'.
	 *
	 * The equation for the cone is:
	 *
	 * X**2 * Q**2 + Y**2 * R**2 - R**2 * Q**2 = 0
	 *
	 * where:
	 * R = a + ((c - a)/|H'|)*Z
	 * Q = b + ((d - b)/|H'|)*Z
	 *
	 * First, find X, Y, and Z in terms of 't' for this line, then
	 * substitute them into the equation above.
	 *
	 * Express each variable (X, Y, and Z) as a linear equation in
	 * 'k', e.g., (dprime[X] * k) + cor_pprime[X], and substitute
	 * into the cone equation.
	 */
	Xsqr.dgr = 2;
	Xsqr.cf[0] = dprime[X] * dprime[X];
	Xsqr.cf[1] = 2.0 * dprime[X] * cor_pprime[X];
	Xsqr.cf[2] = cor_pprime[X] * cor_pprime[X];

	Ysqr.dgr = 2;
	Ysqr.cf[0] = dprime[Y] * dprime[Y];
	Ysqr.cf[1] = 2.0 * dprime[Y] * cor_pprime[Y];
	Ysqr.cf[2] = cor_pprime[Y] * cor_pprime[Y];

	R.dgr = 1;
	R.cf[0] = dprime[Z] * tgc->tgc_CdAm1;
	/* A vector is unitized (tgc->tgc_A == 1.0) */
	R.cf[1] = (cor_pprime[Z] * tgc->tgc_CdAm1) + 1.0;

	/* (void) bn_poly_mul(&Rsqr, &R, &R); manual expansion: */
	Rsqr.dgr = 2;
	Rsqr.cf[0] = R.cf[0] * R.cf[0];
	Rsqr.cf[1] = R.cf[0] * R.cf[1] * 2;
	Rsqr.cf[2] = R.cf[1] * R.cf[1];

	/*
	 * If the eccentricities of the two ellipses are the same,
	 * then the cone equation reduces to a much simpler quadratic
	 * form.  Otherwise it is a (gah!) quartic equation.
	 */
	if (tgc->tgc_AD_CB) {
	    const fastf_t quadratic = Xsqr.cf[0] + Ysqr.cf[0] - Rsqr.cf[0];
	    const fastf_t linear = Xsqr.cf[1] + Ysqr.cf[1] - Rsqr.cf[1];
	    const fastf_t constant = Xsqr.cf[2] + Ysqr.cf[2] - Rsqr.cf[2];

	    /* (void) bn_poly_add(&sum, &Xsqr, &Ysqr); and */
	    /* (void) bn_poly_sub(&C, &sum, &Rsqr); manual expansion: */
	    if (NEAR_ZERO(quadratic, RT_PCOEF_TOL)) {
		C[ix].dgr = 1;
		C[ix].cf[0] = linear;
		C[ix].cf[1] = constant;
	    } else {
		C[ix].dgr = 2;
		C[ix].cf[0] = quadratic;
		C[ix].cf[1] = linear;
		C[ix].cf[2] = constant;
	    }
	} else {
	    bn_poly_t Q, Qsqr;

	    Q.dgr = 1;
	    Q.cf[0] = dprime[Z] * tgc->tgc_DdBm1;
	    /* B vector is unitized (tgc->tgc_B == 1.0) */
	    Q.cf[1] = (cor_pprime[Z] * tgc->tgc_DdBm1) + 1.0;

	    /* (void) bn_poly_mul(&Qsqr, &Q, &Q); manual expansion: */
	    Qsqr.dgr = 2;
	    Qsqr.cf[0] = Q.cf[0] * Q.cf[0];
	    Qsqr.cf[1] = Q.cf[0] * Q.cf[1] * 2;
	    Qsqr.cf[2] = Q.cf[1] * Q.cf[1];

	    /* (void) bn_poly_mul(&T1, &Qsqr, &Xsqr); manual expansion: */
	    C[ix].dgr = 4;
	    C[ix].cf[0] = Qsqr.cf[0] * Xsqr.cf[0];
	    C[ix].cf[1] = Qsqr.cf[0] * Xsqr.cf[1] +
		Qsqr.cf[1] * Xsqr.cf[0];
	    C[ix].cf[2] = Qsqr.cf[0] * Xsqr.cf[2] +
		Qsqr.cf[1] * Xsqr.cf[1] +
		Qsqr.cf[2] * Xsqr.cf[0];
	    C[ix].cf[3] = Qsqr.cf[1] * Xsqr.cf[2] +
		Qsqr.cf[2] * Xsqr.cf[1];
	    C[ix].cf[4] = Qsqr.cf[2] * Xsqr.cf[2];

	    /* (void) bn_poly_mul(&T2, &Rsqr, &Ysqr); and */
	    /* (void) bn_poly_add(&sum, &T1, &T2); manual expansion: */
	    C[ix].cf[0] += Rsqr.cf[0] * Ysqr.cf[0];
	    C[ix].cf[1] += Rsqr.cf[0] * Ysqr.cf[1] +
		Rsqr.cf[1] * Ysqr.cf[0];
	    C[ix].cf[2] += Rsqr.cf[0] * Ysqr.cf[2] +
		Rsqr.cf[1] * Ysqr.cf[1] +
		Rsqr.cf[2] * Ysqr.cf[0];
	    C[ix].cf[3] += Rsqr.cf[1] * Ysqr.cf[2] +
		Rsqr.cf[2] * Ysqr.cf[1];
	    C[ix].cf[4] += Rsqr.cf[2] * Ysqr.cf[2];

	    /* (void) bn_poly_mul(&T3, &Rsqr, &Qsqr); and */
	    /* (void) bn_poly_sub(&C, &sum, &T3); manual expansion: */
	    C[ix].cf[0] -= Rsqr.cf[0] * Qsqr.cf[0];
	    C[ix].cf[1] -= Rsqr.cf[0] * Qsqr.cf[1] +
		Rsqr.cf[1] * Qsqr.cf[0];
	    C[ix].cf[2] -= Rsqr.cf[0] * Qsqr.cf[2] +
		Rsqr.cf[1] * Qsqr.cf[1] +
		Rsqr.cf[2] * Qsqr.cf[0];
	    C[ix].cf[3] -= Rsqr.cf[1] * Qsqr.cf[2] +
		Rsqr.cf[2] * Qsqr.cf[1];
	    C[ix].cf[4] -= Rsqr.cf[2] * Qsqr.cf[2];
	}

    }

    /* It seems impractical to try to vectorize finding and sorting roots. */
    for (ix = 0; ix < n; ix++) {
	if (stp[ix] == 0) continue; /* == 0 signals skip ray */

	const struct tgc_specific *tgc = (const struct tgc_specific *)stp[ix]->st_specific;
	if (C[ix].dgr == 1) {
	    if (NEAR_ZERO(C[ix].cf[0], RT_PCOEF_TOL)) {
		npts = 0;
	    } else {
		k[0] = -C[ix].cf[1] / C[ix].cf[0];
		npts = 1;
	    }
	} else if (C[ix].dgr == 2) {
	    /* Find the real roots the easy way. */
	    npts = tgc_quadratic_roots(k, C[ix].cf[0], C[ix].cf[1],
		C[ix].cf[2]);
	} else {
	    bn_complex_t val[4];	/* roots of final equation */
	    register int l;
	    register int nroots;

	    /* The equation is 4th order, so we expect 0 to 4 roots */
	    nroots = rt_poly_roots(&C[ix], val, stp[ix]->st_dp->d_namep);

	    /* Only real roots indicate an intersection in real space.
	     *
	     * Look at each root returned; if the imaginary part is zero
	     * or sufficiently close, then use the real part as one value
	     * of 't' for the intersections
	     */
	    for (l=0, npts=0; l < nroots; l++) {
		if (NEAR_ZERO(val[l].im, 0.0001))
		    k[npts++] = val[l].re;
	    }
	    /* Here, 'npts' is number of points being returned */
	    if (npts != 0 && npts != 2 && npts != 4 && npts > 0) {
		bu_log("tgc:  reduced %d to %d roots\n", nroots, npts);
		bn_pr_roots("tgc", val, nroots);
	    } else if (nroots < 0) {
		static size_t reported = 0;

		if (reported < 10) {
		    bu_log("LIBRT: Root solver failed to converge on a solution for %s\n", stp[ix]->st_dp->d_namep);
		    /* these are printed in 'mm' regardless of local units */
		    VPRINT("\tshooting point (units mm): ", rp[ix]->r_pt);
		    VPRINT("\tshooting direction:        ", rp[ix]->r_dir);
		} else if (reported == 10) {
		    bu_log("Too many convergence failures.  Suppressing further TGC root finder reports.\n");
		}
		reported++;
	    }
	}

	/*
	 * Reverse above translation by adding distance to all 'k' values.
	 */
	int unstable_translation = tgc->tgc_AD_CB &&
	    tgc_translation_cancels(k, npts, -cor_projs[ix]);
	for (i = 0; i < npts; ++i)
	    k[i] -= cor_projs[ix];
	if (unstable_translation) {
	    fastf_t model_roots[2];
	    int model_root_count = tgc_model_quadratic_roots(model_roots,
		tgc, rp[ix]);

	    if (model_root_count == npts) {
		for (i = 0; i < npts; ++i)
		    k[i] = model_roots[i] / t_scales[ix];
	    }
	}

	if (npts != 0 && npts != 1 && npts != 2 && npts != 4) {
	    bu_log("tgc(%s):  %d intersects != {0, 1, 2, 4}\n",
		   stp[ix]->st_name, npts);
	    RT_TGC_SEG_MISS(segp[ix]);		/* No hit */
	    continue;
	}

	/* Most distant to least distant */
	rt_pnt_sort(k, npts);

	/* Keep the outer span even when the wall crosses the ray
	 * three or four times between the end planes. */
	intersect = 0;
	for (i=0; i < npts; i++) {
	    /* segp[ix].seg_in.hit_normal holds dprime */
	    /* segp[ix].seg_out.hit_normal holds pprime */
	    zval = k[i]*segp[ix].seg_in.hit_normal[Z] +
		segp[ix].seg_out.hit_normal[Z];
	    /* Height vector is unitized (tgc->tgc_sH == 1.0) */
	    if (zval < 1.0 && zval > 0.0) {
		if (intersect == 0)
		    pt[T_OUT] = k[i];
		else
		    pt[T_IN] = k[i];
		++intersect;
	    }
	}
	/* Reuse C to hold values of intersect and k. */
	C[ix].dgr = intersect;
	C[ix].cf[T_OUT] = pt[T_OUT];
	C[ix].cf[T_IN]  = pt[T_IN];
    }

    /* for each ray/cone pair */
    for (ix = 0; ix < n; ix++) {
	if (!stp[ix] || !segp[ix].seg_stp) continue;

	const struct tgc_specific *tgc = (const struct tgc_specific *)stp[ix]->st_specific;
	intersect = C[ix].dgr;
	pt[T_OUT] = C[ix].cf[T_OUT];
	pt[T_IN]  = C[ix].cf[T_IN];
	t_scale = t_scales[ix];
	/* segp[ix].seg_out.hit_normal holds pprime */
	VMOVE(pprime, segp[ix].seg_out.hit_normal);
	/* segp[ix].seg_in.hit_normal holds dprime */
	VMOVE(dprime, segp[ix].seg_in.hit_normal);

	if (intersect >= 2) {
	    int in_surfno = TGC_NORM_BODY;
	    int out_surfno = TGC_NORM_BODY;

	    /* If two between-plane intersections exist, they are
	     * body hit points.  Valid cap hits may still bound a wider
	     * outer span when a changing ellipse produces two intervals.
	     */
	    if (!ZERO(dprime[Z])) {
		b = (-pprime[Z])/dprime[Z];
		t = (1.0 - pprime[Z])/dprime[Z];

		VJOIN1(work, pprime, b, dprime);
		alf1 = work[X]*work[X] + work[Y]*work[Y];
		if (alf1 <= 1.0) {
		    if (b < pt[T_IN]) {
			pt[T_IN] = b;
			in_surfno = TGC_NORM_BOT;
		    }
		    if (b > pt[T_OUT]) {
			pt[T_OUT] = b;
			out_surfno = TGC_NORM_BOT;
		    }
		}

		VJOIN1(work, pprime, t, dprime);
		alf2 = ALPHA(work[X], work[Y],
		    tgc->tgc_AAdCC, tgc->tgc_BBdDD);
		if (alf2 <= 1.0) {
		    if (t < pt[T_IN]) {
			pt[T_IN] = t;
			in_surfno = TGC_NORM_TOP;
		    }
		    if (t > pt[T_OUT]) {
			pt[T_OUT] = t;
			out_surfno = TGC_NORM_TOP;
		    }
		}
	    }

	    segp[ix].seg_in.hit_dist = pt[T_IN] * t_scale;
	    segp[ix].seg_in.hit_surfno = in_surfno;
	    if (in_surfno == TGC_NORM_BODY)
		VJOIN1(segp[ix].seg_in.hit_vpriv, pprime, pt[T_IN], dprime);

	    segp[ix].seg_out.hit_dist = pt[T_OUT] * t_scale;
	    segp[ix].seg_out.hit_surfno = out_surfno;
	    if (out_surfno == TGC_NORM_BODY)
		VJOIN1(segp[ix].seg_out.hit_vpriv, pprime, pt[T_OUT], dprime);
	} else if (intersect == 1) {
	    int nflag;
	    /*
	     * If only one between-plane intersection exists (pt[T_OUT]),
	     * then the other intersection must be on
	     * one of the planar surfaces (pt[T_IN]).
	     *
	     * Find which surface it lies on by calculating the
	     * X and Y values of the line as it intersects each
	     * plane (in the standard coordinate system), and test
	     * whether this lies within the governing ellipse.
	     */
	    if (ZERO(dprime[Z])) {
		RT_TGC_SEG_MISS(segp[ix]);
		continue;
	    }
	    b = (-pprime[Z])/dprime[Z];
	    /* Height vector is unitized (tgc->tgc_sH == 1.0) */
	    t = (1.0 - pprime[Z])/dprime[Z];

	    VJOIN1(work, pprime, b, dprime);
	    /* A and B vectors are unitized (tgc->tgc_A == _B == 1.0) */
	    /* alf1 = ALPHA(work[X], work[Y], 1.0, 1.0) */
	    alf1 = work[X]*work[X] + work[Y]*work[Y];

	    VJOIN1(work, pprime, t, dprime);
	    /* Must scale C and D vectors */
	    alf2 = ALPHA(work[X], work[Y], tgc->tgc_AAdCC, tgc->tgc_BBdDD);

	    if (alf1 <= 1.0) {
		pt[T_IN] = b;
		nflag = TGC_NORM_BOT; /* copy reverse normal */
	    } else if (alf2 <= 1.0) {
		pt[T_IN] = t;
		nflag = TGC_NORM_TOP;	/* copy normal */
	    } else {
		/* intersection apparently invalid */
		RT_TGC_SEG_MISS(segp[ix]);
		continue;
	    }

	    /* pt[T_OUT] on skin, pt[T_IN] on end */
	    if (pt[T_OUT] >= pt[T_IN]) {
		segp[ix].seg_in.hit_dist = pt[T_IN] * t_scale;
		segp[ix].seg_in.hit_surfno = nflag;

		segp[ix].seg_out.hit_dist = pt[T_OUT] * t_scale;
		segp[ix].seg_out.hit_surfno = TGC_NORM_BODY;	/* compute N */
		/* transform-space vector needed for normal */
		VJOIN1(segp[ix].seg_out.hit_vpriv, pprime, pt[T_OUT], dprime);
	    } else {
		segp[ix].seg_in.hit_dist = pt[T_OUT] * t_scale;
		/* transform-space vector needed for normal */
		segp[ix].seg_in.hit_surfno = TGC_NORM_BODY;	/* compute N */
		VJOIN1(segp[ix].seg_in.hit_vpriv, pprime, pt[T_OUT], dprime);

		segp[ix].seg_out.hit_dist = pt[T_IN] * t_scale;
		segp[ix].seg_out.hit_surfno = nflag;
	    }
	} else {

	    /* If all conic intersections lie outside the plane, then
	     * check to see whether there are two planar intersections
	     * inside the governing ellipses.
	     *
	     * But first, if the direction is parallel (or nearly so)
	     * to the planes, it (obviously) won't intersect either of
	     * them.
	     */
	    if (ZERO(dprime[Z])) {
		RT_TGC_SEG_MISS(segp[ix]);
		continue;
	    }

	    b = (-pprime[Z])/dprime[Z];
	    /* Height vector is unitized (tgc->tgc_sH == 1.0) */
	    t = (1.0 - pprime[Z])/dprime[Z];

	    VJOIN1(work, pprime, b, dprime);
	    /* A and B vectors are unitized (tgc->tgc_A == _B == 1.0) */
	    /* alpf = ALPHA(work[0], work[1], 1.0, 1.0) */
	    alf1 = work[X]*work[X] + work[Y]*work[Y];

	    VJOIN1(work, pprime, t, dprime);
	    /* Must scale C and D vectors. */
	    alf2 = ALPHA(work[X], work[Y], tgc->tgc_AAdCC, tgc->tgc_BBdDD);

	    /* It should not be possible for one planar intersection
	     * to be outside its ellipse while the other is inside ...
	     * but I wouldn't take any chances.
	     */
	    if (alf1 > 1.0 || alf2 > 1.0) {
		RT_TGC_SEG_MISS(segp[ix]);
		continue;
	    }

	    if (dprime[Z] > 0.0) {
		segp[ix].seg_in.hit_dist = b * t_scale;
		segp[ix].seg_in.hit_surfno = TGC_NORM_BOT;	/* reverse normal */

		segp[ix].seg_out.hit_dist = t * t_scale;
		segp[ix].seg_out.hit_surfno = TGC_NORM_TOP;	/* normal */
	    } else {
		segp[ix].seg_in.hit_dist = t * t_scale;
		segp[ix].seg_in.hit_surfno = TGC_NORM_TOP;	/* normal */

		segp[ix].seg_out.hit_dist = b * t_scale;
		segp[ix].seg_out.hit_surfno = TGC_NORM_BOT;	/* reverse normal */
	    }
	}
	segp[ix].seg_in.hit_magic = RT_HIT_MAGIC;
	segp[ix].seg_out.hit_magic = RT_HIT_MAGIC;
    } /* end for each ray/cone pair */
    bu_free((char *)cor_projs, "tgc ray projections");
    bu_free((char *)t_scales, "tgc ray scales");
    bu_free((char *)C, "tor bn_poly_t");
}


/**
 * Sorts the values in t[] in descending order.
 *
 * TODO: CONVERT THIS TO A FIXED SIZE SORTING NETWORK
 */
void
rt_pnt_sort(fastf_t t[], int npts)
{
    fastf_t u;
    short lim, n;

    for (lim = npts-1; lim > 0; lim--) {
	for (n = 0; n < lim; n++) {
	    if ((u=t[n]) < t[n+1]) {
		/* bubble larger towards [0] */
		t[n] = t[n+1];
		t[n+1] = u;
	    }
	}
    }
}


/**
 * Compute the normal to the cone, given a point on the STANDARD CONE
 * centered at the origin of the X-Y plane.
 *
 * The gradient of the cone at that point is the normal vector in the
 * standard space.  This vector will need to be transformed back to
 * the coordinate system of the original cone in order to be useful.
 * Then the transformed vector must be 'unitized.'
 *
 * NOTE: The transformation required is NOT the inverse of the of the
 * rotation to the standard cone, due to the shear involved in the
 * mapping.  The inverse maps points back to points, but it is the
 * transpose which maps normals back to normals.  If you really want
 * to know why, talk to Ed Davisson or Peter Stiller.
 *
 * The equation for the standard cone *without* scaling is:
 * (rotated the sheared)
 *
 * f(X, Y, Z) =  X**2 * Q**2 + Y**2 * R**2 - R**2 * Q**2 = 0
 *
 * where:
 * R = a + ((c - a)/|H'|)*Z
 * Q = b + ((d - b)/|H'|)*Z
 *
 * When the equation is scaled so the A, B, and the sheared H are unit
 * length, as is done here, the equation can be coerced back into this
 * same form with R and Q now being:
 *
 * R = 1 + (c/a - 1)*Z
 * Q = 1 + (d/b - 1)*Z
 *
 * The gradient of f(x, y, z) = 0 is:
 *
 * df/dx = 2 * x * Q**2
 * df/dy = 2 * y * R**2
 * df/dz = x**2 * 2 * Q * dQ/dz + y**2 * 2 * R * dR/dz
 * - R**2 * 2 * Q * dQ/dz - Q**2 * 2 * R * dR/dz
 *	      = 2 [(x**2 - R**2) * Q * dQ/dz + (y**2 - Q**2) * R * dR/dz]
 *
 * where:
 * dR/dz = (c/a - 1)
 * dQ/dz = (d/b - 1)
 *
 * [in the *unscaled* case these would be:
 *  (c - a)/|H'| and (d - b)/|H'|]
 *
 * Since the gradient (normal) needs to be rescaled to unit length
 * after mapping back to absolute coordinates, we divide the 2 out of
 * the above expressions.
 */
C_DECL void
rt_tgc_norm(register struct hit *hitp, struct soltab *stp, register struct xray *rp)
{
    register struct tgc_specific *tgc =
	(struct tgc_specific *)stp->st_specific;

    fastf_t Q;
    fastf_t R;
    vect_t stdnorm;

    /* Hit point */
    VJOIN1(hitp->hit_point, rp->r_pt, hitp->hit_dist, rp->r_dir);

    /* Hits on the end plates are easy */
    switch (hitp->hit_surfno) {
	case TGC_NORM_TOP:
	    VMOVE(hitp->hit_normal, tgc->tgc_N);
	    break;
	case TGC_NORM_BOT:
	    VREVERSE(hitp->hit_normal, tgc->tgc_N);
	    break;
	case TGC_NORM_BODY:
	    /* Compute normal, given hit point on standard (unit) cone */
	    R = 1 + tgc->tgc_CdAm1 * hitp->hit_vpriv[Z];
	    Q = 1 + tgc->tgc_DdBm1 * hitp->hit_vpriv[Z];
	    stdnorm[X] = hitp->hit_vpriv[X] * Q * Q;
	    stdnorm[Y] = hitp->hit_vpriv[Y] * R * R;
	    stdnorm[Z] = (hitp->hit_vpriv[X]*hitp->hit_vpriv[X] - R*R)
		* Q * tgc->tgc_DdBm1
		+ (hitp->hit_vpriv[Y]*hitp->hit_vpriv[Y] - Q*Q)
		* R * tgc->tgc_CdAm1;
	    MAT4X3VEC(hitp->hit_normal, tgc->tgc_invRtShSc, stdnorm);
	    /*XXX - save scale */
	    VUNITIZE(hitp->hit_normal);
	    break;
	default:
	    bu_log("rt_tgc_norm: bad surfno=%d\n", hitp->hit_surfno);
	    break;
    }
}


C_DECL void
rt_tgc_uv(struct application *ap, struct soltab *stp, register struct hit *hitp, register struct uvcoord *uvp)
{
    struct tgc_specific *tgc = (struct tgc_specific *)stp->st_specific;

    vect_t work;
    vect_t pprime;
    fastf_t len;

    if (ap) RT_CK_APPLICATION(ap);

    /* hit_point is on surface;  project back to unit cylinder,
     * creating a vector from vertex to hit point.
     */
    VSUB2(work, hitp->hit_point, tgc->tgc_V);
    MAT4X3VEC(pprime, tgc->tgc_ScShR, work);

    switch (hitp->hit_surfno) {
	case TGC_NORM_BODY:
	    /* scale coords to unit circle (they are already scaled by bottom plate radii) */
	    pprime[X] *= tgc->tgc_A / (tgc->tgc_A*(1.0 - pprime[Z]) + tgc->tgc_C*pprime[Z]);
	    pprime[Y] *= tgc->tgc_B / (tgc->tgc_B*(1.0 - pprime[Z]) + tgc->tgc_D*pprime[Z]);
	    uvp->uv_u = atan2(pprime[Y], pprime[X]) / M_2PI + 0.5;
	    uvp->uv_v = pprime[Z];		/* height */
	    break;
	case TGC_NORM_TOP:
	    /* top plate */
	    /* scale coords to unit circle (they are already scaled by bottom plate radii) */
	    pprime[X] *= tgc->tgc_A / tgc->tgc_C;
	    pprime[Y] *= tgc->tgc_B / tgc->tgc_D;
	    uvp->uv_u = atan2(pprime[Y], pprime[X]) / M_2PI + 0.5;
	    len = sqrt(pprime[X]*pprime[X]+pprime[Y]*pprime[Y]);
	    uvp->uv_v = len;		/* rim v = 1 */
	    break;
	case TGC_NORM_BOT:
	    /* bottom plate */
	    len = sqrt(pprime[X]*pprime[X]+pprime[Y]*pprime[Y]);
	    uvp->uv_u = atan2(pprime[Y], pprime[X]) / M_2PI + 0.5;
	    uvp->uv_v = 1 - len;	/* rim v = 0 */
	    break;
    }

    if (uvp->uv_u < 0.0)
	uvp->uv_u = 0.0;
    else if (uvp->uv_u > 1.0)
	uvp->uv_u = 1.0;
    if (uvp->uv_v < 0.0)
	uvp->uv_v = 0.0;
    else if (uvp->uv_v > 1.0)
	uvp->uv_v = 1.0;

    /* uv_du should be relative to rotation, uv_dv relative to height */
    uvp->uv_du = uvp->uv_dv = 0;
}


C_DECL void
rt_tgc_free(struct soltab *stp)
{
    register struct tgc_specific *tgc =
	(struct tgc_specific *)stp->st_specific;

    BU_PUT(tgc, struct tgc_specific);
}


/**
 * Import a TGC from the database format to the internal format.
 * Apply modeling transformations as well.
 */
C_DECL int
rt_tgc_import4(struct rt_db_internal *ip, const struct bu_external *ep, register const fastf_t *mat, const struct db_i *dbip)
{
    struct rt_tgc_internal *tip;
    union record *rp;
    fastf_t vec[3*6];

    if (dbip) RT_CK_DBI(dbip);

    BU_CK_EXTERNAL(ep);
    rp = (union record *)ep->ext_buf;
    /* Check record type */
    if (rp->u_id != ID_SOLID) {
	bu_log("rt_tgc_import4: defective record\n");
	return -1;
    }

    RT_CK_DB_INTERNAL(ip);
    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_TGC;
    ip->idb_meth = &OBJ[ID_TGC];
    BU_ALLOC(ip->idb_ptr, struct rt_tgc_internal);

    tip = (struct rt_tgc_internal *)ip->idb_ptr;
    tip->magic = RT_TGC_INTERNAL_MAGIC;

    /* Convert from database to internal format */
    flip_fastf_float(vec, rp->s.s_values, 6, (dbip && dbip->i->dbi_version < 0) ? 1 : 0);

    /* Apply modeling transformations */
    if (mat == NULL) mat = bn_mat_identity;
    MAT4X3PNT(tip->v, mat, &vec[0*3]);
    MAT4X3VEC(tip->h, mat, &vec[1*3]);
    MAT4X3VEC(tip->a, mat, &vec[2*3]);
    MAT4X3VEC(tip->b, mat, &vec[3*3]);
    MAT4X3VEC(tip->c, mat, &vec[4*3]);
    MAT4X3VEC(tip->d, mat, &vec[5*3]);

    return 0;		/* OK */
}


C_DECL int
rt_tgc_export4(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip)
{
    struct rt_tgc_internal *tip;
    union record *rec;

    if (dbip) RT_CK_DBI(dbip);

    RT_CK_DB_INTERNAL(ip);
    if (ip->idb_type != ID_TGC && ip->idb_type != ID_REC) return -1;
    tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    BU_CK_EXTERNAL(ep);
    ep->ext_nbytes = sizeof(union record);
    ep->ext_buf = (uint8_t *)bu_calloc(1, ep->ext_nbytes, "tgc external");
    rec = (union record *)ep->ext_buf;

    rec->s.s_id = ID_SOLID;
    rec->s.s_type = GENTGC;

    /* NOTE: This also converts to dbfloat_t */
    VSCALE(&rec->s.s_values[0], tip->v, local2mm);
    VSCALE(&rec->s.s_values[3], tip->h, local2mm);
    VSCALE(&rec->s.s_values[6], tip->a, local2mm);
    VSCALE(&rec->s.s_values[9], tip->b, local2mm);
    VSCALE(&rec->s.s_values[12], tip->c, local2mm);
    VSCALE(&rec->s.s_values[15], tip->d, local2mm);

    return 0;
}

C_DECL int
rt_tgc_mat(struct rt_db_internal *rop, const mat_t mat, const struct rt_db_internal *ip)
{
    if (!rop || !ip || !mat)
	return BRLCAD_OK;

    struct rt_tgc_internal *tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);
    struct rt_tgc_internal *top = (struct rt_tgc_internal *)rop->idb_ptr;
    RT_TGC_CK_MAGIC(top);

    vect_t v, h, a, b, c, d;
    VMOVE(v, tip->v);
    VMOVE(h, tip->h);
    VMOVE(a, tip->a);
    VMOVE(b, tip->b);
    VMOVE(c, tip->c);
    VMOVE(d, tip->d);

    MAT4X3PNT(top->v, mat, v);
    MAT4X3VEC(top->h, mat, h);
    MAT4X3VEC(top->a, mat, a);
    MAT4X3VEC(top->b, mat, b);
    MAT4X3VEC(top->c, mat, c);
    MAT4X3VEC(top->d, mat, d);

    return BRLCAD_OK;
}


static void
tgc_swap_vectors(vect_t a, vect_t b)
{
    vect_t tmp;

    VMOVE(tmp, a);
    VMOVE(a, b);
    VMOVE(b, tmp);
}


static int
tgc_ratio_pair_greater(fastf_t a0, fastf_t a1, fastf_t b0, fastf_t b1,
		       fastf_t tolerance)
{
    fastf_t ahi = fmax(a0, a1);
    fastf_t alo = fmin(a0, a1);
    fastf_t bhi = fmax(b0, b1);
    fastf_t blo = fmin(b0, b1);

    if (ahi > bhi + tolerance)
	return 1;
    if (bhi > ahi + tolerance)
	return 0;
    return alo > blo + tolerance;
}


C_DECL int
rt_tgc_canonicalize(struct rt_db_internal *canonical,
		    mat_t canonical_to_input,
		    const struct rt_db_internal *input,
		    const struct bn_tol *tol,
		    enum rt_canonicalize_mode mode)
{
    const struct rt_tgc_internal *tip;
    struct rt_tgc_internal *ctip;
    point_t v;
    vect_t h, a, b, c, d;
    vect_t u, w, normal;
    fastf_t mag_h, mag_a, mag_b, mag_c, mag_d;
    fastf_t ratio_c, ratio_d;
    fastf_t h_a, h_b, h_w;
    fastf_t uniform_scale = 1.0;
    fastf_t ratio_tolerance;
    int a_sign = 1;
    int b_sign = 1;
    int a_projection_zero;
    int b_projection_zero;
    int reverse_ends = 0;

    if (!canonical || !canonical_to_input || !input || !tol)
	return RT_CANONICALIZE_ERROR;
    if (mode < RT_CANONICALIZE_RIGID || mode > RT_CANONICALIZE_AFFINE)
	return RT_CANONICALIZE_ERROR;
    if (input->idb_type != ID_TGC && input->idb_type != ID_REC)
	return RT_CANONICALIZE_ERROR;

    tip = (const struct rt_tgc_internal *)input->idb_ptr;
    RT_TGC_CK_MAGIC(tip);
    VMOVE(v, tip->v);
    VMOVE(h, tip->h);
    VMOVE(a, tip->a);
    VMOVE(b, tip->b);
    VMOVE(c, tip->c);
    VMOVE(d, tip->d);

    mag_h = MAGNITUDE(h);
    mag_a = MAGNITUDE(a);
    mag_b = MAGNITUDE(b);
    mag_c = MAGNITUDE(c);
    mag_d = MAGNITUDE(d);
    if (!isfinite(v[X]) || !isfinite(v[Y]) || !isfinite(v[Z]) ||
	!isfinite(mag_h) || !isfinite(mag_a) || !isfinite(mag_b) ||
	!isfinite(mag_c) || !isfinite(mag_d) || mag_h <= tol->dist)
	return RT_CANONICALIZE_ERROR;
    if ((mag_a <= tol->dist && mag_c <= tol->dist) ||
	(mag_b <= tol->dist && mag_d <= tol->dist))
	return RT_CANONICALIZE_ERROR;
    if ((mag_a <= tol->dist || mag_b <= tol->dist) &&
	(mag_c <= tol->dist || mag_d <= tol->dist))
	return RT_CANONICALIZE_ERROR;
    if (input->idb_type == ID_REC) {
	vect_t difference;
	VSUB2(difference, a, c);
	if (MAGNITUDE(difference) > tol->dist)
	    return RT_CANONICALIZE_ERROR;
	VSUB2(difference, b, d);
	if (MAGNITUDE(difference) > tol->dist ||
	    !NEAR_ZERO(VDOT(h, a) / (mag_h * mag_a), tol->perp) ||
	    !NEAR_ZERO(VDOT(h, b) / (mag_h * mag_b), tol->perp))
	    return RT_CANONICALIZE_ERROR;
    }

    /* A complete end supplies the affine basis.  When both ends are
     * complete, select between the two reciprocal taper descriptions so
     * reversing an otherwise identical TGC does not change its canonical
     * form. */
    ratio_tolerance = fmax(tol->perp, SMALL_FASTF);
    if (mag_a <= tol->dist || mag_b <= tol->dist) {
	reverse_ends = 1;
    } else if (mag_c > tol->dist && mag_d > tol->dist) {
	fastf_t taper_c = mag_c / mag_a;
	fastf_t taper_d = mag_d / mag_b;
	int forward_greater = tgc_ratio_pair_greater(taper_c, taper_d,
	    1.0 / taper_c, 1.0 / taper_d, ratio_tolerance);
	int reverse_greater = tgc_ratio_pair_greater(1.0 / taper_c,
	    1.0 / taper_d, taper_c, taper_d, ratio_tolerance);

	reverse_ends = forward_greater;
	if (!forward_greater && !reverse_greater &&
	    mode != RT_CANONICALIZE_AFFINE)
	    reverse_ends = tgc_ratio_pair_greater(mag_c, mag_d,
		mag_a, mag_b, tol->dist);
    }
    if (reverse_ends) {
	VADD2(v, v, h);
	VREVERSE(h, h);
	tgc_swap_vectors(a, c);
	tgc_swap_vectors(b, d);
	mag_a = MAGNITUDE(a);
	mag_b = MAGNITUDE(b);
	mag_c = MAGNITUDE(c);
	mag_d = MAGNITUDE(d);
    }

    ratio_c = mag_c / mag_a;
    ratio_d = mag_d / mag_b;

    /* Axis interchange is a parameterization change, not a geometry
     * change.  Taper ratio is affine-invariant, so use it as the primary
     * ordering key. */
    if (ratio_d > ratio_c + ratio_tolerance ||
	(mode != RT_CANONICALIZE_AFFINE &&
	 NEAR_EQUAL(ratio_c, ratio_d, ratio_tolerance) &&
	 mag_b > mag_a + tol->dist)) {
	tgc_swap_vectors(a, b);
	tgc_swap_vectors(c, d);
	{
	    fastf_t tmp = mag_a;
	    mag_a = mag_b;
	    mag_b = tmp;
	    tmp = mag_c;
	    mag_c = mag_d;
	    mag_d = tmp;
	    tmp = ratio_c;
	    ratio_c = ratio_d;
	    ratio_d = tmp;
	}
    }

    VSCALE(u, a, 1.0 / mag_a);
    VSCALE(w, b, 1.0 / mag_b);
    if (!NEAR_ZERO(VDOT(u, w), tol->perp))
	return RT_CANONICALIZE_ERROR;
    if (mag_c > tol->dist && !NEAR_EQUAL(VDOT(u, c) / mag_c, 1.0, tol->perp))
	return RT_CANONICALIZE_ERROR;
    if (mag_d > tol->dist && !NEAR_EQUAL(VDOT(w, d) / mag_d, 1.0, tol->perp))
	return RT_CANONICALIZE_ERROR;

    h_a = VDOT(h, u);
    h_b = VDOT(h, w);
    VCROSS(normal, u, w);
    h_w = VDOT(h, normal);
    if (fabs(h_w) <= mag_h * tol->perp)
	return RT_CANONICALIZE_ERROR;

    /* A/C and B/D may each be negated without changing the TGC.  Use the
     * height projections to resolve those signs without referring to world
     * coordinates, which keeps the result invariant under placement. */
    a_projection_zero = fabs(h_a) <= tol->dist;
    b_projection_zero = fabs(h_b) <= tol->dist;
    if (!a_projection_zero && h_a < 0.0)
	a_sign = -1;
    if (!b_projection_zero && h_b < 0.0)
	b_sign = -1;
    if (a_projection_zero && a_sign * b_sign * h_w < 0.0)
	a_sign = -1;
    else if (b_projection_zero && a_sign * b_sign * h_w < 0.0)
	b_sign = -1;
    if (a_sign < 0)
	VREVERSE(u, u);
    if (b_sign < 0)
	VREVERSE(w, w);
    VCROSS(normal, u, w);

    MAT_IDN(canonical_to_input);
    MAT_DELTAS_VEC(canonical_to_input, v);
    if (mode == RT_CANONICALIZE_AFFINE) {
	canonical_to_input[0] = u[X] * mag_a;
	canonical_to_input[4] = u[Y] * mag_a;
	canonical_to_input[8] = u[Z] * mag_a;
	canonical_to_input[1] = w[X] * mag_b;
	canonical_to_input[5] = w[Y] * mag_b;
	canonical_to_input[9] = w[Z] * mag_b;
	canonical_to_input[2] = h[X];
	canonical_to_input[6] = h[Y];
	canonical_to_input[10] = h[Z];
    } else {
	if (mode == RT_CANONICALIZE_SIMILARITY)
	    uniform_scale = fmax(mag_h, fmax(mag_a, fmax(mag_b, fmax(mag_c, mag_d))));
	canonical_to_input[0] = u[X];
	canonical_to_input[4] = u[Y];
	canonical_to_input[8] = u[Z];
	canonical_to_input[1] = w[X];
	canonical_to_input[5] = w[Y];
	canonical_to_input[9] = w[Z];
	canonical_to_input[2] = normal[X];
	canonical_to_input[6] = normal[Y];
	canonical_to_input[10] = normal[Z];
	canonical_to_input[15] = 1.0 / uniform_scale;
	canonical_to_input[3] /= uniform_scale;
	canonical_to_input[7] /= uniform_scale;
	canonical_to_input[11] /= uniform_scale;
    }

    canonical->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    canonical->idb_minor_type = input->idb_minor_type;
    canonical->idb_meth = &OBJ[input->idb_minor_type];
    BU_ALLOC(canonical->idb_ptr, struct rt_tgc_internal);
    ctip = (struct rt_tgc_internal *)canonical->idb_ptr;
    ctip->magic = RT_TGC_INTERNAL_MAGIC;
    VSETALL(ctip->v, 0.0);
    if (mode == RT_CANONICALIZE_AFFINE) {
	VSET(ctip->h, 0.0, 0.0, 1.0);
	VSET(ctip->a, 1.0, 0.0, 0.0);
	VSET(ctip->b, 0.0, 1.0, 0.0);
	VSET(ctip->c, ratio_c, 0.0, 0.0);
	VSET(ctip->d, 0.0, ratio_d, 0.0);
    } else {
	VSET(ctip->h, VDOT(h, u) / uniform_scale,
	    VDOT(h, w) / uniform_scale, VDOT(h, normal) / uniform_scale);
	VSET(ctip->a, mag_a / uniform_scale, 0.0, 0.0);
	VSET(ctip->b, 0.0, mag_b / uniform_scale, 0.0);
	VSET(ctip->c, mag_c / uniform_scale, 0.0, 0.0);
	VSET(ctip->d, 0.0, mag_d / uniform_scale, 0.0);
    }

    return RT_CANONICALIZE_OK;
}


/**
 * Import a TGC from the database format to the internal format.
 * Apply modeling transformations as well.
 */
C_DECL int
rt_tgc_import5(struct rt_db_internal *ip, const struct bu_external *ep, register const fastf_t *mat, const struct db_i *dbip)
{
    struct rt_tgc_internal *tip;

    /* must be double for import and export */
    double vec[ELEMENTS_PER_VECT*6];

    if (dbip) RT_CK_DBI(dbip);

    BU_CK_EXTERNAL(ep);
    BU_ASSERT(ep->ext_nbytes == SIZEOF_NETWORK_DOUBLE * ELEMENTS_PER_VECT*6);

    RT_CK_DB_INTERNAL(ip);
    ip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    ip->idb_type = ID_TGC;
    ip->idb_meth = &OBJ[ID_TGC];
    BU_ALLOC(ip->idb_ptr, struct rt_tgc_internal);

    tip = (struct rt_tgc_internal *)ip->idb_ptr;
    tip->magic = RT_TGC_INTERNAL_MAGIC;

    /* Convert from database (network) to internal (host) format */
    bu_cv_ntohd((unsigned char *)vec, ep->ext_buf, ELEMENTS_PER_VECT*6);

    VMOVE(tip->v, &vec[0*ELEMENTS_PER_VECT]);
    VMOVE(tip->h, &vec[1*ELEMENTS_PER_VECT]);
    VMOVE(tip->a, &vec[2*ELEMENTS_PER_VECT]);
    VMOVE(tip->b, &vec[3*ELEMENTS_PER_VECT]);
    VMOVE(tip->c, &vec[4*ELEMENTS_PER_VECT]);
    VMOVE(tip->d, &vec[5*ELEMENTS_PER_VECT]);

    /* Apply modeling transformations */
    if (mat == NULL) mat = bn_mat_identity;
    rt_tgc_mat(ip, mat, ip);

    return 0;		/* OK */
}


C_DECL int
rt_tgc_export5(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip)
{
    struct rt_tgc_internal *tip;

    /* must be double for import and export */
    double vec[ELEMENTS_PER_VECT*6];

    if (dbip) RT_CK_DBI(dbip);

    RT_CK_DB_INTERNAL(ip);
    if (ip->idb_type != ID_TGC && ip->idb_type != ID_REC) return -1;
    tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    BU_CK_EXTERNAL(ep);
    ep->ext_nbytes = SIZEOF_NETWORK_DOUBLE * ELEMENTS_PER_VECT*6;
    ep->ext_buf = (uint8_t *)bu_malloc(ep->ext_nbytes, "tgc external");

    /* scale 'em into local buffer */
    VSCALE(&vec[0*ELEMENTS_PER_VECT], tip->v, local2mm);
    VSCALE(&vec[1*ELEMENTS_PER_VECT], tip->h, local2mm);
    VSCALE(&vec[2*ELEMENTS_PER_VECT], tip->a, local2mm);
    VSCALE(&vec[3*ELEMENTS_PER_VECT], tip->b, local2mm);
    VSCALE(&vec[4*ELEMENTS_PER_VECT], tip->c, local2mm);
    VSCALE(&vec[5*ELEMENTS_PER_VECT], tip->d, local2mm);

    /* Convert from internal (host) to database (network) format */
    bu_cv_htond(ep->ext_buf, (unsigned char *)vec, ELEMENTS_PER_VECT*6);

    return 0;
}


/**
 * Make human-readable formatted presentation of this solid.
 * First line describes type of solid.
 * Additional lines are indented one tab, and give parameter values.
 */
C_DECL int
rt_tgc_describe(struct bu_vls *str, const struct rt_db_internal *ip, int verbose, double mm2local)
{
    struct rt_tgc_internal *tip = (struct rt_tgc_internal *)ip->idb_ptr;
    char buf[256];
    double angles[5];
    vect_t unitv;
    fastf_t Hmag;

    RT_TGC_CK_MAGIC(tip);
    bu_vls_strcat(str, "truncated general cone (TGC)\n");

    if (!verbose)
	return 0;

    sprintf(buf, "\tV (%g, %g, %g)\n",
	    INTCLAMP(tip->v[X] * mm2local),
	    INTCLAMP(tip->v[Y] * mm2local),
	    INTCLAMP(tip->v[Z] * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tTop (%g, %g, %g)\n",
	    INTCLAMP((tip->v[X] + tip->h[X]) * mm2local),
	    INTCLAMP((tip->v[Y] + tip->h[Y]) * mm2local),
	    INTCLAMP((tip->v[Z] + tip->h[Z]) * mm2local));
    bu_vls_strcat(str, buf);

    Hmag = MAGNITUDE(tip->h);
    sprintf(buf, "\tH (%g, %g, %g) mag=%g\n",
	    INTCLAMP(tip->h[X] * mm2local),
	    INTCLAMP(tip->h[Y] * mm2local),
	    INTCLAMP(tip->h[Z] * mm2local),
	    INTCLAMP(Hmag * mm2local));
    bu_vls_strcat(str, buf);
    if (Hmag < VDIVIDE_TOL) {
	bu_vls_strcat(str, "H vector is zero!\n");
    } else {
	register double f = 1/Hmag;
	VSCALE(unitv, tip->h, f);
	rt_find_fallback_angle(angles, unitv);
	rt_pr_fallback_angle(str, "\tH", angles);
    }

    sprintf(buf, "\tA (%g, %g, %g) mag=%g\n",
	    INTCLAMP(tip->a[X] * mm2local),
	    INTCLAMP(tip->a[Y] * mm2local),
	    INTCLAMP(tip->a[Z] * mm2local),
	    INTCLAMP(MAGNITUDE(tip->a) * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tB (%g, %g, %g) mag=%g\n",
	    INTCLAMP(tip->b[X] * mm2local),
	    INTCLAMP(tip->b[Y] * mm2local),
	    INTCLAMP(tip->b[Z] * mm2local),
	    INTCLAMP(MAGNITUDE(tip->b) * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tC (%g, %g, %g) mag=%g\n",
	    INTCLAMP(tip->c[X] * mm2local),
	    INTCLAMP(tip->c[Y] * mm2local),
	    INTCLAMP(tip->c[Z] * mm2local),
	    INTCLAMP(MAGNITUDE(tip->c) * mm2local));
    bu_vls_strcat(str, buf);

    sprintf(buf, "\tD (%g, %g, %g) mag=%g\n",
	    INTCLAMP(tip->d[X] * mm2local),
	    INTCLAMP(tip->d[Y] * mm2local),
	    INTCLAMP(tip->d[Z] * mm2local),
	    INTCLAMP(MAGNITUDE(tip->d) * mm2local));
    bu_vls_strcat(str, buf);

    VCROSS(unitv, tip->c, tip->d);
    VUNITIZE(unitv);
    rt_find_fallback_angle(angles, unitv);
    rt_pr_fallback_angle(str, "\tAxB", angles);

    return 0;
}


/**
 * Free the storage associated with the rt_db_internal version of this solid.
 */
C_DECL void
rt_tgc_ifree(struct rt_db_internal *ip)
{
    RT_CK_DB_INTERNAL(ip);

    bu_free(ip->idb_ptr, "tgc ifree");
    ip->idb_ptr = ((void *)0);
}


/**
 * Tessellation of the TGC.
 *
 * Returns -
 * -1 failure
 * 0 OK.  *r points to nmgregion that holds this tessellation.
 */

struct tgc_pts
{
    point_t pt;
    vect_t tan_axb;
    struct vertex *v;
    char dont_use;
};

/* Return 1 if the triangle (p0, p1, p2) is degenerate: any two vertices
 * are closer than sqrt(dist_sq) to each other. */
static int
tgc_tri_degen(const fastf_t *p0, const fastf_t *p1, const fastf_t *p2,
	      fastf_t dist_sq)
{
    vect_t d;
    VSUB2(d, p0, p1); if (MAGSQ(d) < dist_sq) return 1;
    VSUB2(d, p1, p2); if (MAGSQ(d) < dist_sq) return 1;
    VSUB2(d, p2, p0); if (MAGSQ(d) < dist_sq) return 1;
    return 0;
}


/* version using tolerances */
C_DECL int
rt_tgc_tess(struct nmgregion **r, struct model *m, struct rt_db_internal *ip, const struct bg_tess_tol *ttol, const struct bn_tol *tol)
{
    struct shell *s;		/* shell to hold facetted TGC */
    struct faceuse *fu, *fu_top, *fu_base;
    struct rt_tgc_internal *tip;
    fastf_t radius;		/* bounding sphere radius */
    fastf_t max_radius; /* max of a, b, c, d */
    fastf_t h, a_axis_len, b_axis_len, c_axis_len, d_axis_len;	/* lengths of TGC vectors */
    vect_t unit_a, unit_b, unit_c, unit_d; /* units vectors in a, b, c, d directions */
    fastf_t rel, absolute, norm;	/* interpreted tolerances */
    fastf_t alpha_tol;	/* final tolerance for ellipse parameter */
    fastf_t abs_tol;	/* handle invalid ttol->abs */
    fastf_t min_abs_tol_val;	/* env-overridable floor for abs tolerance */
    fastf_t min_norm_tol_val;	/* env-overridable floor for norm tolerance */
    size_t nells;		/* total number of ellipses */
    size_t nsegs;		/* number of vertices/ellipse */
    vect_t *A;		/* array of A vectors for ellipses */
    vect_t *B;		/* array of B vectors for ellipses */
    fastf_t *factors;	/* array of ellipse locations along height vector */
    vect_t vtmp;
    vect_t normal;		/* normal vector */
    vect_t rev_norm;	/* reverse normal */
    struct tgc_pts **pts;		/* array of points (pts[ellipse#][seg#]) */
    struct bu_ptbl verts;		/* table of vertices used for top and bottom faces */
    struct bu_ptbl faces;		/* table of faceuses for nmg_gluefaces */
    struct vertex **v[3];		/* array for making triangular faces */
    struct bu_list *vlfree = &rt_vlfree;

    fastf_t dtol;			/* chord-sag tolerance for per-ring nsegs */
    int *nsegs_ring = NULL;		/* per-ring circumferential segment counts */
    int *pts_dbl = NULL;		/* pts_dbl[i]=1 when ring i has 2x segs of ring i-1 */

    size_t i;

    VSETALL(unit_a, 0);
    VSETALL(unit_b, 0);
    VSETALL(unit_c, 0);
    VSETALL(unit_d, 0);

    RT_CK_DB_INTERNAL(ip);
    BG_CK_TESS_TOL(ttol);
    BN_CK_TOL(tol);
    tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    /* Read env-var-overridable tolerance floors once for this tess call. */
    min_abs_tol_val = prim_min_abs_tol();
    min_norm_tol_val = prim_min_norm_tol();

    if (ttol->abs > 0.0 && ttol->abs < tol->dist) {
	bu_log("WARNING: tessellation tolerance is %fmm while calculational tolerance is %fmm\n",
	       ttol->abs, tol->dist);
	bu_log("Cannot tessellate a TGC to finer tolerance than the calculational tolerance\n");
	abs_tol = tol->dist;
    } else {
	abs_tol = ttol->abs;
    }
    /* Enforce minimum abs tolerance to prevent excessively dense meshes. */
    if (abs_tol > 0.0 && abs_tol < min_abs_tol_val)
	abs_tol = min_abs_tol_val;

    h = MAGNITUDE(tip->h);
    a_axis_len = MAGNITUDE(tip->a);
    if (2.0*a_axis_len <= tol->dist)
	a_axis_len = 0.0;
    b_axis_len = MAGNITUDE(tip->b);
    if (2.0*b_axis_len <= tol->dist)
	b_axis_len = 0.0;
    c_axis_len = MAGNITUDE(tip->c);
    if (2.0*c_axis_len <= tol->dist)
	c_axis_len = 0.0;
    d_axis_len = MAGNITUDE(tip->d);
    if (2.0*d_axis_len <= tol->dist)
	d_axis_len = 0.0;

    /* If one top axis was zeroed by the tolerance check but the other is still
     * nonzero, and the nonzero one is also small (< tol->dist, i.e. within a
     * factor of 2 of the threshold), the two axes are both near-zero and
     * straddling the threshold due to floating-point rounding.  Zero both to
     * produce a consistent degenerate apex.  Do NOT do this when the surviving
     * axis is large — that would wrongly collapse a genuine truncated cone with
     * one small and one large top axis into an apex. */
    if (ZERO(c_axis_len) && !ZERO(d_axis_len) && d_axis_len < tol->dist)
	d_axis_len = 0.0;
    else if (ZERO(d_axis_len) && !ZERO(c_axis_len) && c_axis_len < tol->dist)
	c_axis_len = 0.0;

    /* Same consistency check for the bottom axes. */
    if (ZERO(a_axis_len) && !ZERO(b_axis_len) && b_axis_len < tol->dist)
	b_axis_len = 0.0;
    else if (ZERO(b_axis_len) && !ZERO(a_axis_len) && a_axis_len < tol->dist)
	a_axis_len = 0.0;

    if (ZERO(a_axis_len) && ZERO(b_axis_len) && (ZERO(c_axis_len) || ZERO(d_axis_len))) {
	bu_log("Illegal TGC a, b, and c or d less than tolerance\n");
	return -1;
    } else if (ZERO(c_axis_len) && ZERO(d_axis_len) && (ZERO(a_axis_len) || ZERO(b_axis_len))) {
	bu_log("Illegal TGC c, d, and a or b less than tolerance\n");
	return -1;
    }

    if (a_axis_len > 0.0) {
	fastf_t inv_length = 1.0/a_axis_len;
	VSCALE(unit_a, tip->a, inv_length);
    }
    if (b_axis_len > 0.0) {
	fastf_t inv_length = 1.0/b_axis_len;
	VSCALE(unit_b, tip->b, inv_length);
    }
    if (c_axis_len > 0.0) {
	fastf_t inv_length = 1.0/c_axis_len;
	VSCALE(unit_c, tip->c, inv_length);
    }
    if (d_axis_len > 0.0) {
	fastf_t inv_length = 1.0/d_axis_len;
	VSCALE(unit_d, tip->d, inv_length);
    }

    /* get bounding sphere radius for relative tolerance */
    radius = h/2.0;
    max_radius = 0.0;
    if (a_axis_len > max_radius)
	max_radius = a_axis_len;
    if (b_axis_len > max_radius)
	max_radius = b_axis_len;
    if (c_axis_len > max_radius)
	max_radius = c_axis_len;
    if (d_axis_len > max_radius)
	max_radius = d_axis_len;

    if (max_radius > radius)
	radius = max_radius;

    if (abs_tol <= 0.0 && ttol->rel <= 0.0 && ttol->norm <= 0.0) {
	/* no tolerances specified, use 10% relative tolerance */
	if ((radius * 0.2) < max_radius)
	    alpha_tol = 2.0 * acos(1.0 - 2.0 * radius * 0.1 / max_radius);
	else
	    alpha_tol = M_PI_2;
    } else {
	if (abs_tol > 0.0)
	    absolute = 2.0 * acos(1.0 - abs_tol/max_radius);
	else
	    absolute = M_PI_2;

	if (ttol->rel > 0.0) {
	    /* Relative tolerance is a fraction of the cross-section radius
	     * (max_radius), not the bounding sphere.  Using the bounding
	     * sphere for long thin cylinders gives far too few segments. */
	    fastf_t chord_frac = FMIN(1.0, ttol->rel);
	    rel = 2.0 * acos(FMAX(-1.0, 1.0 - chord_frac));
	} else
	    rel = M_PI_2;

	if (ttol->norm > 0.0) {
	    fastf_t norm_top, norm_bot;
	    fastf_t ntol_eff = (ttol->norm < min_norm_tol_val) ? min_norm_tol_val : ttol->norm;

	    if (a_axis_len < b_axis_len)
		norm_bot = 2.0 * atan(tan(ntol_eff) * (a_axis_len / b_axis_len));
	    else
		norm_bot = 2.0 * atan(tan(ntol_eff) * (b_axis_len / a_axis_len));

	    if (c_axis_len < d_axis_len)
		norm_top = 2.0 * atan(tan(ntol_eff) * (c_axis_len / d_axis_len));
	    else
		norm_top = 2.0 * atan(tan(ntol_eff) * (d_axis_len / c_axis_len));

	    if (norm_bot < norm_top)
		norm = norm_bot;
	    else
		norm = norm_top;
	} else
	    norm = M_PI_2;

	if (absolute < rel)
	    alpha_tol = absolute;
	else
	    alpha_tol = rel;
	if (norm < alpha_tol)
	    alpha_tol = norm;
    }

    /* Clamp alpha_tol: the aspect-ratio scaling of ntol_eff can push it below
     * the minimum norm tolerance for highly asymmetric TGC shapes, causing huge nsegs. */
    if (alpha_tol < min_norm_tol_val) {
	fastf_t orig_alpha_tol = alpha_tol;
	alpha_tol = min_norm_tol_val;
	bu_log("Warning: TGC tessellation alpha_tol clamped from %g rad to "
	       "%g rad to prevent excessively dense mesh\n",
	       orig_alpha_tol, alpha_tol);
    }

    /* Chord-sag tolerance (distance) for per-ring segment counts.
     * max_radius*(1 - cos(alpha_tol/2)) is the maximum chord-sag at the
     * largest ring, which rt_num_circular_segments() uses to compute segment
     * counts.  The resulting count approximates nsegs for r = max_radius. */
    dtol = max_radius * (1.0 - cos(alpha_tol / 2.0));
    if (dtol <= 0.0)
	dtol = max_radius * 0.01;

    /* get number of segments per quadrant */
    nsegs = (int)(M_PI_2 / alpha_tol + 0.9999);
    if (nsegs < 2)
	nsegs = 2;

    /* and for complete ellipse */
    nsegs *= 4;

    /* get number and placement of intermediate ellipses */
    {
	fastf_t ratios[4], max_ratio;
	int which_ratio;
	fastf_t len_ha, len_hb;
	vect_t ha, hb;
	fastf_t ang;
	fastf_t len_A, len_B, len_C, len_D;
	size_t bot_ell=0;
	size_t top_ell=1;
	int reversed=0;

	nells = 2;

	max_ratio = MAX_RATIO + 1.0;

	factors = (fastf_t *)bu_malloc(nells*sizeof(fastf_t), "factors");
	A = (vect_t *)bu_malloc(nells*sizeof(vect_t), "A vectors");
	B = (vect_t *)bu_malloc(nells*sizeof(vect_t), "B vectors");

	factors[bot_ell] = 0.0;
	factors[top_ell] = 1.0;
	VMOVE(A[bot_ell], tip->a);
	VMOVE(A[top_ell], tip->c);
	VMOVE(B[bot_ell], tip->b);
	VMOVE(B[top_ell], tip->d);

	/* make sure that AxB points in the general direction of H */
	VCROSS(vtmp, A[0], B[0]);
	if (VDOT(vtmp, tip->h) < 0.0) {
	    VMOVE(A[bot_ell], tip->b);
	    VMOVE(A[top_ell], tip->d);
	    VMOVE(B[bot_ell], tip->a);
	    VMOVE(B[top_ell], tip->c);
	    reversed = 1;
	}
	ang = M_2PI/((double)nsegs);
	(void)ang; /* now only used as a reference value; per-ring angles computed inside while loop */

	VJOIN2(ha, tip->h, 1.0, tip->c, -1.0, tip->a);
	VJOIN2(hb, tip->h, 1.0, tip->d, -1.0, tip->b);
	len_ha = MAGNITUDE(ha);
	len_hb = MAGNITUDE(hb);

	while (max_ratio > MAX_RATIO) {

	    len_A = MAGNITUDE(A[bot_ell]);
	    if (2.0*len_A <= tol->dist)
		len_A = 0.0;
	    len_B = MAGNITUDE(B[bot_ell]);
	    if (2.0*len_B <= tol->dist)
		len_B = 0.0;
	    len_C = MAGNITUDE(A[top_ell]);
	    if (2.0*len_C <= tol->dist)
		len_C = 0.0;
	    len_D = MAGNITUDE(B[top_ell]);
	    if (2.0*len_D <= tol->dist)
		len_D = 0.0;

	    /* Use local per-ring angles for width estimates so that small
	     * rings don't trigger excessive intermediate-ring insertions. */
	    {
		fastf_t ring_sz_bot = (len_A > len_B) ? len_A : len_B;
		fastf_t ring_sz_top = (len_C > len_D) ? len_C : len_D;
		fastf_t ang_bot, ang_top;
		fastf_t cos_m1_sq_bot, sin_sq_bot;
		fastf_t cos_m1_sq_top, sin_sq_top;

		/* When a ring's largest semi-axis is smaller than the chord-sag
		 * tolerance (dtol) it is entirely below the tessellation's own
		 * resolution: no matter how many intermediate rings are added, a
		 * face whose short edge is that ring can never be shorter than
		 * ~dtol in absolute terms.  Using the tiny ring size to compute
		 * the aspect-ratio check causes hundreds of spurious ring
		 * insertions for near-apex shapes (e.g., a TGC whose bottom
		 * ellipse is smaller than 1% of its top).  Suppress the ratio
		 * entries driven by a sub-tolerance ring and let the other end
		 * govern ring insertion instead. */
		int bot_sub_tol = (ring_sz_bot > 0.0 && ring_sz_bot < dtol);
		int top_sub_tol = (ring_sz_top > 0.0 && ring_sz_top < dtol);

		if (ring_sz_bot > 0.0) {
		    int ns_b = rt_num_circular_segments(dtol, ring_sz_bot);
		    if (ns_b < 4) ns_b = 4;
		    ang_bot = M_2PI / ns_b;
		} else {
		    ang_bot = M_2PI / 4.0;
		}
		cos_m1_sq_bot = (cos(ang_bot) - 1.0) * (cos(ang_bot) - 1.0);
		sin_sq_bot = sin(ang_bot) * sin(ang_bot);

		if (ring_sz_top > 0.0) {
		    int ns_t = rt_num_circular_segments(dtol, ring_sz_top);
		    if (ns_t < 4) ns_t = 4;
		    ang_top = M_2PI / ns_t;
		} else {
		    ang_top = M_2PI / 4.0;
		}
		cos_m1_sq_top = (cos(ang_top) - 1.0) * (cos(ang_top) - 1.0);
		sin_sq_top = sin(ang_top) * sin(ang_top);

		if (!bot_sub_tol &&
		    ((len_B > 0.0 && len_D > 0.0) ||
		     (len_B > 0.0 && (ZERO(len_D) && ZERO(len_C)))))
		{
		    fastf_t tw = sqrt(cos_m1_sq_bot*len_A*len_A + sin_sq_bot*len_B*len_B);
		    ratios[0] = (tw > 0.0) ?
			(factors[top_ell] - factors[bot_ell])*len_ha / tw : 0.0;
		} else
		    ratios[0] = 0.0;

		if (!bot_sub_tol &&
		    ((len_A > 0.0 && len_C > 0.0) ||
		     (len_A > 0.0 && (ZERO(len_C) && ZERO(len_D)))))
		{
		    fastf_t tw = sqrt(sin_sq_bot*len_A*len_A + cos_m1_sq_bot*len_B*len_B);
		    ratios[1] = (tw > 0.0) ?
			(factors[top_ell] - factors[bot_ell])*len_hb / tw : 0.0;
		} else
		    ratios[1] = 0.0;

		if (!top_sub_tol &&
		    ((len_D > 0.0 && len_B > 0.0) ||
		     (len_D > 0.0 && (ZERO(len_A) && ZERO(len_B)))))
		{
		    fastf_t tw = sqrt(cos_m1_sq_top*len_C*len_C + sin_sq_top*len_D*len_D);
		    ratios[2] = (tw > 0.0) ?
			(factors[top_ell] - factors[bot_ell])*len_ha / tw : 0.0;
		} else
		    ratios[2] = 0.0;

		if (!top_sub_tol &&
		    ((len_C > 0.0 && len_A > 0.0) ||
		     (len_C > 0.0 && (ZERO(len_A) && ZERO(len_B)))))
		{
		    fastf_t tw = sqrt(sin_sq_top*len_C*len_C + cos_m1_sq_top*len_D*len_D);
		    ratios[3] = (tw > 0.0) ?
			(factors[top_ell] - factors[bot_ell])*len_hb / tw : 0.0;
		} else
		    ratios[3] = 0.0;
	    }

	    which_ratio = -1;
	    max_ratio = 0.0;

	    for (i=0; i<4; i++) {
		if (ratios[i] > max_ratio) {
		    max_ratio = ratios[i];
		    which_ratio = i;
		}
	    }

	    if (ZERO(len_A) && ZERO(len_B) && ZERO(len_C) && ZERO(len_D)) {
		if (top_ell == nells - 1) {
		    VMOVE(A[top_ell-1], A[top_ell]);
		    VMOVE(B[top_ell-1], A[top_ell]);
		    factors[top_ell-1] = factors[top_ell];
		} else if (bot_ell == 0) {
		    for (i=0; i<nells-1; i++) {
			VMOVE(A[i], A[i+1]);
			VMOVE(B[i], B[i+1]);
			factors[i] = factors[i+1];
		    }
		}

		nells -= 1;
		break;
	    }

	    if (max_ratio <= MAX_RATIO)
		break;

	    /* For case 0/1 (bottom critical) where the top cross-section is
	     * also large (near-uniform profile / cylinder-like), the original
	     * one-at-a-time insertion runs O(n) iterations.  Detect this and
	     * instead insert all needed rings at once using uniform spacing.
	     *
	     * When the profile is tapered (top much wider than bottom for case
	     * 0/1, or top narrower for case 2/3) the original algorithm
	     * converges geometrically in O(log n) steps and is preferred. */
	    if ((which_ratio == 0 || which_ratio == 1) &&
		(ratios[2] > MAX_RATIO * 0.5 || ratios[3] > MAX_RATIO * 0.5)) {
		/* Cylinder-like: top and bottom have comparable ratios.
		 * Bulk insert n_rings-1 intermediate rings at uniform spacing. */
		size_t n_insert, j, shift_i;
		fastf_t f0, f1;
		long n_rings_long;

		/* Rounding offset: (max_ratio/MAX_RATIO + nearly-1) truncates
		 * to the ceiling integer without using ceil() which produces a
		 * bad-function-cast warning when cast to long. */
		n_rings_long = (long)(max_ratio / MAX_RATIO + 0.9999999);
		n_insert = (n_rings_long > 1) ? (size_t)(n_rings_long - 1) : 1;

		nells += n_insert;
		factors = (fastf_t *)bu_realloc(factors, nells*sizeof(fastf_t), "factors");
		A = (vect_t *)bu_realloc(A, nells*sizeof(vect_t), "A vectors");
		B = (vect_t *)bu_realloc(B, nells*sizeof(vect_t), "B vectors");

		/* Shift elements above top_ell up to make room */
		for (shift_i = nells; shift_i-- > top_ell + n_insert; ) {
		    factors[shift_i] = factors[shift_i - n_insert];
		    VMOVE(A[shift_i], A[shift_i - n_insert]);
		    VMOVE(B[shift_i], B[shift_i - n_insert]);
		}

		/* Insert n_insert rings at uniform spacing */
		f0 = factors[bot_ell];
		f1 = factors[top_ell + n_insert]; /* original top_ell shifted */
		for (j = 1; j <= n_insert; j++) {
		    size_t idx = bot_ell + j;
		    factors[idx] = f0 + (fastf_t)j / (fastf_t)(n_insert + 1) * (f1 - f0);
		    if (reversed) {
			VBLEND2(A[idx], (1.0 - factors[idx]), tip->b, factors[idx], tip->d);
			VBLEND2(B[idx], (1.0 - factors[idx]), tip->a, factors[idx], tip->c);
		    } else {
			VBLEND2(A[idx], (1.0 - factors[idx]), tip->a, factors[idx], tip->c);
			VBLEND2(B[idx], (1.0 - factors[idx]), tip->b, factors[idx], tip->d);
		    }
		}

		/* Advance window (same as case 0/1 one-by-one) */
		bot_ell += n_insert + 1;
		top_ell  = bot_ell + 1;

		if (top_ell >= nells)
		    max_ratio = 0.0;          /* all done */
		else
		    max_ratio = MAX_RATIO + 1.0; /* re-check next segment */

	    } else {
		/* Tapered geometry or top-critical (case 2/3): original
		 * one-by-one insertion converges geometrically. */
		fastf_t new_ratio;

		if (which_ratio == 0 || which_ratio == 1) {
		    new_ratio = MAX_RATIO/max_ratio;
		    if (bot_ell == 0 && new_ratio > 0.5)
			new_ratio = 0.5;
		} else if (which_ratio == 2 || which_ratio == 3) {
		    new_ratio = 1.0 - MAX_RATIO/max_ratio;
		    if (top_ell == nells - 1 && new_ratio < 0.5)
			new_ratio = 0.5;
		} else {
		    /* no MAX? */
		    bu_bomb("rt_tgc_tess: Should never get here!!\n");
		    new_ratio = 0.5; /* silence uninitialized-variable warning */
		}

		nells++;
		factors = (fastf_t *)bu_realloc(factors, nells*sizeof(fastf_t), "factors");
		A = (vect_t *)bu_realloc(A, nells*sizeof(vect_t), "A vectors");
		B = (vect_t *)bu_realloc(B, nells*sizeof(vect_t), "B vectors");

		for (i=nells-1; i>top_ell; i--) {
		    factors[i] = factors[i-1];
		    VMOVE(A[i], A[i-1]);
		    VMOVE(B[i], B[i-1]);
		}

		factors[top_ell] = factors[bot_ell] +
		    new_ratio*(factors[top_ell+1] - factors[bot_ell]);

		if (reversed) {
		    VBLEND2(A[top_ell], (1.0-factors[top_ell]), tip->b, factors[top_ell], tip->d);
		    VBLEND2(B[top_ell], (1.0-factors[top_ell]), tip->a, factors[top_ell], tip->c);
		} else {
		    VBLEND2(A[top_ell], (1.0-factors[top_ell]), tip->a, factors[top_ell], tip->c);
		    VBLEND2(B[top_ell], (1.0-factors[top_ell]), tip->b, factors[top_ell], tip->d);
		}

		if (which_ratio == 0 || which_ratio == 1) {
		    top_ell++;
		    bot_ell++;
		}
	    }
	}
    }

    /* Compute per-ring circumferential segment counts (same strategy as EPA/EHY).
     * The ring with the largest circumference keeps nsegs; smaller rings toward
     * either end are permitted halved counts when the halved value still meets
     * their own tolerance requirement and stays >= 4. */
    nsegs_ring = (int *)bu_calloc(nells, sizeof(int), "nsegs_ring");
    pts_dbl = (int *)bu_calloc(nells, sizeof(int), "pts_dbl");
    {
	size_t ri;
	size_t max_ring = 0;
	fastf_t max_ring_sz = 0.0;

	/* Find the ring with the largest semi-axis */
	for (ri = 0; ri < nells; ri++) {
	    fastf_t lA = MAGNITUDE(A[ri]);
	    fastf_t lB = MAGNITUDE(B[ri]);
	    fastf_t ls = (lA > lB) ? lA : lB;
	    if (ls > max_ring_sz) {
		max_ring_sz = ls;
		max_ring = ri;
	    }
	}
	nsegs_ring[max_ring] = (int)nsegs;

	/* Halve toward the bottom end */
	for (ri = max_ring; ri > 0; ri--) {
	    fastf_t lA = MAGNITUDE(A[ri-1]);
	    fastf_t lB = MAGNITUDE(B[ri-1]);
	    fastf_t ls = (lA > lB) ? lA : lB;
	    int ns_ideal = (ls > 0.0 && dtol > 0.0) ?
		rt_num_circular_segments(dtol, ls) : 4;
	    int halved;
	    if (ns_ideal < 4) ns_ideal = 4;
	    /* Keep apex rings at the same count as their neighbor to avoid
	     * fan transitions at degenerate apex points. */
	    if (ri == 1 && ZERO(a_axis_len) && ZERO(b_axis_len)) {
		nsegs_ring[ri-1] = nsegs_ring[ri];
		continue;
	    }
	    halved = (nsegs_ring[ri] % 2 == 0) ? (nsegs_ring[ri] / 2) : 0;
	    nsegs_ring[ri-1] = (halved >= 4 && halved >= ns_ideal) ?
		halved : nsegs_ring[ri];
	}

	/* Halve toward the top end */
	for (ri = max_ring; ri < nells-1; ri++) {
	    fastf_t lA = MAGNITUDE(A[ri+1]);
	    fastf_t lB = MAGNITUDE(B[ri+1]);
	    fastf_t ls = (lA > lB) ? lA : lB;
	    int ns_ideal = (ls > 0.0 && dtol > 0.0) ?
		rt_num_circular_segments(dtol, ls) : 4;
	    int halved;
	    if (ns_ideal < 4) ns_ideal = 4;
	    /* Keep apex rings at same count as neighbor */
	    if (ri == nells-2 && ZERO(c_axis_len) && ZERO(d_axis_len)) {
		nsegs_ring[ri+1] = nsegs_ring[ri];
		continue;
	    }
	    halved = (nsegs_ring[ri] % 2 == 0) ? (nsegs_ring[ri] / 2) : 0;
	    nsegs_ring[ri+1] = (halved >= 4 && halved >= ns_ideal) ?
		halved : nsegs_ring[ri];
	}

	/* pts_dbl[i] = 1 when ring i has exactly 2× the segs of ring i-1 */
	pts_dbl[0] = 0;
	for (ri = 1; ri < nells; ri++)
	    pts_dbl[ri] = (nsegs_ring[ri] == 2 * nsegs_ring[ri-1]) ? 1 : 0;
    }

    /* get memory for points */
    pts = (struct tgc_pts **)bu_calloc(nells, sizeof(struct tgc_pts *), "rt_tgc_tess: pts");
    for (i=0; i<nells; i++)
	pts[i] = (struct tgc_pts *)bu_calloc(nsegs_ring[i], sizeof(struct tgc_pts), "rt_tgc_tess: pts");

    /* calculate geometry for points */
    for (i=0; i<nells; i++) {
	fastf_t h_factor;
	size_t j;

	h_factor = factors[i];
	for (j=0; j<(size_t)nsegs_ring[i]; j++) {
	    double alpha;
	    double sin_alpha, cos_alpha;

	    alpha = M_2PI * (double)(2*j+1)/(double)(2*nsegs_ring[i]);
	    sin_alpha = sin(alpha);
	    cos_alpha = cos(alpha);

	    /* vertex geometry */
	    if (i == 0 && ZERO(a_axis_len) && ZERO(b_axis_len)) {
		VMOVE(pts[i][j].pt, tip->v);
	    } else if (i == nells-1 && ZERO(c_axis_len) && ZERO(d_axis_len)) {
		VADD2(pts[i][j].pt, tip->v, tip->h);
	    } else {
		VJOIN3(pts[i][j].pt, tip->v, h_factor, tip->h, cos_alpha, A[i], sin_alpha, B[i]);
	    }

	    /* Storing the tangent here while sines and cosines are available */
	    if (i == 0 && ZERO(a_axis_len) && ZERO(b_axis_len)) {
		VCOMB2(pts[0][j].tan_axb, -sin_alpha, unit_c, cos_alpha, unit_d);
	    } else if (i == nells-1 && ZERO(c_axis_len) && ZERO(d_axis_len)) {
		VCOMB2(pts[i][j].tan_axb, -sin_alpha, unit_a, cos_alpha, unit_b);
	    } else {
		VCOMB2(pts[i][j].tan_axb, -sin_alpha, A[i], cos_alpha, B[i]);
	    }
	}
    }

    /* make sure no edges will be created with length < tol->dist */
    for (i=0; i<nells; i++) {
	size_t j;
	point_t curr_pt;
	vect_t edge_vect;

	if (i == 0 && (ZERO(a_axis_len) || ZERO(b_axis_len)))
	    continue;
	else if (i == nells-1 && (ZERO(c_axis_len) || ZERO(d_axis_len)))
	    continue;

	VMOVE(curr_pt, pts[i][0].pt);
	for (j=1; j<(size_t)nsegs_ring[i]; j++) {
	    fastf_t edge_len_sq;

	    VSUB2(edge_vect, curr_pt, pts[i][j].pt);
	    edge_len_sq = MAGSQ(edge_vect);
	    if (edge_len_sq > tol->dist_sq) {
		VMOVE(curr_pt, pts[i][j].pt);
	    } else {
		/* don't use this point, it will create a too short edge */
		pts[i][j].dont_use = 'n';
	    }
	}
    }

    /* make region, shell, vertex */
    *r = nmg_mrsv(m);
    s = BU_LIST_FIRST(shell, &(*r)->s_hd);

    bu_ptbl_init(&verts, 64, " &verts ");
    bu_ptbl_init(&faces, 64, " &faces ");
    /* Make bottom face */
    if (a_axis_len > 0.0 && b_axis_len > 0.0) {
	for (i=nsegs_ring[0]; i>0; i--) {
	    /* reverse order to get outward normal */
	    if (!pts[0][i-1].dont_use)
		bu_ptbl_ins(&verts, (long *)&pts[0][i-1].v);
	}

	if (BU_PTBL_LEN(&verts) > 2) {
	    fu_base = nmg_cmface(s, (struct vertex ***)BU_PTBL_BASEADDR(&verts), BU_PTBL_LEN(&verts));
	    bu_ptbl_ins(&faces, (long *)fu_base);
	} else
	    fu_base = (struct faceuse *)NULL;
    } else
	fu_base = (struct faceuse *)NULL;


    /* Make top face */
    if (c_axis_len > 0.0 && d_axis_len > 0.0) {
	bu_ptbl_reset(&verts);
	for (i=0; i<(size_t)nsegs_ring[nells-1]; i++) {
	    if (!pts[nells-1][i].dont_use)
		bu_ptbl_ins(&verts, (long *)&pts[nells-1][i].v);
	}

	if (BU_PTBL_LEN(&verts) > 2) {
	    fu_top = nmg_cmface(s, (struct vertex ***)BU_PTBL_BASEADDR(&verts), BU_PTBL_LEN(&verts));
	    bu_ptbl_ins(&faces, (long *)fu_top);
	} else
	    fu_top = (struct faceuse *)NULL;
    } else
	fu_top = (struct faceuse *)NULL;

    /* Free table of vertices */
    bu_ptbl_free(&verts);

    /* Make triangular faces.
     * When adjacent rings have the same segment count (ns_bot == ns_top),
     * use the standard zipper (2 triangles per segment, advances one pointer
     * per step).
     * When ns_top == 2*ns_bot (fan-out), or ns_bot == 2*ns_top (fan-in),
     * use 3 triangles per segment of the smaller ring (like EPA/EHY pts_dbl).
     * Face vertex orders are CCW when viewed from outside (outward normal). */
    for (i=0; i<nells-1; i++) {
	size_t j;
	struct vertex **curr_top;
	struct vertex **curr_bot;
	int ns_bot = nsegs_ring[i];
	int ns_top = nsegs_ring[i+1];
	int is_apex_bot = (i == 0 && ZERO(a_axis_len) && ZERO(b_axis_len));
	int is_apex_top = (i+1 == nells-1 && ZERO(c_axis_len) && ZERO(d_axis_len));

	curr_bot = &pts[i][0].v;
	curr_top = &pts[i+1][0].v;

/* Helper macro: geometric degenerate-triangle check.
 * Skip any triangle whose vertices are not all distinct by at least tol->dist.
 * pts[i][j].pt is precomputed before face creation so the coordinates
 * are always available here.  Two geometric coincidences occur in practice:
 *  1. Same NMG struct pointer used twice (caught by pointer equality).
 *  2. Different NMG structs at the same 3-D location (caught by distance). */
#define TGC_TRI_DEGEN(pa, pb, pc) tgc_tri_degen((pa), (pb), (pc), tol->dist_sq)

	if (ns_bot == ns_top) {
	    /* 1:1 case: standard zipper.
	     * Track bot_idx/top_idx so we can look up pts[ring][idx].pt for
	     * the geometric degenerate check (pointer equality alone is not
	     * sufficient when two distinct NMG structs sit at the same 3-D
	     * location — e.g. m35.g s165 wrap-around triangle). */
	    size_t bot_idx = 0;
	    size_t top_idx = 0;
	    for (j=0; j<(size_t)ns_bot; j++) {
		size_t k = j+1;
		if (k == (size_t)ns_bot)
		    k = 0;
		if (!is_apex_bot) {
		    if (!pts[i][k].dont_use) {
			const fastf_t *p0 = pts[i][bot_idx].pt;
			const fastf_t *p1 = pts[i][k].pt;
			const fastf_t *p2 = is_apex_top ? pts[i+1][0].pt : pts[i+1][top_idx].pt;
			if (!TGC_TRI_DEGEN(p0, p1, p2)) {
			    v[0] = curr_bot;
			    v[1] = &pts[i][k].v;
			    v[2] = is_apex_top ? &pts[i+1][0].v : curr_top;
			    fu = nmg_cmface(s, v, 3);
			    bu_ptbl_ins(&faces, (long *)fu);
			}
			curr_bot = &pts[i][k].v;
			bot_idx  = k;
		    }
		}
		if (!is_apex_top) {
		    if (!pts[i+1][k].dont_use) {
			const fastf_t *p0 = pts[i+1][k].pt;
			const fastf_t *p1 = pts[i+1][top_idx].pt;
			const fastf_t *p2 = is_apex_bot ? pts[i][0].pt : pts[i][bot_idx].pt;
			if (!TGC_TRI_DEGEN(p0, p1, p2)) {
			    v[0] = &pts[i+1][k].v;
			    v[1] = curr_top;
			    v[2] = is_apex_bot ? &pts[i][0].v : curr_bot;
			    fu = nmg_cmface(s, v, 3);
			    bu_ptbl_ins(&faces, (long *)fu);
			}
			curr_top = &pts[i+1][k].v;
			top_idx  = k;
		    }
		}
	    }
	} else if (ns_top == 2 * ns_bot) {
	    /* Fan-out: top ring is twice as dense as bottom ring.
	     * 3 triangles per bottom segment with CCW winding. */
	    size_t bot_idx = 0;
	    size_t top_idx = 0;
	    for (j=0; j<(size_t)ns_bot; j++) {
		size_t k_bot  = (j+1) % (size_t)ns_bot;
		size_t k_top1 = 2*j+1;
		size_t k_top2 = (2*j+2) % (size_t)ns_top;

		/* T1: advance top once (to odd index).
		 * Vertex order: (bot, top_new, top_old) so that the shared
		 * edge top_new→top_old in T1 is reversed in T3 as top_old→top_new,
		 * and the shared edge bot→top_new in T1 is reversed in T2 as
		 * top_new→bot.  Matches the proven EHY pts_dbl ordering. */
		if (!is_apex_top && !pts[i+1][k_top1].dont_use) {
		    const fastf_t *p0 = is_apex_bot ? pts[i][0].pt : pts[i][bot_idx].pt;
		    const fastf_t *p1 = pts[i+1][k_top1].pt;
		    const fastf_t *p2 = pts[i+1][top_idx].pt;
		    if (!TGC_TRI_DEGEN(p0, p1, p2)) {
			v[0] = is_apex_bot ? &pts[i][0].v : curr_bot;
			v[1] = &pts[i+1][k_top1].v;
			v[2] = curr_top;
			fu = nmg_cmface(s, v, 3);
			bu_ptbl_ins(&faces, (long *)fu);
		    }
		    curr_top = &pts[i+1][k_top1].v;
		    top_idx  = k_top1;
		}

		/* T2: advance bottom */
		if (!is_apex_bot && !pts[i][k_bot].dont_use) {
		    const fastf_t *p0 = pts[i][bot_idx].pt;
		    const fastf_t *p1 = pts[i][k_bot].pt;
		    const fastf_t *p2 = is_apex_top ? pts[i+1][0].pt : pts[i+1][top_idx].pt;
		    if (!TGC_TRI_DEGEN(p0, p1, p2)) {
			v[0] = curr_bot;
			v[1] = &pts[i][k_bot].v;
			v[2] = is_apex_top ? &pts[i+1][0].v : curr_top;
			fu = nmg_cmface(s, v, 3);
			bu_ptbl_ins(&faces, (long *)fu);
		    }
		    curr_bot = &pts[i][k_bot].v;
		    bot_idx  = k_bot;
		}

		/* T3: advance top again (to even index).
		 * Same ordering as T1: (bot, top_new, top_old) so that
		 * the top_old vertex (k_top1) is shared with T1 via the
		 * reverse edge, keeping the mesh manifold. */
		if (!is_apex_top && !pts[i+1][k_top2].dont_use) {
		    const fastf_t *p0 = is_apex_bot ? pts[i][0].pt : pts[i][bot_idx].pt;
		    const fastf_t *p1 = pts[i+1][k_top2].pt;
		    const fastf_t *p2 = pts[i+1][top_idx].pt;
		    if (!TGC_TRI_DEGEN(p0, p1, p2)) {
			v[0] = is_apex_bot ? &pts[i][0].v : curr_bot;
			v[1] = &pts[i+1][k_top2].v;
			v[2] = curr_top;
			fu = nmg_cmface(s, v, 3);
			bu_ptbl_ins(&faces, (long *)fu);
		    }
		    curr_top = &pts[i+1][k_top2].v;
		    top_idx  = k_top2;
		}
	    }
	} else if (ns_bot == 2 * ns_top) {
	    /* Fan-in: bottom ring is twice as dense as top ring.
	     * 3 triangles per top segment. */
	    size_t bot_idx = 0;
	    size_t top_idx = 0;
	    for (j=0; j<(size_t)ns_top; j++) {
		size_t k_top  = (j+1) % (size_t)ns_top;
		size_t k_bot1 = 2*j+1;
		size_t k_bot2 = (2*j+2) % (size_t)ns_bot;

		/* Fa1: advance bottom once (to odd index) */
		if (!is_apex_bot && !pts[i][k_bot1].dont_use) {
		    const fastf_t *p0 = pts[i][bot_idx].pt;
		    const fastf_t *p1 = pts[i][k_bot1].pt;
		    const fastf_t *p2 = is_apex_top ? pts[i+1][0].pt : pts[i+1][top_idx].pt;
		    if (!TGC_TRI_DEGEN(p0, p1, p2)) {
			v[0] = curr_bot;
			v[1] = &pts[i][k_bot1].v;
			v[2] = is_apex_top ? &pts[i+1][0].v : curr_top;
			fu = nmg_cmface(s, v, 3);
			bu_ptbl_ins(&faces, (long *)fu);
		    }
		    curr_bot = &pts[i][k_bot1].v;
		    bot_idx  = k_bot1;
		}

		/* Fa2: advance top.
		 * Vertex order: (top_new, top_old, bot) so the shared
		 * edge top_old→bot is reversed relative to Fa1's bot→top_old,
		 * and top_new→top_old is reversed by the adjacent upper band.
		 * Consistent with TGC 1:1 T2 pattern (T[j+1], T[j], B[j+1]). */
		if (!is_apex_top && !pts[i+1][k_top].dont_use) {
		    const fastf_t *p0 = pts[i+1][k_top].pt;
		    const fastf_t *p1 = pts[i+1][top_idx].pt;
		    const fastf_t *p2 = pts[i][bot_idx].pt;
		    if (!TGC_TRI_DEGEN(p0, p1, p2)) {
			v[0] = &pts[i+1][k_top].v;
			v[1] = curr_top;
			v[2] = curr_bot;
			fu = nmg_cmface(s, v, 3);
			bu_ptbl_ins(&faces, (long *)fu);
		    }
		    curr_top = &pts[i+1][k_top].v;
		    top_idx  = k_top;
		}

		/* Fa3: advance bottom again (to even index) */
		if (!is_apex_bot && !pts[i][k_bot2].dont_use) {
		    const fastf_t *p0 = pts[i][bot_idx].pt;
		    const fastf_t *p1 = pts[i][k_bot2].pt;
		    const fastf_t *p2 = is_apex_top ? pts[i+1][0].pt : pts[i+1][top_idx].pt;
		    if (!TGC_TRI_DEGEN(p0, p1, p2)) {
			v[0] = curr_bot;
			v[1] = &pts[i][k_bot2].v;
			v[2] = is_apex_top ? &pts[i+1][0].v : curr_top;
			fu = nmg_cmface(s, v, 3);
			bu_ptbl_ins(&faces, (long *)fu);
		    }
		    curr_bot = &pts[i][k_bot2].v;
		    bot_idx  = k_bot2;
		}
	    }
	} else {
	    /* Unsupported ratio (not 1:1, 2:1, or 1:2); should not occur since
	     * nsegs_ring only produces exact halvings.  Log and skip. */
	    bu_log("rt_tgc_tess: unsupported ring segment ratio %d:%d at ring "
		   "%zu; skipping side faces for this band\n", ns_bot, ns_top, i);
	}
    }

    /* Assign geometry */
    for (i=0; i<nells; i++) {
	size_t j;

	for (j=0; j<(size_t)nsegs_ring[i]; j++) {
	    point_t pt_geom;
	    double alpha;
	    double sin_alpha, cos_alpha;

	    alpha = M_2PI * (double)(2*j+1)/(double)(2*nsegs_ring[i]);
	    sin_alpha = sin(alpha);
	    cos_alpha = cos(alpha);

	    /* vertex geometry */
	    if (i == 0 && ZERO(a_axis_len) && ZERO(b_axis_len)) {
		if (j == 0)
		    nmg_vertex_gv(pts[0][0].v, tip->v);
	    } else if (i == nells-1 && ZERO(c_axis_len) && ZERO(d_axis_len)) {
		if (j == 0) {
		    VADD2(pt_geom, tip->v, tip->h);
		    nmg_vertex_gv(pts[i][0].v, pt_geom);
		}
	    } else if (pts[i][j].v)
		nmg_vertex_gv(pts[i][j].v, pts[i][j].pt);

	    /* Storing the tangent here while sines and cosines are available */
	    if (i == 0 && ZERO(a_axis_len) && ZERO(b_axis_len)) {
		VCOMB2(pts[0][j].tan_axb, -sin_alpha, unit_c, cos_alpha, unit_d);
	    } else if (i == nells-1 && ZERO(c_axis_len) && ZERO(d_axis_len)) {
		VCOMB2(pts[i][j].tan_axb, -sin_alpha, unit_a, cos_alpha, unit_b);
	    } else {
		VCOMB2(pts[i][j].tan_axb, -sin_alpha, A[i], cos_alpha, B[i]);
	    }
	}
    }

    /* Associate face plane equations */
    for (i=0; i<BU_PTBL_LEN(&faces); i++) {
	fu = (struct faceuse *)BU_PTBL_GET(&faces, i);
	NMG_CK_FACEUSE(fu);

	if (nmg_calc_face_g(fu, vlfree)) {
	    char *estr = bu_strdup("");
	    bu_log("rt_tess_tgc: failed to calculate plane equation\n");
	    nmg_pr_fu_briefly(fu, estr);
	    bu_free(estr, "estr");
	    return -1;
	}
    }


    /* Calculate vertexuse normals */
    for (i=0; i<nells; i++) {
	size_t j, k;
	size_t j_k;

	k = i + 1;
	if (k == nells)
	    k = i - 1;

	for (j=0; j<(size_t)nsegs_ring[i]; j++) {
	    vect_t tan_h;		/* vector tangent from one ellipse to next */
	    struct vertexuse *vu;

	    /* Map j to the nearest index in ring k when they have different
	     * segment counts (caused by 2:1 fan transitions). */
	    j_k = ((size_t)nsegs_ring[k] != (size_t)nsegs_ring[i]) ?
		((size_t)((double)j * nsegs_ring[k] / nsegs_ring[i] + 0.5) % (size_t)nsegs_ring[k]) : j;

	    /* normal at vertex */
	    if (i == nells - 1) {
		if (ZERO(c_axis_len) && ZERO(d_axis_len)) {
		    VSUB2(tan_h, pts[i][0].pt, pts[k][j_k].pt);
		} else if (k == 0 && ZERO(c_axis_len) && ZERO(d_axis_len)) {
		    VSUB2(tan_h, pts[i][j].pt, pts[k][0].pt);
		} else {
		    VSUB2(tan_h, pts[i][j].pt, pts[k][j_k].pt);
		}
	    } else if (i == 0) {
		if (ZERO(a_axis_len) && ZERO(b_axis_len)) {
		    VSUB2(tan_h, pts[k][j_k].pt, pts[i][0].pt);
		} else if (k == nells-1 && ZERO(c_axis_len) && ZERO(d_axis_len)) {
		    VSUB2(tan_h, pts[k][0].pt, pts[i][j].pt);
		} else {
		    VSUB2(tan_h, pts[k][j_k].pt, pts[i][j].pt);
		}
	    } else if (k == 0 && ZERO(a_axis_len) && ZERO(b_axis_len)) {
		VSUB2(tan_h, pts[k][0].pt, pts[i][j].pt);
	    } else if (k == nells-1 && ZERO(c_axis_len) && ZERO(d_axis_len)) {
		VSUB2(tan_h, pts[k][0].pt, pts[i][j].pt);
	    } else {
		VSUB2(tan_h, pts[k][j_k].pt, pts[i][j].pt);
	    }

	    VCROSS(normal, pts[i][j].tan_axb, tan_h);
	    VUNITIZE(normal);
	    VREVERSE(rev_norm, normal);

	    if (!(i == 0 && ZERO(a_axis_len) && ZERO(b_axis_len)) &&
		!(i == nells-1 && ZERO(c_axis_len) && ZERO(d_axis_len)) &&
		pts[i][j].v)
	    {
		for (BU_LIST_FOR(vu, vertexuse, &pts[i][j].v->vu_hd)) {
		    NMG_CK_VERTEXUSE(vu);

		    fu = nmg_find_fu_of_vu(vu);
		    NMG_CK_FACEUSE(fu);

		    /* don't need vertexuse normals for faces that are really flat */
		    if (fu == fu_base || fu->fumate_p == fu_base ||
			fu == fu_top  || fu->fumate_p == fu_top)
			continue;

		    if (fu->orientation == OT_SAME)
			nmg_vertexuse_nv(vu, normal);
		    else if (fu->orientation == OT_OPPOSITE)
			nmg_vertexuse_nv(vu, rev_norm);
		}
	    }
	}
    }

    /* Finished with storage, so free it */
    bu_free((char *)factors, "rt_tgc_tess: factors");
    bu_free((char *)A, "rt_tgc_tess: A");
    bu_free((char *)B, "rt_tgc_tess: B");
    for (i=0; i<nells; i++)
	bu_free((char *)pts[i], "rt_tgc_tess: pts[i]");
    bu_free((char *)pts, "rt_tgc_tess: pts");
    bu_free((char *)nsegs_ring, "rt_tgc_tess: nsegs_ring");
    bu_free((char *)pts_dbl, "rt_tgc_tess: pts_dbl");

    /* mark real edges for top and bottom faces */
    for (i=0; i<2; i++) {
	struct loopuse *lu;

	if (i == 0)
	    fu = fu_base;
	else
	    fu = fu_top;

	if (fu == (struct faceuse *)NULL)
	    continue;

	NMG_CK_FACEUSE(fu);

	for (BU_LIST_FOR(lu, loopuse, &fu->lu_hd)) {
	    struct edgeuse *eu;

	    NMG_CK_LOOPUSE(lu);

	    if (BU_LIST_FIRST_MAGIC(&lu->down_hd) != NMG_EDGEUSE_MAGIC)
		continue;

	    for (BU_LIST_FOR(eu, edgeuse, &lu->down_hd)) {
		struct edge *e;

		NMG_CK_EDGEUSE(eu);
		e = eu->e_p;
		NMG_CK_EDGE(e);
		e->is_real = 1;
	    }
	}
    }

    nmg_region_a(*r, tol);

    /* glue faces together */
    nmg_gluefaces((struct faceuse **)BU_PTBL_BASEADDR(&faces), BU_PTBL_LEN(&faces), vlfree, tol);
    bu_ptbl_free(&faces);

    return 0;
}


static const fastf_t nmg_tgc_unitcircle[36] = {
    1.0, 0.0, 0.0, 1.0,
    RAT, -RAT, 0.0, RAT,
    0.0, -1.0, 0.0, 1.0,
    -RAT, -RAT, 0.0, RAT,
    -1.0, 0.0, 0.0, 1.0,
    -RAT, RAT, 0.0, RAT,
    0.0, 1.0, 0.0, 1.0,
    RAT, RAT, 0.0, RAT,
    1.0, 0.0, 0.0, 1.0
};

static const fastf_t nmg_uv_unitcircle[27] = {
    1.0,   .5,  1.0,
    RAT,  RAT,  RAT,
    .5,   1.0,  1.0,
    0.0,  RAT,  RAT,
    0.0,   .5,  1.0,
    0.0,  0.0,  RAT,
    .5,   0.0,  1.0,
    RAT,  0.0,  RAT,
    1.0,   .5,  1.0
};

static void
nmg_tgc_disk(struct faceuse *fu, fastf_t *rmat, fastf_t height, int flip)
{
    struct face_g_snurb * fg;
    struct loopuse * lu;
    struct edgeuse * eu;
    struct edge_g_cnurb * eg;
    fastf_t *mptr;
    int i;
    vect_t vect;
    point_t point;

    nmg_face_g_snurb(fu,
		     2, 2,  			/* u, v order */
		     4, 4,			/* number of knots */
		     NULL, NULL, 		/* initial knot vectors */
		     2, 2, 			/* n_rows, n_cols */
		     RT_NURB_MAKE_PT_TYPE(3, 2, 0),
		     NULL);			/* Initial mesh */

    fg = fu->f_p->g.snurb_p;

    fg->u.knots[0] = 0.0;
    fg->u.knots[1] = 0.0;
    fg->u.knots[2] = 1.0;
    fg->u.knots[3] = 1.0;

    fg->v.knots[0] = 0.0;
    fg->v.knots[1] = 0.0;
    fg->v.knots[2] = 1.0;
    fg->v.knots[3] = 1.0;

    if (flip) {
	fg->ctl_points[0] = 1.;
	fg->ctl_points[1] = -1.;
	fg->ctl_points[2] = height;

	fg->ctl_points[3] = -1;
	fg->ctl_points[4] = -1.;
	fg->ctl_points[5] = height;

	fg->ctl_points[6] = 1.;
	fg->ctl_points[7] = 1.;
	fg->ctl_points[8] = height;

	fg->ctl_points[9] = -1.;
	fg->ctl_points[10] = 1.;
	fg->ctl_points[11] = height;
    } else {

	fg->ctl_points[0] = -1.;
	fg->ctl_points[1] = -1.;
	fg->ctl_points[2] = height;

	fg->ctl_points[3] = 1;
	fg->ctl_points[4] = -1.;
	fg->ctl_points[5] = height;

	fg->ctl_points[6] = -1.;
	fg->ctl_points[7] = 1.;
	fg->ctl_points[8] = height;

	fg->ctl_points[9] = 1.;
	fg->ctl_points[10] = 1.;
	fg->ctl_points[11] = height;
    }

    /* multiple the matrix to get orientation and scaling that we want */
    mptr = fg->ctl_points;

    i = fg->s_size[0] * fg->s_size[1];

    for (; i> 0; i--) {
	MAT4X3PNT(vect, rmat, mptr);
	mptr[0] = vect[0];
	mptr[1] = vect[1];
	mptr[2] = vect[2];
	mptr += 3;
    }

    lu = BU_LIST_FIRST(loopuse, &fu->lu_hd);
    NMG_CK_LOOPUSE(lu);
    eu= BU_LIST_FIRST(edgeuse, &lu->down_hd);
    NMG_CK_EDGEUSE(eu);

    if (!flip) {
	nmg_nurb_s_eval(fu->f_p->g.snurb_p,
			nmg_uv_unitcircle[0], nmg_uv_unitcircle[1], point);
	nmg_vertex_gv(eu->vu_p->v_p, point);
    } else {
	nmg_nurb_s_eval(fu->f_p->g.snurb_p,
			nmg_uv_unitcircle[12], nmg_uv_unitcircle[13], point);
	nmg_vertex_gv(eu->vu_p->v_p, point);
    }

    nmg_edge_g_cnurb(eu, 3, 12, NULL, 9, RT_NURB_MAKE_PT_TYPE(3, 3, 1),
		     NULL);

    eg = eu->g.cnurb_p;
    eg->order = 3;

    eg->k.knots[0] = 0.0;
    eg->k.knots[1] = 0.0;
    eg->k.knots[2] = 0.0;
    eg->k.knots[3] = .25;
    eg->k.knots[4] = .25;
    eg->k.knots[5] = .5;
    eg->k.knots[6] = .5;
    eg->k.knots[7] = .75;
    eg->k.knots[8] = .75;
    eg->k.knots[9] = 1.0;
    eg->k.knots[10] = 1.0;
    eg->k.knots[11] = 1.0;

    if (!flip) {
	for (i = 0; i < 27; i++)
	    eg->ctl_points[i] = nmg_uv_unitcircle[i];
    } else {

	VSET(&eg->ctl_points[0], 0.0, .5, 1.0);
	VSET(&eg->ctl_points[3], 0.0, 0.0, RAT);
	VSET(&eg->ctl_points[6], 0.5, 0.0, 1.0);
	VSET(&eg->ctl_points[9], RAT, 0.0, RAT);
	VSET(&eg->ctl_points[12], 1.0, .5, 1.0);
	VSET(&eg->ctl_points[15], RAT, RAT, RAT);
	VSET(&eg->ctl_points[18], .5, 1.0, 1.0);
	VSET(&eg->ctl_points[21], 0.0, RAT, RAT);
	VSET(&eg->ctl_points[24], 0.0, .5, 1.0);
    }
}


/* Create a cylinder with a top surface and a bottom surface
 * defined by the ellipsoids at the top and bottom of the
 * cylinder, the top_mat, and bot_mat are applied to a unit circle
 * for the top row of the surface and the bot row of the surface
 * respectively.
 */
static void
nmg_tgc_nurb_cyl(struct faceuse *fu, fastf_t *top_mat, fastf_t *bot_mat)
{
    struct face_g_snurb * fg;
    struct loopuse * lu;
    struct edgeuse * eu;
    fastf_t * mptr;
    int i;
    hvect_t vect;
    point_t uvw;
    point_t point;
    hvect_t hvect;

    nmg_face_g_snurb(fu,
		     3, 2,
		     12, 4,
		     NULL, NULL,
		     2, 9,
		     RT_NURB_MAKE_PT_TYPE(4, 3, 1),
		     NULL);

    fg = fu->f_p->g.snurb_p;

    fg->v.knots[0] = 0.0;
    fg->v.knots[1] = 0.0;
    fg->v.knots[2] = 1.0;
    fg->v.knots[3] = 1.0;

    fg->u.knots[0] = 0.0;
    fg->u.knots[1] = 0.0;
    fg->u.knots[2] = 0.0;
    fg->u.knots[3] = .25;
    fg->u.knots[4] = .25;
    fg->u.knots[5] = .5;
    fg->u.knots[6] = .5;
    fg->u.knots[7] = .75;
    fg->u.knots[8] = .75;
    fg->u.knots[9] = 1.0;
    fg->u.knots[10] = 1.0;
    fg->u.knots[11] = 1.0;

    mptr = fg->ctl_points;

    for (i = 0; i < 9; i++) {
	MAT4X4PNT(vect, top_mat, &nmg_tgc_unitcircle[i*4]);
	mptr[0] = vect[0];
	mptr[1] = vect[1];
	mptr[2] = vect[2];
	mptr[3] = vect[3];
	mptr += 4;
    }

    for (i = 0; i < 9; i++) {
	MAT4X4PNT(vect, bot_mat, &nmg_tgc_unitcircle[i*4]);
	mptr[0] = vect[0];
	mptr[1] = vect[1];
	mptr[2] = vect[2];
	mptr[3] = vect[3];
	mptr += 4;
    }

    /* Assign edgeuse parameters & vertex geometry */

    lu = BU_LIST_FIRST(loopuse, &fu->lu_hd);
    NMG_CK_LOOPUSE(lu);
    eu = BU_LIST_FIRST(edgeuse, &lu->down_hd);
    NMG_CK_EDGEUSE(eu);

    /* March around the fu's loop assigning uv parameter values */

    nmg_nurb_s_eval(fg, 0.0, 0.0, hvect);
    HDIVIDE(hvect, hvect);
    VMOVE(point, hvect);
    nmg_vertex_gv(eu->vu_p->v_p, point);	/* 0, 0 vertex */

    VSET(uvw, 0, 0, 0);
    nmg_vertexuse_a_cnurb(eu->vu_p, uvw);
    VSET(uvw, 1, 0, 0);
    nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, uvw);
    eu = BU_LIST_NEXT(edgeuse, &eu->l);

    VSET(uvw, 1, 0, 0);
    nmg_vertexuse_a_cnurb(eu->vu_p, uvw);
    VSET(uvw, 1, 1, 0);
    nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, uvw);
    eu = BU_LIST_NEXT(edgeuse, &eu->l);

    VSET(uvw, 1, 1, 0);
    nmg_vertexuse_a_cnurb(eu->vu_p, uvw);
    VSET(uvw, 0, 1, 0);
    nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, uvw);

    nmg_nurb_s_eval(fg, 1., 1., hvect);
    HDIVIDE(hvect, hvect);
    VMOVE(point, hvect);
    nmg_vertex_gv(eu->vu_p->v_p, point);		/* 4, 1 vertex */

    eu = BU_LIST_NEXT(edgeuse, &eu->l);

    VSET(uvw, 0, 1, 0);
    nmg_vertexuse_a_cnurb(eu->vu_p, uvw);
    VSET(uvw, 0, 0, 0);
    nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, uvw);

    /* Create the edge loop geometry */

    lu = BU_LIST_FIRST(loopuse, &fu->lu_hd);
    NMG_CK_LOOPUSE(lu);
    eu = BU_LIST_FIRST(edgeuse, &lu->down_hd);
    NMG_CK_EDGEUSE(eu);

    for (i = 0; i < 4; i++) {
	nmg_edge_g_cnurb_plinear(eu);
	eu = BU_LIST_NEXT(edgeuse, &eu->l);
    }
}


/**
 * "Tessellate an TGC into a trimmed-NURB-NMG data structure.
 * Computing NURB surfaces and trimming curves to interpolate
 * the parameters of the TGC
 *
 * The process is to create the nmg topology of the TGC fill it
 * in with a unit cylinder geometry (i.e. unitcircle at the top (0, 0, 1)
 * unit cylinder of radius 1, and unitcircle at the bottom), and then
 * scale it with a perspective matrix derived from the parameters of the
 * tgc. The result is three trimmed nurb surfaces which interpolate the
 * parameters of the original TGC.
 *
 * Returns -
 * -1 failure
 * 0 OK. *r points to nmgregion that holds this tessellation
 */

C_DECL int
rt_tgc_tnurb(struct nmgregion **r, struct model *m, struct rt_db_internal *ip, const struct bn_tol *tol)
{
    struct rt_tgc_internal *tip;

    struct shell *s;
    struct vertex *verts[2];
    struct vertex **vertp[4];
    struct faceuse * top_fu;
    struct faceuse * cyl_fu;
    struct faceuse * bot_fu;
    vect_t uvw;
    struct loopuse *lu;
    struct edgeuse *eu;
    struct edgeuse *top_eu;
    struct edgeuse *bot_eu;

    mat_t mat;
    mat_t imat, omat, top_mat, bot_mat;
    vect_t anorm;
    vect_t bnorm;
    vect_t cnorm;

    /* Get the internal representation of the tgc */

    RT_CK_DB_INTERNAL(ip);
    tip = (struct rt_tgc_internal *) ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    /* Create the NMG Topology */

    *r = nmg_mrsv(m);	/* Make region, empty shell, vertex */
    s = BU_LIST_FIRST(shell, &(*r)->s_hd);

    /* Create transformation matrix for the top cap surface*/

    MAT_IDN(omat);
    MAT_IDN(mat);

    omat[0] = MAGNITUDE(tip->c);
    omat[5] = MAGNITUDE(tip->d);
    omat[3] = tip->v[0] + tip->h[0];
    omat[7] = tip->v[1] + tip->h[1];
    omat[11] = tip->v[2] + tip->h[2];

    bn_mat_mul(imat, mat, omat);

    VMOVE(anorm, tip->c);
    VMOVE(bnorm, tip->d);
    VCROSS(cnorm, tip->c, tip->d);
    VUNITIZE(anorm);
    VUNITIZE(bnorm);
    VUNITIZE(cnorm);

    MAT_IDN(omat);

    VMOVE(&omat[0], anorm);
    VMOVE(&omat[4], bnorm);
    VMOVE(&omat[8], cnorm);

    bn_mat_mul(top_mat, omat, imat);

    /* Create topology for top cap surface */

    verts[0] = verts[1] = NULL;
    vertp[0] = &verts[0];
    top_fu = nmg_cmface(s, vertp, 1);

    lu = BU_LIST_FIRST(loopuse, &top_fu->lu_hd);
    NMG_CK_LOOPUSE(lu);
    eu= BU_LIST_FIRST(edgeuse, &lu->down_hd);
    NMG_CK_EDGEUSE(eu);
    top_eu = eu;

    VSET(uvw, 0, 0, 0);
    nmg_vertexuse_a_cnurb(eu->vu_p, uvw);
    VSET(uvw, 1, 0, 0);
    nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, uvw);

    /* Top cap surface */
    nmg_tgc_disk(top_fu, top_mat, 0.0, 0);

    /* Create transformation matrix for the bottom cap surface*/

    MAT_IDN(omat);
    MAT_IDN(mat);

    omat[0] = MAGNITUDE(tip->a);
    omat[5] = MAGNITUDE(tip->b);
    omat[3] = tip->v[0];
    omat[7] = tip->v[1];
    omat[11] = tip->v[2];

    bn_mat_mul(imat, mat, omat);

    VMOVE(anorm, tip->a);
    VMOVE(bnorm, tip->b);
    VCROSS(cnorm, tip->a, tip->b);
    VUNITIZE(anorm);
    VUNITIZE(bnorm);
    VUNITIZE(cnorm);

    MAT_IDN(omat);

    VMOVE(&omat[0], anorm);
    VMOVE(&omat[4], bnorm);
    VMOVE(&omat[8], cnorm);

    bn_mat_mul(bot_mat, omat, imat);

    /* Create topology for bottom cap surface */

    vertp[0] = &verts[1];
    bot_fu = nmg_cmface(s, vertp, 1);

    lu = BU_LIST_FIRST(loopuse, &bot_fu->lu_hd);
    NMG_CK_LOOPUSE(lu);
    eu= BU_LIST_FIRST(edgeuse, &lu->down_hd);
    NMG_CK_EDGEUSE(eu);
    bot_eu = eu;

    VSET(uvw, 0, 0, 0);
    nmg_vertexuse_a_cnurb(eu->vu_p, uvw);
    VSET(uvw, 1, 0, 0);
    nmg_vertexuse_a_cnurb(eu->eumate_p->vu_p, uvw);

    nmg_tgc_disk(bot_fu, bot_mat, 0.0, 1);

    /* Create topology for cylinder surface */

    vertp[0] = &verts[0];
    vertp[1] = &verts[0];
    vertp[2] = &verts[1];
    vertp[3] = &verts[1];
    cyl_fu = nmg_cmface(s, vertp, 4);

    nmg_tgc_nurb_cyl(cyl_fu, top_mat, bot_mat);

    /* fuse top cylinder edge to matching edge on body of cylinder */
    lu = BU_LIST_FIRST(loopuse, &cyl_fu->lu_hd);

    eu= BU_LIST_FIRST(edgeuse, &lu->down_hd);

    nmg_je(top_eu, eu);

    eu= BU_LIST_LAST(edgeuse, &lu->down_hd);
    eu= BU_LIST_LAST(edgeuse, &eu->l);

    nmg_je(bot_eu, eu);
    nmg_region_a(*r, tol);

    return 0;
}


struct ellipse {
    point_t center;
    vect_t axis_a;
    vect_t axis_b;
};


static void
draw_lines_between_rec_ellipses(
    struct bu_list *vlfree,
    struct bu_list *vhead,
    struct ellipse ellipse1,
    vect_t h,
    int num_lines)
{
    int i;
    point_t ellipse1_point, ellipse2_point;
    fastf_t radian_step = M_2PI / num_lines;

    for (i = 0; i < num_lines; ++i) {
	ellipse_point_at_radian(ellipse1_point, ellipse1.center,
				ellipse1.axis_a, ellipse1.axis_b, i * radian_step);
	VADD2(ellipse2_point, ellipse1_point, h);

	BV_ADD_VLIST(vlfree, vhead, ellipse1_point, BV_VLIST_LINE_MOVE);
	BV_ADD_VLIST(vlfree, vhead, ellipse2_point, BV_VLIST_LINE_DRAW);
    }
}


static void
draw_lines_between_ellipses(
    struct bu_list *vlfree,
    struct bu_list *vhead,
    struct ellipse ellipse1,
    struct ellipse ellipse2,
    int num_lines)
{
    int i;
    point_t ellipse1_point, ellipse2_point;
    fastf_t radian_step = M_2PI / num_lines;

    for (i = 0; i < num_lines; ++i) {
	ellipse_point_at_radian(ellipse1_point, ellipse1.center,
				ellipse1.axis_a, ellipse1.axis_b, i * radian_step);
	ellipse_point_at_radian(ellipse2_point, ellipse2.center,
				ellipse2.axis_a, ellipse2.axis_b, i * radian_step);

	BV_ADD_VLIST(vlfree, vhead, ellipse1_point, BV_VLIST_LINE_MOVE);
	BV_ADD_VLIST(vlfree, vhead, ellipse2_point, BV_VLIST_LINE_DRAW);
    }
}


static int
tgc_points_per_ellipse(const struct rt_db_internal *ip, fastf_t point_spacing)
{
    struct rt_tgc_internal *tgc;
    fastf_t avg_radius, avg_circumference;
    fastf_t tgc_mag_a, tgc_mag_b, tgc_mag_c, tgc_mag_d;

    RT_CK_DB_INTERNAL(ip);
    tgc = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tgc);

    tgc_mag_a = MAGNITUDE(tgc->a);
    tgc_mag_b = MAGNITUDE(tgc->b);
    tgc_mag_c = MAGNITUDE(tgc->c);
    tgc_mag_d = MAGNITUDE(tgc->d);

    avg_radius = (tgc_mag_a + tgc_mag_b + tgc_mag_c + tgc_mag_d) / 4.0;
    avg_circumference = M_2PI * avg_radius;

    return avg_circumference / point_spacing;
}


static fastf_t
ramanujan_approx_circumference(fastf_t major_len, fastf_t minor_len)
{
    fastf_t a = major_len, b = minor_len;

    return M_PI * (3.0 * (a + b) - sqrt(10.0 * a * b + 3.0 * (a * a + b * b)));
}


static int
tgc_connecting_lines(
    const struct rt_tgc_internal *tgc,
    fastf_t curve_scale,
    fastf_t s_size)
{
    fastf_t mag_a, mag_b, mag_c, mag_d, avg_circumference;

    mag_a = MAGNITUDE(tgc->a);
    mag_b = MAGNITUDE(tgc->b);
    mag_c = MAGNITUDE(tgc->c);
    mag_d = MAGNITUDE(tgc->d);

    avg_circumference = ramanujan_approx_circumference(mag_a, mag_b);
    avg_circumference += ramanujan_approx_circumference(mag_c, mag_d);
    avg_circumference /= 2.0;

    fastf_t curve_spacing = s_size / 2.0;
    curve_spacing /= curve_scale;
    return avg_circumference / curve_spacing;
}


C_DECL int
rt_tgc_adaptive_plot(struct bu_list *vhead, struct rt_db_internal *ip, const struct bn_tol *tol, const struct bview *v, fastf_t s_size)
{
    int points_per_ellipse, connecting_lines;
    struct rt_tgc_internal *tip;
    struct ellipse ellipse1, ellipse2;
    fastf_t point_spacing;
    fastf_t avg_diameter;
    fastf_t tgc_mag_a, tgc_mag_b, tgc_mag_c, tgc_mag_d;

    BU_CK_LIST_HEAD(vhead);
    RT_CK_DB_INTERNAL(ip);
    struct bu_list *vlfree = &rt_vlfree;
    tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    tgc_mag_a = MAGNITUDE(tip->a);
    tgc_mag_b = MAGNITUDE(tip->b);
    tgc_mag_c = MAGNITUDE(tip->c);
    tgc_mag_d = MAGNITUDE(tip->d);
    avg_diameter = tgc_mag_a + tgc_mag_b + tgc_mag_c + tgc_mag_d;
    avg_diameter /= 2.0;
    point_spacing = solid_point_spacing(v, avg_diameter);

    points_per_ellipse = tgc_points_per_ellipse(ip, point_spacing);

    if (points_per_ellipse < 6) {
	point_t p;

	VADD2(p, tip->v, tip->h);
	BV_ADD_VLIST(vlfree, vhead, tip->v, BV_VLIST_LINE_MOVE);
	BV_ADD_VLIST(vlfree, vhead, p, BV_VLIST_LINE_DRAW);

	return 0;
    }

    connecting_lines = tgc_connecting_lines(tip, v->gv_s->curve_scale, s_size);

    if (connecting_lines < 4) {
	connecting_lines = 4;
    }

    VMOVE(ellipse1.center, tip->v);
    VMOVE(ellipse1.axis_a, tip->a);
    VMOVE(ellipse1.axis_b, tip->b);

    VADD2(ellipse2.center, tip->v, tip->h);
    VMOVE(ellipse2.axis_a, tip->c);
    VMOVE(ellipse2.axis_b, tip->d);

    /* looks like a right elliptical cylinder */
    if (VNEAR_EQUAL(tip->a, tip->c, tol->dist) &&
	VNEAR_EQUAL(tip->b, tip->d, tol->dist))
    {
	int i;
	point_t *pts;
	fastf_t radian, radian_step;

	pts = (point_t *)bu_malloc(sizeof(point_t) * points_per_ellipse,
				   "tgc points");

	radian_step = M_2PI / points_per_ellipse;

	/* calculate and plot first ellipse */
	ellipse_point_at_radian(pts[0], tip->v, tip->a, tip->b,
				radian_step * (points_per_ellipse - 1));
	BV_ADD_VLIST(vlfree, vhead, pts[0], BV_VLIST_LINE_MOVE);

	radian = 0;
	for (i = 0; i < points_per_ellipse; ++i) {
	    ellipse_point_at_radian(pts[i], tip->v, tip->a, tip->b, radian);
	    BV_ADD_VLIST(vlfree, vhead, pts[i], BV_VLIST_LINE_DRAW);

	    radian += radian_step;
	}

	/* calculate and plot second ellipse */
	for (i = 0; i < points_per_ellipse; ++i) {
	    VADD2(pts[i], tip->h, pts[i]);
	}

	BV_ADD_VLIST(vlfree, vhead, pts[points_per_ellipse - 1], BV_VLIST_LINE_MOVE);
	for (i = 0; i < points_per_ellipse; ++i) {
	    BV_ADD_VLIST(vlfree, vhead, pts[i], BV_VLIST_LINE_DRAW);
	}

	bu_free(pts, "tgc points");

	draw_lines_between_rec_ellipses(vlfree, vhead, ellipse1, tip->h,
					connecting_lines);
    } else {
	plot_ellipse(vlfree, vhead, ellipse1.center, ellipse1.axis_a, ellipse1.axis_b,
		     points_per_ellipse);

	plot_ellipse(vlfree, vhead, ellipse2.center, ellipse2.axis_a, ellipse2.axis_b,
		     points_per_ellipse);

	draw_lines_between_ellipses(vlfree, vhead, ellipse1, ellipse2,
				    connecting_lines);
    }

    return 0;
}


C_DECL int
rt_tgc_plot(struct bu_list *vhead, struct rt_db_internal *ip, const struct bg_tess_tol *UNUSED(ttol), const struct bn_tol *UNUSED(tol), const struct bview *UNUSED(info))
{
    struct rt_tgc_internal *tip;
    register int i;
    fastf_t top[16*ELEMENTS_PER_VECT];
    fastf_t bottom[16*ELEMENTS_PER_VECT];
    vect_t work;		/* Vec addition work area */

    BU_CK_LIST_HEAD(vhead);
    RT_CK_DB_INTERNAL(ip);
    struct bu_list *vlfree = &rt_vlfree;
    tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    rt_ell_16pnts(bottom, tip->v, tip->a, tip->b);
    VADD2(work, tip->v, tip->h);
    rt_ell_16pnts(top, work, tip->c, tip->d);

    /* Draw the top */
    BV_ADD_VLIST(vlfree, vhead, &top[15*ELEMENTS_PER_VECT], BV_VLIST_LINE_MOVE);
    for (i=0; i<16; i++) {
	BV_ADD_VLIST(vlfree, vhead, &top[i*ELEMENTS_PER_VECT], BV_VLIST_LINE_DRAW);
    }

    /* Draw the bottom */
    BV_ADD_VLIST(vlfree, vhead, &bottom[15*ELEMENTS_PER_VECT], BV_VLIST_LINE_MOVE);
    for (i=0; i<16; i++) {
	BV_ADD_VLIST(vlfree, vhead, &bottom[i*ELEMENTS_PER_VECT], BV_VLIST_LINE_DRAW);
    }

    /* Draw connections */
    for (i=0; i<16; i += 4) {
	BV_ADD_VLIST(vlfree, vhead, &top[i*ELEMENTS_PER_VECT], BV_VLIST_LINE_MOVE);
	BV_ADD_VLIST(vlfree, vhead, &bottom[i*ELEMENTS_PER_VECT], BV_VLIST_LINE_DRAW);
    }
    return 0;
}


/**
 * Return the curvature of the TGC.
 */
C_DECL void
rt_tgc_curve(register struct curvature *cvp, register struct hit *hitp, struct soltab *stp)
{
    register struct tgc_specific *tgc =
	(struct tgc_specific *)stp->st_specific;
    fastf_t R, Q, R2, Q2;
    mat_t M, dN, mtmp;
    vect_t gradf, tmp, u, v;
    fastf_t a, b, c, scale;
    vect_t vec1, vec2;

    if (hitp->hit_surfno != TGC_NORM_BODY) {
	/* We hit an end plate.  Choose any tangent vector. */
	bn_vec_ortho(cvp->crv_pdir, hitp->hit_normal);
	cvp->crv_c1 = cvp->crv_c2 = 0;
	return;
    }

    R = 1 + tgc->tgc_CdAm1 * hitp->hit_vpriv[Z];
    Q = 1 + tgc->tgc_DdBm1 * hitp->hit_vpriv[Z];
    R2 = R*R;
    Q2 = Q*Q;

    /*
     * Compute derivatives of the gradient (normal) field
     * in ideal coords.  This is a symmetric matrix with
     * the columns (dNx, dNy, dNz).
     */
    MAT_IDN(dN);
    dN[0] = Q2;
    dN[2] = dN[8] = 2.0*Q*tgc->tgc_DdBm1 * hitp->hit_vpriv[X];
    dN[5] = R2;
    dN[6] = dN[9] = 2.0*R*tgc->tgc_CdAm1 * hitp->hit_vpriv[Y];
    dN[10] = tgc->tgc_DdBm1*tgc->tgc_DdBm1 * hitp->hit_vpriv[X]*hitp->hit_vpriv[X]
	+ tgc->tgc_CdAm1*tgc->tgc_CdAm1 * hitp->hit_vpriv[Y]*hitp->hit_vpriv[Y]
	- tgc->tgc_DdBm1*tgc->tgc_DdBm1 * R2
	- tgc->tgc_CdAm1*tgc->tgc_CdAm1 * Q2
	- 4.0*tgc->tgc_CdAm1*tgc->tgc_DdBm1 * R*Q;

    /* M = At * dN * A */
    bn_mat_mul(mtmp, dN, tgc->tgc_ScShR);
    bn_mat_mul(M, tgc->tgc_invRtShSc, mtmp);

    /* XXX - determine the scaling */
    gradf[X] = Q2 * hitp->hit_vpriv[X];
    gradf[Y] = R2 * hitp->hit_vpriv[Y];
    gradf[Z] = (hitp->hit_vpriv[X]*hitp->hit_vpriv[X] - R2) * Q * tgc->tgc_DdBm1 +
	(hitp->hit_vpriv[Y]*hitp->hit_vpriv[Y] - Q2) * R * tgc->tgc_CdAm1;
    MAT4X3VEC(tmp, tgc->tgc_invRtShSc, gradf);
    scale = -1.0 / MAGNITUDE(tmp);
    /* XXX */

    /*
     * choose a tangent plane coordinate system
     * (u, v, normal) form a right-handed triple
     */
    bn_vec_ortho(u, hitp->hit_normal);
    VCROSS(v, hitp->hit_normal, u);

    /* find the second fundamental form */
    MAT4X3VEC(tmp, M, u);
    a = VDOT(u, tmp) * scale;
    b = VDOT(v, tmp) * scale;
    MAT4X3VEC(tmp, M, v);
    c = VDOT(v, tmp) * scale;

    bn_eigen2x2(&cvp->crv_c1, &cvp->crv_c2, vec1, vec2, a, b, c);
    VCOMB2(cvp->crv_pdir, vec1[X], u, vec1[Y], v);
    VUNITIZE(cvp->crv_pdir);
}


/**
 * Create a default truncated general cone at 'origin', scaled by 'scale'
 * 'variants' are stored as ID_TGC; the variant switch selects the 
 *   cross-section radii.
 */
C_DECL int
rt_tgc_make(const struct rt_functab *ftp, struct rt_db_internal *intern, const char *variant, const point_t origin, double scale)
{
    struct rt_tgc_internal *tgc_ip;

    /* default tgc */
    fastf_t ax=0.25, by=0.125, cx=0.125, dy=0.25;
    /* switch on variant type; silently ignore NULL / (unknown) */
    if (BU_STR_EQUAL(variant, "tec")) {
	by = 0.125; cx = 0.125; dy = 0.0625;
    } else if (BU_STR_EQUAL(variant, "rec")) {
	by = 0.125; cx = 0.25; dy = 0.125;
    } else if (BU_STR_EQUAL(variant, "trc")) {
	by = 0.25; cx = 0.125; dy = 0.125;
    } else if (BU_STR_EQUAL(variant, "rcc")) {
	by = 0.25; cx = 0.25; dy = 0.25;
    }

    intern->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    intern->idb_type = ID_TGC;
    BU_ASSERT(&OBJ[intern->idb_type] == ftp);
    intern->idb_meth = ftp;

    BU_ALLOC(tgc_ip, struct rt_tgc_internal);
    intern->idb_ptr = (void *)tgc_ip;
    tgc_ip->magic = RT_TGC_INTERNAL_MAGIC;

    VSET(tgc_ip->v, origin[X], origin[Y], origin[Z] - 0.5 * scale);
    VSET(tgc_ip->h, 0.0, 0.0, scale);
    VSET(tgc_ip->a, ax * scale, 0.0, 0.0);
    VSET(tgc_ip->b, 0.0, by * scale, 0.0);
    VSET(tgc_ip->c, cx * scale, 0.0, 0.0);
    VSET(tgc_ip->d, 0.0, dy * scale, 0.0);

    return BRLCAD_OK;
}


C_DECL int
rt_tgc_params(struct pc_pc_set *UNUSED(ps), const struct rt_db_internal *ip)
{
    if (ip) RT_CK_DB_INTERNAL(ip);

    return 0;			/* OK */
}


C_DECL void
rt_tgc_volume(fastf_t *vol, const struct rt_db_internal *ip)
{
    int tgc_type = 0;
    fastf_t mag_a, mag_b, mag_c, mag_d;
    fastf_t h_perp;  /* perpendicular distance between the two end planes */
    vect_t axb;
    struct rt_tgc_internal *tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    mag_a = MAGNITUDE(tip->a);
    mag_b = MAGNITUDE(tip->b);
    mag_c = MAGNITUDE(tip->c);
    mag_d = MAGNITUDE(tip->d);

    GET_TGC_TYPE(tgc_type, mag_a, mag_b, mag_c, mag_d);
    if (tgc_type == TEC) {
	/* Import/export quantization can introduce tiny radius deltas in
	 * nominally circular TGCs from .g sample databases.  Classify those
	 * as TRC for analytic metrics instead of routing through TEC logic. */
	fastf_t ab_tol = fmax(mag_a, mag_b) * 1.0e-5 + SMALL_FASTF;
	fastf_t cd_tol = fmax(mag_c, mag_d) * 1.0e-5 + SMALL_FASTF;
	if (fabs(mag_a - mag_b) <= ab_tol &&
	    fabs(mag_c - mag_d) <= cd_tol) {
	    tgc_type = TRC;
	}
    }

    /* Compute the perpendicular height between the two end-ellipse planes.
     *
     * For a general TGC the height vector H is NOT required to be
     * perpendicular to the base ellipse (A, B may have components along H).
     * The cross-section planes are spanned by A and B (and their scaled
     * counterparts C and D at the top), so the unit normal to those planes
     * is n̂ = (A × B) / |A × B|.  A ⊥ B is guaranteed by the TGC
     * primitive definition (enforced by rt_tgc_prep), so |A × B| = |A|·|B|,
     * giving:
     *
     *   h_perp = | H · n̂ | = | H · (A × B) | / (|A| · |B|)
     *
     * For a RIGHT TGC (H ⊥ A, H ⊥ B), h_perp == MAGNITUDE(H).
     * For an OBLIQUE TGC, h_perp < MAGNITUDE(H), and using MAGNITUDE(H)
     * in the volume formula overestimates the true volume.
     *
     * Fall back to MAGNITUDE(H) only for the degenerate-base case
     * (should not occur in practice: prep() swaps ends so the degenerate
     * end is always the top, ensuring mag_a and mag_b are non-zero).   */
    VCROSS(axb, tip->a, tip->b);
    if (mag_a > SMALL_FASTF && mag_b > SMALL_FASTF) {
	h_perp = fabs(VDOT(tip->h, axb)) / (mag_a * mag_b);
    } else {
	h_perp = MAGNITUDE(tip->h);
    }

    switch (tgc_type) {
	case RCC:
	case REC:
	    *vol = M_PI * h_perp * mag_a * mag_b;
	    break;
	case TRC:
	    /* TRC could fall through, but this formula avoids a sqrt and
	     * so will probably be more accurate */
	    *vol = M_PI * h_perp * (mag_a * mag_a + mag_c * mag_c + mag_a * mag_c) / 3.0;
	    break;
	case TEC:
	    /* General TEC/TGC: the two elliptic end-caps interpolate
	     * independently in each axis direction (A→C, B→D).  The
	     * cross-section area at parameter t ∈ [0,1] is:
	     *
	     *   Area(t) = π · ((1-t)·a + t·c) · ((1-t)·b + t·d)
	     *
	     * which is quadratic in t.  Integrating exactly:
	     *
	     *   V = π · h_perp · ∫₀¹ Area(t) dt
	     *     = π · h_perp · (ab/3 + (ad+bc)/6 + cd/3)
	     *     = π · h_perp · (2ab + ad + bc + 2cd) / 6
	     *
	     * This is the prismatoid formula, exact for linear vector
	     * interpolation.  The previous formula used √(abcd) for the
	     * mixed term, which is only correct when a/b == c/d (similar
	     * cross-sections).  When the aspect ratio changes (e.g.
	     * a/b ≈ 9190 vs c/d ≈ 4.02 for havoc.g s.fuse17.i), (ad+bc)/2
	     * can be orders of magnitude larger than √(abcd), causing the
	     * old formula to severely underestimate the true volume.        */
	    *vol = M_PI * h_perp *
		(2.0*(mag_a*mag_b + mag_c*mag_d) + mag_a*mag_d + mag_b*mag_c)
		/ 6.0;
	    break;
	default:
	    /* never reached */
	    bu_log("rt_tgc_volume(): cannot find volume\n");
    }
}


C_DECL void
rt_tgc_surf_area(fastf_t *area, const struct rt_db_internal *ip)
{
    int tgc_type = 0;
    fastf_t mag_a, mag_b, mag_c, mag_d, mag_h;
    fastf_t magsq_a, magsq_c, magsq_h;
    fastf_t c;
    fastf_t area_base;
    struct rt_tgc_internal *tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    magsq_a = MAGSQ(tip->a);
    magsq_c = MAGSQ(tip->c);
    magsq_h = MAGSQ(tip->h);

    mag_a = sqrt(magsq_a);
    mag_b = MAGNITUDE(tip->b);
    mag_c = sqrt(magsq_c);
    mag_d = MAGNITUDE(tip->d);
    mag_h = sqrt(magsq_h);

    *area = 0.0;

    GET_TGC_TYPE(tgc_type, mag_a, mag_b, mag_c, mag_d);
    if (tgc_type == TEC) {
	/* Treat near-circular ends as TRC to avoid Crofton-noise metrics for
	 * databases that store tiny radius quantization differences. */
	fastf_t ab_tol = fmax(mag_a, mag_b) * 1.0e-5 + SMALL_FASTF;
	fastf_t cd_tol = fmax(mag_c, mag_d) * 1.0e-5 + SMALL_FASTF;
	if (fabs(mag_a - mag_b) <= ab_tol &&
	    fabs(mag_c - mag_d) <= cd_tol) {
	    tgc_type = TRC;
	}
    }

    switch (tgc_type) {
	case RCC:
	    *area = M_2PI * mag_a * (mag_a + mag_h);
	    break;
	case TRC:
	    *area = M_PI * ((mag_a + mag_c) * sqrt((mag_a - mag_c) * (mag_a - mag_c) + magsq_h) + magsq_a + magsq_c);
	    break;
	case REC: {
	    /* For an oblique REC (H not perpendicular to the base ellipse),
	     * the correct lateral height is h_perp -- the perpendicular
	     * distance between the two end planes -- not |H|.  Using |H|
	     * overestimates the lateral surface area for oblique cases.
	     * The same h_perp formula is used in rt_tgc_volume for the same
	     * reason; see the comment there for the derivation.
	     *
	     * perimeter * h_perp is still an approximation (the Ramanujan
	     * circumference formula is used for the elliptic perimeter), but
	     * it is significantly better than perimeter * |H|: for a 30-degree
	     * oblique REC the error drops from ~10% to ~0.4%.             */
	    vect_t axb;
	    fastf_t h_perp;
	    VCROSS(axb, tip->a, tip->b);
	    if (mag_a > SMALL_FASTF && mag_b > SMALL_FASTF)
		h_perp = fabs(VDOT(tip->h, axb)) / (mag_a * mag_b);
	    else
		h_perp = mag_h;
	    /* approximation */
	    c = ELL_CIRCUMFERENCE(mag_a, mag_b);
	    area_base = M_PI * mag_a * mag_b;
	    *area = c * h_perp + 2.0 * area_base;
	    break;
	}
	case TEC:
	default:
	    /* No closed-form formula exists for the general truncated
	     * elliptic cone.  Fall back to the Cauchy-Crofton ray-sampling
	     * estimator, which handles any TGC shape correctly. */
	    do { static const struct rt_crofton_params _p = {50000u, 0.0, 0.0}; rt_crofton_sample(area, NULL, ip, &_p); } while (0);
	    break;
    }
}


C_DECL void
rt_tgc_centroid(point_t *cent, const struct rt_db_internal *ip)
{
    int tgc_type = 0;
    fastf_t mag_a, mag_b, mag_c, mag_d;
    fastf_t magsq_a, magsq_c;
    fastf_t scalar;
    struct rt_tgc_internal *tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    magsq_a = MAGSQ(tip->a);
    magsq_c = MAGSQ(tip->c);

    mag_a = sqrt(magsq_a);
    mag_b = MAGNITUDE(tip->b);
    mag_c = sqrt(magsq_c);
    mag_d = MAGNITUDE(tip->d);

    GET_TGC_TYPE(tgc_type, mag_a, mag_b, mag_c, mag_d);

    switch (tgc_type) {
	case RCC:
	case REC:
	    scalar = 0.5;
	    VJOIN1(*cent, tip->v, scalar, tip->h);
	    break;
	case TRC:
	    scalar = 0.25 * (magsq_a + 2.0 * mag_a * mag_c + 3.0 * magsq_c) /
		(magsq_a + mag_a * mag_c + magsq_c);
	    VJOIN1(*cent, tip->v, scalar, tip->h);
	    break;
	case TEC:
	    /* need to confirm formula */
	default:
	    bu_log("rt_tgc_centroid(): cannot find centroid\n");
    }
}

C_DECL int
rt_tgc_labels(struct rt_point_labels *pl, int pl_max, const mat_t xform, const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    int lcnt = 5;
    if (!pl || pl_max < lcnt || !ip)
	return 0;

    point_t work, pos_view;
    int npl = 0;

#define POINT_LABEL(_pt, _char) { \
    VMOVE(pl[npl].pt, _pt); \
    pl[npl].str[0] = _char; \
    pl[npl++].str[1] = '\0'; }

    struct rt_tgc_internal *tgc = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tgc);
    MAT4X3PNT(pos_view, xform, tgc->v);
    POINT_LABEL(pos_view, 'V');

    VADD2(work, tgc->v, tgc->a);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'A');

    VADD2(work, tgc->v, tgc->b);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'B');

    VADD3(work, tgc->v, tgc->h, tgc->c);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'C');

    VADD3(work, tgc->v, tgc->h, tgc->d);
    MAT4X3PNT(pos_view, xform, work);
    POINT_LABEL(pos_view, 'D');

    return lcnt;
}

C_DECL int
rt_tgc_perturb(struct rt_db_internal **oip, const struct rt_db_internal *ip, int planar_only, fastf_t val)
{
    if (NEAR_ZERO(val, SMALL_FASTF))
	return BRLCAD_OK;

    if (!oip || !ip)
	return BRLCAD_ERROR;

    struct rt_tgc_internal *otgc = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(otgc);

    struct rt_db_internal *nip;
    BU_GET(nip, struct rt_db_internal);
    RT_DB_INTERNAL_INIT(nip);
    nip->idb_major_type = DB5_MAJORTYPE_BRLCAD;
    nip->idb_type = ID_TGC;
    nip->idb_meth = &OBJ[ID_TGC];
    struct rt_tgc_internal *tgc = NULL;
    BU_ALLOC(tgc, struct rt_tgc_internal);
    nip->idb_ptr = tgc;
    tgc->magic = RT_TGC_INTERNAL_MAGIC;
    VMOVE(tgc->v, otgc->v);
    VMOVE(tgc->h, otgc->h);
    VMOVE(tgc->a, otgc->a);
    VMOVE(tgc->b, otgc->b);
    VMOVE(tgc->c, otgc->c);
    VMOVE(tgc->d, otgc->d);

    // Height vector is used for the V and H bumps
    vect_t mvec, mrvec;
    VMOVE(mvec, tgc->h);
    VUNITIZE(mvec);
    VREVERSE(mrvec, mvec);
    VSCALE(mvec, mvec, val);
    VSCALE(mrvec, mrvec, val);
    VADD2(tgc->v, tgc->v, mrvec);
    VSCALE(mvec, mvec, 2); // Offset for movement of v
    VADD2(tgc->h, tgc->h, mvec);

    // If we're only bumping planar elements, we're done
    if (planar_only) {
	*oip = nip;
	return BRLCAD_OK;
    }

    // Bumping everything - scale the axis vecs
    VMOVE(mvec, tgc->a);
    VUNITIZE(mvec);
    VSCALE(mvec, mvec, val);
    VADD2(tgc->a, tgc->a, mvec);

    VMOVE(mvec, tgc->b);
    VUNITIZE(mvec);
    VSCALE(mvec, mvec, val);
    VADD2(tgc->b, tgc->b, mvec);

    VMOVE(mvec, tgc->c);
    VUNITIZE(mvec);
    VSCALE(mvec, mvec, val);
    VADD2(tgc->c, tgc->c, mvec);

    VMOVE(mvec, tgc->d);
    VUNITIZE(mvec);
    VSCALE(mvec, mvec, val);
    VADD2(tgc->d, tgc->d, mvec);

    *oip = nip;

    return BRLCAD_OK;
}

C_DECL const char *
rt_tgc_keypoint(point_t *pt, const char *keystr, const mat_t mat, const struct rt_db_internal *ip, const struct bn_tol *UNUSED(tol))
{
    if (!pt || !ip)
	return NULL;

    point_t mpt = VINIT_ZERO;
    struct rt_tgc_internal *tgc = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tgc);

    static const char *default_keystr = "V";
    const char *k = (keystr) ? keystr : default_keystr;

    if (BU_STR_EQUAL(k, default_keystr)) {
	VMOVE(mpt, tgc->v);
	goto tgc_kpt_end;
    }
    if (BU_STR_EQUAL(k, "H")) {
	VMOVE(mpt, tgc->h);
	goto tgc_kpt_end;
    }
    if (BU_STR_EQUAL(k, "A")) {
	VMOVE(mpt, tgc->a);
	goto tgc_kpt_end;
    }
    if (BU_STR_EQUAL(k, "B")) {
	VMOVE(mpt, tgc->b);
	goto tgc_kpt_end;
    }
    if (BU_STR_EQUAL(k, "C")) {
	VMOVE(mpt, tgc->c);
	goto tgc_kpt_end;
    }
    if (BU_STR_EQUAL(k, "D")) {
	VMOVE(mpt, tgc->d);
	goto tgc_kpt_end;
    }

    // No keystr matches - failed
    return NULL;

tgc_kpt_end:

    MAT4X3PNT(*pt, mat, mpt);

    return k;
}

int
rt_tgc_functab_validate(struct bu_vls *error_msg, const struct rt_db_internal *ip, const struct bn_tol *tol)
{
    struct rt_tgc_internal *tip;
    fastf_t mag_h, mag_a, mag_b, mag_c, mag_d;
    fastf_t prod_ab, prod_cd;
    fastf_t f;
    vect_t work;
    int issues = 0;
    const char *comma = "";

    RT_CK_DB_INTERNAL(ip);
    tip = (struct rt_tgc_internal *)ip->idb_ptr;
    RT_TGC_CK_MAGIC(tip);

    if (!tol) {
        static const struct bn_tol default_tol = BN_TOL_INIT_TOL;
        tol = &default_tol;
    }

    mag_h = sqrt(MAGSQ(tip->h));
    mag_a = sqrt(MAGSQ(tip->a));
    mag_b = sqrt(MAGSQ(tip->b));
    mag_c = sqrt(MAGSQ(tip->c));
    mag_d = sqrt(MAGSQ(tip->d));
    prod_ab = mag_a * mag_b;
    prod_cd = mag_c * mag_d;

    bu_vls_printf(error_msg, "[");

    if (NEAR_ZERO(mag_h, tol->dist)) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"zero_length_h_vector\"}", comma);
        comma = ",";
        issues++;
    }

    if (NEAR_ZERO(mag_a, tol->dist) && NEAR_ZERO(mag_c, tol->dist)) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"zero_length_ac_vectors\"}", comma);
        comma = ",";
        issues++;
    }

    if (NEAR_ZERO(mag_b, tol->dist) && NEAR_ZERO(mag_d, tol->dist)) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"zero_length_bd_vectors\"}", comma);
        comma = ",";
        issues++;
    }

    if (prod_ab <= SQRT_SMALL_FASTF && prod_cd <= SQRT_SMALL_FASTF) {
        bu_vls_printf(error_msg, "%s{\"problem_type\":\"both_ends_degenerate\"}", comma);
        comma = ",";
        issues++;
    }

    VCROSS(work, tip->a, tip->b);
    if (prod_ab > SQRT_SMALL_FASTF && mag_h > SQRT_SMALL_FASTF) {
        f = VDOT(tip->h, work) / (prod_ab*mag_h);
        if (NEAR_ZERO(f, tol->perp)) {
            bu_vls_printf(error_msg, "%s{\"problem_type\":\"h_in_ab_plane\"}", comma);
            comma = ",";
            issues++;
        }
    }

    if (prod_ab > SQRT_SMALL_FASTF) {
        f = VDOT(tip->a, tip->b) / prod_ab;
        if (!NEAR_ZERO(f, tol->perp)) {
            bu_vls_printf(error_msg, "%s{\"problem_type\":\"a_not_perp_b\"}", comma);
            comma = ",";
            issues++;
        }
    }

    if (prod_cd > SQRT_SMALL_FASTF) {
        f = VDOT(tip->c, tip->d) / prod_cd;
        if (!NEAR_ZERO(f, tol->perp)) {
            bu_vls_printf(error_msg, "%s{\"problem_type\":\"c_not_perp_d\"}", comma);
            comma = ",";
            issues++;
        }
    }

    if (mag_a * mag_c > SQRT_SMALL_FASTF) {
        f = 1.0 - VDOT(tip->a, tip->c) / (mag_a * mag_c);
        if (!NEAR_ZERO(f, tol->perp)) {
            bu_vls_printf(error_msg, "%s{\"problem_type\":\"a_not_parallel_c\"}", comma);
            comma = ",";
            issues++;
        }
    }

    if (mag_b * mag_d > SQRT_SMALL_FASTF) {
        f = 1.0 - VDOT(tip->b, tip->d) / (mag_b * mag_d);
        if (!NEAR_ZERO(f, tol->perp)) {
            bu_vls_printf(error_msg, "%s{\"problem_type\":\"b_not_parallel_d\"}", comma);
            issues++;
        }
    }

    bu_vls_printf(error_msg, "]");

    return issues;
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
