#include "OloEnginePCH.h"
#include "OloEngine/Precipitation/PrecipitationSystem.h"
#include "OloEngine/Precipitation/PrecipitationEmitter.h"
#include "OloEngine/Particle/GPUParticleSystem.h"
#include "OloEngine/Particle/GPUParticleData.h"
#include "OloEngine/Particle/ParticleBatchRenderer.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Snow/SnowAccumulationSystem.h"
#include "OloEngine/Wind/WindSystem.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace OloEngine
{
    namespace
    {
        // Std140 twin of Precipitation_Feed.comp's PrecipitationFeedParams
        // block. File-scope (the header's PrecipitationData is out of this
        // slice's reach) like VirtualGeometryShadow's statics; released in
        // Shutdown().
        Ref<UniformBuffer> s_FeedParamsUBO;
    } // namespace

    // Populate common GPUSimParams fields from PrecipitationSettings.
    // Caller must set MaxParticles (layer-specific) after this call.
    static GPUSimParams CreateSimParams(f32 deltaTime, const PrecipitationSettings& settings)
    {
        GPUSimParams p = {};
        p.DeltaTime = deltaTime;
        p.Gravity = glm::vec3(0.0f, -PrecipitationEmitter::Pull(settings), 0.0f);
        p.DragCoefficient = settings.DragCoefficient;
        p.EnableGravity = 1;
        p.EnableDrag = 1;
        p.EnableWind = 1;
        p.WindInfluence = settings.WindInfluence;
        p.WindDriftLimit = std::isfinite(settings.WindDriftLimit) ? std::max(settings.WindDriftLimit, 0.0f) : 0.0f;
        p.EnableNoise = 1;
        p.NoiseStrength = settings.TurbulenceStrength;
        p.NoiseFrequency = settings.TurbulenceFrequency;
        p.EnableGroundCollision = settings.GroundCollisionEnabled ? 1 : 0;
        p.GroundY = settings.GroundY;
        p.CollisionBounce = settings.CollisionBounce;
        p.CollisionFriction = settings.CollisionFriction;
        return p;
    }

    // Longer than any particle emitted with these settings lives.
    static f32 DrainTime(const PrecipitationSettings& settings)
    {
        return std::max(settings.NearFieldLifetime, settings.FarFieldLifetime) * 1.2f;
    }

    // What goes along with the camera that moved from `before` to `now`. Nothing in a view that did
    // not move: the arithmetic alone would stir what stands still.
    static void CarryAlong(GPUSimParams& params, const PrecipitationView& before, const PrecipitationView& now, f32 deltaTime)
    {
        if (before.Position == now.Position && before.Up == now.Up && before.Forward == now.Forward)
            return;
        const PrecipitationCarry carry = CarryWithCamera(before, now, deltaTime);
        params.CarryFrom = carry.From;
        params.CarryTo = carry.To;
        params.CarryTurn = glm::vec4(carry.Turn.x, carry.Turn.y, carry.Turn.z, carry.Turn.w);
    }

    PrecipitationSystem::PrecipitationData PrecipitationSystem::s_Data;

    void PrecipitationSystem::Init(u32 maxNearField, u32 maxFarField)
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.m_Initialized)
        {
            OLO_CORE_WARN("PrecipitationSystem::Init called when already initialized");
            return;
        }

        // Create near-field GPU particle system
        s_Data.m_NearFieldSystem = CreateScope<GPUParticleSystem>(maxNearField);
        if (!s_Data.m_NearFieldSystem->IsInitialized())
        {
            OLO_CORE_ERROR("PrecipitationSystem: Near-field GPUParticleSystem failed to initialize");
            s_Data.m_NearFieldSystem.reset();
            return;
        }

        // Create far-field GPU particle system
        s_Data.m_FarFieldSystem = CreateScope<GPUParticleSystem>(maxFarField);
        if (!s_Data.m_FarFieldSystem->IsInitialized())
        {
            OLO_CORE_ERROR("PrecipitationSystem: Far-field GPUParticleSystem failed to initialize");
            s_Data.m_NearFieldSystem.reset();
            s_Data.m_FarFieldSystem.reset();
            return;
        }

        // Generate procedural precipitation textures (64x64 each)
        constexpr u32 texSize = 64;
        constexpr f32 center = static_cast<f32>(texSize) * 0.5f;
        constexpr f32 invRadius = 1.0f / center;

        auto createTex = [&texSize](auto pixelGen) -> Ref<Texture2D>
        {
            std::vector<u32> pixels(texSize * texSize);
            for (u32 y = 0; y < texSize; ++y)
            {
                for (u32 x = 0; x < texSize; ++x)
                {
                    pixels[y * texSize + x] = pixelGen(x, y);
                }
            }
            TextureSpecification spec;
            spec.Width = texSize;
            spec.Height = texSize;
            spec.Format = ImageFormat::RGBA8;
            spec.GenerateMips = false;
            auto tex = Texture2D::Create(spec);
            if (tex)
            {
                tex->SetData(pixels.data(), texSize * texSize * sizeof(u32));
            }
            return tex;
        };

        // Snow: soft radial with 6-fold crystalline modulation
        s_Data.m_SnowflakeTexture = createTex([&center, &invRadius](u32 x, u32 y) -> u32
                                              {
            f32 dx = (static_cast<f32>(x) + 0.5f - center) * invRadius;
            f32 dy = (static_cast<f32>(y) + 0.5f - center) * invRadius;
            f32 dist = std::sqrt(dx * dx + dy * dy);
            f32 angle = std::atan2(dy, dx);
            f32 crystalMod = 0.9f + 0.1f * std::cos(angle * 6.0f);
            f32 alpha = std::clamp((1.0f - dist / crystalMod), 0.0f, 1.0f);
            alpha *= alpha;
            auto a = static_cast<u8>(std::min(alpha, 1.0f) * 255.0f);
            return (static_cast<u32>(a) << 24u) | 0x00FFFFFFu; });

        // Rain: vertically elongated teardrop
        s_Data.m_RaindropTexture = createTex([&center, &invRadius](u32 x, u32 y) -> u32
                                             {
            f32 dx = (static_cast<f32>(x) + 0.5f - center) * invRadius;
            f32 dy = (static_cast<f32>(y) + 0.5f - center) * invRadius;
            // Stretch vertically: compress Y, widen X
            f32 distX = dx;
            f32 distY = dy * 0.4f; // Elongate vertically
            f32 dist = std::sqrt(distX * distX + distY * distY);
            // Teardrop: narrower at top, wider at bottom
            f32 tapering = 1.0f - 0.3f * std::max(dy, 0.0f);
            f32 alpha = std::clamp((1.0f - dist / std::max(tapering, 0.3f)), 0.0f, 1.0f);
            alpha = alpha * alpha * alpha; // Sharper falloff — glassy look
            // Slight blue tint (ABGR byte order for RGBA8)
            auto a = static_cast<u8>(std::min(alpha, 1.0f) * 255.0f);
            auto r = static_cast<u8>(200);
            auto g = static_cast<u8>(210);
            auto b = static_cast<u8>(240);
            return (static_cast<u32>(a) << 24u) | (static_cast<u32>(b) << 16u)
                 | (static_cast<u32>(g) << 8u)  | static_cast<u32>(r); });

        // Hail: hard-edged sphere (bright, opaque center)
        s_Data.m_HailstoneTexture = createTex([&center, &invRadius](u32 x, u32 y) -> u32
                                              {
            f32 dx = (static_cast<f32>(x) + 0.5f - center) * invRadius;
            f32 dy = (static_cast<f32>(y) + 0.5f - center) * invRadius;
            f32 dist = std::sqrt(dx * dx + dy * dy);
            // Sharp circular edge with a specular highlight
            f32 alpha = std::clamp((1.0f - dist) * 3.0f, 0.0f, 1.0f); // Hard edge
            // Specular highlight at upper-left
            f32 highlight = std::max(1.0f - std::sqrt((dx + 0.3f) * (dx + 0.3f) + (dy + 0.3f) * (dy + 0.3f)) * 2.5f, 0.0f);
            f32 luminance = std::clamp(0.85f + highlight * 0.15f, 0.0f, 1.0f);
            auto a = static_cast<u8>(std::min(alpha, 1.0f) * 255.0f);
            auto c = static_cast<u8>(luminance * 255.0f);
            return (static_cast<u32>(a) << 24u) | (static_cast<u32>(c) << 16u)
                 | (static_cast<u32>(c) << 8u)  | static_cast<u32>(c); });

        // Sleet: rounded flake — between snow and rain (less crystalline)
        s_Data.m_SleetTexture = createTex([&center, &invRadius](u32 x, u32 y) -> u32
                                          {
            f32 dx = (static_cast<f32>(x) + 0.5f - center) * invRadius;
            f32 dy = (static_cast<f32>(y) + 0.5f - center) * invRadius;
            // Slight 4-fold symmetry (less than snow's 6-fold)
            f32 angle = std::atan2(dy, dx);
            f32 mod = 0.95f + 0.05f * std::cos(angle * 4.0f);
            // Slight vertical elongation
            f32 adjustedDist = std::sqrt(dx * dx + dy * dy * 0.85f);
            f32 alpha = std::clamp((1.0f - adjustedDist / mod), 0.0f, 1.0f);
            alpha *= alpha;
            // Gray-white tint
            auto a = static_cast<u8>(std::min(alpha, 1.0f) * 255.0f);
            return (static_cast<u32>(a) << 24u) | 0x00E8E8F0u; });

        if (!s_Data.m_SnowflakeTexture || !s_Data.m_RaindropTexture || !s_Data.m_HailstoneTexture || !s_Data.m_SleetTexture)
        {
            OLO_CORE_ERROR("PrecipitationSystem: failed to create precipitation textures");
            s_Data.m_NearFieldSystem.reset();
            s_Data.m_FarFieldSystem.reset();
            return;
        }

        // Create precipitation UBO at binding 18
        s_Data.m_PrecipitationUBO = UniformBuffer::Create(
            PrecipitationUBOData::GetSize(),
            ShaderBindingLayout::UBO_PRECIPITATION, "PrecipitationUBO");

        if (!s_Data.m_PrecipitationUBO)
        {
            OLO_CORE_ERROR("PrecipitationSystem: failed to create precipitation UBO");
            s_Data.m_NearFieldSystem.reset();
            s_Data.m_FarFieldSystem.reset();
            return;
        }

        // Load accumulation feed compute shader (optional — may not exist yet)
        s_Data.m_FeedShader = ComputeShader::Create("assets/shaders/compute/Precipitation_Feed.comp");
        if (!s_Data.m_FeedShader)
        {
            OLO_CORE_WARN("PrecipitationSystem: Precipitation_Feed.comp not found — accumulation bridge disabled");
        }

        // Create GPU timer queries for performance monitoring
        RenderCommand::CreateQueries(RHI::QueryType::TimeElapsed, s_Data.m_TimerQueries);

        s_Data.m_CurrentIntensity = 0.0f;
        s_Data.m_TargetIntensity = 0.0f;
        s_Data.m_AccumulatedTime = 0.0f;
        s_Data.m_EmissionReductionFactor = 1.0f;
        s_Data.m_TimerQueryActive = false;
        s_Data.m_CurrentTimerQuery = 0;
        s_Data.m_LastFrameTimeMs = 0.0f;
        s_Data.m_HasLastView = false;
        s_Data.m_Initialized = true;

        // Seed the emitter RNG for deterministic startup behavior
        PrecipitationEmitter::Seed(42u);

        OLO_CORE_INFO("PrecipitationSystem initialized ({}k near + {}k far particles)", maxNearField / 1000, maxFarField / 1000);
    }

    void PrecipitationSystem::Shutdown()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.m_TimerQueries[0].IsValid())
        {
            RenderCommand::DeleteQueries(s_Data.m_TimerQueries);
            s_Data.m_TimerQueries[0] = RHI::NullResource;
            s_Data.m_TimerQueries[1] = RHI::NullResource;
        }
        s_Data.m_TimerQueryActive = false;
        s_Data.m_CurrentTimerQuery = 0;
        s_Data.m_LastFrameTimeMs = 0.0f;

        s_Data.m_NearFieldSystem.reset();
        s_Data.m_FarFieldSystem.reset();
        s_Data.m_SnowflakeTexture = nullptr;
        s_Data.m_RaindropTexture = nullptr;
        s_Data.m_HailstoneTexture = nullptr;
        s_Data.m_SleetTexture = nullptr;
        s_Data.m_PrecipitationUBO = nullptr;
        s_Data.m_FeedShader = nullptr;
        s_FeedParamsUBO = nullptr;
        s_Data.m_HasLastView = false;
        s_Data.m_Veil = {};
        s_Data.m_Initialized = false;

        OLO_CORE_INFO("PrecipitationSystem shut down");
    }

    bool PrecipitationSystem::IsInitialized()
    {
        OLO_PROFILE_FUNCTION();

        return s_Data.m_Initialized;
    }

    void PrecipitationSystem::Update(const PrecipitationSettings& settings,
                                     const PrecipitationView& view,
                                     const glm::vec3& windDir,
                                     f32 windSpeed,
                                     Timestep dt,
                                     bool standing)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized)
        {
            return;
        }

        f32 deltaTime = static_cast<f32>(dt);
        if (!settings.MotionStreaks)
            s_Data.m_StreakSeconds = 0.0f; // also while it stands: in a pause nothing below is reached
        if (standing)
        {
            Stand(settings, view, windDir, windSpeed, deltaTime);
            return;
        }

        const PrecipitationView lastView = s_Data.m_HasLastView ? std::exchange(s_Data.m_LastView, view) : (s_Data.m_LastView = view);
        s_Data.m_HasLastView = true;
        const auto simulationOf = [&](const PrecipitationSettings& with)
        {
            GPUSimParams params = CreateSimParams(deltaTime, with);
            if (with.FallsDownTheScreen)
            {
                params.FallLowerEdge = view.LowerEdge();
                params.FallUpperEdge = view.UpperEdge();
                CarryAlong(params, lastView, view, deltaTime);
            }
            return params;
        };
        s_Data.m_AccumulatedTime += deltaTime;
        s_Data.m_StreakSeconds = settings.MotionStreaks ? deltaTime : 0.0f;

        const auto veil = [&]()
        { s_Data.m_Veil.Update(settings, lastView, view, { .Intensity = s_Data.m_CurrentIntensity, .WindDirection = windDir, .WindSpeed = windSpeed, .Seconds = deltaTime }); };

        if (!settings.Enabled)
        {
            // Still simulate existing particles to let them die naturally.
            // Use a drain timer to ensure we don't stop while particles are alive.
            if (s_Data.m_CurrentIntensity > 0.001f)
            {
                // Start/extend drain: worst-case particle lifetime plus some margin
                s_Data.m_DrainTimeRemaining = std::max(s_Data.m_DrainTimeRemaining, DrainTime(settings));
            }

            if (s_Data.m_CurrentIntensity > 0.001f || s_Data.m_DrainTimeRemaining > 0.0f)
            {
                s_Data.m_TargetIntensity = 0.0f;
                s_Data.m_CurrentIntensity = std::lerp(s_Data.m_CurrentIntensity, 0.0f,
                                                      std::clamp(settings.TransitionSpeed * deltaTime, 0.0f, 1.0f));

                s_Data.m_DrainTimeRemaining = std::max(s_Data.m_DrainTimeRemaining - deltaTime, 0.0f);

                GPUSimParams simParams = simulationOf(settings);
                // During drain, zero bounce and full friction to let particles settle
                simParams.CollisionBounce = 0.0f;
                simParams.CollisionFriction = 1.0f;

                simParams.MaxParticles = s_Data.m_NearFieldSystem->GetMaxParticles();
                s_Data.m_NearFieldSystem->Simulate(simParams);
                s_Data.m_NearFieldSystem->Compact();
                s_Data.m_NearFieldSystem->PrepareIndirectDraw();

                simParams.MaxParticles = s_Data.m_FarFieldSystem->GetMaxParticles();
                s_Data.m_FarFieldSystem->Simulate(simParams);
                s_Data.m_FarFieldSystem->Compact();
                s_Data.m_FarFieldSystem->PrepareIndirectDraw();
            }

            veil();
            s_Data.m_LastAccumulationFeedCount = 0;
            return;
        }

        // Outside the timer below: the volume is shared, and its cost must not
        // read as precipitation over its frame budget and thin the snow.
        WindSystem::PrepareTurbulence();

        // --- Begin GPU timer ---
        u32 queryIdx = s_Data.m_CurrentTimerQuery;
        RenderCommand::BeginQuery(RHI::QueryType::TimeElapsed, s_Data.m_TimerQueries[queryIdx]);

        // 1. Intensity interpolation
        s_Data.m_LastBaseEmissionRate = settings.BaseEmissionRate;
        s_Data.m_TargetIntensity = settings.Intensity;
        s_Data.m_FallingType = settings.Type;
        f32 lerpFactor = std::clamp(settings.TransitionSpeed * deltaTime, 0.0f, 1.0f);
        s_Data.m_CurrentIntensity = std::lerp(s_Data.m_CurrentIntensity, s_Data.m_TargetIntensity, lerpFactor);

        veil();

        // What was emitted lives on after the intensity has faded or the kind has changed: a pause
        // has to know of it.
        s_Data.m_DrainTimeRemaining = std::max(s_Data.m_DrainTimeRemaining - deltaTime,
                                               s_Data.m_CurrentIntensity > 0.001f ? DrainTime(settings) : 0.0f);

        // 2. Apply emission reduction factor from frame budget
        f32 effectiveIntensity = s_Data.m_CurrentIntensity * s_Data.m_EmissionReductionFactor;

        // What goes along with the camera comes in round the last view, and is carried to this one
        // with the rest. Blown towards the camera, it comes in on the far side of it.
        const glm::vec3 emitFrom = settings.FallsDownTheScreen ? lastView.Position : view.Position;
        glm::vec3 emitWindDir = windDir;
        f32 emitWindSpeed = windSpeed;
        if (settings.FallsDownTheScreen)
        {
            constexpr f32 kUpwind = 8.0f; // ComputeSpawnVolume goes half of it: four seconds of the way
            const glm::vec3 blown = PrecipitationEmitter::SteadyVelocity(settings, windDir, windSpeed);
            const glm::vec3 turned = KeepFallingOnScreen(blown, view.LowerEdge(), view.UpperEdge()) - blown;
            const glm::vec3 from = windDir * windSpeed + turned * kUpwind;
            emitWindSpeed = glm::length(from);
            emitWindDir = emitWindSpeed > 1e-4f ? from / emitWindSpeed : windDir;
        }

        // 3. Generate and emit near-field particles
        auto nearParticles = PrecipitationEmitter::GenerateParticles(
            emitFrom, lastView.Position, settings, effectiveIntensity,
            PrecipitationLayer::NearField, emitWindDir, emitWindSpeed, deltaTime);

        if (!nearParticles.empty())
        {
            s_Data.m_NearFieldSystem->EmitParticles(std::span<const GPUParticle>(nearParticles));
        }

        // 4. Generate and emit far-field particles
        auto farParticles = PrecipitationEmitter::GenerateParticles(
            emitFrom, lastView.Position, settings, effectiveIntensity,
            PrecipitationLayer::FarField, emitWindDir, emitWindSpeed, deltaTime);

        if (!farParticles.empty())
        {
            s_Data.m_FarFieldSystem->EmitParticles(std::span<const GPUParticle>(farParticles));
        }

        // 5. GPU simulation for both layers
        GPUSimParams simParams = simulationOf(settings);

        // Near-field
        simParams.MaxParticles = s_Data.m_NearFieldSystem->GetMaxParticles();
        s_Data.m_NearFieldSystem->Simulate(simParams);
        s_Data.m_NearFieldSystem->Compact();
        s_Data.m_NearFieldSystem->PrepareIndirectDraw();

        // Far-field
        simParams.MaxParticles = s_Data.m_FarFieldSystem->GetMaxParticles();
        s_Data.m_FarFieldSystem->Simulate(simParams);
        s_Data.m_FarFieldSystem->Compact();
        s_Data.m_FarFieldSystem->PrepareIndirectDraw();

        // 6. Accumulation bridge — feed landed particles to snow depth clipmap
        //    Only snow and sleet contribute to accumulation
        if (bool typeCanAccumulate = (settings.Type == PrecipitationType::Snow || settings.Type == PrecipitationType::Sleet); settings.FeedAccumulation && typeCanAccumulate && s_Data.m_FeedShader && SnowAccumulationSystem::IsInitialized())
        {
            s_Data.m_FeedShader->Bind();
            // Former bare uniforms via ComputeShader::Set*, a deliberate no-op
            // on the Vulkan route — now one std140 refill per update (issue
            // #691, the HZB pattern). The clipmap trio lets the
            // compute convert world pos → clipmap UV.
            if (!s_FeedParamsUBO)
            {
                s_FeedParamsUBO = UniformBuffer::Create(UBOStructures::PrecipitationFeedUBO::GetSize(),
                                                        ShaderBindingLayout::UBO_PRECIPITATION_FEED);
            }
            const glm::vec4 clipmapParams = SnowAccumulationSystem::GetClipmapParams();
            UBOStructures::PrecipitationFeedUBO feedParams{};
            feedParams.ClipmapCenter = glm::vec2(clipmapParams.x, clipmapParams.y);
            feedParams.ClipmapExtent = clipmapParams.z;
            feedParams.ClipmapResolution = static_cast<i32>(SnowAccumulationSystem::GetTextureResolution());
            feedParams.AccumulationFeedRate = settings.AccumulationFeedRate;
            feedParams.GroundY = settings.GroundY;
            feedParams.GroundThreshold = 0.5f; // Tolerance for ground contact
            s_FeedParamsUBO->SetData(&feedParams, sizeof(feedParams));
            s_FeedParamsUBO->Bind();

            // Bind snow depth texture as R32UI image for atomic CAS writes
            SnowAccumulationSystem::BindSnowDepthImageUint(1);

            // Rebind near-field particle SSBO before dispatching feed compute,
            // because far-field Simulate()/Compact() left the far-field SSBO bound.
            s_Data.m_NearFieldSystem->GetParticleSSBO()->Bind();

            // Feed from near-field system. Precipitation_Feed.comp reads the alive
            // count straight from the already-bound counter SSBO and self-bounds via
            // `if (idx >= aliveCount) return;`, so we dispatch a fixed group count
            // sized to buffer capacity instead of reading the alive count back to the
            // CPU every frame. A per-frame GetAliveCount() here forced a
            // glGetNamedBufferSubData readback of a GL_DYNAMIC_COPY buffer every
            // frame, which the driver reported as a per-frame VIDEO->HOST buffer
            // migration (issue #551, hundreds of log lines/sec). The feed-count stat
            // is refreshed periodically instead of every frame — see below.
            u32 nearMaxParticles = s_Data.m_NearFieldSystem->GetMaxParticles();
            if (nearMaxParticles > 0)
            {
                u32 groups = (nearMaxParticles + 255) / 256;
                RenderCommand::DispatchCompute(groups, 1, 1);
                RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderImageAccess | MemoryBarrierFlags::TextureFetch);
            }

            constexpr u32 k_FeedStatRefreshIntervalFrames = 30;
            if ((s_Data.m_FeedStatRefreshCounter++ % k_FeedStatRefreshIntervalFrames) == 0)
            {
                s_Data.m_LastAccumulationFeedCount = s_Data.m_NearFieldSystem->GetAliveCount();
            }
        }
        else
        {
            s_Data.m_LastAccumulationFeedCount = 0;
        }

        // --- End GPU timer ---
        RenderCommand::EndQuery(RHI::QueryType::TimeElapsed);

        // Read back previous frame's timer result (double-buffered to avoid stalls)
        u32 prevQueryIdx = 1 - queryIdx;
        if (s_Data.m_TimerQueryActive)
        {
            if (RenderCommand::IsQueryResultAvailable(s_Data.m_TimerQueries[prevQueryIdx]))
            {
                const u64 elapsedNs = RenderCommand::GetQueryResultU64(s_Data.m_TimerQueries[prevQueryIdx]);
                s_Data.m_LastFrameTimeMs = static_cast<f32>(elapsedNs) / 1000000.0f;
            }
            // If not available yet, keep the previous value — avoids CPU stall
        }
        s_Data.m_CurrentTimerQuery = prevQueryIdx;
        s_Data.m_TimerQueryActive = true;

        // 7. Frame budget control
        if (s_Data.m_LastFrameTimeMs > settings.FrameBudgetMs)
        {
            s_Data.m_EmissionReductionFactor *= 0.9f; // Reduce by 10%
            s_Data.m_EmissionReductionFactor = std::max(s_Data.m_EmissionReductionFactor, 0.1f);
        }
        else if (s_Data.m_LastFrameTimeMs < settings.FrameBudgetMs * 0.8f)
        {
            s_Data.m_EmissionReductionFactor = std::min(s_Data.m_EmissionReductionFactor * 1.05f, 1.0f);
        }
        else
        {
            // No additional handling required.
        }
    }

    void PrecipitationSystem::Stand(const PrecipitationSettings& settings, const PrecipitationView& view, const glm::vec3& windDir, f32 windSpeed, f32 deltaTime)
    {
        const glm::vec3& cameraPos = view.Position;
        const PrecipitationView lastView = s_Data.m_HasLastView ? std::exchange(s_Data.m_LastView, view) : (s_Data.m_LastView = view);
        s_Data.m_HasLastView = true;
        const bool inTheAir = s_Data.m_CurrentIntensity > 0.001f || s_Data.m_DrainTimeRemaining > 0.0f;
        const bool falls = settings.Enabled && settings.Intensity > 0.001f;
        // Flying over a paused mountain leads from rain into snow and out of it.
        const bool renew = falls ? s_Data.m_CurrentIntensity <= 0.001f || s_Data.m_FallingType != settings.Type : inTheAir;
        if (renew)
        {
            s_Data.m_CurrentIntensity = falls ? settings.Intensity : 0.0f;
            s_Data.m_TargetIntensity = s_Data.m_CurrentIntensity;
            s_Data.m_FallingType = settings.Type;
            s_Data.m_DrainTimeRemaining = falls ? DrainTime(settings) : 0.0f;
        }
        s_Data.m_Veil.Update(settings, lastView, view, { .Intensity = s_Data.m_CurrentIntensity, .WindDirection = windDir, .WindSpeed = windSpeed, .Seconds = deltaTime, .Standing = true, .AtOnce = renew });
        if (!renew && !falls)
        {
            s_Data.m_LastAccumulationFeedCount = 0;
            return;
        }

        for (const auto layer : { PrecipitationLayer::NearField, PrecipitationLayer::FarField })
        {
            auto& system = layer == PrecipitationLayer::NearField ? *s_Data.m_NearFieldSystem : *s_Data.m_FarFieldSystem;
            if (renew)
            {
                // Longer than anything lives, then a compaction: every slot is free again.
                GPUSimParams clear{};
                clear.DeltaTime = 1.0e6f;
                clear.MaxParticles = system.GetMaxParticles();
                system.Simulate(clear);
                system.Compact();
                const auto particles = PrecipitationEmitter::GenerateStanding(cameraPos, settings, s_Data.m_CurrentIntensity * s_Data.m_EmissionReductionFactor,
                                                                              layer, windDir, windSpeed);
                for (std::span<const GPUParticle> left(particles); !left.empty();)
                {
                    const auto batch = left.first(std::min<sizet>(left.size(), GPUParticleSystem::MAX_EMIT_BATCH));
                    system.EmitParticles(batch);
                    left = left.subspan(batch.size());
                }
            }
            GPUSimParams still{}; // no time, no force: only the wrap round the camera
            still.MaxParticles = system.GetMaxParticles();
            const auto [low, high] = PrecipitationEmitter::ComputeOccupiedVolume(cameraPos, settings, layer, windDir, windSpeed);
            still.EnableWrap = 1;
            still.WrapMin = low;
            still.WrapSize = high - low;
            if (settings.FallsDownTheScreen && !renew)
                CarryAlong(still, lastView, view, deltaTime);
            system.Simulate(still);
            system.Compact();
            system.PrepareIndirectDraw();
        }
        s_Data.m_LastAccumulationFeedCount = 0;
    }

    void PrecipitationSystem::Render()
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized)
        {
            return;
        }

        ParticleBatchRenderer::Flush();

        // Select texture based on active precipitation type
        const auto& tex = [&]() -> const Ref<Texture2D>&
        {
            // We need to know the current type — peek at the UBO data
            i32 typeVal = static_cast<i32>(s_Data.m_GPUData.TypeParams.x);
            switch (static_cast<PrecipitationType>(typeVal))
            {
                case PrecipitationType::Rain:
                    return s_Data.m_RaindropTexture;
                case PrecipitationType::Hail:
                    return s_Data.m_HailstoneTexture;
                case PrecipitationType::Sleet:
                    return s_Data.m_SleetTexture;
                default:
                    return s_Data.m_SnowflakeTexture;
            }
        }();

        // Render near-field particles (detailed, closer)
        ParticleBatchRenderer::RenderGPUBillboards(*s_Data.m_NearFieldSystem, tex, s_Data.m_StreakSeconds);

        // Render far-field particles (atmospheric, dimmer)
        ParticleBatchRenderer::RenderGPUBillboards(*s_Data.m_FarFieldSystem, tex, s_Data.m_StreakSeconds);
    }

    void PrecipitationSystem::UpdateScreenEffectsUBO(const PrecipitationSettings& settings,
                                                     const glm::vec2& windDirScreen,
                                                     f32 time)
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.m_Initialized || !s_Data.m_PrecipitationUBO)
        {
            return;
        }

        auto& gpu = s_Data.m_GPUData;
        gpu.IntensityAndScreenFX = glm::vec4(
            s_Data.m_CurrentIntensity,
            settings.WindInfluence,
            settings.ScreenStreaksEnabled ? settings.ScreenStreakIntensity : 0.0f,
            settings.ScreenStreakLength);
        gpu.LensParams = glm::vec4(
            settings.LensImpactsEnabled ? settings.LensImpactRate : 0.0f,
            settings.LensImpactLifetime,
            settings.LensImpactSize,
            settings.Enabled ? 1.0f : 0.0f);
        gpu.ScreenWindAndTime = glm::vec4(
            windDirScreen.x, windDirScreen.y,
            time,
            settings.ScreenStreaksEnabled ? 1.0f : 0.0f);
        gpu.ParticleColor = settings.ParticleColor;
        gpu.TypeParams = glm::vec4(
            static_cast<f32>(std::to_underlying(settings.Type)),
            0.0f, 0.0f, 0.0f);

        s_Data.m_PrecipitationUBO->SetData(&gpu, PrecipitationUBOData::GetSize());
        // SetData updates the underlying buffer but doesn't refresh the
        // indexed binding point — passes like IBL precompute can displace
        // binding 18 between this upload and the precipitation post pass.
        s_Data.m_PrecipitationUBO->Bind();
    }

    void PrecipitationSystem::Reset()
    {
        OLO_PROFILE_FUNCTION();

        if (s_Data.m_Initialized)
        {
            if (s_Data.m_NearFieldSystem)
            {
                u32 maxNear = s_Data.m_NearFieldSystem->GetMaxParticles();
                s_Data.m_NearFieldSystem->Shutdown();
                s_Data.m_NearFieldSystem->Init(maxNear);
            }
            if (s_Data.m_FarFieldSystem)
            {
                u32 maxFar = s_Data.m_FarFieldSystem->GetMaxParticles();
                s_Data.m_FarFieldSystem->Shutdown();
                s_Data.m_FarFieldSystem->Init(maxFar);
            }
            s_Data.m_CurrentIntensity = 0.0f;
            s_Data.m_TargetIntensity = 0.0f;
            s_Data.m_AccumulatedTime = 0.0f;
            s_Data.m_EmissionReductionFactor = 1.0f;
            s_Data.m_DrainTimeRemaining = 0.0f;
            s_Data.m_HasLastView = false;
            s_Data.m_Veil = {};

            // Clear timer state so stale timing doesn't affect budget calculations
            s_Data.m_TimerQueryActive = false;
            s_Data.m_CurrentTimerQuery = 0;
            s_Data.m_LastFrameTimeMs = 0.0f;
            s_Data.m_LastAccumulationFeedCount = 0;
        }
    }

    void PrecipitationSystem::SetIntensity(f32 intensity)
    {
        OLO_PROFILE_FUNCTION();

        s_Data.m_TargetIntensity = std::clamp(intensity, 0.0f, 1.0f);
    }

    void PrecipitationSystem::SetIntensityImmediate(f32 intensity)
    {
        OLO_PROFILE_FUNCTION();

        f32 clamped = std::clamp(intensity, 0.0f, 1.0f);
        s_Data.m_CurrentIntensity = clamped;
        s_Data.m_TargetIntensity = clamped;
    }

    f32 PrecipitationSystem::GetCurrentIntensity()
    {
        OLO_PROFILE_FUNCTION();

        return s_Data.m_CurrentIntensity;
    }

    PrecipitationStats PrecipitationSystem::GetStatistics()
    {
        OLO_PROFILE_FUNCTION();

        PrecipitationStats stats;
        if (s_Data.m_Initialized)
        {
            stats.NearFieldAlive = s_Data.m_NearFieldSystem ? s_Data.m_NearFieldSystem->GetAliveCount() : 0;
            stats.FarFieldAlive = s_Data.m_FarFieldSystem ? s_Data.m_FarFieldSystem->GetAliveCount() : 0;
            stats.AccumulationFeedCount = s_Data.m_LastAccumulationFeedCount;
            stats.EffectiveEmissionRate = PrecipitationEmitter::CalculateEmissionRate(
                                              s_Data.m_LastBaseEmissionRate, s_Data.m_CurrentIntensity) *
                                          s_Data.m_EmissionReductionFactor;
            stats.GPUTimeMs = s_Data.m_LastFrameTimeMs;
        }
        return stats;
    }

    const GPUParticleSystem* PrecipitationSystem::GetNearField()
    {
        return s_Data.m_NearFieldSystem.get();
    }

    const GPUParticleSystem* PrecipitationSystem::GetFarField()
    {
        return s_Data.m_FarFieldSystem.get();
    }

    const PrecipitationVeil& PrecipitationSystem::GetVeil()
    {
        return s_Data.m_Veil;
    }

    Ref<UniformBuffer> PrecipitationSystem::GetPrecipitationUBO()
    {
        return s_Data.m_PrecipitationUBO;
    }
} // namespace OloEngine
