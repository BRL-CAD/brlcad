/*                     R E G I O N S . C P P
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
/** @file libged/facetize.cpp
 *
 * Logic implementing the per-region facetize mode.
 *
 * Note:  we deliberately manage this somewhat differently from the "convert
 * everything to one BoT" case to minimize the number of subprocesses we have
 * to launch.  For very large models, if we just treat each region like its a
 * complete conversion, we may end up launching too many subprocesses and run
 * into operating system limitations.
 */

#include "common.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <map>
#include <set>
#include <vector>

#include <string.h>

#include "bu/app.h"
#include "bu/file.h"
#include "bu/path.h"
#include "bu/env.h"
#include "bu/datetime.h"
#include "bu/process.h"
#include "bu/snooze.h"
#include "bg/trimesh.h"
#include "brep/boolean.h"
#include "rt/comb.h"
#include "rt/db_io.h"
#include "rt/search.h"
#include "raytrace.h"
#include "wdb.h"
#include "../ged_private.h"
#include "./ged_facetize.h"
#include "./facetize_process.h"
#include "./validation.h"
#include "./worker.h"

static const double FACETIZE_RT_EMPTY_TOL = 1.0e-9;
static const double FACETIZE_USEC_TO_SEC_DIVISOR = 1.0e6;
static const int FACETIZE_REGION_PROGRESS_INTERVAL_SEC = 5;
static const int FACETIZE_REGION_WORKER_POLL_USEC = 1000;
static const int FACETIZE_REGION_WRITER_READY_TIMEOUT_SEC = 5;
static const size_t FACETIZE_REGION_PROGRESS_MIN = 100u;
static const double FACETIZE_GIB_BYTES = 1024.0 * 1024.0 * 1024.0;

/* Minimum Crofton crossing count for a statistically meaningful SA
 * comparison.  Below this threshold (~1/sqrt(N) noise > 14 %) the
 * estimate is too noisy to distinguish a real mismatch from sampling
 * variance; such results are accepted with a note rather than triggering
 * a perturb retry that would face the same sampling limitation.         */
static const long CROFTON_FEW_HIT_THRESHOLD = 50;

static struct db_i *
_open_working_db(struct _ged_facetize_state *s)
{
    struct db_i *dbip = db_open(bu_vls_cstr(s->wfile), DB_OPEN_READWRITE);
    if (!dbip) {
	facetize_failure(s, "unable to open working database '%s'", bu_vls_cstr(s->wfile));
	return NULL;
    }
    if (db_dirbuild(dbip) < 0) {
	facetize_failure(s, "unable to read working database '%s'", bu_vls_cstr(s->wfile));
	db_close(dbip);
	return NULL;
    }
    db_update_nref(dbip);
    return dbip;
}

static int
_nmg_eval_in_db(struct _ged_facetize_state *s, struct db_i *dbip,
	const std::vector<std::string> &input_names, const char *output_name)
{
    return _ged_facetize_nmgeval(s, dbip, bu_vls_cstr(s->wfile),
	    input_names, output_name);
}

static void
_collect_tree_leaves(union tree *tp, std::set<std::string> &leaves)
{
    if (!tp) return;
    switch (tp->tr_op) {
	case OP_UNION:
	case OP_INTERSECT:
	case OP_SUBTRACT:
	case OP_XOR:
	    _collect_tree_leaves(tp->tr_b.tb_right, leaves);
	    /* fall through */
	case OP_NOT:
	case OP_GUARD:
	case OP_XNOP:
	    _collect_tree_leaves(tp->tr_b.tb_left, leaves);
	    break;
	case OP_DB_LEAF:
	    leaves.insert(std::string(tp->tr_l.tl_name));
	    break;
	default:
	    break;
    }
}

static bool
_has_perturbable_leaf(struct db_i *dbip, struct directory *dp, std::set<std::string> &visited)
{
    if (!dbip || !dp) return false;
    if (visited.find(dp->d_namep) != visited.end()) return false;
    visited.insert(std::string(dp->d_namep));

    if (!(dp->d_flags & RT_DIR_COMB))
	return (OBJ[dp->d_minor_type].ft_perturb != NULL);

    struct rt_db_internal in;
    RT_DB_INTERNAL_INIT(&in);
    if (rt_db_get_internal(&in, dp, dbip, NULL) < 0)
	return false;

    struct rt_comb_internal *comb = (struct rt_comb_internal *)in.idb_ptr;
    std::set<std::string> leaves;
    if (comb->tree)
	_collect_tree_leaves(comb->tree, leaves);
    rt_db_free_internal(&in);

    for (const auto &lname : leaves) {
	struct directory *ldp = db_lookup(dbip, lname.c_str(), LOOKUP_QUIET);
	if (_has_perturbable_leaf(dbip, ldp, visited))
	    return true;
    }

    return false;
}

struct RegionCsgMetrics {
    std::string object_name;
    bool can_validate = false;
    bool attempted = false;
    long crossings = -1;
    double surface_area = -1.0;
    double volume = -1.0;
};

struct RegionCsgWorker {
    struct bu_process *process = NULL;
    FILE *input = NULL;
    FacetizeWorkerClient channel;
    FacetizeWorkerStatus status;
    size_t metrics_index = SIZE_MAX;
    int64_t request_start = 0;
    bool enabled = true;
};

struct RegionBoolevalResult {
    std::string object_name;
    std::string output_name;
    std::string diagnostic;
    bool attempted = false;
    bool succeeded = false;
    int boolean_status = BREP_BOOLEAN_INTERNAL_ERROR;
    enum rt_brep_worker_transport_status transport_status =
	RT_BREP_WORKER_TRANSPORT_OK;
    struct rt_brep_conversion_info conversion_info =
	RT_BREP_CONVERSION_INFO_INIT;
};

struct RegionBoolevalWorker {
    struct bu_process *process = NULL;
    FILE *input = NULL;
    FacetizeWorkerClient channel;
    FacetizeWorkerStatus status;
    size_t result_index = SIZE_MAX;
    int64_t request_start = 0;
    int64_t write_start = 0;
    int64_t write_deadline = 0;
    double write_timeout = 0.0;
    std::string result_file;
    bool enabled = true;
    bool write_permitted = false;
    bool awaiting_commit = false;
};

struct RegionSnapshotProgress {
    struct _ged_facetize_state *state = NULL;
    int64_t start = 0;
    int64_t next_report = 0;
};

static void
_region_snapshot_progress(uint64_t bytes_copied, void *data)
{
    RegionSnapshotProgress *progress =
	static_cast<RegionSnapshotProgress *>(data);
    if (!progress || !progress->state)
	return;

    int64_t now = bu_gettime();
    if (now < progress->next_report)
	return;
    facetize_log(progress->state, 0,
	    "FACETIZE: prepared %.2f GiB of the shared region snapshot (%.1f seconds elapsed)\n",
	    bytes_copied / FACETIZE_GIB_BYTES,
	    (now - progress->start) / FACETIZE_USEC_TO_SEC_DIVISOR);
    progress->next_report = now +
	BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
}

struct RegionBoolevalWriter {
    struct bu_process *process = NULL;
    FILE *input = NULL;
    FacetizeWorkerClient channel;
    FacetizeWorkerStatus status;
    size_t worker_index = SIZE_MAX;
    int64_t write_start = 0;
    int64_t write_deadline = 0;
    double write_timeout = 0.0;
    bool write_permitted = false;
};

static void
_region_booleval_worker_reset(RegionBoolevalWorker &worker)
{
    worker.status = FacetizeWorkerStatus();
    worker.result_index = SIZE_MAX;
    worker.request_start = 0;
    worker.write_start = 0;
    worker.write_deadline = 0;
    worker.write_timeout = 0.0;
    worker.write_permitted = false;
    worker.awaiting_commit = false;
}

static void
_region_booleval_worker_stop(struct _ged_facetize_state *s,
	RegionBoolevalWorker &worker, bool terminate)
{
    if (worker.process)
	(void)facetize_process_stop(s, &worker.process, worker.input,
		worker.channel, terminate);
    worker.input = NULL;
    worker.channel.reset(NULL);
    _region_booleval_worker_reset(worker);
}

static void
_region_booleval_writer_reset(RegionBoolevalWriter &writer)
{
    writer.status = FacetizeWorkerStatus();
    writer.worker_index = SIZE_MAX;
    writer.write_start = 0;
    writer.write_deadline = 0;
    writer.write_timeout = 0.0;
    writer.write_permitted = false;
}

static void
_region_booleval_writer_stop(struct _ged_facetize_state *s,
	RegionBoolevalWriter &writer, bool terminate)
{
    if (writer.process)
	(void)facetize_process_stop(s, &writer.process, writer.input,
		writer.channel, terminate);
    writer.input = NULL;
    writer.channel.reset(NULL);
    _region_booleval_writer_reset(writer);
}

static void
_region_csg_worker_stop(struct _ged_facetize_state *s,
	RegionCsgWorker &worker, bool terminate)
{
    if (worker.process)
	(void)facetize_process_stop(s, &worker.process, worker.input,
		worker.channel, terminate);
    worker.input = NULL;
    worker.channel.reset(NULL);
    worker.status = FacetizeWorkerStatus();
    worker.metrics_index = SIZE_MAX;
    worker.request_start = 0;
}

static void
_collect_region_csg_metrics(struct _ged_facetize_state *s,
	std::vector<RegionCsgMetrics> &metrics)
{
    if (!s || !s->dbip)
	return;

    std::vector<size_t> work;
    for (size_t i = 0; i < metrics.size(); i++) {
	if (metrics[i].can_validate)
	    work.push_back(i);
    }
    if (work.empty())
	return;

    ssize_t total_memory_result = bu_mem(BU_MEM_ALL, NULL);
    ssize_t available_memory_result = bu_mem(BU_MEM_AVAIL, NULL);
    size_t total_memory = (total_memory_result > 0) ?
	(size_t)total_memory_result : 0;
    size_t available_memory = (available_memory_result > 0) ?
	(size_t)available_memory_result : 0;
    size_t available_cpus = bu_avail_cpus();
    FacetizeWorkerPolicy policy((size_t)s->max_workers, work.size(),
	available_cpus, total_memory, available_memory);

    /* A one-worker run retains the established in-process validation order.
     * Parallel validation requires file-backed input so each subprocess can
     * open an isolated librt/database instance. */
    if (policy.worker_count() == 1 || !s->dbip->dbi_filename ||
	!s->dbip->dbi_filename[0])
	return;

    int start_msg_level = (work.size() >= FACETIZE_REGION_PROGRESS_MIN) ? 0 : 1;
    facetize_log(s, start_msg_level,
	    "FACETIZE: sampling CSG references for %zu regions using %zu workers with up to %zu ray threads each\n",
	    work.size(), policy.worker_count(), policy.threads_per_worker());

    char process_executable[MAXPATHLEN];
    bu_dir(process_executable, MAXPATHLEN, BU_DIR_BIN, "ged_exec",
	BU_DIR_EXT, NULL);
    std::vector<std::string> process_command;
    process_command.push_back(process_executable);
    process_command.push_back("facetize_process");
    process_command.push_back("--threads");
    process_command.push_back(std::to_string(policy.threads_per_worker()));
    process_command.push_back(s->dbip->dbi_filename);

    int64_t start = bu_gettime();
    int64_t next_progress = start +
	BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
    std::vector<RegionCsgWorker> workers(policy.worker_count());
    size_t next_work = 0;
    size_t completed = 0;
    size_t active = 0;
    size_t observed_worker_resident = 0;
    std::string no_result_file;

    while (completed < work.size()) {
	bool made_progress = false;
	for (RegionCsgWorker &worker : workers) {
	    if (!worker.enabled || worker.metrics_index != SIZE_MAX ||
		    next_work >= work.size())
		continue;

	    available_memory_result = bu_mem(BU_MEM_AVAIL, NULL);
	    available_memory = (available_memory_result > 0) ?
		(size_t)available_memory_result : 0;
	    if (!policy.can_dispatch(active, available_memory,
		    observed_worker_resident))
		break;

	    if (worker.process && bu_process_poll(worker.process, NULL) != 0)
		_region_csg_worker_stop(s, worker, false);
	    if (!worker.process && facetize_process_start(&worker.process,
		    &worker.input, worker.channel, process_command,
		    no_result_file, "--validation-server") != BRLCAD_OK) {
		_region_csg_worker_stop(s, worker, true);
		worker.enabled = false;
		continue;
	    }

	    size_t metrics_index = work[next_work];
	    FacetizeWorkerRequest request;
	    request.operation = FacetizeWorkerOperation::ValidateCsg;
	    request.input_names.push_back(
		    metrics[metrics_index].object_name);
	    if (!worker.channel.send_request(request)) {
		_region_csg_worker_stop(s, worker, true);
		worker.enabled = false;
		continue;
	    }
	    worker.status = FacetizeWorkerStatus();
	    worker.metrics_index = metrics_index;
	    worker.request_start = bu_gettime();
	    next_work++;
	    active++;
	    made_progress = true;
	}

	for (RegionCsgWorker &worker : workers) {
	    if (worker.metrics_index == SIZE_MAX)
		continue;

	    facetize_process_drain_stdout(s, worker.process, worker.channel,
		    &worker.status);
	    facetize_process_drain_stderr(s, worker.process);
	    observed_worker_resident = std::max(observed_worker_resident,
		    worker.status.resident_size);
	    bool process_exited = bu_process_poll(worker.process, NULL) != 0;
	    bool timed_out = !worker.status.result_received && s->max_time > 0 &&
		bu_gettime() - worker.request_start >= BU_SEC2USEC(s->max_time);
	    if (!worker.status.result_received && !process_exited && !timed_out)
		continue;

	    RegionCsgMetrics &result = metrics[worker.metrics_index];
	    result.attempted = true;
	    if (worker.status.result_received &&
		    worker.status.result == BRLCAD_OK) {
		result.crossings = worker.status.csg_crossings;
		result.surface_area = worker.status.csg_surface_area;
		result.volume = worker.status.csg_volume;
	    }
	    if (timed_out) {
		facetize_log(s, 0,
			"FACETIZE: CSG reference sampling timed out after %d seconds for %s; validation will be unavailable\n",
			s->max_time, result.object_name.c_str());
		_region_csg_worker_stop(s, worker, true);
	    } else if (process_exited) {
		if (!worker.status.result_received)
		    facetize_log(s, 0,
			    "FACETIZE: CSG validation worker exited while sampling %s; validation will be unavailable\n",
			    result.object_name.c_str());
		_region_csg_worker_stop(s, worker, false);
	    } else {
		worker.status = FacetizeWorkerStatus();
		worker.metrics_index = SIZE_MAX;
		worker.request_start = 0;
	    }
	    active--;
	    completed++;
	    made_progress = true;
	}

	bool usable_worker = false;
	for (const RegionCsgWorker &worker : workers)
	    usable_worker = usable_worker || worker.enabled;
	if (!active && next_work < work.size() && !usable_worker)
	    break;

	int64_t now = bu_gettime();
	if (now >= next_progress) {
	    facetize_log(s, 0,
		    "FACETIZE: sampled CSG references for %zu of %zu regions (%zu workers active, %.1f seconds elapsed)\n",
		    completed, work.size(), active,
		    (now - start) / FACETIZE_USEC_TO_SEC_DIVISOR);
	    next_progress = now +
		BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
	}
	if (!made_progress)
	    (void)bu_snooze(FACETIZE_REGION_WORKER_POLL_USEC);
    }

    int abnormal_workers = 0;
    for (RegionCsgWorker &worker : workers) {
	if (!worker.process)
	    continue;
	bu_process_file_close(worker.process, BU_PROCESS_STDIN);
	worker.input = NULL;
	int process_status = facetize_process_reap(s, &worker.process,
		worker.channel, false);
	worker.channel.reset(NULL);
	if (process_status != BRLCAD_OK)
	    abnormal_workers++;
    }
    if (abnormal_workers)
	facetize_log(s, 0,
		"FACETIZE: %d CSG validation worker%s exited abnormally\n",
		abnormal_workers, (abnormal_workers == 1) ? "" : "s");

    /* Worker startup failure is recoverable.  Leave undispatched metrics
     * untouched so the region loop uses its established serial path. */
    size_t deferred = 0;
    for (size_t metrics_index : work) {
	if (!metrics[metrics_index].attempted)
	    deferred++;
    }

    double elapsed_seconds = (bu_gettime() - start) /
	FACETIZE_USEC_TO_SEC_DIVISOR;
    int completion_msg_level = (start_msg_level == 0 ||
	elapsed_seconds >= FACETIZE_REGION_PROGRESS_INTERVAL_SEC) ? 0 : 1;
    if (deferred) {
	facetize_log(s, 0,
		"FACETIZE: parallel CSG reference sampling completed for %zu of %zu regions; %zu deferred to serial validation (%.1f seconds)\n",
		completed, work.size(), deferred, elapsed_seconds);
    } else {
	facetize_log(s, completion_msg_level,
		"FACETIZE: CSG reference sampling complete for %zu regions (%.1f seconds)\n",
		completed, elapsed_seconds);
    }
}

