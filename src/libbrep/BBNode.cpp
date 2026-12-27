/*                      B B N O D E . C P P
 * BRL-CAD
 *
 * Copyright (c) 2014-2026 United States Government as represented by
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
#include <cfloat>
#include <new>

#include "bu/log.h"
#include "brep/bbnode.h"


namespace brlcad {


namespace {

// Older node records used only the two trim bits.
constexpr uint8_t bbnode_has_normal_extent = 1u << 2;

struct BBNodeChildStorage {
    BBNodeArena *arena;
};


static BBNodeChildStorage *
bbnode_child_storage(BBNode **children)
{
    return children ? reinterpret_cast<BBNodeChildStorage *>(children) - 1 :
	NULL;
}

}


BBNode::BBNode(const ON_BoundingBox &node, const CurveTree *ct) :
    m_node(node),
    m_u(),
    m_v(),
    m_checkTrim(true),
    m_trimmed(false),
    m_leaf_ordinal(UINT32_MAX),
    m_arena_node(false),
    m_estimate(),
    m_normal(),
    m_ctree(ct),
    m_children(NULL),
    m_child_count(0),
    m_child_capacity(0)
{
    for (int i = 0; i < 3; i++) {
	double d = m_node.m_max[i] - m_node.m_min[i];
	if (ON_NearZero(d, ON_ZERO_TOLERANCE)) {
	    m_node.m_min[i] -= 0.001;
	    m_node.m_max[i] += 0.001;
	}
    }
}


BBNode::BBNode(
    const CurveTree *ct,
    const ON_BoundingBox &node,
    const ON_Interval &u,
    const ON_Interval &v,
    bool checkTrim,
    bool trimmed):
    m_node(node),
    m_u(u),
    m_v(v),
    m_checkTrim(checkTrim),
    m_trimmed(trimmed),
    m_leaf_ordinal(UINT32_MAX),
    m_arena_node(false),
    m_estimate(),
    m_normal(),
    m_ctree(ct),
    m_children(NULL),
    m_child_count(0),
    m_child_capacity(0)
{
    for (int i = 0; i < 3; i++) {
	double d = m_node.m_max[i] - m_node.m_min[i];
	if (ON_NearZero(d, ON_ZERO_TOLERANCE)) {
	    m_node.m_min[i] -= 0.001;
	    m_node.m_max[i] += 0.001;
	}
    }
}


BBNode::~BBNode()
{
    BBNodeChildStorage *storage = bbnode_child_storage(m_children);
    BBNodeArena *arena = storage ? storage->arena : NULL;

    /* Ordinary trees own ordinary children recursively.  Arena nodes are
     * destroyed in bulk, but retain normal ownership of any ordinary node a
     * caller may have attached after construction. */
    for (std::size_t i = 0; i < m_child_count; ++i) {
	if ((!m_arena_node && !arena) || !m_children[i]->m_arena_node)
	    delete m_children[i];
    }
    if (arena)
	delete arena;
    if (storage)
	bu_free(storage, "BBNode child pointers");
}


BBNode::BBNode(Deserializer &deserializer, const CurveTree &ctree) :
    BBNode(deserializer, ctree, NULL)
{
}


BBNode::BBNode(Deserializer &deserializer, const CurveTree &ctree,
	BBNodeArena *arena) :
    m_node(),
    m_u(),
    m_v(),
    m_checkTrim(false),
    m_trimmed(false),
    m_leaf_ordinal(UINT32_MAX),
    m_arena_node(false),
    m_estimate(),
    m_normal(),
    m_ctree(&ctree),
    m_children(NULL),
    m_child_count(0),
    m_child_capacity(0)
{
    deserializer.read(m_node);
    deserializer.read(m_u);
    deserializer.read(m_v);
    deserializer.read(m_estimate);
    deserializer.read(m_normal);

    const uint8_t bool_flags = deserializer.read_uint8();
    const std::size_t num_leaves_keys = deserializer.read_uint32();
    const std::size_t num_children = deserializer.read_uint32();

    m_checkTrim = bool_flags & (1 << 0);
    m_trimmed = bool_flags & (1 << 1);
    if (bool_flags & bbnode_has_normal_extent) {
	const double extent = deserializer.read_double();
	if (!num_children && extent > 0.0 && extent <= FLT_MAX)
	    m_normal_extent = static_cast<float>(extent);
    }

    for (std::size_t i = 0; i < num_children; ++i)
	addChild(arena ? arena->make(deserializer, ctree) :
	    new BBNode(deserializer, ctree));

    /* Older cache records stored per-leaf trim indices here.  Consume them
     * for backward compatibility; current classification uses the owning
     * CurveTree's immutable per-loop index. */
    for (std::size_t i = 0; i < num_leaves_keys; ++i)
	(void)deserializer.read_uint32();
}


