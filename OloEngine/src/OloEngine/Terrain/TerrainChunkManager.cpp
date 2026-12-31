#include "OloEnginePCH.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Terrain/TerrainChunkManager.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Terrain/TerrainHorizonMesh.h"
#include "OloEngine/Terrain/TerrainShadowLod.h"
#include "OloEngine/Terrain/TerrainVertex.h"
#include "OloEngine/Task/ParallelFor.h"

#include <atomic>
#include <chrono>
#include <cstdlib>

namespace OloEngine
{
    namespace
    {
        // Enabled unless the process opts out — the bisection lever for "is the
        // terrain wrong because of the GPU descent, or because of everything
        // else?". Only the exact value "1" disables, matching the scheduler's
        // OLO_GAMEPLAY_SCHEDULER_SEQUENTIAL.
        bool GpuDrivenLODDefault()
        {
            // This used to be a raw std::getenv under a long NOSONAR arguing
            // cpp:S990 was safe here. SonarCloud rejected the suppression and
            // failed the quality gate on it (D reliability on new code), which
            // was the right call for the wrong reason: the argument was sound,
            // but "every site justifies its own getenv" is not a scheme that
            // survives contact with 30 more sites.
            //
            // The engine now has exactly one getenv, in Core/Environment.cpp,
            // and the levers on top of it are enumerable — see
            // Core/DebugLevers.inl.
            return !Levers::TerrainCpuLod();
        }

        // Sequentially consistent by default rather than relaxed. A relaxed
        // toggle would be correct — the flag orders no other data — but it is
        // read once per terrain per frame, so the ordering buys nothing
        // measurable and the explicit argument is only a thing to get wrong.
        std::atomic<bool> s_GpuDrivenLODEnabled{ GpuDrivenLODDefault() };
        std::atomic<bool> s_ForceFullRebuildForTesting{ false };
    } // namespace

    void TerrainChunkManager::SetGpuDrivenLODEnabled(bool enabled)
    {
        s_GpuDrivenLODEnabled.store(enabled);
    }

    bool TerrainChunkManager::IsGpuDrivenLODEnabled()
    {
        return s_GpuDrivenLODEnabled.load();
    }

    void TerrainChunkManager::SetForceFullRebuildForTesting(bool force)
    {
        s_ForceFullRebuildForTesting.store(force);
    }

    bool TerrainChunkManager::IsForceFullRebuildForTesting()
    {
        return s_ForceFullRebuildForTesting.load();
    }

    void TerrainChunkManager::GenerateHorizonChunk(const TerrainData& data, glm::vec2 extent, f32 heightScale,
                                                   glm::ivec2 tile, std::span<const f32> edgeMetres)
    {
        TessellationEnabled = false;
        m_NumChunksX = m_NumChunksZ = 1;
        m_Chunks.SetNum(1);
        m_Chunks[0].SetHorizonMesh(TerrainHorizonMesh::Build(data, extent, heightScale, tile, edgeMetres,
                                                             TerrainHorizonMesh::AllowedErrorMetres(tile, extent.x)));
        m_Chunks[0].UploadToGPU();
    }

