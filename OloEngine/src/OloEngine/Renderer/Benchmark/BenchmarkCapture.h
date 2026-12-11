#pragma once

#include "OloEngine/Renderer/Crowd/CrowdLod.h"

#include "OloEngine/Asset/AssetSystem/RepresentationStreaming.h"

// =============================================================================
// BenchmarkCapture — backend-neutral attachment capture + self-describing
// result directory for the renderer benchmark manifests (issue #974).
//
// This is the shared back half of both capture front doors (the test binary's
// `--olo-capture-manifest=` tool mode and the editor MCP tool). The FRAME
// DRIVING deliberately stays host-specific — the test host steps the mock
// clock through Scene::OnUpdateEditor; the editor host counts its own live
// frames — but the moment of capture and the result-directory contract are
// one implementation, so the two fronts cannot drift.
//
// Readback rides `RenderCommand::ReadTextureSubImage` (the same spine every
// MCP diagnostic uses), never raw glGetTextureImage, so it works under both
// backends; row order comes from the one per-backend predicate
// (`RHI::RenderTargetRowsAreBottomUp`). PNG output quantises floats to 8-bit
// exactly like `olo_render_capture_target`; HDR output writes Radiance .hdr
// with the full float values — the export path the PNG clamp cannot provide.
// =============================================================================

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Benchmark/BenchmarkManifest.h"
#include "OloEngine/Renderer/Debug/GPUTimingStatus.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/Upscaling/TemporalUpscalePolicy.h"

#include <filesystem>
#include <optional>
#include <string>
#include <span>

namespace OloEngine
{
    class Scene;
}

namespace OloEngine::Benchmark
{
    struct CapturedAttachment
    {
        ManifestAttachment Spec;
        FString FileName;     // "<Name>.png" / "<Name>.hdr" (empty when skipped/failed)
        TArray<u8> FileBytes; // encoded file content
        u32 Width = 0;
        u32 Height = 0;
        FString FormatName; // source render-graph format
        bool IsDepth = false;
        bool Normalized = false;
        f32 MinValue = 0.0f;
        f32 MaxValue = 0.0f;
        // The texture's full size and the rectangle actually read from it. They
        // differ only under a dynamic render scale, where a display-sized target
        // holds the frame in its [0, render) corner (#1526).
        u32 TextureWidth = 0;
        u32 TextureHeight = 0;
        bool CroppedToRenderRegion = false;
        bool SkippedUnsupported = false; // skipped by declaration, not failure
        FString SkipReason;              // recorded when SkippedUnsupported (defaulted
                                         // to the backend declaration by the writer)
        FString Error;                   // non-empty on capture failure
    };

} // namespace OloEngine::Benchmark

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Benchmark::CapturedAttachment>
    {
        using Record = Benchmark::CapturedAttachment;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Spec)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FileName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FileBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Width)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Height)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FormatName)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::IsDepth)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Normalized)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::MinValue)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::MaxValue)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::TextureWidth)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::TextureHeight)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CroppedToRenderRegion)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SkippedUnsupported)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SkipReason)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Error)>;
    };
} // namespace OloEngine

namespace OloEngine::Benchmark
{
    // One step of a camera's frame sequence (issue #1259): the attachments the
    // sequence names, read back after `FrameInCamera + 1` frames of that camera.
    struct CameraSequenceFrame
    {
        u32 Step = 0;
        u32 FrameInCamera = 0;     // 0-based frame of this camera the readback follows
        u32 CaptureFrameIndex = 0; // frames rendered in the run when it was taken
        f32 MockTimeSeconds = 0.0f;
        TArray<CapturedAttachment> Attachments;
    };
} // namespace OloEngine::Benchmark

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Benchmark::CameraSequenceFrame>
    {
        using Record = Benchmark::CameraSequenceFrame;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Step)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FrameInCamera)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CaptureFrameIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::MockTimeSeconds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Attachments)>;
    };
} // namespace OloEngine

