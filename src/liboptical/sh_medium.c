/*                     S H _ M E D I U M . C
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
/** @file liboptical/sh_medium.c
 *
 * Smoke, fire and haze.
 *
 * Other shaders draw the surface of a region.  This one draws what is inside,
 * from the fields of values that its objects offer (see rt/field.h).  The
 * first channel of an object is its density.  A channel with temperatures
 * makes hot places glow, whether or not they are dense.
 */

#include "common.h"

#include <math.h>
#include <string.h>

#include "bu/log.h"
#include "bu/magic.h"
#include "bu/malloc.h"
#include "bu/parallel.h"
#include "bu/parse.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "vmath.h"
#include "bn/mat.h"
#include "bn/rand.h"
#include "raytrace.h"
#include "rt/field.h"
#include "optical.h"
#include "optical/light.h"


#define MEDIUM_MAGIC 0x6d656469		/* "medi" */
#define CK_MEDIUM_SP(_p) BU_CKMAG(_p, MEDIUM_MAGIC, "medium_specific")

#define DENSITY_CHANNEL 0

#define METERS_PER_MM 0.001

/* Share of the light that is less than half a step of an 8-bit color */
#define INVISIBLE (0.5 / 255.0)

/* Light is looked up once for each of this many equal parts of a ray, or of
 * what can be seen along it, whichever is less */
#define LIGHT_SAMPLES 16

/* Kelvin from which on things glow visibly (Draper point) */
#define GLOW_START 798.0

/* Kelvin of the bright part of a sooty flame.  An optical depth of 1 that is
 * this hot glows with a red of 1. */
#define FLAME_KELVIN 1800.0


/* An object of the region that has a field */
struct medium_part {
    const struct soltab *stp;
    struct rt_field *field;
    int dense;				/* whether it has a density */
    int glows;				/* whether it has temperatures */
    size_t glow_channel;
};


/* How far a ray has come along one part */
struct medium_walk {
    struct rt_field_cursor *cursor;
    struct rt_field_span span;		/* at hand or ahead, INFINITY at the end */
};


/* A short piece of a ray, over which nothing changes much */
struct medium_step {
    double middle;			/* distance along the ray */
    point_t point;			/* the place there */
    double density;
    double depth;			/* optical depth if the density were 1 */
};


/* Rays towards lights start while another one is still on its way */
enum medium_ray {
    MEDIUM_VIEW_RAY = 0,
    MEDIUM_LIGHT_RAY,
    MEDIUM_RAY_KINDS
};


struct medium_specific {
    uint32_t magic;
    double dpm;				/* density per meter where the field is 1 */
    struct bu_vls glow;			/* name of the channel with temperatures */
    double kelvin;			/* temperature where that channel is 1 */
    double bright;			/* how strongly hot places glow */
    double glow_scale;			/* from what medium_planck() returns to colors */
    struct medium_part *parts;
    size_t part_count;
    struct medium_walk *walks[MAX_PSW][MEDIUM_RAY_KINDS];	/* by part */
};
#define MEDIUM_O(m) bu_offsetof(struct medium_specific, m)


static struct bu_structparse medium_parse[] = {
    {"%g", 1, "dpm",	MEDIUM_O(dpm),		BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%V", 1, "glow",	MEDIUM_O(glow),		BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%g", 1, "kelvin",	MEDIUM_O(kelvin),	BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"%g", 1, "bright",	MEDIUM_O(bright),	BU_STRUCTPARSE_FUNC_NULL, NULL, NULL },
    {"",   0, (char *)0, 0,			BU_STRUCTPARSE_FUNC_NULL, NULL, NULL }
};


/* Wavelengths in meters that stand for red, green and blue */
static const double medium_wavelengths[3] = {612.0e-9, 549.0e-9, 465.0e-9};


/* Light that a hot body gives off, by Planck's law without its constant
 * factors.  Only ratios of what this returns mean something. */
static double
medium_planck(double wavelength, double kelvin)
{
    static const double second_radiation_constant = 1.438777e-2;	/* meter kelvin */

    return 1.0 / (pow(wavelength, 5.0) *
	    expm1(second_radiation_constant / (wavelength * kelvin)));
}


