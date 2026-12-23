/*                         S H O O T . C
 * BRL-CAD
 *
 * Copyright (c) 2000-2026 United States Government as represented by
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


#include "common.h"

#include <math.h>
#include <string.h>
#include "bio.h"

#include "vmath.h"

#include "raytrace.h"
#include "bv/plot3.h"
#include "librt_private.h"


#define V3PT_DEPARTING_RPP(_step, _lo, _hi, _pt)			\
    PT_DEPARTING_RPP(_step, _lo, _hi, (_pt)[X], (_pt)[Y], (_pt)[Z])
#define PT_DEPARTING_RPP(_step, _lo, _hi, _px, _py, _pz)	\
    (((_step)[X] <= 0 && (_px) < (_lo)[X]) ||			\
     ((_step)[X] >= 0 && (_px) > (_hi)[X]) ||			\
     ((_step)[Y] <= 0 && (_py) < (_lo)[Y]) ||			\
     ((_step)[Y] >= 0 && (_py) > (_hi)[Y]) ||			\
     ((_step)[Z] <= 0 && (_pz) < (_lo)[Z]) ||			\
     ((_step)[Z] >= 0 && (_pz) > (_hi)[Z]))


static void
shoot_setup_status(struct rt_shootray_status *ss, struct application *ap)
{
    ss->newray = ap->a_ray;		/* struct copy */
    ss->odist_corr = ss->obox_start = ss->obox_end = -99;
    ss->dist_corr = 0.0;
    ss->box_num = 0;
}


void
_res_pieces_init(struct resource *resp, struct rt_i *rtip)
{
    RT_CK_RESOURCE(resp);
    RT_CK_RTI(rtip);
    resp->re_pieces = NULL;
}

void
rt_res_pieces_init(struct resource *resp, struct rt_i *rtip)
{
    _res_pieces_init(resp, rtip);
}

void
_res_pieces_clean(struct resource *resp, struct rt_i *rtip)
{
    struct rt_piecestate *psp;
    int i;

    RT_CK_RESOURCE(resp);
    if (rtip) {
	RT_CK_RTI(rtip);
    }
    if (BU_PTBL_TEST(&resp->re_pieces_pending)) {
	bu_ptbl_free(&resp->re_pieces_pending);
    }

    if (!resp->re_pieces) {
	/* no pieces allocated, nothing to do */
	if (rtip) {
	    rtip->i->rti_nsolids_with_pieces = 0;
	}
	return;
    }

    /* pieces allocated, need to clean up */
    if (rtip) {
	for (i = rtip->i->rti_nsolids_with_pieces-1; i >= 0; i--) {
	    psp = &resp->re_pieces[i];

	    /*
	     * Skip uninitialized structures.
	     *
	     * Doing this until we figure out why all "struct
	     * rt_piecestate" array members are NOT getting
	     * initialized in _res_pieces_init() above.  Initial
	     * glance looks like tree.c/rt_gettrees_muves() can be
	     * called in such a way as to assign
	     * stp->st_piecestate_num multiple times, each time with a
	     * different value. This value is an index into the
	     * resp->re_pieces array. When this happens, it causes all
	     * but the last referenced "struct rt_piecestate" member
	     * to be initialized.
	     */
	    if (psp->magic == 0)
		continue;

	    RT_CK_PIECESTATE(psp);
	    rt_htbl_free(&psp->htab);
	    bu_bitv_free(psp->shot);
	    psp->shot = NULL;	/* sanity */
	    psp->magic = 0;
	}

	rtip->i->rti_nsolids_with_pieces = 0;
    }
    bu_free((char *)resp->re_pieces, "re_pieces[]");
    resp->re_pieces = NULL;
}

void
rt_res_pieces_clean(struct resource *resp, struct rt_i *rtip)
{
    _res_pieces_clean(resp, rtip);
}

