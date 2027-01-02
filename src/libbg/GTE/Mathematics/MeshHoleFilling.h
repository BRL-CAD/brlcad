// Ported from Geogram: https://github.com/BrunoLevy/geogram
// Original files: src/lib/geogram/mesh/mesh_fill_holes.cpp, mesh_fill_holes.h
// Original license: BSD 3-Clause (see below)
// Copyright (c) 2000-2022 Inria
//
// Adaptations for Geometric Tools Engine:
// - Changed from GEO::Mesh to std::vector<Vector3<Real>> and std::vector<std::array<int32_t, 3>>
// - Uses GTE::ETManifoldMesh for topology operations
// - Uses GTE's TriangulateEC for robust 2D triangulation (via LSCM mapping)
// - Removed Geogram-specific Logger and CmdLine calls
// - Removed planar-projection methods (CDT and EarClipping 2D) in favour of LSCM
//
// Original Geogram License (BSD 3-Clause):
// [Same license text as in MeshRepair.h]

#pragma once

#include <Mathematics/Vector3.h>
#include <Mathematics/Vector2.h>
#include <Mathematics/ETManifoldMesh.h>
#include <Mathematics/MeshValidation.h>
#include <Mathematics/TriangulateEC.h>
#include <Mathematics/ArbitraryPrecision.h>
#include <Mathematics/LSCMParameterization.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// The MeshHoleFilling class provides hole detection and filling operations
// ported from Geogram. It detects boundary loops in a triangle mesh and
// fills them with new triangles using GTE's robust triangulation algorithms.
//
// Supports an opt-in symmetry pass and four local triangulation methods:
// - PlanarProjection: preserves a nearly planar boundary's concave outline
// - LSCM:          Arc-length boundary-to-circle mapping + EC; always
//                  succeeds for any simple closed 3D loop regardless
//                  of planarity (primary method, default)
// - EarClipping3D: Ear clipping directly in 3D (last resort fallback)
// - SteinerFan:    Adds one boundary-centroid vertex for a final bounded fan
//
// Planar projection is limited to boundaries whose vertices satisfy a strict
// planarity test.  LSCM and direct 3D ear clipping handle the non-planar and
// highly curved boundaries common in engineering meshes.

namespace gte
{
    template <typename Real>
    class MeshHoleFilling
    {
    public:
        using TriangleValidator = std::function<bool(
            std::array<int32_t, 3> const&,
            std::vector<std::array<int32_t, 3>> const&)>;

        // Triangulation method for hole filling.
        // Available methods:
        //   PlanarProjection — orthographic projection of a nearly planar
        //                   boundary followed by exact 2D ear clipping.
        //   LSCM          — primary: maps boundary to circle via arc-length
        //                   parameterisation then ear-clips in 2D; always
        //                   succeeds for any topologically simple boundary loop.
        //   EarClipping3D — last resort: ear clipping directly in 3D without
        //                   any projection; slower but always terminates.
        enum class TriangulationMethod
        {
            PlanarProjection,
            LSCM,           // Arc-length circle map + EC in 2D; works for any simple
                            // closed 3D boundary regardless of planarity (primary method)
            EarClipping3D,  // 3D ear clipping without any projection
            SteinerFan,     // One new centroid vertex with collision-gated fan triangles
            Symmetry        // Copy a unique matching disk from the input mesh
        };

        // Parameters for hole filling operations.
        struct Parameters
        {
            Real maxArea;                       // Maximum hole area to fill (0 = unlimited)
            size_t maxEdges;                    // Maximum hole perimeter edges (0 = unlimited)
            bool repair;                        // Run mesh repair after filling
            TriangulationMethod method;         // Triangulation algorithm to use
            bool autoFallback;                  // Automatically fall back to EarClipping3D if LSCM fails
            bool validateOutput;                // Validate that output is manifold and non-self-intersecting
            bool requireManifold;               // Fail if output is not manifold
            bool requireNoSelfIntersections;    // Fail if output has self-intersections
            size_t maxValidatedEdges;            // 0 disables per-ear validation
            size_t steinerAboveEdges;            // 0 disables large-hole fan dispatch
            TriangleValidator triangleValidator;// Optional geometric ear gate

            Parameters()
                : maxArea(static_cast<Real>(0))
                , maxEdges(0)                               // 0 = unlimited (fill all holes)
                , repair(false)                             // repair is caller's responsibility
                , method(TriangulationMethod::LSCM)         // Default to LSCM (handles any topology)
                , autoFallback(true)                        // Enable automatic fallback to EarClipping3D
                , validateOutput(false)                     // No validation by default (Geogram-compatible)
                , requireManifold(false)                    // No manifold requirement by default
                , requireNoSelfIntersections(false)         // Don't require (can be expensive)
                , maxValidatedEdges(0)                       // Collision-aware ears are opt-in
                , steinerAboveEdges(0)                       // Preserve requested method by default
                , triangleValidator()
            {
            }
        };

        // A boundary loop representing a hole in the mesh.
        struct HoleBoundary
        {
            std::vector<int32_t> vertices;  // Ordered vertex indices forming boundary
            Real area;                       // Approximate area of triangulation

            HoleBoundary() : area(static_cast<Real>(0)) {}
        };

