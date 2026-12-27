/*                        P R E P . C P P
 * BRL-CAD
 *
 * Copyright (c) 1990-2026 United States Government as represented by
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
/** @addtogroup ray */
/** @{ */
/** @file librt/prep.cpp
 *
 * Manage one-time preparations to be done before actual ray-tracing
 * can commence.
 *
 */

#include "common.h"

#include <string>
#include <algorithm>
#include <atomic>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <stdlib.h>
#include <stddef.h>
#include <math.h>
#include <string.h>
#include "bio.h"


#include "bu/parallel.h"
#include "vmath.h"
#include "bn.h"
#include "raytrace.h"
#include "bv/plot3.h"
#include "brep/defines.h"

#include "optical.h"
#include "optical/plastic.h"
#include "librt_private.h"


extern void rt_ck(struct rt_i *rtip);

static void rt_solid_bitfinder(union tree *treep, struct region *regp, struct resource *resp);


struct rt_brep_pack_scene_context {
    struct soltab **solids = NULL;
    const std::vector<size_t> *assigned = NULL;
    size_t count = 0;
    std::atomic<size_t> next = {0};
    std::atomic<size_t> used = {0};
    std::atomic<size_t> populated = {0};
};


/* A view-independent estimate of how often an orthographic ray can encounter
 * a solid.  For a uniformly distributed direction, projected box area is
 * proportional to dx*dy + dy*dz + dz*dx.  Using this as the scene-cache
 * weight favors packs on exposed, repeatedly shot solids without binding prep
 * state to one camera direction. */
static long double
rt_brep_pack_scene_weight(const struct soltab *stp)
{
    if (!stp)
	return 0.0L;
    const long double dx = std::max(0.0L,
	(long double)stp->st_max[X] - (long double)stp->st_min[X]);
    const long double dy = std::max(0.0L,
	(long double)stp->st_max[Y] - (long double)stp->st_min[Y]);
    const long double dz = std::max(0.0L,
	(long double)stp->st_max[Z] - (long double)stp->st_min[Z]);
    const long double weight = dx * dy + dy * dz + dz * dx;
    return std::isfinite(weight) && weight > 0.0L ? weight : 1.0L;
}


static void
rt_brep_pack_scene_worker(int UNUSED(cpu), void *data)
{
    rt_brep_pack_scene_context *context =
	static_cast<rt_brep_pack_scene_context *>(data);
    if (!context || !context->solids || !context->assigned)
	return;
    while (true) {
	const size_t index = context->next.fetch_add(1,
	    std::memory_order_relaxed);
	if (index >= context->count)
	    return;
	const size_t object_used = _rt_brep_routing_pack_cache_prepare(
	    context->solids[index], (*context->assigned)[index]);
	context->used.fetch_add(object_used, std::memory_order_relaxed);
	if (object_used)
	    context->populated.fetch_add(1, std::memory_order_relaxed);
    }
}


static int
rt_brep_surface_tree_depth_default(void)
{
    const char *setting = getenv("LIBRT_BREP_SURFACE_TREE_DEPTH");
    if (!setting || !setting[0])
	return RT_BREP_DEFAULT_SURFACE_TREE_DEPTH;

    char *end = NULL;
    const long requested = strtol(setting, &end, 10);
    if (!end || end == setting || end[0] || requested < 0 ||
	    requested > BREP_MAX_FT_DEPTH)
	return RT_BREP_DEFAULT_SURFACE_TREE_DEPTH;
    return (int)requested;
}


int RT_SEM_WORKER = BU_SEM_ID_RT_WORKER;
int RT_SEM_RESULTS = BU_SEM_ID_RT_RESULTS;
int RT_SEM_MODEL = BU_SEM_ID_RT_MODEL;
int RT_SEM_TREE0 = BU_SEM_ID_RT_TREE0;
int RT_SEM_TREE1 = BU_SEM_ID_RT_TREE1;
int RT_SEM_TREE2 = BU_SEM_ID_RT_TREE2;
int RT_SEM_TREE3 = BU_SEM_ID_RT_TREE3;


/* XXX Need rt_init_rtg(), rt_clean_rtg() */

/**
 * Allocate and zero-initialize the private internal state for an rt_i.
 */
struct rt_i_internal *
rt_i_internal_create(void)
{
    struct rt_i_internal *ip;
    BU_GET(ip, struct rt_i_internal);
    memset(ip, 0, sizeof(struct rt_i_internal));
    /* Keep the library default stable while allowing whole-application
     * shallow-tree qualification.  The selected value is copied into the
     * prepared-cache identity before any primitive is loaded. */
    ip->rti_brep_surface_tree_depth = rt_brep_surface_tree_depth_default();
    ip->brep_cache = _rt_brep_deferred_cache_create();

    for (int i=0; i < RT_DBNHASH; i++) {
	BU_LIST_INIT(&(ip->rti_solidheads[i]));
    }

    /* list of invisible light regions to be deleted after light_init() */
    bu_ptbl_init(&ip->delete_regs, 8, "rt_i delete regions list");

    VSETALL(ip->rti_inf_box.bn.bn_min, -0.1);
    VSETALL(ip->rti_inf_box.bn.bn_max,  0.1);
    ip->rti_inf_box.bn.bn_type = CUT_BOXNODE;

    return ip;
}

/**
 * Release the private internal state for an rt_i.  All dynamic fields
 * inside rt_i_internal must have been freed by rt_clean() before this
 * is called (rt_i_destroy() guarantees that ordering).
 */
void
rt_i_internal_destroy(struct rt_i_internal *i)
{
    if (!i)
	return;

    _rt_brep_deferred_cache_destroy(i->brep_cache);
    bu_ptbl_free(&i->delete_regs);

    BU_PUT(i, struct rt_i_internal);
}

/**
 * Return a pointer to the idx-th active-solid list head in rtip.
 * Used by RT_VISIT_ALL_SOLTABS_START and any caller that needs to
 * iterate over prepared solids without accessing rt_i_internal directly.
 */
struct bu_list *
rt_solidhead_ptr(struct rt_i *rtip, int idx)
{
    RT_CK_RTI(rtip);
    return &(rtip->i->rti_solidheads[idx]);
}

void
rt_i_init(struct rt_i *rtip, struct db_i *dbip)
{
    RT_CK_DBI(dbip);

    rtip->rti_magic = RTI_MAGIC;

    /* Allocate private internal state */
    rtip->i = rt_i_internal_create();

    BU_LIST_INIT(&rtip->HeadRegion);

    rtip->rti_dbip = db_clone_dbi(dbip, (long *)rtip);
    rtip->needprep = 1;

    /* This table is used for discovering the per-cpu resource structures */
    bu_ptbl_init(&rtip->rti_resources, MAX_PSW, "rti_resources ptbl");
    bu_ptbl_trunc(&rtip->rti_resources, MAX_PSW); /* Make 'em all available */

    rt_uniresource.re_magic = RESOURCE_MAGIC;

    /* Zero-initialize user data and clbk */
    rtip->rti_gettrees_clbk = NULL;
    rtip->rti_udata = NULL;

    VSETALL(rtip->mdl_min,  INFINITY);
    VSETALL(rtip->mdl_max, -INFINITY);

    /* XXX These defaults need to be improved */
    rtip->rti_tol.magic = BN_TOL_MAGIC;
    rtip->rti_tol.dist = 0.0005;
    rtip->rti_tol.dist_sq = rtip->rti_tol.dist * rtip->rti_tol.dist;
    rtip->rti_tol.perp = 1e-6;
    rtip->rti_tol.para = 1 - rtip->rti_tol.perp;

    rtip->rti_ttol.magic = BG_TESS_TOL_MAGIC;
    rtip->rti_ttol.abs = 0.0;
    rtip->rti_ttol.rel = 0.01;
    rtip->rti_ttol.norm = 0;

    /* This sets the space partitioning algorithm to Mike's original
     * non-uniform binary space partitioning tree.
     */
    rtip->rti_space_partition = RT_PART_NUBSPT;

    /*
     * Zero the solid instancing counters in dbip database instance.
     * Done here because the same dbip could be used by multiple
     * rti's, and rt_gettrees() can be called multiple times on this
     * one rtip.
     *
     * There is a race (collision!) here on d_uses if rt_gettrees() is
     * called on another rtip of the same dbip before this rtip is
     * done with all its treewalking.
     */
    {
	struct directory *dp;
	FOR_ALL_DIRECTORY_START(dp, rtip->rti_dbip)
	    dp->d_uses = 0;
	FOR_ALL_DIRECTORY_END;
    }
}

/**
 * Given a db_i database instance, create an rt_i instance.  If caller
 * just called db_open, they need to do a db_close(), because we have
 * cloned our own instance of the db_i.
 */
struct rt_i *
rt_i_create(struct db_i *dbip)
{
    RT_CK_DBI(dbip);
    struct rt_i *rtip = NULL;
    BU_ALLOC(rtip, struct rt_i);
    rt_i_init(rtip, dbip);
    return rtip;
}

struct rt_i *
rt_new_rti(struct db_i *dbip)
{
    return rt_i_create(dbip);
}

/**
 * Release all the dynamic storage acquired by rt_dirbuild() and any
 * subsequent ray-tracing operations.
 *
 * Any PARALLEL resource structures are freed by rt_clean().  Note
 * that the rt_g structure needs to be cleaned separately.
 */
void
rt_i_clear(struct rt_i *rtip)
{
    RT_CK_RTI(rtip);

    rt_clean(rtip);

    db_close_client(rtip->rti_dbip, (long *)rtip);
    rtip->rti_dbip = (struct db_i *)NULL;

    /* Freeing the actual resource structures' memory is the app's job */
    bu_ptbl_free(&rtip->rti_resources);

    rt_i_internal_destroy(rtip->i);
    rtip->i = NULL;
}

void
rt_i_destroy(struct rt_i *rtip)
{
    rt_i_clear(rtip);
    bu_free((char *)rtip, "struct rt_i");
}

void
rt_free_rti(struct rt_i *rtip)
{
    rt_i_destroy(rtip);
}

/**
 * This routine should be called just before the first call to
 * rt_shootray().  It should only be called ONCE per execution, unless
 * rt_clean() is called in between.
 *
 * Because this can be called from rt_shootray(), it may potentially
 * be called ncpu times, hence the critical section.
 */
