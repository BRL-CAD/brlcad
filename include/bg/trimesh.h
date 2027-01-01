/*                      T R I M E S H . H
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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

/*----------------------------------------------------------------------*/
/* @file trimesh.h */
/** @addtogroup bg_trimesh */
/** @{ */

/**
 * @brief
 * Algorithms related to 3D meshes built from triangles.
 */

#ifndef BG_TRIMESH_H
#define BG_TRIMESH_H

#include "common.h"
#include "vmath.h"
#include "bg/defines.h"
#include "bg/pca.h"
#include "bu/vls.h"

__BEGIN_DECLS

struct bg_trimesh_halfedge {
    int va, vb;
    int flipped;
};

/* every pair of contiguous elements is the start and end vertex index of an edge */
struct bg_trimesh_edges {
    int count;
    int *edges;
};

struct bg_trimesh_faces {
    int count;
    int *faces;
};

struct bg_trimesh_solid_errors {
    struct bg_trimesh_faces degenerate;
    struct bg_trimesh_edges unmatched;
    struct bg_trimesh_edges excess;
    struct bg_trimesh_edges misoriented;
};

#define BG_TRIMESH_EDGES_INIT_NULL {0, NULL}
#define BG_TRIMESH_FACES_INIT_NULL {0, NULL}
#define BG_TRIMESH_SOLID_ERRORS_INIT_NULL {BG_TRIMESH_FACES_INIT_NULL, BG_TRIMESH_EDGES_INIT_NULL, BG_TRIMESH_EDGES_INIT_NULL, BG_TRIMESH_EDGES_INIT_NULL}

BG_EXPORT extern void bg_free_trimesh_edges(struct bg_trimesh_edges *edges);
BG_EXPORT extern void bg_free_trimesh_faces(struct bg_trimesh_faces *faces);
BG_EXPORT extern void bg_free_trimesh_solid_errors(struct bg_trimesh_solid_errors *errors);

/**
 * Check if a mesh is topologically closed and manifold. True if for
 * every edge, there is exactly one other edge with the same two end
 * vertices.
 */
BG_EXPORT extern int bg_trimesh_manifold_closed(int vcnt, int fcnt, fastf_t *v, int *f);

/**
 * Check if a mesh is consistently oriented. True if for every edge
 * that has exactly one matching edge, the two edges have opposite
 * orientations. Note that an open mesh can be oriented, but a
 * non-manifold mesh cannot.
 */
BG_EXPORT extern int bg_trimesh_oriented(int vcnt, int fcnt, fastf_t *v, int *f);

/**
 * Check whether the bundled Manifold library accepts an indexed triangle
 * mesh and returns a topologically equivalent closed mesh.  This is a
 * read-only certification check; it does not expose Manifold's normalized
 * output or perform a Boolean union.
 *
 * @return 1 if accepted and independently validated, 0 otherwise.
 *
 * Invalid or resource-exhausted inputs also return 0; C++ exceptions are not
 * propagated across this C API.
 */
BG_EXPORT extern int bg_trimesh_manifold_accepted(int vcnt, int fcnt,
	const fastf_t *v, const int *f);

/**
 * Check if a mesh is topologically solid. Returns 1 if the mesh is NOT SOLID
 * and 0 if the mesh is SOLID. A SOLID (0) outcome indicates the mesh satisfies
 * all three criteria:  Closed, Manifold, Oriented.  If @p bedges is non-NULL,
 * it is set to NULL when no edge diagnostics are present, or to a bu_calloc()
 * allocated array of vertex-index pairs for unmatched, misoriented, and excess
 * edges.  The caller must bu_free() a non-NULL result.  Use
 * bg_trimesh_solid2() when structured diagnostics and their counts are needed.
 */
BG_EXPORT extern int bg_trimesh_solid(int vcnt, int fcnt, fastf_t *v, int *f, int **bedges);

/* The below functions are for use as arguments to error tests. Given
 * a face/edge, they return true if the caller should continue
 * iterating through faces/edges, and false otherwise.
 *
 * The *_exit and *_continue functions just return false and true
 * respectively. The *_gather functions expect the data argument to
 * be a struct bg_trimesh_faces or struct bg_trimesh_edges with
 * pre-allocated members of the correct size and count members set to
 * 0, that they will populate.
 */
typedef int (*bg_face_error_func_t)(int face_idx, void *data);
typedef int (*bg_edge_error_funct_t)(struct bg_trimesh_halfedge *edge, void *data);

BG_EXPORT extern int bg_trimesh_face_exit(int face_idx, void *data);
BG_EXPORT extern int bg_trimesh_face_continue(int face_idx, void *data);
BG_EXPORT extern int bg_trimesh_face_gather(int face_idx, void *data);
BG_EXPORT extern int bg_trimesh_edge_exit(struct bg_trimesh_halfedge *edge, void *data);
BG_EXPORT extern int bg_trimesh_edge_continue(struct bg_trimesh_halfedge *edge, void *data);
BG_EXPORT extern int bg_trimesh_edge_gather(struct bg_trimesh_halfedge *edge, void *data);