namespace OloEngine::Benchmark
{
    struct CameraCaptureSet
    {
        FString CameraId;
        u32 CaptureFrameIndex = 0; // frames rendered when this capture was taken
        TArray<CapturedAttachment> Attachments;
        TArray<CameraSequenceFrame> Sequence; // empty unless the camera declares one
    };

    struct PassTimingRecord
    {
        FString Name;
        // The measurement and its validity (#1337). A pass whose timestamps
        // were dropped, refused or read back out of order has NO number, and
        // result.json writes null with a status rather than 0.0 — which a
        // reader of a persisted export has no way to question later.
        GpuTimingSample Sample{};
        // Stated by the producer: a sub-pass interval is inside its parent's,
        // so a consumer that sums the list must skip it.
        bool IsSubPass = false;
        FString ParentName;
    };

} // namespace OloEngine::Benchmark

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Benchmark::CameraCaptureSet>
    {
        using Record = Benchmark::CameraCaptureSet;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::CameraId)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CaptureFrameIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Attachments)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Sequence)>;
    };
    template<>
    struct TIsTriviallyRelocatable<Benchmark::PassTimingRecord>
    {
        using Record = Benchmark::PassTimingRecord;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Name)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Sample)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::IsSubPass)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ParentName)>;
    };
} // namespace OloEngine

namespace OloEngine::Benchmark
{
    // Frame-level renderer counters recorded into result.json ("renderer
    // timings and memory counters" — the issue-#974 metadata requirement).
    //
    // Every field here has a live producer, and that is a TEST rather than a
    // claim: GpuTimingPoolEvidenceTest.EveryExportedRendererCounterHasALive
    // Producer renders real frames and requires each one to have moved. #1337
    // criterion 3 requires a field with no producer to be removed or marked,
    // never left reading a plausible zero.
    struct RendererCounters
    {
        u32 DrawCalls = 0;
        u32 TrianglesRendered = 0;
        u32 InstancesRendered = 0;
        // Renderer memory (#1342), GPU and CPU never summed. GpuResidentBytes is physical
        // GPU backing held now (live + retiring, views excluded); CpuTrackedBytes the CPU
        // bookings. This replaced GpuMemoryTotalBytes, which despite its name was the
        // tracker's CPU+GPU total. The full report, with owners, capacity rows and the
        // backend reconciliation, is RunInfo::MemoryReport.
        u64 GpuResidentBytes = 0;
        u64 CpuTrackedBytes = 0;
    };

    // The resolution the frame was actually rendered and presented at (#1337
    // criterion 4). The manifest's declared Width/Height is a REQUEST: the
    // scene can be rasterized at one size and displayed at another, and a
    // benchmark record that carries only the request cannot be compared against
    // one taken at a different scale.
    //
    // Two mechanisms make the internal size differ from the display size, and
    // the record says which one did (#1526):
    //   - an UpscaleMode reallocates the scene band at the preset's scale and an
    //     upscaler (FSR1 or FSR2, see ResolvedUpscaler) reconstructs display
    //     resolution; RenderScale stays 1.0;
    //   - a dynamic render scale (Renderer3D::SetRenderScale, the manifest's
    //     Output.RenderScale) keeps every target at display size and draws into
    //     its [0, render) corner, with no upscaler.
    // RenderWidth/Height is the size the scene was really rasterized at under
    // either one: before #1526 it read only the second, so an upscale capture
    // reported its 0.667 scene band as native.
    struct ResolutionRecord
    {
        u32 RenderWidth = 0; ///< Scene rasterization size, whichever mechanism set it.
        u32 RenderHeight = 0;
        u32 DisplayWidth = 0; ///< Presented/physical framebuffer size.
        u32 DisplayHeight = 0;
        f32 RenderScale = 1.0f;                     ///< The dynamic render scale in force (1.0 under an upscaler).
        f32 UpscalerRenderScale = 1.0f;             ///< The UpscaleMode preset's scale (1.0 when Off).
        TemporalUpscalePolicy::Resolution Upscaler; ///< What reconstructed display resolution.
        bool UpscalerLatched = false;               ///< False when no frame has resolved the upscaler yet.
        bool Measured = false;                      ///< False when no live graph could be asked.
    };

