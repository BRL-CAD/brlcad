/*                       T R I M E S H . C
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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
#include "string.h" /* for memcpy */

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <set>
#include <map>
#include <queue>
#include <thread>
#include <system_error>
#include <vector>

#include "bu/bitv.h"
#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/parallel.h"
#include "bg/trimesh.h"
#include "bg/plane.h"

#define TRIMESH_EDGE_EQUAL(e1, e2) ((e1).va == (e2).va && (e1).vb == (e2).vb)

static inline void
_trimesh_set_edge(struct bg_trimesh_halfedge *edge, int va, int vb)
{
    if (va < vb) {
	edge->va = va;
	edge->vb = vb;
	edge->flipped = 0;
    } else {
	edge->va = vb;
	edge->vb = va;
	edge->flipped = 1;
    }
}

static bool
_trimesh_halfedge_less(const struct bg_trimesh_halfedge &left,
		       const struct bg_trimesh_halfedge &right)
{
    return left.va < right.va ||
	(left.va == right.va && left.vb < right.vb);
}

/* Share one bounded pool of extra sorting threads across concurrent callers.
 * Keep at least half the CPUs available for work outside the current sort. */
static constexpr size_t trimesh_sort_max_extra_threads = 7;

static std::atomic<size_t> &
_trimesh_sort_extra_tokens(void)
{
    static std::atomic<size_t> tokens([]() {
	size_t cpus = bu_avail_cpus();
	const size_t outerWorkers = std::max(static_cast<size_t>(1), cpus / 2);
	return cpus > outerWorkers ?
	    std::min(trimesh_sort_max_extra_threads, cpus - outerWorkers) : 0;
    }());
    return tokens;
}

class TrimeshSortTokens
{
public:
    explicit TrimeshSortTokens(size_t maximum)
    {
	std::atomic<size_t> &tokens = _trimesh_sort_extra_tokens();
	while (count < maximum) {
	    size_t available = tokens.load(std::memory_order_relaxed);
	    if (!available)
		break;
	    if (tokens.compare_exchange_weak(available, available - 1,
		    std::memory_order_acquire, std::memory_order_relaxed))
		count++;
	}
    }

    ~TrimeshSortTokens()
    {
	if (count)
	    _trimesh_sort_extra_tokens().fetch_add(
		count, std::memory_order_release);
    }

    size_t count = 0;
};

static void
_trimesh_sort_edge_list(struct bg_trimesh_halfedge *edge_list,
			size_t num_edges, int maximum_vertex,
			bool nonnegative)
{
    const size_t parallelThreshold = 1024 * 1024;
    if (!edge_list || num_edges < 2)
	return;

    if (!nonnegative || maximum_vertex <= 0 ||
	num_edges < parallelThreshold) {
	std::sort(edge_list, edge_list + num_edges, _trimesh_halfedge_less);
	return;
    }

    /* An in-place American-flag pass on the most significant active byte of
     * va divides the 12-byte records into at most 256 globally ordered
     * ranges.  Each range can then be sorted independently.  Unlike a full
     * parallel merge/radix sort, this needs only a few KiB of metadata; Lucy's
     * 84 million half-edges already occupy about one GiB, so another
     * edge-sized work buffer would be an unacceptable cold-start penalty. */
    unsigned int significantBits = 0;
    for (unsigned int value = static_cast<unsigned int>(maximum_vertex);
	 value; value >>= 1)
	significantBits++;
    const unsigned int shift =
	significantBits > 8 ? significantBits - 8 : 0;
    const auto bucketOf = [shift](
	const struct bg_trimesh_halfedge &edge) -> unsigned int {
	return static_cast<unsigned int>(edge.va) >> shift;
    };

    std::array<size_t, 256> counts = {};
    for (size_t i = 0; i < num_edges; ++i)
	counts[bucketOf(edge_list[i])]++;

    std::array<size_t, 256> begin = {};
    std::array<size_t, 256> end = {};
    std::array<size_t, 256> next = {};
    size_t offset = 0;
    for (size_t bucket = 0; bucket < counts.size(); ++bucket) {
	begin[bucket] = offset;
	next[bucket] = offset;
	offset += counts[bucket];
	end[bucket] = offset;
    }

    for (size_t bucket = 0; bucket < counts.size(); ++bucket) {
	while (next[bucket] < end[bucket]) {
	    const unsigned int target =
		bucketOf(edge_list[next[bucket]]);
	    if (target == bucket) {
		next[bucket]++;
		continue;
	    }
	    std::swap(edge_list[next[bucket]], edge_list[next[target]]);
	    next[target]++;
	}
    }

    struct SortRange {
	size_t begin;
	size_t end;
    };
    std::vector<SortRange> ranges;
    ranges.reserve(counts.size());
    for (size_t bucket = 0; bucket < counts.size(); ++bucket) {
	if (counts[bucket] > 1)
	    ranges.push_back({begin[bucket], end[bucket]});
    }
    std::sort(ranges.begin(), ranges.end(),
	[](const SortRange &left, const SortRange &right) {
	    return left.end - left.begin > right.end - right.begin;
	});

    TrimeshSortTokens tokens(trimesh_sort_max_extra_threads);
    const size_t threadCount = 1 + tokens.count;
    std::atomic<size_t> cursor(0);
    const auto worker = [&]() {
	for (size_t job = cursor.fetch_add(1, std::memory_order_relaxed);
	     job < ranges.size();
	     job = cursor.fetch_add(1, std::memory_order_relaxed)) {
	    const SortRange &range = ranges[job];
	    std::sort(edge_list + range.begin, edge_list + range.end,
		_trimesh_halfedge_less);
	}
    };
    std::vector<std::thread> workers;
    workers.reserve(threadCount - 1);
    try {
	for (size_t thread = 1; thread < threadCount; ++thread)
	    workers.emplace_back(worker);
    } catch (const std::system_error &) {
	/* Available workers and this caller can finish every remaining range. */
    }
    worker();
    for (std::thread &thread : workers)
	thread.join();
}