void
rt_prep_parallel(struct rt_i *rtip, int ncpu)
{
    struct region *regp;
    struct soltab *stp;
    int i;
    struct resource prep_res = RT_RESOURCE_INIT_ZERO;
    struct resource *resp = &prep_res;
    vect_t diag;

    RT_CK_RTI(rtip);

    if (RT_G_DEBUG&RT_DEBUG_REGIONS) bu_log("rt_prep_parallel(%s, %d, ncpu=%d) START\n",
					 rtip->rti_dbip->dbi_filename,
					 rtip->rti_dbip->i->dbi_uses, ncpu);

    bu_semaphore_acquire(RT_SEM_RESULTS);	/* start critical section */

    if (!rtip->needprep) {
	bu_log("WARNING: rt_prep_parallel(%s, %d) invoked a second time, ignored",
	       rtip->rti_dbip->dbi_filename,
	       rtip->rti_dbip->i->dbi_uses);
	bu_semaphore_release(RT_SEM_RESULTS);
	return;
    }

    if (rtip->stats.nsolids <= 0) {
	if (rtip->i->rti_air_discards > 0) {
	    bu_log("rt_prep_parallel(%s, %d): %zu primitives discarded due to air regions\n",
		   rtip->rti_dbip->dbi_filename,
		   rtip->rti_dbip->i->dbi_uses,
		   rtip->i->rti_air_discards);
	}
	bu_log("rt_prep_parallel:  no primitives left to prep\n");
	rtip->needprep = 0;		/* rt_gettrees left us nothing */
	bu_semaphore_release(RT_SEM_RESULTS);
	return;
    }

    if (rtip->stats.nregions <= 0) {
	bu_log("rt_prep_parallel:  no regions left to prep\n");
	rtip->needprep = 0;		/* rt_gettrees left us nothing */
	bu_semaphore_release(RT_SEM_RESULTS);
	return;
    }

    /* In case everything is a halfspace, set a minimum space */
    if (rtip->mdl_min[X] >= INFINITY) {
	bu_log("All primitives are halfspaces, setting minimum\n");
	VSETALL(rtip->mdl_min, -1);
    }
    if (rtip->mdl_max[X] <= -INFINITY) {
	bu_log("All primitives are halfspaces, setting maximum\n");
	VSETALL(rtip->mdl_max, 1);
    }

    /*
     * Enlarge the model RPP just slightly, to avoid nasty effects
     * with a solid's face being exactly on the edge
     */
    rtip->mdl_min[X] = floor(rtip->mdl_min[X]);
    rtip->mdl_min[Y] = floor(rtip->mdl_min[Y]);
    rtip->mdl_min[Z] = floor(rtip->mdl_min[Z]);
    rtip->mdl_max[X] = ceil(rtip->mdl_max[X]);
    rtip->mdl_max[Y] = ceil(rtip->mdl_max[Y]);
    rtip->mdl_max[Z] = ceil(rtip->mdl_max[Z]);

    /* Compute radius of a model bounding sphere */
    VSUB2(diag, rtip->mdl_max, rtip->mdl_min);
    rtip->rti_radius = 0.5 * MAGNITUDE(diag);

    /* Init and check our resource struct. */
    rt_init_resource(resp, 0, NULL);
    RT_CK_RESOURCE(resp);

    /* Build array of region pointers indexed by reg_bit.  Optimize
     * each region's expression tree.  Set this region's bit in the
     * bit vector of every solid contained in the subtree.
     */
    rtip->i->Regions = (struct region **)bu_calloc(rtip->stats.nregions, sizeof(struct region *), "rtip->i->Regions[]");

    if (RT_G_DEBUG&RT_DEBUG_REGIONS)
	bu_log("rt_prep_parallel(%s, %d) about to optimize regions\n",
	       rtip->rti_dbip->dbi_filename,
	       rtip->rti_dbip->i->dbi_uses);

    for (BU_LIST_FOR(regp, region, &(rtip->HeadRegion))) {
	/* Ensure bit numbers are unique */
	BU_ASSERT(rtip->i->Regions[regp->reg_bit] == REGION_NULL);
	rtip->i->Regions[regp->reg_bit] = regp;
	rt_optim_tree(regp->reg_treetop, resp);
	rt_solid_bitfinder(regp->reg_treetop, regp, resp);

	if (RT_G_DEBUG&RT_DEBUG_REGIONS) {
	    db_ck_tree(regp->reg_treetop);
	    rt_pr_region(regp);
	}
    }

    if (RT_G_DEBUG&RT_DEBUG_REGIONS) {
	bu_log("rt_prep_parallel() printing primitives' region pointers\n");
	RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	    bu_log("solid %s ", stp->st_name);
	    bu_pr_ptbl("st_regions", &stp->st_regions, 1);
	} RT_VISIT_ALL_SOLTABS_END;
    }

    /* Space for array of soltab pointers indexed by solid bit number.
     * Include enough extra space for an extra bitv_t's worth of bits,
     * to handle round-up.
     */
    rtip->i->rti_Solids =
	(struct soltab **)bu_calloc(rtip->stats.nsolids + (1<<BU_BITV_SHIFT),
				    sizeof(struct soltab *),
				    "rtip->i->rti_Solids[]");
    /*
     * Build array of solid table pointers indexed by solid ID.  Last
     * element for each kind will be found in
     * rti_sol_by_type[id][rti_nsol_by_type[id]-1]
     */
    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	/* Ensure bit numbers are unique */
	struct soltab **ssp = &rtip->i->rti_Solids[stp->st_bit];
	if (*ssp != SOLTAB_NULL) {
	    bu_log("rti_Solids[%ld] is non-empty! rtip=%p\n", stp->st_bit, (void *)rtip);
	    bu_log("Existing entry is (st_rtip=%p):\n", (void *)(*ssp)->st_rtip);
	    rt_pr_soltab(*ssp);
	    bu_log("2nd soltab also claiming that bit is (st_rtip=%p):\n", (void *)stp->st_rtip);
	    rt_pr_soltab(stp);
	}
	BU_ASSERT(*ssp == SOLTAB_NULL);
	*ssp = stp;
	rtip->i->rti_nsol_by_type[stp->st_id]++;
    } RT_VISIT_ALL_SOLTABS_END;

    /* Find solid type with maximum length (for rt_shootray) */
    rtip->i->rti_maxsol_by_type = 0;
    for (i=0; i <= ID_MAX_SOLID; i++) {
	if (rtip->i->rti_nsol_by_type[i] > rtip->i->rti_maxsol_by_type) {
	    rtip->i->rti_maxsol_by_type = rtip->i->rti_nsol_by_type[i];
	}
    }
    /* Malloc the storage and zero the counts */
    for (i=0; i <= ID_MAX_SOLID; i++) {
	if (rtip->i->rti_nsol_by_type[i] <= 0)
	    continue;
	rtip->i->rti_sol_by_type[i] = (struct soltab **)bu_calloc(rtip->i->rti_nsol_by_type[i], sizeof(struct soltab *), "rti_sol_by_type[]");
	rtip->i->rti_nsol_by_type[i] = 0;
    }
    /* Fill in the array and rebuild the count (aka index) */
    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	int id;
	id = stp->st_id;
	rtip->i->rti_sol_by_type[id][rtip->i->rti_nsol_by_type[id]++] = stp;
    } RT_VISIT_ALL_SOLTABS_END;

    /* Cell/span packs accelerate the selective BREP router, but applying a
     * byte allowance independently during primitive prep made retained memory
     * and construction work grow with object count.  At this point the whole
     * scene is known.  Divide one scene-wide allowance deterministically among
     * its B-Reps, capped by each object's eligible pack bytes, and build only
     * those immutable accelerators.  The packless fixed-workspace route remains
     * authoritative whenever a share is zero or exhausted. */
    const size_t brep_count = rtip->i->rti_nsol_by_type[ID_BREP];
    if (brep_count) {
	const size_t scene_budget = _rt_brep_routing_pack_cache_budget();
	std::vector<size_t> required(brep_count, 0);
	std::vector<size_t> assigned(brep_count, 0);
	std::vector<long double> weight(brep_count, 0.0L);
	std::vector<size_t> active;
	active.reserve(brep_count);
	for (size_t index = 0; index < brep_count; ++index) {
	    required[index] = _rt_brep_routing_pack_cache_required(
		rtip->i->rti_sol_by_type[ID_BREP][index]);
	    if (required[index]) {
		weight[index] = rt_brep_pack_scene_weight(
		    rtip->i->rti_sol_by_type[ID_BREP][index]);
		active.push_back(index);
	    }
	}
	size_t remaining = scene_budget;
	/* Weighted water filling preserves the hard scene bound and fully funds
	 * inexpensive objects, but gives the remaining bytes in proportion to
	 * direction-independent projected exposure instead of assigning every
	 * large object the same mostly ineffective prefix. */
	while (remaining && !active.empty()) {
	    long double total_weight = 0.0L;
	    for (size_t index : active)
		total_weight += weight[index];
	    if (!(total_weight > 0.0L) || !std::isfinite(total_weight)) {
		for (size_t index : active)
		    weight[index] = 1.0L;
		total_weight = (long double)active.size();
	    }

	    std::vector<size_t> still_active;
	    still_active.reserve(active.size());
	    bool capped = false;
	    const size_t round_budget = remaining;
	    for (size_t index : active) {
		const long double exact_share =
		    (weight[index] / total_weight) *
		    (long double)round_budget;
		const size_t share = exact_share >= (long double)SIZE_MAX ?
		    SIZE_MAX : (size_t)exact_share;
		/* The exact shares sum to round_budget, but explicitly guard the
		 * subtraction against platforms where long double has only double
		 * precision at size_t-scale budgets. */
		if (required[index] <= share && required[index] <= remaining) {
		    assigned[index] = required[index];
		    remaining -= required[index];
		    capped = true;
		} else {
		    still_active.push_back(index);
		}
	    }
	    active.swap(still_active);
	    if (capped)
		continue;

	    struct weighted_remainder {
		size_t index;
		long double fraction;
	    };
	    std::vector<weighted_remainder> remainders;
	    remainders.reserve(active.size());
	    size_t distributed = 0;
	    for (size_t index : active) {
		const long double exact_share =
		    (weight[index] / total_weight) *
		    (long double)round_budget;
		size_t share = std::min(required[index],
		    exact_share >= (long double)SIZE_MAX ? SIZE_MAX :
		    (size_t)exact_share);
		if (share > remaining - distributed)
		    share = remaining - distributed;
		assigned[index] = share;
		distributed += share;
		remainders.push_back({index, exact_share - (long double)share});
	    }
	    size_t extra = remaining - distributed;
	    std::stable_sort(remainders.begin(), remainders.end(),
		[](const weighted_remainder &first,
		    const weighted_remainder &second) {
		    return first.fraction > second.fraction;
		});
	    for (size_t offset = 0; extra && offset < remainders.size();
		    ++offset) {
		const size_t index = remainders[offset].index;
		if (assigned[index] < required[index]) {
		    ++assigned[index];
		    --extra;
		}
	    }
	    remaining = extra;
	    break;
	}
	if (getenv("LIBRT_BREP_PREP_PROFILE")) {
	    for (size_t index = 0; index < brep_count; ++index) {
		const struct soltab *brep_stp =
		    rtip->i->rti_sol_by_type[ID_BREP][index];
		bu_log("BREP routing pack scene object: index=%llu name=%s "
		    "required=%llu assigned=%llu weight=%.17g "
		    "minimum=(%.17g,%.17g,%.17g) "
		    "maximum=(%.17g,%.17g,%.17g)\n",
		    (unsigned long long)index,
		    brep_stp && brep_stp->st_name ? brep_stp->st_name :
			"(unnamed)",
		    (unsigned long long)required[index],
		    (unsigned long long)assigned[index],
		    static_cast<double>(weight[index]),
		    brep_stp ? brep_stp->st_min[X] : 0.0,
		    brep_stp ? brep_stp->st_min[Y] : 0.0,
		    brep_stp ? brep_stp->st_min[Z] : 0.0,
		    brep_stp ? brep_stp->st_max[X] : 0.0,
		    brep_stp ? brep_stp->st_max[Y] : 0.0,
		    brep_stp ? brep_stp->st_max[Z] : 0.0);
	    }
	}

	rt_brep_pack_scene_context pack_context;
	pack_context.solids = rtip->i->rti_sol_by_type[ID_BREP];
	pack_context.assigned = &assigned;
	pack_context.count = brep_count;
	if (brep_count > 1 && ncpu > 1)
	    bu_parallel(rt_brep_pack_scene_worker, ncpu, &pack_context);
	else
	    rt_brep_pack_scene_worker(0, &pack_context);
	const size_t used = pack_context.used.load(std::memory_order_relaxed);
	const size_t populated =
	    pack_context.populated.load(std::memory_order_relaxed);
	if (getenv("LIBRT_BREP_PREP_PROFILE"))
	    bu_log("BREP routing pack scene cache: budget=%llu used=%llu "
		"objects=%llu populated=%llu\n",
		(unsigned long long)scene_budget,
		(unsigned long long)used,
		(unsigned long long)brep_count,
		(unsigned long long)populated);
    }
    if (RT_G_DEBUG & (RT_DEBUG_DB|RT_DEBUG_SOLIDS)) {
	bu_log("rt_prep_parallel(%s, %d) printing number of primitives by type\n",
	       rtip->rti_dbip->dbi_filename,
	       rtip->rti_dbip->i->dbi_uses);
	for (i=1; i <= ID_MAX_SOLID; i++) {
	    bu_log("%5zu %s (%d)\n", rtip->i->rti_nsol_by_type[i], OBJ[i].ft_name, i);
	}
    }

    /* If region-id expression file exists, process it */
    rt_regionfix(rtip);

    /* For plotting, compute a slight enlargement of the model RPP, to
     * allow room for rays clipped to the model RPP to be depicted.
     * Always do this, because application debugging may use it too.
     */
    {
	fastf_t f, diff;

	diff = (rtip->mdl_max[X] - rtip->mdl_min[X]);
	f = (rtip->mdl_max[Y] - rtip->mdl_min[Y]);
	if (f > diff)
	    diff = f;

	f = (rtip->mdl_max[Z] - rtip->mdl_min[Z]);
	if (f > diff)
	    diff = f;

	/* 10% expansion of box */
	diff *= 0.1;

	rtip->rti_pmin[0] = rtip->mdl_min[0] - diff;
	rtip->rti_pmin[1] = rtip->mdl_min[1] - diff;
	rtip->rti_pmin[2] = rtip->mdl_min[2] - diff;
	rtip->rti_pmax[0] = rtip->mdl_max[0] + diff;
	rtip->rti_pmax[1] = rtip->mdl_max[1] + diff;
	rtip->rti_pmax[2] = rtip->mdl_max[2] + diff;
    }

    /*
     * Partition space
     *
     * Multiple CPUs can be used here.
     */
    for (i=1; i<=CUT_MAXIMUM; i++) rtip->stats.rti_ncut_by_type[i] = 0;
    rt_cut_it(rtip, ncpu);

    /* Release storage used for bounding RPPs of solid "pieces" */
    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	if (stp->st_piece_rpps) {
	    bu_free((char *)stp->st_piece_rpps, "st_piece_rpps[]");
	    stp->st_piece_rpps = NULL;
	}
    } RT_VISIT_ALL_SOLTABS_END;

    /* Plot bounding RPPs */
    if ((RT_G_DEBUG&RT_DEBUG_PL_BOX)) {
	FILE *plotfp;

	plotfp = fopen("rtrpp.plot3", "wb");
	if (plotfp != NULL) {
	    /* Plot solid bounding boxes, in white */
	    pl_color(plotfp, 255, 255, 255);
	    rt_plot_all_bboxes(plotfp, rtip);
	    (void)fclose(plotfp);
	}
    }

    /* Plot solid outlines */
    if ((RT_G_DEBUG&RT_DEBUG_PL_SOLIDS)) {
	FILE *plotfp;

	plotfp = fopen("rtsolids.plot3", "wb");
	if (plotfp != NULL) {
	    rt_plot_all_solids(plotfp, rtip);
	    (void)fclose(plotfp);
	}
    }
    rtip->needprep = 0;		/* prep is done */
    rt_clean_resource_basic(NULL, resp);
    bu_semaphore_release(RT_SEM_RESULTS);	/* end critical section */

    if (RT_G_DEBUG&RT_DEBUG_REGIONS) {
	bu_log("rt_prep_parallel(%s, %d, ncpu=%d) FINISH\n",
	       rtip->rti_dbip->dbi_filename,
	       rtip->rti_dbip->i->dbi_uses, ncpu);
    }
}