        // Fill holes in the mesh by generating new triangles.
        // Holes with area exceeding maxArea (when > 0) or with more than maxEdges
        // boundary edges (when > 0) are skipped.  A value of 0 for either
        // parameter means no limit (fill all holes of that kind).
        static void FillHoles(
            std::vector<Vector3<Real>>& vertices,
            std::vector<std::array<int32_t, 3>>& triangles,
            Parameters const& params = Parameters())
        {
            // Step 1: Build directed-edge existence set using unordered_map for O(T) average.
            // Key: directed edge (v0, v1) encoded as int64_t = (v0<<32)|v1.
            // An undirected edge is a boundary edge iff its reverse (v1, v0) is absent.
            struct DirectedEdgeHash {
                size_t operator()(int64_t key) const noexcept {
                    // Mix high and low halves
                    uint64_t k = static_cast<uint64_t>(key);
                    k ^= k >> 33;
                    k *= 0xff51afd7ed558ccdULL;
                    k ^= k >> 33;
                    k *= 0xc4ceb9fe1a85ec53ULL;
                    k ^= k >> 33;
                    return static_cast<size_t>(k);
                }
            };
            std::unordered_set<int64_t, DirectedEdgeHash> directedEdges;
            directedEdges.reserve(triangles.size() * 3);
            // Also build directed-edge → third-vertex map (matching geogram's trindex
            // representation: for face (a,b,c), edge a→b has third vertex c, etc.).
            // Used to initialise the v2 ("adjacent face third vertex") field of each
            // working hole triple in TriangulateHole3D, so the adjacent-face normals
            // used for ear scoring match geogram's triangulate_hole_ear_cutting exactly.
            std::unordered_map<int64_t, int32_t> edgeToThirdVert;
            edgeToThirdVert.reserve(triangles.size() * 3);
            for (auto const& tri : triangles)
            {
                for (int j = 0; j < 3; ++j)
                {
                    int64_t key = EdgeKey(tri[j], tri[(j + 1) % 3]);
                    directedEdges.insert(key);
                    edgeToThirdVert[key] = tri[(j + 2) % 3];
                }
            }

            // Step 2: Build boundary adjacency: for each boundary vertex v, map to its
            // successor in the boundary half-edge ring.  O(T) total, O(1) per step.
            // A directed edge (v0, v1) is a boundary edge iff (v1, v0) is absent.
            std::unordered_map<int32_t, std::vector<int32_t>> boundaryNext;
            for (int64_t de : directedEdges)
            {
                int32_t v0 = static_cast<int32_t>(de >> 32);
                int32_t v1 = static_cast<int32_t>(static_cast<uint32_t>(de));
                if (directedEdges.find(EdgeKey(v1, v0)) == directedEdges.end())
                {
                    // (v0, v1) is a boundary directed edge
                    boundaryNext[v0].push_back(v1);
                }
            }

            // Step 3: Detect holes (boundary loops) using O(1) adjacency lookups.
            std::vector<HoleBoundary> holes;
            DetectHolesFromAdjacency(vertices, boundaryNext, holes);

            if (holes.empty())
            {
                return;
            }

            // Save a snapshot of the mesh so we can roll back on validation
            // failure (only when validateOutput is requested).
            std::vector<Vector3<Real>> savedVertices;
            std::vector<std::array<int32_t, 3>> savedTriangles;
            if (params.validateOutput)
            {
                savedVertices  = vertices;
                savedTriangles = triangles;
            }

            // Never use a newly filled hole as evidence for another one.
            // A repeated directed edge makes the donor adjacency ambiguous.
            size_t const originalCount = vertices.size();
            if (params.method == TriangulationMethod::Symmetry &&
                edgeToThirdVert.size() != triangles.size() * 3)
                return;

            // Bound the total distance probes across all loops, including
            // repetitive meshes where the anchor filter admits many frames.
            constexpr size_t maxSymmetryProbes = 16 * 1024 * 1024;
            size_t symmetryBudget = maxSymmetryProbes;
            size_t numFilled = 0;
            for (auto const& hole : holes)
            {
                // Check size constraints
                if (params.maxEdges > 0 &&
                    hole.vertices.size() > params.maxEdges)
                {
                    continue;
                }

                // Each method builds its cap before modifying the triangle list.
                std::vector<std::array<int32_t, 3>> newTriangles;
                size_t const holeVertexStart = vertices.size();
                bool success = false;

                if (params.method == TriangulationMethod::Symmetry)
                {
                    if (hole.vertices.size() > maxSearchEdges ||
                        std::any_of(hole.vertices.begin(), hole.vertices.end(),
                            [&](int32_t i) { return boundaryNext.at(i).size() != 1; }))
                        continue;
                    RimMatch match;
                    success = FindRimMatch(vertices, hole.vertices, edgeToThirdVert,
                        originalCount, symmetryBudget, match) &&
                        TransferPatch(vertices, hole.vertices, edgeToThirdVert, match, newTriangles);
                }
                else if (params.steinerAboveEdges > 0 &&
                    hole.vertices.size() > params.steinerAboveEdges)
                {
                    TriangleValidator validator;
                    if (params.triangleValidator &&
                        params.maxValidatedEdges > 0 &&
                        hole.vertices.size() <= params.maxValidatedEdges)
                    {
                        validator = params.triangleValidator;
                    }
                    success = TriangulateHoleSteinerFan(vertices, hole,
                        newTriangles, validator);
                }
                else if (params.method == TriangulationMethod::PlanarProjection)
                {
                    success = TriangulateHolePlanar(vertices, hole, newTriangles);
                }
                else if (params.method == TriangulationMethod::EarClipping3D)
                {
                    TriangleValidator validator;
                    if (params.triangleValidator &&
                        params.maxValidatedEdges > 0 &&
                        hole.vertices.size() <= params.maxValidatedEdges)
                    {
                        validator = params.triangleValidator;
                    }
                    success = TriangulateHole3D(vertices, hole, newTriangles,
                        edgeToThirdVert, validator);
                }
                else if (params.method == TriangulationMethod::SteinerFan)
                {
                    TriangleValidator validator;
                    if (params.triangleValidator &&
                        params.maxValidatedEdges > 0 &&
                        hole.vertices.size() <= params.maxValidatedEdges)
                    {
                        validator = params.triangleValidator;
                    }
                    success = TriangulateHoleSteinerFan(vertices, hole,
                        newTriangles, validator);
                    if (!success && validator && hole.vertices.size() > 3)
                    {
                        success = TriangulateClippedFan(vertices, hole, newTriangles,
                            edgeToThirdVert, validator) ||
                            TriangulateCompact(vertices, hole, newTriangles, edgeToThirdVert,
                                validator, CompactMode::Axial) ||
                            TriangulateCompact(vertices, hole, newTriangles, edgeToThirdVert,
                                validator, CompactMode::Smooth);
                    }
                }
                else
                {
                    // LSCM (default): arc-length circle mapping, always succeeds for any
                    // simple closed 3D boundary loop regardless of planarity.
                    success = TriangulateHoleLSCM(vertices, hole, newTriangles);
                    // The circle map is nondegenerate in parameter space, but
                    // a B-Rep boundary commonly retains multiple collinear
                    // samples on each straight edge.  Ears which are valid on
                    // the circle can therefore collapse after mapping back to
                    // 3D.  Treat that as a failed parameterization and let the
                    // geometric ear selector preserve the same boundary with
                    // nonzero-area triangles.
                    if (success)
                    {
                        for (auto const& triangle : newTriangles)
                        {
                            if (IsGeometricallyDegenerate(vertices, triangle))
                            {
                                success = false;
                                newTriangles.clear();
                                break;
                            }
                        }
                    }
                    // Fall back to 3D if LSCM fails logically or geometrically.
                    if (!success && params.autoFallback)
                    {
                        success = TriangulateHole3D(vertices, hole,
                            newTriangles, edgeToThirdVert);
                    }
                }
                
                if (success)
                {
                    // Compute area of new triangles
                    Real holeArea = ComputeTriangulationArea(vertices, newTriangles);

                    if (params.maxArea <= static_cast<Real>(0) || holeArea < params.maxArea)
                    {
                        // Reverse winding of new triangles before adding to mesh.
                        // The hole boundary is traced as a directed boundary loop
                        // (clockwise when viewed from outside for a CCW mesh), so the
                        // triangulation produces triangles with inward-facing normals.
                        // Reversing v1 <-> v2 corrects this, matching geogram's
                        // fill_holes which inserts triangles as
                        // create_triangle(indices[2], indices[1], indices[0]).
                        for (auto& tri : newTriangles)
                        {
                            // tri = {v0, v1, v2}: swap v1 and v2 to flip winding
                            std::swap(tri[1], tri[2]);
                        }
                        triangles.insert(triangles.end(), newTriangles.begin(), newTriangles.end());
                        ++numFilled;
                    }
                    else
                    {
                        vertices.resize(holeVertexStart);
                    }
                }
                else
                {
                    vertices.resize(holeVertexStart);
                }
            }

            // Step 4: (repair after filling is the caller's responsibility)
            // MeshRepair::Repair(RECONSTRUCT) or MeshRepair::Repair(DEFAULT)
            // should be called by the user when topology cleanup is needed after
            // FillHoles.  This avoids a circular include dependency.

            // Step 5: Optional output validation.  Repair callers can accept
            // self intersections when a usable manifold is more important.
            // When requested, stop on the first failed criterion and restore
            // the pre-fill mesh.
            if (numFilled > 0 && params.validateOutput &&
                ((params.requireManifold && !MeshValidation<Real>::IsManifold(triangles)) ||
                 (params.requireNoSelfIntersections &&
                  MeshValidation<Real>::HasSelfIntersections(vertices, triangles))))
            {
                vertices  = std::move(savedVertices);
                triangles = std::move(savedTriangles);
            }
        }

    private:
        static int64_t EdgeKey(int32_t a, int32_t b)
        {
            return (static_cast<int64_t>(a) << 32) | static_cast<uint32_t>(b);
        }

        static bool OccupiedEdge(std::unordered_map<int64_t, int32_t> const& edges,
            int32_t a, int32_t b)
        {
            return edges.count(EdgeKey(a, b)) || edges.count(EdgeKey(b, a));
        }

        // Detect boundary loops using a prebuilt boundary adjacency map.
        // Each entry boundaryNext[v] holds the list of vertices reachable from v
        // along a boundary directed edge.  Traversal is O(1) per step.
        static void DetectHolesFromAdjacency(
            std::vector<Vector3<Real>> const& vertices,
            std::unordered_map<int32_t, std::vector<int32_t>> const& boundaryNext,
            std::vector<HoleBoundary>& holes)
        {
            // Track visited directed boundary edges (encoded as int64_t).
            std::unordered_set<int64_t> visitedEdges;
            visitedEdges.reserve(boundaryNext.size() * 2);

            for (auto const& [startV, succs] : boundaryNext)
            {
                for (int32_t firstNext : succs)
                {
                    int64_t startKey = (static_cast<int64_t>(startV) << 32)
                                     | static_cast<uint32_t>(firstNext);
                    if (visitedEdges.count(startKey))
                    {
                        continue;  // Already part of a traced loop
                    }

                    // Trace the loop starting from (startV → firstNext).
                    HoleBoundary hole;
                    int32_t curV = startV;
                    int32_t nxtV = firstNext;
                    // Safety cap: a valid boundary loop cannot be longer than the number
                    // of boundary directed edges (one edge per loop vertex).
                    const int maxIter = static_cast<int>(boundaryNext.size()) + 1;
                    int iter = 0;
                    bool closed = false;

                    do
                    {
                        int64_t edgeKey = (static_cast<int64_t>(curV) << 32)
                                        | static_cast<uint32_t>(nxtV);

                        if (visitedEdges.count(edgeKey))
                        {
                            // Hit a visited edge mid-trace — non-simple boundary; abort.
                            hole.vertices.clear();
                            break;
                        }

                        hole.vertices.push_back(curV);
                        visitedEdges.insert(edgeKey);

                        int32_t prevV = curV;
                        curV = nxtV;
                        nxtV = -1;

                        // O(1) adjacency lookup: find successor from curV that isn't prevV.
                        auto it = boundaryNext.find(curV);
                        if (it != boundaryNext.end())
                        {
                            for (int32_t nb : it->second)
                            {
                                if (nb != prevV)
                                {
                                    nxtV = nb;
                                    break;
                                }
                            }
                        }

                        if (nxtV == -1)
                        {
                            hole.vertices.clear();  // Dead end — broken boundary
                            break;
                        }

                        if (++iter > maxIter)
                        {
                            hole.vertices.clear();  // Safety: unexpectedly long loop
                            break;
                        }

                        if (curV == startV)
                        {
                            closed = true;
                            break;
                        }

                    } while (true);

                    if (closed && hole.vertices.size() >= 3)
                    {
                        holes.push_back(std::move(hole));
                    }
                }
            }
        }

