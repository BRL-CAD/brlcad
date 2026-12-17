/*                      M A I N . C P P
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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
/** @file nirt/main.cpp
 *
 * This program is Natalie's Interactive Ray-Tracer
 *
 */

#include "common.h"

#include "bio.h"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <set>
#include <string>
#include <vector>

/* needed on mac in c90 mode */
#ifndef HAVE_DECL_FSEEKO
#include "bio.h" /* for b_off_t */
extern "C" int fseeko(FILE *, b_off_t, int);
extern "C" b_off_t ftello(FILE *);
#endif
#include <fstream>

#include "vmath.h"
#include "brlcad_ident.h"
#include "bu/app.h"
#include "bu/env.h"
#include "bu/opt.h"
#include "bu/path.h"
#include "bu/process.h"
#include "bu/units.h"
#include "nirt_private.h"
#include "../libbu/json.hpp"

#include "linenoise.hpp"


#if defined(HAVE_POPEN) && !defined(HAVE_DECL_POPEN)
extern "C" {
    extern FILE *popen(const char *command, const char *mode);
    extern int pclose(FILE *stream);
}
#endif

/* state for -M reading */
#define RMAT_SAW_EYE    0x01
#define RMAT_SAW_ORI    0x02
#define RMAT_SAW_VR     0x04

#define NIRT_PROMPT "nirt> "
#define IO_DATA_NULL { stdout, NULL, stderr, NULL, 0 }


struct nirt_io_data {
    FILE *out;
    struct bu_vls *outfile;
    FILE *err;
    struct bu_vls *errfile;
    int using_pipe;
};

struct nirt_runtime {
    struct nirt_core_state *state;
    struct db_i *dbip;
    struct bu_vls output;
    int show_messages;
};

static int
nirt_runtime_append(struct nirt_core_state *state, void *data, int output_type)
{
    struct nirt_runtime *runtime = (struct nirt_runtime *)data;
    struct bu_vls output = BU_VLS_INIT_ZERO;
    nirt_core_log(&output, state, output_type);
    bu_vls_vlscat(&runtime->output, &output);
    bu_vls_free(&output);
    return 0;
}

static int
nirt_runtime_out(struct nirt_core_state *state, void *data)
{
    return nirt_runtime_append(state, data, NIRT_CORE_OUT);
}

static int
nirt_runtime_msg(struct nirt_core_state *state, void *data)
{
    struct nirt_runtime *runtime = (struct nirt_runtime *)data;
    return runtime->show_messages ?
	nirt_runtime_append(state, data, NIRT_CORE_MSG) : 0;
}

static int
nirt_runtime_err(struct nirt_core_state *state, void *data)
{
    return nirt_runtime_append(state, data, NIRT_CORE_ERR);
}

static struct nirt_runtime *
nirt_runtime_create(const char *database)
{
    struct db_i *dbip = db_open(database, DB_OPEN_READONLY);
    if (!dbip || db_dirbuild(dbip) < 0) {
	if (dbip)
	    db_close(dbip);
	return NULL;
    }

    struct nirt_runtime *runtime;
    BU_GET(runtime, struct nirt_runtime);
    runtime->state = nirt_core_create();
    runtime->dbip = dbip;
    runtime->output = BU_VLS_INIT_ZERO;
    runtime->show_messages = 1;
    if (!runtime->state) {
	db_close(dbip);
	BU_PUT(runtime, struct nirt_runtime);
	return NULL;
    }

    (void)nirt_core_udata(runtime->state, runtime);
    nirt_core_hook(runtime->state, nirt_runtime_out, NIRT_CORE_OUT);
    nirt_core_hook(runtime->state, nirt_runtime_msg, NIRT_CORE_MSG);
    nirt_core_hook(runtime->state, nirt_runtime_err, NIRT_CORE_ERR);
    return runtime;
}

static void
nirt_runtime_destroy(struct nirt_runtime *runtime)
{
    if (!runtime)
	return;
    nirt_core_destroy(runtime->state);
    db_close(runtime->dbip);
    bu_vls_free(&runtime->output);
    BU_PUT(runtime, struct nirt_runtime);
}

static int
nirt_runtime_command(struct nirt_runtime *runtime, const char *script)
{
    bu_vls_trunc(&runtime->output, 0);
    return nirt_core_exec(runtime->state, script);
}


/* TODO - need some libbu mechanism for subcommands a.l.a. bu_opt... */
struct nirt_help_desc {
    const char *cmd;
    const char *desc;
};
const struct nirt_help_desc nirt_help_descs[] = {
    { "dest",           "set/query output destination" },
    { "statefile",      "set/query name of state file" },
    { "dump",           "write current state of struct nirt_state to the state file" },
    { "load",           "read new state for struct nirt_state from the state file" },
    { "clear",          "clears text from the terminal screen (interactive mode only)" },
    { (char *)NULL,     NULL }
};


static void
nirt_out(struct nirt_io_data *io_data, const char *output)
{
    fprintf(io_data->out, "%s", output);
    if (io_data->out == stdout)
	fflush(stdout);
}


static void
nirt_msg(struct nirt_io_data *io_data, const char *output)
{
    nirt_out(io_data, output);
}


static void
nirt_err(struct nirt_io_data *io_data, const char *output)
{
    fprintf(io_data->err, "%s", output);
    if (io_data->err == stderr)
	fflush(stderr);
}