_BU_ATTR_FLATTEN const union cutter *
rt_advance_to_next_cell(register struct rt_shootray_status *ssp)
{
    register const union cutter *cutp, *curcut = ssp->curcut;
    register const struct application *ap = ssp->ap;
    register fastf_t t0, px, py, pz;
    int push_flag = 0;
    double fraction;
    int exponent;

    ssp->box_num++;

    if (curcut == &ssp->ap->a_rt_i->i->rti_inf_box) {
	/* Last pass did the infinite solids, there is nothing more */
	ssp->curcut = CUTTER_NULL;
	return CUTTER_NULL;
    }

    for (;;) {
	/* Set cutp to CUTTER_NULL.  If it fails to become set in the
	 * following switch statement, we know that we have exited the
	 * subnode.  If this subnode is the highest-level node, then
	 * we are done advancing the ray through the model.
	 */
	cutp = CUTTER_NULL;
	push_flag = 0;

	/* The point corresponding to the box_start distance may not
	 * be in the "right" place, due to the effects of floating
	 * point fuzz:
	 *
	 * 1) The point might lie just outside the model RPP,
	 * resulting in the point not falling within the RPP of the
	 * indicated cell, or
	 *
	 * 2) The point might lie just a little bit on the wrong side
	 * of the cell wall, resulting in the ray getting "stuck", and
	 * needing rescuing all the time by the error recovery code
	 * below.
	 *
	 * Therefore, "nudge" the point just slightly into the next
	 * cell by adding our distance tolerance.
	 *
	 * XXX At present, a cell is never less than 1mm wide.
	 *
	 * XXX The "nudge" value was based on an absolute value defined
	 * by OFFSET_DIST but has been changed to use distance tolerance
	 * specified in mm and can now be overridden by a user.
	 */

	t0 = ssp->box_start;
	/* NB: can't compute px, py, pz here since t0 may advance in
	 * the following statement!
	 */

    top:
	switch (curcut->cut_type) {
	    case CUT_CUTNODE:
		/* fall through */

	    case CUT_BOXNODE:
		/*********************************************************
		 * NOTE: This portion implements Muuss' non-uniform binary
		 * space partitioning tree.
		 *********************************************************/
		t0 += ssp->ap->a_rt_i->rti_tol.dist;
		cutp = curcut;
		break;
	    default:
		bu_bomb("rt_advance_to_next_cell: unknown high-level cutnode");
	}

	if (cutp==CUTTER_NULL) {
	pop_space_stack:
	    /*
	     * Pop the stack of nested space partitioning methods.
	     * Move up out of the current node, or return if there is
	     * nothing left to do.
	     */
	    {
		register struct rt_shootray_status *old = ssp->old_status;

		if (old == NULL) goto escaped_from_model;
		*ssp = *old;		/* struct copy */
		bu_free(old, "old rt_shootray_status");
		curcut = ssp->curcut;
		cutp = CUTTER_NULL;
		continue;
	    }
	}

	/* Compute position and bail if we're outside of the current
	 * level.
	 */
	px = ap->a_ray.r_pt[X] + t0*ap->a_ray.r_dir[X];
	py = ap->a_ray.r_pt[Y] + t0*ap->a_ray.r_dir[Y];
	pz = ap->a_ray.r_pt[Z] + t0*ap->a_ray.r_dir[Z];

	/* Given direction of travel, see if point is outside bound.
	 * This will be the model RPP for NUBSP.
	 */
	if (PT_DEPARTING_RPP(ssp->rstep, ssp->curmin, ssp->curmax, px, py, pz))
	    goto pop_space_stack;

	if (RT_G_DEBUG&RT_DEBUG_ADVANCE) {
	    bu_log(
		"rt_advance_to_next_cell() dist_corr=%g, pt=(%g, %g, %g)\n",
		t0 /*ssp->dist_corr*/, px, py, pz);
	}

	while (cutp->cut_type == CUT_CUTNODE) {
	    switch (cutp->cn.cn_axis) {
		case X:
		    if (!(px < cutp->cn.cn_point)) {
			cutp=cutp->cn.cn_r;
		    } else {
			cutp=cutp->cn.cn_l;
		    }
		    break;
		case Y:
		    if (!(py < cutp->cn.cn_point)) {
			cutp=cutp->cn.cn_r;
		    } else {
			cutp=cutp->cn.cn_l;
		    }
		    break;
		case Z:
		    if (!(pz < cutp->cn.cn_point)) {
			cutp=cutp->cn.cn_r;
		    } else {
			cutp=cutp->cn.cn_l;
		    }
		    break;
	    }
	}

	if (cutp == CUTTER_NULL)
	    bu_bomb("rt_advance_to_next_cell: leaf is NULL!");

	switch (cutp->cut_type) {
	    case CUT_BOXNODE:
		if (RT_G_DEBUG&RT_DEBUG_ADVANCE &&
		    PT_DEPARTING_RPP(ssp->rstep, ssp->curmin, ssp->curmax, px, py, pz)
		    ) {
		    /* This cell is old news. */
		    bu_log("rt_advance_to_next_cell(): point not in cell, advancing\n   pt (%.20e, %.20e, %.20e)\n",
			   px, py, pz);
		    bu_log("  min (%.20e, %.20e, %.20e)\n",
			   V3ARGS(cutp->bn.bn_min));
		    bu_log("  max (%.20e, %.20e, %.20e)\n",
			   V3ARGS(cutp->bn.bn_max));
		    bu_log("pt=(%g, %g, %g)\n", px, py, pz);
		    rt_pr_cut(cutp, 0);

		    /*
		     * Move newray point further into new box.
		     * Try again.
		     */
		    t0 += ssp->ap->a_rt_i->rti_tol.dist;
		    goto top;
		}
		/* Don't get stuck within the same box for long */
		if (cutp==ssp->lastcut) {
		    fastf_t delta;
		push_to_next_box:				;
		    if (RT_G_DEBUG & RT_DEBUG_ADVANCE) {
			bu_log(
			    "%d, %d box push odist_corr=%.20e n=%.20e model_end=%.20e\n",
			    ap->a_x, ap->a_y,
			    ssp->odist_corr,
			    t0 /*ssp->dist_corr*/,
			    ssp->model_end);
			bu_log(
			    "box_start o=%.20e n=%.20e\nbox_end   o=%.20e n=%.20e\n",
			    ssp->obox_start,
			    ssp->box_start,
			    ssp->obox_end,
			    ssp->box_end);
			bu_log("Point=(%g, %g, %g)\n",
			       px, py, pz);
			VPRINT("Dir",
			       ssp->newray.r_dir);
			rt_pr_cut(cutp, 0);
		    }

		    /* Advance 1mm, or (square of) smallest value that
		     * hardware floating point resolution will allow.
		     */
		    fraction = frexp(ssp->box_end,
				     &exponent);

		    if (RT_G_DEBUG & RT_DEBUG_ADVANCE) {
			bu_log(
			    "exp=%d, fraction=%.20e\n",
			    exponent, fraction);
		    }
		    fraction += SQRT_SMALL_FASTF;
		    delta = ldexp(fraction, exponent);
		    if (RT_G_DEBUG & RT_DEBUG_ADVANCE) {
			bu_log(
			    "ldexp: delta=%g, fract=%g, exp=%d\n",
			    delta,
			    fraction,
			    exponent);
		    }

		    /* Never advance less than 1mm */
		    if (delta < 1) delta = 1.0;
		    ssp->box_start = ssp->box_end + delta;
		    ssp->box_end = ssp->box_start + delta;

		    if (RT_G_DEBUG & RT_DEBUG_ADVANCE) {
			bu_log(
			    "push%d: was=%.20e, now=%.20e\n\n",
			    push_flag,
			    ssp->box_end,
			    ssp->box_start);
		    }
		    push_flag++;
		    if (push_flag > 3) {
			bu_log("rt_advance_to_next_cell(): INTERNAL ERROR: infinite loop aborted, ray %d, %d truncated\n",
			       ap->a_x, ap->a_y);
			goto pop_space_stack;
		    }
		    /* See if point marched outside model RPP */
		    if (ssp->box_start > ssp->model_end)
			goto pop_space_stack;
		    t0 = ssp->box_start + ssp->ap->a_rt_i->rti_tol.dist;
		    goto top;
		}
		if (push_flag) {
		    push_flag = 0;
		    if (RT_G_DEBUG & RT_DEBUG_ADVANCE) {
			bu_log(
			    "%d, %d Escaped %d. dist_corr=%g, box_start=%g, box_end=%g\n",
			    ap->a_x, ap->a_y,
			    push_flag,
			    t0 /*ssp->dist_corr*/,
			    ssp->box_start,
			    ssp->box_end);
		    }
		}
		if (RT_G_DEBUG & RT_DEBUG_ADVANCE) {
		    bu_log(
			"rt_advance_to_next_cell()=%p lastcut=%p\n",
			(void *)cutp, (void *)ssp->lastcut);
		}

		ssp->newray.r_pt[X] = px;
		ssp->newray.r_pt[Y] = py;
		ssp->newray.r_pt[Z] = pz;
		if (!rt_in_rpp(&ssp->newray, ssp->inv_dir,
			       cutp->bn.bn_min,
			       cutp->bn.bn_max)) {
		    bu_log("rt_advance_to_next_cell():  MISSED BOX\nrmin, rmax(%.20e, %.20e) box(%.20e, %.20e)\n",
			   ssp->newray.r_min,
			   ssp->newray.r_max,
			   ssp->box_start, ssp->box_end);
		    goto push_to_next_box;
		}

		ssp->lastcut = cutp;
		ssp->dist_corr = t0;
		ssp->box_start = t0 + ssp->newray.r_min;
		ssp->box_end = t0 + ssp->newray.r_max;
		if (RT_G_DEBUG & RT_DEBUG_ADVANCE) {
		    bu_log(
			"rt_advance_to_next_cell() box=(%g, %g)\n",
			ssp->box_start, ssp->box_end);
		}
		return cutp;
	    case CUT_CUTNODE:
		bu_bomb("rt_advance_to_next_cell: impossible: cutnote as leaf!");
		break;
	    default:
		bu_bomb("rt_advance_to_next_cell: unknown spt node");
		break;
	}

	/* Continue with the current space partitioning algorithm. */
    }
    /* NOTREACHED */

    /*
     * If ray has escaped from model RPP, and there are infinite
     * solids in the model, there is one more (special) BOXNODE for
     * the caller to process.
     */
escaped_from_model:
    curcut = &ssp->ap->a_rt_i->i->rti_inf_box;
    if (curcut->bn.bn_len <= 0 && curcut->bn.bn_piecelen <= 0)
	curcut = CUTTER_NULL;
    ssp->curcut = curcut;
    return curcut;
}


