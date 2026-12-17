/*                        R T F U N C . H
 * BRL-CAD
 *
 * Copyright (c) 2010-2026 United States Government as represented by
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
/** @addtogroup rt_obj
 *
 * @brief Primitive manipulation functions from former functab
 * callback table.
 *
 * As this is a relatively new set of interfaces, consider these
 * functions preliminary (i.e. DEPRECATED) and subject to change until
 * this message goes away.
 *
 */
#ifndef RT_FUNC_H
#define RT_FUNC_H

#include "common.h"

#include "bu/list.h"
#include "bu/parse.h"
#include "bu/vls.h"
#include "bg/plane.h"
#include "bn/tol.h"
#include "rt/defines.h"
#include "rt/application.h"
#include "rt/functab.h"
#include "rt/hit.h"
#include "rt/piece.h"
#include "rt/seg.h"
#include "rt/soltab.h"
#include "rt/tol.h"
#include "rt/db_internal.h"
#include "rt/db_instance.h"
#include "rt/rt_instance.h"
#include "rt/xray.h"
#include "pc.h"

/** @{ */
/** @file rt/func.h */

__BEGIN_DECLS

/**
 * prep an object for ray tracing
 */
RT_EXPORT extern int rt_obj_prep(struct soltab *stp, struct rt_db_internal *ip, struct rt_i *rtip);

/**
 * shoot a ray at an object that has been prepped for ray tracing
 */
RT_EXPORT extern int rt_obj_shot(struct soltab *stp, struct xray *rp, struct application *ap, struct seg *seghead);

/**
 * TBD.
 */
RT_EXPORT extern int rt_obj_piece_shot(struct rt_piecestate *psp, struct rt_piecelist *plp, double dist_corr, struct xray *rp, struct application *ap, struct seg *seghead);

/**
 * TBD.
 */
RT_EXPORT extern int rt_obj_piece_hitsegs(struct rt_piecestate *psp, struct seg *seghead, struct application *ap);

/**
 * print an objects parameters in debug/diagnostic form
 */
RT_EXPORT extern int rt_obj_print(const struct soltab *stp);

/**
 * calculate a normal on an object that has been hit via rt_shot()
 */
RT_EXPORT extern int rt_obj_norm(struct hit *hitp, struct soltab *stp, struct xray *rp);

/**
 * calculate object uv parameterization for a given hit point
 */
RT_EXPORT extern int rt_obj_uv(struct application *ap, struct soltab *stp, struct hit *hitp, struct uvcoord *uvp);

/**
 * calculate object curvature for a given hit point
 */
RT_EXPORT extern int rt_obj_curve(struct curvature *cvp, struct hit *hitp, struct soltab *stp);

/**
 * DEPRECATED: Unimplemented.
 */
DEPRECATED RT_EXPORT extern int rt_obj_class(void);

/**
 * release the memory used by a solid
 */
RT_EXPORT extern int rt_obj_free(struct soltab *stp);

/**
 * obtain a vlist wireframe representation of an object for plotting purposes
 */
RT_EXPORT extern int rt_obj_plot(struct bu_list *vhead, struct rt_db_internal *ip, const struct bg_tess_tol *ttol, const struct bn_tol *tol);

/**
 * shoot an array of rays at a set of homogeneous objects.
 */
RT_EXPORT extern int rt_obj_vshot(struct soltab *stp[], struct xray *rp[], struct seg *segp, int n, struct application *ap);

/**
 * tessellate an object (into NMG form)
 */
RT_EXPORT extern int rt_obj_tess(struct nmgregion **r, struct model *m, struct rt_db_internal *ip, const struct bg_tess_tol *ttol, const struct bn_tol *tol);

/**
 * tessellate an object (into NURBS NMG form)
 */
RT_EXPORT extern int rt_obj_tnurb(struct nmgregion **r, struct model *m, struct rt_db_internal *ip, const struct bn_tol *tol);

