#pragma once

#include "OloEngine/Asset/Asset.h"
#include "OloEngine/Terrain/Foliage/Forest.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Terrain/TerrainForm.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <filesystem>
#include <iosfwd>
#include <span>
#include <string>
#include <optional>
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"

namespace OloEngine
{
    // The part of a .terrain.json recipe a game ships. Source DEMs and
    // authoring settings are unnecessary at runtime. Both paths are siblings
    // of the recipe, which also makes the dependency set relocatable.
    struct TerrainRecipe
    {
        std::filesystem::path Heightmap;
        std::filesystem::path HorizonDirectory;
        i32 Radius = 0;
        u32 TileResolution = 65;
        std::optional<ForestMask> Forest{};
        std::optional<TerrainFormSource> Form{};
        // Each horizon tile has a form_X_Z.png of shares beside its heights.
        bool HorizonForm = false;

        [[nodiscard]] static std::optional<TerrainRecipe> Read(const std::filesystem::path& file);
        [[nodiscard]] static std::optional<TerrainRecipe> Parse(std::istream& input, const std::filesystem::path& directory);
        [[nodiscard]] static std::string TileName(i32 x, i32 z);
        [[nodiscard]] static std::string FormName(i32 x, i32 z);
        [[nodiscard]] static std::string CoverName(i32 x, i32 z);
    };

    // The smallest region that holds both. A region of height samples is
    // (first x, first z, end x, end z), its ends exclusive.
    [[nodiscard]] inline std::optional<glm::uvec4> UniteHeightRegions(const std::optional<glm::uvec4>& a, const std::optional<glm::uvec4>& b)
    {
        if (!a || !b)
            return a ? a : b;
        return glm::uvec4(std::min(a->x, b->x), std::min(a->y, b->y), std::max(a->z, b->z), std::max(a->w, b->w));
    }

    class TerrainData : public Asset
    {
      public:
        TerrainData() = default;
        ~TerrainData() override = default;

        // Load a height map from a square 16-bit (or 8-bit) grey image and
        // upload it. `path` is opened as given: resolve a scene's stored
        // HeightmapPath with ResolveContentPath first.
        bool LoadFromFile(const std::string& path);

        // The game thread pins this same field before the first simulation
        // tick. Neither loading nor editing it requires a graphics context.
        [[nodiscard]] static Ref<TerrainData> LoadResident(const std::filesystem::path& path);
        [[nodiscard]] u64 GetRuntimeId() const noexcept
        {
            return m_RuntimeId;
        }
        [[nodiscard]] const std::optional<TerrainRecipe>& GetRecipe() const
        {
            return m_Recipe;
        }
        // The drawn form of a recipe's field (issue #2173). Loaded by the first view
        // that asks, never by a server. A failed load is logged once and not
        // repeated. Every call brings the form up to date with the heights.
        [[nodiscard]] Ref<TerrainForm> LoadForm(f32 heightScale);
        // A horizon tile's shares, decoded on its worker.
        void SetForm(Ref<TerrainForm> form)
        {
            m_Form = std::move(form);
        }
        [[nodiscard]] const Ref<TerrainForm>& GetForm() const
        {
            return m_Form;
        }
        // The tile of open ground (TerrainOpenGround::LoadDetail), for this terrain and the
        // horizon around it. Render thread. Null without one; a failed load is logged once.
        [[nodiscard]] const Ref<Texture2DArray>& LoadGroundDetail();
        // The material layers the form's shares go to. Cheap enough for every frame: the
        // names are looked up again only when `material` has other ones, so a missing layer
        // is logged once. Not tied to the weights being generated, because a loaded game or
        // Play can keep them (TerrainComponent::TakeMaterialOf) on a new height field.
        [[nodiscard]] const TerrainFormLayers& ResolveFormLayers(const TerrainMaterial* material);
        [[nodiscard]] const TerrainFormLayers& GetFormLayers() const
        {
            return m_FormLayers;
        }
        // `bounds` is a changed post rectangle, half open.
        void FollowFormEdit(glm::uvec4 bounds, f32 heightScale);
        [[nodiscard]] bool SetForestMask(std::optional<ForestMask> mask);