        // Detect boundary loops (holes) using edge adjacency map.
        // LEGACY: kept for reference; replaced by DetectHolesFromAdjacency above.
        static void DetectHolesFromEdges(
            std::vector<Vector3<Real>> const& vertices,
            std::vector<std::array<int32_t, 3>> const& triangles,
            std::map<std::pair<int32_t, int32_t>, std::vector<size_t>> const& edgeToTriangles,
            std::vector<HoleBoundary>& holes)
        {
            // Track visited boundary edges
            std::set<std::pair<int32_t, int32_t>> visitedEdges;

            // Find boundary edges (edges with no opposite edge)
            for (auto const& entry : edgeToTriangles)
            {
                int32_t v0 = entry.first.first;
                int32_t v1 = entry.first.second;

                // Check if the opposite edge exists
                auto oppositeEdge = std::make_pair(v1, v0);
                if (edgeToTriangles.find(oppositeEdge) == edgeToTriangles.end())
                {
                    // This is a boundary edge
                    if (visitedEdges.find(entry.first) != visitedEdges.end())
                    {
                        continue; // Already processed
                    }

                    // Trace the boundary loop starting from this edge
                    HoleBoundary hole;
                    if (TraceHoleBoundaryFromEdges(edgeToTriangles, v0, v1, visitedEdges, hole) &&
                        hole.vertices.size() >= 3)
                    {
                        holes.push_back(hole);
                    }
                }
            }
        }

        // Trace a boundary loop starting from edge (v0, v1) using edge map.
        static bool TraceHoleBoundaryFromEdges(
            std::map<std::pair<int32_t, int32_t>, std::vector<size_t>> const& edgeToTriangles,
            int32_t startV0,
            int32_t startV1,
            std::set<std::pair<int32_t, int32_t>>& visitedEdges,
            HoleBoundary& hole)
        {
            int32_t currentV = startV0;
            int32_t nextV = startV1;
            int maxIterations = 10000; // Prevent infinite loops
            int iterations = 0;

            do
            {
                hole.vertices.push_back(currentV);

                // Mark edge as visited
                visitedEdges.insert(std::make_pair(currentV, nextV));

                // Find the next boundary edge starting from nextV
                int32_t prevV = currentV;
                currentV = nextV;
                nextV = FindNextBoundaryVertexFromEdges(edgeToTriangles, prevV, currentV);

                if (nextV == -1)
                {
                    // Failed to close the loop
                    return false;
                }

                if (++iterations > maxIterations)
                {
                    // Safety check to prevent infinite loops
                    return false;
                }

            } while (currentV != startV0);

            return true;
        }

        // Find the next vertex along the boundary from (prevV, currentV).
        static int32_t FindNextBoundaryVertexFromEdges(
            std::map<std::pair<int32_t, int32_t>, std::vector<size_t>> const& edgeToTriangles,
            int32_t prevV,
            int32_t currentV)
        {
            // Look for an outgoing boundary edge from currentV
            for (auto const& entry : edgeToTriangles)
            {
                int32_t v0 = entry.first.first;
                int32_t v1 = entry.first.second;

                // Check if this edge starts at currentV and doesn't go back to prevV
                if (v0 == currentV && v1 != prevV)
                {
                    // Check if the opposite edge exists
                    auto oppositeEdge = std::make_pair(v1, v0);
                    if (edgeToTriangles.find(oppositeEdge) == edgeToTriangles.end())
                    {
                        // This is a boundary edge
                        return v1;
                    }
                }
            }

            return -1; // Not found
        }

        // Detect boundary loops (holes) in the mesh (old ETManifoldMesh-based version).
        static void DetectHoles(
            std::vector<Vector3<Real>> const& vertices,
            ETManifoldMesh const& mesh,
            std::vector<HoleBoundary>& holes)
        {
            // Track visited boundary edges
            std::set<std::pair<int32_t, int32_t>> visitedEdges;

            // Iterate through all edges in the mesh
            for (auto const& edgePair : mesh.GetEdges())
            {
                auto const& edge = *edgePair.second;

                // Check if this is a boundary edge (has only one triangle)
                if (edge.T[1] == nullptr)
                {
                    int32_t v0 = edge.V[0];
                    int32_t v1 = edge.V[1];
                    std::pair<int32_t, int32_t> edgeKey = std::make_pair(
                        std::min(v0, v1), std::max(v0, v1));

                    if (visitedEdges.find(edgeKey) != visitedEdges.end())
                    {
                        continue; // Already processed this boundary edge
                    }

                    // Trace the boundary loop starting from this edge
                    HoleBoundary hole;
                    TraceHoleBoundary(mesh, v0, v1, visitedEdges, hole);

                    if (hole.vertices.size() >= 3)
                    {
                        holes.push_back(hole);
                    }
                }
            }
        }

        // Trace a boundary loop starting from edge (v0, v1).
        static void TraceHoleBoundary(
            ETManifoldMesh const& mesh,
            int32_t startV0,
            int32_t startV1,
            std::set<std::pair<int32_t, int32_t>>& visitedEdges,
            HoleBoundary& hole)
        {
            int32_t currentV = startV0;
            int32_t nextV = startV1;

            do
            {
                hole.vertices.push_back(currentV);

                // Mark edge as visited
                std::pair<int32_t, int32_t> edgeKey = std::make_pair(
                    std::min(currentV, nextV), std::max(currentV, nextV));
                visitedEdges.insert(edgeKey);

                // Find the next boundary edge starting from nextV
                int32_t prevV = currentV;
                currentV = nextV;
                nextV = FindNextBoundaryVertex(mesh, prevV, currentV);

                if (nextV == -1)
                {
                    // Failed to close the loop
                    hole.vertices.clear();
                    return;
                }

            } while (currentV != startV0);
        }

        // Find the next vertex along the boundary from (prevV, currentV).
        static int32_t FindNextBoundaryVertex(
            ETManifoldMesh const& mesh,
            int32_t prevV,
            int32_t currentV)
        {
            // Find all edges connected to currentV
            for (auto const& edgePair : mesh.GetEdges())
            {
                auto const& edge = *edgePair.second;

                // Check if this edge includes currentV and is a boundary edge
                if (edge.T[1] == nullptr)
                {
                    if (edge.V[0] == currentV && edge.V[1] != prevV)
                    {
                        return edge.V[1];
                    }
                    if (edge.V[1] == currentV && edge.V[0] != prevV)
                    {
                        return edge.V[0];
                    }
                }
            }

            return -1; // Not found
        }

        // Triangulate a hole using LSCM arc-length circle mapping.
        //
        // Maps the 3D boundary loop to a 2D polygon inscribed on a unit circle
        // via arc-length parameterization, then triangulates in 2D using EC.
        // Because a circle-inscribed polygon is always convex (vertices are laid
        // out in arc-length order around the circle), EC never fails, making
        // this the primary triangulation method.
        //
        // The key advantage over the removed planar-projection methods: a
        // non-planar boundary whose orthographic projection self-intersects still
        // maps to a valid (non-self-intersecting) polygon under arc-length circle
        // parameterization.  LSCM therefore succeeds for ANY topologically simple
        // boundary loop, not just planar ones.
        static bool TriangulateHoleLSCM(
            std::vector<Vector3<Real>> const& vertices,
            HoleBoundary const& hole,
            std::vector<std::array<int32_t, 3>>& triangles)
        {
            if (hole.vertices.size() < 3)
            {
                return false;
            }

            // Map boundary to 2D circle positions via arc-length parameterization
            std::vector<Vector2<Real>> uv;
            if (!LSCMParameterization<Real>::MapBoundaryToCircle(vertices, hole.vertices, uv))
            {
                return false;
            }

            // uv is parallel to hole.vertices; build local triangles in UV space
            std::vector<std::array<int32_t, 3>> localTriangles;
            if (!TriangulateWithEC(uv, localTriangles))
            {
                return false;
            }

            // Map local indices back to global mesh indices
            for (auto const& tri : localTriangles)
            {
                triangles.push_back({
                    hole.vertices[tri[0]],
                    hole.vertices[tri[1]],
                    hole.vertices[tri[2]]
                });
            }
            return true;
        }