/**
 * Routines for plotting the progress of one ray through the model.
 */
void
rt_3move_raydist(FILE *fp, struct xray *rayp, double dist)
{
    point_t p;

    VJOIN1(p, rayp->r_pt, dist, rayp->r_dir);
    pdv_3move(fp, p);
}


void
rt_3cont_raydist(FILE *fp, struct xray *rayp, double dist)
{
    point_t p;

    VJOIN1(p, rayp->r_pt, dist, rayp->r_dir);
    pdv_3cont(fp, p);
}


void
rt_plot_cell(const union cutter *cutp, const struct rt_shootray_status *ssp, struct bu_list *waiting_segs_hd, struct rt_i *rtip)
{
    char buf[128];
    static int fnum = 0;
    FILE *fp;
    struct soltab **stpp;
    struct application *ap;

    RT_CK_RTI(rtip);
    RT_AP_CHECK(ssp->ap);
    RT_CK_RTI(ssp->ap->a_rt_i);
    ap = ssp->ap;

    sprintf(buf, "cell%d.plot3", fnum++);
    fp = fopen(buf, "wb");
    if (fp == NULL) {
      perror(buf);
    } else {
      /* green box for model RPP */
      pl_color(fp, 0, 100, 0);

      /* Plot the model RPP, to provide some context */
      pdv_3space(fp, rtip->rti_pmin, rtip->rti_pmax);
      pdv_3box(fp, rtip->rti_pmin, rtip->rti_pmax);

      /* Plot the outline of this one cell */
      pl_color(fp, 80, 80, 250);
      switch (cutp->cut_type) {
	case CUT_BOXNODE:
	  pdv_3box(fp, cutp->bn.bn_min, cutp->bn.bn_max);
	  break;
	default:
	  bu_log("cut_type = %d\n", cutp->cut_type);
	  bu_bomb("Unknown cut_type\n");
      }

      if (cutp->bn.bn_len > 0) {
	/* Plot every solid listed in this cell */
	stpp = &(cutp->bn.bn_list[cutp->bn.bn_len-1]);
	for (; stpp >= cutp->bn.bn_list; stpp--) {
	  register struct soltab *stp = *stpp;

	  rt_plot_solid(fp, rtip, stp);
	}
      }

      /* Plot interval of ray in box, in green */
      pl_color(fp, 100, 255, 200);
      rt_3move_raydist(fp, &ap->a_ray, ssp->box_start);
      rt_3cont_raydist(fp, &ap->a_ray, ssp->box_end);

      if (bu_list_len(waiting_segs_hd) <= 0) {
	/* No segments, just plot the whole ray */
	pl_color(fp, 255, 255, 0);	/* yellow -- no segs */
	rt_3move_raydist(fp, &ap->a_ray, ssp->model_start);
	rt_3cont_raydist(fp, &ap->a_ray, ssp->box_start);
	rt_3move_raydist(fp, &ap->a_ray, ssp->box_end);
	rt_3cont_raydist(fp, &ap->a_ray, ssp->model_end);
      } else {
	/* Plot the segments awaiting boolweave. */
	struct seg *segp;

	for (BU_LIST_FOR(segp, seg, waiting_segs_hd)) {
	  RT_CK_SEG(segp);
	  pl_color(fp, 255, 0, 0);	/* red */
	  rt_3move_raydist(fp, &ap->a_ray, segp->seg_in.hit_dist);
	  rt_3cont_raydist(fp, &ap->a_ray, segp->seg_out.hit_dist);
	}
      }

      fclose(fp);
      bu_log("wrote %s\n", buf);
    }
}


#ifdef BRLCAD_ENABLE_RT_DIAGNOSTICS
static inline const union cutter *
rt_diag_advance_to_next_cell(struct rt_shootray_status *status, struct rt_diag_ray *diag)
{
    const int64_t start = rt_diag_tick(diag);
    const union cutter *cell = rt_advance_to_next_cell(status);
    if (diag)
	_rt_diag_record(diag, RT_DIAG_TRAVERSE, start, RT_DIAG_NO_PRIMITIVE);
    return cell;
}
#endif

