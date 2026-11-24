/*                        M A I N . C
 * BRL-CAD
 *
 * Copyright (c) 1986-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file rtwizard/main.c
 *
 */

#include "common.h"
#include <errno.h>
#include <limits.h>
#include <string.h>

#ifdef HAVE_WINDOWS_H
#  include <direct.h> /* For chdir */
#endif

#if RTWIZARD_HAVE_TCL && defined(_WIN32) && !defined(__CYGWIN__)
__declspec(dllimport) void * __stdcall GetStdHandle(unsigned long);
__declspec(dllimport) int __stdcall SetHandleInformation(void *, unsigned long, unsigned long);
#  define RTWIZARD_STD_INPUT_HANDLE  ((unsigned long)-10)
#  define RTWIZARD_STD_OUTPUT_HANDLE ((unsigned long)-11)
#  define RTWIZARD_STD_ERROR_HANDLE  ((unsigned long)-12)
#  define RTWIZARD_HANDLE_FLAG_INHERIT 0x00000001UL
#endif

#if RTWIZARD_HAVE_TCL
#  include "tcl.h"
#endif

#include "vmath.h"
#include "bu/app.h"
#include "bu/color.h"
#include "bu/file.h"
#include "bu/mime.h"
#include "bu/malloc.h"
#include "bu/log.h"
#include "bu/path.h"
#include "bu/ptbl.h"
#include "bu/arg.h"
#include "bu/str.h"
#include "icv.h"
#include "icv/anim.h"
#include "raytrace.h"
#if RTWIZARD_HAVE_TCL
#  include "tclcad.h"
#  define RTWIZARD_COMMAND_NAMESPACE "::brlcad::rtwizard"
#endif

#include "animation.h"
#include "render.h"
#include "settings.h"

int
rtwizard_is_animated(const struct rtwizard_settings *s)
{
    return s->cut_steps || bu_vls_strlen(s->animation_preset) || bu_vls_strlen(s->animation_tracks);
}

struct rtwizard_settings *
rtwizard_settings_create(void)
{
    struct rtwizard_settings *s;
    unsigned char white[3] = {255, 255, 255};
    unsigned char black[3] = {0, 0, 0};
    BU_GET(s, struct rtwizard_settings);
    s->magic = RTWIZARD_MAGIC;
    BU_GET(s->color, struct bu_ptbl);
    BU_GET(s->ghost, struct bu_ptbl);
    BU_GET(s->line,  struct bu_ptbl);
    bu_ptbl_init(s->color, 8, "color init");
    bu_ptbl_init(s->ghost, 8, "ghost init");
    bu_ptbl_init(s->line, 8, "line init");

    BU_GET(s->input_file, struct bu_vls);
    bu_vls_init(s->input_file);
    BU_GET(s->output_file, struct bu_vls);
    bu_vls_init(s->output_file);
    BU_GET(s->fb_dev, struct bu_vls);
    bu_vls_init(s->fb_dev);
    BU_GET(s->fb_target, struct bu_vls);
    bu_vls_init(s->fb_target);
    BU_GET(s->log_file, struct bu_vls);
    bu_vls_init(s->log_file);
    BU_GET(s->pid_file, struct bu_vls);
    bu_vls_init(s->pid_file);

    BU_GET(s->animation_preset, struct bu_vls);
    bu_vls_init(s->animation_preset);
    BU_GET(s->animation_tracks, struct bu_vls);
    bu_vls_init(s->animation_tracks);
    BU_GET(s->frame_dir, struct bu_vls);
    bu_vls_init(s->frame_dir);
    BU_GET(s->turntable_object, struct bu_vls);
    bu_vls_init(s->turntable_object);
    BU_GET(s->save_view_keyframe, struct bu_vls);
    bu_vls_init(s->save_view_keyframe);

    BU_GET(s->bkg_color, struct bu_color);
    (void)bu_color_from_rgb_chars(s->bkg_color, white);
    BU_GET(s->line_color, struct bu_color);
    (void)bu_color_from_rgb_chars(s->line_color, black);
    BU_GET(s->non_line_color, struct bu_color);
    (void)bu_color_from_rgb_chars(s->non_line_color, black);
    s->benchmark = 0;
    s->port = -1;
    s->cpus = 0;
    s->process_timeout = 0;
    s->cut_steps = 0;
    s->animation_fps = RTWIZARD_ANIMATION_FPS_DEFAULT;
    s->animation.cyclic = -1;
    s->animation.orbit_angle = s->animation.turntable_angle = 360.0;
    VSET(s->animation.orbit_axis, 0.0, 0.0, 1.0);
    VMOVE(s->animation.turntable_axis, s->animation.orbit_axis);
    VSETALL(s->animation.orbit_center, DBL_MAX);
    VSETALL(s->animation.turntable_center, DBL_MAX);
    s->animation.orbit_radius = s->animation.orbit_elevation = DBL_MAX;
    s->keyframe_time = -1.0;
    VSETALL(s->cut_direction, 0.0);
    s->cut_direction_set = 0;
    s->ao_samples = 0;
    s->ao_radius = 0.0;

    s->az = DBL_MAX;
    s->el = DBL_MAX;
    s->tw = DBL_MAX;
    s->perspective = DBL_MAX;
    s->zoom = DBL_MAX;
    VSETALL(s->center, DBL_MAX);

    s->viewsize = DBL_MAX;
    s->orientation[0] = DBL_MAX;
    s->orientation[1] = DBL_MAX;
    s->orientation[2] = DBL_MAX;
    s->orientation[3] = DBL_MAX;
    VSETALL(s->eye_pt, DBL_MAX);

    s->occlusion = 1;
    s->ghost_intensity = 6.0;
    s->width = RTWIZARD_SIZE_DEFAULT;
    s->width_set = 0;
    s->height = RTWIZARD_SIZE_DEFAULT;
    s->height_set = 0;
    s->size = RTWIZARD_SIZE_DEFAULT;
    s->size_set = 0;

    s->use_gui = 0;
    s->no_gui = 0;

    s->verbose = 0;
    return s;
}


static void
rtwizard_obj_table_clear(struct bu_ptbl *table)
{
    size_t i;
    for (i = 0; i < BU_PTBL_LEN(table); i++)
	bu_free((char *)BU_PTBL_GET(table, i), "rtwizard object name");
    bu_ptbl_reset(table);
}


void
rtwizard_settings_destroy(struct rtwizard_settings *s)
{
    rtwizard_obj_table_clear(s->color);
    rtwizard_obj_table_clear(s->ghost);
    rtwizard_obj_table_clear(s->line);
    bu_ptbl_free(s->color);
    bu_ptbl_free(s->ghost);
    bu_ptbl_free(s->line);
    BU_PUT(s->color, struct bu_ptbl);
    BU_PUT(s->ghost, struct bu_ptbl);
    BU_PUT(s->line,  struct bu_ptbl);

    BU_PUT(s->bkg_color, struct bu_color);
    BU_PUT(s->line_color, struct bu_color);
    BU_PUT(s->non_line_color, struct bu_color);

    bu_vls_free(s->fb_dev);
    BU_PUT(s->fb_dev, struct bu_vls);
    bu_vls_free(s->fb_target);
    BU_PUT(s->fb_target, struct bu_vls);
    bu_vls_free(s->input_file);
    BU_PUT(s->input_file, struct bu_vls);
    bu_vls_free(s->output_file);
    BU_PUT(s->output_file, struct bu_vls);
    bu_vls_free(s->log_file);
    BU_PUT(s->log_file, struct bu_vls);
    bu_vls_free(s->pid_file);
    BU_PUT(s->pid_file, struct bu_vls);


    bu_vls_free(s->animation_preset);
    BU_PUT(s->animation_preset, struct bu_vls);
    bu_vls_free(s->animation_tracks);
    BU_PUT(s->animation_tracks, struct bu_vls);
    bu_vls_free(s->frame_dir);
    BU_PUT(s->frame_dir, struct bu_vls);
    bu_vls_free(s->turntable_object);
    BU_PUT(s->turntable_object, struct bu_vls);
    bu_vls_free(s->save_view_keyframe);
    BU_PUT(s->save_view_keyframe, struct bu_vls);
    BU_PUT(s, struct rtwizard_settings);
}


#define RTW_TERR_MSG(_t, _name, _opt) "Error: picture type _t specified, but no _name objects listed.\nPlease specify _name objects using the _opt option\n"

int
rtwizard_info_sufficient(struct bu_vls *msg, struct rtwizard_settings *s, char type)
{
    int ret = 1;
    if (!bu_vls_strlen(s->input_file)) {
	bu_vls_printf(msg, "Error: No input Geometry Database (.g) file specified.\n");
	ret = 0;
    }
    switch (type) {
	case 'A':
	    if (BU_PTBL_LEN(s->color) == 0) {
		bu_vls_printf(msg, "%s", RTW_TERR_MSG(type, "color", "-c"));
		ret = 0;
	    }
	    break;
	case 'B':
	    if (BU_PTBL_LEN(s->line) == 0) {
		bu_vls_printf(msg, "%s", RTW_TERR_MSG(type, "line", "-l"));
		ret = 0;
	    }
	    break;
	case 'C':
	case 'D':
	    if (BU_PTBL_LEN(s->color) == 0 || BU_PTBL_LEN(s->line) == 0) {
		if (BU_PTBL_LEN(s->line) == 0) {
		    bu_vls_printf(msg, "%s", RTW_TERR_MSG(type, "line", "-l"));
		    ret = 0;
		}
		if (BU_PTBL_LEN(s->color) == 0) {
		    bu_vls_printf(msg, "%s", RTW_TERR_MSG(type, "color", "-c"));
		    ret = 0;
		}
	    }
	    break;
	case 'E':
	    if (BU_PTBL_LEN(s->color) == 0 || BU_PTBL_LEN(s->ghost) == 0) {
		if (BU_PTBL_LEN(s->ghost) == 0) {
		    bu_vls_printf(msg, "%s", RTW_TERR_MSG(type, "ghost", "-g"));
		    ret = 0;
		}
		if (BU_PTBL_LEN(s->color) == 0) {
		    bu_vls_printf(msg, "%s", RTW_TERR_MSG(type, "color", "-c"));
		    ret = 0;
		}
	    }
	    break;
	case 'F':
	    if (BU_PTBL_LEN(s->color) == 0 || BU_PTBL_LEN(s->line) == 0 || BU_PTBL_LEN(s->ghost) == 0) {
		if (BU_PTBL_LEN(s->ghost) == 0) {
		    bu_vls_printf(msg, "%s", RTW_TERR_MSG(type, "ghost", "-g"));
		    ret = 0;
		}
		if (BU_PTBL_LEN(s->color) == 0) {
		    bu_vls_printf(msg, "%s", RTW_TERR_MSG(type, "color", "-c"));
		    ret = 0;
		}
		if (BU_PTBL_LEN(s->line) == 0) {
		    bu_vls_printf(msg, "%s", RTW_TERR_MSG(type, "line", "-l"));
		    ret = 0;
		}
	    }
	    break;
	default:
	    /* If we don't have a type, make sure we've got *some* object in at
	     * least one of the object lists */
	    if (BU_PTBL_LEN(s->color) == 0 && BU_PTBL_LEN(s->line) == 0 && BU_PTBL_LEN(s->ghost) == 0) {
		bu_vls_printf(msg, "Error: please specify at least one color, line, or ghost object.\n");
		ret = 0;
	    }
	    break;
    }

    return ret;
}


/* return 0 if there's no conflict (all user or all low level or defaults
 * only), 1 otherwise */
