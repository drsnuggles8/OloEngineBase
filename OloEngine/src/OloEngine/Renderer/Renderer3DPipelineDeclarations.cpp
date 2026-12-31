#include "OloEnginePCH.h"

// Renderer3D's half of the pipeline declarations (issue #1669) and of the
// skip-while-compiling gate built on them (issue #1651).
//
// CONTENT -> LANE. A pass declares which shaders IT owns. A shader chosen by
// content is noted here, when its draw is submitted to a render stream; the
// stream is the lane, and every pass that replays the stream with the submitted
// program declares that lane with its own targets (RGBuilder::
// DeclareContentDraws). So a material new to the project, a shader graph, or
// the first terrain in a scene requests its pipelines from the submission
// alone, with no recorded history and no per-pass mirror of the routing.
//
// THE GATE. A mesh component asks, before it submits anything, whether every
// pipeline its draws need is created. The answer covers its own material
// programs in the lane they route to, and the pass-owned programs a mesh of
// its kind is drawn with elsewhere (shadow casters, the depth prepass), which
// the passes tag when they declare them. Asking once for the whole component,
// ahead of every submission, is what makes the skip atomic across passes.

#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Renderer3DInternal.h"

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/Commands/CommandPacket.h"
#include "OloEngine/Renderer/Commands/CommandProgram.h"
#include "OloEngine/Renderer/Commands/FrameDataBuffer.h"
#include "OloEngine/Renderer/Commands/RenderCommand.h"
#include "OloEngine/Renderer/IBLPrecompute.h"
#include "OloEngine/Renderer/Impostor/ImpostorBaker.h"
#include "OloEngine/Renderer/ReflectionProbeBaker.h"
#include "OloEngine/Renderer/PipelineContentNotes.h"
#include "OloEngine/Renderer/PipelineSkipLedger.h"
#include "OloEngine/Renderer/RenderCommand.h"

#include <atomic>
#include <mutex>

namespace OloEngine
{
    namespace
    {
        // The gate's bookkeeping belongs to the WORLD, not to a view: an entity
        // held back in one view of a frame is held back in the frame.
        struct SkipState
        {
            std::mutex Mutex;
            PipelineSkipLedger Ledger;
        };

        [[nodiscard]] SkipState& GetSkipState()
        {
            static auto* s_State = new SkipState(); // deliberately leaked, like the renderer's other process-wide tables
            return *s_State;
        }

        // What the application asked for when the lever is unset. The engine's
        // own default is the editor's: nothing disappears unless an application
        // (a packaged runtime) says it prefers a late mesh to a hitch.
        std::atomic<PipelineNotReadyPolicy> s_DefaultPolicy{ PipelineNotReadyPolicy::CreateSynchronously };
    } // namespace

    // LaneOfStream is `1 << stream`; these pin the two enums to each other, so
    // reordering RenderStreamType cannot silently send a stream's content to
    // another stream's targets.
    static_assert(Renderer3D::LaneOfStream(Renderer3D::RenderStreamType::Geometry) == DrawContentLane::Geometry);
    static_assert(Renderer3D::LaneOfStream(Renderer3D::RenderStreamType::ForwardOverlay) == DrawContentLane::ForwardOverlay);
    static_assert(Renderer3D::LaneOfStream(Renderer3D::RenderStreamType::Foliage) == DrawContentLane::Foliage);
    static_assert(Renderer3D::LaneOfStream(Renderer3D::RenderStreamType::Water) == DrawContentLane::Water);
    static_assert(Renderer3D::LaneOfStream(Renderer3D::RenderStreamType::Decal) == DrawContentLane::Decal);
    static_assert(Renderer3D::LaneOfStream(Renderer3D::RenderStreamType::GPUOcclusion) == DrawContentLane::GPUOcclusion);
    static_assert(Renderer3D::LaneOfStream(Renderer3D::RenderStreamType::DebugOverlay) == DrawContentLane::DebugOverlay);

    // ---------------------------------------------------------------------
    // Content -> lane (issue #1669)
    // ---------------------------------------------------------------------

    void Renderer3D::NoteStreamContent(const RenderStreamType stream, const RHI::ResourceHandle shader,
                                       const u32 patchControlPoints)
    {
        PipelineContentNotes::Note(LaneOfStream(stream), shader, patchControlPoints);
    }

