/*                 L I B R T _ P R I V A T E . H
 * BRL-CAD
 *
 * Copyright (c) 2011-2026 United States Government as represented by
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
/** @file librt_private.h
 *
 * These are declarations for functions that are for internal use by
 * LIBRT but are not public API.  NO CODE outside of LIBRT should use
 * these functions.
 *
 * Non-public functions should NOT have an rt_*() or db_*() prefix.
 * Consider using an _rt_, _db_, or other file-identifying prefix
 * accordingly (e.g., ell_*() for functions defined in primitives/ell)
 *
 */
#ifndef LIBRT_LIBRT_PRIVATE_H
#define LIBRT_LIBRT_PRIVATE_H

#include "common.h"

#include "vmath.h"
#include "bv.h"
#include "rt/db4.h"
#include "raytrace.h"

#ifdef __cplusplus
class ON_Brep;
class ON_Ray;
struct brep_surface_span;

/* A guide may suggest a point in normalized span coordinates.  No
 * assertion about root existence or completeness crosses this interface. */
struct rt_brep_isolation_guide {
    enum class policy { all_boxes, refinement, reuse_corrected, corrector_retry };
    const policy strategy;
    explicit rt_brep_isolation_guide(policy p = policy::all_boxes) : strategy(p) {}
    virtual bool seed(const brep_surface_span &span, const ON_Ray &ray,
	    const double *lower, const double *upper, double *uv) = 0;
    virtual ~rt_brep_isolation_guide() = default;
};

struct rt_brep_midpoint_guide final : rt_brep_isolation_guide {
    using rt_brep_isolation_guide::rt_brep_isolation_guide;

    bool seed(const brep_surface_span &, const ON_Ray &,
	    const double *lower, const double *upper, double *uv) override
    {
	for (int axis = 0; axis < 2; ++axis)
	    uv[axis] = 0.5 * (lower[axis] + upper[axis]);
	return true;
    }
};
#endif

/* Ramanujan approximation for the circumference of an ellipse with semi-axes a, b.
 * Formula: pi*(a+b) * [1 + 3*h / (10 + sqrt(4 - 3*h))]  where h = ((a-b)/(a+b))^2
 * Note: only the 3*h term is divided by (10+sqrt(...)), NOT the whole (1+3*h). */
#define ELL_CIRCUMFERENCE(a, b) M_PI * ((a) + (b)) * \
    (1.0 + (3.0 * ((((a) - b))/((a) + (b))) * ((((a) - b))/((a) + (b)))) \
    / (10.0 + sqrt(4.0 - 3.0 * ((((a) - b))/((a) + (b))) * ((((a) - b))/((a) + (b))))))

/* logic to ensure bboxes are not degenerate in any dimension - zero thickness
 * bounding boxes will get missed by the raytracer */
#define BBOX_NONDEGEN(min, max, dist) do {\
    if (NEAR_EQUAL((min)[X], (max)[X], (dist))) { \
	(min)[X] -= dist; \
	(max)[X] += dist; \
    } \
    if (NEAR_EQUAL((min)[Y], (max)[Y], (dist))) { \
	(min)[Y] -= dist; \
	(max)[Y] += dist; \
    } \
    if (NEAR_EQUAL((min)[Z], (max)[Z], (dist))) { \
	(min)[Z] -= dist; \
	(max)[Z] += dist; \
    } \
} while (0)


__BEGIN_DECLS

/* The packet's active-ray mask is a uint64_t. */
#define RT_BOT_VSHOT_PACKET 64

struct rt_bot_hit_array {
    size_t count;
    size_t capacity;
    struct hit *items;
};

struct rt_bot_resource {
    struct rt_bot_hit_array scalar;
    struct rt_bot_hit_array packet[RT_BOT_VSHOT_PACKET];
};

/* Keep scratch storage reachable after worker threads exit.  Embedding
 * the BoT cache avoids another allocation and pointer lookup per shot. */
struct rt_resource_internal {
    struct rt_bot_resource bot;
};

/* Use the same projection axes for primitive shots and B-Rep conversion. */
int _rt_tgc_is_rec(const struct rt_tgc_internal *tip, fastf_t dist);
void _rt_tgc_frame(vect_t u, vect_t v, vect_t normal, const vect_t a,
	const vect_t b, const vect_t height);

/* Relative sampling scales used by tolerance-controlled faceted B-Rep
 * converters.  These values are also exposed as conversion metadata, so keep
 * the converter and reporting paths tied to the same definitions. */
#define RT_HRT_BREP_RELATIVE_TOLERANCE 0.001
#define RT_METABALL_BREP_RELATIVE_TOLERANCE 0.0025

#ifdef __cplusplus
/* Return a boolean_result so an empty threshold interval and an
 * exhausted topology budget can be distinguished from bad input. */
int _rt_vol_brep_status(ON_Brep &out, const struct rt_vol_internal *vol);

/* Clip a DSP to an axis-aligned box in the DSP's sample frame.
 * Return false to leave the intersection to ordinary evaluation. */
bool _rt_dsp_brep_window(ON_Brep &result, const struct rt_db_internal *internal,
	const point_t lower, const point_t upper);

/* Common transverse section of parallel solid extrusions clipped by
 * two faces of a convex ARB. The inputs must already be validated. */
bool _rt_brep_clipped_union(ON_Brep &result, const plane_t planes[6],
	const struct rt_tgc_internal *cylinders, size_t cylinder_count,
	const struct rt_arb_internal *prisms, size_t prism_count,
	double distance_tolerance);

/* A shared rim and a shear correction have different error budgets. */
void _rt_tgc_brep(ON_Brep **brep, const struct rt_db_internal *internal,
	fastf_t cylinder_tolerance, fastf_t rim_tolerance);

/* Convert an ELL while reporting the maximum radial displacement when two
 * machine-equal axes are represented by one spheroid radius. */
void _rt_ell_brep_with_info(ON_Brep **brep,
	const struct rt_db_internal *internal, const struct bn_tol *tol,
	fastf_t *maximum_approximation);

/* Convert a PIPE while reporting the largest model-space displacement of any
 * nonzero bend omitted because its B-Rep boundaries are tolerance-coincident.
 * This is internal conversion metadata, not a certified Hausdorff bound. */
void _rt_pipe_brep_with_info(ON_Brep **brep,
	const struct rt_db_internal *internal, const struct bn_tol *tol,
	fastf_t *maximum_approximation);
#endif

/* Reuse ray prep's outward planes, including its choice of three
 * corners on slightly warped faces. Require six full quadrilaterals. */
struct rt_arb_internal;
int _rt_arb8_brep_planes(plane_t planes[6], struct rt_arb_internal *arb,
	const struct bn_tol *tol);

/* A B-Rep needs the vertices of the ray halfspaces even when a stored
 * ARB corner is slightly off a face.  Keep ordinary tessellation intact. */
int _rt_arb_tess(struct nmgregion **r, struct model *m,
	struct rt_db_internal *ip, const struct bn_tol *tol, int for_brep);

/* ARS internal curves carry an extra, non-counted copy of vertex zero at
 * index pts_per_curve.  Validate that invariant and the tessellator's
 * existing no-backtracking requirement before constructing NMG topology. */
int _rt_ars_tessellable(const struct rt_ars_internal *ars,
	const struct bn_tol *tol, int log_diagnostics);

/* Planar DSP construction scales with sample count. Retain the
 * former square grid budget while allowing long, narrow profiles. */
#define RT_DSP_BREP_MAX_SAMPLES (256U * 256U)

/* VOL maps have two guard cells at either end of each axis. */
#define RT_VOL_PAD 2
#define RT_VOL_INDEX(nx, ny, x, y, z) \
    (((((z) + RT_VOL_PAD) * ((ny) + 2 * RT_VOL_PAD) + (y) + RT_VOL_PAD) \
      * ((nx) + 2 * RT_VOL_PAD)) + (x) + RT_VOL_PAD)

struct db_i_internal {
    uint32_t dbi_magic;

    /* BoT level of detail cached data for drawing */
    struct bv_mesh_lod_context *mesh_c;
    int mesh_c_completed;
    int mesh_c_target;

    // TODO - really need to get the rt prep cache container
    // in here and add a pointer slot to it for rt_db_internal
    // so the librt point generation routines can take advantage
    // of cached prep even if they're using an inmem db...

    /* Per-database region-id color table (replaces former material_head global) */
    struct mater *material_head;

    /* PRIVATE fields previously in struct db_i (LIBRT ONLY, MAY CHANGE) */
    struct directory * dbi_Head[RT_DBNHASH]; /**< @brief object hash table */
    FILE * dbi_fp;                      /**< @brief standard file pointer */
    b_off_t dbi_eof;                    /**< @brief End+1 pos after db_scan() */
    size_t dbi_nrec;                    /**< @brief # records after db_scan() */
    int dbi_dir_built;                  /**< @brief set to 1 when db_dirbuild() has completed */
    int dbi_uses;                       /**< @brief # of uses of this struct */
    struct mem_map * dbi_freep;         /**< @brief map of free granules */
    void *dbi_inmem;                    /**< @brief ptr to in-memory copy */
    struct animate * dbi_anroot;        /**< @brief heads list of anim at root lvl */
    struct bu_mapped_file * dbi_mf;     /**< @brief Only in read-only mode */
    struct bu_ptbl dbi_clients;         /**< @brief List of rtip's using this db_i */
    int dbi_version;                    /**< @brief use db_version(); negative for flipped v4 */
    struct rt_wdb * dbi_wdbp;           /**< @brief disk rt_wdb */
    struct rt_wdb * dbi_wdbp_a;         /**< @brief disk append-only rt_wdb */
    struct rt_wdb * dbi_wdbp_inmem;     /**< @brief inmem rt_wdb */
    struct rt_wdb * dbi_wdbp_inmem_a;   /**< @brief inmem append-only rt_wdb */
    struct bu_ptbl dbi_changed_clbks;     /**< @brief dbi_changed_t callbacks */
    struct bu_ptbl dbi_update_nref_clbks; /**< @brief dbi_update_nref_t callbacks */
    int dbi_use_comb_instance_ids;        /**< @brief flag for comb instance tracking */
    int dbi_store_mtime;                  /**< @brief update object mtime on writes */
    struct bu_hash_tbl *dbi_mtime_cache;  /**< @brief cached parsed object mtimes */
    unsigned int dbi_mtime_cache_sem;     /**< @brief protects mtime cache state */

    struct directory *dbi_directory_hd;         /**< @brief directory entry freelist */
    struct bu_ptbl   dbi_directory_blocks;      /**< @brief Table of malloc'ed blocks */
};

/* Look up a literal directory entry name without interpreting '/' as a
 * hierarchy separator. */
struct directory *_db_lookup_exact(const struct db_i *dbip, const char *name);

/* Internal path parser variant used when callers request quiet lookups. */
int _db_string_to_path(struct db_full_path *pp, const struct db_i *dbip, const char *str, int noisy);

struct db_i_internal * db_i_internal_create(void);
void db_i_internal_destroy(struct db_i_internal *i);
int _db4_header_is_valid(const unsigned char *header);
void db_notify_changed(struct db_i *dbip, struct directory *dp, int mode);
int db5_update_mtime(struct bu_external *ep, struct db_i *dbip);
void db_timestamp_cache_invalidate(struct db_i *dbip, const struct directory *dp);
void db_timestamp_cache_destroy(struct db_i_internal *i);

#define DB_TIMESTAMP_ENABLE_ATTRIBUTE "rt::mtime"
#define DB_TIMESTAMP_ENABLE_VALUE "1"


/**
 * Private internal state for struct rt_i.  All fields listed under
 * "THESE ITEMS SHOULD BE CONSIDERED OPAQUE" in rt_instance.h that
 * have no external consumers are stored here.  Only librt code should
 * ever touch this struct directly.
 */
struct rt_i_internal {
    /* Space-partitioning / BSP internals */
    union cutter        rti_inf_box;            /**< @brief  List of infinite solids */
    union cutter        rti_CutHead;    	/**< @brief  Head of cut tree */
    union cutter *      rti_CutFree;            /**< @brief  cut Freelist */
    struct bu_ptbl      rti_busy_cutter_nodes;  /**< @brief  List of "cutter" mallocs */
    struct bu_ptbl      rti_cuts_waiting;       /**< @brief  nodes awaiting partitioning */
    size_t              rti_cutlen;             /**< @brief  goal for # solids per boxnode */
    size_t              rti_cutdepth;           /**< @brief  goal for depth of NUBSPT cut tree */

    /* Per-instance BREP prep experiment.  Production initializes this to the
     * legacy default; tests may lower it before any solids are prepared. */
    int                 rti_brep_surface_tree_depth;

    /* Per-type solid tables (filled during prep) */
    struct soltab **    rti_sol_by_type[ID_MAX_SOLID+1];
    size_t              rti_nsol_by_type[ID_MAX_SOLID+1];
    size_t              rti_maxsol_by_type;
    struct soltab **    rti_Solids;     	/**< @brief  ptrs to soltab [st_bit] */

    /* Active solid hash table */
    struct bu_list      rti_solidheads[RT_DBNHASH]; /**< @brief  active solid lists */