/** Count faces with indices outside [0, vcnt).  Report each such face
 * once, in input order, stopping if the optional callback returns false.
 * Return -1 for invalid counts, an unrepresentable corner count, or
 * missing face storage.  No vertex coordinates are read. */
BG_EXPORT extern int bg_trimesh_invalid_indices(int vcnt, int fcnt, const int *faces,
	bg_face_error_func_t report, void *data);

/* These functions return 0 if no instances of the error are found.
 * Otherwise, they return the number of instances of the error found
 * before the error function argument returned false (at least 1).
 */
BG_EXPORT extern int bg_trimesh_degenerate_faces(int num_faces, int *fpoints, bg_face_error_func_t degenerate_func, void *data);
BG_EXPORT extern int bg_trimesh_unmatched_edges(int num_edges, struct bg_trimesh_halfedge *edge_list, bg_edge_error_funct_t error_edge_func, void *data);
BG_EXPORT extern int bg_trimesh_misoriented_edges(int num_edges, struct bg_trimesh_halfedge *edge_list, bg_edge_error_funct_t error_edge_func, void *data);
BG_EXPORT extern int bg_trimesh_excess_edges(int num_edges, struct bg_trimesh_halfedge *edge_list, bg_edge_error_funct_t error_edge_func, void *data);
/** Invalid vertex references fail the solid check. Diagnostics describe
 * the remaining faces using original face and vertex numbers. Use
 * bg_trimesh_invalid_indices() to identify the offending faces. */
BG_EXPORT extern int bg_trimesh_solid2(int vcnt, int fcnt, fastf_t *v, int *f, struct bg_trimesh_solid_errors *errors);

/**
 * Report geometric intersections between faces of one triangle mesh.
 * Contact confined to a shared indexed vertex or edge is allowed; overlap
 * beyond that shared feature and contact between unconnected faces count as
 * self intersections.  This test does not check manifoldness or closure.
 *
 * @param[in] faces flat array of three vertex indices per triangle
 * @param[in] num_faces number of triangles
 * @param[in] points array of vertex positions
 * @param[in] num_points number of vertices
 *
 * @return 1 if self intersecting, 0 if not, -1 for malformed input
 * (invalid indices, non-finite vertices, or degenerate faces) or a failed check.
 */
BG_EXPORT extern int bg_trimesh_self_isect(const int *faces, size_t num_faces,
    const point_t *points, size_t num_points);

/**
 * Test for a triangle edge piercing the open interior of another
 * triangle, with endpoints strictly on opposite sides. Ignores contact
 * and coplanar overlap. Suitable for screening independently tessellated
 * patches, not a substitute for bg_trimesh_self_isect on a solid mesh.
 * If supplied, consider(i, j, data) must return nonzero to include
 * the pair of zero-based triangle indices. For each crossing, visit(i, j,
 * data) returns nonzero to stop the search. A null visitor stops at
 * the first crossing. Returns 1 if a crossing was found, 0 if none
 * was found, or -1 on invalid input or failure.
 */
BG_EXPORT extern int bg_trimesh_crossings(const int *faces, size_t num_faces,
    const point_t *points, size_t num_points,
    int (*consider)(size_t i, size_t j, void *data),
    int (*visit)(size_t i, size_t j, void *data), void *data);

/**
 * Separate intersecting triangles by relocating vertices, keeping the
 * indexed connectivity. limits[i] is the maximum Euclidean displacement
 * of points[i] in model units. Zero fixes that vertex. Each triangle
 * must retain a positive projected area in its original orientation.
 * This does not test closure or change topology.
 *
 * Returns 0 for clean input, 1 for a verified repair, -2 if no bounded
 * repair was found, or -1 for invalid input or a failed check. Only a
 * return of 1 modifies points.
 */
BG_EXPORT extern int bg_trimesh_untangle(const int *faces, size_t num_faces,
	point_t *points, size_t num_points, const fastf_t *limits);

/** Count hanging nodes among faces with valid vertex indices. */
BG_EXPORT extern int bg_trimesh_hanging_nodes(int num_vertices, int num_faces, fastf_t *vertices, int *faces, struct bg_trimesh_solid_errors *errors);

BG_EXPORT extern struct bg_trimesh_halfedge * bg_trimesh_generate_edge_list(int fcnt, int *f);

/**
 * @brief
 * Calculate an axis aligned bounding box (RPP) for a triangle mesh.
 *
 * NOTE:  This routine bounds only those points that are active in the triangle
 * mesh. Faces with invalid indices are skipped. Returns -1 if no
 * usable face remains.
 *
 * @param[out] min XYZ coordinate defining the minimum bbox point
 * @param[out] max XYZ coordinate defining the maximum bbox point
 * @param[in] faces array of trimesh faces
 * @param[in] num_faces size of faces array
 * @param[in] p array that holds the points defining the trimesh
 * @param[in] num_pnts size of pnts array
 */
BG_EXPORT extern int
bg_trimesh_aabb(point_t *min, point_t *max, const int *faces, size_t num_faces, const point_t *p, size_t num_pnts);