static size_t
list_formats(struct nirt_io_data *io_data, char ***names)
{
    size_t files, i;
    char **filearray = NULL;
    char suffix[6]="*.nrt";
    FILE *f = NULL;
    int fnddesc;

    struct bu_vls nfp = BU_VLS_INIT_ZERO;
    struct bu_vls ptf = BU_VLS_INIT_ZERO;
    struct bu_vls fl = BU_VLS_INIT_ZERO;

    /* get a nirt directory listing */
    bu_vls_printf(&nfp, "%s", bu_dir(NULL, 0, BU_DIR_DATA, "nirt", NULL));
    files = bu_file_list(bu_vls_addr(&nfp), suffix, &filearray);
    if (names)
	*names = filearray;

    /* open every nirt file we find, extract, and print the description */
    for (i = 0; i < files && !names; i++) {
	bu_vls_trunc(&ptf, 0);
	bu_vls_printf(&ptf, "%s/%s", bu_vls_addr(&nfp), filearray[i]);
	f = fopen(bu_vls_addr(&ptf), "rb");

	fnddesc = 0;
	bu_vls_trunc(&fl, 0);
	while (bu_vls_gets(&fl, f) && fnddesc == 0) {
	    if (bu_strncmp(bu_vls_addr(&fl), "# Description: ", 15) == 0) {
		fnddesc = 1;
		nirt_msg(io_data, bu_vls_addr(&fl)+15);
		nirt_msg(io_data, "\n");
	    }
	    bu_vls_trunc(&fl, 0);
	}
	fclose(f);
    }

    /* release resources */
    if (!names)
	bu_argv_free(files, filearray);
    bu_vls_free(&fl);
    bu_vls_free(&nfp);
    bu_vls_free(&ptf);

    return files;
}

static int
nirt_runtime_result(struct nirt_runtime *runtime, struct nirt_io_data *io_data,
	int ret)
{
    if (bu_vls_strlen(&runtime->output)) {
	if (ret < 0)
	    nirt_err(io_data, bu_vls_cstr(&runtime->output));
	else
	    nirt_out(io_data, bu_vls_cstr(&runtime->output));
    }

    if (ret < 0)
	return -1;
    return ret > 0 ? 1 : 0;
}


static bool
nirt_server_read(void *data, size_t length)
{
    unsigned char *bytes = (unsigned char *)data;
    while (length) {
	size_t count = fread(bytes, 1, length, stdin);
	if (!count)
	    return false;
	bytes += count;
	length -= count;
    }
    return true;
}

static int
nirt_server_exec(struct nirt_runtime *runtime, const std::string &commands,
	struct bu_vls *result)
{
    size_t offset = 0;
    int status = BRLCAD_OK;
    while (offset < commands.size()) {
	size_t end = commands.find('\n', offset);
	std::string command = commands.substr(offset,
		end == std::string::npos ? std::string::npos : end - offset);
	if (!command.empty() && command.back() == '\r')
	    command.pop_back();
	if (!command.empty()) {
	    status = nirt_runtime_command(runtime, command.c_str());
	    if (result)
		bu_vls_vlscat(result, &runtime->output);
	    if (status > 0)
		return BRLCAD_OK;
	    if (status < 0)
		return BRLCAD_ERROR;
	}
	if (end == std::string::npos)
	    break;
	offset = end + 1;
    }
    return status;
}


static int
nirt_server(const char *database)
{
    (void)setmode(fileno(stdin), O_BINARY);
    (void)setmode(fileno(stdout), O_BINARY);

    struct nirt_runtime *runtime = nirt_runtime_create(database);
    if (!runtime)
	return EXIT_FAILURE;

    struct bu_color odd = BU_COLOR_CYAN;
    struct bu_color even = BU_COLOR_YELLOW;
    struct bu_color gap = BU_COLOR_PURPLE;
    struct bu_color overlap = BU_COLOR_WHITE;
    runtime->show_messages = 0;
    if (nirt_core_configure(runtime->state, "nirt --ged-server", "", "",
		&odd, &even, &gap, &overlap) < 0 ||
	    nirt_core_init_dbip(runtime->state, runtime->dbip) < 0) {
	nirt_runtime_destroy(runtime);
	return EXIT_FAILURE;
    }

    struct bu_vls header = BU_VLS_INIT_ZERO;
    while (bu_vls_gets(&header, stdin)) {
	unsigned long long request_id = 0;
	size_t object_count = 0;
	size_t setup_length = 0;
	size_t script_length = 0;
	if (sscanf(bu_vls_cstr(&header), NIRT_SERVER_PROTOCOL " %llu %zu %zu %zu",
		&request_id, &object_count, &setup_length,
		&script_length) != 4)
	    break;

	std::vector<std::string> objects;
	objects.reserve(object_count);
	bool valid = true;
	for (size_t i = 0; i < object_count; i++) {
	    size_t object_length = 0;
	    bu_vls_trunc(&header, 0);
	    if (!bu_vls_gets(&header, stdin) ||
		    sscanf(bu_vls_cstr(&header), "%zu", &object_length) != 1) {
		valid = false;
		break;
	    }
	    std::string object(object_length, '\0');
	    if (!nirt_server_read(object.data(), object_length)) {
		valid = false;
		break;
	    }
	    objects.push_back(object);
	}
	if (!valid)
	    break;

	std::string setup(setup_length, '\0');
	if (!nirt_server_read(setup.data(), setup_length))
	    break;
	std::string script(script_length, '\0');
	if (!nirt_server_read(script.data(), script_length))
	    break;

	/* Each GED request replaces the plot while reusing prepared geometry. */
	nirt_core_clear(runtime->state, NIRT_CORE_SEGS);

	std::vector<const char *> object_argv;
	object_argv.reserve(objects.size());
	for (const std::string &object : objects)
	    object_argv.push_back(object.c_str());
	int status = nirt_core_set_objects(runtime->state,
		(int)object_argv.size(), object_argv.data()) < 0 ?
	    BRLCAD_ERROR : BRLCAD_OK;
	if (status == BRLCAD_OK)
	    status = nirt_server_exec(runtime, setup, NULL);
	struct bu_vls result = BU_VLS_INIT_ZERO;
	if (status == BRLCAD_OK) {
	    status = nirt_server_exec(runtime, script, &result);
	}
	bu_vls_trunc(&runtime->output, 0);
	if (nirt_core_flush_plot(runtime->state) < 0) {
	    status = BRLCAD_ERROR;
	    bu_vls_vlscat(&result, &runtime->output);
	}

	const char *result_string = bu_vls_cstr(&result);
	size_t result_length = bu_vls_strlen(&result);
	fprintf(stdout, NIRT_SERVER_PROTOCOL " %llu %d %zu\n",
		request_id, status, result_length);
	if (result_length)
	    fwrite(result_string, 1, result_length, stdout);
	fflush(stdout);
	bu_vls_free(&result);
	bu_vls_trunc(&header, 0);
    }

    bu_vls_free(&header);
    nirt_runtime_destroy(runtime);
    return EXIT_SUCCESS;
}