/**
 * Compatibility stub.  Only uses 1 CPU.
 */
void
rt_prep(struct rt_i *rtip)
{
    RT_CK_RTI(rtip);
    rt_prep_parallel(rtip, 1);
}


#ifdef USE_OPENCL
static void
rt_btree_translate(struct rt_i *rtip, struct soltab **primitives, struct bit_tree *btp, size_t start, size_t end, const long n_primitives)
{
    size_t i;
    long j;
    unsigned uop, st_bit;

    RT_CK_RTI(rtip);

    for (i=start; i<end; i++) {
	uop = btp[i].val & 7;
	if (uop == UOP_SOLID) {
	    st_bit = btp[i].val >> 3;
	    for (j = 0; j < n_primitives; j++) {
		if (st_bit == primitives[j]->st_bit) {
		    btp[i].val = (rtip->i->rti_Solids[j]->st_bit << 3) | UOP_SOLID;
		    break;
		}
	    }
	}
    }
}


static void
build_regions_table(cl_uint *regions_table, struct bit_tree *btp, size_t start, size_t end, const long n_primitives, const size_t n_regions, const long reg_id)
{
    size_t i;
    unsigned uop, st_bit;
    unsigned rt_index;

    rt_index = n_regions/32 + 1;
    for (i=start; i<end; i++) {
	uop = btp[i].val & 7;
	if (uop == UOP_SOLID) {
	    st_bit = btp[i].val >> 3;
	    if (st_bit < n_primitives) {
		regions_table[st_bit * rt_index + (reg_id >> 5)] |= 1 << (reg_id & 31);
	    }
	}
    }
}