/**
 * @brief
 * Calculate the surface area of a triangle mesh.
 *
 * @param[in] faces array of trimesh faces
 * @param[in] num_faces size of faces array
 * @param[in] p array that holds the points defining the trimesh
 * @param[in] num_pnts size of pnts array
 *
 * @return -1 if error, else area of mesh in millimeters
 */
BG_EXPORT extern fastf_t
bg_trimesh_area(const int *faces, size_t num_faces, const point_t *p, size_t num_pnts);


/**
 * Calculate the volume enclosed by a closed, consistently-oriented triangle
 * mesh using the divergence theorem (signed-tetrahedra method).
 *
 * The mesh must be closed and consistently oriented (all face normals pointing
 * outward or all inward).  Consistent orientation is guaranteed for meshes
 * that pass bg_trimesh_solid2() with zero unmatched edges.  The function
 * returns the absolute value of the signed result, so it works correctly
 * regardless of whether normals point inward or outward.
 *
 * @param[in] faces  flat array of triangle indices (3 ints per face)
 * @param[in] num_faces  number of triangles
 * @param[in] p  array of vertex positions
 * @param[in] num_pnts  number of vertices
 *
 * @return -1 if inputs are invalid, else volume in cubic millimeters
 */
BG_EXPORT extern fastf_t
bg_trimesh_volume(const int *faces, size_t num_faces, const point_t *p, size_t num_pnts);

/* Structure holding user-adjustable decimation settings */
struct bg_trimesh_decimation_settings {
    int method;            // Select decimation method to use
    fastf_t feature_size;  // Smallest feature size (mm) to leave undecimated
    fastf_t max_runtime;   // If the decimation takes more than max_runtime seconds, abort
    size_t max_threads;    // Don't use more than max_threads when processing.
    struct bu_vls msgs;    // Messages reported during decimation
};
#define BG_TRIMESH_DECIMATION_METHOD_DEFAULT 0
#define BG_TRIMESH_DECIMATION_SETTINGS_INIT {BG_TRIMESH_DECIMATION_METHOD_DEFAULT, 0.0, 0.0, 0, BU_VLS_INIT_ZERO}

/**
 * @brief
 * Decimate a mesh and return the decimated faces.
 *
 * @param[out] ofaces faces array for the new output mesh
 * @param[out] n_ofaces length of ofaces array
 * @param[in] ifaces array of input trimesh
 * @param[in] n_ifaces size of input faces array
 * @param[in] p array that holds the points defining the trimesh
 * @param[in] n_p size of points array
 * @param[in] s decimation settings
 *
 * NOTE: This routine will not produce a points array that includes only the
 * points used in the decimated mesh - to generate that output, use the
 * bg_trimesh_3d_gc routine with the ofaces set produced by this function.
 *
 * @return -1 if error, 0 if successful */
DEPRECATED BG_EXPORT extern int bg_trimesh_decimate(int **ofaces, int *n_ofaces,
    int *ifaces, int n_ifaces, point_t *p, int n_p, struct bg_trimesh_decimation_settings *s);

/**
 * Decimate a mesh, returning both its output faces and their input face
 * provenance.  The caller must free both output arrays with bu_free.
 * face_sources[i] is the input face index associated with output face i;
 * callers should use it to carry face-indexed application data through the
 * operation.
 *
 * Like bg_trimesh_decimate, this routine retains the input point indices.  Use
 * bg_trimesh_3d_gc to produce a compact point array after handling any
 * application data that uses those indices.
 */
BG_EXPORT extern int bg_trimesh_run_decimater(int **ofaces,
    int **face_sources, int *n_ofaces, int *ifaces, int n_ifaces, point_t *p,
    int n_p, struct bg_trimesh_decimation_settings *s);


/* Make an attempt at a trimesh intersection calculator that returns the sets
 * of faces intersecting and inside the other for each mesh. Doesn't attempt
 * a boolean evaluation, just characterizes faces */
BG_EXPORT extern int
bg_trimesh_isect(
    int **faces_inside_1, int *num_faces_inside_1, int **faces_inside_2, int *num_faces_inside_2,
    int **faces_isect_1, int *num_faces_isect_1, int **faces_isect_2, int *num_faces_isect_2,
    int *faces_1, int num_faces_1, point_t *vertices_1, int num_vertices_1,
    int *faces_2, int num_faces_2, point_t *vertices_2, int num_vertices_2);

/**
 * @brief
 * Compute vertex normals for a mesh based on the connected faces.
 *
 * @param[out] onorms array of normals - will have the same length as the input points array
 * @param[in] ifaces array of input trimesh
 * @param[in] n_ifaces size of input faces array
 * @param[in] p array that holds the points defining the trimesh
 * @param[in] n_p size of points array
 *
 * NOTE: Any vertex point not used by the triangles in the trimesh will have a
 * zero normal in the onorms array.  This routine does not repack the data to
 * eliminate unused vertices - for that use bg_trimesh_optimize
 *
 * @return -1 if error, 0 if successful */
BG_EXPORT extern int bg_trimesh_normals(vect_t **onorms, int *ifaces, int n_ifaces, point_t *p, int n_p);