    // How trustworthy this run's GPU timings are, recorded beside them (#1337
    // criterion 4). A persisted export outlives the session that made it, so
    // "the numbers were stale" has to be IN the file.
    struct TimingValidity
    {
        u64 MeasurementFrameId = 0; ///< Frame the pass timings describe.
        u64 CurrentFrameId = 0;     ///< Frame the counters describe.
        u64 AgeFrames = 0;          ///< Difference; 1-3 is the designed latency.
        u32 DroppedSlots = 0;       ///< Frames the timer ring never measured.
        u32 UnstampedFrames = 0;    ///< Frames the backend declined to stamp. A
                                    ///< separate fault: the instrument is not
                                    ///< working, rather than the GPU being behind.
        bool Stale = false;         ///< Age at or beyond the ring size.
        GpuTimingStatus FrameStatus = GpuTimingStatus::Unavailable;
    };

    struct MeasuredFrame
    {
        FString CameraId;
        u32 Index = 0;
        u64 CpuFrameId = 0;     // continuous editor trace identity; 0 for scene-call host
        f64 RenderCallMs = 0.0; // wall-clock Scene::OnUpdateEditor call, excluding readback
        f64 CpuMs = 0.0;        // profiler's last completed frame; independent clock
        f64 FenceWaitMs = 0.0;
        f64 PresentWaitMs = 0.0;
        f64 RecordingWallMs = 0.0;
        f64 RecordingJoinWaitMs = 0.0;
        u64 GpuFrameId = 0; // may lag this row; never infer same-frame attribution
        GpuTimingSample Gpu{};
        TArray<PassTimingRecord> GpuPasses; // same resolved frame as GpuFrameId
        u64 GpuResidentBytes = 0;           // physical GPU backing, live + retiring (#1342)
        u64 CpuTrackedBytes = 0;            // CPU-side bookings, never added to the GPU figure
        u32 DrawCalls = 0;
        u32 AnimatedSubmeshPackets = 0;
        u32 CrowdMembersSubmitted = 0;
        u32 SkinnedBatchedCommands = 0;
        f64 AnimatedSubmissionMs = 0.0;
        FRepresentationStreamingStats Streaming;
        u64 GroomPinnedCpuBytes = 0;
        u64 GroomPinnedGpuBytes = 0;
        u64 GroomOptionalGpuBytes = 0;
        u64 GroomEvictions = 0;
        u32 GroomPendingRequests = 0;
        u32 GroomFallbackRequests = 0;
        // What the deformed grooms sent the GPU this frame (#1589): the frame
        // buffers' bytes, and the guide points behind them -- the simulated
        // points sent and the slot points the GPU expanded them into.
        u64 GroomDeformUploadBytes = 0;
        u64 GroomGuidePointsSent = 0;
        u64 GroomGuidePointsExpanded = 0;
        // And the main-thread CPU microseconds the pass spent on them: packing
        // the frame buffers (#1588), sending them, re-posing the casters' runs
        // and evaluating the drawn pose a coat self-shadow reads. The GPU's
        // RootFrames brackets cannot tell CPU work from GPU work on GL: a
        // starved GPU reads the CPU's gap as time inside whichever bracket
        // straddles the next flush.
        u64 GroomDeformBuildMicroseconds = 0;
        u64 GroomDeformUploadMicroseconds = 0;
        u64 GroomCasterPoseMicroseconds = 0;
        u64 GroomDeformedPoseMicroseconds = 0;
        // The coat self-shadow volumes' bake time, and a bound coat's rest
        // streams (#1839): prepared on a worker, then uploaded a share a frame
        // and built in the frame the new tier is first drawn; or walked inline
        // (a first build). What is left of a tier change on the main thread.
        u64 GroomCoatBakeMicroseconds = 0;
        u64 GroomRestUploadMicroseconds = 0;
        u32 GroomRestStreamsBuiltInline = 0;
        u32 GroomRestStreamsPublished = 0;
        u32 GroomCoatsOnPreviousTier = 0;
        // A coat's rest volume baked on a worker at a tier change (#1895):
        // installed this frame, and coats drawing the previous tier's meanwhile.
        u32 GroomCoatVolumesPublished = 0;
        u32 GroomCoatsOnPreviousVolume = 0;
        // What a frame's coat bakes were (#1895 timing): rebuilds, pose bakes,
        // drift rebakes forced or settled, the largest subset strides, the
        // stages' time, and the worker preparations in flight.
        u32 GroomCoatRebuilds = 0;
        u32 GroomCoatDeformedRebakes = 0;
        u32 GroomCoatDriftForced = 0;
        u32 GroomCoatDriftSettled = 0;
        u32 GroomCoatMaxPoseStride = 0;
        u32 GroomCoatMaxRestStride = 0;
        u64 GroomCoatSegmentUs = 0;
        u64 GroomCoatBinUs = 0;
        u64 GroomCoatBodyUs = 0;
        u64 GroomCoatUploadUs = 0;
        u32 GroomCoatVolumesInFlight = 0;
        u32 GroomCoatRestInFlight = 0;
        u64 VegetationCanonicalCpuBytes = 0;
        u64 VegetationPinnedGpuBytes = 0;
        u64 VegetationOptionalGpuBytes = 0;
        u64 VegetationPendingCpuBytes = 0;
        u64 VegetationEvictions = 0;
        u64 VegetationReloads = 0;
        u32 VegetationPendingLayers = 0;
        u32 VegetationFallbackLayers = 0;
        // The ray-traced vegetation casters, per frame (#1870): why the shadow
        // TLAS is withheld on a frame, which a once-a-second MCP poll cannot
        // resolve. RtVegetationTracked is false where no RT scene runs.
        bool RtVegetationTracked = false;
        bool RtShadowTlasWithheld = false;
        bool RtCastersComplete = false;
        u32 RtShadowRecoveryRemaining = 0;
        u32 RtRefused = 0;
        u32 RtCadenceHolds = 0;
        u32 RtRefreshNew = 0;
        u32 RtRefreshDue = 0;
        u32 RtRefreshReset = 0;
        u32 RtFrameWorkGroups = 0;
        u32 RtUnrecordedVegetationBuilds = 0;
        f32 RtMaxScheduleVelocityBound = 0.0f;
        // The foliage GPU cull (#1911): plants the culls dropped for want of
        // room, from the newest GPU stats frame that has come back (it lags
        // the recorded frame by the readback ring; FoliageCullStatsFrame says
        // which frame it describes), and how many slot grows the session has
        // made after an overflow and ahead of a cull, and the session's wall
        // time re-estimating survivors for that. Valid is false until a stats
        // frame has come back.
        bool FoliageCullStatsValid = false;
        u64 FoliageCullStatsFrame = 0;
        u32 FoliageCullDropped = 0;
        u32 FoliageCullOverflowGrows = 0;
        u32 FoliageCullPreemptiveGrows = 0;
        u64 FoliageCullEstimateMicroseconds = 0;
        bool RegionStreamingActive = false;
        u32 LoadedRegions = 0;
        u32 PendingRegions = 0;
        u64 RegionEvictions = 0;
    };

} // namespace OloEngine::Benchmark

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Benchmark::MeasuredFrame>
    {
        using Record = Benchmark::MeasuredFrame;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::CameraId)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Index)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CpuFrameId)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RenderCallMs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CpuMs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FenceWaitMs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::PresentWaitMs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RecordingWallMs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RecordingJoinWaitMs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GpuFrameId)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Gpu)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GpuPasses)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GpuResidentBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CpuTrackedBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::DrawCalls)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::AnimatedSubmeshPackets)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::CrowdMembersSubmitted)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SkinnedBatchedCommands)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::AnimatedSubmissionMs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Streaming)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomPinnedCpuBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomPinnedGpuBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomOptionalGpuBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomEvictions)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomPendingRequests)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomFallbackRequests)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomDeformUploadBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomGuidePointsSent)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomGuidePointsExpanded)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomDeformBuildMicroseconds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomDeformUploadMicroseconds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCasterPoseMicroseconds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomDeformedPoseMicroseconds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatBakeMicroseconds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomRestUploadMicroseconds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomRestStreamsBuiltInline)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomRestStreamsPublished)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatsOnPreviousTier)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatVolumesPublished)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatsOnPreviousVolume)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatRebuilds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatDeformedRebakes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatDriftForced)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatDriftSettled)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatMaxPoseStride)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatMaxRestStride)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatSegmentUs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatBinUs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatBodyUs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatUploadUs)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatVolumesInFlight)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::GroomCoatRestInFlight)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::VegetationCanonicalCpuBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::VegetationPinnedGpuBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::VegetationOptionalGpuBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::VegetationPendingCpuBytes)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::VegetationEvictions)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::VegetationReloads)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::VegetationPendingLayers)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::VegetationFallbackLayers)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtVegetationTracked)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtShadowTlasWithheld)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtCastersComplete)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtShadowRecoveryRemaining)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtRefused)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtCadenceHolds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtRefreshNew)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtRefreshDue)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtRefreshReset)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtFrameWorkGroups)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtUnrecordedVegetationBuilds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RtMaxScheduleVelocityBound)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FoliageCullStatsValid)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FoliageCullStatsFrame)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FoliageCullDropped)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FoliageCullOverflowGrows)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FoliageCullPreemptiveGrows)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FoliageCullEstimateMicroseconds)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RegionStreamingActive)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::LoadedRegions)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::PendingRegions)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RegionEvictions)>;
    };
} // namespace OloEngine