struct bg_trimesh_halfedge *
bg_trimesh_generate_edge_list(int fcnt, int *f)
{
    int num_edges;
    struct bg_trimesh_halfedge *edge_list;
    int face_index;
    int maximum_vertex = -1;
    bool nonnegative = true;

    if (fcnt < 1 || fcnt > INT_MAX / 3 || !f) return NULL;

    num_edges = 3 * fcnt;
    edge_list = (struct bg_trimesh_halfedge *)bu_calloc(num_edges, sizeof(struct bg_trimesh_halfedge), "edge_list");

    for (face_index = 0; face_index < fcnt; ++face_index) {
	const int * const face = &f[face_index * 3];

	_trimesh_set_edge(&edge_list[face_index * 3 + 0], face[0], face[1]);
	_trimesh_set_edge(&edge_list[face_index * 3 + 1], face[1], face[2]);
	_trimesh_set_edge(&edge_list[face_index * 3 + 2], face[2], face[0]);
	for (int corner = 0; corner < 3; ++corner) {
	    if (face[corner] < 0)
		nonnegative = false;
	    else if (face[corner] > maximum_vertex)
		maximum_vertex = face[corner];
	}
    }

    _trimesh_sort_edge_list(edge_list, static_cast<size_t>(num_edges),
	maximum_vertex, nonnegative);

    return edge_list;
}

int
bg_trimesh_face_exit(int UNUSED(face_idx), void *UNUSED(data))
{
    return 0;
}

int
bg_trimesh_face_continue(int UNUSED(face_idx), void *UNUSED(data))
{
    return 1;
}

int
bg_trimesh_face_gather(int face_idx, void *data)
{
    if (data && face_idx >= 0) {
	struct bg_trimesh_faces *faces = (struct bg_trimesh_faces *)data;
	faces->faces[faces->count++] = face_idx;
    }
    return 1;
}

int
bg_trimesh_edge_exit(struct bg_trimesh_halfedge *UNUSED(edge), void *UNUSED(data))
{
    return 0;
}

int
bg_trimesh_edge_continue(struct bg_trimesh_halfedge *UNUSED(edge), void *UNUSED(data))
{
    return 1;
}

int
bg_trimesh_edge_gather(struct bg_trimesh_halfedge *edge, void *data)
{
    struct bg_trimesh_edges *bad_edges = (struct bg_trimesh_edges *)data;

    if (bad_edges) {
	bad_edges->edges[bad_edges->count * 2] = edge->va;
	bad_edges->edges[bad_edges->count * 2 + 1] = edge->vb;
	++(bad_edges->count);
    }

    return 1;
}