        // Preserve the actual outline of a nearly planar boundary.  LSCM's
        // circle map deliberately discards concavity, which can restore to
        // diagonals outside the 3-D polygon.  Dropping the dominant component
        // of Newell's normal gives a nondegenerate orthographic chart without
        // introducing new vertex positions.
        static bool TriangulateHolePlanar(
            std::vector<Vector3<Real>> const& vertices,
            HoleBoundary const& hole,
            std::vector<std::array<int32_t, 3>>& triangles)
        {
            if (hole.vertices.size() < 3)
            {
                return false;
            }

            Vector3<Real> normal{};
            Vector3<Real> minimum = vertices[hole.vertices[0]];
            Vector3<Real> maximum = minimum;
            for (size_t i = 0; i < hole.vertices.size(); ++i)
            {
                Vector3<Real> const& current = vertices[hole.vertices[i]];
                Vector3<Real> const& next =
                    vertices[hole.vertices[(i + 1) % hole.vertices.size()]];
                normal[0] += (current[1] - next[1]) *
                    (current[2] + next[2]);
                normal[1] += (current[2] - next[2]) *
                    (current[0] + next[0]);
                normal[2] += (current[0] - next[0]) *
                    (current[1] + next[1]);
                for (int axis = 0; axis < 3; ++axis)
                {
                    minimum[axis] = std::min(minimum[axis], current[axis]);
                    maximum[axis] = std::max(maximum[axis], current[axis]);
                }
            }
            Real normalLength = Length(normal);
            if (!(normalLength > static_cast<Real>(0)))
            {
                return false;
            }
            normal /= normalLength;
            Vector3<Real> diagonal = maximum - minimum;
            Real scale = Length(diagonal);
            if (!(scale > static_cast<Real>(0)))
            {
                return false;
            }
            Vector3<Real> const& origin = vertices[hole.vertices[0]];
            Real maxPlaneMiss = static_cast<Real>(0);
            for (int32_t index : hole.vertices)
            {
                maxPlaneMiss = std::max(maxPlaneMiss,
                    std::fabs(Dot(vertices[index] - origin, normal)));
            }
            if (maxPlaneMiss > static_cast<Real>(1e-6) * scale)
            {
                return false;
            }

            int droppedAxis = 0;
            if (std::fabs(normal[1]) > std::fabs(normal[droppedAxis]))
            {
                droppedAxis = 1;
            }
            if (std::fabs(normal[2]) > std::fabs(normal[droppedAxis]))
            {
                droppedAxis = 2;
            }
            const int firstAxis = (droppedAxis + 1) % 3;
            const int secondAxis = (droppedAxis + 2) % 3;
            std::vector<Vector2<Real>> projected;
            projected.reserve(hole.vertices.size());
            for (int32_t index : hole.vertices)
            {
                projected.push_back({vertices[index][firstAxis],
                    vertices[index][secondAxis]});
            }
            Real signedArea = static_cast<Real>(0);
            for (size_t i = 0; i < projected.size(); ++i)
            {
                Vector2<Real> const& current = projected[i];
                Vector2<Real> const& next =
                    projected[(i + 1) % projected.size()];
                signedArea += current[0] * next[1] -
                    next[0] * current[1];
            }
            if (!(std::fabs(signedArea) > static_cast<Real>(0)))
            {
                return false;
            }
            if (signedArea < static_cast<Real>(0))
            {
                for (auto& point : projected)
                {
                    std::swap(point[0], point[1]);
                }
            }
            std::vector<std::array<int32_t, 3>> localTriangles;
            if (!TriangulateWithEC(projected, localTriangles))
            {
                return false;
            }
            for (auto const& triangle : localTriangles)
            {
                std::array<int32_t, 3> restored = {
                    hole.vertices[triangle[0]],
                    hole.vertices[triangle[1]],
                    hole.vertices[triangle[2]]
                };
                if (IsGeometricallyDegenerate(vertices, restored))
                {
                    triangles.clear();
                    return false;
                }
                triangles.push_back(restored);
            }
            return !triangles.empty();
        }

        enum class EarPriority { Angle, Compact };

        // Triangulate a hole working directly in 3D (no projection)
        // Ported from Geogram's ear cutting algorithm (triangulate_hole_ear_cutting)
        //
        // Each working-hole triple stores (v0, v1, v2) where:
        //   v0  = start of the boundary directed edge
        //   v1  = end of the boundary directed edge (== start of next edge)
        //   v2  = third vertex of the mesh face adjacent to edge (v0, v1)
        //
        // This mirrors geogram's trindex representation exactly.  For the initial
        // boundary edges v2 is looked up from the supplied edgeToThirdVert map
        // (built from all existing triangles in FillHoles).  After each ear clip
        // the newly created triangle (v0, v2_new, v1_ear) becomes the face adjacent
        // to the new boundary edge (v0, v2_new), so its third vertex is v1_ear —
        // matching geogram's  hole[best_i1] = T  update step exactly.
        static bool TriangulateHole3D(
            std::vector<Vector3<Real>> const& vertices,
            HoleBoundary const& hole,
            std::vector<std::array<int32_t, 3>>& triangles,
            std::unordered_map<int64_t, int32_t> const& edgeToThirdVert = {},
            TriangleValidator const& triangleValidator = {},
            EarPriority priority = EarPriority::Angle)
        {
            if (hole.vertices.size() < 3)
            {
                return false;
            }
            
            if (hole.vertices.size() == 3)
            {
                triangles.push_back({hole.vertices[0], hole.vertices[1], hole.vertices[2]});
                return true;
            }
            
            // EdgeTriple stores (v0, v1, v2): v0→v1 is the boundary edge, v2 is the
            // third vertex of the mesh face adjacent to that edge.  Matches geogram's
            // trindex(origin, next_boundary_vertex, interior_face_vertex).
            struct EdgeTriple
            {
                int32_t v0, v1, v2;
            };

            // Mutable map tracking the adjacent-face third vertex for each current
            // boundary edge.  Initialised from the caller-supplied map (existing mesh
            // faces) and updated as new fill triangles are created.
            std::unordered_map<int64_t, int32_t> adjThirdVert(edgeToThirdVert);

            std::vector<EdgeTriple> workingHole;
            workingHole.reserve(hole.vertices.size());
            
            size_t n = hole.vertices.size();
            for (size_t i = 0; i < n; ++i)
            {
                EdgeTriple et;
                et.v0 = hole.vertices[i];
                et.v1 = hole.vertices[(i + 1) % n];
                // Initialise v2 from the adjacent-face map (geogram approach).
                // Fall back to the next boundary vertex when no adjacent face is
                // recorded (should not occur for a well-formed manifold mesh, but
                // provides a safe approximation when the map is absent).
                auto it = adjThirdVert.find(EdgeKey(et.v0, et.v1));
                if (it != adjThirdVert.end())
                {
                    et.v2 = it->second;
                }
                else
                {
                    et.v2 = hole.vertices[(i + 2) % n];
                }
                workingHole.push_back(et);
            }
            
            // Ear cutting loop - select best ear at each iteration
            while (workingHole.size() > 3)
            {
                int32_t bestIdx = -1;
                Real bestScore = -std::numeric_limits<Real>::max();
                
                // Find best ear based on 3D geometric quality
                for (size_t i = 0; i < workingHole.size(); ++i)
                {
                    size_t nextIdx = (i + 1) % workingHole.size();
                    std::array<int32_t, 3> candidate = {
                        workingHole[i].v0,
                        workingHole[i].v1,
                        workingHole[nextIdx].v1
                    };
                    // A new diagonal must have room for both cap faces.
                    // Indexed adjacency alone would allow an existing edge.
                    if (OccupiedEdge(edgeToThirdVert, candidate[0], candidate[2]))
                    {
                        continue;
                    }
                    if (IsGeometricallyDegenerate(vertices, candidate))
                    {
                        continue;
                    }
                    if (triangleValidator &&
                        !triangleValidator(candidate, triangles))
                    {
                        continue;
                    }
                    Real score;
                    if (priority == EarPriority::Compact)
                    {
                        // Area divided by squared perimeter penalizes slivers.
                        auto const u = vertices[candidate[0]] - vertices[candidate[1]];
                        auto const v = vertices[candidate[2]] - vertices[candidate[1]];
                        Real perimeter = Length(u) + Length(v) + Length(u - v);
                        score = Length(Cross(u, v)) / (perimeter * perimeter);
                    }
                    else
                    {
                        score = ComputeEarScore3D(vertices, workingHole[i], workingHole[nextIdx]);
                    }
                    if (score > bestScore)
                    {
                        bestScore = score;
                        bestIdx = static_cast<int32_t>(i);
                    }
                }
                
                if (bestIdx < 0)
                {
                    return false; // Failed to find valid ear
                }
                
                size_t nextIdx = (static_cast<size_t>(bestIdx) + 1) % workingHole.size();
                
                // Create triangle from best ear (matches geogram's trindex T)
                EdgeTriple const& t1 = workingHole[bestIdx];
                EdgeTriple const& t2 = workingHole[nextIdx];
                // Follow the hole boundary through the clipped vertex.  The
                // final triangle below uses this same winding, and the new
                // diagonal then opposes the adjacent fill triangle.
                triangles.push_back({t1.v0, t1.v1, t2.v1});
                
                // Update working hole by replacing the clipped position with the
                // merged triple, then removing the now-redundant successor triple.
                //
                // After clipping ear vertex t1.v1:
                //   - New boundary edge is (t1.v0, t2.v1)
                //   - The new face adjacent to this edge is the triangle just created:
                //     (t1.v0, t1.v1, t2.v1) — so its third vertex is t1.v1.
                // This matches geogram's:  hole[best_i1] = T  where T carries
                //   indices = (T1[0], T2[1], T1[1]).
                EdgeTriple merged;
                merged.v0 = t1.v0;
                merged.v1 = t2.v1;
                merged.v2 = t1.v1;  // third vertex of newly created adjacent face

                // Record new edge in the map so subsequent iterations see the
                // updated adjacent face when scoring ears at this boundary edge.
                adjThirdVert[EdgeKey(merged.v0, merged.v1)] = merged.v2;
                
                workingHole[bestIdx] = merged;
                workingHole.erase(workingHole.begin() + static_cast<std::ptrdiff_t>(nextIdx));
            }
            
            // Add final triangle
            if (workingHole.size() == 3)
            {
                std::array<int32_t, 3> finalTriangle = {
                    workingHole[0].v0,
                    workingHole[1].v0,
                    workingHole[2].v0
                };
                if (IsGeometricallyDegenerate(vertices, finalTriangle))
                {
                    return false;
                }
                if (triangleValidator &&
                    !triangleValidator(finalTriangle, triangles))
                {
                    return false;
                }
                triangles.push_back(finalTriangle);
            }
            
            return true;
        }

