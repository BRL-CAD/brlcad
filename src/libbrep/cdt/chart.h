/*                      C H A R T . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by the
 * U.S. Army Research Laboratory.
 *
 * Distributed under the terms of the GNU Lesser General Public License
 * (LGPL), version 2.1.
 */

#ifndef LIBBREP_CDT_CHART_H
#define LIBBREP_CDT_CHART_H

#include "common.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "brep/defines.h"

typedef int64_t cdt_topo_vertex_id;
typedef int64_t cdt_brep_edge_id;
typedef int64_t cdt_edge_sample_id;
typedef int64_t cdt_face_chart_id;
typedef int64_t cdt_chart_vertex_id;

#define CDT_TOPOLOGY_ID_NONE ((int64_t)-1)

enum cdt_face_chart_type {
    CDT_FACE_CHART_NATIVE_UV = 0,
    CDT_FACE_CHART_CONE_WEDGE = 1,
    CDT_FACE_CHART_POLAR = 2,
    CDT_FACE_CHART_SURFACE_METRIC = 3,
    CDT_FACE_CHART_CYLINDER = 4,
    CDT_FACE_CHART_SPHERE_CAP = 5
};

struct cdt_chart_vertex {
    cdt_chart_vertex_id id = CDT_TOPOLOGY_ID_NONE;
    long native_point = -1;
    cdt_topo_vertex_id topo_vertex = CDT_TOPOLOGY_ID_NONE;
    cdt_brep_edge_id brep_edge = CDT_TOPOLOGY_ID_NONE;
    cdt_edge_sample_id edge_sample = CDT_TOPOLOGY_ID_NONE;
    int seam_side = 0;
    bool singular = false;
};

/* A topology-aware planar adapter for one B-Rep face.  Chart coordinates are
 * used only by the constrained triangulator; native UV remains authoritative
 * for evaluating the original surface. */
class cdt_face_chart {
public:
    BREP_EXPORT bool build(const ON_BrepFace &face,
	const std::vector<std::pair<double, double>> &native_points,
	const std::vector<int> &outer,
	const std::vector<std::vector<int>> &holes,
	const std::vector<int> &steiner,
	const std::vector<int> &refinement,
	const std::vector<const ON_3dPoint *> &points_3d,
	const std::vector<cdt_topo_vertex_id> &topology_vertices,
	cdt_topo_vertex_id preferred_pole = CDT_TOPOLOGY_ID_NONE);
    BREP_EXPORT bool build(const ON_BrepFace &face,
	const std::vector<std::pair<double, double>> &native_points,
	const std::vector<int> &outer,
	const std::vector<std::vector<int>> &holes,
	const std::vector<int> &steiner,
	const std::vector<int> &refinement,
	const std::vector<const ON_3dPoint *> &points_3d,
	const std::vector<cdt_topo_vertex_id> &topology_vertices,
	cdt_topo_vertex_id preferred_pole,
	bool allow_boundary_approximation);

    BREP_EXPORT void index_pullback_seeds();
    BREP_EXPORT bool native_to_chart(const ON_2dPoint &native_uv,
	ON_2dPoint &chart_uv) const;
    BREP_EXPORT bool chart_to_native(const ON_2dPoint &chart_uv,
	ON_2dPoint &native_uv) const;
    BREP_EXPORT bool triangle_interior_sample(const int chart_triangle[3],
	ON_2dPoint &native_uv) const;
    BREP_EXPORT bool triangle_centroid_sample(const int chart_triangle[3],
	ON_2dPoint &native_uv) const;
    BREP_EXPORT int triangle_orientation(const int chart_triangle[3]) const;
    BREP_EXPORT bool edge_midpoint_sample(const int chart_edge[2],
	ON_2dPoint &native_uv, ON_2dPoint &chart_uv) const;
    BREP_EXPORT int add_refinement_point(long native_point,
	const ON_2dPoint &native_uv, const ON_2dPoint &chart_uv,
	const int chart_edge[2] = NULL);
    /* Separate non-topological edge samples whose trim pullback has stalled
     * at or crossed an endpoint within the edge's modeling tolerance. */
    BREP_EXPORT size_t repair_toleranced_edge_endpoint_samples(
	const std::vector<int> &native_path,
	const std::vector<const ON_3dPoint *> &points_3d,
	double tolerance);

    /* Empty cap charts are returned only when a complete analytic sphere
     * can be cut through existing samples on both sides of its B-Rep seam. */
    BREP_EXPORT bool sphere_caps(ON_2dPoint &cut,
	std::vector<cdt_face_chart> &caps, bool meridian = false) const;
    double sphere_radius() const { return m_sphere.radius; }

    BREP_EXPORT long native_point(int chart_point) const;
    BREP_EXPORT bool partition_components(std::vector<cdt_face_chart> &components,
	std::string *failure = NULL) const;
    cdt_face_chart_id id() const { return m_id; }
    enum cdt_face_chart_type type() const { return m_type; }
    int singular_side() const { return m_singular_side; }
    int closed_direction() const { return m_closed_dir; }
    cdt_topo_vertex_id pole_topology_vertex() const
	{ return m_pole_topology_vertex; }
    cdt_topo_vertex_id second_pole_topology_vertex() const
	{ return m_second_pole_topology_vertex; }
    const std::string &failure() const { return m_failure; }

