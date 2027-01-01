/*                     S K E L E T O N . C P P
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025 Andreas Bærentzen
 * Adapted from the GEL geometry processing library
 * https://github.com/janba/GEL/tree/ad6ae48e6005e48e4177be0612074b4947471006
 * src/GEL/Geometry/{graph_skeletonize,graph_util,Graph}.cpp.
 * See doc/legal/embedded/gel.txt for the MIT license.
 *
 * Andreas Bærentzen and Eva Rotenberg, "Skeletonization via Local
 * Separators", ACM Transactions on Graphics 40(5), article 187 (2021).
 * https://doi.org/10.1145/3459233
 *
 * Only the basic sampler and branch merging are needed here. Use
 * indexed triangle adjacency in place of GEL's general graph and
 * recompute components on the small advancing front.
 */
#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <exception>
#include <numeric>
#include <queue>
#include <random>
#include <set>
#include <unordered_set>
#include <vector>

#include "bg/trimesh.h"
#include "bu/malloc.h"

namespace {

using Adjacency = std::vector<std::vector<int>>;
using Group = std::set<int>;
using Point = std::array<double, 3>;
constexpr double min_balance = 0.09; // GEL's default separator quality
constexpr unsigned sample_seed = 1;

struct Separator {
    double quality;
    Group vertices;
};

struct Front {
    // Labels are local to one seed. Negative labels distinguish the
    // untouched mesh, separator, and unvisited front respectively.
    enum : int { outside = -3, inside = -2, pending = -1 };
    const Adjacency &adj;
    std::vector<int> label, queue, sizes;
    std::unordered_set<int> rim;
    std::vector<int> region;

    explicit Front(const Adjacency &a) : adj(a), label(a.size(), outside) {}

    void grow(int v)
    {
	label[v] = inside;
	region.push_back(v);
	rim.erase(v);
	for (int w : adj[v]) {
	    if (label[w] == outside) {
		label[w] = pending;
		rim.insert(w);
	    }
	}
    }

    // Check the actual induced subgraph. Adding neighbors and
    // removing a vertex in the same step can reconnect a split front.
    double classify()
    {
	for (int v : rim)
	    label[v] = pending;
	sizes.clear();
	for (int v : rim) {
	    if (label[v] != pending)
		continue;
	    const int id = int(sizes.size());
	    label[v] = id;
	    queue.clear();
	    queue.push_back(v);
	    for (size_t i = 0; i < queue.size(); ++i) {
		for (int w : adj[queue[i]]) {
		    if (label[w] == pending) {
			label[w] = id;
			queue.push_back(w);
		    }
		}
	    }
	    sizes.push_back(int(queue.size()));
	}
	if (sizes.size() < 2)
	    return 0;
	auto range = std::minmax_element(sizes.begin(), sizes.end());
	return double(*range.first) / *range.second;
    }

    // A vertex may leave the separator only if it touches exactly
    // one front component. Work from the outside back toward the seed.
    void thin(const point_t *p, int seed)
    {
	std::sort(region.begin(), region.end(), [&](int a, int b) {
	    double da = DIST_PNT_PNT_SQ(p[a], p[seed]);
	    double db = DIST_PNT_PNT_SQ(p[b], p[seed]);
	    return std::make_pair(da, a) > std::make_pair(db, b);
	});
	bool changed;
	do {
	    changed = false;
	    for (int v : region) {
		if (label[v] != inside)
		    continue;
		int id = pending;
		for (int w : adj[v]) {
		    if (label[w] < 0)
			continue;
		    if (id >= 0 && id != label[w]) {
			id = pending;
			break;
		    }
		    id = label[w];
		}
		if (id >= 0) {
		    label[v] = id;
		    changed = true;
		}
	    }
	} while (changed);
    }