    /* Diagnostic histograms */
    struct bu_hist      rti_hist_cellsize;      /**< @brief  occupancy of cut cells */
    struct bu_hist      rti_hist_cell_pieces;   /**< @brief  solid pieces per cell */
    struct bu_hist      rti_hist_cutdepth;      /**< @brief  depth of cut tree */

    /* Counters */
    size_t              rti_air_discards;       /**< @brief  # of air regions discarded */
    size_t              rti_nsolids_with_pieces; /**< @brief  # solids using pieces */

    /* rt_submodel parameters */
    char *              rti_treetop;            /**< @brief  bu_strduped, for rt_submodel rti's only */
    size_t              rti_uses;               /**< @brief  for rt_submodel */
    struct resource *   rti_submodel_resources[MAX_PSW]; /**< @brief private per-cpu resources for rt_submodel */
    size_t              rti_submodel_resource_refs;       /**< @brief number of rt_submodel users sharing the resource cache */

    /* Dynamic geometry */
    int                 rti_add_to_new_solids_list;
    struct bu_ptbl      rti_new_solids;

    /* Region info */
    struct region **    Regions;        	/**< @brief  ptrs to regions [reg_bit] */
    struct bu_ptbl      delete_regs;    /**< @brief  list of region pointers to delete after light_init() */

    struct brep_deferred_cache *brep_cache;
};

struct brep_instance_pool *_rt_brep_instance_pool_create(void);
void _rt_brep_instance_pool_destroy(struct brep_instance_pool *pool);
int _rt_gettree_defer_brep(const struct db_tree_state *tsp, void *client_data);
int _rt_brep_try_instance(struct brep_instance_pool *pool, struct soltab *stp,
	const mat_t transform);
struct brep_deferred_cache *_rt_brep_deferred_cache_create(void);
void _rt_brep_deferred_cache_destroy(struct brep_deferred_cache *cache);

struct rt_i_internal * rt_i_internal_create(void);
void rt_i_internal_destroy(struct rt_i_internal *i);


/* Used by sketch extrude revolve */
extern int curve_to_vlist(struct bu_list              *vlfree,
                         struct bu_list              *vhead,
                         const struct bg_tess_tol    *ttol,
                         point_t                     V,
                         vect_t                      u_vec,
                         vect_t                      v_vec,
                         struct rt_sketch_internal *sketch_ip,
                         struct rt_curve             *crv);

/* db_flip.c */

/**
 * function similar to ntohs() but always flips the bytes.
 * used for v4 compatibility.
 */
extern short flip_short(short s);

/**
 * function similar to ntohf() but always flips the types.
 * used for v4 compatibility.
 */
extern fastf_t flip_dbfloat(dbfloat_t d);

/**
 * function that flips a dbfloat_t[3] vector into fastf_t[3]
 */
extern void flip_fastf_float(fastf_t *ff, const dbfloat_t *fp, int n, int flip);

/**
 * function that flips a dbfloat_t[16] matrix into fastf_t[16]
 */
extern void flip_mat_dbmat(fastf_t *ff, const dbfloat_t *dbp, int flip);

/**
 * function that flips a fastf_t[16] matrix into dbfloat_t[16]
 */
extern void flip_dbmat_mat(dbfloat_t *dbp, const fastf_t *ff);


/**
 * return angle required for smallest side to fall within tolerances
 * for ellipse.  Smallest side is a side with an endpoint at (a, 0, 0)
 * where a is the semi-major axis.
 */
extern fastf_t ell_angle(fastf_t *p1, fastf_t a, fastf_t b, fastf_t dtol, fastf_t ntol);

int _rt_rtcmp_capture_ready(void);
/* Append an rtcmp record for a ray with final partitions. */
void _rt_rtcmp_capture(const struct application *ap, const struct partition *parts);
/* Optional per-ray primitive capture; state belongs to the caller until finish. */
void *_rt_rtcmp_capture_begin(void);
void _rt_rtcmp_capture_segment(void *state, const struct application *ap, const struct seg *segp);
void _rt_rtcmp_capture_finish(void *state, const struct application *ap, const struct partition *parts);

/**
 * used by rt_shootray_bundle()
 * FIXME: non-public API shouldn't be using rt_ prefix
 */
extern const union cutter *rt_advance_to_next_cell(struct rt_shootray_status *ssp);

/**
 * used by rt_shootray_bundle()
 * FIXME: non-public API shouldn't be using rt_ prefix
 */
extern void rt_plot_cell(const union cutter *cutp, const struct rt_shootray_status *ssp, struct bu_list *waiting_segs_hd, struct rt_i *rtip);

/* db_fullpath.c */

/**
 * Function to test whether a path has a cyclic entry in it.
 *
 * @param fp [i] Full path to test
 * @param test_name [i] String to use when checking path.
 * @param depth [i] Starting depth for path node name comparisons.
 * @return 1 if the path is cyclic, 0 if it is not.
 */
extern int cyclic_path(const struct db_full_path *fp, const char *test_name, long int depth);


/* db_diff.c */

/**
 * Function to convert an ft_get list of parameters into an avs.
 * @return 0 if the conversion succeeds, -1 if it does not.
 */
extern int tcl_list_to_avs(const char *tcl_list, struct bu_attribute_value_set *avs, int offset);

/* db_io.c */

struct dbi_changed_clbk {
    dbi_changed_t f;
    void *u_data;
};

struct dbi_update_nref_clbk {
    dbi_update_nref_t f;
    void *u_data;
};


/* db5_io.c */
#define DB_SIZE_OBJ 0x1
#define DB_SIZE_TREE_INSTANCED 0x2
#define DB_SIZE_TREE_DEINSTANCED 0x4
#define DB_SIZE_ATTR 0x8
#define DB_SIZE_FORCE_RECALC 0x10
/**
 * Flag behavior: The OBJ, KEEP, and XPUSH flags tell db5_size to add the total
 * from the object(s) calculations for that size value to the summed total.
 * Specifying multiple flags from the OBJ/KEEP/XPUSH set will result in the
 * smallest specified size being reported. If none of these flags are specified
 * the default is DB_SIZE_OBJ
 *
 * The ATTR flag is optional and tells db5_size whether to report totals with
 * or without the sizes of the attributes stored on the objects added in.  By
 * default, attributes are not included in size calculations.
 *
 * The FORCE_RECALC flag is also optional and will result in a re-evaluation of
 * the stored size information in the directory structures instead of using any
 * stored information from previous db5_size evaluations. This flag should be
 * supplied if the geometry information in the database has changed since the
 * last db5_size call.
 */
extern RT_EXPORT long db5_size(struct db_i *dbip, struct directory *dp, int flags);

/* FIXME: should have gone away with v6.  needed now to pass the minor_type down during read */
extern int rt_binunif_import5_minor_type(struct rt_db_internal *, const struct bu_external *, const mat_t, const struct db_i *, struct resource *, int);

extern const char *rt_binunif_type_to_string(int type);

/* primitive_util.c */

/**
 * Minimum absolute tessellation tolerance (mm).  Tessellations finer than
 * this provide no practical benefit: BRL-CAD's own intersection/collision
 * tolerance floor is ~0.005 mm and display fidelity tops out at ~0.05 mm.
 * We go one order below the tolerance floor.
 * May be overridden with RT_PRIM_MIN_ABS_TOL env variable.
 */
#define PRIM_MIN_ABS_TOL 0.0005

/**
 * Minimum normal (angle) tessellation tolerance (radians).  Ï€/360 â‰ˆ 0.00873 rad
 * (0.5Â°).  At this angle a full circle requires 720 segments â€” already very
 * dense - we go one order below that.
 * May be overridden with RT_PRIM_MIN_NORM_TOL env variable.
 */
#define PRIM_MIN_NORM_TOL (M_PI / 360.0) * 0.1

extern void primitive_hitsort(struct hit h[], int nh);

extern fastf_t prim_min_abs_tol(void);
extern fastf_t prim_min_norm_tol(void);

/* Parameterized internal versions of the public rt_mk_parabola /
 * rt_mk_hyperbola helpers.  The extra min_abs argument lets the
 * caller supply a tolerance floor that was read once per tessellation
 * via prim_min_abs_tol(), avoiding repeated getenv() calls inside the
 * recursive subdivision.  The public API (rt_mk_parabola / rt_mk_hyperbola
 * in rpc.c / rhc.c) simply delegates to these with the caller's min_abs;
 * the deprecated _old wrappers pass SMALL_FASTF to preserve original
 * behavior. */
extern int _rt_mk_parabola(struct rt_pnt_node *pts, fastf_t r, fastf_t b,
	fastf_t dtol, fastf_t ntol, fastf_t min_abs);
extern int _rt_mk_hyperbola(struct rt_pnt_node *pts, fastf_t r, fastf_t b,
	fastf_t c, fastf_t dtol, fastf_t ntol, fastf_t min_abs);

extern fastf_t primitive_get_absolute_tolerance(
	const struct bg_tess_tol *ttol,
	fastf_t rel_to_abs);

extern void primitive_clamp_tess_tol(
	fastf_t *dtol,
	fastf_t *ntol,
	fastf_t bbox_diag);

extern fastf_t primitive_diagonal_samples(
	struct rt_db_internal *ip,
	const struct bview *v,
	const struct bn_tol *tol,
	fastf_t s_size);

extern int approximate_parabolic_curve(
	struct rt_pnt_node *pts,
	fastf_t p,
	int num_new_points);

extern fastf_t primitive_curve_count(
	struct rt_db_internal *ip,
	const struct bn_tol *tol,
	fastf_t curve_scale,
	fastf_t s_size);

extern int approximate_hyperbolic_curve(
	struct rt_pnt_node *pts,
	fastf_t a,
	fastf_t b,
	int num_new_points);

extern void
ellipse_point_at_radian(
	point_t result,
	const vect_t center,
	const vect_t axis_a,
	const vect_t axis_b,
	fastf_t radian);

extern void plot_ellipse(
	struct bu_list *vlfree,
	struct bu_list *vhead,
	const vect_t t,
	const vect_t a,
	const vect_t b,
	int num_points);

extern int _rt_tcl_list_to_int_array(const char *list, int **array, int *array_len);
extern int _rt_tcl_list_to_fastf_array(const char *list, fastf_t **array, int *array_len);

/* view.c */
extern fastf_t solid_point_spacing(const struct bview *gvp, fastf_t solid_width);
extern fastf_t view_avg_sample_spacing(const struct bview *gvp);


#ifdef USE_OPENCL
extern cl_device_id clt_get_cl_device(void);
extern cl_program clt_get_program(cl_context context, cl_device_id device, cl_uint count, const char *filename[], const char *options);


#define CLT_DECLARE_INTERFACE(name) \
    extern size_t clt_##name##_pack(struct bu_pool *pool, struct soltab *stp)

CLT_DECLARE_INTERFACE(tor);
CLT_DECLARE_INTERFACE(tgc);
CLT_DECLARE_INTERFACE(ell);
CLT_DECLARE_INTERFACE(arb);
CLT_DECLARE_INTERFACE(ars);
CLT_DECLARE_INTERFACE(rec);
CLT_DECLARE_INTERFACE(sph);
CLT_DECLARE_INTERFACE(ebm);
CLT_DECLARE_INTERFACE(arbn);
CLT_DECLARE_INTERFACE(part);
CLT_DECLARE_INTERFACE(epa);
CLT_DECLARE_INTERFACE(ehy);
CLT_DECLARE_INTERFACE(bot);
CLT_DECLARE_INTERFACE(eto);
CLT_DECLARE_INTERFACE(rhc);
CLT_DECLARE_INTERFACE(rpc);
CLT_DECLARE_INTERFACE(hrt);
CLT_DECLARE_INTERFACE(superell);
CLT_DECLARE_INTERFACE(hyp);

extern size_t clt_bot_pack(struct bu_pool *pool, struct soltab *stp);
#endif

/**
 * Increase the size of re_boolstack to double the previous size.
 * Depend on bu_realloc() to copy the previous data to the new area
 * when the size is increased.
 */
RT_EXPORT extern void _bool_growstack(struct resource *res);

/**
 * Release the per-processor state variables needed to support
 * rt_shootray()'s use of 'solid pieces'.
 */
RT_EXPORT extern void _res_pieces_clean(struct resource *resp,
					  struct rt_i *rtip);

/**
 * Allocate the per-processor state variables needed to support
 * rt_shootray()'s use of 'solid pieces'.
 */
RT_EXPORT extern void _res_pieces_init(struct resource *resp,
					 struct rt_i *rtip);


/**
 * Generic flat-array ft_vshot() built on a scalar ft_shot().
 *
 * For each ray, calls shotfn() into a temporary seg list and writes the
 * OUTER SPAN (nearest in, farthest out) into segp[i], matching the
 * single-seg vshot convention.  Provides a correct (parity) vshot for
 * primitives whose intersection core is not (yet) vectorized; a
 * primitive's rt_X_vshot() can be a one-line call to this with rt_X_shot.
 */
RT_EXPORT extern void rt_vshot_via_shot(
    int (*shotfn)(struct soltab *, struct xray *, struct application *, struct seg *),
    struct soltab **stp, struct xray **rp, struct seg *segp, int n,
    struct application *ap);

