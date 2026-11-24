/*                    G E D _ B O T . H
 * BRL-CAD
 *
 * Copyright (c) 2008-2026 United States Government as represented by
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
/** @file ged_bot.h
 *
 * Private header for libged bot cmd.
 *
 */

#ifndef LIBGED_BOT_GED_PRIVATE_H
#define LIBGED_BOT_GED_PRIVATE_H

#include "common.h"

#include <set>
#include <string>
#include <time.h>

#include "bu/arg.h"
#include "bv/plot3.h"
#include "bu/color.h"
#include "rt/db4.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "ged.h"

__BEGIN_DECLS

#define HELPFLAG "--print-help"
#define PURPOSEFLAG "--print-purpose"

struct _ged_bot_info {
    struct ged *gedp = NULL;
    struct rt_db_internal *intern = NULL;
    struct directory *dp = NULL;
    struct bv_vlblock *vbp = NULL;
    struct bu_color *color = NULL;
    int verbosity;
    int visualize;
    std::string solid_name;
    const struct bu_cmdtab *cmds = NULL;
    struct bu_list *vlfree = NULL;
};

int _bot_obj_setup(struct _ged_bot_info *gb, const char *name);

int _bot_cmd_msgs(void *bs, int argc, const char **argv, const char *us, const char *ps);

int _bot_face_specifiers(std::set<int> &elements, struct bu_vls *vls, int argc,
	const char * const *argv);


extern int ged_bot_condense_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_condense_schema;
extern const struct bu_arg_schema ged_bot_check_subcommand_schema;
extern int ged_bot_decimate_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_decimate_schema;
extern const struct bu_arg_schema ged_bot_decimate_subcommand_schema;
extern int ged_bot_dump_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_dump_schema;
extern const struct bu_arg_schema ged_bot_dump_subcommand_schema;
extern const struct bu_arg_schema ged_dbot_dump_schema;
extern int ged_bot_exterior(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_exterior_schema;
extern const struct bu_arg_schema ged_bot_exterior_subcommand_schema;
extern int ged_bot_extrude(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_extrude_subcommand_schema;
extern int ged_bot_face_fuse_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_face_fuse_schema;
extern int ged_bot_face_sort_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_face_sort_schema;
extern int ged_bot_flip_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_flip_schema;
extern int ged_bot_fuse_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_fuse_schema;
extern int ged_bot_merge_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_merge_schema;
extern int ged_bot_smooth_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_smooth_schema;
extern const struct bu_arg_schema ged_bot_smooth_subcommand_schema;
extern int ged_bot_split_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_split_schema;
extern int _ged_bot_split_object(struct ged *gedp, const char *object_name,
	const char *group_name, struct bu_vls *output_names,
	struct bu_vls *errors);
extern int ged_bot_sync_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_sync_schema;
extern int ged_bot_vertex_fuse_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_vertex_fuse_schema;
extern int ged_find_bot_pnt_nearest_pnt_core(struct ged *gedp, int argc, const char *argv[]);
extern const struct bu_arg_schema ged_find_bot_pnt_schema;
extern int ged_find_bot_edge_nearest_pnt_core(struct ged *gedp, int argc, const char *argv[]);
extern const struct bu_arg_schema ged_find_bot_edge_schema;
extern int ged_get_bot_edges_core(struct ged *gedp, int argc, const char *argv[]);
extern const struct bu_arg_schema ged_get_bot_edges_schema;
extern int ged_dbot_dump_core(struct ged *gedp, int argc, const char **argv);
extern const struct bu_arg_schema ged_bot_remesh_subcommand_schema;
extern const struct bu_arg_schema ged_bot_repair_subcommand_schema;
extern const struct bu_arg_schema ged_bot_subd_subcommand_schema;

extern int ged_bot_condense_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_decimate_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_dump_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_exterior_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_face_fuse_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_face_sort_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_flip_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_fuse_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_merge_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_smooth_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_split_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_sync_compat(struct ged *gedp, int argc, const char **argv);
extern int ged_bot_vertex_fuse_compat(struct ged *gedp, int argc, const char **argv);


extern int _bot_cmd_decimate(void* bs, int argc, const char** argv);

extern int _bot_cmd_dump(void* bs, int argc, const char** argv);

extern int _bot_cmd_exterior(void *bs, int argc, const char **argv);

extern int _bot_cmd_extrude(void *bs, int argc, const char **argv);

extern int _bot_cmd_check(void *bs, int argc, const char **argv);

extern int _bot_cmd_plot(void *bs, int argc, const char **argv);

extern int _bot_cmd_remesh(void *bs, int argc, const char **argv);

extern int _bot_cmd_repair(void* bs, int argc, const char** argv);

extern int _bot_cmd_smooth(void* bs, int argc, const char** argv);

extern int _bot_cmd_subd(void* bs, int argc, const char** argv);

extern int bot_pick(struct _ged_bot_info *gb, int argc, const char **argv);

extern int bot_info(struct _ged_bot_info *gb, int argc, const char **argv);

__END_DECLS

#endif /* LIBGED_BOT_GED_PRIVATE_H */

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
