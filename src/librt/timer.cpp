/*                        T I M E R . C P P
 * BRL-CAD
 *
 * Copyright (c) 1985-2026 United States Government as represented by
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
#include "bio.h"
#include <ctime>
#include <chrono>
#include <sstream>
#include <iomanip>
#include "bu/log.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "rt/timer.h"

#ifdef BRLCAD_ENABLE_RT_DIAGNOSTICS
#include <algorithm>
#include <unordered_map>
#include <vector>
#include "bu/parallel.h"
#include "json.hpp"
#include "librt_private.h"
#endif

#ifdef HAVE_GETPROCESSTIMES
static double  time_cpu;	/* Time at which timing started */
#else
static std::clock_t time_cpu;	/* Time at which timing started */
#endif
static std::chrono::steady_clock::time_point time_wall;

void
rt_prep_timer(void)
{
#ifdef HAVE_GETPROCESSTIMES
    FILETIME a,b,c,d;
    time_cpu = 0.0;
    if (!GetProcessTimes(GetCurrentProcess(),&a,&b,&c,&d)) {
	bu_log("Warning - could not initialize RT timer!\n");
	return;
    }
    /* https://stackoverflow.com/a/17440673 */
    time_cpu = (double)(d.dwLowDateTime | ((unsigned long long)d.dwHighDateTime << 32)) * 0.0000001;
#else
    time_cpu = std::clock();
#endif
    time_wall = std::chrono::steady_clock::now();
}

double
rt_get_timer(struct bu_vls *vp, double *elapsed)
{

    double user_cpu_secs;
    double elapsed_secs;

#ifdef HAVE_GETPROCESSTIMES
    FILETIME a,b,c,d;
    double time1 = DBL_MAX;
    if (!GetProcessTimes(GetCurrentProcess(),&a,&b,&c,&d)) {
	bu_log("Warning - could not initialize RT timer!\n");
	return DBL_MAX;
    }
    /* https://stackoverflow.com/a/17440673 */
    time1 = (double)(d.dwLowDateTime | ((unsigned long long)d.dwHighDateTime << 32)) * 0.0000001;
    user_cpu_secs = time1 - time_cpu;
#else
    std::clock_t time1 = std::clock();
    user_cpu_secs = (double)(time1 - time_cpu)/CLOCKS_PER_SEC;
#endif

    std::chrono::steady_clock::time_point wall_now = std::chrono::steady_clock::now();
    elapsed_secs = std::chrono::duration_cast<std::chrono::microseconds>(wall_now - time_wall).count();
    elapsed_secs = elapsed_secs / 1e6;

    if (elapsed)  *elapsed = elapsed_secs;

    if (vp) {
	std::stringstream ss;
	ss << std::fixed << std::setprecision(5) << elapsed_secs;
	std::string sstr = ss.str();
	bu_vls_printf(vp, "cpu = %g sec, elapsed = %s sec\n", user_cpu_secs, sstr.c_str());
    }

    return user_cpu_secs;
}

double
rt_read_timer(char *str, int len)
{
    struct bu_vls vls = BU_VLS_INIT_ZERO;
    double cpu;

    if (!str || len <= 0)
	return rt_get_timer((struct bu_vls *)0, (double *)0);

    cpu = rt_get_timer(&vls, (double *)0);
    bu_strlcpy(str, bu_vls_addr(&vls), (size_t)len);
    bu_vls_free(&vls);

    return cpu;
}


#ifdef BRLCAD_ENABLE_RT_DIAGNOSTICS

struct rt_diag_stats {
    uint64_t calls;
    uint64_t sampled_calls;
    uint64_t sampled_ns;
};

struct rt_diag_slow_ray {
    uint64_t measured_ns = 0;
    int pixel_x = 0;
    int pixel_y = 0;
    int level = 0;
    point_t origin = {};
    vect_t direction = {};
};

struct rt_diag_region_stats {
    rt_diag_stats evaluation = {};
    rt_diag_eval_work evaluated = {};
    uint64_t rejected = 0;
};