/* Release the buffers owned by the embedded BoT cache. */
extern void rt_bot_resource_free(struct rt_bot_resource *cache);

/* Compress a serialized prep payload in the exact on-disk cache format.
 * Returns nonzero on success and replaces external's buffer and byte count. */
RT_EXPORT extern int _rt_cache_compress_external(struct bu_external *external);

/* Shoot a BoT using prep state owned by another primitive. */
struct bot_specific;
RT_EXPORT extern int rt_bot_shot_specific(
    struct bot_specific *bot, struct soltab *stp, struct xray *rp,
    struct application *ap, struct seg *seghead);


/* Allocation-free BREP surface-tree traversal capacity. */
#define RT_BREP_MAX_LEAVES 128
#define RT_BREP_MAX_HITS 128
#define RT_BREP_DEFAULT_SURFACE_TREE_DEPTH 8

/* Fixed-capacity BREP shot observations for in-librt correctness tests.
 * Solver status indices match the private brep_solver_status_t order in
 * primitives/brep/brep.cpp.  Root classes are CLEAN_HIT, CLEAN_MISS,
 * NEAR_HIT, NEAR_MISS, and CRACK_HIT at values 0 through 4. */
#define RT_BREP_TRACE_MAX_ROOTS 64
#define RT_BREP_TRACE_MAX_EDGES 64
#define RT_BREP_TRACE_MAX_SURFACE_BOXES 64
#define RT_BREP_TRACE_MAX_FOLD_ROOTS 64
#define RT_BREP_TRACE_MAX_LOCAL_ROOTS 64
#define RT_BREP_TRACE_MAX_SINGULAR_SPANS 64
#define RT_BREP_TRACE_MAX_LOCAL_CLUSTERS 64
#define RT_BREP_TRACE_MAX_PHYSICAL_EVENTS 64
#define RT_BREP_TRACE_MAX_LOCAL_SEGMENTS 8
#define RT_BREP_EXPANSION_CAPACITY 128
#define RT_BREP_TRACE_CLEANUP_STAGES 5
#define RT_BREP_TRACE_SOLVER_STATUS_COUNT 11
#define RT_BREP_TRACE_CORRECTOR_STATUS_COUNT 8
#define RT_BREP_TRACE_CORRECTOR_INVALID_INPUT 0
#define RT_BREP_TRACE_CORRECTOR_EVALUATION_FAILED 1
#define RT_BREP_TRACE_CORRECTOR_NONFINITE 2
#define RT_BREP_TRACE_CORRECTOR_DEGENERATE_NORMAL 3
#define RT_BREP_TRACE_CORRECTOR_JACOBIAN_SINGULAR 4
#define RT_BREP_TRACE_CORRECTOR_NO_IMPROVEMENT 5
#define RT_BREP_TRACE_CORRECTOR_ITERATION_LIMIT 6
#define RT_BREP_TRACE_CORRECTOR_CONVERGED 7
#define RT_BREP_TRACE_ENTERING 0
#define RT_BREP_TRACE_LEAVING 1
#define RT_BREP_TRACE_LOCAL_CONTACT 2
#define RT_BREP_TRACE_LOCAL_UNRESOLVED 3
#define RT_BREP_TRACE_BOX_UNRESOLVED 0
#define RT_BREP_TRACE_BOX_RESOLVED_REGULAR 1
#define RT_BREP_TRACE_BOX_RESOLVED_BOUNDARY 2
#define RT_BREP_TRACE_BOX_RESOLVED_CONTACT 3
#define RT_BREP_TRACE_BOX_RESOLVED_REGULAR_PAIR 4
#define RT_BREP_TRACE_BOX_RESOLVED_REGULAR_STREAM 5
#define RT_BREP_TRACE_BOX_RESOLVED_PERIODIC_SELF_SEAM 6
#define RT_BREP_TRACE_BOX_RESOLVED_REPARAMETERIZED_REGULAR 7
/* Regular stream failures add 20 to the component stage. */
#define RT_BREP_COMPONENT_COMPLEMENT 7
#define RT_BREP_COMPONENT_STAGE_COUNT (RT_BREP_COMPONENT_COMPLEMENT + 1)
#define RT_BREP_TRACE_EVENT_REGULAR_INTERIOR 1
#define RT_BREP_TRACE_EVENT_BOUNDARY_FOLD 2
#define RT_BREP_TRACE_EVENT_SEAM_EXISTING 3
#define RT_BREP_TRACE_EVENT_SEAM_CONTINUATION 4
#define RT_BREP_TRACE_EVENT_VERTEX_FAN 5
#define RT_BREP_TRACE_EVENT_MANIFOLD_EDGE 6
#define RT_BREP_TRACE_EVENT_SEAM_CONTACT_EXISTING 7
#define RT_BREP_TRACE_EVENT_SEAM_CONTACT_CONTINUATION 8
#define RT_BREP_TRACE_EVENT_SINGULAR_POLE 9
#define RT_BREP_TRACE_EVENT_REGULAR_NEAR_TRIM 10
#define RT_BREP_TRACE_EVENT_PERIODIC_SELF_SEAM 11
#define RT_BREP_TRACE_EVENT_REPARAMETERIZED_REGULAR 12
#define RT_BREP_TRACE_EVENT_SOURCE_LOCAL_ROOT 1
#define RT_BREP_TRACE_EVENT_SOURCE_FOLD_ROOT 2
#define RT_BREP_TRACE_EVENT_SOURCE_SEAM_CONTINUATION 3
#define RT_BREP_TRACE_EVENT_SOURCE_VERTEX_FAN 4
#define RT_BREP_TRACE_EVENT_SOURCE_MANIFOLD_EDGE 5
#define RT_BREP_TRACE_EVENT_SOURCE_SINGULAR_POLE 6
/* Seam-gap and fold-gap values classify separate trace fields. */
#define RT_BREP_SEAM_GAP_UNAVAILABLE 0
#define RT_BREP_SEAM_GAP_INSIDE 1
#define RT_BREP_SEAM_GAP_OUTSIDE 2
#define RT_BREP_SEAM_GAP_AMBIGUOUS 3
#define RT_BREP_FOLD_GAP_RESOLVED 1
#define RT_BREP_FOLD_GAP_SUBMINIMUM 2
#define RT_BREP_FOLD_GAP_AMBIGUOUS 3
#define RT_BREP_PREPARED_FALLBACK_NONE 0
#define RT_BREP_PREPARED_FALLBACK_NON_SOLID 1
#define RT_BREP_PREPARED_FALLBACK_PLATE 2
#define RT_BREP_PREPARED_FALLBACK_UNSUPPORTED 3
#define RT_BREP_PREPARED_FALLBACK_SURFACE_WORKSPACE 4
#define RT_BREP_PREPARED_FALLBACK_SURFACE_BOXES 5
#define RT_BREP_PREPARED_FALLBACK_UNCERTIFIED 6
#define RT_BREP_PREPARED_FALLBACK_LOCAL_WORKSPACE 7
#define RT_BREP_PREPARED_FALLBACK_ROOT_COVERAGE 8
#define RT_BREP_PREPARED_FALLBACK_EVENT_CLASS 9
#define RT_BREP_PREPARED_FALLBACK_HIT_BUILD 10
#define RT_BREP_PREPARED_FALLBACK_HIT_WORKSPACE 11
#define RT_BREP_PREPARED_FALLBACK_PARTITION 12
#define RT_BREP_PREPARED_FALLBACK_COUNT 13

/* Capacity transitions from the allocation-free legacy transaction to its
 * allocating implementation.  They are independent of prepared-solver
 * fallback reasons: a ray may have a prepared rejection and still complete
 * without either legacy capacity fallback. */
#define RT_BREP_LEGACY_CAPACITY_FALLBACK_LEAF_WORKSPACE 0
#define RT_BREP_LEGACY_CAPACITY_FALLBACK_HIT_WORKSPACE 1
#define RT_BREP_LEGACY_CAPACITY_FALLBACK_COUNT 2

/* Semantic actions retained by legacy hit cleanup.  Each counter records the
 * number of observations removed or coalesced for the named reason.  Keeping
 * these reasons orthogonal makes zero-use branches visible to corpus and
 * production telemetry without changing cleanup authority. */
#define RT_BREP_LEGACY_CLEANUP_COINCIDENT_GRAZING 0
#define RT_BREP_LEGACY_CLEANUP_NEAR_MISS_SHADOW 1
#define RT_BREP_LEGACY_CLEANUP_NEAR_MISS_CRACK_MERGE 2
#define RT_BREP_LEGACY_CLEANUP_NEAR_MISS_CRACK_CANCEL 3
#define RT_BREP_LEGACY_CLEANUP_NEAR_MISS_NONADJACENT_DROP 4
#define RT_BREP_LEGACY_CLEANUP_CLEAN_OVERLAP 5
#define RT_BREP_LEGACY_CLEANUP_NEAR_HIT_SHADOW 6
#define RT_BREP_LEGACY_CLEANUP_NEAR_HIT_CRACK_MERGE 7
#define RT_BREP_LEGACY_CLEANUP_TRIMMED_INVALID 8
#define RT_BREP_LEGACY_CLEANUP_PARAMETER_OOB 9
#define RT_BREP_LEGACY_CLEANUP_ISOLATED_GRAZING 10
#define RT_BREP_LEGACY_CLEANUP_DUPLICATE_CANCEL 11
#define RT_BREP_LEGACY_CLEANUP_DUPLICATE_COLLAPSE 12
#define RT_BREP_LEGACY_CLEANUP_SOLID_COINCIDENT 13
#define RT_BREP_LEGACY_CLEANUP_SOLID_UNMATCHED_ENTER 14
#define RT_BREP_LEGACY_CLEANUP_SOLID_UNMATCHED_LEAVE 15
#define RT_BREP_LEGACY_CLEANUP_SOLID_INTERIOR_WINDING 16
#define RT_BREP_LEGACY_CLEANUP_OPEN_SAME_DIRECTION 17
#define RT_BREP_LEGACY_CLEANUP_OPEN_ODD_ENDPOINT 18
#define RT_BREP_LEGACY_CLEANUP_COUNT 19

/* Orthogonal detail for RT_BREP_PREPARED_FALLBACK_UNCERTIFIED.  These values
 * describe why the prepared proof stopped; they never authorize a different
 * solver decision. */
#define RT_BREP_PREPARED_UNCERTIFIED_NONE 0
#define RT_BREP_PREPARED_UNCERTIFIED_TANGENT_CONTACT 1
#define RT_BREP_PREPARED_UNCERTIFIED_COEFFICIENT_EXPANSION 2
#define RT_BREP_PREPARED_UNCERTIFIED_EXACT_RESTRICTION 3
#define RT_BREP_PREPARED_UNCERTIFIED_REFINEMENT_BUDGET 4
#define RT_BREP_PREPARED_UNCERTIFIED_CORRECTOR 5
#define RT_BREP_PREPARED_UNCERTIFIED_KRAWCZYK_UNIQUENESS 6
#define RT_BREP_PREPARED_UNCERTIFIED_UNKNOWN 7
#define RT_BREP_PREPARED_UNCERTIFIED_COUNT 8

/* Failure stages for the opt-in legacy-seeded regular verifier.  Stage zero
 * means that the complete independent certificate succeeded. */
#define RT_BREP_SEEDED_VERIFY_COMPLETE 0
#define RT_BREP_SEEDED_VERIFY_INPUT 1
#define RT_BREP_SEEDED_VERIFY_CANDIDATES 2
#define RT_BREP_SEEDED_VERIFY_ROOT_CLASS 3
#define RT_BREP_SEEDED_VERIFY_ROOT_MAP 4
#define RT_BREP_SEEDED_VERIFY_COEFFICIENTS 5
#define RT_BREP_SEEDED_VERIFY_LOCAL_ROOT 6
#define RT_BREP_SEEDED_VERIFY_TRIM_DIRECTION 7
#define RT_BREP_SEEDED_VERIFY_DEGREE 8
#define RT_BREP_SEEDED_VERIFY_COMPLEMENT 9
#define RT_BREP_SEEDED_VERIFY_PARTITION 10
#define RT_BREP_SEEDED_VERIFY_STAGE_COUNT 11

/* Decision-only lanes for the shadow BREP routing redesign.  These never
 * change production authority until their corpus and performance gates pass. */
#define RT_BREP_ROUTE_LEGACY_DIRECT 0
#define RT_BREP_ROUTE_SEEDED_ORDINARY_VERIFY 1
#define RT_BREP_ROUTE_EXISTING_COMPLEX_PREPARED 2
#define RT_BREP_ROUTE_LANE_COUNT 3

/* Immutable prep-time routing capabilities.  Capability is necessary but not
 * sufficient for authority: ray-local root and partition checks still apply. */
#define RT_BREP_ROUTE_CAP_PACKED_CONTROLS (1u << 0)
#define RT_BREP_ROUTE_CAP_DEGREE_THEOREM (1u << 1)
#define RT_BREP_ROUTE_CAP_SEEDED_ORDINARY (1u << 2)
#define RT_BREP_ROUTE_CAP_COUNT 3