void
BBNode::adopt(BBNode &source)
{
    if (m_ctree != source.m_ctree || m_child_count)
	bu_bomb("BBNode arena root adoption is inconsistent");
    BBNodeChildStorage *storage = bbnode_child_storage(m_children);
    if (storage) {
	if (storage->arena)
	    bu_bomb("BBNode arena root already has an owner");
	bu_free(storage, "BBNode child pointers");
    }

    m_node = source.m_node;
    m_u = source.m_u;
    m_v = source.m_v;
    m_checkTrim = source.m_checkTrim;
    m_trimmed = source.m_trimmed;
    m_leaf_ordinal = source.m_leaf_ordinal;
    m_normal_extent = source.m_normal_extent;
    m_estimate = source.m_estimate;
    m_normal = source.m_normal;
    m_children = source.m_children;
    m_child_count = source.m_child_count;
    m_child_capacity = source.m_child_capacity;
    source.m_children = NULL;
    source.m_child_count = 0;
    source.m_child_capacity = 0;
}


void
BBNode::setArenaOwner(BBNodeArena *owner)
{
    BBNodeChildStorage *storage = bbnode_child_storage(m_children);
    if (!storage) {
	storage = static_cast<BBNodeChildStorage *>(bu_malloc(
	    sizeof(BBNodeChildStorage), "BBNode child pointers"));
	m_children = reinterpret_cast<BBNode **>(storage + 1);
    }
    storage->arena = owner;
}


BBNode *
BBNode::deserializeTree(Deserializer &deserializer, const CurveTree &ctree)
{
    BBNodeArena *arena = new BBNodeArena();
    BBNode *root = arena->make(deserializer, ctree);
    BBNode *result = arena->finish(root);
    if (!result)
	delete arena;
    return result;
}


void
BBNode::serialize(Serializer &serializer) const
{
    uint8_t bool_flags = (m_checkTrim << 0) | (m_trimmed << 1);
    if (isLeaf() && m_normal_extent > 0.0f)
	bool_flags |= bbnode_has_normal_extent;

    serializer.write(m_node);
    serializer.write(m_u);
    serializer.write(m_v);
    serializer.write(m_estimate);
    serializer.write(m_normal);

    serializer.write_uint8(bool_flags);
    serializer.write_uint32(0);
    serializer.write_uint32(m_child_count);
    if (bool_flags & bbnode_has_normal_extent)
	serializer.write_double(m_normal_extent);

    for (std::size_t i = 0; i < m_child_count; ++i)
	m_children[i]->serialize(serializer);
}


void
BBNode::addChild(BBNode *node)
{
    if (!node)
	return;
    if (m_child_count == UINT32_MAX)
	bu_bomb("BBNode child count exceeds compact storage");
    if (m_child_count == m_child_capacity) {
	uint32_t new_capacity = m_child_capacity ? m_child_capacity * 2 : 1;
	if (new_capacity < m_child_capacity || new_capacity < m_child_count + 1)
	    new_capacity = m_child_count + 1;
	BBNodeChildStorage *storage = bbnode_child_storage(m_children);
	storage = static_cast<BBNodeChildStorage *>(bu_realloc(storage,
	    sizeof(BBNodeChildStorage) +
	    (std::size_t)new_capacity * sizeof(BBNode *),
	    "BBNode child pointers"));
	if (!m_children)
	    storage->arena = NULL;
	m_children = reinterpret_cast<BBNode **>(storage + 1);
	m_child_capacity = new_capacity;
    }
    m_children[m_child_count++] = node;
}


struct alignas(BBNode) BBNodeArena::Block {
    Block *next;
    std::size_t used;
    std::size_t capacity;
};


BBNodeArena::BBNodeArena() :
    m_blocks(NULL),
    m_anchor(NULL),
    m_started(false)
{
}