        // The ground a forest mask reads: the recipe's own heights at 40 m or so,
        // never the edited ones. A graded piste would otherwise move the trees
        // around it. Empty without a forest.
        [[nodiscard]] const TArray<f32>& GetForestGround() const
        {
            return m_ForestGround;
        }
        [[nodiscard]] u32 GetForestGroundResolution() const
        {
            return m_ForestGroundResolution;
        }

        // Supply all segments after a commit, undo or load. An empty set
        // restores the authored forest. No view or GPU is needed.
        [[nodiscard]] bool SetForestClearings(std::span<const ForestCorridor> corridors);
        [[nodiscard]] std::span<const ForestCorridor> GetForestClearings() const
        {
            return { m_Clearings.GetData(), static_cast<sizet>(m_Clearings.Num()) };
        }
        [[nodiscard]] u64 GetClearingRevision() const
        {
            return m_ClearingRevision;
        }

        // Normalised row-major replacement samples. Call Scene::EditTerrainHeights
        // for a field owned by a scene so derived resources follow the edit.
        [[nodiscard]] bool ReplaceRegion(u32 x, u32 z, u32 width, u32 depth, std::span<const f32> samples);

        // Where the field was edited since it was loaded or generated: a grade,
        // a sculpt stroke or its undo, erosion. A terrain built again from its
        // source can have other heights there, so what was derived from these
        // does not fit it. UploadToGPU alone records nothing: use
        // UploadRegionToGPU after a CPU edit.
        [[nodiscard]] const std::optional<glm::uvec4>& GetReplacedRegion() const
        {
            return m_ReplacedRegion;
        }

        // The decode half of LoadFromFile, with no TerrainData and no GPU in
        // the way: heights normalised to [0, 1], row-major, image row 0 first
        // (the tile's z = 0 edge). A headless runtime builds a height-map
        // terrain's collision and navmesh from this (Scene::CpuTerrainHeights),
        // so it must stay the one decoder: the body a server collides with and
        // the surface a client draws are then the same field. Logs and returns
        // false for a file that does not decode or is not square.
        [[nodiscard]] static bool DecodeHeightmapFile(const std::string& path, TArray<f32>& outHeights,
                                                      u32& outResolution);

        // Streamer workers prepare a new CPU field. Its first texture upload belongs to the render thread.
        [[nodiscard]] static Ref<TerrainData> FromCPUHeights(u32 resolution, TArray<f32> heights);

        // Create a flat heightmap of given resolution
        void CreateFlat(u32 resolution, f32 defaultHeight = 0.0f);

        // Generate procedural terrain using fBm simplex noise
        // seed: random seed, octaves: detail layers, frequency: base scale, amplitude: height variation
        // lacunarity: frequency multiplier per octave, persistence: amplitude multiplier per octave
        void GenerateProcedural(u32 resolution, i32 seed, u32 octaves = 6,
                                f32 frequency = 2.0f, f32 amplitude = 1.0f,
                                f32 lacunarity = 2.0f, f32 persistence = 0.5f);

        // Replace the heightmap wholesale with an externally generated field
        // (row-major, resolution × resolution, expected in [0, 1]). Re-uploads
        // to the GPU. Used by TerrainGenerator to push a procedurally shaped
        // height field without GenerateProcedural's fixed single-fBm formula.
        void SetHeights(u32 resolution, TArray<f32> heights);

        // CPU height query with bilinear interpolation — normalizedX/Z in [0, 1]
        [[nodiscard]] f32 GetHeightAt(f32 normalizedX, f32 normalizedZ) const;

        // Pick either face of the height field. The local direction is the
        // displacement per world metre; the returned parameter is a world distance.
        [[nodiscard]] std::optional<f32> PickRay(glm::vec3 origin, glm::vec3 direction,
                                                 glm::vec2 tileSize, f32 heightScale, f32 maxDistance) const;