        struct CompactPatch
        {
            Real cost = std::numeric_limits<Real>::infinity();
            std::vector<std::array<int32_t, 3>> faces;
        };
        using PatchTable = std::vector<std::vector<CompactPatch>>;

        // The first spoke can be anywhere. Find the cheapest sequence of
        // sectors covering the rim exactly once, then assemble its faces.
        static CompactPatch BestSectorCycle(PatchTable const& sectors)
        {
            size_t const n = sectors.size();
            CompactPatch best;
            std::vector<Real> cost(n + 1);
            std::vector<size_t> prev(n + 1);
            for (size_t start = 0; start < n; ++start)
            {
                cost[0] = 0;
                for (size_t b = 1; b <= n; ++b)
                {
                    cost[b] = std::numeric_limits<Real>::infinity();
                    for (size_t a = 0; a < b; ++a)
                    {
                        Real const sum = cost[a] + sectors[(start + a) % n][(start + b) % n].cost;
                        if (sum < cost[b])
                        {
                            cost[b] = sum;
                            prev[b] = a;
                        }
                    }
                }
                if (cost[n] >= best.cost)
                    continue;
                best.cost = cost[n];
                best.faces.clear();
                for (size_t b = n; b > 0; b = prev[b])
                {
                    auto const& faces = sectors[(start + prev[b]) % n][(start + b) % n].faces;
                    best.faces.insert(best.faces.end(), faces.begin(), faces.end());
                }
            }
            return best;
        }

        using Triangle = std::array<int32_t, 3>;
        using EdgeMap = std::unordered_map<int64_t, int32_t>;
        static constexpr size_t maxSearchEdges = 48;
        enum class CompactMode { Axial, Smooth };
        enum class CapDecision { Retry, Accept, Decline };

        static Vector3<Real> FaceNormal(std::vector<Vector3<Real>> const& vertices,
            Triangle const& face)
        {
            auto const& a = vertices[face[0]];
            auto normal = Cross(vertices[face[1]] - a, vertices[face[2]] - a);
            Normalize(normal);
            return normal;
        }

        // A rigid frame from three non-collinear vertices determines two
        // possible isometries. Both must be considered when testing uniqueness.
        struct RimFrame
        {
            Vector3<Real> origin, x, y, z;

            bool Set(Vector3<Real> const& a, Vector3<Real> const& b,
                Vector3<Real> const& c)
            {
                // Center the fit on the diameter so swapping its endpoints
                // does not change which end absorbs coordinate roundoff.
                x = b - a;
                origin = a + x / Real(2);
                z = Cross(x, c - a);
                if (!(Normalize(x) > 0 && Normalize(z) > 0))
                    return false;
                y = Cross(z, x);
                return true;
            }

            Vector3<Real> Map(Vector3<Real> const& point, RimFrame const& to, Real sign) const
            {
                auto d = point - origin;
                return to.origin + Dot(x, d) * to.x + Dot(y, d) * to.y + (sign * Dot(z, d)) * to.z;
            }
        };

        struct RimMatch
        {
            RimFrame source, target;
            Real sign = 1;
            Real tolerance = 0;
            std::vector<int32_t> image;

            Vector3<Real> Inverse(Vector3<Real> const& point) const
            {
                return target.Map(point, source, sign);
            }
        };

        static bool MapRing(std::vector<Vector3<Real>> const& vertices,
            std::vector<int32_t> const& rim, EdgeMap const& edges,
            std::vector<unsigned char> const& flags, RimMatch const& match,
            RimFrame const& frame, Real sign, size_t& budget, std::vector<int32_t>& image)
        {
            image.clear();
            size_t const n = rim.size(), originalCount = flags.size();
            Real const tolerance = match.tolerance;
            size_t moved = 0;
            for (auto index : rim)
            {
                if (budget < originalCount)
                {
                    budget = 0;
                    return false;
                }
                budget -= originalCount;
                auto const point = match.source.Map(vertices[index], frame, sign);
                int32_t nearest = -1;
                Real best = tolerance * tolerance;
                for (size_t q = 0; q < originalCount; ++q)
                {
                    if (!flags[q])
                        continue;
                    auto d = vertices[q] - point;
                    Real const squared = Dot(d, d);
                    if (squared < best)
                    {
                        best = squared;
                        nearest = static_cast<int32_t>(q);
                    }
                }
                if (nearest < 0 || std::find(image.begin(), image.end(), nearest) != image.end())
                    break;
                if (!image.empty() && (!edges.count(EdgeKey(image.back(), nearest)) ||
                    !edges.count(EdgeKey(nearest, image.back()))))
                    break;
                image.push_back(nearest);
                if (nearest != index)
                    ++moved;
            }
            // Require at least a triangle's worth of independent matches.
            return image.size() == n && moved >= 3 &&
                edges.count(EdgeKey(image.back(), image.front())) &&
                edges.count(EdgeKey(image.front(), image.back()));
        }

        // Match the complete ring before examining the patch on either side.
        // A second match, even one with a different exterior, is ambiguous.
        static bool FindRimMatch(std::vector<Vector3<Real>> const& vertices,
            std::vector<int32_t> const& rim, EdgeMap const& edges, size_t originalCount,
            size_t& budget, RimMatch& match)
        {
            size_t const n = rim.size();
            if (edges.size() > budget || originalCount > budget - edges.size())
                return false;
            budget -= edges.size() + originalCount;

            // Use a diameter and the point farthest from that line to keep
            // the registration insensitive to short or nearly parallel edges.
            size_t first = 0;
            int32_t b = rim.front(), c = rim.front();
            Real span = 0, spread = 0, radius = 0;
            Vector3<Real> center{};
            for (size_t i = 0; i < n; ++i)
            {
                center += vertices[rim[i]];
                for (size_t j = i + 1; j < n; ++j)
                {
                    Real const distance = Length(vertices[rim[j]] - vertices[rim[i]]);
                    if (distance > span)
                    {
                        first = i;
                        b = rim[j];
                        span = distance;
                    }
                }
            }
            auto const& a = vertices[rim[first]];
            center /= static_cast<Real>(n);
            for (auto index : rim)
            {
                radius = std::max(radius, Length(vertices[index] - center));
                Real const area = Length(Cross(vertices[b] - a, vertices[index] - a));
                if (area > spread)
                {
                    c = index;
                    spread = area;
                }
            }

            // Allow small differences from tessellation and coordinate rounding.
            constexpr Real relativeTolerance = static_cast<Real>(0.001);
            Real const tolerance = relativeTolerance * radius;
            if (!(spread > span * tolerance) || !match.source.Set(a, vertices[b], vertices[c]))
                return false;
            match.tolerance = tolerance;

            // Both incident edges must exist at the anchor of a two-sided
            // donor loop. This avoids an all-pairs distance scan on most meshes.
            Real const left = Length(vertices[rim[(first + n - 1) % n]] - a);
            Real const right = Length(vertices[rim[(first + 1) % n]] - a);
            enum { Live = 1, Left = 2, Right = 4 };
            std::vector<unsigned char> flags(originalCount, 0);
            for (auto const& edge : edges)
            {
                auto i = static_cast<int32_t>(edge.first >> 32);
                auto j = static_cast<int32_t>(static_cast<uint32_t>(edge.first));
                Real const len = Length(vertices[i] - vertices[j]);
                flags[i] |= Live;
                if (std::abs(len - left) <= 2 * tolerance)
                    flags[i] |= Left;
                if (std::abs(len - right) <= 2 * tolerance)
                    flags[i] |= Right;
            }

            Real const ac = Length(vertices[c] - a), bc = Length(vertices[c] - vertices[b]);
            std::vector<int32_t> far, third, image;
            for (size_t i = 0; i < originalCount; ++i)
            {
                if (flags[i] != (Live | Left | Right))
                    continue;
                if (budget < originalCount)
                    return false;
                budget -= originalCount;
                far.clear();
                third.clear();
                for (size_t j = 0; j < originalCount; ++j)
                {
                    if (!flags[j])
                        continue;
                    Real const d = Length(vertices[i] - vertices[j]);
                    if (std::abs(d - span) < tolerance)
                        far.push_back(static_cast<int32_t>(j));
                    if (std::abs(d - ac) < tolerance)
                        third.push_back(static_cast<int32_t>(j));
                }
                for (auto j : far)
                {
                    for (auto k : third)
                    {
                        if (!budget)
                            return false;
                        --budget;
                        if (std::abs(Length(vertices[j] - vertices[k]) - bc) >= tolerance)
                            continue;
                        RimFrame frame;
                        if (!frame.Set(vertices[i], vertices[j], vertices[k]))
                            continue;
                        for (Real sign : { Real(-1), Real(1) })
                        {
                            if (!MapRing(vertices, rim, edges, flags, match, frame, sign, budget, image))
                            {
                                if (!budget)
                                    return false;
                                continue;
                            }
                            if (!match.image.empty())
                                return false;
                            match.image = image;
                            match.target = frame;
                            match.sign = sign;
                        }
                    }
                }
            }
            return !match.image.empty();
        }