static void
medium_free(void *cp)
{
    struct medium_specific *medium = (struct medium_specific *)cp;
    size_t cpu, kind, i;

    CK_MEDIUM_SP(medium);
    for (cpu = 0; cpu < MAX_PSW; cpu++) {
	for (kind = 0; kind < MEDIUM_RAY_KINDS; kind++) {
	    struct medium_walk *walks = medium->walks[cpu][kind];
	    if (!walks)
		continue;
	    for (i = 0; i < medium->part_count; i++)
		rt_field_cursor_close(walks[i].cursor);
	    bu_free(walks, "medium walks");
	}
    }
    for (i = 0; i < medium->part_count; i++)
	rt_field_destroy(medium->parts[i].field);
    if (medium->parts)
	bu_free(medium->parts, "medium parts");
    bu_vls_free(&medium->glow);
    medium->magic = 0;
    bu_free(medium, "medium_specific");
}


static void
medium_print(struct region *rp, void *dp)
{
    bu_struct_print(rp->reg_name, medium_parse, (const char *)dp);
}


/* Add an object to the medium, unless it is an ordinary solid that only gives
 * the region its shape.  Returns 0 if the object cannot be used. */
static int
medium_add_part(struct medium_specific *medium, const struct soltab *stp,
	const struct region *rp, const struct rt_i *rtip)
{
    struct rt_db_internal intern;
    struct bu_vls messages = BU_VLS_INIT_ZERO;
    struct rt_field *field = NULL;
    enum rt_field_status status;
    struct medium_part *part;
    size_t i;

    for (i = 0; i < medium->part_count; i++) {
	if (medium->parts[i].stp == stp)
	    return 1;
    }

    if (rt_db_get_internal(&intern, stp->st_dp, rtip->rti_dbip,
	    stp->st_matp ? stp->st_matp : bn_mat_identity) < 0) {
	bu_log("medium(%s): could not read '%s'\n", rp->reg_name, stp->st_name);
	return 0;
    }
    status = rt_field_open(&field, &intern, rtip->rti_dbip, &messages);
    rt_db_free_internal(&intern);
    if (status != RT_FIELD_STATUS_OK && status != RT_FIELD_STATUS_UNSUPPORTED)
	bu_log("medium(%s): '%s': %s\n", rp->reg_name, stp->st_name, bu_vls_cstr(&messages));
    bu_vls_free(&messages);
    if (status != RT_FIELD_STATUS_OK)
	return status == RT_FIELD_STATUS_UNSUPPORTED;

    medium->parts = (struct medium_part *)bu_realloc(medium->parts,
	    (medium->part_count + 1) * sizeof(struct medium_part), "medium parts");
    part = &medium->parts[medium->part_count++];
    memset(part, 0, sizeof(struct medium_part));
    part->stp = stp;
    part->field = field;
    part->dense = 1;
    return 1;
}


/* Add the objects that a region is made of, but not those taken away from it.
 * Returns 0 if one of them cannot be used. */
static int
medium_add_parts(struct medium_specific *medium, const union tree *tp,
	const struct region *rp, const struct rt_i *rtip)
{
    switch (tp->tr_op) {
	case OP_SOLID:
	    return medium_add_part(medium, tp->tr_a.tu_stp, rp, rtip);
	case OP_SUBTRACT:
	    return medium_add_parts(medium, tp->tr_b.tb_left, rp, rtip);
	case OP_UNION:
	case OP_INTERSECT:
	case OP_XOR:
	    return medium_add_parts(medium, tp->tr_b.tb_left, rp, rtip) &&
		medium_add_parts(medium, tp->tr_b.tb_right, rp, rtip);
	default:
	    return 1;
    }
}


/* Look for a channel of single numbers by name.  Returns 0 if there is none.
 * Adds the names that there are to known. */
static int
medium_find_channel(const struct rt_field *field, const char *name, size_t *index, struct bu_vls *known)
{
    struct rt_field_channel channel;
    size_t i;

    for (i = 0; rt_field_channel_get(field, i, &channel) == RT_FIELD_STATUS_OK; i++) {
	if (channel.components != RT_FIELD_COMPONENTS_SCALAR)
	    continue;
	if (BU_STR_EQUAL(channel.name, name)) {
	    *index = i;
	    return 1;
	}
	bu_vls_printf(known, " '%s'", channel.name);
    }
    return 0;
}