int
rtwizard_view_opts_check(struct bu_vls *msg, struct rtwizard_settings *s)
{
    int high_level = 0;
    int low_level = 0;
    if (s->az < DBL_MAX || s->el < DBL_MAX || s->tw < DBL_MAX || s->perspective < DBL_MAX
	|| s->zoom < DBL_MAX || s->center[0] < DBL_MAX) {
	high_level = 1;
    }
    if (s->viewsize < DBL_MAX || s->orientation[0] < DBL_MAX || s->eye_pt[0] < DBL_MAX) {
	low_level = 1;
    }

    if (low_level > 0) {
	/* We've got a potential conflict.  If we have a complete low level specification,
	 * that overrides the high level options.  Otherwise, it's the other way around. */
	if (high_level > 0 && s->viewsize < DBL_MAX && s->orientation[0] < DBL_MAX && s->eye_pt[0] < DBL_MAX) {
	    if (msg) bu_vls_printf(msg, "Warning - user level view modifiers supplied, but a complete low level view specification is present - overriding the following options:");
	    if (s->az < DBL_MAX) {
		if (msg) bu_vls_printf(msg, " azimuth ");
		s->az = DBL_MAX;
	    }
	    if (s->el < DBL_MAX) {
		if (msg) bu_vls_printf(msg, " elevation ");
		s->el = DBL_MAX;
	    }
	    if (s->tw < DBL_MAX) {
		if (msg) bu_vls_printf(msg, " twist ");
		s->tw = DBL_MAX;
	    }
	    if (s->perspective < DBL_MAX) {
		if (msg) bu_vls_printf(msg, " perspective ");
		s->perspective = DBL_MAX;
	    }
	    if (s->zoom < DBL_MAX) {
		if (msg) bu_vls_printf(msg, " zoom ");
		s->zoom = DBL_MAX;
	    }
	    if (s->center[0] < DBL_MAX) {
		if (msg) bu_vls_printf(msg, " center ");
		s->center[0] = DBL_MAX;
		s->center[1] = DBL_MAX;
		s->center[2] = DBL_MAX;
	    }
	    return 1;
	} else {
	    if (!(s->viewsize < DBL_MAX && s->orientation[0] < DBL_MAX && s->eye_pt[0] < DBL_MAX)) {
		if (msg) bu_vls_printf(msg, "Warning - low level view modifiers supplied, but a complete low level specification (viewsize, orientation, and eye_pt) was not present.  The following options will have no effect:");
		if (s->viewsize < DBL_MAX) {
		    if (msg) bu_vls_printf(msg, " viewsize ");
		    s->viewsize = DBL_MAX;
		}
		if (s->orientation[0] < DBL_MAX) {
		    if (msg) bu_vls_printf(msg, " orientation ");
		    s->orientation[0] = DBL_MAX;
		    s->orientation[1] = DBL_MAX;
		    s->orientation[2] = DBL_MAX;
		    s->orientation[3] = DBL_MAX;
		}
		if (s->eye_pt[0] < DBL_MAX) {
		    if (msg) bu_vls_printf(msg, " eye_pt ");
		    s->eye_pt[0] = DBL_MAX;
		    s->eye_pt[1] = DBL_MAX;
		    s->eye_pt[2] = DBL_MAX;
		}
		return 1;
	    }
	}
    }

    return 0;
}


struct rtwizard_frame_range {
    int first;
    int last;
};


struct rtwizard_args {
    int help;
    int help_dev;
    struct bu_vls input_file;
    struct bu_vls output_file;
    size_t size;
    size_t width;
    size_t height;
    char type;
    struct bu_ptbl *color;
    struct bu_ptbl *line;
    struct bu_ptbl *ghost;
    fastf_t azimuth;
    fastf_t elevation;
    fastf_t twist;
    fastf_t zoom;
    vect_t center;
    vect_t eye_pt;
    fastf_t viewsize;
    quat_t orientation;
    fastf_t perspective;
    struct bu_color background_color;
    struct bu_color line_color;
    struct bu_color non_line_color;
    fastf_t ghost_intensity;
    int occlusion;
    int use_gui;
    int no_gui;
    struct bu_vls fb_device;
    int port;
    int benchmark;
    int cpus;
    struct bu_vls pid_file;
    struct bu_vls log_file;
    int verbose;
    int cut_steps;
    vect_t cut_direction;
    int animation_fps;
    struct bu_vls render_spec;
    struct bu_vls animation_preset;
    struct bu_vls animation_spec;
    fastf_t animation_duration;
    int animation_frames;
    int animation_plays;
    int animation_cyclic;
    struct bu_vls turntable_object;
    struct bu_vls frame_dir;
    int resume;
    struct bu_vls save_view_keyframe;
    fastf_t keyframe_time;
    int replace_keyframe;
    struct rtwizard_frame_range frame_range;
    int preview_worker;
    int ao_samples;
    fastf_t ao_radius;
    int process_timeout;
};


static int
rtwizard_size_from_str(struct bu_vls *msg, const char *arg, void *storage)
{
    size_t value;

    if (!bu_arg_size_t_from_str(msg, &value, arg, 0) || value < 1 || value > INT_MAX) {
	if (msg)
	    bu_vls_sprintf(msg, "invalid image dimension: %s\n", arg ? arg : "");
	return -1;
    }
    if (storage)
	*(size_t *)storage = value;
    return 0;
}


static int
rtwizard_frame_range_from_str(struct bu_vls *msg, const char *arg, void *storage)
{
    struct rtwizard_frame_range *range = (struct rtwizard_frame_range *)storage;
    char *separator;
    char *end;
    long first;
    long last;

    if (!arg)
	goto invalid;

    errno = 0;
    first = strtol(arg, &separator, 10);
    if (errno || separator == arg || *separator != ':' || first < 1 || first > INT_MAX)
	goto invalid;

    last = strtol(separator + 1, &end, 10);
    if (errno || end == separator + 1 || *end || last < first || last > INT_MAX)
	goto invalid;

    if (range) {
	range->first = (int)first;
	range->last = (int)last;
    }
    return 0;

invalid:
    if (msg)
	bu_vls_printf(msg, "frame range must be FIRST:LAST with 1 <= FIRST <= LAST");
    return -1;
}


static int
rtwizard_objects_from_str(struct bu_vls *msg, const char *arg, void *storage)
{
    size_t i = 0;
    char *objs = NULL;
    size_t acnum = 0;
    char **avnum;
    struct bu_ptbl *table = storage ? *(struct bu_ptbl **)storage : NULL;

    if (!arg || !arg[0]) {
	if (msg)
	    bu_vls_printf(msg, "expected an object name or object list\n");
	return -1;
    }

    objs = bu_strdup(arg);

    while (objs[i]) {
	/* If we have a separator or a quote, replace with a space */
	if (objs[i] == ',' || objs[i] == ';' || objs[i] == '\'' || objs[i] == '\"') {
	    if (i == 0 || objs[i-1] != '\\')
		objs[i] = ' ';
	}
	i++;
    }

    avnum = (char **)bu_calloc(strlen(objs) + 1, sizeof(char *), "breakout array");
    acnum = bu_argv_from_string(avnum, strlen(objs), objs);

    /* TODO - use quote/unquote routines to scrub names... */

    for (i = 0; i < acnum; i++) {
	if (table)
	    bu_ptbl_ins(table, (long *)bu_strdup(avnum[i]));
    }
    bu_free(objs, "string dup");
    bu_free(avnum, "array memory");

    if (!acnum && msg)
	bu_vls_printf(msg, "expected at least one object name\n");
    return acnum > 0 ? 0 : -1;
}


static int
rtwizard_type_from_str(struct bu_vls *msg, const char *arg, void *storage)
{
    if (!arg || strlen(arg) != 1) {
	if (msg)
	    bu_vls_printf(msg, "invalid RtWizard picture type: %s\n", arg ? arg : "");
	return -1;
    }

    if (arg[0] < 'A' || arg[0] > 'F') {
	if (msg)
	    bu_vls_printf(msg, "invalid RtWizard picture type: %c\n", arg[0]);
	return -1;
    }

    if (storage)
	*(char *)storage = arg[0];
    return 0;
}


static int
rtwizard_quaternion_packed(struct bu_vls *msg, const char *arg, fastf_t *quaternion)
{
    char *copy;
    char *values[6] = {NULL, NULL, NULL, NULL, NULL, NULL};
    fastf_t parsed[4];
    size_t count;
    size_t i;

    if (!arg || !arg[0])
	return 0;

    copy = bu_strdup(arg);
    for (i = 0; copy[i]; i++) {
	if (copy[i] == ',' || copy[i] == '/')
	    copy[i] = ' ';
    }
    count = bu_argv_from_string(values, 5, copy);
    if (count != 4) {
	bu_free(copy, "quaternion parse buffer");
	return 0;
    }

    for (i = 0; i < 4; i++) {
	if (!bu_arg_number_from_str(msg, &parsed[i], values[i])) {
	    bu_free(copy, "quaternion parse buffer");
	    return 0;
	}
    }
    if (quaternion)
	HMOVE(quaternion, parsed);
    bu_free(copy, "quaternion parse buffer");
    return 1;
}


static size_t
rtwizard_quaternion_count(size_t available, const char **argv)
{
    if (!available || !argv || !argv[0])
	return 0;
    if (rtwizard_quaternion_packed(NULL, argv[0], NULL))
	return 1;
    return available < 4 ? available : 4;
}


static int
rtwizard_quaternion_consume(struct bu_vls *msg, size_t argc, const char **argv, void *storage)
{
    fastf_t parsed[4];
    fastf_t *quaternion = storage ? (fastf_t *)storage : parsed;
    size_t i;

    if (argc == 1 && rtwizard_quaternion_packed(msg, argv[0], quaternion))
	return 0;
    if (argc != 4) {
	if (msg)
	    bu_vls_printf(msg, "expected a quaternion as qx/qy/qz/qw or four numbers\n");
	return -1;
    }
    for (i = 0; i < 4; i++) {
	if (!bu_arg_number_from_str(msg, &quaternion[i], argv[i]))
	    return -1;
    }
    return 0;
}


static const struct bu_arg_variant rtwizard_quaternion_variants[] = {
    BU_ARG_VARIANT("packed", "qx/qy/qz/qw", 1, "Packed quaternion"),
    BU_ARG_VARIANT("components", "qx qy qz qw", 4, "Four quaternion components"),
    BU_ARG_VARIANT_NULL
};

static const struct bu_arg_shape rtwizard_quaternion_shape = BU_ARG_SHAPE(
    BU_ARG_SHAPE_CUSTOM, 1, 4, "a quaternion", rtwizard_quaternion_count,
    rtwizard_quaternion_variants);