    RHI::ResourceHandle Renderer3D::GetPacketProgram(const CommandPacket& packet, u32& patchControlPoints)
    {
        patchControlPoints = 0;
        const auto materialProgram = [](const u16 materialDataIndex) -> RHI::ResourceHandle
        {
            if (materialDataIndex == INVALID_MATERIAL_DATA_INDEX)
                return {};
            return CommandProgram(FrameDataBufferManager::Get().GetMaterialData(materialDataIndex));
        };
        switch (packet.GetCommandType())
        {
            case CommandType::DrawMesh:
                return materialProgram(packet.GetCommandData<DrawMeshCommand>()->materialDataIndex);
            case CommandType::DrawMeshInstanced:
                return materialProgram(packet.GetCommandData<DrawMeshInstancedCommand>()->materialDataIndex);
            case CommandType::DrawSkybox:
                return CommandProgram(*packet.GetCommandData<DrawSkyboxCommand>());
            case CommandType::DrawInfiniteGrid:
                return CommandProgram(*packet.GetCommandData<DrawInfiniteGridCommand>());
            case CommandType::DrawQuad:
                return CommandProgram(*packet.GetCommandData<DrawQuadCommand>());
            case CommandType::DrawTerrainPatch:
            {
                const auto* command = packet.GetCommandData<DrawTerrainPatchCommand>();
                patchControlPoints = command->patchVertexCount;
                return CommandProgram(*command);
            }
            case CommandType::DrawVoxelMesh:
                return CommandProgram(*packet.GetCommandData<DrawVoxelMeshCommand>());
            case CommandType::DrawDecal:
                return CommandProgram(*packet.GetCommandData<DrawDecalCommand>());
            case CommandType::DrawFoliageLayer:
                return CommandProgram(*packet.GetCommandData<DrawFoliageLayerCommand>());
            case CommandType::DrawWater:
                // CommandDispatch::DrawWater records three control points for
                // every water patch.
                patchControlPoints = 3;
                return CommandProgram(*packet.GetCommandData<DrawWaterCommand>());
            default:
                return {};
        }
    }

    void Renderer3D::DeclareDepthPrepassDraws(RGBuilder& builder, const DrawTargetSignature& targets,
                                              const bool withViewNormals)
    {
        // Tagged by the mesh kind each twin is drawn for, so a static (or
        // skinned) mesh component waits for its prepass pipelines too (#1651).
        const RGBuilder::DrawOptions forStatic{ .Content = DrawContentKind::StaticMesh };
        const RGBuilder::DrawOptions forSkinned{ .Content = DrawContentKind::SkinnedMesh };
        builder.DeclareDraw(targets, s_Data.DepthPrepassShader, forStatic);
        builder.DeclareDraw(targets, s_Data.DepthPrepassMaskShader, forStatic);
        builder.DeclareDraw(targets, s_Data.DepthPrepassSkinnedShader, forSkinned);
        builder.DeclareDraw(targets, s_Data.DepthPrepassMaskSkinnedShader, forSkinned);
        if (withViewNormals)
        {
            builder.DeclareDraw(targets, s_Data.DepthNormalPrepassShader, forStatic);
            builder.DeclareDraw(targets, s_Data.DepthNormalPrepassMaskShader, forStatic);
            builder.DeclareDraw(targets, s_Data.DepthNormalPrepassSkinnedShader, forSkinned);
            builder.DeclareDraw(targets, s_Data.DepthNormalPrepassMaskSkinnedShader, forSkinned);
        }
    }

    void Renderer3D::DeclareFoliagePrepassDraws(RGBuilder& builder, const DrawTargetSignature& targets)
    {
        // The instanced program is its own prepass (#1840): its pipeline is
        // the Foliage content lane's, declared by FoliageRenderPass::Setup.
        builder.DeclareDraw(targets, s_Data.FoliageImpostorDepthNormalShader);
    }

    void Renderer3D::DeclareWaterDepthDraws(RGBuilder& builder, const DrawTargetSignature& targets)
    {
        // CommandDispatch::DrawWater records three control points per patch.
        builder.DeclareDraw(targets, s_Data.WaterDepthShader, RGBuilder::DrawOptions{ .PatchControlPoints = 3 });
    }