        static bool TransferPatch(std::vector<Vector3<Real>>& vertices,
            std::vector<int32_t> const& rim, EdgeMap const& edges,
            RimMatch const& match, std::vector<Triangle>& triangles)
        {
            // Check the entire exterior collar, including the third vertices.
            // Parallel normals alone can match unrelated details on a flat face.
            // Limit the discrepancy in exterior normals to one degree.
            Real const alignment = std::cos(std::acos(Real(-1)) / 180);
            std::unordered_set<int64_t> boundary, seen;
            std::unordered_map<int32_t, int32_t> back;
            std::vector<std::pair<int32_t, int32_t>> pending;
            size_t const n = rim.size();
            for (size_t i = 0; i < n; ++i)
            {
                size_t const j = (i + 1) % n;
                auto a = rim[i], b = rim[j];
                auto x = match.image[i], y = match.image[j];
                back.emplace(x, a);
                if (match.sign < 0)
                    std::swap(x, y);
                auto const original = edges.find(EdgeKey(a, b));
                if (original == edges.end())
                    return false;
                auto const other = match.Inverse(vertices[edges.at(EdgeKey(x, y))]);
                if (!(Length(other - vertices[original->second]) <= match.tolerance))
                    return false;
                auto normal = Cross(vertices[b] - vertices[a], other - vertices[a]);
                Normalize(normal);
                if (!(Dot(normal, FaceNormal(vertices, { a, b, original->second })) >= alignment))
                    return false;
                boundary.insert(EdgeKey(y, x));
                if (i == 0)
                    pending.emplace_back(y, x);
            }

            // Traverse the donor disk without crossing the matched loop. All
            // interior points are new. Only the original rim may be reused.
            // A loop can enclose almost the whole mesh on the wrong side.
            // Bound both the copied detail and the cost of collision checks.
            constexpr size_t maxPatchFaces = 256;
            auto const start = vertices.size();
            while (!pending.empty())
            {
                auto [a, b] = pending.back();
                pending.pop_back();
                if (seen.count(EdgeKey(a, b)))
                    continue;
                auto const next = edges.find(EdgeKey(a, b));
                if (next == edges.end() || triangles.size() >= maxPatchFaces)
                    return false;
                Triangle const donor{ a, b, next->second };
                Triangle face;
                for (size_t i = 0; i < donor.size(); ++i)
                {
                    auto u = donor[i], v = donor[(i + 1) % donor.size()];
                    auto const key = EdgeKey(u, v);
                    if (!seen.insert(key).second)
                        return false;
                    if (!boundary.count(key))
                        pending.emplace_back(v, u);
                    auto mapped = back.find(u);
                    if (mapped == back.end())
                    {
                        if (std::find(rim.begin(), rim.end(), u) != rim.end() ||
                            vertices.size() >= static_cast<size_t>(std::numeric_limits<int32_t>::max()))
                            return false;
                        mapped = back.emplace(u, static_cast<int32_t>(vertices.size())).first;
                        vertices.push_back(match.Inverse(vertices[u]));
                    }
                    face[i] = mapped->second;
                }
                // A sharp feature may already have thin faces. Keep at least
                // half the projected donor area when snapping to the rim.
                auto const p = match.Inverse(vertices[donor[0]]);
                auto const normal = Cross(match.Inverse(vertices[donor[1]]) - p,
                    match.Inverse(vertices[donor[2]]) - p);
                auto const snapped = Cross(vertices[face[1]] - vertices[face[0]],
                    vertices[face[2]] - vertices[face[0]]);
                constexpr Real minAreaFraction = static_cast<Real>(0.5);
                if (IsGeometricallyDegenerate(vertices, face) ||
                    !(Dot(normal, snapped) >= minAreaFraction * Dot(normal, normal)))
                    return false;
                // FillHoles reverses every cap on insertion.
                if (match.sign > 0)
                    std::swap(face[1], face[2]);
                triangles.push_back(face);
            }
            for (auto edge : boundary)
                if (!seen.count(edge))
                    return false;
            return triangles.size() == 2 * (vertices.size() - start) + n - 2;
        }

        // Reject folds before they displace a compatible interval in the table.
        // Each child ends with the triangle incident to its closing chord.
        static bool CompatibleExtension(std::vector<Vector3<Real>> const& vertices,
            Triangle const& face, CompactPatch const& left, CompactPatch const& right,
            EdgeMap const& edges)
        {
            auto const normal = FaceNormal(vertices, face);
            for (auto child : { &left, &right })
            {
                if (!child->faces.empty() &&
                    Dot(normal, FaceNormal(vertices, child->faces.back())) < 0)
                    return false;
            }
            for (size_t i = 0; i < face.size(); ++i)
            {
                auto a = face[i], b = face[(i + 1) % face.size()];
                auto adjacent = edges.find(EdgeKey(a, b));
                // FillHoles reverses the cap on output. Reverse the existing
                // face here so that both normals use the same convention.
                if (adjacent != edges.end() &&
                    Dot(normal, FaceNormal(vertices, { b, a, adjacent->second })) < 0)
                    return false;
            }
            return true;
        }

        static CapDecision CheckSmoothCap(std::vector<Vector3<Real>> const& vertices,
            std::vector<Triangle> const& faces, EdgeMap const& edges)
        {
            // Require a length-weighted mean rim alignment of cos(30 degrees).
            // A coherent cap with a local bend over 60 degrees or an angle
            // under 3 degrees is grounds to decline the opening. Searching
            // past it can produce a smoother but more displaced surface.
            Real const meanAlignment = std::sqrt(static_cast<Real>(0.75));
            constexpr Real minAlignment = static_cast<Real>(0.5);
            Real const minSine = std::sin(std::acos(static_cast<Real>(-1)) / 60);
            Real perimeter = 0, alignment = 0;
            bool poorShape = false;
            std::unordered_map<int64_t, Vector3<Real>> normals;
            for (auto const& face : faces)
            {
                auto const normal = FaceNormal(vertices, face);
                for (size_t i = 0; i < face.size(); ++i)
                {
                    auto a = face[i], b = face[(i + 1) % face.size()];
                    auto const u = vertices[b] - vertices[a];
                    auto const v = vertices[face[(i + 2) % face.size()]] - vertices[a];
                    Real const length = Length(u);
                    if (Length(Cross(u, v)) < minSine * length * Length(v))
                        poorShape = true;

                    auto adjacent = edges.find(EdgeKey(a, b));
                    if (adjacent != edges.end())
                    {
                        Real const cosine = Dot(normal, FaceNormal(vertices, { b, a, adjacent->second }));
                        perimeter += length;
                        alignment += length * cosine;
                        if (cosine < minAlignment)
                            poorShape = true;
                        continue;
                    }

                    // Adjacent sectors meet only after selecting a full cycle.
                    auto other = normals.find(EdgeKey(b, a));
                    if (other == normals.end())
                    {
                        normals.emplace(EdgeKey(a, b), normal);
                        continue;
                    }
                    Real const cosine = Dot(normal, other->second);
                    if (cosine < 0)
                        return CapDecision::Retry;
                    if (cosine < minAlignment)
                        poorShape = true;
                    normals.erase(other);
                }
            }
            if (!normals.empty() || !(perimeter > 0 && alignment >= meanAlignment * perimeter))
                return CapDecision::Retry;
            return poorShape ? CapDecision::Decline : CapDecision::Accept;
        }

