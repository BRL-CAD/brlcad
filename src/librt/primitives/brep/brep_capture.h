/*                    B R E P _ C A P T U R E . H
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
/** @file brep_capture.h
 *
 * Opt-in observation of production primitive calls. Keep the same instance
 * token in the renderer and the replay driver, even for names containing
 * spaces or line breaks. A soltab number is local to one preparation.
 */

#ifndef LIBRT_PRIMITIVES_BREP_CAPTURE_H
#define LIBRT_PRIMITIVES_BREP_CAPTURE_H

#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iterator>
#include <limits>
#include <list>
#include <locale>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>

inline std::string
brep_capture_instance(const soltab *solid)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::hex << std::setfill('0');
    for (auto *p = reinterpret_cast<const unsigned char *>(solid->st_name); *p; ++p)
	out << std::setw(2) << (unsigned int)*p;
    out << std::dec << std::setprecision(std::numeric_limits<double>::max_digits10);
    if (solid->st_matp)
	for (int i = 0; i < 16; ++i)
	    out << ',' << solid->st_matp[i];
    return out.str();
}


// Resolve indices while the final prepared pass is still alive.
// Optional coordinates distinguish a stream-wide stop from a point.
struct brep_capture_stop {
    rt_brep_event_stop source = {};
    int form = -1;
    int trim = -1;
    int edge = -1;
    int vertex = -1;
    int adjacent = -1;
    int certificate = -1;
    int hit_class = -1;
    int trim_status = -1;
    int direction = -1;
    std::optional<double> u, v, t, trim_distance, t_min, t_max;
    // The state machine sorts on lower bounds, which can put an exit
    // before its entry. Preserve both neighbors in that actual order.
    struct neighbor {
	int face = -1;
	int span = -1;
	int direction = -1;
	std::optional<double> t, t_min, t_max;
    } previous, next;

    template <typename Point>
    void point(const Point &p)
    {
	u = p.uv[0];
	v = p.uv[1];
	t = p.dist;
	t_min = p.t_min;
	t_max = p.t_max;
	direction = p.direction;
    }

    template <typename Root>
    void root(const Root &r)
    {
	point(r);
	adjacent = r.adjacent_face_index;
	hit_class = r.hit_class;
	trim_status = r.trim_status;
	trim_distance = r.trim_distance;
    }

    void read(const rt_brep_shot_trace &trace, const brep_specific &bs)
    {
	source = trace.event_stop;
	if ((size_t)source.face_index < bs.face_records.size())
	    form = bs.face_records[source.face_index].nurb_form_status;
	if ((size_t)source.box_index < trace.stored_surface_boxes) {
	    const auto &box = trace.surface_boxes[source.box_index];
	    t_min = box.t_min;
	    t_max = box.t_max;
	}
	const size_t index = (size_t)source.root_index;
	if (source.source_kind == RT_BREP_TRACE_EVENT_SOURCE_LOCAL_ROOT &&
		index < trace.stored_local_roots) {
	    const auto &r = trace.local_roots[index];
	    root(r);
	    trim = r.trim_index;
	    if (trim >= 0 && trim < bs.brep->m_T.Count())
		edge = bs.brep->m_T[trim].m_ei;
	} else if (source.source_kind == RT_BREP_TRACE_EVENT_SOURCE_FOLD_ROOT &&
		index < trace.stored_surface_fold_roots) {
	    root(trace.surface_fold_roots_data[index]);
	} else if (source.source_kind == RT_BREP_TRACE_EVENT_SOURCE_SINGULAR_POLE &&
		index < trace.stored_surface_singular_spans) {
	    point(trace.surface_singular_spans[index]);
	}
	if ((size_t)source.event_index < trace.stored_physical_events) {
	    const auto &e = trace.physical_events[source.event_index];
	    point(e);
	    certificate = e.certificate;
	    hit_class = e.hit_class;
	    trim_status = e.trim_status;
	    adjacent = e.adjacent_face_index;
	    if (e.edge_index >= 0)
		edge = e.edge_index;
	    vertex = e.vertex_index;
	    const auto neighbor_at = [&](int i) {
		const auto &p = trace.physical_events[i];
		return neighbor{p.face_index, p.span_index, p.direction, p.dist, p.t_min, p.t_max};
	    };
	    if (source.event_index > 0)
		previous = neighbor_at(source.event_index - 1);
	    if ((size_t)(source.event_index + 1) < trace.stored_physical_events)
		next = neighbor_at(source.event_index + 1);
	}
    }

    void write(std::ostream &out) const
    {
	out << ' ' << source.box_index << ' ' << source.root_index << ' ' << source.event_index
	    << ' ' << source.source_kind << ' ' << source.face_index << ' ' << source.span_index
	    << ' ' << form << ' ' << trim << ' ' << edge << ' ' << vertex << ' ' << adjacent
	    << ' ' << certificate << ' ' << hit_class << ' ' << trim_status << ' ' << direction;
	for (const auto *p : {&previous, &next})
	    out << ' ' << p->face << ' ' << p->span << ' ' << p->direction;
	for (const auto &value : {u, v, t, trim_distance, t_min, t_max,
		previous.t, previous.t_min, previous.t_max, next.t, next.t_min, next.t_max}) {
	    out << ' ';
	    if (value && std::isfinite(*value))
		out << *value;
	    else
		out << '-';
	}
    }
};


// Never pass a test trace or route-test request to a production shot.
// Either would change which work is performed.
struct brep_capture_decision {
    const char *published = "fast";
    int fallback = -1; // No general prepared attempt
    int detail = RT_BREP_PREPARED_UNCERTIFIED_NONE;
    int stream_stage = 0;
    brep_capture_stop stop;
    size_t boxes = 0;
    size_t overflow = 0;
    size_t workspace = 0;
    size_t roots = 0;
    size_t events = 0;
    int routed = 0;
    unsigned int risks = 0;
    int refined = 0;
    int complete = 0;