namespace OloEngine::Benchmark
{

    struct MeasurementRecord
    {
        TArray<MeasuredFrame> Frames;
        f32 DeadlineMs = 0.0f;
        bool ContinuousEditorFrames = false;
        bool TraceOverflow = false;
        u32 CompletedSteps = 0; // camera/motion steps, not the intervening editor frames
    };

    [[nodiscard]] MeasuredFrame SnapshotMeasuredFrame(std::string_view cameraId, u32 index, f64 renderCallMs);
    [[nodiscard]] MeasuredFrame SnapshotEditorMeasuredFrame(std::string_view cameraId, u32 index);
    /// The groom pass's frame tick, read before a measured render and handed to
    /// SnapshotSceneStreaming after it: a render that drew no grooms leaves the
    /// pass's stats describing an earlier frame, which that row must not carry.
    [[nodiscard]] u64 GroomFrameTick();
    void SnapshotSceneStreaming(const Scene& scene, MeasuredFrame& sample, u64 groomFrameTickBefore);

    struct AppliedConfiguration
    {
        RenderingPath Path = RenderingPath::Deferred;
        u32 MSAASampleCount = 1;
        UpscaleMode Upscale = UpscaleMode::Off;
        UpscalerTechnique Technique = UpscalerTechnique::Spatial;
        bool RayTracedShadowsRequested = false;
        bool VirtualShadowMapsEnabled = false;
        bool SkinDiffusionEnabled = false;                ///< The switch, not proof a profile diffused (#1396).
        LightingTap LightingDebugTap = LightingTap::None; ///< A tapped run's SceneColor is that term (#1526).
    };
    [[nodiscard]] AppliedConfiguration SnapshotAppliedConfiguration();
    [[nodiscard]] bool ApplyEntityMotion(Scene& scene, const BenchmarkManifest& manifest, u32 frameIndex,
                                         std::string& outError);
    [[nodiscard]] bool ValidatePresetAdmission(const BenchmarkManifest& manifest, std::string_view backend,
                                               std::string& outError);