/* Conservative prep-time routing risks.  UNQUALIFIED deliberately remains on
 * every face until a truth-corpus stratum authorizes a narrower class. */
#define RT_BREP_ROUTE_RISK_UNQUALIFIED (1u << 0)
#define RT_BREP_ROUTE_RISK_UNSUPPORTED (1u << 1)
#define RT_BREP_ROUTE_RISK_REPARAMETERIZED (1u << 2)
#define RT_BREP_ROUTE_RISK_SINGULAR (1u << 3)
#define RT_BREP_ROUTE_RISK_PERIODIC (1u << 4)
#define RT_BREP_ROUTE_RISK_INNER_TRIM (1u << 5)
#define RT_BREP_ROUTE_RISK_TOPOLOGY_BOUNDARY (1u << 6)
#define RT_BREP_ROUTE_RISK_NONMANIFOLD (1u << 7)
#define RT_BREP_ROUTE_RISK_SEAM (1u << 8)
#define RT_BREP_ROUTE_RISK_BOUNDARY_CONTACT_CORRECTION (1u << 9)
#define RT_BREP_ROUTE_RISK_DIRECTIONAL_GRAZING (1u << 10)
#define RT_BREP_ROUTE_RISK_COUNT 11

/* Orthogonal route decision.  The retained base is always legacy.  Optional
 * prepared authority is permitted only by the separate publication gate after
 * a complete, supported whole-ray transaction. */
#define RT_BREP_ROUTE_BASE_LEGACY 0
#define RT_BREP_ROUTE_WORK_NONE 0
#define RT_BREP_ROUTE_WORK_SEEDED_ORDINARY 1
#define RT_BREP_ROUTE_WORK_COMPLEX_PREPARED 2
#define RT_BREP_ROUTE_WORK_COUNT 3
#define RT_BREP_ROUTE_AUTHORITY_LEGACY 0
#define RT_BREP_ROUTE_AUTHORITY_PREPARED 1
#define RT_BREP_ROUTE_QUAL_UNQUALIFIED (1u << 0)
#define RT_BREP_ROUTE_QUAL_EMPTY (1u << 1)
#define RT_BREP_ROUTE_QUAL_CLEAN_ORDINARY (1u << 2)
#define RT_BREP_ROUTE_QUAL_CORRECTION_RISK (1u << 3)
#define RT_BREP_ROUTE_QUAL_UNSUPPORTED (1u << 4)
#define RT_BREP_ROUTE_QUAL_MIXED_HAZARD (1u << 5)
#define RT_BREP_ROUTE_QUAL_COUNT 6

/* Fail-closed feature-cell lookup diagnostics.  Keep these reasons separate:
 * a missing root-to-cell association is a different defect from corrupt or
 * unavailable prep metadata, even though both retain legacy authority. */
#define RT_BREP_ROUTE_LOOKUP_METADATA_UNAVAILABLE 0
#define RT_BREP_ROUTE_LOOKUP_NULL_LEAF 1
#define RT_BREP_ROUTE_LOOKUP_NONLEAF 2
#define RT_BREP_ROUTE_LOOKUP_FACE_INDEX 3
#define RT_BREP_ROUTE_LOOKUP_LEAF_ORDINAL 4
#define RT_BREP_ROUTE_LOOKUP_RECORD_RANGE 5
#define RT_BREP_ROUTE_LOOKUP_CELL_IDENTITY 6
#define RT_BREP_ROUTE_LOOKUP_UNMATCHED_ROOT 7
#define RT_BREP_ROUTE_LOOKUP_REASON_COUNT 8

#define RT_BREP_ROOT_DEGREE_DETAIL_NONE 0
#define RT_BREP_ROOT_DEGREE_DETAIL_INPUT 1
#define RT_BREP_ROOT_DEGREE_DETAIL_BOUNDARY_PIECE 2
#define RT_BREP_ROOT_DEGREE_DETAIL_BOUNDARY_SUBDIVISION 3
#define RT_BREP_ROOT_DEGREE_DETAIL_CROSS_ARITHMETIC 4
#define RT_BREP_ROOT_DEGREE_DETAIL_CROSS_ZERO 5
#define RT_BREP_ROOT_DEGREE_DETAIL_ORIENTATION 6
#define RT_BREP_ROOT_DEGREE_DETAIL_COUNT 7

/* Evidence states for the bounded cell/span missing-root certificate.  A
 * positive count is an exact regular surface-root count for one association,
 * not yet a material hit: localization, duplicate ownership, and trim
 * classification remain separate proof obligations. */
#define RT_BREP_ROUTE_CERT_INCOMPLETE 0
#define RT_BREP_ROUTE_CERT_ROOT_FREE 1
#define RT_BREP_ROUTE_CERT_ROOT_POSITIVE 2
#define RT_BREP_ROUTE_CERT_STATE_COUNT 3

/* Fail-closed reasons for an incomplete cell/span certificate.  Keep these
 * stable so audit corpora can distinguish unsupported geometry from numerical
 * or bounded-resource failures. */
#define RT_BREP_ROUTE_CERT_FAILURE_NONE 0
#define RT_BREP_ROUTE_CERT_FAILURE_INPUT 1
#define RT_BREP_ROUTE_CERT_FAILURE_RAY_FRAME 2
#define RT_BREP_ROUTE_CERT_FAILURE_STATUS2_MAPPING 3
#define RT_BREP_ROUTE_CERT_FAILURE_SINGULAR 4
#define RT_BREP_ROUTE_CERT_FAILURE_OVERLAP 5
#define RT_BREP_ROUTE_CERT_FAILURE_COEFFICIENTS 6
#define RT_BREP_ROUTE_CERT_FAILURE_REPARAMETERIZATION 7
#define RT_BREP_ROUTE_CERT_FAILURE_DETERMINANT 8
#define RT_BREP_ROUTE_CERT_FAILURE_BOUNDARY 9
#define RT_BREP_ROUTE_CERT_FAILURE_ORIENTATION 10
#define RT_BREP_ROUTE_CERT_FAILURE_RESOURCE 11
#define RT_BREP_ROUTE_CERT_FAILURE_COUNT 12

/* Mutually exclusive route-profile phases.  For a timing-sampled decision,
 * their sum covers the measured routing decision plus any selective replay;
 * the ordinary unprofiled path does not read a profiling clock. */
#define RT_BREP_ROUTE_PHASE_ELIGIBILITY_DISPATCH 0
#define RT_BREP_ROUTE_PHASE_DIRECTION_CACHE 1
#define RT_BREP_ROUTE_PHASE_CELL_SPAN 2
#define RT_BREP_ROUTE_PHASE_GRAZING_CONTINUATION 3
#define RT_BREP_ROUTE_PHASE_ROOT_CERTIFICATE 4
#define RT_BREP_ROUTE_PHASE_SELECTIVE_REPLAY 5
#define RT_BREP_ROUTE_PHASE_COUNT 6

struct rt_brep_route_decision {
    int base_transaction;
    int optional_work;
    int publication_authority;
    unsigned int qualification_flags;
    unsigned int capability_flags;
    unsigned int reason_flags;
    size_t candidate_cells;
    size_t hazard_roots;
    size_t contact_roots;
    /* Geometry-invariant span normal hulls are intersected with this ray's
     * direction.  Only spans whose ray-visible subpatches cannot prove
     * transverse are sent to the bounded whole-ray prepared transaction. */
    size_t directional_probe_attempts;
    size_t directional_probe_complete;
    size_t directional_candidate_faces;
    size_t directional_candidate_spans;
    size_t directional_cached_transverse_spans;
    size_t directional_cache_hits;
    size_t directional_cache_misses;
    size_t directional_cache_build_failures;
    size_t directional_cache_box_tests;
    size_t directional_cache_cleared_spans;
    size_t directional_ray_excluded_boxes;
    size_t directional_refined_boxes;
    size_t directional_refined_transverse_boxes;
    /* Traversals first spend a 256-box common-case allowance.  Only an
     * unresolved fixed-workspace traversal enters the continuation stage;
     * these counters distinguish its cost and successful span proofs from
     * hard-budget exhaustion. */
    size_t directional_continuation_attempts;
    size_t directional_continuation_boxes;
    size_t directional_continuation_resolved_spans;
    size_t directional_ambiguous_spans;
    size_t directional_unsupported_spans;
    size_t directional_workspace_overflow;
    size_t directional_grazing_triggered;
    size_t directional_probe_nanoseconds;
    /* Observations for a possible legacy missing root.  The probe is evaluated
     * only for an otherwise supported empty legacy stream.  Direct mode reuses
     * the intersected SurfaceTree feature cells; explicit audit mode selects
     * the same class through an independent correction-cell BVH and also runs
     * whole-face diagnostics.  Only a separately enabled, complete positive
     * cell/span certificate may request the existing atomic prepared
     * transaction; these counters never grant publication authority alone. */
    size_t empty_correction_cells;
    size_t missing_root_candidate_spans;
    size_t missing_root_retained_spans;
    size_t missing_root_restricted_spans;
    size_t missing_root_inconclusive_spans;
    size_t missing_root_workspace_overflow;
    size_t missing_root_prepared_candidate_faces;
    size_t missing_root_prepared_candidate_spans;
    size_t missing_root_prepared_retained_spans;
    size_t missing_root_prepared_only_spans;
    size_t missing_root_prepared_only_retained_spans;
    size_t missing_root_prepared_inconclusive_spans;
    size_t missing_root_prepared_candidate_failures;
    /* Per-cell/span certificate evidence.  Root counts are summed only as
     * association telemetry and must not be interpreted as globally unique
     * roots.  A complete positive set is solely a production routing signal;
     * the independently certified prepared transaction remains responsible
     * for localization, trim classification, ownership, and publication. */
    size_t missing_root_certificate_associations;
    size_t missing_root_certificate_state[RT_BREP_ROUTE_CERT_STATE_COUNT];
    size_t missing_root_certificate_regular_root_count;
    /* Per complete cell, compare its exact regular surface-root count with
     * the conservatively over-counted raw legacy observations in that same
     * cell.  A positive deficit is stronger evidence than a merely positive
     * certificate; absence of a deficit is diagnostic, not negative proof. */
    size_t missing_root_certificate_observed_roots;
    size_t missing_root_certificate_deficit_cells;
    size_t missing_root_certificate_deficit_roots;
    size_t missing_root_certificate_cached_bbox_exclusions;
    size_t missing_root_certificate_hull_exclusions;
    size_t missing_root_certificate_subdivision_attempts;
    size_t missing_root_certificate_subdivision_boxes;
    size_t missing_root_certificate_subdivision_hull_exclusions;
    size_t missing_root_certificate_subdivision_exclusions;
    size_t missing_root_certificate_degree_attempts;
    size_t missing_root_certificate_degree_complete;
    size_t missing_root_certificate_failure_reason[
	RT_BREP_ROUTE_CERT_FAILURE_COUNT];
    size_t missing_root_certificate_degree_failure_detail[
	RT_BREP_ROOT_DEGREE_DETAIL_COUNT];
    size_t missing_root_certificate_boundary_pieces;
    size_t missing_root_certificate_boundary_splits;
    size_t missing_root_certificate_boundary_edges;
    size_t missing_root_certificate_expansion_high_water;
    size_t missing_root_certificate_nanoseconds;
    size_t missing_root_certificate_complete;
    size_t missing_root_certificate_triggered;
    /* A nonempty legacy solve can still collapse during solid winding
     * cleanup when one side of an interval was not found.  This is a
     * stronger missing-root signal than an empty raw stream and permits a
     * bounded, allocation-free, whole-ray refinement replay. */
    size_t legacy_transaction_incomplete;
    size_t selective_refinement_attempted;
    size_t selective_refinement_complete;
    size_t selective_refinement_level;
    size_t selective_refinement_hits;
    size_t selective_refinement_reversal_mismatches;
    size_t selective_refinement_nanoseconds;
    size_t cell_lookup_failures;
    size_t cell_lookup_failure_reasons[RT_BREP_ROUTE_LOOKUP_REASON_COUNT];
    size_t roots_unmapped_after_leaf_overflow;
    size_t decision_nanoseconds;
};

/* Result from the audit-only missing-root fault-injection entry points.  One
 * helper removes all collected raw legacy hits; the incomplete-transaction
 * helper removes one endpoint so solid cleanup observes and discards the
 * unmatched survivor.  Independently prepared/certified evidence remains
 * available so tests can verify recovery and atomic fallback end to end. */
struct rt_brep_route_test_result {
    struct rt_brep_route_decision decision;
    size_t suppressed_legacy_raw_hits;
    size_t suppressed_legacy_route_roots;
    int legacy_root_fault_injected;
    int incomplete_transaction_fault_injected;
    int suppressed_legacy_hit_overflow;
    int suppressed_legacy_root_overflow;
    int optional_attempted;
    int general_prepared_attempted;
    int optional_complete;
    int optional_published;
    int require_empty_partition;
    int prepared_fallback;
    int prepared_uncertified_reason;
};