/**
 * v4/v5 object import from disk
 */
RT_EXPORT extern int rt_obj_import(struct rt_db_internal *ip, const struct bu_external *ep, const mat_t mat, const struct db_i *dbip);

/**
 * v4/v5 object export to disk
 */
RT_EXPORT extern int rt_obj_export(struct bu_external *ep, const struct rt_db_internal *ip, double local2mm, const struct db_i *dbip);

/**
 * free the internal representation of an object
 */
RT_EXPORT extern int rt_obj_ifree(struct rt_db_internal *ip);

/**
 * db object 'get' support, obtain a tcl list representation
 */
RT_EXPORT extern int rt_obj_get(struct bu_vls *logstr, const struct rt_db_internal *ip, const char *attr);

/**
 * db object 'adjust' support, modify a tcl list representation
 */
RT_EXPORT extern int rt_obj_adjust(struct bu_vls *logstr, struct rt_db_internal *ip, int argc, const char **argv);

/**
 * describe an object in text form (used by the 'l' command)
 */
RT_EXPORT extern int rt_obj_describe(struct bu_vls *logstr, const struct rt_db_internal *ip, int verbose, double mm2local);

/**
 * Return to @p labels (separated by @p sep, defaulting to space if NULL)
 * the set of type labels accepted by rt_obj_make(); sorted alphabetically.
 * Caller's responsibility to free bu_vls.
 */
RT_EXPORT extern void rt_obj_make_labels(struct bu_vls *labels, const char *sep);

/**
 * create a 'default' object of the type named by @p label, scaled by
 * @p scale and positioned at @p origin.
 *
 * @p label is the user's type word ("sph", "rcc", "arb6", "tor", ...) and
 * doubles as the variant selector for primitives with geometry aliases.
 * Returns BRLCAD_OK on success, BRLCAD_ERROR otherwise.
 */
RT_EXPORT extern int rt_obj_make(const char *label, const point_t origin, double scale, struct rt_db_internal *ip);

/**
 * apply a matrix transformation to an object (translation, rotation, scale)
 */
RT_EXPORT extern int rt_obj_xform(struct rt_db_internal *op, const mat_t mat, struct rt_db_internal *ip, int release, struct db_i *dbip);

/**
 * Factor an object's placement into a canonical primitive and a matrix mapping
 * that primitive back to the input geometry.
 *
 * The caller must pass an initialized, empty @p canonical and owns its contents
 * on success.  Applying @p canonical_to_input to @p canonical with ft_mat must
 * reproduce geometry equivalent to @p input within @p tol.
 */
RT_EXPORT extern int rt_obj_canonicalize(struct rt_db_internal *canonical,
					 mat_t canonical_to_input,
					 const struct rt_db_internal *input,
					 const struct bn_tol *tol,
					 enum rt_canonicalize_mode mode);

/**
 * obtain parameters for an object in libpc form
 */
RT_EXPORT extern int rt_obj_params(struct pc_pc_set *ps, const struct rt_db_internal *ip);

/**
 * mirror an object about a plane
 */
RT_EXPORT extern int rt_obj_mirror(struct rt_db_internal *ip, const plane_t *plane);

/**
 * if `stp` is prepped, serialize; otherwise, deserialize from `external`
 */
RT_EXPORT extern int rt_obj_prep_serialize(struct soltab *stp, const struct rt_db_internal *ip, struct bu_external *external, size_t *version);

