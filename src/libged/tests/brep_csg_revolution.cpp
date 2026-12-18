/*                B R E P _ C S G _ R E V O L U T I O N . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 2.1
 * as published by the Free Software Foundation.
 */

#include "common.h"

#include <memory>

#include "bu/app.h"
#include "bu/file.h"
#include "ged.h"
#include "rt/geom.h"
#include "wdb.h"

#include "../../libbrep/shape_recognition/shape_recognition.h"


static double
translation_residual(const ON_Surface *surface, int direction)
{
    ON_NurbsSurface nurbs;
    if (!surface || !surface->GetNurbForm(nurbs))
	return INFINITY;
    const int path_count = nurbs.CVCount(direction);
    const int profile_count = nurbs.CVCount(1 - direction);
    double maximum = 0.0;
    for (int path_index = 0; path_index < path_count; ++path_index) {
	const int first_u = direction == 0 ? path_index : 0;
	const int first_v = direction == 0 ? 0 : path_index;
	ON_3dPoint row_start;
	ON_3dPoint base_start;
	if (!nurbs.GetCV(first_u, first_v, row_start) ||
	    !nurbs.GetCV(0, 0, base_start))
	    return INFINITY;
	const ON_3dVector offset = row_start - base_start;
	for (int profile_index = 0; profile_index < profile_count;
		++profile_index) {
	    const int u = direction == 0 ? path_index : profile_index;
	    const int v = direction == 0 ? profile_index : path_index;
	    const int base_u = direction == 0 ? 0 : profile_index;
	    const int base_v = direction == 0 ? profile_index : 0;
	    ON_3dPoint point;
	    ON_3dPoint base;
	    if (!nurbs.GetCV(u, v, point) || !nurbs.GetCV(base_u, base_v,
		    base))
		return INFINITY;
	    maximum = std::max(maximum, (point - base - offset).Length());
	}
    }
    return maximum;
}


static std::unique_ptr<ON_Brep>
revolution_brep()
{
    ON_3dPointArray points;
    points.Append(ON_3dPoint(3.0, 0.0, -2.0));
    points.Append(ON_3dPoint(7.0, 0.0, -2.0));
    points.Append(ON_3dPoint(8.0, 0.0, 0.0));
    points.Append(ON_3dPoint(7.0, 0.0, 2.0));
    points.Append(ON_3dPoint(3.0, 0.0, 2.0));
    points.Append(ON_3dPoint(2.0, 0.0, 0.0));
    points.Append(points[0]);

    ON_RevSurface *surface = ON_RevSurface::New();
    surface->m_curve = new ON_PolylineCurve(points);
    surface->m_axis = ON_Line(ON_3dPoint::Origin,
	ON_3dPoint(0.0, 0.0, 1.0));
    surface->m_angle = ON_Interval(0.0, 2.0 * ON_PI);
    surface->m_t = surface->m_angle;
    surface->m_bTransposed = false;
    surface->BoundingBox();
    ON_Brep *brep = ON_BrepRevSurface(surface, false, false, NULL);
    if (!brep)
	delete surface;
    return std::unique_ptr<ON_Brep>(brep);
}


static bool
has_type(struct db_i *database, const char *name, int type)
{
    struct directory *directory = db_lookup(database, name, LOOKUP_QUIET);
    if (directory == RT_DIR_NULL)
	return false;
    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    if (rt_db_get_internal(&internal, directory, database, NULL) < 0)
	return false;
    const bool matches = internal.idb_minor_type == type;
    rt_db_free_internal(&internal);
    return matches;
}


static bool
revolve_preps(struct db_i *database, const char *name)
{
    struct directory *directory = db_lookup(database, name, LOOKUP_QUIET);
    if (directory == RT_DIR_NULL)
	return false;
    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    if (rt_db_get_internal(&internal, directory, database, NULL) < 0)
	return false;
    struct soltab solid = {};
    solid.l.magic = RT_SOLTAB_MAGIC;
    solid.l2.magic = RT_SOLTAB2_MAGIC;
    solid.st_dp = directory;
    solid.st_meth = &OBJ[ID_REVOLVE];
    const bool success = !OBJ[ID_REVOLVE].ft_prep(&solid, &internal, NULL);
    if (success)
	OBJ[ID_REVOLVE].ft_free(&solid);
    rt_db_free_internal(&internal);
    return success;
}


