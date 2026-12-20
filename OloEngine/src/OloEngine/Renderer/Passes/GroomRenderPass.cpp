#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"

#include "OloEngine/Groom/GroomPreparationDecision.h"
#include "OloEngine/Groom/GroomSoftIntersection.h"

#include "OloEngine/Core/PerformanceProfiler.h"

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Groom/CoatVolumeAdmission.h"
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Renderer/LightCulling/TiledForwardPlus.h"
#include "OloEngine/Renderer/Passes/DeferredLightingPass.h"
#include "OloEngine/Renderer/RenderGraphOutOfBand.h"
#include "OloEngine/Renderer/RGBuilder.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/Shader.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/Texture3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Renderer/UniformBuffer.h"
#include "OloEngine/Renderer/VertexArray.h"
#include "OloEngine/Renderer/VertexBuffer.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <limits>
#include <optional>
#include <vector>

namespace OloEngine
{
    namespace
    {
        [[nodiscard]] f32 ProtectedRootFraction(f32 authored) noexcept
        {
            return std::isfinite(authored) ? std::clamp(authored, 0.0f, 1.0f) : 0.25f;
        }

        [[nodiscard]] bool NeedsSoftIntersectionInputs(const GroomStrandRequest& request) noexcept
        {
            // Full protection is the disabled draw. It must not schedule the
            // displaced-water replay or sample contact inputs requested by another coat.
            return request.SoftIntersections && ProtectedRootFraction(request.IntersectionProtectedRoot) < 1.0f &&
                   (request.AutomaticIntersectionDistance ||
                    (std::isfinite(request.IntersectionFadeDistance) && request.IntersectionFadeDistance > 0.0f));
        }

        // A surface's positions and indices, hashed by content: what a body
        // marked from it depends on, whichever entity's copy it is.
        [[nodiscard]] u64 SurfaceContentHash(const GroomSurfaceView& surface)
        {
            u64 hash = 1469598103934665603ull;
            const auto mix = [&hash](u64 value)
            { hash = (hash ^ value) * 1099511628211ull; };
            mix((static_cast<u64>(surface.VertexCount) << 32u) | surface.IndexCount);
            for (u32 v = 0; v < surface.VertexCount; ++v)
            {
                const glm::vec3 p = surface.Position(v);
                mix((static_cast<u64>(std::bit_cast<u32>(p.x)) << 32u) | std::bit_cast<u32>(p.y));
                mix(std::bit_cast<u32>(p.z));
            }
            for (u32 i = 0; i + 1u < surface.IndexCount; i += 2u)
            {
                mix((static_cast<u64>(surface.Indices[i]) << 32u) | surface.Indices[i + 1u]);
            }
            if ((surface.IndexCount & 1u) != 0u)
            {
                mix(surface.Indices[surface.IndexCount - 1u]);
            }
            return hash;
        }

        // Everything MarkBodyInDensityVolume reads but the body's transform,
        // hashed: the grid, the sky cells near the coat (all it reads of the
        // density, GroomCoatShadow::BodySkyCellsNearCoat), and the surface's
        // positions and indices. The key of GroomRenderPass's body bakes
        // (#1559); the transform is matched beside it, within
        // GroomCoatShadow::kBodyPlacementToleranceVoxels (BodyPlacementVoxels).
        //
        // NEITHER THE DENSITY NOR THE TRANSFORM'S BITS (#1646). A herd shares
        // one body on a handful of grids, under coats a few strands apart and
        // through a body-to-coat matrix that is the same matrix for every
        // animal -- but evaluated through each animal's own world transform, so
        // its bits differ in the last places. Keyed on either, no two foxes
        // shared a bake, and the acceptance scene re-marked the same body at
        // 150-250 ms a time, once per fox and per coat LOD step.
        [[nodiscard]] u64 CoatBodyKey(const GroomCoatShadow::DensityVolume& volume, std::span<const u8> nearCoat,
                                      const GroomSurfaceView& surface)
        {
            u64 hash = 1469598103934665603ull;
            const auto mix = [&hash](u64 value)
            { hash = (hash ^ value) * 1099511628211ull; };
            mix((static_cast<u64>(static_cast<u32>(volume.Dimensions.x)) << 32u) | static_cast<u32>(volume.Dimensions.y));
            mix(static_cast<u64>(static_cast<u32>(volume.Dimensions.z)));
            for (glm::length_t axis = 0; axis < 3; ++axis)
            {
                mix((static_cast<u64>(std::bit_cast<u32>(volume.BoundsMin[axis])) << 32u) |
                    std::bit_cast<u32>(volume.BoundsMax[axis]));
            }
            u64 bits = 0;
            u32 filled = 0;
            for (const u8 cell : nearCoat)
            {
                bits = (bits << 1u) | (cell != 0u ? 1u : 0u);
                if (++filled == 64u)
                {
                    mix(bits);
                    bits = 0;
                    filled = 0;
                }
            }
            mix(bits ^ filled);
            mix(SurfaceContentHash(surface));
            return hash;
        }

        // The surface's box in its own space, for BodyPlacementVoxels; false for
        // a surface with no vertex.
        [[nodiscard]] bool SurfaceBounds(const GroomSurfaceView& surface, glm::vec3& outLo, glm::vec3& outHi)
        {
            if (surface.VertexCount == 0u)
            {
                return false;
            }
            outLo = surface.Position(0);
            outHi = outLo;
            for (u32 v = 1; v < surface.VertexCount; ++v)
            {
                const glm::vec3 p = surface.Position(v);
                outLo = glm::min(outLo, p);
                outHi = glm::max(outHi, p);
            }
            return true;
        }

        // The stochastic hash's seed. Fixed rather than random: two runs of the
        // same frame must produce the same picture, or every pixel A/B in the
        // verification matrix becomes a comparison of two noise fields.
        constexpr u32 kStochasticSeed = 1246;

        // The u_GroomViewport.z the shader widens a card by (#1558): 0 on the
        // strand tier, whose growth is 1 anyway.
        [[nodiscard]] f32 GroomCardCoverageGrowthBlend(const GroomStrandRequest& request) noexcept
        {
            if (request.LodLevel == nullptr || request.LodLevel->Representation != GroomRepresentation::Card)
            {
                return 0.0f;
            }
            return OloEngine::GroomCardCoverageGrowthBlend(request.Lod.PixelSize, request.LodLevel->SourcePixelSize);
        }

        // The u_GroomViewport.w the shader draws a thinned strand by (#1558): the
        // width-compensation cap on the strand tier, 0 on a card level (whose
        // coverage slot carries its growth) and where nothing is compensated.
        [[nodiscard]] f32 GroomStrandStrideCap(const GroomStrandRequest& request) noexcept
        {
            const f32 cap = request.Build.MaxWidthCompensation;
            if (request.LodLevel != nullptr || !std::isfinite(cap) || !(cap > 1.0f))
            {
                return 0.0f;
            }
            return cap;
        }

        // Microseconds since `start`, for the per-stage counters.
        [[nodiscard]] u64 MicrosecondsSince(std::chrono::steady_clock::time_point start) noexcept
        {
            return static_cast<u64>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
        }

        // How many coat volumes may be resident at once. A budget rather than
        // "as many as ask", because the representation is a 3D texture whose size
        // grows with the CUBE of its resolution, so a scene full of coats could
        // otherwise spend a gigabyte with nothing saying so. A coat that does not
        // get a slot falls back unshadowed with a counted reason
        // (BudgetExhausted), which is the loud answer.
        constexpr u32 kMaxResidentCoatVolumes = 8;

        // A streamed rest stream's upload chunk (#1608): 16 MiB of ribbon at a
        // time, so the build's transient is a chunk and not the coat.
        constexpr u32 kRestStreamChunkVertices = 262144;

        // ...AND THE BUDGET IS BYTES PAST THAT COUNT (#1259). Eight slots of any
        // size let eight close-up coats hold gigabytes while a herd of small
        // ones -- 16^3 volumes of a few hundred KiB -- was refused, and a coat
        // refused its volume loses its dual scattering with it: the fox herd's
        // hero rendered dark brown where it is orange, because forty other
        // foxes had been reached first. Past the eighth volume a newcomer is
        // admitted while the resident set stays within this many bytes.
        constexpr u64 kMaxResidentCoatVolumeBytes = 256ull * 1024ull * 1024ull;

        // An upper bound on a newly built volume's bytes at `resolution`: the
        // whole ring at RGBA32F plus the body texture. The real grid is that
        // long only on its longest axis, so this over-counts, never under.
        [[nodiscard]] u64 EstimateCoatVolumeBytes(u32 resolution, u32 ringSlots) noexcept
        {
            const u64 voxels = static_cast<u64>(resolution) * resolution * resolution;
            return voxels * ((16ull * ringSlots) + 4ull);
        }

        // Releasing a coat volume is FOUR steps that must never be separated:
        // give the bytes back to the cache total, drop the texture, clear the
        // resolution that says a bake is resident, and drop the pose a bound
        // coat's bake was made at (#1426) -- a snapshot outliving its volume
        // would make the next bake's source look like a pose bake. Done by hand at each of
        // the four sites that release one, the accounting drifted — EvictToBudget
        // subtracted only the geometry's bytes, so every evicted coat left
        // m_CacheBytes permanently inflated and the pass could evict healthy
        // entries forever while reporting itself over budget.
        template<typename EntryT>
        void ReleaseCoatVolume(EntryT& entry, u64& cacheBytes) noexcept
        {
            cacheBytes -= std::min(cacheBytes, entry.CoatBytes);
            entry.CoatVolume = nullptr;
            entry.CoatBody = nullptr;
            // A shared rest bake (#1594) is given back by the pass once no
            // entry holds it (PruneSharedCoatVolumes); its bytes are its own.
            entry.CoatShared = nullptr;
            // The whole ring: its bytes are all in CoatBytes, so all of it goes.
            for (auto& slot : entry.CoatRing)
            {
                slot = {};
            }
            entry.CoatSlot = 0;
            entry.CoatResolution = 0;
            entry.CoatBytes = 0;
            // Its CPU inputs go with it, by capacity, not just by size (#1533):
            // cleared, they kept a posed coat's captured pose and bake subset
            // -- tens of MiB -- for a volume that no longer exists. No steady
            // state releases a volume, so nothing reallocates every frame.
            std::vector<glm::vec3>().swap(entry.CoatBakedPose);
            std::vector<GroomRestPoseSegment>().swap(entry.CoatPoseSubset);
            entry.CoatPoseSubsetStride = 0;
            entry.CoatPoseSubsetSource = nullptr;
            entry.CoatBakedFromPose = false;
            entry.CoatDriftVoxels = 0.0f;
            entry.CoatBodyVoxels = 0;
            entry.CoatBakedWithSurface = false;
            entry.CoatBorrowed = false;
            entry.CoatLenderKey = 0;
        }

        [[nodiscard]] BufferLayout StrandVertexLayout()
        {
            // Mirrors GroomStrandVertex and GroomStrand.glsl's attribute
            // block. On Vulkan none of this is used — ADR 0011 §5 leaves that
            // backend with no vertex input state and the shader pulls the same
            // bytes by index — so the two descriptions have to agree by the
            // struct's size, which GroomStrandMesh.h static_asserts.
            return BufferLayout{ { ShaderDataType::Float3, "a_Position" },
                                 { ShaderDataType::Float3, "a_Other" },
                                 { ShaderDataType::Float, "a_Side" },
                                 { ShaderDataType::Float, "a_Radius" },
                                 { ShaderDataType::Float2, "a_Coords" },
                                 { ShaderDataType::Float, "a_SegmentId" },
                                 { ShaderDataType::Float, "a_Tint" },
                                 // #1249: last frame's centreline point. Declared
                                 // even though an unbound groom writes it equal to
                                 // a_Position, because a layout that varied with
                                 // the binding would make NVIDIA specialize a
                                 // vertex-shader variant per groom (GL debug id
                                 // 131218) and would need a second shader.
                                 { ShaderDataType::Float3, "a_PrevPosition" },
                                 { ShaderDataType::Float, "a_CoverageGrowth" } };
        }

        // How far a wet coat's points can sit from its dry pose (#1615), for the
        // caster runs the shadow views cull and thin by: the wet deformation
        // keeps every point within its strand's length of its root, so twice
        // the longest strand. Zero for a dry coat or a response that leaves the
        // geometry alone.
        [[nodiscard]] f32 GroomWetCasterDisplacement(const GroomStrandRequest& request, f32 maxStrandLength) noexcept
        {
            const GroomWetResponse& response = request.WetResponse;
            const bool reshapes = response.Flatten > 0.0f || response.Shorten > 0.0f || response.Clump > 0.0f;
            if (!request.Wetness.Any() || !reshapes || !std::isfinite(maxStrandLength))
            {
                return 0.0f;
            }
            return 2.0f * std::max(maxStrandLength, 0.0f);
        }
    } // namespace

    GroomRenderPass::GroomRenderPass()
    {
        SetName("GroomRenderPass");
    }

    void GroomRenderPass::Init(const FramebufferSpecification& spec)
    {
        OLO_PROFILE_FUNCTION();

        m_FramebufferSpec = spec;
        m_Shader = Shader::Create("assets/shaders/GroomStrand.glsl");
        // ONE buffer on the shared PASS-LOCAL slot. See GroomStrandParamsUBO:
        // a second buffer on UBO_MODEL would have fought the engine's own
        // per-draw model UBO for binding 3, and a UniformBuffer claims its
        // binding point at construction.
        m_ParamsUBO =
            UniformBuffer::Create(UBOStructures::GroomStrandParamsUBO::GetSize(), ShaderBindingLayout::UBO_USER_0, "GroomStrandParams");

        // A 1x1x1 ZERO volume, bound whenever a draw has no coat volume of its
        // own. The shader declares the sampler unconditionally, and a dangling
        // sampler is undefined behaviour rather than a zero read -- so
        // something valid is bound ALWAYS and the routing lane, never the
        // binding, decides whether it is sampled. Same discipline, and the same
        // reason, as VolumetricFogPass's density-volume placeholder.
        //
        // Zero density also means a coat that somehow DID sample it would read
        // "no hair here" -- fully lit, the loud failure -- rather than a black
        // coat, which is indistinguishable from a correct silhouette.
        Texture3DSpecification placeholder;
        placeholder.Width = 1;
        placeholder.Height = 1;
        placeholder.Depth = 1;
        placeholder.Format = Texture3DFormat::RGBA32F;
        placeholder.Repeat = false;
        m_CoatPlaceholder = Texture3D::Create(placeholder);
        if (m_CoatPlaceholder)
        {
            const std::array<f32, 4> zero{ 0.0f, 0.0f, 0.0f, 0.0f };
            // A failed upload is logged by SetData.
            (void)m_CoatPlaceholder->SetData(zero.data(), static_cast<u32>(zero.size() * sizeof(f32)));
        }
        // The body's (#1533): no occupancy, and the sky open upward -- the
        // encoded (0, 1, 0), which reads as all of every lobe open. A zero
        // texel would read as a sky shut on every side.
        Texture3DSpecification bodyPlaceholder = placeholder;
        bodyPlaceholder.Format = Texture3DFormat::RGBA8;
        m_CoatBodyPlaceholder = Texture3D::Create(bodyPlaceholder);
        if (m_CoatBodyPlaceholder)
        {
            const std::array<u8, 4> open{ 128u, 255u, 128u, 0u };
            (void)m_CoatBodyPlaceholder->SetData(open.data(), static_cast<u32>(open.size()));
        }

        // One zeroed record at SSBO_GROOM_DEFORMATION for every draw that reads
        // no frame buffer (#1427). Same discipline as the coat placeholder: the
        // vertex stage declares the block unconditionally, the ROUTING lane
        // (GroomStrandParams' deformation mode) decides whether it is read, and
        // something valid is bound always — the number is shared with the
        // terrain VT, so leaving it alone would inherit whatever was there.
        m_DeformPlaceholder = StorageBuffer::Create(static_cast<u32>(sizeof(glm::uvec4)),
                                                    ShaderBindingLayout::SSBO_GROOM_DEFORMATION,
                                                    StorageBufferUsage::DynamicDraw);
        if (m_DeformPlaceholder)
        {
            const glm::uvec4 zero{ 0u };
            m_DeformPlaceholder->SetData(&zero, static_cast<u32>(sizeof(zero)));
        }
    }

    GroomCompositionDecision GroomRenderPass::DecideComposition(GroomCompositionMode requested) const noexcept
    {
        GroomCompositionInputs inputs;
        inputs.Requested = requested;
        // The RESOLVED target's sample count, not a setting's: DeferredSettings
        // clamps its request to the device at G-Buffer creation, and the scene
        // framebuffer this pass draws into is a different target again. Reading
        // the framebuffer is the only way to be describing the thing the draw
        // will actually land in.
        inputs.TargetSampleCount =
            m_SceneFramebuffer ? std::max(1u, m_SceneFramebuffer->GetSpecification().Samples) : 1u;
        // No branch on the backend here, and that is the honest state of
        // things: nothing in this engine sets a sample mask, so the answer is
        // the same on OpenGL and on Vulkan. The input exists so implementing it
        // later is one line in this function rather than a new branch in the
        // seam. See GroomCompositionFallbackReason::AlphaToCoverageUnimplemented.
        inputs.AlphaToCoverageSupported = false;
        inputs.TemporalResolveActive = m_FrameState.TemporalResolveActive;
        inputs.OITTargetsAvailable = m_FrameState.OITTargetsAvailable;
        // Strands are drawn into the scene colour target with depth, and the
        // transparent modifiers run after this pass, so this groom must leave
        // depth behind for them to compose against.
        inputs.RequiresDepthComposition = true;
        return SelectGroomComposition(inputs);
    }

    bool GroomRenderPass::UsesSoftIntersections() const noexcept
    {
        return std::ranges::any_of(m_Requests, NeedsSoftIntersectionInputs);
    }

    void GroomRenderPass::Setup(RGBuilder& builder, FrameBlackboard& board)
    {
        // Cancellation/retirement is real work even after the last groom left
        // the scene. Otherwise graph culling would strand the resident set.
        SetSideEffects(m_StreamingDetails.empty() ? SideEffect::None : SideEffect::NeverCull);
        RenderGraphNode::Setup(builder, board);
        m_IntersectionDepth = {};
        m_IntersectionEntity = {};
        m_IntersectionWaterDepth = {};

        if (m_Requests.empty())
        {
            return;
        }

        // The cluster light lists (#1618): a strand on Forward+ walks its
        // cluster's lights, which ScenePass culls and publishes outside the graph.
        builder.ConsumePublication(RGOutOfBandBoundaries::ForwardPlusLightClusters);

        const bool softIntersections = UsesSoftIntersections();
        if (softIntersections && board.Scene.GroomSceneDepthSnapshot.IsValid())
        {
            m_IntersectionDepth = board.Scene.GroomSceneDepthSnapshot;
            [[maybe_unused]] const auto depthRead = builder.Read(m_IntersectionDepth, RGReadUsage::ShaderSample);
        }
        if (softIntersections && board.Scene.GroomWaterSurfaceDepth.IsValid())
        {
            m_IntersectionWaterDepth = board.Scene.GroomWaterSurfaceDepth;
            [[maybe_unused]] const auto waterRead = builder.Read(m_IntersectionWaterDepth, RGReadUsage::ShaderSample);
        }
        if (softIntersections && board.Scene.GroomSceneEntitySnapshot.IsValid())
        {
            m_IntersectionEntity = board.Scene.GroomSceneEntitySnapshot;
            [[maybe_unused]] const auto entityRead = builder.Read(m_IntersectionEntity, RGReadUsage::ShaderSample);
        }

        if (board.Scene.SceneColor.IsValid())
        {
            // Inter-pass read-modify-write on SceneColor, the same shape
            // FoliageRenderPass uses: read the prior version, advertise a
            // renamed output, and order behind whoever wrote it last.
            SetPrimaryInputFramebufferHandle(board.Scene.SceneColor);
            [[maybe_unused]] const auto sceneColorRead =
                builder.Read(board.Scene.SceneColor, RGReadUsage::RenderTargetRead);
            constexpr std::string_view groomVersionTag = "GroomPass";
            const auto sceneColorNew =
                builder.WriteNewVersion(board.Scene.SceneColor, RGWriteUsage::RenderTarget, groomVersionTag);
            builder.DependsOnPreviousWriter(ResourceNames::SceneColor);
            // Draw declarations (#1669): GroomStrand into the scene target,
            // under the five-attachment draw list Execute sets for its draws.
            if (const auto targets = builder.DrawTargetsOf(sceneColorNew); targets.has_value())
                builder.DeclareDraw(targets->WithDrawBuffers({ 0u, 1u, 2u, 3u, 4u }), m_Shader);
        }
    }

    u64 GroomRenderPass::CacheKey(const GroomStrandRequest& request) noexcept
    {
        return CacheKey(request, true);
    }

    const std::vector<glm::vec3>& GroomRenderPass::AcquireClumpGrowth(const GroomStrandRequest& request)
    {
        // The asset, the coat that shapes it and the guides-only switch are all
        // a clump table depends on (ComputeGroomClumpGrowth).
        u64 key = static_cast<u64>(request.Handle);
        key ^= request.Build.CoatDigest + 0x9E3779B97F4A7C15ull + (key << 6) + (key >> 2);
        key ^= (request.Build.GuidesOnly ? 0xD1B54A32D192ED03ull : 0ull) + (key << 6) + (key >> 2);
        if (const auto it = m_ClumpGrowth.find(key); it != m_ClumpGrowth.end())
        {
            return it->second;
        }
        // Only wet coats ask, and a scene holds a handful: forgetting them all
        // past a few dozen keeps a long editing session from accumulating one
        // per coat setting ever tried.
        if (m_ClumpGrowth.size() >= 32u)
        {
            m_ClumpGrowth.clear();
        }
        OLO_PERF_SCOPE_AUTO("Groom::ClumpGrowth");
        const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
        std::vector<glm::vec3>& growth = m_ClumpGrowth[key];
        ComputeGroomClumpGrowth(request.Groom->GetCurveView(), request.Build, &coat, growth);
        return growth;
    }

    u64 GroomRenderPass::CacheKey(const GroomStrandRequest& request, bool gpuDeformation) noexcept
    {
        // Handle AND settings. Two entities may reference one groom asset at
        // different budgets — the same asset at two LODs is the obvious
        // authoring case — and keying on the handle alone made each of their
        // draws evict the other, rebuilding the CPU mesh and both GPU buffers
        // twice per frame for as long as both were visible.
        //
        // FIELD BY FIELD, never over the object representation.
        // GroomStrandBuildSettings is 9 bytes of members in 12, and the default
        // member initializers do not touch the three padding bytes — Scene
        // default-constructs the request and assigns only the named fields, so
        // two logically identical settings can carry different padding and hash
        // differently. That misses the cache, rebuilds the geometry and leaves a
        // duplicate set of GPU buffers behind: precisely the failure this key
        // was widened to prevent.
        //
        // The cost is that a field added to the struct must be added here too.
        // GroomStrandMeshTest.TheCacheKeySeparatesSettingsThatProduceDifferentMeshes
        // is what catches forgetting.
        const auto mix = [](u64 key, u64 value)
        {
            key ^= value;
            key *= 1099511628211ull; // FNV-1a prime, as elsewhere in the groom code
            return key;
        };
        u64 key = static_cast<u64>(request.Handle);
        key = mix(key, static_cast<u64>(request.Build.MaxStrands));
        key = mix(key, static_cast<u64>(request.Build.MaxSegments));
        key = mix(key, request.Build.GuidesOnly ? 1ull : 0ull);
        // The per-role width compensation is BUILT INTO the stream (#1428), so
        // a different cap is different geometry.
        key = mix(key, static_cast<u64>(std::bit_cast<u32>(request.Build.MaxWidthCompensation)));
        // The coat authoring (#1251), as one digest. It is a FIELD of the build
        // settings for exactly this reason: the geometry a coat produces depends
        // on every slider on GroomCoatComponent and on the CONTENT of both root-UV
        // maps, and none of that could live in a key that only saw the budget.
        // GroomCoatDigest folds the maps in by content hash, so repainting one in
        // place rebuilds the coat instead of serving the strands the old pixels
        // made.
        key = mix(key, request.Build.CoatDigest);
        // The REPRESENTATION (#1252). A card level and the base groom are two
        // different curve sets, and at the same budget they would otherwise
        // hash to the same key -- so a coat that handed over to cards would be
        // served the strand geometry it had a moment ago, and the hand-over
        // would do nothing at all until something else happened to evict it.
        // The value is the tier rather than a pointer, so two entities on the
        // same tier of the same asset still share one buffer.
        key = mix(key, static_cast<u64>(std::to_underlying(request.Lod.Representation)));
        key = mix(key, request.StreamingKey);
        // A DEFORMED groom's vertices depend on a body's pose, so its geometry
        // is per ENTITY: two characters sharing one groom asset at one budget
        // must not share one buffer. Mixing the entity id in only on the
        // deformed arm keeps the unbound key, and therefore every unbound
        // groom's sharing, exactly as it was.
        if (IsDeformed(request))
        {
            key = mix(key, static_cast<u64>(static_cast<u32>(request.EntityID)));
            key = mix(key, 0x1249ull);
            // The PATH and the BINDING (#1427). The two paths write the same
            // sixteen floats with different meanings (GroomStrandMesh.h), so an
            // entry built by one must never be served to the other when the
            // lever flips. And the GPU path's stream is in the binding's bind
            // frames, so re-binding the coat is new geometry — the CPU path
            // re-derived it every frame and never needed to say so.
            key = mix(key, gpuDeformation ? 0x1427ull : 0x1249cull);
            key = mix(key, request.Binding ? static_cast<u64>(request.Binding->GetHandle()) : 0ull);
        }
        return key;
    }

    bool GroomRenderPass::IsDeformed(const GroomStrandRequest& request) noexcept
    {
        // The transform array must span the whole groom, not merely be
        // non-empty: the build indexes it by curve, and a short array would read
        // past its end on the first strand past the boundary.
        return request.Groom && request.Binding && request.DrawnRoots().size() == request.Groom->GetCurveCount();
    }

    u64 GroomRenderPass::RestStreamKey(const GroomStrandRequest& request) noexcept
    {
        // CacheKey's asset, budget, coat digest and representation, and the
        // binding — but NOT the entity: nothing in a rest stream depends on
        // which animal wears it. A field added to CacheKey and forgotten here
        // cannot hand one groom another's stream silently: the stream also
        // holds its exact settings and binding, and AcquireRestStream compares
        // both before sharing it.
        const auto mix = [](u64 key, u64 value)
        {
            key ^= value;
            key *= 1099511628211ull;
            return key;
        };
        u64 key = static_cast<u64>(request.Handle);
        key = mix(key, static_cast<u64>(request.Build.MaxStrands));
        key = mix(key, static_cast<u64>(request.Build.MaxSegments));
        key = mix(key, request.Build.GuidesOnly ? 1ull : 0ull);
        key = mix(key, static_cast<u64>(std::bit_cast<u32>(request.Build.MaxWidthCompensation)));
        key = mix(key, request.Build.CoatDigest);
        key = mix(key, static_cast<u64>(std::to_underlying(request.Lod.Representation)));
        key = mix(key, request.StreamingKey);
        key = mix(key, request.Binding ? static_cast<u64>(request.Binding->GetHandle()) : 0ull);
        key = mix(key, 0x1427ull);
        return key;
    }