        // CPU normal query from finite differences
        [[nodiscard]] glm::vec3 GetNormalAt(f32 normalizedX, f32 normalizedZ, f32 worldSizeX, f32 worldSizeZ, f32 heightScale) const;

        // The same two queries against a RAW height field, with no TerrainData
        // (and therefore no GL context) in the way. SetHeights() uploads to the
        // GPU, so a headless caller — the auto-material coverage tests, any
        // tool reasoning about a field it just generated — cannot go through the
        // members above. The members delegate here, so there is exactly one
        // implementation of the sampling convention and the slope metric that
        // TerrainGenerator::GenerateSplatmap classifies layers by.
        [[nodiscard]] static f32 SampleHeight(const TArray<f32>& heights, u32 resolution,
                                              f32 normalizedX, f32 normalizedZ);
        [[nodiscard]] static glm::vec3 SampleNormal(const TArray<f32>& heights, u32 resolution,
                                                    f32 normalizedX, f32 normalizedZ, f32 worldSizeX,
                                                    f32 worldSizeZ, f32 heightScale);
        // Slope in DEGREES from the surface normal — the quantity a
        // TerrainLayerRule's MinSlopeDeg/MaxSlopeDeg band is expressed in.
        [[nodiscard]] static f32 SampleSlopeDegrees(const TArray<f32>& heights, u32 resolution,
                                                    f32 normalizedX, f32 normalizedZ, f32 worldSizeX,
                                                    f32 worldSizeZ, f32 heightScale);

        [[nodiscard]] u32 GetResolution() const
        {
            return m_Resolution;
        }

        // ── Height-content revision (issue #1033) ──
        //
        // Bumped whenever the height SAMPLES change, as opposed to the vector
        // that holds them. Consumers that cache something derived from this
        // field need it because the obvious identity — the heights vector's
        // address and size — does not move when the contents do: SyncFromGPU()
        // refreshes an already-correctly-sized mirror with resize() + memcpy, so
        // a GPU sculpt rewrites every sample at the same address, and a CPU brush
        // stroke through the non-const GetHeightData() does the same.
        //
        // A cache keyed on the address alone therefore looks valid forever while
        // the terrain visibly changes underneath it. WaterShoreDepthSystem's
        // seabed field was exactly that: the surf line would keep shoaling
        // against the coastline the terrain had when the scene loaded.
        //
        // It is a counter and not a dirty flag on purpose — a flag cannot
        // distinguish "edited, consumed, edited again" from "not edited".
        [[nodiscard]] u64 GetHeightRevision() const
        {
            return m_HeightRevision;
        }
        // No range while GPU content awaits CPU sync; callers must cull conservatively.
        [[nodiscard]] std::optional<glm::vec2> GetHeightRange() const;

        // ── The CPU/GPU height sync point (issue #716) ──
        //
        // Since the sculpt brush and hydraulic erosion became GPU-resident, the
        // GPU heightmap — not m_Heights — is the source of truth during
        // authoring. m_Heights is a MIRROR, refreshed lazily here and nowhere
        // else, which is what lets the authoring path run without a per-operation
        // readback while every CPU consumer (physics height field, quadtree
        // pyramid, chunk rebuild, tile stitching, save/export, height queries)
        // keeps reading a correct field.
        //
        // Both accessors sync, so a consumer cannot silently read a stale mirror:
        // that failure mode is invisible — the terrain looks right and gameplay
        // disagrees with it — which is precisely why the sync is here rather than
        // left to each of the twelve call sites to remember.
        [[nodiscard]] const TArray<f32>& GetHeightData() const
        {
            SyncFromGPU();
            return m_Heights;
        }
        // The non-const form hands out a writable mirror, so the CPU becomes
        // authoritative again the moment a caller uses it; the caller still owes
        // the matching UploadToGPU / UploadRegionToGPU, exactly as before.
        [[nodiscard]] TArray<f32>& GetHeightData()
        {
            SyncFromGPU();
            return m_Heights;
        }