    void prepared(int reason, int uncertified)
    {
	fallback = reason;
	if (reason == RT_BREP_PREPARED_FALLBACK_UNCERTIFIED)
	    detail = uncertified;
    }
};


class brep_capture {
    using group = std::tuple<std::string, int, int, bool, std::string>;
    struct population {
	uint64_t count = 0;
	uint64_t nanoseconds = 0;
	std::map<std::pair<uint64_t, size_t>, std::string> samples;
    };
    struct worker {
	explicit worker(size_t index) : id(index), random(index) {}
	size_t id;
	std::mt19937_64 random;
	uint64_t serial = 0;
	std::map<group, population> groups;
    };

    const size_t limit;
    std::mutex registration;
    std::list<worker> workers;

    worker &register_worker()
    {
	std::lock_guard<std::mutex> lock(registration);
	workers.emplace_back(workers.size());
	return workers.back();
    }

    explicit brep_capture(size_t k) : limit(k) {}

public:
    static size_t sample_limit()
    {
	const char *value = getenv("LIBRT_BREP_CAPTURE");
	if (!value || !*value || BU_STR_EQUAL(value, "0"))
	    return 0;
	// Bound retained records per outcome per worker even on large renders.
	constexpr long max_samples = 4096;
	char *end = nullptr;
	const long k = strtol(value, &end, 10);
	if (*end || k < 1 || k > max_samples) {
	    bu_log("LIBRT_BREP_CAPTURE requires 1..%ld samples per outcome\n", max_samples);
	    return 0;
	}
	return (size_t)k;
    }

    static brep_capture *enabled()
    {
	static auto *capture = []() -> brep_capture * {
	    const size_t k = sample_limit();
	    if (!k)
		return nullptr;
	    static brep_capture data(k);
	    return &data;
	}();
	return capture;
    }

    void observe(const soltab *solid, const xray *ray, const application *ap,
	const bu_list *head, const bu_list *first, const bu_list *last, int result,
	const brep_capture_decision &d, uint64_t elapsed)
    {
	static thread_local worker &w = register_worker();
	const uint64_t id = w.serial++;
	const auto *reason = d.stop.source.reason;
	auto &g = w.groups[{d.published, d.fallback, d.detail, result > 0, reason ? reason : "-"}];
	++g.count;
	g.nanoseconds += elapsed;

	// The global lowest K priorities must occur among the worker-local
	// lowest K. The same union also contains a uniform control sample.
	auto priority = std::make_pair(w.random(), w.id);
	if (g.samples.size() == limit && priority >= g.samples.rbegin()->first)
	    return;
	while (g.samples.count(priority))
	    priority.first = w.random();

	std::ostringstream out;
	out.imbue(std::locale::classic());
	out << std::setprecision(std::numeric_limits<double>::max_digits10)
	    << w.id << ' ' << id << ' ' << elapsed << ' ' << ap->a_x << ' ' << ap->a_y
	    << ' ' << ap->a_level << ' ' << solid->st_rtip->rti_tol.dist << ' '
	    << static_cast<const brep_specific *>(solid->st_specific)->surface_tree_depth_limit
	    << ' ' << brep_capture_instance(solid);
	for (int i = 0; i < 3; ++i)
	    out << ' ' << ray->r_pt[i];
	for (int i = 0; i < 3; ++i)
	    out << ' ' << ray->r_dir[i];
	out << ' ' << d.routed << ' ' << d.risks << ' ' << d.refined << ' ' << d.complete
	    << ' ' << d.boxes << ' ' << d.overflow << ' ' << d.workspace << ' ' << d.roots
	    << ' ' << d.events << ' ' << d.stream_stage << ' ' << result;
	if (reason)
	    d.stop.write(out);
	// Native shots append, shared instances prepend their transformed
	// list. Read only newly emitted segments without relinking anything.
	const bool prepend = head->forw != first;
	const auto *stop = prepend ? first : head;
	for (auto *p = prepend ? head->forw : last->forw; p != stop; p = p->forw) {
	    const auto *s = reinterpret_cast<const seg *>(p);
	    out << ' ' << s->seg_in.hit_dist << ' ' << s->seg_out.hit_dist;
	}
	g.samples.emplace(priority, out.str());
	if (g.samples.size() > limit)
	    g.samples.erase(std::prev(g.samples.end()));
    }

    ~brep_capture()
    {
	// As with the render profiler, workers have stopped by process exit.
	// Only owned values survive scene teardown.
	std::map<group, population> totals;
	for (auto &w : workers) {
	    for (auto &entry : w.groups) {
		auto &sum = totals[entry.first];
		sum.count += entry.second.count;
		sum.nanoseconds += entry.second.nanoseconds;
		sum.samples.merge(entry.second.samples);
		while (sum.samples.size() > limit)
		    sum.samples.erase(std::prev(sum.samples.end()));
	    }
	}
	for (const auto &entry : totals) {
	    const auto &[path, reason, detail, hit, stop] = entry.first;
	    const auto &g = entry.second;
	    bu_log("BREP_CAPTURE_V2 group %s %d %d %d %s %llu %llu %zu\n",
		path.c_str(), reason, detail, (int)hit, stop.c_str(), (unsigned long long)g.count,
		(unsigned long long)g.nanoseconds, g.samples.size());
	    for (const auto &sample : g.samples)
		bu_log("BREP_CAPTURE_V2 ray %llu %s\n", (unsigned long long)sample.first.first,
		    sample.second.c_str());
	}
	bu_log("BREP_CAPTURE_V2 end %zu\n", totals.size());
    }
};

#endif