/* Various additional mesh optimization steps that can be enabled
 * NOTE:  If we want to look at exposing the capabilities of something like
 * https://github.com/zeux/meshoptimizer this would be the place to start... */
struct bg_trimesh_optimization_settings {
    int collapse_degenerate;  // Remove degenerate faces
    fastf_t degenerate_edge_length;  // If near zero and collapse_degenerate is set, only collapse triangles with two or more uses of the exact same vertex
    fastf_t max_runtime;   // If the optimization takes more than max_runtime seconds, abort
    size_t max_threads;    // Don't use more than max_threads when processing.
};

#define BG_TRIMESH_OPTIMIZATION_SETTINGS_INIT {0, 0.0, 0.0, 0}

/**
 * @brief
 * Return trimesh information for a 3D mesh that contains just the date needed
 * to represent in the mesh.  Used to finalize intermediate processing meshes
 * to generate a compact mesh for export or storage.
 *
 * @param[out] ofaces faces array for the new output mesh with new indices based on opnts array.
 * @param[out] n_ofaces length of ofaces array
 * @param[out] opnts compact points array for the new output mesh.
 * @param[out] onorms (optional) compact normals array for the output mesh's points.
 * @param[out] n_opnts length of opnts array.
 * @param[in] ifaces array of input trimesh
 * @param[in] n_ifaces size of input faces array
 * @param[in] ipnts array that holds the points defining the original trimesh
 * @param[in] inorms (optional) array that holds the normals for the mesh vertices
 * @param[in] s (optional) settings to enable various additional processing steps
 *
 * @return -1 if error, number of faces in new trimesh if successful
 */
BG_EXPORT extern int bg_trimesh_optimize(
	int **ofaces, int *n_ofaces,
	point_t **opnts, vect_t **onorms, int *n_opnts,
	const int *ifaces, int n_ifaces,
	const point_t *ipnts, const vect_t *inorms,
	struct bg_trimesh_optimization_settings *s);


/**
 * @brief
 * Return trimesh information for a planar (2D) mesh that contains just the set
 * of points active in the mesh.
 *
 * @param[out] ofaces faces array for the new output mesh
 * @param[out] opnts points array for the new output mesh
 * @param[out] n_opnts length of opnts array
 * @param[in] ifaces array of input trimesh
 * @param[in] n_ifaces size of input faces array
 * @param[in] ipnts array that holds the points defining the original trimesh
 *
 * @return -1 if error, number of faces in new trimesh if successful (should
 * match the original face count)
 */
BG_EXPORT extern int bg_trimesh_2d_gc(int **ofaces, point2d_t **opnts, int *n_opnts,
	const int *ifaces, int n_ifaces, const point2d_t *ipnts);

/**
 * @brief
 * Return trimesh information for a 3D mesh that contains just the set
 * of points active in the mesh.
 *
 * @param[out] ofaces   faces array for the new output mesh.
 * @param[out] opnts    points array for the new output mesh.
 * @param[out] n_opnts  length of opnts array.
 * @param[in] faces     array of input trimesh
 * @param[in] num_faces size of input faces array
 * @param[in] in_pts    holds the points defining the original trimesh
 *
 * @return -1 if error, number of faces in new trimesh if successful (should
 * match the original face count)
 */
BG_EXPORT extern int bg_trimesh_3d_gc(int **ofaces, point_t **opnts, int *n_opnts,
	const int *faces, int num_faces, const point_t *in_pts);

/**
 * @brief
 * Return a face set where all topologically connected faces are oriented
 * consistently relative to their neighbors.
 *
 * @param[out] of   faces array for the new output mesh (of==f is valid).
 * @param[in]  f    input set of faces.
 * @param[in]  fcnt input face count
 *
 * @return -1 if the input is invalid or a connected component is
 * nonorientable, otherwise return the number of face flips performed
 */
BG_EXPORT extern int
bg_trimesh_sync(int *of, int *f, int fcnt);

/**
 * @brief
 * Group edge-connected triangle components while retaining input face
 * identity.
 *
 * The output uses a compact grouped-index representation.  The original face
 * indices for component i are stored in the half-open range
 * [component_offsets[i], component_offsets[i+1]) of face_indices.  Components
 * and their faces are ordered by their first occurrence in the input.
 *
 * To build a self-contained face/point mesh for one component, copy the three
 * entries from f for each returned face index into a temporary faces array,
 * then pass that array and the original points to bg_trimesh_3d_gc.
 *
 * The caller must free both output arrays with bu_free.
 *
 * @param[out] face_indices      input face indices grouped by component
 * @param[out] component_offsets offsets into face_indices, with one terminal
 *                               offset; length is the return value plus one
 * @param[in]  f                 input set of faces
 * @param[in]  fcnt              input face count
 *
 * @return -1 on error, otherwise the number of connected components
 */
BG_EXPORT extern int
bg_trimesh_separate(int **face_indices, int **component_offsets,
	const int *f, int fcnt);

