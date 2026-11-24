/*                         N I R T _ P R I V A T E . H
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

#ifndef NIRT_PRIVATE_H
#define NIRT_PRIVATE_H

#include "common.h"

#include "bu/arg.h"
#include "bu/opt.h"
#include "bu/ptbl.h"
#include "bu/vls.h"
#include "raytrace.h"

__BEGIN_DECLS

#define NIRT_SERVER_PROTOCOL "NIRT1"

#define NIRT_CLI_SILENT_UNSET 0
#define NIRT_CLI_SILENT_YES 1
#define NIRT_CLI_SILENT_NO -1

#define NIRT_CLI_OVLP_RESOLVE 0
#define NIRT_CLI_OVLP_REBUILD_FASTGEN 1
#define NIRT_CLI_OVLP_REBUILD_ALL 2
#define NIRT_CLI_OVLP_RETAIN 3

#define NIRT_CORE_ALL 0x1
#define NIRT_CORE_OUT 0x2
#define NIRT_CORE_MSG 0x4
#define NIRT_CORE_ERR 0x8
#define NIRT_CORE_SEGS 0x10
#define NIRT_CORE_OBJS 0x20
#define NIRT_CORE_FRMTS 0x40
#define NIRT_CORE_VIEW 0x80

struct nirt_cli_opt_vals {
    int current_center;
    int file_cnt;
    int header_mode;
    int overlap_claims;
    int print_help;
    int read_matrix;
    int show_formats;
    int silent_mode;
    int use_air;
    int verbose_mode;
    int rt_debug_value;
    struct bu_ptbl attrs;
    int fmt_set;
    int script_set;
    struct bu_ptbl init_scripts;
    struct bu_vls filename;
    struct bu_vls nirt_debug;
    vect_t center_model;
    struct bu_vls plotfile;
    struct bu_color color_odd;
    struct bu_color color_even;
    struct bu_color color_gap;
    struct bu_color color_ovlp;
};

#define NIRT_CLI_OPT_INIT {0, 0, 1, NIRT_CLI_OVLP_RESOLVE, 0, 0, 0, NIRT_CLI_SILENT_UNSET, 0, 0, 0, BU_PTBL_INIT_ZERO, 0, 0, BU_PTBL_INIT_ZERO, BU_VLS_INIT_ZERO, BU_VLS_INIT_ZERO, VINIT_ZERO, BU_VLS_INIT_ZERO, BU_COLOR_CYAN, BU_COLOR_YELLOW, BU_COLOR_PURPLE, BU_COLOR_WHITE}

const struct bu_arg_schema *nirt_cli_arg_schema(void);
void nirt_cli_opt_vals_reset(struct nirt_cli_opt_vals *options);
void nirt_cli_opt_vals_free(struct nirt_cli_opt_vals *options);
void nirt_cli_opt_mk_args(struct bu_ptbl *args, struct nirt_cli_opt_vals *target,
	struct nirt_cli_opt_vals *source, int add_scripts);

struct nirt_core_state;

typedef int (*nirt_core_hook_t)(struct nirt_core_state *, void *);

struct nirt_core_state *nirt_core_create(void);
int nirt_core_configure(struct nirt_core_state *state, const char *command,
	const char *format_file, const char *plot_file,
	const struct bu_color *odd, const struct bu_color *even,
	const struct bu_color *gap, const struct bu_color *overlap);
int nirt_core_init(struct nirt_core_state *state);
int nirt_core_init_dbip(struct nirt_core_state *state, struct db_i *dbip);
int nirt_core_clear_dbip(struct nirt_core_state *state);
int nirt_core_flush_plot(struct nirt_core_state *state);
int nirt_core_set_objects(struct nirt_core_state *state, int argc,
	const char *argv[]);
void nirt_core_destroy(struct nirt_core_state *state);
int nirt_core_exec(struct nirt_core_state *state, const char *script);
void *nirt_core_udata(struct nirt_core_state *state, void *user_data);
void nirt_core_hook(struct nirt_core_state *state, nirt_core_hook_t hook, int flag);
void nirt_core_clear(struct nirt_core_state *state, int flags);
void nirt_core_log(struct bu_vls *output, struct nirt_core_state *state, int output_type);
int nirt_core_help(struct bu_vls *help, struct nirt_core_state *state, bu_opt_format_t format);

__END_DECLS

#endif /* NIRT_PRIVATE_H */

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// End:
// ex: shiftwidth=4 tabstop=8