static bool
face_in_range(const int *face, size_t vertex_count)
{
    for (int i = 0; i < 3; ++i) {
	if (face[i] < 0 || (size_t)face[i] >= vertex_count)
	    return false;
    }
    return true;
}

int
bg_trimesh_invalid_indices(int vcnt, int fcnt, const int *faces,
	bg_face_error_func_t report, void *data)
{
    if (vcnt < 0 || fcnt < 0 || fcnt > INT_MAX / 3 || (fcnt && !faces))
	return -1;

    int count = 0;
    for (int i = 0; i < fcnt; ++i) {
	if (!face_in_range(faces + 3*i, (size_t)vcnt)) {
	    ++count;
	    if (report && !report(i, data))
		break;
	}
    }
    return count;
}

int
bg_trimesh_degenerate_faces(int num_faces, int *fpoints, bg_face_error_func_t degenerate_func, void *data)
{
    int face_index;
    int ecount = 0;

    if (num_faces < 1 || !fpoints) return ecount;

    for (face_index = 0; face_index < num_faces; ++face_index) {
	const int * const face = &fpoints[(size_t)face_index * 3];

	/* degenerate face */
	if (face[0] == face[1] || face[1] == face[2] || face[2] == face[0]) {
	    ++ecount;
	    if (degenerate_func && !degenerate_func(face_index, data)) {
		return ecount;
	    }
	}
    }
    return ecount;
}

/**
 * @param[out] edge_skip Number of edges after current caller should skip (initialized to 0).
 */
typedef int (*bg_edge_filter_func_t)(int *edge_skip, int num_edges, struct bg_trimesh_halfedge *edge_list, int cur_idx);

static int
edge_filter_all(int *UNUSED(edge_skip), int UNUSED(num_edges), struct bg_trimesh_halfedge *UNUSED(edge_list), int UNUSED(cur_idx))
{
    return 1;
}

static int
edge_copies(int num_edges, struct bg_trimesh_halfedge *edge_list, int cur_idx)
{
    int nxt_idx = cur_idx + 1;
    while (nxt_idx < num_edges && TRIMESH_EDGE_EQUAL(edge_list[cur_idx], edge_list[nxt_idx])) {
	++nxt_idx;
    }
    return nxt_idx - cur_idx;
}

static int
edge_unmatched(int *edge_skip, int num_edges, struct bg_trimesh_halfedge *edge_list, int cur_idx)
{
    const int copies = edge_copies(num_edges, edge_list, cur_idx);
    *edge_skip = copies - 1;
    return copies == 1;
}

static int
edge_overmatched(int *edge_skip, int num_edges, struct bg_trimesh_halfedge *edge_list, int cur_idx)
{
    int copies = edge_copies(num_edges, edge_list, cur_idx);
    *edge_skip = copies - 1;

    return copies > 2;
}

static int
edge_misoriented(int *edge_skip, int num_edges, struct bg_trimesh_halfedge *edge_list, int cur_idx)
{
    int copies = edge_copies(num_edges, edge_list, cur_idx);
    *edge_skip = copies - 1;

    return copies == 2 && edge_list[cur_idx].flipped == edge_list[cur_idx + 1].flipped;
}

static int
trimesh_count_error_edges(
    int num_edges,
    struct bg_trimesh_halfedge *edge_list,
    bg_edge_filter_func_t filter_func,
    bg_edge_error_funct_t error_edge_func,
    void *data)
{
    int i, skip;
    int matching_edges = 0;

    if (num_edges < 1 || !edge_list) return 0;

    if (!filter_func) {
	filter_func = edge_filter_all;
    }

    for (i = 0; i < num_edges; i += 1 + skip) {
	skip = 0;
	if (filter_func(&skip, num_edges, edge_list, i)) {
	    ++matching_edges;
	    if (error_edge_func && !error_edge_func(&edge_list[i], data)) {
		return matching_edges;
	    }
	}
    }
    return matching_edges;
}

int
bg_trimesh_unmatched_edges(int num_edges, struct bg_trimesh_halfedge *edge_list, bg_edge_error_funct_t error_edge_func, void *data)
{
    return trimesh_count_error_edges(num_edges, edge_list, edge_unmatched, error_edge_func, data);
}

int
bg_trimesh_misoriented_edges(int num_edges, struct bg_trimesh_halfedge *edge_list, bg_edge_error_funct_t error_edge_func, void *data)
{
    return trimesh_count_error_edges(num_edges, edge_list, edge_misoriented, error_edge_func, data);
}

