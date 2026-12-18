/*                 B R E P _ C S G _ E X T R U S I O N . C P P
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
#include "bu/str.h"
#include "ged.h"
#include "rt/geom.h"
#include "wdb.h"

#include "../../libbrep/tests/shape_recognition_extrusion_fixture.h"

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
has_rational_profile(struct db_i *database, const char *name)
{
    struct directory *directory = db_lookup(database, name, LOOKUP_QUIET);
    if (directory == RT_DIR_NULL)
	return false;
    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    if (rt_db_get_internal(&internal, directory, database, NULL) < 0)
	return false;
    const struct rt_sketch_internal *sketch =
	(const struct rt_sketch_internal *)internal.idb_ptr;
    const struct nurb_seg *segment = sketch && sketch->curve.count == 1 ?
	(const struct nurb_seg *)sketch->curve.segment[0] : NULL;
    const bool rational = internal.idb_minor_type == ID_SKETCH && segment &&
	segment->magic == CURVE_NURB_MAGIC &&
	RT_NURB_IS_PT_RATIONAL(segment->pt_type) && segment->weights;
    rt_db_free_internal(&internal);
    return rational;
}

static bool
has_subtraction(const union tree *node)
{
    if (!node || node->tr_op == OP_DB_LEAF)
	return false;
    if (node->tr_op == OP_SUBTRACT)
	return true;
    return has_subtraction(node->tr_b.tb_left) ||
	has_subtraction(node->tr_b.tb_right);
}

static bool
comb_has_subtraction(struct db_i *database, const char *name)
{
    struct directory *directory = db_lookup(database, name, LOOKUP_QUIET);
    if (directory == RT_DIR_NULL)
	return false;
    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    if (rt_db_get_internal(&internal, directory, database, NULL) < 0)
	return false;
    const struct rt_comb_internal *combination =
	(const struct rt_comb_internal *)internal.idb_ptr;
    const bool found = internal.idb_minor_type == ID_COMBINATION &&
	combination && has_subtraction(combination->tree);
    rt_db_free_internal(&internal);
    return found;
}

static bool
prefixed_comb_has_subtraction(struct db_i *database, const char *prefix)
{
    struct directory *directory;
    FOR_ALL_DIRECTORY_START(directory, database) {
	if (bu_strncmp(directory->d_namep, prefix, strlen(prefix)) == 0 &&
		comb_has_subtraction(database, directory->d_namep))
	    return true;
    } FOR_ALL_DIRECTORY_END;
    return false;
}

static bool
has_prefixed_type(struct db_i *database, const char *prefix, int type)
{
    struct directory *directory;
    FOR_ALL_DIRECTORY_START(directory, database) {
	if (bu_strncmp(directory->d_namep, prefix, strlen(prefix)) != 0)
	    continue;
	struct rt_db_internal internal;
	RT_DB_INTERNAL_INIT(&internal);
	if (rt_db_get_internal(&internal, directory, database, NULL) < 0)
	    continue;
	const bool matches = internal.idb_minor_type == type;
	rt_db_free_internal(&internal);
	if (matches)
	    return true;
    } FOR_ALL_DIRECTORY_END;
    return false;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 1)
	return 1;

    char database_path[MAXPATHLEN] = {};
    FILE *temporary = bu_temp_file(database_path, MAXPATHLEN);
    if (!temporary)
	return 2;
    fclose(temporary);

    std::unique_ptr<ON_Brep> brep = bezier_extrusion_brep(true);
    std::unique_ptr<ON_Brep> hole = bezier_extrusion_brep(false, true);
    struct rt_wdb *writer = wdb_fopen(database_path);
    if (!brep || !hole || !writer ||
	    mk_id(writer, "BRep CSG extrusion test") < 0 ||
	    mk_brep(writer, "bezier.s", brep.get()) < 0 ||
	    mk_brep(writer, "hole.s", hole.get()) < 0) {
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
    const char *command[] = {"brep", "-v", "bezier.s", "csg", NULL};
    const bool converted = ged_exec(gedp, 4, command) == BRLCAD_OK;
    const bool objects = has_type(gedp->dbip, "csg_bezier.c",
	ID_COMBINATION) && has_type(gedp->dbip,
	"bezier-csg-extrude_0.s", ID_EXTRUDE) &&
	has_type(gedp->dbip, "bezier-csg-extrude_0.sketch", ID_SKETCH) &&
	has_rational_profile(gedp->dbip, "bezier-csg-extrude_0.sketch");
    const char *hole_command[] = {"brep", "-v", "hole.s", "csg", NULL};
    const bool hole_converted = ged_exec(gedp, 4, hole_command) == BRLCAD_OK;
    const bool hole_objects = has_type(gedp->dbip, "csg_hole.c",
	ID_COMBINATION) && prefixed_comb_has_subtraction(gedp->dbip,
	    "hole-csg-") &&
	has_prefixed_type(gedp->dbip, "hole-csg-extrude_", ID_EXTRUDE);
    if (!converted || !objects || !hole_converted || !hole_objects)
	bu_log("conversion failed: %s\n", bu_vls_cstr(gedp->ged_result_str));
    ged_close(gedp);
    bu_file_delete(database_path);
    return converted && objects && hole_converted && hole_objects ? 0 : 5;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: stroustrup
// End:
// ex: shiftwidth=4 tabstop=8
