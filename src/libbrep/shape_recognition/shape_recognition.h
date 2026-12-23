/*             S H A P E _ R E C O G N I T I O N . H
 * BRL-CAD
 *
 * Copyright (c) 2019-2026 United States Government as represented by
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
/** @file shape_recognition.h
 *
 * Internal header for shape recognition logic
 *
 */

#include "common.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "bu/ptbl.h"
#include "bn/tol.h"
#include "brep/defines.h"
#include "brep/csg.h"

#ifndef SHAPE_RECOGNITION_H
#define SHAPE_RECOGNITION_H

constexpr int csg_exact_object_limit = 1500;
constexpr int csg_approximate_object_limit = 2 * csg_exact_object_limit;

#define BREP_PLANAR_TOL 0.05
#define BREP_CYLINDRICAL_TOL 0.05
#define BREP_CONIC_TOL 0.05
#define BREP_SPHERICAL_TOL 0.05
#define BREP_ELLIPSOIDAL_TOL 0.05
#define BREP_TOROIDAL_TOL 0.05

constexpr double brep_support_tol = BN_TOL_DIST;

#define pout(p) p.x << " " << p.y << " " << p.z

void set_to_array(int **array, int *array_cnt, std::set<int> *set);
void array_to_set(std::set<int> *set, int *array, int array_cnt);

#define ON_VMOVE(on, bn) { \
	on.x = bn[0]; \
	on.y = bn[1]; \
	on.z = bn[2]; \
    }
#define BN_VMOVE(bn, on) { \
	bn[0] = on.x; \
	bn[1] = on.y; \
	bn[2] = on.z; \
    }


typedef enum {
    SURFACE_PLANE = 0,
    SURFACE_CYLINDRICAL_SECTION,
    SURFACE_CYLINDER,
    SURFACE_CONE,
    SURFACE_SPHERICAL_SECTION,
    SURFACE_SPHERE,
    SURFACE_ELLIPSOIDAL_SECTION,
    SURFACE_ELLIPSOID,
    SURFACE_TORUS,
    //Insert any new types here
    SURFACE_GENERAL  /* A surface that does not fit in any of the previous categories */
} surface_t;

typedef enum {
    COMB = 0,  /* A comb is a boolean combination of other solids */
    ARB4,
    ARB5,
    ARB6,
    ARB7,
    ARB8,
    ARBN,
    PLANAR_VOLUME, /* NMG */
    CYLINDER,      /* RCC */
    CONE,          /* TRC */
    SPHERE,        /* SPH */
    ELLIPSOID,     /* ELL */
    TORUS,         /* TOR */
    EXTRUSION,     /* EXTRUDE */
    REVOLUTION,    /* REVOLVE */
    ELLIPTICAL_CYLINDER, /* REC */
    //Insert any new types here
    BREP /* A brep is a complex solid that cannot be represented by CSG */
} volume_t;

inline bool
circular_revolution(const struct csg_object_params &params)
{
    return params.csg_type == REVOLUTION && !params.profile_curves && !params.profile_curve_cnt &&
	params.radius > params.r2 && params.r2 > 0.0;
}

struct csg_recipe_node {
    csg_recipe_node() { params.csg_type = COMB; }
    struct csg_object_params params = {};
    bool localize_cutters = false;
    bool guard_union = false;
    std::unique_ptr<plane_t[]> planes;
    std::unique_ptr<point_t[]> vertices;
    std::unique_ptr<int[]> triangles;
    std::unique_ptr<ON_NurbsCurve[]> profile;
    std::unique_ptr<ON_NurbsCurve *[]> profile_refs;
    std::unique_ptr<ON_Brep> brep;
    std::vector<std::unique_ptr<csg_recipe_node>> children;
};

struct extrusion_loop_group {
    ON_3dVector translation;
    std::set<int> loops;
    std::set<int> boundary_edges[2];
};

/** Why a translational-face group could not become a closed extrusion. */
enum extrusion_group_rejection {
    EXTRUSION_GROUP_ACCEPTED = 0,
    EXTRUSION_GROUP_INVALID_TOPOLOGY,
    EXTRUSION_GROUP_ZERO_SWEEP,
    EXTRUSION_GROUP_UNMATED_BOUNDARY,
    EXTRUSION_GROUP_NONPLANAR_BOUNDARY,
    EXTRUSION_GROUP_DEGENERATE_BOUNDARY_SPAN,
    EXTRUSION_GROUP_MULTIPLE_BOUNDARY_LEVELS,
    EXTRUSION_GROUP_OPEN_BOUNDARY,
    EXTRUSION_GROUP_BOUNDARY_CURVE_MISMATCH
};

/** Result of applying all extrusion safety gates to one connected group. */
struct extrusion_group_attempt {
    struct extrusion_loop_group group;
    enum extrusion_group_rejection rejection;
};

/**
 * Optional details for inspecting classifier decisions.  Collecting this
 * report is not required during normal conversion and does not change the
 * accepted groups.
 */