int
bg_trimesh_excess_edges(int num_edges, struct bg_trimesh_halfedge *edge_list, bg_edge_error_funct_t error_edge_func, void *data)
{
    return trimesh_count_error_edges(num_edges, edge_list, edge_overmatched, error_edge_func, data);
}

/* Only malformed input needs a scratch copy.  Keep the caller's vertex
 * numbering so edge diagnostics can be used directly for visualization. */
static int *
indexed_faces(int vcnt, int fcnt, const int *faces, int *kept, int *rows)
{
    int *copy = (int *)bu_calloc((size_t)fcnt, 3 * sizeof(int), "indexed faces");
    *kept = 0;
    for (int i = 0; i < fcnt; ++i) {
	if (!face_in_range(faces + 3*i, (size_t)vcnt))
	    continue;
	VMOVE(copy + 3*(*kept), faces + 3*i);
	if (rows)
	    rows[*kept] = i;
	++(*kept);
    }
    return copy;
}

static int
solid_faces(int fcnt, int *f, struct bg_trimesh_solid_errors *errors)
{
    int num_edges;
    struct bg_trimesh_halfedge *edge_list;
    int not_solid = 0;
    int degenerate_faces = 0;
    int unmatched_edges = 0;
    int excess_edges = 0;
    int misoriented_edges = 0;

    num_edges = 3 * fcnt;

    if (!errors && num_edges % 2) return 1;

    if (errors) {
	degenerate_faces = bg_trimesh_degenerate_faces(fcnt, f, bg_trimesh_face_continue, NULL);

	if (degenerate_faces) {
	    errors->degenerate.count = 0;
	    errors->degenerate.faces = (int *)bu_calloc(degenerate_faces, sizeof(int), "degenerate faces");
	    bg_trimesh_degenerate_faces(fcnt, f, bg_trimesh_face_gather, &(errors->degenerate));
	}
    } else {
	degenerate_faces = bg_trimesh_degenerate_faces(fcnt, f, bg_trimesh_face_exit, NULL);
    }

    if (degenerate_faces) {
	return 1;
    }

    if (!(edge_list = bg_trimesh_generate_edge_list(fcnt, f))) return 1;

    if (!errors) {
	not_solid = bg_trimesh_unmatched_edges(num_edges, edge_list, bg_trimesh_edge_exit, NULL) ||
	    bg_trimesh_misoriented_edges(num_edges, edge_list, bg_trimesh_edge_exit, NULL) ||
	    bg_trimesh_excess_edges(num_edges, edge_list, bg_trimesh_edge_exit, NULL);
	bu_free(edge_list, "edge_list");
	return not_solid;
    }

    /* A requested report needs every category, including when an earlier
     * scan has already established that the mesh is not solid. */
    unmatched_edges = bg_trimesh_unmatched_edges(num_edges, edge_list, bg_trimesh_edge_continue, NULL);
    misoriented_edges = bg_trimesh_misoriented_edges(num_edges, edge_list, bg_trimesh_edge_continue, NULL);
    excess_edges = bg_trimesh_excess_edges(num_edges, edge_list, bg_trimesh_edge_continue, NULL);
    not_solid = unmatched_edges + excess_edges + misoriented_edges;
    if (!not_solid) {
	bu_free(edge_list, "edge_list");
	return 0;
    }

    /* If we got here, we're interested in knowing what the problems are. */
    if (unmatched_edges) {
	errors->unmatched.count = 0;
	errors->unmatched.edges = (int *)bu_calloc(unmatched_edges * 2, sizeof(int), "unmatched edge indices");
	bg_trimesh_unmatched_edges(num_edges, edge_list, bg_trimesh_edge_gather, &(errors->unmatched));
    }
    if (excess_edges) {
	errors->excess.count = 0;
	errors->excess.edges = (int *)bu_calloc(excess_edges * 2, sizeof(int), "excess edge indices");
	bg_trimesh_excess_edges(num_edges, edge_list, bg_trimesh_edge_gather, &(errors->excess));
    }
    if (misoriented_edges) {
	errors->misoriented.count = 0;
	errors->misoriented.edges = (int *)bu_calloc(misoriented_edges * 2, sizeof(int), "misoriented edge indices");
	bg_trimesh_misoriented_edges(num_edges, edge_list, bg_trimesh_edge_gather, &(errors->misoriented));
    }

    bu_free(edge_list, "edge_list");
    return not_solid;
}