static int
_evaluate_regions_parallel(struct _ged_facetize_state *s,
	std::vector<RegionBoolevalResult> &results)
{
    if (!s || !s->dbip || results.size() < 2 ||
	    !s->dbip->dbi_filename || !s->dbip->dbi_filename[0])
	return BRLCAD_OK;

    ssize_t total_memory_result = bu_mem(BU_MEM_ALL, NULL);
    ssize_t available_memory_result = bu_mem(BU_MEM_AVAIL, NULL);
    size_t total_memory = (total_memory_result > 0) ?
	(size_t)total_memory_result : 0;
    size_t available_memory = (available_memory_result > 0) ?
	(size_t)available_memory_result : 0;
    FacetizeWorkerPolicy policy((size_t)s->max_workers, results.size(),
	bu_avail_cpus(), total_memory, available_memory);
    if (policy.worker_count() < 2)
	return BRLCAD_OK;

    const char *work_file = bu_vls_cstr(s->wfile);
    std::string backup_file = std::string(work_file) + ".region_eval.bak";
    (void)bu_file_delete(backup_file.c_str());
    RegionSnapshotProgress snapshot_progress;
    snapshot_progress.state = s;
    snapshot_progress.start = bu_gettime();
    snapshot_progress.next_report = snapshot_progress.start +
	BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
    if (facetize_file_copy(work_file, backup_file.c_str(),
	    _region_snapshot_progress, &snapshot_progress) != BRLCAD_OK) {
	facetize_log(s, 0,
		"FACETIZE: unable to checkpoint the working database before parallel region evaluation\n");
	return BRLCAD_OK;
    }
    double snapshot_seconds = (bu_gettime() - snapshot_progress.start) /
	FACETIZE_USEC_TO_SEC_DIVISOR;
    if (snapshot_seconds >= FACETIZE_REGION_PROGRESS_INTERVAL_SEC)
	facetize_log(s, 0,
		"FACETIZE: shared region snapshot ready (%.1f seconds)\n",
		snapshot_seconds);

    char process_executable[MAXPATHLEN];
    bu_dir(process_executable, MAXPATHLEN, BU_DIR_BIN, "ged_exec",
	BU_DIR_EXT, NULL);
    std::vector<std::string> command_prefix;
    command_prefix.push_back(process_executable);
    command_prefix.push_back("facetize_process");
    command_prefix.push_back("--threads");
    command_prefix.push_back(std::to_string(policy.threads_per_worker()));

    std::vector<std::string> writer_command;
    writer_command.push_back(process_executable);
    writer_command.push_back("facetize_process");
    writer_command.push_back(work_file);

    RegionBoolevalWriter writer;
    std::string no_result_file;
    std::vector<RegionBoolevalWorker> workers(policy.worker_count());
    for (size_t i = 0; i < workers.size(); i++) {
	workers[i].result_file = std::string(work_file) +
	    ".region_worker_" + std::to_string(i) + ".result.g";
	(void)bu_file_delete(workers[i].result_file.c_str());
    }

    if (facetize_process_start(&writer.process, &writer.input,
	    writer.channel, writer_command, no_result_file,
	    "--writer") != BRLCAD_OK) {
	_region_booleval_writer_stop(s, writer, true);
	for (RegionBoolevalWorker &worker : workers) {
	    (void)bu_file_delete(worker.result_file.c_str());
	}
	(void)bu_file_delete(backup_file.c_str());
	return BRLCAD_OK;
    }

    facetize_log(s, 0,
	    "FACETIZE: evaluating %zu region roots using %zu isolated workers with up to %zu CPU threads available to each\n",
	    results.size(), policy.worker_count(), policy.threads_per_worker());

    int64_t run_start = bu_gettime();
    int64_t next_progress = run_start +
	BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
    size_t next_result = 0;
    size_t completed = 0;
    size_t active = 0;
    size_t observed_worker_resident = 0;
    bool unsafe_write = false;

    auto submit_commit = [&](size_t worker_index) {
	if (worker_index >= workers.size() || writer.worker_index != SIZE_MAX)
	    return false;
	RegionBoolevalWorker &worker = workers[worker_index];
	RegionBoolevalResult &result = results[worker.result_index];
	if (writer.process && bu_process_poll(writer.process, NULL) != 0)
	    _region_booleval_writer_stop(s, writer, false);
	if (!writer.process && facetize_process_start(&writer.process,
		&writer.input, writer.channel, writer_command, no_result_file,
		"--writer") != BRLCAD_OK) {
	    _region_booleval_writer_stop(s, writer, true);
	    return false;
	}
	if (!writer.channel.send_commit(worker.result_file.c_str(),
		result.output_name.c_str(), worker.status.payload_size)) {
	    _region_booleval_writer_stop(s, writer, true);
	    return false;
	}
	_region_booleval_writer_reset(writer);
	writer.worker_index = worker_index;
	writer.write_deadline = bu_gettime() +
	    BU_SEC2USEC(FACETIZE_REGION_WRITER_READY_TIMEOUT_SEC);
	worker.awaiting_commit = true;
	return true;
    };
    auto defer_commit = [&](RegionBoolevalWorker &worker) {
	RegionBoolevalResult &result = results[worker.result_index];
	result.attempted = false;
	result.succeeded = false;
	facetize_log(s, 0,
		"FACETIZE: unable to commit parallel region result for %s; deferring it to serial evaluation\n",
		result.object_name.c_str());
	_region_booleval_worker_reset(worker);
	active--;
	completed++;
    };

    while (completed < results.size() && !unsafe_write) {
	bool made_progress = false;

	for (RegionBoolevalWorker &worker : workers) {
	    if (!worker.enabled || worker.result_index != SIZE_MAX ||
		    next_result >= results.size())
		continue;

	    available_memory_result = bu_mem(BU_MEM_AVAIL, NULL);
	    available_memory = (available_memory_result > 0) ?
		(size_t)available_memory_result : 0;
	    if (!policy.can_dispatch(active, available_memory,
		    observed_worker_resident))
		break;

	    if (worker.process && bu_process_poll(worker.process, NULL) != 0)
		_region_booleval_worker_stop(s, worker, false);
	    if (!worker.process) {
		std::vector<std::string> worker_command = command_prefix;
		worker_command.push_back(backup_file);
		worker_command.push_back(s->dbip->dbi_filename);
		if (facetize_process_start(&worker.process, &worker.input,
			worker.channel, worker_command, worker.result_file,
			"--region-server") != BRLCAD_OK) {
		    _region_booleval_worker_stop(s, worker, true);
		    worker.enabled = false;
		    continue;
		}
	    }

	    FacetizeWorkerRequest request;
	    request.operation = FacetizeWorkerOperation::EvaluateRegion;
	    request.input_names.push_back(results[next_result].object_name);
	    request.region.no_empty = s->no_empty != 0;
	    request.region.no_fixup = s->no_fixup != 0;
	    request.region.tolerate_failures = s->tolerate_failures != 0;
	    if (!worker.channel.send_request(request)) {
		_region_booleval_worker_stop(s, worker, true);
		worker.enabled = false;
		continue;
	    }
	    worker.status = FacetizeWorkerStatus();
	    worker.result_index = next_result++;
	    worker.request_start = bu_gettime();
	    active++;
	    made_progress = true;
	}

	for (size_t worker_index = 0; worker_index < workers.size();
		worker_index++) {
	    RegionBoolevalWorker &worker = workers[worker_index];
	    if (worker.result_index == SIZE_MAX || worker.awaiting_commit)
		continue;

	    facetize_process_drain_stdout(s, worker.process, worker.channel,
		    &worker.status);
	    facetize_process_drain_stderr(s, worker.process);
	    observed_worker_resident = std::max(observed_worker_resident,
		    worker.status.resident_size);
	    int64_t now = bu_gettime();

	    if (worker.status.result_received) {
		if (worker.status.write_done &&
			worker.status.result == BRLCAD_OK) {
		    if (writer.worker_index == SIZE_MAX) {
			if (submit_commit(worker_index)) {
			    made_progress = true;
			    continue;
			}
			defer_commit(worker);
			made_progress = true;
			continue;
		    }
		} else {
		    RegionBoolevalResult &result =
			results[worker.result_index];
		    result.attempted = true;
		    result.succeeded = false;
		    facetize_log(s, 0,
			    "FACETIZE: region Boolean evaluation failed for %s\n",
			    result.object_name.c_str());
		    if (worker.status.write_started)
			_region_booleval_worker_stop(s, worker, true);
		    else
			_region_booleval_worker_reset(worker);
		    active--;
		    completed++;
		    made_progress = true;
		    continue;
		}
	    }

	    bool interrupted = false;
	    bool timed_out = false;
	    if (worker.status.write_ready && !worker.write_permitted) {
		worker.write_permitted = true;
		worker.write_timeout = facetize_write_timeout_seconds(
			worker.status.payload_size, s->write_profile_bytes,
			s->write_profile_usec);
		worker.write_start = now;
		worker.write_deadline = now +
		    BU_SEC2USEC(worker.write_timeout);
		if (!worker.channel.send_write_proceed())
		    interrupted = true;
		made_progress = true;
	    }
	    if (!interrupted && bu_process_poll(worker.process, NULL) != 0)
		interrupted = true;
	    if (!interrupted && !worker.status.write_ready && s->max_time > 0 &&
		    now - worker.request_start >= BU_SEC2USEC(s->max_time)) {
		interrupted = true;
		timed_out = true;
	    }
	    if (!interrupted && worker.write_permitted &&
		    now >= worker.write_deadline) {
		interrupted = true;
		timed_out = true;
	    }

	    if (interrupted) {
		RegionBoolevalResult &result = results[worker.result_index];
		result.attempted = true;
		result.succeeded = false;
		facetize_log(s, 0,
			"FACETIZE: region Boolean worker %s for %s%s\n",
			timed_out ? "timed out" : "exited",
			result.object_name.c_str(),
			worker.status.write_started ? " while staging output" : "");
		_region_booleval_worker_stop(s, worker, true);
		active--;
		completed++;
		made_progress = true;
	    }
	}

	if (writer.worker_index < workers.size()) {
	    RegionBoolevalWorker &worker = workers[writer.worker_index];
	    RegionBoolevalResult &result = results[worker.result_index];
	    facetize_process_drain_stdout(s, writer.process, writer.channel,
		    &writer.status);
	    facetize_process_drain_stderr(s, writer.process);
	    int64_t now = bu_gettime();
	    bool interrupted = false;
	    if (writer.status.result_received) {
		if (writer.status.write_done &&
			writer.status.result == BRLCAD_OK) {
		    result.attempted = true;
		    result.succeeded = true;
		    s->tolerated_failures +=
			worker.status.tolerated_failures;
		    s->tolerated_failure_omitted +=
			worker.status.tolerated_failures;
		    if (now > writer.write_start &&
			    worker.status.payload_size >=
			    FACETIZE_WRITE_PROFILE_MIN_BYTES) {
			s->write_profile_bytes += worker.status.payload_size;
			s->write_profile_usec += now - writer.write_start;
		    }
		    _region_booleval_worker_reset(worker);
		    _region_booleval_writer_reset(writer);
		    active--;
		    completed++;
		    made_progress = true;
		    continue;
		}
		interrupted = true;
	    }
	    if (!interrupted && writer.status.write_ready &&
		    !writer.write_permitted) {
		writer.write_permitted = true;
		writer.write_timeout = facetize_write_timeout_seconds(
			worker.status.payload_size, s->write_profile_bytes,
			s->write_profile_usec);
		writer.write_start = now;
		writer.write_deadline = now +
		    BU_SEC2USEC(writer.write_timeout);
		if (!writer.channel.send_write_proceed())
		    interrupted = true;
		made_progress = true;
	    }
	    if (!interrupted && bu_process_poll(writer.process, NULL) != 0)
		interrupted = true;
	    if (!interrupted && writer.write_deadline > 0 &&
		    now >= writer.write_deadline)
		interrupted = true;

	    if (interrupted) {
		unsafe_write = writer.status.write_started;
		if (!unsafe_write) {
		    result.attempted = false;
		    result.succeeded = false;
		    _region_booleval_worker_reset(worker);
		    active--;
		    completed++;
		}
		facetize_log(s, 0,
			"FACETIZE: database writer failed %s committing region %s\n",
			unsafe_write ? "while" : "before",
			result.object_name.c_str());
		_region_booleval_writer_stop(s, writer, true);
		made_progress = true;
	    }
	}

	if (writer.worker_index == SIZE_MAX) {
	    for (size_t worker_index = 0; worker_index < workers.size();
		    worker_index++) {
		RegionBoolevalWorker &worker = workers[worker_index];
		if (worker.result_index != SIZE_MAX &&
			worker.status.write_done &&
			worker.status.result == BRLCAD_OK &&
			!worker.awaiting_commit) {
		    if (submit_commit(worker_index)) {
			made_progress = true;
			break;
		    }
		    defer_commit(worker);
		    made_progress = true;
		    break;
		}
	    }
	}

	bool usable_worker = false;
	for (const RegionBoolevalWorker &worker : workers)
	    usable_worker = usable_worker || worker.enabled;
	if (!active && next_result < results.size() && !usable_worker)
	    break;

	int64_t now = bu_gettime();
	if (now >= next_progress) {
	    facetize_log(s, 0,
		    "FACETIZE: evaluated %zu of %zu region roots (%zu workers active, %.1f seconds elapsed)\n",
		    completed, results.size(), active,
		    (now - run_start) / FACETIZE_USEC_TO_SEC_DIVISOR);
	    next_progress = now +
		BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
	}
	if (!made_progress)
	    (void)bu_snooze(FACETIZE_REGION_WORKER_POLL_USEC);
    }

    if (writer.process) {
	if (!unsafe_write) {
	    bu_process_file_close(writer.process, BU_PROCESS_STDIN);
	    writer.input = NULL;
	}
	(void)facetize_process_reap(s, &writer.process, writer.channel,
		unsafe_write);
	writer.channel.reset(NULL);
    }
    for (RegionBoolevalWorker &worker : workers) {
	if (worker.process) {
	    if (!unsafe_write) {
		bu_process_file_close(worker.process, BU_PROCESS_STDIN);
		worker.input = NULL;
	    }
	    (void)facetize_process_reap(s, &worker.process, worker.channel,
		    unsafe_write);
	    worker.channel.reset(NULL);
	}
	(void)bu_file_delete(worker.result_file.c_str());
    }

    int restore_status = BRLCAD_OK;
    if (unsafe_write) {
	if (facetize_file_copy(backup_file.c_str(), work_file) != BRLCAD_OK) {
	    facetize_log(s, 0,
		    "FACETIZE: unable to restore the region-evaluation checkpoint after an interrupted database write; checkpoint retained at %s\n",
		    backup_file.c_str());
	    restore_status = BRLCAD_ERROR;
	}
	for (RegionBoolevalResult &result : results) {
	    result.attempted = false;
	    result.succeeded = false;
	}
    }
    if (restore_status == BRLCAD_OK)
	(void)bu_file_delete(backup_file.c_str());

    double elapsed_seconds = (bu_gettime() - run_start) /
	FACETIZE_USEC_TO_SEC_DIVISOR;
    size_t succeeded = 0;
    for (const RegionBoolevalResult &result : results)
	succeeded += result.succeeded ? 1u : 0u;
    facetize_log(s, 0,
	    "FACETIZE: isolated region evaluation complete: %zu of %zu roots committed (%.1f seconds)\n",
	    succeeded, results.size(), elapsed_seconds);
    return restore_status;
}