/**
 * @brief
 * Return copied triangle arrays grouped into edge-connected components.
 *
 * This interface does not retain the original face indices, so callers cannot
 * reliably associate face-indexed data with its output.  New code should use
 * bg_trimesh_separate.
 *
 * @param[out] ofs  array of faces arrays containing the new output face sets.
 * @param[out] ofc  array of face counts for the new output face sets.
 * @param[in]  f    input set of faces.
 * @param[in]  fcnt input face count
 *
 * @return -1 if error, otherwise return the number of face sets created
 */
DEPRECATED BG_EXPORT extern int
bg_trimesh_split(int ***ofs, int **ofc, int *f, int fcnt);

/**
 * @brief
 * Return a set of face sets where all topologically connected faces are
 * grouped into common sets.
 *
 * @param[in]  fname     plot file name
 * @param[in]  faces     face index array
 * @param[in]  num_faces number of faces
 * @param[in]  pnts      points array
 * @param[in]  num_pnts  number of points
 *
 * @return BRLCAD_ERROR if error, otherwise return BRLCAD_OK
 */
BG_EXPORT extern int
bg_trimesh_2d_plot3(const char *fname, const int *faces, size_t num_faces, const point2d_t *pnts, size_t num_pnts);

/**
 * @brief
 * Compare two trimeshes to determine if they (within tolerance) define the
 * same mesh.
 *
 * This is a fairly focused function whose purpose is to spot meshes that have
 * potentially gone through numerical or topological reordering but still
 * define the same volume (for example, meshes that have been rotated or
 * translated and then returned to an origin with PCA.)  By design it does not
 * analyze the differences to report on why two meshes differ - it simply
 * returns a yes/no decision.  Different vertex or face counts are grounds
 * for immediate declaration the meshes differ - no effort is made to look for
 * duplicate vertices or degenerate faces.  Any such clean-ups must be performed
 * before calling this function.
 *
 * The specification of a distance tolerance is used for vertex comparisons.
 * Below the specified threshold, vertices that would otherwise be considered
 * rejection criteria for being different will be considered the same.
 * HOWEVER, that tolerance does NOT merge vertices - rather, when vertices are
 * organized and sorted for comparison the candidate pairing vertices in the
 * arrays are compared using the tolerance.
 *
 * Both vertex positions and face topology must be compatible - faces may use a
 * different starting vertex (i.e. 0->1->2 and 1->2->0 are considered to be the
 * same) but the ordering must be consistent (i.e. 0->2->1 would not be
 * considered the same.)
 *
 * @param[in]  f1	face index array referencing points in p1
 * @param[in]  num_f1 	number of faces in f1
 * @param[in]  p1	first points array
 * @param[in]  num_p1	number of points in p1
 * @param[in]  f2	face index array referencing points in p2
 * @param[in]  num_f2 	number of faces in f2
 * @param[in]  p2	second points array
 * @param[in]  num_p2	number of points in p2
 * @param[in]  dist_tol	distance in mm below which points are considered the same
 *
 * @return 0 if same, otherwise return 1.
 */
BG_EXPORT extern int
bg_trimesh_diff(
	const int *f1, size_t num_f1, const point_t *p1, size_t num_p1,
	const int *f2, size_t num_f2, const point_t *p2, size_t num_p2,
	fastf_t dist_tol
	);

/**
 * @brief
 * Generate a hash from the mesh data, using the tolerance parameter to
 * clamp the numerical values.  Both vertex positions and face topology
 * are considered, in a style similar to bg_trimesh_diff.
 *
 * The clamping needed to generate a hash value will increase the chances of
 * two similar meshes having the same hash, but the nature of numerical
 * clamping results in some very close but not exact values clamping in
 * opposite directions.  Without global awareness of all vertex points at play
 * in a database it is not possible to establish a binning that will work for
 * all meshes in the same way (and there are no guarantees it is possible even
 * with that knowledge, strictly speaking.)  For a proper distance-based
 * comparison of two meshes, bg_trimesh_diff should be used rather than
 * comparing hash values.  However, if mesh hash values DO match then the
 * associated meshes should be quite close to being the same geometry per the
 * specified tolerance - and in practice there are situations where we can get
 * enough matching hashes to be useful - trial runs of PCA oriented BoT object
 * grouping on a large database were able to identify matching hashes for
 * about 80% of the cases were bg_trimesh_diff was able to geometrically
 * identify fuzzy matches.
 *
 * Applications for this hash include looking up data associated with meshes
 * via hash keys - if a large majority of duplicate meshes can be spotted in a
 * .g database and indexed this way, it makes it possible to reduce the amount
 * of duplicate data being stored.  It is also possible to associated meshes
 * with their hashes and then use a bg_trimesh_diff result to further map those
 * hashes to unique data copies.
 *
 * TODO - look into whether some form of similarity hash might do better for
 * our purposes here:
 * https://github.com/seomoz/simhash-cpp
 * https://github.com/FALCONN-LIB/FALCONN
 * https://github.com/trendmicro/tlsh
 *
 * @param[in]  f	face index array referencing points in p
 * @param[in]  num_f 	number of faces in f
 * @param[in]  p	points array
 * @param[in]  num_p	number of points in p
 * @param[in]  dist_tol	tolerance used when clamping points
 *
 * @return the bu_data_hash value of the mesh.
 */
