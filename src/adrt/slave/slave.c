/*                         S L A V E . C
 * BRL-CAD / ADRT
 *
 * Copyright (c) 2007-2026 United States Government as represented by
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
/** @file slave.c
 *
 */

#include "common.h"

/* interface header */
#include "./slave.h"

/* system headers */
#include <stdlib.h>
#include <string.h>
#ifdef HAVE_SYS_TIME_H
#  include <sys/time.h>
#endif
#include "bio.h"

/* public api headers */
#include "bu/app.h"
#include "bu/arg.h"
#include "bu/interrupt.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/str.h"
#include "pkg.h"
#include "bu/vls.h"
#include "rt/tie.h"

/* adrt headers */
#include "adrt.h"
#include "load.h"
#include "camera.h"
#include "render_util.h"
#include "tienet_slave.h"


typedef struct adrt_slave_project_s {
    struct tie_s tie;
    render_camera_t camera;
    uint16_t last_frame;
    uint8_t active;
} adrt_slave_project_t;

uint32_t adrt_slave_threads;
adrt_slave_project_t adrt_workspace_list[ADRT_MAX_WORKSPACE_NUM];

struct adrt_slave_args {
    const char *worker_address;
    const char *tls_fingerprint;
    int help;
    int version;
    int port;
    int threads;
};

static int
adrt_slave_tls_fingerprint_validate(struct bu_vls *msg, const char *fingerprint)
{
    if (pkg_tls_fingerprint_valid(fingerprint))
	return 0;
    if (msg)
	bu_vls_printf(msg, "invalid TLS public-key fingerprint\n");
    return -1;
}

static const struct bu_arg_option adrt_slave_options[] = {
    BU_ARG_VALUE("I", "ipc", struct adrt_slave_args, worker_address,
	BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "address",
	"Connect through a local libpkg IPC address"),
    BU_ARG_VALUE_VALIDATE("C", "tls-fingerprint", struct adrt_slave_args, tls_fingerprint,
	BU_ARG_VALUE_STRING, adrt_slave_tls_fingerprint_validate, "sha256-pin",
	"Require TLS with the specified SHA-256 public-key pin"),
    BU_ARG_INTEGER_RANGE("p", "port", struct adrt_slave_args, port,
	1, 1, 1, 65535, "port", "Set the TCP port"),
    BU_ARG_INTEGER_RANGE("t", "threads", struct adrt_slave_args, threads,
	1, 0, 1, 32, "count", "Set the rendering thread count"),
    BU_ARG_FLAG("v", "version", struct adrt_slave_args, version,
	"Print version information and exit"),
    BU_ARG_FLAG("h", "help", struct adrt_slave_args, help,
	"Print help and exit"),
    BU_ARG_ALIAS("?", NULL, "help", 1),
    BU_ARG_OPTION_NULL
};

static const struct bu_arg_operand adrt_slave_operands[] = {
    BU_ARG_OPERAND("host", BU_ARG_VALUE_STRING, 0, 1,
	"ADRT dispatcher host", NULL),
    BU_ARG_OPERAND_NULL
};

static const char * const adrt_slave_ipc_conflicts[] = {
    "ipc", "tls-fingerprint", NULL
};
static const struct bu_arg_constraint adrt_slave_constraints[] = {
    BU_ARG_CONSTRAINT(BU_ARG_CONSTRAINT_OPTION_CONFLICTS,
	BU_ARG_CONDITION_ALWAYS, adrt_slave_ipc_conflicts, 0, 0,
	"TLS cannot be used with local IPC"),
    BU_ARG_CONSTRAINT_NULL
};

static const struct bu_arg_schema adrt_slave_schema = BU_ARG_SCHEMA(
    "adrt_slave", "Run an ADRT distributed rendering worker",
    adrt_slave_options, adrt_slave_operands, BU_ARG_PARSE_INTERSPERSED,
    BU_ARG_SCHEMA_META_HELP(NULL, adrt_slave_constraints, NULL, NULL, NULL));

static const struct bu_arg_grammar adrt_slave_grammar = {
    &adrt_slave_schema, NULL, NULL
};