static const char *
_brep_fidelity_name(enum rt_brep_conversion_fidelity fidelity)
{
    switch (fidelity) {
	case RT_BREP_CONVERSION_FIDELITY_EXACT:
	    return "exact";
	case RT_BREP_CONVERSION_FIDELITY_APPROXIMATE:
	    return "approximate";
	default:
	    return "unknown";
    }
}

static const char *
_brep_transport_name(enum rt_brep_worker_transport_status status)
{
    switch (status) {
	case RT_BREP_WORKER_TRANSPORT_OK:
	    return "ok";
	case RT_BREP_WORKER_START_FAILED:
	    return "worker start failed";
	case RT_BREP_WORKER_WRITE_FAILED:
	    return "request write failed";
	case RT_BREP_WORKER_CRASHED:
	    return "worker crashed";
	case RT_BREP_WORKER_TIMED_OUT:
	    return "worker timed out";
	case RT_BREP_WORKER_PROTOCOL_ERROR:
	    return "worker protocol error";
	case RT_BREP_WORKER_RESULT_ERROR:
	    return "worker result error";
	case RT_BREP_WORKER_CANCELLED:
	    return "worker request cancelled";
	default:
	    return "unknown worker error";
    }
}


static void
_add_brep_failure_attributes(struct bu_attribute_value_set *attributes,
    const struct rt_brep_failure_info &failure)
{
    if (!attributes || failure.stage == RT_BREP_FAILURE_STAGE_NONE)
	return;

    (void)bu_avs_add(attributes, "brep_failure_stage",
	rt_brep_failure_stage_description(failure.stage));
    (void)bu_avs_add(attributes, "brep_failure_reason",
	rt_brep_failure_reason_description(failure.reason));
    (void)bu_avs_add(attributes, "brep_failure_tree_path",
	failure.tree_path);
    if (failure.object_name[0] != '\0')
	(void)bu_avs_add(attributes, "brep_failure_object",
	    failure.object_name);
    if (failure.snapshot_name[0] != '\0')
	(void)bu_avs_add(attributes, "brep_failure_snapshot",
	    failure.snapshot_name);

    char value[64] = {0};
    snprintf(value, sizeof(value), "%d", failure.status);
    (void)bu_avs_add(attributes, "brep_failure_status", value);
    snprintf(value, sizeof(value), "%d", failure.operation);
    (void)bu_avs_add(attributes, "brep_failure_operation", value);
    snprintf(value, sizeof(value), "%d", failure.regularized);
    (void)bu_avs_add(attributes, "brep_failure_regularized", value);
    snprintf(value, sizeof(value), "%.17g", failure.regularization_scale);
    (void)bu_avs_add(attributes, "brep_failure_regularization_scale", value);
    snprintf(value, sizeof(value), "%zu", failure.left_faces);
    (void)bu_avs_add(attributes, "brep_failure_left_faces", value);
    snprintf(value, sizeof(value), "%zu", failure.left_edges);
    (void)bu_avs_add(attributes, "brep_failure_left_edges", value);
    snprintf(value, sizeof(value), "%zu", failure.right_faces);
    (void)bu_avs_add(attributes, "brep_failure_right_faces", value);
    snprintf(value, sizeof(value), "%zu", failure.right_edges);
    (void)bu_avs_add(attributes, "brep_failure_right_edges", value);
    snprintf(value, sizeof(value), "%zu", failure.output_faces);
    (void)bu_avs_add(attributes, "brep_failure_output_faces", value);
    snprintf(value, sizeof(value), "%zu", failure.output_edges);
    (void)bu_avs_add(attributes, "brep_failure_output_edges", value);
    snprintf(value, sizeof(value), "%zu", failure.output_naked_edges);
    (void)bu_avs_add(attributes, "brep_failure_output_naked_edges", value);

    const struct brep_boolean_failure_info &boolean_failure =
	failure.boolean_failure;
    if (boolean_failure.stage == BREP_BOOLEAN_FAILURE_STAGE_NONE)
	return;
    (void)bu_avs_add(attributes, "brep_boolean_failure_stage",
	ON_BooleanFailureStageDescription(boolean_failure.stage));
    (void)bu_avs_add(attributes, "brep_boolean_failure_reason",
	ON_BooleanFailureReasonDescription(boolean_failure.reason));
    snprintf(value, sizeof(value), "%d", boolean_failure.face_index);
    (void)bu_avs_add(attributes, "brep_boolean_failure_face", value);
    snprintf(value, sizeof(value), "%d", boolean_failure.peer_face_index);
    (void)bu_avs_add(attributes, "brep_boolean_failure_peer_face", value);
    snprintf(value, sizeof(value), "%d", boolean_failure.edge_index);
    (void)bu_avs_add(attributes, "brep_boolean_failure_edge", value);
    snprintf(value, sizeof(value), "%d", boolean_failure.peer_edge_index);
    (void)bu_avs_add(attributes, "brep_boolean_failure_peer_edge", value);
    snprintf(value, sizeof(value), "%zu",
	boolean_failure.intersection_candidates);
    (void)bu_avs_add(attributes,
	"brep_boolean_failure_intersection_candidates", value);
    snprintf(value, sizeof(value), "%zu", boolean_failure.intersection_events);
    (void)bu_avs_add(attributes, "brep_boolean_failure_intersection_events",
	value);
    snprintf(value, sizeof(value), "%zu", boolean_failure.projection_failures);
    (void)bu_avs_add(attributes, "brep_boolean_failure_projection_failures",
	value);
    snprintf(value, sizeof(value), "%zu", boolean_failure.output_naked_edges);
    (void)bu_avs_add(attributes, "brep_boolean_failure_output_naked_edges",
	value);
    snprintf(value, sizeof(value), "%zu",
	boolean_failure.output_nonmanifold_edges);
    (void)bu_avs_add(attributes,
	"brep_boolean_failure_output_nonmanifold_edges", value);
    snprintf(value, sizeof(value), "%zu",
	boolean_failure.ambiguous_edge_matches);
    (void)bu_avs_add(attributes,
	"brep_boolean_failure_ambiguous_edge_matches", value);
    snprintf(value, sizeof(value), "%.17g", boolean_failure.tolerance);
    (void)bu_avs_add(attributes, "brep_boolean_failure_tolerance", value);
}


/* Write a worker-owned B-Rep into the region working database.  Ownership is
 * transferred before rt_db_put_internal, which consumes the internal on both
 * success and failure. */
static int
_write_region_brep(struct db_i *dbip, const char *name,
	const char *source_region, ON_Brep **brep, int boolean_status,
	const struct rt_brep_conversion_info &info)
{
    if (!dbip || !name || !name[0] || !source_region ||
	!source_region[0] || !brep)
	return BRLCAD_ERROR;

    ON_Brep *owned_brep = *brep;
    if (!owned_brep && boolean_status == BREP_BOOLEAN_EMPTY)
	owned_brep = ON_Brep::New();
    if (!owned_brep)
	return BRLCAD_ERROR;

    struct rt_brep_internal *brep_internal;
    BU_ALLOC(brep_internal, struct rt_brep_internal);
    brep_internal->magic = RT_BREP_INTERNAL_MAGIC;
    brep_internal->brep = owned_brep;
    if (*brep == owned_brep)
	*brep = NULL;

    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    internal.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    internal.idb_type = ID_BREP;
    internal.idb_minor_type = ID_BREP;
    internal.idb_meth = &OBJ[ID_BREP];
    internal.idb_ptr = brep_internal;
    bu_avs_init_empty(&internal.idb_avs);
    (void)bu_avs_add(&internal.idb_avs, "facetized", "1");
    (void)bu_avs_add(&internal.idb_avs, "facetize_output", "brep");
    (void)bu_avs_add(&internal.idb_avs, "brep_source_region",
	source_region);
    (void)bu_avs_add(&internal.idb_avs, "brep_conversion_fidelity",
	_brep_fidelity_name(info.fidelity));

    char value[64] = {0};
    snprintf(value, sizeof(value), "%.17g",
	info.declared_relative_tolerance);
    (void)bu_avs_add(&internal.idb_avs,
	"brep_declared_relative_tolerance", value);
    snprintf(value, sizeof(value), "%u", info.approximation_flags);
    (void)bu_avs_add(&internal.idb_avs, "brep_approximation_flags", value);
    snprintf(value, sizeof(value), "%u", info.regularization_attempts);
    (void)bu_avs_add(&internal.idb_avs, "brep_regularization_attempts", value);
    snprintf(value, sizeof(value), "%u",
	info.whole_tree_regularization_attempts);
    (void)bu_avs_add(&internal.idb_avs,
	"brep_whole_tree_regularization_attempts", value);
    snprintf(value, sizeof(value), "%u", info.repaired_arb_count);
    (void)bu_avs_add(&internal.idb_avs, "brep_repaired_arb_count", value);
    snprintf(value, sizeof(value), "%d", info.initial_status);
    (void)bu_avs_add(&internal.idb_avs, "brep_initial_status", value);
    snprintf(value, sizeof(value), "%d", boolean_status);
    (void)bu_avs_add(&internal.idb_avs, "brep_conversion_status", value);
    _add_brep_failure_attributes(&internal.idb_avs, info.failure);

    struct directory *dp = db_diradd(dbip, name, RT_DIR_PHONY_ADDR, 0,
	RT_DIR_SOLID, (void *)&internal.idb_type);
    if (dp == RT_DIR_NULL) {
	rt_db_free_internal(&internal);
	return BRLCAD_ERROR;
    }
    return rt_db_put_internal(dp, dbip, &internal) < 0 ?
	BRLCAD_ERROR : BRLCAD_OK;
}

/* Convert region roots with librt's persistent B-Rep worker pool.  Only the
 * Boolean/conversion work runs in workers; completed, validated B-Reps are
 * imported serially into facetize's existing working hierarchy. */