BBNodeArena::~BBNodeArena()
{
    /* The first node uses ordinary storage so it can be transferred through
     * SurfaceTree::releaseRootNode.  On construction failure it remains an
     * arena node and is destroyed shallowly while its children are live. */
    if (m_anchor) {
	BBNode *anchor = m_anchor;
	m_anchor = NULL;
	delete anchor;
    }

    /* Parents are always allocated before their children.  Restore block
     * allocation order and destroy each block in forward order so a node's
     * child pointers remain live while its destructor inspects ownership. */
    Block *ordered = NULL;
    while (m_blocks) {
	Block *block = m_blocks;
	m_blocks = block->next;
	block->next = ordered;
	ordered = block;
    }
    while (ordered) {
	Block *block = ordered;
	ordered = block->next;
	unsigned char *nodes = reinterpret_cast<unsigned char *>(block + 1);
	for (std::size_t i = 0; i < block->used; ++i) {
	    BBNode *node = reinterpret_cast<BBNode *>(nodes +
		i * sizeof(BBNode));
	    node->~BBNode();
	}
	bu_free(block, "BBNode arena block");
    }
}


std::size_t
BBNodeArena::retainedBytes() const
{
    std::size_t result = sizeof(*this);
    for (const Block *block = m_blocks; block; block = block->next)
	result += sizeof(Block) + block->capacity * sizeof(BBNode);
    return result;
}


std::size_t
BBNodeArena::retainedUnusedBytes(std::size_t live_nodes) const
{
    std::size_t capacity = 0;
    for (const Block *block = m_blocks; block; block = block->next)
	capacity += block->capacity;
    return capacity >= live_nodes ?
	(capacity - live_nodes) * sizeof(BBNode) : 0;
}


void *
BBNodeArena::allocate()
{
    static_assert(sizeof(Block) % alignof(BBNode) == 0,
	"BBNode arena block header must preserve node alignment");
    if (!m_blocks || m_blocks->used == m_blocks->capacity) {
	/* Four-way SurfaceTree levels contain 1, 4, 16, 64, ... nodes.
	 * Growing through 256 and then retaining that block size packs complete
	 * levels exactly while bounding a trimmed face's final-block waste. */
	const std::size_t maximum_capacity = 256;
	std::size_t capacity = m_blocks ? m_blocks->capacity : 4;
	if (capacity < maximum_capacity) {
	    const std::size_t grown = capacity * 4;
	    capacity = std::min(grown, maximum_capacity);
	}
	Block *block = static_cast<Block *>(bu_malloc(sizeof(Block) +
	    capacity * sizeof(BBNode), "BBNode arena block"));
	block->next = m_blocks;
	block->used = 0;
	block->capacity = capacity;
	m_blocks = block;
    }
    unsigned char *nodes = reinterpret_cast<unsigned char *>(m_blocks + 1);
    void *storage = nodes + m_blocks->used * sizeof(BBNode);
    m_blocks->used++;
    return storage;
}


BBNode *
BBNodeArena::make(const ON_BoundingBox &node, const CurveTree *ct)
{
    BBNode *result = NULL;
    if (!m_started) {
	m_started = true;
	result = new BBNode(node, ct);
	m_anchor = result;
    } else {
	result = ::new (allocate()) BBNode(node, ct);
    }
    result->m_arena_node = true;
    return result;
}


BBNode *
BBNodeArena::make(const CurveTree *ct, const ON_BoundingBox &node,
	const ON_Interval &u, const ON_Interval &v, bool checkTrim,
	bool trimmed)
{
    BBNode *result = NULL;
    if (!m_started) {
	m_started = true;
	result = new BBNode(ct, node, u, v, checkTrim, trimmed);
	m_anchor = result;
    } else {
	result = ::new (allocate()) BBNode(ct, node, u, v, checkTrim,
	    trimmed);
    }
    result->m_arena_node = true;
    return result;
}


BBNode *
BBNodeArena::make(Deserializer &deserializer, const CurveTree &ctree)
{
    BBNode *result = NULL;
    if (!m_started) {
	m_started = true;
	result = new BBNode(deserializer, ctree, this);
	m_anchor = result;
    } else {
	result = ::new (allocate()) BBNode(deserializer, ctree, this);
    }
    result->m_arena_node = true;
    return result;
}


BBNode *
BBNodeArena::finish(BBNode *root)
{
    if (!root)
	return NULL;
    if (!m_anchor)
	bu_bomb("BBNode arena has no transferable root");
    if (root != m_anchor)
	m_anchor->adopt(*root);
    root = m_anchor;
    m_anchor = NULL;
    root->m_arena_node = false;
    root->setArenaOwner(this);
    return root;
}


std::size_t
BBNode::childStorageBytes() const
{
    std::size_t result = 0;
    if (m_children)
	result += sizeof(BBNodeChildStorage) +
	    (std::size_t)m_child_capacity * sizeof(BBNode *);
    for (std::size_t i = 0; i < m_child_count; ++i)
	result += m_children[i]->childStorageBytes();
    return result;
}