/**
 * Stopping-criteria parameters for rt_crofton_shoot() and rt_crofton_sample().
 *
 * All stopping fields default to zero.  Behaviour when all three are zero
 * (or the pointer is NULL) is identical to the historical default: fire
 * 2 000 rays and stop when two successive 1 %-threshold iterations agree.
 *
 * When one or more non-zero stopping fields are provided, sampling continues
 * until the FIRST criterion that is met:
 *
 *   n_rays > 0        Stop once this many rays have been fired in total.
 *
 *   stability_mm > 0  Stop once the estimate is "stable" to within the
 *                     given linear dimension.  Stability is measured as the
 *                     change in equivalent-sphere radius between successive
 *                     iterations: r_sa = sqrt(SA / (4*pi)) for surface area
 *                     and r_v = cbrt(3*V / (4*pi)) for volume.  Sampling
 *                     stops when both |Δr_sa| and |Δr_v| (for whichever
 *                     outputs are requested) remain <= stability_mm for
 *                     consecutive stable windows.
 *
 *   time_ms > 0       Stop once this many wall-clock milliseconds have
 *                     elapsed, returning the best estimate accumulated so far.
 *
 * When multiple stopping fields are non-zero, the first criterion to fire
 * wins, giving callers fine control over the accuracy / speed trade-off.
 *
 * @c stability_metrics selects which estimates must meet @c stability_mm.
 * The default derives them from the requested output arguments; visitor APIs
 * return both statistics and therefore consider both unless told otherwise.
 *
 * The optional progress callback runs serially after completed ray batches.
 * It is informational and must not call back into the active Crofton
 * session.
 *
 * line_domain selects the offset proposal.  SPHERE (zero) preserves the
 * original distribution.  BOX samples the box projection conditional on an
 * isotropic direction and weights each line by its projected area A(d).
 * V = mean(A(d) * total_chord), S = 2 * mean(A(d) * boundary_count).
 * Visitors receive A(d) in sampling_area and must apply it before averaging
 * attributed quantities.  They must not apply a single global area factor
 * to unweighted box samples.  Focused bbox arguments must enclose the whole
 * target for whole-target integrals; complete rays are traced without box
 * clipping, and the sampler does not test whether the supplied box encloses
 * all selected regions.  BOX requires finite positive side lengths.
 */
typedef void (*rt_crofton_progress_fn)(size_t ray_count,
                                      size_t crossing_count,
                                      double surface_area,
                                      double volume,
                                      double stability_mm,
                                      int stability_evaluated,
                                      double elapsed_ms,
                                      void *data);

/**
 * Evaluate a caller-owned stability metric after a doubling checkpoint.
 * Return non-zero when @p change_mm contains a comparable observation.
 */
typedef int (*rt_crofton_stability_fn)(size_t accepted_ray_count,
                                      double *change_mm,
                                      void *data);

/** Estimates considered by stability-based stopping. */
enum rt_crofton_stability_metric {
    RT_CROFTON_STABILITY_DEFAULT = 0,
    RT_CROFTON_STABILITY_SURFACE_AREA = 1,
    RT_CROFTON_STABILITY_VOLUME = 2,
    RT_CROFTON_STABILITY_ALL =
        RT_CROFTON_STABILITY_SURFACE_AREA | RT_CROFTON_STABILITY_VOLUME
};

/** Line-offset proposal.  Zero preserves the historical sphere sampler. */
enum rt_crofton_line_domain {
    RT_CROFTON_DOMAIN_SPHERE = 0,
    RT_CROFTON_DOMAIN_BOX
};

struct rt_crofton_params {
    size_t n_rays;       /**< max total rays; 0 = no limit via this criterion */
    double stability_mm; /**< equivalent-radius stability target (mm); 0 = disabled */
    double time_ms;      /**< wall-clock time budget (ms); 0 = disabled */
    unsigned int stability_metrics; /**< rt_crofton_stability_metric bitmask */
    rt_crofton_progress_fn progress; /**< optional serial progress callback */
    void *progress_data; /**< caller data for progress */
    enum rt_crofton_line_domain line_domain; /**< optional weighted box proposal */
    rt_crofton_stability_fn custom_stability; /**< optional caller metric */
    void *custom_stability_data; /**< caller data for custom_stability */
};