struct rt_brep_trace_root {
    fastf_t dist;
    fastf_t uv[2];
    fastf_t normal_dot;
    fastf_t trim_distance;
    fastf_t face_trim_distance;
    size_t trim_candidates;
    size_t face_trim_candidates;
    int face_index;
    int adjacent_face_index;
    int trim_status;
    int face_trim_status;
    int hit_class;
    int face_hit_class;
    int direction;
};

struct rt_brep_trace_edge {
    fastf_t distance;
    fastf_t ray_dist;
    fastf_t edge_parameter;
    fastf_t edge_tolerance;
    fastf_t model_tolerance;
    fastf_t declared_tolerance;
    fastf_t measured_discrepancy;
    fastf_t discrepancy_lower_bound;
    fastf_t discrepancy_upper_bound;
    fastf_t discrepancy_bound_tolerance;
    fastf_t lift_distance[2];
    fastf_t face_normal_dot[2];
    fastf_t ray_edge_dot;
    int edge_index;
    int face_index[2];
    size_t candidate_spans;
    size_t discrepancy_bound_cells;
    size_t discrepancy_bound_depth;
    size_t frame_interval_cells;
    int within_edge_tolerance;
    int sector_valid;
    int closest_state;
    int line_state_valid;
    int line_before_state;
    int line_after_state;
    int line_transition_direction;
    int discrepancy_measured;
    int correspondence_screened;
    int correspondence_supported;
    size_t correspondence_cells;
    size_t correspondence_depth;
    int correspondence_exhausted;
    int discrepancy_bounded;
    int discrepancy_bound_exhausted;
    int discrepancy_endpoints_certified;
    int frame_interval_supported;
    int discrepancy_sample_authorized;
    int discrepancy_proof_class;
    int discrepancy_authorized;
    int tolerance_inferred;
};

struct rt_brep_trace_surface_box {
    fastf_t uv_min[2];
    fastf_t uv_max[2];
    fastf_t t_min;
    fastf_t t_max;
    int face_index;
    int span_index;
    int depth;
    int disposition;
    int determinant_sign;
    int uncertified_reason;
};

struct rt_brep_trace_fold_root {
    fastf_t dist;
    fastf_t t_min;
    fastf_t t_max;
    fastf_t uv[2];
    fastf_t uv_min[2];
    fastf_t uv_max[2];
    fastf_t normal_dot;
    fastf_t trim_distance;
    int face_index;
    int span_index;
    int adjacent_face_index;
    int trim_status;
    int hit_class;
    int determinant_sign;
    int direction;
    int parent_box;
};

struct rt_brep_fold_interval_test_result {
    fastf_t gap_minimum;
    fastf_t gap_maximum;
    fastf_t minimum_t_minimum;
    fastf_t minimum_t_maximum;
    int classification;
};

struct rt_brep_trace_local_root {
    fastf_t dist;
    /* Outward source-box interval retained with the certified root. */
    fastf_t t_min;
    fastf_t t_max;
    fastf_t uv[2];
    /* Original-surface parameter and evaluate-once geometric ledger. */
    fastf_t surface_uv[2];
    fastf_t point[3];
    fastf_t normal[3];
    fastf_t derivative_u[3];
    fastf_t derivative_v[3];
    fastf_t residual;
    fastf_t normal_dot;
    fastf_t trim_distance;
    size_t iterations;
    int face_index;
    int span_index;
    int adjacent_face_index;
    int trim_index;
    int trim_status;
    int hit_class;
    int direction;
    int evaluation_valid;
    int derivatives_valid;
};

struct rt_brep_trace_singular_span {
    fastf_t dist;
    fastf_t t_min;
    fastf_t t_max;
    fastf_t uv[2];
    fastf_t normal[3];
    fastf_t line_distance;
    fastf_t boundary_residual;
    int face_index;
    int span_index;
    int side;
    int determinant_sign;
    int direction;
};

struct rt_brep_trace_physical_event {
    fastf_t dist;
    fastf_t t_min;
    fastf_t t_max;
    fastf_t uv[2];
    fastf_t normal[3];
    size_t source_box;
    size_t source_box_count;
    size_t source_root;
    int source_kind;
    int edge_index;
    int vertex_index;
    int face_index;
    int span_index;
    int certificate;
    int determinant_sign;
    int hit_class;
    int trim_status;
    int adjacent_face_index;
    int direction;
};

struct rt_brep_trace_local_cluster {
    fastf_t dist_min;
    fastf_t dist_max;
    fastf_t normal_dot_min;
    fastf_t normal_dot_max;
    size_t roots;
    size_t entering_roots;
    size_t leaving_roots;
    size_t tangent_roots;
    int face_index;
    int classification;
};

/* First failed obligation on the authoritative event path. A null
 * reason means no stop. Strings are literals, never scene pointers. */
struct rt_brep_event_stop {
    const char *reason;
    int box_index;
    int root_index;
    int event_index;
    int source_kind;
    int face_index;
    int span_index;
};