BG_EXPORT extern unsigned long long
bg_trimesh_hash(
	const int *f, size_t num_f, const point_t *p, size_t num_p,
	fastf_t dist_tol
	);

/**
 * A transform-invariant candidate key for a triangle mesh.
 *
 * frame maps the source mesh into its deterministic PCA coordinate system.
 * hash summarizes the quantized canonical vertex sequence and triangle index
 * sequence without allocating a reordered copy of the mesh.  It is an
 * optional fast candidate key only: callers must use bg_trimesh_pca_equal
 * before sharing geometry.  Symmetric or line-like meshes return
 * BRLCAD_ERROR because their PCA orientation is not stable enough to define a
 * cache key.
 */
struct bg_trimesh_pca_signature {
    struct bg_pca_frame frame;
    unsigned long long hash;
};

/**
 * Generate a transform-invariant mesh candidate key in linear time and
 * constant auxiliary memory.
 *
 * No mesh data is allocated, reordered, or retained by this routine.
 * dist_tol controls the canonical-coordinate quantization;
 * min_relative_axis_gap is passed to bg_pca_canonical_frame.  The hash may
 * miss values straddling a quantization boundary, so it must not be the only
 * candidate-selection mechanism when complete fuzzy matching is required.
 *
 * @return BRLCAD_OK on success, BRLCAD_ERROR for invalid or PCA-ambiguous
 * input.
 */
BG_EXPORT extern int
bg_trimesh_pca_get_signature(
	struct bg_trimesh_pca_signature *signature,
	const int *faces, size_t faceCount, const point_t *points,
	size_t pointCount, fastf_t dist_tol, fastf_t min_relative_axis_gap
	);

/**
 * Verify a PCA-signature candidate without allocating or sorting mesh data.
 *
 * The mesh arrays must retain identical vertex and face ordering.  This is the
 * normal case for a transformed copy and makes verification linear-time.  It
 * does not require matching hashes, allowing callers to use a coarse,
 * tolerance-aware candidate index without false negatives from hash bins.  It
 * deliberately declines reordered candidates; callers needing a general,
 * slower comparison can use bg_trimesh_diff after materializing canonical
 * coordinates.  A nonzero return means the meshes are not safe to share.
 */
BG_EXPORT extern int
bg_trimesh_pca_equal(
	const struct bg_trimesh_pca_signature *firstSignature,
	const int *firstFaces, size_t firstFaceCount, const point_t *firstPoints,
	size_t firstPointCount,
	const struct bg_trimesh_pca_signature *secondSignature,
	const int *secondFaces, size_t secondFaceCount, const point_t *secondPoints,
	size_t secondPointCount, fastf_t dist_tol
	);




/** Curve skeleton of one connected, indexed triangle mesh.
 * Node i has neighbors[offsets[i] ... offsets[i+1]-1]. Each undirected
 * link is stored both ways. owner[v] is the node assigned to input
 * vertex v. Each ordinary node is the centroid of its assigned points.
 * radii[i] estimates local size using their upper median distance from
 * that centroid. Inserted junctions have no assigned vertices and use
 * weighted averages of neighboring nodes and radii. These are curve
 * skeleton estimates, without any guarantee of inscribed spheres.
 */
struct bg_skeleton {
    size_t node_count;
    point_t *nodes;
    fastf_t *radii;
    size_t *offsets;
    int *neighbors;
    int *owner;
};
#define BG_SKELETON_INIT {0, NULL, NULL, NULL, NULL, NULL}

/** Estimate a curve skeleton using local separators. Supply an empty
 * BG_SKELETON_INIT result, n_faces triples of zero-based indices and
 * n_points finite points. Boundaries are allowed. Returns 0 on success,
 * -1 for invalid input or no complete assignment. Failure leaves the
 * result unchanged.
 */
BG_EXPORT extern int
bg_trimesh_skeletonize(struct bg_skeleton *out, const int *faces, int n_faces,
	const point_t *points, int n_points);

/** Release all arrays and reset the result for reuse. */
BG_EXPORT extern void
bg_skeleton_free(struct bg_skeleton *skeleton);


/** Indexed sheet with zero-based provenance.  Each faces[] index addresses
 * vertex_sources[], which indexes the original point array.  face_sources[]
 * indexes the original faces, including for children of a subdivided face.
 * face_reversed[] flags winding changes relative to those source faces.
 */
struct bg_trimesh_sheet {
    int num_vertices;
    int num_faces;
    int *vertex_sources;
    int *faces;
    int *face_sources;
    int *face_reversed;
    int degenerate_faces;
    int duplicate_faces;
    int edge_splits;
    int vertex_splits;
};
#define BG_TRIMESH_SHEET_INIT {0, 0, NULL, NULL, NULL, NULL, 0, 0, 0, 0}