void
clt_prep(struct rt_i *rtip)
{
    struct soltab *stp;
    long i;

    struct soltab **primitives;
    long n_primitives;
    size_t n_regions;

    RT_CK_RTI(rtip);

    n_primitives = rtip->stats.nsolids+1;
    primitives = (struct soltab **)bu_calloc(n_primitives,
					     sizeof(struct soltab *), "primitives");

    i = 0;
    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	/* Ignore "dead" solids in the list.  (They failed prep) */
	if (stp->st_aradius <= 0)
	    continue;
	/* Infinite solids make the BVH construction explode. */
	if (stp->st_aradius >= INFINITY)
	    continue;

	primitives[i++] = stp;
    } RT_VISIT_ALL_SOLTABS_END;

    n_primitives = i;

    if (n_primitives != 0) {
	/* Build BVH tree for primitives */
	cl_int total_nodes = 0;
	struct clt_linear_bvh_node *nodes;
	long *ordered_prims;
	fastf_t *centroids;
	fastf_t *bounds;

	centroids = (fastf_t*)bu_calloc(n_primitives, sizeof(fastf_t)*3, "centroids");
	for (i=0; i<n_primitives; i++) {
	    const struct soltab *primitive = primitives[i];
	    VMOVE(&centroids[i*3], primitive->st_center);
	}
	bounds = (fastf_t*)bu_calloc(n_primitives, sizeof(fastf_t)*6, "bounds");
	for (i=0; i<n_primitives; i++) {
	    const struct soltab *primitive = primitives[i];
	    VMOVE(&bounds[i*6+0], primitive->st_min);
	    VMOVE(&bounds[i*6+3], primitive->st_max);
	}

	ordered_prims = NULL;
	nodes = NULL;
	clt_linear_bvh_create(n_primitives, &nodes, &ordered_prims, centroids, bounds,
			      &total_nodes);

	bu_free(bounds, "bounds");
	bu_free(centroids, "centroids");

	clt_db_store_bvh(total_nodes, nodes);
	bu_free(nodes, "nodes");

	if (ordered_prims) {
	    struct soltab **ordered_primitives;

	    ordered_primitives = (struct soltab **)bu_calloc(n_primitives,
							     sizeof(struct soltab *),
							     "ordered primitives");
	    for (i=0; i<n_primitives; i++) {
		ordered_primitives[i] = primitives[ordered_prims[i]];
	    }
	    bu_free(ordered_prims, "ordered prims");
	    bu_free(primitives, "primitives");
	    primitives = ordered_primitives;
	}

	clt_db_store(n_primitives, primitives);

	n_regions = rtip->stats.nregions;

	if (n_regions != 0) {
	    /* Build boolean regions */
	    struct region *regp;
	    struct cl_bool_region *regions;
	    struct cl_region *mtls;
	    struct bit_tree *btree;
	    cl_uint *regions_table;
	    size_t sz_regions_table;
	    size_t sz_btree_array;
	    size_t len;

	    regions = (struct cl_bool_region*)bu_calloc(n_regions, sizeof(*regions), "regions");
	    mtls = (struct cl_region*)bu_calloc(n_regions, sizeof(*mtls), "mtls");

	    /* Determine the size of all trees to build one array containing
	     * the bit trees from all regions.
	     */
	    sz_btree_array = 0;

	    i = 0;
	    for (BU_LIST_FOR(regp, region, &(rtip->HeadRegion))) {
		const struct mfuncs *mfp;
		const cl_float unset[3] = {1.0f, 1.0f, 1.0f};

		RT_CK_REGION(regp);

		len = 0;
		rt_bit_tree(NULL, regp->reg_treetop, &len);
		sz_btree_array += len;


		VMOVE(mtls[i].color, unset);
		mtls[i].mf_id = SH_PHONG;

		if (regp->reg_mater.ma_color_valid) {
		    VMOVE(mtls[i].color, regp->reg_mater.ma_color);
		    mtls[i].mf_id = SH_PHONG;
		}

		mfp = (const struct mfuncs*)regp->reg_mfuncs;
		if (mfp) {
		    if (bu_strcmp(mfp->mf_name, "default") ||
			bu_strcmp(mfp->mf_name, "phong") ||
			bu_strcmp(mfp->mf_name, "plastic") ||
			bu_strcmp(mfp->mf_name, "mirror") ||
			bu_strcmp(mfp->mf_name, "glass")) {
			struct phong_specific *src =
			    (struct phong_specific*)regp->reg_udata;
			struct cl_phong_specific *dst =
			    &mtls[i].udata.phg_spec;

			dst->shine = src->shine;
			dst->wgt_diffuse = src->wgt_diffuse;
			dst->wgt_specular = src->wgt_specular;

			mtls[i].mf_id = SH_PHONG;
		    } else {
			bu_log("Unknown OCL shader: %s\n", mfp->mf_name);
		    }
		}

		i++;
	    }

	    sz_regions_table = n_primitives * ((n_regions/32) + 1);
	    btree = (struct bit_tree *)bu_calloc(sz_btree_array, sizeof(struct bit_tree), "region btree array");
	    regions_table = (cl_uint*)bu_calloc(sz_regions_table, sizeof(cl_uint), "regions_table");

	    len = 0;
	    i = 0;
	    for (BU_LIST_FOR(regp, region, &(rtip->HeadRegion))) {
		RT_CK_REGION(regp);

		regions[i].btree_offset = len;
		regions[i].reg_aircode = regp->reg_aircode;
		regions[i].reg_bit = regp->reg_bit;
		regions[i].reg_all_unions = regp->reg_all_unions;

		rt_bit_tree(btree, regp->reg_treetop, &len);
		rt_btree_translate(rtip, primitives, btree, regions[i].btree_offset, len, n_primitives);
		build_regions_table(regions_table, btree, regions[i].btree_offset, len, n_primitives, n_regions, i);
		i++;
	    }

	    clt_db_store_regions(sz_btree_array, btree, n_regions, regions, mtls);
	    clt_db_store_regions_table(regions_table, sz_regions_table);
	    bu_free(mtls, "mtls");
	    bu_free(regions, "regions");
	    bu_free(btree, "region btree array");
	    bu_free(regions_table, "regions_table");
	}

	bu_free(primitives, "ordered primitives");
    }
}
#endif


/**
 * Plot the bounding boxes of all the active solids.  Color may be set
 * in advance by the caller.
 */
void
rt_plot_all_bboxes(FILE *fp, struct rt_i *rtip)
{
    struct soltab *stp;

    RT_CK_RTI(rtip);
    pdv_3space(fp, rtip->rti_pmin, rtip->rti_pmax);
    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	/* Ignore "dead" solids in the list.  (They failed prep) */
	if (stp->st_aradius <= 0)
	    continue;

	/* Don't draw infinite solids */
	if (stp->st_aradius >= INFINITY)
	    continue;

	pdv_3box(fp, stp->st_min, stp->st_max);
    } RT_VISIT_ALL_SOLTABS_END;
}


void
rt_plot_all_solids(
    FILE *fp,
    struct rt_i *rtip)
{
    struct soltab *stp;

    RT_CK_RTI(rtip);

    pdv_3space(fp, rtip->rti_pmin, rtip->rti_pmax);

    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	/* Ignore "dead" solids in the list.  (They failed prep) */
	if (stp->st_aradius <= 0)
	    continue;

	/* Don't draw infinite solids */
	if (stp->st_aradius >= INFINITY)
	    continue;

	(void)rt_plot_solid(fp, rtip, stp);
    } RT_VISIT_ALL_SOLTABS_END;
}


/**
 * "Draw" a solid with the same kind of wireframes that MGED would
 * display, appending vectors to an already initialized vlist head.
 *
 * Returns -
 * <0 failure
 *  0 OK
 */
int
rt_vlist_solid(
    struct bu_list *vhead,
    struct rt_i *rtip,
    const struct soltab *stp,
    struct resource *UNUSED(resp))
{
    struct rt_db_internal intern;
    int ret;

    if (rt_db_get_internal(&intern, stp->st_dp, rtip->rti_dbip, stp->st_matp) < 0) {
	bu_log("rt_vlist_solid(%s): rt_db_get_internal() failed\n", stp->st_name);
	return -1;			/* FAIL */
    }
    RT_CK_DB_INTERNAL(&intern);

    ret = -1;
    if (OBJ[intern.idb_type].ft_plot) {
	ret = OBJ[intern.idb_type].ft_plot(vhead, &intern, &rtip->rti_ttol, &rtip->rti_tol, NULL);
    }
    if (ret < 0) {
	bu_log("rt_vlist_solid(%s): ft_plot() failure\n", stp->st_name);
	rt_db_free_internal(&intern);
	return -2;
    }
    rt_db_free_internal(&intern);

    return 0;
}


/**
 * Plot a solid with the same kind of wireframes that MGED would
 * display, in UNIX-plot form, on the indicated file descriptor.  The
 * caller is responsible for calling pdv_3space().
 *
 * Returns -
 * <0 failure
 *  0 OK
 */
int
rt_plot_solid(
    FILE *fp,
    struct rt_i *rtip,
    const struct soltab *stp)
{
    struct bu_list vhead;
    struct region *regp;
    struct bu_list *vlfree = &rt_vlfree;

    RT_CK_RTI(rtip);
    RT_CK_SOLTAB(stp);

    BU_LIST_INIT(&vhead);

    if (rt_vlist_solid(&vhead, rtip, stp, &rt_uniresource) < 0) {
	bu_log("rt_plot_solid(%s): rt_vlist_solid() failed\n", stp->st_name);
	return -1; /* FAIL */
    }

    if (BU_LIST_IS_EMPTY(&vhead)) {
	bu_log("rt_plot_solid(%s): no vectors to plot?\n", stp->st_name);
	return -3; /* FAIL */
    }

    /* Take color from one region */
    regp = (struct region *)BU_PTBL_GET(&stp->st_regions, 0);
    if (regp != REGION_NULL) {
	pl_color(fp,
		 (int)(255*regp->reg_mater.ma_color[0]),
		 (int)(255*regp->reg_mater.ma_color[1]),
		 (int)(255*regp->reg_mater.ma_color[2]));
    }

    bv_vlist_to_uplot(fp, &vhead);

    BV_FREE_VLIST(vlfree, &vhead);
    return 0;			/* OK */
}


void
rt_init_resource(struct resource *resp, int cpu_num, struct rt_i *rtip)
{
    if (!resp)
	return;

    BU_ASSERT(cpu_num >= 0);
    BU_ASSERT(cpu_num < MAX_PSW);

    if (rtip)
	RT_CK_RTI(rtip);

    if (resp == &rt_uniresource) {
	cpu_num = 0;
    } else {
	if (rtip != NULL && rtip->i->rti_treetop) {
	    /* this is a submodel */
	    BU_ASSERT(cpu_num < (long)rtip->rti_resources.blen);
	}
    }

    /* point to the random number table so we can draw.  set to
     * MAX_PSW*cpu_num just to keep each core a good distance away
     * from each other, but that's not a really great reason.
     */
    bn_rand_init(resp->re_randptr, MAX_PSW*cpu_num);

    if (!BU_LIST_IS_INITIALIZED(&resp->re_seg))
	BU_LIST_INIT(&resp->re_seg);

    if (!BU_LIST_IS_INITIALIZED(&resp->re_seg_blocks.l))
	bu_ptbl_init(&resp->re_seg_blocks, 64, "re_seg_blocks ptbl");

    if (!BU_LIST_IS_INITIALIZED(&resp->re_parthead))
	BU_LIST_INIT(&resp->re_parthead);

    if (!BU_LIST_IS_INITIALIZED(&resp->re_solid_bitv))
	BU_LIST_INIT(&resp->re_solid_bitv);

    if (!BU_LIST_IS_INITIALIZED(&resp->re_region_ptbl))
	BU_LIST_INIT(&resp->re_region_ptbl);

    /* transitioning to using a global independent of the librt
     * structures as an intermediate step during lib refactoring */
    if (!BU_LIST_IS_INITIALIZED(&re_nmgfree))
	BU_LIST_INIT(&re_nmgfree);

    resp->re_boolstack = NULL;
    resp->re_boolslen = 0;
    resp->i = NULL;

    resp->re_cpu = cpu_num;
    resp->re_magic = RESOURCE_MAGIC;

    if (rtip == NULL)
	return;	/* only in rt_uniresource case */

    /* Ensure that this CPU's resource structure is registered in rt_i */
    /* It may already be there when we're called from rt_clean_resource */
    if (resp != &rt_uniresource) {
	struct resource *ores = (struct resource *)BU_PTBL_GET(&rtip->rti_resources, cpu_num);
	if (ores != NULL && ores != resp) {
	    bu_log("rt_init_resource(cpu=%d) re-registering resource, had %p, new=%p\n",
		   cpu_num,
		   (void *)ores,
		   (void *)resp);
	}
	BU_PTBL_SET(&rtip->rti_resources, cpu_num, resp);
    }
}