    void TerrainChunkManager::GenerateAllChunks(const TerrainData& terrainData,
                                                f32 worldSizeX, f32 worldSizeZ, f32 heightScale)
    {
        OLO_PROFILE_FUNCTION();
        m_HeightEdits.reset();

        u32 resolution = terrainData.GetResolution();
        if (resolution == 0)
        {
            OLO_CORE_WARN("TerrainChunkManager: Cannot generate chunks — heightmap resolution is 0");
            m_Chunks.Reset();
            m_ShadowTileMesh = nullptr;
            m_ShadowTileIndexCount = 0;
            m_SelectedChunks.Reset();
            m_NumChunksX = 0;
            m_NumChunksZ = 0;
            return;
        }

        // Determine chunk grid size based on heightmap resolution (ceil to ensure full coverage)
        // The last post of a recipe grid closes the last cell. Counting
        // it as another cell would turn 16 chunks into 17 and double the
        // maximum quadtree resolution beyond what the source contains.
        m_Quadtree.GetConfig().ContinuousLod = terrainData.GetRecipe().has_value();
        const u32 cells = terrainData.GetRecipe() ? resolution - 1 : resolution;
        m_NumChunksX = std::max(1u, (cells + TerrainChunk::CHUNK_RESOLUTION - 1) / TerrainChunk::CHUNK_RESOLUTION);
        m_NumChunksZ = m_NumChunksX;

        u32 totalChunks = m_NumChunksX * m_NumChunksZ;
        m_Chunks.SetNum(totalChunks, EAllowShrinking::No);

        // Build chunk geometry in parallel (CPU only, no GL calls)
        ParallelFor("TerrainChunkBuild", static_cast<i32>(totalChunks),
                    [this, &terrainData, worldSizeX, worldSizeZ, heightScale](i32 index)
                    {
                        u32 cx = static_cast<u32>(index) % m_NumChunksX;
                        u32 cz = static_cast<u32>(index) / m_NumChunksX;
                        m_Chunks[static_cast<sizet>(index)].BuildGeometry(
                            terrainData, cx, cz, m_NumChunksX, m_NumChunksZ,
                            worldSizeX, worldSizeZ, heightScale);
                    });

        // Upload to GPU sequentially on the main/GL thread
        for (auto& chunk : m_Chunks)
        {
            chunk.UploadToGPU();
        }
        BuildShadowTileMesh(worldSizeX, worldSizeZ);
        RefreshTrees(terrainData, worldSizeX, worldSizeZ, heightScale);
        OLO_CORE_INFO("TerrainChunkManager: Built {}x{} chunks ({} total), quadtree depth {} (GPU depth {})",
                      m_NumChunksX, m_NumChunksZ, totalChunks, m_Quadtree.GetMaxDepth(), m_GPUQuadtree->GetMaxDepth());
    }

    void TerrainChunkManager::QueueHeightEdit(glm::uvec4 bounds)
    {
        m_HeightEdits = UniteHeightRegions(m_HeightEdits, bounds);
    }

    std::optional<glm::uvec4> TerrainChunkManager::RefreshEditedChunks(const TerrainData& data, glm::vec2 extent, f32 heightScale)
    {
        if (!m_HeightEdits || data.GetResolution() < 2 || !IsBuilt())
            return std::nullopt;
        const auto started = std::chrono::steady_clock::now();
        const auto bounds = *m_HeightEdits;
        m_HeightEdits.reset();
        const u32 last = data.GetResolution() - 1;
        // One sample for the normal stencil plus one for interpolation.
        // Include both chunks when a shared vertex is affected.
        const auto firstChunk = [last](u32 low, u32 count)
        {
            return low > 2 ? static_cast<u32>((u64{ low - 2 } * count - 1) / last) : 0u;
        };
        const auto lastChunk = [last](u32 high, u32 count)
        {
            return std::min(count - 1, static_cast<u32>((u64{ high } + 1) * count / last));
        };
        const u32 x0 = firstChunk(bounds.x, m_NumChunksX);
        const u32 z0 = firstChunk(bounds.y, m_NumChunksZ);
        const u32 x1 = lastChunk(bounds.z, m_NumChunksX);
        const u32 z1 = lastChunk(bounds.w, m_NumChunksZ);
        u32 rebuiltChunks = 0;
        for (u32 z = z0; z <= z1; ++z)
            for (u32 x = x0; x <= x1; ++x, ++rebuiltChunks)
                RebuildChunk(data, x, z, extent.x, extent.y, heightScale);
        const auto afterChunks = std::chrono::steady_clock::now();

        // The whole-tile shadow grid stores only UVs. The picker shares
        // the GPU pyramid, so it sees the new bounds with the next view.
        if (IsForceFullRebuildForTesting())
            RefreshTrees(data, extent.x, extent.y, heightScale);
        else
            RefreshTreesForRegion(data, extent.x, extent.y, heightScale, bounds);
        const auto finished = std::chrono::steady_clock::now();
        const auto ms = [](auto a, auto b)
        { return std::chrono::duration<f64, std::milli>(b - a).count(); };
        OLO_CORE_INFO("Terrain: height edit [{}..{}, {}..{}] updated {} chunks in {:.2f} ms (chunks {:.2f}, quadtree {:.2f})",
                      bounds.x, bounds.z, bounds.y, bounds.w, rebuiltChunks,
                      ms(started, finished), ms(started, afterChunks), ms(afterChunks, finished));
        return bounds;
    }