void
adrt_slave_free(void)
{
    uint16_t i;

    for (i = 0; i < ADRT_MAX_WORKSPACE_NUM; i++)
	if (adrt_workspace_list[i].active) {
/*      render_camera_free (&camera); */
	}
}

void
adrt_slave_work(tienet_buffer_t *work, tienet_buffer_t *result)
{
    TIE_3 pos, foc;
    unsigned char rm, op;
    uint32_t ind = 0;
    uint16_t wid = 0;

    /* Get work type */
    TCOPY(uint8_t, work->data, ind, &op, 0);
    ind += 1;

    /* Workspace ID */
    TCOPY(uint16_t, work->data, ind, &wid, 0);
    ind += 2;

    /* This will get improved later with caching */
    TIENET_BUFFER_SIZE((*result), 3); /* Copy op and wid, 3 bytes */
    memcpy(result->data, &work->data[0], 3);
    result->ind = ind;

    switch (op) {
	case ADRT_WORK_INIT:
	{
	    render_camera_init (&adrt_workspace_list[wid].camera, (size_t)adrt_slave_threads);
	    if (slave_load(&adrt_workspace_list[wid].tie, (void *)work->data, work->ind) != 0)
		bu_exit (1, "Failed to load geometry. Going into a flaming tailspin\n");
	    printf ("ready.\n");
	    result->ind = 0;

	    /* Mark the workspace as active so it can be cleaned up when the time comes. */
	    adrt_workspace_list[wid].active = 1;
	}
	break;

	case ADRT_WORK_STATUS:
	{
#ifndef HAVE_DECL_GETLOADAVG
	    extern int getloadavg(double loadavg[], int nelem);
#endif /* HAVE_DECL_GETLOADAVG */
#ifdef HAVE_GETLOADAVG
	    double loadavg = -1.0;
	    getloadavg (&loadavg, 1);
	    printf ("load average: %f\n", loadavg);
#endif
	}
	break;

	case ADRT_WORK_SELECT:
	{
	    uint8_t c;
	    char string[256] = { 0 };
	    uint32_t n, i, num;

	    if (ind + 1 + sizeof(num) > work->ind) {
		fprintf(stderr, "ADRT selection message is truncated\n");
		result->ind = 0;
		break;
	    }

	    /* reset */
	    TCOPY(uint8_t, work->data, ind, &c, 0);
	    ind += 1;
	    if (c)
		for (i = 0; i < slave_load_mesh_num; i++)
		    slave_load_mesh_list[i].flags = 0;

	    /* number of strings to match */
	    TCOPY(uint32_t, work->data, ind, &num, 0);
	    ind += 4;
	    if (num > work->ind - ind) {
		fprintf(stderr, "ADRT selection message has an invalid name count\n");
		result->ind = 0;
		break;
	    }

	    for (i = 0; i < num; i++) {
		/* string length */
		if (ind >= work->ind) {
		    fprintf(stderr, "ADRT selection name list is truncated\n");
		    break;
		}
		TCOPY(uint8_t, work->data, ind, &c, 0);
		ind += 1;
		if (c > work->ind - ind) {
		    fprintf(stderr, "ADRT selection name is truncated\n");
		    break;
		}

		/* string (NUL-terminate before the strstr below; c can be
		 * up to 255, so string[] must have room for the terminator) */
		memcpy(string, &work->data[ind], c);
		string[c] = '\0';
		ind += c;

		/* set select flag */
		for (n = 0; n < slave_load_mesh_num; n++)
		    if (strstr(slave_load_mesh_list[n].name, string) || c == 1)
			slave_load_mesh_list[n].flags = (slave_load_mesh_list[n].flags & 0x1) | ((slave_load_mesh_list[n].flags & 0x2) ^ 0x2);
	    }

	    /* zero length result */
	    result->ind = 0;
	}
	break;

	case ADRT_WORK_SHOTLINE:
	{
	    struct tie_ray_s ray;
	    TIE_3 ray_position, ray_direction;
	    void *mesg;
	    size_t dlen;
	    size_t axis;

	    mesg = NULL;

	    /* coordinates */
	    TCOPY(TIE_3, work->data, ind, &ray_position, 0);
	    ind += sizeof (TIE_3);
	    TCOPY(TIE_3, work->data, ind, &ray_direction, 0);
	    for (axis = 0; axis < 3; axis++) {
		ray.pos[axis] = (fastf_t)ray_position.v[axis];
		ray.dir[axis] = (fastf_t)ray_direction.v[axis];
	    }

	    /* Fire the shot */
	    ray.depth = 0;
	    render_util_shotline_list (&adrt_workspace_list[wid].tie, &ray, &mesg, &dlen);

	    /* Make room for shot data */
	    TIENET_BUFFER_SIZE((*result), result->ind + dlen + 2*sizeof (TIE_3));
	    memcpy(&result->data[result->ind], mesg, dlen);
	    result->ind += dlen;

	    TCOPY(TIE_3, &ray_position, 0, result->data, result->ind);
	    result->ind += sizeof (TIE_3);

	    TCOPY(TIE_3, &ray_direction, 0, result->data, result->ind);
	    result->ind += sizeof (TIE_3);

	    free (mesg);
	}
	break;

	case ADRT_WORK_SPALL:
	{
#if 0
	    tie_ray_t ray;
	    TFLOAT angle;
	    void *mesg;
	    int dlen;

	    mesg = NULL;

	    /* position */
	    TCOPY(TIE_3, data, ind, &ray.pos, 0);
	    ind += sizeof (TIE_3);

	    /* direction */
	    TCOPY(TIE_3, data, ind, &ray.dir, 0);
	    ind += sizeof (TIE_3);

	    /* angle */
	    TCOPY(TFLOAT, data, ind, &angle, 0);
	    ind += sizeof (TFLOAT);

	    /* Fire the shot */
	    ray.depth = 0;
	    render_util_spall_list(tie, &ray, angle, &mesg, &dlen);

	    /* Make room for shot data */
	    *res_len = sizeof (common_work_t) + dlen;
	    *res_buf = (void *)realloc(*res_buf, *res_len);

	    ind = 0;

	    memcpy(&((char *)*res_buf)[ind], mesg, dlen);

	    free (mesg);
#endif
	}
	break;

	case ADRT_WORK_FRAME_ATTR:
	{
	    uint16_t image_w, image_h, image_format;

	    /* Image Size */
	    TCOPY(uint16_t, work->data, ind, &image_w, 0);
	    ind += 2;
	    TCOPY(uint16_t, work->data, ind, &image_h, 0);
	    ind += 2;
	    TCOPY(uint16_t, work->data, ind, &image_format, 0);

	    adrt_workspace_list[wid].camera.w = image_w;
	    adrt_workspace_list[wid].camera.h = image_h;
	    render_camera_prep (&adrt_workspace_list[wid].camera);
	    result->ind = 0;
	}
	break;

	case ADRT_WORK_FRAME:
	{
	    camera_tile_t tile;
	    uint8_t type;
	    uint16_t path_samples = RENDER_PATH_DEFAULT_SAMPLES;
	    TFLOAT fov;

	    /* Camera type */
	    TCOPY(uint8_t, work->data, ind, &type, 0);
	    ind += 1;

	    /* Camera fov */
	    TCOPY(TFLOAT, work->data, ind, &fov, 0);
	    ind += sizeof (TFLOAT);

	    /* Camera position */
	    TCOPY(TIE_3, work->data, ind, &pos, 0);
	    ind += sizeof (TIE_3);

	    /* Camera Focus */
	    TCOPY(TIE_3, work->data, ind, &foc, 0);
	    ind += sizeof (TIE_3);

	    /* Update Rendering Method if it has Changed */
	    rm = work->data[ind];
	    ind += 1;

	    /* Newer frame messages may append a path sample count before the
	     * dispatcher-owned tile.  Retain the historical default for older
	     * clients. */
	    if (ind + sizeof(path_samples) <= work->ind - sizeof(tile)) {
		TCOPY(uint16_t, work->data, ind, &path_samples, 0);
		if (path_samples == 0)
		    path_samples = RENDER_PATH_DEFAULT_SAMPLES;
		if (path_samples > RENDER_PATH_MAX_SAMPLES)
		    path_samples = RENDER_PATH_MAX_SAMPLES;
		ind += sizeof(path_samples);
	    }

	    if (rm != adrt_workspace_list[wid].camera.rm || ADRT_MESSAGE_MODE_CHANGEP(rm)) {
		rm = ADRT_MESSAGE_MODE(rm);

		adrt_workspace_list[wid].camera.render.free (&adrt_workspace_list[wid].camera.render);

		switch (rm) {
		    case RENDER_METHOD_DEPTH:
			render_depth_init(&adrt_workspace_list[wid].camera.render, NULL);
			break;

		    case RENDER_METHOD_COMPONENT:
			render_component_init(&adrt_workspace_list[wid].camera.render, NULL);
			break;

		    case RENDER_METHOD_FLOS:
		    {
			TIE_3 frag_pos;
			char buf[BUFSIZ];

			/* Extract shot position and direction */
			TCOPY(TIE_3, work->data, ind, &frag_pos, 0);
			snprintf(buf, BUFSIZ, "#(%f %f %f)", V3ARGS(frag_pos.v));
			render_flos_init(&adrt_workspace_list[wid].camera.render, buf);
		    }
		    break;

		    case RENDER_METHOD_GRID:
			render_grid_init(&adrt_workspace_list[wid].camera.render, NULL);
			break;

		    case RENDER_METHOD_NORMAL:
			render_normal_init(&adrt_workspace_list[wid].camera.render, NULL);
			break;

		    case RENDER_METHOD_PATH:
		    {
			char path_args[BUFSIZ];

			snprintf(path_args, sizeof(path_args), "%u", path_samples);
			render_path_init(&adrt_workspace_list[wid].camera.render, path_args);
		    }
			break;

		    case RENDER_METHOD_PHONG:
			render_phong_init(&adrt_workspace_list[wid].camera.render, NULL);
			break;

		    case RENDER_METHOD_CUT:
			render_cut_init(&adrt_workspace_list[wid].camera.render, (char *)work->data + ind);
			break;

		    case RENDER_METHOD_SPALL:
		    {
			TIE_3 shot_pos, shot_dir;
			TFLOAT angle;
			char buf[BUFSIZ];

			/* Extract shot position and direction */
			TCOPY(TIE_3, work->data, ind, &shot_pos, 0);
			ind += sizeof (TIE_3);

			TCOPY(TIE_3, work->data, ind, &shot_dir, 0);
			ind += sizeof (TIE_3);

			TCOPY(TFLOAT, work->data, ind, &angle, 0);

			snprintf(buf, BUFSIZ, "(%g %g %g) (%g %g %g) %g", V3ARGS(shot_pos.v), V3ARGS(shot_dir.v), angle);

			render_spall_init (&adrt_workspace_list[wid].camera.render, buf);
		    }
		    break;

		    default:
			break;
		}

		adrt_workspace_list[wid].camera.rm = rm;
	    }

	    /* The portion of the image to be rendered */
	    ind = work->ind - sizeof (camera_tile_t);
	    TCOPY(camera_tile_t, work->data, ind, &tile, 0);

	    /* Update camera if different frame */
	    if (tile.frame != adrt_workspace_list[wid].last_frame) {
		size_t axis;

		adrt_workspace_list[wid].camera.type = type;
		adrt_workspace_list[wid].camera.fov = fov;

		for (axis = 0; axis < 3; axis++) {
		    adrt_workspace_list[wid].camera.pos[axis] =
			(fastf_t)pos.v[axis];
		    adrt_workspace_list[wid].camera.focus[axis] =
			(fastf_t)foc.v[axis];
		}

		render_camera_prep (&adrt_workspace_list[wid].camera);
	    }
	    adrt_workspace_list[wid].last_frame = tile.frame;

	    render_camera_render (&adrt_workspace_list[wid].camera, &adrt_workspace_list[wid].tie, &tile, result);
	}
	break;

	case ADRT_WORK_MINMAX:
	{
	    /* result was only sized for the 3-byte op/wid header; grow it
	     * before writing the two TIE_3 min/max vectors. */
	    TIENET_BUFFER_SIZE((*result), result->ind + 2 * sizeof (TIE_3));

	    TCOPY(TIE_3, &adrt_workspace_list[wid].tie.min, 0, result->data, result->ind);
	    result->ind += sizeof (TIE_3);

	    TCOPY(TIE_3, &adrt_workspace_list[wid].tie.max, 0, result->data, result->ind);
	    result->ind += sizeof (TIE_3);
	}
	break;

	default:
	    break;
    }

#if 0
    {
	struct timeval	tv;
	static int      adrt_slave_completed = 0;
	static time_t	adrt_slave_startsec = 0;

	if (adrt_slave_startsec == 0)
	    adrt_slave_startsec = time(NULL);

	gettimeofday(&tv, NULL);
	printf("\t[Work Units Completed: %.6d  Rays: %.5d k/sec %lld]\n",
		++adrt_slave_completed,
		(int) ((TFLOAT) adrt_workspace_list[wid].tie.rays_fired / (TFLOAT) (1000 * (tv.tv_sec - adrt_slave_startsec + 1))),
		adrt_workspace_list[wid].tie.rays_fired);
	fflush(stdout);
    }
#endif

    return;
}