/**
 * This method contains all the code that was formerly in
 * rt_clean_resource, except for the call to rt_init_resource().
 */
void
rt_clean_resource_basic(struct rt_i *rtip, struct resource *resp)
{
    if (rtip) {
	RT_CK_RTI(rtip);
    }
    if (resp->re_magic != RESOURCE_MAGIC)
	return;

    RT_CK_RESOURCE(resp);

    if (resp->i) {
	rt_bot_resource_free(&resp->i->bot);
	BU_PUT(resp->i, struct rt_resource_internal);
	resp->i = NULL;
    }

    /* The 'struct seg' guys are malloc()ed in blocks, not
     * individually, so they're kept track of two different ways.
     */
    BU_LIST_INIT(&resp->re_seg);	/* abandon the list of individuals */
    if (BU_LIST_IS_INITIALIZED(&resp->re_seg_blocks.l)) {
	struct seg **spp;
	BU_CK_PTBL(&resp->re_seg_blocks);
	for (BU_PTBL_FOR(spp, (struct seg **), &resp->re_seg_blocks)) {
	    RT_CK_SEG(*spp);	/* Head of block will be a valid seg */
	    bu_free((void *)(*spp), "struct seg block");
	}
	bu_ptbl_free(&resp->re_seg_blocks);
	resp->re_seg_blocks.l.forw = BU_LIST_NULL;
    }

    /* The "struct hitmiss' guys are individually malloc()ed */
    if (BU_LIST_IS_INITIALIZED(&re_nmgfree)) {
	struct hitmiss *hitp;
	while (BU_LIST_WHILE(hitp, hitmiss, &re_nmgfree)) {
	    NMG_CK_HITMISS(hitp);
	    BU_LIST_DEQUEUE((struct bu_list *)hitp);
	    bu_free((void *)hitp, "struct hitmiss");
	}
	re_nmgfree.forw = BU_LIST_NULL;
    }

    /* The 'struct partition' guys are individually malloc()ed */
    if (BU_LIST_IS_INITIALIZED(&resp->re_parthead)) {
	struct partition *pp;
	while (BU_LIST_WHILE(pp, partition, &resp->re_parthead)) {
	    RT_CK_PT(pp);
	    BU_LIST_DEQUEUE((struct bu_list *)pp);
	    bu_ptbl_free(&pp->pt_seglist);
	    bu_free((void *)pp, "struct partition");
	}
	resp->re_parthead.forw = BU_LIST_NULL;
    }

    /* The 'struct bu_bitv' guys on re_solid_bitv are individually malloc()ed */
    if (BU_LIST_IS_INITIALIZED(&resp->re_solid_bitv)) {
	struct bu_list *bl;
	while (BU_LIST_WHILE(bl, bu_list, &resp->re_solid_bitv)) {
            struct bu_bitv *bvp = (struct bu_bitv *)bl;
	    BU_CK_BITV(bvp);
	    BU_LIST_DEQUEUE(bl);
	    bvp->nbits = 0; /* sanity */
	    bu_free((void *)bvp, "struct bu_bitv");
	}
	resp->re_solid_bitv.forw = BU_LIST_NULL;
    }

    /* The 'struct bu_ptbl' guys on re_region_ptbl are individually malloc()ed */
    if (BU_LIST_IS_INITIALIZED(&resp->re_region_ptbl)) {
	struct bu_ptbl *tabp;
	while (BU_LIST_WHILE(tabp, bu_ptbl, &resp->re_region_ptbl)) {
	    BU_CK_PTBL(tabp);
	    BU_LIST_DEQUEUE(&tabp->l);
	    bu_ptbl_free(tabp);
	    bu_free((void *)tabp, "struct bu_ptbl");
	}
	resp->re_region_ptbl.forw = BU_LIST_NULL;
    }

    /* The 're_tree' guys are individually malloc()ed and linked using the 'tb_left' field */
    if (resp->re_tree_hd != TREE_NULL) {
	union tree *tp;

	tp = resp->re_tree_hd;
	while (tp != TREE_NULL) {
	    resp->re_tree_hd = tp->tr_b.tb_left;
	    bu_free((char *)tp, "union tree in resource struct");
	    tp = resp->re_tree_hd;
	}
    }

    /* 're_boolstack' is a simple pointer */
    if (resp->re_boolstack) {
	bu_free((void *)resp->re_boolstack, "boolstack");
	resp->re_boolstack = NULL;
	resp->re_boolslen = 0;
    }

    /* Release the state variables for 'solid pieces' */
    _res_pieces_clean(resp, rtip);

    /* invalidate the resource */
    if (resp != &rt_uniresource)
	resp->re_magic = 0;
}


/**
 * This method performs the basic resource clean. The resource structure is not
 * re-initialized.
 *
 * DO NOT CALL THIS METHOD IF YOU ARE STILL USING THE RT_I OR DB_I
 * INSTANCES.
 */
void
rt_clean_resource_complete(struct rt_i *rtip, struct resource *resp)
{
    /* invalidates the resource */
    rt_clean_resource_basic(rtip, resp);
}


/**
 * Deallocate the per-cpu "private" memory resources:
 *
 * segment freelist
 * hitmiss freelist for NMG raytracer
 * partition freelist
 * solid_bitv freelist
 * region_ptbl freelist
 * re_boolstack
 *
 * Some care is required, as rt_uniresource may not be fully
 * initialized before it gets freed.
 *
 * Note that the resource struct's storage is not freed (it may be
 * static or otherwise allocated by a LIBRT application) but any
 * dynamic memory pointed to by it is freed.
 */
void
rt_clean_resource(struct rt_i *rtip, struct resource *resp)
{
    rt_clean_resource_basic(rtip, resp);

    /* Reinitialize pointers, to be tidy.  No storage is allocated.
     * actually, some storage is allocated in the calls to
     * bu_ptbl_init - JRA
     */
    rt_init_resource(resp, resp->re_cpu, rtip);
}


/**
 * returns a bitv zero-initialized with space for least nbits back to
 * the caller.  if a resource pointer is provided, a previously
 * allocated bitv may be reused or a new one will be allocated.
 */
struct bu_bitv *
rt_get_solidbitv(size_t nbits, struct resource *resp)
{
    struct bu_bitv *solidbits = NULL;

    if (resp && resp->re_solid_bitv.magic != BU_LIST_HEAD_MAGIC) {
	bu_bomb("Bad magic number in re_solid_btiv list\n");
    }

    if (!resp || BU_LIST_IS_EMPTY(&resp->re_solid_bitv)) {
	solidbits = bu_bitv_new((unsigned int)nbits);
    } else {
	/* scan list for a reusable bitv */
	struct bu_list *bl;
	for (BU_LIST_FOR(bl, bu_list, &resp->re_solid_bitv)) {
	    solidbits = (struct bu_bitv *)bl;
	    if (bu_bitv_length(solidbits) >= nbits) {
		BU_LIST_DEQUEUE(bl);
		bu_bitv_clear(solidbits);
		break;
	    }
	}
	/* no match, allocate a new one */
	if (bl == &resp->re_solid_bitv) {
	    solidbits = bu_bitv_new((unsigned int)nbits);
	}
    }

    return solidbits;
}


/**
 * Release all the dynamic storage associated with a particular rt_i
 * structure, except for the database instance information (dir, etc.)
 * and the rti_resources ptbl.
 *
 * Note that an animation script can invoke a "clean" operation before
 * anything has been prepped.
 */