    void TerrainChunkManager::RefreshTreesForRegion(const TerrainData& terrainData, f32 worldSizeX, f32 worldSizeZ,
                                                    f32 heightScale, glm::uvec4 bounds)
    {
        u32 quadtreeDepth = 0;
        {
            u32 n = std::max(m_NumChunksX, m_NumChunksZ);
            while ((1u << quadtreeDepth) < n)
            {
                ++quadtreeDepth;
            }
        }
        quadtreeDepth = std::max(quadtreeDepth, 2u);
        m_Quadtree.UpdateRegion(terrainData, heightScale, bounds);

        const u32 gpuDepth = std::clamp(quadtreeDepth, 2u, TerrainGPUQuadtree::kMaxDepth);
        if (!m_GPUQuadtree)
        {
            m_GPUQuadtree = Ref<TerrainGPUQuadtree>::Create();
        }
        if (gpuDepth == m_Quadtree.GetMaxDepth())
        {
            m_GPUHeightPyramid.Reset();
            m_GPUHeightPyramidDepth = 0;
            m_GPUQuadtree->Build(m_Quadtree.GetNodeHeightPyramid(), gpuDepth, worldSizeX, worldSizeZ);
        }
        else
        {
            const auto& heights = terrainData.GetHeightData();
            if (m_GPUHeightPyramidDepth != gpuDepth || !Math::BitwiseEqual(m_GPUHeightPyramidScale, heightScale) ||
                !TerrainQuadtree::UpdateHeightPyramidRegion(m_GPUHeightPyramid,
                                                            std::span(heights.GetData(), static_cast<sizet>(heights.Num())),
                                                            terrainData.GetResolution(), heightScale, gpuDepth, bounds))
            {
                m_GPUHeightPyramid = TerrainQuadtree::BuildHeightPyramid(terrainData, heightScale, gpuDepth);
                m_GPUHeightPyramidDepth = gpuDepth;
                m_GPUHeightPyramidScale = heightScale;
            }
            m_GPUQuadtree->Build(m_GPUHeightPyramid, gpuDepth, worldSizeX, worldSizeZ);
        }
    }

    void TerrainChunkManager::RefreshTrees(const TerrainData& terrainData, f32 worldSizeX, f32 worldSizeZ, f32 heightScale)
    {
        // Build quadtree for LOD selection
        // Max depth is ceil(log2) of number of chunks on one axis (so leaf = one chunk)
        u32 quadtreeDepth = 0;
        {
            u32 n = std::max(m_NumChunksX, m_NumChunksZ);
            while ((1u << quadtreeDepth) < n)
            {
                ++quadtreeDepth;
            }
        }
        quadtreeDepth = std::max(quadtreeDepth, 2u); // At least 2 levels
        m_Quadtree.Build(terrainData, worldSizeX, worldSizeZ, heightScale, quadtreeDepth);

        // The GPU tree is NOT clamped to TerrainLODConfig::MAX_LOD_LEVELS
        // (issue #714). That cap exists because the CPU descent's cost is a
        // per-frame single-threaded walk; the GPU descent is one dispatch per
        // level over a worklist the GPU sizes itself, so the useful depth is set
        // by the heightmap, not by a frame budget. Its ceiling is the node
        // pyramid's own limit.
        const u32 gpuDepth = std::clamp(quadtreeDepth, 2u, TerrainGPUQuadtree::kMaxDepth);
        if (!m_GPUQuadtree)
        {
            m_GPUQuadtree = Ref<TerrainGPUQuadtree>::Create();
        }
        if (gpuDepth == m_Quadtree.GetMaxDepth())
        {
            m_GPUHeightPyramid.Reset();
            m_GPUHeightPyramidDepth = 0;
            m_GPUQuadtree->Build(m_Quadtree.GetNodeHeightPyramid(), gpuDepth, worldSizeX, worldSizeZ);
        }
        else
        {
            m_GPUHeightPyramid = TerrainQuadtree::BuildHeightPyramid(terrainData, heightScale, gpuDepth);
            m_GPUHeightPyramidDepth = gpuDepth;
            m_GPUHeightPyramidScale = heightScale;
            m_GPUQuadtree->Build(m_GPUHeightPyramid, gpuDepth, worldSizeX, worldSizeZ);
        }
    }