        // Keep offsets in model units so the axial pass retains its original
        // rounding. The smooth pass retries those positions, then
        // samples three rings inside the same displacement and depth limits.
        static std::vector<Vector3<Real>> CompactOffsets(CompactMode mode,
            Vector3<Real> const& normal, Vector3<Real> const& reference,
            Real radius, Real low, Real high)
        {
            Real const maxDistance = static_cast<Real>(0.5) * radius;
            low = std::max(low, -maxDistance);
            high = std::min(high, maxDistance);
            std::vector<Vector3<Real>> offsets;
            auto addHeight = [&](Real height)
            {
                if (height >= low && height <= high)
                    offsets.push_back(height * normal);
            };
            constexpr double axial[] = { 0, -0.02, 0.02, -0.05, 0.05, -0.1, 0.1,
                -0.2, 0.2, -0.35, 0.35, -0.5, 0.5 };
            for (double height : axial)
                addHeight(static_cast<Real>(height) * radius);
            if (mode == CompactMode::Axial)
                return offsets;

            addHeight(low);
            addHeight(high);
            constexpr int halfSteps = 20;
            for (int i = 1; i < halfSteps; ++i)
            {
                Real const h = maxDistance * i / halfSteps;
                addHeight(-h);
                addHeight(h);
            }

            auto x = Cross(normal, reference);
            if (!(Normalize(x) > 0))
                return offsets;
            auto const y = Cross(normal, x);
            constexpr size_t directions = 12;
            Real const step = 2 * std::acos(static_cast<Real>(-1)) / directions;
            std::array<Vector3<Real>, directions> spokes;
            for (size_t i = 0; i < directions; ++i)
            {
                Real const angle = step * static_cast<Real>(i);
                spokes[i] = std::cos(angle) * x + std::sin(angle) * y;
            }

            constexpr int rings = 3;
            constexpr int levels = 3;
            Real const spacing = static_cast<Real>(0.1) * radius;
            for (int i = 1; i <= rings; ++i)
            {
                Real const r = maxDistance * i / (rings + 1);
                Real const bound = std::sqrt(maxDistance * maxDistance - r * r);
                Real const bottom = std::max(low, -bound);
                Real const top = std::min(high, bound);
                auto addRing = [&](Real h)
                {
                    for (auto const& spoke : spokes)
                        offsets.push_back(h * normal + r * spoke);
                };
                addRing(bottom);
                for (int level = -levels; level <= levels; ++level)
                {
                    Real const h = spacing * level;
                    if (h > bottom && h < top)
                        addRing(h);
                }
                if (top > bottom)
                    addRing(top);
            }
            return offsets;
        }

        // Greedy clipping can strand a valid opening behind an earlier ear.
        // Bound the cubic search to small rims. It keeps one triangulation per
        // interval and may decline a hole when those choices conflict.
        static bool TriangulateCompact(
            std::vector<Vector3<Real>>& vertices,
            HoleBoundary const& hole,
            std::vector<std::array<int32_t, 3>>& triangles,
            std::unordered_map<int64_t, int32_t> const& edgeToThirdVert,
            TriangleValidator const& validator, CompactMode mode)
        {
            auto const& rim = hole.vertices;
            size_t const n = rim.size();
            if (n > maxSearchEdges)
                return false;

            Vector3<Real> center{};
            for (auto index : rim)
                center += vertices[index];
            center /= static_cast<Real>(n);

            // A folded rim can trace two sides of a thin wall. A shortcut
            // across it can be intersection-free yet lose most of the surface.
            // Require at least half the fan and cap area to survive projection
            // onto the plane perpendicular to the rim's net area vector.
            Vector3<Real> normal{};
            Real radius = 0, twiceFanArea = 0;
            for (size_t i = 0; i < n; ++i)
            {
                auto const a = vertices[rim[i]] - center;
                auto const b = vertices[rim[(i + 1) % n]] - center;
                radius = std::max(radius, Length(a));
                auto const cross = Cross(a, b);
                normal += cross;
                twiceFanArea += Length(cross);
            }
            Real const twiceProjectedArea = Normalize(normal);
            constexpr Real minProjection = static_cast<Real>(0.5);
            if (!(twiceProjectedArea > 0 && twiceProjectedArea >= minProjection * twiceFanArea))
                return false;

            using Patch = CompactPatch;
            auto const extend = [&](Patch& best, Patch const& left, Patch const& right,
                Triangle const& face)
            {
                Real cost = left.cost + right.cost;
                if (!(cost < best.cost))
                    return;

                auto const a = vertices[face[1]] - vertices[face[0]];
                auto const b = vertices[face[2]] - vertices[face[0]];
                Real const aa = Dot(a, a), bb = Dot(b, b), cc = Dot(a - b, a - b);
                Real const area = Length(Cross(a, b));
                // The shortest altitude must be at least 1/64 of the longest
                // edge. Minimize the scale-independent inverse shape quality.
                constexpr Real maxAspect = 64;
                if (!(maxAspect * area > std::max({ aa, bb, cc })))
                    return;
                cost += (aa + bb + cc) / area;
                if (!(cost < best.cost))
                    return;
                if (mode == CompactMode::Smooth &&
                    !CompatibleExtension(vertices, face, left, right, edgeToThirdVert))
                    return;
                if (!validator(face, {}))
                    return;

                best.cost = cost;
                best.faces = left.faces;
                best.faces.insert(best.faces.end(), right.faces.begin(), right.faces.end());
                best.faces.push_back(face);
            };
            auto const accept = [&](Patch const& patch)
            {
                if (patch.faces.empty() ||
                    minProjection * ComputeTriangulationArea(vertices, patch.faces) >
                        twiceProjectedArea / 2)
                    return CapDecision::Retry;
                // The two subpatches were checked independently against the
                // old surface. Recheck the assembled cap for internal contacts.
                triangles.clear();
                for (auto const& face : patch.faces)
                {
                    if (!validator(face, triangles))
                    {
                        triangles.clear();
                        return CapDecision::Retry;
                    }
                    triangles.push_back(face);
                }
                if (mode == CompactMode::Axial)
                    return CapDecision::Accept;
                auto const decision = CheckSmoothCap(vertices, triangles, edgeToThirdVert);
                if (decision != CapDecision::Accept)
                    triangles.clear();
                return decision;
            };

            // A directed interval i..j ends in a chord. Split it at the third
            // vertex of the triangle incident to that chord. Both resulting
            // intervals are shorter, including when the interval wraps.
            PatchTable spans(n, std::vector<Patch>(n));
            for (size_t i = 0; i < n; ++i)
                spans[i][(i + 1) % n].cost = 0;
            for (size_t length = 2; length < n; ++length)
            {
                for (size_t i = 0; i < n; ++i)
                {
                    size_t const j = (i + length) % n;
                    if (length + 1 < n && OccupiedEdge(edgeToThirdVert, rim[i], rim[j]))
                        continue;
                    for (size_t offset = 1; offset < length; ++offset)
                    {
                        size_t const k = (i + offset) % n;
                        extend(spans[i][j], spans[i][k], spans[k][j],
                            { rim[i], rim[k], rim[j] });
                    }
                }
            }
            auto const boundary = accept(spans[0][n - 1]);
            if (boundary != CapDecision::Retry)
                return boundary == CapDecision::Accept;

            // Connect a subset of the rim to a single interior point. Each
            // sector consists of one spoke triangle and the previously solved
            // interval outside its chord. Try the outward side first because
            // FillHoles reverses the boundary winding on output.
            if (vertices.size() >= static_cast<size_t>(std::numeric_limits<int32_t>::max()))
                return false;
            // A planar opening gives no reason to route a cap around an
            // obstacle. Extrapolate at most one rim depth beyond either
            // extreme and never more than half a radius from the centroid.
            Real low = 0, high = 0;
            for (auto index : rim)
            {
                Real const h = Dot(vertices[index] - center, normal);
                low = std::min(low, h);
                high = std::max(high, h);
            }
            Real const depth = high - low;
            int32_t const apex = static_cast<int32_t>(vertices.size());
            auto const offsets = CompactOffsets(mode, normal, vertices[rim.front()] - center,
                radius, low - depth, high + depth);
            vertices.push_back(center);
            PatchTable sectors(n, std::vector<Patch>(n));
            for (auto const& offset : offsets)
            {
                vertices.back() = center + offset;
                Patch const empty{ 0, {} };
                for (size_t i = 0; i < n; ++i)
                {
                    for (size_t length = 1; length + 1 < n; ++length)
                    {
                        size_t const j = (i + length) % n;
                        auto& sector = sectors[i][j];
                        sector.cost = std::numeric_limits<Real>::infinity();
                        sector.faces.clear();
                        extend(sector, spans[i][j], empty, { rim[i], rim[j], apex });
                    }
                }

                auto const decision = accept(BestSectorCycle(sectors));
                if (decision == CapDecision::Accept)
                    return true;
                if (decision == CapDecision::Decline)
                    break;
            }
            vertices.pop_back();
            return false;
        }