/* Find the temperatures.  An object whose first channel holds them has no
 * density.  Returns 0 if there are none that could be used. */
static int
medium_setup_glow(struct medium_specific *medium, const struct region *rp)
{
    const char *glow = bu_vls_cstr(&medium->glow);
    struct bu_vls known = BU_VLS_INIT_ZERO;
    double highest = 0.0;
    int found = 0;
    size_t i;

    for (i = 0; i < medium->part_count; i++) {
	struct medium_part *part = &medium->parts[i];
	fastf_t majorant = 0.0;

	bu_vls_printf(&known, "\n\t%s:", part->stp->st_name);
	if (!medium_find_channel(part->field, glow, &part->glow_channel, &known))
	    continue;
	if (rt_field_scalar_majorant(part->field, part->glow_channel, &majorant) != RT_FIELD_STATUS_OK) {
	    bu_log("medium(%s): could not read '%s' of '%s'\n",
		    rp->reg_name, glow, part->stp->st_name);
	    bu_vls_free(&known);
	    return 0;
	}
	V_MAX(highest, majorant * medium->kelvin);
	part->glows = 1;
	part->dense = part->glow_channel != DENSITY_CHANNEL;
	found = 1;
    }
    if (!found)
	bu_log("medium(%s): there is no '%s' to glow, only%s\n",
		rp->reg_name, glow, bu_vls_cstr(&known));
    else if (highest < GLOW_START)
	bu_log("WARNING: medium(%s): '%s' reaches %g kelvin, but glowing starts at %g;"
		" set kelvin to the temperature where '%s' is 1\n",
		rp->reg_name, glow, highest, GLOW_START, glow);
    bu_vls_free(&known);

    medium->glow_scale = medium->bright /
	medium_planck(medium_wavelengths[0], FLAME_KELVIN);
    return found;
}


/* Returns 0 if what should be a density is something else */
static int
medium_check_density(const struct medium_specific *medium, const struct region *rp)
{
    size_t i;

    for (i = 0; i < medium->part_count; i++) {
	const struct medium_part *part = &medium->parts[i];
	struct rt_field_channel channel = {"", 0, RT_FIELD_SEMANTIC_UNSPECIFIED};

	if (part->dense &&
	    (rt_field_channel_get(part->field, DENSITY_CHANNEL, &channel) != RT_FIELD_STATUS_OK ||
	     channel.components != RT_FIELD_COMPONENTS_SCALAR ||
	     channel.semantic == RT_FIELD_SEMANTIC_SIGNED_DISTANCE)) {
	    bu_log("medium(%s): '%s' of '%s' is not a density\n",
		    rp->reg_name, channel.name, part->stp->st_name);
	    return 0;
	}
    }
    return 1;
}


/* Called once for each region that uses this shader */
static int
medium_setup(struct region *rp, struct bu_vls *matparm, void **dpp,
	const struct mfuncs *UNUSED(mfp), struct rt_i *rtip)
{
    struct medium_specific *medium;

    RT_CHECK_RTI(rtip);
    BU_CK_VLS(matparm);
    RT_CK_REGION(rp);

    BU_ALLOC(medium, struct medium_specific);
    medium->magic = MEDIUM_MAGIC;
    medium->dpm = 0.1;			/* the same as air */
    medium->kelvin = 1.0;
    medium->bright = 1.0;
    BU_VLS_INIT(&medium->glow);

    if (bu_struct_parse(matparm, medium_parse, (char *)medium, NULL) < 0 ||
	!medium_add_parts(medium, rp->reg_treetop, rp, rtip))
	goto unusable;
    if (!medium->part_count) {
	bu_log("medium(%s): the region has no object with a density inside, such as a vdb\n",
		rp->reg_name);
	goto unusable;
    }
    if (bu_vls_strlen(&medium->glow) && !medium_setup_glow(medium, rp))
	goto unusable;
    if (!medium_check_density(medium, rp))
	goto unusable;

    if (optical_debug & OPTICAL_DEBUG_SHADE)
	medium_print(rp, medium);
    rp->reg_transmit = 1;		/* lights may shine through */
    *dpp = medium;
    return 1;

unusable:
    medium_free(medium);
    return -1;
}