    void TerrainChunkManager::BuildShadowTileMesh(const f32 worldSizeX, const f32 worldSizeZ)
    {
        OLO_PROFILE_FUNCTION();

        // The chunk grid at the coarsest shadow level, joined: each chunk
        // contributes CHUNK_RESOLUTION >> (kLevelCount - 1) quads a side.
        const u32 quadsPerChunk = TerrainChunk::CHUNK_RESOLUTION >> (TerrainShadowLod::kLevelCount - 1u);
        const u32 quadsX = m_NumChunksX * quadsPerChunk;
        const u32 quadsZ = m_NumChunksZ * quadsPerChunk;
        m_ShadowTileMesh = nullptr;
        m_ShadowTileIndexCount = 0;
        if (quadsX == 0 || quadsZ == 0)
            return;

        TArray<TerrainVertex> vertices;
        vertices.Reserve(static_cast<TArray<TerrainVertex>::SizeType>((quadsX + 1) * (quadsZ + 1)));
        for (u32 z = 0; z <= quadsZ; ++z)
        {
            for (u32 x = 0; x <= quadsX; ++x)
            {
                // The tile-local frame and whole-terrain UV a chunk vertex
                // has. Y is zero: the evaluation stage samples the height.
                const f32 u = static_cast<f32>(x) / static_cast<f32>(quadsX);
                const f32 v = static_cast<f32>(z) / static_cast<f32>(quadsZ);
                vertices.Emplace(glm::vec3(u * worldSizeX, 0.0f, v * worldSizeZ), glm::vec2(u, v), glm::vec3(0.0f, 1.0f, 0.0f));
            }
        }

        TArray<u32> indices;
        indices.Reserve(static_cast<TArray<u32>::SizeType>(quadsX * quadsZ * 6u));
        const u32 vertsPerRow = quadsX + 1;
        for (u32 z = 0; z < quadsZ; ++z)
        {
            for (u32 x = 0; x < quadsX; ++x)
            {
                // The chunk meshes' winding (TerrainChunk::BuildGeometry).
                const u32 topLeft = z * vertsPerRow + x;
                const u32 topRight = topLeft + 1;
                const u32 bottomLeft = (z + 1) * vertsPerRow + x;
                const u32 bottomRight = bottomLeft + 1;
                indices.Add(topLeft);
                indices.Add(bottomLeft);
                indices.Add(topRight);
                indices.Add(topRight);
                indices.Add(bottomLeft);
                indices.Add(bottomRight);
            }
        }

        m_ShadowTileMesh = VertexArray::Create();
        auto vbo = VertexBuffer::Create(vertices.GetData(), static_cast<u32>(vertices.Num() * sizeof(TerrainVertex)));
        vbo->SetLayout(TerrainVertex::GetLayout());
        m_ShadowTileMesh->AddVertexBuffer(vbo);
        m_ShadowTileMesh->SetIndexBuffer(IndexBuffer::Create(indices.GetData(), static_cast<u32>(indices.Num())));
        m_ShadowTileIndexCount = static_cast<u32>(indices.Num());
    }

    void TerrainChunkManager::RebuildChunk(const TerrainData& terrainData, u32 chunkX, u32 chunkZ,
                                           f32 worldSizeX, f32 worldSizeZ, f32 heightScale)
    {
        OLO_PROFILE_FUNCTION();

        if (chunkX >= m_NumChunksX || chunkZ >= m_NumChunksZ)
        {
            return;
        }

        sizet index = static_cast<sizet>(chunkZ) * m_NumChunksX + chunkX;
        m_Chunks[index].Build(terrainData, chunkX, chunkZ, m_NumChunksX, m_NumChunksZ,
                              worldSizeX, worldSizeZ, heightScale);
    }