std::size_t
BBNode::childStorageUnusedBytes() const
{
    std::size_t result = (std::size_t)(m_child_capacity - m_child_count) *
	sizeof(BBNode *);
    for (std::size_t i = 0; i < m_child_count; ++i)
	result += m_children[i]->childStorageUnusedBytes();
    return result;
}


std::size_t
BBNode::arenaNodeCount() const
{
    std::size_t result = m_arena_node ? 1 : 0;
    for (std::size_t i = 0; i < m_child_count; ++i)
	result += m_children[i]->arenaNodeCount();
    return result;
}


std::size_t
BBNode::retainedBytes() const
{
    const BBNodeChildStorage *storage = bbnode_child_storage(m_children);
    const BBNodeArena *arena = storage ? storage->arena : NULL;
    if (arena)
	return sizeof(*this) + arena->retainedBytes() + childStorageBytes();

    std::size_t result = sizeof(*this);
    if (m_children)
	result += sizeof(BBNodeChildStorage) +
	    (std::size_t)m_child_capacity * sizeof(BBNode *);
    for (std::size_t i = 0; i < m_child_count; ++i)
	result += m_children[i]->retainedBytes();
    return result;
}


std::size_t
BBNode::retainedUnusedBytes() const
{
    const BBNodeChildStorage *storage = bbnode_child_storage(m_children);
    const BBNodeArena *arena = storage ? storage->arena : NULL;
    std::size_t result = childStorageUnusedBytes();
    if (arena)
	result += arena->retainedUnusedBytes(arenaNodeCount());
    return result;
}


bool
BBNode::intersectedBy(const ON_Ray &ray, double *tnear_opt /* = NULL */, double *tfar_opt /* = NULL */) const
{
    double tnear = -DBL_MAX;
    double tfar = DBL_MAX;
    bool untrimmedresult = true;
    for (int i = 0; i < 3; i++) {
	if (UNLIKELY(ON_NearZero(ray.m_dir[i]))) {
	    if (ray.m_origin[i] < m_node.m_min[i] || ray.m_origin[i] > m_node.m_max[i]) {
		untrimmedresult = false;
	    }
	} else {
	    double t1 = (m_node.m_min[i] - ray.m_origin[i]) / ray.m_dir[i];
	    double t2 = (m_node.m_max[i] - ray.m_origin[i]) / ray.m_dir[i];
	    if (t1 > t2) {
		double tmp = t1;    /* swap */
		t1 = t2;
		t2 = tmp;
	    }

	    V_MAX(tnear, t1);
	    V_MIN(tfar, t2);

	    if (tnear > tfar) { /* box is missed */
		untrimmedresult = false;
	    }
	    /* go ahead and solve hits behind us
	       if (tfar < 0) untrimmedresult = false;
	    */
	}
    }
    if (LIKELY(tnear_opt != NULL && tfar_opt != NULL)) {
	*tnear_opt = tnear;
	*tfar_opt = tfar;
    }
    if (isLeaf()) {
	if (untrimmedresult && m_normal_extent > 0.0f) {
	    // Signed distance is affine in t. Reject only if the entire
	    // box interval stays beyond the same side, allowing for
	    // cancellation when the ray starts far from the patch.
	    const double start = m_normal * (ray.m_origin - m_estimate);
	    const double slope = m_normal * ray.m_dir;
	    const double a = start + tnear * slope;
	    const double b = start + tfar * slope;
	    const double scale = ray.m_origin.MaximumCoordinate() +
		m_estimate.MaximumCoordinate() +
		std::max(fabs(tnear), fabs(tfar)) * ray.m_dir.MaximumCoordinate();
	    constexpr double relative_margin = 128.0 * DBL_EPSILON;
	    const double bound = m_normal_extent + relative_margin * scale;
	    if ((a > bound && b > bound) || (a < -bound && b < -bound))
		return false;
	}
	return !m_trimmed && untrimmedresult;
    } else {
	return untrimmedresult;
    }
}


bool
BBNode::intersectsHierarchy(const ON_Ray &ray, std::list<const BBNode *> &results_opt) const
{
    double tnear, tfar;
    bool intersects = intersectedBy(ray, &tnear, &tfar);
    if (intersects && isLeaf()) {
	results_opt.push_back(this);
    } else if (intersects) {
	for (std::size_t i = 0; i < m_child_count; ++i)
	    m_children[i]->intersectsHierarchy(ray, results_opt);
    }
    return intersects;
}