int
bg_trimesh_solid2(int vcnt, int fcnt, fastf_t *v, int *f, struct bg_trimesh_solid_errors *errors)
{
    if (vcnt < 4 || fcnt < 4 || !v)
	return 1;

    int invalid = bg_trimesh_invalid_indices(vcnt, fcnt, f, bg_trimesh_face_exit, NULL);
    if (!invalid)
	return solid_faces(fcnt, f, errors);
    if (invalid < 0 || !errors)
	return 1;

    /* Missing vertices preclude solidity.  Still diagnose the remaining
     * faces and translate any face numbers back to the original input. */
    int kept;
    int *rows = (int *)bu_calloc(fcnt, sizeof(int), "original face numbers");
    int *copy = indexed_faces(vcnt, fcnt, f, &kept, rows);
    if (kept) {
	solid_faces(kept, copy, errors);
	for (int i = 0; i < errors->degenerate.count; ++i)
	    errors->degenerate.faces[i] = rows[errors->degenerate.faces[i]];
    }
    bu_free(copy, "indexed faces");
    bu_free(rows, "original face numbers");
    return 1;
}

void
bg_free_trimesh_edges(struct bg_trimesh_edges *edges)
{
    if (!edges) return;

    bu_free(edges->edges, "bg trimesh edges");
    edges->edges = NULL;
    edges->count = 0;
}

void
bg_free_trimesh_faces(struct bg_trimesh_faces *faces)
{
    if (!faces) return;

    bu_free(faces->faces, "bg trimesh faces");
    faces->faces = NULL;
    faces->count = 0;
}

void
bg_free_trimesh_solid_errors(struct bg_trimesh_solid_errors *errors)
{
    if (!errors) return;

    bg_free_trimesh_edges(&(errors->unmatched));
    bg_free_trimesh_edges(&(errors->misoriented));
    bg_free_trimesh_edges(&(errors->excess));
    bg_free_trimesh_faces(&(errors->degenerate));
}

int
bg_trimesh_solid(int vcnt, int fcnt, fastf_t *v, int *f, int **bedges)
{
    if (!bedges)
	return bg_trimesh_solid2(vcnt, fcnt, v, f, NULL) != 0;

    *bedges = NULL;
    struct bg_trimesh_solid_errors errors = BG_TRIMESH_SOLID_ERRORS_INIT_NULL;
    const int not_solid = bg_trimesh_solid2(vcnt, fcnt, v, f, &errors);
    const int edge_count = errors.unmatched.count + errors.misoriented.count +
	errors.excess.count;
    if (edge_count) {
	*bedges = (int *)bu_calloc(edge_count * 2, sizeof(int), "bad edges");
	int offset = 0;
	const struct bg_trimesh_edges *groups[] = {
	    &errors.unmatched, &errors.misoriented, &errors.excess
	};
	for (const struct bg_trimesh_edges *group : groups) {
	    if (group->count) {
		memcpy(*bedges + offset, group->edges,
		    group->count * 2 * sizeof(int));
		offset += group->count * 2;
	    }
	}
    }
    bg_free_trimesh_solid_errors(&errors);
    return not_solid != 0;
}

int
bg_trimesh_manifold_closed(int vcnt, int fcnt, fastf_t *v, int *f)
{
    int num_edges;
    struct bg_trimesh_halfedge *edge_list;
    int i;

    if (vcnt < 4 || fcnt < 4 || !v ||
	bg_trimesh_invalid_indices(vcnt, fcnt, f, bg_trimesh_face_exit, NULL))
	return 0;
    num_edges = 3 * fcnt;

    if (num_edges % 2 || !(edge_list = bg_trimesh_generate_edge_list(fcnt, f))) return 0;

    for (i = 0; i + 1 < num_edges; i += 2) {
	if (edge_copies(num_edges, edge_list, i) != 2) {
	    bu_free(edge_list, "edge_list");
	    return 0;
	}
    }

    bu_free(edge_list, "edge_list");
    return 1;
}