struct extrusion_group_diagnostics {
    size_t candidate_count;
    size_t adjacent_candidate_pairs;
    size_t compatible_candidate_pairs;
    size_t joinable_candidate_pairs;
    std::vector<struct extrusion_group_attempt> attempts;
};

extern BREP_EXPORT surface_t GetSurfaceType(const ON_Surface *surface);
surface_t GetSurfaceType(const ON_Surface *surface, double tolerance_limit);
extern BREP_EXPORT bool exact_translational_surface(const ON_Surface *surface,
    int *path_direction, ON_3dVector *translation);
extern BREP_EXPORT double fit_translational_surface(int &path_direction,
    ON_3dVector &translation, const ON_NurbsSurface &surface);
struct trimmed_face_sample {
    ON_3dPoint position;
    ON_3dVector normal;
    bool on_trim = false;
};
bool sample_trimmed_face(std::vector<trimmed_face_sample> &samples, const ON_BrepFace &face, int grid);
struct torus_face_fit {
    ON_3dPoint center;
    ON_3dVector axis;
    double ring_radius;
    double tube_radius;
    double rms;
    double peak;
    size_t sample_count;
};
struct torus_seam_fit {
    torus_face_fit fit;
    int edges[2];
};
bool fit_torus_face(torus_face_fit *fit, torus_seam_fit &seamed, const ON_BrepFace &face);

struct torus_corner_fit {
    ON_3dPoint cone_base;
    ON_3dVector cone_height;
    double base_radius;
    double top_radius;
    double wall_peak;
    double seam_peak;
    size_t sample_count;
};
bool fit_torus_corner(torus_corner_fit &fit, const ON_BrepFace &wall,
    const ON_BrepEdge &bottom_seam, const torus_face_fit &bottom,
    const ON_BrepEdge &top_seam, const torus_face_fit &top);
/**
 * Find connected translational surface groups that exactly bound finite
 * extrusion side walls.  A group is returned only when both profile
 * boundaries are closed, perpendicular to the sweep, translated copies,
 * and mated to active loops outside the group.
 */
extern BREP_EXPORT int exact_extrusion_loop_groups(
    std::vector<struct extrusion_loop_group> *groups, const ON_Brep *brep,
    const int *loop_indices, int loop_count,
    struct extrusion_group_diagnostics *diagnostics = NULL);
int island_extrusion(struct subbrep_island_data *island, int boolean_sign);
extern BREP_EXPORT bool exact_revolution_surface(ON_Line *axis,
    double *sweep, ON_NurbsCurve **profile, const ON_Surface *surface);
extern BREP_EXPORT bool csg_cylinder_plane_section(ON_Curve **curve3d,
    ON_Curve **curve2d, const ON_Surface &surface, const ON_Plane &plane,
    const ON_2dPoint &start, const ON_2dPoint &end);
extern BREP_EXPORT bool csg_isoparametric_plane_section(ON_Curve **curve3d,
    ON_Curve **curve2d, const ON_Surface &surface, const ON_Plane &plane,
    const ON_2dPoint &start, const ON_2dPoint &end);
extern BREP_EXPORT std::unique_ptr<ON_Brep> csg_cylindrical_trim_reference(
    const ON_Brep &source, double deviation, size_t &repair_count);
struct csg_face_partition {
    ON_Plane plane;
    std::set<int> outside_faces;
    std::set<int> cut_faces;
};
extern BREP_EXPORT bool csg_partition_outer_faces(std::unique_ptr<ON_Brep> &core,
    std::vector<std::unique_ptr<ON_Brep>> &residuals, const ON_Brep &source,
    const std::set<int> &faces, const std::vector<struct csg_face_partition> &partitions,
    struct bu_vls *diagnostics = nullptr);
/** Copy the faces reached from seed across edges projecting into the window.
 * Window coordinates are measured in frame. Close the patch with ruled walls
 * outside the window projection and a cap above the window. The caller must
 * clip to the window and establish occupancy against the source solid. */
extern BREP_EXPORT std::unique_ptr<ON_Brep> csg_projected_face_shell(
    const ON_Brep &source, int seed, const ON_Plane &frame,
    const ON_BoundingBox &window, struct bu_vls *diagnostics = nullptr);
extern BREP_EXPORT ON_Brep *brep_csg_analytic_face_solid(
    const ON_Brep *source, int face_index, const ON_Plane &backing_plane,
    int *cap_face_index = NULL);
extern BREP_EXPORT bool brep_csg_analytic_backing_plane(
    ON_Plane &plane, const ON_Brep *source, int face_index);
int island_revolution(struct subbrep_island_data *island, int boolean_sign);
int island_rounded_draft(struct subbrep_island_data *island, int boolean_sign);
int closed_brep_revolution(struct subbrep_island_data *island,
    const surface_t *face_types, int torus_face);
int island_extrusion_shoals(struct subbrep_island_data *island,
    std::set<int> *active_loops);