int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc == 3) {
	struct db_i *database = db_open(argv[1], DB_OPEN_READONLY);
	if (!database || db_dirbuild(database) < 0)
	    return 10;
	struct directory *directory = db_lookup(database, argv[2], LOOKUP_QUIET);
	struct rt_db_internal internal;
	RT_DB_INTERNAL_INIT(&internal);
	if (directory == RT_DIR_NULL || rt_db_get_internal(&internal,
		directory, database, NULL) != ID_BREP)
	    return 11;
	const struct rt_brep_internal *brep_internal =
	    (const struct rt_brep_internal *)internal.idb_ptr;
	for (int face_index = 0;
		face_index < brep_internal->brep->m_F.Count(); ++face_index) {
	    const ON_BrepFace &face = brep_internal->brep->m_F[face_index];
	    const ON_Surface *surface = face.SurfaceOf();
	    if (GetSurfaceType(surface) != SURFACE_GENERAL)
		continue;
	    ON_3dVector translation;
	    int path_direction = -1;
	    const bool extrusion = exact_translational_surface(surface,
		&path_direction, &translation);
	    ON_Line axis;
	    double sweep = 0.0;
	    ON_NurbsCurve *profile = NULL;
	    const bool revolution = exact_revolution_surface(&axis, &sweep,
		&profile, surface);
	    ON_BoundingBox bounds;
	    surface->GetBoundingBox(bounds);
	    bu_log("face %d loops %d translation %d dir %d residuals %.17g "
		"%.17g revolution %d bbox %.17g %.17g %.17g\n", face_index,
		face.LoopCount(), extrusion, path_direction,
		translation_residual(surface, 0),
		translation_residual(surface, 1), revolution,
		bounds.m_max.x - bounds.m_min.x,
		bounds.m_max.y - bounds.m_min.y,
		bounds.m_max.z - bounds.m_min.z);
	    if (revolution) {
		ON_3dVector direction = axis.Direction();
		direction.Unitize();
		bu_log("  sweep %.17g closed %d axis %.17g %.17g %.17g "
		    "dir %.17g %.17g %.17g\n",
		    sweep, profile->IsClosed(), V3ARGS(axis.from),
		    V3ARGS(direction));
	    }
	    delete profile;
	}
	rt_db_free_internal(&internal);
	db_close(database);
	return 0;
    }
    if (argc != 1)
	return 1;

    char database_path[MAXPATHLEN] = {};
    FILE *temporary = bu_temp_file(database_path, MAXPATHLEN);
    if (!temporary)
	return 2;
    fclose(temporary);

    std::unique_ptr<ON_Brep> brep = revolution_brep();
    struct rt_wdb *writer = wdb_fopen(database_path);
    if (!brep || !writer || mk_id(writer, "BRep CSG revolution test") < 0 ||
	mk_brep(writer, "revolution.s", brep.get()) < 0) {
	if (writer)
	    wdb_close(writer);
	bu_file_delete(database_path);
	return 3;
    }
    wdb_close(writer);

    struct ged *gedp = ged_open("db", database_path, 1);
    if (!gedp) {
	bu_file_delete(database_path);
	return 4;
    }
    const char *command[] = {
	"brep", "revolution.s", "csg", NULL
    };
    const bool converted = ged_exec(gedp, 3, command) == BRLCAD_OK;
    const bool objects = has_type(gedp->dbip, "csg_revolution.c",
	ID_COMBINATION) && has_type(gedp->dbip,
	"revolution-csg-revolve_0.s", ID_REVOLVE) &&
	has_type(gedp->dbip, "revolution-csg-revolve_0.sketch", ID_SKETCH);
    const bool prepared = objects && revolve_preps(gedp->dbip,
	"revolution-csg-revolve_0.s");
    if (!converted || !objects || !prepared)
	bu_log("conversion failed: %s\n", bu_vls_cstr(gedp->ged_result_str));
    ged_close(gedp);
    bu_file_delete(database_path);
    return converted && objects && prepared ? 0 : 5;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: stroustrup
// End:
// ex: shiftwidth=4 tabstop=8
