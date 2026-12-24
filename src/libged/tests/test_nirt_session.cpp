/* BRL-CAD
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

#include "common.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bv/plot3.h"
#include "bv/vlist.h"
#include "ged.h"
#include "rt/vlist.h"
#include "wdb.h"
#include "../../nirt/nirt_private.h"

struct test_nirt_engine {
    struct nirt_core_state *state;
    struct db_i *dbip;
    struct bu_vls output;
    int attached;
};

static struct test_nirt_engine engine = {NULL, NULL, BU_VLS_INIT_ZERO, 0};

static int
engine_append(struct nirt_core_state *state, void *, int output_type)
{
    struct bu_vls output = BU_VLS_INIT_ZERO;
    nirt_core_log(&output, state, output_type);
    bu_vls_vlscat(&engine.output, &output);
    bu_vls_free(&output);
    return 0;
}

static int engine_out(struct nirt_core_state *state, void *data)
{ return engine_append(state, data, NIRT_CORE_OUT); }
static int engine_msg(struct nirt_core_state *, void *)
{ return 0; }
static int engine_err(struct nirt_core_state *state, void *data)
{ return engine_append(state, data, NIRT_CORE_ERR); }

static void
engine_destroy(void)
{
    nirt_core_destroy(engine.state);
    engine.state = NULL;
    engine.dbip = NULL;
    engine.attached = 0;
    bu_vls_free(&engine.output);
}

static int
engine_create(struct ged *gedp)
{
    engine.state = nirt_core_create();
    engine.dbip = gedp->dbip;
    engine.output = BU_VLS_INIT_ZERO;
    engine.attached = 0;
    if (!engine.state)
	return BRLCAD_ERROR;
    (void)nirt_core_udata(engine.state, &engine);
    nirt_core_hook(engine.state, engine_out, NIRT_CORE_OUT);
    nirt_core_hook(engine.state, engine_msg, NIRT_CORE_MSG);
    nirt_core_hook(engine.state, engine_err, NIRT_CORE_ERR);
    return BRLCAD_OK;
}

static void
check(bool condition, const char *message)
{
    if (!condition) {
	bu_log("nirt session: %s\n", message);
	exit(EXIT_FAILURE);
    }
}

static void
check_result(struct ged *gedp, int actual_ret, int expected_ret,
	const char *expected_output, const char *message)
{
    if (actual_ret == expected_ret &&
	BU_STR_EQUAL(bu_vls_cstr(gedp->ged_result_str), expected_output))
	return;

    bu_log("nirt session: %s\nexpected return: %d\nactual return: %d\n"
	    "expected output: [%s]\nactual output: [%s]\n", message,
	    expected_ret, actual_ret, expected_output,
	    bu_vls_cstr(gedp->ged_result_str));
    exit(EXIT_FAILURE);
}

static void
check_error(struct ged *gedp, int actual_ret, const char *expected_output,
	const char *message)
{
    if (actual_ret == BRLCAD_ERROR &&
	(!expected_output[0] ||
	 strstr(bu_vls_cstr(gedp->ged_result_str), expected_output)))
	return;

    bu_log("nirt session: %s\nexpected an error containing: [%s]\n"
	    "actual return: %d\nactual output: [%s]\n", message,
	    expected_output, actual_ret, bu_vls_cstr(gedp->ged_result_str));
    exit(EXIT_FAILURE);
}

static void
check_contains(struct ged *gedp, int actual_ret, const char *expected_output,
	const char *message)
{
    if (actual_ret == BRLCAD_OK &&
	    strstr(bu_vls_cstr(gedp->ged_result_str), expected_output))
	return;

    bu_log("nirt session: %s\nexpected output containing: [%s]\n"
	    "actual return: %d\nactual output: [%s]\n", message,
	    expected_output, actual_ret, bu_vls_cstr(gedp->ged_result_str));
    exit(EXIT_FAILURE);
}

static int
engine_init(struct ged *gedp)
{
    return engine.state ? BRLCAD_OK : engine_create(gedp);
}

static int
engine_attach(void)
{
    if (engine.attached)
	return BRLCAD_OK;
    if (nirt_core_init_dbip(engine.state, engine.dbip) < 0)
	return BRLCAD_ERROR;
    engine.attached = 1;
    return BRLCAD_OK;
}

static int
engine_reset(struct ged *gedp)
{
    engine_destroy();
    return engine_create(gedp);
}

static int
nirt_exec(struct ged *gedp, const char *script)
{
    bu_vls_trunc(&engine.output, 0);
    int ret = nirt_core_exec(engine.state, script);
    bu_vls_strcpy(gedp->ged_result_str, bu_vls_cstr(&engine.output));
    if (ret < 0)
	return BRLCAD_ERROR;
    return ret > 0 ? GED_EXIT : BRLCAD_OK;
}

static int
nirt_configure(void)
{
    struct bu_color odd = BU_COLOR_CYAN;
    struct bu_color even = BU_COLOR_YELLOW;
    struct bu_color gap = BU_COLOR_PURPLE;
    struct bu_color overlap = BU_COLOR_WHITE;
    return nirt_core_configure(engine.state, "nirt session test", "", "",
	    &odd, &even, &gap, &overlap) < 0 ? BRLCAD_ERROR : BRLCAD_OK;
}

static int
create_fixture(const char *path)
{
    struct rt_wdb *wdbp = wdb_fopen(path);
    if (!wdbp)
	return 0;

    point_t minimum = {-3.0, -1.0, -1.0};
    point_t maximum = {-1.0, 1.0, 1.0};
    int success = mk_id_units(wdbp, "NIRT session regression geometry", "mm") == 0;
    success = success && mk_rpp(wdbp, "left.s", minimum, maximum) == 0;
    success = success && mk_region1(wdbp, "left.r", "left.s", NULL, NULL, NULL) == 0;

    VSET(minimum, 1.0, -1.0, -1.0);
    VSET(maximum, 3.0, 1.0, 1.0);
    success = success && mk_rpp(wdbp, "right.s", minimum, maximum) == 0;
    success = success && mk_region1(wdbp, "right.r", "right.s", NULL, NULL, NULL) == 0;

    wdb_close(wdbp);
    return success;
}

static void
check_state_commands(struct ged *gedp)
{
    check_result(gedp, nirt_exec(gedp, "useair 1;useair"), BRLCAD_OK,
	"use_air = 1\n", "useair state persists");
    check_result(gedp, nirt_exec(gedp, "backout 0;backout"), BRLCAD_OK,
	"backout = 0\n", "backout state persists");
    check_result(gedp, nirt_exec(gedp, "units cm;units"), BRLCAD_OK,
	"units = 'cm'\n", "unit state persists");
    check_result(gedp, nirt_exec(gedp, "overlap_claims retain;overlap_claims"),
	BRLCAD_OK, "retain (3)\n", "overlap policy state persists");
    check_result(gedp, nirt_exec(gedp, "color odd"), BRLCAD_OK,
	"0 255 255\n", "default odd plot color is available");
    check_result(gedp, nirt_exec(gedp, "color gap 1/2/3"), BRLCAD_OK,
	"1 2 3\n", "plot colors can be changed");
    check_result(gedp, nirt_exec(gedp, "units mm;xyz 1 2 3;xyz"), BRLCAD_OK,
	"(x, y, z) = (1.00, 2.00, 3.00)\n", "target coordinates persist");
    check_result(gedp, nirt_exec(gedp, "center -1 -2 -3;center"), BRLCAD_OK,
	"(x, y, z) = (-1.00, -2.00, -3.00)\n", "center aliases target coordinates");
    check_result(gedp, nirt_exec(gedp, "dir 0 -2 0;dir"), BRLCAD_OK,
	"(x, y, z) = (0.00, -1.00, 0.00)\n", "direction vectors are normalized");
    check_result(gedp, nirt_exec(gedp, "ae 90 30;ae"), BRLCAD_OK,
	"(az, el) = (90.00, 30.00)\n", "azimuth and elevation persist");
    check_result(gedp, nirt_exec(gedp, "hv 4 5 6;hv"), BRLCAD_OK,
	"(h, v, d) = (4.00, 5.00, 6.00)\n", "grid coordinates persist");
    check_result(gedp, nirt_exec(gedp, "xyz 7 8 9;print x_orig y_orig z_orig"),
	BRLCAD_OK, "7\n8\n9\n", "individual output values can be queried");
}

static void
check_invalid_commands(struct ged *gedp)
{
    check_error(gedp, nirt_exec(gedp, "backout 2"), "backout must be set",
	"invalid backout value fails");
    check_error(gedp, nirt_exec(gedp, "useair invalid"), "value read failure",
	"invalid useair value fails");
    check_error(gedp, nirt_exec(gedp, "units not_a_unit"), "Invalid unit specification",
	"invalid units fail");
    check_error(gedp, nirt_exec(gedp, "overlap_claims invalid"),
	"Invalid overlap_claims specification", "invalid overlap policy fails");
    check_error(gedp, nirt_exec(gedp, "dir 1 2"), "Usage:  dir",
	"incomplete direction fails");
    check_error(gedp, nirt_exec(gedp, "ae 361 0"), "|azimuth| <= 360",
	"out-of-range azimuth fails");
    check_error(gedp, nirt_exec(gedp, "color unknown"), "Usage:  color",
	"unknown plot color fails safely");
    check_error(gedp, nirt_exec(gedp, "fmt p \"%n\" reg_name"),
	"could not find valid format specifier", "unsafe format specifier fails");
    check_error(gedp, nirt_exec(gedp, "not_a_nirt_command"), "",
	"unknown command fails");
}

static void
check_geometry_commands(struct ged *gedp)
{
    const char *formats =
	"fmt r \"\";fmt h \"\";fmt p \"%s\\n\" reg_name;"
	"fmt f \"\";fmt m \"MISS\\n\";fmt o \"\";fmt g \"\"";
    check_result(gedp, nirt_exec(gedp, formats), BRLCAD_OK, "",
	"deterministic test formats install");
    check_result(gedp, nirt_exec(gedp,
	"draw left.r right.r;xyz 0 0 0;dir -1 0 0;backout 1;s"),
	BRLCAD_OK, "right.r\nleft.r\n", "draw and shoot process both regions");
    check_result(gedp, nirt_exec(gedp, "useair 0;s"), BRLCAD_OK,
	"right.r\nleft.r\n", "disabling air reprepares the active geometry");
    check_result(gedp, nirt_exec(gedp, "useair 1;s"), BRLCAD_OK,
	"right.r\nleft.r\n", "enabling air reprepares the active geometry");
    check_result(gedp, nirt_exec(gedp, "erase right.r;s"), BRLCAD_OK,
	"left.r\n", "erase removes a region from subsequent shots");
    check_result(gedp, nirt_exec(gedp, "erase left.r;s"), BRLCAD_OK, "",
	"erasing the final region leaves no stale geometry");
    check_error(gedp, nirt_exec(gedp, "draw missing.r;s"),
	"rt_gettrees() failed", "missing geometry fails during preparation");
}

static std::string
quote_argument(const std::string &argument)
{
    struct bu_vls encoded = BU_VLS_INIT_ZERO;
    bu_vls_encode(&encoded, argument.c_str());
    const std::string quoted(bu_vls_cstr(&encoded));
    bu_vls_free(&encoded);
    return quoted;
}

static std::string
quoted_path(const char *dir, const char *name)
{
    return quote_argument(std::string(dir) + "/" + name);
}

/* The copy's name always needs quoting, unlike the source directory's. */
static void
check_diff_load_quoted(struct ged *gedp, const char *data_dir)
{
    char temp_path[MAXPATHLEN] = {0};
    FILE *temp = bu_temp_file(temp_path, MAXPATHLEN);
    check(temp != NULL, "could not create temporary diff input path");
    std::fclose(temp);

    const std::string source = std::string(data_dir) + "/diff_synthetic_left.json";
    const std::string copy = std::string(temp_path) + ".diff shots.json";
    std::ifstream in(source, std::ios::binary);
    std::ofstream out(copy, std::ios::binary);
    out << in.rdbuf();
    out.close();
    check(in && out, "could not copy diff input");
    in.close();

    const std::string command = "diff load " + quote_argument(copy) + " " +
	quoted_path(data_dir, "diff_synthetic_right.json");
    check_contains(gedp, nirt_exec(gedp, command.c_str()), "loaded 8 shots from 2 files",
	"diff load rejected a quoted file name");
    /* Windows cannot delete the copy while the session holds it open. */
    check_result(gedp, nirt_exec(gedp, "diff clear"), BRLCAD_OK, "",
	"diff clear failed after loading a quoted file name");
    check(bu_file_delete(copy.c_str()), "could not remove diff input copy");
}

