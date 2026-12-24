#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/Renderer3DInternal.h"
#include "OloEngine/Renderer/LOD.h"
#include "OloEngine/Renderer/Commands/FrameDataBuffer.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"

namespace OloEngine
{
    void Renderer3D::BeginParallelSubmission(u32 expectedPackets)
    {
        OLO_PROFILE_FUNCTION();

        auto* geometryNode = s_Data.Pipeline->GetRenderStreamNode(RenderStreamType::Geometry);
        if (!geometryNode)
        {
            OLO_CORE_ERROR("Renderer3D::BeginParallelSubmission: Geometry render stream is unavailable!");
            return;
        }

        // Prepare command bucket for parallel submission
        geometryNode->GetCommandBucket().PrepareForParallelSubmission(expectedPackets);
        BeginLODLevelResidencyBatch();

        // Worker allocators already reset in BeginFrame — no separate prepare needed

        // Prepare frame data buffer for parallel submission
        FrameDataBufferManager::Get().PrepareForParallelSubmission();

        s_Data.Frame.ParallelSubmissionActive = true;
    }

    void Renderer3D::EndParallelSubmission()
    {
        OLO_PROFILE_FUNCTION();

        if (!s_Data.Frame.ParallelSubmissionActive)
        {
            OLO_CORE_WARN("Renderer3D::EndParallelSubmission: Not in parallel submission mode!");
            return;
        }

        EndLODLevelResidencyBatch();

        // Merge frame data scratch buffers
        FrameDataBufferManager::Get().MergeScratchBuffers();

        auto* geometryNode = s_Data.Pipeline->GetRenderStreamNode(RenderStreamType::Geometry);
        if (!geometryNode)
        {
            OLO_CORE_ERROR("Renderer3D::EndParallelSubmission: Geometry render stream is unavailable!");
            s_Data.Frame.ParallelSubmissionActive = false;
            return;
        }

        // Append the workers' packets to the bucket
        geometryNode->GetCommandBucket().MergeParallelCommands();

        // Remap bone offsets from worker-local to global
        // Must be done after both MergeScratchBuffers() and MergeParallelCommands()
        geometryNode->GetCommandBucket().RemapBoneOffsets(FrameDataBufferManager::Get());

        s_Data.Frame.ParallelSubmissionActive = false;
    }

    bool Renderer3D::IsParallelSubmissionActive()
    {
        return s_Data.Frame.ParallelSubmissionActive;
    }

    void Renderer3D::SubmitRenderStreamPacket(RenderStreamType stream, CommandPacket* packet)
    {
        OLO_PROFILE_FUNCTION();

        if (!packet)
        {
            OLO_CORE_WARN("Renderer3D::SubmitRenderStreamPacket: Attempted to submit a null CommandPacket pointer!");
            return;
        }

        if (auto* streamNode = s_Data.Pipeline->GetRenderStreamNode(stream))
        {
            if (stream == RenderStreamType::Decal && packet->GetCommandType() == CommandType::DrawDecal)
            {
                const auto* command = packet->GetCommandData<DrawDecalCommand>();
                auto& active = s_Data.DecalVisibilityFrames[s_Data.DecalVisibilityWriteBuffer];
                if (command && command->entityID == s_Data.DecalVisibilityTarget &&
                    active.EntityID == command->entityID)
                {
                    active.Submitted = true;
                }
            }
            // THE content hook of the pass declarations (#1669): whatever
            // program this draw binds is now known to be drawn through this
            // stream, so the backend can request it against every target a
            // pass replays the stream into. Every serial submission comes
            // through here, which is why no Draw* function has to remember.
            // (Not while the submission workers run: a mesh packet's program
            // lives in the frame's material table, and SubmitMeshesParallel notes
            // each of its materials once.)
            if (!s_Data.Frame.ParallelSubmissionActive)
            {
                u32 patchControlPoints = 0;
                if (const RHI::ResourceHandle program = GetPacketProgram(*packet, patchControlPoints); program.IsValid())
                    NoteStreamContent(stream, program, patchControlPoints);
            }
            streamNode->SubmitPacket(packet);
            return;
        }

        OLO_CORE_WARN("Renderer3D::SubmitRenderStreamPacket: Requested render stream is unavailable!");
    }
} // namespace OloEngine