    // Host-supplied provenance for result.json.
    struct RunInfo
    {
        FString Backend; // "opengl" | "vulkan"
        FString GpuVendor;
        FString GpuRenderer;
        FString CommitSha; // "unknown" when unavailable
        FString MachineTag;
        FString Host; // "test-binary" | "editor-mcp"
        // How frames reached a display (#1259). The editor host's frame time is
        // the completed-frame interval, which includes present, so a VSync'd
        // window snaps it to the refresh; a reader needs this to read a 16.7 ms
        // tail. "offscreen" (no present), or "window" with the window's VSync.
        FString Presentation = "offscreen";
        std::optional<bool> VSync; // nullopt: not applicable (offscreen)
        u32 TotalFramesRendered = 0;
        // Set when a host could not confirm the declared warm-up frames
        // actually rendered (the editor host counts live frames and can time
        // out). The capture is still written — partial evidence is useful for
        // live inspection — but `capturedPose` is derived from the declared
        // frame count, so with this set it may describe a frame that never
        // rendered. result.json says so rather than asserting a pose it cannot
        // back.
        //
        // Despite the name, the editor host ALSO sets it when a MEASUREMENT
        // frame wait times out: McpToolsBenchmark then ends that camera's
        // sampling early, so the run has fewer measured frames than the
        // manifest declares and is not a valid budget sample.
        bool WarmupTimedOut = false;
        f32 FinalMockTimeSeconds = 0.0f;
        TArray<PassTimingRecord> PassTimings;
        TimingValidity Timing;
        ResolutionRecord Resolution;
        RendererCounters Counters;
        CrowdVisibilityCounts Crowd; // final untimed indirect counts
        MeasurementRecord Measurement;
        // Physical GPU bytes still resident once the scene is released (asset and renderer
        // caches, pools and histories remain). nullopt when the host did not measure it.
        std::optional<u64> GpuResidentBytesAfterSceneRelease;
        // The whole physical report at the end of measurement (#1342), written to
        // result.json as "memory". nullopt when the host took none.
        std::optional<RendererMemoryReport> MemoryReport;
        AppliedConfiguration Configuration;
    };