static const struct bu_arg_option rtwizard_options[] = {
    BU_ARG_FLAG("h", "help", struct rtwizard_args, help,
	"Print options help and exit"),
    BU_ARG_ALIAS("?", NULL, "help", 1),
    BU_ARG_FLAG(NULL, "help-dev", struct rtwizard_args, help_dev,
	"Print development and programmatic options"),
    BU_ARG_VALUE("i", "input-file", struct rtwizard_args, input_file,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "filename", "Input .g database file"),
    BU_ARG_VALUE("o", "output-file", struct rtwizard_args, output_file,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "filename", "Image output file name"),
    BU_ARG_CUSTOM("s", "size", struct rtwizard_args, size,
	rtwizard_size_from_str, "pixels", "Output width and height for a square image"),
    BU_ARG_CUSTOM("w", "width", struct rtwizard_args, width,
	rtwizard_size_from_str, "pixels", "Output image width (overrides --size)"),
    BU_ARG_CUSTOM("n", "height", struct rtwizard_args, height,
	rtwizard_size_from_str, "pixels", "Output image height (overrides --size)"),
    BU_ARG_CUSTOM("t", "type", struct rtwizard_args, type,
	rtwizard_type_from_str, "A|B|C|D|E|F", "Specify RtWizard picture type"),
    BU_ARG_CUSTOM("c", "color-objects", struct rtwizard_args, color,
	rtwizard_objects_from_str, "object-list", "List of color objects"),
    BU_ARG_CUSTOM("l", "line-objects", struct rtwizard_args, line,
	rtwizard_objects_from_str, "object-list", "List of line objects"),
    BU_ARG_CUSTOM("g", "ghost-objects", struct rtwizard_args, ghost,
	rtwizard_objects_from_str, "object-list", "List of ghost objects"),
    BU_ARG_VALUE("a", "azimuth", struct rtwizard_args, azimuth,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "degrees", "Set azimuth"),
    BU_ARG_VALUE("e", "elevation", struct rtwizard_args, elevation,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "degrees", "Set elevation"),
    BU_ARG_VALUE(NULL, "twist", struct rtwizard_args, twist,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "degrees", "Set twist"),
    BU_ARG_VALUE("z", "zoom", struct rtwizard_args, zoom,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "factor", "Set zoom"),
    BU_ARG_VECTOR3(NULL, "center", struct rtwizard_args, center, "x/y/z",
	"Set view center"),
    BU_ARG_VECTOR3(NULL, "eye_pt", struct rtwizard_args, eye_pt, "x/y/z",
	"Set eye point"),
    BU_ARG_VALUE(NULL, "viewsize", struct rtwizard_args, viewsize,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "size", "Set view size"),
    BU_ARG_OPTION_SHAPED(NULL, "orientation", "orientation",
	struct rtwizard_args, orientation, BU_ARG_VALUE_VECTOR, "quaternion",
	"Set view orientation", BU_ARG_REQUIRED, &rtwizard_quaternion_shape,
	rtwizard_quaternion_consume),
    BU_ARG_VALUE("P", "perspective", struct rtwizard_args, perspective,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "degrees", "Set perspective"),
    BU_ARG_COLOR_COMPAT("C", "background-color", struct rtwizard_args,
	background_color, "color", "Background image color"),
    BU_ARG_COLOR_COMPAT(NULL, "line-color", struct rtwizard_args, line_color,
	"color", "Color used for line rendering"),
    BU_ARG_COLOR_COMPAT(NULL, "non-line-color", struct rtwizard_args,
	non_line_color, "color", "Color used for non-line rendering"),
    BU_ARG_VALUE("G", "ghost-intensity", struct rtwizard_args, ghost_intensity,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "value", "Intensity of ghost objects"),
    BU_ARG_VALUE("O", "occlusion", struct rtwizard_args, occlusion,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "mode", "Occlusion mode (1 to 3)"),
    BU_ARG_FLAG(NULL, "gui", struct rtwizard_args, use_gui, "Force use of GUI"),
    BU_ARG_FLAG(NULL, "no-gui", struct rtwizard_args, no_gui,
	"Do not use the GUI"),
    BU_ARG_VALUE("d", "fbserv-device", struct rtwizard_args, fb_device,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "device", "Framebuffer device"),
    BU_ARG_INTEGER_RANGE("p", "fbserv-port", struct rtwizard_args, port,
	1, 0, 1, 65535, "port", "Framebuffer port"),
    BU_ARG_FLAG(NULL, "benchmark", struct rtwizard_args, benchmark,
	"Benchmark mode (no randomness)"),
    BU_ARG_VALUE(NULL, "cpu-count", struct rtwizard_args, cpus,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "count", "Number of CPUs to use"),
    BU_ARG_VALUE(NULL, "pid-file", struct rtwizard_args, pid_file,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "filename", "PID tracking file"),
    BU_ARG_VALUE(NULL, "log-file", struct rtwizard_args, log_file,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "filename", "Debug log file"),
    BU_ARG_VALUE("v", "verbose", struct rtwizard_args, verbose,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "level", "Verbosity"),
    BU_ARG_VALUE(NULL, "cut-steps", struct rtwizard_args, cut_steps,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "count", "Cutting-plane animation frame count"),
    BU_ARG_VECTOR3(NULL, "cut-direction", struct rtwizard_args, cut_direction,
	"x/y/z", "Direction in which the cutting plane advances"),
    BU_ARG_VALUE(NULL, "animation-fps", struct rtwizard_args, animation_fps,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "fps", "Animation frames per second"),
    BU_ARG_VALUE(NULL, "render-spec", struct rtwizard_args, render_spec,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "file.json", "Load a versioned JSON render specification"),
    BU_ARG_VALUE("A", "animate", struct rtwizard_args, animation_preset,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "cut|orbit|turntable", "Select an animation preset"),
    BU_ARG_VALUE(NULL, "animation-spec", struct rtwizard_args, animation_spec,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "file.json", "Overlay an animation-only JSON specification"),
    BU_ARG_VALUE(NULL, "animation-duration", struct rtwizard_args, animation_duration,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "seconds", "Animation duration in seconds"),
    BU_ARG_VALUE(NULL, "animation-frames", struct rtwizard_args, animation_frames,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "count", "Exact animation frame count"),
    BU_ARG_VALUE(NULL, "animation-plays", struct rtwizard_args, animation_plays,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "count", "Number of APNG plays (default 0, indefinite)"),
    BU_ARG_VALUE(NULL, "animation-cyclic", struct rtwizard_args, animation_cyclic,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "0|1", "Exclude the duplicate animation endpoint"),
    BU_ARG_VALUE(NULL, "turntable-object", struct rtwizard_args, turntable_object,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "path", "Rotate only this object or database path"),
    BU_ARG_VALUE(NULL, "frame-dir", struct rtwizard_args, frame_dir,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "directory", "Keep numbered PNG frames in this directory"),
    BU_ARG_FLAG(NULL, "resume", struct rtwizard_args, resume,
	"Reuse matching PNG frames from the frame directory"),
    BU_ARG_VALUE(NULL, "save-view-keyframe", struct rtwizard_args, save_view_keyframe,
	BU_ARG_VALUE_VLS, BU_ARG_REQUIRED, "file.json", "Create or append a camera keyframe"),
    BU_ARG_VALUE(NULL, "time", struct rtwizard_args, keyframe_time,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "seconds", "Time of the captured camera keyframe"),
    BU_ARG_FLAG(NULL, "replace-keyframe", struct rtwizard_args, replace_keyframe,
	"Replace a keyframe at the requested time"),
    BU_ARG_CUSTOM(NULL, "frame-range", struct rtwizard_args, frame_range,
	rtwizard_frame_range_from_str, "FIRST:LAST",
	"Render only these numbered PNG frames (inclusive, starting at 1)"),
    BU_ARG_FLAG(NULL, "preview-worker", struct rtwizard_args, preview_worker,
	"Render private animation preview frames"),
    BU_ARG_VALUE(NULL, "ao-samples", struct rtwizard_args, ao_samples,
	BU_ARG_VALUE_INTEGER, BU_ARG_REQUIRED, "count", "Ambient occlusion samples per ray"),
    BU_ARG_VALUE(NULL, "ao-radius", struct rtwizard_args, ao_radius,
	BU_ARG_VALUE_NUMBER, BU_ARG_REQUIRED, "radius", "Ambient occlusion maximum radius"),
    BU_ARG_INTEGER_RANGE(NULL, "process-timeout", struct rtwizard_args, process_timeout,
	1, 0, 1, INT_MAX, "seconds", "Maximum runtime for each render subprocess (0 disables)"),
    BU_ARG_OPTION_NULL
};

static const struct bu_arg_operand rtwizard_operands[] = {
    BU_ARG_OPERAND("input-or-object", BU_ARG_VALUE_RAW, 0, BU_ARG_COUNT_UNLIMITED,
	"Input database, output image, or color object", NULL),
    BU_ARG_OPERAND_NULL
};

static const struct bu_arg_schema rtwizard_schema = BU_ARG_SCHEMA(
    "rtwizard", "Generate raytraced model visualizations", rtwizard_options,
    rtwizard_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL));


void print_rtwizard_state(struct rtwizard_settings *s) {
    size_t i = 0;
    struct bu_vls slog = BU_VLS_INIT_ZERO;

    bu_vls_printf(&slog, "use_gui: %d\n", s->use_gui);
    bu_vls_printf(&slog, "no_gui: %d\n", s->no_gui);
    bu_vls_printf(&slog, "verbose: %d\n", s->verbose);


    bu_vls_printf(&slog, "color objs:");
    for (i = 0; i < BU_PTBL_LEN(s->color); i++) {
	bu_vls_printf(&slog, " %s", (const char *)BU_PTBL_GET(s->color, i));
    }
    bu_vls_printf(&slog, "\nghost objs:");
    for (i = 0; i < BU_PTBL_LEN(s->ghost); i++) {
	bu_vls_printf(&slog, " %s", (const char *)BU_PTBL_GET(s->ghost, i));
    }
    bu_vls_printf(&slog, "\nline objs:");
    for (i = 0; i < BU_PTBL_LEN(s->line); i++) {
	bu_vls_printf(&slog, " %s", (const char *)BU_PTBL_GET(s->line, i));
    }
    bu_vls_printf(&slog, "\n\n");

    bu_vls_printf(&slog, "input_file: %s\n", bu_vls_addr(s->input_file));
    bu_vls_printf(&slog, "output_file: %s\n", bu_vls_addr(s->output_file));
    bu_vls_printf(&slog, "fb_dev: %s\n", bu_vls_addr(s->fb_dev));
    bu_vls_printf(&slog, "port: %d\n", s->port);
    bu_vls_printf(&slog, "log_file: %s\n", bu_vls_addr(s->log_file));
    bu_vls_printf(&slog, "pid_file: %s\n", bu_vls_addr(s->pid_file));

    bu_vls_printf(&slog, "width(%d): %zu\n", s->width_set, s->width);
    bu_vls_printf(&slog, "height(%d): %zu\n", s->height_set, s->height);
    bu_vls_printf(&slog, "size(%d): %zu\n", s->size_set, s->size);
    bu_vls_printf(&slog, "bkg_color: %d, %d, %d\n", (int)s->bkg_color->buc_rgb[0], (int)s->bkg_color->buc_rgb[1], (int)s->bkg_color->buc_rgb[2]);
    bu_vls_printf(&slog, "line_color: %d, %d, %d\n", (int)s->line_color->buc_rgb[0], (int)s->line_color->buc_rgb[1], (int)s->line_color->buc_rgb[2]);
    bu_vls_printf(&slog, "non_line_color: %d, %d, %d\n", (int)s->non_line_color->buc_rgb[0], (int)s->non_line_color->buc_rgb[1], (int)s->non_line_color->buc_rgb[2]);

    bu_vls_printf(&slog, "\nghost intensity: %f\n", s->ghost_intensity);
    bu_vls_printf(&slog, "occlusion: %d\n", s->occlusion);
    bu_vls_printf(&slog, "benchmark: %d\n", s->benchmark);
    bu_vls_printf(&slog, "cpus: %d\n", s->cpus);
    bu_vls_printf(&slog, "process timeout: %d\n", s->process_timeout);
    bu_vls_printf(&slog, "cut steps: %d\n", s->cut_steps);
    bu_vls_printf(&slog, "animation fps: %d\n", s->animation_fps);
    bu_vls_printf(&slog, "cut direction: %f, %f, %f\n", V3ARGS(s->cut_direction));
    bu_vls_printf(&slog, "ao samples: %d\n", s->ao_samples);
    bu_vls_printf(&slog, "ao radius: %f\n", s->ao_radius);

    bu_vls_printf(&slog, "\nviewsize: %f\n", s->viewsize);
    bu_vls_printf(&slog, "quat: %f, %f, %f, %f\n", s->orientation[0], s->orientation[1], s->orientation[2], s->orientation[3]);
    bu_vls_printf(&slog, "eye_pt: %f, %f, %f\n", s->eye_pt[0], s->eye_pt[1], s->eye_pt[2]);

    bu_vls_printf(&slog, "\naz, el, tw: %f, %f, %f\n", s->az, s->el, s->tw);
    bu_vls_printf(&slog, "perspective: %f\n", s->perspective);
    bu_vls_printf(&slog, "zoom: %f\n", s->zoom);
    bu_vls_printf(&slog, "center: %f, %f, %f\n", s->center[0], s->center[1], s->center[2]);

    bu_log("%s", bu_vls_addr(&slog));
    bu_vls_free(&slog);
}


static icv_anim_format_t rtwizard_anim_format(const char *path);