    void Renderer3D::AppendBakeDeclarations(TArray<PipelineDrawDeclaration>& out)
    {
        ShaderLibrary& library = GetShaderLibrary();
        const auto declare = [&out, &library](const char* system, const FramebufferAttachmentSpecification& attachments,
                                              const std::initializer_list<const char*> shaders)
        {
            FramebufferSpecification spec;
            spec.Attachments = attachments;
            const DrawTargetSignature targets = DrawTargetSignature::FromSpecification(spec);
            for (const char* name : shaders)
            {
                // Exists first: Get logs a miss, and a build without one of
                // these shaders simply does not run that bake.
                if (!library.Exists(name))
                    continue;
                PipelineDrawDeclaration draw;
                draw.Pass = system;
                draw.Program = library.Get(name);
                draw.Targets = targets;
                out.Add(std::move(draw));
            }
        };
        // Every sky generator bakes its cubemap through SkyCubemapBake, into
        // the IBL bake's attachments.
        declare("IBLPrecompute", IBLPrecompute::CubemapBakeAttachments(),
                { "EquirectangularToCubemap", "IrradianceConvolutionAdvanced", "IBLPrefilter", "IBLPrefilterImportance",
                  "IrradianceFromSH", "AtmosphereSky", "StarNestSky", "CubemapBlend" });
        declare("IBLPrecompute", IBLPrecompute::LutBakeAttachments(), { "BRDFIntegrationAdvanced" });
        declare("ImpostorBaker", ImpostorBaker::BakeAttachments(), { "Impostor_Bake" });
        declare("ReflectionProbeBaker", ReflectionProbeBaker::DistanceCaptureAttachments(), { "ReflectionProbe_Distance" });
    }

    void Renderer3D::NoteEngineContentPrograms()
    {
        const auto note = [](const Ref<Shader>& shader, const DrawContentLane lanes)
        {
            if (shader)
                PipelineContentNotes::Note(lanes, shader->GetRHIHandle());
        };
        // By the route the ACTIVE path gives them (SelectInstancedShaderRouting):
        // a lane a program is noted in is crossed with every target of that
        // lane, so noting the G-Buffer programs on a forward path, or the
        // forward programs into the Deferred G-Buffer, would compile pipelines
        // nothing draws and make the gate of #1651 wait for them.
        if (s_Data.Settings.Path == RenderingPath::Deferred)
        {
            note(s_Data.PBRGBufferShader, DrawContentLane::Geometry);
            note(s_Data.PBRGBufferSkinnedShader, DrawContentLane::Geometry);
            // What Deferred reroutes to the forward overlay (a blended or
            // transmissive material) is shaded by the forward programs.
            note(s_Data.PBRShader, DrawContentLane::ForwardOverlay);
            note(s_Data.PBRSkinnedShader, DrawContentLane::ForwardOverlay);
        }
        else
        {
            note(s_Data.PBRShader, DrawContentLane::Geometry);
            note(s_Data.PBRShader, DrawContentLane::DebugOverlay);
            note(s_Data.PBRSkinnedShader, DrawContentLane::Geometry);
        }
    }

    void Renderer3D::NoteContentRoute(const ContentRoute& route)
    {
        if (route.Program)
            NoteStreamContent(route.Stream, route.Program->GetRHIHandle(), route.PatchControlPoints);
    }

    void Renderer3D::NoteShadowCasterProgram(const Ref<Shader>& program)
    {
        if (program)
            PipelineContentNotes::Note(DrawContentLane::ShadowCaster, program->GetRHIHandle());
    }

    void Renderer3D::PredeclarePipelines()
    {
        if (s_Data.RGraph && s_Data.Pipeline && !s_Data.PhysicalFrame.InScene)
            s_Data.Pipeline->PredeclareDraws(s_Data);
    }

    // ---------------------------------------------------------------------
    // Skip while a pipeline compiles (issue #1651)
    // ---------------------------------------------------------------------

    void Renderer3D::SetDefaultPipelineNotReadyPolicy(const PipelineNotReadyPolicy policy)
    {
        s_DefaultPolicy.store(policy, std::memory_order_relaxed);
    }

    PipelineNotReadyPolicy Renderer3D::GetDefaultPipelineNotReadyPolicy()
    {
        return s_DefaultPolicy.load(std::memory_order_relaxed);
    }

    PipelineNotReadyPolicy Renderer3D::GetPipelineNotReadyPolicy()
    {
        switch (Levers::PsoSkipWhileCompiling())
        {
            case Levers::Tristate::On:
                return PipelineNotReadyPolicy::SkipComponent;
            case Levers::Tristate::Off:
                return PipelineNotReadyPolicy::CreateSynchronously;
            case Levers::Tristate::Unset:
                break;
        }
        return GetDefaultPipelineNotReadyPolicy();
    }

