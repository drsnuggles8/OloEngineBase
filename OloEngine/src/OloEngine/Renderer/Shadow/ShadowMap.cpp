#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/Shadow/CascadeLayout.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Debug/RenderGraphResourceIdentity.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Core/DebugLevers.h"

#include <atomic>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace OloEngine
{
    void ShadowMap::Init(const ShadowSettings& settings)
    {
        OLO_PROFILE_FUNCTION();
        const RendererMemoryOwnerScope memoryOwner("ShadowMap", MemoryLifetime::Persistent); // #1342

        m_Settings = settings;
        if (!m_StartupSettingsApplied)
        {
            if (const auto request = Levers::VirtualShadowMapsStartup(); request != Levers::Tristate::Unset)
                m_Settings.VSM.Enabled = request == Levers::Tristate::On;
            if (const auto request = Levers::VirtualShadowLocalLightsStartup(); request != Levers::Tristate::Unset)
                m_Settings.VSM.LocalLights = request == Levers::Tristate::On;
            m_StartupSettingsApplied = true;
        }

        CreateDepthArrays();

        // Create shadow UBO at binding 6
        m_ShadowUBO = UniformBuffer::Create(
            UBOStructures::ShadowUBO::GetSize(),
            ShaderBindingLayout::UBO_SHADOW);

        // Create temporary UBOs for the shadow rendering pass. m_ShadowModelUBO
        // was retired alongside Renderer3D::ModelMatrixUBO — shadow shaders
        // now read transforms from the engine-wide InstanceBuffer SSBO at
        // binding 15.
        m_ShadowCameraUBO = UniformBuffer::Create(
            ShaderBindingLayout::CameraUBO::GetSize(),
            ShaderBindingLayout::UBO_CAMERA, "CameraMatrices", "Camera");
        m_ShadowAnimationUBO = UniformBuffer::Create(
            ShaderBindingLayout::AnimationUBO::GetSize(),
            ShaderBindingLayout::UBO_ANIMATION);

        // Initialize UBO data to defaults
        m_UBOData = {};
        m_UBOData.ShadowParams = glm::vec4(
            m_Settings.DepthBiasTexels,
            m_Settings.NormalBias,
            m_Settings.Softness,
            m_Settings.MaxShadowDistance);
        m_UBOData.ShadowMapResolution = static_cast<i32>(m_Settings.Resolution);
        m_UBOData.AtlasResolution = static_cast<i32>(m_Settings.AtlasResolution);
        m_UBOData.SoftShadowMode = m_Settings.SoftShadows ? 1 : 0;
        m_UBOData.AtlasDepthBiasTexels = m_Settings.AtlasDepthBiasTexels;
        m_UBOData.NormalBiasTexels = m_Settings.NormalBiasTexels;

        // The directional VSM (issue #702). Init is a no-op while disabled, so the
        // default path allocates nothing extra; when enabled it replaces the CSM
        // cascades above for the directional light only.
        const bool vsmRequested = m_Settings.VSM.Enabled;
        m_VirtualShadowMap.Init(m_Settings.VSM);
        // Init can refuse (wrong backend, shader load failure) and clears its own
        // Enabled flag when it does. Mirror that back so the settings the editor
        // and the serializer see match what is actually running.
        m_Settings.VSM.Enabled = m_VirtualShadowMap.IsEnabledAndInitialized();
        OLO_CORE_INFO("ShadowMap VSM startup: requested={}, active={}, localLayers={}",
                      vsmRequested, m_Settings.VSM.Enabled, m_Settings.VSM.LocalLights);

        m_Initialized = true;
        OLO_CORE_INFO("ShadowMap initialized: {}x{} CSM resolution ({} cascades), {}x{} shadow atlas ({} entry budget)",
                      m_Settings.Resolution, m_Settings.Resolution, MAX_CSM_CASCADES,
                      m_Settings.AtlasResolution, m_Settings.AtlasResolution, MAX_SHADOW_ATLAS_ENTRIES);
    }

    void ShadowMap::CreateDepthArrays()
    {
        // The opaque copies' layers double each array (#1533), added once a
        // groom casts; see OPAQUE_CSM_LAYER_BASE.
        const u32 csmLayers = MAX_CSM_CASCADES * (m_OpaqueLayers ? 2u : 1u);
        const u32 atlasLayers = m_OpaqueLayers ? 2u : 1u;

        // Create CSM texture array (4 cascades, depth-only, hardware comparison)
        Texture2DArraySpecification csmSpec;
        csmSpec.Width = m_Settings.Resolution;
        csmSpec.Height = m_Settings.Resolution;
        csmSpec.Layers = csmLayers;
        csmSpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
        csmSpec.DepthComparisonMode = true;
        m_CSMTextureArray = Texture2DArray::Create(csmSpec);

        // Create the local-light shadow atlas (issue #435): one large 1-layer
        // depth array holding every prioritised spot shadow / point-light cube
        // face as a square sub-tile. A 1-layer ARRAY (not a plain 2D texture)
        // so it shares the sampler2DArrayShadow sampling helpers, the
        // AttachDepthTextureArrayLayer render path, and the CSM placeholders.
        Texture2DArraySpecification atlasSpec;
        atlasSpec.Width = m_Settings.AtlasResolution;
        atlasSpec.Height = m_Settings.AtlasResolution;
        atlasSpec.Layers = atlasLayers;
        atlasSpec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
        atlasSpec.DepthComparisonMode = true;
        m_AtlasTexture = Texture2DArray::Create(atlasSpec);

        // Persistent tile allocator (issue #718): a no-op when the resolution
        // is unchanged from a prior Init() (e.g. a Resolution-only re-Init via
        // SetSettings), so previously-held tile assignments survive it.
        m_AtlasAllocator.SetAtlasResolution(m_Settings.AtlasResolution);

        // Comparison-OFF raw-depth views aliasing the CSM / atlas textures,
        // used by the PCSS blocker search (the hardware comparison sampler
        // can't read raw occluder depth). These alias the same immutable
        // storage, so the sampler2DArrayShadow bindings are unaffected.
        //
        // Created through the HANDLE form so each view carries an identity of
        // its own (issue #691): the bind cache keys on it, while
        // RenderPipeline still declares the graph resource by raw id. The two
        // spellings name the same object — the native id is read back out of
        // the registry rather than minted separately, so they cannot drift.
        m_CSMRawViewHandle = RenderCommand::CreateDepthArrayCompareOffViewHandle(m_CSMTextureArray->GetRHIHandle(),
                                                                                 csmLayers);
        m_AtlasRawViewHandle = RenderCommand::CreateDepthArrayCompareOffViewHandle(m_AtlasTexture->GetRHIHandle(),
                                                                                   atlasLayers);
    }

    void ShadowMap::ReleaseDepthArrays()
    {
        // Delete through the HANDLE form: it destroys the GL object AND
        // retires the registry entry. Deleting by raw id would leave the slot
        // live, so a stale handle would go on resolving to a name the driver
        // may reissue to the view Init() creates moments later.
        if (m_CSMRawViewHandle.IsValid())
        {
            RenderCommand::DeleteTexture(m_CSMRawViewHandle);
            m_CSMRawViewHandle = {};
        }
        if (m_AtlasRawViewHandle.IsValid())
        {
            RenderCommand::DeleteTexture(m_AtlasRawViewHandle);
            m_AtlasRawViewHandle = {};
        }
        m_CSMTextureArray.Reset();
        m_AtlasTexture.Reset();
        m_CSMStaticCache.Reset();
    }

    const Ref<Texture2DArray>& ShadowMap::EnsureCascadeStaticCache(const u32 firstCachedCascade)
    {
        const u32 layers = firstCachedCascade < MAX_CSM_CASCADES ? MAX_CSM_CASCADES - firstCachedCascade : 0u;
        if (layers == 0u || !m_Initialized)
        {
            m_CSMStaticCache.Reset();
            return m_CSMStaticCache;
        }
        if (m_CSMStaticCache && m_CSMStaticCache->GetWidth() == m_Settings.Resolution &&
            m_CSMStaticCache->GetLayers() == layers)
        {
            return m_CSMStaticCache;
        }
        // After a failed allocation the retries back off: each attempt logs
        // the texture's own error, and an attempt every frame would log one
        // every frame. Another size is a new request and tries at once.
        const u64 request = (static_cast<u64>(m_Settings.Resolution) << 8u) | layers;
        if (request != m_CSMStaticCacheRequest)
        {
            m_CSMStaticCacheRequest = request;
            m_CSMStaticCacheRetry.Succeeded();
        }
        if (!m_CSMStaticCacheRetry.ShouldAttempt())
        {
            m_CSMStaticCache.Reset();
            return m_CSMStaticCache;
        }
        // The cascade array's format, so a layer copies to and from it texel
        // for texel. Never sampled: no comparison mode.
        const RendererMemoryOwnerScope memoryOwner("ShadowMap", MemoryLifetime::Persistent);
        Texture2DArraySpecification spec;
        spec.Width = m_Settings.Resolution;
        spec.Height = m_Settings.Resolution;
        spec.Layers = layers;
        spec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
        spec.DepthComparisonMode = false;
        m_CSMStaticCache = Texture2DArray::Create(spec);
        // A failed allocation (a Vulkan out-of-memory, say) returns a wrapper
        // with no image behind it. Kept, it would read as a cache: copies into
        // and out of it do nothing while the cascades skip their clears. So it
        // is dropped, the frame draws uncached, and a later frame retries.
        if (!m_CSMStaticCache || !m_CSMStaticCache->GetRHIHandle().IsValid())
        {
            m_CSMStaticCache.Reset();
            m_CSMStaticCacheRetry.Failed();
            static std::atomic<bool> s_Logged{ false };
            if (!s_Logged.exchange(true, std::memory_order_relaxed))
            {
                OLO_CORE_ERROR("ShadowMap: the cached-cascade static layers ({} x {}^2 DEPTH32F) could not be "
                               "allocated; the cascades draw uncached and the allocation is retried with a "
                               "doubling pause, at most {} frames (this line once; the texture logs each attempt)",
                               layers, m_Settings.Resolution, CascadeShadowCache::RetryBackoff::kMaxSkip);
            }
            return m_CSMStaticCache;
        }
        m_CSMStaticCacheRetry.Succeeded();
        OLO_CORE_INFO("ShadowMap: cached-cascade static layers created ({} x {}^2 DEPTH32F, {} MiB)", layers,
                      m_Settings.Resolution,
                      (static_cast<u64>(m_Settings.Resolution) * m_Settings.Resolution * 4u * layers) >> 20);
        return m_CSMStaticCache;
    }

    bool ShadowMap::EnsureOpaqueCopy(const OpaqueCopy which)
    {
        static_cast<void>(which);
        if (m_OpaqueLayers)
        {
            return true;
        }
        if (!m_OpaqueLayersRequested)
        {
            m_OpaqueLayersRequested = true;
            OLO_CORE_INFO("ShadowMap: a groom casts and receives; the cascade and atlas arrays take the opaque "
                          "copies' layers at the next frame");
        }
        return false;
    }

    void ShadowMap::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        ReleaseDepthArrays();
        m_OpaqueWritten = {};

        m_VirtualShadowMap.Shutdown();

        m_ShadowUBO.Reset();
        m_ShadowCameraUBO.Reset();
        m_ShadowAnimationUBO.Reset();
        m_Initialized = false;
    }

    void ShadowMap::ApplyPendingOpaqueLayers()
    {
        if (!m_OpaqueLayersRequested || m_OpaqueLayers || !m_Initialized)
        {
            return;
        }
        const RendererMemoryOwnerScope memoryOwner("ShadowMap", MemoryLifetime::Persistent);
        m_OpaqueLayers = true;
        ReleaseDepthArrays();
        CreateDepthArrays();
        OLO_CORE_INFO("ShadowMap: cascade and atlas arrays now carry the opaque copies' layers ({} + {}, 1 + 1)",
                      MAX_CSM_CASCADES, MAX_CSM_CASCADES);
    }

    void ShadowMap::BeginFrame()
    {
        // Propagate the global shadow switch into the VSM every frame.
        // BeginFrame, not UploadUBO: Scene calls this BEFORE registering
        // local lights, so the toggle lands on the same frame instead of
        // one late — and a frame that registers layers the pass will not
        // render is a frame whose stale layers keep being sampled.
        m_VirtualShadowMap.SetSuppressed(!m_Settings.Enabled);

        OLO_PROFILE_FUNCTION();

        // Reset per-frame state
        m_UBOData.DirectionalShadowEnabled = 0;
        m_UBOData.AtlasEntryCount = 0;
        // No cascade is cached until ComputeCSMCascades builds one this frame.
        m_CachedCascadeMask = 0;
        // The diagnostics candidate list describes ONE frame's allocation
        // (issue #607); a frame with no shadow candidates must report an empty
        // layout, not last frame's winners.
        m_AtlasLayout.Reset();
    }

    void ShadowMap::ComputeCSMCascades(
        const glm::vec3& lightDirection,
        const glm::mat4& cameraView,
        const glm::mat4& cameraProjection,
        f32 cameraNear,
        f32 cameraFar,
        std::optional<f32> cameraHeightAboveGround)
    {
        OLO_PROFILE_FUNCTION();

        // Clamp far plane to max shadow distance
        const f32 effectiveFar = std::min(cameraFar, m_Settings.MaxShadowDistance);
        const f32 lambda = m_Settings.CascadeSplitLambda;

        // Compute cascade split distances using practical split scheme
        // Blends between logarithmic and uniform distribution
        std::array<f32, MAX_CSM_CASCADES + 1> cascadeSplits{};
        cascadeSplits[0] = cameraNear;

        for (u32 i = 1; i <= MAX_CSM_CASCADES; ++i)
        {
            const f32 p = static_cast<f32>(i) / static_cast<f32>(MAX_CSM_CASCADES);
            const f32 logSplit = cameraNear * std::pow(effectiveFar / cameraNear, p);
            const f32 uniformSplit = cameraNear + (effectiveFar - cameraNear) * p;
            cascadeSplits[i] = std::lerp(uniformSplit, logSplit, lambda);
        }

        // Or from an authored first cascade (#2215, CascadeLayout.h).
        if (const f32 authoredReach = m_Settings.FirstCascadeDistance; std::isfinite(authoredReach) && authoredReach > 0.0f)
        {
            if (cameraHeightAboveGround)
                m_FirstCascadeStep = CascadeLayout::NextStep(m_FirstCascadeStep, authoredReach, *cameraHeightAboveGround);
            const auto ends = CascadeLayout::FarEnds<MAX_CSM_CASCADES>(
                CascadeLayout::ReachOfStep(authoredReach, m_FirstCascadeStep), cameraNear, effectiveFar);
            std::ranges::copy(ends, cascadeSplits.begin() + 1);
        }

        // Store cascade far planes (view-space distances) for shader
        m_UBOData.CascadePlaneDistances = glm::vec4(
            cascadeSplits[1], cascadeSplits[2],
            cascadeSplits[3], cascadeSplits[4]);

        // For each cascade, compute the light-space VP matrix
        const glm::vec3 lightDir = glm::normalize(lightDirection);

        // Get full frustum corners once (shared across all cascades)
        const auto fullCorners = GetFrustumCornersWorldSpace(cameraProjection, cameraView);
        const f32 fullRange = cameraFar - cameraNear;

        // Extract camera world position from the inverse view matrix.
        // The cascade box is positioned RELATIVE to this point, NOT relative to
        // the rotated frustum center — that's the key to camera-rotation-stable
        // shadows. Centering on the rotated frustum-corner-average makes the
        // cascade orbit the camera as the camera rotates, which causes visible
        // shadow drift even with texel snapping (the box translates smoothly,
        // snapping only fixes sub-texel jitter).
        const glm::mat4 invView = glm::inverse(cameraView);
        const glm::vec3 cameraWorldPos = glm::vec3(invView[3]);

        // The cascades the static cache keeps (#2091) get matrices that change
        // only on purpose (CascadeShadowCache.h): a latched sun, a quantised
        // centre, a radius with hysteresis and a sphere-sized depth range.
        const CascadeCacheSettings& cacheSettings = m_Settings.CascadeCache;
        constexpr u32 kAllCascades = (1u << MAX_CSM_CASCADES) - 1u;
        m_CachedCascadeMask =
            CascadeShadowCache::IsEnabled(cacheSettings)
                ? kAllCascades & ~((1u << std::min(cacheSettings.FirstCachedCascade, MAX_CSM_CASCADES)) - 1u)
                : 0u;

        // Place the light eye FAR away along the light direction so every
        // potential shadow caster — including tall columns that extend high
        // above the camera frustum — is in front of the eye, not behind.
        // Using just `radius` as the eye distance (as the original code did)
        // would put the eye INSIDE the cascade volume, clipping anything
        // taller than `radius` away in the sun direction. The fixed large
        // distance below dwarfs any practical scene scale.
        constexpr f32 kLightEyeDistance = CascadeShadowCache::kLightEyeDistance;
        // Padding beyond the cascade's own depth extent, so shadow casters
        // OUTSIDE the camera frustum (tall walls/columns/ceilings above the
        // viewer) still register in the depth map. It must comfortably exceed
        // the tallest caster in the scene. Terrain is exempt: a mountain further
        // toward the light than this is pressed onto the near plane
        // (TerrainDepthTess_EvaluationStage.glsl, #2204).
        constexpr f32 zPadding = 200.0f;

        for (u32 cascade = 0; cascade < MAX_CSM_CASCADES; ++cascade)
        {
            const f32 nearSplit = cascadeSplits[cascade];
            const f32 farSplit = cascadeSplits[cascade + 1];

            // Interpolate full-frustum corners to get the sub-frustum for this cascade
            // 0-3: near plane corners, 4-7: far plane corners
            std::array<glm::vec3, 8> subCorners{};
            const f32 nearT = (nearSplit - cameraNear) / fullRange;
            const f32 farT = (farSplit - cameraNear) / fullRange;

            for (u32 i = 0; i < 4; ++i)
            {
                const glm::vec3 cornerRay = fullCorners[i + 4] - fullCorners[i];
                subCorners[i] = fullCorners[i] + cornerRay * nearT;
                subCorners[i + 4] = fullCorners[i] + cornerRay * farT;
            }

            // Cascade center pinned to camera POSITION. Camera rotation does
            // not move this point, so the X/Y ortho footprint is stationary in
            // world space as the user pans/turns the view — combined with the
            // texel snapping below, shadow texels stay locked to world geometry.
            // The cost is that the cascade now covers a sphere around the
            // camera rather than just the visible frustum slice, so a portion
            // of the shadow-map resolution falls outside the view; for typical
            // FOVs (60-90°) the resolution loss is ~30-40% per cascade, well
            // worth the gain in visual stability.
            const glm::vec3 center = cameraWorldPos;

            // Radius = farthest-corner distance from cameraWorldPos. Because
            // a perspective frustum is camera-anchored, the distance from the
            // camera to a frustum corner depends only on FOV/aspect/depth —
            // all orientation-invariant — so this value is stable across rotation.
            f32 radius = 0.0f;
            for (const auto& corner : subCorners)
            {
                radius = std::max(radius, glm::length(corner - center));
            }

            if ((m_CachedCascadeMask & (1u << cascade)) != 0u)
            {
                m_CachedCoverRadius[cascade] = CascadeShadowCache::CoverRadiusWithHysteresis(m_CachedCoverRadius[cascade], radius);
                const u32 res = std::max(m_Settings.Resolution, 16u);
                const u32 snap = std::clamp(cacheSettings.SnapTexels, 1u, res / 4u);
                const f32 stableTexel =
                    2.0f * std::max(m_CachedCoverRadius[cascade], 1.0e-3f) /
                    (static_cast<f32>(res) - 2.0f * CascadeShadowCache::kCellReach * static_cast<f32>(snap));
                const f32 sunThreshold =
                    CascadeShadowCache::SunThresholdForCascade(cacheSettings.SunAngleThresholdDegrees, stableTexel);
                const glm::vec3 cachedLightDir = m_CachedSunLatches[cascade].Update(lightDir, sunThreshold);
                const CascadeShadowCache::StableCascade stable = CascadeShadowCache::BuildStableCascade(
                    cachedLightDir, cameraWorldPos, m_CachedCells[cascade], m_CachedCoverRadius[cascade],
                    m_Settings.Resolution, cacheSettings.SnapTexels, zPadding);
                m_UBOData.DirectionalLightSpaceMatrices[cascade] = stable.ViewProjection;
                m_CascadeTexelWorldSize[cascade] = stable.TexelWorldSize;
                continue;
            }

            // Round up to texel boundary so the sphere maps to whole texels
            const f32 texelsPerUnit = static_cast<f32>(m_Settings.Resolution) / (radius * 2.0f);
            radius = std::ceil(radius * texelsPerUnit) / texelsPerUnit;

            // The up hint must not be parallel to the light: a sun straight
            // overhead with a +Y hint built a NaN view (#2091).
            const glm::mat4 lightView = glm::lookAt(
                center - lightDir * kLightEyeDistance,
                center,
                CascadeShadowCache::LightUpHint(lightDir));

            // Compute Z bounds in light space from the sub-frustum corners.
            // In view space, forward is -Z, so corners in front of the eye have negative z.
            f32 minZ = std::numeric_limits<f32>::max();
            f32 maxZ = std::numeric_limits<f32>::lowest();
            for (const auto& corner : subCorners)
            {
                const f32 z = (lightView * glm::vec4(corner, 1.0f)).z;
                minZ = std::min(minZ, z);
                maxZ = std::max(maxZ, z);
            }

            // Convert to positive distances from the eye and add the padding.
            const f32 nearDist = std::max(-maxZ - zPadding, 0.1f);
            const f32 farDist = -minZ + zPadding;

            // Stable ortho: sphere radius for X/Y, computed range for Z
            glm::mat4 lightProjection = glm::ortho(
                -radius, radius,
                -radius, radius,
                nearDist, farDist);

            // Apply texel snapping to stabilize the shadow map
            const glm::mat4 snappedProjection = SnapToTexelGrid(
                lightProjection, lightView, m_Settings.Resolution);

            m_UBOData.DirectionalLightSpaceMatrices[cascade] = snappedProjection * lightView;
            m_CascadeTexelWorldSize[cascade] = 2.0f * radius / static_cast<f32>(std::max(m_Settings.Resolution, 1u));
        }

        m_UBOData.DirectionalShadowEnabled = 1;

        // Stashed for the VSM, whose clip projections need the same two inputs but
        // are built in UploadUBO() — the only shadow-setup entry point that also
        // receives the camera-relative render origin (issue #429). Splitting it
        // that way keeps Scene's call sequence unchanged.
        m_DirectionalLightDirection = lightDir;
        m_CameraWorldPosition = cameraWorldPos;
    }

    glm::mat4 ShadowMap::BuildSpotLightMatrix(
        const glm::vec3& position,
        const glm::vec3& direction,
        f32 outerCutoffDegrees,
        f32 range)
    {
        OLO_PROFILE_FUNCTION();

        const glm::vec3 dir = glm::normalize(direction);

        // Compute up vector (avoid parallel to direction)
        glm::vec3 up(0.0f, 1.0f, 0.0f);
        if (std::abs(glm::dot(dir, up)) > 0.99f)
        {
            up = glm::vec3(1.0f, 0.0f, 0.0f);
        }

        const glm::mat4 lightView = glm::lookAt(position, position + dir, up);

        // outerCutoff is in degrees, convert to FOV for perspective projection
        const f32 fov = glm::radians(outerCutoffDegrees * 2.0f);
        const glm::mat4 lightProjection = glm::perspective(fov, 1.0f, 0.1f, range);

        return lightProjection * lightView;
    }

    std::array<glm::mat4, 6> ShadowMap::BuildPointLightFaceMatrices(
        const glm::vec3& position,
        f32 range)
    {
        OLO_PROFILE_FUNCTION();

        // Standard 90°-FOV cube faces, rendered PROJECTIVELY into atlas tiles
        // (standard depth compare via the entry matrix — no more linear-
        // distance cubemap depth). Face order matches the shader's dominant-
        // axis selector atlasCubeFace(): +X,-X,+Y,-Y,+Z,-Z.
        const glm::mat4 proj = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, range);

        return {
            proj * glm::lookAt(position, position + glm::vec3(1, 0, 0), glm::vec3(0, -1, 0)),  // +X
            proj * glm::lookAt(position, position + glm::vec3(-1, 0, 0), glm::vec3(0, -1, 0)), // -X
            proj * glm::lookAt(position, position + glm::vec3(0, 1, 0), glm::vec3(0, 0, 1)),   // +Y
            proj * glm::lookAt(position, position + glm::vec3(0, -1, 0), glm::vec3(0, 0, -1)), // -Y
            proj * glm::lookAt(position, position + glm::vec3(0, 0, 1), glm::vec3(0, -1, 0)),  // +Z
            proj * glm::lookAt(position, position + glm::vec3(0, 0, -1), glm::vec3(0, -1, 0)), // -Z
        };
    }

    void ShadowMap::SetAtlasEntry(u32 entryIndex, const glm::mat4& lightVP, const ShadowAtlas::TileRect& rect)
    {
        if (entryIndex >= MAX_SHADOW_ATLAS_ENTRIES)
        {
            return;
        }

        m_AtlasEntryWorldMatrices[entryIndex] = lightVP;
        m_AtlasEntryRects[entryIndex] = rect;
        m_UBOData.AtlasEntryScaleOffset[entryIndex] =
            ShadowAtlas::TileScaleOffset(rect, m_Settings.AtlasResolution);
    }

    void ShadowMap::SetRayTracedShadowRouting(const std::array<i32, 4>& lightIndicesByChannel, bool active)
    {
        OLO_PROFILE_FUNCTION();

        m_UBOData.RayTracedShadowLightIndices =
            glm::ivec4(lightIndicesByChannel[0], lightIndicesByChannel[1], lightIndicesByChannel[2],
                       lightIndicesByChannel[3]);
        m_UBOData.RayTracedShadowParams = glm::vec4(active ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);

        if (!m_ShadowUBO)
        {
            return;
        }

        // A partial write at the block's tail rather than a full re-upload: the
        // 4 KB of cascade and atlas matrices above it are unchanged, and this
        // runs inside the frame, after the lit passes have already had the rest
        // bound. Same idiom SSGIRenderPass uses to patch its TemporalParams.
        m_ShadowUBO->SetData(&m_UBOData.RayTracedShadowLightIndices,
                             static_cast<u32>(sizeof(glm::ivec4) + sizeof(glm::vec4)),
                             static_cast<u32>(offsetof(UBOStructures::ShadowUBO, RayTracedShadowLightIndices)));
        // Re-establish binding point 6: the passes between UploadUBO and here
        // may have displaced this indexed binding.
        m_ShadowUBO->Bind();
    }

    void ShadowMap::UploadUBO(const glm::vec3& renderOrigin)
    {
        OLO_PROFILE_FUNCTION();

        if (!m_ShadowUBO)
        {
            return;
        }

        // Update shadow params from current settings
        auto data = m_UBOData;
        data.ShadowParams = glm::vec4(
            m_Settings.DepthBiasTexels,
            m_Settings.NormalBias,
            m_Settings.Softness,
            m_Settings.MaxShadowDistance);
        data.ShadowMapResolution = static_cast<i32>(m_Settings.Resolution);
        data.AtlasResolution = static_cast<i32>(m_Settings.AtlasResolution);
        data.SoftShadowMode = m_Settings.SoftShadows ? 1 : 0;
        data.AtlasDepthBiasTexels = m_Settings.AtlasDepthBiasTexels;
        data.NormalBiasTexels = m_Settings.NormalBiasTexels;

        // The ray-traced routing goes up INACTIVE every frame (issue #1056).
        // This is what makes the fallback structural rather than a flag: the
        // only code that turns the branch on is RayTracedShadowPass, AFTER its
        // draws, so a frame where that pass did not run — a path switch, a
        // culled node, a device that cannot trace — leaves the lighting shader
        // on the raster branch by construction. Resetting the member too (not
        // just the upload copy) keeps the next partial write from re-publishing
        // last frame's channel assignment.
        m_UBOData.RayTracedShadowLightIndices = glm::ivec4(-1);
        m_UBOData.RayTracedShadowParams = glm::vec4(0.0f);
        data.RayTracedShadowLightIndices = m_UBOData.RayTracedShadowLightIndices;
        data.RayTracedShadowParams = m_UBOData.RayTracedShadowParams;

        // Camera-relative (issue #429): the lit pass samples shadows using the
        // fragment's render-relative world position, so the light-space matrices
        // must map relative world -> light clip (multiply by translate(origin)).
        // m_UBOData/m_AtlasEntryWorldMatrices stay world-space; the shadow render
        // pass applies the identical shift to the same matrices + casters,
        // keeping rendered depth and sampled depth in the same space. No-op near
        // origin.
        // A8 seam, shader-reconstruction flavour (#691): these are the
        // SAMPLING half of the contract ShadowRenderPass's render half applies.
        // Consumers do `lightSpacePos.xyz / w * 0.5 + 0.5` (PBRCommon,
        // DeferredLighting(_MSAA), DDGI_Relight, FroxelFogScatter) to index a
        // map that ShadowRenderPass rendered through the RASTERIZER flavour —
        // so its rows are mirrored on Vulkan and the lookup must mirror with
        // them. Row flip ONLY: the z half would double-apply, since F already
        // made the stored depth GL-shaped and `*0.5+0.5` reproduces exactly
        // that. Identity on GL.
        for (u32 c = 0; c < MAX_CSM_CASCADES; ++c)
            data.DirectionalLightSpaceMatrices[c] = RHI::AdjustProjectionForShaderReconstruction(
                MakeViewProjectionRelative(m_UBOData.DirectionalLightSpaceMatrices[c], renderOrigin));
        const u32 entryCount = std::min(static_cast<u32>(m_UBOData.AtlasEntryCount), MAX_SHADOW_ATLAS_ENTRIES);
        for (u32 e = 0; e < entryCount; ++e)
            data.AtlasEntryMatrices[e] = RHI::AdjustProjectionForShaderReconstruction(
                MakeViewProjectionRelative(m_AtlasEntryWorldMatrices[e], renderOrigin));

        m_ShadowUBO->SetData(&data, UBOStructures::ShadowUBO::GetSize());
        // Re-establish binding point 6 every frame to guard against
        // anything (init ordering, driver quirks) that might unbind it.
        m_ShadowUBO->Bind();

        // The VSM's clip projections (issue #702). Built here rather than in
        // ComputeCSMCascades because this is the shadow-setup entry point that
        // carries the render origin — and the origin matters twice over: the clip
        // projections live in render-relative space, and a CHANGE to it re-anchors
        // light space and therefore invalidates every cached page.
        // NOT gated on DirectionalShadowEnabled any more (issue #703): the clip
        // projections are the sun's, but this same call publishes the globals
        // block the LOCAL light path reads — its enable flag, its biases and the
        // camera position its mip heuristic shares with the marker. A scene lit
        // only by lamps has no directional shadow and would otherwise get a
        // globals block that never leaves its initial state, which reads as VSM
        // being off rather than as a missing update.
        //
        // The sun's own work is gated INSIDE, by the flag passed here: with no
        // directional shadow the marker skips the clip levels entirely.
        if (m_VirtualShadowMap.IsActive())
        {
            m_VirtualShadowMap.BeginFrame(m_DirectionalLightDirection,
                                          m_CameraWorldPosition - renderOrigin,
                                          renderOrigin,
                                          m_UBOData.DirectionalShadowEnabled != 0);
            m_VirtualShadowMap.SetSamplingParams(m_Settings.Softness, m_Settings.MaxShadowDistance,
                                                 m_Settings.DepthBiasTexels, m_Settings.NormalBias,
                                                 m_Settings.AtlasDepthBiasTexels);
        }
    }

    void ShadowMap::BindCSMTexture(u32 slot) const
    {
        if (m_CSMTextureArray)
        {
            m_CSMTextureArray->Bind(slot);
        }
    }

    void ShadowMap::BindAtlasTexture(u32 slot) const
    {
        if (m_AtlasTexture)
        {
            m_AtlasTexture->Bind(slot);
        }
    }

    u32 ShadowMap::GetCSMRendererID() const
    {
        return m_CSMTextureArray ? m_CSMTextureArray->GetRendererID() : 0;
    }

    u32 ShadowMap::GetAtlasRendererID() const
    {
        return m_AtlasTexture ? m_AtlasTexture->GetRendererID() : 0;
    }

    RHI::ResourceHandle ShadowMap::GetCSMHandle() const
    {
        return m_CSMTextureArray ? m_CSMTextureArray->GetRHIHandle() : RHI::NullResource;
    }

    RHI::ResourceHandle ShadowMap::GetAtlasHandle() const
    {
        return m_AtlasTexture ? m_AtlasTexture->GetRHIHandle() : RHI::NullResource;
    }

    // ------------------------------------------------------------------
    // Placeholder shadow textures
    // ------------------------------------------------------------------
    // Owned at namespace scope so they survive across multiple ShadowMap
    // instances (e.g. resolution changes Shutdown+Init the per-instance
    // textures but the placeholders only depend on type, not size).
    namespace
    {
        Ref<Texture2DArray> g_PlaceholderShadowArray;
        u32 g_PlaceholderShadowArrayRaw = 0u; // compare-OFF view of the array above
        RHI::ResourceHandle g_PlaceholderShadowArrayRawHandle{};

        Ref<Texture2DArray> CreatePlaceholderShadowArray()
        {
            Texture2DArraySpecification spec;
            spec.Width = 1u;
            spec.Height = 1u;
            spec.Layers = 1u;
            spec.Format = Texture2DArrayFormat::DEPTH_COMPONENT32F;
            spec.DepthComparisonMode = true;
            return Texture2DArray::Create(spec);
        }
    } // namespace

    u32 ShadowMap::GetCSMPlaceholderRendererID()
    {
        if (!g_PlaceholderShadowArray)
            g_PlaceholderShadowArray = CreatePlaceholderShadowArray();
        return g_PlaceholderShadowArray ? g_PlaceholderShadowArray->GetRendererID() : 0u;
    }

    RHI::ResourceHandle ShadowMap::GetCSMPlaceholderHandle()
    {
        if (!g_PlaceholderShadowArray)
            g_PlaceholderShadowArray = CreatePlaceholderShadowArray();
        return g_PlaceholderShadowArray ? g_PlaceholderShadowArray->GetRHIHandle() : RHI::NullResource;
    }

    RHI::ResourceHandle ShadowMap::GetAtlasPlaceholderHandle()
    {
        // The atlas uses the same sampler2DArrayShadow type as CSM — share.
        return GetCSMPlaceholderHandle();
    }

    u32 ShadowMap::GetAtlasPlaceholderRendererID()
    {
        // The atlas uses the same sampler2DArrayShadow type as CSM — share.
        return GetCSMPlaceholderRendererID();
    }

    RHI::ResourceHandle ShadowMap::GetCSMRawPlaceholderHandle()
    {
        if (!g_PlaceholderShadowArrayRawHandle.IsValid())
        {
            // GetCSMPlaceholderHandle() ensures the source array exists.
            if (const RHI::ResourceHandle src = GetCSMPlaceholderHandle(); src.IsValid())
            {
                g_PlaceholderShadowArrayRawHandle =
                    RenderCommand::CreateDepthArrayCompareOffViewHandle(src, 1u);
                g_PlaceholderShadowArrayRaw =
                    Debug::NativeTextureIdForDiagnostics(g_PlaceholderShadowArrayRawHandle);
            }
        }
        return g_PlaceholderShadowArrayRawHandle;
    }

    u32 ShadowMap::GetCSMRawPlaceholderRendererID()
    {
        // Kept as the native spelling for the graph-declaration path; the view
        // itself is created once, by the handle form above.
        [[maybe_unused]] const RHI::ResourceHandle handle = GetCSMRawPlaceholderHandle();
        return g_PlaceholderShadowArrayRaw;
    }

    u32 ShadowMap::GetAtlasRawPlaceholderRendererID()
    {
        // Same plain sampler2DArray placeholder as CSM raw — share.
        return GetCSMRawPlaceholderRendererID();
    }

    RHI::ResourceHandle ShadowMap::GetAtlasRawPlaceholderHandle()
    {
        // Same plain sampler2DArray placeholder as CSM raw — share.
        return GetCSMRawPlaceholderHandle();
    }

    void ShadowMap::ShutdownPlaceholders()
    {
        // By handle, so the registry entry is retired with the GL object —
        // deleting by raw id would leave a live slot pointing at a name the
        // driver is free to reissue.
        if (g_PlaceholderShadowArrayRawHandle.IsValid())
        {
            RenderCommand::DeleteTexture(g_PlaceholderShadowArrayRawHandle);
            g_PlaceholderShadowArrayRawHandle = {};
        }
        g_PlaceholderShadowArrayRaw = 0u;
        g_PlaceholderShadowArray.Reset();
    }

    void ShadowMap::SetSettings(const ShadowSettings& settings)
    {
        OLO_PROFILE_FUNCTION();

        const bool resolutionChanged = settings.Resolution != m_Settings.Resolution ||
                                       settings.AtlasResolution != m_Settings.AtlasResolution;
        m_Settings = settings;

        if (resolutionChanged && m_Initialized)
        {
            // Recreate textures at new resolution
            Shutdown();
            Init(m_Settings);
            return;
        }

        // Not folded into the branch above: a VSM setting change must take effect
        // without recreating the CSM textures, and a CSM resolution change already
        // re-Inits the VSM through Init().
        if (m_Initialized)
        {
            // The global switch reaches the VSM in BeginFrame; pass it on now too,
            // so the state read right after this call is the state just set.
            m_VirtualShadowMap.SetSuppressed(!m_Settings.Enabled);
            m_VirtualShadowMap.SetSettings(m_Settings.VSM);
            m_Settings.VSM.Enabled = m_VirtualShadowMap.IsEnabledAndInitialized();
        }
    }

    std::array<glm::vec3, 8> ShadowMap::GetFrustumCornersWorldSpace(
        const glm::mat4& projection,
        const glm::mat4& view)
    {
        OLO_PROFILE_FUNCTION();

        const glm::mat4 invVP = glm::inverse(projection * view);

        // NDC corners of the full frustum [-1,1]^3
        std::array<glm::vec3, 8> corners{};
        u32 idx = 0;
        for (i32 z = 0; z <= 1; ++z)
        {
            for (i32 y = 0; y <= 1; ++y)
            {
                for (i32 x = 0; x <= 1; ++x)
                {
                    const glm::vec4 ndc(
                        2.0f * static_cast<f32>(x) - 1.0f,
                        2.0f * static_cast<f32>(y) - 1.0f,
                        2.0f * static_cast<f32>(z) - 1.0f,
                        1.0f);
                    glm::vec4 world = invVP * ndc;
                    corners[idx++] = glm::vec3(world) / world.w;
                }
            }
        }

        return corners;
    }

    glm::mat4 ShadowMap::SnapToTexelGrid(
        const glm::mat4& lightProjection,
        const glm::mat4& lightView,
        u32 shadowMapResolution)
    {
        OLO_PROFILE_FUNCTION();

        // Compute the size of a shadow map texel in world space
        const glm::mat4 shadowMatrix = lightProjection * lightView;
        glm::vec4 shadowOrigin = shadowMatrix * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        shadowOrigin *= static_cast<f32>(shadowMapResolution) / 2.0f;

        const glm::vec4 roundedOrigin = glm::round(shadowOrigin);
        glm::vec4 roundOffset = roundedOrigin - shadowOrigin;
        roundOffset *= 2.0f / static_cast<f32>(shadowMapResolution);
        roundOffset.z = 0.0f;
        roundOffset.w = 0.0f;

        glm::mat4 snapped = lightProjection;
        snapped[3] += roundOffset;
        return snapped;
    }
} // namespace OloEngine