static struct medium_walk *
medium_walks(struct medium_specific *medium, const struct application *ap, enum medium_ray kind)
{
    struct medium_walk **walks = &medium->walks[ap->a_resource->re_cpu][kind];
    size_t i;

    if (*walks)
	return *walks;
    *walks = (struct medium_walk *)bu_calloc(medium->part_count,
	    sizeof(struct medium_walk), "medium walks");
    for (i = 0; i < medium->part_count; i++) {
	if (rt_field_cursor_open(medium->parts[i].field, &(*walks)[i].cursor) != RT_FIELD_STATUS_OK)
	    bu_bomb("medium: not enough memory to follow a ray\n");
    }
    return *walks;
}


static void
medium_next_span(struct medium_walk *walk)
{
    if (rt_field_cursor_next(walk->cursor, &walk->span) != RT_FIELD_STATUS_OK)
	walk->span.t0 = walk->span.t1 = INFINITY;
}


/* Set out along a ray */
static struct medium_walk *
medium_start(struct medium_specific *medium, const struct application *ap,
	enum medium_ray kind, const struct xray *ray)
{
    struct medium_walk *walks = medium_walks(medium, ap, kind);
    size_t i;

    for (i = 0; i < medium->part_count; i++) {
	/* Light passes through what only glows */
	const int matters = kind == MEDIUM_VIEW_RAY || medium->parts[i].dense;
	if (matters && rt_field_cursor_set_ray(walks[i].cursor, DENSITY_CHANNEL, ray) == RT_FIELD_STATUS_OK)
	    medium_next_span(&walks[i]);
	else
	    walks[i].span.t0 = walks[i].span.t1 = INFINITY;
    }
    return walks;
}


/* Take the next step along a ray, from t on.  Returns 0 at its end. */
static int
medium_next_step(const struct medium_specific *medium, struct medium_walk *walks,
	const struct xray *ray, double *t, struct medium_step *step)
{
    double length = INFINITY;
    double end = INFINITY;
    size_t i;

    /* Find the next stretch that lies within the same parts all along */
    while (length >= INFINITY) {
	end = INFINITY;
	for (i = 0; i < medium->part_count; i++) {
	    const struct rt_field_span *span = &walks[i].span;
	    while (span->t1 <= *t)
		medium_next_span(&walks[i]);
	    if (span->t0 <= *t) {
		V_MIN(end, span->t1);
		V_MIN(length, span->nominal_step);
	    } else {
		V_MIN(end, span->t0);
	    }
	}
	if (end >= INFINITY)
	    return 0;
	if (length >= INFINITY)
	    *t = end;
    }

    /* Split it evenly, so that no sliver is left at its end */
    length = (end - *t) / ceil((end - *t) / length);
    step->middle = *t + 0.5 * length;
    VJOIN1(step->point, ray->r_pt, step->middle, ray->r_dir);
    step->depth = medium->dpm * METERS_PER_MM * length;
    step->density = 0.0;
    for (i = 0; i < medium->part_count; i++) {
	fastf_t density;
	if (medium->parts[i].dense && walks[i].span.t0 <= step->middle &&
	    rt_field_sample_scalar(walks[i].cursor, DENSITY_CHANNEL,
		step->point, &density) == RT_FIELD_STATUS_OK)
	    step->density += FMAX(density, 0.0);
    }
    *t += length;
    return 1;
}


/* Share of the light that gets through the medium along a ray */
static double
medium_transmission(struct medium_specific *medium, const struct application *ap, const struct xray *ray)
{
    struct medium_walk *walks = medium_start(medium, ap, MEDIUM_LIGHT_RAY, ray);
    struct medium_step step;
    double through = 1.0;
    double t = ray->r_min;

    while (through > INVISIBLE && medium_next_step(medium, walks, ray, &t, &step))
	through *= exp(-step.density * step.depth);
    return through;
}