int
bg_trimesh_oriented(int vcnt, int fcnt, fastf_t *v, int *f)
{
    int num_edges;
    struct bg_trimesh_halfedge *edge_list;
    int i, copies;

    if (vcnt < 4 || fcnt < 4 || !v ||
	bg_trimesh_invalid_indices(vcnt, fcnt, f, bg_trimesh_face_exit, NULL))
	return 0;
    num_edges = 3 * fcnt;

    if (!(edge_list = bg_trimesh_generate_edge_list(fcnt, f))) return 0;

    for (i = 0; i + 1 < num_edges; i += 2) {
	copies = edge_copies(num_edges, edge_list, i);

	/* skip if there is no adjacent half-edge */
	if (copies == 1) {
	    --i;
	    continue;
	}

	/* adjacent half-edges must be compatibly oriented */
	if (copies != 2 || edge_list[i].flipped == edge_list[i + 1].flipped) {
	    bu_free(edge_list, "edge_list");
	    return 0;
	}
    }

    bu_free(edge_list, "edge_list");
    return 1;
}

static struct bg_trimesh_edges *
get_unmatched_edges(int num_faces, int *faces)
{
    int count;
    int num_edges = 3 * num_faces;
    struct bg_trimesh_edges *unmatched = NULL;
    struct bg_trimesh_halfedge *edge_list = NULL;

    if (!faces || num_faces < 1) {
	return NULL;
    }

    /* find open edges */
    edge_list = bg_trimesh_generate_edge_list(num_faces, faces);
    count = bg_trimesh_unmatched_edges(num_edges, edge_list, bg_trimesh_edge_continue, NULL);

    if (count > 0) {
	BU_GET(unmatched, struct bg_trimesh_edges);
	unmatched->count = 0;
	unmatched->edges = (int *)bu_calloc((size_t)count * 2, sizeof(int), "unmatched edges");
	bg_trimesh_unmatched_edges(num_edges, edge_list, bg_trimesh_edge_gather, unmatched);
    }

    bu_free(edge_list, "edge_list");

    return unmatched;
}

static int
hanging_chain_size(const std::map<int, std::vector<int>> &neighbors,
    const fastf_t *vertices, const int edge[2], const struct bn_tol *tol)
{
    constexpr int max_chain_edges = 4;
    const fastf_t *start = &vertices[(size_t)edge[0] * 3];
    const fastf_t *end = &vertices[(size_t)edge[1] * 3];
    std::set<int> visited{edge[0]};
    std::queue<std::pair<int, int>> pending;
    pending.emplace(edge[0], 0);

    // Find a short chain of other boundary edges along this edge.
    while (!pending.empty()) {
	const auto [vertex, depth] = pending.front();
	pending.pop();
	for (int next : neighbors.at(vertex)) {
	    if ((depth == 0 && next == edge[1]) || !visited.insert(next).second)
		continue;
	    if (next == edge[1])
		return depth + 1;
	    if (depth + 1 == max_chain_edges)
		continue;

	    fastf_t distance;
	    point_t closest;
	    if (bg_dist_pnt3_lseg3(&distance, closest, start, end, &vertices[(size_t)next * 3], tol) <= 2)
		pending.emplace(next, depth + 1);
	}
    }

    return 0;
}

int
bg_trimesh_hanging_nodes(int num_vertices, int num_faces, fastf_t *vertices, int *faces, struct bg_trimesh_solid_errors *errors)
{
    if (num_vertices < 1 || !vertices || num_faces < 1)
	return 0;
    int invalid = bg_trimesh_invalid_indices(num_vertices, num_faces, faces, bg_trimesh_face_exit, NULL);
    if (invalid < 0)
	return 0;

    int kept = num_faces;
    int *copy = invalid ? indexed_faces(num_vertices, num_faces, faces, &kept, NULL) : NULL;
    struct bg_trimesh_edges *unmatched = get_unmatched_edges(kept, copy ? copy : faces);
    if (copy)
	bu_free(copy, "indexed faces");
    if (!unmatched)
	return 0;

    std::map<int, std::vector<int>> neighbors;
    for (int i = 0; i < unmatched->count; ++i) {
	const int *edge = &unmatched->edges[(size_t)i * 2];
	neighbors[edge[0]].push_back(edge[1]);
	neighbors[edge[1]].push_back(edge[0]);
    }

    struct bn_tol tol;
    BN_TOL_INIT(&tol);
    tol.dist = BN_TOL_DIST;
    tol.dist_sq = BN_TOL_DIST * BN_TOL_DIST;
    tol.perp = SMALL_FASTF;
    tol.para = 1 - SMALL_FASTF;

    int hanging_nodes = 0;
    int open_edges = 0;
    for (int i = 0; i < unmatched->count; ++i) {
	const int *edge = &unmatched->edges[(size_t)i * 2];
	int chain_size = hanging_chain_size(neighbors, vertices, edge, &tol);
	if (chain_size > 0) {
	    hanging_nodes += chain_size - 1;
	} else if (errors) {
	    // Compact the diagnostic edges in place for the caller.
	    V2MOVE(&unmatched->edges[(size_t)open_edges * 2], edge);
	    ++open_edges;
	}
    }

    if (errors && open_edges) {
	errors->unmatched.count = open_edges;
	errors->unmatched.edges = unmatched->edges;
	unmatched->edges = NULL;
    }
    bg_free_trimesh_edges(unmatched);
    BU_PUT(unmatched, struct bg_trimesh_edges);
    return hanging_nodes;
}