static int
_evaluate_regions_brep(struct _ged_facetize_state *s,
	std::vector<RegionBoolevalResult> &results)
{
    if (!s || !s->dbip || !s->dbip->dbi_filename ||
	!s->dbip->dbi_filename[0] || results.empty())
	return BRLCAD_ERROR;

    const size_t available_cpus = bu_avail_cpus();
    const ssize_t total_memory_result = bu_mem(BU_MEM_ALL, NULL);
    const ssize_t available_memory_result = bu_mem(BU_MEM_AVAIL, NULL);
    const size_t total_memory = total_memory_result > 0 ?
	(size_t)total_memory_result : 0;
    const size_t available_memory = available_memory_result > 0 ?
	(size_t)available_memory_result : 0;
    FacetizeWorkerPolicy policy((size_t)s->max_workers, results.size(),
	available_cpus, total_memory, available_memory);

    struct rt_brep_worker_options options = RT_BREP_WORKER_OPTIONS_INIT;
    options.worker_count = policy.worker_count();
    if (s->max_time > 0) {
	const uint64_t timeout_ms = (uint64_t)s->max_time * 1000u;
	options.request_timeout_ms = timeout_ms > UINT_MAX ? UINT_MAX :
	    (unsigned int)timeout_ms;
    }
    struct rt_brep_worker_pool *pool = rt_brep_worker_pool_create(
	s->dbip->dbi_filename, &options);
    if (!pool) {
	facetize_failure(s, "unable to start the B-Rep region worker pool");
	return BRLCAD_ERROR;
    }

    struct db_i *work_dbip = _open_working_db(s);
    if (!work_dbip) {
	rt_brep_worker_pool_destroy(pool);
	return BRLCAD_ERROR;
    }

    struct bn_tol tolerance = BN_TOL_INIT_TOL;
    std::map<uint64_t, size_t> requests;
    for (size_t i = 0; i < results.size(); i++) {
	const uint64_t request_id = rt_brep_worker_pool_submit_conversion(pool,
	    results[i].object_name.c_str(), &tolerance);
	if (!request_id) {
	    results[i].attempted = true;
	    facetize_log(s, 0,
		    "FACETIZE: unable to queue B-Rep evaluation for %s\n",
		    results[i].object_name.c_str());
	    continue;
	}
	requests[request_id] = i;
    }

    facetize_log(s, 0,
	    "FACETIZE: evaluating %zu region roots as B-Reps using %zu persistent isolated workers\n",
	    requests.size(), options.worker_count);
    const int64_t start = bu_gettime();
    int64_t next_progress = start +
	BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
    size_t completed = 0;
    int pool_status = BRLCAD_OK;
    while (rt_brep_worker_pool_pending(pool) > 0) {
	struct rt_brep_worker_result worker_result =
	    RT_BREP_WORKER_RESULT_INIT;
	const int poll_status = rt_brep_worker_pool_poll(pool,
	    &worker_result, 100);
	if (poll_status < 0) {
	    facetize_failure(s, "B-Rep region worker pool failed");
	    pool_status = BRLCAD_ERROR;
	    break;
	}
	if (poll_status == 0) {
	    const int64_t now = bu_gettime();
	    if (now >= next_progress) {
		facetize_log(s, 0,
			"FACETIZE: evaluated %zu of %zu B-Rep region roots (%.1f seconds elapsed)\n",
			completed, requests.size(),
			(now - start) / FACETIZE_USEC_TO_SEC_DIVISOR);
		next_progress = now +
		    BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
	    }
	    continue;
	}

	auto request_it = requests.find(worker_result.request_id);
	if (request_it == requests.end()) {
	    rt_brep_worker_result_destroy(&worker_result);
	    facetize_failure(s, "B-Rep worker returned an unknown request");
	    pool_status = BRLCAD_ERROR;
	    break;
	}
	RegionBoolevalResult &result = results[request_it->second];
	result.attempted = true;
	result.boolean_status = worker_result.boolean_status;
	result.transport_status = worker_result.transport_status;
	result.diagnostic = worker_result.diagnostic ?
	    worker_result.diagnostic : "";
	result.conversion_info = worker_result.conversion_info;
	completed++;

	if (worker_result.transport_status != RT_BREP_WORKER_TRANSPORT_OK) {
	    facetize_log(s, 0,
		    "FACETIZE: B-Rep worker failed for %s: %s%s%s\n",
		    result.object_name.c_str(),
		    _brep_transport_name(worker_result.transport_status),
		    worker_result.diagnostic && worker_result.diagnostic[0] ?
		    " - " : "",
		    worker_result.diagnostic ? worker_result.diagnostic : "");
	} else if (worker_result.boolean_status != BREP_BOOLEAN_SUCCESS &&
		worker_result.boolean_status != BREP_BOOLEAN_EMPTY) {
	    const struct rt_brep_failure_info &failure =
		worker_result.conversion_info.failure;
	    facetize_log(s, 0,
		    "FACETIZE: B-Rep evaluation failed for %s: %s%s%s%s%s%s\n",
		    result.object_name.c_str(), ON_BooleanStatusDescription(
			worker_result.boolean_status),
		    failure.stage != RT_BREP_FAILURE_STAGE_NONE ? " (" : "",
		    failure.stage != RT_BREP_FAILURE_STAGE_NONE ?
			rt_brep_failure_stage_description(failure.stage) : "",
		    failure.stage != RT_BREP_FAILURE_STAGE_NONE ? "/" : "",
		    failure.stage != RT_BREP_FAILURE_STAGE_NONE ?
			rt_brep_failure_reason_description(failure.reason) : "",
		    failure.stage != RT_BREP_FAILURE_STAGE_NONE ? ")" : "");
	} else if (worker_result.boolean_status == BREP_BOOLEAN_EMPTY &&
		s->no_empty) {
	    facetize_log(s, 0,
		    "FACETIZE: B-Rep evaluation for %s is empty and --no-empty was requested\n",
		    result.object_name.c_str());
	} else if (_write_region_brep(work_dbip, result.output_name.c_str(),
		result.object_name.c_str(), &worker_result.brep,
		worker_result.boolean_status,
		worker_result.conversion_info) == BRLCAD_OK) {
	    result.succeeded = true;
	    if (worker_result.conversion_info.fidelity ==
		    RT_BREP_CONVERSION_FIDELITY_APPROXIMATE) {
		facetize_log(s, 0,
			"FACETIZE NOTE: %s produced a tolerance-bounded approximate B-Rep (relative tolerance %.6g, flags 0x%x, whole-tree retries %u, repaired ARBs %u)\n",
			result.object_name.c_str(),
			worker_result.conversion_info.declared_relative_tolerance,
			worker_result.conversion_info.approximation_flags,
			worker_result.conversion_info.whole_tree_regularization_attempts,
			worker_result.conversion_info.repaired_arb_count);
	    }
	} else {
	    facetize_log(s, 0,
		    "FACETIZE: unable to stage B-Rep output for %s\n",
		    result.object_name.c_str());
	}
	rt_brep_worker_result_destroy(&worker_result);
    }

    rt_brep_worker_pool_destroy(pool);
    db_close(work_dbip);
    facetize_log(s, 0,
	    "FACETIZE: isolated B-Rep region evaluation complete: %zu of %zu roots evaluated (%.1f seconds)\n",
	    completed, requests.size(),
	    (bu_gettime() - start) / FACETIZE_USEC_TO_SEC_DIVISOR);
    return pool_status;
}

static void
_summarize_brep_regions(struct _ged_facetize_state *s,
	const std::vector<RegionBoolevalResult> &results,
	double elapsed_seconds)
{
    if (!s || !s->region_summary)
	return;

    size_t succeeded = 0;
    size_t exact = 0;
    size_t approximate = 0;
    size_t empty = 0;
    unsigned int regularization_attempts = 0;
    unsigned int whole_tree_attempts = 0;
    unsigned int repaired_arbs = 0;
    for (const RegionBoolevalResult &result : results) {
	succeeded += result.succeeded ? 1u : 0u;
	exact += result.succeeded && result.conversion_info.fidelity ==
	    RT_BREP_CONVERSION_FIDELITY_EXACT ? 1u : 0u;
	approximate += result.succeeded && result.conversion_info.fidelity ==
	    RT_BREP_CONVERSION_FIDELITY_APPROXIMATE ? 1u : 0u;
	empty += result.succeeded &&
	    result.boolean_status == BREP_BOOLEAN_EMPTY ? 1u : 0u;
	regularization_attempts +=
	    result.conversion_info.regularization_attempts;
	whole_tree_attempts +=
	    result.conversion_info.whole_tree_regularization_attempts;
	repaired_arbs += result.conversion_info.repaired_arb_count;
    }

    bu_vls_trunc(s->region_summary, 0);
    bu_vls_printf(s->region_summary, "\n  B-Rep region conversion:\n");
    bu_vls_printf(s->region_summary, "    %-43s %8zu\n",
	"Total roots evaluated", results.size());
    bu_vls_printf(s->region_summary, "    %-43s %8.2f\n", "Runtime (sec)",
	elapsed_seconds);
    bu_vls_printf(s->region_summary, "    %-43s %8zu\n",
	"Successful B-Rep outputs", succeeded);
    bu_vls_printf(s->region_summary, "    %-43s %8zu\n",
	"Failed B-Rep conversions", results.size() - succeeded);
    if (s->tolerate_failures)
	bu_vls_printf(s->region_summary, "    %-43s %8zu\n",
	    "Original CSG regions retained", results.size() - succeeded);
    bu_vls_printf(s->region_summary, "    %-43s %8zu\n",
	"Exact B-Reps", exact);
    bu_vls_printf(s->region_summary, "    %-43s %8zu\n",
	"Tolerance-bounded approximate B-Reps", approximate);
    bu_vls_printf(s->region_summary, "    %-43s %8zu\n",
	"Empty Boolean results", empty);
    bu_vls_printf(s->region_summary, "    %-43s %8u\n",
	"Regularization attempts", regularization_attempts);
    bu_vls_printf(s->region_summary, "    %-43s %8u\n",
	"Whole-tree regularization attempts", whole_tree_attempts);
    bu_vls_printf(s->region_summary, "    %-43s %8u\n",
	"Near-planar ARBs repaired", repaired_arbs);
}

/* A tolerated B-Rep conversion failure leaves the source region in the
 * copied hierarchy.  Mark that object so callers can distinguish an
 * intentionally hybrid result from a complete B-Rep conversion. */
static int
_mark_brep_csg_fallback(struct db_i *dbip,
	const RegionBoolevalResult &result)
{
    if (!dbip || result.object_name.empty())
	return BRLCAD_ERROR;

    struct directory *dp = db_lookup(dbip, result.object_name.c_str(),
	LOOKUP_QUIET);
    if (!dp)
	return BRLCAD_ERROR;

    struct rt_db_internal internal;
    RT_DB_INTERNAL_INIT(&internal);
    if (rt_db_get_internal(&internal, dp, dbip, NULL) < 0)
	return BRLCAD_ERROR;

    (void)bu_avs_add(&internal.idb_avs, "facetize_output", "original_csg");
    (void)bu_avs_add(&internal.idb_avs, "brep_source_region",
	result.object_name.c_str());
    (void)bu_avs_add(&internal.idb_avs, "brep_conversion_fidelity",
	"unconverted");

    char value[64] = {0};
    snprintf(value, sizeof(value), "%d", result.boolean_status);
    (void)bu_avs_add(&internal.idb_avs, "brep_conversion_status", value);
    (void)bu_avs_add(&internal.idb_avs, "brep_worker_transport_status",
	_brep_transport_name(result.transport_status));
    _add_brep_failure_attributes(&internal.idb_avs,
	result.conversion_info.failure);

    return rt_db_put_internal(dp, dbip, &internal) < 0 ?
	BRLCAD_ERROR : BRLCAD_OK;
}

static int
_bot_metrics(struct db_i *dbip, const char *bot_name, double &out_sa, double &out_vol)
{
    out_sa = out_vol = -1.0;
    struct directory *dp = db_lookup(dbip, bot_name, LOOKUP_QUIET);
    if (!dp || (dp->d_flags & RT_DIR_COMB))
	return -1;

    struct rt_db_internal in;
    RT_DB_INTERNAL_INIT(&in);
    if (rt_db_get_internal(&in, dp, dbip, NULL) < 0)
	return -1;

    int ret = -1;
    if (in.idb_minor_type == DB5_MINORTYPE_BRLCAD_BOT) {
	struct rt_bot_internal *bot = (struct rt_bot_internal *)in.idb_ptr;
	if (bot->mode == RT_BOT_SOLID) {
	    if (bot->num_faces > 0 && bot->num_vertices > 0) {
		out_sa = bg_trimesh_area(bot->faces, bot->num_faces,
			(const point_t *)bot->vertices, bot->num_vertices);
		out_vol = bg_trimesh_volume(bot->faces, bot->num_faces,
			(const point_t *)bot->vertices, bot->num_vertices);
	    } else {
		out_sa = 0.0;
		out_vol = 0.0;
	    }
	    ret = 0;
	}
    }
    rt_db_free_internal(&in);
    return ret;
}

/**
 * Delete any existing object named @p bot_name from @p dbip and write a
 * new zero-face BoT in its place.  Used when Crofton detects that the
 * Boolean evaluation of a region is almost certainly empty (zero ray
 * intersections) so the facetize result should be empty too.
 */
static void
_write_empty_bot(struct db_i *dbip, const char *bot_name, int verbosity)
{
    struct directory *od = db_lookup(dbip, bot_name, LOOKUP_QUIET);
    if (od != RT_DIR_NULL) {
	db_delete(dbip, od);
	db_dirdelete(dbip, od);
    }
    struct rt_bot_internal *ebot;
    BU_GET(ebot, struct rt_bot_internal);
    ebot->magic        = RT_BOT_INTERNAL_MAGIC;
    ebot->mode         = RT_BOT_SOLID;
    ebot->orientation  = RT_BOT_CCW;
    ebot->thickness    = NULL;
    ebot->face_mode    = (struct bu_bitv *)NULL;
    ebot->bot_flags    = 0;
    ebot->num_vertices = 0;
    ebot->num_faces    = 0;
    ebot->vertices     = NULL;
    ebot->faces        = NULL;
    (void)_ged_facetize_write_bot(dbip, ebot, bot_name, verbosity);
}

static void
_clear_variant_plan(struct _ged_facetize_state *s)
{
    delete (FacetizeVariantPlan *)s->variant_plan;
    s->variant_plan = NULL;
}

/* returns 1 on pass, 0 on mismatch, -1 on unavailable/skip */
static int
_validate_csg_vs_bot(struct db_i *csg_dbip, const char *obj_name, struct db_i *bot_dbip, const char *bot_name, double sa_tol_pct, double vol_tol_pct, double *sa_err_pct, double *vol_err_pct);

static int
_validate_csg_metrics_vs_bot(const RegionCsgMetrics &csg_metrics,
	struct db_i *bot_dbip, const char *bot_name, double sa_tol_pct,
	double vol_tol_pct, double *sa_err_pct, double *vol_err_pct);