struct rt_brep_shot_trace {
    struct rt_brep_isolation_guide *isolation_guide;
    size_t guided_attempts;
    size_t guided_inclusions;
    size_t guided_contractions;
    size_t guided_range_skips;
    size_t intersected_leaves;
    size_t fixed_leaf_count;
    size_t fixed_leaf_stored;
    size_t fixed_leaf_overflow;
    size_t fixed_leaf_mismatches;
    size_t fixed_leaf_fallback;
    size_t fixed_hit_count;
    size_t fixed_hit_stored;
    size_t fixed_hit_overflow;
    size_t fixed_hit_mismatches;
    size_t fixed_hit_fallback;
    size_t fixed_after_near_miss;
    size_t fixed_after_near_hit;
    size_t fixed_after_grazing;
    size_t fixed_after_duplicates;
    size_t fixed_after_direction_cleanup;
    size_t fixed_cleanup_mismatches;
    size_t legacy_cleanup_actions[RT_BREP_LEGACY_CLEANUP_COUNT];
    size_t legacy_cleanup_action_mismatches;
    size_t trim_queries;
    size_t trim_noalloc_candidates;
    size_t trim_allocating_candidates;
    size_t trim_candidate_mismatches;
    size_t trim_status_mismatches;
    size_t trim_closest_mismatches;
    size_t trim_distance_mismatches;
    size_t trim_equivalence_mismatches;
    size_t face_trim_queries;
    size_t face_trim_candidates;
    size_t face_trim_status_mismatches;
    size_t face_trim_hit_class_mismatches;
    size_t face_trim_adjacency_mismatches;
    size_t face_trim_equivalence_mismatches;
    fastf_t face_trim_max_near_distance_error;
    size_t solver_calls;
    size_t solver_status[RT_BREP_TRACE_SOLVER_STATUS_COUNT];
    size_t candidate_roots;
    size_t stored_roots;
    size_t root_overflow;
    struct rt_brep_trace_root roots[RT_BREP_TRACE_MAX_ROOTS];
    size_t manifold_edges;
    size_t edge_evaluation_failures;
    size_t edge_observations;
    size_t stored_edges;
    size_t edge_overflow;
    size_t edges_within_tolerance;
    size_t prepared_edge_spans;
    size_t candidate_edge_spans;
    size_t supported_surface_faces;
    size_t reparameterized_surface_faces;
    size_t unsupported_surface_faces;
    size_t prepared_surface_spans;
    size_t candidate_surface_spans;
    size_t excluded_surface_spans;
    size_t surface_coefficient_expansion_requests;
    size_t surface_coefficient_expansion_available;
    size_t surface_coefficient_expansion_failures;
    size_t surface_coefficient_expansion_avoided;
    size_t surface_expansion_restriction_attempts;
    size_t surface_expansion_restriction_available;
    size_t surface_expansion_endpoint_restrictions;
    size_t surface_subdivision_boxes;
    size_t surface_rotated_hull_attempts;
    size_t surface_rotated_hull_exclusions;
    size_t surface_rotated_hull_retained;
    size_t surface_rotated_hull_inconclusive;
    size_t surface_clip_attempts;
    size_t surface_clip_contractions;
    size_t surface_clip_u_contractions;
    size_t surface_clip_v_contractions;
    size_t surface_clip_inconclusive;
    size_t surface_clip_restriction_failures;
    fastf_t surface_clip_max_fraction_removed;
    size_t surface_isolated_boxes;
    fastf_t surface_isolated_min_t_width;
    fastf_t surface_isolated_max_t_width;
    size_t surface_corrector_attempts;
    size_t surface_corrector_converged;
    size_t surface_corrector_status[RT_BREP_TRACE_CORRECTOR_STATUS_COUNT];
    size_t surface_terminal_expansion_attempts;
    size_t surface_terminal_expansion_available;
    size_t surface_terminal_expansion_exclusions;
    size_t surface_terminal_expansion_krawczyk;
    size_t surface_terminal_expansion_failures;
    size_t surface_terminal_expansion_refinements;
    size_t surface_terminal_expansion_budget_exhausted;
    size_t surface_terminal_expansion_high_water;
    size_t surface_krawczyk_boxes;
    size_t surface_krawczyk_min_depth;
    size_t surface_krawczyk_max_depth;
    size_t surface_regular_orientation_attempts;
    size_t surface_regular_orientation_signed;
    size_t surface_regular_orientation_uncertain;
    size_t surface_regular_orientation_failures;
    size_t surface_fold_certificates_deferred;
    size_t surface_fold_attempts;
    size_t surface_fold_candidates;
    size_t surface_fold_krawczyk_attempts;
    size_t surface_fold_krawczyk_available;
    size_t surface_fold_krawczyk_certified;
    size_t surface_fold_restriction_failures;
    size_t surface_fold_expansion_attempts;
    size_t surface_fold_expansion_available;
    size_t surface_fold_expansion_certified;
    size_t surface_fold_expansion_failures;
    size_t surface_fold_expansion_contraction_attempts;
    size_t surface_fold_expansion_contracted;
    size_t surface_fold_expansion_contraction_empty;
    size_t surface_fold_expansion_contraction_unchanged;
    size_t surface_fold_expansion_high_water;
    size_t surface_fold_corridor_attempts;
    size_t surface_fold_corridor_available;
    size_t surface_fold_corridor_regular_signed;
    size_t surface_fold_corridor_boundaries_opposed;
    size_t surface_fold_corridor_determinant_signed;
    size_t surface_fold_corridor_unique;
    size_t surface_fold_corridor_graph_attempts;
    size_t surface_fold_corridor_graph_certified;
    size_t surface_fold_corridor_graph_boxes;
    size_t surface_fold_corridor_graph_contractions;
    size_t surface_fold_corridor_graph_failures;
    size_t surface_fold_corridor_graph_restriction_failures;
    size_t surface_fold_corridor_graph_determinant_failures;
    size_t surface_fold_corridor_graph_sign_conflicts;
    size_t surface_fold_corridor_graph_depth_exhausted;
    size_t surface_fold_corridor_graph_workspace_exhausted;
    size_t surface_fold_corridor_graph_interval_attempts;
    size_t surface_fold_corridor_graph_interval_signed;
    size_t surface_fold_corridor_graph_interval_excluded;
    size_t surface_fold_corridor_graph_interval_contractions;
    size_t surface_fold_corridor_graph_exact_fallbacks;
    size_t surface_fold_corridor_graph_parent_restrictions;
    size_t surface_fold_interval_contract_attempts;
    size_t surface_fold_interval_contractions;
    size_t surface_fold_interval_exclusions;
    size_t surface_fold_exact_contract_fallbacks;
    size_t surface_fold_boundary_existence_attempts;
    size_t surface_fold_boundary_existence_available;
    size_t surface_fold_boundary_existence_certified;
    size_t surface_fold_boundary_existence_contractions;
    size_t surface_fold_boundary_existence_failures;
    size_t surface_fold_strip_build_attempts;
    size_t surface_fold_strip_build_available;
    size_t surface_fold_strip_build_avoided;
    size_t surface_fold_strip_excluded;
    size_t surface_fold_strip_boxes;
    size_t surface_fold_strip_contractions;
    size_t surface_fold_strip_restriction_failures;
    size_t surface_fold_strip_arithmetic_failures;
    size_t surface_fold_strip_depth_exhausted;
    size_t surface_fold_strip_workspace_exhausted;
    size_t surface_fold_complete;
    size_t surface_fold_roots;
    size_t stored_surface_fold_roots;
    size_t surface_fold_root_overflow;
    size_t surface_fold_root_failures;
    size_t surface_fold_localization_attempts;
    size_t surface_fold_localization_certified;
    size_t surface_fold_localization_contractions;
    size_t surface_fold_localization_failures;
    size_t surface_fold_direction_checks;
    size_t surface_fold_direction_mismatches;
    size_t surface_fold_trim_queries;
    size_t surface_fold_trim_candidates;
    size_t surface_fold_trim_failures;
    size_t surface_fold_topology_pairs;
    size_t surface_fold_duplicate_events;
    size_t surface_fold_material_pairs;
    size_t surface_fold_void_pairs;
    size_t surface_fold_resolved_pairs;
    size_t surface_fold_subminimum_contacts;
    size_t surface_fold_tolerance_ambiguous;
    size_t surface_fold_unmatched_roots;
    size_t surface_fold_mixed_pairs;
    size_t surface_fold_promoted_pairs;
    fastf_t surface_fold_minimum_t;
    fastf_t surface_fold_pair_gap_min;
    fastf_t surface_fold_pair_gap_max;
    fastf_t surface_fold_segment_in;
    fastf_t surface_fold_segment_out;
    size_t surface_fold_corridor_failures;
    size_t surface_fold_corridor_high_water;
    fastf_t surface_fold_min_determinant_ratio;
    fastf_t surface_fold_best_image_excess;
    fastf_t surface_fold_expansion_min_determinant_ratio;
    fastf_t surface_fold_expansion_best_image_excess;
    size_t surface_subdivision_max_depth;
    size_t surface_workspace_high_water;
    size_t surface_workspace_exhausted;
    size_t stored_surface_boxes;
    size_t surface_box_overflow;
    struct rt_brep_trace_surface_box
	surface_boxes[RT_BREP_TRACE_MAX_SURFACE_BOXES];
    struct rt_brep_trace_fold_root
	surface_fold_roots_data[RT_BREP_TRACE_MAX_FOLD_ROOTS];
    size_t local_root_attempts;
    size_t local_root_candidates;
    size_t stored_local_roots;
    size_t local_root_overflow;
    size_t local_root_failures;
    size_t local_root_duplicates;
    size_t local_corrector_status[RT_BREP_TRACE_CORRECTOR_STATUS_COUNT];
    size_t local_corrector_failure_ratios;
    fastf_t local_corrector_min_failure_ratio;
    fastf_t local_corrector_max_failure_ratio;
    size_t local_trim_queries;
    size_t local_trim_candidates;
    size_t local_trim_failures;
    struct rt_brep_trace_local_root
	local_roots[RT_BREP_TRACE_MAX_LOCAL_ROOTS];
    size_t surface_singular_attempts;
    size_t surface_singular_line_candidates;
    size_t surface_singular_collapsed_sides;
    size_t surface_singular_deflated_exclusions;
    size_t surface_singular_determinant_signed;
    size_t surface_singular_resolved_spans;
    size_t surface_singular_span_failures;
    size_t stored_surface_singular_spans;
    size_t surface_singular_span_overflow;
    size_t surface_singular_expansion_high_water;
    fastf_t surface_singular_max_line_distance;
    fastf_t surface_singular_max_boundary_residual;
    struct rt_brep_trace_singular_span
	surface_singular_spans[RT_BREP_TRACE_MAX_SINGULAR_SPANS];
    size_t physical_event_attempts;
    size_t physical_event_regular;
    size_t physical_event_regular_component_attempts;
    size_t physical_event_regular_component_certified;
    size_t physical_event_regular_component_boxes;
    size_t physical_event_regular_component_roots;
    int physical_event_regular_component_failure_stage;
    size_t physical_event_regular_pair_attempts;
    size_t physical_event_regular_pair_certified;
    size_t physical_event_regular_pair_boxes;
    size_t physical_event_regular_pair_roots;
    size_t physical_event_regular_pair_complement_visited;
    size_t physical_event_regular_pair_complement_high_water;
    int physical_event_regular_pair_failure_stage;
    size_t physical_event_regular_stream_attempts;
    size_t physical_event_regular_stream_certified;
    size_t physical_event_regular_stream_components;
    size_t physical_event_regular_stream_boxes;
    size_t physical_event_regular_stream_roots;
    int physical_event_regular_stream_failure_stage;
    size_t physical_event_periodic_self_seam_attempts;
    size_t physical_event_periodic_self_seam_certified;
    size_t physical_event_periodic_self_seam_failures;
    size_t physical_event_periodic_self_seam_boxes;
    size_t physical_event_periodic_self_seam_roots;
    size_t physical_event_periodic_self_seam_fold_roots;
    int physical_event_periodic_self_seam_failure_stage;
    size_t physical_event_reparameterized_regular_attempts;
    size_t physical_event_reparameterized_regular_certified;
    size_t physical_event_reparameterized_regular_failures;
    size_t physical_event_reparameterized_regular_boxes;
    size_t physical_event_reparameterized_regular_roots;
    int physical_event_reparameterized_regular_failure_stage;
    size_t physical_event_singular_attempts;
    size_t physical_event_singular_candidates;
    size_t physical_event_singular_certified;
    size_t physical_event_singular_failures;
    size_t physical_event_singular_owned_spans;
    size_t physical_event_singular_normal_checks;
    size_t physical_event_singular_normal_mismatches;
    size_t physical_event_boundary;
    size_t physical_event_seam;
    size_t physical_event_seam_attempts;
    size_t physical_event_seam_root_candidates;
    size_t physical_event_seam_closure_candidates;
    size_t physical_event_seam_continuation_candidates;
    size_t physical_event_seam_population_screens;
    size_t physical_event_seam_population_rejected;
    size_t physical_event_seam_certified;
    size_t physical_event_seam_failures;
    size_t physical_event_seam_ownership_failures;
    size_t physical_event_seam_witness_failures;
    size_t physical_event_seam_edge_only_candidates;
    size_t physical_event_seam_box_failures;
    size_t physical_event_seam_root_coverage_failures;
    size_t physical_event_seam_witness_boxes;
    size_t physical_event_seam_witness_roots;
    size_t physical_event_seam_contact_pairs;
    size_t physical_event_seam_contact_boxes;
    size_t physical_event_seam_contact_roots;
    size_t physical_event_seam_contact_miss_roots;
    size_t physical_event_seam_declared_contact_pairs;
    size_t physical_event_seam_local_root_attempts;
    size_t physical_event_seam_local_root_available;
    size_t physical_event_seam_local_root_certified;
    size_t physical_event_seam_local_root_extensions;
    size_t physical_event_seam_local_root_tube_failures;
    fastf_t physical_event_seam_local_root_radius;
    fastf_t physical_event_seam_local_root_model_image;
    fastf_t physical_event_seam_local_root_edge_upper;
    fastf_t physical_event_seam_local_root_trim_upper;
    fastf_t physical_event_seam_local_root_tube_tolerance;
    fastf_t physical_event_seam_local_root_tube_roundoff;
    size_t physical_event_seam_oblique_pairs;
    size_t physical_event_seam_oblique_cells;
    size_t physical_event_seam_oblique_box_links;
    size_t physical_event_seam_source_union_certified;
    size_t physical_event_seam_source_union_boxes;
    size_t physical_event_seam_source_union_root_boxes;
    size_t physical_event_seam_tight_source_attempts;
    size_t physical_event_seam_tight_source_certified;
    size_t prepared_vertex_records;
    size_t supported_vertex_records;
    size_t physical_event_vertex;
    size_t physical_event_vertex_attempts;
    size_t physical_event_vertex_candidates;
    size_t physical_event_vertex_certified;
    size_t physical_event_vertex_failures;
    size_t physical_event_vertex_winding_checks;
    size_t physical_event_vertex_winding_ambiguous;
    size_t physical_event_vertex_owned_boxes;
    size_t physical_event_vertex_owned_roots;
    size_t physical_event_edge;
    size_t physical_event_edge_contacts;
    size_t physical_event_edge_attempts;
    size_t physical_event_edge_candidates;
    size_t physical_event_edge_certified;
    size_t physical_event_edge_failures;
    int physical_event_edge_candidate_failure_stage;
    size_t physical_event_edge_lift_witnesses;
    size_t physical_event_edge_tolerance_transitions;
    size_t physical_event_edge_joint_attempts;
    size_t physical_event_edge_joint_components;
    size_t physical_event_edge_joint_boxes;
    size_t physical_event_edge_joint_roots;
    size_t physical_event_edge_joint_complement_visited;
    size_t physical_event_edge_joint_complement_high_water;
    int physical_event_edge_joint_failure_stage;
    size_t physical_event_edge_owned_boxes;
    size_t physical_event_edge_owned_roots;
    size_t physical_event_clean_outside;
    size_t physical_event_near_trim;
    struct rt_brep_event_stop event_stop;
    size_t physical_event_unresolved;
    size_t physical_event_direction_checks;
    size_t physical_event_direction_mismatches;
    size_t physical_event_overflow;
    size_t physical_event_complete;
    size_t physical_event_state_failures;
    size_t physical_event_material_segments;
    size_t physical_event_subminimum_contacts;
    size_t physical_event_tolerance_ambiguous;
    size_t stored_physical_events;
    struct rt_brep_trace_physical_event
	physical_events[RT_BREP_TRACE_MAX_PHYSICAL_EVENTS];
    size_t legacy_unique_roots;
    size_t legacy_unique_roots_matched;
    size_t legacy_unique_roots_unmatched;
    size_t local_unique_roots;
    size_t local_unique_roots_matched;
    size_t local_unique_roots_unmatched;
    size_t matched_root_events;
    size_t root_event_mismatches;
    size_t root_trim_status_mismatches;
    size_t root_hit_class_mismatches;
    size_t root_near_side_equivalences;
    size_t root_direction_mismatches;
    size_t root_adjacency_mismatches;
    fastf_t root_match_max_t_error;
    fastf_t root_match_max_uv_error;
    fastf_t root_match_max_trim_error;
    fastf_t root_match_max_normal_dot_error;
    size_t seeded_verify_attempts;
    size_t seeded_verify_complete;
    size_t seeded_verify_legacy_groups;
    size_t seeded_verify_candidate_faces;
    size_t seeded_verify_candidate_spans;
    size_t seeded_verify_hull_excluded_spans;
    size_t seeded_verify_mapped_roots;
    size_t seeded_verify_local_attempts;
    size_t seeded_verify_local_certified;
    size_t seeded_verify_degree_attempts;
    size_t seeded_verify_degree_complete;
    size_t seeded_verify_degree_determinant_failures;
    size_t seeded_verify_degree_boundary_failures;
    size_t seeded_verify_degree_orientation_failures;
    size_t seeded_verify_degree_count_mismatches;
    size_t seeded_verify_degree_sign_mismatches;
    size_t seeded_verify_degree_count_low;
    size_t seeded_verify_degree_count_high;
    size_t seeded_verify_degree_mismatch_local_exact;
    size_t seeded_verify_degree_mismatch_local_inexact;
    size_t seeded_verify_degree_extra_local_roots;
    size_t seeded_verify_degree_extra_local_trimmed;
    size_t seeded_verify_degree_extra_local_untrimmed;
    size_t seeded_verify_degree_surplus_empty;
    size_t seeded_verify_degree_surplus_seeded;
    size_t seeded_verify_degree_surplus_corrector_attempts;
    size_t seeded_verify_degree_surplus_corrector_converged;
    size_t seeded_verify_degree_surplus_local_attempts;
    size_t seeded_verify_degree_surplus_local_certified;
    size_t seeded_verify_degree_surplus_trimmed_certified;
    size_t seeded_verify_degree_surplus_untrimmed;
    size_t seeded_verify_degree_surplus_nanoseconds;
    size_t seeded_verify_degree_root_count;
    size_t seeded_verify_degree_seed_count;
    size_t seeded_verify_degree_boundary_pieces;
    size_t seeded_verify_degree_boundary_splits;
    size_t seeded_verify_degree_boundary_edges;
    size_t seeded_verify_degree_expansion_high_water;
    size_t seeded_verify_degree_nanoseconds;
    size_t seeded_verify_degree_complement_agreements;
    size_t seeded_verify_degree_complement_disagreements;
    size_t seeded_verify_degree_failure_detail[RT_BREP_ROOT_DEGREE_DETAIL_COUNT];
    size_t seeded_verify_complement_visited;
    size_t seeded_verify_complement_high_water;
    size_t seeded_verify_partition_events;
    size_t seeded_verify_nanoseconds;
    size_t seeded_verify_stage_nanoseconds[RT_BREP_SEEDED_VERIFY_STAGE_COUNT];
    int seeded_verify_failure_stage;
    int seeded_route_lane;
    unsigned int seeded_route_capability_flags;
    unsigned int seeded_route_risk_flags;
    size_t route_decision_attempts;
    struct rt_brep_route_decision route_decision;
    /* Profile-only timing lives with the opt-in trace rather than enlarging
     * the production route decision returned for every B-Rep shot. */
    size_t route_phase_nanoseconds[RT_BREP_ROUTE_PHASE_COUNT];
    /* Audit-only positive control: rerun the decision with the observed
     * correction-risk roots hidden, then record whether the independent
     * missing-root probe would have raised a signal. */
    size_t missing_root_counterfactual_attempts;
    struct rt_brep_route_decision missing_root_counterfactual;
    size_t local_event_groups;
    size_t local_event_contacts;
    size_t local_event_clean_misses;
    size_t local_candidate_hits;
    size_t local_candidate_failures;
    size_t local_candidate_overflow;
    size_t local_candidate_after_near_miss;
    size_t local_candidate_after_near_hit;
    size_t local_candidate_after_grazing;
    size_t local_candidate_after_duplicates;
    size_t local_candidate_after_direction_cleanup;
    size_t local_candidate_stage_mismatches;
    size_t local_candidate_semantic_stage_mismatches;
    /* Near miss, near hit, grazing, duplicate, and direction cleanup. */
    size_t local_candidate_semantic_stage[RT_BREP_TRACE_CLEANUP_STAGES];
    size_t local_candidate_hit_mismatches;
    size_t local_event_hits;
    size_t local_event_failures;
    size_t local_event_overflow;
    size_t local_event_after_near_miss;
    size_t local_event_after_near_hit;
    size_t local_event_after_grazing;
    size_t local_event_after_duplicates;
    size_t local_event_after_direction_cleanup;
    size_t local_event_stage_mismatches;
    size_t local_event_hit_mismatches;
    size_t local_event_count_mismatches;
    size_t local_event_t_mismatches;
    size_t local_event_face_mismatches;
    size_t local_event_trim_mismatches;
    size_t local_event_edge_mismatches;
    size_t local_event_class_mismatches;
    size_t local_event_direction_mismatches;
    size_t local_event_adjacency_mismatches;
    size_t local_event_repaired;
    size_t local_event_final_hits;
    size_t local_event_final_segments;
    size_t local_event_final_mismatches;
    fastf_t local_event_max_t_error;
    size_t local_event_stored_segments;
    size_t local_event_segment_overflow;
    fastf_t local_event_segment_in[RT_BREP_TRACE_MAX_LOCAL_SEGMENTS];
    fastf_t local_event_segment_out[RT_BREP_TRACE_MAX_LOCAL_SEGMENTS];
    size_t prepared_preflight_attempts;
    size_t prepared_preflight_available;
    size_t prepared_preflight_candidate_faces;
    size_t prepared_preflight_candidate_spans;
    size_t prepared_preflight_early_fallbacks;
    int prepared_preflight_fallback;
    /* Selective publication currently certifies only empty corrections whose
     * prepared proof retains no surface candidate box. */
    size_t prepared_require_surface_box_free;
    size_t prepared_selective_class_rejections;
    size_t prepared_selective_candidate_surface_spans;
    size_t prepared_selective_subdivision_boxes;
    size_t prepared_selective_surface_boxes;
    size_t prepared_production_attempts;
    size_t prepared_production_eligible;
    size_t prepared_production_selected;
    int prepared_production_fallback;
    int prepared_production_uncertified_reason;
    size_t prepared_production_hits;
    size_t prepared_hit_cached_evaluations;
    size_t prepared_hit_surface_evaluations;
    fastf_t local_cluster_tolerance;
    size_t local_root_clusters;
    size_t stored_local_clusters;
    size_t local_cluster_overflow;
    struct rt_brep_trace_local_cluster
	local_clusters[RT_BREP_TRACE_MAX_LOCAL_CLUSTERS];
    struct rt_brep_trace_edge edges[RT_BREP_TRACE_MAX_EDGES];
    size_t raw_hits;
    size_t after_near_miss;
    size_t after_near_hit;
    size_t after_grazing;
    size_t after_duplicates;
    size_t after_direction_cleanup;
    size_t final_hits;
    size_t final_segments;
    size_t closure_candidates;
    fastf_t closure_edge_dist;
    fastf_t closure_existing_dist;
    int closure_edge_index;
    int closure_missing_direction;
    size_t continuation_attempts;
    size_t continuation_candidates;
    size_t continuation_iterations;
    fastf_t continuation_dist;
    fastf_t continuation_uv[2];
    fastf_t continuation_residual;
    fastf_t continuation_normal_dot;
    int continuation_face_index;
    int continuation_span_index;
    int continuation_adjacent_face_index;
    size_t continuation_certificate_boxes;
    size_t continuation_certificate_isolated;
    size_t continuation_certificate_root_boxes;
    size_t continuation_certificate_workspace;
    size_t continuation_certificate_exhausted;
    size_t continuation_certificate_existing_overlap;
    size_t continuation_certificate_krawczyk_attempts;
    size_t continuation_certificate_krawczyk_available;
    size_t continuation_certificate_krawczyk_certified;
    size_t continuation_certificate_complement_boxes;
    size_t continuation_certificate_complement_excluded;
    size_t continuation_certificate_complement_max_depth;
    size_t continuation_certified_candidates;
    fastf_t continuation_certificate_t_min;
    fastf_t continuation_certificate_t_max;
    size_t closure_shadow_segments;
    fastf_t closure_shadow_in_dist;
    fastf_t closure_shadow_out_dist;
};