        // Declare the GPU copy newer than the CPU mirror. Called by the GPU brush
        // and by erosion after their dispatches; the next CPU consumer pays for
        // one readback, and a consumer-free stroke pays for none at all.
        // `region` is where the heights changed; none means anywhere.
        void MarkGPUModified(const std::optional<glm::uvec4>& region = std::nullopt)
        {
            m_CPUMirrorStale = true;
            m_HeightBoundsValid = false;
            ++m_HeightRevision; // GPU content changed immediately, before deferred CPU sync
            RecordEditedRegion(region.value_or(glm::uvec4(0, 0, m_Resolution, m_Resolution)));
        }

        // Pull the GPU heightmap back into the CPU mirror if it is stale. This is
        // the ONE readback left on the terrain authoring path — const because
        // refreshing a mirror is not a logical mutation, and every read accessor
        // above needs to be able to call it.
        void SyncFromGPU() const;

        [[nodiscard]] bool IsCPUMirrorStale() const
        {
            return m_CPUMirrorStale;
        }
        // Check after SyncFromGPU when a caller requires authoritative heights.
        [[nodiscard]] bool HasCurrentCPUHeights() const
        {
            return !m_CPUMirrorStale && !m_CPUMirrorUnavailable;
        }
        [[nodiscard]] Ref<Texture2D> GetGPUHeightmap() const
        {
            return m_GPUHeightmap;
        }

        // Re-upload full heightmap to GPU (call after CPU edits)
        void UploadToGPU();

        // Re-upload a rectangular region to GPU (partial update for brush editing)
        void UploadRegionToGPU(u32 x, u32 y, u32 width, u32 height);

        // Export heightmap to file
        // R32F raw format: direct float array dump (resolution × resolution × 4 bytes)
        bool ExportRawR32F(const std::string& path) const;
        // R16 raw format: quantized to 16-bit unsigned (resolution × resolution × 2 bytes)
        bool ExportRawR16(const std::string& path) const;

        // Asset interface
        static AssetType GetStaticType()
        {
            return AssetType::Terrain;
        }
        AssetType GetAssetType() const override
        {
            return GetStaticType();
        }

      private:
        [[nodiscard]] static u64 NextRuntimeId() noexcept;
        void SurveyForestGround();
        void ForgetForm();

        void RecordEditedRegion(const glm::uvec4& region);

        u64 m_RuntimeId = NextRuntimeId();
        std::optional<TerrainRecipe> m_Recipe;
        TArray<f32> m_ForestGround;
        u32 m_ForestGroundResolution = 0;
        Ref<TerrainForm> m_Form;
        TArray<f32> m_SurveyedHeights; // the recipe's own heights, once a form is loaded
        TerrainFormLayers m_FormLayers;
        TArray<FString> m_FormLayerNames; // of the material they were looked up in
        bool m_FormTried = false;
        Ref<Texture2DArray> m_GroundDetail;
        bool m_GroundDetailTried = false;
        TArray<ForestCorridor> m_Clearings;
        u64 m_ClearingRevision = 0;
        u32 m_Resolution = 0; // Heightmap is m_Resolution × m_Resolution
        std::optional<glm::uvec4> m_ReplacedRegion;
        // Mutable because SyncFromGPU() refreshes them from a const read
        // accessor — see the sync-point comment above.
        mutable TArray<f32> m_Heights; // Row-major CPU MIRROR of the heightmap, [0, 1]
        // Bumped whenever CPU or GPU height CONTENT changes — see
        // GetHeightRevision(). Mutable because SyncFromGPU() is const.
        mutable u64 m_HeightRevision = 0;
        mutable glm::vec2 m_CachedHeightRange{ 0.0f };
        mutable u64 m_CachedHeightRevision = ~u64{ 0 };
        mutable bool m_CPUMirrorStale = false;
        mutable bool m_CPUMirrorUnavailable = false;
        mutable bool m_HeightBoundsValid = true;
        Ref<Texture2D> m_GPUHeightmap; // R32F GPU texture — authoritative while authoring
    };
} // namespace OloEngine