/** One solid partition observed by a Crofton ray. */
struct rt_crofton_segment {
    point_t ray_origin;       /**< sampled line origin */
    vect_t ray_direction;     /**< sampled unit line direction */
    point_t in_point;
    vect_t in_normal;
    point_t out_point;
    vect_t out_normal;
    fastf_t in_distance;      /**< distance from ray_origin to in_point */
    fastf_t out_distance;     /**< distance from ray_origin to out_point */
    fastf_t thickness;
    size_t ray_id;
    const struct region *region; /**< owning region, valid while rtip lives */
    const struct soltab *in_solid;  /**< solid producing the entry hit */
    const struct soltab *out_solid; /**< solid producing the exit hit */
    double sampling_area; /**< inverse conditional line-offset density (mm^2) */
};

/**
 * Structured samples and estimates produced by rt_crofton_collect().
 * Release @p segments with rt_crofton_result_free().
 */
struct rt_crofton_result {
    struct rt_crofton_segment *segments;
    size_t segment_count;
    size_t ray_count; /**< attempted rays */
    size_t accepted_ray_count; /**< rays used in estimator denominators */
    size_t crossing_count;
    size_t invalid_partition_count;
    size_t invalid_ray_count;
    double surface_area;
    double volume;
};

#define RT_CROFTON_RESULT_INIT { NULL, 0, 0, 0, 0, 0, 0, 0.0, 0.0 }

/** Explicit sequence selection for experimental Crofton callers. */
enum rt_crofton_sequence {
    RT_CROFTON_SEQUENCE_DEFAULT = 0,
    RT_CROFTON_SEQUENCE_RANDOM,
    RT_CROFTON_SEQUENCE_QMC
};

/** Criterion that ended a Crofton sampling call. */
enum rt_crofton_stop_reason {
    RT_CROFTON_STOP_NONE = 0,
    RT_CROFTON_STOP_RAYS,
    RT_CROFTON_STOP_STABILITY,
    RT_CROFTON_STOP_TIME
};

/** Estimates from a Crofton run that does not retain every segment. */
struct rt_crofton_stats {
    size_t ray_count; /**< attempted rays, including rejected invalid rays */
    size_t accepted_ray_count; /**< rays used in estimator denominators */
    size_t crossing_count;
    double surface_area;
    double volume;
    double stability_mm; /**< last observed equivalent-radius change */
    int stability_evaluated; /**< non-zero when stability_mm was observed */
    size_t invalid_partition_count; /**< rejected non-finite partitions */
    size_t invalid_ray_count; /**< rays rejected because any partition was invalid */
    enum rt_crofton_stop_reason stop_reason; /**< criterion that ended sampling */
};

/** Opaque reusable worker session for serial Crofton sampling calls. */
struct rt_crofton_session;

/** Called serially after each ray batch; the segment is borrowed. */
typedef void (*rt_crofton_segment_fn)(
    const struct rt_crofton_segment *segment, void *data);

/** A complete sampled ray and its valid positive-length partitions. */
struct rt_crofton_ray {
    size_t ray_id;
    point_t origin;
    vect_t direction;
    const struct rt_crofton_segment *segments;
    size_t segment_count;
    double sampling_area; /**< inverse conditional line-offset density (mm^2) */
};

/** Called serially after each ray batch; the ray and segments are borrowed. */
typedef void (*rt_crofton_ray_fn)(const struct rt_crofton_ray *ray, void *data);

/** A raw overlap event observed before boolean overlap resolution. */
struct rt_crofton_overlap {
    size_t ray_id;
    point_t origin;
    vect_t direction;
    point_t in_point;
    point_t out_point;
    fastf_t depth;
    const struct region *first_region;
    const struct region *second_region;
};

/** Called serially after each ray batch for each raw overlap event. */
typedef void (*rt_crofton_overlap_fn)(const struct rt_crofton_overlap *overlap,
                                      void *data);

struct rt_crofton_invalid_ray {
    size_t ray_id;
    point_t origin;
    vect_t direction;
    fastf_t in_distance;
    fastf_t out_distance;
    fastf_t thickness;
    const struct region *region;
    const char *reason;
};