/* Color of the glow at a step, where it has an optical depth of 1 */
static void
medium_glow(const struct medium_specific *medium, const struct medium_walk *walks,
	const struct medium_step *step, vect_t color)
{
    double kelvin = 0.0;
    size_t i;

    /* Where objects overlap, the hottest one counts */
    for (i = 0; i < medium->part_count; i++) {
	fastf_t value;
	if (medium->parts[i].glows && walks[i].span.t0 <= step->middle &&
	    rt_field_sample_scalar(walks[i].cursor, medium->parts[i].glow_channel,
		step->point, &value) == RT_FIELD_STATUS_OK)
	    V_MAX(kelvin, value * medium->kelvin);
    }

    VSETALL(color, 0.0);
    if (kelvin < GLOW_START)
	return;
    for (i = 0; i < 3; i++)
	color[i] = medium->glow_scale * medium_planck(medium_wavelengths[i], kelvin);
}


/* Light that arrives at a point from everywhere, 1 where nothing dims it */
static void
medium_light(struct medium_specific *medium, struct application *ap,
	const struct shadework *swp, const point_t point, vect_t light)
{
    /* More ambient light than 1 leaves nothing for the others to add */
    const double rest = FMAX(1.0 - AmbientIntensity, 0.0);
    struct shadework sw = *swp;
    size_t i;

    /* There is no surface that could face away from a light */
    VMOVE(sw.sw_hit.hit_point, point);
    VSETALL(sw.sw_hit.hit_normal, 0.0);
    light_obs(ap, &sw, MFI_HIT);

    VSETALL(light, AmbientIntensity);
    for (i = 0; i < ap->a_rt_i->rti_nlights; i++) {
	const struct light_specific *lp = sw.sw_visible[i];
	double share;
	vect_t color;

	if (!lp)
	    continue;
	share = rest * sw.sw_lightfract[i] * lp->lt_fraction;
	/* A light without shadows passes through everything else.  The medium
	 * itself still dims it, as a solid is dark on the side that faces away. */
	if (!lp->lt_shadows) {
	    struct xray ray = ap->a_ray;
	    VMOVE(ray.r_pt, point);
	    VMOVE(ray.r_dir, &sw.sw_tolight[3*i]);
	    ray.r_min = 0.0;
	    ray.r_max = lp->lt_infinite ? INFINITY : DIST_PNT_PNT(lp->lt_pos, point);
	    share *= medium_transmission(medium, ap, &ray);
	}
	VELMUL(color, lp->lt_color, &sw.sw_intensity[3*i]);
	VJOIN1(light, light, share, color);
    }
}


/* Look along a ray through the medium.  Adds the light that comes from there
 * to color, and lowers through to what is left of the light from behind. */
static void
medium_look(struct medium_specific *medium, struct application *ap,
	const struct shadework *swp, const struct xray *ray, double *through, vect_t color)
{
    const double longest = (ray->r_max - ray->r_min) / LIGHT_SAMPLES;
    const int glows = bu_vls_strlen(&medium->glow) > 0;
    struct medium_walk *walks = medium_start(medium, ap, MEDIUM_VIEW_RAY, ray);
    double t = ray->r_min;
    int more = 1;

    while (more) {
	const double stretch_end = t + longest;
	double seen = 0.0;		/* of the smoke in this stretch */
	point_t lit = VINIT_ZERO;
	vect_t light;

	do {
	    struct medium_step step;
	    double lost, seen_here;

	    more = medium_next_step(medium, walks, ray, &t, &step);
	    if (!more)
		break;
	    lost = -expm1(-step.density * step.depth);
	    seen_here = *through * lost;
	    if (glows) {
		/* What glows farther back in this step is dimmed on the way */
		const double depth = ZERO(step.density) ? step.depth : lost / step.density;
		vect_t glow;
		medium_glow(medium, walks, &step, glow);
		VJOIN1(color, color, *through * depth, glow);
	    }
	    /* Pick one point of the stretch, by how much of it can be seen */
	    if (seen_here > 0.0) {
		seen += seen_here;
		if (bn_rand0to1(ap->a_resource->re_randptr) * seen <= seen_here)
		    VMOVE(lit, step.point);
	    }
	    *through *= 1.0 - lost;
	    more = *through > INVISIBLE;
	} while (more && seen < 1.0 / LIGHT_SAMPLES && t < stretch_end);
	if (seen <= 0.0)
	    continue;
	medium_light(medium, ap, swp, lit, light);
	VELMUL(light, light, swp->sw_color);
	VJOIN1(color, color, seen, light);
    }
}