/* -----------------------------------------------------------------------
 * Perturbed-CSG in-memory db helpers for Pass 2 Crofton validation.
 *
 * Build a fresh in-memory database containing:
 *   - every CSG solid leaf from the original s->dbip region, with variant
 *     leaves replaced by ft_perturb-generated parametric copies (reusing
 *     the exact same perturbation factor recorded in vplan->variant_recs),
 *   - a region comb whose tree mirrors the original but with variant leaf
 *     names substituted.
 *
 * Crofton then raytraces against true parametric CSG geometry for the Pass 2
 * reference, rather than against BoTs or the unperturbed original.
 * ----------------------------------------------------------------------- */

struct PerturCsgCtx {
    struct db_i               *src_dbip;     /* original .g — read-only source */
    struct rt_wdb             *inmem_wdbp;   /* destination in-memory db */
    const FacetizeVariantPlan *vplan;
    std::vector<std::string>   path_stack;
    std::set<std::string>      written;      /* names already written to inmem */
    bool                       valid = true;
};

/* Forward declarations (mutually recursive). */
static union tree  *_pcsg_copy_tree(PerturCsgCtx &ctx, union tree *tp, bool in_sub);
static bool         _pcsg_make_comb(PerturCsgCtx &ctx, const char *comb_name, bool in_sub);

static bool
_pcsg_write_solid(PerturCsgCtx &ctx, const char *source_name,
	const char *output_name, const FacetizeVariantPlan::VariantRec *variant)
{
    if (!source_name || !output_name)
	return false;
    if (ctx.written.find(std::string(output_name)) != ctx.written.end())
	return true;

    struct directory *source_dp =
	db_lookup(ctx.src_dbip, source_name, LOOKUP_QUIET);
    if (!source_dp || (source_dp->d_flags & RT_DIR_COMB))
	return false;

    struct rt_db_internal source_internal;
    RT_DB_INTERNAL_INIT(&source_internal);
    if (rt_db_get_internal(&source_internal, source_dp, ctx.src_dbip, NULL) < 0)
	return false;

    bool written = false;
    int primitive_type = source_internal.idb_type;
    if (variant && primitive_type >= 0 && primitive_type < ID_MAXIMUM &&
	    OBJ[primitive_type].ft_perturb) {
	struct rt_db_internal *variant_internal = NULL;
	int perturb_result = OBJ[primitive_type].ft_perturb(&variant_internal,
		&source_internal, 0, variant->factor);
	if (perturb_result == BRLCAD_OK && variant_internal) {
	    written = (wdb_put_internal(ctx.inmem_wdbp, output_name,
		    variant_internal, 1.0) >= 0);
	    BU_PUT(variant_internal, struct rt_db_internal);
	} else if (variant_internal) {
	    rt_db_free_internal(variant_internal);
	    BU_PUT(variant_internal, struct rt_db_internal);
	}
    }

    if (written) {
	rt_db_free_internal(&source_internal);
    } else {
	/* Keep validation available when perturbation itself is unsupported:
	 * the unmodified CSG is still a better reference than no CSG. */
	written = (wdb_put_internal(ctx.inmem_wdbp, output_name,
		&source_internal, 1.0) >= 0);
    }

    if (written)
	ctx.written.insert(std::string(output_name));
    return written;
}

static union tree *
_pcsg_copy_tree(PerturCsgCtx &ctx, union tree *tp, bool in_sub)
{
    if (!tp) {
	ctx.valid = false;
	return NULL;
    }

    union tree *nt;
    BU_ALLOC(nt, union tree);
    RT_TREE_INIT(nt);
    nt->tr_op = tp->tr_op;

    switch (tp->tr_op) {
	case OP_DB_LEAF: {
	    const char *leaf = tp->tr_l.tl_name;
	    struct directory *ldp = db_lookup(ctx.src_dbip, leaf, LOOKUP_QUIET);
	    std::string use_name = leaf;

	    if (ldp && (ldp->d_flags & RT_DIR_COMB)) {
		/* Intermediate comb: recurse, writing it into the inmem db. */
		if (!_pcsg_make_comb(ctx, leaf, in_sub))
		    ctx.valid = false;
	    } else if (ldp) {
		/* Solid leaf: check for a variant. */
		std::string path_key;
		for (const auto &seg : ctx.path_stack)
		    path_key += "/" + seg;
		path_key += "/" + std::string(leaf);
		std::string role_key = path_key + (in_sub ? "#sub" : "#base");
		const FacetizeVariantPlan::VariantRec *variant = NULL;
		auto assignment = ctx.vplan->inst_to_variant.find(role_key);
		if (assignment != ctx.vplan->inst_to_variant.end()) {
		    auto record = ctx.vplan->variant_recs.find(assignment->second);
		    if (record != ctx.vplan->variant_recs.end()) {
			use_name = assignment->second;
			variant = &record->second;
		    }
		}
		if (!_pcsg_write_solid(ctx, leaf, use_name.c_str(), variant))
		    ctx.valid = false;
	    } else {
		ctx.valid = false;
	    }

	    nt->tr_l.tl_name = bu_strdup(use_name.c_str());
	    if (tp->tr_l.tl_mat) {
		nt->tr_l.tl_mat = (matp_t)bu_malloc(sizeof(mat_t), "tl_mat cp");
		MAT_COPY(nt->tr_l.tl_mat, tp->tr_l.tl_mat);
	    }
	    break;
	}
	case OP_UNION:
	case OP_INTERSECT:
			 nt->tr_b.tb_left  = _pcsg_copy_tree(ctx, tp->tr_b.tb_left,  in_sub);
			 nt->tr_b.tb_right = _pcsg_copy_tree(ctx, tp->tr_b.tb_right, in_sub);
			 break;
	case OP_SUBTRACT:
			 /* Right child of subtraction is always subtractive, regardless of
			  * the outer context, so pass in_sub=true for the right branch. */
			 nt->tr_b.tb_left  = _pcsg_copy_tree(ctx, tp->tr_b.tb_left,  in_sub);
			 nt->tr_b.tb_right = _pcsg_copy_tree(ctx, tp->tr_b.tb_right, true);
			 break;
	case OP_NOT:
	case OP_GUARD:
	case OP_XNOP:
			 nt->tr_b.tb_left = _pcsg_copy_tree(ctx, tp->tr_b.tb_left, in_sub);
			 break;
	default:
			 break;
    }
    return nt;
}

static bool
_pcsg_make_comb(PerturCsgCtx &ctx, const char *comb_name, bool in_sub)
{
    if (ctx.written.find(std::string(comb_name)) != ctx.written.end())
	return true;  /* already written */

    struct directory *dp = db_lookup(ctx.src_dbip, comb_name, LOOKUP_QUIET);
    if (!dp || !(dp->d_flags & RT_DIR_COMB)) return false;

    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, ctx.src_dbip, NULL) < 0)
	return false;

    struct rt_comb_internal *orig = (struct rt_comb_internal *)intern.idb_ptr;

    if (!orig->tree) {
	rt_db_free_internal(&intern);
	return false;
    }

    ctx.path_stack.push_back(std::string(comb_name));
    union tree *new_tree = _pcsg_copy_tree(ctx, orig->tree, in_sub);
    ctx.path_stack.pop_back();

    rt_db_free_internal(&intern);

    if (!new_tree || !ctx.valid) {
	if (new_tree)
	    db_free_tree(new_tree);
	return false;
    }

    struct rt_comb_internal *new_comb;
    BU_ALLOC(new_comb, struct rt_comb_internal);
    RT_COMB_INTERNAL_INIT(new_comb);
    new_comb->tree = new_tree;

    struct rt_db_internal new_intern;
    RT_DB_INTERNAL_INIT(&new_intern);
    new_intern.idb_major_type = DB5_MAJORTYPE_BRLCAD;
    new_intern.idb_type       = ID_COMBINATION;
    new_intern.idb_ptr        = (void *)new_comb;
    new_intern.idb_meth       = &OBJ[ID_COMBINATION];

    bool ok = (wdb_put_internal(ctx.inmem_wdbp, comb_name,
		&new_intern, 1.0) >= 0);
    /* wdb_put_internal frees new_intern (including new_comb + new_tree). */
    if (ok) ctx.written.insert(std::string(comb_name));
    return ok;
}

/**
 * Build a fresh in-memory database containing a perturbed-CSG copy of
 * @a region_name from @a src_dbip.  Solid leaves that have a variant record
 * in @a vplan are replaced by ft_perturb-generated parametric copies using
 * the exact factor stored in vplan->variant_recs; all other leaves are
 * copied verbatim from @a src_dbip.
 *
 * The region comb is written under its original name, so callers pass that
 * name directly to _validate_csg_vs_bot().
 *
 * Returns an allocated struct db_i * on success (caller must db_close() it),
 * or NULL on failure.
 */
static struct db_i *
_create_perturbed_csg_db(struct db_i *src_dbip, const char *region_name,
	const FacetizeVariantPlan *vplan)
{
    if (!src_dbip || !region_name || !vplan) return NULL;

    struct db_i *inmem_dbip = db_create_inmem();
    if (!inmem_dbip) return NULL;

    struct rt_wdb *inmem_wdbp = wdb_dbopen(inmem_dbip, RT_WDB_TYPE_DB_INMEM);
    if (!inmem_wdbp) { db_close(inmem_dbip); return NULL; }

    PerturCsgCtx ctx;
    ctx.src_dbip    = src_dbip;
    ctx.inmem_wdbp  = inmem_wdbp;
    ctx.vplan       = vplan;

    struct directory *root_dp = db_lookup(src_dbip, region_name, LOOKUP_QUIET);
    bool copied = false;
    if (root_dp && (root_dp->d_flags & RT_DIR_COMB)) {
	copied = _pcsg_make_comb(ctx, region_name, false);
    } else if (root_dp) {
	std::string role_key = "/" + std::string(region_name) + "#base";
	const FacetizeVariantPlan::VariantRec *variant = NULL;
	auto assignment = vplan->inst_to_variant.find(role_key);
	if (assignment != vplan->inst_to_variant.end()) {
	    auto record = vplan->variant_recs.find(assignment->second);
	    if (record != vplan->variant_recs.end())
		variant = &record->second;
	}
	copied = _pcsg_write_solid(ctx, region_name, region_name, variant);
    }

    if (!copied || !ctx.valid) {
	db_close(inmem_dbip);
	return NULL;
    }
    return inmem_dbip;
}

static int
_validate_csg_metrics_vs_bot(const RegionCsgMetrics &csg_metrics,
	struct db_i *bot_dbip, const char *bot_name, double sa_tol_pct,
	double vol_tol_pct, double *sa_err_pct, double *vol_err_pct)
{
    /* Return codes:
     *   1  PASS:      SA and volume within tolerance.
     *   0  MISMATCH:  outside tolerance — trigger perturb retry.
     *  -1  ERROR:     Crofton prep or BoT metric failure.
     *   2  FEW_HIT:   sampler found 1..CROFTON_FEW_HIT_THRESHOLD-1 crossings —
     *                 too few for a meaningful comparison; accept with note.
     *   3  ZERO_HIT:  sampler found zero crossings for a non-empty BoT —
     *                 the BoT output is suspect; warn user to inspect.       */
    if (csg_metrics.crossings < 0)
	return -1;
    double bsa = -1.0, bvol = -1.0;
    if (_bot_metrics(bot_dbip, bot_name, bsa, bvol) != 0)
	return -1;

    /* --- Empty-BoT case: pass iff the CSG also read as empty ---------- */
    if (std::fabs(bsa) <= FACETIZE_RT_EMPTY_TOL && std::fabs(bvol) <= FACETIZE_RT_EMPTY_TOL) {
	bool csg_empty = (csg_metrics.crossings == 0);
	*sa_err_pct  = csg_empty ? 0.0 : 100.0;
	*vol_err_pct = csg_empty ? 0.0 : 100.0;
	return csg_empty ? 1 : 0;
    }

    /* --- Non-empty BoT: examine Crofton hit count --------------------- */

    /* Zero crossings: the sampler fired rays but hit nothing.  The BoT is
     * non-empty, which is suspicious — either the CSG has genuinely been
     * reduced to nothing (e.g. a subtractor fully engulfs the base) and
     * the BoT contains leftover noise triangles, or the geometry is so
     * extreme that not a single stochastic chord hit it.  Either outcome
     * warrants user inspection rather than silent acceptance.            */
    if (csg_metrics.crossings == 0) {
	*sa_err_pct  = 100.0;
	*vol_err_pct = 100.0;
	return 3;
    }

    /* Few crossings: the sampler did find geometry but the count is below
     * the threshold at which the SA estimate is statistically reliable
     * (~1/sqrt(N) noise > 14 %).  A perturb retry would face the same
     * sampling limitation, so we accept the BoT with a note instead.    */
    if (csg_metrics.crossings < CROFTON_FEW_HIT_THRESHOLD) {
	*sa_err_pct  = 100.0;
	*vol_err_pct = 100.0;
	return 2;
    }

    /* Normal case: enough crossings for a reliable SA/volume estimate.   */
    double sa_err = (bsa > 0.0) ?
	std::fabs(csg_metrics.surface_area - bsa) / bsa : 1.0;
    double vol_err = (bvol > 0.0) ?
	std::fabs(csg_metrics.volume - bvol) / bvol : 1.0;
    *sa_err_pct  = sa_err  * 100.0;
    *vol_err_pct = vol_err * 100.0;
    return (sa_err > sa_tol_pct || vol_err > vol_tol_pct) ? 0 : 1;
}

static int
_validate_csg_vs_bot(struct db_i *csg_dbip, const char *obj_name,
	struct db_i *bot_dbip, const char *bot_name, double sa_tol_pct,
	double vol_tol_pct, double *sa_err_pct, double *vol_err_pct)
{
    RegionCsgMetrics csg_metrics;
    csg_metrics.object_name = obj_name ? obj_name : "";
    csg_metrics.crossings = facetize_csg_metrics(csg_dbip, obj_name,
	    &csg_metrics.surface_area, &csg_metrics.volume);
    return _validate_csg_metrics_vs_bot(csg_metrics, bot_dbip, bot_name,
	    sa_tol_pct, vol_tol_pct, sa_err_pct, vol_err_pct);
}