namespace {

constexpr uint64_t sample_period = 64;
constexpr size_t slow_ray_limit = 8;
const char *const phase_names[RT_DIAG_PHASE_COUNT] = {
    "spatial_traversal", "primitive_shot", "interval_weave", "boolean_finalize",
    "first_hit_eligibility", "boolean_evaluate"
};

using region_stats = std::unordered_map<const struct region *, rt_diag_region_stats>;
using weave_stats = std::unordered_map<const struct soltab *, rt_diag_weave_work>;

void
combine(rt_diag_stats &total, const rt_diag_stats &stats)
{
    total.calls += stats.calls;
    total.sampled_calls += stats.sampled_calls;
    total.sampled_ns += stats.sampled_ns;
}

void
combine(rt_diag_eval_work &total, const rt_diag_eval_work &work)
{
    total.nodes += work.nodes;
    total.leaves += work.leaves;
    total.filter_rejects += work.filter_rejects;
    total.segment_tests += work.segment_tests;
    total.leaf_hits += work.leaf_hits;
}

void
write_stats(struct bu_vls *output, const rt_diag_stats &stats)
{
    bu_vls_printf(output, "{\"calls\":%ju,\"sampled_calls\":%ju,\"sampled_ns\":%ju}",
	(uintmax_t)stats.calls, (uintmax_t)stats.sampled_calls, (uintmax_t)stats.sampled_ns);
}

void
write_name(struct bu_vls *output, const char *name)
{
    const auto escaped = nlohmann::json(name).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    bu_vls_strcat(output, escaped.c_str());
}

void
write_regions(struct bu_vls *output, const region_stats &regions)
{
    std::vector<std::pair<const struct region *, rt_diag_region_stats>> ranked(regions.begin(), regions.end());
    std::sort(ranked.begin(), ranked.end(), [](const auto &left, const auto &right) {
	if (left.second.evaluation.sampled_ns != right.second.evaluation.sampled_ns)
	    return left.second.evaluation.sampled_ns > right.second.evaluation.sampled_ns;
	return left.first->reg_bit < right.first->reg_bit;
    });

    const char *separator = "";
    for (const auto &entry : ranked) {
	bu_vls_printf(output, "%s{\"path\":", separator);
	write_name(output, entry.first->reg_name);
	bu_vls_printf(output, ",\"bit\":%d,\"rejected\":%ju,\"evaluation\":",
		entry.first->reg_bit, (uintmax_t)entry.second.rejected);
	write_stats(output, entry.second.evaluation);
	const auto &work = entry.second.evaluated;
	bu_vls_printf(output, ",\"sampled_work\":{\"nodes\":%ju,\"leaves\":%ju,"
		"\"filter_rejects\":%ju,\"segment_tests\":%ju,\"leaf_hits\":%ju}}",
		(uintmax_t)work.nodes, (uintmax_t)work.leaves, (uintmax_t)work.filter_rejects,
		(uintmax_t)work.segment_tests, (uintmax_t)work.leaf_hits);
	separator = ",";
    }
}

long
weave_solid_bit(const struct soltab *stp)
{
    return stp ? stp->st_bit : RT_DIAG_NO_PRIMITIVE;
}

void
write_weave_solids(struct bu_vls *output, const weave_stats &solids)
{
    std::vector<std::pair<const struct soltab *, rt_diag_weave_work>> ranked(solids.begin(), solids.end());
    std::sort(ranked.begin(), ranked.end(), [](const auto &left, const auto &right) {
	if (left.second.partition_visits != right.second.partition_visits)
	    return left.second.partition_visits > right.second.partition_visits;
	return weave_solid_bit(left.first) < weave_solid_bit(right.first);
    });

    const char *separator = "";
    for (const auto &entry : ranked) {
	const auto *stp = entry.first;
	const auto &work = entry.second;
	bu_vls_printf(output, "%s{\"solid_bit\":%ld,\"path\":", separator, weave_solid_bit(stp));
	if (stp && stp->st_path.magic == DB_FULL_PATH_MAGIC) {
	    char *path = db_path_to_string(&stp->st_path);
	    write_name(output, path);
	    bu_free(path, "diagnostic solid path");
	} else if (stp) {
	    write_name(output, stp->st_name);
	} else {
	    bu_vls_strcat(output, "null");
	}
	bu_vls_printf(output, ",\"sampled_segments\":%ju,\"sampled_partition_visits\":%ju,"
		"\"sampled_partition_splits\":%ju,\"regions\":[", (uintmax_t)work.segments,
		(uintmax_t)work.partition_visits, (uintmax_t)work.partition_splits);
	if (stp) {
	    for (size_t index = 0; index < BU_PTBL_LEN(&stp->st_regions); ++index) {
		const auto *regp = reinterpret_cast<const struct region *>(BU_PTBL_GET(&stp->st_regions, index));
		if (index)
		    bu_vls_strcat(output, ",");
		write_name(output, regp->reg_name);
	    }
	}
	bu_vls_strcat(output, "]}");
	separator = ",";
    }
}

}