_BU_ATTR_FLATTEN int
rt_shootray(register struct application *ap)
{
    struct rt_shootray_status ss;
    struct seg new_segs;	/* from solid intersections */
    struct seg waiting_segs;	/* awaiting rt_boolweave() */
    struct seg finished_segs;	/* processed by rt_boolweave() */
    fastf_t last_bool_start;
    struct bu_bitv *solidbits;	/* bits for all solids shot so far */
    struct bu_ptbl *regionbits;	/* table of all involved regions */
    const char *status;
    struct partition InitialPart;	/* Head of Initial Partitions */
    struct partition FinalPart;	/* Head of Final Partitions */
    struct soltab **stpp;
    register const union cutter *cutp;
    struct resource *resp;
    struct rt_i *rtip;
    const int debug_shoot = RT_G_DEBUG & RT_DEBUG_SHOOT;
    int rtcmp_capture = 0;
    void *rtcmp_state = NULL;
#ifdef BRLCAD_ENABLE_RT_DIAGNOSTICS
    struct rt_diag_ray diagnostics;
    struct rt_diag_ray *diag = NULL;
#endif
    fastf_t pending_hit = 0; /* dist of closest odd hit pending */

    RT_AP_CHECK(ap);
    if (ap->a_magic) {
	RT_CK_AP(ap);
    } else {
	ap->a_magic = RT_AP_MAGIC;
    }
    if (ap->a_ray.magic) {
	RT_CK_RAY(&(ap->a_ray));
    } else {
	ap->a_ray.magic = RT_RAY_MAGIC;
    }

    if (ap->a_resource == RESOURCE_NULL) {
	ap->a_resource = &rt_uniresource;
	if (RT_G_DEBUG)
	    bu_log("rt_shootray:  defaulting a_resource to &rt_uniresource\n");
    }
    ss.ap = ap;
    rtip = ap->a_rt_i;
    RT_CK_RTI(rtip);
    resp = ap->a_resource;
    RT_CK_RESOURCE(resp);

    if (RT_G_DEBUG) {
	/* only test extensively if something in run-time debug is enabled */
	if (RT_G_DEBUG & (RT_DEBUG_ALLRAYS|RT_DEBUG_SHOOT|RT_DEBUG_PARTITION|RT_DEBUG_ALLHITS)) {
	    bu_log_indent_delta(2);
	    bu_log("\n**********shootray cpu=%d  %d, %d lvl=%d a_onehit=%d (%s)\n",
		   resp->re_cpu,
		   ap->a_x, ap->a_y,
		   ap->a_level,
		   ap->a_onehit,
		   ap->a_purpose != (char *)0 ? ap->a_purpose : "?");
	    bu_log("Pnt (%.20G, %.20G, %.20G)\nDir (%.20G, %.20G, %.20G)\n",
		   V3ARGS(ap->a_ray.r_pt),
		   V3ARGS(ap->a_ray.r_dir));
	}
    }

    if (rtip->needprep)
	rt_prep_parallel(rtip, 1);	/* Stay on our CPU */

    InitialPart.pt_forw = InitialPart.pt_back = &InitialPart;
    InitialPart.pt_magic = PT_HD_MAGIC;
    FinalPart.pt_forw = FinalPart.pt_back = &FinalPart;
    FinalPart.pt_magic = PT_HD_MAGIC;
    ap->a_Final_Part_hdp = &FinalPart;

    BU_LIST_INIT(&new_segs.l);
    BU_LIST_INIT(&waiting_segs.l);
    BU_LIST_INIT(&finished_segs.l);
    ap->a_finished_segs_hdp = &finished_segs;
    if (RT_G_DEBUG & RT_DEBUG_RTCMP) {
	rtcmp_capture = _rt_rtcmp_capture_ready();
	if (rtcmp_capture)
	    rtcmp_state = _rt_rtcmp_capture_begin();
    }

    if (!BU_LIST_IS_INITIALIZED(&resp->re_parthead)) {
	/* XXX This shouldn't happen any more */
	bu_log("rt_shootray() resp=%p uninitialized, fixing it\n", (void *)resp);
	/*
	 * We've been handed a mostly un-initialized resource struct,
	 * with only a magic number and a cpu number filled in.  Init
	 * it and add it to the table.  This is how
	 * application-provided resource structures are remembered for
	 * later cleanup by the library.
	 */
	rt_init_resource(resp, resp->re_cpu, rtip);
    }
    /* Ensure that this CPU's resource structure is registered */
    if (resp != &rt_uniresource)
	BU_ASSERT(BU_PTBL_GET(&rtip->rti_resources, resp->re_cpu) != NULL);

    solidbits = rt_get_solidbitv(rtip->stats.nsolids, resp);

    if (BU_LIST_IS_EMPTY(&resp->re_region_ptbl)) {
	BU_ALLOC(regionbits, struct bu_ptbl);
	bu_ptbl_init(regionbits, 7, "rt_shootray() regionbits ptbl");
    } else {
	regionbits = BU_LIST_FIRST(bu_ptbl, &resp->re_region_ptbl);
	BU_LIST_DEQUEUE(&regionbits->l);
	BU_CK_PTBL(regionbits);
    }

    /* Verify that the direction vector is well-formed (always-on).
     * A zero-length or non-finite (NaN/Inf) direction is a malformed
     * ray that would otherwise fail opaquely downstream.
     * Report the source pixel/level/pt/dir so the origin can be
     * located, then bomb as the historical guard did.
     */
    if (RT_G_DEBUG) {
	fastf_t f;

	f = MAGSQ(ap->a_ray.r_dir);
	if (NEAR_ZERO(f, ap->a_rt_i->rti_tol.dist)
	    || !isfinite(ap->a_ray.r_dir[X])
	    || !isfinite(ap->a_ray.r_dir[Y])
	    || !isfinite(ap->a_ray.r_dir[Z])
	    || !isfinite(f))
	{
	    bu_log("rt_shootray(): bad ray (x%d y%d lvl%d) "
		   "pt=(%g %g %g) dir=(%g %g %g)\n",
		   ap->a_x, ap->a_y, ap->a_level,
		   V3ARGS(ap->a_ray.r_pt), V3ARGS(ap->a_ray.r_dir));
	    bu_bomb("rt_shootray(): bad ray\n");
	}

	/* Auto-normalize non-unit (but valid) rays only under debug,
	 * preserving the historical RT_G_DEBUG behavior.
	 */
	{
	    fastf_t diff = f - 1;
	    if (!NEAR_ZERO(diff, ap->a_rt_i->rti_tol.dist)) {
		bu_log("rt_shootray: non-unit dir vect (x%d y%d lvl%d)\n",
		       ap->a_x, ap->a_y, ap->a_level);
		f = 1/f;
		VSCALE(ap->a_ray.r_dir, ap->a_ray.r_dir, f);
	    }
	}
    }

    /*
     * Record essential statistics in per-processor data structure.
     */
    resp->re_nshootray++;

    /* Compute the inverse of the direction cosines */
    if (ap->a_ray.r_dir[X] < -SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[X] = -(ss.inv_dir[X]=1.0/ap->a_ray.r_dir[X]);
	ss.rstep[X] = -1;
    } else if (ap->a_ray.r_dir[X] > SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[X] =  (ss.inv_dir[X]=1.0/ap->a_ray.r_dir[X]);
	ss.rstep[X] = 1;
    } else {
	ap->a_ray.r_dir[X] = 0.0;
	ss.abs_inv_dir[X] = ss.inv_dir[X] = INFINITY;
	ss.rstep[X] = 0;
    }
    if (ap->a_ray.r_dir[Y] < -SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[Y] = -(ss.inv_dir[Y]=1.0/ap->a_ray.r_dir[Y]);
	ss.rstep[Y] = -1;
    } else if (ap->a_ray.r_dir[Y] > SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[Y] =  (ss.inv_dir[Y]=1.0/ap->a_ray.r_dir[Y]);
	ss.rstep[Y] = 1;
    } else {
	ap->a_ray.r_dir[Y] = 0.0;
	ss.abs_inv_dir[Y] = ss.inv_dir[Y] = INFINITY;
	ss.rstep[Y] = 0;
    }
    if (ap->a_ray.r_dir[Z] < -SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[Z] = -(ss.inv_dir[Z]=1.0/ap->a_ray.r_dir[Z]);
	ss.rstep[Z] = -1;
    } else if (ap->a_ray.r_dir[Z] > SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[Z] =  (ss.inv_dir[Z]=1.0/ap->a_ray.r_dir[Z]);
	ss.rstep[Z] = 1;
    } else {
	ap->a_ray.r_dir[Z] = 0.0;
	ss.abs_inv_dir[Z] = ss.inv_dir[Z] = INFINITY;
	ss.rstep[Z] = 0;
    }
    VMOVE(ap->a_inv_dir, ss.inv_dir);

#ifdef BRLCAD_ENABLE_RT_DIAGNOSTICS
    if (rtip->i->diagnostics) {
	_rt_diag_ray_begin(&diagnostics, ap);
	if (diagnostics.worker)
	    diag = &diagnostics;
    }
#endif

    /*
     * If ray does not enter the model RPP, skip on.  If ray ends
     * exactly at the model RPP, trace it.
     */
    if (!rt_in_rpp(&ap->a_ray, ss.inv_dir, rtip->mdl_min, rtip->mdl_max)  ||
	ap->a_ray.r_max < 0.0) {
	cutp = &ap->a_rt_i->i->rti_inf_box;
	if (cutp->bn.bn_len > 0) {
	    /* Model has infinite solids, need to fire at them. */
	    ss.box_start = BACKING_DIST;
	    ss.model_start = 0;
	    ss.box_end = ss.model_end = INFINITY;
	    ss.lastcut = CUTTER_NULL;
	    ss.old_status = (struct rt_shootray_status *)NULL;
	    ss.curcut = cutp;
	    ss.lastcell = ss.curcut;
	    VMOVE(ss.curmin, rtip->mdl_min);
	    VMOVE(ss.curmax, rtip->mdl_max);
	    last_bool_start = BACKING_DIST;
	    shoot_setup_status(&ss, ap);
	    goto start_cell;
	}
	resp->re_nmiss_model++;
	if (rtcmp_state) _rt_rtcmp_capture_finish(rtcmp_state, ap, &FinalPart);
	if (ap->a_miss)
	    ap->a_return = ap->a_miss(ap);
	else
	    ap->a_return = 0;
	status = "MISS model";
	goto out;
    }

    /*
     * The interesting part of the ray starts at distance 0.  If the
     * ray enters the model at a negative distance, (i.e., the ray
     * starts within the model RPP), we only look at little bit behind
     * (BACKING_DIST) to see if we are just coming out of something,
     * but never further back than the intersection with the model
     * RPP.  If the ray enters the model at a positive distance, we
     * always start there.  It is vital that we never pick a start
     * point outside the model RPP, or the space partitioning tree
     * will pick the wrong box and the ray will miss it.
     *
     * BACKING_DIST should probably be determined by floating point
     * noise factor due to model RPP size -vs- number of bits of
     * floating point mantissa significance, rather than a constant,
     * but that is too hideous to think about here.  Also note that
     * applications that really depend on knowing what region they are
     * leaving from should probably back their own start-point up,
     * rather than depending on it here, but it isn't much trouble
     * here.
     */

    /* these two values set the point where the ray tracing actually
     * begins and ends
     */
    ss.box_start = ss.model_start = ap->a_ray.r_min;
    ss.box_end = ss.model_end = ap->a_ray.r_max;

    if (ss.box_start < BACKING_DIST)
	ss.box_start = BACKING_DIST; /* Only look a little bit behind */

    ss.lastcut = CUTTER_NULL;
    ss.old_status = (struct rt_shootray_status *)NULL;
    ss.curcut = &ap->a_rt_i->i->rti_CutHead;

    if (ss.curcut->cut_type == CUT_CUTNODE || ss.curcut->cut_type == CUT_BOXNODE) {
	ss.lastcell = ss.curcut;
	VMOVE(ss.curmin, rtip->mdl_min);
	VMOVE(ss.curmax, rtip->mdl_max);
    }

    last_bool_start = BACKING_DIST;
    shoot_setup_status(&ss, ap);

    /*
     * While the ray remains inside model space, push from box to box
     * until ray emerges from model space again (or first hit is
     * found, if user is impatient).  It is vitally important to
     * always stay within the model RPP, or the space partitioning tree
     * will pick wrong boxes & miss them.
     */
#ifdef BRLCAD_ENABLE_RT_DIAGNOSTICS
    while ((cutp = rt_diag_advance_to_next_cell(&ss, diag)) != CUTTER_NULL) {
#else
    while ((cutp = rt_advance_to_next_cell(&ss)) != CUTTER_NULL) {
#endif
    start_cell:
	if (debug_shoot) {
	    bu_log("BOX #%d interval is %g..%g\n", ss.box_num, ss.box_start, ss.box_end);
	    rt_pr_cut(cutp, 0);
	}

	if (cutp->bn.bn_len <= 0) {
	    /* Push ray onwards to next box */
	    ss.box_start = ss.box_end;
	    resp->re_nempty_cells++;
	    continue;
	}

	pending_hit = ss.box_end;

	/* Consider all solids within the box */
	if (cutp->bn.bn_len > 0 && ss.box_end >= BACKING_DIST) {
	    stpp = &(cutp->bn.bn_list[cutp->bn.bn_len-1]);
	    for (; stpp >= cutp->bn.bn_list; stpp--) {
		register struct soltab *stp = *stpp;
		int ret;

		if (BU_BITTEST(solidbits, stp->st_bit)) {
		    resp->re_ndup++;
		    continue;	/* already shot */
		}

		/* Shoot a ray */
		BU_BITSET(solidbits, stp->st_bit);

		/* Check against bounding RPP, if desired by solid */
		if (stp->st_meth->ft_use_rpp) {
		    if (!rt_in_rpp(&ss.newray, ss.inv_dir,
				   stp->st_min, stp->st_max)) {
			if (debug_shoot)bu_log("rpp miss %s\n", stp->st_name);
			resp->re_prune_solrpp++;
			continue;	/* MISS */
		    }
		    if (ss.dist_corr + ss.newray.r_max < BACKING_DIST) {
			if (debug_shoot)bu_log("rpp skip %s, dist_corr=%g, r_max=%g\n", stp->st_name, ss.dist_corr, ss.newray.r_max);
			resp->re_prune_solrpp++;
			continue;	/* MISS */
		    }
		}

		if (debug_shoot)bu_log("shooting %s\n", stp->st_name);
		resp->re_shots++;
		BU_LIST_INIT(&(new_segs.l));

		ret = -1;
		if (stp->st_meth->ft_shot) {
#ifdef BRLCAD_ENABLE_RT_DIAGNOSTICS
		    const int64_t shot_start = rt_diag_tick(diag);
#endif
		    ret = stp->st_meth->ft_shot(stp, &ss.newray, ap, &new_segs);
#ifdef BRLCAD_ENABLE_RT_DIAGNOSTICS
		    if (diag)
			_rt_diag_record(diag, RT_DIAG_SHOT, shot_start, stp->st_id);
#endif
		}
		if (ret <= 0) {
		    resp->re_shot_miss++;
		    continue;	/* MISS */
		}

		/* Add seg chain to list awaiting rt_boolweave() */
		{
		    register struct seg *s2;
		    while (BU_LIST_WHILE(s2, seg, &(new_segs.l))) {
			BU_LIST_DEQUEUE(&(s2->l));
			/* Restore to original distance */
			s2->seg_in.hit_dist += ss.dist_corr;
			s2->seg_out.hit_dist += ss.dist_corr;
			s2->seg_in.hit_rayp = s2->seg_out.hit_rayp = &ap->a_ray;
			if (rtcmp_state) _rt_rtcmp_capture_segment(rtcmp_state, ap, s2);
			BU_LIST_INSERT(&(waiting_segs.l), &(s2->l));
		    }
		}
		resp->re_shot_hit++;
	    }
	}
	if (RT_G_DEBUG & RT_DEBUG_ADVANCE)
	    rt_plot_cell(cutp, &ss, &(waiting_segs.l), rtip);

	/*
	 * If a_onehit == 0 and a_ray_length <= 0, then the ray is
	 * traced to +infinity.
	 *
	 * If a_onehit != 0, then it indicates how many hit points
	 * (which are greater than the ray start point of 0.0) the
	 * application requires, i.e., partitions with inhit >= 0.  (If
	 * negative, indicates number of non-air hits needed).  If
	 * this box yielded additional segments, immediately weave
	 * them into the partition list, and perform final boolean
	 * evaluation.  If this results in the required number of
	 * final partitions, then cease ray-tracing and hand the
	 * partitions over to the application.  All partitions will
	 * have valid in and out distances.  a_ray_length is treated
	 * similarly to a_onehit.
	 */
	if (BU_LIST_NON_EMPTY(&(waiting_segs.l))) {
	    if (debug_shoot) {
		struct seg *segp;
		bu_log("Waiting segs:\n");
		for (BU_LIST_FOR(segp, seg, &(waiting_segs.l))) {
		    rt_pr_seg(segp);
		}
	    }
	    if (ap->a_onehit != 0) {
		int done;

		/* Weave these segments into partition list */
		rt_boolweave(&finished_segs, &waiting_segs, &InitialPart, ap);

		/* Evaluate regions up to end of good segs */
		if (ss.box_end < pending_hit) pending_hit = ss.box_end;
		done = rt_boolfinal(&InitialPart, &FinalPart,
				    last_bool_start, pending_hit, regionbits, ap, solidbits);
		last_bool_start = pending_hit;

		/* See if enough partitions have been acquired */
		if (done > 0) goto hitit;
	    }
	}

	if (ap->a_ray_length > 0.0 &&
	    ss.box_end >= ap->a_ray_length &&
	    ap->a_ray_length < pending_hit)
	    goto weave;

	/* Push ray onwards to next box */
	ss.box_start = ss.box_end;
    }

    /*
     * Ray has finally left known space -- Weave any remaining
     * segments into the partition list.
     */
weave:
    if (RT_G_DEBUG&RT_DEBUG_ADVANCE)
	bu_log("rt_shootray: ray has left known space\n");

    if (BU_LIST_NON_EMPTY(&(waiting_segs.l))) {
	rt_boolweave(&finished_segs, &waiting_segs, &InitialPart, ap);
    }

    /* finished_segs chain now has all segments hit by this ray */
    if (BU_LIST_IS_EMPTY(&(finished_segs.l))) {
	if (rtcmp_state) _rt_rtcmp_capture_finish(rtcmp_state, ap, &FinalPart);
	if (ap->a_miss)
	    ap->a_return = ap->a_miss(ap);
	else
	    ap->a_return = 0;
	status = "MISS primitives";
	goto out;
    }

    /*
     * All intersections of the ray with the model have been computed.
     * Evaluate the boolean trees over each partition.
     */
    (void)rt_boolfinal(&InitialPart, &FinalPart, BACKING_DIST,
		       INFINITY,
		       regionbits, ap, solidbits);

    if (FinalPart.pt_forw == &FinalPart) {
	if (rtcmp_state) _rt_rtcmp_capture_finish(rtcmp_state, ap, &FinalPart);
	if (ap->a_miss)
	    ap->a_return = ap->a_miss(ap);
	else
	    ap->a_return = 0;
	status = "MISS bool";
	RT_FREE_PT_LIST(&InitialPart, resp);
	RT_FREE_SEG_LIST(&finished_segs, resp);
	goto out;
    }

hitit:
    /* Ray/model intersections exist */

    if (debug_shoot) rt_pr_partitions(rtip, &FinalPart, "a_hit()");

    if (rtcmp_state)
	_rt_rtcmp_capture_finish(rtcmp_state, ap, &FinalPart);
    else if (rtcmp_capture)
	_rt_rtcmp_capture(ap, &FinalPart);

    /* Before recursing, release storage for unused Initial
     * partitions.  finished_segs can not be released yet, because
     * FinalPart partitions will point to hits in those segments.
     */
    RT_FREE_PT_LIST(&InitialPart, resp);

    /* finished_segs is only used by special hit routines which don't
     * follow the traditional solid modeling paradigm.
     */
    if (RT_G_DEBUG&RT_DEBUG_ALLHITS) rt_pr_partitions(rtip, &FinalPart, "Partition list passed to a_hit() routine");

    /* Invoke caller's a_hit callback with the list of partitions */
    if (ap->a_hit) {
	ap->a_return = ap->a_hit(ap, &FinalPart, &finished_segs);
	status = "HIT";
    } else {
	ap->a_return = 0;
	status = "MISS (unexpected)";
    }

    RT_FREE_SEG_LIST(&finished_segs, resp);
    RT_FREE_PT_LIST(&FinalPart, resp);

    /*
     * Processing of this ray is complete.
     */
out:
#ifdef BRLCAD_ENABLE_RT_DIAGNOSTICS
    if (diag)
	_rt_diag_ray_end(diag, ap);
#endif
    /* Return dynamic resources to their freelists.  */
    BU_CK_BITV(solidbits);
    BU_LIST_APPEND(&resp->re_solid_bitv, &solidbits->l);
    BU_CK_PTBL(regionbits);
    BU_LIST_APPEND(&resp->re_region_ptbl, &regionbits->l);

    /* Terminate any logging */
    if (RT_G_DEBUG&(RT_DEBUG_ALLRAYS|RT_DEBUG_SHOOT|RT_DEBUG_PARTITION|RT_DEBUG_ALLHITS)) {
	bu_log_indent_delta(-2);
	bu_log("----------shootray cpu=%d  %d, %d lvl=%d (%s) %s ret=%d\n",
	       resp->re_cpu,
	       ap->a_x, ap->a_y,
	       ap->a_level,
	       ap->a_purpose != (char *)0 ? ap->a_purpose : "?",
	       status, ap->a_return);
    }
    return ap->a_return;
}


const union cutter *
rt_cell_n_on_ray(register struct application *ap, int n)

/* First cell is #0 */
{
    struct rt_shootray_status ss;
    register const union cutter *cutp;
    struct resource *resp;
    struct rt_i *rtip;
    const int debug_shoot = RT_G_DEBUG & RT_DEBUG_SHOOT;

    memset(&ss, 0, sizeof(struct rt_shootray_status));

    RT_AP_CHECK(ap);
    if (ap->a_magic) {
	RT_CK_AP(ap);
    } else {
	ap->a_magic = RT_AP_MAGIC;
    }
    if (ap->a_ray.magic) {
	RT_CK_RAY(&(ap->a_ray));
    } else {
	ap->a_ray.magic = RT_RAY_MAGIC;
    }
    if (ap->a_resource == RESOURCE_NULL) {
	ap->a_resource = &rt_uniresource;
	if (RT_G_DEBUG)bu_log("rt_cell_n_on_ray:  defaulting a_resource to &rt_uniresource\n");
    }
    ss.ap = ap;
    rtip = ap->a_rt_i;
    RT_CK_RTI(rtip);
    resp = ap->a_resource;
    RT_CK_RESOURCE(resp);

    if (RT_G_DEBUG&(RT_DEBUG_ALLRAYS|RT_DEBUG_SHOOT|RT_DEBUG_PARTITION|RT_DEBUG_ALLHITS)) {
	bu_log_indent_delta(2);
	bu_log("\n**********cell_n_on_ray cpu=%d  %d, %d lvl=%d (%s), n=%d\n",
	       resp->re_cpu,
	       ap->a_x, ap->a_y,
	       ap->a_level,
	       ap->a_purpose != (char *)0 ? ap->a_purpose : "?", n);
	bu_log("Pnt (%g, %g, %g) a_onehit=%d\n",
	       V3ARGS(ap->a_ray.r_pt),
	       ap->a_onehit);
	VPRINT("Dir", ap->a_ray.r_dir);
    }

    if (rtip->needprep)
	rt_prep_parallel(rtip, 1);	/* Stay on our CPU */

    if (!BU_LIST_IS_INITIALIZED(&resp->re_parthead)) {
	/* XXX This shouldn't happen any more */
	bu_log("rt_cell_n_on_ray() resp=%p uninitialized, fixing it\n", (void *)resp);
	/*
	 * We've been handed a mostly un-initialized resource struct,
	 * with only a magic number and a cpu number filled in.
	 * Init it and add it to the table.
	 * This is how application-provided resource structures
	 * are remembered for later cleanup by the library.
	 */
	rt_init_resource(resp, resp->re_cpu, rtip);
    }
    /* Ensure that this CPU's resource structure is registered */
    BU_ASSERT(BU_PTBL_GET(&rtip->rti_resources, resp->re_cpu) != NULL);

    /* Verify that the direction vector is well-formed (always-on).
     * A zero-length or non-finite (NaN/Inf) direction is a malformed
     * ray that would otherwise fail opaquely downstream.
     * Report the source pixel/level/pt/dir so the origin can be
     * located, then bomb as the historical guard did.
     */
    if (RT_G_DEBUG) {
	fastf_t f;

	f = MAGSQ(ap->a_ray.r_dir);
	if (NEAR_ZERO(f, ap->a_rt_i->rti_tol.dist)
	    || !isfinite(ap->a_ray.r_dir[X])
	    || !isfinite(ap->a_ray.r_dir[Y])
	    || !isfinite(ap->a_ray.r_dir[Z])
	    || !isfinite(f))
	{
	    bu_log("rt_cell_n_on_ray(): bad ray (x%d y%d lvl%d) "
		   "pt=(%g %g %g) dir=(%g %g %g)\n",
		   ap->a_x, ap->a_y, ap->a_level,
		   V3ARGS(ap->a_ray.r_pt), V3ARGS(ap->a_ray.r_dir));
	    bu_bomb("rt_cell_n_on_ray(): bad ray\n");
	}

	/* Auto-normalize non-unit (but valid) rays only under debug,
	 * preserving the historical RT_G_DEBUG behavior.
	 */
	{
	    fastf_t diff = f - 1;
	    if (!NEAR_ZERO(diff, ap->a_rt_i->rti_tol.dist)) {
		bu_log("rt_cell_n_on_ray: non-unit dir vect (x%d y%d lvl%d)\n",
		       ap->a_x, ap->a_y, ap->a_level);
		f = 1/f;
		VSCALE(ap->a_ray.r_dir, ap->a_ray.r_dir, f);
	    }
	}
    }

    /* Compute the inverse of the direction cosines */
    if (ap->a_ray.r_dir[X] < -SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[X] = -(ss.inv_dir[X]=1.0/ap->a_ray.r_dir[X]);
	ss.rstep[X] = -1;
    } else if (ap->a_ray.r_dir[X] > SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[X] =  (ss.inv_dir[X]=1.0/ap->a_ray.r_dir[X]);
	ss.rstep[X] = 1;
    } else {
	ap->a_ray.r_dir[X] = 0.0;
	ss.abs_inv_dir[X] = ss.inv_dir[X] = INFINITY;
	ss.rstep[X] = 0;
    }
    if (ap->a_ray.r_dir[Y] < -SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[Y] = -(ss.inv_dir[Y]=1.0/ap->a_ray.r_dir[Y]);
	ss.rstep[Y] = -1;
    } else if (ap->a_ray.r_dir[Y] > SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[Y] =  (ss.inv_dir[Y]=1.0/ap->a_ray.r_dir[Y]);
	ss.rstep[Y] = 1;
    } else {
	ap->a_ray.r_dir[Y] = 0.0;
	ss.abs_inv_dir[Y] = ss.inv_dir[Y] = INFINITY;
	ss.rstep[Y] = 0;
    }
    if (ap->a_ray.r_dir[Z] < -SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[Z] = -(ss.inv_dir[Z]=1.0/ap->a_ray.r_dir[Z]);
	ss.rstep[Z] = -1;
    } else if (ap->a_ray.r_dir[Z] > SQRT_SMALL_FASTF) {
	ss.abs_inv_dir[Z] =  (ss.inv_dir[Z]=1.0/ap->a_ray.r_dir[Z]);
	ss.rstep[Z] = 1;
    } else {
	ap->a_ray.r_dir[Z] = 0.0;
	ss.abs_inv_dir[Z] = ss.inv_dir[Z] = INFINITY;
	ss.rstep[Z] = 0;
    }

    /*
     * If ray does not enter the model RPP, skip on.
     * If ray ends exactly at the model RPP, trace it.
     */
    if (!rt_in_rpp(&ap->a_ray, ss.inv_dir, rtip->mdl_min, rtip->mdl_max)  ||
	ap->a_ray.r_max < 0.0) {
	cutp = &ap->a_rt_i->i->rti_inf_box;
	if (cutp->bn.bn_len > 0) {
	    if (n == 0) return cutp;
	}
	return CUTTER_NULL;
    }

    /*
     * The interesting part of the ray starts at distance 0.  If the
     * ray enters the model at a negative distance, (i.e., the ray
     * starts within the model RPP), we only look at little bit behind
     * (BACKING_DIST) to see if we are just coming out of something,
     * but never further back than the intersection with the model
     * RPP.  If the ray enters the model at a positive distance, we
     * always start there.  It is vital that we never pick a start
     * point outside the model RPP, or the space partitioning tree
     * will pick the wrong box and the ray will miss it.
     *
     * BACKING_DIST should probably be determined by floating point
     * noise factor due to model RPP size -vs- number of bits of
     * floating point mantissa significance, rather than a constant,
     * but that is too hideous to think about here.  Also note that
     * applications that really depend on knowing what region they are
     * leaving from should probably back their own start-point up,
     * rather than depending on it here, but it isn't much trouble
     * here.
     */
    ss.box_start = ss.model_start = ap->a_ray.r_min;
    ss.box_end = ss.model_end = ap->a_ray.r_max;

    if (ss.box_start < BACKING_DIST)
	ss.box_start = BACKING_DIST; /* Only look a little bit behind */

    ss.lastcut = CUTTER_NULL;
    ss.old_status = (struct rt_shootray_status *)NULL;
    ss.curcut = &ap->a_rt_i->i->rti_CutHead;

    if (ss.curcut->cut_type == CUT_CUTNODE || ss.curcut->cut_type == CUT_BOXNODE) {
	ss.lastcell = ss.curcut;
	VMOVE(ss.curmin, rtip->mdl_min);
	VMOVE(ss.curmax, rtip->mdl_max);
    }

    shoot_setup_status(&ss, ap);

    /*
     * While the ray remains inside model space, push from box to box
     * until ray emerges from model space again (or first hit is
     * found, if user is impatient).  It is vitally important to
     * always stay within the model RPP, or the space partitioning tree
     * will pick wrong boxes & miss them.
     */
    while ((cutp = rt_advance_to_next_cell(&ss)) != CUTTER_NULL) {
	if (debug_shoot) {
	    rt_pr_cut(cutp, 0);
	}
	if (--n <= 0) return cutp;

	/* Push ray onwards to next box */
	ss.box_start = ss.box_end;
    }
    return CUTTER_NULL;
}


void
rt_zero_res_stats(struct resource *resp)
{
    RT_CK_RESOURCE(resp);

    resp->re_nshootray = 0;
    resp->re_nmiss_model = 0;

    resp->re_shots = 0;
    resp->re_shot_hit = 0;
    resp->re_shot_miss = 0;

    resp->re_prune_solrpp = 0;

    resp->re_ndup = 0;
    resp->re_nempty_cells = 0;

    resp->re_piece_shots = 0;
    resp->re_piece_shot_hit = 0;
    resp->re_piece_shot_miss = 0;
    resp->re_piece_ndup = 0;
}


void
rt_add_res_stats(register struct rt_i *rtip, register struct resource *resp)
{
    RT_CK_RTI(rtip);

    if (!resp) {
	resp = &rt_uniresource;
    }
    RT_CK_RESOURCE(resp);

    rtip->stats.rti_nrays += resp->re_nshootray;
    rtip->stats.nmiss_model += resp->re_nmiss_model;

    rtip->stats.nshots += resp->re_shots + resp->re_piece_shots;
    rtip->stats.nhits += resp->re_shot_hit + resp->re_piece_shot_hit;
    rtip->stats.nmiss += resp->re_shot_miss + resp->re_piece_shot_miss;

    rtip->stats.nmiss_solid += resp->re_prune_solrpp;

    rtip->stats.ndup += resp->re_ndup + resp->re_piece_ndup;
    rtip->stats.nempty_cells += resp->re_nempty_cells;

    /* Zero out resource totals, so repeated calls are not harmful */
    rt_zero_res_stats(resp);
}

static int
rt_shootray_simple_hit(struct application *a, struct partition *PartHeadp, struct seg *UNUSED(s))
{
    struct partition *p = NULL, *c = NULL, *pp;

    for (pp = PartHeadp->pt_forw; pp != PartHeadp; pp = pp->pt_forw) {
	if (p) {
	    BU_ALLOC(c->pt_forw, struct partition);
	    c->pt_forw->pt_back = c;
	    c = c->pt_forw;
	} else {
	    BU_ALLOC(p, struct partition);
	    c = p;
	    c->pt_forw = NULL;
	    c->pt_back = NULL;
	}
	/* partial deep copy of  the partition */
	c->pt_magic = pp->pt_magic;
	c->pt_inseg = NULL;

	BU_ALLOC(c->pt_inhit, struct hit);
	c->pt_inhit->hit_magic = pp->pt_inhit->hit_magic;
	c->pt_inhit->hit_dist = pp->pt_inhit->hit_dist;
	c->pt_inhit->hit_surfno = pp->pt_inhit->hit_surfno;
	c->pt_outseg = NULL;

	BU_ALLOC(c->pt_outhit, struct hit);
	c->pt_outhit->hit_magic = pp->pt_outhit->hit_magic;
	c->pt_outhit->hit_dist = pp->pt_outhit->hit_dist;
	c->pt_outhit->hit_surfno = pp->pt_outhit->hit_surfno;
	c->pt_regionp = pp->pt_regionp;
	c->pt_inflip = pp->pt_inflip;
	c->pt_outflip = pp->pt_outflip;
	c->pt_overlap_reg = NULL;
    }
    a->a_uptr = p;
    return 0;
}

static int
rt_shootray_simple_miss(struct application *a)
{
    a->a_uptr = NULL;
    return 0;
}


struct partition *
rt_shootray_simple(struct application *a, point_t origin, vect_t direction)
{
    int (*hit)(struct application *, struct partition *, struct seg *);
    int (*miss)(struct application *);
    void (*logoverlap)(struct application *, const struct partition *, const struct bu_ptbl *, const struct partition *);

    hit = a->a_hit;
    miss = a->a_miss;
    logoverlap = a->a_logoverlap;

    a->a_logoverlap = rt_silent_logoverlap;
    a->a_hit = rt_shootray_simple_hit;
    a->a_miss = rt_shootray_simple_miss;
    VMOVE(a->a_ray.r_pt, origin);
    VMOVE(a->a_ray.r_dir, direction);
    rt_shootray(a);

    a->a_hit = hit;
    a->a_miss = miss;
    a->a_logoverlap = logoverlap;

    return (struct partition *)a->a_uptr;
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