/**
 * Recover orientable manifold sheets, permitting open boundaries.  No
 * coordinate changes, point welding, hole filling or component pruning.
 * Discard repeated-index faces.  Recover a collinear face by subdividing
 * the unique face spanning its long edge at its interior vertex.  Separate
 * vertex fans connected only at a point or through overused edges.
 *
 * flat_tol is a nonnegative altitude tolerance in model units, in addition
 * to the triangle roundoff test.  Use zero for roundoff alone.
 * Set merge_duplicates only when identical index triples (any winding)
 * are interchangeable, including attributes.  The first copy then wins.
 * Check face_reversed before transferring orientation-dependent attributes.
 * Topological success does not imply absence of geometric intersections.
 *
 * Supply an empty, initialized result.  Returns 0 on success, -1 for
 * invalid input, ambiguous or unsupported repairs, or allocation failure.
 * Failure leaves the result unchanged.
 */
BG_EXPORT extern int
bg_trimesh_repair_sheet(struct bg_trimesh_sheet *out,
	const int *ifaces, int n_ifaces, const point_t *ipnts, int n_ipnts,
	fastf_t flat_tol, int merge_duplicates);

/** Release all arrays and reset the result for reuse. */
BG_EXPORT extern void
bg_trimesh_sheet_free(struct bg_trimesh_sheet *sheet);


/**
 * Options governing triangle mesh repair operations.
 *
 * Repair attempts to produce a closed, consistently-oriented, manifold
 * mesh from a defective input by colocating near-duplicate vertices,
 * removing degenerate / duplicate faces, and filling boundary holes up
 * to the caller-specified size limit.
 */
struct bg_trimesh_repair_opts {
    fastf_t max_hole_area;          /**< Largest hole area (mm^2) eligible for filling; 0 = use percentage */
    fastf_t max_hole_area_percent;  /**< Largest hole area as percentage of total mesh area; ignored when max_hole_area > 0 */
};

/** Default repair options: fill holes up to 5% of the total mesh area. */
#define BG_TRIMESH_REPAIR_OPTS_DEFAULT {0.0, 5.0}

/**
 * @brief
 * Attempt to repair a non-manifold triangle mesh so that it becomes a
 * closed, consistently-oriented solid.
 *
 * The function:
 *  1. Colocates near-duplicate vertices (epsilon derived from bounding-box
 *     diagonal), removes degenerate and duplicate faces.
 *  2. Removes small disconnected components (< 3% of total surface area).
 *  3. Fills boundary holes whose area is at most the limit set in @p opts.
 *
 * @param[out] ofaces   output face index array (caller must bu_free)
 * @param[out] n_ofaces number of faces in @p ofaces
 * @param[out] opnts    output point array (caller must bu_free)
 * @param[out] n_opnts  number of points in @p opnts
 * @param[in]  ifaces   input face index array (3 ints per face)
 * @param[in]  n_ifaces number of faces in @p ifaces
 * @param[in]  ipnts    input point array
 * @param[in]  n_ipnts  number of points in @p ipnts
 * @param[in]  opts     repair options; NULL uses @c BG_TRIMESH_REPAIR_OPTS_DEFAULT
 *
 * @return  1  input mesh was already solid – @p ofaces / @p opnts are not set
 * @return  0  repair succeeded – caller owns @p ofaces / @p opnts
 * @return -1  error or repair failed to produce a valid result
 */
BG_EXPORT extern int
bg_trimesh_repair(
	int **ofaces, int *n_ofaces,
	point_t **opnts, int *n_opnts,
	const int *ifaces, int n_ifaces,
	const point_t *ipnts, int n_ipnts,
	struct bg_trimesh_repair_opts *opts);


/** Opt in to copying a unique congruent patch before local hole filling. */
#define BG_TRIMESH_FILL_SYMMETRY 2

/**
 * Conservative controls for triangle mesh repair.
 *
 * Unlike the legacy bg_trimesh_repair_opts interface, component removal and
 * hole filling are disabled unless their corresponding flags are set.  A
 * zero vertex_tolerance selects 1e-8 times the input bounding-box diagonal.
 * Absolute area limits take precedence over percentage limits.  A zero area
 * limit with fill_holes enabled permits holes of any area, subject to
 * max_hole_edges.  A zero max_hole_edges permits any boundary length.
 * Set fill_holes to 1 for local filling or BG_TRIMESH_FILL_SYMMETRY to
 * first try a rigidly matched patch from the input mesh. Use the latter
 * only when repeated features are expected. Even identical boundaries
 * can enclose different geometry.
 * union_components requests a regularized Manifold union of closed output
 * components, resolving compatible bounded overlaps; it is disabled by
 * default because it may change connectivity and triangulation.
 * separate_touching_vertices moves disconnected duplicate-coordinate fans
 * apart along their area-weighted normals by no more than vertex_tolerance.
 * It is disabled by default because it changes vertex positions.
 * allow_self_intersections permits hole caps and repaired surfaces to cross;
 * topological solid, orientation, degeneracy, and vertex-link checks remain
 * mandatory.  require_manifold verifies that the bundled Manifold library can
 * import the final indexed mesh.  Both policies are disabled by default.
 */