    // Per-capture context a derivation needs (Derive: linear-depth converts
    // hardware depth to view-space metres with the capturing camera's planes).
    struct CaptureContext
    {
        f32 CameraNearClip = 0.05f;
        f32 CameraFarClip = 1000.0f;
    };

    /// What CaptureAttachment knows about a source when it decides whether the
    /// frame sits in the source's [0, render) corner.
    struct RenderCornerQuery
    {
        f32 EffectiveScale = 1.0f;
        u32 TextureWidth = 0;
        u32 TextureHeight = 0;
        u32 PhysicalWidth = 0;
        u32 PhysicalHeight = 0;
        u32 RenderWidth = 0;
        u32 RenderHeight = 0;
        // The framebuffer whose attachment the source is, when it is one.
        bool HasOwnerFramebuffer = false;
        u32 OwnerViewportWidth = 0;
        u32 OwnerViewportHeight = 0;
        // The graph's registered descriptor for a source no framebuffer owns;
        // null when the registry has no entry.
        const RGResourceDesc* Desc = nullptr;
    };

    /// True when the dynamic render scale drew the frame into the source's
    /// corner, so a capture reads that rectangle instead of the whole texture.
    /// A framebuffer's attachment answers by that framebuffer's render
    /// viewport. A texture no framebuffer owns answers by its descriptor: only
    /// a display-sized Texture2D that is not FixedExtent (a screen-space
    /// compute output). A shadow array, a probe atlas or a texture the
    /// registry does not know is read whole, whatever its size.
    [[nodiscard]] bool IsDrawnIntoRenderCorner(const RenderCornerQuery& query);

    /// Capture one manifest attachment from the ACTIVE render graph at the
    /// size it was rendered at. Must run on the render thread with a frame's
    /// results resident (i.e. after the warm-up frames). Never resamples: a
    /// display-sized target under a dynamic render scale is read as its
    /// rendered corner, every other target whole.
    [[nodiscard]] CapturedAttachment CaptureAttachment(const ManifestAttachment& spec,
                                                       const CaptureContext& context = {});

