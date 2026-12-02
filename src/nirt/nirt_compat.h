/*                   N I R T _ C O M P A T . H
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

/* Compatibility aliases retained while the standalone core is modernized. */
#include "nirt_private.h"

#ifndef NIRT_SILENT_UNSET
#  define NIRT_SILENT_UNSET NIRT_CLI_SILENT_UNSET
#  define NIRT_SILENT_YES NIRT_CLI_SILENT_YES
#  define NIRT_SILENT_NO NIRT_CLI_SILENT_NO
#  define NIRT_COMPAT_UNDEF_SILENT
#endif
#ifndef NIRT_OVLP_RESOLVE
#  define NIRT_OVLP_RESOLVE NIRT_CLI_OVLP_RESOLVE
#  define NIRT_OVLP_REBUILD_FASTGEN NIRT_CLI_OVLP_REBUILD_FASTGEN
#  define NIRT_OVLP_REBUILD_ALL NIRT_CLI_OVLP_REBUILD_ALL
#  define NIRT_OVLP_RETAIN NIRT_CLI_OVLP_RETAIN
#  define NIRT_COMPAT_UNDEF_OVLP
#endif
#ifndef NIRT_OPT_INIT
#  define NIRT_OPT_INIT NIRT_CLI_OPT_INIT
#  define NIRT_COMPAT_UNDEF_OPT_INIT
#endif
#ifndef NIRT_ALL
#  define NIRT_ALL NIRT_CORE_ALL
#  define NIRT_OUT NIRT_CORE_OUT
#  define NIRT_MSG NIRT_CORE_MSG
#  define NIRT_ERR NIRT_CORE_ERR
#  define NIRT_SEGS NIRT_CORE_SEGS
#  define NIRT_OBJS NIRT_CORE_OBJS
#  define NIRT_FRMTS NIRT_CORE_FRMTS
#  define NIRT_VIEW NIRT_CORE_VIEW
#  define NIRT_COMPAT_UNDEF_FLAGS
#endif

