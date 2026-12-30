#pragma once

#include "OloEngine/Containers/Array.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/ShaderConstants.h"
#include "OloEngine/Renderer/Shadow/CascadeShadowCache.h"
#include "OloEngine/Renderer/Shadow/ShadowAtlas.h"
#include "OloEngine/Renderer/Shadow/ShadowTechnique.h"
#include "OloEngine/Renderer/Shadow/VirtualShadowMap.h"
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace OloEngine
{
    class Shader;
    class EditorCamera;

    struct ShadowSettings
    {
        u32 Resolution = static_cast<u32>(ShaderConstants::SHADOW_MAP_SIZE);
        // Resolution of the local-light shadow atlas (issue #435). One square
        // DEPTH32F texture shared by every shadowed spot / point light; tiles
        // are allocated by priority (see ShadowAtlas.h). 4096² ≈ 64 MB.
        u32 AtlasResolution = 4096;
        // Directional CSM constant depth bias, in SHADOW-MAP TEXELS of the
        // cascade doing the lookup (issue #1119). The shader converts it to
        // that cascade's normalized depth from the light-space matrix, so one
        // authored number means the same physical offset in every cascade and
        // at every MaxShadowDistance. It used to be a raw normalized-depth
        // number, which is why the sample scenes rendered ground shadows 2-13 m
        // clear of their casters at the engine default.
        f32 DepthBiasTexels = ShaderConstants::SHADOW_CSM_DEPTH_BIAS_TEXELS;
        // Local-light ATLAS depth bias, in TEXELS of the entry's tile at the
        // receiver (#1533; see ShadowAtlasBias.h). Separate from DepthBiasTexels
        // because the two convert differently (perspective entry vs orthographic
        // cascade) and because routing the directional light's number into the
        // spot / point lookups - which is what a single shared field did - made
        // an unrelated light's authoring decide how local shadows biased.
        f32 AtlasDepthBiasTexels = ShaderConstants::SHADOW_ATLAS_DEPTH_BIAS_TEXELS;
        // Receiver offset along the shading normal, in WORLD METRES, applied
        // before the light-space projection (the VSM normal offset's unit).
        // It does NOT scale with the cascade - 0.01 is one centimetre in every
        // scene - and it is not what displaces a shadow from its caster; see
        // DepthBiasTexels for that.
        f32 NormalBias = 0.01f;
        // The same offset in TEXELS of the cascade sampled, times the sine of
        // the angle between the surface and the light (#2215, PBRCommon.glsl's
        // oloCascadeReceiver). It is what clears a cascade's self-shadowing at
        // every sun height, so DepthBiasTexels can stay near 1. The VSM and the
        // atlas have their own 1.5 texels and do not read it.
        f32 NormalBiasTexels = 0.0f;
        // With SoftShadows (PCSS) on, Softness is the light's apparent size — it
        // scales both the blocker-search region and the penumbra width, so larger
        // values give softer, more spread-out shadow edges. With PCSS off it
        // scales the legacy fixed PCF kernel. Range ~0.5..4 is sensible.
        f32 Softness = 1.0f;
        f32 MaxShadowDistance = 200.0f;
        f32 CascadeSplitLambda = 0.5f; // Practical split scheme blending factor
        // How far the first cascade reaches for a viewer on the ground, in
        // metres; it grows with the viewer's height (CascadeLayout.h, #2215).
        // 0: the splits follow CascadeSplitLambda from the near plane instead.
        f32 FirstCascadeDistance = 0.0f;
        bool Enabled = true;
        // Percentage-Closer Soft Shadows: contact-hardening variable-penumbra
        // filtering (sharp where the occluder touches the receiver, softening with
        // distance). Off falls back to the legacy fixed 3x3 hardware PCF.
        // Default OFF: a live A/B on SponzaCSM (RTX 4090, 1080p, 2026-07-02)
        // measured PCSS at ~43 ms of a 46.6 ms scene pass vs ~3 ms with PCF —
        // PCSS is an Ultra-tier opt-in (see QualityTiering), not the baseline.
        bool SoftShadows = false;

        // Virtual Shadow Maps (issue #702). When VSM.Enabled, the directional
        // light's shadows come from the sparse page table instead of the four CSM
        // cascades above; Resolution / CascadeSplitLambda are then unused for the
        // directional light and the local-light ATLAS is unaffected either way.
        // Off by default — see VirtualShadowMapSettings::Enabled for the caster
        // types VSM does not yet cover.
        VirtualShadowMapSettings VSM{};
        // The static cache of the far cascades (#2091; CascadeShadowCache.h).
        // Unused while the VSM owns the directional light.
        CascadeCacheSettings CascadeCache{};

        // Hybrid ray-traced shadows (issue #1056). Which MECHANISM answers
        // "is this point in shadow?" — every field above selects a variant
        // WITHIN the shadow-map tier (which projection, which filter), so the
        // one knob that switches tiers lives in its own type. See
        // ShadowTechnique.h for why this is not a RenderingPath.
        //
        // ShadowMap by default and permanently supported: #979 is explicit
        // that raster shadow maps stay a tier and the ray-traced fallback, not
        // code on the way out. Asking for RayTraced on a device that cannot
        // deliver it is not an error — it falls back, counted, with a reason.
        ShadowTechnique Technique = ShadowTechnique::ShadowMap;
        RayTracedShadowSettings RayTraced{};
    };

    // @brief Manages shadow map textures, light-space matrices, and UBO uploads
    //
    // Owns the CSM Texture2DArray (4 cascades for the directional light) and
    // the budgeted local-light shadow ATLAS (issue #435): one large depth
    // texture whose square tiles hold every prioritised spot shadow and
    // point-light cube face. Entry selection/packing happens scene-side via
    // ShadowAtlas::Allocate; this class stores the resulting per-entry
    // light-space matrices + tile rects and uploads them to the ShadowData UBO.
    class ShadowMap
    {
      public:
        static constexpr u32 MAX_CSM_CASCADES = UBOStructures::ShadowUBO::MAX_CSM_CASCADES;
        static constexpr u32 MAX_SHADOW_ATLAS_ENTRIES = UBOStructures::ShadowUBO::MAX_SHADOW_ATLAS_ENTRIES;

        ShadowMap() = default;
        ~ShadowMap() = default;

        void Init(const ShadowSettings& settings = {});
        void Shutdown();

        // --- Per-frame operations ---

        // Compute CSM cascade splits and light-space matrices for a directional light.
        // `cameraHeightAboveGround` (metres) is read only with
        // ShadowSettings::FirstCascadeDistance; without one the first cascade
        // keeps the size it had.
        void ComputeCSMCascades(
            const glm::vec3& lightDirection,
            const glm::mat4& cameraView,
            const glm::mat4& cameraProjection,
            f32 cameraNear,
            f32 cameraFar,
            std::optional<f32> cameraHeightAboveGround = std::nullopt);

        // --- Shadow atlas entries (issue #435) ---

        // Light-space matrix builders. Pure; the scene composes these with the
        // ShadowAtlas allocation to fill entries.
        [[nodiscard]] static glm::mat4 BuildSpotLightMatrix(
            const glm::vec3& position,
            const glm::vec3& direction,
            f32 outerCutoffDegrees,
            f32 range);
        // 6 face VP matrices in +X,-X,+Y,-Y,+Z,-Z order (the face order the
        // shader's atlasCubeFace() helper selects by dominant axis).
        [[nodiscard]] static std::array<glm::mat4, 6> BuildPointLightFaceMatrices(
            const glm::vec3& position,
            f32 range);

        // One shadow-atlas CANDIDATE of the current frame, recorded by the Scene
        // shadow setup right after ShadowAtlas::Allocate ran (issue #607).
        //
        // ShadowAtlas::Allocate is a pure ranking + packing function whose inputs
        // (which light, what score) and losers (the casters that were starved)
        // evaporate the moment Scene's loop ends — only the winners' matrices and
        // tile rects survive, in the UBO. That makes a shadow-prioritisation bug
        // (a starved caster, a light packed at a 256px tile it needed 1024 for)
        // invisible in a screenshot AND unqueryable afterwards. Keeping the full
        // candidate list for the frame is what makes olo_shadow_atlas_layout able
        // to answer "why is this light's shadow missing / blocky?".
        //
        // Cleared by BeginFrame(), so it always describes the frame just set up.
        struct AtlasCasterRecord
        {
            u64 LightEntity = 0; // owning light entity's UUID (0 when unknown)
            ShadowAtlas::CasterType Type = ShadowAtlas::CasterType::Spot;
            // Which component produced it: "SpotLight" / "PointLight" / "SphereAreaLight".
            // Sphere-area lights compete as 6-face point casters, so Type alone
            // cannot distinguish them.
            const char* SourceKind = "SpotLight";
            f32 Score = 0.0f;       // ShadowAtlas::ComputeScore (0 = culled / not worth a tile)
            bool Allocated = false; // false = STARVED this frame (out of entries / lights / atlas space)
            u32 Rank = 0;           // priority rank among the ALLOCATED casters (0 = highest score); meaningless when starved
            u32 BaseEntry = 0;      // first atlas entry index (valid only when Allocated)
            u32 EntryCount = 0;     // 1 for spot, 6 for a point/sphere-area cube (valid only when Allocated)
        };

        // Replace this frame's candidate record (Scene calls it once, after the
        // allocation). Kept separate from SetAtlasEntry so the hot upload path is
        // untouched — this is diagnostics-only state.
        void SetAtlasLayout(std::span<const AtlasCasterRecord> layout)
        {
            m_AtlasLayout.Reset();
            m_AtlasLayout.Append(layout.data(), static_cast<i64>(layout.size()));
        }
        [[nodiscard]] std::span<const AtlasCasterRecord> GetAtlasLayout() const
        {
            return { m_AtlasLayout.GetData(), static_cast<sizet>(m_AtlasLayout.Num()) };
        }

        // Rank + pack this frame's shadow candidates into the atlas (issue
        // #718). Thin forwarder to a PersistentAllocator owned here (rebuilt
        // by Init()/SetSettings() whenever AtlasResolution changes) instead
        // of the pure ShadowAtlas::Allocate() free function, so a caster that
        // keeps ranking into the accepted set keeps its EXISTING tile across
        // frames rather than the whole atlas being repacked from nothing
        // every call. See ShadowAtlas::PersistentAllocator for the reuse/free
        // rules; candidates should set UserData to a stable per-light
        // identity (e.g. the owning entity's UUID) to benefit from reuse.
        [[nodiscard]] ShadowAtlas::Result AllocateAtlasTiles(
            std::span<const ShadowAtlas::Candidate> candidates,
            u32 maxEntries = MAX_SHADOW_ATLAS_ENTRIES,
            u32 maxLights = ShadowAtlas::kMaxShadowedLights)
        {
            return m_AtlasAllocator.Allocate(candidates, maxEntries, maxLights);
        }

        // Store one atlas entry (world-space light VP + pixel tile rect).
        void SetAtlasEntry(u32 entryIndex, const glm::mat4& lightVP, const ShadowAtlas::TileRect& rect);
        void SetAtlasEntryCount(u32 count)
        {
            m_UBOData.AtlasEntryCount = static_cast<i32>(std::min(count, MAX_SHADOW_ATLAS_ENTRIES));
        }

        [[nodiscard]] u32 GetAtlasEntryCount() const
        {
            return static_cast<u32>(m_UBOData.AtlasEntryCount);
        }
        // Out-of-range indices mirror SetAtlasEntry's silent tolerance: they
        // read a benign fallback (identity / zero-sized rect) instead of
        // indexing past the backing arrays.
        [[nodiscard]] const glm::mat4& GetAtlasEntryMatrix(u32 entryIndex) const
        {
            static const glm::mat4 s_Identity{ 1.0f };
            return (entryIndex < MAX_SHADOW_ATLAS_ENTRIES) ? m_AtlasEntryWorldMatrices[entryIndex] : s_Identity;
        }
        [[nodiscard]] const ShadowAtlas::TileRect& GetAtlasEntryRect(u32 entryIndex) const
        {
            static constexpr ShadowAtlas::TileRect s_Empty{};
            return (entryIndex < MAX_SHADOW_ATLAS_ENTRIES) ? m_AtlasEntryRects[entryIndex] : s_Empty;
        }

        // Upload all shadow data to the UBO. The light-space matrices are
        // stored world-space; they are shifted into camera-relative space
        // (issue #429) by `renderOrigin` on upload so the shadow sampling in
        // the lit pass matches the render-relative world positions. The shadow
        // *render* pass applies the same shift to the same matrices and to the
        // casters, so the two stay consistent. Pass
        // Renderer3D::GetRenderOrigin(); (0,0,0) is a no-op near origin.
        void UploadUBO(const glm::vec3& renderOrigin = glm::vec3(0.0f));

        // Bind the CSM texture array to the shadow texture slot
        void BindCSMTexture(u32 slot = ShaderBindingLayout::TEX_SHADOW) const;

        // Bind the local-light shadow atlas (1-layer depth array)
        void BindAtlasTexture(u32 slot = ShaderBindingLayout::TEX_SHADOW_ATLAS) const;

        // --- Accessors ---

        [[nodiscard]] const Ref<Texture2DArray>& GetCSMTextureArray() const
        {
            return m_CSMTextureArray;
        }
        [[nodiscard]] const Ref<Texture2DArray>& GetAtlasTextureArray() const
        {
            return m_AtlasTexture;
        }

        // THE OPAQUE COPIES (#1533): the cascades and the local-light atlas as
        // they stand before any groom casts into them. A groom's strands sample
        // THESE for the scene's occlusion AT THEIR OWN POSITION -- the body they
        // grow on and every other opaque caster -- while the coat's own
        // extinction stays the density volume's, so nothing is counted twice.
        // Every other receiver samples the full maps, fur and all. The arrays
        // grow to hold them once a groom casts and receives (the layers double
        // the arrays' memory); written by ShadowRenderPass after the opaque
        // casters and before the grooms, and valid only for the frame that wrote
        // them. See groom-into-the-shadow-techniques.md rule 8.
        enum class OpaqueCopy : u8
        {
            Cascades,
            Atlas,
        };
        /// WHERE THE COPIES LIVE (#1533): in the upper layers of the cascade and
        /// atlas arrays themselves, cascade i at OPAQUE_CSM_LAYER_BASE + i and the
        /// atlas at OPAQUE_ATLAS_LAYER. One binding then gives a groom both the
        /// opaque map, sampled at the strand, and the full one, sampled at its
        /// coat's light-exit point for another groom's fur -- separate copy
        /// textures needed four more texture bindings, and the namespace sits at
        /// GL 4.6's 80. GroomStrand.glsl's OLO_GROOM_OPAQUE_* are the twins.
        static constexpr u32 OPAQUE_CSM_LAYER_BASE = MAX_CSM_CASCADES;
        static constexpr u32 OPAQUE_ATLAS_LAYER = 1u;
        /// True when the arrays carry the opaque layers. The first call asks for
        /// them and answers false: they are added at the next BeginFrame, before
        /// the frame hands out a shadow handle, so no frame samples a texture
        /// replaced under it. That one frame keeps the light-exit receiver.
        bool EnsureOpaqueCopy(OpaqueCopy which);
        void SetOpaqueCopyWritten(OpaqueCopy which, bool written)
        {
            m_OpaqueWritten[static_cast<sizet>(which)] = written;
        }
        [[nodiscard]] bool IsOpaqueCopyWritten(OpaqueCopy which) const
        {
            return m_OpaqueLayers && m_OpaqueWritten[static_cast<sizet>(which)];
        }
        [[nodiscard]] bool HasOpaqueLayers() const
        {
            return m_OpaqueLayers;
        }
        /// Adds the opaque layers EnsureOpaqueCopy asked for. Called by
        /// RenderPipeline::PrepareFrame BEFORE it hands the frame its shadow
        /// handles: the scene's BeginFrame runs after them, and an array replaced
        /// there left every receiver sampling the released one for a frame --
        /// the whole scene read as shadowed.
        void ApplyPendingOpaqueLayers();
        [[nodiscard]] u32 GetCSMRendererID() const;
        [[nodiscard]] u32 GetAtlasRendererID() const;

        // Identity siblings (issue #691). BOTH currencies are
        // kept on purpose and the split is by CONSUMER, not by preference:
        //
        //   * the bind path (CommandDispatch's redundant-bind cache) takes
        //     handles — that cache is keyed on them now, which is what makes a
        //     stale entry unable to collide with a recycled GL name;
        //   * the graph path (RenderPipeline's DeclareTransientTexture /
        //     blackboard import) still takes raw ids, because importing by
        //     handle leaves RenderGraph::ResolveTexture answering 0 and that is
        //     what the MCP capture endpoints read. See
        //     docs/agent-rules/rhi-abstraction-boundary.md.
        //
        // The pipeline FINGERPRINT reads the handles, not the ids: Shutdown()
        // deletes these textures before Init() recreates them on a resolution
        // change, so GL may reissue the same names and a raw-id hash would not
        // see the recreate at all — the same defect the DDGI atlases had.
        [[nodiscard]] RHI::ResourceHandle GetCSMHandle() const;
        [[nodiscard]] RHI::ResourceHandle GetAtlasHandle() const;

        // Render-graph resource names of the two raw-depth views below (issue
        // #607). They are pass-owned raw GL texture views, so until they are
        // declared under a stable name both olo_render_list_targets and
        // olo_render_capture_target are blind to them and the PCSS blocker
        // search's actual input cannot be inspected from an agent session.
        // Pinned here (not spelled at the declaration site) so the name the
        // pipeline declares and the name a tool asks for cannot drift.
        static constexpr const char* kCSMRawTargetName = "ShadowCSMRaw";
        static constexpr const char* kAtlasRawTargetName = "ShadowAtlasRaw";

        // Raw-depth (comparison-OFF) views aliasing the CSM / atlas depth
        // textures, bound as plain sampler2DArray so the PCSS blocker search
        // can read raw occluder depth (the hardware sampler2DArrayShadow only
        // yields the comparison result). Created alongside the textures in
        // Init(); null until then. See Renderer::CreateDepthArrayCompareOffView.
        //
        // The `GetCSMRawRendererID` / `GetAtlasRawRendererID` native accessors
        // that used to sit here are GONE (issue #890). Their only caller was
        // RenderPipeline's raw-view declaration gate, which now asks the
        // identity — a native id is not something to decide on, and these two
        // read 0 on Vulkan for every resource by design.
        //
        // A texture VIEW is a distinct GPU object from the array it aliases, so
        // it carries its own identity rather than borrowing the array's — see
        // CreateDepthArrayCompareOffViewHandle.
        [[nodiscard]] RHI::ResourceHandle GetCSMRawHandle() const
        {
            return m_CSMRawViewHandle;
        }
        [[nodiscard]] RHI::ResourceHandle GetAtlasRawHandle() const
        {
            return m_AtlasRawViewHandle;
        }

        // Placeholder shadow textures for when no real shadow map is available
        // this frame. Some drivers validate the bound texture target at draw
        // time when a sampler2DArrayShadow uniform exists, even if the shader
        // guards the actual sample with a uniform flag. These return 1x1
        // depth-comparison textures of the correct target. Lazy-initialised on
        // first call; freed in ShutdownPlaceholders(). Must be called from the
        // render thread. The atlas shares the CSM placeholders (same
        // sampler2DArrayShadow target).
        [[nodiscard]] static u32 GetCSMPlaceholderRendererID();
        [[nodiscard]] static u32 GetAtlasPlaceholderRendererID();
        [[nodiscard]] static RHI::ResourceHandle GetCSMPlaceholderHandle();
        [[nodiscard]] static RHI::ResourceHandle GetAtlasPlaceholderHandle();
        // Comparison-OFF raw-depth placeholders (plain sampler2DArray) for the
        // PCSS raw-view slots when no real shadow map is bound this frame.
        [[nodiscard]] static u32 GetCSMRawPlaceholderRendererID();
        [[nodiscard]] static u32 GetAtlasRawPlaceholderRendererID();
        [[nodiscard]] static RHI::ResourceHandle GetCSMRawPlaceholderHandle();
        [[nodiscard]] static RHI::ResourceHandle GetAtlasRawPlaceholderHandle();
        // Release placeholder textures. Called at renderer shutdown.
        static void ShutdownPlaceholders();

        [[nodiscard]] const glm::mat4& GetCSMMatrix(u32 cascade) const
        {
            return m_UBOData.DirectionalLightSpaceMatrices[cascade];
        }
        [[nodiscard]] const glm::vec4& GetCascadePlaneDistances() const
        {
            return m_UBOData.CascadePlaneDistances;
        }

        // The cascades whose matrices ComputeCSMCascades built for the static
        // cache this frame (#2091), bit c for cascade c: ShadowRenderPass caches
        // exactly these. 0 when the cache is off or no directional light cast.
        [[nodiscard]] u32 GetCachedCascadeMask() const
        {
            return m_CachedCascadeMask;
        }
        // Forgets the cached cascades' matrix history -- the latched sun, the
        // cells and the cover radii (#2091) -- so the next ComputeCSMCascades
        // builds them from its own inputs alone. A frame-sequence restart calls
        // it: with the hysteresis kept, the cascades after a restart depended on
        // the cameras that came before it.
        void ResetCachedCascadeState()
        {
            for (auto& latch : m_CachedSunLatches)
                latch.Reset();
            m_CachedCells = {};
            m_CachedCoverRadius = {};
            m_FirstCascadeStep = 0;
        }

        // One texel of cascade c, in world metres, as this frame built it.
        [[nodiscard]] f32 GetCascadeTexelWorldSize(u32 cascade) const
        {
            return cascade < MAX_CSM_CASCADES ? m_CascadeTexelWorldSize[cascade] : 0.0f;
        }

        // The cached cascades' static layers (#2091): one layer per cascade
        // from `firstCachedCascade` on, cascade c at layer c - firstCachedCascade,
        // in the cascade array's format and size. Created or recreated here
        // when the resolution or the first cached cascade changed (the caller
        // must then treat every layer as empty), on the render thread outside
        // any recording region. Null when no cascade is cached.
        const Ref<Texture2DArray>& EnsureCascadeStaticCache(u32 firstCachedCascade);
        void ReleaseCascadeStaticCache()
        {
            m_CSMStaticCache.Reset();
        }
        [[nodiscard]] const Ref<Texture2DArray>& GetCascadeStaticCache() const
        {
            return m_CSMStaticCache;
        }
        // Whether the directional CSM was requested THIS frame (#1342 memory report).
        [[nodiscard]] bool IsDirectionalShadowRequested() const
        {
            return m_UBOData.DirectionalShadowEnabled != 0;
        }
        // True when at least one light requested shadows THIS frame — the
        // directional CSM (set by ComputeCSMCascades) or any atlas entry.
        // Populated during Scene shadow setup and reset by BeginFrame(), so it
        // is a per-frame signal, distinct from the global IsEnabled() toggle.
        // Used to skip the entire ShadowRenderPass (and its ×N cascade/entry
        // re-submission) when no light casts shadows — see issue #522.
        [[nodiscard]] bool AnyShadowsRequested() const
        {
            // The VSM local-light count is the THIRD source (issue #703), and it
            // is not optional: with local lights on the page table, the atlas
            // entry count is zero by construction, so a lamp-lit scene with no
            // sun would answer "no shadows requested", ShadowRenderPass would be
            // skipped whole, and no page would ever be allocated or rasterized —
            // an unshadowed frame with nothing in the log.
            return m_UBOData.DirectionalShadowEnabled != 0 ||
                   m_UBOData.AtlasEntryCount > 0 ||
                   m_VirtualShadowMap.GetLocalLightCount() > 0;
        }

        [[nodiscard]] u32 GetResolution() const
        {
            return m_Settings.Resolution;
        }
        [[nodiscard]] u32 GetAtlasResolution() const
        {
            return m_Settings.AtlasResolution;
        }
        [[nodiscard]] const ShadowSettings& GetSettings() const
        {
            return m_Settings;
        }
        void SetSettings(const ShadowSettings& settings);

        [[nodiscard]] bool IsEnabled() const
        {
            return m_Settings.Enabled;
        }
        void SetEnabled(bool enabled)
        {
            m_Settings.Enabled = enabled;
            // The VSM learns the global switch in BeginFrame; tell it now as well,
            // so a settings change made before the next frame sees this state and
            // not the last frame's (#1533).
            m_VirtualShadowMap.SetSuppressed(!enabled);
        }

        void SetDirectionalShadowEnabled(bool enabled)
        {
            m_UBOData.DirectionalShadowEnabled = enabled ? 1 : 0;
        }
        void SetCascadeDebugEnabled(bool enabled)
        {
            m_UBOData.CascadeDebugEnabled = enabled ? 1 : 0;
        }

        // Publish which light reads which channel of the ray-traced shadow mask
        // (issue #1056). Called by RayTracedShadowPass from INSIDE the frame,
        // after its draws — that pass is the only place that knows whether the
        // mask was really produced, so it is the only place allowed to turn the
        // branch on. Writes just the two routing lanes rather than re-uploading
        // the 4 KB block; every other field went up with UploadUBO already.
        //
        // `active` false is the FALLBACK, and it is the default state: the
        // block is uploaded with the branch off, so a frame where this is never
        // called leaves the lighting shader on the shadow-map path by
        // construction rather than by remembering to reset a flag.
        void SetRayTracedShadowRouting(const std::array<i32, 4>& lightIndicesByChannel, bool active);
        [[nodiscard]] bool IsCascadeDebugEnabled() const
        {
            return m_UBOData.CascadeDebugEnabled != 0;
        }

        // Reset per-frame state (call at BeginScene)
        void BeginFrame();

        // The directional Virtual Shadow Map (issue #702). Owned here rather than
        // by ShadowRenderPass because the LIT passes need it too — a consumer asks
        // for the shadow map, and which directional technique is behind it is not
        // its business. Inactive (and cheap) unless Settings.VSM.Enabled.
        [[nodiscard]] VirtualShadowMap& GetVirtualShadowMap()
        {
            return m_VirtualShadowMap;
        }
        [[nodiscard]] const VirtualShadowMap& GetVirtualShadowMap() const
        {
            return m_VirtualShadowMap;
        }
        // True when the directional light should read the page table instead of
        // the CSM cascades. Every branch between the two techniques asks THIS, so
        // a VSM that failed to initialise silently falls back rather than leaving
        // the frame unshadowed.
        [[nodiscard]] bool IsVirtualShadowMapActive() const
        {
            return m_VirtualShadowMap.IsActive();
        }

        // Accessors for shadow-pass rendering UBOs (shared across frames).
        // GetShadowModelUBO was retired alongside the renderer's ModelMatrixUBO;
        // shadow shaders now read transforms from the engine-wide InstanceBuffer
        // at binding 15 (see Renderer3D::GetModelInstanceBuffer()).
        [[nodiscard]] Ref<UniformBuffer>& GetShadowCameraUBO()
        {
            return m_ShadowCameraUBO;
        }
        [[nodiscard]] Ref<UniformBuffer>& GetShadowAnimationUBO()
        {
            return m_ShadowAnimationUBO;
        }

      private:
        // Compute frustum corners in world space for a given view-projection sub-frustum
        static std::array<glm::vec3, 8> GetFrustumCornersWorldSpace(
            const glm::mat4& projection,
            const glm::mat4& view);

        // Apply texel snapping to a light ortho matrix for stable CSM
        static glm::mat4 SnapToTexelGrid(
            const glm::mat4& lightProjection,
            const glm::mat4& lightView,
            u32 shadowMapResolution);

      private:
        ShadowSettings m_Settings;
        // Resource recreation must preserve explicit settings written after startup.
        bool m_StartupSettingsApplied = false;

        // Shadow map textures
        Ref<Texture2DArray> m_CSMTextureArray; // 4 layers for CSM cascades
        Ref<Texture2DArray> m_CSMStaticCache;  // the cached cascades' static layers (#2091)
        // EnsureCascadeStaticCache's retry pacing after a failed allocation,
        // and the size it last asked for (resolution << 8 | layers).
        CascadeShadowCache::RetryBackoff m_CSMStaticCacheRetry;
        u64 m_CSMStaticCacheRequest = 0;
        Ref<Texture2DArray> m_AtlasTexture; // 1-layer local-light shadow atlas (issue #435)
        // The opaque layers (#1533): asked for, carried, and written this frame.
        bool m_OpaqueLayers = false;
        bool m_OpaqueLayersRequested = false;
        std::array<bool, 2> m_OpaqueWritten{};
        // Creates / releases the two depth arrays and their raw views, at the
        // layer count m_OpaqueLayers decides.
        void CreateDepthArrays();
        void ReleaseDepthArrays();

        // Comparison-OFF raw-depth views of the two depth textures above (for
        // PCSS blocker search). Owned GL texture-view objects; deleted in Shutdown().
        // Identities for the two views above, minted by the facade's handle
        // form and retired by DeleteTexture(handle) (which unregisters too).
        RHI::ResourceHandle m_CSMRawViewHandle{};
        RHI::ResourceHandle m_AtlasRawViewHandle{};

        // World-space atlas entry state (UBO carries the camera-relative copies)
        std::array<glm::mat4, MAX_SHADOW_ATLAS_ENTRIES> m_AtlasEntryWorldMatrices{};
        std::array<ShadowAtlas::TileRect, MAX_SHADOW_ATLAS_ENTRIES> m_AtlasEntryRects{};

        // Diagnostics-only candidate list for the current frame (see
        // AtlasCasterRecord). Never read by the render path.
        TArray64<AtlasCasterRecord> m_AtlasLayout;

        // Persistent tile allocator (issue #718) backing AllocateAtlasTiles().
        // Rebuilt (dropping every held tile) by Init() whenever AtlasResolution
        // changes; survives a Resolution-only re-Init untouched, since the
        // atlas itself did not resize. NOT reset by BeginFrame() — its whole
        // purpose is to persist tile assignments frame-to-frame.
        ShadowAtlas::PersistentAllocator m_AtlasAllocator;

        // Directional VSM (issue #702). Holds no GPU resources while disabled.
        VirtualShadowMap m_VirtualShadowMap;
        // Recorded by ComputeCSMCascades, consumed by UploadUBO — see the comment
        // at each site for why the VSM's per-frame setup is split across the two.
        glm::vec3 m_DirectionalLightDirection{ 0.0f, -1.0f, 0.0f };
        glm::vec3 m_CameraWorldPosition{ 0.0f };

        // The cached cascades' matrix inputs across frames (#2091): each
        // cascade's latched sun, light-space cell and cover radius.
        std::array<CascadeShadowCache::SunDirectionLatch, MAX_CSM_CASCADES> m_CachedSunLatches{};
        std::array<CascadeShadowCache::CellState, MAX_CSM_CASCADES> m_CachedCells{};
        std::array<f32, MAX_CSM_CASCADES> m_CachedCoverRadius{};
        // The first cascade's size step across frames (CascadeLayout::NextStep).
        i32 m_FirstCascadeStep = 0;
        std::array<f32, MAX_CSM_CASCADES> m_CascadeTexelWorldSize{};
        u32 m_CachedCascadeMask = 0;

        // Shadow UBO
        Ref<UniformBuffer> m_ShadowUBO;
        UBOStructures::ShadowUBO m_UBOData{};

        // Temporary UBOs for shadow-pass rendering (reused each frame)
        Ref<UniformBuffer> m_ShadowCameraUBO;
        Ref<UniformBuffer> m_ShadowAnimationUBO;

        bool m_Initialized = false;
    };
} // namespace OloEngine