    void TerrainChunkManager::SelectVisibleChunks(const Frustum& frustum,
                                                  const glm::vec3& cameraPos,
                                                  const glm::mat4& viewProjection,
                                                  f32 viewportHeight)
    {
        OLO_PROFILE_FUNCTION();

        m_SelectedChunks.Reset();

        // Whichever path runs LAST owns this frame's selection. Without this the
        // submission side would keep taking the GPU branch off a stale node list
        // the moment the GPU descent had ever succeeded once.
        if (m_GPUQuadtree)
        {
            m_GPUQuadtree->ClearDispatched();
        }

        // Run quadtree LOD selection
        m_Quadtree.SelectLOD(frustum, cameraPos, viewProjection, viewportHeight);

        const auto& selectedNodes = m_Quadtree.GetSelectedNodes();
        m_SelectedChunks.Reserve(selectedNodes.Num());

        // A selected node is NOT always one chunk. The tree is built to depth
        // ceil(log2(numChunks)) so that a LEAF is one chunk, but selection stops
        // wherever the screen-space error is already small enough — so a node
        // selected above the leaf level covers a 2^k x 2^k block of them.
        // Emitting only the chunk under its centre left the rest of that block
        // undrawn: a hole, growing with how coarse the selected node is, and
        // only visible on the CPU fallback path.
        //
        // The claim gate is the second half. m_NumChunksX is
        // ceil(resolution / CHUNK_RESOLUTION) and NOT necessarily a power of
        // two, so quadtree boundaries can fall inside a chunk and two adjacent
        // nodes can both overlap it. First node wins; without that the chunk
        // would be submitted twice with different LOD data.
        m_ChunkClaimed.Init(0u, m_Chunks.Num());

        for (const auto* node : selectedNodes)
        {
            const std::optional<ChunkRange> range = RangeForNode(*node);
            if (!range)
            {
                continue;
            }

            const TerrainChunkLODData lodData = m_Quadtree.GetChunkLODData(*node);
            for (u32 cz = range->Z0; cz <= range->Z1; ++cz)
            {
                for (u32 cx = range->X0; cx <= range->X1; ++cx)
                {
                    const sizet idx = static_cast<sizet>(cz) * m_NumChunksX + cx;
                    if (m_ChunkClaimed[idx] != 0u)
                    {
                        continue;
                    }
                    const TerrainChunk& chunk = m_Chunks[idx];
                    if (!chunk.IsBuilt())
                    {
                        continue;
                    }
                    m_ChunkClaimed[idx] = 1u;

                    TerrainRenderChunk rc;
                    rc.Chunk = &chunk;
                    rc.LODData = lodData;
                    m_SelectedChunks.Add(rc);
                }
            }
        }
    }

    bool TerrainChunkManager::DispatchGPULOD(const Frustum& frustum,
                                             const glm::vec3& cameraPos,
                                             const glm::mat4& viewProjection,
                                             f32 viewportHeight,
                                             f32 targetTriangleSize)
    {
        OLO_PROFILE_FUNCTION();

        if (!IsGpuDrivenLODEnabled() || !m_GPUQuadtree || !m_GPUQuadtree->IsBuilt())
        {
            return false;
        }

        TerrainGPUQuadtree::CullInputs inputs;
        inputs.ViewFrustum = frustum;
        inputs.CameraPos = cameraPos;
        inputs.ViewProjection = viewProjection;
        inputs.ViewportHeight = viewportHeight;
        inputs.TargetTriangleSize = targetTriangleSize;
        inputs.ContinuousLod = m_Quadtree.GetConfig().ContinuousLod;

        if (!m_GPUQuadtree->Dispatch(inputs))
        {
            return false;
        }

        // Nothing per-chunk is produced on this path. Clearing makes that
        // explicit: a consumer that still reads GetSelectedChunks() gets an
        // empty list and draws nothing, rather than silently re-drawing the
        // stale selection from whichever frame last ran the CPU descent.
        m_SelectedChunks.Reset();
        return true;
    }