static int
nirt_runtime_exec(struct nirt_runtime *runtime, struct nirt_io_data *io_data,
	const char *script)
{
    return nirt_runtime_result(runtime, io_data,
	    nirt_runtime_command(runtime, script));
}


static int
nirt_runtime_attach(struct nirt_runtime *runtime, struct nirt_io_data *io_data)
{
    bu_vls_trunc(&runtime->output, 0);
    return nirt_runtime_result(runtime, io_data,
	    nirt_core_init_dbip(runtime->state, runtime->dbip));
}


static int
nirt_runtime_configure(struct nirt_runtime *runtime,
	const struct nirt_cli_opt_vals *optv,
	const struct bu_vls *launch_cmd)
{
    runtime->show_messages = optv->silent_mode != NIRT_CLI_SILENT_YES;
    return nirt_core_configure(runtime->state, bu_vls_cstr(launch_cmd),
	    bu_vls_cstr(&optv->filename), bu_vls_cstr(&optv->plotfile),
	    &optv->color_odd, &optv->color_even, &optv->color_gap,
	    &optv->color_ovlp);
}


/* TODO - eventually, should support separate destinations for output
 * and error. */
static void
nirt_dest_cmd(struct nirt_io_data *io_data, struct bu_vls *iline)
{
    // Destination is handled above the library level.
    FILE *newf = NULL;
    int use_pipe = 0;
    bu_vls_nibble(iline, 4);
    bu_vls_trimspace(iline);
    if (!bu_vls_strlen(iline)) {
	if (io_data->using_pipe) {
	    fprintf(io_data->out, "destination = '| %s'\n", bu_vls_addr(io_data->outfile));
	} else {
	    fprintf(io_data->out, "destination = '%s'\n", bu_vls_addr(io_data->outfile));
	}
	return;
    }
    if (bu_vls_addr(iline)[0] == '|') {
	/* We're looking for a pipe... */
	use_pipe = 1;
	bu_vls_nibble(iline, 1);
	bu_vls_trimspace(iline);
    }
    if (bu_file_exists(bu_vls_addr(iline), NULL)) {
	fprintf(io_data->err, "File %s already exists.\n", bu_vls_addr(iline));
	bu_vls_trunc(iline, 0);
	return;
    }
    if (use_pipe) {
#ifdef HAVE_POPEN
	newf = popen(bu_vls_addr(iline), "w");
	if (!newf) {
	    fprintf(io_data->err, "Cannot open pipe '%s'\n", bu_vls_addr(iline));
	} else {
	    if (io_data->using_pipe) {
		pclose(io_data->out);
		pclose(io_data->err);
	    } else {
		if (io_data->out && io_data->out != stdout)
		    fclose(io_data->out);
		if (io_data->err && io_data->err != stderr)
		    fclose(io_data->err);
	    }
	    io_data->out = newf;
	    io_data->err = newf;
	    io_data->using_pipe = 1;
	    bu_vls_sprintf(io_data->outfile, "%s", bu_vls_addr(iline));
	    bu_vls_sprintf(io_data->errfile, "%s", bu_vls_addr(iline));
	}
#else
	fprintf(stderr, "Error, support for pipe output is disabled.  Try a redirect instead.\n");
#endif
    } else {
	/* File or stdout/stderr */
	if (io_data->using_pipe) {
	    pclose(io_data->out);
	    pclose(io_data->err);
	    io_data->using_pipe = 0;
	}
	if (BU_STR_EQUAL(bu_vls_addr(iline), "default")) {
	    if (io_data->out != stdout)
		fclose(io_data->out);
	    if (io_data->err != stderr)
		fclose(io_data->err);
	    io_data->out = stdout;
	    io_data->err = stderr;
	    bu_vls_sprintf(io_data->outfile, "stdout");
	    bu_vls_sprintf(io_data->errfile, "stderr");
	} else {
	    newf = fopen(bu_vls_addr(iline), "w");
	    if (!newf) {
		fprintf(io_data->err, "Cannot open file '%s'\n", bu_vls_addr(iline));
	    } else {
		io_data->out = newf;
		io_data->err = newf;
	    }
	    bu_vls_sprintf(io_data->outfile, "%s", bu_vls_addr(iline));
	    bu_vls_sprintf(io_data->errfile, "%s", bu_vls_addr(iline));
	}
    }
    bu_vls_trunc(iline, 0);
}


static int
nirt_app_exec(struct nirt_runtime *runtime, struct bu_vls *iline,
	struct bu_vls *state_file, struct nirt_io_data *io_data)
{
    int nret = 0;