typedef void (*rt_crofton_invalid_fn)(const struct rt_crofton_invalid_ray *ray,
                                      void *data);

/**
 * Run the Cauchy-Crofton ray-sampling estimator on an already-prepared
 * raytrace instance.  The caller owns @p rtip and must call rt_free_rti
 * after this function returns.
 *
 * @param out_surf_area Receives the estimated surface area (mm^2).
 * @param out_volume    Receives the estimated volume (mm^3).
 * @param out_aabb_min  Optional sampled AABB minimum; pair with out_aabb_max.
 * @param out_aabb_max  Optional sampled AABB maximum; pair with out_aabb_min.
 * @param out_obb       Optional sampled OBB in ARB8 point ordering.
 * @param out_points    Optional sampled surface points allocated with
 *                      bu_malloc; the caller must free the returned array.
 * @param out_point_count Number of returned points; pair with out_points.
 * @param rtip          Prepared raytrace instance (rt_prep_parallel must
 *                      have been called first).
 * @param params        Stopping criteria.  NULL or all-zero -> 2 000-ray default.
 * @param bbox_min      Optional focused sampling bbox minimum.  Pass NULL to
 *                      derive the sampling sphere from prepared soltab extents.
 * @param bbox_max      Optional focused sampling bbox maximum.  Pass NULL to
 *                      derive the sampling sphere from prepared soltab extents.
 * At least one output must be requested.  All output pointers are optional
 * except that the AABB pair and point-array/count pair must be supplied
 * together.  Bounds and points are derived from the same converged sample set
 * used for the surface-area estimate.
 *
 * @return  The total number of ray-surface crossings accumulated during
 *          sampling (>= 0) on success; -1 on bad arguments or a requested
 *          bound fit failure.  A return
 *          value of 0 means no geometry was intersected by the sampler.
 *
 * @section crofton_sampler Sampling method
 *
 * When BRL-CAD is built with BRLCAD_ENABLE_QMC, Crofton sampling defaults to
 * OpenQMC's randomized rank-one lattice.  It maps four uniformly distributed
 * coordinates directly to the two direction and two perpendicular-offset
 * coordinates of an oriented line.  Directions are isotropic, and the offset
 * radius uses R*sqrt(u) so lines are uniform by area across the bounding disk,
 * not concentrated toward its center.  This is the same invariant line
 * measure used by the independent-random-endpoint construction, so the
 * Crofton area and volume formulas and stopping criteria do not change.
 *
 * The lattice improves finite-sample coverage but its samples are correlated,
 * unlike ordinary Monte Carlo samples.  OpenQMC shuffles indices and applies
 * toroidal shifts to mitigate alignment artifacts; a fixed pattern schedule
 * keeps runs reproducible.  Set the LIBRT_CROFTON_USE_PRNG environment
 * variable to a value accepted by bu_str_true() to force the original
 * independent-PRNG generator.  That path is useful for compatibility and for
 * checking whether an unexpected result is specific to lattice correlation.
 *
 *
 * @section crofton_near_tol Near-tolerance sliver geometry: CSG vs BoT divergence
 *
 * The Cauchy-Crofton formula is mathematically exact for any well-defined
 * solid, but its numerical result depends critically on how the underlying
 * raytracer reports intersections.  Two representations of what is intended
 * to be the same geometry can yield radically different -- and both
 * internally consistent -- surface-area estimates when the geometry contains
 * a sub-tolerance sliver.
 *
 * @subsection crofton_sliver_anatomy Anatomy of the sliver
 *
 * Consider a window-frame region modelled as a base box minus a slightly
 * smaller cutout box (the r.wind6 pattern in havoc.g).  If the subtractor's
 * face protrudes @e less than BN_TOL_DIST (0.0005 mm) past the base face,
 * a thin sliver of near-zero thickness is present in the raw CSG description.
 * The sliver has two large faces (the Z-faces of the cutout interior, each
 * ~41 600 mm² for a 160 × 260 mm cutout) and a negligible edge band.
 *
 * @subsection crofton_csg_behavior CSG raytracer behavior (boolweave filtering)
 *
 * The BRL-CAD CSG Boolean evaluator (boolweave) discards any solid segment
 * whose thickness is below BN_TOL_DIST.  For a ray fired perpendicular to the
 * sliver faces the two-segment chord through the sliver is 0.000340 mm thick
 * -- shorter than BN_TOL_DIST -- so boolweave merges the entry and exit
 * events and reports a MISS through that region.
 *
 * For oblique rays, however, the apparent thickness grows with the secant of
 * the angle from normal: chord = d / cos(θ).  Once θ exceeds approximately
 * 47° (for a 0.000340 mm gap and a 0.0005 mm tolerance) the sliver segment
 * survives boolweave filtering and contributes two crossing events.  Since
 * the Crofton bounding sphere uniformly samples all directions, roughly 68%
 * of solid angles subtend the sliver at angles steep enough to be counted.
 * The result is that the CSG SA estimate converges to a value that is ~74%
 * higher than the ideal clean-frame SA -- not because sampling is insufficient,
 * but because the CSG raytracer is correctly reflecting its own view of the
 * geometry: the sliver is visible from the majority of directions but hidden
 * from near-perpendicular directions.  Denser sampling does not reduce this
 * bias; experiments with up to 2 000 000 rays confirm that the CSG estimate
 * is stable at ~89 900 mm² (vs an ideal of 51 520 mm²) within the first
 * 500 000 rays and does not drift further regardless of sample count.
 *
 * @subsection crofton_bot_behavior BoT raytracer behavior (per-triangle hits)
 *
 * A triangle mesh (BoT) has no boolweave layer.  Every ray that intersects a
 * triangle face produces a hit event regardless of how thin the resulting
 * segment is.  A BoT tessellated from the raw CSG without any sliver
 * correction therefore exposes both large sliver faces to the full Crofton
 * hemisphere, converging to ~130 400 mm² -- approximately the ideal frame SA
 * plus both full sliver faces (51 520 + 2 × 41 600 ≈ 134 720 mm²).
 *
 * @subsection crofton_perturb_behavior Perturbed BoT (correct result)
 *
 * The facetize command's variant-planning / perturb pass enlarges the
 * subtractor just enough to eliminate the sub-tolerance sliver before Manifold
 * performs its Boolean evaluation.  The resulting BoT has no phantom interior
 * faces and its Crofton SA converges to ~51 750 mm² -- within 0.5% of the
 * analytic ideal -- typically in fewer than 64 000 rays (<0.1 s).
 *
 * @subsection crofton_summary Summary table (measured, 200 × 300 × 8 mm frame,
 *             gap = 0.000340 mm < BN_TOL_DIST = 0.0005 mm)
 *
 * | Representation         | Converged SA (mm²) | vs ideal | Stable by   |
 * |------------------------|--------------------|----------|-------------|
 * | CSG (raw, unperturbed) |  ~89 900           | +74.5%   | ~500k rays  |
 * | BoT (perturbed)        |  ~51 750           |  +0.5%   | ~64k rays   |
 * | BoT (no perturb)       | ~130 400           | +153%    | ~32k rays   |
 *
 * @subsection crofton_implication Design implication
 *
 * The Crofton estimator is accurate and well-converged in all three cases;
 * the divergence is caused by the geometry, not by sampling noise.  When
 * comparing a CSG Crofton SA against a BoT Crofton SA as a facetize quality
 * check, geometry with sub-tolerance slivers will always produce a mismatch
 * no matter how many rays are fired.  For such geometry the volume estimate
 * (which is insensitive to sliver SA: sliver volume is ~14 mm³ out of
 * 147 200 mm³, or 0.01%) is a far more reliable cross-check metric.
 */