    Ref<GroomRenderPass::GroomRestStream> GroomRenderPass::AcquireRestStream(const GroomStrandRequest& request)
    {
        const GroomBindingAsset& binding = *request.Binding;
        const GroomBuildSource source = request.BuildSource();
        // A binding that does not span the base groom cannot place a rest
        // stream. The CPU path refuses the same binding and draws the coat at
        // its bind pose, which is the diagnosable answer, so the caller falls
        // back to it rather than this path inventing a second refusal.
        if (binding.GetRootCount() != source.BaseCurveCount)
        {
            return nullptr;
        }

        const u64 key = RestStreamKey(request);
        if (const auto it = m_RestStreams.find(key); it != m_RestStreams.end())
        {
            // The key has the handles; these have the identities and the exact
            // settings, so a hash collision or a binding reloaded under the same
            // handle builds a new stream rather than serving the wrong one.
            const Ref<GroomRestStream>& found = it->second;
            if (found && found->Binding == request.Binding && found->Settings == request.Build)
            {
                // Every coat that acquires a tier draws it: a herd mate taking
                // the stream another coat just integrated records it too.
                RememberAcquiredTier(request, key);
                return found;
            }
            // Forgotten by the map, not freed: an entity may still hold it this
            // frame. Its bytes leave the total now, because the map is what
            // counts them.
            if (found)
            {
                m_CacheBytes -= std::min(m_CacheBytes, found->Bytes);
            }
            m_RestStreams.erase(it);
        }
        if (m_RefusedRestStreams.contains(key))
        {
            return nullptr;
        }

        // THE REST STREAM, built once per groom, budget, coat and binding.
        // Everything in it is a function of those and of nothing that moves, so
        // from here on a bound coat costs what an unbound one costs, plus its
        // frame buffer — and a herd sharing one cooked coat pays for it once.
        const auto buildStart = std::chrono::steady_clock::now();
        const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
        std::vector<u32> builtIndices;
        std::vector<u32> builtFirstIndex;
        std::vector<GroomCasterStrand> builtCasters;
        GroomRestStreamMeasures measures;
        auto stream = Ref<GroomRestStream>::Create();
        // IMMUTABLE buffers, like an unbound groom's: nothing ever refills the
        // stream. What moves every frame is each entity's frame buffer. On GL
        // a mutable buffer this size also kept a resident system-memory copy
        // in the process (1.5 GB of working set on the Bernese, #1608). Opened
        // before the build, which uploads the vertices as it goes. The upload's
        // own time and resident bytes are what streaming records: the walk's
        // time is the build's, and the upload's staging buffers, retiring when
        // it ends, are not the stream's bytes.
        std::optional<RendererMemoryOwnerScope> streamingOwner;
        u64 uploadMicroseconds = 0;
        const auto residentWithoutStaging = []
        {
            const auto& tracker = RendererMemoryTracker::GetInstance();
            const u64 resident = tracker.GetGpuResidentBytes();
            return resident - std::min(resident, tracker.GetOwnerGpuRetiringBytes(ImmutableVertexBufferUpload::kStagingOwner));
        };
        const u64 physicalBefore = request.StreamingEnabled ? residentWithoutStaging() : 0;
        if (request.StreamingEnabled)
        {
            streamingOwner.emplace(request.StreamingFloor ? "Groom streaming floor" : "Groom streaming detail",
                                   MemoryLifetime::Persistent);
        }
        // NO POSE SEGMENTS HERE (#1533). Only a POSED coat bake reads them, and
        // AcquireDrawnPose builds them on its first call, straight from the walk.
        // Built with every stream whose coat asked for a self-shadow, they were
        // 44 bytes a segment -- over 80 MiB on the showcase dog -- held for a
        // coat baked at rest, which never reads them.
        //
        // PREPARED ON A WORKER when it can be (#1839): a residency detail, or a
        // coat's next tier that ResolveRestPreparation sent to a task worker
        // while the coat kept drawing its last one. The worker's staging is
        // released only once the payload is dropped, which the guard's place
        // above `prepared` orders (locals die in reverse).
        struct WorkerStagingRelease
        {
            FRepresentationLoadQueue& Loads;
            u64 Ticket = 0;
            explicit WorkerStagingRelease(FRepresentationLoadQueue& loads)
                : Loads(loads) {}
            WorkerStagingRelease(const WorkerStagingRelease&) = delete;
            WorkerStagingRelease& operator=(const WorkerStagingRelease&) = delete;
            ~WorkerStagingRelease()
            {
                Loads.ReleaseStaging(Ticket);
            }
        } workerStaging(m_StreamingLoads);
        Ref<FPreparedGroomGeometry> prepared = PreparedStreamingGeometry(request);
        Ref<VertexBuffer> uploadedVertices;
        u32 uploadFrames = 0;
        bool preparedOnWorker = false;
        if (!prepared)
        {
            TakenRestPreparation taken = TakeRestPreparation(request, key);
            prepared = std::move(taken.Prepared);
            uploadedVertices = std::move(taken.Vertices);
            workerStaging.Ticket = taken.StagingTicket;
            uploadFrames = taken.UploadFrames;
            preparedOnWorker = static_cast<bool>(prepared);
        }
        GroomStrandMeshStats stats;
        if (prepared && prepared->Binding == request.Binding && prepared->Groom == request.Groom)
        {
            stats = prepared->Stats;
            const auto roots = FPreparedGroomGeometry::View(prepared->RootCurves);
            stream->RootCurves.assign(roots.begin(), roots.end());
        }
        else
        {
            prepared = nullptr;
            // STREAMED (#1608): the ribbon goes to the GPU a chunk at a time and
            // is never whole on the CPU. Built whole, a two-million-strand coat's
            // 2 GB of vertices sat beside its indices and caster order until the
            // upload finished: 2.6 GB of transient working set on the Samoyed,
            // in the editor as in the tests.
            class UploadSink final : public GroomStrandVertexSink
            {
              public:
                bool Begin(u32 vertexCount) override
                {
                    if (vertexCount == 0u)
                    {
                        return true; // nothing to upload; the empty stream is refused below
                    }
                    const u64 bytes = static_cast<u64>(vertexCount) * sizeof(GroomStrandVertex);
                    if (bytes > std::numeric_limits<u32>::max())
                    {
                        OLO_CORE_ERROR("GroomRenderPass: a {}-byte rest stream exceeds a vertex buffer's 4 GB", bytes);
                        return false;
                    }
                    Upload.emplace(static_cast<u32>(bytes), kRestStreamChunkVertices * static_cast<u32>(sizeof(GroomStrandVertex)));
                    return true;
                }
                bool Write(std::span<const GroomStrandVertex> chunk) override
                {
                    return Upload && Upload->Append(chunk.data(), static_cast<u32>(chunk.size_bytes()));
                }
                std::optional<ImmutableVertexBufferUpload> Upload;
            } sink;
            stats = BuildGroomStrandRestMeshStreamed(source, request.Build, binding, sink, kRestStreamChunkVertices,
                                                     builtIndices, stream->RootCurves, measures, &coat, &builtFirstIndex,
                                                     &builtCasters);
            if (sink.Upload)
            {
                stream->Vertices = sink.Upload->Finish();
                uploadMicroseconds += sink.Upload->GetUploadMicroseconds();
            }
            if (measures.SinkFailed || (stats.VertexCount != 0u && !stream->Vertices))
            {
                // Said once, not dropped: the caller draws this coat on the CPU
                // path, and the refusal is remembered so the walk and the
                // upload are not repeated on every acquire.
                OLO_CORE_ERROR("GroomRenderPass: the rest stream of groom {} could not be uploaded ({} vertices); the "
                               "coat is deformed on the CPU instead",
                               static_cast<u64>(request.Handle), stats.VertexCount);
                m_RefusedRestStreams.insert(key);
                return nullptr;
            }
        }
        const std::span<const GroomStrandVertex> vertices = prepared ? FPreparedGroomGeometry::View(prepared->Vertices)
                                                                     : std::span<const GroomStrandVertex>{};
        const std::span<const u32> indices = prepared ? FPreparedGroomGeometry::View(prepared->Indices)
                                                      : std::span<const u32>(builtIndices);
        const std::span<const u32> strandFirstIndex = prepared ? FPreparedGroomGeometry::View(prepared->StrandFirstIndex)
                                                               : std::span<const u32>(builtFirstIndex);
        const std::span<const GroomCasterStrand> casterStrands = prepared ? FPreparedGroomGeometry::View(prepared->CasterStrands)
                                                                          : std::span<const GroomCasterStrand>(builtCasters);
        const u64 buildAndUpload = static_cast<u64>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - buildStart)
                .count());
        m_Stats.DeformedBuildMicroseconds += buildAndUpload - std::min(buildAndUpload, uploadMicroseconds);
        if ((prepared ? vertices.empty() : !stream->Vertices) || indices.empty())
        {
            return nullptr;
        }

        stream->Settings = request.Build;
        stream->StreamingKey = request.StreamingKey;
        stream->Stats = stats;
        stream->Bytes = stats.VertexBytes + stats.IndexBytes;
        stream->Binding = request.Binding;
        // The stream's points are ROOT-RELATIVE (each root's bind frame), so the
        // largest of their lengths is the farthest any drawn point sits from its
        // own root. Measured once, from the vertices where the CPU still holds
        // them and by the walk where it streamed them, for the posed bounds a
        // caster is culled by (#1323).
        if (prepared && prepared->HasRestMeasures)
        {
            stream->MaxReach = prepared->MaxReach;
            stream->MaxRadius = prepared->MaxRadius;
        }
        else if (prepared)
        {
            f32 reachSq = 0.0f;
            f32 widest = 0.0f;
            for (const GroomStrandVertex& vertex : vertices)
            {
                AccumulateGroomRestReach(reachSq, widest, vertex.Position, vertex.Radius);
            }
            stream->MaxReach = std::sqrt(reachSq);
            stream->MaxRadius = widest;
        }
        else
        {
            stream->MaxReach = std::sqrt(measures.MaxReachSquared);
            stream->MaxRadius = measures.MaxRadius;
        }
        const auto gpuStart = std::chrono::steady_clock::now();
        if (uploadedVertices)
        {
            stream->Vertices = std::move(uploadedVertices); // sent over earlier frames (AdvanceRestUploads)
        }
        else if (prepared)
        {
            stream->Vertices = VertexBuffer::CreateImmutable(vertices.data(), static_cast<u32>(stats.VertexBytes));
        }
        stream->Vertices->SetLayout(StrandVertexLayout());
        stream->Indices = IndexBuffer::CreateImmutable(indices.data(), static_cast<u32>(indices.size()));
        stream->Array = VertexArray::Create();
        stream->Array->AddVertexBuffer(stream->Vertices);
        stream->Array->SetIndexBuffer(stream->Indices);
        // The worker's caster, re-posed per strand when this request's guide
        // influence table is not the one the worker had: an eager scene
        // resolves a simulated coat's table after the preparation was queued.
        GroomPreparedCaster preparedCaster;
        bool usePreparedCaster = false;
        if (prepared && prepared->Caster.IsUsable())
        {
            // Moved out only of a worker payload this call owns; a residency
            // detail's payload is retained and may build its stream again.
            preparedCaster = preparedOnWorker ? std::move(prepared->Caster) : GroomPreparedCaster(prepared->Caster);
            usePreparedCaster = prepared->Influence == request.Influence ||
                                RepositionGroomCaster(preparedCaster, casterStrands, stream->RootCurves, binding,
                                                      request.Influence.Raw());
        }
        if (usePreparedCaster)
        {
            stream->Caster = CreateCasterStream(stream->Vertices, std::move(preparedCaster));
        }
        else
        {
            stream->Caster = BuildCasterStream(stream->Vertices, vertices, indices, strandFirstIndex, casterStrands,
                                               stream->RootCurves, &binding, true, request.Influence.Raw(),
                                               prepared ? nullptr : &measures);
        }
        // The posed bake's centrelines, walked by the worker too (#1839).
        if (preparedOnWorker && prepared->HasPoseSegments)
        {
            stream->PoseSegments = std::move(prepared->PoseSegments);
            stream->PoseSegmentsBuilt = true;
            ++m_Stats.PoseSegmentBuilds;
        }
        stream->Bytes += stream->Caster.Bytes;
        uploadMicroseconds += MicrosecondsSince(gpuStart);
        // GPU factories and caster construction have consumed the borrowed
        // views. CompleteStreamingUpload must drop the sole remaining owner
        // before releasing staging; this temporary must no longer retain it.
        // What the log line and the stats say of it is taken first.
        const bool wasPrepared = static_cast<bool>(prepared);
        // A residency payload's worker time may be frames old and is not this
        // build's: only a worker preparation adds it.
        const u64 workerMicroseconds = preparedOnWorker ? prepared->PrepareMicroseconds : 0u;
        prepared = nullptr;

        m_CacheBytes += stream->Bytes;
        ++m_Stats.CacheBuilds;

        // WHERE IT WAS BUILT, in the line (#1839): a stream built inline cost
        // its whole walk in this frame; a prepared one cost only its buffers.
        const u64 mainThreadMicroseconds = MicrosecondsSince(buildStart);
        if (preparedOnWorker)
        {
            ++m_RestPreparationStats.Published;
            m_RestPreparationStats.LastPrepareMicroseconds = workerMicroseconds;
            m_RestPreparationStats.LastUploadFrames = uploadFrames;
            m_RestPreparationStats.LastIntegrateMicroseconds = mainThreadMicroseconds;
        }
        else if (!wasPrepared)
        {
            ++m_RestPreparationStats.BuiltInline;
        }
        // Built for this frame's draw: the tier the coat now draws. Its next
        // crossing may skip asking for it again (straight on to another tier
        // that has to wait), and must then keep this one, not the one before.
        RememberAcquiredTier(request, key);
        OLO_CORE_TRACE("GroomRenderPass: built REST strand geometry for bound groom {} — {} of {} strands (stride {}), "
                       "{} segments, {:.2f} MiB, deformed on the GPU and shared by every entity wearing it; mean "
                       "radius {:.1f} um; {} in {:.1f} ms, {:.1f} ms of it on the main thread{}",
                       static_cast<u64>(request.Handle), stats.StrandsSelected, stats.StrandsAvailable, stats.Stride,
                       stats.SegmentCount, static_cast<f64>(stream->Bytes) / (1024.0 * 1024.0),
                       static_cast<f64>(stream->Caster.MeanRadius) * 1.0e6,
                       preparedOnWorker ? "prepared on a worker"
                       : wasPrepared    ? "prepared for residency streaming"
                                        : "walked inline (a first build)",
                       static_cast<f64>(workerMicroseconds + mainThreadMicroseconds) /
                           1000.0,
                       static_cast<f64>(mainThreadMicroseconds) / 1000.0,
                       preparedOnWorker ? fmt::format(" after its vertices were uploaded over {} frame(s)", uploadFrames)
                                        : std::string{});

        m_RestStreams[key] = stream;
        const u64 physicalAfter = request.StreamingEnabled ? residentWithoutStaging() : 0;
        CompleteStreamingUpload(request.StreamingKey, stream->Bytes, uploadMicroseconds,
                                physicalAfter - std::min(physicalAfter, physicalBefore), static_cast<u32>(stream->RootCurves.size()));
        return stream;
    }

    void GroomRenderPass::PruneRestStreams()
    {
        for (auto it = m_RestStreams.begin(); it != m_RestStreams.end();)
        {
            // Only the map's own reference left: no cached entity draws it.
            if (!it->second || (it->second->GetRefCount() <= 1u &&
                                (it->second->StreamingKey == 0 || !m_StreamingDetails.contains(it->second->StreamingKey))))
            {
                if (it->second)
                {
                    m_CacheBytes -= std::min(m_CacheBytes, it->second->Bytes);
                }
                it = m_RestStreams.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    GroomRenderPass::CacheEntry* GroomRenderPass::AcquireGpuDeformedGeometry(const GroomStrandRequest& request,
                                                                             u64 key)
    {
        // A REST STREAM WITHOUT ITS FRAME BUFFER IS NOT DRAWABLE. Its points
        // are bind-local, so drawing it at mode 0 ("the stream is final") would
        // put a garbled coat on screen with nothing said. When the buffer could
        // not be created the entry is dropped, the refusal is said once, and the
        // caller takes the CPU path, which draws the same coat the slow way.
        const auto uploadOrRefuse = [&](std::unordered_map<u64, CacheEntry>::iterator it) -> CacheEntry*
        {
            UploadDeformation(request, it->second);
            if (it->second.DeformGpu)
            {
                it->second.DeformUploadedTick = m_CacheTick;
                return &it->second;
            }
            if (!m_ReportedDeformBufferFailure)
            {
                m_ReportedDeformBufferFailure = true;
                OLO_CORE_ERROR_TAG("Groom",
                                   "GroomRenderPass: could not create the deformation buffer for bound groom {}; it "
                                   "is drawn through the CPU-deformed path instead (further refusals not logged)",
                                   static_cast<u64>(request.Handle));
            }
            ++m_Stats.GpuDeformationRefused;
            ReleaseCoatVolume(it->second, m_CacheBytes);
            m_CacheBytes -= std::min(m_CacheBytes, it->second.Bytes);
            m_Cache.erase(it);
            return nullptr;
        };

        // The shared stream first, every frame: it is what says whether the
        // entity's cached entry still describes the right geometry.
        const Ref<GroomRestStream> stream = AcquireRestStream(request);
        if (!stream)
        {
            return nullptr;
        }

        if (const auto existing = m_Cache.find(key); existing != m_Cache.end())
        {
            CacheEntry& entry = existing->second;
            // The same shared stream as last frame: only the frame buffer moves.
            // A different one (a rebuilt stream, a hash collision) drops the
            // entry — its frame buffer is laid out for the old root count.
            if (entry.GpuDeformed && entry.Rest == stream)
            {
                entry.LastUsedFrame = m_CacheTick;
                // ONCE PER FRAME (#1323). A casting coat is acquired by the
                // shadow pass and then by the strand pass; the pose did not move
                // in between, so the second acquire draws the bytes the first
                // uploaded instead of packing and uploading them again.
                if (entry.DeformUploadedTick == m_CacheTick && entry.DeformGpu)
                {
                    return &entry;
                }
                return uploadOrRefuse(existing);
            }
            ReleaseCoatVolume(entry, m_CacheBytes);
            m_CacheBytes -= std::min(m_CacheBytes, entry.Bytes);
            m_Cache.erase(existing);
        }

        // The per-ENTITY half: the stream's buffers by reference, the frame
        // buffer and the coat-volume state its own. `Bytes` is the frame
        // buffer's alone (UploadDeformation adds it); the stream's are counted
        // once, by the map.
        CacheEntry entry;
        entry.StreamingKey = request.StreamingKey;
        entry.StreamingEntityKey = request.StreamingEntityKey;
        entry.StreamingFloor = request.StreamingFloor;
        entry.Settings = request.Build;
        entry.Stats = stream->Stats;
        entry.Array = stream->Array;
        entry.Vertices = stream->Vertices;
        entry.Indices = stream->Indices;
        entry.Rest = stream;
        entry.Bytes = 0;
        entry.LastUsedFrame = m_CacheTick;
        entry.GpuDeformed = true;

        const auto [it, inserted] = m_Cache.emplace(key, std::move(entry));
        if (!inserted)
        {
            return nullptr;
        }
        return uploadOrRefuse(it);
    }

    bool GroomRenderPass::EnsureRootFrameKernel()
    {
        if (m_RootFrameShaderFailed)
        {
            return false;
        }
        if (!m_RootFrameShader)
        {
            m_RootFrameShader = ComputeShader::Create("assets/shaders/compute/GroomRootFrames.comp");
            m_RootFrameParams = UniformBuffer::Create(UBOStructures::GroomRootFrameParamsUBO::GetSize(),
                                                      ShaderBindingLayout::UBO_USER_0, "GroomRootFrameParams");
            if (!m_RootFrameShader || !m_RootFrameShader->IsValid() || !m_RootFrameParams)
            {
                // Said once; the drawn roots are then evaluated on the CPU, the
                // path every coat took before, so the coat still follows its body.
                m_RootFrameShaderFailed = true;
                m_RootFrameShader = nullptr;
                m_RootFrameParams = nullptr;
                OLO_CORE_ERROR_TAG("Groom", "GroomRenderPass: GroomRootFrames.comp is unavailable; bound coats' roots "
                                            "are evaluated on the CPU instead");
                return false;
            }
        }
        return true;
    }

    void GroomRenderPass::UploadDeformation(const GroomStrandRequest& request, CacheEntry& entry)
    {
        OLO_PROFILE_FUNCTION();
        OLO_PERF_SCOPE_AUTO("Groom::UploadDeformation");
        const auto packStart = std::chrono::steady_clock::now();
        // GroomPass/RootFrames/{Upload,Dispatch} (#1589). On OpenGL the stage
        // read 36-75 ms of "GPU" where Vulkan read ~5: the GPU sat between two
        // timestamps while the driver stalled inside an upload. Split, the
        // stage says which owns the time. The pack before them is CPU work the
        // GPU timeline does not see, so it has no bracket; and a coat the
        // shadow pass acquired first this frame uploads under ShadowPass.
        auto& gpuSubTimers = GPUPassTimerPool::GetInstance();
        const bool bracket = m_BracketDeformUpload;

        const u32 baseCurveCount = request.Groom->GetCurveCount();
        const GroomStrandSimulation simulation = request.Simulation();
        const bool simulated = simulation.IsUsable(baseCurveCount);
        // THE STAND-INS EXPANDED ON THE GPU (#1589) when the kernel runs: only
        // the simulated guides' points are sent, into a source region sized for
        // them, and GroomExpandGuides.comp writes every slot's displacement.
        // Otherwise PackFrame expands them on the CPU and they are sent dense.
        const bool standIns = simulated && simulation.ExpandsStandIns();
        const bool expandOnGpu = standIns && ExpandsGuidesOnGpu(request);
        const u32 displacementsThisFrame =
            !simulated ? 0u
            : standIns ? simulation.StandIns->GetPointCount()
                       : static_cast<u32>(simulation.Displacements.Displacements.size());
        const u32 sourceThisFrame =
            expandOnGpu ? static_cast<u32>(simulation.Displacements.Displacements.size()) : 0u;
        const std::vector<u32>& rootCurves = entry.Rest->RootCurves;
        const u32 rootCount = static_cast<u32>(rootCurves.size());

        // THE DRAWN ROOTS ON THE GPU (#1533 E1) when the producer left them there
        // and the kernel runs: the buffer then carries the surface and the
        // palette, and GroomRootFrames.comp writes the root region. Otherwise the
        // roots are packed from CPU transforms -- evaluated here from the
        // producer's inputs if it skipped them -- as every coat was before.
        const GroomDeformationInputs& rootInputs = request.GpuRootInputs;
        const bool rootsOnGpu = request.GpuRootFrames && rootInputs.Skinning.IsSkinned() &&
                                rootInputs.Surface.IsUsable() && EnsureRootFrameKernel();
        const u32 vertexCount = rootsOnGpu ? rootInputs.Surface.VertexCount : 0u;
        const u32 boneCount = rootsOnGpu ? static_cast<u32>(rootInputs.Skinning.Palette.size()) : 0u;

        // The buffer is sized for the table it was laid out against. A coat
        // that starts being simulated, switches table, or somehow outgrows the
        // capacity (every point of every guide) gets a new layout — and a new
        // GPU buffer, because a Vulkan buffer the previous frame may still be
        // reading is not resized in place. So does a coat whose roots move
        // between the CPU and the GPU, or whose bound surface changed.
        const GroomDeformBufferLayout& current = entry.DeformCpu.GetLayout();
        const bool tableChanged = simulated && request.Influence != entry.DeformWeightsFrom;
        const bool surfaceChanged =
            current.RootsOnGpu() != rootsOnGpu ||
            (rootsOnGpu && (current.VertexCount != vertexCount || current.BoneCount != boneCount ||
                            entry.RootSkinKey != request.GpuRootSurfaceKey));
        // A coat the GPU now expands for and whose layout has no source region,
        // or too small a one (a budget step up), is laid out again; one that no
        // longer needs it keeps it rather than relayout at every LOD step.
        const bool sourceOutgrown =
            expandOnGpu && (!current.ExpandsGuides() || sourceThisFrame > current.SourceCapacity);
        const bool relayout = !entry.DeformGpu || current.RootCount != rootCount || tableChanged ||
                              displacementsThisFrame > current.DisplacementCapacity || surfaceChanged || sourceOutgrown;
        if (relayout)
        {
            const GroomGuideInfluenceTable* table = simulated ? simulation.Influence : nullptr;
            const u32 capacity = std::max(GroomDeformDisplacementCapacity(*request.Groom, table), displacementsThisFrame);
            // The source keeps the largest budget this entry has met -- also
            // through a relayout on a frame the GPU does not expand (a lever
            // flip, an unsimulated frame) -- so no relayout shrinks it under
            // the next step, and the next expanded frame does not lay out again.
            const u32 sourceCapacity = std::max(expandOnGpu ? sourceThisFrame : 0u, current.SourceCapacity);
            const GroomDeformBufferLayout layout =
                GroomDeformBufferLayout::Make(rootCount, table != nullptr ? table->GetGuideCount() : 0u, capacity,
                                              vertexCount, boneCount)
                    .WithGuideExpansion(sourceCapacity);
            entry.DeformCpu.Reset(layout, rootCurves, table);
            entry.DeformClumpWritten = false;
            entry.DeformWeightsFrom = simulated ? request.Influence : Ref<GroomGuideInfluenceTable>{};
            if (rootsOnGpu)
            {
                entry.RootsReached = entry.DeformCpu.WriteSurfaceSkin(rootCurves, *request.Binding, rootInputs.Surface,
                                                                      rootInputs.Skinning, baseCurveCount);
                entry.RootBoneBounds = BuildGroomRootBoneBounds(rootCurves, *request.Binding, rootInputs.Surface,
                                                                rootInputs.Skinning, boneCount, baseCurveCount);
                entry.CasterPoseSurface = BuildGroomCasterPoseSurface(entry.Rest->Caster.Pose, rootInputs.Surface);
                entry.RootSkinKey = request.GpuRootSurfaceKey;
                entry.RootMorphKey = request.GpuRootMorphKey;
            }
            else
            {
                entry.RootBoneBounds = {};
                entry.CasterPoseSurface = {};
                entry.RootsReached = 0;
            }

            const u64 oldBytes = entry.DeformGpu ? static_cast<u64>(entry.DeformGpu->GetSize()) : 0u;
            std::optional<RendererMemoryOwnerScope> streamingOwner;
            if (request.StreamingEnabled)
            {
                streamingOwner.emplace(request.StreamingFloor ? "Groom streaming floor" : "Groom streaming detail",
                                       MemoryLifetime::Persistent);
            }
            const u64 physicalBefore = request.StreamingEnabled ? RendererMemoryTracker::GetInstance().GetGpuResidentBytes() : 0;
            entry.DeformGpu = StorageBuffer::Create(static_cast<u32>(layout.TotalBytes()),
                                                    ShaderBindingLayout::SSBO_GROOM_DEFORMATION,
                                                    StorageBufferUsage::StreamCommandOrdered);
            const u64 newBytes = entry.DeformGpu ? static_cast<u64>(entry.DeformGpu->GetSize()) : 0u;
            const u64 physicalAfter = request.StreamingEnabled ? RendererMemoryTracker::GetInstance().GetGpuResidentBytes() : 0;
            CompleteStreamingEntityUpload(request.StreamingEntityKey,
                                          physicalAfter - std::min(physicalAfter, physicalBefore), entry.DeformGpu != nullptr);
            // Counted against the cache like the geometry, and released with it
            // by the same `Bytes` subtraction every eviction already makes.
            entry.Bytes = entry.Bytes - std::min(entry.Bytes, oldBytes) + newBytes;
            m_CacheBytes = m_CacheBytes - std::min(m_CacheBytes, oldBytes) + newBytes;
        }

        // THE COAT'S WETNESS (#1615), the frame's record -- dry for a coat with
        // none -- and, the first time this layout meets a coat that gathers its
        // tufts, every drawn strand's clump growth. On a fresh layout PackFrame
        // takes them into the bind frames with the relayout upload; on a live one
        // SetClumpGrowth does, and the static region goes up below.
        entry.DeformCpu.SetWetness(MakeGroomDeformWetRecord(request.Wetness, request.WetResponse, request.WetGravity));
        // A MORPHED BODY under a live layout: its rest positions moved in place
        // (a blink), so the vertex region is rewritten and sent on its own. The
        // roots' triangles, bone bounds and caster surface are the layout's; a
        // morph moves a face by millimetres, and redoing them is the per-root
        // CPU work the GPU evaluation exists to avoid.
        bool vertexRegionChanged = false;
        if (rootsOnGpu && !relayout && entry.RootMorphKey != request.GpuRootMorphKey)
        {
            entry.DeformCpu.WriteSurfaceVertices(rootInputs.Surface, rootInputs.Skinning);
            entry.RootMorphKey = request.GpuRootMorphKey;
            vertexRegionChanged = true;
        }
        bool clumpRegionChanged = false;
        if (request.Wetness.Any() && request.WetResponse.Clump > 0.0f && !entry.DeformClumpWritten)
        {
            entry.DeformCpu.SetClumpGrowth(AcquireClumpGrowth(request), rootCurves);
            entry.DeformClumpWritten = true;
            clumpRegionChanged = !relayout;
        }

        // Packed from the producer's transforms, which cover every drawn root
        // unless it left them to the GPU -- and then only the guides, which is
        // all PackFrame reads of them on the GPU layout.
        const std::span<const GroomRootTransform> transforms =
            rootsOnGpu ? request.DrawnRoots()
                       : GroomCpuRootTransforms(request, rootCurves, m_CpuRootScratch, CpuSkinScratch());
        const GroomDeformFrameStats packed =
            entry.DeformCpu.PackFrame(rootCurves, *request.Binding, transforms, simulated ? &simulation : nullptr,
                                      baseCurveCount, expandOnGpu);
        // THE CASTER'S RUNS IN THIS POSE (#1533), here because this is where the
        // frame's root data is in hand: the palette when the kernel evaluates
        // the drawn roots, the transforms PackFrame just read otherwise. The
        // rest runs describe the bind pose, and a body that turns a run toward
        // the light would have the views thin it into holes.
        entry.PosedRunsTick = 0;
        if (request.CastsSceneShadow)
        {
            OLO_PERF_SCOPE_AUTO("Groom::CasterPose");
            const auto poseStart = std::chrono::steady_clock::now();
            const GroomCasterStream& caster = entry.Rest->Caster;
            const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
            // Over every slot's displacement as the coat is drawn (#1589): the
            // pack's own expansion when it made one on the CPU, else this
            // frame's alone into the pass's reusable scratch -- the padding
            // reads no previous frame, and the GPU's expansion is never read
            // back. A coat whose self-shadow bake evaluates the drawn pose later
            // this frame resolves the CPU mirror anyway (AcquireDrawnPose), so
            // its padding reads that one cached expansion rather than a second.
            const bool posesLater = !request.CoatBakeAtRest && request.CoatShadow != GroomCoatShadowTechnique::None &&
                                    GroomCoatShadowModeIsImplemented(request.CoatShadow);
            const GroomStrandSimulation padded = !simulated ? GroomStrandSimulation{}
                                                 : packed.GuidesExpandedOnGpu && !posesLater
                                                     ? m_GuideExpansion.Expand(simulation, false)
                                                     : entry.DeformCpu.ResolveCpuGuides(simulation);
            GroomCasterPosePadding padding = MeasureGroomCasterPosePadding(
                simulated ? &padded : nullptr, request.Groom->GetCurveGroupIds(), &coat,
                entry.Rest->MaxRadius * std::max(request.WidthScale, 0.0f));
            padding.WetDisplacement = GroomWetCasterDisplacement(request, caster.MaxStrandLength);
            GroomCasterPoseScratch& scratch = CasterPoseScratch();
            const bool posed =
                rootsOnGpu ? PoseGroomCasterRunsBySurface(caster.Runs, caster.Pose, entry.CasterPoseSurface, rootInputs,
                                                          padding, scratch, entry.PosedRuns)
                           : PoseGroomCasterRunsByRoots(caster.Runs, caster.Pose, transforms, padding, scratch,
                                                        entry.PosedRuns);
            entry.PosedRunsTick = posed ? m_CacheTick : 0u;
            m_Stats.CasterPoseMicroseconds += static_cast<u64>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - poseStart).count());
        }
        // THE DRAWN ROOTS' COUNTERS, for a coat whose producer left its roots to
        // the pass (#1533 E1): the producer evaluated only its guides, so its
        // counts describe the simulation, not the coat. On the kernel they are
        // counted at the dispatch; here, where the pass fell back to evaluating
        // them itself, from the pack.
        if (request.GpuRootFrames && !rootsOnGpu)
        {
            m_Stats.RootsDeformed += rootCount - std::min(rootCount, packed.StrandsHeldAtRest);
            m_Stats.RootsHeldAtRest += packed.StrandsHeldAtRest;
        }
        const bool usePreviousPose = rootsOnGpu && rootInputs.HasHistory && rootInputs.Skinning.HasPreviousPose &&
                                     !rootInputs.Skinning.PrevPalette.empty();
        if (rootsOnGpu)
        {
            entry.DeformCpu.WritePalette(rootInputs.Skinning.Palette,
                                         usePreviousPose ? rootInputs.Skinning.PrevPalette : std::span<const glm::mat4>{});
        }

        const auto uploadStart = std::chrono::steady_clock::now();
        u64 streamingUploadedBytes = 0;
        m_Stats.DeformedBuildMicroseconds += static_cast<u64>(
            std::chrono::duration_cast<std::chrono::microseconds>(uploadStart - packStart).count());

        if (entry.DeformGpu)
        {
            if (bracket)
            {
                gpuSubTimers.BeginSubPass("Upload");
            }
            // The WHOLE buffer after a relayout, because its static regions —
            // the guide weights, and on the GPU layout the surface — are new
            // too; only the per-frame regions after that. Never the displacement
            // capacity the frame did not use: the shader is bounded by the count
            // in GroomStrandParams, so bytes past it are never read. On the GPU
            // layout the root region is not sent at all: the kernel writes it.
            const GroomDeformBufferLayout& layout = entry.DeformCpu.GetLayout();
            const std::span<const u8> bytes = entry.DeformCpu.GetBytes();
            const auto send = [&](u64 begin, u64 end)
            {
                end = std::min<u64>(end, bytes.size());
                if (end > begin)
                {
                    entry.DeformGpu->SetData(bytes.data() + begin, static_cast<u32>(end - begin),
                                             static_cast<u32>(begin));
                    m_Stats.DeformedUploadBytes += end - begin;
                    streamingUploadedBytes += end - begin;
                }
            };
            // The wet record the frame packed, against the one the GPU holds:
            // two dry records are the same record to the shader, which reads
            // nothing past a dry frame's flag.
            const GroomDeformWetRecord& wetRecord = entry.DeformCpu.Wet();
            const bool wetUnchanged = (!(wetRecord.Frame.w > 0.5f) && !(entry.DeformWetSent.Frame.w > 0.5f)) ||
                                      std::memcmp(&wetRecord, &entry.DeformWetSent, sizeof(GroomDeformWetRecord)) == 0;
            if (relayout)
            {
                // Every region but the dense displacements when the kernel
                // writes those (#1589): a budget step up lays the buffer out
                // again, and sending ~120k points of zeros a fox for the kernel
                // to overwrite would re-send the bytes this layout exists to save.
                if (entry.DeformCpu.GetFrameStats().GuidesExpandedOnGpu)
                {
                    const u64 denseBegin = static_cast<u64>(layout.DisplacementBase) * 16u;
                    const u64 denseEnd = denseBegin + static_cast<u64>(layout.DisplacementCapacity) *
                                                          sizeof(GroomDeformDisplacementRecord);
                    send(0u, denseBegin);
                    send(denseEnd, bytes.size());
                }
                else
                {
                    send(0u, bytes.size());
                }
                entry.DeformWetSent = wetRecord;
            }
            else
            {
                if (clumpRegionChanged)
                {
                    send(static_cast<u64>(layout.ClumpBase) * 16u, layout.DynamicOffsetBytes());
                }
                if (vertexRegionChanged)
                {
                    send(layout.VertexOffsetBytes(), layout.VertexEndBytes());
                }
                const GroomDeformFrameStats& frame = entry.DeformCpu.GetFrameStats();
                if (frame.GuidesExpandedOnGpu)
                {
                    // ONLY THE SIMULATED GUIDES CROSS (#1589): their offsets and
                    // points, every frame, and the slot windows and stand-ins
                    // when the budget changed them. The displacement region is
                    // the kernel's to write. CPU-packed roots go up as before,
                    // with the wet record ahead of them.
                    if (!layout.RootsOnGpu())
                    {
                        send(layout.DynamicOffsetBytes(), layout.SlotOffsetBytes());
                    }
                    if (frame.StandInsWritten)
                    {
                        send(layout.SlotOffsetBytes(), layout.SlotEndBytes());
                        send(layout.StandInOffsetBytes(), layout.StandInEndBytes());
                    }
                    send(layout.GuideOffsetBytes(), layout.SourceEndBytes(frame.SourceCount));
                }
                else
                {
                    const u64 usedEnd =
                        (static_cast<u64>(layout.DisplacementBase) + static_cast<u64>(frame.DisplacementCount) * 2u) * 16u;
                    const u64 begin = layout.RootsOnGpu() ? layout.SlotOffsetBytes() : layout.DynamicOffsetBytes();
                    send(begin, std::max(usedEnd, begin));
                }
                if (layout.RootsOnGpu())
                {
                    // The wet record (#1615) sits just before the root region the
                    // kernel writes, so it goes up on its own -- and only when it
                    // changed: an upload per frame into a buffer the frame's
                    // kernel and draws are using cost GroomPass a driver sync.
                    if (!wetUnchanged)
                    {
                        send(layout.DynamicOffsetBytes(), layout.WetEndBytes());
                        entry.DeformWetSent = wetRecord;
                    }
                    send(layout.PaletteOffsetBytes(), layout.PaletteEndBytes());
                }
                else
                {
                    entry.DeformWetSent = wetRecord; // inside the dynamic region just sent
                }
            }
            if (bracket)
            {
                gpuSubTimers.EndSubPass();
            }
            const bool expandGuides = entry.DeformCpu.GetFrameStats().GuidesExpandedOnGpu;
            if (layout.RootsOnGpu() || expandGuides)
            {
                if (bracket)
                {
                    gpuSubTimers.BeginSubPass("Dispatch");
                }
                if (expandGuides)
                {
                    DispatchGuideExpansion(entry);
                }
                if (layout.RootsOnGpu())
                {
                    DispatchRootFrames(request, entry, usePreviousPose);
                }
                if (bracket)
                {
                    gpuSubTimers.EndSubPass();
                }
            }
        }
        ++m_Stats.DeformedRebuilds;
        if (request.StreamingEnabled)
        {
            RepresentationStreaming::Get().RecordUpload(streamingUploadedBytes, MicrosecondsSince(uploadStart));
        }
        m_Stats.DeformedUploadMicroseconds += static_cast<u64>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - uploadStart)
                .count());
    }

    void GroomRenderPass::DispatchRootFrames(const GroomStrandRequest& request, CacheEntry& entry,
                                             bool usePreviousPose)
    {
        const GroomDeformBufferLayout& layout = entry.DeformCpu.GetLayout();
        const GroomDeformationInputs& inputs = request.GpuRootInputs;

        UBOStructures::GroomRootFrameParamsUBO params;
        params.SurfaceToGroom = inputs.SurfaceToGroom;
        // Last frame's mapping with last frame's pose, exactly as
        // EvaluateGroomRootTransforms pairs them; this frame's without history.
        params.PrevSurfaceToGroom = (usePreviousPose && inputs.PrevSurfaceToGroom.has_value())
                                        ? *inputs.PrevSurfaceToGroom
                                        : inputs.SurfaceToGroom;
        params.Counts = glm::ivec4(static_cast<i32>(layout.RootCount), static_cast<i32>(layout.BoneCount),
                                   usePreviousPose ? 1 : 0, static_cast<i32>(layout.VertexCount));
        params.Bases = glm::ivec4(static_cast<i32>(layout.RootBase), static_cast<i32>(layout.SkinBase),
                                  static_cast<i32>(layout.VertexBase), static_cast<i32>(layout.PaletteBase));
        params.Bind = glm::ivec4(static_cast<i32>(layout.BindBase), 0, 0, 0);
        m_RootFrameParams->SetData(&params, UBOStructures::GroomRootFrameParamsUBO::GetSize());
        m_RootFrameParams->Bind();
        entry.DeformGpu->Bind();

        // Before: the regions just sent are visible to the kernel, and last
        // frame's draws have finished reading the root region it overwrites.
        // After: every draw that reads the roots -- the casters and the strands
        // -- sees them, as storage in the vertex stage.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate);
        m_RootFrameShader->Bind();
        constexpr u32 kGroupSize = 64u; // GroomRootFrames.comp's local_size_x
        RenderCommand::DispatchCompute((layout.RootCount + kGroupSize - 1u) / kGroupSize, 1u, 1u);
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::VertexAttribArray);

        ++m_Stats.GroomsRootsOnGpu;
        m_Stats.RootsEvaluatedOnGpu += layout.RootCount;
        // Deformed and held as the CPU would count them, with one exception: a
        // triangle that collapses in THIS pose only is held by the kernel and
        // counted as deformed here, since knowing it would take a readback.
        const u32 reached = std::min(entry.RootsReached, layout.RootCount);
        m_Stats.RootsDeformed += reached;
        m_Stats.RootsHeldAtRest += layout.RootCount - reached;
    }

    bool GroomRenderPass::EnsureGuideExpansionKernel()
    {
        if (m_GuideExpansionShaderFailed)
        {
            return false;
        }
        if (!m_GuideExpansionShader)
        {
            m_GuideExpansionShader = ComputeShader::Create("assets/shaders/compute/GroomExpandGuides.comp");
            m_GuideExpansionParams = UniformBuffer::Create(UBOStructures::GroomExpandGuideParamsUBO::GetSize(),
                                                           ShaderBindingLayout::UBO_USER_0, "GroomExpandGuideParams");
            if (!m_GuideExpansionShader || !m_GuideExpansionShader->IsValid() || !m_GuideExpansionParams)
            {
                // Said once; the stand-ins are then expanded on the CPU and sent
                // dense, the path every coat took before #1589, so the coat
                // still drapes -- at the old upload's cost.
                m_GuideExpansionShaderFailed = true;
                m_GuideExpansionShader = nullptr;
                m_GuideExpansionParams = nullptr;
                OLO_CORE_ERROR_TAG("Groom", "GroomRenderPass: GroomExpandGuides.comp is unavailable; simulated coats' "
                                            "guide stand-ins are expanded on the CPU and uploaded dense instead");
                return false;
            }
        }
        return true;
    }

    bool GroomRenderPass::ExpandsGuidesOnGpu(const GroomStrandRequest& request)
    {
        // The lever is the A/B for the upload this kernel removes (#1589); read
        // per frame, like the other groom levers.
        return request.SimulationStandIns && !Levers::GroomGuidesExpandedOnCpu() && EnsureGuideExpansionKernel();
    }

    void GroomRenderPass::DispatchGuideExpansion(CacheEntry& entry)
    {
        const GroomGuideExpansionDispatch dispatch = entry.DeformCpu.GuideExpansionDispatch();
        if (dispatch.Groups == 0u || !m_GuideExpansionShader)
        {
            return;
        }
        UBOStructures::GroomExpandGuideParamsUBO params;
        params.Counts = dispatch.Counts;
        params.Bases = dispatch.Bases;
        params.Target = dispatch.Target;
        m_GuideExpansionParams->SetData(&params, UBOStructures::GroomExpandGuideParamsUBO::GetSize());
        m_GuideExpansionParams->Bind();
        entry.DeformGpu->Bind();

        // Before: the source and stand-ins just sent are visible to the kernel,
        // and last frame's draws have finished reading the displacement region
        // it overwrites. After: every draw that reads the displacements -- the
        // casters and the strands -- sees them, as storage in the vertex stage.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate);
        m_GuideExpansionShader->Bind();
        RenderCommand::DispatchCompute(dispatch.Groups, 1u, 1u);
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::VertexAttribArray);

        const GroomDeformFrameStats& frame = entry.DeformCpu.GetFrameStats();
        ++m_Stats.GroomsGuidesExpandedOnGpu;
        m_Stats.GuideSlotsExpandedOnGpu += entry.DeformCpu.GetLayout().SlotCount;
        m_Stats.GuidePointsSent += frame.SourceCount;
        m_Stats.GuidePointsExpanded += frame.DisplacementCount;
    }

    std::span<const GroomCoatShadow::CoatSegment> GroomRenderPass::AcquireDrawnPose(const GroomStrandRequest& request,
                                                                                    CacheEntry& entry)
    {
        m_DrawnPose.clear();
        if (!IsDeformed(request))
        {
            return {};
        }
        m_PoseScratchUsedTick = m_CacheTick;

        const auto poseStart = std::chrono::steady_clock::now();
        if (entry.GpuDeformed)
        {
            // The stream is built without its centrelines (AcquireRestStream);
            // the first posed bake of ANY entity sharing it builds them here,
            // once, straight from the walk -- no ribbon vertices or indices,
            // which the GPU already holds -- and every later one reuses them.
            GroomRestStream& stream = *entry.Rest;
            if (!stream.PoseSegmentsBuilt)
            {
                const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
                (void)BuildGroomRestPoseSegments(request.BuildSource(), request.Build, *request.Binding, &coat,
                                                 stream.PoseSegments);
                ScaleRestPoseToCardFibre(request, stream.PoseSegments);
                stream.PoseSegmentsBuilt = true;
                ++m_Stats.PoseSegmentBuilds;
            }
            // THE BAKE SUBSET (#1445), taken BEFORE the evaluation so the
            // evaluation, the drift and the binning all pay for the subset
            // rather than the coat. The same hash on the same segment order as
            // the CPU path's SubsampleCoatSegments, so the two paths bake the
            // same segments.
            entry.CoatFullPoseSegments = stream.PoseSegments.size();
            RefreshCoatBakeStride(entry, ChooseCoatLod(request, entry).Resolution);
            entry.CoatPoseStride = entry.CoatBakeStride;
            std::span<const GroomRestPoseSegment> evaluate = stream.PoseSegments;
            if (entry.CoatPoseStride > 1u)
            {
                if (entry.CoatPoseSubsetStride != entry.CoatPoseStride || entry.CoatPoseSubsetSource != &stream)
                {
                    entry.CoatPoseSubset.clear();
                    for (sizet s = 0; s < stream.PoseSegments.size(); ++s)
                    {
                        if (GroomCoatShadow::CoatBakeKeepsSegment(static_cast<u32>(s), entry.CoatPoseStride))
                        {
                            entry.CoatPoseSubset.push_back(stream.PoseSegments[s]);
                        }
                    }
                    // Never empty: a stride that kept nothing bakes the coat
                    // whole, as SubsampleCoatSegments does on the CPU path.
                    if (entry.CoatPoseSubset.empty())
                    {
                        entry.CoatPoseSubset.assign(stream.PoseSegments.begin(), stream.PoseSegments.end());
                    }
                    const f32 scale = static_cast<f32>(stream.PoseSegments.size()) /
                                      static_cast<f32>(entry.CoatPoseSubset.size());
                    for (GroomRestPoseSegment& segment : entry.CoatPoseSubset)
                    {
                        segment.Radius0 *= scale;
                        segment.Radius1 *= scale;
                    }
                    entry.CoatPoseSubsetStride = entry.CoatPoseStride;
                    entry.CoatPoseSubsetSource = &stream;
                }
                evaluate = entry.CoatPoseSubset;
                // A stride that kept nothing baked the whole coat: say so, or a
                // bake made at stride 1 reads an unchanged pose as infinite
                // drift (the cross-stride match keeps nothing of it). The subset
                // stays cached under the stride that asked for it.
                if (entry.CoatPoseSubset.size() == stream.PoseSegments.size())
                {
                    entry.CoatPoseStride = 1u;
                }
            }
            // THE POSE THE GPU DRAWS: evaluated from the same packed bytes the
            // vertex shader reads, by the CPU twin of its arithmetic. On the GPU
            // root layout (#1533 E1) the kernel writes the root region and it is
            // never read back, so the CPU twin's records are packed from CPU
            // transforms first -- the same frames, by the arithmetic the kernel
            // twins.
            if (entry.DeformCpu.GetLayout().RootsOnGpu())
            {
                (void)entry.DeformCpu.PackCpuRoots(entry.Rest->RootCurves, *request.Binding,
                                                   GroomCpuRootTransforms(request, entry.Rest->RootCurves,
                                                                          m_CpuRootScratch, CpuSkinScratch()),
                                                   request.Groom->GetCurveCount());
            }
            // Likewise the guides (#1589): when the GPU expands the stand-ins,
            // the CPU twin's displacement records are resolved from the same
            // inputs the kernel was handed, by the expansion it twins.
            (void)entry.DeformCpu.ResolveCpuGuides(request.Simulation());
            EvaluateGroomDeformedPose(entry.DeformCpu, evaluate, m_DrawnPose);
        }
        else
        {
            GroomCoatShadow::CoatPoseFromStrandVertices(m_DeformedVertices, m_DrawnPoseFull);
            // At the fibre each card stands for, per group (#1428); the same
            // segment order as the stream the vertices came from.
            const std::vector<f32>& fibre = CardFibreScales(request, entry);
            if (!fibre.empty() && fibre.size() != m_DrawnPoseFull.size() && !entry.CoatFibreMismatchReported)
            {
                entry.CoatFibreMismatchReported = true;
                OLO_CORE_WARN("GroomRenderPass: card-tier fibre scales cover {} segments but the drawn pose has {}; "
                              "the self-shadow bake is wrong for the difference (groom {})",
                              fibre.size(), m_DrawnPoseFull.size(), static_cast<u64>(request.Handle));
            }
            for (sizet s = 0; s < m_DrawnPoseFull.size() && s < fibre.size(); ++s)
            {
                m_DrawnPoseFull[s].RadiusA *= fibre[s];
                m_DrawnPoseFull[s].RadiusB *= fibre[s];
            }
            entry.CoatFullPoseSegments = m_DrawnPoseFull.size();
            RefreshCoatBakeStride(entry, ChooseCoatLod(request, entry).Resolution);
            entry.CoatPoseStride = entry.CoatBakeStride;
            (void)GroomCoatShadow::SubsampleCoatSegments(m_DrawnPoseFull, entry.CoatPoseStride, m_DrawnPose);
            // The whole coat when the stride kept nothing, labelled so, as on
            // the GPU path above.
            if (m_DrawnPose.size() == m_DrawnPoseFull.size())
            {
                entry.CoatPoseStride = 1u;
            }
        }
        m_Stats.DeformedPoseMicroseconds += static_cast<u64>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - poseStart)
                .count());
        return m_DrawnPose;
    }

    const std::vector<f32>& GroomRenderPass::CardFibreScales(const GroomStrandRequest& request, CacheEntry& entry)
    {
        if (request.LodLevel == nullptr || !request.Groom)
        {
            entry.CoatFibreScales.clear();
            entry.CoatFibreScalesSource = nullptr;
            return entry.CoatFibreScales;
        }
        // Keyed on the LEVEL it was measured from, so a recooked level on a
        // reused cache entry is measured again.
        if (entry.CoatFibreScalesSource != request.LodLevel)
        {
            const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
            GroomCardFibreScales(*request.Groom, *request.LodLevel, CardFibreByGroup(request), request.Build, &coat,
                                 entry.CoatFibreScales);
            entry.CoatFibreScalesSource = request.LodLevel;
            entry.CoatFibreMismatchReported = false;
        }
        return entry.CoatFibreScales;
    }

    const std::vector<f32>& GroomRenderPass::CardFibreByGroup(const GroomStrandRequest& request)
    {
        const GroomLodLevel& level = *request.LodLevel;
        for (const CardFibreTable& table : m_CardFibreTables)
        {
            if (table.Level == &level && table.Curves == level.GetCurveCount() && table.Points == level.Points.size())
            {
                return table.ByGroup;
            }
        }
        // A handful of levels at most; a level that went away leaves a small
        // stale row, bounded by how many levels a session ever cooks.
        CardFibreTable& table = m_CardFibreTables.emplace_back();
        table.Level = &level;
        table.Curves = level.GetCurveCount();
        table.Points = level.Points.size();
        table.ByGroup = GroomCardFibreByGroup(*request.Groom, level);
        return table.ByGroup;
    }

    void GroomRenderPass::ScaleRestPoseToCardFibre(const GroomStrandRequest& request,
                                                   std::vector<GroomRestPoseSegment>& pose)
    {
        // At the fibre each card stands for (#1428), on EVERY path that forms
        // a rest pose: the stream is built with its pose when the coat asks for
        // a self-shadow up front, and without it otherwise. The stream is
        // shared only by requests of this groom, tier and build, which all
        // measure the same scales.
        if (request.LodLevel == nullptr || !request.Groom)
        {
            return;
        }
        const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
        std::vector<f32> fibre;
        GroomCardFibreScales(*request.Groom, *request.LodLevel, CardFibreByGroup(request), request.Build, &coat, fibre);
        if (fibre.size() != pose.size())
        {
            OLO_CORE_WARN("GroomRenderPass: card-tier fibre scales cover {} segments but the rest pose has {}; "
                          "the self-shadow bake is wrong for the difference (groom {})",
                          fibre.size(), pose.size(), static_cast<u64>(request.Handle));
        }
        for (sizet s = 0; s < pose.size() && s < fibre.size(); ++s)
        {
            pose[s].Radius0 *= fibre[s];
            pose[s].Radius1 *= fibre[s];
        }
    }

    void GroomRenderPass::RefreshCoatBakeStride(CacheEntry& entry, u32 resolution) const noexcept
    {
        // THE STRIDE THE CURRENT POLICY WANTS, taken before the pose rather
        // than only after a bake, so a policy change reaches a coat standing
        // still: its pose then comes out at the new stride, which differs from
        // the resident bake's, and that is a rebuild. Only once a full bake has
        // measured the coat; at another resolution the measurement is scaled
        // on the safe side (EstimateCoatOccupiedVoxels, #1594). For the
        // resolution this frame will BAKE at (ChooseCoatLod), not the resident
        // one: a camera cut's first bake at a finer grid otherwise took the
        // coarse grid's stride, a sparse volume and a second bake the frame
        // after.
        if (entry.CoatFullOccupiedVoxels > 0u && resolution > 0u)
        {
            entry.CoatBakeStride = GroomCoatShadow::CoatBakeSubsetStride(
                entry.CoatFullPoseSegments,
                GroomCoatShadow::EstimateCoatOccupiedVoxels(entry.CoatFullOccupiedVoxels, entry.CoatOccupancyResolution,
                                                            resolution),
                m_CoatRebakePolicy.BakeSegmentsPerOccupiedVoxel);
        }
    }

    GroomRenderPass::CacheEntry* GroomRenderPass::AcquireGeometry(const GroomStrandRequest& request)
    {
        // Cleared FIRST, so every early return below leaves it empty and an
        // undeformed groom -- or a deformed one that produced nothing -- can
        // never hand the coat bake the previous groom's pose.
        m_DeformedVertices.clear();
        const bool deformed = IsDeformed(request);
        if (deformed)
        {
            m_PoseScratchUsedTick = m_CacheTick;
        }

        // A BOUND COAT IS DEFORMED ON THE GPU (#1427): its stream is built once,
        // in each root's bind frame, and only a small per-frame buffer moves.
        // The CPU path below stays as the reference the lever selects, and as
        // what a binding the rest stream cannot be built against gets.
        if (deformed && m_GpuDeformation)
        {
            // GroomsGpuDeformed is counted where the coat is DRAWN, in Execute,
            // not here: since #1323 a casting coat is acquired twice a frame.
            if (CacheEntry* entry = AcquireGpuDeformedGeometry(request, CacheKey(request, true)))
            {
                return entry;
            }
        }

        std::vector<GroomStrandVertex>& outDeformedVertices = m_DeformedVertices;
        const u64 key = CacheKey(request, false);

        const auto existing = m_Cache.find(key);
        if (existing != m_Cache.end())
        {
            // The settings are in the KEY, so a hit is already a settings
            // match; the comparison survives only to catch a hash collision,
            // which would otherwise hand back geometry built for a different
            // budget.
            const bool usable = existing->second.Settings == request.Build && existing->second.Array &&
                                existing->second.Dynamic == deformed && !existing->second.GpuDeformed;
            if (usable && !deformed)
            {
                existing->second.LastUsedFrame = m_CacheTick;
                return &existing->second;
            }
            if (!usable)
            {
                // BOTH halves of the entry's footprint, as EvictToBudget does:
                // since #1426 a deformed entry can hold a coat volume too, and
                // erasing it with only the geometry's bytes subtracted leaves
                // m_CacheBytes inflated by the volume forever.
                ReleaseCoatVolume(existing->second, m_CacheBytes);
                m_CacheBytes -= std::min(m_CacheBytes, existing->second.Bytes);
                m_Cache.erase(existing);
            }
        }

        // A bound groom is rebuilt EVERY frame and its buffers are refilled in
        // place. There is no skip-if-unchanged here, deliberately: the pose that
        // would have to be compared lives on the tick thread and is rewritten
        // before this pass runs, so a comparison made here would be against the
        // wrong frame's palette. The producer is where a skip belongs if one is
        // ever wanted, and it has the pose (see
        // RayTracing::DeformedSurfaceCache, which does exactly that).
        GroomStrandDeformation deformation;
        if (deformed)
        {
            deformation.Binding = request.Binding.Raw();
            // Evaluated here when the producer left the drawn roots to the GPU
            // (#1533 E1) and this coat takes the CPU path after all.
            deformation.RootTransforms = GroomCpuRootTransforms(request, std::nullopt, m_CpuRootScratch, CpuSkinScratch());
        }
        // A wet coat (#1615) on the CPU path: the same record and the same clump
        // growth the GPU path's buffer carries, applied by the same function.
        const GroomDeformWetRecord wetRecord =
            MakeGroomDeformWetRecord(request.Wetness, request.WetResponse, request.WetGravity);
        if (deformed && wetRecord.Frame.w > 0.5f)
        {
            deformation.Wet = &wetRecord;
            if (request.WetResponse.Clump > 0.0f)
            {
                deformation.ClumpGrowth = AcquireClumpGrowth(request);
            }
        }

        // A DEFORMED build writes straight into the caller's stream, because
        // that stream is the pose the coat volume is baked from (#1426) and
        // copying 256 bytes a segment to hand it over would be pure waste. An
        // undeformed build uses a local: its bake reads the asset, and leaving
        // the out-parameter empty is what tells AcquireCoatVolume so.
        std::vector<GroomStrandVertex> restVertices;
        std::vector<GroomStrandVertex>& vertices = deformed ? outDeformedVertices : restVertices;
        std::vector<u32> indices;
        std::vector<u32> strandFirstIndex;
        std::vector<GroomCasterStrand> casterStrands;
        std::vector<u32> strandCurves;
        // The coat context is assembled HERE, at the point of use, because it is
        // the only place both halves are certainly alive: the settings come from
        // the request and the per-group table belongs to the asset the request
        // holds. It is a view — a span over the asset's own table and a pointer
        // to the request's settings — so nothing is copied per build.
        const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
        // The guide simulation (#1250), assembled at the point of use for the
        // reason the coat context is: the request is MOVED into the frame's
        // request vector, so a span stored beside it would have dangled the
        // moment that vector reallocated. See GroomStrandRequest::Simulation.
        //
        // NO CACHE-KEY CHANGE IS NEEDED for it, and that is a consequence rather
        // than an omission: a simulated groom is always a BOUND one (Scene steps
        // the solver inside DeformGroomAgainstSurface, against the root
        // transforms), so IsDeformed is already true, the entry is already keyed
        // per entity and it is already rebuilt and refilled every frame.
        // Built from the stand-ins' expansion when the simulation was published
        // with them (#1589), into the pass's reusable scratch: the CPU build
        // draws every slot as the GPU path's kernel does. The expansion is part
        // of the build, so the build timer starts before it.
        const auto buildStart = std::chrono::steady_clock::now();
        const GroomStrandSimulation simulation = m_GuideExpansion.Expand(request.Simulation());
        // THE CURVE SET THE LOD SELECTED (#1252), which is the cooked card
        // level past the hand-over and the base groom otherwise. Both go
        // through this one build, this one shader and this one BCSDF, which is
        // what makes criterion 1's "colour and highlight response are preserved
        // across transitions" true by construction rather than by care.
        Ref<FPreparedGroomGeometry> prepared = deformed ? nullptr : PreparedStreamingGeometry(request);
        GroomStrandMeshStats stats;
        if (prepared)
        {
            stats = prepared->Stats;
            const auto copy = []<typename T>(std::vector<T>& out, const TArray<T>& from)
            {
                const auto view = FPreparedGroomGeometry::View(from);
                out.assign(view.begin(), view.end());
            };
            copy(vertices, prepared->Vertices);
            copy(indices, prepared->Indices);
            copy(strandFirstIndex, prepared->StrandFirstIndex);
            copy(casterStrands, prepared->CasterStrands);
            // Only the streaming record retains immutable output through GPU
            // integration; no local owner can outlive its staging release.
            prepared = nullptr;
        }
        else
        {
            stats = BuildGroomStrandMesh(request.BuildSource(), request.Build, vertices, indices,
                                         deformed ? &deformation : nullptr, &coat,
                                         simulation.IsUsable(request.Groom->GetCurveCount()) ? &simulation : nullptr,
                                         &strandFirstIndex, &casterStrands, deformed ? &strandCurves : nullptr);
        }
        if (deformed)
        {
            m_Stats.DeformedBuildMicroseconds += static_cast<u64>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - buildStart)
                    .count());
        }
        if (vertices.empty() || indices.empty())
        {
            // An empty groom is not an error — a guides-only view of a groom
            // with no guides is legitimately empty — but it is also not
            // something to cache an empty VAO for.
            outDeformedVertices.clear();
            return nullptr;
        }

        // The refill path: same entity, same budget, same vertex and index
        // counts, so only the BYTES changed. Reallocating instead would churn a
        // GPU buffer every frame for every bound groom in the scene, which is
        // the cost this branch exists to remove — and the counts are stable by
        // construction, because deforming a strand moves its points and never
        // changes how many segments it has.
        if (const auto entryIt = m_Cache.find(key); deformed && entryIt != m_Cache.end())
        {
            CacheEntry& entry = entryIt->second;
            if (entry.Dynamic && entry.Array && entry.Vertices && entry.Stats.VertexCount == stats.VertexCount &&
                entry.Stats.IndexCount == stats.IndexCount)
            {
                const auto uploadStart = std::chrono::steady_clock::now();
                entry.Vertices->SetData({ vertices.data(), static_cast<u32>(stats.VertexBytes) });
                m_Stats.DeformedUploadBytes += stats.VertexBytes;
                if (request.StreamingEnabled)
                {
                    RepresentationStreaming::Get().RecordUpload(stats.VertexBytes, MicrosecondsSince(uploadStart));
                }
                m_Stats.DeformedUploadMicroseconds += static_cast<u64>(
                    std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - uploadStart)
                        .count());
                entry.Stats = stats;
                entry.LastUsedFrame = m_CacheTick;
                ++m_Stats.DeformedRebuilds;
                PoseCpuCasterRuns(request, entry, deformation.RootTransforms, simulation);
                return &entry;
            }
            ReleaseCoatVolume(entry, m_CacheBytes);
            m_CacheBytes -= std::min(m_CacheBytes, entry.Bytes);
            m_Cache.erase(entryIt);
        }

        CacheEntry entry;
        entry.StreamingKey = request.StreamingKey;
        entry.StreamingEntityKey = request.StreamingEntityKey;
        entry.StreamingFloor = request.StreamingFloor;
        entry.Settings = request.Build;
        entry.Stats = stats;
        entry.Bytes = stats.VertexBytes + stats.IndexBytes;
        entry.LastUsedFrame = m_CacheTick;
        entry.Dynamic = deformed;

        std::optional<RendererMemoryOwnerScope> streamingOwner;
        const auto streamingUploadStart = std::chrono::steady_clock::now();
        const u64 physicalBefore = request.StreamingEnabled ? RendererMemoryTracker::GetInstance().GetGpuResidentBytes() : 0;
        if (request.StreamingEnabled)
        {
            streamingOwner.emplace(request.StreamingFloor ? "Groom streaming floor" : "Groom streaming detail",
                                   MemoryLifetime::Persistent);
        }

        if (deformed)
        {
            // Sized-then-filled, so the buffer is created with a usage the
            // backend can refill: SetData on a CreateImmutable buffer is
            // refused, and the coat would hold the pose it was first built in.
            entry.Vertices = VertexBuffer::Create(static_cast<u32>(stats.VertexBytes));
            entry.Vertices->SetData({ vertices.data(), static_cast<u32>(stats.VertexBytes) });
            m_Stats.DeformedUploadBytes += stats.VertexBytes;
            ++m_Stats.DeformedRebuilds;
        }
        else
        {
            entry.Vertices = VertexBuffer::CreateImmutable(vertices.data(), static_cast<u32>(stats.VertexBytes));
        }
        entry.Vertices->SetLayout(StrandVertexLayout());
        entry.Indices = IndexBuffer::CreateImmutable(indices.data(), static_cast<u32>(indices.size()));
        entry.Array = VertexArray::Create();
        entry.Array->AddVertexBuffer(entry.Vertices);
        entry.Array->SetIndexBuffer(entry.Indices);
        // Built once with the buffers: the refill above moves the vertices and
        // keeps every index, so the caster's order stays valid with them.
        entry.Caster = BuildCasterStream(entry.Vertices, vertices, indices, strandFirstIndex, casterStrands, strandCurves,
                                         deformed ? request.Binding.Raw() : nullptr, false, request.Influence.Raw());
        entry.Bytes += entry.Caster.Bytes;

        m_CacheBytes += entry.Bytes;
        ++m_Stats.CacheBuilds;

        OLO_CORE_TRACE("GroomRenderPass: built strand geometry for groom {} — {} of {} strands (stride {}), "
                       "{} segments, {:.2f} MiB",
                       static_cast<u64>(request.Handle), stats.StrandsSelected, stats.StrandsAvailable, stats.Stride,
                       stats.SegmentCount, static_cast<f64>(entry.Bytes) / (1024.0 * 1024.0));

        const auto [it, inserted] = m_Cache.emplace(key, std::move(entry));
        if (inserted && deformed)
        {
            PoseCpuCasterRuns(request, it->second, deformation.RootTransforms, simulation);
        }
        if (inserted)
        {
            const u64 physicalAfter = request.StreamingEnabled ? RendererMemoryTracker::GetInstance().GetGpuResidentBytes() : 0;
            CompleteStreamingUpload(request.StreamingKey, it->second.Bytes, MicrosecondsSince(streamingUploadStart),
                                    physicalAfter - std::min(physicalAfter, physicalBefore), stats.StrandsSelected);
        }
        return inserted ? &it->second : nullptr;
    }

    void GroomRenderPass::PoseCpuCasterRuns(const GroomStrandRequest& request, CacheEntry& entry,
                                            std::span<const GroomRootTransform> transforms,
                                            const GroomStrandSimulation& simulation)
    {
        entry.PosedRunsTick = 0;
        if (!request.CastsSceneShadow || !request.Binding || !request.Groom)
        {
            return;
        }
        // `simulation` is the expansion the build drew from (#1589), so the
        // padding measures every slot as drawn without expanding again.
        const bool simulated = simulation.IsUsable(request.Groom->GetCurveCount());
        OLO_PERF_SCOPE_AUTO("Groom::CasterPose");
        const auto poseStart = std::chrono::steady_clock::now();
        const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
        GroomCasterPosePadding padding = MeasureGroomCasterPosePadding(
            simulated ? &simulation : nullptr, request.Groom->GetCurveGroupIds(), &coat, 0.0f);
        padding.WetDisplacement = GroomWetCasterDisplacement(request, entry.Caster.MaxStrandLength);
        if (PoseGroomCasterRunsByRoots(entry.Caster.Runs, entry.Caster.Pose, transforms, padding, CasterPoseScratch(),
                                       entry.PosedRuns))
        {
            entry.PosedRunsTick = m_CacheTick;
        }
        m_Stats.CasterPoseMicroseconds += static_cast<u64>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - poseStart).count());
    }

    u64 GroomRenderPass::CountResidentCoatVolumeBytes() const noexcept
    {
        // A shared rest bake (#1594) once, by the bake: its holders' CoatBytes
        // are zero.
        u64 bytes = 0;
        for (const auto& [key, entry] : m_Cache)
        {
            if (entry.CoatVolume)
            {
                bytes += entry.CoatBytes;
            }
        }
        for (const Ref<SharedCoatVolume>& shared : m_SharedCoatVolumes)
        {
            bytes += shared->Bytes;
        }
        return bytes;
    }

    u32 GroomRenderPass::CountResidentCoatVolumes() const noexcept
    {
        // A volume, not a holder: a herd drawing one shared bake holds one.
        u32 resident = static_cast<u32>(m_SharedCoatVolumes.Num());
        for (const auto& [key, entry] : m_Cache)
        {
            // A borrowed volume (#1895) is its lender's, counted there -- until
            // the lender lets it go and the borrower adopts it (CoatLenderKey 0).
            if (entry.CoatVolume && !entry.CoatShared && !(entry.CoatBorrowed && entry.CoatLenderKey != 0u))
            {
                ++resident;
            }
        }
        return resident;
    }

    std::optional<u64> GroomRenderPass::ReclaimLeastRecentlyUsedCoatVolume()
    {
        CacheEntry* oldest = nullptr;
        u64 oldestUse = 0;
        for (auto& [key, entry] : m_Cache)
        {
            if (!entry.CoatVolume)
            {
                continue;
            }
            // NEVER an entry used this frame: its draw has already been
            // recorded against the texture this would free, and the bind is
            // per-draw rather than deferred. Nor a shared bake (#1594) any
            // holder drew this frame, for the same reason.
            if (entry.LastUsedFrame == m_CacheTick || (entry.CoatShared && entry.CoatShared->UsedTick == m_CacheTick))
            {
                continue;
            }
            // A shared bake is as recent as its most recent holder: ranked by
            // the holder found first, one herd mate long off screen released
            // the bake every herd mate still in view draws.
            const u64 lastUse = entry.CoatShared ? std::max(entry.LastUsedFrame, entry.CoatShared->UsedTick) : entry.LastUsedFrame;
            if (oldest == nullptr || lastUse < oldestUse)
            {
                oldest = &entry;
                oldestUse = lastUse;
            }
        }
        if (oldest == nullptr)
        {
            return std::nullopt;
        }
        // A shared bake is one volume: every holder lets go of it, so the
        // reclaim frees what the admission counts it as.
        const u64 before = m_CacheBytes;
        if (const SharedCoatVolume* shared = oldest->CoatShared.Raw(); shared != nullptr)
        {
            for (auto& [key, entry] : m_Cache)
            {
                if (entry.CoatShared.Raw() == shared)
                {
                    ReleaseCoatVolume(entry, m_CacheBytes);
                }
            }
        }
        else
        {
            ReleaseCoatVolume(*oldest, m_CacheBytes);
        }
        PruneSharedCoatVolumes();
        return before - std::min(before, m_CacheBytes);
    }

    GroomRenderPass::SharedCoatVolumeKey GroomRenderPass::MakeSharedCoatVolumeKey(const GroomStrandRequest& request,
                                                                                  CacheEntry& entry, u32 resolution,
                                                                                  const GroomDeformationInputs* body) const
    {
        // What the rest bake below reads, and nothing else: the walk at rest
        // (asset, build, coat digest, representation, streamed level), the
        // width scale it multiplies, the grid's resolution and the body it
        // marks. Per-coat state that is not baked -- the pose, wetness, colour,
        // the transform -- stays out, so a herd shares; the binding is in, so
        // two bindings of one coat never do.
        SharedCoatVolumeKey key;
        key.Handle = static_cast<u64>(request.Handle);
        key.Groom = request.Groom.Raw();
        key.CurveCount = request.Groom->GetCurveCount();
        key.PointCount = request.Groom->GetPointCount();
        key.MaxStrands = request.Build.MaxStrands;
        key.MaxSegments = request.Build.MaxSegments;
        key.MaxWidthCompensationBits = std::bit_cast<u32>(request.Build.MaxWidthCompensation);
        key.WidthScaleBits = std::bit_cast<u32>(request.WidthScale);
        key.CoatDigest = request.Build.CoatDigest;
        key.StreamingKey = request.StreamingKey;
        key.Binding = request.Binding ? static_cast<u64>(request.Binding->GetHandle()) : 0u;
        key.Representation = static_cast<u32>(std::to_underlying(request.Lod.Representation));
        key.Resolution = resolution;
        key.GuidesOnly = request.Build.GuidesOnly;
        key.PerVoxelBits = std::bit_cast<u32>(m_CoatRebakePolicy.BakeSegmentsPerOccupiedVoxel);
        if (body != nullptr && body->Surface.IsUsable())
        {
            key.HasBody = true;
            // The body's content, hashed once per surface: by its storage, its
            // size and the request's surface and morph keys (a morph rewrites
            // the positions in place and changes only the morph key).
            u64 source = 1469598103934665603ull;
            const auto mix = [&source](u64 value)
            { source = (source ^ value) * 1099511628211ull; };
            mix(static_cast<u64>(reinterpret_cast<uintptr_t>(body->Surface.PositionData)));
            mix(static_cast<u64>(reinterpret_cast<uintptr_t>(body->Surface.Indices)));
            mix((static_cast<u64>(body->Surface.VertexCount) << 32u) | body->Surface.IndexCount);
            mix(request.GpuRootSurfaceKey);
            mix(request.GpuRootMorphKey);
            if (entry.CoatBodyHashSource != source || entry.CoatBodyHash == 0u)
            {
                entry.CoatBodyHash = SurfaceContentHash(body->Surface);
                entry.CoatBodyHashSource = source;
            }
            key.BodySurfaceHash = entry.CoatBodyHash;
            key.BodyVertexCount = body->Surface.VertexCount;
            key.BodyIndexCount = body->Surface.IndexCount;
        }
        return key;
    }

    Ref<GroomRenderPass::SharedCoatVolume> GroomRenderPass::FindSharedCoatVolume(const SharedCoatVolumeKey& key,
                                                                                 const GroomDeformationInputs* body) const
    {
        for (const Ref<SharedCoatVolume>& shared : m_SharedCoatVolumes)
        {
            if (!(shared->Key == key))
            {
                continue;
            }
            // The body's placement within a hundredth of a voxel, as the body
            // bakes match it (#1646): the same body, the same answer to within
            // a few u8 steps on the skin.
            if (key.HasBody &&
                !(body != nullptr &&
                  GroomCoatShadow::BodyPlacementVoxels(shared->SurfaceToGroom, body->SurfaceToGroom, shared->SurfaceLo,
                                                       shared->SurfaceHi, shared->VoxelSize) <=
                      GroomCoatShadow::kBodyPlacementToleranceVoxels))
            {
                continue;
            }
            return shared;
        }
        return nullptr;
    }

    void GroomRenderPass::AttachSharedCoatVolume(CacheEntry& entry, const Ref<SharedCoatVolume>& shared,
                                                 u32& residentVolumes)
    {
        if (entry.CoatShared != shared)
        {
            // The volume the coat held of its own goes, bytes first: the
            // shared bake's are counted by the bake. So does its slot in the
            // frame's resident count, which a newcomer later this frame can
            // take.
            if (entry.CoatVolume && !entry.CoatShared && residentVolumes > 0u)
            {
                --residentVolumes;
            }
            m_CacheBytes -= std::min(m_CacheBytes, entry.CoatBytes);
            entry.CoatBytes = 0;
            for (CacheEntry::CoatVolumeSlot& slot : entry.CoatRing)
            {
                slot = {};
            }
            entry.CoatSlot = 0;
            entry.CoatShared = shared;
        }
        entry.CoatVolume = shared->Volume;
        entry.CoatBody = shared->Body;
        entry.CoatBoundsMin = shared->BoundsMin;
        entry.CoatBoundsMax = shared->BoundsMax;
        entry.CoatResolution = shared->Key.Resolution;
        entry.CoatVoxelSize = shared->VoxelSize;
        entry.CoatBodyVoxels = shared->BodyVoxels;
        entry.CoatBakedWithSurface = shared->Key.HasBody;
        entry.CoatBakedFromPose = false;
        std::vector<glm::vec3>().swap(entry.CoatBakedPose);
        entry.CoatDriftVoxels = 0.0f;
        entry.CoatBuiltTick = shared->BuiltTick;
        entry.CoatShared->UsedTick = m_CacheTick;
    }

    bool GroomRenderPass::PublishSharedCoatVolume(CacheEntry& entry, const Ref<GroomAsset>& asset,
                                                  const SharedCoatVolumeKey& key, const GroomDeformationInputs* body)
    {
        // A body is matched by placement, over its bounds; one with no bounds
        // cannot be, so its bake stays the coat's own, as the body bakes refuse
        // reuse without them.
        glm::vec3 surfaceLo{ 0.0f };
        glm::vec3 surfaceHi{ 0.0f };
        if (key.HasBody && (body == nullptr || !SurfaceBounds(body->Surface, surfaceLo, surfaceHi)))
        {
            return false;
        }
        auto shared = Ref<SharedCoatVolume>::Create();
        shared->Key = key;
        shared->Asset = asset;
        if (key.HasBody)
        {
            shared->SurfaceToGroom = body->SurfaceToGroom;
            shared->SurfaceLo = surfaceLo;
            shared->SurfaceHi = surfaceHi;
        }
        shared->Volume = entry.CoatVolume;
        shared->Body = entry.CoatBody;
        shared->BoundsMin = entry.CoatBoundsMin;
        shared->BoundsMax = entry.CoatBoundsMax;
        shared->VoxelSize = entry.CoatVoxelSize;
        shared->BodyVoxels = entry.CoatBodyVoxels;
        shared->BuiltTick = m_CacheTick;
        shared->UsedTick = m_CacheTick;
        // The bytes move from the entry to the bake; m_CacheBytes is unchanged.
        shared->Bytes = entry.CoatBytes;
        entry.CoatBytes = 0;
        // The texture is the bake's now and is never rewritten in place: the
        // ring that could have rewritten it lets go of it.
        for (CacheEntry::CoatVolumeSlot& slot : entry.CoatRing)
        {
            slot = {};
        }
        entry.CoatSlot = 0;
        entry.CoatShared = shared;
        m_SharedCoatVolumes.Add(std::move(shared));
        return true;
    }

    GroomRenderPass::RestWalk* GroomRenderPass::FindRestWalk(const GroomStrandRequest& request, bool authored)
    {
        const u32 compensationBits = std::bit_cast<u32>(request.Build.MaxWidthCompensation);
        for (Ref<RestWalk>& walk : m_RestWalks)
        {
            if (walk->Authored == authored && walk->Handle == static_cast<u64>(request.Handle) &&
                walk->Asset == request.Groom && walk->CurveCount == request.Groom->GetCurveCount() &&
                walk->PointCount == request.Groom->GetPointCount() &&
                walk->MaxStrands == request.Build.MaxStrands && walk->MaxSegments == request.Build.MaxSegments &&
                walk->MaxWidthCompensationBits == compensationBits && walk->CoatDigest == request.Build.CoatDigest &&
                walk->StreamingKey == request.StreamingKey && walk->GuidesOnly == request.Build.GuidesOnly)
            {
                return walk.Raw();
            }
        }
        return nullptr;
    }

    Ref<GroomRenderPass::RestWalk> GroomRenderPass::MakeRestWalk(const GroomStrandRequest& request,
                                                                 bool authored) const
    {
        auto walk = Ref<RestWalk>::Create();
        walk->Handle = static_cast<u64>(request.Handle);
        walk->Asset = request.Groom;
        walk->MaxStrands = request.Build.MaxStrands;
        walk->MaxSegments = request.Build.MaxSegments;
        walk->MaxWidthCompensationBits = std::bit_cast<u32>(request.Build.MaxWidthCompensation);
        walk->CoatDigest = request.Build.CoatDigest;
        walk->StreamingKey = request.StreamingKey;
        walk->GuidesOnly = request.Build.GuidesOnly;
        walk->Authored = authored;
        walk->CurveCount = request.Groom->GetCurveCount();
        walk->PointCount = request.Groom->GetPointCount();
        walk->UsedTick = m_CacheTick;
        return walk;
    }

    void GroomRenderPass::KeepRestWalk(const Ref<RestWalk>& walk)
    {
        // At least kRestWalksAlwaysKept, past that as many as fit
        // kRestWalkBytes, the least recently used out first.
        u64 keptBytes = walk->Bytes();
        for (const Ref<RestWalk>& kept : m_RestWalks)
        {
            keptBytes += kept->Bytes();
        }
        while (m_RestWalks.Num() >= kRestWalksAlwaysKept && keptBytes > kRestWalkBytes)
        {
            i32 oldest = 0;
            for (i32 i = 1; i < m_RestWalks.Num(); ++i)
            {
                if (m_RestWalks[i]->UsedTick < m_RestWalks[oldest]->UsedTick)
                {
                    oldest = i;
                }
            }
            keptBytes -= m_RestWalks[oldest]->Bytes();
            OLO_CORE_TRACE("GroomRenderPass: a kept rest walk ({} strands, {:.1f} MiB) is let go for the walks' "
                           "{} MiB bound",
                           m_RestWalks[oldest]->MaxStrands,
                           static_cast<f64>(m_RestWalks[oldest]->Bytes()) / (1024.0 * 1024.0),
                           kRestWalkBytes / (1024ull * 1024ull));
            m_RestWalks.RemoveAt(oldest);
        }
        m_RestWalks.Add(walk);
    }

    GroomRenderPass::RestWalk& GroomRenderPass::AcquireRestWalk(const GroomStrandRequest& request,
                                                                const GroomCoatContext& coat)
    {
        m_RestWalkUsedTick = m_CacheTick;
        const bool authored = coat.IsActive();
        if (RestWalk* found = FindRestWalk(request, authored))
        {
            found->UsedTick = m_CacheTick;
            ++m_Stats.CoatShadow.RestWalksReused;
            return *found;
        }
        Ref<RestWalk> walk = MakeRestWalk(request, authored);
        {
            OLO_PERF_SCOPE_AUTO("Groom::CoatRestWalk");
            // The same walk a worker makes for a coat changing tier (#1895).
            const auto walkStart = std::chrono::steady_clock::now();
            WalkGroomRestCoat(*request.Groom, request.Build, &coat, m_RestCentrelines, m_CoatSegments, walk->Segments);
            OLO_CORE_TRACE("GroomRenderPass: walked a coat at rest on the main thread ({} strands, {} segments) in "
                           "{:.1f} ms",
                           request.Build.MaxStrands, walk->Segments.Num(),
                           static_cast<f64>(MicrosecondsSince(walkStart)) / 1000.0);
        }
        KeepRestWalk(walk);
        return *walk;
    }

    void GroomRenderPass::PruneRestWalks()
    {
        // A walk whose asset only this pass's walks and shared bakes still hold:
        // the asset was unloaded or reimported, the walk can never match again,
        // and holding it would keep the old curves alive. Counted per asset --
        // two walks of one asset (two budgets, two levels) are two references,
        // and testing for one kept both forever.
        std::unordered_map<const GroomAsset*, u32> held;
        for (const Ref<RestWalk>& walk : m_RestWalks)
        {
            if (walk->Asset)
            {
                ++held[walk->Asset.Raw()];
            }
        }
        for (const Ref<SharedCoatVolume>& shared : m_SharedCoatVolumes)
        {
            if (shared->Asset)
            {
                ++held[shared->Asset.Raw()];
            }
        }
        m_RestWalks.RemoveAll(
            [&held](const Ref<RestWalk>& walk)
            {
                if (!walk->Asset)
                {
                    return true;
                }
                const auto it = held.find(walk->Asset.Raw());
                return it != held.end() && walk->Asset->GetRefCount() <= it->second;
            });
    }

    void GroomRenderPass::PruneSharedCoatVolumes()
    {
        // Only the list's own reference left: no entry draws it.
        m_SharedCoatVolumes.RemoveAll(
            [this](const Ref<SharedCoatVolume>& shared)
            {
                if (shared->GetRefCount() > 1u)
                {
                    return false;
                }
                m_CacheBytes -= std::min(m_CacheBytes, shared->Bytes);
                return true;
            });
    }

    bool GroomRenderPass::BakeCoatVolume(CacheEntry& entry, std::span<const GroomCoatShadow::CoatSegment> segments,
                                         u32 resolution, bool ring, u32* outOccupiedVoxels,
                                         const GroomDeformationInputs* body, f32 radiusExtent,
                                         FPreparedCoatVolume* prepared)
    {
        if (prepared == nullptr && segments.empty())
        {
            return false;
        }

        // A worker's volume (#1895) is installed as binned; the body below is
        // marked into it here, as into one binned now.
        GroomCoatShadow::DensityVolume& volume = prepared != nullptr ? prepared->Volume : m_CoatVolumeScratch;
        m_BakeScratchUsedTick = m_CacheTick;
        if (prepared == nullptr)
        {
            GroomCoatShadow::DensityVolumeSettings volumeSettings;
            volumeSettings.Resolution = resolution;
            volumeSettings.RadiusExtent = radiusExtent;
            GroomCoatShadow::DensityVolumeBuildStats volumeStats;
            const auto binStart = std::chrono::steady_clock::now();
            bool binned = false;
            {
                OLO_PERF_SCOPE_AUTO("Groom::CoatBin");
                binned = GroomCoatShadow::BuildDensityVolume(segments, volumeSettings, volume, &volumeStats);
            }
            m_Stats.CoatShadow.BakeBinMicroseconds += MicrosecondsSince(binStart);
            if (!binned)
            {
                return false;
            }
            if (outOccupiedVoxels != nullptr)
            {
                *outOccupiedVoxels = volumeStats.OccupiedVoxels;
            }
        }
        else if (outOccupiedVoxels != nullptr)
        {
            *outOccupiedVoxels = prepared->OccupiedVoxels;
        }

        // THE BODY (#1533), for a rest bake over a bound surface: marked where
        // the coat is not, so the lights no shadow map answers for at the strand
        // -- a light that does not cast, the sky, the VSM -- are stopped by it.
        // A surface with no closed part says so: those lights then reach the
        // fur through the body, as they did before the body was there.
        u32 bodyVoxels = 0;
        const bool haveSurface = body != nullptr && body->Surface.IsUsable();
        const TArray<u8> nearCoat = haveSurface ? GroomCoatShadow::BodySkyCellsNearCoat(volume) : TArray<u8>{};
        const u64 bodyKey =
            haveSurface ? CoatBodyKey(volume, { nearCoat.GetData(), static_cast<sizet>(nearCoat.Num()) }, body->Surface)
                        : 0u;
        const glm::vec3 gridVoxel = volume.VoxelSize();
        const f32 voxelLength = std::min({ gridVoxel.x, gridVoxel.y, gridVoxel.z });
        glm::vec3 surfaceLo{ 0.0f };
        glm::vec3 surfaceHi{ 0.0f };
        const bool bounded = haveSurface && SurfaceBounds(body->Surface, surfaceLo, surfaceHi);
        const auto known =
            bounded ? std::ranges::find_if(m_CoatBodyBakes,
                                           [&](const CoatBodyBake& bake)
                                           {
                                               return bake.Key == bodyKey &&
                                                      GroomCoatShadow::BodyPlacementVoxels(
                                                          bake.SurfaceToGroom, body->SurfaceToGroom, surfaceLo,
                                                          surfaceHi, voxelLength) <=
                                                          GroomCoatShadow::kBodyPlacementToleranceVoxels;
                                           })
                    : m_CoatBodyBakes.end();
        if (known != m_CoatBodyBakes.end())
        {
            // The same body in the same grid, the same cells of coat around it
            // and placed within a hundredth of a voxel: the answer an earlier
            // bake marked, not 150-250 ms of marking again.
            volume.Body = known->Body;
            bodyVoxels = known->MarkedVoxels;
            known->LastUsedTick = m_CacheTick;
            m_CoatBodyUsedTick = m_CacheTick;
            ++m_Stats.CoatShadow.BodyBakesReused;
        }
        else if (haveSurface)
        {
            OLO_PERF_SCOPE_AUTO("Groom::MarkBody");
            const auto bodyStart = std::chrono::steady_clock::now();
            GroomCoatShadow::BodyVoxelStats bodyStats;
            const bool marked = GroomCoatShadow::MarkBodyInDensityVolume(volume, body->Surface, body->SurfaceToGroom,
                                                                         GroomCoatShadow::BodyVoxelSettings{},
                                                                         &bodyStats, &nearCoat);
            const u64 bodyMicroseconds = MicrosecondsSince(bodyStart);
            m_Stats.CoatShadow.BakeBodyMicroseconds += bodyMicroseconds;
            if (marked)
            {
                bodyVoxels = bodyStats.MarkedVoxels;
                OLO_CORE_INFO("GroomRenderPass: the coat volume holds its body, {} voxels ({} full) from {} closed of "
                              "{} parts ({} open skipped, {} odd sub-columns) in {:.1f} ms: raster {:.1f}, sky {:.1f} "
                              "({} of {} cells), fill {:.1f}",
                              bodyStats.MarkedVoxels, bodyStats.FullVoxels, bodyStats.ClosedComponents,
                              bodyStats.Components, bodyStats.OpenComponents, bodyStats.OddColumns,
                              static_cast<f64>(bodyMicroseconds) / 1000.0,
                              static_cast<f64>(bodyStats.RasterMicroseconds) / 1000.0,
                              static_cast<f64>(bodyStats.SkyMicroseconds) / 1000.0, bodyStats.SkyCellsOutside,
                              bodyStats.SkyCells, static_cast<f64>(bodyStats.FillMicroseconds) / 1000.0);
                // At least kCoatBodyBakesAlwaysKept, as before (#1559), and past
                // that as many as fit kCoatBodyBakeBytes (#1646), the oldest out
                // first: a herd's bodies are small grids that four evicted before
                // their next use, and a dog's tiers are large ones that a byte
                // bound alone would evict before the dog came back.
                const auto bakeBytes = [](const CoatBodyBake& bake)
                { return static_cast<u64>(bake.Body.size()) * sizeof(glm::u8vec4); };
                u64 keptBytes = static_cast<u64>(volume.Body.size()) * sizeof(glm::u8vec4);
                for (const CoatBodyBake& bake : m_CoatBodyBakes)
                {
                    keptBytes += bakeBytes(bake);
                }
                while (m_CoatBodyBakes.size() >= kCoatBodyBakesAlwaysKept && keptBytes > kCoatBodyBakeBytes)
                {
                    const auto oldest = std::ranges::min_element(m_CoatBodyBakes, {}, &CoatBodyBake::LastUsedTick);
                    keptBytes -= bakeBytes(*oldest);
                    m_CoatBodyBakes.erase(oldest);
                }
                m_CoatBodyBakes.push_back({ bodyKey, body->SurfaceToGroom, volume.Body, bodyVoxels, m_CacheTick });
                m_CoatBodyUsedTick = m_CacheTick;
            }
            else
            {
                OLO_CORE_WARN("GroomRenderPass: the coat's bound surface has no closed part the volume can hold ({} "
                              "parts, {} open, {} voxels past the floor): lights that do not cast, the sky and the "
                              "VSM reach this fur through its body",
                              bodyStats.Components, bodyStats.OpenComponents, bodyStats.MarkedVoxels);
            }
        }

        // THE BODY'S OWN TEXTURE (#1533): RGBA8 on the coat's grid (occupancy
        // and the sky it leaves), made new at every bake that marks one -- a
        // rest bake, made once per resolution --
        // so no recording still to be submitted can see it rewritten; the one
        // it replaces outlives its frames in the deferred deletion, as a ring
        // slot's does. A body whose texture cannot be made is no body, said
        // loudly: those lights then reach the fur through it.
        Ref<Texture3D> bodyTexture;
        if (bodyVoxels > 0u)
        {
            Texture3DSpecification bodySpec;
            bodySpec.Width = static_cast<u32>(volume.Dimensions.x);
            bodySpec.Height = static_cast<u32>(volume.Dimensions.y);
            bodySpec.Depth = static_cast<u32>(volume.Dimensions.z);
            bodySpec.Format = Texture3DFormat::RGBA8;
            bodySpec.Repeat = false; // clamped: the box's edge voxels hold no body
            bodyTexture = Texture3D::Create(bodySpec);
            if (bodyTexture)
            {
                const auto bodyUploadStart = std::chrono::steady_clock::now();
                const bool bodyUploaded =
                    bodyTexture->SetData(volume.Body.data(), static_cast<u32>(volume.Body.size() * sizeof(glm::u8vec4)));
                m_Stats.CoatShadow.BakeUploadMicroseconds += MicrosecondsSince(bodyUploadStart);
                // An unwritten body is no bake: the coat keeps the volume it
                // holds, its keys and any shared bake unchanged, and asks again
                // (SetData has said why).
                if (!bodyUploaded)
                {
                    return false;
                }
            }
            else
            {
                OLO_CORE_ERROR("GroomRenderPass: the coat's body texture ({} x {} x {} RGBA8) could not be made: lights "
                               "that do not cast, the sky and the VSM reach this fur through its body",
                               bodySpec.Width, bodySpec.Height, bodySpec.Depth);
                bodyVoxels = 0;
            }
        }

        // ONE RGBA texture: xyz = mean fibre direction * coherence,
        // w = areal density. Packed rather than two textures because the
        // march is a per-fragment hot loop and two fetches per step
        // would double its bandwidth — and because the sampler
        // namespace had exactly one index left.
        //
        // RGBA16F, half the bytes of the RGBA32F it was until #1445 fixed the
        // GL backend's half-float upload. The direction is in [-1, 1] and the
        // density is a fibre area per volume, a few hundred at most on every
        // coat measured; a volume whose density would overflow a half keeps
        // the RGBA32F path rather than uploading infinities.
        bool half = false;
        const void* texels = nullptr;
        sizet texelBytes = 0;
        if (prepared != nullptr)
        {
            // Packed on the worker, by the same function.
            half = prepared->Half;
            texels = prepared->Texels();
            texelBytes = prepared->TexelBytes();
        }
        else
        {
            const auto packStart = std::chrono::steady_clock::now();
            {
                // The scope ends with the packing: the texture's creation and upload
                // below are the upload stage's, not the pack's, in the CPU scope ring.
                OLO_PERF_SCOPE_AUTO("Groom::CoatPack");
                half = PackGroomCoatVolume(volume, m_CoatPackHalf, m_CoatPackFloat);
            }
            texels = half ? static_cast<const void*>(m_CoatPackHalf.data())
                          : static_cast<const void*>(m_CoatPackFloat.data());
            texelBytes = half ? m_CoatPackHalf.size() * sizeof(u16) : m_CoatPackFloat.size() * sizeof(f32);
            m_Stats.CoatShadow.BakePackMicroseconds += MicrosecondsSince(packStart);
        }

        Texture3DSpecification spec;
        spec.Width = static_cast<u32>(volume.Dimensions.x);
        spec.Height = static_cast<u32>(volume.Dimensions.y);
        spec.Depth = static_cast<u32>(volume.Dimensions.z);
        spec.Format = half ? Texture3DFormat::RGBA16F : Texture3DFormat::RGBA32F;
        // CLAMP, never repeat. A march that leaves the box must read the
        // empty boundary voxel, not wrap round to the other side of the
        // animal — and the bake pads its bounds precisely so those
        // boundary voxels are empty.
        spec.Repeat = false;

        // ── The ring (#1445) ───────────────────────────────────────────
        //
        // A RING SLOT IS REWRITTEN IN PLACE only when no recording still to be
        // submitted can read it: never one a draw bound in this FRAME or the
        // one before. Counted in frames, not in this pass's ticks, because the
        // pass executes once per camera and every camera's draws in one frame
        // share one submission. Everything bound before that is submitted, and
        // both backends order an upload after the reads already submitted --
        // GL by its own rules, Vulkan because the upload is recorded on the
        // frame's command buffer after the draws already recorded (#1594), or
        // outside a frame is a one-shot on the same queue whose barrier's
        // first scope is everything submitted before it. The bake's dimensions move with the pose, so a slot whose
        // texture is the wrong size or format gets a new texture instead, and
        // the old one's Ref is dropped into the deferred deletion as before.
        const u32 frame = m_FrameState.FrameIndex;
        const auto readable = [frame](const CacheEntry::CoatVolumeSlot& slot)
        { return slot.Bound && frame - slot.LastBoundFrame <= 1u; };
        const auto fits = [&spec](const CacheEntry::CoatVolumeSlot& slot)
        {
            if (!slot.Texture)
            {
                return false;
            }
            const Texture3DSpecification& have = slot.Texture->GetSpecification();
            return have.Width == spec.Width && have.Height == spec.Height && have.Depth == spec.Depth &&
                   have.Format == spec.Format;
        };
        // A SLOT A BORROWER HOLDS (#1895) is never rewritten in place, however
        // long since it was bound: the borrower draws it with the bounds it
        // copied from that bake and would read the new texels with them. A new
        // texture into the slot is safe -- the borrower keeps its own Ref, and
        // adopts it once its lender no longer holds it. Scanned only when a
        // bake installs, a few a frame at most.
        const auto lent = [this](const CacheEntry::CoatVolumeSlot& slot)
        {
            if (!slot.Texture)
            {
                return false;
            }
            for (const auto& [otherKey, other] : m_Cache)
            {
                if (other.CoatBorrowed && other.CoatLenderKey != 0u && other.CoatVolume == slot.Texture)
                {
                    return true;
                }
            }
            return false;
        };
        u32 target = kCoatVolumeRing;
        for (u32 i = 0; i < kCoatVolumeRing && target == kCoatVolumeRing; ++i)
        {
            if (!readable(entry.CoatRing[i]) && !lent(entry.CoatRing[i]) && fits(entry.CoatRing[i]))
            {
                target = i;
            }
        }
        const bool inPlace = target != kCoatVolumeRing;
        if (!inPlace)
        {
            // An unreadable slot to replace, the least recently bound first;
            // failing that (every slot bound in the last two ticks, which one
            // camera rebaking once a frame cannot cause) the least recently
            // bound of all. Replacing a texture is always safe: the old one
            // outlives its frames in the deferred deletion.
            const auto leastRecentlyBound = [&](bool unreadableOnly)
            {
                u32 pick = kCoatVolumeRing;
                u64 oldest = std::numeric_limits<u64>::max();
                for (u32 i = 0; i < kCoatVolumeRing; ++i)
                {
                    const CacheEntry::CoatVolumeSlot& candidate = entry.CoatRing[i];
                    // Unsigned distance, so the wrapped frame counter orders
                    // correctly across its wrap.
                    const u64 age = candidate.Bound ? ~static_cast<u64>(frame - candidate.LastBoundFrame) : 0u;
                    if ((!unreadableOnly || !readable(candidate)) && (pick == kCoatVolumeRing || age < oldest))
                    {
                        pick = i;
                        oldest = age;
                    }
                }
                return pick;
            };
            target = leastRecentlyBound(true);
            if (target == kCoatVolumeRing)
            {
                target = leastRecentlyBound(false);
            }
        }

        const auto uploadStart = std::chrono::steady_clock::now();
        CacheEntry::CoatVolumeSlot& slot = entry.CoatRing[target];
        // A FAILED UPLOAD IS NO BAKE: the entry keeps the volume it holds, its
        // keys, its ring and any shared bake, and the caller records nothing
        // and publishes nothing. A new texture goes into its slot only once it
        // holds the bake; an in-place rewrite that fails wrote nothing (both
        // backends refuse before writing), so the slot keeps its old texels.
        if (!inPlace)
        {
            Ref<Texture3D> texture = Texture3D::Create(spec);
            if (!texture || !texture->SetData(texels, static_cast<u32>(texelBytes)))
            {
                m_Stats.CoatShadow.BakeUploadMicroseconds += MicrosecondsSince(uploadStart);
                return false;
            }
            slot.Texture = texture;
            slot.Bound = false;
        }
        else if (!slot.Texture->SetData(texels, static_cast<u32>(texelBytes)))
        {
            m_Stats.CoatShadow.BakeUploadMicroseconds += MicrosecondsSince(uploadStart);
            return false;
        }
        m_Stats.CoatShadow.BakeUploadMicroseconds += MicrosecondsSince(uploadStart);

        entry.CoatSlot = target;
        entry.CoatVolume = slot.Texture;
        // The coat's own volume now: a shared bake it drew (#1594) is let go.
        // A rest bake is published as a new shared one by the caller.
        entry.CoatShared = nullptr;
        // A coat that does not rebake as it moves (a static coat, rebuilt only
        // on a LOD or authoring change) keeps ONE volume: the others are
        // dropped into the deferred deletion, which outlives their frames.
        if (!ring)
        {
            for (u32 i = 0; i < kCoatVolumeRing; ++i)
            {
                if (i != target)
                {
                    entry.CoatRing[i] = {};
                }
            }
        }
        entry.CoatBoundsMin = volume.BoundsMin;
        entry.CoatBoundsMax = volume.BoundsMax;
        entry.CoatResolution = resolution;
        entry.CoatBody = bodyTexture;
        entry.CoatBodyVoxels = bodyVoxels;
        entry.CoatBakedWithSurface = haveSurface;
        // The REAL voxel size, carried rather than re-derived. The
        // grid's dimensions differ per axis (only the longest gets
        // `resolution`), so extent/resolution is the voxel size on
        // that axis alone -- on a flat coat it comes out several
        // times too fine, the march hits its step cap, and what
        // ships is a one-voxel march rather than the measured
        // three-voxel one.
        const glm::vec3 voxelSize = volume.VoxelSize();
        entry.CoatVoxelSize = std::min({ voxelSize.x, voxelSize.y, voxelSize.z });
        // EVERY slot's bytes, because every slot is resident: the old bytes
        // come off before the new ones go on, or a resolution change leaks
        // the difference.
        u64 ringBytes = 0;
        for (const CacheEntry::CoatVolumeSlot& held : entry.CoatRing)
        {
            if (held.Texture)
            {
                const Texture3DSpecification& heldSpec = held.Texture->GetSpecification();
                const u64 texelBytes = heldSpec.Format == Texture3DFormat::RGBA16F   ? 8ull
                                       : heldSpec.Format == Texture3DFormat::RGBA32F ? 16ull
                                                                                     : 4ull; // R32F, RGBA8
                ringBytes += static_cast<u64>(heldSpec.Width) * heldSpec.Height * heldSpec.Depth * texelBytes;
            }
        }
        if (entry.CoatBody)
        {
            const Texture3DSpecification& bodySpec = entry.CoatBody->GetSpecification();
            ringBytes += static_cast<u64>(bodySpec.Width) * bodySpec.Height * bodySpec.Depth * 4ull; // RGBA8
        }
        m_CacheBytes -= std::min(m_CacheBytes, entry.CoatBytes);
        entry.CoatBytes = ringBytes;
        m_CacheBytes += entry.CoatBytes;
        entry.CoatBuiltTick = m_CacheTick;
        return true;
    }

    u64 GroomRenderPass::CoatTicket(const GroomStrandRequest& request, const CacheEntry& entry) const
    {
        return request.EntityID >= 0 ? ((static_cast<u64>(static_cast<u32>(request.EntityID)) << 32u) ^
                                        (static_cast<u64>(request.Handle) * 0x9E3779B97F4A7C15ull) ^ 0x1594ull)
                                     : CacheKey(request, entry.GpuDeformed) ^ 0x1594ull;
    }

    GroomRenderPass::CoatLodChoice GroomRenderPass::ChooseCoatLod(const GroomStrandRequest& request,
                                                                  const CacheEntry& entry) const
    {
        f32 pixelSize = request.CoatLod.PixelSizeForLod0;
        if (entry.CoatBoundsMax.x > entry.CoatBoundsMin.x)
        {
            const glm::vec3 objectCentre = (entry.CoatBoundsMin + entry.CoatBoundsMax) * 0.5f;
            const glm::vec3 worldCentre = glm::vec3(request.Transform * glm::vec4(objectCentre, 1.0f));
            // The radius has to be in WORLD units, because the distance below
            // is. The bounds are OBJECT space, so the transform's scale has to
            // come with them: without it a groom authored at scale 10 reads as
            // a tenth of its apparent size and drops to the coarsest LOD — or
            // straight through the floor into a counted fallback — while
            // filling the screen.
            const f32 transformScale = (glm::length(glm::vec3(request.Transform[0])) +
                                        glm::length(glm::vec3(request.Transform[1])) +
                                        glm::length(glm::vec3(request.Transform[2]))) /
                                       3.0f;
            const f32 radius = glm::length(entry.CoatBoundsMax - entry.CoatBoundsMin) * 0.5f * transformScale;
            const f32 distance = glm::length(worldCentre - Renderer3D::GetCullViewPosition());
            const glm::mat4& projection = Renderer3D::GetCullProjectionMatrix();
            // abs(): Vulkan's clip space has +Y down, so the engine uploads a
            // projection whose [1][1] is negative there. The sign is a clip
            // convention and the MAGNITUDE is what a scale is asking for — the
            // same trap, invisible on OpenGL and silent on Vulkan, that
            // groom-strand-visibility.md gives its own heading to.
            const f32 cotHalfFov = std::abs(projection[1][1]);
            const f32 viewportHeight =
                static_cast<f32>(m_SceneFramebuffer ? m_SceneFramebuffer->GetSpecification().Height : 1080u);
            if (distance > 1.0e-4f && std::isfinite(radius) && std::isfinite(cotHalfFov))
            {
                pixelSize = (2.0f * radius) * cotHalfFov * viewportHeight * 0.5f / distance;
            }
        }

        // BIASED BY THE REPRESENTATION LOD'S SHADOW STEP (#1252). Added to the
        // coat policy's own answer rather than replacing it, so the two remain
        // separable: GroomCoatShadowComponent still decides what resolution a
        // coat deserves at a size, and GroomLodComponent decides how much
        // further down that ladder distance pushes it. Clamped to the coat
        // policy's MaxLodSteps because that is what CoatLodResolution honours
        // anyway -- a step past it would report a LOD the bake never used.
        //
        // This is the third and last of criterion 3's independent axes, and it
        // is the one that is a BIAS rather than a budget because a shadow
        // volume spends a resolution, not a count.
        const u32 requested = std::min(GroomCoatShadow::SelectCoatLodStep(request.CoatLod, pixelSize) +
                                           request.Lod.ShadowStep,
                                       request.CoatLod.MaxLodSteps);
        const u32 stableFrames = requested == entry.CoatRequestedLodStep ? entry.CoatLodStableFrames + 1u : 0u;
        // Three frames, so a coat sitting exactly on a LOD boundary cannot
        // rebuild its representation every frame. Refining is immediate; only
        // coarsening waits. GroomCoatShadowLod.AnOscillatingRequestCannotRebuildEveryFrame
        // is the case that pins the behaviour.
        const u32 lodStep =
            GroomCoatShadow::ApplyCoatLodHysteresis(entry.CoatLodStep, requested, stableFrames, 3u);
        const u32 resolution = GroomCoatShadow::CoatLodResolution(request.CoatLod, lodStep);
        return { requested, stableFrames, lodStep, resolution };
    }

    // Rebuilds this coat's density volume when the resident bake is not the one
    // the frame wants, and reports what the coat actually gets.
    //
    // THE BAKE IS IN GROOM OBJECT SPACE. A coat that merely MOVES rigidly
    // therefore reuses it, which is why an animated light or a moving entity
    // costs zero rebuilds. What does invalidate it is a change of RESOLUTION
    // (the shadow LOD), of the geometry itself, and -- for a coat bound to an
    // animating body (#1426) -- the drawn strands drifting past the rebake
    // bound in that same object space.
    GroomCoatShadowDecision GroomRenderPass::AcquireCoatVolume(const GroomStrandRequest& request, CacheEntry& entry,
                                                               u32& residentVolumes,
                                                               std::span<const GroomCoatShadow::CoatSegment> drawnPose,
                                                               bool bakeAtRest)
    {
        // Named in the CPU scope ring (#1594): a coat volume rebuilt, and a body
        // marked into it, are main-thread work that lands in one frame.
        OLO_PERF_SCOPE_AUTO("Groom::CoatVolume");
        GroomCoatShadowInputs inputs;
        inputs.Requested = request.CoatShadow;
        inputs.SegmentCount = entry.Stats.SegmentCount;
        // Both volume modes need a 3D texture; the RHI exposes no capability
        // query for one, and every backend the engine ships can create one, so
        // this is true rather than assumed-true. If a backend ever cannot, this
        // is the single place that has to learn about it, and the reason it
        // would report is already written.
        inputs.VolumeTexturesSupported = true;
        // A density volume is light-independent, so it needs no directional
        // light. Only a deep opacity map would, and that mode is measured
        // rather than shipped.
        inputs.HasDirectionalLight = true;
        inputs.MinResolution = request.CoatLod.MinResolution;

        // Refused before the bake, not after: the bake does not branch on the
        // mode, so building here and refusing later would spend a volume's
        // memory and build time on a draw that will render unshadowed.
        if (!GroomCoatShadowModeIsImplemented(request.CoatShadow))
        {
            ReleaseCoatVolume(entry, m_CacheBytes);
            inputs.ResolvedResolution = request.CoatLod.BaseResolution;
            inputs.RepresentationReady = false;
            inputs.GrantedSlot = kNoGroomCoatShadowSlot;
            return SelectGroomCoatShadow(inputs);
        }

        // A BOUND GROOM IS BAKED FROM THE POSE IT IS DRAWN AT (#1426), never
        // from the asset's rest curves: a rest-pose volume on an animating body
        // is a bind-pose shadow carried around the coat, which reads as a
        // shading bug. The drawn vertices are in groom object space with the
        // deformation already applied, and they reach the screen through the
        // same model matrix the march inverts -- so a volume baked from them is
        // in the space the shader looks it up in, with no change on the GPU.
        //
        // What is still refused is a deformed groom whose drawn pose is NOT in
        // hand, and that has its own reason rather than being assumed away.
        // A coat BAKED AT REST (#1533) is baked like an undeformed one -- from
        // its rest curves, once -- because its draw looks the volume up at each
        // fragment's bind point: it needs no drawn pose and never drifts.
        inputs.GroomIsDeformed = IsDeformed(request) && !bakeAtRest;
        inputs.DeformedPoseAvailable = !drawnPose.empty();
        if (inputs.GroomIsDeformed && !inputs.DeformedPoseAvailable &&
            request.CoatShadow != GroomCoatShadowTechnique::None)
        {
            ReleaseCoatVolume(entry, m_CacheBytes);
            inputs.ResolvedResolution = request.CoatLod.BaseResolution;
            inputs.RepresentationReady = false;
            inputs.GrantedSlot = kNoGroomCoatShadowSlot;
            return SelectGroomCoatShadow(inputs);
        }

        if (request.CoatShadow == GroomCoatShadowTechnique::None)
        {
            // Nothing to do, and NOT a fallback: a coat that never asked must
            // not be counted as a failure, or the counter that explains a
            // missing shadow is saturated by coats working exactly as authored.
            // A volume a coat STOPPED asking for is given back (#1533): it
            // serves no draw, and kept it held every ring slot in the cache --
            // counted, so nothing leaked, but held -- until the coat itself
            // was evicted. Asking again bakes again, as a first request does.
            ReleaseCoatVolume(entry, m_CacheBytes);
            // And the bake its next tier change would have drawn (#1895): held
            // there, the volume it gave back stayed resident.
            m_CoatDonors.erase(CoatTicket(request, entry));
            entry.CoatRequestedLodStep = 0;
            entry.CoatLodStableFrames = 0;
            inputs.ResolvedResolution = request.CoatLod.BaseResolution;
            inputs.RepresentationReady = false;
            inputs.GrantedSlot = kNoGroomCoatShadowSlot;
            return SelectGroomCoatShadow(inputs);
        }

        // ── The shadow LOD, with hysteresis ─────────────────────────────
        //
        // The apparent size comes from the CULL view rather than the render
        // view, which is what every other LOD in this engine uses (issue #726)
        // so that a frozen cut keeps its LODs.
        const CoatLodChoice lod = ChooseCoatLod(request, entry);
        entry.CoatLodStableFrames = lod.StableFrames;
        entry.CoatRequestedLodStep = lod.Requested;
        const u32 lodStep = lod.LodStep;
        const u32 resolution = lod.Resolution;
        inputs.ResolvedResolution = resolution;
        if (entry.CoatShared)
        {
            // Drawn this frame: a reclaim must not free it under the draw.
            entry.CoatShared->UsedTick = m_CacheTick;
        }

        // WHICH SOURCE THE RESIDENT BAKE CAME FROM must match the one this
        // frame needs, stated by CoatBakedFromPose rather than inferred from
        // the snapshot being empty -- a malformed stream can capture an empty
        // snapshot, and a pose bake read as a rest bake would be rebuilt every
        // frame and never reported ready. A mismatch is rebuilt rather than
        // sampled, because a rest volume under a posed coat is exactly the
        // failure this slice removes.
        const bool deformed = inputs.GroomIsDeformed;
        // And, for a pose bake, the SUBSET it was baked from (#1445): a stride
        // change is a different segment set, so it is a rebuild, not drift --
        // which also keeps a coat whose drift rebake is switched off shadowed
        // across the one stride change its first full bake makes.
        // And the FULL pose it was subset from: a topology change (another
        // strand budget or level under one entry) is a different segment set
        // whose subsets cannot be paired, so it is a rebuild, not drift.
        const bool sameFullPose = !deformed || entry.CoatBakedFullSegments == entry.CoatFullPoseSegments;
        const bool bakeSourceMatches = entry.CoatBakedFromPose == deformed &&
                                       (!deformed || (entry.CoatBakedStride == entry.CoatPoseStride && sameFullPose));

        // ── The drift bound (#1426) ──────────────────────────────────
        //
        // How far the drawn coat has moved since the resident volume was
        // baked, in that volume's voxels. The rebake is keyed on THIS rather
        // than on a frame count: it bounds the shadow's error directly, and it
        // costs nothing while the body is still. See CoatRebakePolicy.
        // Measured across a stride change too (#1594): a coat whose rebuild the
        // budget defers keeps drawing its volume, and the stale bound below has
        // to know how far it has fallen behind.
        f32 driftVoxels = 0.0f;
        if (deformed && entry.CoatVolume && entry.CoatBakedFromPose && sameFullPose)
        {
            const auto driftStart = std::chrono::steady_clock::now();
            driftVoxels = GroomCoatShadow::CoatDriftInVoxels(
                GroomCoatShadow::MaxCoatPoseDriftAcrossStrides(entry.CoatBakedPose, entry.CoatBakedStride, drawnPose,
                                                               entry.CoatPoseStride),
                entry.CoatVoxelSize);
            m_Stats.CoatShadow.DriftMicroseconds += MicrosecondsSince(driftStart);
        }
        const bool poseMoved = deformed && GroomCoatShadow::CoatRebakeIsDue(driftVoxels, m_CoatRebakePolicy);
        if (!poseMoved)
        {
            // Not waiting on drift (#1818): a later wait starts its settle count afresh.
            entry.CoatSettle.Reset();
        }

        // WIDTH SCALE IS PART OF THE BAKE, so it has to be part of what
        // invalidates it: it multiplies the cooked diameters and therefore the
        // areal density the volume stores. Without it, dragging Width Scale in
        // the inspector changes every ribbon on screen and leaves the shadow
        // describing the coat's previous thickness.
        // And an un-posed bake is the drawn walk at rest, which the coat
        // authoring shapes: re-authoring the coat is a different volume.
        const bool coatChanged = !deformed && entry.CoatBakedCoatDigest != request.Build.CoatDigest;
        // A rest bake marks the body it grows on (#1533); one made before the
        // bound surface arrived is made again once it has.
        // Over the body AT REST (CoatRestBody): a morph rewrites the bound
        // surface's positions in place, and a rest bake marks the unmorphed one.
        GroomDeformationInputs restBodyInputs;
        const GroomDeformationInputs* restBody = nullptr;
        if (!deformed && request.GpuRootInputs.Surface.IsUsable())
        {
            restBodyInputs = request.GpuRootInputs;
            if (request.CoatRestBody.IsUsable())
            {
                restBodyInputs.Surface = request.CoatRestBody;
            }
            restBody = &restBodyInputs;
        }
        const bool bodyArrived = restBody != nullptr && !entry.CoatBakedWithSurface;
        // A rest bake took its subset at the policy's segments-per-voxel floor
        // when it was made; a policy change is another bake, as a width scale is.
        const u32 perVoxelBits = std::bit_cast<u32>(m_CoatRebakePolicy.BakeSegmentsPerOccupiedVoxel);
        const bool policyChanged = !deformed && entry.CoatVolume && entry.CoatBakedPerVoxelBits != perVoxelBits;
        const bool needsRebuild = !entry.CoatVolume || !bakeSourceMatches || entry.CoatResolution != resolution ||
                                  entry.CoatLodStep != lodStep ||
                                  !Math::BitwiseEqual(entry.CoatWidthScale, request.WidthScale) || poseMoved ||
                                  coatChanged || bodyArrived || policyChanged || entry.CoatBorrowed;
        const bool aboveFloor = resolution >= request.CoatLod.MinResolution;

        // ── One rest bake for every coat that would bake it (#1594) ──────
        //
        // A coat baked at rest reads only its asset, build, width scale,
        // resolution and body (SharedCoatVolumeKey), so a herd's coats at one
        // coat-LOD step all bake the same volume -- and a camera cut used to
        // rebuild ~44 of them in one frame. The first bakes it; the rest take
        // it. A pose bake is the coat's own pose and is never shared.
        const bool shareable = bakeAtRest && !deformed;
        // The coat's ticket in the rebuild budget below: its own, not the
        // bake's -- the entity and its asset, never the geometry cache key,
        // which a strand-to-card hand-over or a streamed level changes -- so a
        // coat keeps its place in the queue when its step or tier changes
        // while it waits. A request with no entity (a preview) falls back to
        // the cache key.
        const u64 ticket = CoatTicket(request, entry);
        SharedCoatVolumeKey shareKey;
        bool attached = false;
        if (needsRebuild && shareable && aboveFloor)
        {
            shareKey = MakeSharedCoatVolumeKey(request, entry, resolution, restBody);
            if (const Ref<SharedCoatVolume> shared = FindSharedCoatVolume(shareKey, restBody))
            {
                AttachSharedCoatVolume(entry, shared, residentVolumes);
                // This tier's own bake, a herd mate's: no longer borrowed (#1895).
                entry.CoatBorrowed = false;
                entry.CoatLenderKey = 0;
                // Waiting for a bake of its own, it no longer needs one.
                m_CoatRebuildBudget.Withdraw(ticket);
                entry.CoatLodStep = lodStep;
                entry.CoatWidthScale = request.WidthScale;
                entry.CoatBakedPerVoxelBits = perVoxelBits;
                entry.CoatBakedCoatDigest = request.Build.CoatDigest;
                entry.CoatMode = request.CoatShadow;
                ++m_Stats.CoatShadow.SharedBakesReused;
                attached = true;
            }
        }

        // ── The per-frame rebuild budget (#1594) ─────────────────────────
        //
        // A bake this frame needs one of CoatRebakePolicy::MaxRebuildsPerFrame
        // tickets, the oldest deferred coats served first. One ticket per
        // COAT, its place kept across a step change; a herd mate that takes
        // the shared bake another made leaves the queue. Asked before the slot
        // below, so a deferred newcomer reclaims no
        // other coat's volume for a bake it will not make.
        //
        // A REBAKE DUE ON DRIFT IS NEVER DEFERRED BY THE COUNT. Deferred in
        // the count queue, a moving coat waited behind other coats' rebuilds
        // with no bound on its lag: three walking coats under a budget of two
        // drew volumes 1.8 voxels behind their pose and went stale and
        // unshadowed on some frames (TheMovingCoatShadowFollowsTheWalk). So a
        // drift rebake is forced past the count: counted, and spending the
        // budget the frame's other rebuilds would take. What the count defers
        // is a resolution or source change -- a camera cut's, an arrival's --
        // whose waiting volume is still within the drift bound of its pose.
        //
        // BUT IT IS PACED BY COST (#1818). The drift bound paces a fox's 3 ms
        // bake; it does not pace a 1.7 M-segment head of hair whose drift
        // crosses 0.5 voxel every frame or two, which was one 115 ms bake per
        // frame. A drift rebake priced (by its coat's last bake) past what the
        // frame's bake budget has left WAITS while its drift is within the
        // stale bound -- the shadow lags at most StaleDriftVoxels and is exact
        // again once still -- and is forced past it, over budget, counted.
        // The drift it carries is counted too: no silent lag.
        // A width scale that is not a positive finite number bakes nothing
        // (the bake below refuses it), so it asks for no ticket: asking, it
        // took one of the frame's few every frame and baked nothing.
        const bool bakeableWidth = std::isfinite(request.WidthScale) && request.WidthScale > 0.0f;
        const bool wantsBake = needsRebuild && !attached && aboveFloor && bakeableWidth;
        bool deferred = false;
        bool settleGranted = false;

        // ── A tier change's rest bake, on a worker (#1895) ────────────────
        //
        // A coat baked at rest that changes tier has a new entry and no volume
        // of its own, and baking it here was 83-152 ms of the frame the tier
        // first drew. While the coat's previous tier's shared bake is still
        // held (m_CoatDonors), the entry draws that -- the same coat at rest,
        // a little denser or sparser -- and a worker walks, bins and packs
        // this tier's. The frame it lands marks the body (cached per body),
        // uploads and publishes it, and herd mates take it from there. A coat
        // with no previous bake (an arrival) bakes here, as before; so does
        // one the worker failed, said.
        bool onWorker = false;
        FPreparedCoatVolume* preparedVolume = nullptr;
        Ref<FPreparedCoatVolume> preparedHold; // keeps preparedVolume alive while it is read
        Ref<RestWalk> preparedWalk;
        u64 preparationKey = 0;
        u64 installMicroseconds = 0; // the bake's main-thread time, when it installs one
        // A pose bake too (#1895's measured case: the horses bake from their
        // pose): its first bake on a new tier, from the pose drawn this frame.
        const bool poseBakeable = deformed && !drawnPose.empty();
        if (wantsBake && (shareable || poseBakeable))
        {
            const u64 ownKey = CacheKey(request, entry.GpuDeformed);
            CacheEntry* lender = entry.CoatBorrowed ? nullptr : FindCoatDonor(request, ticket, ownKey, deformed);
            preparationKey = shareable ? CoatPreparationKey(shareKey)
                                       : PoseCoatPreparationKey(ownKey, resolution, request.WidthScale,
                                                                entry.CoatPoseStride);
            auto preparation = m_CoatPreparations.find(preparationKey);
            // A pose bake made under another binding object with the same handle
            // (a reload): nothing of it is installed; dropped, and baked again. A
            // rest bake records none -- herd mates on other bodies share it.
            if (preparation != m_CoatPreparations.end() && preparation->second.Binding != nullptr &&
                preparation->second.Binding != request.Binding.Raw())
            {
                const u64 load = CoatPreparationLoadKey(preparationKey);
                if (m_StreamingLoads.IsPending(load))
                {
                    (void)m_StreamingLoads.Cancel(load);
                }
                preparation->second.Prepared = nullptr;
                m_StreamingLoads.ReleaseStaging(std::exchange(preparation->second.StagingTicket, 0u));
                m_StreamingLoads.ClearFailure(load);
                m_CoatPreparations.erase(preparation);
                preparation = m_CoatPreparations.end();
            }
            // Decided in one pure function (GroomPreparationDecision.h), which
            // GroomPreparationDecisionTest pins on the CPU.
            GroomCoatPreparationState state;
            state.OnWorker = m_RestPreparationOnWorker;
            state.WorkerCanBake = true;
            state.HasOwnVolume = entry.CoatVolume != nullptr && !entry.CoatBorrowed;
            // The previous tier's bake of THIS asset and kind (FindCoatDonor): a
            // reload under the same handle lends nothing baked from other curves.
            state.HasPreviousVolume = entry.CoatBorrowed || lender != nullptr;
            state.PreparationExists = preparation != m_CoatPreparations.end();
            state.PreparationFailed = state.PreparationExists && preparation->second.Failed;
            state.PreparationLanded = state.PreparationExists && preparation->second.Prepared;
            state.InstallGranted = m_CoatInstallsThisFrame < kCoatInstallsPerFrame;
            state.InFlight = CoatPreparationsInFlight();
            state.InFlightCap = kCoatPreparationsInFlight;
            if (state.PreparationExists)
            {
                preparation->second.LastWanted = m_RestResolveTick;
            }
            switch (DecideGroomCoatPreparation(state))
            {
                case GroomCoatPreparationAction::BakeHere:
                    break; // an arrival, a coat with a volume of its own, or one the worker failed
                case GroomCoatPreparationAction::InstallNow:
                    // Landed: installed below, one a frame (counted where it
                    // installs, so a refused one leaves the slot to another).
                    onWorker = true;
                    preparedHold = preparation->second.Prepared;
                    preparedVolume = preparedHold.Raw();
                    // A herd mate before it marked its own body into it.
                    preparedVolume->Volume.Body.clear();
                    preparedWalk = preparation->second.Walk;
                    break;
                case GroomCoatPreparationAction::WaitOnBorrowed:
                    onWorker = true;
                    break;
                case GroomCoatPreparationAction::StartAndBorrow:
                {
                    onWorker = true;
                    if (!shareable)
                    {
                        const u64 voxels = static_cast<u64>(resolution) * resolution * resolution;
                        FRepresentationDescriptor descriptor;
                        descriptor.CpuBytes = FAssetByteSize::Estimate(
                            voxels * (sizeof(f32) + sizeof(glm::vec3) + 4u * sizeof(u16)) +
                            2u * static_cast<u64>(drawnPose.size()) * sizeof(GroomCoatShadow::CoatSegment));
                        descriptor.DiskBytes = FAssetByteSize::Actual(0);
                        descriptor.UploadBytes = voxels * 4u * sizeof(u16);
                        descriptor.GpuBytes = descriptor.UploadBytes;
                        // Asked BEFORE the pose is copied: under full staging a
                        // refused job would copy every segment again each frame
                        // it retries, on the render thread, for nothing.
                        if (!m_StreamingLoads.IsPending(CoatPreparationLoadKey(preparationKey)) &&
                            !m_StreamingLoads.CanAdmitStaging(descriptor))
                        {
                            if (CoatPreparationNeverFits(descriptor))
                            {
                                onWorker = false; // larger than the whole staging budget: baked here
                            }
                            break; // full for now: it waits on the volume it borrows
                        }
                        // The pose this frame drew, copied: the job owns it, and
                        // the install captures it as the baked pose.
                        GroomPoseCoatBakeJob job;
                        job.Pose.assign(drawnPose.begin(), drawnPose.end());
                        job.WidthScale = request.WidthScale;
                        job.Resolution = resolution;
                        job.PoseStride = entry.CoatPoseStride;
                        job.FullPoseSegments = entry.CoatFullPoseSegments;
                        job.RadiusExtent = entry.CoatPoseStride > 1u && entry.CoatFullPoseSegments > drawnPose.size()
                                               ? static_cast<f32>(drawnPose.size()) /
                                                     static_cast<f32>(entry.CoatFullPoseSegments)
                                               : 1.0f;
                        const ERepresentationRequestResult queued = m_StreamingLoads.Request(
                            CoatPreparationLoadKey(preparationKey), descriptor,
                            [job = std::move(job)]() mutable
                            { return PrepareGroomPoseCoatVolume(std::move(job)).As<FRepresentationPayload>(); });
                        if (queued == ERepresentationRequestResult::Queued ||
                            queued == ERepresentationRequestResult::AlreadyPending)
                        {
                            CoatPreparation& added = m_CoatPreparations[preparationKey];
                            added.LastWanted = m_RestResolveTick;
                            added.Binding = request.Binding.Raw();
                            ++m_RestPreparationStats.CoatVolumesStarted;
                            OLO_CORE_TRACE("GroomRenderPass: baking a posed coat's volume for its next tier ({} voxels "
                                           "across, {} segments) on a worker; the coat draws its previous tier's "
                                           "until it lands",
                                           resolution, drawnPose.size());
                        }
                        else if (queued != ERepresentationRequestResult::StagingBudget ||
                                 CoatPreparationNeverFits(descriptor))
                        {
                            onWorker = false; // stopped, failed, or never fits: baked here
                        }
                        // else: the staging is full for now -- it waits on the
                        // volume it borrows, and asks again next frame.
                        break;
                    }
                    const GroomCoatContext coatContext{ &request.Coat, request.Groom->GetGroupCoats() };
                    GroomRestCoatBakeJob job;
                    job.Groom = request.Groom;
                    job.Build = request.Build;
                    job.Coat = request.Coat;
                    job.Resolution = resolution;
                    job.WidthScale = request.WidthScale;
                    job.SegmentsPerOccupiedVoxel = m_CoatRebakePolicy.BakeSegmentsPerOccupiedVoxel;
                    Ref<RestWalk> kept;
                    if (RestWalk* found = FindRestWalk(request, coatContext.IsActive()))
                    {
                        found->UsedTick = m_CacheTick;
                        m_RestWalkUsedTick = m_CacheTick;
                        // The kept walk's segments, read where they are: a walk
                        // is never rewritten once made, and this holds it.
                        kept = Ref<RestWalk>(found);
                        job.WalkOwner = kept;
                        job.Walked = { found->Segments.GetData(), static_cast<sizet>(found->Segments.Num()) };
                        job.WalkOccupiedVoxels = found->OccupiedVoxels;
                        job.WalkOccupancyResolution = found->OccupancyResolution;
                    }
                    const u64 voxels = static_cast<u64>(resolution) * resolution * resolution;
                    FRepresentationDescriptor descriptor;
                    descriptor.CpuBytes = FAssetByteSize::Estimate(
                        voxels * (sizeof(f32) + sizeof(glm::vec3) + 4u * sizeof(u16)) +
                        (kept ? 0u
                              : static_cast<u64>(request.Build.MaxSegments) * sizeof(GroomCoatShadow::CoatSegment)));
                    descriptor.DiskBytes = FAssetByteSize::Actual(0);
                    descriptor.UploadBytes = voxels * 4u * sizeof(u16);
                    descriptor.GpuBytes = descriptor.UploadBytes;
                    const ERepresentationRequestResult queued =
                        m_StreamingLoads.Request(CoatPreparationLoadKey(preparationKey), descriptor,
                                                 [job = std::move(job)]()
                                                 { return PrepareGroomRestCoatVolume(job).As<FRepresentationPayload>(); });
                    if (queued == ERepresentationRequestResult::Queued ||
                        queued == ERepresentationRequestResult::AlreadyPending)
                    {
                        CoatPreparation& added = m_CoatPreparations[preparationKey];
                        added.Walk = std::move(kept);
                        added.LastWanted = m_RestResolveTick;
                        ++m_RestPreparationStats.CoatVolumesStarted;
                        OLO_CORE_TRACE("GroomRenderPass: baking a coat's rest volume for its next tier ({} voxels "
                                       "across) on a worker; the coat draws its previous tier's until it lands",
                                       resolution);
                    }
                    else if (queued != ERepresentationRequestResult::StagingBudget ||
                             CoatPreparationNeverFits(descriptor))
                    {
                        onWorker = false; // stopped, failed, or never fits: baked here
                    }
                    // else: the staging is full for now -- it waits on the
                    // volume it borrows, and asks again next frame.
                    break;
                }
            }
            // What it draws meanwhile: the previous tier's bake. Taken only
            // once the bake is the worker's, so a refused one keeps nothing it
            // would rebake over.
            if (onWorker && !entry.CoatBorrowed && lender != nullptr)
            {
                BorrowCoatVolume(entry, *lender, m_CoatDonors[ticket].CacheKey, residentVolumes);
            }
        }

        if (wantsBake && !onWorker)
        {
            if (poseMoved)
            {
                // A drift is only measured against a resident pose bake, so a
                // coat told to wait always has a volume to draw meanwhile.
                // SETTLED (CoatSettleTracker): it stopped moving away from its
                // bake, so its lag would never reach the stale bound and it
                // would never be exact again. It bakes once, counted.
                const bool settled = entry.CoatSettle.Observe(driftVoxels, m_CoatRebuildBudget.Frame());
                // Priced at the stride THIS bake takes: the last bake's time
                // scaled by its stride over this one's (binning scales with the
                // segments baked), so a stride change since -- a camera cut, a
                // full re-measure -- is priced as what will run.
                const u64 lastStride = std::max(1u, entry.CoatLastPoseBakeStride);
                const u64 nextStride = std::max(1u, entry.CoatPoseStride);
                const u64 price = entry.CoatLastPoseBakeMicroseconds == 0u
                                      ? 0u
                                      : std::max<u64>(entry.CoatLastPoseBakeMicroseconds * lastStride / nextStride, 1u);
                const auto drift = m_CoatRebuildBudget.RequestDriftRebake(ticket, price, driftVoxels,
                                                                          m_CoatRebakePolicy.StaleDriftVoxels, settled);
                deferred = drift == GroomCoatShadow::CoatRebuildBudget::DriftRebake::Wait;
                settleGranted = drift == GroomCoatShadow::CoatRebuildBudget::DriftRebake::BakeSettled;
            }
            else
            {
                deferred = !m_CoatRebuildBudget.Request(ticket);
            }
        }
        else if (onWorker)
        {
            // Not the count budget's: the worker bakes it, and the frame it
            // lands pays only the body, the upload and the publish. Until then
            // it waits on the volume it borrowed.
            m_CoatRebuildBudget.Withdraw(ticket);
            deferred = preparedVolume == nullptr;
            if (deferred && entry.CoatBorrowedTick != m_RestResolveTick)
            {
                entry.CoatBorrowedTick = m_RestResolveTick;
                ++m_RestPreparationStats.CoatsOnPreviousVolume;
            }
        }

        // The slot goes to a coat that already holds one before any newcomer,
        // so a coat that is already resident is never displaced by one that
        // merely arrived later in the same frame — which would make which coats
        // are shadowed depend on entity iteration order.
        // THE BUDGET BOUNDS THE RESIDENT SET — the whole cache's worth, not
        // this frame's draws. `residentVolumes` is seeded from
        // CountResidentCoatVolumes(), so a coat that stopped being visible
        // still occupies its slot until something reclaims it; counting live
        // draws instead let alternating groups of eight coats hold far more
        // than the cap indefinitely, with BudgetExhausted never reported.
        //
        // An ALREADY-RESIDENT coat keeps its slot without competing for one,
        // so which coats are shadowed does not depend on entity iteration
        // order. A newcomer takes a free slot, or reclaims the
        // least-recently-used volume belonging to a groom NOT drawn this frame.
        // Only when every resident volume is in use this frame is the budget
        // genuinely exhausted — and that is what gets reported.
        // A coat drawing a shared bake that other coats also draw makes a NEW
        // volume when it bakes -- the old one stays, held by the others -- so
        // a bake of its own is admitted like a newcomer, or the resident caps
        // would not hold. Drawing the shared bake with nothing to bake, it is
        // resident: admitted every frame, it reclaimed other coats' volumes
        // for a bake that never ran, and counted as deferred when refused.
        const bool sharesItsVolume = entry.CoatShared && entry.CoatShared->GetRefCount() > 2u;
        // A borrowed volume (#1895) is not this entry's: its own is admitted
        // like a newcomer's when it lands.
        // Once its lender let it go (CoatLenderKey 0, unshared) it adopted it,
        // and it is.
        const bool chargedElsewhere = entry.CoatBorrowed && (entry.CoatLenderKey != 0u || entry.CoatShared);
        const bool alreadyResident =
            entry.CoatVolume != nullptr && !chargedElsewhere && !(sharesItsVolume && wantsBake);
        bool heldBack = false;
        if (alreadyResident)
        {
            inputs.GrantedSlot = 0u;
        }
        else if (deferred)
        {
            // Not refused by the resident budget: the rebuild budget deferred
            // it, and with nothing to draw meanwhile it falls back as not yet
            // built.
            inputs.GrantedSlot = 0u;
        }
        else
        {
            // A newcomer takes a slot under the count, or past it while the
            // bytes still fit, reclaiming least-recently-used volumes until it
            // does (GroomCoatShadow::AdmitCoatVolume). The resident bytes are
            // summed once, here, and only once the count is reached.
            u64 residentBytes = residentVolumes < kMaxResidentCoatVolumes ? 0u : CountResidentCoatVolumeBytes();
            const bool admitted = GroomCoatShadow::AdmitCoatVolume(residentVolumes, residentBytes,
                                                                   EstimateCoatVolumeBytes(resolution, kCoatVolumeRing),
                                                                   { kMaxResidentCoatVolumes, kMaxResidentCoatVolumeBytes },
                                                                   [this]
                                                                   { return ReclaimLeastRecentlyUsedCoatVolume(); });
            inputs.GrantedSlot = admitted ? residentVolumes : kNoGroomCoatShadowSlot;
            // Refused a new volume, a coat drawing a shared bake keeps drawing
            // it, as a deferred one does, rather than going unshadowed.
            if (!admitted && entry.CoatVolume != nullptr)
            {
                inputs.GrantedSlot = 0u;
                heldBack = true;
            }
            // A bake the budget granted that will not run gives its grant back
            // and keeps the coat's place at the front of the queue.
            if (wantsBake && !onWorker && (heldBack || !admitted))
            {
                m_CoatRebuildBudget.Refund(ticket, poseMoved);
                if (settleGranted)
                {
                    entry.CoatSettle.Restart(m_CoatRebuildBudget.Frame());
                    settleGranted = false;
                }
            }
        }

        if (wantsBake && !deferred && !heldBack && inputs.GrantedSlot != kNoGroomCoatShadowSlot)
        {
            const auto bake = [&]()
            {
                const auto bakeStart = std::chrono::steady_clock::now();

                std::vector<GroomCoatShadow::CoatSegment>& segments = m_CoatSegments;
                // A rest bake's walk and the subset it was baked at (#1594).
                RestWalk* restWalk = nullptr;
                u32 restStride = 1u;
                f32 restExtent = 1.0f;
                m_BakeScratchUsedTick = m_CacheTick;
                u32 emitted = 0;
                const auto segmentStart = std::chrono::steady_clock::now();
                if (deformed)
                {
                    // The DRAWN strands: the same budget, the same LOD tier, the
                    // same coat authoring and the same guide motion the ribbons on
                    // screen were built with, because they are those ribbons.
                    //
                    // EXCEPT THEIR WIDTH, on the card tier (#1428). A card is drawn
                    // as wide as its members COVER, which on a dense coat is well
                    // under the fibre they are made of -- a lock of forty strands
                    // covers little more than one -- and fibre is what shadows. So
                    // the drawn pose carries each card at its GROUP's fibre area
                    // already (CardFibreScales, applied where the pose is formed).
                    emitted = preparedVolume != nullptr
                                  ? preparedVolume->Emitted // binned on a worker (#1895)
                                  : GroomCoatShadow::BuildCoatSegmentsFromPose(drawnPose, request.WidthScale, segments);
                }
                else
                {
                    // AT REST (#1533), from what the coat draws: with coat
                    // authoring, the drawn strands' walk -- the asset's curves
                    // through the coat's shape, length and width jitter, clump,
                    // curl and wave, which a rest lookup at each drawn point's
                    // REST position needs (GroomStrand.glsl; baked from the raw
                    // curves, the dog's fine face coat read paler than the pose
                    // bake at the bind pose itself); without, the asset sampled at
                    // the strand budget's stride, compensated as the drawn coat is
                    // (#1428). See AcquireRestWalk.
                    //
                    // Kept across resolutions (#1594) and baked from the pose
                    // bake's hashed subset (rules 2-4 and 7 of
                    // groom-coat-bake-cost.md): the first bake of a walk is full
                    // and measures its occupancy, and every later one -- at another
                    // resolution, a camera cut's -- takes the stride that leaves
                    // BakeSegmentsPerOccupiedVoxel in each voxel, from that
                    // occupancy scaled on the safe side.
                    const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
                    // A width scale that is not a positive finite number bakes
                    // nothing, as BuildCoatSegments refused it before the walk
                    // was kept: zero or NaN radii would bake an empty or
                    // poisoned volume rather than none.
                    if (!std::isfinite(request.WidthScale) || !(request.WidthScale > 0.0f))
                    {
                        return;
                    }
                    if (preparedVolume != nullptr)
                    {
                        // Walked, subsampled and binned on a worker (#1895).
                        // A walk it made is kept, as one made here would be.
                        m_RestWalkUsedTick = m_CacheTick;
                        if (preparedVolume->Walked)
                        {
                            if (RestWalk* found = FindRestWalk(request, coat.IsActive()))
                            {
                                preparedWalk = Ref<RestWalk>(found);
                            }
                            else
                            {
                                preparedWalk = MakeRestWalk(request, coat.IsActive());
                                preparedWalk->Segments = std::move(preparedVolume->Walk);
                                KeepRestWalk(preparedWalk);
                            }
                            // Kept now: a herd mate that installs it after this
                            // reads the kept walk, not the moved-from segments.
                            preparedVolume->Walked = false;
                        }
                        restWalk = preparedWalk.Raw();
                        if (restWalk != nullptr)
                        {
                            restWalk->UsedTick = m_CacheTick;
                        }
                        restStride = preparedVolume->Stride;
                        restExtent = preparedVolume->RadiusExtent;
                        emitted = preparedVolume->Emitted;
                    }
                    else
                    {
                        restWalk = &AcquireRestWalk(request, coat);
                        const std::span<const GroomCoatShadow::CoatSegment> walked{
                            restWalk->Segments.GetData(), static_cast<sizet>(restWalk->Segments.Num())
                        };
                        restStride = GroomCoatShadow::CoatBakeSubsetStride(
                            walked.size(),
                            GroomCoatShadow::EstimateCoatOccupiedVoxels(restWalk->OccupiedVoxels,
                                                                        restWalk->OccupancyResolution, resolution),
                            m_CoatRebakePolicy.BakeSegmentsPerOccupiedVoxel);
                        OLO_CORE_TRACE("GroomRenderPass: a rest bake on the main thread ({} strands, {} voxels across, "
                                       "stride {}; held {}{}, a previous tier's {})",
                                       request.Build.MaxStrands, resolution, restStride,
                                       entry.CoatVolume ? "a volume" : "no volume",
                                       entry.CoatBorrowed ? " (borrowed)" : "",
                                       m_CoatDonors.contains(ticket) ? "known" : "unknown");
                        (void)GroomCoatShadow::SubsampleCoatSegments(walked, restStride, segments);
                        // The request's scale is the per-groom unit lever, applied
                        // once, as the pose bake does.
                        for (GroomCoatShadow::CoatSegment& segment : segments)
                        {
                            segment.RadiusA *= request.WidthScale;
                            segment.RadiusB *= request.WidthScale;
                        }
                        restExtent = segments.size() < walked.size() && !walked.empty()
                                         ? static_cast<f32>(segments.size()) / static_cast<f32>(walked.size())
                                         : 1.0f;
                        emitted = static_cast<u32>(segments.size());
                    }
                }
                m_Stats.CoatShadow.BakeSegmentMicroseconds += MicrosecondsSince(segmentStart);

                u32 occupiedVoxels = 0;
                // A pose bake's stride subset carries its dropped segments' fibre in
                // its radii (AcquireDrawnPose, SubsampleCoatSegments: full/kept times
                // each); only the share of a radius that is thickness pads the grid,
                // so the subset bakes on the full pose's grid. From the subset as
                // drawn, before BuildCoatSegmentsFromPose drops a non-finite segment,
                // and never on a full bake, whose radii are all thickness.
                // A rest bake's subset the same way, over its walk (#1594).
                const f32 radiusExtent =
                    preparedVolume != nullptr ? preparedVolume->RadiusExtent
                    : deformed && entry.CoatPoseStride > 1u && !drawnPose.empty() &&
                            entry.CoatFullPoseSegments > drawnPose.size()
                        ? static_cast<f32>(drawnPose.size()) / static_cast<f32>(entry.CoatFullPoseSegments)
                        : (deformed ? 1.0f : restExtent);
                if (emitted > 0 && BakeCoatVolume(entry, segments, resolution, deformed, &occupiedVoxels, restBody,
                                                  radiusExtent, preparedVolume))
                {
                    // This tier's own bake now (#1895).
                    entry.CoatBorrowed = false;
                    entry.CoatLenderKey = 0;
                    entry.CoatLodStep = lodStep;
                    entry.CoatWidthScale = request.WidthScale;
                    entry.CoatBakedPerVoxelBits = perVoxelBits;
                    entry.CoatBakedCoatDigest = deformed ? 0u : request.Build.CoatDigest;
                    entry.CoatMode = request.CoatShadow;
                    if (deformed)
                    {
                        // The pose is captured from the SAME stream the segments
                        // came from -- a worker's bake (#1895), the pose it binned,
                        // at its subset -- so drift is measured against exactly
                        // what was baked.
                        const bool fromWorker = preparedVolume != nullptr && preparedVolume->FromPose;
                        GroomCoatShadow::CaptureCoatPose(
                            fromWorker ? std::span<const GroomCoatShadow::CoatSegment>(preparedVolume->Pose) : drawnPose,
                            entry.CoatBakedPose);
                        entry.CoatBakedFromPose = true;
                        entry.CoatBakedStride = fromWorker ? preparedVolume->PoseStride : entry.CoatPoseStride;
                        entry.CoatBakedFullSegments =
                            fromWorker ? static_cast<sizet>(preparedVolume->FullPoseSegments) : entry.CoatFullPoseSegments;
                        driftVoxels = 0.0f;
                        // A worker's pose is a few frames old (#1895): its lag on
                        // this frame's pose is measured, not taken as none, so a
                        // coat that outran it is stale and rebakes as any other.
                        if (fromWorker && !drawnPose.empty() &&
                            entry.CoatBakedFullSegments == entry.CoatFullPoseSegments)
                        {
                            driftVoxels = GroomCoatShadow::CoatDriftInVoxels(
                                GroomCoatShadow::MaxCoatPoseDriftAcrossStrides(entry.CoatBakedPose, entry.CoatBakedStride,
                                                                               drawnPose, entry.CoatPoseStride),
                                entry.CoatVoxelSize);
                        }
                        entry.CoatSettle.OnBake(settleGranted);
                        ++m_Stats.CoatShadow.DeformedRebakes;
                        m_Stats.CoatShadow.MaxBakeStride = std::max(m_Stats.CoatShadow.MaxBakeStride, entry.CoatBakedStride);

                        // THE SUBSET THE NEXT BAKES USE (#1445, #1594). Every bake
                        // teaches the occupancy (UpdateCoatOccupancy): a full bake
                        // measures it; a subset that counted more than the estimate
                        // raises it (a subset only undercounts, so this moves toward
                        // the truth and never past it); and one that sampled the
                        // coat densely replaces an estimate scaled from another
                        // grid -- never a measurement at its own grid, which would
                        // shrink bake after bake. So only the first bake at a new
                        // grid takes the estimate's stride.
                        const GroomCoatShadow::CoatOccupancy learned = GroomCoatShadow::UpdateCoatOccupancy(
                            { entry.CoatFullOccupiedVoxels, entry.CoatOccupancyResolution }, occupiedVoxels, resolution,
                            entry.CoatBakedStride, fromWorker ? static_cast<sizet>(emitted) : segments.size(),
                            m_CoatRebakePolicy.BakeSegmentsPerOccupiedVoxel);
                        entry.CoatFullOccupiedVoxels = learned.Voxels;
                        entry.CoatOccupancyResolution = learned.Resolution;
                        // At another resolution, from the occupancy measured at
                        // the first, scaled on the safe side (#1594), not by a
                        // full bake: that re-measure of a walking coat, forced by
                        // its drift, was a 250 ms bake at a camera cut.
                        entry.CoatBakeStride = GroomCoatShadow::CoatBakeSubsetStride(
                            entry.CoatFullPoseSegments,
                            GroomCoatShadow::EstimateCoatOccupiedVoxels(entry.CoatFullOccupiedVoxels,
                                                                        entry.CoatOccupancyResolution, resolution),
                            m_CoatRebakePolicy.BakeSegmentsPerOccupiedVoxel);
                    }
                    else
                    {
                        entry.CoatBakedPose.clear();
                        entry.CoatBakedFromPose = false;
                        // A full bake of a walk measures the occupancy its
                        // later bakes take their subset from.
                        // And a later one that occupied more than the estimate --
                        // another coat's width scale, say -- raises it, as a pose
                        // bake's does.
                        if (restWalk != nullptr)
                        {
                            // `emitted`, not `segments`: a worker's bake leaves those empty.
                            const GroomCoatShadow::CoatOccupancy learned = GroomCoatShadow::UpdateCoatOccupancy(
                                { restWalk->OccupiedVoxels, restWalk->OccupancyResolution }, occupiedVoxels, resolution,
                                restStride, emitted, m_CoatRebakePolicy.BakeSegmentsPerOccupiedVoxel);
                            restWalk->OccupiedVoxels = learned.Voxels;
                            restWalk->OccupancyResolution = learned.Resolution;
                        }
                        if (restWalk != nullptr)
                        {
                            m_Stats.CoatShadow.MaxRestBakeStride =
                                std::max(m_Stats.CoatShadow.MaxRestBakeStride, restStride);
                        }
                        if (shareable)
                        {
                            // Every herd mate that would bake this takes it instead.
                            (void)PublishSharedCoatVolume(entry, request.Groom, shareKey, restBody);
                        }
                    }
                    ++m_Stats.CoatShadow.Rebuilds;
                    if (!alreadyResident)
                    {
                        // A slot has just been taken. Counted HERE, where the
                        // texture actually came into existence, rather than by
                        // the caller after the fact — a build that failed must
                        // not consume one.
                        ++residentVolumes;
                    }
                }

                const u64 bakeMicroseconds = MicrosecondsSince(bakeStart);
                m_Stats.CoatShadow.BakeMicroseconds += bakeMicroseconds;
                installMicroseconds = bakeMicroseconds;
                // Charged to the frame's bake budget, and the price this coat's
                // next drift rebake is asked at (#1818). At least 1 us, so a
                // measured coat is never mistaken for an unmeasured one.
                m_CoatRebuildBudget.Spend(bakeMicroseconds);
                if (deformed)
                {
                    // The measured time and the stride this attempt ran at
                    // (failed or not: the time was spent), scaled to the next
                    // bake's stride when it asks (#1818).
                    // A worker's bake is priced at the worker's time (#1895): its
                    // install is a few ms, and a drift rebake priced at that would
                    // run inline at the bake's full cost.
                    const bool workerPose = preparedVolume != nullptr && preparedVolume->FromPose;
                    entry.CoatLastPoseBakeMicroseconds =
                        std::max<u64>(workerPose ? preparedVolume->Microseconds : bakeMicroseconds, 1u);
                    entry.CoatLastPoseBakeStride =
                        std::max(1u, workerPose ? preparedVolume->PoseStride : entry.CoatPoseStride);
                }
            };
            // NAMED BY KIND in the CPU scope ring (#1594): a slow bake at a camera
            // cut has to say whether it is a herd's rest bake, a pose bake, or a
            // pose bake's full re-measure (stride 1), which cost very differently.
            if (deformed && entry.CoatPoseStride <= 1u)
            {
                OLO_PERF_SCOPE_AUTO("Groom::CoatBake::PoseFull");
                bake();
            }
            else if (deformed)
            {
                OLO_PERF_SCOPE_AUTO("Groom::CoatBake::Pose");
                bake();
            }
            else
            {
                OLO_PERF_SCOPE_AUTO("Groom::CoatBake::Rest");
                bake();
            }
        }
        if (preparedVolume != nullptr)
        {
            // Installed, or refused by the resident budget (then it waits on
            // its borrowed volume and asks again: kept for the next frame).
            const auto spent = m_CoatPreparations.find(preparationKey);
            if (spent != m_CoatPreparations.end() && !heldBack)
            {
                ++m_CoatInstallsThisFrame;
                if (!entry.CoatBorrowed)
                {
                    ++m_RestPreparationStats.CoatVolumesPublished;
                    m_RestPreparationStats.LastCoatPrepareMicroseconds = preparedVolume->Microseconds;
                    m_RestPreparationStats.LastCoatInstallMicroseconds = installMicroseconds;
                    OLO_CORE_TRACE("GroomRenderPass: installed a coat's {} volume baked on a worker in {:.1f} ms, "
                                   "{:.1f} ms of it on the main thread ({} voxels across)",
                                   preparedVolume->FromPose ? "posed" : "rest",
                                   static_cast<f64>(preparedVolume->Microseconds) / 1000.0,
                                   static_cast<f64>(installMicroseconds) / 1000.0, resolution);
                    if (preparedVolume->FromPose)
                    {
                        // One coat's own pose: nothing else installs it, and its
                        // later drift rebakes ask under the same key, which would
                        // keep the volume, the pose and the staging held for good.
                        // Every reference goes before the staging it was counted in.
                        spent->second.Prepared = nullptr;
                        preparedVolume = nullptr;
                        preparedHold = nullptr;
                        m_StreamingLoads.ReleaseStaging(std::exchange(spent->second.StagingTicket, 0u));
                        m_StreamingLoads.ClearFailure(CoatPreparationLoadKey(preparationKey));
                        m_CoatPreparations.erase(spent);
                    }
                    else
                    {
                        // Kept while a coat still asks for it: a herd mate on
                        // another body installs the same bin and pack with its own
                        // body (a mate on this body takes the shared bake just
                        // published). PruneCoatPreparations lets it go.
                        spent->second.Installed = true;
                        spent->second.Walk = preparedWalk;
                    }
                }
                else
                {
                    const bool fromPose = preparedVolume->FromPose;
                    spent->second.Prepared = nullptr;
                    preparedVolume = nullptr;
                    preparedHold = nullptr;
                    m_StreamingLoads.ReleaseStaging(std::exchange(spent->second.StagingTicket, 0u));
                    // It did not install (nothing emitted, or a texture that
                    // could not be made): baked here from the next frame, as
                    // before, and said -- not prepared again and again.
                    spent->second.Failed = true;
                    ++m_RestPreparationStats.CoatVolumesFailed;
                    OLO_CORE_WARN("GroomRenderPass: a coat's {} volume baked on a worker could not be installed; "
                                  "it is baked on the main thread instead",
                                  fromPose ? "posed" : "rest");
                }
                preparedVolume = nullptr;
            }
        }
        if (settleGranted && driftVoxels > 0.0f)
        {
            // A settle bake that did not bake (nothing emitted, or the bake
            // failed): count again from here rather than ask every frame, and
            // it is not a settle the frame made.
            entry.CoatSettle.Restart(m_CoatRebuildBudget.Frame());
            m_CoatRebuildBudget.SettleDidNotBake(ticket);
        }

        entry.CoatDriftVoxels = deformed ? driftVoxels : 0.0f;

        // The frame's OWN answer, never the request's expectation: a volume that
        // failed to build leaves this false and the coat falls back with a
        // counted reason rather than sampling a texture that is not there.
        inputs.RepresentationReady = entry.CoatVolume != nullptr && entry.CoatResolution == resolution &&
                                     entry.CoatBakedFromPose == deformed;
        // A DEFERRED REBUILD (#1594) draws the volume the coat already holds,
        // at the resolution that volume has, while it waits -- if that volume
        // is the right kind (a pose bake for a posed coat, a rest bake for one
        // at rest), so a pose bake's drift was measured above, across any
        // stride change, and the stale bound below still refuses one that has
        // fallen too far behind. A coat holding nothing it can draw falls back
        // as not built.
        // A coat still on its borrowed volume (#1895) draws it whatever this
        // frame's install did: a failed one is baked inline from the next.
        const bool waits = deferred || heldBack || entry.CoatBorrowed;
        if (waits && entry.CoatVolume != nullptr && entry.CoatBakedFromPose == deformed)
        {
            inputs.RepresentationReady = true;
            inputs.ResolvedResolution = entry.CoatResolution;
        }
        // A resident pose bake the pass could not bring back within the stale
        // bound is NOT sampled. Rule 10: a coat shadowed by where its strands
        // used to be is a plausible-looking wrong picture; a fully lit one is
        // visibly "this did not run".
        inputs.RepresentationStale = deformed && GroomCoatShadow::CoatBakeIsStale(driftVoxels, m_CoatRebakePolicy);
        // A borrowed pose bake (#1895) cannot be paired with this tier's
        // segments, so its drift is unknown: drawn for kBorrowedPoseTicks while
        // the worker bakes this tier's, then stale -- a shadow of where the coat
        // was is the wrong picture rule 10 refuses.
        if (deformed && entry.CoatBorrowed && m_RestResolveTick > entry.CoatBorrowedSinceTick + kBorrowedPoseTicks)
        {
            inputs.RepresentationStale = true;
        }
        // The coat's own volume, drawn: what its next tier change draws while
        // that tier's bakes on a worker (#1895).
        if (entry.CoatVolume && !entry.CoatBorrowed && inputs.RepresentationReady && !inputs.RepresentationStale)
        {
            CoatDonor& donor = m_CoatDonors[ticket];
            donor.CacheKey = CacheKey(request, entry.GpuDeformed);
            donor.Asset = request.Groom;
            donor.CurveCount = request.Groom->GetCurveCount();
            donor.PointCount = request.Groom->GetPointCount();
            donor.LastWanted = m_RestResolveTick;
        }
        // A borrowed unshared volume is still in its lender's ring: marked bound
        // there, as a draw of the lender's own would, so the lender's next bake
        // writes another slot rather than this texture (rule 5).
        if (entry.CoatBorrowed && entry.CoatLenderKey != 0u)
        {
            bool lenderHolds = false;
            if (const auto lender = m_Cache.find(entry.CoatLenderKey); lender != m_Cache.end())
            {
                for (CacheEntry::CoatVolumeSlot& slot : lender->second.CoatRing)
                {
                    if (slot.Texture && slot.Texture == entry.CoatVolume)
                    {
                        slot.Bound = true;
                        slot.LastBoundFrame = m_FrameState.FrameIndex;
                        lenderHolds = true;
                    }
                }
            }
            if (!lenderHolds && entry.CoatVolume)
            {
                // The lender was evicted or reclaimed: the texture is this
                // entry's to count, in its own ring, or its bytes would be in no
                // ledger while it is drawn.
                const Texture3DSpecification& spec = entry.CoatVolume->GetSpecification();
                const u64 texel = spec.Format == Texture3DFormat::RGBA16F   ? 8ull
                                  : spec.Format == Texture3DFormat::RGBA32F ? 16ull
                                                                            : 4ull;
                u64 bytes = static_cast<u64>(spec.Width) * spec.Height * spec.Depth * texel;
                if (entry.CoatBody)
                {
                    const Texture3DSpecification& body = entry.CoatBody->GetSpecification();
                    bytes += static_cast<u64>(body.Width) * body.Height * body.Depth * 4ull;
                }
                entry.CoatRing[0] = {};
                entry.CoatRing[0].Texture = entry.CoatVolume;
                entry.CoatRing[0].Bound = true;
                entry.CoatRing[0].LastBoundFrame = m_FrameState.FrameIndex;
                entry.CoatSlot = 0;
                m_CacheBytes -= std::min(m_CacheBytes, entry.CoatBytes);
                entry.CoatBytes = bytes;
                m_CacheBytes += bytes;
                entry.CoatLenderKey = 0;
            }
        }
        const GroomCoatShadowDecision decision = SelectGroomCoatShadow(inputs);
        if (waits && decision.Effective != GroomCoatShadowTechnique::None)
        {
            ++m_Stats.CoatShadow.DrawnFromDeferredVolume;
        }
        return decision;
    }

    void GroomRenderPass::EvictToBudget()
    {
        // Shared rest streams no entity holds any more go first, and always:
        // they are not entries, so the retention window below does not apply
        // to them, and a stream nobody draws is the cheapest byte to give back.
        PruneRestStreams();
        if (m_CacheBytes <= m_CacheBudgetBytes)
        {
            // Back within budget: re-arm the warning for the next time, and
            // let the demotion give a coat its strand tier back if it fits.
            m_Stats.CacheOverBudgetBytes = 0;
            UpdateCacheDemotions();
            return;
        }

        // Oldest first, and never an entry used this frame — its draw has
        // already been recorded against the buffer this would free.
        std::vector<std::pair<u64, u64>> candidates;
        candidates.reserve(m_Cache.size());
        for (const auto& [key, entry] : m_Cache)
        {
            if (entry.StreamingKey != 0)
            {
                continue; // the representation consumer owns these admissions
            }
            if (entry.LastUsedFrame == m_CacheTick)
            {
                continue;
            }
            candidates.emplace_back(entry.LastUsedFrame, key);
        }
        std::sort(candidates.begin(), candidates.end());

        for (const auto& [lastUsed, key] : candidates)
        {
            if (m_CacheBytes <= m_CacheBudgetBytes)
            {
                break;
            }
            const auto it = m_Cache.find(key);
            if (it == m_Cache.end())
            {
                continue;
            }
            // BOTH halves of the entry's footprint. The geometry's bytes and
            // the coat volume's are added to m_CacheBytes separately, so
            // subtracting only the geometry left the total permanently
            // inflated by every evicted coat — after which the pass evicts
            // healthy entries forever and reports itself over budget with
            // nothing left to free.
            ReleaseCoatVolume(it->second, m_CacheBytes);
            m_CacheBytes -= std::min(m_CacheBytes, it->second.Bytes);
            m_Cache.erase(it);
            ++m_Stats.CacheEvictions;
            // A shared rest bake's bytes (#1594) come back with its last
            // holder, here, so the budget check above sees them and the loop
            // stops evicting as soon as it is met.
            PruneSharedCoatVolumes();
        }
        // An evicted entity may have been the last holder of its stream, or of
        // its shared rest bake (#1594).
        PruneRestStreams();
        PruneSharedCoatVolumes();

        m_Stats.CacheOverBudgetBytes = m_CacheBytes > m_CacheBudgetBytes ? m_CacheBytes - m_CacheBudgetBytes : 0;
        UpdateCacheDemotions();
    }

    void GroomRenderPass::UpdateCacheDemotions()
    {
        // -- The budget enforced by demotion (#1660) --
        //
        // What is left over budget after eviction is in use this frame. The
        // farthest strand-tier coats give way to cards (GroomCacheDemotions):
        // the producer draws them on cards from the next frame, their strand
        // entries go unused and the eviction above frees them.
        //
        // ONCE PER PHYSICAL FRAME, from the first view's pass: the cache tick
        // advances per view, and a second view's eviction frees the first
        // view's entries, so stepping per view reset every hold. A later view's
        // draws and its overage are kept for the next step, so a coat only a
        // later view draws over budget is still a candidate.
        // kMaxPassesPerFrame passes of an unchanged frame index step anyway,
        // for a host that never advances it.
        m_CacheDemotionPeakBytes = std::max(m_CacheDemotionPeakBytes, m_CacheBytes);
        m_Stats.CacheDemotedCoats = m_CacheDemotions.Count();
        const bool newFrame =
            m_CacheDemotionFrames == 0u || m_FrameState.FrameIndex != m_CacheDemotionFrameIndex ||
            m_CacheTick - m_CacheDemotionPassTick >= GroomCoatShadow::CoatRebuildBudget::kMaxPassesPerFrame;
        if (!newFrame)
        {
            m_Stats.CacheUndemotable = m_CacheDemotionResult.Undemotable;
            m_Stats.CacheUncoveredBytes = m_CacheDemotionResult.UncoveredBytes;
            m_Stats.CacheTransientBytes = m_CacheDemotionResult.TransientBytes;
            m_Stats.CachePendingBytes = m_CacheDemotionResult.PendingBytes;
            return;
        }
        m_CacheDemotionFrameIndex = m_FrameState.FrameIndex;
        m_CacheDemotionPassTick = m_CacheTick;
        ++m_CacheDemotionFrames;
        TArray<CacheDemotionDraw> draws = std::move(m_CacheDemotionDraws);
        m_CacheDemotionDraws.Reset();
        const u64 stepBytes = m_CacheDemotionPeakBytes;
        m_CacheDemotionPeakBytes = 0;

        // Each coat's draw is charged what freeing it gives back: its share of
        // the entry (herd mates of an unbound groom share one) and of the rest
        // stream it draws with others -- the stream is most of a GPU-deformed
        // coat (375 MiB of the long coat's full-detail stream, against tens for
        // its frame buffer); charged only the frame buffer, four coats were
        // demoted where one would do. Only entries still in the cache count.
        // Stable keys for each resource (the cache's own), never an address a
        // freed entry's or stream's successor could reuse.
        std::unordered_map<const CacheEntry*, u64> live;
        live.reserve(m_Cache.size());
        for (const auto& [key, entry] : m_Cache)
        {
            live.emplace(&entry, key);
        }
        std::unordered_map<const GroomRestStream*, u64> streamKeys;
        streamKeys.reserve(m_RestStreams.size());
        for (const auto& [key, stream] : m_RestStreams)
        {
            if (stream)
            {
                streamKeys.emplace(stream.Raw(), key);
            }
        }
        std::unordered_map<const CacheEntry*, std::unordered_set<i32>> entryHolders;
        std::unordered_map<const GroomRestStream*, std::unordered_set<i32>> streamHolders;
        for (const CacheDemotionDraw& draw : draws)
        {
            if (!live.contains(draw.Entry) || draw.Entry->StreamingKey != 0)
            {
                continue;
            }
            entryHolders[draw.Entry].insert(draw.EntityID);
            if (draw.Entry->Rest)
            {
                streamHolders[draw.Entry->Rest.Raw()].insert(draw.EntityID);
            }
        }
        TArray<GroomCacheDemotions::Coat> drawn;
        std::unordered_map<const CacheEntry*, std::unordered_set<i32>> charged;
        for (const CacheDemotionDraw& draw : draws)
        {
            if (!live.contains(draw.Entry) || draw.Entry->StreamingKey != 0)
            {
                continue;
            }
            // A coat acquires an entry once per pass that draws it (its shadow
            // casters, its strands): one charge per coat and entry.
            if (!charged[draw.Entry].insert(draw.EntityID).second)
            {
                continue;
            }
            const CacheEntry& entry = *draw.Entry;
            GroomCacheDemotions::Coat coat;
            coat.EntityID = draw.EntityID;
            coat.PixelSize = draw.PixelSize;
            coat.StrandTier = draw.StrandTier;
            coat.Fading = draw.Fading;
            coat.Demotable = draw.Demotable;
            coat.OwnBytes = entry.Bytes + entry.CoatBytes;
            coat.EntryKey = live[draw.Entry];
            coat.Bytes = coat.OwnBytes / std::max<u64>(1u, entryHolders[draw.Entry].size());
            if (entry.Rest)
            {
                const auto streamKey = streamKeys.find(entry.Rest.Raw());
                coat.StreamKey = streamKey != streamKeys.end() ? streamKey->second : 0u;
                coat.StreamBytes = entry.Rest->Bytes;
                coat.StreamShare = entry.Rest->Bytes / std::max<u64>(1u, streamHolders[entry.Rest.Raw()].size());
            }
            coat.Frame = draw.Frame;
            coat.Step = draw.Step;
            drawn.Add(coat);
        }
        const GroomCacheDemotions::Result result = m_CacheDemotions.Update(
            stepBytes, m_CacheBudgetBytes, { drawn.GetData(), static_cast<sizet>(drawn.Num()) }, m_CacheDemotionFrames,
            static_cast<u64>(m_FrameState.FrameIndex) + 1u);
        m_Stats.CacheDemotedCoats = m_CacheDemotions.Count();
        m_Stats.CacheDemotions += result.Demoted;
        m_Stats.CacheDemotionReleases += result.Released;
        m_Stats.CacheUndemotable = result.Undemotable;
        m_Stats.CacheUncoveredBytes = result.UncoveredBytes;
        m_Stats.CacheTransientBytes = result.TransientBytes;
        m_Stats.CachePendingBytes = result.PendingBytes;
        m_Stats.CacheDemotionsUnobeyed += result.Unobeyed;
        m_CacheDemotionResult = result;
        m_CacheTransientFollowsDemotion = m_CacheTransientFollowsDemotion || result.Demoted > 0u;

        // A TRANSIENT overage -- tiers fading out, a camera cut's arrivals
        // beside the last camera's coats -- demotes nobody and is said once,
        // when it ends, with how far and how long it went. Counted every frame
        // in CacheTransientBytes.
        if (result.TransientBytes > 0u)
        {
            if (m_CacheTransientSinceTick == 0u)
            {
                m_CacheTransientSinceTick = m_CacheDemotionFrames;
                m_CacheTransientPeakBytes = 0;
                m_CacheTransientPeakFadingBytes = 0;
            }
            m_CacheTransientPeakBytes = std::max(m_CacheTransientPeakBytes, result.TransientBytes);
            m_CacheTransientPeakFadingBytes = std::max(m_CacheTransientPeakFadingBytes, result.PendingBytes);
        }
        else if (m_CacheTransientSinceTick != 0u && m_Stats.CacheOverBudgetBytes == 0u)
        {
            OLO_CORE_INFO("GroomRenderPass: the strand cache ran up to {:.1f} MiB past its {:.1f} MiB budget for {} "
                          "frame(s) while coats handed over (up to {:.1f} MiB of it tiers fading out); it settled "
                          "back inside {}",
                          static_cast<f64>(m_CacheTransientPeakBytes) / (1024.0 * 1024.0),
                          static_cast<f64>(m_CacheBudgetBytes) / (1024.0 * 1024.0),
                          m_CacheDemotionFrames - m_CacheTransientSinceTick,
                          static_cast<f64>(m_CacheTransientPeakFadingBytes) / (1024.0 * 1024.0),
                          m_CacheTransientFollowsDemotion ? "as the demotion took effect" : "without a demotion");
            m_CacheTransientSinceTick = 0;
            m_CacheTransientFollowsDemotion = false;
        }
        else if (m_Stats.CacheOverBudgetBytes > 0u)
        {
            // The overage outlived the transient window and is now handled by
            // demotion (or is uncovered): the wave is over without its line.
            m_CacheTransientSinceTick = 0;
        }
        else
        {
            m_CacheTransientFollowsDemotion = false;
        }

        // Every demotion is counted (the stats) and said (here), on change:
        // a coat drawn on cards to fit a budget is a visible trade, never a
        // silent one.
        if (result.Demoted > 0u)
        {
            OLO_CORE_INFO("GroomRenderPass: demoting the {} farthest strand-tier coat(s) to cards from the next frame "
                          "to hold the strand cache's {:.1f} MiB budget ({:.1f} MiB in use past it; {} demoted in all)",
                          result.Demoted, static_cast<f64>(m_CacheBudgetBytes) / (1024.0 * 1024.0),
                          static_cast<f64>(m_Stats.CacheOverBudgetBytes) / (1024.0 * 1024.0),
                          m_Stats.CacheDemotedCoats);
            m_CacheDemotionsLogged = m_Stats.CacheDemotedCoats;
        }
        else if (m_Stats.CacheDemotedCoats != m_CacheDemotionsLogged)
        {
            OLO_CORE_INFO("GroomRenderPass: {} coat(s) are drawn on cards for the strand cache's budget ({} given "
                          "their strand tier back this frame, nearest first; {} dropped because the coat still draws "
                          "strands, its producer did not demote it)",
                          m_Stats.CacheDemotedCoats, result.Released, result.Unobeyed);
            m_CacheDemotionsLogged = m_Stats.CacheDemotedCoats;
        }

        // An overage no demotion can cover: every strand-tier coat in use is
        // undemotable (no card level, no representation LOD) or streamed.
        // Said out loud rather than dropping a draw: a groom that vanished to
        // fit a budget is indistinguishable from a broken asset. Said ONCE per
        // entry into the state and per material growth (#1431), not every
        // frame.
        if (m_CacheBudgetWarning.Observe(result.UncoveredBytes))
        {
            OLO_CORE_WARN("GroomRenderPass: strand cache is {:.1f} MiB over its {:.1f} MiB budget; remaining entries "
                          "are required by this frame or streaming admissions and no strand-tier coat in use can be "
                          "demoted to cards ({} cannot), so every groom is still drawn",
                          static_cast<f64>(result.UncoveredBytes) / (1024.0 * 1024.0),
                          static_cast<f64>(m_CacheBudgetBytes) / (1024.0 * 1024.0), result.Undemotable);
        }
    }

    void GroomRenderPass::DropWorldCache()
    {
        // EVERYTHING THIS PASS BUILT FROM THE PREVIOUS WORLD'S CONTENT (#2108).
        // The pass outlives every scene, and before this the reset dropped only
        // the demotions and the tiers. The rest -- the strand cache, the shared
        // rest streams and coat bakes, the rest walks and body bakes, the
        // streaming details, the scratch -- waited for eviction or for its idle
        // release, and both are timed in GROOM frames (m_CacheTick advances only
        // on a frame that draws a groom). After the last furred scene nothing
        // advanced it, so all of it, and the groom assets the walks, details and
        // preparations hold by Ref, stayed resident: 1-1.4 GB after a coat test,
        // the 6 GB ceiling at the end of a full test sweep.
        //
        // It was wrong as well as large. A bound coat's entry is keyed by ENTITY
        // id (CacheKey), entity ids restart in every scene and shipped assets keep
        // their handles, so the next world's animal could be handed the previous
        // world's per-entity strands, coat volume and deformation -- the reason
        // the demotions were already dropped here (#1660). Kept: the
        // configuration (budget, rebake policy, the GPU-deformation lever), the
        // shaders, buffers and placeholders, and the frame clock.
        //
        // The frame's request list, which the pass only views: the reset drops
        // the list itself (Renderer3D::ResetSceneState).
        m_Requests = {};
        // Loads first: a worker still preparing for the old world delivers
        // nowhere, and its staging is given back when it returns. Its failures
        // go too: a preparation key mixes the groom's and binding's addresses
        // and the coat's settings, so the next world's coat can carry the same
        // key, and a key listed as failed is never asked for again -- a
        // transient failure would keep that coat on its fallback for good.
        m_StreamingLoads.CancelAll();
        m_StreamingLoads.ClearFailures();
        ReleaseRestPreparations(); // and the coat preparations and donors
        for (auto& [key, entry] : m_Cache)
        {
            ReleaseCoatVolume(entry, m_CacheBytes);
        }
        std::unordered_map<u64, CacheEntry>().swap(m_Cache);
        // The streaming admissions the cache's entries held, as OnReset gives
        // them back: the representation budget is process-wide, and an
        // admission kept for a coat nobody draws is GPU budget the next world's
        // requests are refused for.
        for (auto& [key, detail] : m_StreamingDetails)
        {
            detail.Prepared = nullptr;
            m_StreamingLoads.ReleaseStaging(std::exchange(detail.StagingTicket, 0u));
            RepresentationStreaming::Get().Release(key);
        }
        std::unordered_map<u64, FStreamingDetail>().swap(m_StreamingDetails);
        m_StreamingBaseAssets.clear();
        m_StreamingBaseBindings.clear();
        // What the streaming stats said of the old world's coats: requested,
        // pending and drawn, their CPU and GPU bytes. The running totals stay,
        // as BeginStreamingFrame keeps them. The frame stamp is forgotten, so
        // the next world's first streaming frame starts afresh even when its
        // frame index is the one the old world last used (a test's set-up
        // restarts the frame sequence).
        {
            const u64 cancelled = m_StreamingStats.Cancelled;
            const u64 evictions = m_StreamingStats.Evictions;
            m_StreamingStats = {};
            m_StreamingStats.Cancelled = cancelled;
            m_StreamingStats.Evictions = evictions;
        }
        m_StreamingFrame = kNoStreamingFrame;
        std::unordered_map<u64, Ref<GroomRestStream>>().swap(m_RestStreams);
        m_RefusedRestStreams.clear();
        // Reset, not Empty: in TArray, Empty keeps the allocation.
        m_SharedCoatVolumes.Reset();
        m_RestWalks.Reset();
        std::vector<CoatBodyBake>().swap(m_CoatBodyBakes);
        // Keyed by an LOD level's ADDRESS: an asset of the next world allocated
        // where a freed level was would be served the old level's factors.
        std::vector<CardFibreTable>().swap(m_CardFibreTables);
        std::unordered_map<u64, std::vector<glm::vec3>>().swap(m_ClumpGrowth);
        m_CacheBytes = 0;

        // Which coats drew which tier, arrived, waited or were demoted: all
        // keyed by the old world's entities.
        m_DrawnTiers.clear();
        m_FirstBuildVerdicts.clear();
        m_CachedArrivals.clear();
        m_CoatRebuildBudget.Clear();
        m_CacheDemotions.Clear();
        m_CacheDemotionsLogged = 0;
        m_CacheDemotionDraws.Reset();
        m_CacheDemotionPeakBytes = 0;
        m_CacheDemotionResult = {};
        m_CacheTransientSinceTick = 0;
        m_CacheTransientFollowsDemotion = false;

        // The scratch is sized by the largest coat the old world drew; its own
        // idle release waits for groom frames too.
        ReleaseScratch();

        // The stats described the old world's coats; until a frame draws again
        // they describe an empty cache. The rest-preparation figures too: the
        // publish below copies them, and the old world's last frame's uploads
        // and starts would otherwise be reported again.
        ResetFrameRestPreparationStats();
        m_Stats.Reset();
        PublishCacheStats();
    }

    void GroomRenderPass::ResetFrameRestPreparationStats() noexcept
    {
        m_RestPreparationStats.CoatsOnPreviousTier = 0;
        m_RestPreparationStats.Started = 0;
        m_RestPreparationStats.Published = 0;
        m_RestPreparationStats.BuiltInline = 0;
        m_RestPreparationStats.UploadedBytes = 0;
        m_RestPreparationStats.UploadMicroseconds = 0;
        m_RestPreparationStats.CoatsOnPreviousVolume = 0;
        m_RestPreparationStats.CoatVolumesStarted = 0;
        m_RestPreparationStats.CoatVolumesPublished = 0;
    }

    void GroomRenderPass::ReleaseScratch()
    {
        std::vector<GroomStrandVertex>().swap(m_DeformedVertices);
        std::vector<GroomCoatShadow::CoatSegment>().swap(m_DrawnPose);
        std::vector<GroomCoatShadow::CoatSegment>().swap(m_DrawnPoseFull);
        m_CpuRootScratch.Reset();
        m_CasterPoseScratch.Release();
        m_CpuSkinScratch.Release();
        m_GuideExpansion = {};
        std::vector<GroomCoatShadow::CoatSegment>().swap(m_CoatSegments);
        std::vector<GroomRestCentreline>().swap(m_RestCentrelines);
        std::vector<f32>().swap(m_CoatVolumeScratch.Density);
        std::vector<glm::vec3>().swap(m_CoatVolumeScratch.Direction);
        std::vector<glm::u8vec4>().swap(m_CoatVolumeScratch.Body);
        std::vector<u16>().swap(m_CoatPackHalf);
        std::vector<f32>().swap(m_CoatPackFloat);
    }

    bool GroomRenderPass::HoldsWorldCache() const
    {
        return !m_Cache.empty() || !m_RestStreams.empty() || !m_StreamingDetails.empty() ||
               !m_SharedCoatVolumes.IsEmpty() || !m_RestWalks.IsEmpty() || !m_CoatBodyBakes.empty() ||
               !m_CardFibreTables.empty() || !m_ClumpGrowth.empty() || !m_RestPreparations.empty() ||
               !m_CoatPreparations.empty() || !m_CoatDonors.empty() || !m_DrawnTiers.empty() ||
               m_CacheDemotions.Count() > 0u || RetainedScratchBytes() > 0u;
    }

    u64 GroomRenderPass::RetainedScratchBytes() const noexcept
    {
        const auto capacityBytes = [](const auto& vector)
        { return static_cast<u64>(vector.capacity()) * sizeof(typename std::decay_t<decltype(vector)>::value_type); };
        return capacityBytes(m_DeformedVertices) + capacityBytes(m_DrawnPose) + capacityBytes(m_DrawnPoseFull) +
               static_cast<u64>(m_CpuRootScratch.GetAllocatedSize()) + m_CasterPoseScratch.RetainedBytes() +
               m_CpuSkinScratch.RetainedBytes() + capacityBytes(m_CoatSegments) + capacityBytes(m_RestCentrelines) +
               capacityBytes(m_CoatVolumeScratch.Density) + capacityBytes(m_CoatVolumeScratch.Direction) +
               capacityBytes(m_CoatVolumeScratch.Body) + capacityBytes(m_CoatPackHalf) + capacityBytes(m_CoatPackFloat) +
               m_GuideExpansion.GetCpuBytes();
    }

    void GroomRenderPass::Execute(RGCommandContext& context)
    {
        OLO_PROFILE_FUNCTION();

        // The frame this Execute draws was STARTED by BeginFrame -- by
        // RenderPipeline, by the shadow pass's AcquireShadowCaster, or here when
        // neither ran (a test driving the pass directly). Consumed here, before
        // any early return, so the next consumer starts the next frame. Resetting
        // the stats or advancing the tick in here instead would wipe the caster
        // tallies the shadow pass wrote earlier this frame and hand it last
        // frame's tick (see BeginFrame).
        if (!m_FrameBegun)
        {
            StartFrame();
        }
        m_FrameBegun = false;

        // Prepared rest streams' vertices, a bounded share a frame, before
        // anything is bound (#1839).
        AdvanceRestUploads();

        if (const auto sceneHandle = GetPrimaryInputFramebufferHandle(); sceneHandle.IsValid())
        {
            if (auto resolved = context.ResolveFramebuffer(sceneHandle))
            {
                m_SceneFramebuffer = resolved;
            }
        }

        if (m_Requests.empty() || !m_SceneFramebuffer || !m_Shader || !m_ParamsUBO)
        {
            m_Requests = {};
            FinishStreamingFrame();
            ReleaseIdleScratch(true);
            PublishCacheStats();
            // The cache can still be over budget on a frame that draws nothing.
            m_Stats.CacheOverBudgetBytes = m_CacheBytes > m_CacheBudgetBytes ? m_CacheBytes - m_CacheBudgetBytes : 0;
            // Back within budget (a raised budget, an emptied cache) re-arms the
            // warning here too, not only in EvictToBudget.
            if (m_Stats.CacheOverBudgetBytes == 0)
                (void)m_CacheBudgetWarning.Observe(0);
            return;
        }

        // The coat-volume placeholder is a PRECONDITION, not a nicety -- see the
        // bind in the draw loop. A device that could not create a 1x1x1 RGBA
        // volume cannot serve this pass safely, so say so and draw nothing
        // rather than binding a descriptor of the wrong shape to a sampler3D.
        //
        // CHECKED HERE, before anything is bound, and taking the same exit the
        // empty-request case takes. An early return further down would leave
        // the framebuffer bound, the depth state changed and the request list
        // un-cleared -- a pass that fails safe must not leave the next one to
        // discover it.
        if (!m_CoatPlaceholder || !m_DeformPlaceholder)
        {
            OLO_CORE_ERROR_TAG("Groom",
                               "GroomRenderPass has no coat-shadow placeholder volume or no deformation "
                               "placeholder buffer; skipping the strand draws rather than binding a null resource.");
            m_Requests = {};
            FinishStreamingFrame();
            ReleaseIdleScratch(true);
            PublishCacheStats();
            // The cache can still be over budget on a frame that draws nothing.
            m_Stats.CacheOverBudgetBytes = m_CacheBytes > m_CacheBudgetBytes ? m_CacheBytes - m_CacheBudgetBytes : 0;
            // Back within budget (a raised budget, an emptied cache) re-arms the
            // warning here too, not only in EvictToBudget.
            if (m_Stats.CacheOverBudgetBytes == 0)
                (void)m_CacheBudgetWarning.Observe(0);
            return;
        }

        // THE ROOT FRAMES ARE DISPATCHED BEFORE ANYTHING IS BOUND (#1533 E1). A
        // GPU-rooted coat's upload ends in GroomRootFrames.comp, which binds its
        // own program, parameters and buffer -- and on Vulkan a dispatch ends
        // the rendering scope. Reached from the draw loop below, it left the
        // strand draw with the compute program bound and drew no coat at all.
        // The shadow pass usually acquires a coat first, which hid it: the coat
        // that vanished was the one that casts no shadow. Acquired here, the
        // loop's own acquire finds this frame's upload and only draws. A coat
        // whose guide stand-ins the GPU expands (#1589) dispatches too, so it is
        // acquired here for the same reason, its roots on the GPU or not.
        auto& gpuSubTimers = GPUPassTimerPool::GetInstance();
        if (m_GpuDeformation)
        {
            gpuSubTimers.BeginSubPass("RootFrames");
            m_BracketDeformUpload = true;
            for (const auto& request : m_Requests)
            {
                if (request.Groom && (request.GpuRootFrames || ExpandsGuidesOnGpu(request)) &&
                    request.BindingReject == GroomBindingRejectReason::None && IsDeformed(request) &&
                    AdmitFirstBuild(request))
                {
                    if (CacheEntry* entry = AcquireGpuDeformedGeometry(request, CacheKey(request, true)))
                    {
                        entry->ArrivalKey = ArrivalKey(request);
                    }
                }
            }
            m_BracketDeformUpload = false;
            gpuSubTimers.EndSubPass();
        }

        const auto intersectionDepth = m_IntersectionDepth.IsValid() ? context.ResolveTextureHandle(m_IntersectionDepth) : RHI::ResourceHandle{};
        const auto intersectionWater = m_IntersectionWaterDepth.IsValid() ? context.ResolveTextureHandle(m_IntersectionWaterDepth) : RHI::ResourceHandle{};
        const auto intersectionEntity = m_IntersectionEntity.IsValid() ? context.ResolveTextureHandle(m_IntersectionEntity) : RHI::ResourceHandle{};

        m_SceneFramebuffer->Bind();

        // The ACTIVE viewport, not the spec: under a DRS render scale the scene
        // target is bound at a sub-rectangle, and a coat drawn at the full spec
        // lands at a different scale from the body it grows on (#1430).
        const u32 viewportWidth = m_SceneFramebuffer->GetActiveViewportWidth();
        const u32 viewportHeight = m_SceneFramebuffer->GetActiveViewportHeight();
        context.SetViewport(0, 0, viewportWidth, viewportHeight);
        // Depth test AND depth write: this is what makes the coat compose
        // against the body and against ordinary opaque geometry through the
        // ordinary depth test, which is acceptance criterion 2. Blending is
        // OFF — every implemented mode resolves its coverage by discarding
        // whole fragments, so a blend would double-count what the discard
        // already decided.
        context.SetDepthTest(true);
        context.SetDepthMask(true);
        context.SetBlendState(false);
        // Ribbons are two-sided by construction: a camera-facing quad has no
        // meaningful winding, and culling one side halves the coat.
        context.SetCulling(false);
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);

        // All five scene MRT attachments. Writing a subset would leave the
        // others undefined, and attachment 4 in particular is blurred into
        // scene colour by SkinDiffusion.glsl — see glsl-shaders.md §4.
        constexpr std::array<u32, 5> kAttachments{ 0u, 1u, 2u, 3u, 4u };
        context.SetDrawBuffers(kAttachments);

        m_Shader->Bind();

        // The scene's global IBL, bound EXPLICITLY rather than inherited — the
        // same decision, for the same reason, as the foliage draw's (see
        // CommandDispatch::DrawFoliageInstances). In a frame with lit meshes
        // TEX_USER_0 would usually already hold the irradiance cube, and
        // "usually" is the problem: reading it from Renderer3D's global IBL
        // state makes a coat's ambient independent of what drew before it.
        //
        // Cube, so the typed null kind matters: with no environment bound the
        // slot must answer as a black CUBE, and a 2D null sampler on a
        // samplerCube declaration is undefined behaviour, not a black read.
        // Persistent lifetime because the map is asset-owned rather than
        // graph-owned, so its heap offset is worth memoising.
        context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_USER_0, Renderer3D::GetGlobalIrradianceMapHandle(),
                                        RHI::HeapSlotLifetime::Persistent, {}, RHI::NullSamplerKind::Cube);

        // THE CLUSTER LIGHT LISTS (#1618), re-published from this frame's
        // snapshot, the way VolumetricFogPass takes them. ScenePass's
        // UnbindAfterShading empties bindings 9-12 and 18 after an active frame,
        // GPUScene's tables are the other tenant of 9 and 10, and every pass
        // that rebinds the shared scene resources uploads Enabled = 0 to 25 --
        // so by the time a coat draws, nothing of the cull is guaranteed to be
        // bound. The snapshot says Enabled = 0 whenever Forward+ is not live,
        // and the strand shader then walks the whole multi-light buffer.
        {
            const TiledForwardPlus::ShadingSnapshot lighting = Renderer3D::GetForwardPlus().CaptureShadingBindings();
            if (!m_ForwardPlusUBO)
            {
                m_ForwardPlusUBO = UniformBuffer::Create(UBOStructures::ForwardPlusUBO::GetSize(),
                                                         ShaderBindingLayout::UBO_FORWARD_PLUS);
            }
            m_ForwardPlusUBO->SetData(&lighting.Parameters, UBOStructures::ForwardPlusUBO::GetSize());
            m_ForwardPlusUBO->Bind();
            for (const Ref<StorageBuffer>& buffer : lighting.Buffers)
            {
                if (buffer)
                {
                    buffer->Bind();
                }
            }
            m_Stats.ClusteredLightLists = lighting.Parameters.Params.z != 0u;
        }

        // The frame's shadow inputs (#1323) -- the CSM array, the local-light
        // atlas, their comparison-off raw views and the Virtual Shadow Map's
        // sampling publish -- through the ONE function the queued PBR draws use,
        // because every site that stages a shadow-map offset has to agree about
        // the sampler state and the typed null kind or whichever pass ran last
        // silently wins (issue #691). BindForSampling inside it is equally
        // load-bearing: VirtualShadowResources.glsl is a shared header the
        // strand shader includes, so its buffers must have an occupant even with
        // VSM off, or the RHI substitutes a null block and logs per shader.
        //
        // UNCONDITIONAL, not gated on a groom asking to receive: it publishes
        // into the same heap-offset table the flush below drains, and the
        // shader's declarations are unconditional either way. The routing lane
        // (u_GroomCoatModes.y), not the binding, decides whether any of it is
        // sampled.
        CommandDispatch::BindSceneShadowTextures();

        // THE OPAQUE COPIES (#1533): the cascades and the local-light atlas as
        // they stood before any groom cast into them, which ShadowRenderPass
        // copied into the upper layers of the same arrays this frame
        // (ShadowMap::OPAQUE_CSM_LAYER_BASE). A strand samples them WHERE IT IS,
        // so the body it grows on and every other opaque caster shadow it, and
        // the fur -- which the density volume already counts -- is not in them;
        // the full maps in the lower layers stay bound beside them for another
        // groom's fur, sampled at the coat's light-exit point.
        ShadowMap& shadowMap = Renderer3D::GetShadowMap();
        const bool opaqueCascades = shadowMap.IsOpaqueCopyWritten(ShadowMap::OpaqueCopy::Cascades);
        const bool opaqueAtlas = shadowMap.IsOpaqueCopyWritten(ShadowMap::OpaqueCopy::Atlas);
        // How many coats cast into the maps this frame: a receiver looks for
        // another's fur only when there is one (#1533).
        // A fading coat's outgoing copy (#1612) is the same coat, not another.
        const auto castingGrooms = static_cast<u32>(std::ranges::count_if(
            m_Requests, [](const GroomStrandRequest& request)
            { return request.CastsSceneShadow && !request.IsCrossFadeSecondary(); }));
        context.FlushHeapOffsets();

        // Camera-relative rendering (#429). Every world matrix the GPU sees is
        // relative to this point, including the one behind u_ViewProjection
        // (RenderPipeline.cpp's MakeViewProjectionRelative) and the light
        // positions in the multi-light UBO (Renderer3D::UploadMultiLightUBO).
        // A groom whose model matrix stayed absolute would be drawn offset from
        // the body it grows on, and lit from a direction shifted by the same
        // amount — invisible near the world origin, which is where every test
        // scene sits, and wrong everywhere else.
        const glm::vec3 renderOrigin = Renderer3D::GetRenderOrigin();
        const glm::vec4 ambientLadder = DeferredLightingPass::AmbientLadderControls();

        // Coat volumes resident across the WHOLE cache, against
        // kMaxResidentCoatVolumes. Seeded from the cache rather than from zero:
        // a groom that stopped being visible still holds its volume, and
        // counting only this frame's draws let the resident set grow past the
        // cap indefinitely while BudgetExhausted stayed at zero.
        //
        // AcquireCoatVolume maintains it from here — it is the only place that
        // creates or reclaims one.
        u32 residentCoatVolumes = CountResidentCoatVolumes();
        // The rebuild budget's frame (#1594) is the PHYSICAL frame: every
        // view's pass of one frame spends one budget, and a coat waiting in one
        // view keeps its place while another renders. The pass tick guards a
        // host that leaves the frame index fixed: kMaxPassesPerFrame passes of
        // one index start the next frame anyway.
        m_CoatRebuildBudget.SetPerFrame(m_CoatRebakePolicy.MaxRebuildsPerFrame);
        // A positive budget is at least 1 us: zero is "no cost cap".
        const f64 bakeBudgetMs = static_cast<f64>(m_CoatRebakePolicy.MaxBakeMillisecondsPerFrame);
        m_CoatRebuildBudget.SetCostBudgetMicroseconds(
            bakeBudgetMs > 0.0 ? std::max<u64>(static_cast<u64>(std::llround(bakeBudgetMs * 1000.0)), 1u) : 0u);
        if (m_CoatRebuildBudget.BeginFrame(m_FrameState.FrameIndex, m_CacheTick))
        {
            m_CoatDeferralsReported = 0;
        }

        // A FADING COAT'S TWO TIERS ARE DRAWN PREPASS, PREPASS, SHADE, SHADE
        // (#1612), not prepass-shade per tier. The two tiers cover the same
        // pixels through complementary masks, and a tier whose depth prepass
        // runs AFTER the other tier's shading draw over those pixels loses the
        // early depth rejection its own shading draw relies on: measured on the
        // dog at its hand-over (Release, Vulkan and GL alike), the second tier's
        // shading cost what it costs with no prepass at all -- 2.2 ms for the
        // window against 0.75 ms for the two tiers drawn alone. Neither mask
        // granularity (2x2, 8x8) nor tier order removed it; holding the first
        // tier's shading draw until the second's prepass is down did (0.43 ms).
        //
        // What a draw binds OF ITS OWN is exactly StrandDrawBindings plus its
        // parameters; everything else the loop binds is the frame's. So a held
        // draw replays correctly whatever ran in between, and one bind serves
        // the request's own draw, the replay, and the restore after it. The
        // held entry outlives the partner's acquire: the cache erases only the
        // acquiring key's own entry, and the coat-volume reclaim skips every
        // entry used this frame.
        struct StrandDrawBindings
        {
            const CacheEntry* Entry = nullptr;
            RHI::ResourceHandle CoatVolume{};
            RHI::ResourceHandle CoatBody{};
            bool GpuDeformed = false;
        };
        struct HeldShade
        {
            UBOStructures::GroomStrandParamsUBO Params;
            StrandDrawBindings Bindings;
            i32 EntityID = -1;
        };
        std::optional<HeldShade> heldShade;
        const auto bindStrandDraw = [&](const StrandDrawBindings& bindings)
        {
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GROOM_COAT_VOLUME, bindings.CoatVolume,
                                            RHI::HeapSlotLifetime::Persistent);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_GROOM_COAT_BODY, bindings.CoatBody,
                                            RHI::HeapSlotLifetime::Persistent);
            context.FlushHeapOffsets();
            // BOUND BEFORE EVERY DRAW, never trusted to survive: the number is
            // shared with the terrain VT (ShaderBindingLayout.h,
            // SSBO_GROOM_DEFORMATION). Execute refuses to run without the
            // placeholder, so one of the two is always there.
            (bindings.GpuDeformed ? bindings.Entry->DeformGpu : m_DeformPlaceholder)->Bind();
            bindings.Entry->Array->Bind();
        };
        const auto drawStrandShade = [&](const CacheEntry& entry, const UBOStructures::GroomStrandParamsUBO& params,
                                         bool afterPrepass)
        {
            m_ParamsUBO->SetData(&params, UBOStructures::GroomStrandParamsUBO::GetSize());
            m_ParamsUBO->Bind();
            RenderCommand::SetColorMask(true, true, true, true);
            RenderCommand::SetDepthFunc(afterPrepass ? RHI::CompareOp::Equal : RHI::CompareOp::Less);
            context.SetDepthMask(!afterPrepass);
            gpuSubTimers.BeginSubPass("StrandShade");
            context.DrawIndexed(entry.Array, entry.Stats.IndexCount);
            gpuSubTimers.EndSubPass();
        };
        const auto replayHeldShade = [&]()
        {
            if (heldShade.has_value())
            {
                bindStrandDraw(heldShade->Bindings);
                drawStrandShade(*heldShade->Bindings.Entry, heldShade->Params, true);
                heldShade.reset();
            }
        };

        for (const auto& request : m_Requests)
        {
            // A held draw whose partner is not this request (the partner was
            // skipped, or drew nothing) shades now, before anything of this
            // request runs: never after an unrelated coat's prepass.
            if (heldShade.has_value() &&
                !(request.IsCrossFadeSecondary() && request.EntityID == heldShade->EntityID))
            {
                replayHeldShade();
            }
            if (!request.Groom)
            {
                continue;
            }

            const GroomCompositionDecision decision = DecideComposition(request.RequestedMode);
            // THE OUTGOING COPY OF A FADING COAT (#1612) IS THE SAME GROOM. What
            // it draws is cost and is counted as such (strands, segments, bytes);
            // everything counted per GROOM -- composition, binding, deformation,
            // simulation, coat shadow, LOD, lighting, groom totals -- is counted
            // once, by the primary.
            const bool perGroom = !request.IsCrossFadeSecondary();
            if (perGroom)
            {
                m_Stats.Composition.Record(decision);
            }

            // Counted BEFORE the geometry is acquired, so a refused binding is
            // reported even on a frame whose groom produced no geometry at all.
            // Counting it after the `continue` below is how a counter that means
            // "a coat is stuck at its bind pose" reads zero on exactly the
            // frames it matters.
            if (perGroom && request.BindingReject != GroomBindingRejectReason::None)
            {
                ++m_Stats.GroomsBindingRefused;
            }
            if (perGroom && IsDeformed(request))
            {
                ++m_Stats.GroomsDeformed;
                m_Stats.CurveSelectMicroseconds += request.CurveSelectMicroseconds;
                m_Stats.RootEvaluateMicroseconds += request.RootEvaluateMicroseconds;
                // A coat whose roots the producer left to the pass is counted
                // where the pass evaluates them (UploadDeformation): the
                // producer's own counts cover only the simulation's guides.
                if (!request.GpuRootFrames)
                {
                    m_Stats.RootsDeformed += request.DeformationStats.RootsDeformed;
                    m_Stats.RootsHeldAtRest += request.DeformationStats.RootsHeldDegenerate;
                }
                if (!request.DeformationStats.HasHistory)
                {
                    ++m_Stats.GroomsHistoryRejected;
                }
            }

            // The guide simulation (#1250), counted HERE and for the same
            // reason the binding is: a coat whose solver refused produced no
            // geometry, and a counter that means "this coat is not moving"
            // must not read zero on exactly the frames it matters.
            if (perGroom && request.Influence)
            {
                const GroomSimulationStats& simulation = request.SimulationStats;
                ++m_Stats.GroomsSimulated;
                m_Stats.GuidesSimulated += simulation.GuidesSimulated;
                m_Stats.GuidePointsSimulated += simulation.PointsSimulated;
                m_Stats.SimulationContacts += simulation.ContactsResolved;
                m_Stats.GuidesWithHeldRoots += simulation.GuidesWithHeldRoots;
                m_Stats.GuidesStiffnessCapped += simulation.GuidesStiffnessCapped;
                m_Stats.SimulationSteps += simulation.StepsTaken;
                m_Stats.SimulationMicroseconds += simulation.SolveMicroseconds;
                m_Stats.SimulationStepsClamped =
                    m_Stats.SimulationStepsClamped || simulation.StepsClamped;
                if (simulation.Reseeded)
                {
                    ++m_Stats.SimulationReseeds;
                }
                // The WORST over every groom, and the TIGHTEST tolerance any of
                // them declared: one coat out of contract must not be averaged
                // away by nine that are in it.
                if (std::abs(simulation.MaxStretchRatio - 1.0f) >
                    std::abs(m_Stats.WorstStretchRatio - 1.0f))
                {
                    m_Stats.WorstStretchRatio = simulation.MaxStretchRatio;
                }
                m_Stats.WorstRestDeviation =
                    std::max(m_Stats.WorstRestDeviation, simulation.MaxRestDeviation);
                m_Stats.DeclaredStretchTolerance =
                    std::min(m_Stats.DeclaredStretchTolerance, request.SimulationStretchTolerance);
            }

            CacheEntry* entry = AcquireStagedGeometry(request);
            if (entry == nullptr || !entry->Array)
            {
                continue;
            }
            if (perGroom && entry->GpuDeformed)
            {
                ++m_Stats.GroomsGpuDeformed;
            }

            // Coat self-shadowing (#1248). The bake, the shadow LOD and the
            // decision all happen here because this is the only place that
            // knows what the frame actually resolved -- the same
            // producer/transport/consumer split the composition mode uses.
            //
            // The drawn pose is produced only for a coat that asked for a
            // shadow the pass can make: on the GPU path it is a CPU evaluation
            // of every drawn segment (#1427), which a coat with no self-shadow
            // has no use for.
            // BAKED AT REST (#1533): only the GPU-deformed stream carries each
            // vertex's bind point, so only its draw can look a rest volume up;
            // every other deformed coat keeps the pose bake, and its CPU pose.
            const bool bakeAtRest = request.CoatBakeAtRest && entry->GpuDeformed;
            const bool wantsPose = !bakeAtRest && IsDeformed(request) &&
                                   request.CoatShadow != GroomCoatShadowTechnique::None &&
                                   GroomCoatShadowModeIsImplemented(request.CoatShadow);
            // GroomPass/CoatVolumes (#1589): the pose and the coat volume's
            // bake and upload, which had no bracket of their own, so whatever
            // of them reached the GPU timeline was GroomPass time no sub-pass
            // owned. Only for a coat that asks for a volume: every bracket takes
            // one of GPUPassTimerPool's per-frame slots.
            const bool bracketCoat = request.CoatShadow != GroomCoatShadowTechnique::None;
            if (bracketCoat)
            {
                gpuSubTimers.BeginSubPass("CoatVolumes");
            }
            const std::span<const GroomCoatShadow::CoatSegment> drawnPose =
                wantsPose ? AcquireDrawnPose(request, *entry) : std::span<const GroomCoatShadow::CoatSegment>{};
            const GroomCoatShadowDecision coatDecision =
                AcquireCoatVolume(request, *entry, residentCoatVolumes, drawnPose, bakeAtRest);
            if (bracketCoat)
            {
                gpuSubTimers.EndSubPass();
            }
            if (perGroom)
            {
                m_Stats.CoatShadow.Record(coatDecision);
            }
            // From whatever applied the guides, not from the request: the
            // interpolation happens in BuildGroomStrandMesh on the CPU path and
            // in the vertex shader on the GPU one, and the pack that feeds the
            // shader counts the same predicate the build did (#1250).
            if (entry->GpuDeformed)
            {
                const GroomDeformFrameStats& frame = entry->DeformCpu.GetFrameStats();
                m_Stats.StrandsSimulated += frame.StrandsSimulated;
                m_Stats.StrandsUnguided += frame.StrandsUnguided;
            }
            else
            {
                m_Stats.StrandsSimulated += entry->Stats.StrandsSimulated;
                m_Stats.StrandsUnguided += entry->Stats.StrandsUnguided;
            }
            const bool coatActive =
                coatDecision.Effective != GroomCoatShadowTechnique::None && entry->CoatVolume != nullptr;
            if (coatActive)
            {
                // A shared rest bake (#1594) once a frame, however many draw it.
                if (SharedCoatVolume* shared = entry->CoatShared.Raw(); shared != nullptr)
                {
                    if (shared->BytesCountedTick != m_CacheTick)
                    {
                        shared->BytesCountedTick = m_CacheTick;
                        m_Stats.CoatShadow.ResidentBytes += shared->Bytes;
                    }
                }
                m_Stats.CoatShadow.ResidentBytes += entry->CoatBytes;
                m_Stats.CoatShadow.ResolutionInForce = std::max(m_Stats.CoatShadow.ResolutionInForce,
                                                                entry->CoatResolution);
                m_Stats.CoatShadow.LodStepInForce = std::max(m_Stats.CoatShadow.LodStepInForce, entry->CoatLodStep);
                m_Stats.CoatShadow.MaxAgeFrames = std::max(
                    m_Stats.CoatShadow.MaxAgeFrames, static_cast<u32>(m_CacheTick - entry->CoatBuiltTick));
                m_Stats.CoatShadow.MaxDriftVoxels = std::max(m_Stats.CoatShadow.MaxDriftVoxels, entry->CoatDriftVoxels);
                if (bakeAtRest)
                {
                    m_Stats.CoatShadow.BodyVoxelsInForce = std::max(m_Stats.CoatShadow.BodyVoxelsInForce,
                                                                    entry->CoatBodyVoxels);
                }
            }

            // ALWAYS A REAL 3D TEXTURE, never a null handle. The shader
            // declares the sampler unconditionally, and NullSamplerKind has no
            // Texture3D arm -- so a null here would hand a 2D null descriptor
            // to a sampler3D declaration, which is undefined behaviour rather
            // than a black read (the same trap the irradiance cube's explicit
            // Cube kind exists to avoid). The placeholder is therefore a
            // PRECONDITION of drawing at all: Execute refuses to run without
            // one rather than binding something of the wrong shape.
            if (coatActive && entry->CoatShared)
            {
                // A shared bake is never rewritten; this is for the memory
                // report's demand figure.
                entry->CoatShared->Bound = true;
                entry->CoatShared->LastBoundFrame = m_FrameState.FrameIndex;
            }
            else if (coatActive)
            {
                // What the ring must not rewrite while a recording still to be
                // submitted can read it (BakeCoatVolume).
                CacheEntry::CoatVolumeSlot& bound = entry->CoatRing[entry->CoatSlot];
                bound.Bound = true;
                bound.LastBoundFrame = m_FrameState.FrameIndex;
            }
            const RHI::ResourceHandle coatVolumeHandle =
                coatActive ? entry->CoatVolume->GetRHIHandle() : m_CoatPlaceholder->GetRHIHandle();
            // The body (#1533), under the same precondition: its placeholder
            // -- no body, open sky -- stands in whenever this draw's volume
            // holds none.
            const RHI::ResourceHandle coatBodyHandle = coatActive && entry->CoatBody
                                                           ? entry->CoatBody->GetRHIHandle()
                                                           : m_CoatBodyPlaceholder->GetRHIHandle();

            // ── The coverage compensation (#1252) ───────────────────
            //
            // IN THE STREAM, PER ROLE, since #1428: the budget thins each role
            // at its own stride, so the build widens each role's strands by the
            // inverse of what that role's stride kept
            // (GroomRoleWidthCompensation). What used to be applied here -- one
            // number for the whole groom -- widened guard hair the budget had
            // not thinned. What is left here is the counters; they come out of
            // the cache entry's own build stats, from the ACHIEVED fraction per
            // role (rule 2).
            //
            // m_WidthScale stays the authoring lever it always was: a unit-scale
            // correction, never folded together with a density correction.
            bool compensationCapped = false;
            const f32 widthCompensation = GroomMaxRoleWidthCompensation(
                entry->Stats, request.Build.MaxWidthCompensation, &compensationCapped);

            // ── The LOD counters (#1252) ────────────────────────────
            //
            // Recorded HERE rather than where the decision was made, because
            // criterion 4 asks for cost and memory BY REPRESENTATION and only
            // this point knows both the tier and what it cost. A groom that
            // produced no geometry never reaches here and is therefore not
            // counted against a representation it did not draw.
            const auto tier = static_cast<sizet>(request.Lod.Representation);
            if (perGroom)
            {
                m_Stats.Lod.Record(request.Lod);
            }
            m_Stats.Lod.StrandsByRepresentation[tier] += entry->Stats.StrandsSelected;
            // ONCE PER ENTRY PER FRAME, not once per draw: see
            // CacheEntry::BytesCountedTick. The tick is the pass's own
            // monotonic counter, so an entry drawn by two entities this frame
            // contributes its allocation once and the figure stays a RESIDENT
            // byte count rather than a sum of draws.
            if (entry->BytesCountedTick != m_CacheTick)
            {
                entry->BytesCountedTick = m_CacheTick;
                m_Stats.Lod.BytesByRepresentation[tier] += entry->Bytes;
            }
            // A shared rest stream (#1427) is resident ONCE however many
            // entities draw it, so it is counted once per frame, by the stream.
            if (entry->Rest && entry->Rest->BytesCountedTick != m_CacheTick)
            {
                entry->Rest->BytesCountedTick = m_CacheTick;
                m_Stats.Lod.BytesByRepresentation[tier] += entry->Rest->Bytes;
            }
            m_Stats.Lod.MaxWidthCompensation =
                std::max(m_Stats.Lod.MaxWidthCompensation, widthCompensation);
            // A coat with a role AT the cap is genuinely thinner than it was
            // authored, and criterion 1 is a claim about exactly that. The cap
            // went through GroomLodWidthCompensation's sanitising, so this
            // cannot be true because an author typed a NaN.
            if (compensationCapped)
            {
                ++m_Stats.Lod.GroomsAtCompensationCap;
            }

            const f32 axisX = glm::length(glm::vec3(request.Transform[0]));
            const f32 axisY = glm::length(glm::vec3(request.Transform[1]));
            const f32 axisZ = glm::length(glm::vec3(request.Transform[2]));
            // The mean axis length, matching GroomCoverage::ProjectGroom and
            // AlembicGroomImporter's convention for a non-uniform transform.
            // One scalar cannot describe an anisotropically scaled strand, and
            // the three places that scale a width must at least be wrong the
            // same way.
            const f32 objectScale = (axisX + axisY + axisZ) / 3.0f;

            UBOStructures::GroomStrandParamsUBO params;
            params.Model = MakeModelRelative(request.Transform, renderOrigin);
            // The SAME origin for both, not last frame's: the previous-frame
            // clip matrix is itself made relative with the current origin
            // (RenderPipeline.cpp), so a previous model relative to a different
            // point would emit a velocity equal to the origin's jump on every
            // cell crossing — a whole-screen smear once per grid cell.
            params.PrevModel = MakeModelRelative(request.PreviousTransform, renderOrigin);
            params.Color = glm::vec4(request.Color, 1.0f);
            const bool fadeActive = NeedsSoftIntersectionInputs(request) && intersectionDepth.IsValid();
            params.IDs = glm::ivec4(request.EntityID, fadeActive && intersectionEntity.IsValid() ? request.IntersectionBodyEntityID : -1, 0, 0);
            params.Viewport = glm::vec4(static_cast<f32>(viewportWidth), static_cast<f32>(viewportHeight),
                                        GroomCardCoverageGrowthBlend(request), GroomStrandStrideCap(request));
            params.RampWidth =
                glm::vec4(request.RampFloor, request.WidthScale, objectScale, request.AlphaCutoff);
            f32 fadeDistance = request.IntersectionFadeDistance;
            // Measure only when the fade will be used: the measurement samples
            // the whole groom, and an inactive fade zeroes the result below.
            if (fadeActive && request.AutomaticIntersectionDistance && request.Groom)
            {
                // Sample shaped BASE fibres once per geometry/coat digest.
                // Card widening and visibility budgets do not change the band.
                const glm::mat3 linear(request.Transform);
                if (!entry->IntersectionDimensions || !GroomIntersectionMetricMatches(*entry->IntersectionDimensions, linear))
                {
                    const GroomCoatContext coat{ &request.Coat, request.Groom->GetGroupCoats() };
                    entry->IntersectionDimensions = MeasureGroomIntersectionDimensions(*request.Groom, &coat, linear);
                }
                const auto& dimensions = *entry->IntersectionDimensions;
                fadeDistance = GroomIntersectionDistance(dimensions.MeanDiameter * request.WidthScale * objectScale,
                                                         dimensions.MeanLength);
            }
            if (!fadeActive || !std::isfinite(fadeDistance))
                fadeDistance = 0.0f;
            params.SoftIntersection = glm::vec4(std::clamp(fadeDistance, 0.0f, 10.0f),
                                                ProtectedRootFraction(request.IntersectionProtectedRoot),
                                                fadeActive && intersectionWater.IsValid() ? 1.0f : 0.0f, 0.0f);
            // The rung the body's ambient ladder takes (#1618): the same
            // controls the deferred pass, the terrain and the foliage read.
            params.Ambient = glm::vec4(glm::vec2(ambientLadder), 0.0f, 0.0f);
            // The coat's wetness (#1615): the fibre's optical response per
            // vertex, from the same frame the deformation laid it down with.
            {
                const GroomDeformWetRecord wet =
                    MakeGroomDeformWetRecord(request.Wetness, request.WetResponse, request.WetGravity);
                params.WetState = wet.Frame;
                params.WetHeight = wet.Height;
                const GroomWetResponse& response = request.WetResponse;
                const auto sane = [](f32 value, f32 lo, f32 hi, f32 fallback)
                { return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback; };
                params.WetResponse = glm::vec4(
                    sane(response.Absorption, GroomWetnessLimits::MinAbsorption, GroomWetnessLimits::MaxAbsorption, 1.0f),
                    sane(response.Roughness, 0.05f, 1.0f, 1.0f), sane(response.Azimuthal, 0.05f, 1.0f, 1.0f), 0.0f);
            }
            params.ModeFrame = glm::ivec4(static_cast<i32>(decision.Effective),
                                          static_cast<i32>(m_FrameState.FrameIndex),
                                          static_cast<i32>(kStochasticSeed), 0);
            // The cross-fade mask (#1612): both draws of this request, the
            // depth prepass and the shading pass, discard the same fragments,
            // and so do this coat's colour, velocity and G-buffer outputs.
            params.CrossFade = MakeGroomCrossFadeLane(request);

            // The DERIVED fibre parameters, straight across. Nothing is
            // recomputed here: Scene built them once with the same
            // MakeGroomFibreParams the tests and the analysis call, so the
            // shader, the CPU model and the measured numbers cannot drift.
            params.FibreSigmaEta = glm::vec4(request.Fibre.SigmaA, request.Fibre.Eta);
            // w: the sky's IBL intensity, the scale every lit surface's IBL
            // rung applies to the same cube (#1450). Without it the sky slider
            // moved the body and left its coat where it was.
            params.FibreLobe = glm::vec4(request.Fibre.V[0], request.Fibre.S, request.Fibre.Intensity,
                                         Renderer3D::GetGlobalIBLIntensity());
            params.FibreSinAlpha = glm::vec4(request.Fibre.Sin2kAlpha[0], request.Fibre.Sin2kAlpha[1],
                                             request.Fibre.Sin2kAlpha[2], 0.0f);
            params.FibreCosAlpha = glm::vec4(request.Fibre.Cos2kAlpha[0], request.Fibre.Cos2kAlpha[1],
                                             request.Fibre.Cos2kAlpha[2], 0.0f);
            // .w: the cost matrix's DIAGNOSTIC substitutions (#1533), zero in
            // every shipped frame -- 1 skips the coat march, 2 a constant fibre.
            const i32 substitutions = (Levers::GroomNoCoatMarch() ? 1 : 0) | (Levers::GroomConstantFibre() ? 2 : 0);
            params.FibreModes = glm::ivec4(request.Lit ? 1 : 0, static_cast<i32>(request.Fibre.HSamples),
                                           static_cast<i32>(request.FibreDebug), substitutions);
            // The per-strand pigment (#1558), for the one mode that reads it.
            static_assert(kGroomFibrePigmentTableSize == 4u * std::tuple_size_v<decltype(params.FibrePigmentTable)>);
            if (request.Fibre.PerStrand)
            {
                params.FibrePigment = glm::vec4(request.Fibre.PigmentBase, 1.0f);
                for (u32 i = 0; i < kGroomFibrePigmentTableSize; ++i)
                {
                    params.FibrePigmentTable[i / 4u][static_cast<glm::length_t>(i % 4u)] = request.Fibre.PigmentTable[i];
                }
            }

            // THE RECEIVE LANE GOES UP ON EVERY DRAW (#1323), outside the block
            // below: whether this coat samples the scene's shadow is a different
            // question from whether it has a density volume.
            // A BITFIELD (#1533): 1 receives, 2 the cascades bound are the
            // OPAQUE copy, 4 the atlas bound is. Where a bit is set the strand
            // samples that map at itself; a map without its bit (VSM, or a copy
            // that could not be made) keeps the light-exit receiver.
            // 8: another coat casts this frame, so the full map past this coat's
            // light-exit point may hold its fur (#1533).
            const bool otherFur =
                !Levers::FaultGroomNoOtherFur() && castingGrooms > (request.CastsSceneShadow ? 1u : 0u);
            params.CoatModes.y = !request.ReceivesSceneShadow
                                     ? 0
                                     : (1 | (opaqueCascades ? 2 : 0) | (opaqueAtlas ? 4 : 0) | (otherFur ? 8 : 0));
            if (request.ReceivesSceneShadow)
            {
                m_Stats.GroomsShadowedByOpaqueCascades += opaqueCascades ? 1u : 0u;
                m_Stats.GroomsShadowedByOpaqueAtlas += opaqueAtlas ? 1u : 0u;
            }

            // The coat's OBJECT BOX serves two independent consumers, so it is
            // filled when EITHER wants it:
            //
            //   * the density march (#1248), gated by CoatModes.x, which needs a
            //     built and bound volume; and
            //   * the receiver OFFSET (#1323), gated by CoatModes.z, which needs
            //     only that this groom is a CASTER.
            //
            // THE SECOND GATE IS CASTING AND NOT THE VOLUME, and #1380 measured
            // it: with the offset tied to the volume, a caster with no volume kept
            // the fragment as its receiver and the evidence coat fell from 44.98
            // mean luma to 0.22. A shadow map is a BINARY visibility test and a
            // coat is not binary, so every strand behind the outermost widened
            // ribbon read as fully shadowed -- the black coat
            // groom-coat-self-shadowing.md rule 10 forbids.
            //
            // Everything else stays at its INACTIVE default when neither consumer
            // wants it -- the structural fallback technique-selection-seams.md
            // asks for, rather than a flag someone has to remember to reset on
            // each early return.
            const bool wantsObjectBox = coatActive || request.CastsSceneShadow;
            if (wantsObjectBox)
            {
                // RIGID world -> object. Built from the RENDER-RELATIVE model
                // matrix, because v_WorldPos in the shader is render-relative
                // too (issue #429); inverting the absolute transform instead
                // would march from a point offset by the render origin, which
                // is invisible near the world origin -- where every test scene
                // sits -- and wrong everywhere else.
                //
                // The scale is divided out rather than inverted with it: the
                // march compares ANGLES in this space against each voxel's mean
                // fibre direction, and a scale in the rotation would tilt every
                // fibre by an amount that depends on which way the ray points.
                glm::mat4 modelRelative = params.Model;
                glm::vec3 axisLengths{ glm::length(glm::vec3(modelRelative[0])),
                                       glm::length(glm::vec3(modelRelative[1])),
                                       glm::length(glm::vec3(modelRelative[2])) };
                const bool degenerate = axisLengths.x <= 1.0e-8f || axisLengths.y <= 1.0e-8f ||
                                        axisLengths.z <= 1.0e-8f;
                if (!degenerate)
                {
                    glm::mat3 rotation(glm::vec3(modelRelative[0]) / axisLengths.x,
                                       glm::vec3(modelRelative[1]) / axisLengths.y,
                                       glm::vec3(modelRelative[2]) / axisLengths.z);
                    const glm::vec3 translation = glm::vec3(modelRelative[3]);
                    const glm::mat3 inverseRotation = glm::transpose(rotation);
                    // The object-space point is recovered at the OBJECT scale
                    // the bake used, so the mean axis length divides here and
                    // the bounds below stay in the units BuildCoatSegments
                    // emitted.
                    const f32 meanScale = (axisLengths.x + axisLengths.y + axisLengths.z) / 3.0f;
                    glm::mat4 worldToObject(1.0f);
                    const glm::mat3 scaled = inverseRotation / meanScale;
                    worldToObject[0] = glm::vec4(scaled[0], 0.0f);
                    worldToObject[1] = glm::vec4(scaled[1], 0.0f);
                    worldToObject[2] = glm::vec4(scaled[2], 0.0f);
                    worldToObject[3] = glm::vec4(-(scaled * translation), 1.0f);

                    // THE VOLUME'S BOX WHEN THERE IS ONE, the coat's posed box
                    // otherwise. Both are in the same object space and both bound
                    // the same coat; the volume's is the one the march indexes, so
                    // it has to win wherever a march is happening. The posed box
                    // is the coat in THIS pose -- for a GPU-deformed coat it is
                    // derived from the posed roots, because the stream's own
                    // bounds are bind-local and describe no pose at all.
                    glm::vec3 boundsMin = entry->CoatBoundsMin;
                    glm::vec3 boundsMax = entry->CoatBoundsMax;
                    const bool haveBox = coatActive || PosedObjectBounds(request, *entry, boundsMin, boundsMax);
                    const glm::vec3 extent = boundsMax - boundsMin;
                    if (haveBox && extent.x > 0.0f && extent.y > 0.0f && extent.z > 0.0f)
                    {
                        const f32 voxelLength = entry->CoatVoxelSize;

                        params.CoatWorldToObject = worldToObject;
                        params.CoatBoundsMin = glm::vec4(boundsMin, request.CoatKappa);
                        params.CoatInvExtent =
                            glm::vec4(1.0f / extent, voxelLength * request.CoatStepVoxels);
                        // The box is usable, so the receiver may be offset by it.
                        // Written from the SUCCESS path, like every other lane
                        // here: a box that failed to resolve leaves this zero and
                        // the receiver stays at the fragment.
                        params.CoatModes.z = request.CastsSceneShadow ? 1 : 0;
                        // .x ONLY, and only with a volume: .y and .z are the
                        // scene-shadow lanes, and a whole-vector assign here would
                        // silently clear them.
                        if (coatActive)
                        {
                            params.CoatModes.x = static_cast<i32>(coatDecision.Effective);
                            // The volume is the coat AT REST: march it from each
                            // fragment's bind point (#1533, see the shader). Bit 2:
                            // it holds the body too, which the shader counts for
                            // every light no map answers for at the strand
                            // (OLO_GROOM_NO_COAT_BODY leaves it out, the A/B).
                            const bool holdsBody =
                                bakeAtRest && entry->CoatBodyVoxels > 0u && !Levers::GroomNoCoatBody();
                            // Bit 4: the draw is the card tier, whose ribbons stand for whole
                            // locks; the shader shades their sky as the members' (#1625).
                            const bool cardTier = request.Lod.Representation == GroomRepresentation::Card;
                            params.CoatModes.w = (bakeAtRest ? 1 : 0) | (holdsBody ? 2 : 0) | (cardTier ? 4 : 0);
                            // Dual scattering counts the neighbours through the
                            // volume, so it switches on here and nowhere else:
                            // the density factors are the only lanes the
                            // shader tests (#1533).
                            if (request.CoatMultipleScattering)
                            {
                                const GroomFibreDualScattering& dual = request.Fibre.Dual;
                                params.FibreForwardScatter = glm::vec4(dual.ForwardScatter, kGroomCoatDensityFactor);
                                params.FibreBackScatter =
                                    glm::vec4(dual.MultipleBackScatter, kGroomCoatBackDensityFactor);
                                params.FibreBackLobe = glm::vec4(dual.BackShift, dual.BackWidth, 0.0f, 0.0f);
                            }
                        }
                    }
                }
            }
            if (perGroom && request.Lit)
            {
                ++m_Stats.GroomsLit;
                m_Stats.FibreSamplesPerFragment = std::max(m_Stats.FibreSamplesPerFragment, request.Fibre.HSamples);
            }
            // UPLOAD, THEN BIND — in that order, every draw, the shape
            // CloudscapeRenderPass::UploadAndBindUBO established.
            //
            // Both halves are load-bearing and each was learned from a frame
            // that drew nothing:
            //
            //   * BINDING at all, because a UniformBuffer claims its binding
            //     point at CONSTRUCTION and nothing rebinds it, so by the time
            //     this pass runs the slot belongs to whoever constructed a
            //     buffer on it last. Without it the strand draws read another
            //     pass's bytes on OpenGL.
            //   * The ORDER, because the Vulkan backend's UBOs are
            //     arena-versioned: SetData mints a NEW allocation (ADR 0011
            //     §4), so binding first publishes the address of the PREVIOUS
            //     one. The draw then reads a zero viewport, every ribbon is
            //     widened by a garbage factor and lands off-screen, and the
            //     pass reports thousands of segments drawn while changing not
            //     one pixel — on Vulkan only, with no error anywhere.
            // ── GPU deformation (#1427) ─────────────────────────────
            //
            // Mode 1 only when this draw's rest stream AND frame buffer are both
            // in hand; every other draw — an unbound groom, the CPU-deformed
            // reference — goes up at mode 0, "the stream is final", and binds
            // the placeholder. The same structural default the coat lanes use.
            const bool gpuDeformedDraw = entry->GpuDeformed && entry->DeformGpu;
            if (gpuDeformedDraw)
            {
                const GroomDeformBufferLayout& layout = entry->DeformCpu.GetLayout();
                const GroomDeformFrameStats& frame = entry->DeformCpu.GetFrameStats();
                params.DeformModes = glm::ivec4(1, frame.Simulated ? 1 : 0, static_cast<i32>(layout.RootCount),
                                                static_cast<i32>(layout.SlotCount));
                params.DeformBases =
                    glm::ivec4(static_cast<i32>(layout.RootBase), static_cast<i32>(layout.SlotBase),
                               static_cast<i32>(layout.DisplacementBase), static_cast<i32>(frame.DisplacementCount));
            }
            const StrandDrawBindings bindings{ entry, coatVolumeHandle, coatBodyHandle, gpuDeformedDraw };
            bindStrandDraw(bindings);
            // Rebind after the coat's compute/upload work. Both draws and all
            // coats see the same pre-groom images; neither samples live depth.
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_POSTPROCESS_DEPTH, intersectionDepth,
                                            RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_USER_2, intersectionEntity,
                                            RHI::HeapSlotLifetime::FrameTransient);
            context.BindTextureOrHeapOffset(ShaderBindingLayout::TEX_UNDERWATER_WATER_DEPTH,
                                            intersectionWater.IsValid() ? intersectionWater : intersectionDepth,
                                            RHI::HeapSlotLifetime::FrameTransient);
            HeapBinding::FlushOffsets();

            // THE DEPTH PREPASS (#1533 E1): coverage and depth first, colour
            // writes off, then the shading draw at depth EQUAL with depth
            // writes off -- one shaded fragment per covered pixel instead of
            // one per overlapping strand. The same program in both draws (see
            // the shader), so the two depths are the same numbers. Upload,
            // then bind, before EACH draw: the lane differs and the Vulkan
            // UBO is arena-versioned (see above).
            //
            // OLO_GROOM_NO_DEPTH_PREPASS draws the shading pass alone at LESS
            // with depth writes on: the same fragments win, so it is the A/B
            // for whether the prepass pays for its second raster.
            const bool depthPrepass = !Levers::GroomNoDepthPrepass();
            if (depthPrepass)
            {
                params.ModeFrame.w = 1;
                m_ParamsUBO->SetData(&params, UBOStructures::GroomStrandParamsUBO::GetSize());
                m_ParamsUBO->Bind();
                RenderCommand::SetColorMask(false, false, false, false);
                RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
                context.SetDepthMask(true);
                // Timed apart (olo_perf_pass_timings sub-passes): what the
                // strands cost to rasterise, and what they cost to shade.
                gpuSubTimers.BeginSubPass("StrandPrepass");
                context.DrawIndexed(entry->Array, entry->Stats.IndexCount);
                gpuSubTimers.EndSubPass();
            }

            params.ModeFrame.w = 0;
            // The first of a fading pair holds its shading draw until its
            // partner's prepass is down (see HeldShade above). Scene places the
            // partner immediately after it, or resets the role to None when it
            // drops the partner; a primary with no partner after it is a broken
            // contract, and would quietly bring the lost early-Z back.
            const GroomStrandRequest* nextRequest =
                (&request + 1 < m_Requests.data() + m_Requests.size()) ? &request + 1 : nullptr;
            const bool partnerFollows =
                nextRequest != nullptr && nextRequest->IsCrossFadeSecondary() && nextRequest->EntityID == request.EntityID;
            const bool fadingPrimary = request.CrossFadeRole == GroomCrossFadeRole::Incoming;
            OLO_CORE_ASSERT(!fadingPrimary || partnerFollows,
                            "a fading coat's outgoing tier must follow its primary in the request list");
            if (depthPrepass && fadingPrimary && partnerFollows)
            {
                // Empty here: a held draw is replayed at the top of every
                // request that is not its partner, and this one is a primary.
                heldShade = HeldShade{ params, bindings, request.EntityID };
            }
            else
            {
                // A held primary shades first, under its own bindings; this
                // request's are then restored for its own shading draw.
                if (heldShade.has_value())
                {
                    replayHeldShade();
                    bindStrandDraw(bindings);
                }
                drawStrandShade(*entry, params, depthPrepass);
            }

            if (perGroom)
            {
                ++m_Stats.GroomsDrawn;
            }
            m_Stats.StrandsDrawn += entry->Stats.StrandsSelected;
            m_Stats.SegmentsDrawn += entry->Stats.SegmentCount;
            m_Stats.TrianglesDrawn += entry->Stats.SegmentCount * 2u;
        }

        // A held shading draw whose partner produced no geometry (or was
        // skipped) still shades: the primary tier is never lost for it.
        replayHeldShade();

        // Leave the state as the next pass expects to find it. The depth func
        // is reset for the same reason FoliageRenderPass resets it: a pass
        // that leaves a non-default compare behind breaks a later one in a way
        // that looks like the later one's bug. The depth MASK too: the shading
        // draws above end with depth writes off, and a later geometry pass
        // that inherits that renders with no depth (see
        // PreparedFullscreenPass).
        RenderCommand::SetDepthFunc(RHI::CompareOp::Less);
        context.SetDepthMask(true);
        CommandDispatch::InvalidateRenderStateCache();
        // This pass bound TEX_USER_0 through the RGCommandContext seam, which
        // does not go through the dispatcher's redundant-bind cache — so that
        // cache still believes whatever the last command-queue draw left there.
        // A later pass binding its own texture to the same slot would find a
        // matching entry and skip the bind, and would then sample this pass's
        // irradiance cube. Telling the cache the slot was clobbered is the
        // documented way out (CommandDispatch::InvalidateTextureSlot).
        CommandDispatch::InvalidateTextureSlot(ShaderBindingLayout::TEX_USER_0);
        CommandDispatch::InvalidateTextureSlot(ShaderBindingLayout::TEX_POSTPROCESS_DEPTH);
        CommandDispatch::InvalidateTextureSlot(ShaderBindingLayout::TEX_USER_2);
        CommandDispatch::InvalidateTextureSlot(ShaderBindingLayout::TEX_UNDERWATER_WATER_DEPTH);
        m_SceneFramebuffer->Unbind();

        // A change of dominant reason, not a per-frame line: the same warning
        // every frame is a log flood, and the thing worth knowing is that the
        // answer moved.
        const auto dominant = m_Stats.Composition.DominantFallbackReason();
        if (dominant != m_LastReportedReason)
        {
            m_LastReportedReason = dominant;
            if (dominant != GroomCompositionFallbackReason::None &&
                dominant != GroomCompositionFallbackReason::TemporalResolveUnavailable)
            {
                OLO_CORE_INFO("GroomRenderPass: {} of {} grooms are not on their requested composition mode — {}",
                              m_Stats.Composition.GroomsFellBack, m_Stats.Composition.GroomsConsidered,
                              ToString(dominant));
            }
        }

        ReleaseIdleScratch(m_Stats.GroomsDeformed == 0);

        // The bald case has its own latch and its own count (#1429), not the
        // dominant reason's: a groom that lost its resolve must be reported
        // even while another reason dominates, and the count must be the bald
        // grooms, not every fallback. A WARNING, because this fallback is not a
        // softer coat, it is NO coat: the opaque tier's hard cutoff draws no
        // strand narrower than a pixel, which at any real framing is every
        // strand (groom-strand-visibility.md rules 1 and 6). A scene with a
        // stochastic groom requests TAA itself, so reaching this means that
        // request was turned off or the TAA pass could not run.
        const u32 bald = m_Stats.Composition.ByReason[static_cast<sizet>(
            GroomCompositionFallbackReason::TemporalResolveUnavailable)];
        if (bald != m_LastReportedBaldGrooms)
        {
            m_LastReportedBaldGrooms = bald;
            if (bald > 0u)
            {
                OLO_CORE_WARN("GroomRenderPass: {} of {} grooms render BALD — {}. Enable TAA or a temporal upscaler, "
                              "or re-enable RendererSettings::HonourSceneTemporalResolveRequests",
                              bald, m_Stats.Composition.GroomsConsidered,
                              ToString(GroomCompositionFallbackReason::TemporalResolveUnavailable));
            }
        }

        // ONE LINE, ON A CHANGE, for the casting half of #1323 -- written by
        // ShadowRenderPass earlier in this frame into m_Stats.SceneShadow. The
        // same discipline as the composition fallback above: the same numbers
        // every frame are a log flood, and the thing worth knowing is that the
        // answer moved. What makes it worth logging at all is that a caster
        // family reaches a technique only if somebody wired it there and
        // NOTHING else detects the gap -- so a zero in one of the technique
        // counters, beside a non-zero GroomsCasting, is the detector, and it has
        // to be readable without the inspector.
        const GroomShadowCasterStats& shadowStats = m_Stats.SceneShadow;
        const bool tallyMoved =
            shadowStats.GroomsAskedToCast != m_LastReportedShadowStats.GroomsAskedToCast ||
            shadowStats.GroomsCasting != m_LastReportedShadowStats.GroomsCasting ||
            shadowStats.GroomsWithoutGeometry != m_LastReportedShadowStats.GroomsWithoutGeometry ||
            (shadowStats.CascadeDraws > 0u) != (m_LastReportedShadowStats.CascadeDraws > 0u) ||
            (shadowStats.AtlasDraws > 0u) != (m_LastReportedShadowStats.AtlasDraws > 0u) ||
            (shadowStats.VirtualShadowLevelDraws > 0u) != (m_LastReportedShadowStats.VirtualShadowLevelDraws > 0u) ||
            (shadowStats.VirtualShadowLocalLayerDraws > 0u) !=
                (m_LastReportedShadowStats.VirtualShadowLocalLayerDraws > 0u) ||
            (shadowStats.VirtualShadowLocalLights > 0u) != (m_LastReportedShadowStats.VirtualShadowLocalLights > 0u) ||
            shadowStats.VirtualShadowMapActive != m_LastReportedShadowStats.VirtualShadowMapActive;
        if (tallyMoved)
        {
            m_LastReportedShadowStats = shadowStats;
            if (shadowStats.GroomsAskedToCast > 0u)
            {
                OLO_CORE_INFO("GroomRenderPass: {} of {} groom(s) casting ({} had no geometry) — draws: {} cascade, "
                              "{} virtual-shadow level, {} virtual-shadow local layer ({} lamp(s) served by the "
                              "layers), {} atlas, casting {} of {} segments; the frame's directional technique is {}",
                              shadowStats.GroomsCasting, shadowStats.GroomsAskedToCast,
                              shadowStats.GroomsWithoutGeometry, shadowStats.CascadeDraws,
                              shadowStats.VirtualShadowLevelDraws, shadowStats.VirtualShadowLocalLayerDraws,
                              shadowStats.VirtualShadowLocalLights, shadowStats.AtlasDraws, shadowStats.SegmentsCast,
                              shadowStats.SegmentsWhole,
                              shadowStats.VirtualShadowMapActive ? "the Virtual Shadow Map" : "the CSM cascades");
            }
        }

        FinishStreamingFrame();
        // A coat that moved to another shared rest bake this frame may have
        // been the last holder of its old one; a walk may outlive its asset.
        PruneSharedCoatVolumes();
        PruneRestWalks();
        EvictToBudget();
        PublishCacheStats();
        ReportStagedBuilds();
        ReportCoatRebuildBudget();

        // Requests are per-frame; holding them would draw last frame's grooms
        // on a frame that published none.
        m_Requests = {};
    }

    void GroomRenderPass::ReportCoatRebuildBudget()
    {
        GroomCoatShadowStats& coat = m_Stats.CoatShadow;
        coat.RebuildBudget = m_CoatRebuildBudget.PerFrame();
        coat.RebuildsDeferred = m_CoatRebuildBudget.DeferredThisFrame();
        coat.RebuildsForced = m_CoatRebuildBudget.ForcedThisFrame();
        coat.BakeBudgetMicroseconds = m_CoatRebuildBudget.CostBudgetMicroseconds();
        coat.DriftRebakesDeferred = m_CoatRebuildBudget.DriftDeferredThisFrame();
        coat.DriftRebakesForcedOverBudget = m_CoatRebuildBudget.ForcedOverCostThisFrame();
        coat.MaxDeferredDriftVoxels = m_CoatRebuildBudget.MaxCarriedDriftVoxels();
        coat.DriftRebakesSettled = m_CoatRebuildBudget.SettledThisFrame();
        coat.RebuildsWaiting = m_CoatRebuildBudget.Waiting();
        coat.OldestRebuildWaitFrames = m_CoatRebuildBudget.OldestWaitFrames();
        coat.SharedVolumes = static_cast<u32>(m_SharedCoatVolumes.Num());
        // The frame's deferrals are counted across its views; a second view's
        // pass adds only those made since the first reported.
        const u32 newDeferrals = coat.RebuildsDeferred - std::min(coat.RebuildsDeferred, m_CoatDeferralsReported);
        m_CoatDeferralsReported = coat.RebuildsDeferred;
        // Said when a wave of deferred rebuilds starts and when it has drained,
        // not per frame: the counts per frame are in the stats. A stale volume
        // drawn while it waits is never silent.
        if (newDeferrals > 0u && !m_CoatDeferralWave)
        {
            m_CoatDeferralWave = true;
            m_CoatDeferralWaveStartTick = m_CacheTick;
            m_CoatDeferralWavePeak = coat.RebuildsWaiting;
            m_CoatDeferralWaveTotal = newDeferrals;
            OLO_CORE_INFO("GroomRenderPass: {} coat-volume rebuild(s) are over the budget of {} a frame and wait, the "
                          "oldest first; {} coat(s) draw the volume they already hold meanwhile",
                          coat.RebuildsWaiting, coat.RebuildBudget, coat.DrawnFromDeferredVolume);
        }
        else if (m_CoatDeferralWave)
        {
            m_CoatDeferralWavePeak = std::max(m_CoatDeferralWavePeak, coat.RebuildsWaiting);
            m_CoatDeferralWaveTotal += newDeferrals;
            if (coat.RebuildsWaiting == 0u)
            {
                m_CoatDeferralWave = false;
                OLO_CORE_INFO("GroomRenderPass: every deferred coat-volume rebuild is done, {} frame(s) after the "
                              "first wait ({} deferrals, at most {} waiting at once)",
                              m_CacheTick - m_CoatDeferralWaveStartTick, m_CoatDeferralWaveTotal,
                              m_CoatDeferralWavePeak);
            }
        }
    }

    void GroomRenderPass::BeginFrame()
    {
        // A RENDER WITH NO REQUESTS STARTS NO FRAME, exactly as when Execute owned
        // the reset and the tick: such a render culls this node and nothing
        // acquires from the cache, so the stats keep describing the last render
        // that drew grooms (the inspector's readout) and entries do not age.
        // Resetting unconditionally would blank every groom readout whenever a
        // second camera (a thumbnail, a game view) renders without grooms.
        if (m_Requests.empty())
        {
            return;
        }
        StartFrame();
    }

    void GroomRenderPass::StartFrame()
    {
        m_Stats.Reset();
        m_Stats.GroomsSubmitted = static_cast<u32>(std::ranges::count_if(
            m_Requests, [](const GroomStrandRequest& request)
            { return !request.IsCrossFadeSecondary(); }));
        // One tick per frame, 64-bit and owned by this pass. See m_CacheTick
        // for why GroomFrameState::FrameIndex cannot serve.
        ++m_CacheTick;
        m_FrameBegun = true;
        // The demotion's draws are this frame's (#1660): an Execute that
        // returned early never drained the last frame's.
        m_CacheDemotionDraws.Reset();

        m_FirstBuildVerdicts.clear();
        m_CachedArrivals.clear();
        m_FirstBuildsThisFrame = 0;
        m_RestStreamBuildsThisFrame = 0;
        for (const auto& [key, entry] : m_Cache)
        {
            if (entry.ArrivalKey != 0u)
            {
                m_CachedArrivals.insert(entry.ArrivalKey);
            }
        }
    }

    u64 GroomRenderPass::EvictableCacheBytes() const noexcept
    {
        // What this frame's EvictToBudget can still free, asked AT ADMISSION:
        // an entry nothing drew last frame and nothing has drawn yet this one.
        // Taken when the frame starts instead, an entry a returning coat
        // re-used mid-frame still counted, and arrivals waited for room that
        // eviction then could not free. A streaming admission's entry is never
        // evicted there, so it never counts.
        u64 bytes = 0;
        for (const auto& [key, entry] : m_Cache)
        {
            if (entry.StreamingKey == 0 && entry.LastUsedFrame + 1u < m_CacheTick)
            {
                bytes += entry.Bytes + entry.CoatBytes;
            }
        }
        return bytes;
    }

    u64 GroomRenderPass::ArrivalKey(const GroomStrandRequest& request) noexcept
    {
        u64 key = static_cast<u64>(static_cast<u32>(request.EntityID));
        key = (key ^ static_cast<u64>(request.Handle)) * 1099511628211ull;
        key = (key ^ (request.Binding ? static_cast<u64>(request.Binding->GetHandle()) : 0ull)) * 1099511628211ull;
        return key;
    }

    bool GroomRenderPass::AdmitFirstBuild(const GroomStrandRequest& request)
    {
        // Only a BOUND coat's entry is its own: an unbound groom's is shared by
        // every entity drawing that asset at that budget, and is built once.
        if (!IsDeformed(request))
        {
            return true;
        }
        const u64 arrival = ArrivalKey(request);
        if (const auto it = m_FirstBuildVerdicts.find(arrival); it != m_FirstBuildVerdicts.end())
        {
            return it->second == GroomFirstBuildVerdict::Admitted;
        }
        GroomFirstBuildInputs inputs;
        inputs.Cached = m_CachedArrivals.contains(arrival);
        inputs.NeedsRestStream = !inputs.Cached && m_GpuDeformation && !m_RestStreams.contains(RestStreamKey(request));
        inputs.FirstBuildsThisFrame = m_FirstBuildsThisFrame;
        inputs.RestStreamBuildsThisFrame = m_RestStreamBuildsThisFrame;
        inputs.MaxFirstBuilds = kFirstBuildsPerFrame;
        inputs.MaxRestStreamBuilds = kRestStreamBuildsPerFrame;
        inputs.CacheBytes = m_CacheBytes;
        inputs.CacheBudgetBytes = m_CacheBudgetBytes;
        // Walked only when it can matter: over budget, for an arriving coat.
        inputs.EvictableBytes = !inputs.Cached && m_CacheBytes > m_CacheBudgetBytes ? EvictableCacheBytes() : 0u;
        const GroomFirstBuildVerdict verdict = DecideGroomFirstBuild(inputs);
        if (verdict == GroomFirstBuildVerdict::Admitted && !inputs.Cached)
        {
            ++m_FirstBuildsThisFrame;
            m_RestStreamBuildsThisFrame += inputs.NeedsRestStream ? 1u : 0u;
        }
        m_FirstBuildVerdicts.emplace(arrival, verdict);
        return verdict == GroomFirstBuildVerdict::Admitted;
    }

    GroomRenderPass::CacheEntry* GroomRenderPass::AcquireStagedGeometry(const GroomStrandRequest& request)
    {
        if (!AdmitFirstBuild(request))
        {
            return nullptr;
        }
        CacheEntry* entry = AcquireGeometry(request);
        if (entry != nullptr && IsDeformed(request))
        {
            entry->ArrivalKey = ArrivalKey(request);
        }
        if (entry != nullptr)
        {
            // What the budget's demotion reads of this entry (#1660). A fade's
            // outgoing copy is the same coat: it names the coat, so a demoted
            // coat's strand tier still drawn through its fade counts as bytes
            // already given back, but it is never itself demoted.
            const bool strandTier = request.Lod.Representation == GroomRepresentation::Strand;
            const bool fading = request.IsCrossFadeSecondary();
            m_CacheDemotionDraws.Add({ entry, request.EntityID, request.ApparentPixelSize, strandTier, fading,
                                       strandTier && !fading && request.StreamingKey == 0 &&
                                           request.Lod.Reason != GroomLodFallbackReason::NotRequested &&
                                           request.Groom &&
                                           request.Groom->FindLodLevel(GroomRepresentation::Card) != nullptr,
                                       static_cast<u64>(m_FrameState.FrameIndex) + 1u, m_CacheDemotionFrames });
        }
        return entry;
    }

    void GroomRenderPass::ReportStagedBuilds()
    {
        for (const auto& [entity, verdict] : m_FirstBuildVerdicts)
        {
            m_Stats.GroomsAwaitingBuild += verdict != GroomFirstBuildVerdict::Admitted ? 1u : 0u;
            m_Stats.GroomsAwaitingBudget += verdict == GroomFirstBuildVerdict::Budget ? 1u : 0u;
        }
        // Said when a wave of arriving coats starts and when it has drained, not
        // per frame: the count per frame is in the stats.
        if (m_Stats.GroomsAwaitingBuild > 0u && !m_StagingWave)
        {
            m_StagingWave = true;
            m_StagingWaveStartTick = m_CacheTick;
            m_StagingWavePeak = m_Stats.GroomsAwaitingBuild;
            OLO_CORE_INFO("GroomRenderPass: {} bound coat(s) are waiting for their first build ({} held by the strand "
                          "cache budget); up to {} are built a frame, one new rest stream a frame, and a coat is not "
                          "drawn or cast until it is built",
                          m_Stats.GroomsAwaitingBuild, m_Stats.GroomsAwaitingBudget, kFirstBuildsPerFrame);
        }
        else if (m_StagingWave)
        {
            m_StagingWavePeak = std::max(m_StagingWavePeak, m_Stats.GroomsAwaitingBuild);
            if (m_Stats.GroomsAwaitingBuild == 0u)
            {
                m_StagingWave = false;
                OLO_CORE_INFO("GroomRenderPass: every arriving bound coat is built, {} frame(s) after the first one "
                              "waited (at most {} waited at once)",
                              m_CacheTick - m_StagingWaveStartTick, m_StagingWavePeak);
            }
        }
    }

    void GroomRenderPass::ReleaseIdleScratch(bool noDeformedGroom)
    {
        // The drawn-pose scratch keeps the capacity of the largest bound groom
        // it has served, 256 bytes a segment. Given back on a frame with no
        // bound groom, so a hero coat that left the scene does not pin its
        // stream for the rest of the session outside every budget -- and, like
        // the bake scratch, once it has idled kScratchIdleFrames frames (#1533):
        // a coat baked once, at rest, otherwise kept its bake's peak (the
        // walk's centrelines, the binned volume, its packed texels) for good.
        const auto idle = [this](u64 lastUsed)
        { return m_CacheTick > lastUsed + kScratchIdleFrames; };
        if (noDeformedGroom || idle(m_PoseScratchUsedTick))
        {
            std::vector<GroomStrandVertex>().swap(m_DeformedVertices);
            std::vector<GroomCoatShadow::CoatSegment>().swap(m_DrawnPose);
            std::vector<GroomCoatShadow::CoatSegment>().swap(m_DrawnPoseFull);
            m_CpuRootScratch.Reset();
        }
        // The evaluations' scratch (#1533 review) by the same rule: a coat
        // posed or evaluated on the CPU every frame keeps it; once none has
        // been for kScratchIdleFrames frames, or no bound groom is drawn, it is
        // given back -- it would otherwise hold the largest coat's pose until
        // the pass went away.
        if (noDeformedGroom || idle(m_EvaluationScratchUsedTick))
        {
            m_CasterPoseScratch.Release();
            m_CpuSkinScratch.Release();
            m_GuideExpansion = {};
        }
        if (idle(m_BakeScratchUsedTick))
        {
            std::vector<GroomCoatShadow::CoatSegment>().swap(m_CoatSegments);
            std::vector<GroomRestCentreline>().swap(m_RestCentrelines);
            std::vector<f32>().swap(m_CoatVolumeScratch.Density);
            std::vector<glm::vec3>().swap(m_CoatVolumeScratch.Direction);
            std::vector<glm::u8vec4>().swap(m_CoatVolumeScratch.Body);
            std::vector<u16>().swap(m_CoatPackHalf);
            std::vector<f32>().swap(m_CoatPackFloat);
        }
        if (!m_CoatBodyBakes.empty() && m_CacheTick > m_CoatBodyUsedTick + kCoatBodyIdleFrames)
        {
            std::vector<CoatBodyBake>().swap(m_CoatBodyBakes);
        }
        if (!m_RestWalks.IsEmpty() && m_CacheTick > m_RestWalkUsedTick + kCoatBodyIdleFrames)
        {
            m_RestWalks.Empty();
        }
    }

    void GroomRenderPass::PublishCacheStats()
    {
        m_Stats.RestPreparation = m_RestPreparationStats;
        m_Stats.CachedBytes = m_CacheBytes;
        m_Stats.CacheBudgetBytes = m_CacheBudgetBytes;
        m_Stats.CachedGrooms = static_cast<u32>(m_Cache.size());
        m_Stats.Memory = CollectMemoryBreakdown();
    }

    GroomRenderStats::MemoryBreakdown GroomRenderPass::CollectMemoryBreakdown() const
    {
        // WALKED, not kept as five more running totals beside m_CacheBytes: the
        // walk visits each allocation's owner once, so its sum can be held to
        // the budget's aggregate, and a counter forgotten on one release path
        // cannot drift. A few entries a frame.
        GroomRenderStats::MemoryBreakdown memory;
        const auto capacityBytes = [](const auto& vector)
        { return static_cast<u64>(vector.capacity()) * sizeof(typename std::decay_t<decltype(vector)>::value_type); };
        // A shared rest stream is counted where m_CacheBytes counts it: once,
        // while the map holds it, however many entities draw it.
        for (const auto& [key, stream] : m_RestStreams)
        {
            if (!stream)
            {
                continue;
            }
            ++memory.RestStreams;
            memory.StrandVertexBytes += stream->Stats.VertexBytes;
            memory.StrandIndexBytes += stream->Stats.IndexBytes;
            memory.CasterIndexBytes += stream->Caster.Bytes;
            memory.CpuPoseSegmentBytes += capacityBytes(stream->PoseSegments);
            memory.CpuRootTableBytes += capacityBytes(stream->RootCurves) + stream->Caster.Pose.CpuBytes();
        }
        for (const auto& [key, entry] : m_Cache)
        {
            ++memory.Entries;
            // A GPU-deformed entry draws its rest stream, counted above; only
            // its frame buffer is its own. Every other entry owns its stream.
            if (!entry.GpuDeformed)
            {
                memory.StrandVertexBytes += entry.Stats.VertexBytes;
                memory.StrandIndexBytes += entry.Stats.IndexBytes;
                memory.CasterIndexBytes += entry.Caster.Bytes;
                memory.CpuRootTableBytes += entry.Caster.Pose.CpuBytes();
            }
            memory.CpuRootTableBytes += entry.CasterPoseSurface.CpuBytes() + capacityBytes(entry.PosedRuns);
            memory.DeformBufferBytes += entry.DeformGpu ? static_cast<u64>(entry.DeformGpu->GetSize()) : 0u;
            memory.CoatVolumeBytes += entry.CoatBytes;
            memory.CpuDeformMirrorBytes += entry.DeformCpu.GetCpuBytes();
            memory.CpuPoseSegmentBytes += capacityBytes(entry.CoatPoseSubset);
            memory.CpuBakeInputBytes += capacityBytes(entry.CoatBakedPose) + capacityBytes(entry.CoatFibreScales);
        }
        // A shared rest bake (#1594) where m_CacheBytes counts it: once, by the
        // bake, however many entries draw it (their CoatBytes are zero).
        for (const Ref<SharedCoatVolume>& shared : m_SharedCoatVolumes)
        {
            memory.CoatVolumeBytes += shared->Bytes;
        }
        for (const CardFibreTable& table : m_CardFibreTables)
        {
            memory.CpuBakeInputBytes += capacityBytes(table.ByGroup);
        }
        // The kept rest walks (#1594), bake inputs like the card tables.
        for (const Ref<RestWalk>& walk : m_RestWalks)
        {
            memory.CpuBakeInputBytes += walk->Bytes();
        }
        memory.CpuScratchBytes = capacityBytes(m_DeformedVertices) + capacityBytes(m_DrawnPose) +
                                 capacityBytes(m_DrawnPoseFull) + capacityBytes(m_CoatSegments) +
                                 capacityBytes(m_RestCentrelines) + capacityBytes(m_CoatVolumeScratch.Density) +
                                 capacityBytes(m_CoatVolumeScratch.Direction) +
                                 capacityBytes(m_CoatVolumeScratch.Body) + capacityBytes(m_CoatPackHalf) +
                                 capacityBytes(m_CoatPackFloat) + static_cast<u64>(m_CpuRootScratch.GetAllocatedSize()) +
                                 m_GuideExpansion.GetCpuBytes();
        for (const CoatBodyBake& bake : m_CoatBodyBakes)
        {
            memory.CpuScratchBytes += capacityBytes(bake.Body);
        }
        memory.CpuEvaluationScratchBytes = m_CasterPoseScratch.RetainedBytes() + m_CpuSkinScratch.RetainedBytes();
        return memory;
    }

    bool GroomRenderPass::PosedObjectBounds(const GroomStrandRequest& request, const CacheEntry& entry,
                                            glm::vec3& outMin, glm::vec3& outMax) const
    {
        if (entry.GpuDeformed && entry.Rest)
        {
            // THE POSED ROOTS, padded by the farthest a drawn point sits from its
            // own root. The stream's own bounds are bind-local -- every strand
            // measured in its own root's frame -- so they describe no pose, and
            // a cull box or a receiver offset built from them is wrong for any
            // pose but the one where every root frame is the identity.
            glm::vec3 lo(std::numeric_limits<f32>::max());
            glm::vec3 hi(std::numeric_limits<f32>::lowest());
            bool any = false;
            if (entry.DeformCpu.GetLayout().RootsOnGpu() && request.GpuRootFrames)
            {
                // The kernel evaluates the drawn roots, so the CPU holds only
                // the simulation's guides -- none at all on a coat that is not
                // simulated, which then cast no shadow. The skeleton bounds them
                // instead (#1533 E1).
                any = PoseGroomRootBoneBounds(entry.RootBoneBounds, request.GpuRootInputs.Skinning.Palette,
                                              request.GpuRootInputs.SurfaceToGroom, lo, hi);
            }
            else
            {
                for (const GroomRootTransform& root : request.DrawnRoots())
                {
                    if (!root.Valid)
                    {
                        continue;
                    }
                    lo = glm::min(lo, root.Origin);
                    hi = glm::max(hi, root.Origin);
                    any = true;
                }
            }
            if (!any)
            {
                return false;
            }
            // A SIMULATED coat's strands also carry guide displacements, and a
            // length-preserving guide pinned at its root cannot take a point
            // further than twice its own length from where it rests -- the
            // strand swung through to the opposite side. Padding by that bound
            // keeps the box conservative for a cull, which is all it is for.
            const bool simulated = request.Simulation().IsUsable(request.Groom ? request.Groom->GetCurveCount() : 0u);
            const f32 reach = entry.Rest->MaxReach * (simulated ? 3.0f : 1.0f) +
                              entry.Rest->MaxRadius * std::max(request.WidthScale, 0.0f);
            if (!std::isfinite(reach))
            {
                return false;
            }
            outMin = lo - glm::vec3(reach);
            outMax = hi + glm::vec3(reach);
            return true;
        }
        if (!entry.Stats.BoundsValid)
        {
            return false;
        }
        // An unbound coat's build bounds, or the CPU-deformed reference path's,
        // whose stream IS the posed coat. Either way the box already includes
        // each strand's radius (BuildGroomStrandMesh expands by it).
        outMin = entry.Stats.BoundsMin;
        outMax = entry.Stats.BoundsMax;
        return true;
    }

    GroomRenderPass::GroomCasterStream GroomRenderPass::BuildCasterStream(const Ref<VertexBuffer>& vertexBuffer,
                                                                          std::span<const GroomStrandVertex> vertices,
                                                                          std::span<const u32> indices,
                                                                          std::span<const u32> strandFirstIndex,
                                                                          std::span<const GroomCasterStrand> strands,
                                                                          std::span<const u32> strandCurves,
                                                                          const GroomBindingAsset* binding, bool restStream,
                                                                          const GroomGuideInfluenceTable* influence,
                                                                          const GroomRestStreamMeasures* measures)
    {
        if (!vertexBuffer)
        {
            return {};
        }
        return CreateCasterStream(vertexBuffer, PrepareGroomCaster(vertices, indices, strandFirstIndex, strands,
                                                                   strandCurves, binding, restStream, influence,
                                                                   measures));
    }

    GroomRenderPass::GroomCasterStream GroomRenderPass::CreateCasterStream(const Ref<VertexBuffer>& vertexBuffer,
                                                                           GroomPreparedCaster&& prepared)
    {
        GroomCasterStream caster;
        if (!vertexBuffer || !prepared.IsUsable())
        {
            return caster;
        }
        GroomCasterOrder& order = prepared.Order;
        caster.Pose = std::move(prepared.Pose);
        caster.Indices = IndexBuffer::CreateImmutable(order.Indices.data(), static_cast<u32>(order.Indices.size()));
        caster.Array = VertexArray::Create();
        caster.Array->AddVertexBuffer(vertexBuffer);
        caster.Array->SetIndexBuffer(caster.Indices);
        caster.Runs = std::move(order.Runs);
        caster.MeanRadius = order.MeanRadius;
        caster.MaxStrandLength = prepared.MaxStrandLength;
        caster.Bytes = static_cast<u64>(order.Indices.size()) * sizeof(u32);
        return caster;
    }

    bool GroomRenderPass::AcquireShadowCaster(const GroomStrandRequest& request, ShadowCasterGeometry& out)
    {
        out = ShadowCasterGeometry{};
        if (!request.Groom)
        {
            return false;
        }
        // The shadow pass runs BEFORE Execute, so it is usually the first
        // consumer of the frame; a pipeline that did not call BeginFrame still
        // gets a fresh tick here rather than last frame's.
        if (!m_FrameBegun)
        {
            StartFrame();
        }

        CacheEntry* entry = AcquireStagedGeometry(request);
        if (entry == nullptr || !entry->Array || entry->Stats.IndexCount == 0u)
        {
            return false;
        }

        // THE CASTER'S ORDER when the stream has one (#1533) -- the same
        // vertices and the same indices, regrouped run by run so a view can
        // cast a prefix of each. A GPU-deformed entry draws its shared rest
        // stream, so it casts that stream's order. Runs that do not end where
        // the stream does describe some other stream, and are not trusted.
        const GroomCasterStream& caster = (entry->GpuDeformed && entry->Rest) ? entry->Rest->Caster : entry->Caster;
        const bool runsCoverStream =
            !caster.Runs.empty() && caster.Runs.back().FirstIndex + caster.Runs.back().Prefix[kGroomCasterPrefixLevels] ==
                                        entry->Stats.IndexCount;
        if (caster.Array && runsCoverStream)
        {
            out.Vao = caster.Array->GetRHIHandle();
            out.CasterRuns = caster.Runs;
            // A bound coat's runs in this frame's pose, posed where the root
            // data was (AcquireGpuDeformedGeometry, PoseCpuCasterRuns); without
            // them it is cast from its rest runs, and counted.
            if (IsDeformed(request))
            {
                if (entry->PosedRunsTick == m_CacheTick && entry->PosedRuns.size() == caster.Runs.size())
                {
                    out.CasterRuns = entry->PosedRuns;
                    ++m_Stats.CastersPosed;
                }
                else
                {
                    ++m_Stats.CastersAtRest;
                }
            }
        }
        else
        {
            out.Vao = entry->Array->GetRHIHandle();
        }
        out.IndexCount = entry->Stats.IndexCount;
        out.BoundsValid = PosedObjectBounds(request, *entry, out.BoundsMin, out.BoundsMax);

        // THE SAME LANES THE STRAND DRAW UPLOADS, from the same entry, so the
        // shadow is cast by the coat the camera sees. Mode 1 only with both the
        // rest stream and this frame's buffer in hand; everything else is a
        // final stream at mode 0 over the zeroed placeholder, which is the
        // structural default the strand draw uses too.
        if (entry->GpuDeformed && entry->DeformGpu)
        {
            const GroomDeformBufferLayout& layout = entry->DeformCpu.GetLayout();
            const GroomDeformFrameStats& frame = entry->DeformCpu.GetFrameStats();
            out.DeformBuffer = entry->DeformGpu.Raw();
            out.DeformModes = glm::ivec4(1, frame.Simulated ? 1 : 0, static_cast<i32>(layout.RootCount),
                                         static_cast<i32>(layout.SlotCount));
            out.DeformBases = glm::ivec4(static_cast<i32>(layout.RootBase), static_cast<i32>(layout.SlotBase),
                                         static_cast<i32>(layout.DisplacementBase),
                                         static_cast<i32>(frame.DisplacementCount));
        }
        else
        {
            out.DeformBuffer = m_DeformPlaceholder.Raw();
        }
        return true;
    }

    Ref<Framebuffer> GroomRenderPass::GetTarget() const
    {
        return m_SceneFramebuffer;
    }

    void GroomRenderPass::SetupFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void GroomRenderPass::ResizeFramebuffer(u32 width, u32 height)
    {
        m_FramebufferSpec.Width = width;
        m_FramebufferSpec.Height = height;
    }

    void GroomRenderPass::OnReset()
    {
        for (auto& [key, entry] : m_StreamingDetails)
        {
            (void)m_StreamingLoads.Cancel(key);
            entry.Prepared = nullptr;
            m_StreamingLoads.ReleaseStaging(entry.StagingTicket);
            RepresentationStreaming::Get().Release(key);
        }
        m_StreamingDetails.clear();
        m_StreamingBaseAssets.clear();
        m_StreamingBaseBindings.clear();
        m_StreamingStats = {};
        m_StreamingEnabled = false;
        m_StreamingFrame = 0;
        ReleaseRestPreparations();
        m_DrawnTiers.clear();
        m_RestPreparationStats = {};
        m_RestResolveTick = 0;
        SetSideEffects(SideEffect::None);
        // The cache holds GPU buffers whose device is going away, so it is
        // dropped here rather than left to be rebuilt against a dead context.
        m_Cache.clear();
        m_RestStreams.clear();
        m_RefusedRestStreams.clear();
        std::vector<CoatBodyBake>().swap(m_CoatBodyBakes);
        m_SharedCoatVolumes.Empty();
        m_RestWalks.Empty();
        m_CoatRebuildBudget = {};
        // The demotion's decision clock restarts with the pass tick (#1660).
        m_CacheDemotionFrameIndex = 0;
        m_CacheDemotionPassTick = 0;
        m_CacheDemotionFrames = 0;
        m_CacheDemotions.Clear();
        m_CacheDemotionsLogged = 0;
        m_CacheTransientSinceTick = 0;
        m_CacheDemotionDraws.Reset();
        m_CacheTransientFollowsDemotion = false;
        m_CacheDemotionResult = {};
        m_CacheDemotionPeakBytes = 0;
        m_CoatDeferralWave = false;
        m_CacheBytes = 0;
        m_CacheBudgetWarning = {};
        std::vector<GroomStrandVertex>().swap(m_DeformedVertices);
        std::vector<GroomCoatShadow::CoatSegment>().swap(m_DrawnPose);
        m_CacheTick = 0;
        m_FrameBegun = false;
        m_Requests = {};
        m_SceneFramebuffer = nullptr;
        m_LastReportedReason = GroomCompositionFallbackReason::None;
        m_LastReportedShadowStats.Reset();
    }
} // namespace OloEngine