static void
check_diff_commands(struct ged *gedp, const char *data_dir)
{
    const std::string synthetic_left = quoted_path(data_dir, "diff_synthetic_left.json");
    const std::string synthetic_right = quoted_path(data_dir, "diff_synthetic_right.json");
    const std::string mixed_schema = quoted_path(data_dir, "diff_mixed_schema.json");
    const std::string duplicate_ray = quoted_path(data_dir, "diff_duplicate_ray.json");
    const std::string nonfinite = quoted_path(data_dir, "diff_nonfinite.json");
    const std::string baseline = quoted_path(data_dir, "m35_hash_baseline.json");
    const std::string current = quoted_path(data_dir, "m35_hash_current.json");
    const std::string suspension_baseline = quoted_path(data_dir, "m35_suspension_hash_baseline.json");
    const std::string suspension_current = quoted_path(data_dir, "m35_suspension_hash_current.json");

    check_contains(gedp, nirt_exec(gedp, "diff"),
	"One input file compares recorded partitions with the active geometry",
	"diff help does not explain live comparison mode");
    std::string command = "diff load " + synthetic_left + " " + synthetic_right;
    check_contains(gedp, nirt_exec(gedp, command.c_str()), "loaded 8 shots from 2 files",
	"synthetic diff load failed");
    check_contains(gedp, nirt_exec(gedp, "diff list different"),
	"different shots: 1-3, 5-7\n6 shots listed",
	"synthetic differences were not reported as index ranges");
    check_result(gedp, nirt_exec(gedp, "diff list different 2"), BRLCAD_OK,
	"different shots: 1-2\n2 shots listed\n",
	"limited difference listing did not bound and compress its indices");
    check_contains(gedp, nirt_exec(gedp, "diff list all 1"), "origin=(",
	"full shot listing omitted ray details");
    check_contains(gedp, nirt_exec(gedp, "diff settings distance_tolerance"), "0.0005",
	"default distance tolerance is not the librt tolerance");
    check_error(gedp, nirt_exec(gedp, "diff settings normal_tolerance invalid"),
	"invalid value", "invalid diff tolerance was accepted");
    check_result(gedp, nirt_exec(gedp, "diff report 0"), BRLCAD_OK,
	"shot 0: equal\n", "numeric strings and numbers compare differently");
    check_contains(gedp, nirt_exec(gedp, "diff report 1"),
	"partition interval [3, 4]", "boundary movement was not bounded");
    check_contains(gedp, nirt_exec(gedp, "diff report 2"),
	"left {region /old}, right {region /new}", "region rename was not reported");
    check_contains(gedp, nirt_exec(gedp, "diff report 3"),
	"region /inserted", "inserted partition was not reported");
    check_result(gedp, nirt_exec(gedp, "diff report 4"), BRLCAD_OK,
	"shot 4: equal\n", "primitive ordering changed comparison results");
    check_contains(gedp, nirt_exec(gedp, "diff report 5"),
	"absent from right input", "left-only shot was not reported");
    check_contains(gedp, nirt_exec(gedp, "diff report 6"),
	"surface=1", "primitive surface change omitted the left surface number");
    check_contains(gedp, nirt_exec(gedp, "diff report 6"),
	"surface=3", "primitive surface change omitted the right surface number");
    check_contains(gedp, nirt_exec(gedp, "diff report 6"),
	"source=primitive /surface", "evaluated contributor identity was not reported");
    check_contains(gedp, nirt_exec(gedp, "diff settings primitives off;diff report 6"),
	"source=primitive /surface", "partition contributor comparison depends on raw segments");
    check_result(gedp, nirt_exec(gedp, "diff settings partitions off;diff report 6"),
	BRLCAD_OK, "shot 6: equal\n", "disabled partition and primitive layers still differed");
    check_contains(gedp, nirt_exec(gedp, "diff settings primitives on;diff report 6"),
	"primitive transition", "primitive comparison switch was ignored");
    check_result(gedp, nirt_exec(gedp, "diff settings primitives off;diff report 2"),
	BRLCAD_OK, "shot 2: equal\n", "partition comparison switch was ignored");
    check_result(gedp, nirt_exec(gedp, "diff settings partitions on;diff settings primitives on"),
	BRLCAD_OK, "", "comparison layers could not be restored");
    check_contains(gedp, nirt_exec(gedp, "diff report 7"),
	"absent from left input", "right-only shot was not reported");
    command = "diff load " + mixed_schema;
    check_error(gedp, nirt_exec(gedp, command.c_str()), "mixed primitive capture formats",
	"mixed rtcmp schemas were accepted");
    command = "diff load " + duplicate_ray;
    check_error(gedp, nirt_exec(gedp, command.c_str()), "duplicate ray",
	"duplicate rtcmp rays were silently discarded");
    command = "diff load " + nonfinite;
    check_error(gedp, nirt_exec(gedp, command.c_str()), "non-finite vector component",
	"non-finite rtcmp geometry was accepted");

    check_result(gedp, nirt_exec(gedp, "draw component"), BRLCAD_OK, "",
	"M35 component preparation failed");
    command = "diff load " + baseline + " " + current;
    check_contains(gedp, nirt_exec(gedp, command.c_str()), "loaded 4 shots from 2 files",
	"two-file diff load failed");
    check_contains(gedp, nirt_exec(gedp, "diff list different"),
	"different shots: 1, 3\n2 shots listed",
	"changed shot filtering failed");
    check_result(gedp, nirt_exec(gedp, "diff report 0"), BRLCAD_OK,
	"shot 0: equal\n", "unchanged hash control differs");
    check_contains(gedp, nirt_exec(gedp, "diff report 1"),
	"partition transition near", "changed hash shot was not reported");
    check_contains(gedp, nirt_exec(gedp, "diff report 1"),
	"left at", "changed hash shot omitted old and new transition locations");
    check_contains(gedp, nirt_exec(gedp, "diff report 1"),
	"normal=(", "changed hash shot omitted transition normals");
    check_result(gedp, nirt_exec(gedp, "diff select 2;diff next"), BRLCAD_OK,
	"selected shot 2\nselected shot 3\n", "shot navigation failed");
    check_contains(gedp, nirt_exec(gedp, "diff report"), "shot 3: different",
	"selected shot report failed");

    command = "diff load " + current;
    check_contains(gedp, nirt_exec(gedp, command.c_str()), "loaded 4 shots from 1 file",
	"one-file current load failed");
    check_result(gedp, nirt_exec(gedp, "diff report 0"), BRLCAD_OK,
	"shot 0: equal\n", "current shot replay differs from live component");
    check_result(gedp, nirt_exec(gedp, "diff report 1"), BRLCAD_OK,
	"shot 1: equal\n", "changed current shot differs from live component");
    check_result(gedp, nirt_exec(gedp, "diff list different"), BRLCAD_OK,
	"different shots: none\n0 shots listed\n",
	"empty live difference listing was not reported concisely");
    check_result(gedp, nirt_exec(gedp, "diff replay"), BRLCAD_OK,
	"replayed shot 1\n", "explicit shot replay failed");

    command = "diff load " + baseline;
    check_contains(gedp, nirt_exec(gedp, command.c_str()), "loaded 4 shots from 1 file",
	"one-file baseline load failed");
    check_contains(gedp, nirt_exec(gedp, "diff list different"),
	"different shots: 1, 3\n2 shots listed",
	"one-file live difference filtering failed");
    check_contains(gedp, nirt_exec(gedp, "diff report 1"), "shot 1: different",
	"historical shot did not differ from live component");

    check_result(gedp, nirt_exec(gedp, "erase component;draw component/suspension"),
	BRLCAD_OK, "", "restricted suspension preparation failed");
    command = "diff load " + suspension_baseline + " " + suspension_current;
    check_contains(gedp, nirt_exec(gedp, command.c_str()), "loaded 1 shot from 2 files",
	"restricted two-file load failed");
    check_contains(gedp, nirt_exec(gedp, "diff report"), "shot 0: different",
	"restricted active-tree delta was not reported");
    check_result(gedp, nirt_exec(gedp, "diff settings normals off;diff report"),
	BRLCAD_OK, "shot 0: equal\n", "normal comparison switch was ignored");
    check_contains(gedp, nirt_exec(gedp,
	"diff settings distance_tolerance 0.0001;diff report"),
	"shot 0: different", "distance tolerance did not expose the restricted delta");
    check_result(gedp, nirt_exec(gedp,
	"diff settings distance_tolerance 0.0005;diff settings normals on"),
	BRLCAD_OK, "", "diff settings could not be restored");
    command = "diff load " + suspension_current;
    check_contains(gedp, nirt_exec(gedp, command.c_str()), "loaded 1 shot from 1 file",
	"restricted one-file load failed");
    check_result(gedp, nirt_exec(gedp, "diff report"), BRLCAD_OK,
	"shot 0: equal\n", "restricted current shot differs from live suspension");
    check_result(gedp, nirt_exec(gedp, "diff clear"), BRLCAD_OK, "",
	"diff state clear failed");
    check_error(gedp, nirt_exec(gedp, "diff report"), "no loaded shots",
	"report after clear did not fail safely");
}