struct rt_brep_interval_test_result {
    fastf_t function_minimum[2];
    fastf_t function_maximum[2];
    fastf_t jacobian_minimum[2][2];
    fastf_t jacobian_maximum[2][2];
};

struct rt_brep_coefficient_test_result {
    fastf_t function_minimum[2];
    fastf_t function_maximum[2];
    fastf_t ray_minimum;
    fastf_t ray_maximum;
    int expansion_available;
    size_t expansion_high_water;
    fastf_t expansion_function_minimum[2];
    fastf_t expansion_function_maximum[2];
};

struct rt_brep_linear_hull_test_result {
    fastf_t minimum[2];
    fastf_t maximum[2];
    int excluded;
};

#define RT_BREP_FOLD_TEST_MAX_CANDIDATES 4
#define RT_BREP_DETERMINANT_TEST_MAX_ORDER 30
#define RT_BREP_DETERMINANT_TEST_MAX_COEFFICIENTS 900

struct rt_brep_fold_test_result {
    int frame_available;
    int regular_direction;
    int capacity_exhausted;
    size_t samples;
    size_t regular_solves;
    size_t brackets;
    size_t candidate_count;
    fastf_t uv[RT_BREP_FOLD_TEST_MAX_CANDIDATES][2];
    fastf_t residual[RT_BREP_FOLD_TEST_MAX_CANDIDATES];
    fastf_t weak_bracket_width[RT_BREP_FOLD_TEST_MAX_CANDIDATES];
};

struct rt_brep_determinant_test_result {
    int u_order;
    int v_order;
    fastf_t minimum[RT_BREP_DETERMINANT_TEST_MAX_COEFFICIENTS];
    fastf_t maximum[RT_BREP_DETERMINANT_TEST_MAX_COEFFICIENTS];
};

struct rt_brep_krawczyk_test_result {
    int available;
    int certified;
    fastf_t determinant_ratio;
    fastf_t image_minimum[2];
    fastf_t image_maximum[2];
};

struct rt_brep_local_root_test_result {
    int available;
    int certified;
    int model_image_available;
    size_t attempts;
    size_t expansion_high_water;
    size_t model_expansion_high_water;
    fastf_t normalized_root[2];
    fastf_t span_minimum[2];
    fastf_t span_maximum[2];
    fastf_t determinant_ratio;
    fastf_t radius;
    fastf_t correction_bound;
    fastf_t contraction_bound;
    fastf_t model_image_displacement;
    fastf_t weight_minimum;
    fastf_t weight_maximum;
    fastf_t image_minimum[2];
    fastf_t image_maximum[2];
};

struct rt_brep_prep_stats {
    /* Adaptive depth after mandatory closed-seam and knot decomposition. */
    int surface_tree_depth_limit;
    /* Physical depth including both structural and adaptive levels. */
    int surface_tree_maximum_depth;
    size_t surface_tree_nodes;
    size_t surface_tree_leaves;
    size_t curve_trees;
    size_t curve_tree_leaves;
    size_t bezier_spans;
    size_t packed_surface_controls;
    size_t packed_surface_control_values;
    unsigned int routing_capability_flags;
    unsigned int routing_risk_flags;
    size_t routing_seeded_faces;
    size_t routing_seeded_spans;
    size_t routing_unqualified_faces;
    size_t routing_unsupported_faces;
    size_t routing_reparameterized_faces;
    size_t routing_singular_spans;
    size_t routing_periodic_faces;
    size_t routing_inner_trim_faces;
    size_t routing_boundary_faces;
    size_t routing_nonmanifold_faces;
    size_t routing_seam_faces;
    size_t routing_feature_cells;
    size_t routing_seeded_cells;
    size_t routing_unsupported_cells;
    size_t routing_trim_boundary_cells;
    size_t routing_domain_boundary_cells;
    size_t routing_correction_cells;
    size_t routing_feature_cell_span_bindings;
    size_t routing_cell_span_packs;
    size_t routing_complete_cell_span_packs;
    size_t routing_cell_span_control_intervals;
    size_t routing_cell_span_subpatch_boxes;
    size_t routing_cell_span_pack_budget_bytes;
    size_t routing_cell_span_pack_used_bytes;
    size_t routing_direction_cache_bytes;
    size_t routing_direction_cache_capacity;
    size_t routing_direction_cache_ready_entries;
    size_t routing_correction_bvh_nodes;
    size_t surface_tree_build_microseconds;
    /* Retained bytes owned by the prepared primitive.  These counts include
     * allocated container capacity but exclude allocator bookkeeping. */
    size_t retained_bytes;
    size_t retained_used_bytes;
    size_t retained_unused_capacity_bytes;
    size_t retained_core_bytes;
    size_t retained_brep_bytes;
    size_t retained_surface_tree_bytes;
    size_t retained_curve_tree_bytes;
    size_t retained_edge_bytes;
    size_t retained_surface_bytes;
    size_t retained_hierarchy_bytes;
    size_t retained_routing_bytes;
    size_t retained_vertex_bytes;
    /* Unused container/arena capacity attributed to the categories above.
     * ON_Brep does not expose an equivalent breakdown. */
    size_t retained_surface_tree_unused_capacity_bytes;
    size_t retained_curve_tree_unused_capacity_bytes;
    size_t retained_edge_unused_capacity_bytes;
    size_t retained_surface_unused_capacity_bytes;
    size_t retained_hierarchy_unused_capacity_bytes;
    size_t retained_routing_unused_capacity_bytes;
    size_t retained_vertex_unused_capacity_bytes;
    size_t retained_routing_feature_cell_unused_capacity_bytes;
    size_t retained_routing_binding_unused_capacity_bytes;
    size_t retained_routing_pack_unused_capacity_bytes;
    size_t retained_routing_control_unused_capacity_bytes;
    size_t retained_routing_subpatch_unused_capacity_bytes;
    size_t retained_routing_bvh_unused_capacity_bytes;
};

#define RT_BREP_SOURCE_UNION_TEST_ROOT 1
#define RT_BREP_SOURCE_UNION_TEST_CANDIDATE 2

struct rt_brep_source_union_test_box {
    fastf_t uv_minimum[2];
    fastf_t uv_maximum[2];
    fastf_t t_minimum;
    fastf_t t_maximum;
    int role;
};

struct rt_brep_source_union_test_result {
    int component_complete;
    int krawczyk_attempted;
    int certified;
    size_t eligible_boxes;
    size_t root_boxes;
    size_t component_boxes;
    fastf_t uv_minimum[2];
    fastf_t uv_maximum[2];
};

#define RT_BREP_ROOT_DEGREE_COMPLETE 0
#define RT_BREP_ROOT_DEGREE_INPUT 1
#define RT_BREP_ROOT_DEGREE_DETERMINANT 2
#define RT_BREP_ROOT_DEGREE_BOUNDARY 3
#define RT_BREP_ROOT_DEGREE_ORIENTATION 4

struct rt_brep_root_degree_test_result {
    int available;
    int determinant_sign;
    int degree;
    size_t root_count;
    int failure_stage;
    int failure_detail;
    size_t boundary_pieces;
    size_t boundary_splits;
    size_t boundary_edges;
    size_t expansion_high_water;
};

#define RT_BREP_TRIM_INTERVAL_TEST_MAX_SPANS 4
#define RT_BREP_TRIM_INTERVAL_TEST_MAX_ORDER 16

struct rt_brep_trim_interval_test_span {
    int order;
    fastf_t domain_minimum;
    fastf_t domain_maximum;
    fastf_t control[RT_BREP_TRIM_INTERVAL_TEST_MAX_ORDER][3];
};

struct rt_brep_trim_interval_test_result {
    int available;
    fastf_t uv_minimum[2];
    fastf_t uv_maximum[2];
    fastf_t derivative_minimum[2];
    fastf_t derivative_maximum[2];
};

struct rt_brep_corridor_test_result {
    int available;
    int regular_derivative_signed;
    int regular_boundaries_opposed;
    int determinant_signed;
    int unique;
    int determinant_sign;
};

struct rt_brep_fold_graph_test_result {
    int available;
    int regular_derivative_signed;
    int regular_boundaries_opposed;
    int whole_determinant_signed;
    int graph_determinant_signed;
    int determinant_sign;
    int boundary_existence_available;
    int boundary_existence_certified;
    int system_excluded;
    size_t graph_boxes;
    size_t graph_contractions;
    size_t graph_interval_attempts;
    size_t graph_interval_signed;
    size_t graph_interval_excluded;
    size_t graph_interval_contractions;
    size_t graph_exact_fallbacks;
    size_t graph_restriction_failures;
    size_t graph_determinant_failures;
    size_t graph_sign_conflicts;
    size_t graph_depth_exhausted;
    size_t graph_workspace_exhausted;
    size_t boundary_existence_contractions;
    size_t strip_boxes;
    size_t strip_contractions;
    size_t strip_restriction_failures;
    size_t strip_arithmetic_failures;
    size_t strip_depth_exhausted;
    size_t strip_workspace_exhausted;
    size_t expansion_high_water;
};

RT_EXPORT extern const char *_rt_brep_unique_box_test(
    const fastf_t *polynomial, int order, fastf_t root, int sign);