int island_general_shoals(struct bu_vls *msgs,
    struct subbrep_island_data *island, std::set<int> *active_loops);
void append_loop_interior_samples(ON_3dPointArray *samples, const ON_BrepLoop *loop);
inline bool
axis_parameter_range(const ON_Line &axis, const ON_3dPointArray &points,
    double &minimum, double &maximum)
{
    bool found = false;
    for (int i = 0; i < points.Count(); ++i) {
	double parameter = 0.0;
	if (!axis.ClosestPointTo(points[i], &parameter))
	    continue;
	if (!found) {
	    minimum = parameter;
	    maximum = parameter;
	    found = true;
	    continue;
	}
	minimum = std::min(minimum, parameter);
	maximum = std::max(maximum, parameter);
    }
    return found && maximum > minimum;
}
surface_t subbrep_highest_order_face(struct subbrep_island_data *data);
void subbrep_bbox(struct subbrep_island_data *obj);

void convex_plane_usage(ON_SimpleArray<ON_Plane> *planes, int **pu);
extern BREP_EXPORT bool brep_csg_closed_triangle_mesh(const int *faces,
    size_t face_count, const ON_Brep *brep = NULL);
/**
 * Replace a zero-area triangle whose interior vertex splits its long edge by
 * splitting the valid triangle on the other side of that edge.  This exact
 * retriangulation moves no vertices and is committed only when the complete
 * result is a closed, consistently oriented solid.
 */
extern BREP_EXPORT bool brep_csg_normalize_triangle_mesh(
    std::vector<int> *faces, const ON_Brep *brep);
extern BREP_EXPORT int subbrep_polygon_tri(struct bu_vls *msgs,
    struct subbrep_island_data *data, int *loops, int loop_count,
    int *reverse_status, int **faces);
int island_nucleus(struct bu_vls *msgs, struct subbrep_island_data *data);

int subbrep_brep_boolean(struct subbrep_island_data *data);
int subbrep_make_brep(struct bu_vls *msgs, struct subbrep_island_data *data);
ON_Brep *subbrep_make_brep_from_loops(const ON_Brep *brep,
    const int *loops, int loop_count, const int *inner_faces,
    int inner_face_count, std::map<int, int> *edge_map = NULL);

void subbrep_island_init(struct subbrep_island_data *obj, const ON_Brep *brep);
void subbrep_island_free(struct subbrep_island_data *obj);
void subbrep_shoal_init(struct subbrep_shoal_data *obj, struct subbrep_island_data *island);
void subbrep_shoal_free(struct subbrep_shoal_data *obj);
void csg_object_params_init(struct csg_object_params *obj, struct subbrep_shoal_data *shoal);
void csg_object_params_free(struct csg_object_params *obj);


int shoal_csg(struct bu_vls *msgs, surface_t surface_type,
    struct subbrep_shoal_data *data);

// Cylinder specific functionality
int cyl_validate_face(const ON_BrepFace *forig, const ON_BrepFace *fcand);
int negative_cylinder(const ON_Brep *brep, int face_index, double cyl_tol);
int cyl_implicit_plane(const ON_Brep *brep, int lc, int *le, ON_SimpleArray<ON_Plane> *cyl_planes);
int cyl_implicit_params(struct subbrep_shoal_data *data, ON_SimpleArray<ON_Plane> *cyl_planes, int implicit_plane_ind, int ndc, int *nde, int shoal_nonplanar_face, int nonlinear_edge);

// Cone specific functionality
int cone_validate_face(const ON_BrepFace *forig, const ON_BrepFace *fcand);
int negative_cone(const ON_Brep *brep, int face_index, double cyl_tol);
int cone_implicit_plane(const ON_Brep *brep, int lc, int *le, ON_SimpleArray<ON_Plane> *cyl_planes);
int cone_implicit_params(struct subbrep_shoal_data *data, ON_SimpleArray<ON_Plane> *cyl_planes, int implicit_plane_ind, int ndc, int *nde, int shoal_nonplanar_face, int nonlinear_edge);

// Sphere specific functionality
int sph_validate_face(const ON_BrepFace *forig, const ON_BrepFace *fcand);
int negative_sphere(const ON_Brep *brep, int face_index, double cyl_tol);
int sph_clipping_planes(struct subbrep_shoal_data *data, ON_SimpleArray<ON_Plane> *planes);
int sph_corner_plane(const struct subbrep_shoal_data *data,
    const std::set<int> &boundary_edges, const ON_3dPointArray &interior,
    ON_SimpleArray<ON_Plane> *planes);
int sph_implicit_params(struct subbrep_shoal_data *data,
    ON_SimpleArray<ON_Plane> *sph_planes, int shoal_nonplanar_face,
    bool add_bounds);
int tor_implicit_params(struct subbrep_shoal_data *data, int face_index,
    const std::set<int> &boundary_edges);



#endif /* SHAPE_RECOGNITION_H */

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