int rtwizard_imgformat_supported(int fmt) {
    if (fmt == BU_MIME_IMAGE_DPIX)
	return 1;
    if (fmt == BU_MIME_IMAGE_PIX)
	return 1;
    if (fmt == BU_MIME_IMAGE_PNG)
	return 1;
    if (fmt == BU_MIME_IMAGE_PPM)
	return 1;
    if (fmt == BU_MIME_IMAGE_BW)
	return 1;
    return 0;
}


static int
rtwizard_anim_path_supported(const char *path)
{
    return (rtwizard_anim_format(path) != ICV_ANIM_UNKNOWN);
}


static int
rtwizard_anim_only_path(const char *path)
{
    const char *ext = strrchr(path, '.');
    return (ext && (BU_STR_EQUIV(ext, ".apng") || BU_STR_EQUIV(ext, ".avi") ||
	BU_STR_EQUIV(ext, ".mjpg") || BU_STR_EQUIV(ext, ".gif")));
}


#if RTWIZARD_HAVE_TCL && defined(_WIN32) && !defined(__CYGWIN__)
static void
rtwizard_disable_std_handle_inheritance(void)
{
    void *h = NULL;

    h = GetStdHandle(RTWIZARD_STD_INPUT_HANDLE);
    if (h)
	(void)SetHandleInformation(h, RTWIZARD_HANDLE_FLAG_INHERIT, 0);

    h = GetStdHandle(RTWIZARD_STD_OUTPUT_HANDLE);
    if (h)
	(void)SetHandleInformation(h, RTWIZARD_HANDLE_FLAG_INHERIT, 0);

    h = GetStdHandle(RTWIZARD_STD_ERROR_HANDLE);
    if (h)
	(void)SetHandleInformation(h, RTWIZARD_HANDLE_FLAG_INHERIT, 0);
}
#endif


#if RTWIZARD_HAVE_TCL
static void
rtwizard_set_state(Tcl_Interp *interp, const char *key, const char *value)
{
    (void)Tcl_SetVar2(interp, "::RtWizard::wizard_state", key, value, TCL_GLOBAL_ONLY);
}


static void
rtwizard_set_state_ptbl(Tcl_Interp *interp, const char *key, struct bu_ptbl *ptbl)
{
    size_t i = 0;
    Tcl_Obj *obj = Tcl_NewListObj(0, NULL);

    Tcl_IncrRefCount(obj);
    for (i = 0; i < BU_PTBL_LEN(ptbl); i++) {
	const char *item = (const char *)BU_PTBL_GET(ptbl, i);
	(void)Tcl_ListObjAppendElement(interp, obj, Tcl_NewStringObj(item, -1));
    }
    (void)Tcl_SetVar2Ex(interp, "::RtWizard::wizard_state", key, obj, TCL_GLOBAL_ONLY);
    Tcl_DecrRefCount(obj);
}
#endif


static icv_anim_format_t
rtwizard_anim_format(const char *path)
{
    const char *ext = strrchr(path, '.');

    if (!ext)
	return ICV_ANIM_UNKNOWN;
    if (BU_STR_EQUIV(ext, ".apng") || BU_STR_EQUIV(ext, ".png"))
	return ICV_ANIM_APNG;
    if (BU_STR_EQUIV(ext, ".avi") || BU_STR_EQUIV(ext, ".mjpg"))
	return ICV_ANIM_MJPG;
    if (BU_STR_EQUIV(ext, ".gif"))
	return ICV_ANIM_GIF;

    return ICV_ANIM_UNKNOWN;
}


#if RTWIZARD_HAVE_TCL
static int
rtwizard_dict_get(Tcl_Interp *interp, Tcl_Obj *dict, const char *key, int required, Tcl_Obj **value)
{
    Tcl_Obj *key_obj = Tcl_NewStringObj(key, -1);
    int status;

    Tcl_IncrRefCount(key_obj);
    status = Tcl_DictObjGet(interp, dict, key_obj, value);
    Tcl_DecrRefCount(key_obj);
    if (status != TCL_OK)
	return status;
    if (required && !*value) {
	Tcl_SetObjResult(interp, Tcl_ObjPrintf("missing render setting %s", key));
	return TCL_ERROR;
    }
    return TCL_OK;
}


static int
rtwizard_dict_vls(Tcl_Interp *interp, Tcl_Obj *dict, const char *key, int required, struct bu_vls *value)
{
    Tcl_Obj *obj = NULL;

    if (rtwizard_dict_get(interp, dict, key, required, &obj) != TCL_OK)
	return TCL_ERROR;
    if (obj)
	bu_vls_strcpy(value, Tcl_GetString(obj));
    return TCL_OK;
}


static int
rtwizard_dict_int(Tcl_Interp *interp, Tcl_Obj *dict, const char *key, int required, int *value)
{
    Tcl_Obj *obj = NULL;

    if (rtwizard_dict_get(interp, dict, key, required, &obj) != TCL_OK)
	return TCL_ERROR;
    if (obj && Tcl_GetIntFromObj(interp, obj, value) != TCL_OK)
	return TCL_ERROR;
    return TCL_OK;
}


static int
rtwizard_dict_double(Tcl_Interp *interp, Tcl_Obj *dict, const char *key, int required, double *value)
{
    Tcl_Obj *obj = NULL;

    if (rtwizard_dict_get(interp, dict, key, required, &obj) != TCL_OK)
	return TCL_ERROR;
    if (obj && Tcl_GetDoubleFromObj(interp, obj, value) != TCL_OK)
	return TCL_ERROR;
    return TCL_OK;
}


static int
rtwizard_dict_color(Tcl_Interp *interp, Tcl_Obj *dict, const char *key, struct bu_color *color)
{
    Tcl_Obj *obj = NULL;
    Tcl_Obj **items = NULL;
    unsigned char rgb[3];
    int count = 0;
    int i;

    if (rtwizard_dict_get(interp, dict, key, 0, &obj) != TCL_OK)
	return TCL_ERROR;
    if (!obj)
	return TCL_OK;
    if (Tcl_ListObjGetElements(interp, obj, &count, &items) != TCL_OK)
	return TCL_ERROR;
    if (count != 3) {
	Tcl_SetObjResult(interp, Tcl_ObjPrintf("render setting %s must be an RGB triplet", key));
	return TCL_ERROR;
    }
    for (i = 0; i < 3; i++) {
	int component;
	if (Tcl_GetIntFromObj(interp, items[i], &component) != TCL_OK)
	    return TCL_ERROR;
	if (component < 0 || component > 255) {
	    Tcl_SetObjResult(interp, Tcl_ObjPrintf("render setting %s has an RGB component outside 0..255", key));
	    return TCL_ERROR;
	}
	rgb[i] = (unsigned char)component;
    }
    (void)bu_color_from_rgb_chars(color, rgb);
    return TCL_OK;
}


static int
rtwizard_dict_objects(Tcl_Interp *interp, Tcl_Obj *dict, const char *key, struct bu_ptbl *objects)
{
    Tcl_Obj *obj = NULL;
    Tcl_Obj **items = NULL;
    int count = 0;
    int i;

    if (rtwizard_dict_get(interp, dict, key, 0, &obj) != TCL_OK)
	return TCL_ERROR;
    if (!obj)
	return TCL_OK;
    if (Tcl_ListObjGetElements(interp, obj, &count, &items) != TCL_OK)
	return TCL_ERROR;
    for (i = 0; i < count; i++) {
	const char *name = Tcl_GetString(items[i]);
	if (name[0])
	    bu_ptbl_ins(objects, (long *)bu_strdup(name));
    }
    return TCL_OK;
}


struct rtwizard_gui {
    const struct rtwizard_settings *initial;
    struct rtwizard_preview *session;
};


static void
rtwizard_tcl_progress(void *data, int completed, int total)
{
    Tcl_Interp *interp = (Tcl_Interp *)data;
    Tcl_Obj *command[3];
    int i;

    command[0] = Tcl_NewStringObj("::RtWizard::renderProgress", -1);
    command[1] = Tcl_NewIntObj(completed);
    command[2] = Tcl_NewIntObj(total);
    for (i = 0; i < 3; i++)
	Tcl_IncrRefCount(command[i]);
    if (Tcl_EvalObjv(interp, 3, command, TCL_EVAL_GLOBAL) != TCL_OK)
	bu_log("RtWizard progress update failed: %s\n", Tcl_GetStringResult(interp));
    Tcl_ResetResult(interp);
    for (i = 0; i < 3; i++)
	Tcl_DecrRefCount(command[i]);
}


static int
rtwizard_render_cmd(ClientData client_data, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[])
{
    static const char *const background_modes[] = {"preview", "render", NULL};
    enum {BACKGROUND_PREVIEW, BACKGROUND_RENDER};
    struct rtwizard_gui *gui = (struct rtwizard_gui *)client_data;
    struct rtwizard_settings *s = NULL;
    Tcl_Obj *obj = NULL;
    const char *type_string;
    char type;
    char *render_error = NULL;
    int width;
    int height;
    int background = -1;
    int status = TCL_ERROR;

    if (objc != 3 && objc != 4) {
	Tcl_WrongNumArgs(interp, 1, objv, "type render_settings ?preview|render?");
	return TCL_ERROR;
    }

    if (objc == 4 && Tcl_GetIndexFromObj(interp, objv[3], background_modes,
	    "background mode", TCL_EXACT, &background) != TCL_OK)
	return TCL_ERROR;
    type_string = Tcl_GetString(objv[1]);
    if (strlen(type_string) != 1 || type_string[0] < 'A' || type_string[0] > 'F') {
	Tcl_SetObjResult(interp, Tcl_NewStringObj("render type must be A, B, C, D, E, or F", -1));
	return TCL_ERROR;
    }
    type = type_string[0];
    s = rtwizard_settings_create();
    s->use_gui = 1;
    s->animation.resume = gui->initial->animation.resume;
    s->animation.first_frame = gui->initial->animation.first_frame;
    s->animation.last_frame = gui->initial->animation.last_frame;

    if (rtwizard_dict_vls(interp, objv[2], "_dbfile", 1, s->input_file) != TCL_OK ||
	rtwizard_dict_vls(interp, objv[2], "_output_file", 0, s->output_file) != TCL_OK ||
	rtwizard_dict_vls(interp, objv[2], "_port", 0, s->fb_target) != TCL_OK ||
	rtwizard_dict_vls(interp, objv[2], "_log_file", 0, s->log_file) != TCL_OK ||
	rtwizard_dict_vls(interp, objv[2], "_pid_filename", 0, s->pid_file) != TCL_OK ||
	rtwizard_dict_int(interp, objv[2], "_w", 1, &width) != TCL_OK ||
	rtwizard_dict_int(interp, objv[2], "_n", 1, &height) != TCL_OK ||
	rtwizard_dict_double(interp, objv[2], "_viewsize", 1, &s->viewsize) != TCL_OK ||
	rtwizard_dict_double(interp, objv[2], "_perspective", 1, &s->perspective) != TCL_OK ||
	rtwizard_dict_double(interp, objv[2], "_gamma", 0, &s->ghost_intensity) != TCL_OK ||
	rtwizard_dict_int(interp, objv[2], "_occmode", 0, &s->occlusion) != TCL_OK ||
	rtwizard_dict_int(interp, objv[2], "_ao_samples", 0, &s->ao_samples) != TCL_OK ||
	rtwizard_dict_double(interp, objv[2], "_ao_radius", 0, &s->ao_radius) != TCL_OK ||
	rtwizard_dict_int(interp, objv[2], "_cpu_count", 0, &s->cpus) != TCL_OK ||
	rtwizard_dict_int(interp, objv[2], "_process_timeout", 0, &s->process_timeout) != TCL_OK ||
	rtwizard_dict_color(interp, objv[2], "_bgcolor", s->bkg_color) != TCL_OK ||
	rtwizard_dict_color(interp, objv[2], "_ecolor", s->line_color) != TCL_OK ||
	rtwizard_dict_color(interp, objv[2], "_necolor", s->non_line_color) != TCL_OK ||
	rtwizard_dict_objects(interp, objv[2], "_color_objects", s->color) != TCL_OK ||
	rtwizard_dict_objects(interp, objv[2], "_ghost_objects", s->ghost) != TCL_OK ||
	rtwizard_dict_objects(interp, objv[2], "_edge_objects", s->line) != TCL_OK)
	goto cleanup;

    if (rtwizard_dict_get(interp, objv[2], "_animation_json", 0, &obj) != TCL_OK ||
	rtwizard_dict_vls(interp, objv[2], "_frame_dir", 0, s->frame_dir) != TCL_OK)
	goto cleanup;
    if (obj && rtwizard_animation_json_apply(Tcl_GetString(obj), s, &render_error) != BRLCAD_OK) {
	Tcl_SetObjResult(interp, Tcl_NewStringObj(render_error, -1));
	goto cleanup;
    }

    if (width <= 0 || height <= 0) {
	Tcl_SetObjResult(interp, Tcl_NewStringObj("render width and height must be positive", -1));
	goto cleanup;
    }
    s->width = (size_t)width;
    s->height = (size_t)height;
    s->width_set = 1;
    s->height_set = 1;

    if (rtwizard_dict_get(interp, objv[2], "_orientation", 1, &obj) != TCL_OK ||
	bn_decode_quat(s->orientation, Tcl_GetString(obj)) != 4) {
	Tcl_SetObjResult(interp, Tcl_NewStringObj("render orientation must be a quaternion", -1));
	goto cleanup;
    }
    if (rtwizard_dict_get(interp, objv[2], "_eye_pt", 1, &obj) != TCL_OK ||
	bn_decode_vect(s->eye_pt, Tcl_GetString(obj)) != 3) {
	Tcl_SetObjResult(interp, Tcl_NewStringObj("render eye point must be an XYZ vector", -1));
	goto cleanup;
    }
    if (rtwizard_dict_get(interp, objv[2], "_benchmark_mode", 0, &obj) != TCL_OK)
	goto cleanup;
    s->benchmark = obj && Tcl_GetCharLength(obj) > 0;

    if (background >= 0) {
	if (gui->session) {
	    Tcl_SetObjResult(interp, Tcl_NewStringObj("Close the current render window first.", -1));
	    goto cleanup;
	}
	gui->session = rtwizard_preview_start(s, type,
	    background == BACKGROUND_RENDER, &render_error);
	if (gui->session) {
	    Tcl_SetObjResult(interp, Tcl_NewStringObj(rtwizard_preview_directory(gui->session), -1));
	    status = TCL_OK;
	    goto cleanup;
	}
    } else {
	const struct rtwizard_render_callbacks callbacks = {
	    NULL, rtwizard_tcl_progress, NULL, NULL
	};
	if (rtwizard_render(s, type, &callbacks, interp, &render_error) == BRLCAD_OK) {
	    status = TCL_OK;
	    goto cleanup;
	}
    }
    Tcl_SetObjResult(interp, Tcl_NewStringObj(render_error ? render_error : "render failed", -1));

cleanup:
    bu_free(render_error, "rtwizard render error");
    rtwizard_settings_destroy(s);
    return status;
}