bool
BBNode::intersectsHierarchy(const ON_Ray &ray, const BBNode **results,
	std::size_t capacity, std::size_t &count, bool &overflow) const
{
    double tnear, tfar;
    bool intersects = intersectedBy(ray, &tnear, &tfar);
    if (intersects && isLeaf()) {
	if (count < capacity && results) {
	    results[count] = this;
	} else {
	    overflow = true;
	}
	count++;
    } else if (intersects) {
	for (std::size_t i = 0; i < m_child_count; ++i)
	    m_children[i]->intersectsHierarchy(ray, results, capacity,
		count, overflow);
    }
    return intersects;
}


bool
BBNode::containsUV(const ON_2dPoint &uv) const
{
    if ((uv[0] > m_u[0]) && (uv[0] < m_u[1]) && (uv[1] > m_v[0]) && (uv[1] < m_v[1])) {
	return true;
    } else {
	return false;
    }
}


int
BBNode::depth() const
{
    int d = 0;
    for (std::size_t i = 0; i < m_child_count; ++i)
	d = 1 + std::max(d, m_children[i]->depth());
    return d;
}


void
BBNode::getLeaves(std::list<const BBNode *> &out_leaves) const
{
    if (m_child_count) {
	for (std::size_t i = 0; i < m_child_count; ++i)
	    m_children[i]->getLeaves(out_leaves);
    } else {
	out_leaves.push_back(this);
    }
}


const BBNode *
BBNode::closer(const ON_3dPoint &pt, const BBNode *left, const BBNode *right) const
{
    double ldist = pt.DistanceTo(left->m_estimate);
    double rdist = pt.DistanceTo(right->m_estimate);
    TRACE("\t" << ldist << " < " << rdist);
    if (ldist < rdist) {
	return left;
    } else {
	return right;
    }
}


ON_2dPoint
BBNode::getClosestPointEstimate(const ON_3dPoint &pt) const
{
    ON_Interval u, v;
    return getClosestPointEstimate(pt, u, v);
}


ON_2dPoint
BBNode::getClosestPointEstimate(const ON_3dPoint &pt, ON_Interval &u, ON_Interval &v) const
{
    const ON_Surface *surface = NULL;
    if (m_ctree && m_ctree->m_face)
	surface = m_ctree->m_face->SurfaceOf();
    return getClosestPointEstimate(pt, u, v, surface);
}


ON_2dPoint
BBNode::getClosestPointEstimate(const ON_3dPoint &pt, ON_Interval &u,
	ON_Interval &v, const ON_Surface *surface) const
{
    if (isLeaf()) {
	double uvs[5][2] = {{m_u.Min(), m_v.Min()}, {m_u.Max(), m_v.Min()},
			    {m_u.Max(), m_v.Max()}, {m_u.Min(), m_v.Max()},
			    {m_u.Mid(), m_v.Mid()}
	}; /* include the estimate */
	ON_3dPoint corners[5];
	if (!surface)
	    throw std::exception();

	u = m_u;
	v = m_v;

	/* ??? pass these in from SurfaceTree::surfaceBBox() to avoid
	 * this recalculation?
	 */
	if (!surface->EvPoint(uvs[0][0], uvs[0][1], corners[0]) ||
	    !surface->EvPoint(uvs[1][0], uvs[1][1], corners[1]) ||
	    !surface->EvPoint(uvs[2][0], uvs[2][1], corners[2]) ||
	    !surface->EvPoint(uvs[3][0], uvs[3][1], corners[3]))
	{
	    throw std::exception(); /* FIXME */
	}
	corners[4] = BBNode::m_estimate;

	/* find the point on the surface closest to pt */
	size_t mini = 0;
	double mindist = pt.DistanceTo(corners[mini]);
	double tmpdist;
	for (size_t i = 1; i < 5; i++) {
	    tmpdist = pt.DistanceTo(corners[i]);
	    TRACE("\t" << mindist << " < " << tmpdist);
	    if (tmpdist < mindist) {
		mini = i;
		mindist = tmpdist;
	    }
	}
	TRACE("Closest: " << mindist << "; " << PT2(uvs[mini]));
	return ON_2dPoint(uvs[mini][0], uvs[mini][1]);
    } else {
	if (m_child_count) {
	    const BBNode *closestNode = m_children[0];
	    for (std::size_t i = 1; i < m_child_count; ++i) {
		closestNode = closer(pt, closestNode, m_children[i]);
		TRACE("\t" << PT(closestNode->m_estimate));
	    }
	    return closestNode->getClosestPointEstimate(pt, u, v, surface);
	}
	throw std::exception();
    }
}