RT_EXPORT extern int rt_crofton_shoot(double *out_surf_area, double *out_volume, point_t *out_aabb_min, point_t *out_aabb_max, point_t out_obb[8], point_t **out_points, size_t *out_point_count, struct rt_i *rtip, const struct rt_crofton_params *params, const fastf_t *bbox_min, const fastf_t *bbox_max);

/**
 * Run Crofton sampling while preserving oriented entry/exit pairs.
 *
 * @p result must be initialized with RT_CROFTON_RESULT_INIT.  On success it
 * owns the returned segment array.  @p rtip must already be prepared.
 * @p ray_offset skips that many samples in the deterministic sequence and
 * labels the returned rays starting at that value.  This lets successive
 * calls use disjoint validation streams.
 */
RT_EXPORT extern int rt_crofton_collect(struct rt_crofton_result *result,
					struct rt_i *rtip,
					const struct rt_crofton_params *params,
					size_t ray_offset,
					const fastf_t *bbox_min,
					const fastf_t *bbox_max);

/** Whether the librt build supports the QMC Crofton sequence. */
RT_EXPORT extern int rt_crofton_qmc_available(void);

/** Resolve DEFAULT to the sequence selected by this process. */
RT_EXPORT extern enum rt_crofton_sequence rt_crofton_resolve_sequence(
                                            enum rt_crofton_sequence sequence);