        static bool TriangulateClippedFan(
            std::vector<Vector3<Real>>& vertices,
            HoleBoundary const& hole,
            std::vector<std::array<int32_t, 3>>& newTriangles,
            std::unordered_map<int64_t, int32_t> const& edgeToThirdVert,
            TriangleValidator const& validator)
        {
            // Try the normal ear order first. If a sharp fold blocks
            // that path, prefer compact ears independent of scale.
            for (auto priority : {EarPriority::Angle, EarPriority::Compact})
            {
                // A stalled triangulation still provides a prefix of
                // validated ears. Try a fan on each smaller opening.
                std::vector<std::array<int32_t, 3>> ears;
                TriangulateHole3D(vertices, hole, ears, edgeToThirdVert, validator, priority);
                newTriangles.clear();
                HoleBoundary remainder = hole;
                auto& rim = remainder.vertices;
                for (auto const& ear : ears)
                {
                    if (rim.size() <= 3)
                    {
                        break;
                    }
                    auto tip = std::find(rim.begin(), rim.end(), ear[1]);
                    if (tip == rim.end())
                    {
                        break;
                    }
                    rim.erase(tip);
                    newTriangles.push_back(ear);
                    if (TriangulateHoleSteinerFan(vertices, remainder,
                        newTriangles, validator))
                    {
                        return true;
                    }
                }
            }
            newTriangles.clear();
            return false;
        }

        // A non-planar boundary can have no collision-free triangulation using
        // boundary diagonals alone.  Add one bounded interior candidate and
        // join it to each directed boundary edge.  The caller's validator and
        // final mesh certification remain responsible for proving that the fan
        // is geometrically admissible.
        static bool TriangulateHoleSteinerFan(
            std::vector<Vector3<Real>>& vertices,
            HoleBoundary const& hole,
            std::vector<std::array<int32_t, 3>>& triangles,
            TriangleValidator const& triangleValidator = {})
        {
            if (hole.vertices.size() < 3)
            {
                return false;
            }

            Vector3<Real> center{};
            Vector3<Real> normal{};
            Vector3<Real> minimum = vertices[hole.vertices[0]];
            Vector3<Real> maximum = minimum;
            for (int32_t index : hole.vertices)
            {
                center += vertices[index];
                for (int axis = 0; axis < 3; ++axis)
                {
                    minimum[axis] = std::min(minimum[axis],
                        vertices[index][axis]);
                    maximum[axis] = std::max(maximum[axis],
                        vertices[index][axis]);
                }
            }
            for (size_t index = 0; index < hole.vertices.size(); ++index)
            {
                Vector3<Real> const& current =
                    vertices[hole.vertices[index]];
                Vector3<Real> const& next = vertices[hole.vertices[
                    (index + 1) % hole.vertices.size()]];
                normal[0] += (current[1] - next[1]) *
                    (current[2] + next[2]);
                normal[1] += (current[2] - next[2]) *
                    (current[0] + next[0]);
                normal[2] += (current[0] - next[0]) *
                    (current[1] + next[1]);
            }
            center /= static_cast<Real>(hole.vertices.size());
            for (int axis = 0; axis < 3; ++axis)
            {
                if (!std::isfinite(center[axis]))
                {
                    return false;
                }
            }

            size_t const vertexStart = vertices.size();
            int32_t const centerIndex = static_cast<int32_t>(vertexStart);
            if (static_cast<size_t>(centerIndex) != vertexStart)
            {
                return false;
            }

            Real const normalLength = Length(normal);
            Real const scale = Length(maximum - minimum);
            std::vector<Real> offsets = {static_cast<Real>(0)};
            if (triangleValidator && normalLength > static_cast<Real>(0) &&
                scale > static_cast<Real>(0))
            {
                normal /= normalLength;
                Real const fractions[] = {
                    static_cast<Real>(1e-8), static_cast<Real>(1e-7),
                    static_cast<Real>(1e-6), static_cast<Real>(1e-5),
                    static_cast<Real>(1e-4), static_cast<Real>(1e-3),
                    static_cast<Real>(1e-2)
                };
                for (Real fraction : fractions)
                {
                    offsets.push_back(fraction);
                    offsets.push_back(-fraction);
                }
            }

            size_t const firstFanTriangle = triangles.size();
            triangles.reserve(firstFanTriangle + hole.vertices.size());
            for (Real offset : offsets)
            {
                vertices.resize(vertexStart);
                vertices.push_back(center + offset * scale * normal);
                triangles.resize(firstFanTriangle);
                bool valid = true;
                for (size_t index = 0; index < hole.vertices.size(); ++index)
                {
                    std::array<int32_t, 3> candidate = {
                        hole.vertices[index],
                        hole.vertices[(index + 1) % hole.vertices.size()],
                        centerIndex
                    };
                    if (IsGeometricallyDegenerate(vertices, candidate) ||
                        (triangleValidator &&
                        !triangleValidator(candidate, triangles)))
                    {
                        valid = false;
                        break;
                    }
                    triangles.push_back(candidate);
                }
                if (valid)
                {
                    return true;
                }
            }
            triangles.resize(firstFanTriangle);
            vertices.resize(vertexStart);
            return false;
        }

        static bool IsGeometricallyDegenerate(
            std::vector<Vector3<Real>> const& vertices,
            std::array<int32_t, 3> const& triangle)
        {
            Vector3<Real> const& p0 = vertices[triangle[0]];
            Vector3<Real> const& p1 = vertices[triangle[1]];
            Vector3<Real> const& p2 = vertices[triangle[2]];
            Vector3<Real> e01 = p1 - p0;
            Vector3<Real> e02 = p2 - p0;
            Vector3<Real> e12 = p2 - p1;
            Real longestSquared = std::max(Dot(e01, e01),
                std::max(Dot(e02, e02), Dot(e12, e12)));
            if (!(longestSquared > static_cast<Real>(0)))
            {
                return true;
            }
            Real doubledArea = Length(Cross(e01, e02));
            return !(doubledArea > static_cast<Real>(64) *
                std::numeric_limits<Real>::epsilon() * longestSquared);
        }
        
        // Compute ear quality score in 3D (ported from Geogram)
        // Higher score = better triangle
        template <typename EdgeTriple>
        static Real ComputeEarScore3D(
            std::vector<Vector3<Real>> const& vertices,
            EdgeTriple const& t1,
            EdgeTriple const& t2)
        {
            // Get triangle vertices
            Vector3<Real> const& p10 = vertices[t1.v0];
            Vector3<Real> const& p11 = vertices[t1.v1];
            Vector3<Real> const& p12 = vertices[t1.v2];
            Vector3<Real> const& p20 = vertices[t2.v0];
            Vector3<Real> const& p21 = vertices[t2.v1];
            Vector3<Real> const& p22 = vertices[t2.v2];
            
            // Compute averaged normal
            Vector3<Real> n1 = Cross(p11 - p10, p12 - p10);
            Vector3<Real> n2 = Cross(p21 - p20, p22 - p20);
            Vector3<Real> n = n1 + n2;
            
            Real nlen = Length(n);
            if (nlen < static_cast<Real>(1e-10))
            {
                return -std::numeric_limits<Real>::max(); // Degenerate
            }
            n /= nlen;
            
            // Compute edge directions
            Vector3<Real> a = p11 - p10;
            Vector3<Real> b = p21 - p20;
            
            Real alen = Length(a);
            Real blen = Length(b);
            
            if (alen < static_cast<Real>(1e-10) || blen < static_cast<Real>(1e-10))
            {
                return -std::numeric_limits<Real>::max(); // Degenerate edge
            }
            
            a /= alen;
            b /= blen;
            
            // Score based on angle between edges
            // Prefer ears that maintain smooth transitions
            Vector3<Real> axb = Cross(a, b);
            Real score = -std::atan2(Dot(n, axb), Dot(a, b));
            
            return score;
        }


        // Triangulate using GTE's Ear Clipping
        // (private: used internally by TriangulateHoleLSCM after mapping to 2D)
        static bool TriangulateWithEC(
            std::vector<Vector2<Real>> const& points2D,
            std::vector<std::array<int32_t, 3>>& triangles)
        {
            try
            {
                // Use BSNumber for exact arithmetic (recommended for robustness)
                using ComputeType = BSNumber<UIntegerFP32<70>>;
                
                TriangulateEC<Real, ComputeType> triangulator(points2D);
                triangulator();  // Triangulate simple polygon
                
                triangles = triangulator.GetTriangles();
                return !triangles.empty();
            }
            catch (...)
            {
                // Fall back to floating-point if exact arithmetic fails
                try
                {
                    TriangulateEC<Real, Real> triangulator(points2D);
                    triangulator();
                    triangles = triangulator.GetTriangles();
                    return !triangles.empty();
                }
                catch (...)
                {
                    return false;
                }
            }
        }

        // Compute total area of triangulation.
        static Real ComputeTriangulationArea(
            std::vector<Vector3<Real>> const& vertices,
            std::vector<std::array<int32_t, 3>> const& triangles)
        {
            Real totalArea = static_cast<Real>(0);

            for (auto const& tri : triangles)
            {
                Vector3<Real> const& p0 = vertices[tri[0]];
                Vector3<Real> const& p1 = vertices[tri[1]];
                Vector3<Real> const& p2 = vertices[tri[2]];

                Vector3<Real> edge1 = p1 - p0;
                Vector3<Real> edge2 = p2 - p0;
                Vector3<Real> normal = Cross(edge1, edge2);

                totalArea += Length(normal) * static_cast<Real>(0.5);
            }

            return totalArea;
        }
    };
}