static int
rtwizard_session_cmd(ClientData client_data, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[])
{
    static const char *const actions[] = {"poll", "cancel", "save", "save_cancel", "save_poll", "release", NULL};
    enum {SESSION_POLL, SESSION_CANCEL, SESSION_SAVE, SESSION_SAVE_CANCEL, SESSION_SAVE_POLL, SESSION_RELEASE};
    struct rtwizard_gui *gui = (struct rtwizard_gui *)client_data;
    char *error = NULL;
    int action;
    int result = BRLCAD_OK;
    if (objc < 2 || objc > 3) {
	Tcl_WrongNumArgs(interp, 1, objv, "poll|cancel|save filename|save_cancel|save_poll|release");
	return TCL_ERROR;
    }
    if (Tcl_GetIndexFromObj(interp, objv[1], actions, "action", TCL_EXACT, &action) != TCL_OK)
	return TCL_ERROR;
    if (!gui->session) {
	Tcl_SetObjResult(interp, Tcl_NewStringObj("No render session is open.", -1));
	return TCL_ERROR;
    }
    if ((action == SESSION_SAVE && objc != 3) || (action != SESSION_SAVE && objc != 2)) {
	Tcl_WrongNumArgs(interp, 1, objv, "poll|cancel|save filename|save_cancel|save_poll|release");
	return TCL_ERROR;
    }
    if (action == SESSION_POLL) {
	int running, ready, total;
	result = rtwizard_preview_poll(gui->session, &running, &ready, &total, &error);
	if (result == BRLCAD_OK) {
	    Tcl_Obj *values[] = {Tcl_NewBooleanObj(running), Tcl_NewIntObj(ready), Tcl_NewIntObj(total)};
	    Tcl_SetObjResult(interp, Tcl_NewListObj(3, values));
	}
    } else if (action == SESSION_CANCEL) {
	result = rtwizard_preview_cancel(gui->session, &error);
    } else if (action == SESSION_SAVE) {
	result = rtwizard_preview_save(gui->session, Tcl_GetString(objv[2]), &error);
    } else if (action == SESSION_SAVE_CANCEL) {
	result = rtwizard_preview_save_cancel(gui->session, &error);
    } else if (action == SESSION_SAVE_POLL) {
	int running;
	result = rtwizard_preview_save_poll(gui->session, &running, &error);
	if (result == BRLCAD_OK)
	    Tcl_SetObjResult(interp, Tcl_NewBooleanObj(running));
    } else {
	rtwizard_preview_destroy(gui->session);
	gui->session = NULL;
    }
    if (result != BRLCAD_OK) {
	Tcl_SetObjResult(interp, Tcl_NewStringObj(error ? error : "render session failed", -1));
	bu_free(error, "render session error");
	return TCL_ERROR;
    }
    return TCL_OK;
}


static int
rtwizard_fbserv_start_cmd(ClientData UNUSED(client_data), Tcl_Interp *interp, int objc, Tcl_Obj *const objv[])
{
    char target[512] = {0};
    char *start_error = NULL;
    const char *device;
    int width;
    int height;
    int port = -1;

    if (objc != 4 && objc != 5) {
	Tcl_WrongNumArgs(interp, 1, objv, "width height device ?port?");
	return TCL_ERROR;
    }
    if (Tcl_GetIntFromObj(interp, objv[1], &width) != TCL_OK ||
	Tcl_GetIntFromObj(interp, objv[2], &height) != TCL_OK ||
	(objc == 5 && Tcl_GetIntFromObj(interp, objv[4], &port) != TCL_OK))
	return TCL_ERROR;
    device = Tcl_GetString(objv[3]);
    if (rtwizard_fbserv_start(target, sizeof(target), width, height, device,
	    port, &start_error) != BRLCAD_OK) {
	Tcl_SetObjResult(interp, Tcl_NewStringObj(start_error ? start_error :
		"unable to start framebuffer server", -1));
	bu_free(start_error, "framebuffer server error");
	return TCL_ERROR;
    }
    bu_free(start_error, "framebuffer server error");
    Tcl_SetObjResult(interp, Tcl_NewStringObj(target, -1));
    return TCL_OK;
}


static int
rtwizard_cleanup_cmd(ClientData UNUSED(client_data), Tcl_Interp *interp, int objc, Tcl_Obj *const objv[])
{
    char *error = NULL;
    int removed, active, failed;
    if (objc != 1) {
	Tcl_WrongNumArgs(interp, 1, objv, NULL);
	return TCL_ERROR;
    }
    if (rtwizard_temp_cleanup(&removed, &active, &failed, &error) != BRLCAD_OK) {
	Tcl_SetObjResult(interp, Tcl_NewStringObj(error ? error :
	    "temporary render cleanup failed", -1));
	bu_free(error, "temporary render cleanup error");
	return TCL_ERROR;
    }
    Tcl_Obj *values[] = {
	Tcl_NewIntObj(removed), Tcl_NewIntObj(active), Tcl_NewIntObj(failed)
    };
    Tcl_SetObjResult(interp, Tcl_NewListObj(3, values));
    return TCL_OK;
}


static void
rtwizard_gui_exit(ClientData client_data)
{
    struct rtwizard_gui *gui = (struct rtwizard_gui *)client_data;
    rtwizard_preview_destroy(gui->session);
    gui->session = NULL;
    rtwizard_fbserv_stop();
}


void
Init_RtWizard_Vars(Tcl_Interp *interp, struct rtwizard_settings *s)
{
    struct bu_vls tcl_cmd = BU_VLS_INIT_ZERO;

    (void)Tcl_Eval(interp, "namespace eval RtWizard {}");

    if (s->use_gui) {
	bu_vls_sprintf(&tcl_cmd, "set ::use_gui 1");
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (s->no_gui) {
	bu_vls_sprintf(&tcl_cmd, "set ::disable_gui 1");
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (s->verbose) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(verbose) %d", s->verbose);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (bu_vls_strlen(s->input_file)) {
	rtwizard_set_state(interp, "dbFile", bu_vls_addr(s->input_file));
    }

    if (bu_vls_strlen(s->output_file)) {
	rtwizard_set_state(interp, "output_filename", bu_vls_addr(s->output_file));
    }

    if (bu_vls_strlen(s->fb_dev)) {
	rtwizard_set_state(interp, "fbserv_device", bu_vls_addr(s->fb_dev));
    }

    if (s->port > -1) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(fbserv_port) %d", s->port);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (s->width_set) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(width) %zu", s->width);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (s->height_set) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(scanlines) %zu", s->height);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (s->size_set) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(size) %zu", s->size);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
	if (!s->width_set) {
	    bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(width) %zu", s->size);
	    (void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
	}
	if (!s->height_set) {
	    bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(scanlines) %zu", s->size);
	    (void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
	}
    }

    rtwizard_set_state_ptbl(interp, "color_objlist", s->color);
    rtwizard_set_state_ptbl(interp, "ghost_objlist", s->ghost);
    rtwizard_set_state_ptbl(interp, "line_objlist", s->line);

    {
	unsigned char rgb[3];
	(void) bu_color_to_rgb_chars(s->bkg_color, (unsigned char *)rgb);
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(bg_color) \"%d %d %d\"", (int)rgb[0], (int)rgb[1], (int)rgb[2]);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }
    {
	unsigned char rgb[3];
	(void) bu_color_to_rgb_chars(s->line_color, (unsigned char *)rgb);
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(e_color) \"%d %d %d\"", (int)rgb[0], (int)rgb[1], (int)rgb[2]);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }
    {
	unsigned char rgb[3];
	(void) bu_color_to_rgb_chars(s->non_line_color, (unsigned char *)rgb);
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(ne_color) \"%d %d %d\"", (int)rgb[0], (int)rgb[1], (int)rgb[2]);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(ghost_intensity) %0.15f", s->ghost_intensity);
    (void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));

    bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(occmode) %d", s->occlusion);
    (void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));

    if (s->benchmark) {
	bu_vls_sprintf(&tcl_cmd, "set ::benchmark_mode \"-B\"");
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (s->cpus) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(cpu_count) %d", s->cpus);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    bu_vls_sprintf(&tcl_cmd, "%d", s->process_timeout);
    rtwizard_set_state(interp, "process_timeout", bu_vls_addr(&tcl_cmd));

    if (rtwizard_is_animated(s)) {
	const char *preset = bu_vls_strlen(s->animation_tracks) ? "tracks" :
	    (s->cut_steps ? "cut" : bu_vls_addr(s->animation_preset));
	rtwizard_set_state(interp, "animation_preset", preset);
	rtwizard_set_state(interp, "make_animation", "1");
    }
    if (s->cut_steps || rtwizard_is_animated(s)) {
	bu_vls_sprintf(&tcl_cmd, "%d", s->cut_steps ? s->cut_steps : s->animation.frames);
	rtwizard_set_state(interp, "cut_steps", bu_vls_addr(&tcl_cmd));
    }
    bu_vls_sprintf(&tcl_cmd, "%d", s->animation_fps);
    rtwizard_set_state(interp, "animation_fps", bu_vls_addr(&tcl_cmd));
    {
	const struct {
	    const char *name;
	    double value;
	} controls[] = {
	    {"animation_duration", s->animation.duration > 0.0 ? s->animation.duration : RTWIZARD_ANIMATION_DURATION_DEFAULT},
	    {"orbit_angle", s->animation.orbit_angle},
	    {"turntable_angle", s->animation.turntable_angle}
	};
	for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); ++i) {
	    bu_vls_sprintf(&tcl_cmd, "%.17g", controls[i].value);
	    rtwizard_set_state(interp, controls[i].name, bu_vls_addr(&tcl_cmd));
	}
	bu_vls_sprintf(&tcl_cmd, "%.17g %.17g %.17g", V3ARGS(s->animation.orbit_axis));
	rtwizard_set_state(interp, "orbit_axis", bu_vls_addr(&tcl_cmd));
	bu_vls_sprintf(&tcl_cmd, "%.17g %.17g %.17g", V3ARGS(s->animation.turntable_axis));
	rtwizard_set_state(interp, "turntable_axis", bu_vls_addr(&tcl_cmd));
    }
    rtwizard_set_state(interp, "turntable_object", bu_vls_addr(s->turntable_object));
    rtwizard_set_state(interp, "frame_dir", bu_vls_addr(s->frame_dir));

    if (s->cut_direction_set) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(cut_direction) \"%0.15f %0.15f %0.15f\"", V3ARGS(s->cut_direction));
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(ao_samples) %d", s->ao_samples);
    (void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(ao_radius) %0.15f", s->ao_radius);
    (void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));

    if (s->az < DBL_MAX) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(init_azimuth) %0.15f", s->az);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }
    if (s->el < DBL_MAX) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(init_elevation) %0.15f", s->el);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }
    if (s->tw < DBL_MAX) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(init_twist) %0.15f", s->tw);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }
    if (s->perspective < DBL_MAX) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(perspective) %0.15f", s->perspective);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }
    if (s->zoom < DBL_MAX) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(zoom) %0.15f", s->zoom);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }
    if (s->center[0] < DBL_MAX) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(x_center) %0.15f", s->center[0]);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(y_center) %0.15f", s->center[1]);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(z_center) %0.15f", s->center[2]);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }


    if (s->viewsize < DBL_MAX) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(viewsize) %0.15f", s->viewsize);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (s->orientation[0] < DBL_MAX) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(orientation) \"%0.15f %0.15f %0.15f %0.15f\"", s->orientation[0], s->orientation[1], s->orientation[2], s->orientation[3]);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (s->eye_pt[0] < DBL_MAX) {
	bu_vls_sprintf(&tcl_cmd, "set ::RtWizard::wizard_state(eye_pt) \"%0.15f %0.15f %0.15f\"", s->eye_pt[0], s->eye_pt[1], s->eye_pt[2]);
	(void)Tcl_Eval(interp, bu_vls_addr(&tcl_cmd));
    }

    if (bu_vls_strlen(s->log_file)) {
	rtwizard_set_state(interp, "log_file", bu_vls_addr(s->log_file));
    }

    if (bu_vls_strlen(s->pid_file)) {
	rtwizard_set_state(interp, "pid_filename", bu_vls_addr(s->pid_file));
    }


}
#endif