    Separator sample(const point_t *p, int seed)
    {
	grow(seed);
	while (!rim.empty() && classify() < min_balance) {
	    auto closest = std::min_element(rim.begin(), rim.end(), [&](int a, int b) {
		return DIST_PNT_PNT_SQ(p[a], p[seed]) < DIST_PNT_PNT_SQ(p[b], p[seed]);
	    });
	    grow(*closest);
	}

	Separator result{};
	if (!rim.empty()) {
	    thin(p, seed);
	    // Thinning can move the boundary inwards. Recompute quality
	    // using only vertices still adjacent to the final separator.
	    for (int v : region)
		if (label[v] == inside)
		    result.vertices.insert(v);
	}
	for (int v : region)
	    label[v] = outside;
	for (int v : rim)
	    label[v] = outside;
	region.clear();
	rim.clear();
	if (!result.vertices.empty()) {
	    for (int v : result.vertices)
		label[v] = inside;
	    for (int v : result.vertices)
		for (int w : adj[v])
		    if (label[w] != inside)
			rim.insert(w);
	    result.quality = classify();
	    for (int v : result.vertices)
		label[v] = outside;
	    if (!(result.quality > 0))
		result.vertices.clear();
	    for (int v : rim)
		label[v] = outside;
	    rim.clear();
	}
	return result;
    }
};

// GEL's greedy weighted packing. Count each overlapping pair only
// once, without testing all disjoint pairs on long, thin components.
std::vector<Group>
pack(const Adjacency &adj, const point_t *points)
{
    Front front(adj);
    std::vector<int> order(adj.size());
    std::iota(order.begin(), order.end(), 0);
    std::mt19937 random(sample_seed);
    std::shuffle(order.begin(), order.end(), random);
    std::uniform_real_distribution<double> sample;
    std::vector<Separator> candidates;
    std::vector<std::vector<size_t>> covering(adj.size());
    for (int v : order) {
	if (sample(random) > std::ldexp(1.0, -int(covering[v].size())))
	    continue;
	auto sep = front.sample(points, v);
	if (sep.vertices.empty())
	    continue;
	for (int w : sep.vertices)
	    covering[w].push_back(candidates.size());
	candidates.push_back(std::move(sep));
    }

    std::vector<std::pair<double, size_t>> priority;
    for (size_t i = 0; i < candidates.size(); ++i) {
	const auto &s = candidates[i];
	std::set<size_t> overlaps;
	for (int v : s.vertices)
	    overlaps.insert(covering[v].begin(), covering[v].end());
	double cost = 0;
	for (size_t j : overlaps)
	    if (i != j)
		cost += candidates[j].quality;
	priority.emplace_back(s.quality / (1.0 + cost), i);
    }
    std::sort(priority.rbegin(), priority.rend());
    std::vector<bool> used(adj.size());
    std::vector<Group> groups;
    for (auto entry : priority) {
	auto &vertices = candidates[entry.second].vertices;
	if (std::any_of(vertices.begin(), vertices.end(), [&](int v) { return used[v]; }))
	    continue;
	for (int v : vertices)
	    used[v] = true;
	groups.push_back(std::move(vertices));
    }
    return groups;
}

// Multi-source Dijkstra grows disjoint separators to cover the mesh.
// A distance tie keeps the first assignment, as in GEL's graph search.
std::vector<int>
assign_groups(const Adjacency &adj, const point_t *p, std::vector<Group> &groups)
{
    struct Step {
	double distance;
	int vertex;
	bool operator<(const Step &b) const { return distance > b.distance; }
    };
    std::vector<double> dist(adj.size(), std::numeric_limits<double>::infinity());
    std::vector<int> owner(adj.size(), -1);
    std::priority_queue<Step> q;
    for (size_t i = 0; i < groups.size(); ++i) {
	for (int v : groups[i]) {
	    owner[v] = int(i);
	    dist[v] = 0;
	    q.push({0, v});
	}
    }
    while (!q.empty()) {
	const auto step = q.top();
	q.pop();
	int v = step.vertex;
	if (step.distance > dist[v])
	    continue;
	for (int w : adj[v]) {
	    double d = step.distance + DIST_PNT_PNT(p[v], p[w]);
	    if (d < dist[w]) {
		owner[w] = owner[v];
		dist[w] = d;
		q.push({d, w});
	    }
	}
    }
    for (size_t i = 0; i < owner.size(); ++i) {
	if (owner[i] < 0)
	    return {};
	groups[owner[i]].insert(int(i));
    }
    return owner;
}

// A triangle of touching groups represents a junction. Merge triangles
// sharing an edge and replace each such cluster with a weighted star.
void
join_branches(std::vector<Group> &edges, std::vector<Point> &nodes,
	std::vector<double> &radii, const std::vector<Group> &groups)
{
    std::vector<Group> junctions;
    for (size_t i = 0; i < edges.size(); ++i) {
	for (int a : edges[i]) {
	    if (a <= int(i))
		continue;
	    for (int b : edges[i])
		if (b > a && edges[a].count(b))
		    junctions.push_back({int(i), a, b});
	}
    }
    for (auto &a : junctions) {
	if (a.empty())
	    continue;
	for (auto &b : junctions) {
	    if (&a == &b || b.empty())
		continue;
	    size_t common = 0;
	    for (int v : b)
		if (a.count(v) && ++common == 2)
		    break;
	    if (common == 2) {
		a.insert(b.begin(), b.end());
		b.clear();
	    }
	}
    }
    for (const auto &branch : junctions) {
	if (branch.empty())
	    continue;
	Point center{};
	double total = 0, radius = 0;
	for (int v : branch) {
	    double weight = double(groups[v].size());
	    total += weight;
	    radius += weight * radii[v];
	    for (size_t j = 0; j < center.size(); ++j)
		center[j] += weight * nodes[v][j];
	    for (int w : branch)
		edges[v].erase(w);
	    edges[v].insert(int(nodes.size()));
	}
	for (auto &coord : center)
	    coord /= total;
	nodes.push_back(center);
	radii.push_back(radius / total);
	edges.push_back(branch);
    }
}

int
build_skeleton(bg_skeleton *out, const int *faces, int nf, const point_t *p, int np)
{
    if (!out || out->node_count || out->radii || out->nodes || out->offsets || out->neighbors || out->owner ||
	    !p || np < 3 || !faces || nf < 1)
	return -1;
    for (int i = 0; i < np; ++i)
	if (!std::isfinite(p[i][0]) || !std::isfinite(p[i][1]) || !std::isfinite(p[i][2]))
	    return -1;
    Adjacency adj(np);
    for (int i = 0; i < nf; ++i, faces += 3) {
	for (int j = 0; j < 3; ++j) {
	    int a = faces[j], b = faces[(j + 1) % 3];
	    if (a < 0 || a >= np || b < 0 || b >= np || a == b)
		return -1;
	    adj[a].push_back(b);
	    adj[b].push_back(a);
	}
    }
    for (auto &row : adj) {
	std::sort(row.begin(), row.end());
	row.erase(std::unique(row.begin(), row.end()), row.end());
    }
    std::vector<bool> seen(np);
    std::vector<int> visit{0};
    seen[0] = true;
    for (size_t i = 0; i < visit.size(); ++i) {
	for (int w : adj[visit[i]]) {
	    if (!seen[w]) {
		seen[w] = true;
		visit.push_back(w);
	    }
	}
    }
    if (visit.size() != adj.size())
	return -1;

    auto groups = pack(adj, p);
    if (groups.empty())
	return -1;
    auto owner = assign_groups(adj, p, groups);
    if (owner.empty())
	return -1;
    std::vector<Point> nodes(groups.size());
    std::vector<double> radii, distances;
    std::vector<Group> edges(groups.size());
    for (size_t i = 0; i < groups.size(); ++i) {
	for (int v : groups[i]) {
	    for (size_t j = 0; j < nodes[i].size(); ++j)
		nodes[i][j] += p[v][j];
	    for (int w : adj[v])
		if (owner[w] != int(i))
		    edges[i].insert(owner[w]);
	}
	for (auto &coord : nodes[i])
	    coord /= double(groups[i].size());

	// GEL's size estimate uses the upper median for even groups.
	distances.clear();
	for (int v : groups[i])
	    distances.push_back(DIST_PNT_PNT(p[v], nodes[i]));
	auto median = distances.begin() + distances.size()/2;
	std::nth_element(distances.begin(), median, distances.end());
	radii.push_back(*median);
    }
    join_branches(edges, nodes, radii, groups);
    size_t links = 0;
    for (size_t i = 0; i < nodes.size(); ++i) {
	for (double coord : nodes[i])
	    if (!std::isfinite(coord))
		return -1;
	if (!std::isfinite(radii[i]))
	    return -1;
	links += edges[i].size();
    }

    out->node_count = nodes.size();
    out->nodes = (point_t *)bu_calloc(nodes.size(), sizeof(point_t), "skeleton nodes");
    out->radii = (fastf_t *)bu_calloc(nodes.size(), sizeof(fastf_t), "skeleton radii");
    std::copy(radii.begin(), radii.end(), out->radii);
    out->offsets = (size_t *)bu_calloc(nodes.size()+1, sizeof(size_t), "skeleton offsets");
    if (links)
	out->neighbors = (int *)bu_calloc(links, sizeof(int), "skeleton links");
    out->owner = (int *)bu_calloc(np, sizeof(int), "skeleton owners");
    std::copy(owner.begin(), owner.end(), out->owner);
    for (size_t i = 0; i < nodes.size(); ++i) {
	VMOVE(out->nodes[i], nodes[i]);
	out->offsets[i+1] = out->offsets[i] + edges[i].size();
	if (!edges[i].empty())
	    std::copy(edges[i].begin(), edges[i].end(), out->neighbors + out->offsets[i]);
    }
    return 0;
}

} // namespace

int
bg_trimesh_skeletonize(struct bg_skeleton *out, const int *faces, int nf, const point_t *points, int np)
{
    try {
	return build_skeleton(out, faces, nf, points, np);
    } catch (const std::exception &) {
	return -1;
    }
}

void
bg_skeleton_free(struct bg_skeleton *s)
{
    if (!s)
	return;
    bu_free(s->radii, "skeleton radii");
    bu_free(s->nodes, "skeleton nodes");
    bu_free(s->offsets, "skeleton offsets");
    bu_free(s->neighbors, "skeleton links");
    bu_free(s->owner, "skeleton owners");
    *s = BG_SKELETON_INIT;
}