int
BBNode::getLeavesBoundingPoint(const ON_3dPoint &pt, std::list<const BBNode *> &out) const
{
    if (isLeaf()) {
	double min[3], max[3];
	GetBBox(min, max);
	if ((pt.x >= (min[0])) && (pt.x <= (max[0])) &&
	    (pt.y >= (min[1])) && (pt.y <= (max[1])) &&
	    (pt.z >= (min[2])) && (pt.z <= (max[2])))
	{
	    /* falls within BBox so put in list */
	    out.push_back(this);
	    return 1;
	}
	return 0;
    } else {
	int sum = 0;
	for (std::size_t i = 0; i < m_child_count; ++i)
	    sum += m_children[i]->getLeavesBoundingPoint(pt, out);
	return sum;
    }
}


namespace {

struct TrimClassificationState {
    explicit TrimClassificationState(const BRNode **closest_node) :
	closest(closest_node),
	crossing_closest(NULL),
	proximity_closest(NULL),
	crossings(0),
	crossing_distance(INFINITY),
	proximity_distance(INFINITY)
    {
    }

    const BRNode **closest;
    const BRNode *crossing_closest;
    const BRNode *proximity_closest;
    size_t crossings;
    double crossing_distance;
    double proximity_distance;
};


static void
classify_trim_candidate(TrimClassificationState &state, const BRNode *br,
	const ON_2dPoint &uv, double within_distance_tol, bool horizontal_ray,
	bool extend_minimum)
{
    double crossing_distance = -1.0;
    const double endpoint_tolerance = extend_minimum ?
	within_distance_tol : 0.0;
    if ((horizontal_ray ? br->crossesRight(uv, crossing_distance,
		endpoint_tolerance) :
	    br->crossesAbove(uv, crossing_distance, endpoint_tolerance))) {
	state.crossings++;
	if (crossing_distance < state.crossing_distance) {
	    state.crossing_distance = crossing_distance;
	    state.crossing_closest = br;
	}
    }

    const double proximity_limit = std::min(state.proximity_distance,
	std::max(0.0, within_distance_tol));
    if (br->curveBBoxDistance(uv) <= proximity_limit + BREP_UV_DIST_FUZZ) {
	const double proximity_distance = br->curveDistance(uv);
	if (proximity_distance < state.proximity_distance) {
	    state.proximity_distance = proximity_distance;
	    state.proximity_closest = br;
	}
    }
}


static void
merge_trim_classification(TrimClassificationState &target,
	const TrimClassificationState &source)
{
    target.crossings += source.crossings;
    if (source.crossing_distance < target.crossing_distance) {
	target.crossing_distance = source.crossing_distance;
	target.crossing_closest = source.crossing_closest;
    }
    if (source.proximity_distance < target.proximity_distance) {
	target.proximity_distance = source.proximity_distance;
	target.proximity_closest = source.proximity_closest;
    }
}


static void
finish_trim_distance(TrimClassificationState &state,
	double &closesttrim)
{
    if (state.proximity_closest) {
	closesttrim = state.proximity_distance;
	if (state.closest)
	    *state.closest = state.proximity_closest;
    } else if (state.crossing_closest) {
	closesttrim = state.crossing_distance;
	if (state.closest)
	    *state.closest = state.crossing_closest;
    }
}

} /* anonymous namespace */