#define RTWIZARD_HELP_GROUP_MAX 32

static void
rtwizard_help_group(struct bu_vls *output, const char *heading,
	const char * const *names)
{
    struct bu_arg_option selected[RTWIZARD_HELP_GROUP_MAX];
    struct bu_arg_schema view = rtwizard_schema;
    size_t count = 0;
    size_t i;
    char *description;

    for (i = 0; names[i]; i++) {
	size_t option_index;
	for (option_index = 0; bu_arg_option_is_valid(&rtwizard_options[option_index]);
		option_index++) {
	    const char *canonical = bu_arg_option_canonical(&rtwizard_options[option_index]);
	    if (canonical && BU_STR_EQUAL(canonical, names[i])) {
		if (count + 1 >= RTWIZARD_HELP_GROUP_MAX)
		    bu_bomb("RtWizard help group exceeds its fixed capacity");
		selected[count++] = rtwizard_options[option_index];
		break;
	    }
	}
    }
    selected[count] = (struct bu_arg_option)BU_ARG_OPTION_NULL;
    view.options = selected;
    view.operands = NULL;
    description = bu_arg_schema_describe(&view);
    if (description) {
	bu_vls_printf(output, "%s:\n%s\n", heading, description);
	bu_free(description, "RtWizard option help");
    }
}


static void
rtwizard_help(void)
{
    static const char * const io_options[] = {
	"help", "help-dev", "input-file", "output-file", "size", "width",
	"height", "cut-steps", "cut-direction", "animation-fps", "render-spec",
	"animate", "animation-spec", "animation-duration", "animation-frames",
	"animation-plays", "animation-cyclic", "turntable-object", "frame-dir",
	"frame-range", "resume", "save-view-keyframe", "time",
	"replace-keyframe", NULL
    };
    static const char * const visualization_options[] = {
	"type", "color-objects", "line-objects", "ghost-objects", NULL
    };
    static const char * const view_options[] = {
	"azimuth", "elevation", "twist", "zoom", "center", "eye_pt",
	"viewsize", "orientation", "perspective", NULL
    };
    static const char * const style_options[] = {
	"background-color", "line-color", "non-line-color", "ghost-intensity",
	"occlusion", "ao-samples", "ao-radius", NULL
    };
    static const char * const display_options[] = {
	"gui", "no-gui", "fbserv-device", "fbserv-port", "verbose", NULL
    };
    struct bu_vls output = BU_VLS_INIT_ZERO;
    char *usage = bu_arg_schema_usage(&rtwizard_schema, "rtwizard");

    bu_vls_printf(&output, "%s\n", usage ? usage : "");
    if (usage)
	bu_free(usage, "RtWizard usage");
    rtwizard_help_group(&output, "Input/Output Options", io_options);
    rtwizard_help_group(&output, "Visualization Options", visualization_options);
    rtwizard_help_group(&output, "View Setup Options", view_options);
    rtwizard_help_group(&output, "Style Options", style_options);
    rtwizard_help_group(&output, "Display Options", display_options);
    bu_log("%s", bu_vls_cstr(&output));
    bu_vls_free(&output);
}


static void
rtwizard_help_dev(void)
{
    static const char * const developer_options[] = {
	"benchmark", "cpu-count", "process-timeout", "pid-file", "log-file", NULL
    };
    struct bu_vls output = BU_VLS_INIT_ZERO;
    char *usage = bu_arg_schema_usage(&rtwizard_schema, "rtwizard");

    bu_vls_printf(&output, "%s\n", usage ? usage : "");
    if (usage)
	bu_free(usage, "RtWizard developer usage");
    rtwizard_help_group(&output, "Options for developers", developer_options);
    bu_log("%s", bu_vls_cstr(&output));
    bu_vls_free(&output);
}


#define RCFILE  ".rtwizardrc"
#if RTWIZARD_HAVE_TCL
static int
rtwizard_rc(Tcl_Interp *interp)
{
    FILE *fp = NULL;
    char *path;
    struct bu_vls str = BU_VLS_INIT_ZERO;


    if ((path = getenv("RTWIZARD_RCFILE")) != (char *)NULL) {
	if ((fp = fopen(path, "r")) != NULL) {
	    bu_vls_strcpy(&str, path);
	}
    }

    if (!fp) {
	if ((path = getenv("HOME")) != (char *)NULL) {
	    bu_vls_strcpy(&str, path);
	    bu_vls_strcat(&str, "/");
	    bu_vls_strcat(&str, RCFILE);

	    fp = fopen(bu_vls_addr(&str), "r");
	}
    }

    if (!fp) {
	if ((fp = fopen(RCFILE, "r")) != NULL) {
	    bu_vls_strcpy(&str, RCFILE);
	}
    }

    /* At this point, if none of the above attempts panned out, give up. */

    if (!fp) {
	bu_vls_free(&str);
	return -1;
    }
    fclose(fp);

    if (Tcl_EvalFile(interp, bu_vls_addr(&str)) != TCL_OK) {
	bu_log("Error reading %s:\n%s\n", RCFILE,
	       Tcl_GetVar(interp, "errorInfo", TCL_GLOBAL_ONLY));
    }

    bu_vls_free(&str);

    return 0;
}
#endif


static int
rtwizard_argv_has_option(int argc, char **argv, const char *shortopt, const char *longopt)
{
    int i;
    size_t llen = strlen(longopt);
    for (i = 1; i < argc && !BU_STR_EQUAL(argv[i], "--"); i++) {
	if ((shortopt && BU_STR_EQUAL(argv[i], shortopt)) || BU_STR_EQUAL(argv[i], longopt) ||
	    (bu_strncmp(argv[i], longopt, llen) == 0 && argv[i][llen] == '='))
	    return 1;
    }
    return 0;
}


static void
rtwizard_args_init(struct rtwizard_args *args, const struct rtwizard_settings *settings)
{
    memset(args, 0, sizeof(*args));
    bu_vls_init(&args->input_file);
    bu_vls_init(&args->output_file);
    bu_vls_init(&args->fb_device);
    bu_vls_init(&args->pid_file);
    bu_vls_init(&args->log_file);
    bu_vls_init(&args->render_spec);
    bu_vls_init(&args->animation_preset);
    bu_vls_init(&args->animation_spec);
    bu_vls_init(&args->turntable_object);
    bu_vls_init(&args->frame_dir);
    bu_vls_init(&args->save_view_keyframe);
    bu_vls_vlscat(&args->input_file, settings->input_file);
    bu_vls_vlscat(&args->output_file, settings->output_file);
    bu_vls_vlscat(&args->fb_device, settings->fb_dev);
    bu_vls_vlscat(&args->pid_file, settings->pid_file);
    bu_vls_vlscat(&args->log_file, settings->log_file);
    bu_vls_vlscat(&args->animation_preset, settings->animation_preset);
    bu_vls_vlscat(&args->turntable_object, settings->turntable_object);
    bu_vls_vlscat(&args->frame_dir, settings->frame_dir);
    bu_vls_vlscat(&args->save_view_keyframe, settings->save_view_keyframe);
    args->size = settings->size;
    args->width = settings->width;
    args->height = settings->height;
    args->type = settings->image_type;
    args->color = settings->color;
    args->line = settings->line;
    args->ghost = settings->ghost;
    args->azimuth = settings->az;
    args->elevation = settings->el;
    args->twist = settings->tw;
    args->zoom = settings->zoom;
    VMOVE(args->center, settings->center);
    VMOVE(args->eye_pt, settings->eye_pt);
    args->viewsize = settings->viewsize;
    HMOVE(args->orientation, settings->orientation);
    args->perspective = settings->perspective;
    args->background_color = *settings->bkg_color;
    args->line_color = *settings->line_color;
    args->non_line_color = *settings->non_line_color;
    args->ghost_intensity = settings->ghost_intensity;
    args->occlusion = settings->occlusion;
    args->use_gui = settings->use_gui;
    args->no_gui = settings->no_gui;
    args->port = settings->port;
    args->benchmark = settings->benchmark;
    args->cpus = settings->cpus;
    args->verbose = settings->verbose;
    args->cut_steps = settings->cut_steps;
    VMOVE(args->cut_direction, settings->cut_direction);
    args->animation_fps = settings->animation_fps;
    args->animation_duration = settings->animation.duration;
    args->animation_frames = settings->animation.frames;
    args->animation_plays = settings->animation.plays;
    args->animation_cyclic = settings->animation.cyclic;
    args->resume = settings->animation.resume;
    args->keyframe_time = settings->keyframe_time;
    args->replace_keyframe = settings->replace_keyframe;
    args->frame_range.first = settings->animation.first_frame;
    args->frame_range.last = settings->animation.last_frame;
    args->preview_worker = settings->preview_worker;
    args->ao_samples = settings->ao_samples;
    args->ao_radius = settings->ao_radius;
    args->process_timeout = settings->process_timeout;
}