static int
nirt_process_shot(struct ged *gedp, const char *object)
{
    const char *script =
	"fmt r \"\";fmt h \"\";fmt p \"%s\\n\" reg_name;"
	"fmt f \"\";fmt m \"MISS\\n\";fmt o \"\";fmt g \"\";"
	"xyz 0 0 0;dir -1 0 0;backout 1;s";
    const char *argv[] = {"nirt", "-e", script, object};
    return ged_exec(gedp, 4, argv);
}

static std::string
process_list(struct ged *gedp)
{
    const char *argv[] = {"process", "list"};
    check(ged_exec(gedp, 2, argv) == BRLCAD_OK, "process list failed");
    return bu_vls_cstr(gedp->ged_result_str);
}

static void
check_process_plot(struct ged *gedp, const char *script,
	const std::vector<fastf_t> &shot_y)
{
    std::string path = std::string(gedp->dbip->dbi_filename) + ".query plot";
    const char *argv[] = {"nirt", "--plotfile", path.c_str(),
	"-e", script, "left.r"};
    check(ged_exec(gedp, 6, argv) == BRLCAD_OK, "plot query failed");

    FILE *plot = fopen(path.c_str(), "rb");
    check(plot != NULL, "could not open saved plot");
    struct bu_list free_vlist;
    BU_LIST_INIT(&free_vlist);
    /* The block initializes yellow and white color entries. */
    const int initial_colors = 2;
    struct bv_vlblock *vectors = bv_vlblock_init(&free_vlist, initial_colors);
    check(rt_uplot_to_vlist(vectors, plot, 1.0, PL_OUTPUT_MODE_BINARY) == 0,
	"could not read saved plot");
    check(fclose(plot) == 0, "could not close saved plot");
    check(bu_file_delete(path.c_str()), "could not remove saved plot");

    std::vector<fastf_t> actual_y;
    for (size_t color = 0; color < vectors->nused; ++color) {
	struct bv_vlist *vlist;
	for (BU_LIST_FOR(vlist, bv_vlist, &vectors->head[color])) {
	    for (size_t i = 0; i < vlist->nused; ++i) {
		check(vlist->cmd[i] == BV_VLIST_LINE_MOVE ||
		    vlist->cmd[i] == BV_VLIST_LINE_DRAW, "unexpected plot command");
		actual_y.push_back(vlist->pt[i][Y]);
	    }
	}
    }
    bv_vlblock_free(vectors);
    bv_vlist_cleanup(&free_vlist);

    std::vector<fastf_t> expected_y;
    for (fastf_t y : shot_y) {
	expected_y.push_back(y);
	expected_y.push_back(y);
    }
    check(actual_y.size() == expected_y.size(),
	"plot contains segments from an earlier request");
    std::sort(actual_y.begin(), actual_y.end());
    std::sort(expected_y.begin(), expected_y.end());
    for (size_t i = 0; i < expected_y.size(); ++i)
	check(EQUAL(actual_y[i], expected_y[i]), "plot contains an earlier shot");
}