    /// Apply the manifest's renderer-side state — the settings a scene cannot
    /// serialize (rendering path, DDGI, TAA, ...), the exposure mode, the
    /// upscaler (Off unless the manifest names one) and the dynamic render
    /// scale. FSR2's temporal locks decay on REAL time by contract, so a
    /// Temporal capture is not run-twice deterministic; its RepeatRmse must say
    /// so. ONE implementation for both front doors, so a new manifest knob
    /// cannot land in one host only. Must run on the render thread.
    void ApplyManifestRendererState(const BenchmarkManifest& manifest);

    /// Capture every manifest attachment for one camera, honouring the
    /// backend's declared-unsupported list (skipped entries are recorded, not
    /// errors). Must run on the render thread after the camera's warm-up.
    [[nodiscard]] CameraCaptureSet CaptureCameraSet(const BenchmarkManifest& manifest, std::string_view cameraId,
                                                    u32 captureFrameIndex, std::string_view backend,
                                                    const CaptureContext& context);

    /// Capture ONLY the attachments `sequence` names, as one sequence step.
    /// Same rules and readback as CaptureCameraSet; run on the render thread.
    [[nodiscard]] TArray<CapturedAttachment> CaptureSequenceAttachments(const BenchmarkManifest& manifest,
                                                                        const ManifestCameraSequence& sequence,
                                                                        std::string_view backend,
                                                                        const CaptureContext& context);

    /// Frames one camera renders in a run: warm-up, then the measured frames,
    /// then its sequence. Its last frame is the one the end-of-camera capture shows.
    [[nodiscard]] u32 CameraFrameCount(const BenchmarkManifest& manifest, const ManifestCamera& camera);

    /// The per-pass GPU timings of the most recently resolved frame, each with
    /// its validity.
    [[nodiscard]] TArray<PassTimingRecord> SnapshotPassTimings();

    /// How trustworthy those timings are: which frame they describe, how old
    /// they are, and how many frames the timer ring lost outright.
    [[nodiscard]] TimingValidity SnapshotTimingValidity();

    /// The resolution the active render graph is actually rendering and
    /// presenting at. `Measured` is false when there is no live graph.
    [[nodiscard]] ResolutionRecord SnapshotResolution();

    /// Frame-level draw/triangle/instance counters + tracked GPU memory.
    [[nodiscard]] RendererCounters SnapshotRendererCounters();

    /// The HEAD commit of the checkout around the working directory, degraded to
    /// "unknown" — provenance metadata for result.json, never something a capture
    /// may fail over. Read from the .git metadata, no git process (issue #2007).
    [[nodiscard]] std::string QueryCommitShaViaGit();

    /// HEAD's commit as recorded under the nearest `.git` at or above `startDirectory`:
    /// a checkout or a linked worktree (`gitdir:` file, `commondir`), a detached HEAD,
    /// a loose ref or `packed-refs`, SHA-1 or SHA-256. "unknown" when none of them yields
    /// a full SHA; reftable ref storage and $GIT_DIR overrides are not read.
    [[nodiscard]] std::string ReadCommitShaFromGitMetadata(const std::filesystem::path& startDirectory);

    /// The machine tag result.json records — same key the perf history uses,
    /// so captures and timings join. `overrideTag` (e.g. --olo-perf-machine)
    /// wins; otherwise COMPUTERNAME / HOSTNAME / "unknown", sanitized.
    [[nodiscard]] std::string ResolveMachineTag(std::string_view overrideTag);

    /// Write the self-describing result directory: every captured file, a
    /// verbatim copy of the manifest, and result.json (schema, provenance,
    /// determinism echo, per-attachment metadata, pass timings). Returns
    /// false and fills `outError` on any I/O failure.
    [[nodiscard]] bool WriteResultDirectory(const BenchmarkManifest& manifest,
                                            const std::filesystem::path& manifestSourcePath,
                                            const std::filesystem::path& outDir,
                                            std::span<const CameraCaptureSet> cameraSets,
                                            const RunInfo& runInfo,
                                            std::string& outError);
} // namespace OloEngine::Benchmark