    Ref<TerrainGPUPicker>& TerrainChunkManager::GetOrCreateGPUPicker()
    {
        if (!m_GPUPicker)
        {
            m_GPUPicker = Ref<TerrainGPUPicker>::Create();
        }
        return m_GPUPicker;
    }

    void TerrainChunkManager::UpdateGPUPicking(const TerrainGPUPicker::TerrainInputs& terrain)
    {
        OLO_PROFILE_FUNCTION();

        if (!m_GPUPicker)
        {
            return;
        }

        // Poll BEFORE dispatching, not after. Polling first retires whatever the
        // GPU finished since last frame, so this frame's consumer sees the
        // freshest answer the ring holds; polling after would also see it, but
        // would have to be told about the slot the dispatch just took and would
        // read the ring one frame later than it needs to.
        m_GPUPicker->Poll();

        if (!m_GPUQuadtree || !m_GPUQuadtree->IsBuilt())
        {
            return;
        }
        (void)m_GPUPicker->Dispatch(*m_GPUQuadtree, terrain);
    }

    void TerrainChunkManager::GetVisibleChunks(const Frustum& frustum,
                                               TArray<const TerrainChunk*>& outChunks) const
    {
        OLO_PROFILE_FUNCTION();

        outChunks.Reset();
        outChunks.Reserve(m_Chunks.Num());

        for (const auto& chunk : m_Chunks)
        {
            if (!chunk.IsBuilt())
            {
                continue;
            }

            const auto& bounds = chunk.GetBounds();
            if (frustum.IsBoxVisible(bounds.Min, bounds.Max))
            {
                outChunks.Add(&chunk);
            }
        }
    }

    void TerrainChunkManager::GetAllChunks(TArray<const TerrainChunk*>& outChunks) const
    {
        OLO_PROFILE_FUNCTION();

        outChunks.Reset();
        outChunks.Reserve(m_Chunks.Num());

        for (const auto& chunk : m_Chunks)
        {
            if (chunk.IsBuilt())
            {
                outChunks.Add(&chunk);
            }
        }
    }

    std::optional<TerrainChunkManager::ChunkRange> TerrainChunkManager::RangeForNode(const TerrainQuadNode& node) const
    {
        OLO_PROFILE_FUNCTION();

        if (m_NumChunksX == 0 || m_NumChunksZ == 0)
        {
            return std::nullopt;
        }

        // Node bounds are normalized [0,1] over the terrain footprint, the same
        // space the chunk grid divides. Scale into chunk indices and take the
        // INCLUSIVE cover.
        //
        // The epsilon is doing real work in both directions. A node edge that
        // should land exactly on a chunk boundary often computes to
        // 1.9999999 or 2.0000001 instead: without it, the first case drops the
        // last chunk of the range (a one-chunk hole along every node seam) and
        // the second pulls in a neighbouring chunk the adjacent node also
        // claims. It is small enough that it can only absorb representation
        // error, not a real fraction of a chunk.
        constexpr f32 kEdgeEpsilon = 1e-4f;

        auto rangeOnAxis = [](f32 minN, f32 maxN, u32 chunkCount, u32& lo, u32& hi)
        {
            const f32 count = static_cast<f32>(chunkCount);
            const f32 first = std::floor(minN * count + kEdgeEpsilon);
            const f32 last = std::ceil(maxN * count - kEdgeEpsilon) - 1.0f;
            const f32 maxIndex = static_cast<f32>(chunkCount - 1);

            lo = static_cast<u32>(std::clamp(first, 0.0f, maxIndex));
            hi = static_cast<u32>(std::clamp(last, 0.0f, maxIndex));
            // A degenerate or sub-chunk node collapses to the single chunk it
            // sits in rather than to an empty range.
            hi = std::max(hi, lo);
        };

        ChunkRange range;
        rangeOnAxis(node.MinX, node.MaxX, m_NumChunksX, range.X0, range.X1);
        rangeOnAxis(node.MinZ, node.MaxZ, m_NumChunksZ, range.Z0, range.Z1);
        return range;
    }
} // namespace OloEngine
