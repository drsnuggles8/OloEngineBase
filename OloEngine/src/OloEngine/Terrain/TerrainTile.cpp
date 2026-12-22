#include "OloEnginePCH.h"
#include "OloEngine/Terrain/TerrainTile.h"
#include "OloEngine/Math/Math.h"

namespace OloEngine
{
    bool TerrainTile::LoadFromFile(const std::string& heightmapPath)
    {
        OLO_PROFILE_FUNCTION();

        TArray<f32> heights;
        u32 resolution = 0;
        if (!TerrainData::DecodeHeightmapFile(heightmapPath, heights, resolution))
        {
            OLO_CORE_ERROR("TerrainTile[{},{}]: Failed to load heightmap '{}'", GridX, GridZ, heightmapPath);
            return false;
        }

        m_TerrainData = TerrainData::FromCPUHeights(resolution, std::move(heights));
        TileResolution = resolution;
        return true;
    }

    bool TerrainTile::LoadHorizon(const std::string& path, u32 expectedResolution)
    {
        if (!LoadFromFile(path))
            return false;
        if (TileResolution != expectedResolution)
        {
            OLO_CORE_ERROR("Horizon tile '{}' has {} posts per side, expected {}", path, TileResolution, expectedResolution);
            return false;
        }
        for (auto& sample : m_TerrainData->GetHeightData())
            sample = 4.0f * sample - 1.0f;
        return true;
    }

    bool TerrainTile::LoadHorizonForm(const std::string& shares, const std::string& cover)
    {
        if (!m_TerrainData)
            return false;
        auto form = TerrainForm::Load({}, shares, cover);
        if (!form)
            return false;
        m_TerrainData->SetForm(std::move(form));
        return true;
    }

    bool TerrainTile::MatchCentreBorder(const TerrainData& centre)
    {
        if (!m_TerrainData || !centre.HasCurrentCPUHeights() || centre.GetResolution() < 2 ||
            GridX < -1 || GridX > 1 || GridZ < -1 || GridZ > 1 || (GridX == 0 && GridZ == 0))
            return false;
        // Axis parallel to the shared edge spans the whole tile. The
        // perpendicular axis contributes just its endpoint. The four
        // diagonal tiles share a corner too.
        auto& heights = m_TerrainData->GetHeightData();
        const u32 last = m_TerrainData->GetResolution() - 1;
        if (last == 0)
            return false;
        const f32 step = 1.0f / static_cast<f32>(last);
        bool changed = false;
        if (GridX == 0 || GridZ == 0)
        {
            const auto& samples = centre.GetHeightData();
            const u32 n = centre.GetResolution();
            changed = static_cast<u32>(m_CentreEdge.Num()) != n;
            m_CentreEdge.SetNum(static_cast<i32>(n));
            for (u32 i = 0; i < n; ++i)
            {
                const u32 col = GridX == 0 ? i : (GridX > 0 ? n - 1 : 0);
                const u32 row = GridZ == 0 ? i : (GridZ > 0 ? n - 1 : 0);
                const f32 h = samples[row * n + col] * HeightScale;
                changed = changed || !Math::BitwiseEqual(m_CentreEdge[i], h);
                m_CentreEdge[i] = h;
            }
        }
        for (u32 z = GridZ < 0 ? last : 0; z <= (GridZ > 0 ? 0u : last); ++z)
            for (u32 x = GridX < 0 ? last : 0; x <= (GridX > 0 ? 0u : last); ++x)
            {
                auto& edge = heights[z * (last + 1) + x];
                const f32 height = centre.GetHeightAt(static_cast<f32>(GridX) + static_cast<f32>(x) * step,
                                                      static_cast<f32>(GridZ) + static_cast<f32>(z) * step);
                changed |= !Math::BitwiseEqual(edge, height);
                edge = height;
            }
        return changed;
    }

    void TerrainTile::BuildHorizonResources()
    {
        m_Material = nullptr; // recompute the weight maps from the edited border
        m_TerrainData->UploadToGPU();
        if (auto form = m_TerrainData->GetForm(); form && !form->UploadToGPU())
            m_TerrainData->SetForm(nullptr);
        m_ChunkManager = Ref<TerrainChunkManager>::Create();
        m_ChunkManager->GenerateHorizonChunk(*m_TerrainData, { WorldSizeX, WorldSizeZ }, HeightScale,
                                             { GridX, GridZ }, CentreEdgeMetres());
        SetState(State::Ready);
    }

    void TerrainTile::CreateFlat(u32 resolution, f32 defaultHeight)
    {
        OLO_PROFILE_FUNCTION();

        TArray<f32> heights;
        heights.Init(defaultHeight, static_cast<sizet>(resolution) * resolution);
        m_TerrainData = TerrainData::FromCPUHeights(resolution, std::move(heights));
        TileResolution = resolution;
    }