    /* A couple of the commands are application level, not
     * library level - handle them here. */
    if (BU_STR_EQUAL(bu_vls_addr(iline), "dest") || !bu_path_match("dest *", bu_vls_addr(iline), 0)) {
	nirt_dest_cmd(io_data, iline);
	return 0;
    }
    if (BU_STR_EQUAL(bu_vls_addr(iline), "dump") || !bu_path_match("dump *", bu_vls_addr(iline), 0)) {
	bu_vls_nibble(iline, 4);
	bu_vls_trimspace(iline);
	if (bu_vls_strlen(iline)) {
	    // TODO - this is lame, but matches the existing nirt behavior - need to fix it to work right...
	    fprintf(io_data->err, "Error: dump does not take arguments - output goes to the statefile %s\n", bu_vls_addr(state_file));
	    return -1;
	}
	struct bu_vls dumpstr = BU_VLS_INIT_ZERO;
	int dump_ret = nirt_runtime_command(runtime, "state -d");
	if (dump_ret < 0) {
	    nirt_err(io_data, bu_vls_cstr(&runtime->output));
	    bu_vls_free(&dumpstr);
	    return -1;
	}
	bu_vls_strcpy(&dumpstr, bu_vls_cstr(&runtime->output));
	if(BU_STR_EQUAL(bu_vls_addr(io_data->outfile), "stdout")) {
	    bu_vls_printf(&dumpstr, "dest default");
	} else {
	    bu_vls_printf(&dumpstr, "dest %s", bu_vls_addr(io_data->outfile));
	}

	FILE *sfPtr = fopen(bu_vls_addr(state_file), "wb");
	if (!sfPtr) {
	    fprintf(io_data->err, "Error: Cannot open statefile '%s'\n", bu_vls_addr(state_file));
	    bu_vls_free(&dumpstr);
	    return -1;
	}
	fprintf(sfPtr, "%s\n", bu_vls_addr(&dumpstr));
	fclose(sfPtr);
	bu_vls_free(&dumpstr);
	return 0;
    }
    if (BU_STR_EQUAL(bu_vls_addr(iline), "load") || !bu_path_match("load *", bu_vls_addr(iline), 0)) {
	bu_vls_nibble(iline, 4);
	bu_vls_trimspace(iline);
	if (bu_vls_strlen(iline)) {
	    // TODO - this is lame, but matches the existing nirt behavior - need to fix it to work right...
	    fprintf(io_data->err, "Error: load does not take arguments - input is read from the statefile %s\n", bu_vls_addr(state_file));
	    return -1;
	}

	FILE *sfPtr = fopen(bu_vls_addr(state_file), "rb");
	if (!sfPtr) {
	    fprintf(io_data->err, "Error: could not open statefile %s\n", bu_vls_addr(state_file));
	    return -1;
	} else {
	    int ret = 0;
	    struct bu_vls fl = BU_VLS_INIT_ZERO;
	    while (bu_vls_gets(&fl, sfPtr)) {
		ret = nirt_runtime_exec(runtime, io_data, bu_vls_addr(&fl));
		if (ret < 0) {
		    fprintf(io_data->err, "Error: failed to execute nirt script:\n\n%s\n\nwhen reading from statefile %s\n", bu_vls_addr(&fl), bu_vls_addr(state_file));
		    bu_vls_free(&fl);
		    fclose(sfPtr);
		    return ret;
		}
		bu_vls_trunc(&fl, 0);
	    }
	    bu_vls_free(&fl);
	}
	fclose(sfPtr);
	return 0;
    }
    if (BU_STR_EQUAL(bu_vls_addr(iline), "statefile") || !bu_path_match("statefile *", bu_vls_addr(iline), 0)) {
	bu_vls_nibble(iline, 9);
	bu_vls_trimspace(iline);
	if (!bu_vls_strlen(iline)) {
	    fprintf(io_data->out, "statefile = '%s'\n", bu_vls_addr(state_file));
	    return 0;
	}
	bu_vls_sprintf(state_file, "%s", bu_vls_addr(iline));
	return 0;
    }
    if (BU_STR_EQUAL(bu_vls_addr(iline), "?")) {
	// Get library documentation and add app level help to it.
	(void)nirt_runtime_exec(runtime, io_data, "?");
	fprintf(io_data->out, "\n");

	const struct nirt_help_desc *hd;
	for (hd = nirt_help_descs; hd->cmd != NULL; hd++) {
	    fprintf(io_data->out, "%*s %s\n", 14, hd->cmd, hd->desc);
	}

	return 0;
    }

    /* Not one of the command level commands - up to the library */
    nret = nirt_runtime_exec(runtime, io_data, bu_vls_addr(iline));

    return nret;
}

static bool
parse_replay_id(const char *value, unsigned long long &id)
{
    if (!value) return false;
    while (std::isspace(static_cast<unsigned char>(*value))) value++;
    if (!value[0] || value[0] == '-')
	return false;

    char *end = NULL;
    errno = 0;
    id = std::strtoull(value, &end, 10);
    return errno == 0 && end != value && *end == '\0';
}

struct ReplayOptions {
    std::string file;
    unsigned long long id = 0;
    bool id_set = false;
};

static int
replay_file_option(struct bu_vls *msg, size_t argc, const char **argv, void *data)
{
    BU_OPT_CHECK_ARGV0(msg, argc, argv, "replay file");
    if (!argv[0][0]) {
	if (msg) bu_vls_printf(msg, "--replay requires a JSON file\n");
	return -1;
    }
    static_cast<ReplayOptions *>(data)->file = argv[0];
    return 1;
}

static int
replay_id_option(struct bu_vls *msg, size_t argc, const char **argv, void *data)
{
    BU_OPT_CHECK_ARGV0(msg, argc, argv, "replay ray ID");
    ReplayOptions &replay = *static_cast<ReplayOptions *>(data);
    if (!parse_replay_id(argv[0], replay.id)) {
	if (msg) bu_vls_printf(msg, "--ray-id requires a nonnegative integer\n");
	return -1;
    }
    replay.id_set = true;
    return 1;
}