struct rt_diag_worker {
    rt_diag_ray *current = nullptr;
    uint64_t rays = 0;
    uint64_t sampled_rays = 0;
    uint64_t deferred = 0;
    uint64_t empty_weaves = 0;
    rt_diag_stats phases[RT_DIAG_PHASE_COUNT] = {};
    rt_diag_stats primitives[ID_MAX_SOLID + 1] = {};
    rt_diag_slow_ray slowest;
    region_stats regions;
    weave_stats weave_solids;
};

struct rt_diag_session {
    rt_diag_worker workers[MAX_PSW];
};

namespace {

rt_diag_worker *
find_worker(const struct application *ap)
{
    auto *session = ap->a_rt_i->i->diagnostics;
    if (!session || !ap->a_resource)
	return nullptr;
    const size_t worker_id = ap->a_resource->re_cpu;
    return worker_id < MAX_PSW ? &session->workers[worker_id] : nullptr;
}

}

void
rt_diagnose_start(struct rt_i *rtip)
{
    _rt_diag_destroy(rtip->i->diagnostics);
    rtip->i->diagnostics = new rt_diag_session;
}

void
_rt_diag_destroy(struct rt_diag_session *session)
{
    delete session;
}

void
_rt_diag_ray_begin(rt_diag_ray *ray, const struct application *ap)
{
    auto *worker = find_worker(ap);
    ray->worker = worker;
    if (!worker)
	return;
    ray->application = ap;
    ray->parent = worker->current;
    worker->current = ray;
    const uint64_t sequence = worker->rays++;
    ray->sampled = sequence % sample_period == (sequence / sample_period) % sample_period;
    ray->measured_ns = 0;
    if (ray->sampled) {
	++worker->sampled_rays;
	VMOVE(ray->origin, ap->a_ray.r_pt);
	VMOVE(ray->direction, ap->a_ray.r_dir);
    }
}

void
_rt_diag_ray_end(rt_diag_ray *ray, const struct application *ap)
{
    auto *worker = ray->worker;
    if (!worker)
	return;
    if (ray->sampled && ray->measured_ns > worker->slowest.measured_ns) {
	auto &slot = worker->slowest;
	slot.measured_ns = ray->measured_ns;
	slot.pixel_x = ap->a_x;
	slot.pixel_y = ap->a_y;
	slot.level = ap->a_level;
	VMOVE(slot.origin, ray->origin);
	VMOVE(slot.direction, ray->direction);
    }
    worker->current = ray->parent;
}

rt_diag_ray *
_rt_diag_current(const struct application *ap)
{
    const auto *worker = find_worker(ap);
    auto *current = worker ? worker->current : nullptr;
    return (current && current->application == ap) ? current : nullptr;
}

int64_t
_rt_diag_clock(void)
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

static rt_diag_stats
record_phase(rt_diag_ray *ray, rt_diag_phase phase, int64_t start)
{
    rt_diag_stats delta = {1, 0, 0};
    if (ray->sampled) {
	delta.sampled_calls = 1;
	delta.sampled_ns = _rt_diag_clock() - start;
	if (phase != RT_DIAG_READY && phase != RT_DIAG_EVAL)
	    ray->measured_ns += delta.sampled_ns;
    }
    combine(ray->worker->phases[phase], delta);
    return delta;
}

void
_rt_diag_record(rt_diag_ray *ray, rt_diag_phase phase, int64_t start, int primitive_id)
{
    const auto delta = record_phase(ray, phase, start);
    if (primitive_id > RT_DIAG_NO_PRIMITIVE && primitive_id <= ID_MAX_SOLID)
	combine(ray->worker->primitives[primitive_id], delta);
}

void
_rt_diag_eval(rt_diag_ray *ray, int64_t start, const struct region *regp,
	int rejected, const struct rt_diag_eval_work *work)
{
    const auto delta = record_phase(ray, RT_DIAG_EVAL, start);
    auto &stats = ray->worker->regions[regp];
    combine(stats.evaluation, delta);
    if (work)
	combine(stats.evaluated, *work);
    stats.rejected += rejected;
}

void
_rt_diag_weave(rt_diag_ray *ray, int64_t start, int empty)
{
    record_phase(ray, RT_DIAG_WEAVE, start);
    ray->worker->empty_weaves += empty;
}