#define nirt_state nirt_core_state
#define nirt_state_impl nirt_core_state_impl
#define nirt_hook_t nirt_core_hook_t
#define nirt_opt_vals nirt_cli_opt_vals
#define nirt_overlap nirt_core_overlap
#define nirt_seg nirt_core_seg
#define nirt_output_record nirt_core_output_record
#define nirt_fmt_state nirt_core_fmt_state
#define nirt_diff_state nirt_core_diff_state
#define nirt_init nirt_core_init
#define nirt_init_dbip nirt_core_init_dbip
#define nirt_clear_dbip nirt_core_clear_dbip
#define nirt_destroy nirt_core_destroy_contents
#define nirt_exec nirt_core_exec
#define nirt_udata nirt_core_udata
#define nirt_hook nirt_core_hook
#define nirt_clear nirt_core_clear
#define nirt_log nirt_core_log
#define nirt_help nirt_core_help
#define nirt_opt_desc nirt_cli_opt_desc
#define nirt_opt_vals_reset nirt_cli_opt_vals_reset
#define nirt_opt_vals_free nirt_cli_opt_vals_free
#define nirt_opt_mk_args nirt_cli_opt_mk_args
#define nirt_cmd_str nirt_core_cmd_str
#define nmsg nirt_core_msg
#define nout nirt_core_out
#define nerr nirt_core_err
#define ndbg nirt_core_debug_log
#define _nirt_ae2dir _nirt_core_ae2dir
#define _nirt_backout _nirt_core_backout
#define _nirt_cmd_attr _nirt_core_cmd_attr
#define _nirt_cmd_az_el _nirt_core_cmd_az_el
#define _nirt_cmd_backout _nirt_core_cmd_backout
#define _nirt_cmd_color_plot _nirt_core_cmd_color_plot
#define _nirt_cmd_debug _nirt_core_cmd_debug
#define _nirt_cmd_deprecated _nirt_core_cmd_deprecated
#define _nirt_cmd_diff _nirt_core_cmd_diff
#define _nirt_cmd_dir_vect _nirt_core_cmd_dir_vect
#define _nirt_cmd_do_overlap_claims _nirt_core_cmd_do_overlap_claims
#define _nirt_cmd_draw _nirt_core_cmd_draw
#define _nirt_cmd_erase _nirt_core_cmd_erase
#define _nirt_cmd_format_output _nirt_core_cmd_format_output
#define _nirt_cmd_grid_coor _nirt_core_cmd_grid_coor
#define _nirt_cmd_msgs _nirt_core_cmd_msgs
#define _nirt_cmd_plotfile _nirt_core_cmd_plotfile
#define _nirt_cmd_print_item _nirt_core_cmd_print_item
#define _nirt_cmd_quit _nirt_core_cmd_quit
#define _nirt_cmd_shoot _nirt_core_cmd_shoot
#define _nirt_cmd_show_menu _nirt_core_cmd_show_menu
#define _nirt_cmd_state _nirt_core_cmd_state
#define _nirt_cmd_target_coor _nirt_core_cmd_target_coor
#define _nirt_cmd_units _nirt_core_cmd_units
#define _nirt_cmd_use_air _nirt_core_cmd_use_air
#define _nirt_dbl_to_str _nirt_core_dbl_to_str
#define _nirt_del_ovlp _nirt_core_del_ovlp
#define _nirt_diff_add_seg _nirt_core_diff_add_seg
#define _nirt_diff_cmd_clear _nirt_core_diff_cmd_clear
#define _nirt_diff_cmd_load _nirt_core_diff_cmd_load
#define _nirt_diff_cmd_report _nirt_core_diff_cmd_report
#define _nirt_diff_cmd_run _nirt_core_diff_cmd_run
#define _nirt_diff_cmd_settings _nirt_core_diff_cmd_settings
#define _nirt_diff_cmds _nirt_core_diff_cmds
#define _nirt_diff_create _nirt_core_diff_create
#define _nirt_diff_destroy _nirt_core_diff_destroy
#define _nirt_diff_help _nirt_core_diff_help
#define _nirt_digits _nirt_core_digits
#define _nirt_dir2ae _nirt_core_dir2ae
#define _nirt_exec_cmd _nirt_core_exec_cmd
#define _nirt_find_first_unescaped _nirt_core_find_first_unescaped
#define _nirt_find_first_unquoted _nirt_core_find_first_unquoted
#define _nirt_find_ovlp _nirt_core_find_ovlp
#define _nirt_find_ovlps _nirt_core_find_ovlps
#define _nirt_fmt_sp_cnt _nirt_core_fmt_sp_cnt
#define _nirt_fmt_sp_flags_check _nirt_core_fmt_sp_flags_check
#define _nirt_fmt_sp_get _nirt_core_fmt_sp_get
#define _nirt_fmt_sp_key_check _nirt_core_fmt_sp_key_check
#define _nirt_fmt_sp_validate _nirt_core_fmt_sp_validate
#define _nirt_fmt_sp_width_precision_check _nirt_core_fmt_sp_width_precision_check
#define _nirt_get_desc_args _nirt_core_get_desc_args
#define _nirt_get_obliq _nirt_core_get_obliq
#define _nirt_get_resource _nirt_core_get_resource
#define _nirt_get_rtip _nirt_core_get_rtip
#define _nirt_grid2targ _nirt_core_grid2targ
#define _nirt_if_hit _nirt_core_if_hit
#define _nirt_if_miss _nirt_core_if_miss
#define _nirt_if_overlap _nirt_core_if_overlap
#define _nirt_in_ovlp _nirt_core_in_ovlp
#define _nirt_init_ovlp _nirt_core_init_ovlp
#define _nirt_overlap_diff _nirt_core_overlap_diff
#define _nirt_parse_script _nirt_core_parse_script
#define _nirt_partition_diff _nirt_core_partition_diff
#define _nirt_print_fmt_cmd _nirt_core_print_fmt_cmd
#define _nirt_print_fmt_str _nirt_core_print_fmt_str
#define _nirt_print_fmt_substr _nirt_core_print_fmt_substr
#define _nirt_raytrace_prep _nirt_core_raytrace_prep
#define _nirt_report _nirt_core_report
#define _nirt_segs_analyze _nirt_core_segs_analyze
#define _nirt_segs_diff _nirt_core_segs_diff
#define _nirt_split_fmt _nirt_core_split_fmt
#define _nirt_str_to_dbl _nirt_core_str_to_dbl
#define _nirt_str_to_int _nirt_core_str_to_int
#define _nirt_string_split _nirt_core_string_split
#define _nirt_targ2grid _nirt_core_targ2grid
#define _nirt_trim_whitespace _nirt_core_trim_whitespace