void
rt_clean(struct rt_i *rtip)
{
    struct region *regp;
    struct bu_list *head;
    struct soltab *stp;
    int i;

    RT_CK_RTI(rtip);

    /* DEBUG: Ensure that all region trees are valid */
    for (BU_LIST_FOR(regp, region, &(rtip->HeadRegion))) {
	RT_CK_REGION(regp);
	db_ck_tree(regp->reg_treetop);
    }
    /*
     * Clear out the region table db_free_tree() will delete most
     * soltab structures.
     */
    while (BU_LIST_WHILE(regp, region, &rtip->HeadRegion)) {
	RT_CK_REGION(regp);
	BU_LIST_DEQUEUE(&(regp->l));
	db_free_tree(regp->reg_treetop);
	bu_free((void *)regp->reg_name, "region name str");
	regp->reg_name = (char *)0;
	if (regp->reg_mater.ma_shader) {
	    bu_free((void *)regp->reg_mater.ma_shader, "ma_shader");
	    regp->reg_mater.ma_shader = (char *)NULL;
	}
	bu_avs_free(&(regp->attr_values));
	bu_free((void *)regp, "struct region");
    }
    rtip->stats.nregions = 0;

    /*
     * Clear out the solid table, AFTER doing the region table.  Can't
     * use RT_VISIT_ALL_SOLTABS_START here
     */
    head = &(rtip->i->rti_solidheads[0]);
    for (; head < &(rtip->i->rti_solidheads[RT_DBNHASH]); head++) {
	while (BU_LIST_WHILE(stp, soltab, head)) {
	    RT_CHECK_SOLTAB(stp);
	    rt_free_soltab(stp);
	}
    }
    rtip->stats.nsolids = 0;

    /* Clean out the array of pointers to regions, if any */
    if (rtip->i->Regions) {
	bu_free((char *)rtip->i->Regions, "rtip->i->Regions[]");
	rtip->i->Regions = (struct region **)0;

	/* Free space partitions */
	rt_fr_cut(rtip, &(rtip->i->rti_CutHead));
	memset((char *)&(rtip->i->rti_CutHead), 0, sizeof(union cutter));
	rt_fr_cut(rtip, &(rtip->i->rti_inf_box));
	memset((char *)&(rtip->i->rti_inf_box), 0, sizeof(union cutter));
    }
    rt_cut_clean(rtip);

    /* Free animation structures */
    /* XXX modify to only free those from this rtip */
    if (rtip->rti_dbip)
	db_free_anim(rtip->rti_dbip);

    /* Free array of solid table pointers indexed by solid ID */
    for (i=0; i <= ID_MAX_SOLID; i++) {
	if (rtip->i->rti_nsol_by_type[i] <= 0)
	    continue;
	if (rtip->i->rti_sol_by_type[i]) {
	    bu_free((char *)rtip->i->rti_sol_by_type[i], "sol_by_type");
	}
	rtip->i->rti_sol_by_type[i] = (struct soltab **)0;
	rtip->i->rti_nsol_by_type[i] = 0;
    }
    if (rtip->i->rti_Solids) {
	bu_free((char *)rtip->i->rti_Solids, "rtip->i->rti_Solids[]");
	rtip->i->rti_Solids = (struct soltab **)0;
    }

    /*
     * Clean out every cpu's "struct resource".  These are provided by
     * the caller's application (or are defaulted to rt_uniresource)
     * and can't themselves be freed.  rt_shootray() saved a table of
     * them for us to use here.  rt_uniresource may or may not be in
     * this table.
     */
    if (BU_LIST_MAGIC_EQUAL(&rtip->rti_resources.l, BU_PTBL_MAGIC)) {
	struct resource **rpp;
	BU_CK_PTBL(&rtip->rti_resources);
	for (BU_PTBL_FOR(rpp, (struct resource **), &rtip->rti_resources)) {
	    /* After using a submodel, some entries may be NULL
	     * while others are not NULL
	     */
	    if (*rpp == NULL)
		continue;

	    /* Clean but do not free the resource struct */
	    rt_clean_resource(rtip, *rpp);
#if 0
/* XXX Can't do this, or 'clean' command in RT animation script will dump core. */
/* rt expects them to stay inited and remembered, forever. */
/* Submodels will clean up after themselves */
	    /* Forget remembered ptr, but keep ptbl allocated */
	    *rpp = NULL;
#endif
	}
    }

    if (rt_uniresource.re_magic) {
	rt_clean_resource(rtip, &rt_uniresource);/* Used for rt_optim_tree() */
    }

    /*
     * Re-initialize everything important.
     * This duplicates the code in rt_i_create().
     */

    rtip->i->rti_inf_box.bn.bn_type = CUT_BOXNODE;
    VMOVE(rtip->i->rti_inf_box.bn.bn_min, rtip->mdl_min);
    VMOVE(rtip->i->rti_inf_box.bn.bn_max, rtip->mdl_max);
    VSETALL(rtip->mdl_min,  INFINITY);
    VSETALL(rtip->mdl_max, -INFINITY);

    bu_hist_free(&rtip->i->rti_hist_cellsize);
    bu_hist_free(&rtip->i->rti_hist_cutdepth);
    bu_hist_free(&rtip->i->rti_hist_cell_pieces);

    if (rtip->rti_dbip) {
	/*
	 * Zero the solid instancing counters in dbip database
	 * instance.  Done here because the same dbip could be used by
	 * multiple rti's, and rt_gettrees() can be called multiple
	 * times on this one rtip.
	 *
	 * FIXME: There is a race (collision!) here on d_uses if
	 * rt_gettrees() is called on another rtip of the same dbip
	 * before this rtip is done with all its treewalking.
	 *
	 * This must be done for each 'clean' to keep
	 * rt_find_identical_solid() working properly as d_uses goes
	 * up.
	 */
	struct directory *dp;
	FOR_ALL_DIRECTORY_START(dp, rtip->rti_dbip)
	    dp->d_uses = 0;
	FOR_ALL_DIRECTORY_END;
    }

    bu_ptbl_reset(&rtip->i->delete_regs);

    rtip->rti_magic = RTI_MAGIC;
    rtip->needprep = 1;
}


/**
 * Remove a region from the linked list.  Used to remove a particular
 * region from the active database, presumably after some useful
 * information has been extracted (e.g., a light being converted to
 * implicit type), or for special effects.
 *
 * Returns -
 * 0 success
 */
int
rt_del_regtree(struct rt_i *rtip, struct region *delregp)
{
    if (rtip)
	RT_CK_RTI(rtip);
    RT_CK_REGION(delregp);

    if (RT_G_DEBUG & RT_DEBUG_REGIONS)
	bu_log("rt_del_regtree(%s): region deleted\n", delregp->reg_name);

    BU_LIST_DEQUEUE(&(delregp->l));

    db_free_tree(delregp->reg_treetop);
    delregp->reg_treetop = TREE_NULL;
    bu_free((char *)delregp->reg_name, "region name str");
    delregp->reg_name = (char *)0;
    bu_avs_free(&(delregp->attr_values));
    bu_free((char *)delregp, "struct region");

    return 0;
}


/**
 * Used to walk the boolean tree, setting bits for all the solids in
 * the tree to the provided bit vector.  Should be called AFTER the
 * region bits have been assigned.
 */
static void
rt_solid_bitfinder(union tree *treep, struct region *regp, struct resource *resp)
{
    union tree **sp;
    struct soltab *stp;
    union tree **stackend;

    RT_CK_REGION(regp);
    RT_CK_RESOURCE(resp);

    while ((sp = resp->re_boolstack) == (union tree **)0)
	_bool_growstack(resp);
    stackend = &(resp->re_boolstack[resp->re_boolslen-1]);

    *sp++ = TREE_NULL;
    *sp++ = treep;
    while ((treep = *--sp) != TREE_NULL) {
	RT_CK_TREE(treep);
	switch (treep->tr_op) {
	    case OP_NOP:
		break;
	    case OP_SOLID:
		stp = treep->tr_a.tu_stp;
		RT_CK_SOLTAB(stp);
		bu_ptbl_ins_unique(&stp->st_regions, (long *)regp);
		break;
	    case OP_UNION:
	    case OP_INTERSECT:
	    case OP_SUBTRACT:
		/* BINARY type */
		/* push both nodes - search left first */
		*sp++ = treep->tr_b.tb_right;
		*sp++ = treep->tr_b.tb_left;
		if (sp >= stackend) {
		    int off = sp - resp->re_boolstack;
		    _bool_growstack(resp);
		    sp = &(resp->re_boolstack[off]);
		    stackend = &(resp->re_boolstack[resp->re_boolslen-1]);
		}
		break;
	    default:
		bu_log("rt_solid_bitfinder:  op=x%x\n", treep->tr_op);
		break;
	}
    }
}


/**
 * Check as many of the in-memory data structures as is practical.
 * Useful for detecting memory corruption, and inappropriate sharing
 * between different LIBRT instances.
 */
void
rt_ck(struct rt_i *rtip)
{
    struct region *regp;
    struct soltab *stp;

    RT_CK_RTI(rtip);
    RT_CK_DBI(rtip->rti_dbip);

    db_ck_directory(rtip->rti_dbip);

    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	RT_CK_SOLTAB(stp);
    } RT_VISIT_ALL_SOLTABS_END;

    for (BU_LIST_FOR(regp, region, &(rtip->HeadRegion))) {
	RT_CK_REGION(regp);
	db_ck_tree(regp->reg_treetop);
    }
    /* rti_CutHead */

}

/**
 * Routine called by "rt_find_paths". Used for recursing through a
 * tree to find a path to the specified "end". The resulting path is
 * returned in "curr_path".
 */
static void
rt_find_path(struct db_i *dbip,
	     union tree *tp,
	     struct directory *end,
	     struct bu_ptbl *paths,
	     struct db_full_path **curr_path,
	     std::unordered_set<struct directory *> &active_combs,
	     void *cmap)
{
    std::unordered_map<std::string, int> *c_inst_map = (std::unordered_map<std::string, int> *)cmap;
    int curr_path_index = (*curr_path)->fp_len;
    struct db_full_path *newpath;
    struct directory *dp;
    struct rt_db_internal intern;
    struct rt_comb_internal *comb;

    switch (tp->tr_op) {
	case OP_DB_LEAF:
	    if (UNLIKELY(dbip->i->dbi_use_comb_instance_ids && c_inst_map))
		(*c_inst_map)[std::string(tp->tr_l.tl_name)]++;
	    dp = db_lookup(dbip, tp->tr_l.tl_name, 1);
	    if (dp == RT_DIR_NULL) {
		bu_log("Unable to lookup geometry [%s]\nAborting.\n", tp->tr_l.tl_name);
		return;
	    }
	    db_add_node_to_full_path(*curr_path, dp);
	    if (UNLIKELY(dbip->i->dbi_use_comb_instance_ids && c_inst_map))
		DB_FULL_PATH_SET_CUR_COMB_INST(*curr_path, (*c_inst_map)[std::string(tp->tr_l.tl_name)]-1);
	    if (dp == end) {
		bu_ptbl_ins(paths, (long *)(*curr_path));
		BU_ALLOC(newpath, struct db_full_path);

		db_full_path_init(newpath);
		db_dup_full_path(newpath, (*curr_path));
		(*curr_path) = newpath;
	    } else if (dp->d_flags & RT_DIR_COMB) {
		if (active_combs.find(dp) != active_combs.end())
		    break;
		if (rt_db_get_internal(&intern, dp, dbip, NULL) < 0) {
		    bu_log("Unable to load [%s]\nAborting.\n", tp->tr_l.tl_name);
		    return;
		}
		comb = (struct rt_comb_internal *)intern.idb_ptr;
		std::unordered_map<std::string, int> n_cmap;
		active_combs.insert(dp);
		rt_find_path(dbip, comb->tree, end, paths, curr_path, active_combs, (void *)&n_cmap);
		active_combs.erase(dp);
		rt_db_free_internal(&intern);
	    }
	    break;
	case OP_UNION:
	case OP_SUBTRACT:
	case OP_INTERSECT:
	case OP_XOR:
	    /* binary, process both subtrees */
	    rt_find_path(dbip, tp->tr_b.tb_left, end, paths, curr_path, active_combs, cmap);
	    (*curr_path)->fp_len = curr_path_index;
	    rt_find_path(dbip, tp->tr_b.tb_right, end, paths, curr_path, active_combs, cmap);
	    break;
	case OP_NOT:
	case OP_GUARD:
	    rt_find_path(dbip, tp->tr_b.tb_left, end, paths, curr_path, active_combs, cmap);
	    break;
	default:
	    bu_log("ERROR: rt_find_path(): Unrecognized OP (%d)\n", tp->tr_op);
	    break;
    }
}


/**
 * Routine to find all the paths from the "start" to the "end".  The
 * resulting paths are returned in "paths"
 */