void
adrt_slave(int port, char *host, const char *worker_address,
	const char *tls_fingerprint, int threads)
{
    int i;
    adrt_slave_threads = threads;
    tienet_slave_init(port, host, worker_address, tls_fingerprint,
	adrt_slave_work, adrt_slave_free, ADRT_VER_KEY);

    /* Initialize all workspaces as inactive */
    for (i = 0; i < ADRT_MAX_WORKSPACE_NUM; i++)
	adrt_workspace_list[i].active = 0;
}


static void finish(int sig)
{
    bu_exit(EXIT_FAILURE, "Collected signal %d, aborting!\n", sig);
}

#if defined(SIGUSR1) || defined(SIGINFO)
static void info(int UNUSED(sig))
{
	/* something to display info about clients, threads and port. */
    return;
}
#endif

int
main(int argc, char **argv)
{
    struct adrt_slave_args args = {0};
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    int port = 0;
    int threads = 0;
    char host[64] = {0};
    int introspection;
    int operand_index;

    bu_setprogname(argv[0]);

#ifdef SIGPIPE
    /* Handle a disconnected master through the transport error path. */
    (void)signal(SIGPIPE, SIG_IGN);
#endif

    /* Default Port */
    signal(SIGINT, finish);
#ifdef SIGUSR1
    signal(SIGUSR1, info);
#endif
#ifdef SIGINFO
    signal(SIGINFO, info);
#endif

    introspection = bu_arg_introspect(&msg, &adrt_slave_grammar, argc - 1,
	(const char * const *)(argv + 1));
    if (introspection != 0) {
	bu_flog(introspection > 0 ? stdout : stderr, "%s", bu_vls_cstr(&msg));
	bu_vls_free(&msg);
	return introspection > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    operand_index = bu_arg_schema_parse_complete(&adrt_slave_schema, &args,
	&msg, argc - 1, (const char **)(argv + 1));
    if (operand_index < 0) {
	bu_log("%s\n", bu_vls_cstr(&msg));
	bu_vls_free(&msg);
	return EXIT_FAILURE;
    }
    bu_vls_free(&msg);
    if (args.help) {
	char *help = bu_arg_schema_help(&adrt_slave_schema, "adrt_slave");
	bu_flog(stdout, "%s", help ? help : "");
	bu_free(help, "adrt_slave help");
	return EXIT_SUCCESS;
    }
    if (args.version) {
	bu_flog(stdout, "%s\n", ADRT_VER_DETAIL);
	return EXIT_SUCCESS;
    }
    port = args.port;
    threads = args.threads;
    if (operand_index < argc - 1)
	bu_strlcpy(host, argv[operand_index + 1], sizeof(host));

    if (!args.worker_address) {
	if (!host[0]) {
	    if (!port)
		port = TN_SLAVE_PORT;
	    printf("running as daemon.\n");
	} else if (!port) {
	    port = TN_MASTER_PORT;
	}
    }

    adrt_slave(port, host, args.worker_address, args.tls_fingerprint, threads);

    return EXIT_SUCCESS;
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