bool
CurveTree::isTrimmed(const ON_2dPoint &uv, const BRNode **closest,
	double &closesttrim, double within_distance_tol,
	std::size_t *candidate_count, bool heal_join_gaps) const
{
    closesttrim = -1.0;
    if (closest)
	*closest = NULL;
    if (candidate_count)
	*candidate_count = 0;

    // Closure and domains are invariant over the lifetime of the trim
    // index. On NURBS faces IsClosed may inspect an entire row of CVs.
    const double period[2] = {m_stl->domain[0].Length(), m_stl->domain[1].Length()};
    ON_2dPoint query(uv);
    for (int direction = 0; direction < 2; ++direction) {
	if (!m_stl->closed[direction] || !(period[direction] > 0.0))
	    continue;
	const ON_Interval &domain = m_stl->domain[direction];
	query[direction] -= floor((query[direction] - domain.Min()) /
	    period[direction]) * period[direction];
	if (query[direction] >= domain.Max())
	    query[direction] = domain.Min();
    }
    const double envelope = std::max(BREP_UV_DIST_FUZZ,
	std::max(0.0, within_distance_tol));
    TrimClassificationState state(closest);
    const bool horizontal_ray = m_stl->closed[1];
    const int ray_axis = horizontal_ray ? 0 : 1;
    const int fixed_coordinate = horizontal_ray ? 1 : 0;
    const double fixed_query = query[fixed_coordinate];
    const double fixed_period = period[fixed_coordinate];
    std::size_t candidates = 0;
    bool any_outer = false;
    bool inside_outer = false;
    bool inside_inner = false;
    bool parity = false;
    bool have_parity_loop = false;

    for (std::vector<Stl::Loop>::const_iterator loop =
	    m_stl->m_loops.begin(); loop != m_stl->m_loops.end(); ++loop) {
	if (!loop->have_bbox || loop->sorted.empty())
	    continue;
	ON_2dPoint loop_query(query);
	if (m_stl->closed[ray_axis]) {
	    const double ray_period = period[ray_axis];
	    if (ray_period > 0.0) {
		const double center = 0.5 *
		    (loop->minimum[ray_axis] + loop->maximum[ray_axis]);
		loop_query[ray_axis] += nearbyint(
		    (center - loop_query[ray_axis]) / ray_period) * ray_period;
	    }
	}
	TrimClassificationState loop_state(NULL);
	for (std::vector<Stl::Loop::Leaf>::const_iterator leaf =
		loop->sorted.begin(); leaf != loop->sorted.end(); ++leaf) {
	    const BRNode *br = &m_stl->m_leaves[leaf->node_index];
	    // Periodic images are generated only across the classification
	    // ray. Filter in that coordinate before constructing a UV point.
	    const double offset = leaf->image[fixed_coordinate] * fixed_period;
	    point_t bmin, bmax;
	    br->GetBBox(bmin, bmax);
	    if (bmin[fixed_coordinate] + offset > fixed_query + envelope)
		break;
	    const double local = fixed_query - offset;
	    if (local < bmin[fixed_coordinate] - envelope ||
		    local > bmax[fixed_coordinate] + envelope)
		continue;
	    ON_2dPoint local_query(loop_query);
	    local_query[fixed_coordinate] = local;
	    ++candidates;
	    classify_trim_candidate(loop_state, br, local_query,
		within_distance_tol, horizontal_ray,
		heal_join_gaps && leaf->extend_minimum[fixed_coordinate]);
	}
	merge_trim_classification(state, loop_state);
	const bool loop_inside = (loop_state.crossings & 1U) != 0;
	switch (loop->type) {
	    case ON_BrepLoop::outer:
		any_outer = true;
		inside_outer = inside_outer || loop_inside;
		have_parity_loop = true;
		parity = parity != loop_inside;
		break;
	    case ON_BrepLoop::inner:
		inside_inner = inside_inner || loop_inside;
		have_parity_loop = true;
		parity = parity != loop_inside;
		break;
	    case ON_BrepLoop::unknown:
		have_parity_loop = true;
		parity = parity != loop_inside;
		break;
	    default:
		break;
	}
    }
    if (candidate_count)
	*candidate_count = candidates;
    finish_trim_distance(state, closesttrim);
    const bool inside = any_outer ? inside_outer && !inside_inner :
	have_parity_loop && parity;
    return !inside;
}