static void
rtwizard_cli_overlay_prepare(int argc, char **argv, struct rtwizard_settings *s)
{
    if (rtwizard_argv_has_option(argc, argv, "-c", "--color-objects")) rtwizard_obj_table_clear(s->color);
    if (rtwizard_argv_has_option(argc, argv, "-g", "--ghost-objects")) rtwizard_obj_table_clear(s->ghost);
    if (rtwizard_argv_has_option(argc, argv, "-l", "--line-objects")) rtwizard_obj_table_clear(s->line);

    if (rtwizard_argv_has_option(argc, argv, "-i", "--input-file")) bu_vls_trunc(s->input_file, 0);
    if (rtwizard_argv_has_option(argc, argv, "-o", "--output-file")) bu_vls_trunc(s->output_file, 0);
    if (rtwizard_argv_has_option(argc, argv, "-d", "--fbserv-device")) bu_vls_trunc(s->fb_dev, 0);
    if (rtwizard_argv_has_option(argc, argv, NULL, "--log-file")) bu_vls_trunc(s->log_file, 0);
    if (rtwizard_argv_has_option(argc, argv, NULL, "--pid-file")) bu_vls_trunc(s->pid_file, 0);
    if (rtwizard_argv_has_option(argc, argv, NULL, "--frame-dir")) bu_vls_trunc(s->frame_dir, 0);

    if (rtwizard_argv_has_option(argc, argv, NULL, "--cut-steps")) {
	bu_vls_trunc(s->animation_tracks, 0);
	bu_vls_strcpy(s->animation_preset, "cut");
    }
    if (rtwizard_argv_has_option(argc, argv, NULL, "--turntable-object")) bu_vls_trunc(s->turntable_object, 0);
    if (rtwizard_argv_has_option(argc, argv, "-s", "--size")) {
	s->width_set = 0;
	s->height_set = 0;
    }
    if (rtwizard_argv_has_option(argc, argv, "-a", "--azimuth") ||
	rtwizard_argv_has_option(argc, argv, "-e", "--elevation") ||
	rtwizard_argv_has_option(argc, argv, "-z", "--zoom") ||
	rtwizard_argv_has_option(argc, argv, NULL, "--twist") ||
	rtwizard_argv_has_option(argc, argv, NULL, "--center")) {
	s->viewsize = DBL_MAX;
	HSET(s->orientation, DBL_MAX, DBL_MAX, DBL_MAX, DBL_MAX);
	VSETALL(s->eye_pt, DBL_MAX);
    }
    if (rtwizard_argv_has_option(argc, argv, NULL, "--viewsize") ||
	rtwizard_argv_has_option(argc, argv, NULL, "--orientation") ||
	rtwizard_argv_has_option(argc, argv, NULL, "--eye_pt")) {
	s->az = s->el = s->tw = s->zoom = DBL_MAX;
	VSETALL(s->center, DBL_MAX);
    }
    if (rtwizard_argv_has_option(argc, argv, NULL, "--gui")) s->no_gui = 0;
    if (rtwizard_argv_has_option(argc, argv, NULL, "--no-gui")) s->use_gui = 0;
}


static void
rtwizard_args_apply(struct rtwizard_settings *settings,
	const struct rtwizard_args *args, int size_set, int width_set,
	int height_set, int cut_direction_set)
{
    bu_vls_strcpy(settings->input_file, bu_vls_cstr(&args->input_file));
    bu_vls_strcpy(settings->output_file, bu_vls_cstr(&args->output_file));
    bu_vls_strcpy(settings->fb_dev, bu_vls_cstr(&args->fb_device));
    bu_vls_strcpy(settings->pid_file, bu_vls_cstr(&args->pid_file));
    bu_vls_strcpy(settings->log_file, bu_vls_cstr(&args->log_file));
    bu_vls_strcpy(settings->animation_preset, bu_vls_cstr(&args->animation_preset));
    bu_vls_strcpy(settings->turntable_object, bu_vls_cstr(&args->turntable_object));
    bu_vls_strcpy(settings->frame_dir, bu_vls_cstr(&args->frame_dir));
    bu_vls_strcpy(settings->save_view_keyframe, bu_vls_cstr(&args->save_view_keyframe));
    if (size_set) {
	settings->size = args->size;
	settings->size_set = 1;
	if (!width_set)
	    settings->width = args->size;
	if (!height_set)
	    settings->height = args->size;
    }
    if (width_set) {
	settings->width = args->width;
	settings->width_set = 1;
    }
    if (height_set) {
	settings->height = args->height;
	settings->height_set = 1;
    }
    settings->az = args->azimuth;
    settings->el = args->elevation;
    settings->tw = args->twist;
    settings->zoom = args->zoom;
    VMOVE(settings->center, args->center);
    VMOVE(settings->eye_pt, args->eye_pt);
    settings->viewsize = args->viewsize;
    HMOVE(settings->orientation, args->orientation);
    settings->perspective = args->perspective;
    *settings->bkg_color = args->background_color;
    *settings->line_color = args->line_color;
    *settings->non_line_color = args->non_line_color;
    settings->ghost_intensity = args->ghost_intensity;
    settings->occlusion = args->occlusion;
    settings->use_gui = args->use_gui;
    settings->no_gui = args->no_gui;
    settings->port = args->port;
    settings->benchmark = args->benchmark;
    settings->cpus = args->cpus;
    settings->verbose = args->verbose;
    settings->cut_steps = args->cut_steps;
    VMOVE(settings->cut_direction, args->cut_direction);
    settings->cut_direction_set = cut_direction_set;
    settings->animation_fps = args->animation_fps;
    settings->animation.duration = args->animation_duration;
    settings->animation.frames = args->animation_frames;
    settings->animation.plays = args->animation_plays;
    settings->animation.cyclic = args->animation_cyclic;
    settings->animation.resume = args->resume;
    settings->keyframe_time = args->keyframe_time;
    settings->replace_keyframe = args->replace_keyframe;
    settings->animation.first_frame = args->frame_range.first;
    settings->animation.last_frame = args->frame_range.last;
    settings->preview_worker = args->preview_worker;
    settings->ao_samples = args->ao_samples;
    settings->ao_radius = args->ao_radius;
    settings->process_timeout = args->process_timeout;
}


static void
rtwizard_load_specs(int *argc, char **argv, struct rtwizard_settings *s)
{
    enum {RENDER_SPEC, ANIMATE, ANIMATION_SPEC};
    struct {
	const char *option;
	const char *alias;
	const char *value;
    } options[] = {
	{"--render-spec", NULL, NULL},
	{"--animate", "-A", NULL},
	{"--animation-spec", NULL, NULL}
    };
    int remaining = 1;

    for (int i = 1; i < *argc; i++) {
	const char *arg = argv[i];
	if (BU_STR_EQUAL(arg, "--")) {
	    while (i < *argc) argv[remaining++] = argv[i++];
	    break;
	}

	size_t index;
	for (index = 0; index < sizeof(options) / sizeof(options[0]); index++) {
	    const size_t length = strlen(options[index].option);
	    const int long_option = !bu_strncmp(arg, options[index].option, length) &&
		(arg[length] == '\0' || arg[length] == '=');
	    if (!long_option && !(options[index].alias && BU_STR_EQUAL(arg, options[index].alias)))
		continue;
	    if (options[index].value)
		bu_exit(EXIT_FAILURE, "ERROR: %s may be specified only once.\n", options[index].option);
	    if (long_option && arg[length] == '=') {
		options[index].value = arg + length + 1;
	    } else if (i + 1 < *argc && !BU_STR_EQUAL(argv[i + 1], "--")) {
		options[index].value = argv[++i];
	    }
	    if (!options[index].value || !options[index].value[0])
		bu_exit(EXIT_FAILURE, "ERROR: %s requires a value.\n", options[index].option);
	    break;
	}
	if (index == sizeof(options) / sizeof(options[0]))
	    argv[remaining++] = argv[i];
    }
    argv[remaining] = NULL;
    *argc = remaining;

    char *message = NULL;
    if (options[RENDER_SPEC].value &&
	rtwizard_spec_apply(options[RENDER_SPEC].value, s, &message) != 0)
	bu_exit(EXIT_FAILURE, "ERROR: %s\n", message);

    if (options[ANIMATE].value) {
	bu_vls_strcpy(s->animation_preset, options[ANIMATE].value);
	bu_vls_trunc(s->animation_tracks, 0);
    }
    if (options[ANIMATION_SPEC].value &&
	rtwizard_animation_spec_apply(options[ANIMATION_SPEC].value, s, &message) != 0)
	bu_exit(EXIT_FAILURE, "ERROR: %s\n", message);

    rtwizard_cli_overlay_prepare(*argc, argv, s);
}


static void
rtwizard_args_free(struct rtwizard_args *args)
{
    bu_vls_free(&args->input_file);
    bu_vls_free(&args->output_file);
    bu_vls_free(&args->fb_device);
    bu_vls_free(&args->pid_file);
    bu_vls_free(&args->log_file);
    bu_vls_free(&args->render_spec);
    bu_vls_free(&args->animation_preset);
    bu_vls_free(&args->animation_spec);
    bu_vls_free(&args->turntable_object);
    bu_vls_free(&args->frame_dir);
    bu_vls_free(&args->save_view_keyframe);
}


