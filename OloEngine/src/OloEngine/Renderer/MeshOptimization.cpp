#include "OloEnginePCH.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/Vertex.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Animation/MorphTargets/MorphTarget.h"
#include "OloEngine/Animation/MorphTargets/MorphTargetSet.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace OloEngine::MeshOptimization
{
    namespace
    {
        // Options for every attribute-aware simplification. ErrorClamped (meshoptimizer 1.3)
        // keeps attribute error on the position error's scale: without it a step across sharp
        // normals or UV wedges reports an error far above its geometric deviation, so a target
        // error rejects collapses the silhouette would never show and the error-bounded chain
        // drops levels it could keep. Upstream recommends it for all attribute-aware use.
        constexpr u32 kAttributeSimplifyOptions = meshopt_SimplifySparse | meshopt_SimplifyErrorClamped;

        // Position-weld an index buffer for the simplifier (issue #653).
        //
        // meshoptimizer derives edge adjacency from shared vertex INDICES, not shared positions.
        // A mesh whose co-located vertices carry distinct indices — what Assimp produces for any
        // source imported WITHOUT normals (aiProcess_GenNormals synthesises flat per-face normals
        // that split every vertex; JoinIdenticalVertices then cannot re-merge them) — is a
        // disconnected triangle soup to the simplifier: every internal edge is a spurious
        // one-sided border, and on a closed surface nothing can collapse. Remapping each index to
        // its canonical per-position representative reconnects the topology.
        //
        // The weld key is position AND texture coordinate, not position alone. A flat-normal
        // split shares its UVs, so it still welds; a UV seam does not, so its two sides keep
        // distinct indices and meshoptimizer treats the seam as one: it collapses only along
        // it and keeps both sides' UVs. Welded by position alone, every seam vertex took one
        // side's UV, and a texture-atlas model (one atlas for every part, Kenney style) lost
        // its windshield and headlights from LOD 1 on, sampling the neighbouring atlas cells
        // (found by the #1927 live check on sedan-sports.glb).
        //
        // No-op on an already-welded mesh (identity remap). The returned indices reference the
        // representative vertex per (position, UV) — valid indices into the unchanged vertex
        // array — so the caller keeps its full vertex buffer as-is and the simplified output
        // just points at the representatives. The virtualized-geometry builder welds the same
        // way by position only (VirtualMeshBuilder, issue #651).
        //
        // Every other per-vertex stream the level carries is in the key as well: a merged
        // vertex drops its duplicate, and with it the duplicate's lightmap UV (a lightmap
        // chart seam is a UV seam too), bone influence and morph deltas. Two vertices
        // weld only when all of those match. The morph deltas enter as one 64-bit hash per
        // vertex over every target, so an equal hash is what "match" means for them.
        [[nodiscard]] TArray<u64> HashMorphDeltasPerVertex(const MeshSource& meshSource, sizet vertexCount)
        {
            TArray<u64> hashes(static_cast<i32>(vertexCount), 1469598103934665603ull);
            auto mix = [](u64& h, const void* data, sizet size)
            {
                const auto* bytes = static_cast<const u8*>(data);
                for (sizet i = 0; i < size; ++i)
                {
                    h = (h ^ bytes[i]) * 1099511628211ull;
                }
            };
            const auto& targets = meshSource.GetMorphTargets()->Targets;
            for (sizet t = 0; t < targets.size(); ++t)
            {
                const auto& target = targets[t];
                if (target.IsSparse)
                {
                    for (const auto& entry : target.SparseVertices)
                    {
                        if (entry.VertexIndex < vertexCount)
                        {
                            u64& h = hashes[static_cast<i32>(entry.VertexIndex)];
                            mix(h, &t, sizeof(t));
                            mix(h, &entry.Delta, sizeof(entry.Delta));
                        }
                    }
                }
                else if (target.Vertices.size() == vertexCount)
                {
                    for (sizet v = 0; v < vertexCount; ++v)
                    {
                        u64& h = hashes[static_cast<i32>(v)];
                        mix(h, &t, sizeof(t));
                        mix(h, &target.Vertices[v], sizeof(target.Vertices[v]));
                    }
                }
            }
            return hashes;
        }

        [[nodiscard]] TArray<u32> GenerateWeldRemap(const MeshSource& meshSource)
        {
            const auto& vertexArray = meshSource.GetVertices();
            const Vertex* vertices = vertexArray.GetData();
            auto const vertexCount = static_cast<sizet>(vertexArray.Num());
            TArray<u32> unique(vertexCount);

            TArray<meshopt_Stream> streams;
            streams.Add({ &vertices[0].Position, sizeof(glm::vec3), sizeof(Vertex) });
            streams.Add({ &vertices[0].TexCoord, sizeof(glm::vec2), sizeof(Vertex) });
            if (const auto& uv2 = meshSource.GetLightmapUVs(); static_cast<sizet>(uv2.Num()) == vertexCount)
            {
                streams.Add({ uv2.GetData(), sizeof(glm::vec2), sizeof(glm::vec2) });
            }
            if (const auto& bones = meshSource.GetBoneInfluences(); static_cast<sizet>(bones.Num()) == vertexCount)
            {
                streams.Add({ bones.GetData(), sizeof(BoneInfluence), sizeof(BoneInfluence) });
            }
            TArray<u64> morphHashes;
            if (meshSource.HasMorphTargets())
            {
                morphHashes = HashMorphDeltasPerVertex(meshSource, vertexCount);
                streams.Add({ morphHashes.GetData(), sizeof(u64), sizeof(u64) });
            }

            // Maps every vertex to a COMPACTED unique index; turn that into the first
            // original vertex with the same key, so the result indexes the source array.
            sizet const uniqueCount = meshopt_generateVertexRemapMulti(unique.GetData(), nullptr, vertexCount, vertexCount,
                                                                       streams.GetData(), static_cast<sizet>(streams.Num()));
            TArray<u32> firstOriginal(static_cast<i32>(uniqueCount), ~0u);
            TArray<u32> remap(vertexCount);
            for (sizet v = 0; v < vertexCount; ++v)
            {
                u32& first = firstOriginal[static_cast<i32>(unique[static_cast<i32>(v)])];
                if (first == ~0u)
                {
                    first = static_cast<u32>(v);
                }
                remap[static_cast<i32>(v)] = first;
            }
            return remap;
        }

        [[nodiscard]] TArray<u32> WeldIndices(const MeshSource& meshSource, const u32* indices, sizet indexCount)
        {
            auto const vertexCount = static_cast<sizet>(meshSource.GetVertices().Num());
            TArray<u32> const remap = GenerateWeldRemap(meshSource);

            TArray<u32> welded(indexCount);
            for (sizet i = 0; i < indexCount; ++i)
            {
                // Guard the remap lookup: an out-of-range index (a degenerate/corrupt source
                // that reaches this before any index-range validation) would read past `remap`.
                // Pass a bad index through untouched — that is exactly what fed meshopt before
                // welding existed, so its own validation still gets to reject it downstream.
                u32 const index = indices[i];
                welded[i] = (index < vertexCount) ? remap[index] : index;
            }
            return welded;
        }

        // Carry every per-vertex stream that is NOT part of Vertex — bone influences,
        // lightmap UVs and morph-target deltas — plus the skeleton and bone tables that give them
        // meaning, from a source mesh onto a mesh derived from it.
        //
        // Before #1227 all three LOD generators below refused outright to run on a
        // source with a skeleton, morph targets or a bone table: "not supported until
        // auxiliary streams (weights/morphs) are preserved". That refusal is what kept
        // conventional LOD out of the animated surface entirely — every skinned or
        // morphing mesh drew at LOD 0 forever, however far away it was. The streams are
        // preservable with the table meshoptimizer already hands back, and
        // OptimizeMeshSource has applied it to these exact arrays all along.
        //
        // `remap` is that vertex-fetch table (old vertex index -> new index, ~0u for a
        // vertex the derived mesh dropped), or nullptr when the derived mesh kept the
        // source vertex array verbatim — which the two index-only generators do.
        void CopyDeformationStreams(const MeshSource& src, MeshSource& dst,
                                    const u32* remap, sizet srcVertexCount, sizet dstVertexCount)
        {
            OLO_CORE_ASSERT(remap != nullptr || srcVertexCount == dstVertexCount,
                            "CopyDeformationStreams: a null remap means the vertex array was kept verbatim");

            if (src.HasSkeleton())
            {
                // Shared, not copied: an LOD level of a character is the SAME character,
                // and the pose every consumer reads lives on the skeleton.
                dst.SetSkeleton(src.GetSkeletonRef());
            }
            if (!src.GetBoneInfo().IsEmpty())
            {
                dst.GetBoneInfo() = src.GetBoneInfo();
            }

            // Bone influences are parallel to m_Vertices, so they follow the same
            // reorder or every vertex is skinned by another vertex's bones.
            if (const auto& srcBones = src.GetBoneInfluences();
                srcVertexCount > 0 && static_cast<sizet>(srcBones.Num()) == srcVertexCount)
            {
                TArray<BoneInfluence> bones(static_cast<i32>(dstVertexCount));
                if (remap != nullptr)
                {
                    meshopt_remapVertexBuffer(bones.GetData(), srcBones.GetData(), srcVertexCount,
                                              sizeof(BoneInfluence), remap);
                }
                else
                {
                    std::memcpy(bones.GetData(), srcBones.GetData(), srcVertexCount * sizeof(BoneInfluence));
                }
                dst.GetBoneInfluences() = MoveTemp(bones);
            }

            // The lightmap UV stream (issue #439) is parallel to m_Vertices too. A level
            // keeps a subset of the source vertices, unmoved, so each kept vertex's UV2
            // still addresses its own texel: a baked receiver keeps its lightmap at every
            // level instead of drawing its coarse levels unlit.
            if (const auto& srcUV2 = src.GetLightmapUVs();
                srcVertexCount > 0 && static_cast<sizet>(srcUV2.Num()) == srcVertexCount)
            {
                TArray<glm::vec2> uv2(static_cast<i32>(dstVertexCount));
                if (remap != nullptr)
                {
                    meshopt_remapVertexBuffer(uv2.GetData(), srcUV2.GetData(), srcVertexCount, sizeof(glm::vec2), remap);
                }
                else
                {
                    std::memcpy(uv2.GetData(), srcUV2.GetData(), srcVertexCount * sizeof(glm::vec2));
                }
                dst.SetLightmapUVs(MoveTemp(uv2));
            }

            if (!src.HasMorphTargets())
            {
                return;
            }

            const auto& srcSet = src.GetMorphTargets();
            std::vector<MorphTarget> targets;
            targets.reserve(srcSet->Targets.size());
            for (const auto& srcTarget : srcSet->Targets)
            {
                MorphTarget target;
                target.Name = srcTarget.Name;
                target.IsSparse = srcTarget.IsSparse;

                if (srcTarget.IsSparse)
                {
                    target.SparseVertices.reserve(srcTarget.SparseVertices.size());
                    for (const auto& entry : srcTarget.SparseVertices)
                    {
                        if (entry.VertexIndex >= srcVertexCount)
                        {
                            continue;
                        }
                        const u32 mapped = (remap != nullptr) ? remap[entry.VertexIndex] : entry.VertexIndex;
                        if (mapped == ~0u)
                        {
                            continue; // this level dropped the vertex the delta applied to
                        }
                        target.SparseVertices.emplace_back(mapped, entry.Delta);
                    }
                }
                else if (srcTarget.Vertices.size() == srcVertexCount)
                {
                    target.Vertices.resize(dstVertexCount);
                    if (remap != nullptr)
                    {
                        meshopt_remapVertexBuffer(target.Vertices.data(), srcTarget.Vertices.data(),
                                                  srcVertexCount, sizeof(MorphTargetVertex), remap);
                    }
                    else
                    {
                        std::ranges::copy(srcTarget.Vertices, target.Vertices.begin());
                    }
                }
                else
                {
                    // A delta array that does not span the mesh cannot be remapped onto
                    // it, and carrying it forward silently would deform the wrong
                    // vertices at this level only. Drop it loudly instead.
                    OLO_CORE_WARN("MeshOptimization: morph target '{}' has {} deltas for a {}-vertex mesh — "
                                  "dropped from the derived LOD level rather than misapplied",
                                  srcTarget.Name, srcTarget.Vertices.size(), srcVertexCount);
                    continue;
                }

                targets.push_back(MoveTemp(target));
            }

            if (!targets.empty())
            {
                auto dstSet = Ref<MorphTargetSet>::Create();
                dstSet->Targets = MoveTemp(targets);
                dst.SetMorphTargets(dstSet);
            }
        }

        // ── Simplifying a mesh with several submeshes (issue #1927) ──
        //
        // Each submesh is simplified on its own, over its own index range, so every
        // output triangle stays in the submesh, and so under the material, it came from.
        // Three things make the result one crack-free mesh:
        //
        // - A vertex whose POSITION more than one submesh uses is where submeshes meet,
        //   and it is locked: meshoptimizer may neither move nor remove it. Both sides
        //   keep the same border polyline at every level, so no gap opens between them.
        // - Each submesh is welded against ITSELF only. A whole-mesh weld points a border
        //   triangle of submesh A at submesh B's coincident vertex, and that vertex holds
        //   B's UVs and normal: A's material drawn with B's texture coordinates.
        // - Errors are compared in ONE unit. meshoptimizer reports an error relative to
        //   the extent of the vertices it was handed (SimplifySparse rescales over the
        //   referenced vertices), which for a part is the submesh's own extent. LOD
        //   selection multiplies a level's stored error by the WHOLE mesh's projected
        //   size, so every part's error is converted to the whole mesh's extent before
        //   it is budgeted, compared or stored. Without that, a small detailed submesh
        //   reports a large error for a deviation the whole mesh would never show.
        struct SimplifyLayout
        {
            // One welded index list per source submesh, in submesh order; exactly one,
            // welded over the whole buffer, for a source with zero or one submesh.
            TArray<TArray<u32>> Parts;
            // Per-vertex meshopt_SimplifyVertex_* flags; empty for a single part.
            TArray<u8> VertexLock;
            bool MultiSubmesh = false;
        };

        // The largest bounding-box side over the finite vertices `indices` reference:
        // the unit meshoptimizer's relative error is measured in for that index list.
        [[nodiscard]] f32 MeasureIndexedExtent(const Vertex* vertices, sizet vertexCount,
                                               const u32* indices, sizet indexCount)
        {
            glm::vec3 minPos(std::numeric_limits<f32>::max());
            glm::vec3 maxPos(std::numeric_limits<f32>::lowest());
            bool any = false;
            for (sizet i = 0; i < indexCount; ++i)
            {
                u32 const index = indices[i];
                if (index >= vertexCount || !Math::IsFinite(vertices[index].Position))
                {
                    continue;
                }
                minPos = glm::min(minPos, vertices[index].Position);
                maxPos = glm::max(maxPos, vertices[index].Position);
                any = true;
            }
            if (!any)
            {
                return 0.0f;
            }
            glm::vec3 const size = maxPos - minPos;
            f32 const extent = std::max({ size.x, size.y, size.z });
            return (std::isfinite(extent) && extent > 0.0f) ? extent : 0.0f;
        }

        // Splits `meshSource` into the parts the simplifier runs on, welded and, for a
        // multi-submesh source, border-locked. Returns false, after an error naming
        // `caller`, when a submesh range or an index cannot be simplified safely:
        // meshoptimizer asserts on a range that is not whole triangles inside the buffer.
        [[nodiscard]] bool PrepareSimplifyLayout(const MeshSource& meshSource, const char* caller, SimplifyLayout& layout)
        {
            const auto& vertices = meshSource.GetVertices();
            const auto& indices = meshSource.GetIndices();
            const auto& submeshes = meshSource.GetSubmeshes();
            auto const vertexCount = static_cast<sizet>(vertices.Num());
            auto const indexCount = static_cast<sizet>(indices.Num());

            layout = SimplifyLayout{};
            if (submeshes.Num() <= 1)
            {
                // Unchanged single-submesh behaviour: one part, welded over the whole buffer.
                layout.Parts.Add(WeldIndices(meshSource, indices.GetData(), indexCount));
                return true;
            }

            for (i32 s = 0; s < submeshes.Num(); ++s)
            {
                const auto& sub = submeshes[s];
                if (sub.m_BaseIndex % 3 != 0 || sub.m_IndexCount % 3 != 0 ||
                    static_cast<sizet>(sub.m_BaseIndex) > indexCount ||
                    static_cast<sizet>(sub.m_IndexCount) > indexCount - sub.m_BaseIndex)
                {
                    OLO_CORE_ERROR("{}: submesh {} spans indices [{}, +{}) of {}, which is not a whole-triangle range "
                                   "inside the index buffer - no LOD is generated for this mesh",
                                   caller, s, sub.m_BaseIndex, sub.m_IndexCount, indexCount);
                    return false;
                }
            }
            if (const u32 maxIndex = *std::max_element(indices.GetData(), indices.GetData() + indexCount); maxIndex >= vertexCount)
            {
                OLO_CORE_ERROR("{}: index {} addresses past the {} vertices - no LOD is generated for this mesh",
                               caller, maxIndex, vertexCount);
                return false;
            }

            constexpr u32 kNone = ~0u;
            auto const vertexSlots = static_cast<i32>(vertexCount);
            // The weld (position + UV, see GenerateWeldRemap) picks each part's
            // representatives; the lock is about POSITIONS two submeshes share, whatever
            // their UVs, so it keys on position alone.
            TArray<u32> const weldRemap = GenerateWeldRemap(meshSource);
            TArray<u32> positionRemap(vertexSlots);
            meshopt_generatePositionRemap(positionRemap.GetData(), &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex));

            // representative: indexed by weld key, this part's vertex for it.
            // firstUser / sharedPosition: indexed by canonical position, the first
            // submesh seen using it and whether another one does too.
            TArray<u32> representative(vertexSlots, kNone);
            TArray<u32> firstUser(vertexSlots, kNone);
            TArray<u8> sharedPosition(vertexSlots, u8{ 0 });
            TArray<u32> touched;

            layout.Parts.Reserve(submeshes.Num());
            for (i32 s = 0; s < submeshes.Num(); ++s)
            {
                const auto& sub = submeshes[s];
                TArray<u32> part(static_cast<i32>(sub.m_IndexCount));
                for (u32 k = 0; k < sub.m_IndexCount; ++k)
                {
                    u32 const index = indices[static_cast<i32>(sub.m_BaseIndex + k)];
                    u32 const key = weldRemap[static_cast<i32>(index)];
                    if (representative[static_cast<i32>(key)] == kNone)
                    {
                        representative[static_cast<i32>(key)] = index;
                        touched.Add(key);
                    }
                    part[static_cast<i32>(k)] = representative[static_cast<i32>(key)];

                    u32 const canonical = positionRemap[static_cast<i32>(index)];

                    if (u32& user = firstUser[static_cast<i32>(canonical)]; user == kNone)
                    {
                        user = static_cast<u32>(s);
                    }
                    else if (user != static_cast<u32>(s))
                    {
                        sharedPosition[static_cast<i32>(canonical)] = 1;
                    }
                }
                for (u32 const key : touched)
                {
                    representative[static_cast<i32>(key)] = kNone;
                }
                touched.Reset();
                layout.Parts.Add(MoveTemp(part));
            }

            layout.VertexLock.SetNumZeroed(vertexSlots);
            for (i32 v = 0; v < vertexSlots; ++v)
            {
                if (sharedPosition[static_cast<i32>(positionRemap[v])] != 0)
                {
                    layout.VertexLock[v] = meshopt_SimplifyVertex_Lock;
                }
            }
            layout.MultiSubmesh = true;
            return true;
        }

        // Colour islands, and what a level costs in them.
        //
        // The chain's step error is geometric: meshoptimizer's quadric plus attribute
        // deviation at the vertices it keeps. It does not see a region of texture
        // disappear. A texture-atlas model paints its windshield, headlights and trim as
        // separate UV islands on a flat body, so collapsing an island along its seam costs
        // almost no geometry and removes the windshield (the #1927 live check: the sedan's
        // windshield was gone from LOD 3 at a geometric error a few pixels would hide).
        //
        // An island is a set of triangles joined through shared welded vertices; the weld
        // keeps UV seams, so every island is one connected region of the texture. A level
        // is charged, per island, the share of the surface it lost or gained against LOD 0,
        // as the linear size of that patch: sqrt(|share change| x total area). Comparing
        // SHARES, not areas, leaves out the uniform shrinkage of coarser tessellation (a
        // sphere's polyhedron is smaller than the sphere everywhere, in one island). In
        // extent units it is the size the missing patch has on screen, which is what the
        // selector's pixel threshold reads.
        struct ColourIslands
        {
            TArray<i32> IslandOfVertex; // -1 for a vertex no triangle uses
            TArray<f64> SourceShare;
            f64 SourceArea = 0.0;
        };

        [[nodiscard]] f64 TriangleArea(const TArray<Vertex>& vertices, u32 a, u32 b, u32 c)
        {
            glm::dvec3 const pa(vertices[static_cast<i32>(a)].Position);
            glm::dvec3 const pb(vertices[static_cast<i32>(b)].Position);
            glm::dvec3 const pc(vertices[static_cast<i32>(c)].Position);
            f64 const area = 0.5 * glm::length(glm::cross(pb - pa, pc - pa));
            return std::isfinite(area) ? area : 0.0;
        }

        [[nodiscard]] TArray<f64> IslandAreas(const ColourIslands& islands, const TArray<Vertex>& vertices,
                                              const TArray<TArray<u32>>& parts)
        {
            TArray<f64> areas(islands.SourceShare.Num(), 0.0);
            for (const TArray<u32>& part : parts)
            {
                for (i32 t = 0; t + 2 < part.Num(); t += 3)
                {
                    i32 const island = islands.IslandOfVertex[static_cast<i32>(part[t])];
                    if (island >= 0)
                    {
                        areas[island] += TriangleArea(vertices, part[t], part[t + 1], part[t + 2]);
                    }
                }
            }
            return areas;
        }

        [[nodiscard]] ColourIslands BuildColourIslands(const TArray<Vertex>& vertices, const TArray<TArray<u32>>& parts)
        {
            auto const vertexCount = vertices.Num();
            TArray<i32> parent(vertexCount);
            for (i32 v = 0; v < vertexCount; ++v)
            {
                parent[v] = v;
            }
            auto find = [&parent](i32 v)
            {
                while (parent[v] != v)
                {
                    parent[v] = parent[parent[v]];
                    v = parent[v];
                }
                return v;
            };
            TArray<u8> used(vertexCount, u8{ 0 });
            for (const TArray<u32>& part : parts)
            {
                for (i32 t = 0; t + 2 < part.Num(); t += 3)
                {
                    i32 const a = find(static_cast<i32>(part[t]));
                    used[static_cast<i32>(part[t])] = 1;
                    for (i32 k = 1; k < 3; ++k)
                    {
                        used[static_cast<i32>(part[t + k])] = 1;
                        if (i32 const b = find(static_cast<i32>(part[t + k])); b != a)
                        {
                            parent[b] = a;
                        }
                    }
                }
            }

            ColourIslands islands;
            islands.IslandOfVertex.Init(-1, vertexCount);
            TArray<i32> islandOfRoot(vertexCount, -1);
            i32 islandCount = 0;
            for (i32 v = 0; v < vertexCount; ++v)
            {
                if (used[v] != 0)
                {
                    i32& island = islandOfRoot[find(v)];
                    if (island < 0)
                    {
                        island = islandCount++;
                    }
                    islands.IslandOfVertex[v] = island;
                }
            }
            islands.SourceShare.Init(0.0, islandCount);
            TArray<f64> const areas = IslandAreas(islands, vertices, parts);
            for (f64 const area : areas)
            {
                islands.SourceArea += area;
            }
            if (islands.SourceArea > 0.0)
            {
                for (i32 i = 0; i < islandCount; ++i)
                {
                    islands.SourceShare[i] = areas[i] / islands.SourceArea;
                }
            }
            return islands;
        }

        // The largest colour patch this level lost or gained against LOD 0, in units of
        // the mesh extent (the unit of every stored error).
        [[nodiscard]] f32 MeasureColourIslandError(const ColourIslands& islands, const TArray<Vertex>& vertices,
                                                   const TArray<TArray<u32>>& parts, f32 extent)
        {
            if (!(islands.SourceArea > 0.0) || !(extent > 0.0f))
            {
                return 0.0f;
            }
            TArray<f64> const areas = IslandAreas(islands, vertices, parts);
            f64 levelArea = 0.0;
            for (f64 const area : areas)
            {
                levelArea += area;
            }
            if (!(levelArea > 0.0))
            {
                return 0.0f;
            }
            f64 worstShareChange = 0.0;
            for (i32 i = 0; i < areas.Num(); ++i)
            {
                worstShareChange = std::max(worstShareChange, std::abs(areas[i] / levelArea - islands.SourceShare[i]));
            }
            f64 const patch = std::sqrt(worstShareChange * islands.SourceArea) / static_cast<f64>(extent);
            return std::isfinite(patch) ? static_cast<f32>(patch) : 0.0f;
        }

        // Builds the attribute stream the attribute-aware simplifiers read: normal xyz
        // then uv xy, indexed by ORIGINAL vertex.
        constexpr sizet kSimplifyAttributeCount = 5;
        [[nodiscard]] TArray<f32> BuildSimplifyAttributes(const TArray<Vertex>& vertices)
        {
            auto const vertexCount = static_cast<sizet>(vertices.Num());
            TArray<f32> attributes(static_cast<i32>(vertexCount * kSimplifyAttributeCount));
            for (sizet i = 0; i < vertexCount; ++i)
            {
                const auto& v = vertices[static_cast<i32>(i)];
                attributes[static_cast<i32>(i * kSimplifyAttributeCount + 0)] = v.Normal.x;
                attributes[static_cast<i32>(i * kSimplifyAttributeCount + 1)] = v.Normal.y;
                attributes[static_cast<i32>(i * kSimplifyAttributeCount + 2)] = v.Normal.z;
                attributes[static_cast<i32>(i * kSimplifyAttributeCount + 3)] = v.TexCoord.x;
                attributes[static_cast<i32>(i * kSimplifyAttributeCount + 4)] = v.TexCoord.y;
            }
            return attributes;
        }

        // The one-shot generators below share everything but the simplifier call.
        Ref<MeshSource> GenerateLODMeshImpl(const MeshSource& meshSource, f32 targetRatio, f32 targetError,
                                            bool withAttributes, const char* caller)
        {
            const auto& srcVertices = meshSource.GetVertices();
            const auto& srcIndices = meshSource.GetIndices();

            if (srcVertices.IsEmpty() || srcIndices.IsEmpty())
            {
                return nullptr;
            }

            // Sanitize incoming floats (may originate from serialized/UI data)
            if (!std::isfinite(targetRatio))
            {
                targetRatio = 0.5f;
            }
            targetRatio = std::clamp(targetRatio, 0.0f, 1.0f);
            if (!std::isfinite(targetError) || targetError < 0.0f)
            {
                targetError = 0.01f;
            }

            auto const vertexCount = static_cast<sizet>(srcVertices.Num());
            auto const indexCount = static_cast<sizet>(srcIndices.Num());

            // Position-weld before simplifying (issue #653): an unwelded mesh (any source
            // imported without normals) is a disconnected triangle soup to meshopt and does
            // not reduce at all. No-op on an already-welded mesh. A multi-submesh source is
            // welded per submesh and border-locked (issue #1927, PrepareSimplifyLayout).
            SimplifyLayout layout;
            if (!PrepareSimplifyLayout(meshSource, caller, layout))
            {
                return nullptr;
            }

            TArray<f32> attributes;
            // Normals matter less than UVs for visual quality
            f32 const attributeWeights[kSimplifyAttributeCount] = { 0.5f, 0.5f, 0.5f, 1.0f, 1.0f };
            if (withAttributes)
            {
                attributes = BuildSimplifyAttributes(srcVertices);
            }

            f32 const wholeExtent = layout.MultiSubmesh
                                        ? MeasureIndexedExtent(srcVertices.GetData(), vertexCount, srcIndices.GetData(), indexCount)
                                        : 0.0f;

            TArray<u32> lodIndices;
            lodIndices.Reserve(static_cast<i32>(indexCount));
            TArray<u32> partIndexCounts;
            partIndexCounts.Reserve(layout.Parts.Num());

            for (i32 p = 0; p < layout.Parts.Num(); ++p)
            {
                const TArray<u32>& part = layout.Parts[p];
                auto const partIndexCount = static_cast<sizet>(part.Num());
                if (partIndexCount == 0)
                {
                    partIndexCounts.Add(0);
                    continue;
                }

                auto targetIndexCount = static_cast<sizet>(static_cast<f32>(partIndexCount) * targetRatio);
                targetIndexCount = (targetIndexCount / 3) * 3;
                if (targetIndexCount < 3)
                {
                    targetIndexCount = 3;
                }

                // One error budget for the whole mesh: the caller's target is relative to
                // the whole mesh's extent, meshopt's to this submesh's (see SimplifyLayout).
                f32 partTargetError = targetError;
                if (layout.MultiSubmesh)
                {
                    f32 const partExtent = MeasureIndexedExtent(srcVertices.GetData(), vertexCount, part.GetData(), partIndexCount);
                    if (partExtent > 0.0f && wholeExtent > 0.0f)
                    {
                        partTargetError = targetError * wholeExtent / partExtent;
                    }
                }

                // meshopt_SimplifySparse: the welded index buffer references only the
                // canonical representative per position (a subset of the full, still-
                // unwelded vertex array), so meshopt must be told to ignore the
                // unreferenced coincident duplicates (issue #653; matches VirtualMeshBuilder).
                TArray<u32> simplified(static_cast<i32>(partIndexCount));
                sizet resultIndexCount = 0;
                if (!layout.MultiSubmesh && !withAttributes)
                {
                    f32 resultError = 0.0f;
                    resultIndexCount = meshopt_simplify(
                        simplified.GetData(), part.GetData(), partIndexCount,
                        &srcVertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex),
                        targetIndexCount, partTargetError, meshopt_SimplifySparse, &resultError);
                }
                else
                {
                    resultIndexCount = meshopt_simplifyWithAttributes(
                        simplified.GetData(), part.GetData(), partIndexCount,
                        &srcVertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex),
                        withAttributes ? attributes.GetData() : nullptr,
                        withAttributes ? sizeof(f32) * kSimplifyAttributeCount : 0,
                        withAttributes ? attributeWeights : nullptr,
                        withAttributes ? kSimplifyAttributeCount : 0,
                        layout.MultiSubmesh ? layout.VertexLock.GetData() : nullptr,
                        targetIndexCount, partTargetError,
                        withAttributes ? kAttributeSimplifyOptions : static_cast<u32>(meshopt_SimplifySparse), nullptr);
                }

                if (resultIndexCount == 0 && layout.MultiSubmesh)
                {
                    // A small closed submesh (a bolt, a knob) can collapse to nothing
                    // under a ratio far below its own triangle count. Dropping the
                    // whole level for every material over it would be worse than
                    // keeping that one part at full detail.
                    lodIndices.Append(part);
                    partIndexCounts.Add(static_cast<u32>(partIndexCount));
                    continue;
                }
                if (resultIndexCount == 0)
                {
                    OLO_CORE_WARN("{}: Simplification produced zero indices", caller);
                    return nullptr;
                }

                lodIndices.Append(simplified.GetData(), static_cast<i32>(resultIndexCount));
                partIndexCounts.Add(static_cast<u32>(resultIndexCount));
            }

            TArray<Vertex> lodVertices;
            lodVertices.Reserve(srcVertices.Num());
            lodVertices.Append(srcVertices.GetData(), srcVertices.Num());

            auto const resultIndexCount = static_cast<sizet>(lodIndices.Num());
            auto lodMesh = Ref<MeshSource>::Create(MoveTemp(lodVertices), MoveTemp(lodIndices));

            // The vertex array above is the source's, verbatim — only the index buffer
            // shrank — so the deformation streams transfer with no remap (#1227).
            CopyDeformationStreams(meshSource, *lodMesh, nullptr, vertexCount, vertexCount);

            // Copy material table from source
            for (const auto& [index, handle] : meshSource.GetMaterials())
            {
                lodMesh->SetMaterial(index, handle);
            }
            TArray<Ref<Material>> importedMaterials;
            for (const auto& material : meshSource.GetImportedMaterials())
                importedMaterials.Add(material);
            lodMesh->SetImportedMaterials(MoveTemp(importedMaterials));

            const auto& srcSubmeshes = meshSource.GetSubmeshes();
            if (layout.MultiSubmesh)
            {
                // Every submesh keeps its material and vertex range (the vertex array is
                // verbatim); only its index range moves.
                u32 baseIndex = 0;
                for (i32 s = 0; s < srcSubmeshes.Num(); ++s)
                {
                    Submesh submesh = srcSubmeshes[s];
                    submesh.m_BaseIndex = baseIndex;
                    submesh.m_IndexCount = partIndexCounts[s];
                    lodMesh->AddSubmesh(submesh);
                    baseIndex += partIndexCounts[s];
                }
            }
            else if (srcSubmeshes.Num() == 1)
            {
                Submesh submesh = srcSubmeshes[0];
                submesh.m_BaseVertex = 0;
                submesh.m_BaseIndex = 0;
                submesh.m_VertexCount = static_cast<u32>(lodMesh->GetVertices().Num());
                submesh.m_IndexCount = static_cast<u32>(resultIndexCount);
                lodMesh->AddSubmesh(submesh);
            }
            else
            {
                // No-submesh source: create a single submesh spanning all data
                Submesh submesh;
                submesh.m_BaseVertex = 0;
                submesh.m_BaseIndex = 0;
                submesh.m_VertexCount = static_cast<u32>(lodMesh->GetVertices().Num());
                submesh.m_IndexCount = static_cast<u32>(resultIndexCount);
                submesh.m_MaterialIndex = 0;
                lodMesh->AddSubmesh(submesh);
            }

            OLO_CORE_TRACE("{}: {} -> {} triangles over {} submesh(es) (ratio={:.2f})",
                           caller, indexCount / 3, resultIndexCount / 3, layout.Parts.Num(), targetRatio);

            return lodMesh;
        }

    } // namespace

    // ── Core optimization ──────────────────────────────────────────

    bool OptimizeMesh(MeshSource& meshSource)
    {
        OLO_PROFILE_FUNCTION();

        auto& vertices = meshSource.GetVertices();
        auto& indices = meshSource.GetIndices();

        if (vertices.IsEmpty() || indices.IsEmpty())
        {
            return true;
        }

        auto vertexCount = static_cast<sizet>(vertices.Num());
        auto indexCount = static_cast<sizet>(indices.Num());

        // Every meshopt_* call below takes a triangle list over [0, vertexCount) and ASSERTS
        // on anything else, which takes the process down (issue #1440: an importer let a
        // line face into the stream). Refuse such a stream loudly and leave it untouched,
        // so the importer that produced it is the thing that gets named. The per-submesh
        // ranges are checked too: each is handed to meshoptimizer on its own, so a whole
        // stream that is a multiple of three can still split into ranges that are not.
        if (indexCount % 3 != 0)
        {
            OLO_CORE_ERROR("MeshOptimization::OptimizeMesh: {} indices is not a whole number of triangles — "
                           "the index stream is malformed, so the mesh is left unoptimized",
                           indexCount);
            return false;
        }
        if (const u32 maxIndex = *std::max_element(indices.GetData(), indices.GetData() + indexCount); maxIndex >= vertexCount)
        {
            OLO_CORE_ERROR("MeshOptimization::OptimizeMesh: index {} addresses past the {} vertices — the index "
                           "stream is malformed, so the mesh is left unoptimized",
                           maxIndex, vertexCount);
            return false;
        }
        const auto& submeshList = meshSource.GetSubmeshes();
        for (i32 s = 0; s < submeshList.Num(); ++s)
        {
            if (const auto& sub = submeshList[s]; sub.m_BaseIndex % 3 != 0 || sub.m_IndexCount % 3 != 0)
            {
                OLO_CORE_ERROR("MeshOptimization::OptimizeMesh: submesh {} spans indices [{}, +{}), which is not a "
                               "whole number of triangles — the mesh is left unoptimized",
                               s, sub.m_BaseIndex, sub.m_IndexCount);
                return false;
            }
        }

        // Census the mesh's degenerate triangles at import so a bad asset is VISIBLE
        // (issue #629). Nothing is removed: a UV-degenerate triangle has real 3D area —
        // in Sponza, 314 of them, two submeshes entirely — so dropping it would punch a
        // hole in the silhouette. The renderer copes (getNormalFromMap falls back to the
        // geometric normal when the UV gradient is zero); this line is how you find out
        // that a mesh is making it do that.
        if (const DegenerateTriangleStats degenerates = AnalyzeDegenerateTriangles(meshSource); degenerates.HasDegenerates())
        {
            OLO_CORE_WARN("MeshOptimization::OptimizeMesh: {} of {} triangles are degenerate "
                          "({} zero-area, {} zero-UV-area covering {:.1f} units^2 of real geometry). "
                          "Zero-UV-area triangles carry no texture gradient — they are kept, but they "
                          "shade with the geometric normal instead of the normal map.",
                          degenerates.ZeroAreaCount + degenerates.ZeroUvAreaCount, degenerates.TriangleCount,
                          degenerates.ZeroAreaCount, degenerates.ZeroUvAreaCount, degenerates.ZeroUvArea3DSum);
        }

        // 1 & 2. Per-submesh cache and overdraw optimization.
        // These operations reorder triangles within the index buffer, so they
        // must run per-submesh to preserve each submesh's [m_BaseIndex, m_BaseIndex + m_IndexCount) range.
        if (auto const& submeshes = meshSource.GetSubmeshes(); submeshes.Num() > 0)
        {
            constexpr f32 kOverdrawThreshold = 1.05f;
            for (i32 s = 0; s < submeshes.Num(); ++s)
            {
                auto const& sub = submeshes[s];
                if (sub.m_IndexCount == 0 || sub.m_BaseIndex > static_cast<u32>(indices.Num()) || sub.m_IndexCount > static_cast<u32>(indices.Num()) - sub.m_BaseIndex)
                {
                    OLO_CORE_WARN("MeshOptimization::OptimizeMesh: Submesh {} has out-of-range index bounds, skipping", s);
                    continue;
                }
                u32* subIndices = indices.GetData() + sub.m_BaseIndex;
                auto subIndexCount = static_cast<sizet>(sub.m_IndexCount);

                meshopt_optimizeVertexCache(subIndices, subIndices, subIndexCount, vertexCount);
                meshopt_optimizeOverdraw(
                    subIndices, subIndices, subIndexCount,
                    &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex),
                    kOverdrawThreshold);
            }
        }
        else
        {
            // No submeshes — optimize the entire buffer as a single range
            meshopt_optimizeVertexCache(indices.GetData(), indices.GetData(), indexCount, vertexCount);

            constexpr f32 kOverdrawThreshold = 1.05f;
            meshopt_optimizeOverdraw(
                indices.GetData(), indices.GetData(), indexCount,
                &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex),
                kOverdrawThreshold);
        }

        // 3. Vertex fetch optimization — reorder vertices for sequential memory access
        TArray<u32> remap(vertexCount);
        auto remappedVertexCount = meshopt_optimizeVertexFetchRemap(remap.GetData(), indices.GetData(), indexCount, vertexCount);

        meshopt_remapIndexBuffer(indices.GetData(), indices.GetData(), indexCount, remap.GetData());

        {
            TArray<Vertex> remappedVertices(static_cast<i32>(remappedVertexCount));
            meshopt_remapVertexBuffer(remappedVertices.GetData(), vertices.GetData(), vertexCount, sizeof(Vertex), remap.GetData());
            vertices = MoveTemp(remappedVertices);
        }

        if (meshSource.HasBoneInfluences())
        {
            auto& boneInfluences = meshSource.GetBoneInfluences();
            TArray<BoneInfluence> remappedBones(static_cast<i32>(remappedVertexCount));
            meshopt_remapVertexBuffer(remappedBones.GetData(), boneInfluences.GetData(), vertexCount, sizeof(BoneInfluence), remap.GetData());
            boneInfluences = MoveTemp(remappedBones);
        }

        // 3a. Remap the lightmap UV stream (issue #439) — one vec2 per vertex,
        // parallel to m_Vertices exactly like bone influences, so it must follow
        // the same reorder or every lightmap sample reads another vertex's chart.
        if (meshSource.HasLightmapUVs())
        {
            auto& lightmapUVs = meshSource.GetLightmapUVs();
            TArray<glm::vec2> remappedUVs(static_cast<i32>(remappedVertexCount));
            meshopt_remapVertexBuffer(remappedUVs.GetData(), lightmapUVs.GetData(), vertexCount, sizeof(glm::vec2), remap.GetData());
            lightmapUVs = MoveTemp(remappedUVs);
        }

        // 3b. Remap morph target vertex delta arrays to follow the new vertex ordering
        if (meshSource.HasMorphTargets())
        {
            auto& morphTargets = meshSource.GetMorphTargets();
            for (auto& target : morphTargets->Targets)
            {
                if (!target.IsSparse && target.Vertices.size() == vertexCount)
                {
                    std::vector<MorphTargetVertex> remappedDeltas(remappedVertexCount);
                    meshopt_remapVertexBuffer(remappedDeltas.data(), target.Vertices.data(),
                                              vertexCount, sizeof(MorphTargetVertex), remap.GetData());
                    target.Vertices = MoveTemp(remappedDeltas);
                }
                // Sparse targets reference vertices by index — remap those indices
                if (target.IsSparse)
                {
                    for (auto& sparse : target.SparseVertices)
                    {
                        if (sparse.VertexIndex < static_cast<u32>(vertexCount))
                        {
                            sparse.VertexIndex = remap[sparse.VertexIndex];
                        }
                    }
                    // Drop entries whose target vertex was removed by the remap
                    std::erase_if(target.SparseVertices, [](const auto& sv)
                                  { return sv.VertexIndex == ~0u; });
                }
            }
        }

        // Update vertexCount to reflect the compacted buffer size
        vertexCount = remappedVertexCount;

        // Update submesh vertex ranges to match the remapped vertex buffer.
        // After vertex fetch remap, vertex positions in the buffer have changed,
        // so each submesh's m_BaseVertex/m_VertexCount must be recomputed.
        auto& mutableSubmeshes = meshSource.GetSubmeshes();
        for (i32 s = 0; s < mutableSubmeshes.Num(); ++s)
        {
            auto& sub = mutableSubmeshes[s];
            u32 minVertex = std::numeric_limits<u32>::max();
            u32 maxVertex = 0;
            u32 const end = sub.m_BaseIndex + sub.m_IndexCount;
            for (u32 idx = sub.m_BaseIndex; idx < end && idx < static_cast<u32>(indices.Num()); ++idx)
            {
                u32 const v = indices[static_cast<i32>(idx)];
                minVertex = std::min(minVertex, v);
                maxVertex = std::max(maxVertex, v);
            }
            if (minVertex <= maxVertex)
            {
                sub.m_BaseVertex = minVertex;
                sub.m_VertexCount = maxVertex - minVertex + 1;
            }
        }

        // 3c. Canonical triangle rotation. The .omesh cache and the asset pack
        // both store indices through meshopt's index codec, which keeps every
        // triangle, its order and its winding, but is free to ROTATE a
        // triangle's corners. So the surface a warm or packed load hands back
        // was not the surface the cold import built: same triangles, different
        // first corner. Anything that addresses a body by triangle corner -- a
        // groom binding's barycentrics and its topology hash -- then broke
        // depending on which path loaded the body (#1223,
        // AnimatedModelCacheSurfaceTest). Putting the live buffer through the
        // same round trip here makes the cold import already the form every
        // later load decodes. Rasterisation is unaffected: the triangles and
        // their winding are identical.
        if (!CanonicalizeIndexRotation(indices, vertexCount))
        {
            OLO_CORE_WARN("MeshOptimization::OptimizeMesh: index codec round trip failed; keeping the "
                          "optimizer's triangle rotation, so a cached load may address corners differently");
        }

        // 4. Generate shadow index buffer (merges position-equivalent vertices)
        GenerateShadowIndices(meshSource);
        if (!CanonicalizeIndexRotation(meshSource.GetShadowIndices(), vertexCount))
        {
            OLO_CORE_WARN("MeshOptimization::OptimizeMesh: shadow index codec round trip failed");
        }

        OLO_CORE_TRACE("MeshOptimization::OptimizeMesh: Optimized {} vertices, {} indices", vertexCount, indexCount);
        return true;
    }

    // ── LOD generation ─────────────────────────────────────────────

    Ref<MeshSource> GenerateLODMesh(const MeshSource& meshSource, f32 targetRatio, f32 targetError)
    {
        OLO_PROFILE_FUNCTION();
        return GenerateLODMeshImpl(meshSource, targetRatio, targetError, /*withAttributes*/ false,
                                   "MeshOptimization::GenerateLODMesh");
    }

    Ref<MeshSource> GenerateLODMeshWithAttributes(const MeshSource& meshSource, f32 targetRatio, f32 targetError)
    {
        OLO_PROFILE_FUNCTION();
        return GenerateLODMeshImpl(meshSource, targetRatio, targetError, /*withAttributes*/ true,
                                   "MeshOptimization::GenerateLODMeshWithAttributes");
    }

    LODGroup GenerateLODGroup(const MeshSource& meshSource, AssetHandle baseMeshHandle, u32 lodCount, f32 maxDistance)
    {
        OLO_PROFILE_FUNCTION();

        LODGroup group;

        if (lodCount < 2)
        {
            lodCount = 2;
        }
        // Prevent unreasonable LOD counts (1u << i overflows beyond 31)
        lodCount = std::min(lodCount, 32u);

        // Sanitize maxDistance (may originate from serialized/UI data)
        if (!std::isfinite(maxDistance) || maxDistance <= 0.0f)
        {
            maxDistance = 200.0f;
        }
        maxDistance = std::clamp(maxDistance, 1.0f, 100000.0f);

        auto const& srcIndices = meshSource.GetIndices();
        u32 const baseTriCount = srcIndices.IsEmpty() ? 0 : static_cast<u32>(srcIndices.Num()) / 3;

        f32 const distanceStep = maxDistance / static_cast<f32>(lodCount);
        group.Levels.Emplace(baseMeshHandle, distanceStep, baseTriCount);

        for (u32 i = 1; i < lodCount; ++i)
        {
            f32 const ratio = std::ldexp(1.0f, -static_cast<int>(i));
            f32 const error = 0.01f * static_cast<f32>(i);

            auto lodMeshSource = GenerateLODMeshWithAttributes(meshSource, ratio, error);
            if (!lodMeshSource)
            {
                OLO_CORE_WARN("MeshOptimization::GenerateLODGroup: Failed to generate LOD level {}", i);
                continue;
            }

            lodMeshSource->Build();

            auto lodMesh = Ref<Mesh>::Create(lodMeshSource, 0);
            lodMesh->BuildSubmeshViews();
            AssetHandle const handle = AssetManager::AddMemoryOnlyAsset(lodMesh);

            u32 const triCount = lodMeshSource->GetIndices().IsEmpty()
                                     ? 0
                                     : static_cast<u32>(lodMeshSource->GetIndices().Num()) / 3;
            f32 const levelDistance = distanceStep * static_cast<f32>(i + 1);
            group.Levels.Emplace(handle, levelDistance, triCount);

            OLO_CORE_TRACE("MeshOptimization::GenerateLODGroup: LOD {} - {} triangles, distance {:.1f}",
                           i, triCount, levelDistance);
        }

        return group;
    }

    // ── Automatic LOD chain (issue #711) ───────────────────────────

    namespace
    {
        // Average of each triangle's longest edge, plus the largest bounding-box
        // extent, over the vertices the given index buffer actually references.
        //
        // The RATIO of the two is what matters: meshoptimizer rescales positions to
        // unit extent internally (simplifier.cpp `rescalePositions`) but multiplies
        // attributes by their weight untouched, so an attribute weight is expressed
        // in *normalized position* units. A normal weight therefore has to be scaled
        // by the average vertex distance divided by the model extent, or it means
        // something different on every mesh.
        struct MeshSpacing
        {
            f32 Extent = 0.0f;                   // largest bounding-box side, model units
            f32 NormalizedVertexDistance = 0.0f; // mean longest edge / Extent
        };

        [[nodiscard]] MeshSpacing MeasureMeshSpacing(const Vertex* vertices, sizet vertexCount,
                                                     const u32* indices, sizet indexCount)
        {
            MeshSpacing spacing;
            if (vertexCount == 0 || indexCount < 3)
            {
                return spacing;
            }

            glm::vec3 minPos(std::numeric_limits<f32>::max());
            glm::vec3 maxPos(std::numeric_limits<f32>::lowest());
            f64 edgeSum = 0.0;
            sizet triangleCount = 0;

            for (sizet tri = 0; tri + 2 < indexCount; tri += 3)
            {
                u32 const i0 = indices[tri + 0];
                u32 const i1 = indices[tri + 1];
                u32 const i2 = indices[tri + 2];
                if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
                {
                    continue;
                }

                glm::vec3 const c0 = vertices[i0].Position;
                glm::vec3 const c1 = vertices[i1].Position;
                glm::vec3 const c2 = vertices[i2].Position;
                if (!Math::IsFinite(c0) || !Math::IsFinite(c1) || !Math::IsFinite(c2))
                {
                    continue;
                }

                minPos = glm::min(minPos, glm::min(c0, glm::min(c1, c2)));
                maxPos = glm::max(maxPos, glm::max(c0, glm::max(c1, c2)));

                f32 const longestEdge = std::max({ glm::length(c0 - c1), glm::length(c1 - c2), glm::length(c2 - c0) });
                edgeSum += static_cast<f64>(longestEdge);
                ++triangleCount;
            }

            if (triangleCount == 0)
            {
                return spacing;
            }

            glm::vec3 const size = maxPos - minPos;
            spacing.Extent = std::max({ size.x, size.y, size.z });
            if (!std::isfinite(spacing.Extent) || spacing.Extent <= 0.0f)
            {
                spacing.Extent = 0.0f;
                return spacing;
            }

            auto const meanLongestEdge = static_cast<f32>(edgeSum / static_cast<f64>(triangleCount));
            spacing.NormalizedVertexDistance = meanLongestEdge / spacing.Extent;
            return spacing;
        }

        // Packs one simplified index buffer into a standalone MeshSource with a
        // COMPACT vertex array. Compaction matters here in a way it does not for the
        // one-off GenerateLODMesh helpers: an auto chain is 8-12 levels deep, and
        // copying the full source vertex buffer into each of them would multiply a
        // mesh's vertex memory by the level count for vertices most levels never
        // reference.
        //
        // `parts` holds one index list per source submesh (one list for a source with
        // zero or one submesh). They are concatenated in submesh order, so the
        // first-use vertex order the compaction produces keeps each submesh's vertices
        // together and its vertex range tight.
        [[nodiscard]] Ref<MeshSource> BuildLODMeshSource(const MeshSource& meshSource,
                                                         const TArray<TArray<u32>>& parts)
        {
            const auto& srcVertices = meshSource.GetVertices();
            auto const vertexCount = static_cast<sizet>(srcVertices.Num());

            TArray<u32> compactIndices;
            for (const TArray<u32>& part : parts)
            {
                compactIndices.Append(part);
            }
            auto const indexCount = static_cast<sizet>(compactIndices.Num());
            if (indexCount < 3 || vertexCount == 0)
            {
                return nullptr;
            }

            // optimizeVertexFetchRemap + remapVertexBuffer rather than the one-shot
            // optimizeVertexFetch: this level compacts the vertex array, and the bone
            // and morph-delta arrays parallel to it can only follow through the remap
            // TABLE, which the one-shot form never produces (#1227).
            TArray<u32> remap(vertexCount);
            sizet const uniqueVertexCount = meshopt_optimizeVertexFetchRemap(
                remap.GetData(), compactIndices.GetData(), indexCount, vertexCount);

            if (uniqueVertexCount == 0)
            {
                return nullptr;
            }

            TArray<Vertex> compactVertices(uniqueVertexCount);
            meshopt_remapVertexBuffer(compactVertices.GetData(), srcVertices.GetData(), vertexCount,
                                      sizeof(Vertex), remap.GetData());
            meshopt_remapIndexBuffer(compactIndices.GetData(), compactIndices.GetData(), indexCount, remap.GetData());

            TArray<Vertex> lodVertices;
            lodVertices.Reserve(static_cast<i32>(uniqueVertexCount));
            lodVertices.Append(compactVertices.GetData(), static_cast<i32>(uniqueVertexCount));

            TArray<u32> lodIndices;
            lodIndices.Reserve(static_cast<i32>(indexCount));
            lodIndices.Append(compactIndices.GetData(), static_cast<i32>(indexCount));

            auto lodMesh = Ref<MeshSource>::Create(MoveTemp(lodVertices), MoveTemp(lodIndices));

            CopyDeformationStreams(meshSource, *lodMesh, remap.GetData(), vertexCount, uniqueVertexCount);

            for (const auto& [index, handle] : meshSource.GetMaterials())
            {
                lodMesh->SetMaterial(index, handle);
            }
            TArray<Ref<Material>> importedMaterials;
            for (const auto& material : meshSource.GetImportedMaterials())
                importedMaterials.Add(material);
            lodMesh->SetImportedMaterials(MoveTemp(importedMaterials));

            const auto& srcSubmeshes = meshSource.GetSubmeshes();
            if (srcSubmeshes.Num() > 1)
            {
                // One submesh per source submesh, same material, over its own index
                // range; its vertex range is what that range references after compaction.
                OLO_CORE_ASSERT(parts.Num() == srcSubmeshes.Num(), "BuildLODMeshSource: one part per submesh");
                const auto& lodIndices = lodMesh->GetIndices();
                u32 baseIndex = 0;
                for (i32 s = 0; s < srcSubmeshes.Num(); ++s)
                {
                    Submesh submesh = srcSubmeshes[s];
                    auto const partIndexCount = static_cast<u32>(parts[s].Num());
                    u32 minVertex = std::numeric_limits<u32>::max();
                    u32 maxVertex = 0;
                    for (u32 k = baseIndex; k < baseIndex + partIndexCount; ++k)
                    {
                        minVertex = std::min(minVertex, lodIndices[static_cast<i32>(k)]);
                        maxVertex = std::max(maxVertex, lodIndices[static_cast<i32>(k)]);
                    }
                    submesh.m_BaseIndex = baseIndex;
                    submesh.m_IndexCount = partIndexCount;
                    submesh.m_BaseVertex = (partIndexCount > 0) ? minVertex : 0;
                    submesh.m_VertexCount = (partIndexCount > 0) ? maxVertex - minVertex + 1 : 0;
                    lodMesh->AddSubmesh(submesh);
                    baseIndex += partIndexCount;
                }
                return lodMesh;
            }

            Submesh submesh;
            if (srcSubmeshes.Num() == 1)
            {
                submesh = srcSubmeshes[0];
            }
            else
            {
                submesh.m_MaterialIndex = 0;
            }
            submesh.m_BaseVertex = 0;
            submesh.m_BaseIndex = 0;
            submesh.m_VertexCount = static_cast<u32>(uniqueVertexCount);
            submesh.m_IndexCount = static_cast<u32>(indexCount);
            lodMesh->AddSubmesh(submesh);

            return lodMesh;
        }

        // Fills MaxDistance for a chain that was selected by pixel error, so the
        // group still reads sensibly in the inspector and still works if it is ever
        // routed through the legacy distance path.
        //
        // Level i is the one in use until level i+1 becomes acceptable, i.e. until
        // the mesh is far enough away that `pixelSize * Error[i+1]` drops below one
        // pixel. Inverting EstimateProjectedPixelSize at a reference 1080p / 90° FOV
        // camera and a unit-scale transform gives the distance below. These are
        // NOMINAL: the runtime selection does not read them.
        void FillNominalLODDistances(LODGroup& group, f32 modelExtent)
        {
            constexpr f32 kReferenceScreenHeight = 1080.0f;
            constexpr f32 kReferenceTanHalfFovY = 1.0f; // 90 degrees vertical
            constexpr f32 kReferencePixelError = 1.0f;
            constexpr f32 kFarDistance = 100000.0f;

            f32 const pixelsPerRadian = kReferenceScreenHeight / (2.0f * kReferenceTanHalfFovY);
            bool const usable = std::isfinite(modelExtent) && modelExtent > 0.0f;

            for (sizet i = 0; i < group.Levels.Num(); ++i)
            {
                if (i + 1 >= group.Levels.Num())
                {
                    group.Levels[i].MaxDistance = kFarDistance;
                    break;
                }

                f32 const nextError = group.Levels[i + 1].Error;
                if (!usable || !std::isfinite(nextError) || nextError <= 0.0f)
                {
                    group.Levels[i].MaxDistance = kFarDistance;
                    continue;
                }

                f32 const distance = modelExtent * pixelsPerRadian * nextError / kReferencePixelError;
                group.Levels[i].MaxDistance = std::clamp(distance, 0.0f, kFarDistance);
            }
        }
    } // namespace

    f32 MeasureModelExtent(const MeshSource& meshSource)
    {
        const auto& vertices = meshSource.GetVertices();
        const auto& indices = meshSource.GetIndices();
        if (vertices.IsEmpty() || indices.IsEmpty())
        {
            return 0.0f;
        }
        return MeasureMeshSpacing(vertices.GetData(), static_cast<sizet>(vertices.Num()),
                                  indices.GetData(), static_cast<sizet>(indices.Num()))
            .Extent;
    }

    TArray<AutoLODChainEntry> BuildAutoLODChain(const MeshSource& meshSource, const AutoLODSettings& settings)
    {
        OLO_PROFILE_FUNCTION();

        TArray<AutoLODChainEntry> chain;

        const auto& srcVertices = meshSource.GetVertices();
        const auto& srcIndices = meshSource.GetIndices();
        if (srcVertices.IsEmpty() || srcIndices.IsEmpty())
        {
            return chain;
        }

        auto const vertexCount = static_cast<sizet>(srcVertices.Num());
        auto const baseIndexCount = static_cast<sizet>(srcIndices.Num());

        // Entry 0 is the source mesh itself and is exact, so its error is 0.
        chain.Add(AutoLODChainEntry{ nullptr, static_cast<u32>(baseIndexCount / 3), 0.0f });

        // Sanitize settings — they can come from serialized project / UI data.
        u32 const maxLevels = std::clamp(settings.MaxLevels, 2u, 32u);
        u32 const minTriangleCount = std::max(settings.MinTriangleCount, 4u);
        f32 const maxStepError = (std::isfinite(settings.MaxStepError) && settings.MaxStepError > 0.0f) ? settings.MaxStepError : 0.5f;
        f32 const normalImportance = (std::isfinite(settings.NormalImportance) && settings.NormalImportance >= 0.0f) ? settings.NormalImportance : 3.0f;
        f32 const texCoordWeight = (std::isfinite(settings.TexCoordWeight) && settings.TexCoordWeight >= 0.0f) ? settings.TexCoordWeight : 1.0f;

        // Position-weld once, up front (issue #653): an unwelded source is a
        // disconnected triangle soup to the simplifier and will not reduce at all.
        // A multi-submesh source is welded per submesh, with the vertices where
        // submeshes meet locked (issue #1927, see SimplifyLayout).
        SimplifyLayout layout;
        if (!PrepareSimplifyLayout(meshSource, "MeshOptimization::BuildAutoLODChain", layout))
        {
            return chain;
        }
        bool const multiSubmesh = layout.MultiSubmesh;
        TArray<TArray<u32>> prevParts = MoveTemp(layout.Parts);
        i32 const partCount = prevParts.Num();

        // Attribute stream stays indexed by ORIGINAL vertex for the whole chain —
        // every level's index buffer references the same vertex array.
        constexpr sizet kAttributeCount = kSimplifyAttributeCount; // normal xyz + uv xy
        TArray<f32> const attributes = BuildSimplifyAttributes(srcVertices);

        f32 accumulatedError = 0.0f;
        // Measured on the welded buffer, as before #1927; for a multi-submesh source
        // the union of the parts is the same set of positions.
        MeshSpacing baseSpacing;
        {
            TArray<u32> allParts;
            for (const TArray<u32>& part : prevParts)
            {
                allParts.Append(part);
            }
            baseSpacing = MeasureMeshSpacing(srcVertices.GetData(), vertexCount, allParts.GetData(),
                                             static_cast<sizet>(allParts.Num()));
        }
        // The unit every stored error is in: selection multiplies it by the projected
        // size of the WHOLE mesh. A single part keeps meshopt's own measure, exactly as
        // before #1927.
        f32 const wholeExtent = baseSpacing.Extent;
        ColourIslands const colourIslands = BuildColourIslands(srcVertices, prevParts);

        // A part that cannot step further (topology-limited, or its next step would
        // cost more than the budget) keeps its last indices for every later level.
        // The others carry on; the chain ends when none can.
        TArray<bool> partDone(partCount, false);
        for (i32 p = 0; p < partCount; ++p)
        {
            partDone[p] = prevParts[p].IsEmpty();
        }

        for (u32 level = 1; level < maxLevels; ++level)
        {
            sizet prevIndexCount = 0;
            for (const TArray<u32>& part : prevParts)
            {
                prevIndexCount += static_cast<sizet>(part.Num());
            }
            if (prevIndexCount / 3 <= static_cast<sizet>(minTriangleCount))
            {
                break;
            }

            TArray<TArray<u32>> nextParts = prevParts;
            f32 levelStepError = 0.0f;
            bool anyPartStepped = false;

            for (i32 p = 0; p < partCount; ++p)
            {
                if (partDone[p])
                {
                    continue;
                }
                const TArray<u32>& prevIndices = prevParts[p];
                auto const partIndexCount = static_cast<sizet>(prevIndices.Num());

                // The chain's triangle floor, shared out by each part's share of the
                // level. For a single part this is the floor itself.
                sizet partFloor = static_cast<sizet>(minTriangleCount) * 3;
                if (multiSubmesh)
                {
                    partFloor = std::max<sizet>(12, (partFloor * partIndexCount / prevIndexCount) / 3 * 3);
                    if (partIndexCount <= partFloor)
                    {
                        partDone[p] = true;
                        continue;
                    }
                }

                // Halve the PREVIOUS level's triangle count, not LOD 0's: each level is a
                // simplification of the one above it, which is what makes the accumulated
                // error a chain rather than a set of unrelated measurements.
                sizet targetIndexCount = ((partIndexCount / 3 + 1) / 2) * 3;
                targetIndexCount = std::max(targetIndexCount, partFloor);

                // Recompute the average vertex distance from the level actually being
                // simplified. This is the consistency property the error metric rests on:
                // a normal deviation is only visible across the span between two adjacent
                // vertices, so its visual weight grows as the mesh coarsens. Estimating it
                // as sqrt(2)^level (the usual shortcut) assumes every step really halved,
                // which stops being true the moment a step is topology-limited — and then
                // the levels are no longer mutually consistent, silently.
                MeshSpacing const spacing =
                    MeasureMeshSpacing(srcVertices.GetData(), vertexCount, prevIndices.GetData(), partIndexCount);
                f32 const normalizedVertexDistance = (spacing.NormalizedVertexDistance > 0.0f)
                                                         ? spacing.NormalizedVertexDistance
                                                         : baseSpacing.NormalizedVertexDistance;
                f32 const normalWeight = normalImportance * normalizedVertexDistance;

                f32 const attributeWeights[kAttributeCount] = { normalWeight, normalWeight, normalWeight,
                                                                texCoordWeight, texCoordWeight };

                TArray<u32> simplified(static_cast<i32>(partIndexCount));
                f32 stepError = 0.0f;
                // No target_error cap: the triangle target is the goal, and the error the
                // step actually cost is what decides whether the level is kept.
                const auto simplify = [&](TArray<u32>& out, f32 targetError, u32 options, f32& error)
                {
                    return meshopt_simplifyWithAttributes(
                        out.GetData(), prevIndices.GetData(), partIndexCount,
                        &srcVertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex),
                        attributes.GetData(), sizeof(f32) * kAttributeCount,
                        attributeWeights, kAttributeCount,
                        multiSubmesh ? layout.VertexLock.GetData() : nullptr,
                        targetIndexCount, targetError, options, &error);
                };
                sizet resultIndexCount = simplify(simplified, std::numeric_limits<f32>::max(), kAttributeSimplifyOptions, stepError);

                // A part made of many closed pieces stops well short of the halving: edge
                // collapse cannot take a closed piece below a tetrahedron. With PruneIslands
                // the step may instead remove whole pieces, smallest first. Pruning removes
                // every piece below the error bound, so an unbounded step would empty the
                // part; search the bound upward from 0.1 % and keep the first result that
                // reaches the target (#1930). meshopt counts a pruned piece in the error.
                if (settings.PruneIslands && resultIndexCount * 4 > targetIndexCount * 5)
                {
                    TArray<u32> pruned(static_cast<i32>(partIndexCount));
                    for (f32 bound = 0.001f; bound <= maxStepError; bound *= 2.0f)
                    {
                        f32 prunedError = 0.0f;
                        const sizet prunedCount = simplify(pruned, bound, kAttributeSimplifyOptions | meshopt_SimplifyPrune, prunedError);
                        if (prunedCount < 12)
                        {
                            break; // the bound now removes the whole part
                        }
                        if (prunedCount < resultIndexCount)
                        {
                            Swap(simplified, pruned);
                            pruned.SetNum(static_cast<i32>(partIndexCount), EAllowShrinking::No);
                            resultIndexCount = prunedCount;
                            stepError = prunedError;
                        }
                        if (resultIndexCount * 4 <= targetIndexCount * 5)
                        {
                            break;
                        }
                    }
                }

                if (resultIndexCount < 12 || resultIndexCount >= partIndexCount)
                {
                    // Topology-limited: the simplifier cannot take this part further.
                    // Stop rather than emit a level identical to its parent.
                    OLO_CORE_TRACE("MeshOptimization::BuildAutoLODChain: level {} part {} stops: {} -> {} indices",
                                   level, p, partIndexCount, resultIndexCount);
                    partDone[p] = true;
                    continue;
                }
                if (!std::isfinite(stepError) || stepError < 0.0f)
                {
                    partDone[p] = true;
                    continue;
                }

                // meshopt measured this part against its own extent; the budget and the
                // stored error are in the whole mesh's (SimplifyLayout).
                if (multiSubmesh)
                {
                    if (!(spacing.Extent > 0.0f) || !(wholeExtent > 0.0f))
                    {
                        partDone[p] = true;
                        continue;
                    }
                    stepError *= spacing.Extent / wholeExtent;
                }

                // Stored as reported: kAttributeSimplifyOptions clamps each vertex's
                // attribute error at its triangle area, the scale of position error, so the
                // normal boost cannot inflate it past that. Dividing by (1 + normalWeight),
                // as before clamping, would understate a step whose error hit the clamp.
                if (stepError > maxStepError)
                {
                    OLO_CORE_TRACE("MeshOptimization::BuildAutoLODChain: level {} part {} stops: step error {:.4f} over {:.4f}",
                                   level, p, stepError, maxStepError);
                    // Past this point the part is visibly a different mesh, not a cheaper
                    // one. Stop it; the caller keeps the chain built so far.
                    partDone[p] = true;
                    continue;
                }

                simplified.SetNum(static_cast<i32>(resultIndexCount), EAllowShrinking::No);
                nextParts[p] = MoveTemp(simplified);
                // One error for the level: every submesh switches with the others, so the
                // level is as wrong as its worst part.
                levelStepError = std::max(levelStepError, stepError);
                anyPartStepped = true;
            }

            if (!anyPartStepped)
            {
                break;
            }
            if (multiSubmesh)
            {
                // Once the large parts have stopped, a small part that still halves
                // would emit level after level that are the same mesh to within a
                // few triangles, each a full copy built on the GPU. A level has to
                // be worth its memory: a quarter fewer triangles than its parent.
                sizet nextIndexCount = 0;
                for (const TArray<u32>& part : nextParts)
                {
                    nextIndexCount += static_cast<sizet>(part.Num());
                }
                if (nextIndexCount * 4 > prevIndexCount * 3)
                {
                    OLO_CORE_TRACE("MeshOptimization::BuildAutoLODChain: level {} stops: {} of {} indices is not a quarter fewer",
                                   level, nextIndexCount, prevIndexCount);
                    break;
                }
            }

            auto lodMeshSource = BuildLODMeshSource(meshSource, nextParts);
            if (!lodMeshSource)
            {
                OLO_CORE_WARN("MeshOptimization::BuildAutoLODChain: Failed to build LOD level {}", level);
                break;
            }

            // Strictly increasing: two levels with the SAME error are indistinguishable
            // to the selector, which then has no reason ever to keep the finer one, so
            // a zero-cost step would silently delete a level's worth of detail. nextafter
            // is the smallest nudge that cannot itself change a selection decision.
            //
            // The stored error is also at least the level's colour-island error, which is
            // measured against LOD 0, not stepped: a lost windshield stays lost at every
            // coarser level. The sum of steps is kept as the chain's geometric part.
            f32 const colourError = MeasureColourIslandError(colourIslands, srcVertices, nextParts, wholeExtent);
            accumulatedError = std::nextafter(std::max(accumulatedError + levelStepError, colourError),
                                              std::numeric_limits<f32>::max());
            auto const levelTriangles = static_cast<u32>(lodMeshSource->GetIndices().Num() / 3);
            chain.Add(AutoLODChainEntry{ lodMeshSource, levelTriangles, accumulatedError });

            OLO_CORE_TRACE("MeshOptimization::BuildAutoLODChain: LOD {} - {} triangles over {} submesh(es), step error {:.4f}, colour-island error {:.4f}, stored {:.4f}",
                           level, levelTriangles, partCount, levelStepError, colourError, accumulatedError);

            prevParts = MoveTemp(nextParts);
        }

        return chain;
    }

    LODGroup GenerateAutoLODGroup(const MeshSource& meshSource, AssetHandle baseMeshHandle,
                                  const AutoLODSettings& settings)
    {
        OLO_PROFILE_FUNCTION();

        LODGroup group;

        // Non-const: Ref<T> propagates constness, so a const chain would hand
        // MeshSource::Build() a const `this`.
        TArray<AutoLODChainEntry> chain = BuildAutoLODChain(meshSource, settings);
        if (chain.IsEmpty())
        {
            return group;
        }

        group.Levels.Emplace(baseMeshHandle, 0.0f, chain[0].TriangleCount, 0.0f);

        for (sizet i = 1; i < static_cast<sizet>(chain.Num()); ++i)
        {
            auto& entry = chain[i]; // non-const: Ref<T> propagates constness to Build()
            if (!entry.Source)
            {
                continue;
            }
            entry.Source->Build();

            auto lodMesh = Ref<Mesh>::Create(entry.Source, 0);
            lodMesh->BuildSubmeshViews();
            AssetHandle const handle = AssetManager::AddMemoryOnlyAsset(lodMesh);
            group.Levels.Emplace(handle, 0.0f, entry.TriangleCount, entry.Error);
        }

        FillNominalLODDistances(group, MeasureModelExtent(meshSource));
        return group;
    }

    // ── Shadow rendering ───────────────────────────────────────────

    void GenerateShadowIndices(MeshSource& meshSource)
    {
        OLO_PROFILE_FUNCTION();

        const auto& vertices = meshSource.GetVertices();
        const auto& indices = meshSource.GetIndices();

        if (vertices.IsEmpty() || indices.IsEmpty())
        {
            return;
        }

        auto vertexCount = static_cast<sizet>(vertices.Num());
        auto indexCount = static_cast<sizet>(indices.Num());

        TArray<u32> shadowIndices(static_cast<i32>(indexCount));
        meshopt_generateShadowIndexBuffer(
            shadowIndices.GetData(), indices.GetData(), indexCount,
            vertices.GetData(), vertexCount, sizeof(glm::vec3), sizeof(Vertex));

        // Spatial-sort shadow triangles per-submesh to preserve BaseIndex/IndexCount boundaries
        if (!meshSource.GetSubmeshes().IsEmpty())
        {
            auto submeshCount = meshSource.GetSubmeshes().Num();
            for (i32 s = 0; s < submeshCount; ++s)
            {
                const auto& sub = meshSource.GetSubmeshes()[s];
                if (sub.m_IndexCount < 3 ||
                    sub.m_BaseIndex > static_cast<u32>(shadowIndices.Num()) ||
                    sub.m_IndexCount > static_cast<u32>(shadowIndices.Num()) - sub.m_BaseIndex)
                {
                    continue;
                }
                meshopt_spatialSortTriangles(
                    shadowIndices.GetData() + sub.m_BaseIndex,
                    shadowIndices.GetData() + sub.m_BaseIndex,
                    static_cast<sizet>(sub.m_IndexCount),
                    &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex));
            }
        }
        else
        {
            meshopt_spatialSortTriangles(
                shadowIndices.GetData(), shadowIndices.GetData(), indexCount,
                &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex));
        }

        meshSource.GetShadowIndices() = MoveTemp(shadowIndices);

        OLO_CORE_TRACE("MeshOptimization::GenerateShadowIndices: Generated shadow IB for {} indices (spatially sorted)", indexCount);
    }

    // ── Mesh analysis ──────────────────────────────────────────────

    DegenerateTriangleStats AnalyzeDegenerateTriangles(const Vertex* vertices, sizet vertexCount,
                                                       const u32* indices, sizet indexCount)
    {
        OLO_PROFILE_FUNCTION();

        DegenerateTriangleStats stats;
        if (vertices == nullptr || indices == nullptr || vertexCount == 0 || indexCount < 3)
        {
            return stats;
        }

        for (sizet i = 0; i + 2 < indexCount; i += 3)
        {
            const u32 i0 = indices[i];
            const u32 i1 = indices[i + 1];
            const u32 i2 = indices[i + 2];
            if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
            {
                continue; // corrupt index — not this function's problem to report
            }

            ++stats.TriangleCount;

            const Vertex& v0 = vertices[i0];
            const Vertex& v1 = vertices[i1];
            const Vertex& v2 = vertices[i2];

            // 2x the 3D area (the factor cancels out of every comparison below except the
            // reported sum, which is halved at the end).
            const f32 area3DTimesTwo = glm::length(glm::cross(v1.Position - v0.Position, v2.Position - v0.Position));

            // Signed 2x UV area — the determinant of the two UV edge vectors. This is exactly
            // the determinant the shader's derivative tangent divides by, so zero here is
            // precisely the case that collapses the tangent frame.
            const glm::vec2 uv1 = v1.TexCoord - v0.TexCoord;
            const glm::vec2 uv2 = v2.TexCoord - v0.TexCoord;
            const f32 uvAreaTimesTwo = std::abs((uv1.x * uv2.y) - (uv2.x * uv1.y));

            // Exact zero, not an epsilon: a tiny-but-nonzero UV area still yields a finite
            // (if noisy) tangent, and epsilon-thresholding real geometry into the "junk"
            // bucket would over-report. Non-finite values are treated as degenerate.
            const bool degenerate3D = !(area3DTimesTwo > 0.0f);
            const bool degenerateUv = !(uvAreaTimesTwo > 0.0f);

            if (degenerate3D)
            {
                ++stats.ZeroAreaCount;
            }
            else if (degenerateUv)
            {
                ++stats.ZeroUvAreaCount;
                stats.ZeroUvArea3DSum += static_cast<f64>(area3DTimesTwo) * 0.5;
            }
        }

        return stats;
    }

    DegenerateTriangleStats AnalyzeDegenerateTriangles(const MeshSource& meshSource)
    {
        const auto& vertices = meshSource.GetVertices();
        const auto& indices = meshSource.GetIndices();
        if (vertices.IsEmpty() || indices.IsEmpty())
        {
            return {};
        }

        return AnalyzeDegenerateTriangles(vertices.GetData(), static_cast<sizet>(vertices.Num()),
                                          indices.GetData(), static_cast<sizet>(indices.Num()));
    }

    MeshAnalysis AnalyzeMesh(const MeshSource& meshSource)
    {
        OLO_PROFILE_FUNCTION();

        MeshAnalysis result;
        const auto& vertices = meshSource.GetVertices();
        const auto& indices = meshSource.GetIndices();

        if (vertices.IsEmpty() || indices.IsEmpty())
        {
            return result;
        }

        auto vertexCount = static_cast<sizet>(vertices.Num());
        auto indexCount = static_cast<sizet>(indices.Num());

        result.VertexCount = static_cast<u32>(vertexCount);
        result.TriangleCount = static_cast<u32>(indexCount / 3);

        // Vertex cache analysis (FIFO cache size 16, warp size 0, primgroup 0)
        meshopt_VertexCacheStatistics const cacheStats =
            meshopt_analyzeVertexCache(indices.GetData(), indexCount, vertexCount, 16, 0, 0);
        result.ACMR = cacheStats.acmr;
        result.ATVR = cacheStats.atvr;

        // Overdraw analysis
        meshopt_OverdrawStatistics const overdrawStats =
            meshopt_analyzeOverdraw(indices.GetData(), indexCount,
                                    &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex));
        result.Overdraw = overdrawStats.overdraw;

        // Vertex fetch analysis
        meshopt_VertexFetchStatistics const fetchStats =
            meshopt_analyzeVertexFetch(indices.GetData(), indexCount, vertexCount, sizeof(Vertex));
        result.OverfetchRatio = fetchStats.overfetch;

        return result;
    }

    // ── Meshlet generation ─────────────────────────────────────────

    MeshletData GenerateMeshlets(const MeshSource& meshSource, u32 maxVertices, u32 maxTriangles)
    {
        OLO_PROFILE_FUNCTION();

        MeshletData result;
        const auto& vertices = meshSource.GetVertices();
        const auto& indices = meshSource.GetIndices();

        if (vertices.IsEmpty() || indices.IsEmpty())
        {
            return result;
        }

        // Clamp to meshoptimizer's implementation limits (255 vertices, 512 triangles)
        maxVertices = std::min(maxVertices, 255u);
        maxTriangles = std::min(maxTriangles, 512u);

        auto vertexCount = static_cast<sizet>(vertices.Num());
        auto indexCount = static_cast<sizet>(indices.Num());

        sizet maxMeshletCount = meshopt_buildMeshletsBound(indexCount, maxVertices, maxTriangles);

        TArray<meshopt_Meshlet> meshlets(maxMeshletCount);
        TArray<u32> meshletVertices(maxMeshletCount * maxVertices);
        TArray<u8> meshletTriangles(maxMeshletCount * maxTriangles * 3);

        sizet meshletCount = meshopt_buildMeshlets(
            meshlets.GetData(), meshletVertices.GetData(), meshletTriangles.GetData(),
            indices.GetData(), indexCount,
            &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex),
            maxVertices, maxTriangles, 0.0f);

        // Trim arrays based on actual output
        meshlets.SetNum(meshletCount, EAllowShrinking::No);
        if (meshletCount > 0)
        {
            const auto& last = meshlets[meshletCount - 1];
            meshletVertices.SetNum(last.vertex_offset + last.vertex_count, EAllowShrinking::No);
            meshletTriangles.SetNum(last.triangle_offset + ((last.triangle_count * 3 + 3) & ~3), EAllowShrinking::No);
        }

        // Copy to engine data structures
        result.Meshlets.Reserve(meshletCount);
        for (const auto& m : meshlets)
        {
            result.Meshlets.Add({ m.vertex_offset, m.triangle_offset, m.vertex_count, m.triangle_count });
        }
        result.MeshletVertices = std::move(meshletVertices);
        result.MeshletTriangles = std::move(meshletTriangles);

        // Compute per-meshlet bounding cones for GPU culling
        result.Bounds.Reserve(meshletCount);
        for (sizet i = 0; i < meshletCount; ++i)
        {
            meshopt_Bounds const bounds = meshopt_computeMeshletBounds(
                &result.MeshletVertices[meshlets[i].vertex_offset],
                &result.MeshletTriangles[meshlets[i].triangle_offset],
                meshlets[i].triangle_count,
                &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex));

            MeshletData::MeshletBounds mb;
            std::memcpy(mb.Center, bounds.center, sizeof(f32) * 3);
            mb.Radius = bounds.radius;
            std::memcpy(mb.ConeApex, bounds.cone_apex, sizeof(f32) * 3);
            std::memcpy(mb.ConeAxis, bounds.cone_axis, sizeof(f32) * 3);
            mb.ConeCutoff = bounds.cone_cutoff;
            result.Bounds.Add(mb);
        }

        OLO_CORE_TRACE("MeshOptimization::GenerateMeshlets: {} meshlets from {} triangles",
                       meshletCount, indexCount / 3);

        return result;
    }

    // ── Spatial optimization ───────────────────────────────────────

    void SpatialSortTriangles(MeshSource& meshSource)
    {
        OLO_PROFILE_FUNCTION();

        auto& vertices = meshSource.GetVertices();
        auto& indices = meshSource.GetIndices();

        if (vertices.IsEmpty() || indices.IsEmpty())
        {
            return;
        }

        auto vertexCount = static_cast<sizet>(vertices.Num());

        // Sort per-submesh to preserve BaseIndex/IndexCount boundaries.
        if (!meshSource.GetSubmeshes().IsEmpty())
        {
            auto submeshCount = meshSource.GetSubmeshes().Num();
            for (i32 s = 0; s < submeshCount; ++s)
            {
                const auto& sub = meshSource.GetSubmeshes()[s];
                if (sub.m_IndexCount < 3 || sub.m_BaseIndex > static_cast<u32>(indices.Num()) || sub.m_IndexCount > static_cast<u32>(indices.Num()) - sub.m_BaseIndex)
                {
                    continue;
                }

                meshopt_spatialSortTriangles(
                    indices.GetData() + sub.m_BaseIndex,
                    indices.GetData() + sub.m_BaseIndex,
                    static_cast<sizet>(sub.m_IndexCount),
                    &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex));
            }

            sizet totalIndices = 0;
            for (i32 s = 0; s < submeshCount; ++s)
            {
                totalIndices += meshSource.GetSubmeshes()[s].m_IndexCount;
            }
            OLO_CORE_TRACE("MeshOptimization::SpatialSortTriangles: Sorted {} triangles across {} submeshes",
                           totalIndices / 3, submeshCount);
        }
        else
        {
            auto indexCount = static_cast<sizet>(indices.Num());
            meshopt_spatialSortTriangles(
                indices.GetData(), indices.GetData(), indexCount,
                &vertices.GetData()[0].Position.x, vertexCount, sizeof(Vertex));

            OLO_CORE_TRACE("MeshOptimization::SpatialSortTriangles: Sorted {} triangles", indexCount / 3);
        }
    }

    // ── Buffer encoding for asset packs ────────────────────────────

    EncodedMeshBuffer EncodeVertexBuffer(const void* vertices, sizet vertexCount, sizet vertexSize)
    {
        OLO_PROFILE_FUNCTION();

        EncodedMeshBuffer result;
        result.OriginalSize = vertexCount * vertexSize;

        sizet maxSize = meshopt_encodeVertexBufferBound(vertexCount, vertexSize);
        result.Data.SetNum(maxSize, EAllowShrinking::No);

        sizet encodedSize = meshopt_encodeVertexBuffer(
            result.Data.GetData(), maxSize,
            vertices, vertexCount, vertexSize);

        result.Data.SetNum(encodedSize, EAllowShrinking::No);

        OLO_CORE_TRACE("MeshOptimization::EncodeVertexBuffer: {} -> {} bytes ({:.1f}% reduction)",
                       result.OriginalSize, encodedSize,
                       (1.0f - static_cast<f32>(encodedSize) / static_cast<f32>(result.OriginalSize)) * 100.0f);

        return result;
    }

    bool DecodeVertexBuffer(void* destination, sizet vertexCount, sizet vertexSize, const EncodedMeshBuffer& encoded)
    {
        OLO_PROFILE_FUNCTION();

        int const rc = meshopt_decodeVertexBuffer(
            destination, vertexCount, vertexSize,
            encoded.Data.GetData(), static_cast<sizet>(encoded.Data.Num()));
        return rc == 0;
    }

    EncodedMeshBuffer EncodeIndexBuffer(const u32* indices, sizet indexCount, sizet vertexCount)
    {
        OLO_PROFILE_FUNCTION();

        EncodedMeshBuffer result;
        result.OriginalSize = indexCount * sizeof(u32);

        sizet maxSize = meshopt_encodeIndexBufferBound(indexCount, vertexCount);
        result.Data.SetNum(maxSize, EAllowShrinking::No);

        sizet encodedSize = meshopt_encodeIndexBuffer(
            result.Data.GetData(), maxSize,
            indices, indexCount);

        result.Data.SetNum(encodedSize, EAllowShrinking::No);

        OLO_CORE_TRACE("MeshOptimization::EncodeIndexBuffer: {} -> {} bytes ({:.1f}% reduction)",
                       result.OriginalSize, encodedSize,
                       (1.0f - static_cast<f32>(encodedSize) / static_cast<f32>(result.OriginalSize)) * 100.0f);

        return result;
    }

    bool DecodeIndexBuffer(u32* destination, sizet indexCount, const EncodedMeshBuffer& encoded)
    {
        OLO_PROFILE_FUNCTION();

        int const rc = meshopt_decodeIndexBuffer(
            destination, indexCount, sizeof(u32),
            encoded.Data.GetData(), static_cast<sizet>(encoded.Data.Num()));
        return rc == 0;
    }

    bool CanonicalizeIndexRotation(TArray<u32>& indices, sizet vertexCount)
    {
        OLO_PROFILE_FUNCTION();

        const auto indexCount = static_cast<sizet>(indices.Num());
        if (indexCount == 0 || (indexCount % 3u) != 0u)
        {
            return true;
        }

        const EncodedMeshBuffer encoded = EncodeIndexBuffer(indices.GetData(), indexCount, vertexCount);
        TArray<u32> canonical(static_cast<i32>(indexCount));
        if (!DecodeIndexBuffer(canonical.GetData(), indexCount, encoded))
        {
            return false;
        }
        indices = MoveTemp(canonical);
        return true;
    }
} // namespace OloEngine::MeshOptimization