int
_ged_facetize_regions(struct _ged_facetize_state *s, const FacetizePlan &plan)
{
    int ret = BRLCAD_OK;
    struct db_i *dbip = s->dbip;
    struct bu_list *vlfree = &rt_vlfree;
    int64_t region_start = bu_gettime();

    /* Convert percentage thresholds (0–100) to fractions (0–1) once. */
    const double perturb_sa_frac  = s->perturb_sa_tol  / 100.0;
    const double perturb_vol_frac = s->perturb_vol_tol / 100.0;

    /* Validation outcome counters — accumulated across all regions. */
    int vcnt_skip         = 0; /* skipped: no perturbable leaf */
    int vcnt_total        = 0; /* entered validation path */
    int vcnt_naturally_empty = 0; /* Boolean eval itself produced an empty BoT (no geometry) */
    int vcnt_p1_pass      = 0; /* P1 MATCH (within threshold) */
    int vcnt_few_hit      = 0; /* P1: few Crofton hits — accepted with note (sub-mm geometry found) */
    int vcnt_zero_hit     = 0; /* P1: zero Crofton hits — non-empty BoT is suspicious */
    int vcnt_p1_trigger   = 0; /* P1 MISMATCH (triggered perturb retry) */
    int vcnt_p2_pass      = 0; /* P2 MATCH after perturb */
    int vcnt_p2_topoflip  = 0; /* P2: Crofton-zero/few after perturb (perturb shifted topology) */
    int vcnt_p2_warn      = 0; /* P2 persistent validation mismatch */
    int vcnt_unavail      = 0; /* validation unavailable (metric/prep failure) */
    int vcnt_adjusted_instances = 0;
    int vcnt_sub_variants = 0;
    int vcnt_perturb_fallbacks = 0;
    int vcnt_tess_failures = 0;
    std::set<std::string> inspect_regions;

    /* Used the libged tolerances */
    struct rt_wdb *wdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_DEFAULT);
    s->tol = &(wdbp->wdb_ttol);

    int argc = (int)plan.inputs.size();
    std::vector<const char *> argv = plan.input_argv();
    struct directory **dpa = (struct directory **)bu_calloc(argc, sizeof(struct directory *), "dp array");
    for (int i = 0; i < argc; i++) {
	dpa[i] = db_lookup(dbip, argv[i], LOOKUP_QUIET);
	if (!dpa[i]) {
	    facetize_failure(s, "input object '%s' disappeared before region processing", argv[i]);
	    bu_free(dpa, "dp array");
	    return BRLCAD_ERROR;
	}
    }
    const char *oname = plan.execution.writes_in_place() ? NULL : plan.output.c_str();

    // Before we go any further, see if we actually have regions in the
    // specified input(s).
    const char *active_regions = "( -type r ! -below -type r )";
    struct bu_ptbl *ar = NULL;
    BU_ALLOC(ar, struct bu_ptbl);
    if (db_search(ar, DB_SEARCH_RETURN_UNIQ_DP, active_regions, argc, dpa, dbip, NULL, NULL, NULL) < 0) {
	if (s->verbosity >= 0) {
	    bu_log("regions.cpp:%d Problem searching for active regions - aborting.\n", __LINE__);
	}
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "free dpa");
	return BRLCAD_ERROR;
    }

    // If we have none, use the normal object-mode implementation.  Keeping
    // one dispatch path prevents evaluator options from drifting between the
    // two modes.
    if (!BU_PTBL_LEN(ar) && !s->execution.writes_brep()) {
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "dpa");
	return _ged_facetize_objs(s, plan);
    }

    // We've got something warranting region processiong. For the working file
    // setup, we need to check the solids to see if any supporting files need
    // to be copied
    const char *active_solids = "! -type comb";
    struct bu_ptbl *as = NULL;
    BU_ALLOC(as, struct bu_ptbl);
    if (db_search(as, DB_SEARCH_RETURN_UNIQ_DP, active_solids, argc, dpa, dbip, NULL, NULL, NULL) < 0) {
	if (s->verbosity >= 0) {
	    bu_log("regions.cpp:%d Problem searching for active solids - aborting.\n", __LINE__);
	}
	bu_ptbl_free(as);
	bu_free(as, "as table");
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "free dpa");
	return BRLCAD_ERROR;
    }
    if (!BU_PTBL_LEN(as)) {
	/* No active solids (unlikely but technically possible), nothing to do */
	bu_ptbl_free(as);
	bu_free(as, "as table");
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "free dpa");
	return BRLCAD_OK;
    }

    char kfname[MAXPATHLEN];
    char tmpwfile[MAXPATHLEN];

    /* Figure out the working .g filename */
    struct bu_vls wfilename = BU_VLS_INIT_ZERO;
    // Hash the path string and construct
    unsigned long long hash_num = bu_data_hash((void *)bu_vls_cstr(s->bname), bu_vls_strlen(s->bname));
    bu_vls_sprintf(&wfilename, "facetize_regions_%s_%llu", bu_vls_cstr(s->bname), hash_num);

    // Have filename, get a location in the cache directory
    bu_dir(tmpwfile, MAXPATHLEN, s->wdir, bu_vls_cstr(&wfilename), NULL);
    bu_vls_sprintf(s->wfile, "%s", tmpwfile);
    bu_vls_printf(&wfilename, "_keep");
    bu_dir(kfname, MAXPATHLEN, s->wdir, bu_vls_cstr(&wfilename), NULL);
    bu_vls_free(&wfilename);

    // Set up working file.  We will reuse this for each region->bot conversion.
    // We pass in the list of all active solids so any necessary supporting data
    // files also get copied over.
    if (_ged_facetize_working_file_setup(s, as) != BRLCAD_OK) {
	if (s->verbosity >= 0) {
	    bu_log("regions.cpp:%d Failed to set up working file - aborting.\n", __LINE__);
	}
	bu_ptbl_free(as);
	bu_free(as, "as table");
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "free dpa");
	return BRLCAD_ERROR;
    }

    // Manifold BoT evaluation needs tessellated leaves.  NMG and B-Rep
    // evaluators consume the source primitives directly.
    if (s->execution.writes_bot() &&
	    !s->execution.uses_nmg_boolean()) {
	if (_ged_facetize_leaves_tri(s, dbip, as)) {
	    if (s->verbosity >= 0) {
		bu_log("regions.cpp:%d Failed to tessellate all solids - aborting.\n", __LINE__);
	    }
	    if (s->variant_plan) {
		delete (FacetizeVariantPlan *)s->variant_plan;
		s->variant_plan = NULL;
	    }
	    bu_ptbl_free(as);
	    bu_free(as, "as table");
	    bu_ptbl_free(ar);
	    bu_free(ar, "ar table");
	    bu_free(dpa, "free dpa");
	    return BRLCAD_ERROR;
	}
    }

    // Done with solids table
    bu_ptbl_free(as);
    bu_free(as, "as table");

    // If we have any solids in the hierarchies with only combs above them,
    // they are "implicit" regions and must be facetized individually.
    const char *implicit_regions = "( ! -below -type r ! -type comb )";
    struct bu_ptbl *ir = NULL;
    BU_ALLOC(ir, struct bu_ptbl);
    if (db_search(ir, DB_SEARCH_RETURN_UNIQ_DP, implicit_regions, argc, dpa, dbip, NULL, NULL, NULL) < 0) {
	if (s->verbosity >= 0) {
	    bu_log("Problem searching for implicit regions - aborting.\n");
	}
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_ptbl_free(ir);
	bu_free(ir, "ir table");
	bu_free(dpa, "free dpa");
	return BRLCAD_ERROR;
    }
    if (BU_PTBL_LEN(ir)) {
	if (s->execution.uses_nmg_boolean()) {
	    for (size_t i = 0; i < BU_PTBL_LEN(ir); i++) {
		struct directory *idp = (struct directory *)BU_PTBL_GET(ir, i);
		std::string object_name(idp->d_namep);
		struct db_i *wdbip = _open_working_db(s);
		if (!wdbip) {
		    facetize_failure(s, "unable to open working database while evaluating '%s' with NMG", object_name.c_str());
		    bu_ptbl_free(ir);
		    bu_free(ir, "ir table");
		    bu_ptbl_free(ar);
		    bu_free(ar, "ar table");
		    bu_free(dpa, "free dpa");
		    return BRLCAD_ERROR;
		}
		std::vector<std::string> object_input(1, object_name);
		int nret = _nmg_eval_in_db(s, wdbip, object_input,
			object_name.c_str());
		if (nret != BRLCAD_OK) {
		    if (s->verbosity >= 0)
			bu_log("regions.cpp:%d Failed to process %s.\n", __LINE__, object_name.c_str());
		    bu_ptbl_free(ir);
		    bu_free(ir, "ir table");
		    bu_ptbl_free(ar);
		    bu_free(ar, "ar table");
		    bu_free(dpa, "free dpa");
		    db_close(wdbip);
		    return BRLCAD_ERROR;
		}
		db_close(wdbip);
	    }
	}
    }

    /* Build the list of roots to evaluate to output solids:
     *  - active regions
     *  - implicit non-region solids when not in NMG mode */
    struct bu_ptbl eval_roots = BU_PTBL_INIT_ZERO;
    std::set<std::string> eval_names;
    for (size_t i = 0; i < BU_PTBL_LEN(ar); i++) {
	struct directory *dp = (struct directory *)BU_PTBL_GET(ar, i);
	eval_names.insert(std::string(dp->d_namep));
	bu_ptbl_ins(&eval_roots, (long *)dp);
    }
    if (!s->execution.uses_nmg_boolean()) {
	for (size_t i = 0; i < BU_PTBL_LEN(ir); i++) {
	    struct directory *dp = (struct directory *)BU_PTBL_GET(ir, i);
	    if (eval_names.find(std::string(dp->d_namep)) == eval_names.end()) {
		eval_names.insert(std::string(dp->d_namep));
		bu_ptbl_ins(&eval_roots, (long *)dp);
	    }
	}
    }
    size_t eval_total = BU_PTBL_LEN(&eval_roots);

    /* Region mode starts with the baseline BoT path and only enables/tessellates
     * variants if Pass 1 validation says a perturb retry is needed. */
    if (s->execution.writes_bot() &&
	    !s->execution.uses_nmg_boolean() &&
	    s->execution.uses_perturbation())
	s->use_variant_plan = 0;

    /* The original-CSG side of Pass 1 validation is independent of generated
     * BoTs and of all other roots.  Sample those references concurrently
     * before entering the serial Boolean/write phase.  Perturb retries remain
     * serial because they create temporary variants in the working database. */
    std::vector<RegionCsgMetrics> csg_metrics(eval_total);
    if (s->execution.writes_bot() &&
	    !s->execution.uses_nmg_boolean() &&
	    s->execution.uses_perturbation()) {
	for (size_t i = 0; i < BU_PTBL_LEN(&eval_roots); i++) {
	    struct directory *dp =
		(struct directory *)BU_PTBL_GET(&eval_roots, i);
	    csg_metrics[i].object_name = dp->d_namep;
	    std::set<std::string> visited;
	    csg_metrics[i].can_validate =
		_has_perturbable_leaf(s->dbip, dp, visited);
	}
	_collect_region_csg_metrics(s, csg_metrics);
    }

    // For evaluated roots, reduce each CSG tree to one output solid and
    // place that result back into the working hierarchy.
    struct bu_vls bname = BU_VLS_INIT_ZERO;
    std::vector<RegionBoolevalResult> region_boolevals(eval_total);
    int parallel_eval_status = BRLCAD_OK;
    if (!s->execution.uses_nmg_boolean() && eval_total) {
	struct db_i *name_dbip = db_open(bu_vls_cstr(s->wfile),
		DB_OPEN_READONLY);
	if (name_dbip && db_dirbuild(name_dbip) >= 0) {
	    for (size_t i = 0; i < eval_total; i++) {
		struct directory *root =
		    (struct directory *)BU_PTBL_GET(&eval_roots, i);
		region_boolevals[i].object_name = root->d_namep;
		bu_vls_sprintf(&bname, "%s.%s", root->d_namep,
			s->execution.writes_brep() ? "brep" : "bot");
		if (db_lookup(name_dbip, bu_vls_cstr(&bname),
			LOOKUP_QUIET) != RT_DIR_NULL)
		    bu_vls_incr(&bname, NULL, NULL, &_db_uniq_test,
			    (void *)name_dbip);
		region_boolevals[i].output_name = bu_vls_cstr(&bname);
	    }
	}
	if (name_dbip)
	    db_close(name_dbip);
	if (!region_boolevals.empty() &&
		!region_boolevals[0].output_name.empty()) {
	    parallel_eval_status = s->execution.writes_brep() ?
		_evaluate_regions_brep(s, region_boolevals) :
		_evaluate_regions_parallel(s, region_boolevals);
	} else if (s->execution.writes_brep()) {
	    parallel_eval_status = BRLCAD_ERROR;
	}
    }

    if (s->execution.writes_brep())
	_summarize_brep_regions(s, region_boolevals,
	    (bu_gettime() - region_start) / FACETIZE_USEC_TO_SEC_DIVISOR);

    auto cleanup_eval_error = [&]() {
	if (s->variant_plan) {
	    delete (FacetizeVariantPlan *)s->variant_plan;
	    s->variant_plan = NULL;
	}
	bu_ptbl_free(&eval_roots);
	bu_ptbl_free(ir);
	bu_free(ir, "ir table");
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_vls_free(&bname);
	bu_free(dpa, "free dpa");
    };

    if (parallel_eval_status != BRLCAD_OK) {
	cleanup_eval_error();
	return BRLCAD_ERROR;
    }

    struct db_i *wdbip = _open_working_db(s);
    if (!wdbip) {
	cleanup_eval_error();
	return BRLCAD_ERROR;
    }

    int bret = BRLCAD_OK;
    int64_t finalization_start = bu_gettime();
    int64_t next_finalization_progress = finalization_start +
	BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
    facetize_log(s, 0, s->execution.writes_brep() ?
	    "FACETIZE: finalizing %zu B-Rep region roots\n" :
	    "FACETIZE: finalizing and validating %zu region roots\n",
	    eval_total);
    for (size_t i = 0; i < BU_PTBL_LEN(&eval_roots); i++) {
	struct directory *dpw[2] = {NULL};
	dpw[0] = (struct directory *)BU_PTBL_GET(&eval_roots, i);

	// Get a name for the region's evaluated output solid.
	if (!region_boolevals[i].output_name.empty()) {
	    bu_vls_sprintf(&bname, "%s",
		    region_boolevals[i].output_name.c_str());
	} else if (s->execution.writes_nmg()) {
	    bu_vls_sprintf(&bname, "%s.nmg", dpw[0]->d_namep);
	} else if (s->execution.writes_brep()) {
	    bu_vls_sprintf(&bname, "%s.brep", dpw[0]->d_namep);
	} else {
	    bu_vls_sprintf(&bname, "%s.bot", dpw[0]->d_namep);
	}

	if (region_boolevals[i].output_name.empty()) {
	    struct directory *dcheck = db_lookup(wdbip,
		    bu_vls_cstr(&bname), LOOKUP_QUIET);
	    if (dcheck != RT_DIR_NULL)
		bu_vls_incr(&bname, NULL, NULL, &_db_uniq_test,
			(void *)wdbip);
	}

	if (s->execution.uses_nmg_boolean()) {
	    std::vector<std::string> object_input(1, dpw[0]->d_namep);
	    bret = _nmg_eval_in_db(s, wdbip, object_input,
		    bu_vls_cstr(&bname));
	} else if (s->execution.writes_brep()) {
	    bret = region_boolevals[i].attempted &&
		region_boolevals[i].succeeded ? BRLCAD_OK : BRLCAD_ERROR;
	} else {
	    // Need wdbp in the next two stages for tolerances
	    struct rt_wdb *wwdbp = wdb_dbopen(wdbip, RT_WDB_TYPE_DB_DEFAULT);
	    if (region_boolevals[i].attempted) {
		bret = region_boolevals[i].succeeded ?
		    BRLCAD_OK : BRLCAD_ERROR;
	    } else {
		char *obj_name = bu_strdup(dpw[0]->d_namep);
		bret = _ged_facetize_booleval_tri(s, wdbip, wwdbp, 1,
			(const char **)&obj_name, bu_vls_cstr(&bname),
			vlfree, 1, i+1, eval_total);
		bu_free(obj_name, "obj_name");
	    }

	    /* Track regions where the Boolean evaluation itself yielded no geometry.
	     * These are distinct from zero-hit replacements: here the tessellator
	     * wrote an empty BoT directly (e.g. a subtraction that removes all of
	     * the base solid), without any suspicious non-empty intermediate.     */
	    if (bret == BRLCAD_OK) {
		struct directory *ebot_dp = db_lookup(wdbip, bu_vls_cstr(&bname), LOOKUP_QUIET);
		if (ebot_dp != RT_DIR_NULL) {
		    struct rt_db_internal einternal;
		    RT_DB_INTERNAL_INIT(&einternal);
		    if (rt_db_get_internal(&einternal, ebot_dp, wdbip, NULL) >= 0) {
			if (einternal.idb_minor_type == DB5_MINORTYPE_BRLCAD_BOT) {
			    struct rt_bot_internal *ebot = (struct rt_bot_internal *)einternal.idb_ptr;
			    if (ebot->num_faces == 0)
				vcnt_naturally_empty++;
			}
			rt_db_free_internal(&einternal);
		    }
		}
	    }

	    bool can_validate = s->execution.uses_perturbation() &&
		csg_metrics[i].can_validate;
	    if (s->execution.uses_perturbation() && !can_validate) {
		vcnt_skip++;
		if (s->verbosity > 0)
		    bu_log("FACETIZE: %s has no ft_perturb-capable leaves; skipping raytrace validation\n", dpw[0]->d_namep);
	    }

	    if (bret == BRLCAD_OK && s->execution.uses_perturbation() && can_validate) {
		vcnt_total++;
		double sa_err_pct = -1.0, vol_err_pct = -1.0;
		int vret = csg_metrics[i].attempted ?
		    _validate_csg_metrics_vs_bot(csg_metrics[i], wdbip,
			    bu_vls_cstr(&bname), perturb_sa_frac,
			    perturb_vol_frac, &sa_err_pct, &vol_err_pct) :
		    _validate_csg_vs_bot(s->dbip, dpw[0]->d_namep, wdbip,
			    bu_vls_cstr(&bname), perturb_sa_frac,
			    perturb_vol_frac, &sa_err_pct, &vol_err_pct);
		if (vret == 1) {
		    vcnt_p1_pass++;
		    facetize_log(s, 1, "FACETIZE: %s CSG vs BoT MATCH (SA_err=%.2f%% VOL_err=%.2f%%) - skipping perturb\n",
			    dpw[0]->d_namep, sa_err_pct, vol_err_pct);
		}
		/* Return code 2: Crofton found a few crossings (1 to
		 * CROFTON_FEW_HIT_THRESHOLD-1) but not enough for a
		 * statistically reliable SA estimate.  The geometry is real
		 * but very small.  Accept the BoT and skip perturb retry.    */
		if (vret == 2) {
		    vcnt_few_hit++;
		    inspect_regions.insert(std::string(dpw[0]->d_namep) + " (few ray hits)");
		    facetize_log(s, 1, "FACETIZE NOTE: %s Crofton found very few ray intersections with CSG geometry (sub-mm or near-degenerate); BoT accepted - verify modeling intent\n",
			    dpw[0]->d_namep);
		}
		/* Return code 3: Crofton found zero crossings for a non-empty
		 * BoT.  With zero ray intersections the CSG Boolean evaluation
		 * most likely produces nothing (e.g. a subtractor fully engulfs
		 * the base).  Replace the suspect non-empty BoT with an empty
		 * one to match the expected raytrace behavior.                   */
		if (vret == 3) {
		    vcnt_zero_hit++;
		    inspect_regions.insert(std::string(dpw[0]->d_namep) + " (zero CSG ray hits)");
		    facetize_log(s, 1, "FACETIZE: %s Crofton found zero ray intersections with CSG geometry; Boolean eval likely empty - replacing BoT with empty\n",
			    dpw[0]->d_namep);
		    if (!s->no_empty)
			_write_empty_bot(wdbip, bu_vls_cstr(&bname), s->verbosity);
		}
		if (vret == 0) {
		    vcnt_p1_trigger++;
		    double finalization_elapsed =
			(bu_gettime() - finalization_start) /
			FACETIZE_USEC_TO_SEC_DIVISOR;
		    facetize_log(s, 0,
			    "FACETIZE: perturb retry for %s (root %zu of %zu, "
			    "%d %s triggered, %.1f seconds elapsed)\n",
			    dpw[0]->d_namep, i + 1, eval_total,
			    vcnt_p1_trigger,
			    vcnt_p1_trigger == 1 ? "retry" : "retries",
			    finalization_elapsed);
		    facetize_log(s, 1, "FACETIZE: %s CSG vs BoT MISMATCH (SA_err=%.2f%% VOL_err=%.2f%%) - triggering perturb\n",
			    dpw[0]->d_namep, sa_err_pct, vol_err_pct);
		    /* Region retries intentionally use a fresh plan scoped to the
		     * failed root so passing regions do not create perturb variants. */
		    _clear_variant_plan(s);
		    FacetizeVariantPlan *region_vplan =
			_ged_facetize_build_variant_plan(s, 1, dpw, wdbip);
		    if (region_vplan) {
			s->variant_plan = (void *)region_vplan;
			vcnt_adjusted_instances += region_vplan->n_adjusted_instances;
			vcnt_sub_variants += region_vplan->n_sub_variants;
			vcnt_perturb_fallbacks += region_vplan->n_perturb_fallbacks;
			if (!region_vplan->variant_names.empty()) {
			    db_close(wdbip);
			    wdbip = NULL;
			    _ged_facetize_tessellate_variant_names(s, region_vplan);
			    wdbip = _open_working_db(s);
			    if (!wdbip) {
				bret = BRLCAD_ERROR;
			    } else {
				wwdbp = wdb_dbopen(wdbip, RT_WDB_TYPE_DB_DEFAULT);
			    }
			}
			vcnt_tess_failures += region_vplan->n_variant_tess_failures;
		    }
		    if (region_vplan) {
			if (bret == BRLCAD_OK) {
			    s->use_variant_plan = 1;
			    struct directory *od = db_lookup(wdbip, bu_vls_cstr(&bname), LOOKUP_QUIET);
			    if (od != RT_DIR_NULL) {
				db_delete(wdbip, od);
				db_dirdelete(wdbip, od);
			    }
			    char *obj_name_retry = bu_strdup(dpw[0]->d_namep);
			    bret = _ged_facetize_booleval_tri(s, wdbip, wwdbp, 1,
				    (const char **)&obj_name_retry, bu_vls_cstr(&bname),
				    vlfree, 1, i+1, -1);
			    bu_free(obj_name_retry, "obj_name_retry");
			    s->use_variant_plan = 0;
			}

			if (bret == BRLCAD_OK) {
			    double sa_err2 = -1.0, vol_err2 = -1.0;
			    /* Compare the perturbed BoT (exact bg_trimesh metrics)
			     * against a Crofton raytrace of the perturbed CSG: build
			     * a fresh in-memory db whose leaves are ft_perturb-
			     * generated parametric CSG copies from s->dbip (the
			     * exact same factor stored in region_vplan->variant_recs).
			     * Fall back to the original-CSG reference if the db
			     * cannot be built (e.g. no region_vplan or all primitives lack
			     * ft_perturb support). */
			    struct db_i *perturb_dbip = _create_perturbed_csg_db(
				    s->dbip, dpw[0]->d_namep, region_vplan);
			    struct db_i *csg_ref_dbip =
				perturb_dbip ? perturb_dbip : s->dbip;
			    int vret2 = _validate_csg_vs_bot(
				    csg_ref_dbip, dpw[0]->d_namep,
				    wdbip, bu_vls_cstr(&bname),
				    perturb_sa_frac, perturb_vol_frac,
				    &sa_err2, &vol_err2);
			    if (perturb_dbip) db_close(perturb_dbip);
			    if (vret2 == 1) {
				vcnt_p2_pass++;
				facetize_log(s, 1, "FACETIZE: %s perturbed CSG vs BoT MATCH (SA_err=%.2f%% VOL_err=%.2f%%) - perturb successful\n",
					dpw[0]->d_namep, sa_err2, vol_err2);
			    }
			    /* Return code 2 at P2: few Crofton crossings for
			     * perturbed CSG — too noisy to compare, but the sampler
			     * found geometry.  Accept the perturbed BoT with a note
			     * (topology may have shifted slightly).                 */
			    if (vret2 == 2) {
				vcnt_p2_topoflip++;
				inspect_regions.insert(std::string(dpw[0]->d_namep) + " (few perturbed CSG crossings)");
				facetize_log(s, 1, "FACETIZE NOTE: %s Crofton found very few crossings for perturbed CSG; perturb may have shifted geometry - check output\n",
					dpw[0]->d_namep);
			    }
			    /* Return code 3 at P2: zero Crofton crossings for
			     * perturbed CSG.  The perturb shifted the geometry so
			     * the parametric CSG appears empty (subtractor likely
			     * now fully engulfs the base).  Replace the perturbed
			     * BoT with an empty one to match raytrace behaviour.   */
			    if (vret2 == 3) {
				vcnt_zero_hit++;
				inspect_regions.insert(std::string(dpw[0]->d_namep) + " (zero perturbed CSG crossings)");
				facetize_log(s, 1, "FACETIZE: %s Crofton found zero crossings for perturbed CSG; Boolean eval likely empty after perturb - replacing BoT with empty\n",
					dpw[0]->d_namep);
				if (!s->no_empty)
				    _write_empty_bot(wdbip, bu_vls_cstr(&bname), s->verbosity);
			    }
			    if (vret2 == 0) {
				vcnt_p2_warn++;
				inspect_regions.insert(std::string(dpw[0]->d_namep) + " (persistent mismatch after perturb)");
				facetize_log(s, 1, "FACETIZE WARNING: %s persistent validation mismatch after perturb retry (SA_err=%.2f%% VOL_err=%.2f%%) - check output geometry with 'lint'\n",
					dpw[0]->d_namep, sa_err2, vol_err2);
			    }
			    if (vret2 < 0) {
				vcnt_unavail++;
				if (s->verbosity > 0)
				    bu_log("FACETIZE: validation unavailable after perturb retry for %s\n", dpw[0]->d_namep);
			    }
			}
		    } else {
			vcnt_unavail++;
			inspect_regions.insert(std::string(dpw[0]->d_namep) + " (perturb plan unavailable)");
			if (s->verbosity > 0)
			    bu_log("FACETIZE: perturb plan unavailable for %s\n", dpw[0]->d_namep);
		    }
		    _clear_variant_plan(s);
		}
		if (vret < 0) {
		    vcnt_unavail++;
		    inspect_regions.insert(std::string(dpw[0]->d_namep) + " (validation unavailable)");
		    if (s->verbosity > 0)
			bu_log("FACETIZE: validation unavailable for %s (crofton/metric prep failure)\n", dpw[0]->d_namep);
		}
	    }
	}

	if (bret != BRLCAD_OK && s->execution.writes_brep() &&
		s->tolerate_failures) {
	    const RegionBoolevalResult &failed = region_boolevals[i];
	    const char *reason = "B-Rep result could not be staged";
	    if (!failed.attempted) {
		reason = "B-Rep evaluation was not attempted";
	    } else if (failed.transport_status != RT_BREP_WORKER_TRANSPORT_OK) {
		reason = _brep_transport_name(failed.transport_status);
	    } else if (failed.boolean_status != BREP_BOOLEAN_SUCCESS &&
		    failed.boolean_status != BREP_BOOLEAN_EMPTY) {
		reason = ON_BooleanStatusDescription(failed.boolean_status);
	    }
	    if (_mark_brep_csg_fallback(wdbip, failed) != BRLCAD_OK) {
		facetize_failure(s,
			"unable to mark retained CSG region '%s' after B-Rep conversion failure",
			failed.object_name.c_str());
		break;
	    }
	    facetize_tolerated_failure(s,
		    "region '%s' was retained as original CSG because its B-Rep conversion failed: %s%s%s",
		    failed.object_name.c_str(), reason,
		    failed.diagnostic.empty() ? "" : " - ",
		    failed.diagnostic.c_str());
	    bret = BRLCAD_OK;
	    continue;
	}

	if (bret != BRLCAD_OK) {
	    if (s->verbosity >= 0)
		bu_log("regions.cpp:%d Failed to generate %s.\n", __LINE__, bu_vls_cstr(&bname));
	    break;
	}

	// Replace comb roots with their evaluated BoT/NMG or swap primitive roots.
	struct directory *wdp = db_lookup(wdbip, dpw[0]->d_namep, LOOKUP_QUIET);
	if (wdp && (wdp->d_flags & RT_DIR_COMB)) {
	    struct rt_db_internal intern;
	    struct rt_comb_internal *comb;
	    RT_DB_INTERNAL_INIT(&intern);
	    if (rt_db_get_internal(&intern, wdp, wdbip, NULL) < 0) {
		facetize_failure(s, "unable to read working combination '%s'", dpw[0]->d_namep);
		db_close(wdbip);
		bu_ptbl_free(&eval_roots);
		bu_ptbl_free(ir);
		bu_free(ir, "ir table");
		bu_ptbl_free(ar);
		bu_free(ar, "ar table");
		bu_vls_free(&bname);
		bu_free(dpa, "free dpa");
		return BRLCAD_ERROR;
	    }
	    comb = (struct rt_comb_internal *)(&intern)->idb_ptr;
	    RT_CK_COMB(comb);
	    db_free_tree(comb->tree);
	    union tree *tp;
	    struct rt_tree_array *tree_list;
	    BU_GET(tree_list, struct rt_tree_array);
	    tree_list[0].tl_op = OP_UNION;
	    BU_GET(tp, union tree);
	    RT_TREE_INIT(tp);
	    tree_list[0].tl_tree = tp;
	    tp->tr_l.tl_op = OP_DB_LEAF;
	    tp->tr_l.tl_name = bu_strdup(bu_vls_cstr(&bname));
	    tp->tr_l.tl_mat = NULL;
	    comb->tree = (union tree *)db_mkgift_tree(tree_list, 1);
	    struct rt_wdb *wwdbp = wdb_dbopen(wdbip, RT_WDB_TYPE_DB_DEFAULT);
	    if (wdb_put_internal(wwdbp, wdp->d_namep, &intern, 1.0) < 0) {
		facetize_failure(s, "unable to update working combination '%s'", dpw[0]->d_namep);
		db_close(wdbip);
		bu_ptbl_free(&eval_roots);
		bu_ptbl_free(ir);
		bu_free(ir, "ir table");
		bu_ptbl_free(ar);
		bu_free(ar, "ar table");
		bu_vls_free(&bname);
		bu_free(dpa, "free dpa");
		return BRLCAD_ERROR;
	    }
	} else {
	    struct directory *bot_dp = db_lookup(wdbip, bu_vls_cstr(&bname), LOOKUP_QUIET);
	    struct rt_db_internal bot_internal;
	    RT_DB_INTERNAL_INIT(&bot_internal);
	    if (!wdp || !bot_dp ||
		    rt_db_get_internal(&bot_internal, bot_dp, wdbip, NULL) < 0) {
		bret = BRLCAD_ERROR;
	    } else if (db_delete(wdbip, wdp) != 0 ||
		    db_dirdelete(wdbip, wdp) != 0 ||
		    db_rename(wdbip, bot_dp, dpw[0]->d_namep) != 0) {
		rt_db_free_internal(&bot_internal);
		bret = BRLCAD_ERROR;
	    } else {
		/* db_rename updates only the in-memory directory entry.  Rewriting
		 * the object makes its new name survive closing the working database. */
		if (rt_db_put_internal(bot_dp, wdbip, &bot_internal) < 0)
		    bret = BRLCAD_ERROR;
	    }
	    if (bret != BRLCAD_OK) {
		if (s->verbosity >= 0)
		    bu_log("regions.cpp:%d Failed to replace implicit root %s.\n",
			    __LINE__, dpw[0]->d_namep);
		break;
	    }
	}

	int64_t progress_time = bu_gettime();
	if (progress_time >= next_finalization_progress ||
		i + 1 == eval_total) {
	    if (s->execution.writes_brep()) {
		facetize_log(s, 0,
			"FACETIZE: finalized %zu of %zu B-Rep region roots (%.1f seconds elapsed)\n",
			i + 1, eval_total,
			(progress_time - finalization_start) /
			FACETIZE_USEC_TO_SEC_DIVISOR);
	    } else {
		facetize_log(s, 0,
			"FACETIZE: finalized %zu of %zu region roots "
			"(%d perturb %s, %.1f seconds elapsed)\n",
			i + 1, eval_total, vcnt_p1_trigger,
			vcnt_p1_trigger == 1 ? "retry" : "retries",
			(progress_time - finalization_start) /
			FACETIZE_USEC_TO_SEC_DIVISOR);
	    }
	    next_finalization_progress = progress_time +
		BU_SEC2USEC(FACETIZE_REGION_PROGRESS_INTERVAL_SEC);
	}
    }
    if (wdbip) {
	db_update_nref(wdbip);
	db_close(wdbip);
    }

    if (bret != BRLCAD_OK) {
	cleanup_eval_error();
	return BRLCAD_ERROR;
    }
    bu_vls_free(&bname);
    bu_ptbl_free(&eval_roots);
    bu_ptbl_free(ir);
    bu_free(ir, "ir table");
    s->use_variant_plan = 1;

    /* Collect mesh validation results for the unified command summary. */
    if ((vcnt_total > 0 || vcnt_skip > 0) && s->execution.writes_bot() &&
	    !s->execution.uses_nmg_boolean() &&
	    s->region_summary && s->inspection_log) {
	double elapsed_s = (bu_gettime() - region_start) / FACETIZE_USEC_TO_SEC_DIVISOR;
	bu_vls_trunc(s->region_summary, 0);
	bu_vls_trunc(s->inspection_log, 0);
	s->inspection_regions = inspect_regions.size();
	bu_vls_printf(s->region_summary, "\n  Region validation:\n");
	bu_vls_printf(s->region_summary, "    %-43s %8zu\n", "Total roots evaluated", eval_total);
	bu_vls_printf(s->region_summary, "    %-43s %8.2f\n", "Runtime (sec)", elapsed_s);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Validation skipped (no perturbable leaves)", vcnt_skip);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Validation pass (P1)", vcnt_p1_pass);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Naturally empty BoTs (Boolean eval)", vcnt_naturally_empty);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Perturb retries triggered", vcnt_p1_trigger);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Perturb retries passed (P2)", vcnt_p2_pass);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Few-hit notes (pre-perturb)", vcnt_few_hit);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Few-hit notes (post-perturb)", vcnt_p2_topoflip);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "No-ray-hit BoTs replaced with empty BoTs", vcnt_zero_hit);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Persistent mismatches", vcnt_p2_warn);
	bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Validation unavailable", vcnt_unavail);
	bu_vls_printf(s->region_summary, "    %-43s %8zu\n", "Regions needing manual inspection", s->inspection_regions);
	if (vcnt_adjusted_instances > 0) {
	    bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Adjusted primitive instances", vcnt_adjusted_instances);
	    bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Subtractive adjusted instances", vcnt_sub_variants);
	    bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Variant fallbacks", vcnt_perturb_fallbacks);
	    bu_vls_printf(s->region_summary, "    %-43s %8d\n", "Variant tessellation failures", vcnt_tess_failures);
	}
	for (const auto &iname : inspect_regions)
	    bu_vls_printf(s->inspection_log, "      - %s\n", iname.c_str());
    }

    // Report on the primitive processing
    if (s->execution.writes_bot() &&
	    !s->execution.uses_nmg_boolean())
	facetize_collect_primitive_summary(s);

    // keep active regions into .g copy
    struct ged *wgedp = ged_open("db", bu_vls_cstr(s->wfile), 1);
    if (!wgedp) {
	if (s->verbosity >= 0) {
	    bu_log("regions.cpp:%d unable to retrieve working data - FAIL\n", __LINE__);
	}
	if (s->variant_plan) {
	    delete (FacetizeVariantPlan *)s->variant_plan;
	    s->variant_plan = NULL;
	}
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "free dpa");
	return BRLCAD_ERROR;
    }
    const char **av = (const char **)bu_calloc(argc+10, sizeof(const char *), "av");
    av[0] = "keep";
    av[1] = kfname;
    for (int i = 0; i < argc; i++) {
	av[i+2] = argv[i];
    }
    av[argc+2] = NULL;
    int keep_ret = ged_exec_keep(wgedp, argc+2, av);
    ged_close(wgedp);
    if (keep_ret != BRLCAD_OK) {
	facetize_failure(s, "unable to stage region hierarchy in '%s'", kfname);
	bu_free(av, "av");
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "free dpa");
	return BRLCAD_ERROR;
    }

    if (plan.execution.writes_in_place()) {
	av[0] = "dbconcat";
	av[1] = "-O";
	av[2] = kfname;
	av[3] = NULL;
	int concat_ret = ged_exec_dbconcat(s->gedp, 3, av);
	bu_free(av, "av");
	if (concat_ret != BRLCAD_OK) {
	    facetize_failure(s, "unable to commit staged region hierarchy from '%s'", kfname);
	    bu_ptbl_free(ar);
	    bu_free(ar, "ar table");
	    bu_free(dpa, "free dpa");
	    return BRLCAD_ERROR;
	}
	db_update_nref(dbip);
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "free dpa");
	s->cleanup_workspace = true;
	return BRLCAD_OK;
    }

    /* Capture current tops so the imported hierarchy can be assembled beneath
     * the requested output combination. */
    struct directory **tlist = NULL;
    size_t tcnt = db_ls(dbip, DB_LS_TOPS, NULL, &tlist);
    std::set<std::string> otops;
    for (size_t i = 0; i < tcnt; i++) {
	otops.insert(std::string(tlist[i]->d_namep));
    }
    bu_free(tlist, "tlist");
    tlist = NULL;

    /* The user may have specified a naming preference - if so, honor it */
    struct bu_vls prefix_str = BU_VLS_INIT_ZERO;
    struct bu_vls suffix_str = BU_VLS_INIT_ZERO;
    const char *affix = NULL;
    int use_prefix = 1;
    if (bu_vls_strlen(s->prefix)) {
	bu_vls_sprintf(&prefix_str, "%s", bu_vls_cstr(s->prefix));
    } else {
	bu_vls_sprintf(&prefix_str, "facetize_");
    }

    if (bu_vls_strlen(s->suffix)) {
	bu_vls_sprintf(&suffix_str, "%s", bu_vls_cstr(s->suffix));
	use_prefix = 0;
    }
    affix = (use_prefix) ? bu_vls_cstr(&prefix_str) : bu_vls_cstr(&suffix_str);

    // Import with an affix so the original hierarchy remains unchanged.
    av[0] = "dbconcat";
    av[1] = "-L";
    av[2] = (use_prefix) ? "-p" : "-s";
    av[3] = kfname;
    av[4] = affix;
    av[5] = NULL;
    int concat_ret = ged_exec_dbconcat(s->gedp, 5, av);
    bu_free(av, "av");

    bu_vls_free(&prefix_str);
    bu_vls_free(&suffix_str);
    if (concat_ret != BRLCAD_OK) {
	facetize_failure(s, "unable to import staged region hierarchy from '%s'", kfname);
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "free dpa");
	return BRLCAD_ERROR;
    }

    /* Done importing stuff - update nref. */
    db_update_nref(dbip);


    /* Capture the new tops list. */
    tcnt = db_ls(dbip, DB_LS_TOPS, NULL, &tlist);
    std::set<std::string> ntops;
    for (size_t i = 0; i < tcnt; i++) {
	ntops.insert(std::string(tlist[i]->d_namep));
    }
    bu_free(tlist, "tlist");


    /* Find the new top level objects from dbconcat */
    std::set<std::string> new_tobjs;
    std::set_difference(ntops.begin(), ntops.end(), otops.begin(), otops.end(), std::inserter(new_tobjs, new_tobjs.begin()));

    /* Check to see if oname ended up being created in the
     * dbconcat.  If it was, rename it. */
    struct directory *cdp  = db_lookup(dbip, oname, LOOKUP_QUIET);
    if (cdp != RT_DIR_NULL) {
	// Find a new name
	struct bu_vls nname = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&nname, "%s_0", oname);
	cdp  = db_lookup(dbip, bu_vls_cstr(&nname), LOOKUP_QUIET);
	if (cdp != RT_DIR_NULL) {
	    if (bu_vls_incr(&nname, NULL, NULL, &_db_uniq_test, (void *)dbip) < 0) {
		if (s->verbosity >= 0) {
		    bu_log("regions.cpp:%d unable to generate name - FAIL\n", __LINE__);
		}
		bu_vls_free(&nname);
		bu_ptbl_free(ar);
		bu_free(ar, "ar table");
		bu_free(dpa, "free dpa");
		return BRLCAD_ERROR;
	    }
	}
	const char *mav[4];
	mav[0] = "mvall";
	mav[1] = oname;
	mav[2] = bu_vls_cstr(&nname);
	mav[3] = NULL;
	if (ged_exec_mvall(s->gedp, 3, mav) != BRLCAD_OK) {
	    facetize_failure(s, "unable to rename conflicting output object '%s'", oname);
	    bu_vls_free(&nname);
	    bu_ptbl_free(ar);
	    bu_free(ar, "ar table");
	    bu_free(dpa, "free dpa");
	    return BRLCAD_ERROR;
	}
	new_tobjs.erase(std::string(oname));
	new_tobjs.insert(std::string(bu_vls_cstr(&nname)));
	bu_vls_free(&nname);
    }

    /* Make a new comb to hold the output */
    struct wmember wcomb;
    BU_LIST_INIT(&wcomb.l);
    struct rt_wdb *cwdbp = wdb_dbopen(dbip, RT_WDB_TYPE_DB_DEFAULT);
    std::set<std::string>::iterator s_it;
    for (s_it = new_tobjs.begin(); s_it != new_tobjs.end(); ++s_it) {
	(void)mk_addmember(s_it->c_str(), &(wcomb.l), NULL, DB_OP_UNION);
    }
    if (mk_lcomb(cwdbp, oname, &wcomb, 0, NULL, NULL, NULL, 0) < 0) {
	facetize_failure(s, "unable to create output combination '%s'", oname);
	bu_ptbl_free(ar);
	bu_free(ar, "ar table");
	bu_free(dpa, "free dpa");
	return BRLCAD_ERROR;
    }

    /* Done importing stuff - update nref. */
    db_update_nref(dbip);

    bu_ptbl_free(ar);
    bu_free(ar, "ar table");
    bu_free(dpa, "free dpa");
    s->cleanup_workspace = true;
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