    Renderer3D::MeshPipelineGate::MeshPipelineGate(const i32 entityID, const bool skinned)
        : m_EntityID(entityID), m_Skinned(skinned)
    {
        // Epoch 0 is a backend with no pipeline objects (OpenGL): nothing can
        // be compiling there, so the gate is inert whatever the policy says.
        m_Active = GetPipelineNotReadyPolicy() == PipelineNotReadyPolicy::SkipComponent &&
                   RenderCommand::GetPipelineContentEpoch() != 0;
        if (!m_Active)
            return;
        // The pass-owned pipelines a mesh of this kind is drawn with: the
        // shadow caster programs, the depth-prepass twins.
        const DrawContentKind kind = skinned ? DrawContentKind::SkinnedMesh : DrawContentKind::StaticMesh;
        m_Compiling = RenderCommand::GetDeclaredContentPipelineState(kind) == PipelineContentState::Compiling;
    }

    void Renderer3D::MeshPipelineGate::Require(const Material& material)
    {
        if (!m_Active)
            return;
        // The one routing function the instanced, skinned and plain draws all
        // go through: asking it here is asking what the draw will bind.
        const InstancedShaderRouting routing = SelectInstancedShaderRouting(material, m_Skinned);
        if (!routing.ShaderToUse)
            return;
        const RHI::ResourceHandle program = routing.ShaderToUse->GetRHIHandle();
        // Noted even when something else is already compiling: every program
        // the component needs is requested now, so they compile together and
        // the component waits once.
        NoteStreamContent(routing.OverlayRoute ? RenderStreamType::ForwardOverlay : RenderStreamType::Geometry, program);
        // Compiling: requested, not created yet. Unknown (no pass declares the
        // lane yet, or the request could not be formed) is not held back: its
        // draw creates the pipeline synchronously and is counted, which is the
        // rule for a pipeline nobody requested.
        if (RenderCommand::GetContentPipelineState(program) == PipelineContentState::Compiling)
            m_Compiling = true;
    }

    bool Renderer3D::MeshPipelineGate::ShouldSkip()
    {
        if (!m_Active || !m_Compiling)
            return false;
        SkipState& state = GetSkipState();
        {
            const std::scoped_lock lock(state.Mutex);
            state.Ledger.RecordSkip(m_EntityID, GetPhysicalFrameSerial());
        }
        // Once per session, so a log says the policy acted at all; the counts
        // are in the summary at shutdown and in olo_perf_pipeline_readiness.
        static std::atomic<bool> s_LoggedFirstSkip{ false };
        if (!s_LoggedFirstSkip.exchange(true, std::memory_order_relaxed))
        {
            OLO_CORE_INFO("[PSO] mesh entity {} is held back while a pipeline it needs compiles (skip-while-compiling "
                          "policy); it is drawn whole once they exist. Further skips are counted, not logged",
                          m_EntityID);
        }
        return true;
    }

    void LogPipelineSkipSummary()
    {
        const PipelineSkipStats stats = Renderer3D::GetPipelineSkipStats();
        // Under the skip policy the line is written even for a session in
        // which nothing waited: a log with no line cannot tell "nothing was
        // held back" from "the policy was not in force".
        if (stats.MeshFramesSkipped == 0 &&
            Renderer3D::GetPipelineNotReadyPolicy() != PipelineNotReadyPolicy::SkipComponent)
            return;
        OLO_CORE_INFO("[PSO] skip-while-compiling: {} mesh component(s) waited for a pipeline, {} mesh-frame(s) in "
                      "total, the longest {} frame(s)",
                      stats.MeshesSkipped, stats.MeshFramesSkipped, stats.MaxFramesSkipped);
    }

    PipelineSkipStats Renderer3D::GetPipelineSkipStats()
    {
        SkipState& state = GetSkipState();
        const std::scoped_lock lock(state.Mutex);
        // "Waiting now" is as of the last frame that skipped anything, if that
        // is the frame being built or the one before it: the reader usually
        // asks between frames.
        const u64 serial = GetPhysicalFrameSerial();
        const u64 lastSkip = state.Ledger.GetLastSkipFrame();
        PipelineSkipStats stats = state.Ledger.GetStats(lastSkip + 1 >= serial ? lastSkip : serial);
        stats.SkipWhileCompiling = GetPipelineNotReadyPolicy() == PipelineNotReadyPolicy::SkipComponent;
        return stats;
    }

    void Renderer3D::ResetPipelineSkipStats()
    {
        SkipState& state = GetSkipState();
        const std::scoped_lock lock(state.Mutex);
        state.Ledger.Reset();
    }
} // namespace OloEngine