static void
check_process_session(struct ged *gedp)
{
    check_contains(gedp, nirt_process_shot(gedp, "left.r"), "left.r\n",
	"initial subprocess shot failed");
    std::string first_process = process_list(gedp);
    check(first_process.find("nirt --ged-server") != std::string::npos,
	"NIRT server is not registered");

    check_contains(gedp, nirt_process_shot(gedp, "left.r"), "left.r\n",
	"reused subprocess shot failed");
    check(process_list(gedp) == first_process,
	"unchanged database did not reuse the NIRT server");

    check_contains(gedp, nirt_process_shot(gedp, "right.r"), "right.r\n",
	"changed object set was not applied");
    check(process_list(gedp) == first_process,
	"changing objects unnecessarily restarted the NIRT server");

    const char *set_units[] = {"nirt", "-e", "units cm;units", "left.r"};
    check_contains(gedp, ged_exec(gedp, 4, set_units), "units = 'cm'",
	"persistent NIRT setting was not applied");
    const char *get_units[] = {"nirt", "-e", "units", "left.r"};
    check_contains(gedp, ged_exec(gedp, 4, get_units), "units = 'cm'",
	"NIRT setting did not persist between requests");
    check(process_list(gedp) == first_process,
	"persistent setting restarted the NIRT server");

    const char *reset_units[] = {"nirt", "--reset", "-e", "units", "left.r"};
    check_contains(gedp, ged_exec(gedp, 5, reset_units), "units = 'mm'",
	"NIRT reset did not restore fresh invocation state");
    std::string reset_process = process_list(gedp);
    check(reset_process != first_process,
	"NIRT reset did not replace the persistent server");
    first_process = reset_process;
    check_contains(gedp, nirt_process_shot(gedp, "left.r"), "left.r\n",
	"query after NIRT reset failed");
    check(process_list(gedp) == first_process,
	"reset NIRT server was not reused");

    check_process_plot(gedp, "xyz 0 0 0;dir -1 0 0;s", {0.0});
    check_process_plot(gedp, "xyz 0 0.5 0;dir -1 0 0;s", {0.5});
    check_process_plot(gedp, "xyz 0 2 0;dir -1 0 0;s", {});
    check_process_plot(gedp,
	"xyz 0 0 0;dir -1 0 0;s;xyz 0 0.5 0;s", {0.0, 0.5});
    check(process_list(gedp) == first_process,
	"replacing plot segments restarted the NIRT server");

    std::string saved_plot = std::string(gedp->dbip->dbi_filename) + ".query plot";
    const char *plot_query[] = {"nirt", "--plotfile", saved_plot.c_str(),
	"-e", "xyz 0 0 0;dir -1 0 0;s", "left.r"};
    check_contains(gedp, ged_exec(gedp, 6, plot_query), "left.r",
	"query with a quoted plot filename failed");
    check(bu_file_size(saved_plot.c_str()) > 0,
	"requested plot was empty or removed");
    check(bu_file_delete(saved_plot.c_str()), "could not remove saved plot");

    const char *empty_query[] = {"nirt", "-e", "plotfile \"\";units mm", "left.r"};
    check_result(gedp, ged_exec(gedp, 4, empty_query), BRLCAD_OK, "\n",
	"query with plotting disabled did not complete");
    check(process_list(gedp) == first_process,
	"query without plotting restarted the NIRT server");
    const char *empty_response[] = {"nirt", "-e", "units mm", "left.r"};
    check_result(gedp, ged_exec(gedp, 4, empty_response), BRLCAD_OK, "",
	"zero-byte response did not complete");
    std::string bad_plot = std::string(gedp->dbip->dbi_filename) + "/plot";
    const char *bad_plot_query[] = {"nirt", "--plotfile", bad_plot.c_str(),
	"-e", "units mm", "left.r"};
    check_error(gedp, ged_exec(gedp, 6, bad_plot_query), "Unable to open plot file",
	"plot flush failure was not returned to GED");
    check_contains(gedp, nirt_process_shot(gedp, "left.r"), "left.r\n",
	"query did not recover after a plot flush error");
    check(process_list(gedp) == first_process,
	"plot flush error discarded the persistent server");

    const char *title_argv[] = {"title", "NIRT mutation test"};
    check(ged_exec(gedp, 2, title_argv) == BRLCAD_OK,
	"database mutation command failed");
    check(process_list(gedp).find("No currently running") != std::string::npos,
	"database mutation did not unregister the NIRT server");

    check_contains(gedp, nirt_process_shot(gedp, "left.r"), "left.r\n",
	"shot after database mutation failed");
    std::string replacement_process = process_list(gedp);
    check(replacement_process.find("nirt --ged-server") != std::string::npos,
	"NIRT server was not relaunched after mutation");

    int pid = -1;
    check(sscanf(replacement_process.c_str(), "%*[^0-9]%d", &pid) == 1 &&
	pid > 0, "could not parse NIRT server process id");
    std::string pid_string = std::to_string(pid);
    const char *abort_argv[] = {"process", "pabort", pid_string.c_str()};
    check(ged_exec(gedp, 3, abort_argv) == BRLCAD_OK,
	"NIRT server abort failed");
    check_contains(gedp, nirt_process_shot(gedp, "left.r"), "left.r\n",
	"NIRT server did not recover after abort");

    const char *create_argv[] = {"make", "mutation.s", "sph"};
    check(ged_exec(gedp, 3, create_argv) == BRLCAD_OK,
	"geometry creation failed");
    check(process_list(gedp).find("No currently running") != std::string::npos,
	"geometry creation did not invalidate the server");
    check_contains(gedp, nirt_process_shot(gedp, "left.r"), "left.r\n",
	"query after geometry creation failed");
    const char *delete_argv[] = {"kill", "mutation.s"};
    check(ged_exec(gedp, 2, delete_argv) == BRLCAD_OK,
	"geometry deletion failed");
    check(process_list(gedp).find("No currently running") != std::string::npos,
	"geometry deletion did not invalidate the server");
}