fastf_t
bg_trimesh_area(const int *faces, size_t num_faces, const point_t *p, size_t num_pnts)
{
    if (!faces || !p || num_faces > SIZE_MAX / 3 || (num_faces && !num_pnts))
	return -1;
    if (!num_faces)
	return 0.0;

    fastf_t area = 0.0;
    for (size_t i = 0; i < num_faces; i++) {
	if (!face_in_range(faces + 3*i, num_pnts))
	    return -1;
	point_t pt[3];
	for (size_t j = 0; j < 3; j++)
	    VMOVE(pt[j], p[faces[i*3+j]]);

        area += bg_area_of_triangle((const fastf_t *)&pt[0], (const fastf_t *)&pt[1], (const fastf_t *)&pt[2]);
    }

    return area;
}


fastf_t
bg_trimesh_volume(const int *faces, size_t num_faces, const point_t *p, size_t num_pnts)
{
    if (!faces || !p || num_faces > SIZE_MAX / 3 || (num_faces && !num_pnts))
	return -1;
    if (!num_faces)
	return 0.0;

    /* Divergence-theorem / signed-tetrahedra formula:
     *
     *   V = (1/6) * |sum_i  v0_i . (v1_i x v2_i)|
     *
     * where v0, v1, v2 are the three vertices of face i.  The sign of
     * each term depends on orientation; taking the absolute value of the
     * total sum works correctly for any consistently-oriented closed mesh
     * (all normals inward or all outward).
     */
    double signed_vol = 0.0;
    for (size_t i = 0; i < num_faces; i++) {
	if (!face_in_range(faces + 3*i, num_pnts))
	    return -1;
	const point_t *v0 = &p[faces[i*3+0]];
	const point_t *v1 = &p[faces[i*3+1]];
	const point_t *v2 = &p[faces[i*3+2]];

	/* scalar triple product: v0 . (v1 x v2) */
	vect_t cross;
	VCROSS(cross, *v1, *v2);
	signed_vol += VDOT(*v0, cross);
    }

    return (fastf_t)fabs(signed_vol / 6.0);
}


int
bg_trimesh_aabb(point_t *min, point_t *max, const int *faces, size_t num_faces, const point_t *p, size_t num_pnts)
{
    /* If we can't produce any output, there's no point in continuing */
    if (!min || !max)
	return -1;

    /* If something goes wrong with any bbox logic, we want to know it as soon
     * as possible.  Make sure as soon as we can that the bbox output is set to
     * invalid defaults, so we don't end up with something that accidentally
     * looks reasonable if things fail. */
    VSETALL((*min), INFINITY);
    VSETALL((*max), -INFINITY);

    /* If inputs are insufficient, we can't produce a bbox */
    if (!faces || num_faces == 0 || num_faces > SIZE_MAX / 3 || !p || num_pnts == 0)
	return -1;

    /* First Pass: coherently iterate through all faces of the BoT and
     * mark vertices in a bit-vector that are referenced by a face. */
    struct bu_bitv *visit_vert = bu_bitv_new(num_pnts);
    bool have_face = false;
    for (size_t tri_index = 0; tri_index < num_faces; tri_index++) {
	if (!face_in_range(faces + 3*tri_index, num_pnts))
	    continue;
	have_face = true;
	BU_BITSET(visit_vert, faces[tri_index*3 + X]);
	BU_BITSET(visit_vert, faces[tri_index*3 + Y]);
	BU_BITSET(visit_vert, faces[tri_index*3 + Z]);
    }

    if (!have_face) {
	bu_bitv_free(visit_vert);
	return -1;
    }

    /* Second Pass: check max and min of vertices marked */
    for(size_t vert_index = 0; vert_index < num_pnts; vert_index++){
	if(BU_BITTEST(visit_vert,vert_index)){
	    VMINMAX((*min), (*max), p[vert_index]);
	}
    }

    /* Done with bitv */
    bu_bitv_free(visit_vert);

    /* Make sure the RPP created is not of zero volume */
    if (NEAR_EQUAL((*min)[X], (*max)[X], SMALL_FASTF)) {
	(*min)[X] -= SMALL_FASTF;
	(*max)[X] += SMALL_FASTF;
    }
    if (NEAR_EQUAL((*min)[Y], (*max)[Y], SMALL_FASTF)) {
	(*min)[Y] -= SMALL_FASTF;
	(*max)[Y] += SMALL_FASTF;
    }
    if (NEAR_EQUAL((*min)[Z], (*max)[Z], SMALL_FASTF)) {
	(*min)[Z] -= SMALL_FASTF;
	(*max)[Z] += SMALL_FASTF;
    }

    /* Success */
    return 0;
}