rt_diag_weave_work *
_rt_diag_weave_segment(rt_diag_ray *ray, const struct soltab *stp)
{
    auto &work = ray->worker->weave_solids[stp];
    ++work.segments;
    return &work;
}

void
_rt_diag_deferred(rt_diag_ray *ray)
{
    ++ray->worker->deferred;
}

void
rt_diagnose_report(struct rt_i *rtip, struct bu_vls *output, int frame, size_t width, size_t height)
{
    auto *session = rtip->i->diagnostics;
    if (!session)
	return;
    rtip->i->diagnostics = nullptr;

    uint64_t rays = 0, sampled_rays = 0, deferred = 0, empty_weaves = 0;
    rt_diag_stats phases[RT_DIAG_PHASE_COUNT] = {};
    rt_diag_stats primitives[ID_MAX_SOLID + 1] = {};
    std::vector<rt_diag_slow_ray> slowest;
    region_stats regions;
    weave_stats weave_solids;
    for (const auto &worker : session->workers) {
	if (!worker.rays)
	    continue;
	rays += worker.rays;
	sampled_rays += worker.sampled_rays;
	deferred += worker.deferred;
	empty_weaves += worker.empty_weaves;
	for (size_t phase = 0; phase < RT_DIAG_PHASE_COUNT; ++phase)
	    combine(phases[phase], worker.phases[phase]);
	for (size_t type = 0; type <= ID_MAX_SOLID; ++type)
	    combine(primitives[type], worker.primitives[type]);
	for (const auto &entry : worker.regions) {
	    auto &total = regions[entry.first];
	    combine(total.evaluation, entry.second.evaluation);
	    combine(total.evaluated, entry.second.evaluated);
	    total.rejected += entry.second.rejected;
	}
	for (const auto &entry : worker.weave_solids) {
	    auto &total = weave_solids[entry.first];
	    total.segments += entry.second.segments;
	    total.partition_visits += entry.second.partition_visits;
	    total.partition_splits += entry.second.partition_splits;
	}
	if (worker.slowest.measured_ns)
	    slowest.push_back(worker.slowest);
    }
    _rt_diag_destroy(session);

    bu_vls_printf(output, "{\"version\":1,\"frame\":%d,\"width\":%zu,\"height\":%zu,"
	"\"rays\":%ju,\"sampled_rays\":%ju,\"first_hit_deferred\":%ju,\"phases\":{",
	frame, width, height, (uintmax_t)rays, (uintmax_t)sampled_rays, (uintmax_t)deferred);
    for (size_t phase = 0; phase < RT_DIAG_PHASE_COUNT; ++phase) {
	bu_vls_printf(output, "%s\"%s\":", phase ? "," : "", phase_names[phase]);
	write_stats(output, phases[phase]);
    }
    bu_vls_strcat(output, "},\"primitive_types\":{");
    const char *separator = "";
    for (size_t type = 0; type <= ID_MAX_SOLID; ++type) {
	if (!primitives[type].calls)
	    continue;
	bu_vls_printf(output, "%s\"%s\":", separator, OBJ[type].ft_label);
	write_stats(output, primitives[type]);
	separator = ",";
    }
    bu_vls_strcat(output, "},\"regions\":[");
    write_regions(output, regions);
    bu_vls_printf(output, "],\"weave\":{\"empty_calls\":%ju,\"solids\":[", (uintmax_t)empty_weaves);
    write_weave_solids(output, weave_solids);
    bu_vls_strcat(output, "]},\"slow_rays\":[");
    std::stable_sort(slowest.begin(), slowest.end(), [](const auto &left, const auto &right) {
	return left.measured_ns > right.measured_ns;
    });
    for (size_t index = 0; index < std::min(slow_ray_limit, slowest.size()); ++index) {
	const auto &ray = slowest[index];
	bu_vls_printf(output, "%s{\"pixel\":[%d,%d],\"level\":%d,\"origin\":[%.17g,%.17g,%.17g],"
	    "\"direction\":[%.17g,%.17g,%.17g],\"measured_ns\":%ju}", index ? "," : "",
	    ray.pixel_x, ray.pixel_y, ray.level, V3ARGS(ray.origin), V3ARGS(ray.direction),
	    (uintmax_t)ray.measured_ns);
    }
    bu_vls_strcat(output, "]}\n");
}
#endif


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