/**
 * Visit region-attributed segments without retaining the full sample set.
 * The callback runs serially between bounded ray batches.  It receives every
 * positive-length partition; a normal may be zero when the raytracer cannot
 * calculate one.  Borrowed pointers are valid only during the callback,
 * except for the region pointer, which remains valid while @p rtip is alive.
 */
RT_EXPORT extern int rt_crofton_visit(struct rt_crofton_stats *stats,
                                     struct rt_i *rtip,
                                     const struct rt_crofton_params *params,
                                     size_t ray_offset,
                                     const fastf_t *bbox_min,
                                     const fastf_t *bbox_max,
                                     enum rt_crofton_sequence sequence,
                                     rt_crofton_segment_fn visitor,
                                     rt_crofton_invalid_fn invalid_visitor,
                                     void *data);

/**
 * Seeded form of rt_crofton_visit().  A zero seed selects the library default;
 * distinct stream identifiers select reproducible randomized replications.
 * Independent replications, rather than offsets within one point set, are
 * required when estimating randomized-QMC sampling error.
 */
RT_EXPORT extern int rt_crofton_visit_seeded(
                                     struct rt_crofton_stats *stats,
                                     struct rt_i *rtip,
                                     const struct rt_crofton_params *params,
                                     size_t ray_offset,
                                     const fastf_t *bbox_min,
                                     const fastf_t *bbox_max,
                                     enum rt_crofton_sequence sequence,
                                     uint64_t seed,
                                     uint64_t stream_id,
                                     rt_crofton_segment_fn visitor,
                                     rt_crofton_invalid_fn invalid_visitor,
                                     void *data);

/**
 * Create a reusable Crofton worker session for one prepared raytrace instance.
 *
 * A session retains its parallel worker pool and per-CPU raytrace resources
 * across calls.  Calls using a session must be serialized, and @p rtip must
 * remain alive and unchanged until rt_crofton_session_destroy() returns.
 * This facility avoids repeatedly starting an all-CPU worker pool when a
 * caller evaluates several independent randomized replications.
 */
RT_EXPORT extern struct rt_crofton_session *rt_crofton_session_create(
                                     struct rt_i *rtip);

/** Release a reusable Crofton worker session and its raytrace resources. */
RT_EXPORT extern void rt_crofton_session_destroy(
                                     struct rt_crofton_session *session);

/**
 * Session-backed form of rt_crofton_visit_seeded().
 *
 * The seed and stream semantics are identical to
 * rt_crofton_visit_seeded().  Keeping replications on distinct stream
 * identifiers is required for randomized-QMC error estimation; reusing the
 * worker session does not combine or otherwise correlate their samples.
 */