struct bg_trimesh_repair_settings {
    fastf_t vertex_tolerance;
    int remove_small_components;
    fastf_t max_component_area;
    fastf_t max_component_area_percent;
    int fill_holes;
    fastf_t max_hole_area;
    fastf_t max_hole_area_percent;
    size_t max_hole_edges;
    int max_iterations;
    int separate_touching_vertices;
    int union_components;
    int allow_self_intersections;
    int require_manifold;
    int require_solid;
};

#define BG_TRIMESH_REPAIR_SETTINGS_INIT {0.0, 0, 0.0, 0.0, 0, 0.0, 0.0, 0, 10, 0, 0, 0, 0, 1}

/** Summary of the operations performed by bg_trimesh_repair_ex. */
struct bg_trimesh_repair_report {
    int input_vertices;
    int input_faces;
    int output_vertices;
    int output_faces;
    int removed_faces;
    int added_faces;
    int repair_iterations;
    int separated_vertices;
    int component_union_applied;
    int manifold_normalization_applied;
    int self_intersections_allowed;
    int manifold_accepted;
    int solid;
    int rejected_hole_faces;
    int geometric_degenerate_faces;
    int unmatched_edges;
    int excess_edges;
    int misoriented_edges;
    int invalid_vertex_links;
    int reoriented_faces;
    fastf_t input_area;
    fastf_t output_area;
    fastf_t output_volume;
    fastf_t max_vertex_displacement;
    /** An allocation failure prevented completion of the repair attempt. */
    int allocation_failed;
};

#define BG_TRIMESH_REPAIR_REPORT_INIT {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.0, 0.0, 0.0, 0.0, 0}

/**
 * Attempt a bounded, explicitly configured triangle mesh repair.
 *
 * Unless separate_touching_vertices is enabled, current operations preserve
 * input vertex positions: welding selects an existing representative,
 * topology splitting duplicates an existing point, and hole filling may
 * add an interior vertex without moving the rim.  The report records the maximum
 * displacement when point-contact separation is requested.
 *
 * @return 1 if the input was already solid, 0 if repair produced an accepted
 * output, and -1 on invalid input or if the requested postconditions were not
 * satisfied.  On return 1, the output pointers remain NULL and their counts
 * remain zero unless topology normalization required an exported copy.
 * Allocation and library exceptions are converted to return value -1.
 * The report distinguishes allocation failure from geometric rejection.
 */
BG_EXPORT extern int
bg_trimesh_repair_ex(
	int **ofaces, int *n_ofaces,
	point_t **opnts, int *n_opnts,
	const int *ifaces, int n_ifaces,
	const point_t *ipnts, int n_ipnts,
	const struct bg_trimesh_repair_settings *settings,
	struct bg_trimesh_repair_report *report);


/**
 * Options governing triangle mesh remeshing operations.
 *
 * Remeshing regenerates the connectivity of a mesh so that its triangles
 * are more uniform in size and shape while preserving the overall surface.
 * The Geogram CVT (Centroidal Voronoi Tessellation) algorithm is used
 * internally.
 */
struct bg_trimesh_remesh_opts {
    int target_count;           /**< Desired vertex count in output; 0 = use count_multiplier */
    fastf_t count_multiplier;   /**< Multiply input vertex count by this to obtain target (default 10.0) */
    fastf_t anisotropy;         /**< Anisotropy weight for surface-normal direction; 0.0 = isotropic remesh (default 0.04) */
    int lloyd_iters;            /**< Number of Lloyd relaxation iterations (default 5) */
    int newton_iters;           /**< Number of Newton iterations for CVT optimization (default 30) */
};

/** Default remesh options: 10× input vertex density, moderate anisotropy. */
#define BG_TRIMESH_REMESH_OPTS_DEFAULT {0, 10.0, 0.04, 5, 30}

/**
 * @brief
 * Remesh a triangle mesh to improve element quality and/or change density.
 *
 * A Geogram-based pre-repair pass is run on the input before remeshing so
 * that degenerate or near-duplicate geometry does not confuse the CVT solver.
 * The output mesh is a new triangulation of the same surface.
 *
 * @param[out] ofaces   output face index array (caller must bu_free)
 * @param[out] n_ofaces number of faces in @p ofaces
 * @param[out] opnts    output point array (caller must bu_free)
 * @param[out] n_opnts  number of points in @p opnts
 * @param[in]  ifaces   input face index array (3 ints per face)
 * @param[in]  n_ifaces number of faces in @p ifaces
 * @param[in]  ipnts    input point array
 * @param[in]  n_ipnts  number of points in @p ipnts
 * @param[in]  opts     remesh options; NULL uses @c BG_TRIMESH_REMESH_OPTS_DEFAULT
 *
 * @return  0 on success – caller owns @p ofaces / @p opnts
 * @return -1 on error
 */
BG_EXPORT extern int
bg_trimesh_remesh(
	int **ofaces, int *n_ofaces,
	point_t **opnts, int *n_opnts,
	const int *ifaces, int n_ifaces,
	const point_t *ipnts, int n_ipnts,
	struct bg_trimesh_remesh_opts *opts);


__END_DECLS

#endif  /* BG_TRIMESH_H */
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