/* What a ray looks for once it has come out of the medium */
struct medium_exit {
    const struct application *viewer;	/* who wants the color */
    const struct region *region;	/* that of the medium */
    int again;				/* whether the medium comes next */
    double in;
    double out;
};


static int
medium_exit_hit(struct application *ap, struct partition *head, struct seg *segs)
{
    struct medium_exit *ahead = (struct medium_exit *)ap->a_uptr;
    const struct application *viewer = ahead->viewer;
    struct partition *pp = head->pt_forw;

    /* Leave out what the ray has just come from */
    while (pp != head && pp->pt_outhit->hit_dist <= 2.0 * ap->a_rt_i->rti_tol.dist) {
	struct partition *past = pp;
	pp = pp->pt_forw;
	DEQUEUE_PT(past);
	FREE_PT(past, ap->a_resource);
    }

    if (pp != head && pp->pt_regionp == ahead->region) {
	ahead->again = 1;
	ahead->in = pp->pt_inhit->hit_dist;
	ahead->out = pp->pt_outhit->hit_dist;
	return 1;
    }

    /* The rest is up to the viewer */
    ap->a_hit = viewer->a_hit;
    ap->a_onehit = viewer->a_onehit;
    ap->a_uptr = viewer->a_uptr;
    return pp == head ? ap->a_miss(ap) : ap->a_hit(ap, head, segs);
}


/* Called for each place where a ray meets the region */
static int
medium_render(struct application *ap, const struct partition *pp, struct shadework *swp, void *dp)
{
    struct medium_specific *medium = (struct medium_specific *)dp;
    struct medium_exit ahead;
    struct application sub_ap;
    struct xray ray;
    double through = 1.0;
    vect_t color = VINIT_ZERO;

    RT_AP_CHECK(ap);
    RT_CHECK_PT(pp);
    CK_MEDIUM_SP(medium);

    swp->sw_refrac_index = 1.0;
    if (swp->sw_xmitonly > 1) {
	swp->sw_transmit = 1.0;
	return 1;	/* only the parameters are wanted */
    }

    ray = ap->a_ray;
    ray.r_min = FMAX(pp->pt_inhit->hit_dist, 0.0);
    ray.r_max = pp->pt_outhit->hit_dist;
    if (swp->sw_xmitonly) {
	swp->sw_transmit = medium_transmission(medium, ap, &ray);
	return 1;
    }

    ahead.viewer = ap;
    ahead.region = pp->pt_regionp;
    sub_ap = *ap;
    sub_ap.a_hit = medium_exit_hit;
    sub_ap.a_uptr = (void *)&ahead;
    sub_ap.a_purpose = "through a medium";
    /* Unless all is wanted, this region and the way into the next will do */
    if (sub_ap.a_onehit != 0)
	sub_ap.a_onehit = FMIN(sub_ap.a_onehit, -3);

    /* Smoke can come in many separate puffs.  Go through all of them here, as
     * rr_render() would give up after a few. */
    medium_look(medium, ap, swp, &ray, &through, color);
    while (through > INVISIBLE) {
	/* Start just before the way out, so that what touches it is ahead */
	const double start = ray.r_max - ap->a_rt_i->rti_tol.dist;

	VJOIN1(sub_ap.a_ray.r_pt, ray.r_pt, start, ray.r_dir);
	sub_ap.a_rbeam += start * sub_ap.a_diverge;
	ahead.again = 0;
	(void)rt_shootray(&sub_ap);
	if (!ahead.again) {
	    VJOIN1(color, color, through, sub_ap.a_color);
	    break;
	}
	VMOVE(ray.r_pt, sub_ap.a_ray.r_pt);
	ray.r_min = ahead.in;
	ray.r_max = ahead.out;
	medium_look(medium, ap, swp, &ray, &through, color);
    }

    VMOVE(swp->sw_color, color);
    swp->sw_transmit = 0.0;	/* what lies behind is in the color already */
    return 1;
}


struct mfuncs medium_mfuncs[] = {
    {MF_MAGIC,	"medium",	0,		MFI_HIT, MFF_PROC,
     medium_setup,	medium_render,	medium_print,	medium_free },

    {0,		(char *)0,	0,		0,	0,
     0,		0,		0,		0 }
};


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