int
rt_find_paths(struct db_i *dbip,
	      struct directory *start,
	      struct directory *end,
	      struct bu_ptbl *paths)
{
    struct rt_db_internal intern;
    struct db_full_path *path;
    struct rt_comb_internal *comb;

    BU_ALLOC(path, struct db_full_path);
    db_full_path_init(path);
    db_add_node_to_full_path(path, start);

    if (start == end) {
	bu_ptbl_ins(paths, (long *)path);
	return 0;
    }

    if (!(start->d_flags & RT_DIR_COMB)) {
	bu_log("Cannot find path from %s to %s\n",
	       start->d_namep, end->d_namep);
	db_free_full_path(path);
	bu_free((char *)path, "path");
	return 1;
    }

    if (rt_db_get_internal(&intern, start, dbip, NULL) < 0) {
	db_free_full_path(path);
	bu_free((char *)path, "path");
	return 1;
    }

    comb = (struct rt_comb_internal *)intern.idb_ptr;
    std::unordered_map<std::string, int> c_inst_map;
    std::unordered_set<struct directory *> active_combs;
    active_combs.insert(start);
    rt_find_path(dbip, comb->tree, end, paths, &path, active_combs, (void *)&c_inst_map);
    rt_db_free_internal(&intern);

    /* rt_find_path leaves one working path that was not transferred to the
     * result table (or the original path if there were no matches). */
    db_free_full_path(path);
    BU_PUT(path, struct db_full_path);

    return 0;
}


static const char *
path_without_leading_slash(const char *path)
{
    if (path && path[0] == '/')
	return path + 1;
    return path;
}


static bool
path_is_prefix(const char *prefix, const char *path)
{
    prefix = path_without_leading_slash(prefix);
    path = path_without_leading_slash(path);
    if (!prefix || !path)
	return false;

    size_t plen = strlen(prefix);
    if (!plen || bu_strncmp(prefix, path, plen))
	return false;
    return path[plen] == '\0' || path[plen] == '/';
}


static bool
paths_are_related(const char *path1, const char *path2)
{
    return path_is_prefix(path1, path2) || path_is_prefix(path2, path1);
}


static void
tree_soltab_refs(union tree *tp, std::unordered_map<struct soltab *, size_t> &refs)
{
    if (!tp)
	return;
    RT_CK_TREE(tp);

    switch (tp->tr_op) {
	case OP_SOLID:
	    if (tp->tr_a.tu_stp)
		refs[tp->tr_a.tu_stp]++;
	    return;
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	case OP_XOR:
	    tree_soltab_refs(tp->tr_b.tb_left, refs);
	    tree_soltab_refs(tp->tr_b.tb_right, refs);
	    return;
	case OP_NOT:
	case OP_GUARD:
	case OP_XNOP:
	    tree_soltab_refs(tp->tr_b.tb_left, refs);
	    return;
	case OP_NOP:
	    return;
	default:
	    bu_log("tree_soltab_refs: unexpected tree operation %d\n", tp->tr_op);
	    return;
    }
}


static void
unprep_region_tree(struct rt_i *rtip, struct region *rp)
{
    std::unordered_map<struct soltab *, size_t> refs;
    tree_soltab_refs(rp->reg_treetop, refs);

    for (const auto &entry : refs) {
	struct soltab *stp = entry.first;
	RT_CK_SOLTAB(stp);
	bu_ptbl_rm(&stp->st_regions, (long *)rp);

	/* db_free_tree will release entry.second references.  Remove a solid
	 * from the space partition before its last remaining references go
	 * away, while the soltab and its bounds are still valid. */
	if ((size_t)stp->st_uses <= entry.second) {
	    remove_from_bsp(stp, &rtip->i->rti_inf_box, &rtip->rti_tol);
	    remove_from_bsp(stp, &rtip->i->rti_CutHead, &rtip->rti_tol);
	    if (rtip->i->rti_Solids && stp->st_bit >= 0 &&
		(size_t)stp->st_bit < rtip->stats.nsolids &&
		rtip->i->rti_Solids[stp->st_bit] == stp)
		rtip->i->rti_Solids[stp->st_bit] = SOLTAB_NULL;
	}
    }

    db_free_tree(rp->reg_treetop);
    rp->reg_treetop = TREE_NULL;
}


static void
reprep_paths_clear(struct rt_reprep_obj_list *objs)
{
    if (BU_PTBL_TEST(&objs->paths)) {
	for (size_t i = 0; i < BU_PTBL_LEN(&objs->paths); i++) {
	    struct db_full_path *path =
		(struct db_full_path *)BU_PTBL_GET(&objs->paths, i);
	    db_free_full_path(path);
	    BU_PUT(path, struct db_full_path);
	}
	bu_ptbl_free(&objs->paths);
    }
    if (BU_PTBL_TEST(&objs->unprep_regions))
	bu_ptbl_free(&objs->unprep_regions);
    objs->tsp = NULL;
}


/**
 * This routine "unpreps" the list of object names that appears in the
 * "unprepped" list of the "objs" structure.
 */
int
rt_unprep(struct rt_i *rtip, struct rt_reprep_obj_list *objs)
{
    struct db_full_path *path;
    size_t i, j, k;

    /* find all paths from top objects to objects being unprepped */
    bu_ptbl_init(&objs->paths, 5, "paths");
    for (i=0; i<objs->ntopobjs; i++) {
	struct directory *start, *end;

	start = db_lookup(rtip->rti_dbip, objs->topobjs[i], 1);
	if (start == RT_DIR_NULL) {
	    for (k=0; k<BU_PTBL_LEN(&objs->paths); k++) {
		path = (struct db_full_path *)BU_PTBL_GET(&objs->paths, k);
		db_free_full_path(path);
		BU_PUT(path, struct db_full_path);
	    }
	    bu_ptbl_free(&objs->paths);
	    return 1;
	}
	for (j=0; j<objs->nunprepped; j++) {
	    end = db_lookup(rtip->rti_dbip, objs->unprepped[j], 1);
	    if (end == RT_DIR_NULL) {
		for (k=0; k<BU_PTBL_LEN(&objs->paths); k++) {
		    path = (struct db_full_path *)BU_PTBL_GET(&objs->paths, k);
		    db_free_full_path(path);
		    BU_PUT(path, struct db_full_path);
		}
		bu_ptbl_free(&objs->paths);
		return 1;
	    }
	    rt_find_paths(rtip->rti_dbip, start, end, &objs->paths);
	}
    }

    if (BU_PTBL_LEN(&objs->paths) < 1) {
	bu_log("rt_unprep(): Failed to find any paths to objects to reprep!!\n");
	bu_ptbl_free(&objs->paths);
	return 1;
    }

    objs->tsp = NULL;
    bu_ptbl_init(&objs->unprep_regions, 5, "unprep_regions");

    /* Identify affected prepared regions from database paths rather than from
     * soltab region tables.  AABB pruning intentionally removes disjoint
     * subtractor soltabs, but their original database paths still identify the
     * region that must be rebuilt if the geometry is edited. */
    for (i=0; i<BU_PTBL_LEN(&objs->paths); i++) {
	path = (struct db_full_path *)BU_PTBL_GET(&objs->paths, i);
	if (!path || path->fp_len <= 0) {
	    for (k=0; k<BU_PTBL_LEN(&objs->paths); k++) {
		struct db_full_path *fpath =
		    (struct db_full_path *)BU_PTBL_GET(&objs->paths, k);
		db_free_full_path(fpath);
		BU_PUT(fpath, struct db_full_path);
	    }
	    bu_ptbl_free(&objs->paths);
	    bu_ptbl_free(&objs->unprep_regions);
	    return 1;
	}

	char *path_str = db_path_to_string(path);
	struct region *rp;
	for (BU_LIST_FOR(rp, region, &(rtip->HeadRegion))) {
	    if (paths_are_related(path_str, rp->reg_name))
		bu_ptbl_ins_unique(&objs->unprep_regions, (long *)rp);
	}
	bu_free(path_str, "unprep path string");
    }

    if (!BU_PTBL_LEN(&objs->unprep_regions)) {
	bu_log("rt_unprep(): no prepared regions correspond to requested object paths\n");
	for (k=0; k<BU_PTBL_LEN(&objs->paths); k++) {
	    path = (struct db_full_path *)BU_PTBL_GET(&objs->paths, k);
	    db_free_full_path(path);
	    BU_PUT(path, struct db_full_path);
	}
	bu_ptbl_free(&objs->paths);
	bu_ptbl_free(&objs->unprep_regions);
	return 1;
    }

    /* Reprep complete affected regions, not just the edited descendant paths.
     * This is essential when the edited object was absent from the pruned
     * prepared tree: rebuilding only that leaf cannot reconstruct the region's
     * Boolean expression or its region associations. */
    struct bu_ptbl region_paths = BU_PTBL_INIT_ZERO;
    bu_ptbl_init(&region_paths, BU_PTBL_LEN(&objs->unprep_regions), "region reprep paths");
    for (i=0; i<BU_PTBL_LEN(&objs->unprep_regions); i++) {
	struct region *rp = (struct region *)BU_PTBL_GET(&objs->unprep_regions, i);
	struct db_full_path *rpath;
	BU_ALLOC(rpath, struct db_full_path);
	db_full_path_init(rpath);
	if (db_string_to_path(rpath, rtip->rti_dbip, rp->reg_name)) {
	    db_free_full_path(rpath);
	    BU_PUT(rpath, struct db_full_path);
	    for (k=0; k<BU_PTBL_LEN(&region_paths); k++) {
		struct db_full_path *fpath =
		    (struct db_full_path *)BU_PTBL_GET(&region_paths, k);
		db_free_full_path(fpath);
		BU_PUT(fpath, struct db_full_path);
	    }
	    bu_ptbl_free(&region_paths);
	    reprep_paths_clear(objs);
	    return 1;
	}
	bu_ptbl_ins(&region_paths, (long *)rpath);
    }
    for (k=0; k<BU_PTBL_LEN(&objs->paths); k++) {
	path = (struct db_full_path *)BU_PTBL_GET(&objs->paths, k);
	db_free_full_path(path);
	BU_PUT(path, struct db_full_path);
    }
    bu_ptbl_free(&objs->paths);
    objs->paths = region_paths;

    /* eliminate regions to be unprepped */
    objs->nregions_unprepped = BU_PTBL_LEN(&objs->unprep_regions);
    for (i=0; i<BU_PTBL_LEN(&objs->unprep_regions); i++) {
	struct region *rp;

	rp = (struct region *)BU_PTBL_GET(&objs->unprep_regions, i);
	BU_LIST_DEQUEUE(&rp->l);
	rtip->i->Regions[rp->reg_bit] = (struct region *)NULL;

	/* Release the prepared tree itself.  This handles surviving tree leaves
	 * directly and therefore does not depend on pruned database leaves still
	 * having soltabs. */
	unprep_region_tree(rtip, rp);
	bu_free((void *)rp->reg_name, "region name str");
	rp->reg_name = (char *)0;
	if (rp->reg_mater.ma_shader) {
	    bu_free((void *)rp->reg_mater.ma_shader, "ma_shader");
	    rp->reg_mater.ma_shader = (char *)NULL;
	}
	bu_avs_free(&(rp->attr_values));
	bu_free((void *)rp, "struct region");
    }

    /* eliminate NULL region structures */
    objs->old_nregions = rtip->stats.nregions;
    i = 0;
    while (i < rtip->stats.nregions) {
	int nulls=0;

	while (i < rtip->stats.nregions && !rtip->i->Regions[i]) {
	    i++;
	    nulls++;
	}

	if (nulls) {
	    rtip->stats.nregions -= nulls;
	    for (j=i-nulls; j<rtip->stats.nregions; j++) {
		rtip->i->Regions[j] = rtip->i->Regions[j+nulls];
		if (rtip->i->Regions[j]) {
		    rtip->i->Regions[j]->reg_bit = j;
		}
	    }
	} else {
	    i++;
	}
    }

    /* eliminate NULL soltabs */
    objs->old_nsolids = rtip->stats.nsolids;
    objs->nsolids_unprepped = 0;
    i = 0;
    while (i < rtip->stats.nsolids) {
	int nulls=0;

	while (i < rtip->stats.nsolids && !rtip->i->rti_Solids[i]) {
	    objs->nsolids_unprepped++;
	    i++;
	    nulls++;
	}
	if (nulls) {
	    for (j=i-nulls; j+nulls<rtip->stats.nsolids; j++) {
		rtip->i->rti_Solids[j] = rtip->i->rti_Solids[j+nulls];
		if (rtip->i->rti_Solids[j]) {
		    rtip->i->rti_Solids[j]->st_bit = j;
		}
	    }
	    rtip->stats.nsolids -= nulls;
	    i -= nulls;
	} else {
	    i++;
	}
    }

    return 0;
}