RT_EXPORT extern int rt_crofton_session_visit_seeded(
                                     struct rt_crofton_session *session,
                                     struct rt_crofton_stats *stats,
                                     const struct rt_crofton_params *params,
                                     size_t ray_offset,
                                     const fastf_t *bbox_min,
                                     const fastf_t *bbox_max,
                                     enum rt_crofton_sequence sequence,
                                     uint64_t seed,
                                     uint64_t stream_id,
                                     rt_crofton_segment_fn visitor,
                                     rt_crofton_invalid_fn invalid_visitor,
                                     void *data);

/**
 * Visit complete rays, including rays with no valid partitions.  Segment
 * pointers are borrowed and valid only during the callback.  The ray record
 * contains only positive-length partitions; rejected partitions are reported
 * through @p invalid_visitor when supplied.
 */
RT_EXPORT extern int rt_crofton_visit_rays(struct rt_crofton_stats *stats,
                                           struct rt_i *rtip,
                                           const struct rt_crofton_params *params,
                                           size_t ray_offset,
                                           const fastf_t *bbox_min,
                                           const fastf_t *bbox_max,
                                           enum rt_crofton_sequence sequence,
                                           rt_crofton_ray_fn ray_visitor,
                                           rt_crofton_invalid_fn invalid_visitor,
                                           void *data);

/** Extended ray visitor with raw overlap events. */
RT_EXPORT extern int rt_crofton_visit_rays_ex(struct rt_crofton_stats *stats,
                                              struct rt_i *rtip,
                                              const struct rt_crofton_params *params,
                                              size_t ray_offset,
                                              const fastf_t *bbox_min,
                                              const fastf_t *bbox_max,
                                              enum rt_crofton_sequence sequence,
                                              rt_crofton_ray_fn ray_visitor,
                                              rt_crofton_overlap_fn overlap_visitor,
                                              rt_crofton_invalid_fn invalid_visitor,
                                              void *data);

/** Seeded form of rt_crofton_visit_rays_ex(). */
RT_EXPORT extern int rt_crofton_visit_rays_seeded_ex(
                                              struct rt_crofton_stats *stats,
                                              struct rt_i *rtip,
                                              const struct rt_crofton_params *params,
                                              size_t ray_offset,
                                              const fastf_t *bbox_min,
                                              const fastf_t *bbox_max,
                                              enum rt_crofton_sequence sequence,
                                              uint64_t seed,
                                              uint64_t stream_id,
                                              rt_crofton_ray_fn ray_visitor,
                                              rt_crofton_overlap_fn overlap_visitor,
                                              rt_crofton_invalid_fn invalid_visitor,
                                              void *data);


/** Release storage owned by a structured Crofton result. */
RT_EXPORT extern void rt_crofton_result_free(
					struct rt_crofton_result *result);


/**
 * Cauchy-Crofton surface-area and/or volume estimator for a primitive.
 *
 * Creates a temporary in-memory raytrace of @p ip and samples Crofton lines
 * until the stopping criteria in @p params are satisfied (or all
 * criteria are zero / params is NULL, in which case the 2 000-ray default
 * is used).  Stores the estimated surface area in @p *area (if non-NULL)
 * and the estimated volume in @p *vol (if non-NULL).
 *
 * This is the primary high-level entry point.  Primitives that require
 * controlled accuracy (e.g. TGC TEC case, triaxial ELL, EHY r1≠r2, HYP,
 * superell, ETO/TOR spindle) should call this function directly with
 * appropriate params.  Callers that already have a prepared rt_i should
 * call rt_crofton_shoot() instead.
 */
RT_EXPORT extern void rt_crofton_sample(fastf_t *area, fastf_t *vol,
					const struct rt_db_internal *ip,
					const struct rt_crofton_params *params);

__END_DECLS

#endif  /* RT_FUNC_H */

/** @} */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