int
bg_trimesh_2d_gc(int **ofaces, point2d_t **opnts, int *n_opnts,
	const int *faces, int num_faces, const point2d_t *in_pts)
{
    std::set<int> active_pnts;
    std::map<int,int> o2n;

    if (!ofaces || !opnts || !n_opnts || !faces || num_faces <= 0 || !in_pts) {
	return -1;
    }

    // Build unique active point set
    for (int i = 0; i < num_faces; i++) {
	active_pnts.insert(faces[i*3+0]);
	active_pnts.insert(faces[i*3+1]);
	active_pnts.insert(faces[i*3+2]);
    }

    point2d_t *op = (point2d_t *)bu_calloc(active_pnts.size(), sizeof(point2d_t), "new points array");
    int *ofcs = (int *)bu_calloc(num_faces*3, sizeof(int), "new faces array");

    // Assign unique points to new array, building map from old array indices to new
    int nind = 0;
    std::set<int>::iterator ap;
    for (ap = active_pnts.begin(); ap != active_pnts.end(); ap++) {
	V2MOVE(op[nind], in_pts[*ap]);
	o2n[*ap] = nind;
	nind++;
    }

    // Use map to create new face index array
    for (int i = 0; i < num_faces; i++) {
	ofcs[i*3+0] = o2n[faces[i*3+0]];
	ofcs[i*3+1] = o2n[faces[i*3+1]];
	ofcs[i*3+2] = o2n[faces[i*3+2]];
    }

    // Assign results
    (*ofaces) = ofcs;
    (*opnts) = op;
    (*n_opnts) = (int)active_pnts.size();

    return num_faces;
}

int
bg_trimesh_3d_gc(int **ofaces, point_t **opnts, int *n_opnts,
	const int *faces, int num_faces, const point_t *in_pts)
{
    std::set<int> active_pnts;
    std::map<int,int> o2n;

    if (!ofaces || !opnts || !n_opnts || !faces || num_faces <= 0 || !in_pts) {
	return -1;
    }

    // Build unique active point set
    for (int i = 0; i < num_faces; i++) {
	active_pnts.insert(faces[i*3+0]);
	active_pnts.insert(faces[i*3+1]);
	active_pnts.insert(faces[i*3+2]);
    }

    point_t *op = (point_t *)bu_calloc(active_pnts.size(), sizeof(point_t), "new points array");
    int *ofcs = (int *)bu_calloc(num_faces*3, sizeof(int), "new faces array");

    // Assign unique points to new array, building map from old array indices to new
    int nind = 0;
    std::set<int>::iterator ap;
    for (ap = active_pnts.begin(); ap != active_pnts.end(); ap++) {
	VMOVE(op[nind], in_pts[*ap]);
	o2n[*ap] = nind;
	nind++;
    }

    // Use map to create new face index array
    for (int i = 0; i < num_faces; i++) {
	ofcs[i*3+0] = o2n[faces[i*3+0]];
	ofcs[i*3+1] = o2n[faces[i*3+1]];
	ofcs[i*3+2] = o2n[faces[i*3+2]];
    }

    // Assign results
    (*ofaces) = ofcs;
    (*opnts) = op;
    (*n_opnts) = (int)active_pnts.size();

    return num_faces;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
