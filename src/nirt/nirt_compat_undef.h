/*               N I R T _ C O M P A T _ U N D E F . H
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

/* Undo the compatibility aliases so unity builds cannot leak them. */
#ifdef NIRT_COMPAT_UNDEF_SILENT
#  undef NIRT_SILENT_UNSET
#  undef NIRT_SILENT_YES
#  undef NIRT_SILENT_NO
#  undef NIRT_COMPAT_UNDEF_SILENT
#endif
#ifdef NIRT_COMPAT_UNDEF_OVLP
#  undef NIRT_OVLP_RESOLVE
#  undef NIRT_OVLP_REBUILD_FASTGEN
#  undef NIRT_OVLP_REBUILD_ALL
#  undef NIRT_OVLP_RETAIN
#  undef NIRT_COMPAT_UNDEF_OVLP
#endif
#ifdef NIRT_COMPAT_UNDEF_OPT_INIT
#  undef NIRT_OPT_INIT
#  undef NIRT_COMPAT_UNDEF_OPT_INIT
#endif
#ifdef NIRT_COMPAT_UNDEF_FLAGS
#  undef NIRT_ALL
#  undef NIRT_OUT
#  undef NIRT_MSG
#  undef NIRT_ERR
#  undef NIRT_SEGS
#  undef NIRT_OBJS
#  undef NIRT_FRMTS
#  undef NIRT_VIEW
#  undef NIRT_COMPAT_UNDEF_FLAGS
#endif
#undef nirt_state
#undef nirt_state_impl
#undef nirt_hook_t
#undef nirt_opt_vals
#undef nirt_overlap
#undef nirt_seg
#undef nirt_output_record
#undef nirt_fmt_state
#undef nirt_diff_state
#undef nirt_init
#undef nirt_init_dbip
#undef nirt_clear_dbip
#undef nirt_destroy
#undef nirt_exec
#undef nirt_udata
#undef nirt_hook
#undef nirt_clear
#undef nirt_log
#undef nirt_help
#undef nirt_opt_desc
#undef nirt_opt_vals_reset
#undef nirt_opt_vals_free
#undef nirt_opt_mk_args
#undef nirt_cmd_str
#undef nmsg
#undef nout
#undef nerr
#undef ndbg
#undef _nirt_ae2dir
#undef _nirt_backout
#undef _nirt_cmd_attr
#undef _nirt_cmd_az_el
#undef _nirt_cmd_backout
#undef _nirt_cmd_color_plot
#undef _nirt_cmd_debug
#undef _nirt_cmd_deprecated
#undef _nirt_cmd_diff
#undef _nirt_cmd_dir_vect
#undef _nirt_cmd_do_overlap_claims
#undef _nirt_cmd_draw
#undef _nirt_cmd_erase
#undef _nirt_cmd_format_output
#undef _nirt_cmd_grid_coor
#undef _nirt_cmd_msgs
#undef _nirt_cmd_plotfile
#undef _nirt_cmd_print_item
#undef _nirt_cmd_quit
#undef _nirt_cmd_shoot
#undef _nirt_cmd_show_menu
#undef _nirt_cmd_state
#undef _nirt_cmd_target_coor
#undef _nirt_cmd_units
#undef _nirt_cmd_use_air
#undef _nirt_dbl_to_str
#undef _nirt_del_ovlp
#undef _nirt_diff_add_seg
#undef _nirt_diff_cmd_clear
#undef _nirt_diff_cmd_load
#undef _nirt_diff_cmd_report
#undef _nirt_diff_cmd_run
#undef _nirt_diff_cmd_settings
#undef _nirt_diff_cmds
#undef _nirt_diff_create
#undef _nirt_diff_destroy
#undef _nirt_diff_help
#undef _nirt_digits
#undef _nirt_dir2ae
#undef _nirt_exec_cmd
#undef _nirt_find_first_unescaped
#undef _nirt_find_first_unquoted
#undef _nirt_find_ovlp
#undef _nirt_find_ovlps
#undef _nirt_fmt_sp_cnt
#undef _nirt_fmt_sp_flags_check
#undef _nirt_fmt_sp_get
#undef _nirt_fmt_sp_key_check
#undef _nirt_fmt_sp_validate
#undef _nirt_fmt_sp_width_precision_check
#undef _nirt_get_desc_args
#undef _nirt_get_obliq
#undef _nirt_get_resource
#undef _nirt_get_rtip
#undef _nirt_grid2targ
#undef _nirt_if_hit
#undef _nirt_if_miss
#undef _nirt_if_overlap
#undef _nirt_in_ovlp
#undef _nirt_init_ovlp
#undef _nirt_overlap_diff
#undef _nirt_parse_script
#undef _nirt_partition_diff
#undef _nirt_print_fmt_cmd
#undef _nirt_print_fmt_str
#undef _nirt_print_fmt_substr
#undef _nirt_raytrace_prep
#undef _nirt_report
#undef _nirt_segs_analyze
#undef _nirt_segs_diff
#undef _nirt_split_fmt
#undef _nirt_str_to_dbl
#undef _nirt_str_to_int
#undef _nirt_string_split
#undef _nirt_targ2grid
#undef _nirt_trim_whitespace