RT_EXPORT extern int _rt_brep_interval_test(
    const fastf_t *first_coefficients, const fastf_t *second_coefficients,
    int u_order, int v_order, const fastf_t coefficient_error[2],
    const fastf_t root[2], struct rt_brep_interval_test_result *result);
RT_EXPORT extern int _rt_brep_interval_product_test(
    const fastf_t first[2], const fastf_t second[2], fastf_t result[2]);
RT_EXPORT extern int _rt_brep_expansion_interval_product_test(
    const fastf_t first[2], const fastf_t second[2], fastf_t result[2],
    size_t *expansion_high_water);
RT_EXPORT extern int _rt_brep_interval_divide_test(
    const fastf_t numerator[2], const fastf_t denominator[2],
    fastf_t result[2]);
RT_EXPORT extern int _rt_brep_linear_hull_test(
    const fastf_t *first_coefficients, const fastf_t *second_coefficients,
    size_t count, const fastf_t coefficient_error[2],
    const fastf_t transform[2][2],
    struct rt_brep_linear_hull_test_result *result);
RT_EXPORT extern int _rt_brep_fold_test(
    const fastf_t *first_coefficients, const fastf_t *second_coefficients,
    int u_order, int v_order, const fastf_t coefficient_error[2],
    struct rt_brep_fold_test_result *result);
RT_EXPORT extern int _rt_brep_determinant_test(
    const fastf_t *first_coefficients, const fastf_t *first_error,
    const fastf_t *second_coefficients, const fastf_t *second_error,
    int u_order, int v_order,
    struct rt_brep_determinant_test_result *result);
RT_EXPORT extern int _rt_brep_determinant_restrict_test(
    const fastf_t *input_minimum, const fastf_t *input_maximum,
    int u_order, int v_order, const fastf_t minimum[2],
    const fastf_t maximum[2], fastf_t *output_minimum,
    fastf_t *output_maximum);
RT_EXPORT extern int _rt_brep_root_degree_test(
    const fastf_t *first_coefficients, const fastf_t *first_error,
    const fastf_t *second_coefficients, const fastf_t *second_error,
    int u_order, int v_order,
    struct rt_brep_root_degree_test_result *result);
RT_EXPORT extern int _rt_brep_krawczyk_test(
    const fastf_t *first_coefficients, const fastf_t *first_error,
    const fastf_t *second_coefficients, const fastf_t *second_error,
    int u_order, int v_order, const fastf_t root[2],
    struct rt_brep_krawczyk_test_result *result);
RT_EXPORT extern int _rt_brep_expansion_krawczyk_test(
    const fastf_t *first_coefficients, const fastf_t *first_error,
    const fastf_t *second_coefficients, const fastf_t *second_error,
    int u_order, int v_order, const fastf_t root[2],
    struct rt_brep_krawczyk_test_result *result,
    size_t *expansion_high_water);
RT_EXPORT extern int _rt_brep_local_root_test(
    const fastf_t *first_minimum, const fastf_t *first_maximum,
    const fastf_t *second_minimum, const fastf_t *second_maximum,
    int u_order, int v_order, const fastf_t root[2], fastf_t maximum_radius,
    struct rt_brep_local_root_test_result *result);
RT_EXPORT extern int _rt_brep_surface_local_root_test(
    const struct soltab *stp, const fastf_t ray_origin[3],
    const fastf_t ray_direction[3], int face_index, int span_index,
    const fastf_t uv[2], fastf_t maximum_radius,
    struct rt_brep_local_root_test_result *result);
RT_EXPORT extern int _rt_brep_set_surface_tree_depth(
    struct rt_i *rtip, int depth_limit);
RT_EXPORT extern int _rt_brep_prep_stats(
    const struct soltab *stp, struct rt_brep_prep_stats *result);
RT_EXPORT extern size_t _rt_brep_routing_pack_cache_budget(void);
RT_EXPORT extern size_t _rt_brep_routing_pack_cache_required(
    const struct soltab *stp);
RT_EXPORT extern size_t _rt_brep_routing_pack_cache_prepare(
    struct soltab *stp, size_t budget_bytes);
RT_EXPORT extern int _rt_brep_local_root_tube_test(
    fastf_t image_displacement, fastf_t edge_distance,
    fastf_t trim_distance, fastf_t tolerance, fastf_t roundoff,
    fastf_t upper_bound[2]);
RT_EXPORT extern int _rt_brep_source_union_test(
    const fastf_t *first_coefficients,
    const fastf_t *second_coefficients, int u_order, int v_order,
    const fastf_t coefficient_error[2],
    const struct rt_brep_source_union_test_box *boxes, size_t box_count,
    const fastf_t root[2], struct rt_brep_source_union_test_result *result);
RT_EXPORT extern int _rt_brep_trim_interval_test(
    const struct rt_brep_trim_interval_test_span *spans, size_t span_count,
    size_t cell_span_begin, size_t cell_span_count,
    const fastf_t cell_domain[2],
    struct rt_brep_trim_interval_test_result *result);
RT_EXPORT extern int _rt_brep_corridor_test(
    const fastf_t *first_coefficients, const fastf_t *first_error,
    const fastf_t *second_coefficients, const fastf_t *second_error,
    int u_order, int v_order, int regular_direction,
    struct rt_brep_corridor_test_result *result);
RT_EXPORT extern int _rt_brep_fold_graph_test(
    const fastf_t *first_minimum, const fastf_t *first_maximum,
    const fastf_t *second_minimum, const fastf_t *second_maximum,
    int u_order, int v_order, int regular_direction, int test_determinant,
    int test_exclusion,
    struct rt_brep_fold_graph_test_result *result);
RT_EXPORT extern int _rt_brep_coefficient_test(
    const fastf_t cv[4], const fastf_t origin[3], const fastf_t direction[3],
    const fastf_t planes[2][3],
    struct rt_brep_coefficient_test_result *result);
RT_EXPORT extern int _rt_brep_restrict_test(
    const fastf_t *input, int u_order, int v_order, fastf_t input_error,
    const fastf_t minimum[2], const fastf_t maximum[2], fastf_t *output,
    fastf_t *output_error, fastf_t *uniform_error);
RT_EXPORT extern int _rt_brep_interval_restrict_test(
    const fastf_t *input, const fastf_t *input_error, int u_order,
    int v_order, const fastf_t minimum[2], const fastf_t maximum[2],
    fastf_t *output_minimum, fastf_t *output_maximum);
RT_EXPORT extern int _rt_brep_expansion_interval_test(
    const fastf_t *first_coefficients, const fastf_t *second_coefficients,
    int u_order, int v_order, const fastf_t coefficient_error[2],
    const fastf_t root[2], struct rt_brep_interval_test_result *result,
    size_t *expansion_high_water);
RT_EXPORT extern int _rt_brep_expansion_restrict_test(
    const fastf_t *input, const fastf_t *input_error, int u_order,
    int v_order, const fastf_t minimum[2], const fastf_t maximum[2],
    fastf_t *output_minimum, fastf_t *output_maximum,
    size_t *expansion_high_water);
RT_EXPORT extern int _rt_brep_reparameterize_test(
    const fastf_t *input, int u_order, int v_order, fastf_t input_error,
    const fastf_t minimum[2], const fastf_t maximum[2], fastf_t *output,
    fastf_t *output_error);
RT_EXPORT extern int _rt_brep_arc_nurbs_parameter_test(
    fastf_t domain_minimum, fastf_t domain_maximum, fastf_t angle,
    fastf_t input, int to_nurbs, fastf_t *output);
RT_EXPORT extern int _rt_brep_profile_nurbs_parameter_test(
    const void *profile, fastf_t input, int to_nurbs, fastf_t *output);
RT_EXPORT extern int _rt_brep_profile_nurbs_interval_test(
    const void *profile, fastf_t input_minimum, fastf_t input_maximum,
    fastf_t *output_minimum, fastf_t *output_maximum,
    size_t *piece_count);
RT_EXPORT extern int _rt_brep_clip_test(
    const fastf_t *first_coefficients, const fastf_t *second_coefficients,
    int u_order, int v_order, const fastf_t coefficient_error[2],
    fastf_t parameter_range[4]);
RT_EXPORT extern int _rt_brep_fold_interval_test(
    const fastf_t lower[2], const fastf_t upper[2],
    const fastf_t direction[3], fastf_t model_tolerance,
    struct rt_brep_fold_interval_test_result *result);
RT_EXPORT extern size_t _rt_brep_direction_cleanup_test(
    const fastf_t *distances, const int *normal_signs, size_t count,
    fastf_t distance_tolerance, fastf_t *retained_distances,
    size_t retained_capacity);
RT_EXPORT extern size_t _rt_brep_cleanup_stream_test(
    const fastf_t *distances, const fastf_t *normal_dots,
    const int *hit_classes, size_t count, fastf_t distance_tolerance,
    fastf_t *retained_distances, size_t retained_capacity);
RT_EXPORT extern size_t _rt_brep_cleanup_diagnostics_test(
    const fastf_t *distances, const fastf_t *normal_dots,
    const int *hit_classes, size_t count, fastf_t distance_tolerance,
    fastf_t *retained_distances, size_t retained_capacity,
    size_t *action_counts, size_t action_capacity);

/* Rich reduced hit used only to exercise the complete legacy cleanup reason
 * map.  Face indices are synthetic and -1 means that no face is attached. */
struct rt_brep_cleanup_test_hit {
    fastf_t distance;
    fastf_t normal_dot;
    int hit_class;
    int trimmed;
    int close_to_edge;
    int parameter_oob;
    int face_index;
    int adjacent_face_index;
};

RT_EXPORT extern size_t _rt_brep_cleanup_reason_test(
    const struct rt_brep_cleanup_test_hit *input, size_t count,
    fastf_t distance_tolerance, int solid_orientation,
    fastf_t *retained_distances, size_t retained_capacity,
    size_t *action_counts, size_t action_capacity);

/* Diagnostic comparisons only. Neither result authorizes a hit. */
struct rt_brep_edge_filter_result {
    size_t records;
    size_t unsupported;
    size_t record_boxes;
    size_t span_boxes;
    size_t keep_unproved;
    size_t measured_near;
    size_t evaluation_failures;
    size_t lost_near;
    size_t local_spans;
    size_t paired_spans;
};

struct rt_brep_edge_projection_result {
    size_t spans;
    size_t monotone_spans;
    size_t unequal_joins;
    fastf_t maximum_join_gap;
    size_t edge_cells;
    int source_increasing;
    int edge_projected;
    int trim_projected[2];
    int exhausted;
    size_t retry_cells;
    size_t retry_depth;
    size_t gap_cells;
    size_t frame_cells;
    size_t tangent_bounds;
    size_t face_bounds;
    size_t regular_frames;
    fastf_t conversion_bound;
    fastf_t gap_lower;
    fastf_t gap_upper;
    int source_bound;
    int retry_correspondence;
    int retry_exhausted;
    int endpoints;
    int gap_class;
    int gap_exhausted;
};

struct brep_frame_study;
RT_EXPORT extern int _rt_brep_edge_filter_test(
    const struct soltab *stp, const fastf_t origin[3], const fastf_t direction[3],
    struct rt_brep_edge_filter_result *result, const struct brep_frame_study *frames);
RT_EXPORT extern int _rt_brep_source_projection_test(
    const void *nurbs_curve, fastf_t *conversion_bound);
RT_EXPORT extern int _rt_brep_edge_projection_test(
    const struct soltab *stp, int edge_index,
    struct rt_brep_edge_projection_result *result,
    size_t projection_limit, size_t gap_limit,
    struct brep_frame_study *frames, size_t frame_limit);

RT_EXPORT extern int _rt_brep_shot_trace(
    struct soltab *stp, struct xray *rp, struct application *ap,
    struct seg *seghead, struct rt_brep_shot_trace *trace);
RT_EXPORT extern int _rt_brep_shot_trace_guided(
    struct soltab *stp, struct xray *rp, struct application *ap,
    struct seg *seghead, struct rt_brep_shot_trace *trace,
    struct rt_brep_isolation_guide *guide);
RT_EXPORT extern int _rt_brep_shot_legacy_trace(
    struct soltab *stp, struct xray *rp, struct application *ap,
    struct seg *seghead, struct rt_brep_shot_trace *trace);
RT_EXPORT extern int _rt_brep_shot_legacy(
    struct soltab *stp, struct xray *rp, struct application *ap,
    struct seg *seghead);
RT_EXPORT extern int _rt_brep_shot_route(
    struct soltab *stp, struct xray *rp, struct application *ap,
    struct seg *seghead, int publish_optional);
RT_EXPORT extern int _rt_brep_shot_route_missing_root_test(
    struct soltab *stp, struct xray *rp, struct application *ap,
    struct seg *seghead, int publish_optional,
    struct rt_brep_route_test_result *result);
RT_EXPORT extern int _rt_brep_shot_route_incomplete_test(
    struct soltab *stp, struct xray *rp, struct application *ap,
    struct seg *seghead, int publish_optional,
    struct rt_brep_route_test_result *result);


__END_DECLS

#endif /* LIBRT_LIBRT_PRIVATE_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