    void TerrainTile::BuildGPUResources(bool tessellationEnabled, f32 targetTriangleSize, f32 morphRegion)
    {
        OLO_PROFILE_FUNCTION();

        if (!m_TerrainData)
        {
            OLO_CORE_ERROR("TerrainTile[{},{}]: No terrain data to build GPU resources from", GridX, GridZ);
            return;
        }

        m_TerrainData->UploadToGPU();
        m_ChunkManager = Ref<TerrainChunkManager>::Create();
        m_ChunkManager->TessellationEnabled = tessellationEnabled;

        auto& quadtree = m_ChunkManager->GetQuadtree();
        auto& lodConfig = quadtree.GetConfig();
        lodConfig.TargetTriangleSize = targetTriangleSize;
        lodConfig.MorphRegion = morphRegion;

        m_ChunkManager->GenerateAllChunks(*m_TerrainData, WorldSizeX, WorldSizeZ, HeightScale);

        SetState(State::Ready);
        OLO_CORE_TRACE("TerrainTile[{},{}]: GPU resources built ({} chunks)", GridX, GridZ, m_ChunkManager->GetTotalChunks());
    }

    void TerrainTile::Unload()
    {
        OLO_PROFILE_FUNCTION();

        m_ChunkManager = nullptr;
        m_TerrainData = nullptr;
        m_CentreEdge.Reset();
        m_Material = nullptr;
        SetState(State::Unloaded);
    }

    void TerrainTile::StitchEdge(const TerrainTile& neighbor, u32 direction)
    {
        OLO_PROFILE_FUNCTION();

        if (!m_TerrainData || !neighbor.m_TerrainData)
        {
            return;
        }

        auto& myHeights = m_TerrainData->GetHeightData();
        const auto& neighborHeights = neighbor.m_TerrainData->GetHeightData();
        u32 myRes = m_TerrainData->GetResolution();
        u32 neighborRes = neighbor.m_TerrainData->GetResolution();

        if (myRes == 0 || neighborRes == 0)
        {
            return;
        }

        u32 edgeSamples = std::min(myRes, neighborRes);
        if (edgeSamples <= 1)
            return;

        switch (direction)
        {
            case 0: // +X edge: my last column = neighbor's first column
            {
                for (u32 z = 0; z < edgeSamples; ++z)
                {
                    f32 t = static_cast<f32>(z) / static_cast<f32>(edgeSamples - 1);
                    u32 myZ = static_cast<u32>(t * static_cast<f32>(myRes - 1));
                    u32 nZ = static_cast<u32>(t * static_cast<f32>(neighborRes - 1));
                    f32 avg = (myHeights[static_cast<sizet>(myZ) * myRes + (myRes - 1)] +
                               neighborHeights[static_cast<sizet>(nZ) * neighborRes]) *
                              0.5f;
                    myHeights[static_cast<sizet>(myZ) * myRes + (myRes - 1)] = avg;
                }
                break;
            }
            case 1: // -X edge: my first column = neighbor's last column
            {
                for (u32 z = 0; z < edgeSamples; ++z)
                {
                    f32 t = static_cast<f32>(z) / static_cast<f32>(edgeSamples - 1);
                    u32 myZ = static_cast<u32>(t * static_cast<f32>(myRes - 1));
                    u32 nZ = static_cast<u32>(t * static_cast<f32>(neighborRes - 1));
                    f32 avg = (myHeights[static_cast<sizet>(myZ) * myRes] +
                               neighborHeights[static_cast<sizet>(nZ) * neighborRes + (neighborRes - 1)]) *
                              0.5f;
                    myHeights[static_cast<sizet>(myZ) * myRes] = avg;
                }
                break;
            }
            case 2: // +Z edge: my last row = neighbor's first row
            {
                for (u32 x = 0; x < edgeSamples; ++x)
                {
                    f32 t = static_cast<f32>(x) / static_cast<f32>(edgeSamples - 1);
                    u32 myX = static_cast<u32>(t * static_cast<f32>(myRes - 1));
                    u32 nX = static_cast<u32>(t * static_cast<f32>(neighborRes - 1));
                    f32 avg = (myHeights[static_cast<sizet>(myRes - 1) * myRes + myX] +
                               neighborHeights[nX]) *
                              0.5f;
                    myHeights[static_cast<sizet>(myRes - 1) * myRes + myX] = avg;
                }
                break;
            }
            case 3: // -Z edge: my first row = neighbor's last row
            {
                for (u32 x = 0; x < edgeSamples; ++x)
                {
                    f32 t = static_cast<f32>(x) / static_cast<f32>(edgeSamples - 1);
                    u32 myX = static_cast<u32>(t * static_cast<f32>(myRes - 1));
                    u32 nX = static_cast<u32>(t * static_cast<f32>(neighborRes - 1));
                    f32 avg = (myHeights[myX] +
                               neighborHeights[static_cast<sizet>(neighborRes - 1) * neighborRes + nX]) *
                              0.5f;
                    myHeights[myX] = avg;
                }
                break;
            }
            default:
                break;
        }
    }
} // namespace OloEngine