bool
CurveTree::classifyCell(const ON_Interval &u, const ON_Interval &v,
	double within_distance_tol, bool &trimmed) const
{
    const double envelope = std::max(BREP_UV_DIST_FUZZ,
	std::max(0.0, within_distance_tol));
    const double period[2] = {m_stl->domain[0].Length(), m_stl->domain[1].Length()};
    const bool horizontal_ray = m_stl->closed[1];
    const int ray_axis = horizontal_ray ? 0 : 1;
    const int fixed_coordinate = horizontal_ray ? 1 : 0;
    const ON_Interval cell[2] = {u, v};
    for (std::vector<Stl::Loop>::const_iterator loop =
	    m_stl->m_loops.begin(); loop != m_stl->m_loops.end(); ++loop) {
	if (!loop->have_bbox)
	    continue;
	for (std::vector<Stl::Loop::Leaf>::const_iterator leaf =
		loop->sorted.begin(); leaf != loop->sorted.end(); ++leaf) {
	    const BRNode *br = &m_stl->m_leaves[leaf->node_index];
	    const ON_2dVector offset(
		(double)leaf->image[0] * period[0],
		(double)leaf->image[1] * period[1]);
	    point_t bmin, bmax;
	    br->GetBBox(bmin, bmax);
	    bmin[X] += offset.x;
	    bmax[X] += offset.x;
	    bmin[Y] += offset.y;
	    bmax[Y] += offset.y;
	    if (bmax[fixed_coordinate] + envelope <
		    cell[fixed_coordinate].Min())
		continue;
	    if (bmin[fixed_coordinate] - envelope >
		    cell[fixed_coordinate].Max())
		break;
	    if (bmax[ray_axis] + envelope < cell[ray_axis].Min())
		continue;

	    /* A displaced loop join can change the tolerance-extended parity
	     * even when its curve is far along the ray axis.  Exact joins do not:
	     * their two incident crossings retain parity. */
	    if (leaf->extend_minimum[fixed_coordinate]) {
		const ON_3dPoint start = br->startPoint();
		const ON_3dPoint end = br->endPoint();
		const double endpoint = std::min(start[fixed_coordinate],
		    end[fixed_coordinate]) + offset[fixed_coordinate];
		if (endpoint >= cell[fixed_coordinate].Min() - envelope &&
			endpoint <= cell[fixed_coordinate].Max() + envelope)
		    return false;
	    }

	    const ON_2dPoint bbox_min = br->bboxMinimum();
	    const ON_2dPoint bbox_max = br->bboxMaximum();
	    const double bbox_min_u = bbox_min.x + offset.x;
	    const double bbox_max_u = bbox_max.x + offset.x;
	    const double bbox_min_v = bbox_min.y + offset.y;
	    const double bbox_max_v = bbox_max.y + offset.y;
	    double du = 0.0;
	    double dv = 0.0;
	    if (bbox_max_u < u.Min())
		du = u.Min() - bbox_max_u;
	    else if (bbox_min_u > u.Max())
		du = bbox_min_u - u.Max();
	    if (bbox_max_v < v.Min())
		dv = v.Min() - bbox_max_v;
	    else if (bbox_min_v > v.Max())
		dv = bbox_min_v - v.Max();
	    if (hypot(du, dv) <= envelope)
		return false;
	}
    }

    const BRNode *closest = NULL;
    double distance = -1.0;
    trimmed = isTrimmed(ON_2dPoint(u.Mid(), v.Mid()), &closest,
	distance, envelope, NULL);
    return true;
}


bool
BBNode::isTrimmed(const ON_2dPoint &uv, const BRNode **closest,
	double &closesttrim, double within_distance_tol,
	std::size_t *candidate_count) const
{
    closesttrim = -1.0;
    if (candidate_count)
	*candidate_count = 0;

    if (!m_checkTrim)
	return m_trimmed;
    return m_ctree ? m_ctree->isTrimmed(uv, closest, closesttrim,
	within_distance_tol, candidate_count) : true;
}


bool
BBNode::isTrimmedAllocating(const ON_2dPoint &uv, const BRNode **closest,
	double &closesttrim, double within_distance_tol,
	std::size_t *candidate_count) const
{
    closesttrim = -1.0;
    if (candidate_count)
	*candidate_count = 0;

    if (!m_checkTrim)
	return m_trimmed;
    return m_ctree ? m_ctree->isTrimmed(uv, closest, closesttrim,
	within_distance_tol, candidate_count) : true;
}


void BBNode::BuildBBox()
{
    if (m_child_count) {
	for (std::size_t child_index = 0; child_index < m_child_count;
		++child_index) {
	    BBNode *child_node = m_children[child_index];
	    if (!child_node->isLeaf()) {
		child_node->BuildBBox();
	    }
	    if (child_index == 0) {
		m_node = ON_BoundingBox(child_node->m_node.m_min,
		    child_node->m_node.m_max);
	    } else {
		for (int j = 0; j < 3; j++) {
		    V_MIN(m_node.m_min[j], child_node->m_node.m_min[j]);
		    V_MAX(m_node.m_max[j], child_node->m_node.m_max[j]);
		}
	    }
	}
    }
}


bool
BBNode::prepTrims(double within_distance_tol)
{
    const CurveTree *ct = m_ctree;
    if (!ct) {
	m_checkTrim = false;
	m_trimmed = false;
	return true;
    }
    const double envelope = std::max(BREP_UV_DIST_FUZZ,
	std::max(0.0, within_distance_tol));
    bool classification = false;
    if (!ct->classifyCell(m_u, m_v, envelope, classification)) {
	m_checkTrim = true;
	m_trimmed = false;
	return true;
    }
    m_checkTrim = false;
    m_trimmed = classification;
    return true;
}
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