    std::vector<std::pair<double, double>> points;
    std::vector<cdt_chart_vertex> vertices;
    std::vector<int> outer;
    std::vector<std::vector<int>> holes;
    std::vector<int> steiner;
    std::vector<std::pair<int, int>> constraints;

private:
    bool surface_point_to_native(const ON_2dPoint &chart_uv,
	const ON_3dPoint &target, double tolerance, ON_2dPoint &native_uv,
	double fit_tolerance = 0.0) const;
    bool triangle_chart_image(const int chart_triangle[3],
	ON_2dPoint triangle[3]) const;
    bool build_native(const ON_BrepFace &face,
	const std::vector<std::pair<double, double>> &native_points,
	const std::vector<int> &source_outer,
	const std::vector<std::vector<int>> &source_holes,
	const std::vector<int> &source_steiner,
	const std::vector<const ON_3dPoint *> &points_3d,
	const std::vector<cdt_topo_vertex_id> &topology_vertices);
    bool build_cone(const ON_BrepFace &face,
	const std::vector<std::pair<double, double>> &native_points,
	const std::vector<int> &source_outer,
	const std::vector<std::vector<int>> &source_holes,
	const std::vector<int> &source_steiner,
	const std::vector<int> &source_refinement,
	const std::vector<const ON_3dPoint *> &points_3d,
	const std::vector<cdt_topo_vertex_id> &topology_vertices);
    bool build_pole_wedge(const ON_BrepFace &face,
	const std::vector<std::pair<double, double>> &native_points,
	const std::vector<int> &source_outer,
	const std::vector<std::vector<int>> &source_holes,
	const std::vector<int> &source_steiner,
	const std::vector<int> &source_refinement,
	const std::vector<const ON_3dPoint *> &points_3d,
	const std::vector<cdt_topo_vertex_id> &topology_vertices,
	bool ruled);
    bool build_polar(const ON_BrepFace &face,
	const std::vector<std::pair<double, double>> &native_points,
	const std::vector<int> &source_outer,
	const std::vector<std::vector<int>> &source_holes,
	const std::vector<int> &source_steiner,
	const std::vector<const ON_3dPoint *> &points_3d,
	const std::vector<cdt_topo_vertex_id> &topology_vertices);
    bool build_cylinder(const ON_BrepFace &face,
	const std::vector<std::pair<double, double>> &native_points,
	const std::vector<int> &source_outer,
	const std::vector<std::vector<int>> &source_holes,
	const std::vector<int> &source_steiner,
	const std::vector<const ON_3dPoint *> &points_3d,
	const std::vector<cdt_topo_vertex_id> &topology_vertices,
	const ON_Cylinder &cylinder);
    size_t repair_periodic_seam_holes(double period,
	int closed_coordinate);
    bool validate_boundary(const ON_BrepFace &face,
	const std::vector<std::pair<double, double>> &native_points);
    void repair_nesting();

    cdt_face_chart_id m_id = CDT_TOPOLOGY_ID_NONE;
    enum cdt_face_chart_type m_type = CDT_FACE_CHART_NATIVE_UV;
    int m_closed_dir = -1;
    int m_open_dir = -1;
    int m_singular_side = -1;
    int m_second_singular_side = -1;
    bool m_periodic = false;
    cdt_topo_vertex_id m_pole_topology_vertex = CDT_TOPOLOGY_ID_NONE;
    cdt_topo_vertex_id m_second_pole_topology_vertex =
	CDT_TOPOLOGY_ID_NONE;
    ON_Interval m_closed_domain;
    ON_Interval m_open_domain;
    double m_polar_cut = 0.0;
    ON_Interval m_native_domain[2];
    double m_metric_scale[2] = {1.0, 1.0};
    bool m_planar_metric = false;
    bool m_allow_boundary_approximation = false;
    ON_Plane m_metric_plane;
    const ON_Surface *m_surface = NULL;
    ON_Cone m_cone;
    double m_cone_seam_angle = 0.0;
    int m_cone_orientation = 1;
    bool m_authoritative_cone_points = false;
    ON_Sphere m_sphere;
    int m_cap_sign = 0;
    ON_Cylinder m_cylinder;
    double m_cylinder_cut = 0.0;
    int m_cylinder_orientation = 1;
    std::vector<ON_2dPoint> m_source_native_points;
    struct pullback_seed_index;
    std::shared_ptr<const pullback_seed_index> m_pullback_seeds;
    std::string m_failure;
};

BREP_EXPORT bool cdt_face_uses_cone_chart(const ON_BrepFace &face);
BREP_EXPORT bool cdt_face_uses_polar_chart(const ON_BrepFace &face);
BREP_EXPORT bool cdt_face_uses_cylinder_chart(const ON_BrepFace &face);
BREP_EXPORT bool cdt_face_uses_topology_chart(const ON_BrepFace &face);
BREP_EXPORT bool cdt_face_has_seam(const ON_BrepFace &face);
BREP_EXPORT int cdt_face_closed_direction(const ON_BrepFace &face);
BREP_EXPORT int cdt_test_periodic_path_orientation(void);
BREP_EXPORT int cdt_test_pole_wedge_seam_orientation(void);

#endif /* LIBBREP_CDT_CHART_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