int
main(int argc, const char **argv)
{
    char **names = NULL;
    char *buf = NULL;
    char *dot = NULL;
    const char *np = NULL;
    const char *units_str = NULL;
    double scan[16] = MAT_INIT_ZERO;
    int ac = 0;
    int nret = 0;
    int ret = 0;
    int status = 0;
    linenoise::linenoiseState *l = NULL;
    mat_t m;
    mat_t q;
    size_t fmtcnt = 0;
    size_t i = 0;
    size_t prec = std::numeric_limits<fastf_t>::max_digits10;
    std::string line;
    struct bu_vls iline = BU_VLS_INIT_ZERO;
    struct bu_vls launch_cmd = BU_VLS_INIT_ZERO;
    struct bu_vls msg = BU_VLS_INIT_ZERO;
    struct bu_vls ncmd = BU_VLS_INIT_ZERO;
    struct bu_vls nirt_debug = BU_VLS_INIT_ZERO;
    struct bu_vls optparse_msg = BU_VLS_INIT_ZERO;
    struct bu_vls state_file = BU_VLS_INIT_ZERO;
    struct nirt_runtime *runtime = NULL;
    struct db_i *dbip = NULL;
    struct nirt_io_data io_data = IO_DATA_NULL;
    ReplayOptions replay;

    /* These bu_opt_desc_opts settings approximate the old struct nirt_state help formatting */
    struct bu_opt_desc_opts dopts = { BU_OPT_ASCII, 1, 15, 65, NULL, NULL, NULL, 1, NULL, NULL };
    struct nirt_cli_opt_vals optv = NIRT_CLI_OPT_INIT;
    struct bu_opt_desc *d = nirt_cli_opt_desc(&optv);
    {
	size_t option_count = 0;
	while (d[option_count].shortopt || d[option_count].longopt) option_count++;
	d = static_cast<struct bu_opt_desc *>(bu_realloc(d,
	    (option_count + 3) * sizeof(struct bu_opt_desc), "nirt opt desc"));
	BU_OPT(d[option_count], "", "replay", "file", replay_file_option,
	    &replay, "replay a GQA ray record");
	BU_OPT(d[option_count + 1], "", "ray-id", "id", replay_id_option,
	    &replay, "select the replay ray ID");
	BU_OPT_NULL(d[option_count + 2]);
    }

    if (argc == 0 || !argv)
	return -1;

    if (argc == 3 && BU_STR_EQUAL(argv[1], "--ged-server")) {
	bu_setprogname(argv[0]);
	return nirt_server(argv[2]);
    }

    /* Store the full execution command as a string so we can report it back in
     * output if we want to.  Do this before anything alters the argc/argv
     * values. */
    for (int ic = 0; ic < argc - 1; ic++) {
	if (strchr(argv[ic], ' ')) {
	    bu_vls_printf(&launch_cmd, "\"%s\" ", argv[ic]);
	} else {
	    bu_vls_printf(&launch_cmd, "%s ", argv[ic]);
	}
    }
    if (strchr(argv[argc-1], ' ')) {
	bu_vls_printf(&launch_cmd, "\"%s\" ", argv[argc-1]);
    } else {
	bu_vls_printf(&launch_cmd, "%s", argv[argc-1]);
    }

    /* Let libbu know where we are */
    bu_setprogname(argv[0]);

    argv++; argc--;

    ac = bu_opt_parse(&optparse_msg, argc, (const char **)argv, d);
    if (ac < 0) {
	bu_free(d, "nirt opt desc");
	nirt_cli_opt_vals_free(&optv);
	bu_exit(EXIT_FAILURE, "ERROR: option parsing failed\n%s", bu_vls_cstr(&optparse_msg));
    } else if (ac > 0) {
	size_t badopts = 0;
	for (i=0; i<(size_t)ac; i++) {
	    if (argv[i][0] == '-') {
		bu_log("ERROR: unrecognized option %s\n", argv[i]);
		badopts++;
	    }
	}
	if (badopts) {
	    bu_free(d, "nirt opt desc");
	    nirt_cli_opt_vals_free(&optv);
	    bu_exit(EXIT_FAILURE, "Exiting.\n");
	}
    }
    bu_vls_free(&optparse_msg);

    const bool replay_requested = !replay.file.empty() || replay.id_set;
    if (replay_requested && replay.file.empty())
	bu_exit(EXIT_FAILURE, "--ray-id requires --replay FILE\n");
    if (replay_requested && !replay.id_set)
	bu_exit(EXIT_FAILURE, "--replay requires --ray-id N\n");
    if (ac < 1 && !optv.print_help && !optv.show_formats)
	bu_exit(EXIT_FAILURE, "A database file is required\n");

    BU_GET(io_data.outfile, struct bu_vls);
    BU_GET(io_data.errfile, struct bu_vls);
    // Start out using the standard channels until a dest command tells us otherwise.
    io_data.out = stdout;
    io_data.err = stderr;
    bu_vls_init(io_data.outfile);
    bu_vls_init(io_data.errfile);
    bu_vls_sprintf(io_data.outfile, "stdout");
    bu_vls_sprintf(io_data.errfile, "stderr");

    if (optv.show_formats) {
	/* Print available header formats and exit */
	nirt_msg(&io_data, "Formats available:\n");
	list_formats(&io_data, NULL);
	ret = EXIT_SUCCESS;
	goto done;
    }

    /* If we've been asked to print help or don't know what to do, print help
     * and exit */
    if (optv.print_help || (optv.silent_mode == NIRT_CLI_SILENT_YES && optv.verbose_mode)) {
	char *help = bu_opt_describe(d, &dopts);
	ret = (optv.print_help) ? EXIT_SUCCESS : EXIT_FAILURE;
	/* if nirt_debug exists, we assume we are being run from libged, so don't print
	 * output not relevant in embedded context
	 */
	if (bu_vls_strlen(&nirt_debug) > 0) {
	    dopts.reject = "M"; // reject 'M' option when printing within libged
	    bu_vls_sprintf(&msg, "Usage: nirt [options] [objects] [x y z]...\n\nOptions:\n%s\n", help);
	} else {
	    bu_vls_sprintf(&msg, "Usage: nirt [options] model.g [objects]...\n\nOptions:\n%s\n", help);
	}
	nirt_out(&io_data, bu_vls_cstr(&msg));
	if (help)
	    bu_free(help, "help str");
	goto done;
    }

    if (optv.verbose_mode)
	optv.silent_mode = NIRT_CLI_SILENT_NO;

    /* Check if we're on a terminal or not - it has implications for the modes */
    if (optv.silent_mode == NIRT_CLI_SILENT_UNSET) {
	optv.silent_mode = (bu_file_is_terminal(stdin)) ? NIRT_CLI_SILENT_NO : NIRT_CLI_SILENT_YES;
    }

    if (optv.silent_mode != NIRT_CLI_SILENT_YES && optv.header_mode) {
	nirt_msg(&io_data, brlcad_ident("Natalie's Interactive Ray Tracer"));
    }

    /* let users know that other output styles are available */
    if (optv.silent_mode != NIRT_CLI_SILENT_YES) {
	nirt_msg(&io_data, "Output format:");
	if (optv.file_cnt == 0) {
	    nirt_msg(&io_data, " default");
	} else {
	    struct bu_vls fname = BU_VLS_INIT_ZERO;
	    bu_path_component(&fname, bu_vls_cstr(&optv.filename), BU_PATH_BASENAME_EXTLESS);
	    nirt_msg(&io_data, " ");
	    nirt_msg(&io_data, bu_vls_cstr(&fname));
	    bu_vls_free(&fname);
	}
	nirt_msg(&io_data, " (specify -L option for descriptive listing)\n");

	fmtcnt = list_formats(&io_data, &names);
	if (fmtcnt > 0) {
	    i = 0;
	    nirt_msg(&io_data, "Formats available:");
	    do {
		/* trim off any filename suffix */
		dot = strchr(names[i], '.');
		if (dot)
		    *dot = '\0';

		nirt_msg(&io_data, " ");
		nirt_msg(&io_data, names[i]);
	    } while (++i < fmtcnt);

	    nirt_msg(&io_data, " (specify via -f option)\n");
	}
	bu_argv_free(fmtcnt, names);
    }

    /* OK, from here on out we are actually going to be working with NIRT
     * itself.  Set up the initial environment */

    if (optv.silent_mode != NIRT_CLI_SILENT_YES) {
	bu_vls_sprintf(&msg, "Database file:  '%s'\n", argv[0]);
	nirt_msg(&io_data, bu_vls_cstr(&msg));
    }
    if (optv.silent_mode != NIRT_CLI_SILENT_YES)
	nirt_msg(&io_data, "Building the directory...\n");
    runtime = nirt_runtime_create(argv[0]);
    if (!runtime) {
	bu_vls_sprintf(&msg, "Unable to open db file %s\n", argv[0]);
	nirt_err(&io_data, bu_vls_cstr(&msg));
	ret = EXIT_FAILURE;
	goto done;
    }
    dbip = runtime->dbip;
    RT_CK_DBI(dbip);

    if (nirt_runtime_configure(runtime, &optv, &launch_cmd) != BRLCAD_OK) {
	nirt_err(&io_data, "nirt state configuration failed\n");
	ret = EXIT_FAILURE;
	goto done;
    }

    /* If any of the options require state setup, run the appropriate commands
     * to put the struct nirt_state environment in the correct state. */

    if (optv.silent_mode != NIRT_CLI_SILENT_UNSET) {
	bu_vls_sprintf(&ncmd, "state silent_mode %d", optv.silent_mode);
	(void)nirt_runtime_exec(runtime, &io_data, bu_vls_cstr(&ncmd));
    }

    if (optv.current_center) {
	(void)nirt_runtime_exec(runtime, &io_data, "backout 0");
    }

    if (optv.use_air) {
	bu_vls_sprintf(&ncmd, "useair %d", optv.use_air);
	(void)nirt_runtime_exec(runtime, &io_data, bu_vls_cstr(&ncmd));
    }

    if (optv.overlap_claims) {
	switch (optv.overlap_claims) {
	    case NIRT_CLI_OVLP_RESOLVE:
		(void)nirt_runtime_exec(runtime, &io_data, "overlap_claims resolve");
		break;
	    case NIRT_CLI_OVLP_REBUILD_FASTGEN:
		(void)nirt_runtime_exec(runtime, &io_data, "overlap_claims rebuild_fastgen");
		break;
	    case NIRT_CLI_OVLP_REBUILD_ALL:
		(void)nirt_runtime_exec(runtime, &io_data, "overlap_claims rebuild_all");
		break;
	    case NIRT_CLI_OVLP_RETAIN:
		(void)nirt_runtime_exec(runtime, &io_data, "overlap_claims retain");
		break;
	    default:
		bu_exit(EXIT_FAILURE, "Unknown overlap_claims value: %d\n", optv.overlap_claims);
		break;
	}
    }

    if (bu_vls_strlen(&optv.nirt_debug) > 0) {
	// when we're explicitly calling within libged, ignore
	if (!BU_STR_EQUAL(bu_vls_cstr(&optv.nirt_debug), "ged")) {
	    bu_vls_sprintf(&ncmd, "debug -V NIRT %s", bu_vls_cstr(&optv.nirt_debug));
	    (void)nirt_runtime_exec(runtime, &io_data, bu_vls_cstr(&ncmd));
	}
    }

    /* Initialize the attribute list before we do the drawing, since
     * setting attrs with no objects drawn won't trigger a prep */
    if (BU_PTBL_LEN(&optv.attrs) > 0) {
	bu_vls_sprintf(&ncmd, "attr");
	for (i = 0; i < BU_PTBL_LEN(&optv.attrs); i++) {
	    const char *a = (const char *)BU_PTBL_GET(&optv.attrs, i);
	    bu_vls_printf(&ncmd, " %s", a);
	}
	(void)nirt_runtime_exec(runtime, &io_data, bu_vls_cstr(&ncmd));
    }

    /* If we have a non-zero center point, set it */
    if (!VNEAR_ZERO(optv.center_model, VUNITIZE_TOL)) {
	vect_t cml;
	VSCALE(cml, optv.center_model, dbip->dbi_base2local);
	bu_vls_sprintf(&ncmd, "xyz %0.17f %0.17f %0.17f;", V3ARGS(cml));
	(void)nirt_runtime_exec(runtime, &io_data, bu_vls_cstr(&ncmd));
    }

    /* Draw the initial set of objects, if supplied */
    if (ac > 1) {
	bu_vls_sprintf(&ncmd, "draw");
	for (i = 1; i < (size_t)ac; i++) {
	    bu_vls_printf(&ncmd, " %s", argv[i]);
	}
	(void)nirt_runtime_exec(runtime, &io_data, bu_vls_cstr(&ncmd));
    }

    if (nirt_runtime_attach(runtime, &io_data) < 0) {
	nirt_err(&io_data, "nirt database initialization failed\n");
	ret = EXIT_FAILURE;
	goto done;
    }
    /* Report Database info */
    if (optv.silent_mode != NIRT_CLI_SILENT_YES) {
	units_str = bu_units_string(dbip->dbi_local2base);
	bu_vls_sprintf(&msg, "Database title: '%s'\n", dbip->dbi_title);
	nirt_msg(&io_data, bu_vls_cstr(&msg));
	bu_vls_sprintf(&msg, "Database units: '%s'\n", (units_str) ? units_str : "Unknown units");
	nirt_msg(&io_data, bu_vls_cstr(&msg));
	(void)nirt_runtime_exec(runtime, &io_data, "state model_bounds");
    }

    /* Initialize the state file to "nirt_state" */
    bu_vls_sprintf(&state_file, "nirt_state");

    /* If we ended up with scripts to run before interacting, run them */
    if (BU_PTBL_LEN(&optv.init_scripts) > 0) {
	for (i = 0; i < BU_PTBL_LEN(&optv.init_scripts); i++) {
	    const char *a = (const char *)BU_PTBL_GET(&optv.init_scripts, i);
	    if (nirt_runtime_exec(runtime, &io_data, a) == 1) {
		goto done;
	    }
	}
    }

    if (replay_requested) {
	try {
	    std::ifstream replay_stream(replay.file.c_str());
	    if (!replay_stream) {
		bu_vls_sprintf(&msg, "Unable to open replay file %s\n",
		    replay.file.c_str());
		nirt_err(&io_data, bu_vls_cstr(&msg));
		ret = EXIT_FAILURE;
		goto done;
	    }
	    nlohmann::json replay_json;
	    replay_stream >> replay_json;
	    if (!replay_json.is_object() ||
		!replay_json.contains("schema_version") ||
		!replay_json["schema_version"].is_number_unsigned() ||
		(replay_json["schema_version"].get<unsigned int>() != 1 &&
		 replay_json["schema_version"].get<unsigned int>() != 2) ||
		!replay_json.contains("rays") || !replay_json["rays"].is_array()) {
		nirt_err(&io_data,
		    "Replay file must use schema version 1 or 2 and contain a rays array\n");
		ret = EXIT_FAILURE;
		goto done;
	    }
	    const nlohmann::json *ray = NULL;
	    for (const auto &candidate : replay_json["rays"]) {
		if (candidate.contains("ray_id") &&
		    candidate["ray_id"].is_number_unsigned() &&
		    candidate["ray_id"].get<unsigned long long>() == replay.id) {
		    if (ray) {
			bu_vls_sprintf(&msg,
			    "Ray ID %llu occurs more than once in %s\n",
			    replay.id, replay.file.c_str());
			nirt_err(&io_data, bu_vls_cstr(&msg));
			ret = EXIT_FAILURE;
			goto done;
		    }
		    ray = &candidate;
		}
	    }
	    if (!ray || !ray->contains("origin_mm") || !ray->contains("direction") ||
		!(*ray)["origin_mm"].is_array() || !(*ray)["direction"].is_array() ||
		(*ray)["origin_mm"].size() != 3 || (*ray)["direction"].size() != 3) {
		bu_vls_sprintf(&msg,
		    "Ray %llu was not found or is malformed in %s\n",
		    replay.id, replay.file.c_str());
		nirt_err(&io_data, bu_vls_cstr(&msg));
		ret = EXIT_FAILURE;
		goto done;
	    }
	    point_t origin;
	    vect_t direction;
	    for (int coord = 0; coord < 3; coord++) {
		if (!(*ray)["origin_mm"][coord].is_number() ||
		    !(*ray)["direction"][coord].is_number()) {
		    nirt_err(&io_data, "Replay ray coordinates must be numeric\n");
		    ret = EXIT_FAILURE;
		    goto done;
		}
		origin[coord] = (*ray)["origin_mm"][coord].get<double>() *
		    dbip->dbi_base2local;
		direction[coord] = (*ray)["direction"][coord].get<double>();
		if (!std::isfinite(origin[coord]) ||
		    !std::isfinite(direction[coord])) {
		    nirt_err(&io_data,
			"Replay ray contains non-finite coordinates\n");
		    ret = EXIT_FAILURE;
		    goto done;
		}
	    }
	    const fastf_t direction_magnitude = MAGNITUDE(direction);
	    if (!std::isfinite(direction_magnitude) ||
		direction_magnitude <= VUNITIZE_TOL) {
		nirt_err(&io_data, "Replay ray has a zero direction\n");
		ret = EXIT_FAILURE;
		goto done;
	    }
	    bu_vls_sprintf(&msg, "Replaying ray %llu from %s\n",
		replay.id, replay.file.c_str());
	    nirt_msg(&io_data, bu_vls_cstr(&msg));
	    bu_vls_sprintf(&ncmd,
		"backout 0; xyz %.17g %.17g %.17g; "
		"dir %.17g %.17g %.17g; s",
		origin[0], origin[1], origin[2],
		direction[0], direction[1], direction[2]);
	    if (nirt_runtime_exec(runtime, &io_data, bu_vls_cstr(&ncmd)) < 0) {
		nirt_err(&io_data, "Replay shot failed\n");
		ret = EXIT_FAILURE;
		goto done;
	    }
	    ret = EXIT_SUCCESS;
	    goto done;
	} catch (const std::exception &e) {
	    bu_vls_sprintf(&msg, "Unable to parse replay file %s: %s\n",
		replay.file.c_str(), e.what());
	    nirt_err(&io_data, bu_vls_cstr(&msg));
	    ret = EXIT_FAILURE;
	    goto done;
	}
    }

    /* If we're supposed to read matrix input from stdin instead of interacting, do that */
    if (optv.read_matrix) {
	while ((buf = rt_read_cmd(stdin)) != (char *) 0) {
	    if (bu_strncmp(buf, "eye_pt", 6) == 0) {
		struct bu_vls eye_pt_cmd = BU_VLS_INIT_ZERO;

		bu_vls_sprintf(&eye_pt_cmd, "xyz %s", buf + 6);

		if (nirt_runtime_exec(runtime, &io_data, bu_vls_cstr(&eye_pt_cmd)) < 0) {
		    bu_vls_free(&eye_pt_cmd);
		    nirt_err(&io_data, "nirt: read_mat(): Failed to read eye_pt\n");
		    ret = EXIT_FAILURE;
		    goto done;
		}

		bu_vls_free(&eye_pt_cmd);
		status |= RMAT_SAW_EYE;
	    } else if (bu_strncmp(buf, "orientation", 11) == 0) {
		if (sscanf(buf + 11, "%lf%lf%lf%lf", &scan[X], &scan[Y], &scan[Z], &scan[W]) != 4) {
		    nirt_err(&io_data, "nirt: read_mat(): Failed to read orientation\n");
		    ret = EXIT_FAILURE;
		    goto done;
		}

		MAT_COPY(q, scan);
		quat_quat2mat(m, q);
		//bn_mat_print("view matrix", m);
		status |= RMAT_SAW_ORI;
	    } else if (bu_strncmp(buf, "viewrot", 7) == 0) {
		if (sscanf(buf + 7,
			    "%lf%lf%lf%lf%lf%lf%lf%lf%lf%lf%lf%lf%lf%lf%lf%lf",
			    &scan[0], &scan[1], &scan[2], &scan[3],
			    &scan[4], &scan[5], &scan[6], &scan[7],
			    &scan[8], &scan[9], &scan[10], &scan[11],
			    &scan[12], &scan[13], &scan[14], &scan[15]) != 16) {
		    bu_exit(1, "nirt: read_mat(): Failed to read viewrot\n");
		}

		MAT_COPY(m, scan);
		//bn_mat_print("view matrix", m);
		status |= RMAT_SAW_VR;
	    }
	}
	if ((status & RMAT_SAW_EYE) == 0) {
	    nirt_err(&io_data, "nirt: read_mat(): Was given no eye_pt\n");
	    ret = EXIT_FAILURE;
	    goto done;
	}
	if ((status & (RMAT_SAW_ORI | RMAT_SAW_VR)) == 0) {
	    nirt_err(&io_data, "nirt: read_mat(): Was given no orientation or viewrot\n");
	    ret = EXIT_FAILURE;
	    goto done;
	}

	// Now, construct a dir command line from the m matrix
	bu_vls_sprintf(&ncmd, "dir %.*f %.*f %.*f", (int)prec, -m[8], (int)prec, -m[9], (int)prec, -m[10]);
	if (nirt_runtime_exec(runtime, &io_data, bu_vls_cstr(&ncmd)) < 0) {
	    nirt_err(&io_data, "nirt: read_mat(): Failed to set the view direction\n");
	    ret = EXIT_FAILURE;
	    goto done;
	}

	if (nirt_runtime_exec(runtime, &io_data, "s") < 0) {
	    nirt_err(&io_data, "nirt: read_mat(): Shot failed\n");
	    ret = EXIT_FAILURE;
	    goto done;
	}
	ret = EXIT_SUCCESS;
	goto done;
    }


    /* Start the interactive loop */
    np = (optv.silent_mode == NIRT_CLI_SILENT_YES) ? "": NIRT_PROMPT;
    l = new linenoise::linenoiseState();
    l->SetPrompt(np);
    line.clear();
    while (true) {
	auto quit = l->Readline(line);
	if (quit)
	    break;

	bu_vls_sprintf(&iline, "%s", line.c_str());
	line.clear();
	bu_vls_trimspace(&iline);

	if (!bu_vls_strlen(&iline))
	    continue;

	l->AddHistory(bu_vls_cstr(&iline));

	/* The "clear" command only makes sense in interactive
	 * mode */
	if (BU_STR_EQUAL(bu_vls_cstr(&iline), "clear")) {
	    l->ClearScreen();
	    bu_vls_trunc(&iline, 0);
	    continue;
	}

	nret = nirt_app_exec(runtime, &iline, &state_file, &io_data);
	if (nret == 1)
	    goto done;
	bu_vls_trunc(&iline, 0);
    }

done:
    delete l;
    bu_vls_free(&launch_cmd);
    bu_vls_free(&msg);
    bu_vls_free(&ncmd);
    bu_vls_free(&iline);
    nirt_cli_opt_vals_free(&optv);
    bu_free(d, "nirt opt desc");

    if (io_data.using_pipe) {
	pclose(io_data.out);
	pclose(io_data.err);
    } else {
	if (io_data.out != stdout)
	    fclose(io_data.out);
	if (io_data.err != stderr)
	    fclose(io_data.err);
    }

    bu_vls_free(io_data.outfile);
    bu_vls_free(io_data.errfile);
    BU_PUT(io_data.outfile, struct bu_vls);
    BU_PUT(io_data.errfile, struct bu_vls);
    nirt_runtime_destroy(runtime);

    return ret;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