int
main(int argc, char **argv)
{
    const struct bu_arg_grammar grammar = {&rtwizard_schema, NULL, NULL};
    char type = '\0';
    int i = 0;
    int uac = 0;
    int operand_index;
    int size_set;
    int width_set;
    int height_set;
    int cut_direction_set;

    struct bu_vls optparse_msg = BU_VLS_INIT_ZERO;
    struct bu_vls info_msg = BU_VLS_INIT_ZERO;

    /* initialize progname for run-time resource finding */
    bu_setprogname(argv[0]);
#if RTWIZARD_HAVE_TCL
    const char *program_arg = argv[0];
#endif

    int schema_status = bu_arg_introspect(&optparse_msg, &grammar, argc - 1,
	(const char * const *)(argv + 1));
    if (schema_status != 0) {
	bu_flog(schema_status > 0 ? stdout : stderr, "%s", bu_vls_cstr(&optparse_msg));
	bu_vls_free(&optparse_msg);
	return schema_status > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    struct rtwizard_settings *s = rtwizard_settings_create();
    struct rtwizard_args args;

    /* Change the working directory to BU_DIR_HOME if we are invoking
     * without any arguments. */
    if (argc == 1) {
	const char *homed = bu_dir(NULL, 0, BU_DIR_HOME, NULL);
	if (homed && chdir(homed)) {
	    bu_exit(1, "Failed to change working directory to \"%s\" ", homed);
	}
    }

    rtwizard_load_specs(&argc, argv, s);
    rtwizard_args_init(&args, s);
    type = s->image_type;

    /* Skip first arg */
    argv++; argc--;

    size_set = bu_arg_schema_option_present(&rtwizard_schema, argc,
	(const char **)argv, "size");
    width_set = bu_arg_schema_option_present(&rtwizard_schema, argc,
	(const char **)argv, "width");
    height_set = bu_arg_schema_option_present(&rtwizard_schema, argc,
	(const char **)argv, "height");
    cut_direction_set = bu_arg_schema_option_present(&rtwizard_schema, argc,
	(const char **)argv, "cut-direction");
    operand_index = bu_arg_schema_parse(&rtwizard_schema, &args, &optparse_msg,
	argc, (const char **)argv);
    if (operand_index < 0) {
	bu_exit(EXIT_FAILURE, "%s", bu_vls_cstr(&optparse_msg));
    }
    bu_vls_free(&optparse_msg);

    if (args.help) {
	rtwizard_help();
	bu_exit(EXIT_SUCCESS, NULL);
    }
    if (args.help_dev) {
	rtwizard_help_dev();
	bu_exit(EXIT_SUCCESS, NULL);
    }

    type = args.type;
    rtwizard_args_apply(s, &args, size_set, width_set, height_set,
	cut_direction_set);
    rtwizard_args_free(&args);
    argv += operand_index;
    uac = argc - operand_index;

    if (type != '\0') {
	bu_log("Image type: %c\n", type);
    }

    if (s->use_gui && s->no_gui) {
	bu_log("WARNING: both -gui and -no-gui supplied - enabling gui\n");
	s->no_gui = 0;
    }

    if (bu_vls_strlen(s->input_file) && !bu_file_exists(bu_vls_addr(s->input_file), NULL)) {
	bu_exit(EXIT_FAILURE, "ERROR: Specified %s as .g file, but file does not exist.\n", bu_vls_addr(s->input_file));
    }

    /* Handle any leftover arguments per established conventions */
    for (i = 0; i < uac; i++) {
	struct bu_vls c = BU_VLS_INIT_ZERO;
	/* First, see if we have an input .g file */
	if (bu_vls_strlen(s->input_file) == 0) {
	    if (bu_path_component(&c, argv[i], BU_PATH_EXT)) {
		if (bu_file_mime(bu_vls_addr(&c), BU_MIME_MODEL) == BU_MIME_MODEL_VND_BRLCAD_PLUS_BINARY) {
		    if (bu_file_exists(argv[i], NULL)) {
			bu_vls_sprintf(s->input_file, "%s", argv[i]);
			/* This was the .g name - don't add it to the color list */
			continue;
		    } else {
			bu_exit(EXIT_FAILURE, "ERROR: Specified %s as .g file, but file does not exist.\n", argv[i]);
		    }
		}
	    }
	}
	bu_vls_trunc(&c, 0);
	/* Next, see if we have an image specified as an output destination */
	if (bu_vls_strlen(s->output_file) == 0 && bu_vls_strlen(s->fb_dev) == 0) {
	    if (bu_path_component(&c, argv[i], BU_PATH_EXT)) {
		if (rtwizard_imgformat_supported(bu_file_mime(bu_vls_addr(&c), BU_MIME_IMAGE)) ||
		    rtwizard_anim_path_supported(argv[i])) {
		    bu_vls_sprintf(s->output_file, "%s", argv[i]);
		    /* This looks like the output image name - don't add it to the color list */
		    continue;
		}
	    }
	}
	/* If it's none of the above, assume a color object in the .g file */
	bu_ptbl_ins(s->color, (long *)bu_strdup(argv[i]));
    }

    if (rtwizard_view_opts_check(&info_msg, s)) {
	bu_log("%s\n", bu_vls_addr(&info_msg));
	bu_vls_trunc(&info_msg, 0);
    }

    if (s->cut_steps != 0 && s->cut_steps < 2)
	bu_exit(EXIT_FAILURE, "ERROR: --cut-steps must be at least 2.\n");
    if (s->animation_fps <= 0)
	bu_exit(EXIT_FAILURE, "ERROR: --animation-fps must be positive.\n");
    if (s->animation.duration < 0.0 || !isfinite(s->animation.duration))
	bu_exit(EXIT_FAILURE, "ERROR: --animation-duration may not be negative or nonfinite.\n");
    if (s->animation.frames < 0 || s->animation.frames == 1)
	bu_exit(EXIT_FAILURE, "ERROR: --animation-frames must be zero or at least two.\n");
    if (s->animation.plays < 0)
	bu_exit(EXIT_FAILURE, "ERROR: --animation-plays may not be negative.\n");
    if (s->animation.cyclic < -1 || s->animation.cyclic > 1)
	bu_exit(EXIT_FAILURE, "ERROR: --animation-cyclic must be 0 or 1.\n");
    if (s->ao_samples < 0 || s->ao_radius < 0.0)
	bu_exit(EXIT_FAILURE, "ERROR: ambient occlusion samples and radius may not be negative.\n");
    if (s->process_timeout < 0)
	bu_exit(EXIT_FAILURE, "ERROR: --process-timeout may not be negative.\n");
    if (s->cut_direction_set && MAGNITUDE(s->cut_direction) <= SQRT_SMALL_FASTF)
	bu_exit(EXIT_FAILURE, "ERROR: --cut-direction must be a non-zero vector.\n");
    const int animated = rtwizard_is_animated(s);
    const int capture = bu_vls_strlen(s->save_view_keyframe) != 0;
    const int ranged = s->animation.first_frame != 0;
    if (s->preview_worker && (!s->no_gui || s->use_gui || capture))
	bu_exit(EXIT_FAILURE, "ERROR: invalid render preview request.\n");
    if (s->use_gui && s->no_gui)
	bu_exit(EXIT_FAILURE, "ERROR: --gui and --no-gui are mutually exclusive.\n");
    if (ranged && (!animated || capture || !bu_vls_strlen(s->frame_dir)))
	bu_exit(EXIT_FAILURE, "ERROR: --frame-range requires an animation and a frame directory.\n");
    if (animated && !capture && !bu_vls_strlen(s->output_file) && !bu_vls_strlen(s->frame_dir) && !s->use_gui)
	bu_exit(EXIT_FAILURE, "ERROR: animation requires a file output or frame directory.\n");
    if (animated && !capture && !ranged && bu_vls_strlen(s->output_file) &&
	!rtwizard_anim_path_supported(bu_vls_addr(s->output_file)))
	bu_exit(EXIT_FAILURE, "ERROR: animation output must use .apng, .png, .avi, .mjpg, or .gif.\n");
    if (!animated && !s->use_gui && !capture && bu_vls_strlen(s->output_file) &&
	rtwizard_anim_only_path(bu_vls_addr(s->output_file)))
	bu_exit(EXIT_FAILURE, "ERROR: .apng, .avi, .mjpg, and .gif outputs require an animation.\n");

    if (!s->use_gui && !rtwizard_info_sufficient(&info_msg, s, type)) {
	if ((!s->use_gui) && (!s->no_gui)) {
	    s->use_gui = 1;
	} else {
	    bu_log("%s", bu_vls_addr(&info_msg));
	    bu_vls_free(&info_msg);
	    bu_exit(EXIT_FAILURE, "ERROR: insufficient information to generate image");
	}
    }
    bu_vls_free(&info_msg);

    if (s->use_gui) {
#if RTWIZARD_HAVE_TCL
	int status = 0;
	struct bu_vls tlog = BU_VLS_INIT_ZERO;
	const char *rtwizard = NULL;
	const char *fullname = NULL;
	const char *result = NULL;
	Tcl_DString temp;
	Tcl_Interp *interp = Tcl_CreateInterp();
	struct rtwizard_gui gui = {s, NULL};
	const struct tclcad_objcmdtab commands[] = {
	    {"render", "rtwizard_render", rtwizard_render_cmd, &gui},
	    {"session", "rtwizard_session", rtwizard_session_cmd, &gui},
	    {"cleanup", NULL, rtwizard_cleanup_cmd, NULL},
	    {"animation", NULL, rtwizard_animation_gui_cmd, s},
	    {"fbserv_start", "rtwizard_fbserv_start", rtwizard_fbserv_start_cmd, NULL},
	    {NULL, NULL, NULL, NULL}
	};


	/* The subsequent Tcl scripts will take of Tk, so at this
	 * level we need only the standard init */
	status = tclcad_init(interp, 0, &tlog);
	if (status == TCL_ERROR) {
	    bu_log("tclcad init failure:\n%s\n", bu_vls_addr(&tlog));
	}
	bu_vls_free(&tlog);
	if (tclcad_register_objcmd_namespace(interp,
		RTWIZARD_COMMAND_NAMESPACE, commands) != TCL_OK) {
	    bu_exit(EXIT_FAILURE,
		    "ERROR: RtWizard Tcl command registration failed: %s\n",
		    Tcl_GetStringResult(interp));
	}
	Tcl_CreateExitHandler(rtwizard_gui_exit, &gui);

	/* Normalize .g and output image file paths, since they're to be used
	 * in Tcl scripts */
	if (bu_vls_strlen(s->input_file) > 0) {
	    Tcl_Obj *initPath, *normalPath;
	    initPath = Tcl_NewStringObj(bu_vls_addr(s->input_file), (int)bu_vls_strlen(s->input_file));
	    Tcl_IncrRefCount(initPath);
	    normalPath = Tcl_FSGetNormalizedPath(interp, initPath);
	    bu_vls_sprintf(s->input_file, "%s", Tcl_GetString(normalPath));
	    Tcl_DecrRefCount(initPath);
	}
	if (bu_vls_strlen(s->output_file) > 0) {
	    Tcl_Obj *initPath, *normalPath;
	    initPath = Tcl_NewStringObj(bu_vls_addr(s->output_file), (int)bu_vls_strlen(s->output_file));
	    Tcl_IncrRefCount(initPath);
	    normalPath = Tcl_FSGetNormalizedPath(interp, initPath);
	    bu_vls_sprintf(s->output_file, "%s", Tcl_GetString(normalPath));
	    Tcl_DecrRefCount(initPath);
	}

	/* Set a single argv so the Tcl scripts will run the main proc.  Not passing more args
	 * because they can apparently cause problems with Tcl script execution. */
	tclcad_set_argv(interp, 1, &program_arg);

#if defined(_WIN32) && !defined(__CYGWIN__)
	rtwizard_disable_std_handle_inheritance();
#endif

	Init_RtWizard_Vars(interp, s);
	if (s->port < 0) {
	    (void)Tcl_SetVar2(interp, "::RtWizard::wizard_state", "fbserv_local",
		    "1", TCL_GLOBAL_ONLY);
	}

	/* If we have a .rtwizardrc file, get the previous size settings from it */
	rtwizard_rc(interp);

	/* We're using this path on the file system, not in Tcl: translate it
	 * to the appropriate form before doing the eval */
	Tcl_DStringInit(&temp);
	rtwizard = bu_dir(NULL, 0, BU_DIR_DATA, "tclscripts", "rtwizard", "rtwizard", NULL);
	fullname = Tcl_TranslateFileName(interp, rtwizard, &temp);
	status = Tcl_EvalFile(interp, fullname);
	Tcl_DStringFree(&temp);

	result = Tcl_GetStringResult(interp);
	if (status != TCL_OK) {
	    const char *error_info = Tcl_GetVar(interp, "errorInfo", TCL_GLOBAL_ONLY);
	    bu_log("rtwizard Tcl script returned status %d\n", status);
	    if (strlen(result) > 0)
		bu_log("%s\n", result);
	    if (error_info && strlen(error_info) > 0)
		bu_log("%s\n", error_info);
	}

	Tcl_DeleteExitHandler(rtwizard_gui_exit, &gui);
	rtwizard_gui_exit(&gui);
	Tcl_DeleteInterp(interp);
	rtwizard_settings_destroy(s);
	return status;
#else
	bu_exit(EXIT_FAILURE, "ERROR: this rtwizard build does not include Tcl/Tk GUI support; supply a complete render request with --no-gui.\n");
#endif
    }

    if (!capture && !animated && !bu_vls_strlen(s->output_file) && !bu_vls_strlen(s->fb_dev) && s->port < 0) {
	bu_log("Warning - no output file or framebuffer specified - using file rtwizard.pix for output.\n");
	bu_vls_strcpy(s->output_file, "rtwizard.pix");
    }
    if (!capture && !ranged && !s->animation.resume && bu_vls_strlen(s->output_file) && bu_file_exists(bu_vls_addr(s->output_file), NULL))
	bu_exit(EXIT_FAILURE, "ERROR: cannot create output file, %s already exists.\n", bu_vls_addr(s->output_file));

    {
	char *render_error = NULL;
	int render_status = rtwizard_render(s, type, NULL, NULL, &render_error);
	if (render_status != BRLCAD_OK) {
	    bu_log("rtwizard: %s\n", render_error ? render_error : "render failed");
	}
	bu_free(render_error, "rtwizard render error");
	rtwizard_settings_destroy(s);
	return render_status == BRLCAD_OK ? EXIT_SUCCESS : EXIT_FAILURE;
    }
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