/**
 * This routine "re-preps" the list of objects specified in the
 * "unprepped" list of the "objs" structure. This structure must
 * previously have been passed to "rt_unprep"
 */
int
rt_reprep(struct rt_i *rtip, struct rt_reprep_obj_list *objs)
{
    size_t i;
    char **argv;
    struct region *rp;
    struct soltab *stp;
    fastf_t old_min[3], old_max[3];
    size_t bitno;

    VMOVE(old_min, rtip->mdl_min);
    VMOVE(old_max, rtip->mdl_max);

    rtip->needprep = 1;

    argv = (char **)bu_calloc(BU_PTBL_LEN(&(objs->paths)), sizeof(char *), "argv");
    for (i=0; i<BU_PTBL_LEN(&(objs->paths)); i++) {
	argv[i] = db_path_to_string((const struct db_full_path *)BU_PTBL_GET(&(objs->paths), i));
    }

    rtip->i->rti_add_to_new_solids_list = 1;
    bu_ptbl_init(&rtip->i->rti_new_solids, 128, "rti_new_solids");
    if (rt_gettrees(rtip, BU_PTBL_LEN(&(objs->paths)), (const char **)argv, 1)) {
	rtip->i->rti_add_to_new_solids_list = 0;
	bu_ptbl_free(&rtip->i->rti_new_solids);
	for (i=0; i<BU_PTBL_LEN(&(objs->paths)); i++)
	    bu_free(argv[i], "argv[i]");
	bu_free((char *)argv, "argv");
	rtip->needprep = 0;
	return 1;
    }
    rtip->i->rti_add_to_new_solids_list = 0;

    for (i=0; i<BU_PTBL_LEN(&(objs->paths)); i++) {
	bu_free(argv[i], "argv[i]");
    }
    bu_free((char *)argv, "argv");

    rtip->needprep = 0;

    rtip->i->Regions = (struct region **)bu_realloc(rtip->i->Regions,
						 rtip->stats.nregions * sizeof(struct region *),
						 "rtip->i->Regions");
    memset(rtip->i->Regions, 0, rtip->stats.nregions * sizeof(struct region *));


    bitno = 0;
    for (BU_LIST_FOR(rp, region, &(rtip->HeadRegion))) {
	rp->reg_bit = bitno;
	rtip->i->Regions[bitno] = rp;

	/* rt_gettrees assigns region pointers in the Boolean tree.  Rebuild the
	 * reverse soltab-to-region associations as well; ray Boolean evaluation
	 * uses these tables and unprep removed the old region pointers. */
	std::unordered_map<struct soltab *, size_t> refs;
	tree_soltab_refs(rp->reg_treetop, refs);
	for (const auto &entry : refs) {
	    bu_ptbl_ins_unique(&entry.first->st_regions, (long *)rp);
	}
	bitno++;
    }

    size_t solid_slots = rtip->stats.nsolids + (1 << BU_BITV_SHIFT);
    rtip->i->rti_Solids = (struct soltab **)bu_realloc(rtip->i->rti_Solids,
						    solid_slots * sizeof(struct soltab *),
						    "rtip->i->rti_Solids");
    memset(rtip->i->rti_Solids, 0, solid_slots * sizeof(struct soltab *));

    bitno = 0;
    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	stp->st_bit = bitno;
	rtip->i->rti_Solids[bitno] = stp;
	bitno++;

    } RT_VISIT_ALL_SOLTABS_END;
    rtip->stats.nsolids = bitno;

    /* rt_prep builds these accelerated type tables from soltab pointers.
     * Unprep may free any of those soltabs, so rebuild the tables before the
     * application resumes ray tracing. */
    rtip->i->rti_maxsol_by_type = 0;
    for (int id = 0; id <= ID_MAX_SOLID; id++) {
	if (rtip->i->rti_sol_by_type[id])
	    bu_free(rtip->i->rti_sol_by_type[id], "rti_sol_by_type");
	rtip->i->rti_sol_by_type[id] = NULL;
	rtip->i->rti_nsol_by_type[id] = 0;
    }
    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	rtip->i->rti_nsol_by_type[stp->st_id]++;
    } RT_VISIT_ALL_SOLTABS_END;
    for (int id = 0; id <= ID_MAX_SOLID; id++) {
	if (rtip->i->rti_nsol_by_type[id] > rtip->i->rti_maxsol_by_type)
	    rtip->i->rti_maxsol_by_type = rtip->i->rti_nsol_by_type[id];
	if (rtip->i->rti_nsol_by_type[id]) {
	    rtip->i->rti_sol_by_type[id] = (struct soltab **)bu_calloc(
		rtip->i->rti_nsol_by_type[id], sizeof(struct soltab *),
		"rti_sol_by_type");
	    rtip->i->rti_nsol_by_type[id] = 0;
	}
    }
    RT_VISIT_ALL_SOLTABS_START(stp, rtip) {
	int id = stp->st_id;
	rtip->i->rti_sol_by_type[id][rtip->i->rti_nsol_by_type[id]++] = stp;
    } RT_VISIT_ALL_SOLTABS_END;

    for (i=0; i<BU_PTBL_LEN(&rtip->i->rti_new_solids); i++) {
	stp = (struct soltab *)BU_PTBL_GET(&rtip->i->rti_new_solids, i);
	if (stp->st_aradius >= INFINITY) {
	    insert_in_bsp(stp, &rtip->i->rti_inf_box);
	} else {
	    insert_in_bsp(stp, &rtip->i->rti_CutHead);
	}
    }

    bu_ptbl_free(&rtip->i->rti_new_solids);

    if (!VNEAR_EQUAL(rtip->mdl_min, old_min, SMALL_FASTF)
	|| !VNEAR_EQUAL(rtip->mdl_max, old_max, SMALL_FASTF))
    {
	/* fill out BSP, it must completely fill the model BB */
	fastf_t bb[6];

	VSETALL(bb, INFINITY);
	VSETALL(&bb[3], -INFINITY);
	nfill_out_bsp(rtip, &rtip->i->rti_CutHead, bb);
    }

    reprep_paths_clear(objs);

    return 0;
}


/** @} */


void
rt_iterate_regions(struct rt_i *rtip, rt_region_callback_t callback, void *udata)
{
    struct region *regp;

    RT_CK_RTI(rtip);

    for (BU_LIST_FOR(regp, region, &(rtip->HeadRegion))) {
	if (callback(regp, udata) != 0)
	    return;
    }
}


void
rt_mark_region_deleted(struct rt_i *rtip, struct region *regp)
{
    RT_CK_RTI(rtip);
    RT_CK_REGION(regp);

    bu_ptbl_ins(&rtip->i->delete_regs, (long *)regp);
}

size_t
rt_deleted_regions_cnt(struct rt_i *rtip)
{
    if (!rtip)
	return 0;
    return BU_PTBL_LEN(&rtip->i->delete_regs);
}

struct region *
rt_deleted_region_get(struct rt_i *rtip, size_t n)
{
    if (!rtip || n > BU_PTBL_LEN(&rtip->i->delete_regs) - 1)
	return NULL;
    struct region *rp = (struct region *)BU_PTBL_GET(&rtip->i->delete_regs, n);
    return rp;
}

void
rt_dynamic_add_solid(struct rt_i *rtip, struct soltab *stp)
{
    RT_CK_RTI(rtip);
    RT_CHECK_SOLTAB(stp);

    /* Grow the rti_Solids array to accommodate the new entry. */
    rtip->i->rti_Solids = (struct soltab **)bu_realloc(rtip->i->rti_Solids,
						    rtip->stats.nsolids * sizeof(struct soltab *),
						    "rti_Solids");
    rtip->i->rti_Solids[stp->st_bit] = stp;

    /* Insert into the existing space-partitioning tree. */
    insert_in_bsp(stp, &rtip->i->rti_CutHead);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