int
main(int, char **argv)
{
    bu_setprogname(argv[0]);

    char path[MAXPATHLEN] = {0};
    FILE *temp = bu_temp_file(path, MAXPATHLEN);
    check(temp != NULL, "could not create temporary database path");
    std::fclose(temp);
    check(create_fixture(path), "could not create test geometry");

    struct ged *gedp = ged_open("db", path, 1);
    check(gedp != NULL, "could not create GED context");
    check_process_session(gedp);
    check(engine_init(gedp) == BRLCAD_OK,
	"initialization failed");
    check(nirt_configure() == BRLCAD_OK, "configuration failed");
    check(engine_attach() == BRLCAD_OK,
	"database attachment failed");
    check(engine_attach() == BRLCAD_OK,
	"repeated database attachment failed");

    check_state_commands(gedp);
    check_invalid_commands(gedp);
    check_geometry_commands(gedp);

    check(engine_reset(gedp) == BRLCAD_OK,
	"session reset failed");
    check_result(gedp, nirt_exec(gedp, "useair"), BRLCAD_OK,
	"use_air = 0\n", "reset restores initial state");
    check(engine_attach() == BRLCAD_OK,
	"attachment after reset failed");
    check(nirt_exec(gedp, "q") == GED_EXIT, "quit did not request exit");

    engine_destroy();
    ged_close(gedp);
    check(bu_file_delete(path), "database remains open after session teardown");

    gedp = ged_open("db", NIRT_DIFF_M35_FILE, 1);
    check(gedp != NULL, "could not open M35 regression geometry");
    check(engine_init(gedp) == BRLCAD_OK, "M35 session initialization failed");
    check(nirt_configure() == BRLCAD_OK, "M35 session configuration failed");
    check(engine_attach() == BRLCAD_OK, "M35 database attachment failed");
    check_diff_load_quoted(gedp, NIRT_DIFF_TEST_DATA_DIR);
    check_diff_commands(gedp, NIRT_DIFF_TEST_DATA_DIR);
    engine_destroy();
    ged_close(gedp);
    return EXIT_SUCCESS;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// End:
// ex: shiftwidth=4 tabstop=8
