#include "OloEnginePCH.h"
#include "OloEngine/Terrain/Foliage/FoliageGPUCuller.h"

#include "OloEngine/Debug/Profiler.h"
#include "OloEngine/Renderer/ComputeShader.h"
#include "OloEngine/Renderer/Debug/StagedBufferReadback.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/VertexBuffer.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <exception>
#include <limits>

namespace OloEngine
{
    namespace
    {
        // The cull kernels every culler binds (see PreloadShaders).
        struct SharedCullKernels
        {
            Ref<ComputeShader> ChunkCull;
            Ref<ComputeShader> ChunkList;
            Ref<ComputeShader> PlantMark;
            Ref<ComputeShader> StreamScan;
            Ref<ComputeShader> PlantScatter;
            Ref<ComputeShader> ChunkCullVsm; ///< Optional: the clip-level variant (#1580).
        };
        SharedCullKernels s_CullKernels;

        constexpr u32 kChunkCullWorkgroupSize = 64;

        // The dispatch-local halves of the binding set. 15 and 17 are the
        // instance-cull family's own numbers used for their own roles; 18/19 are
        // the two dispatch-local slots GPUFrustumCuller already borrows. See the
        // binding note at the top of FoliageCullCommon.glsl.
        constexpr u32 kTableBinding = 18;
        constexpr u32 kStateBinding = 19;

        // The state buffer's tail, in words: a FoliageLayerView a layer, then a flag, a list entry
        // and three masks with their offsets a chunk.
        constexpr u32 kLayerViewWords = static_cast<u32>(sizeof(FoliageGPUCuller::LayerView) / sizeof(u32));
        constexpr u32 kChunkWords = 1u + 1u + 9u;

        [[nodiscard]] glm::vec4 PlaneToVec4(const Plane& plane)
        {
            return { plane.Normal.x, plane.Normal.y, plane.Normal.z, plane.Distance };
        }

        [[nodiscard]] constexpr u32 DispatchGroups(u32 items, u32 workgroupSize)
        {
            return items / workgroupSize + static_cast<u32>(items % workgroupSize != 0u);
        }
    } // namespace

    u32 FoliageGPUCuller::PreloadShaders()
    {
        const auto ensure = [](Ref<ComputeShader>& kernel, const char* path) -> u32
        {
            if (!kernel || !kernel->IsValid())
                kernel = ComputeShader::Create(path);
            return kernel && kernel->IsValid() ? 1u : 0u;
        };
        return ensure(s_CullKernels.ChunkCull, "assets/shaders/compute/FoliageChunkCull.comp") +
               ensure(s_CullKernels.ChunkList, "assets/shaders/compute/FoliageChunkList.comp") +
               ensure(s_CullKernels.PlantMark, "assets/shaders/compute/FoliagePlantMark.comp") +
               ensure(s_CullKernels.StreamScan, "assets/shaders/compute/FoliageStreamScan.comp") +
               ensure(s_CullKernels.PlantScatter, "assets/shaders/compute/FoliagePlantScatter.comp") +
               ensure(s_CullKernels.ChunkCullVsm, "assets/shaders/compute/FoliageChunkCullVsm.comp");
    }

    std::array<const ComputeShader*, 5> FoliageGPUCuller::GetViewCullPrograms() const
    {
        return { m_ChunkCullShader.Raw(), m_ChunkListShader.Raw(), m_PlantMarkShader.Raw(), m_StreamScanShader.Raw(),
                 m_PlantScatterShader.Raw() };
    }

    void FoliageGPUCuller::ReleaseSharedShaders()
    {
        s_CullKernels = {};
    }

    void FoliageGPUCuller::EnsureInitialised()
    {
        if (m_Initialised || m_LoadFailed)
        {
            return;
        }

        // Every draw reads its run of the shared stream through the command's first instance.
        if (!RenderCommand::SupportsIndirectFirstInstance())
        {
            OLO_CORE_ERROR("FoliageGPUCuller: the device ignores the first instance of an indirect draw — foliage submits "
                           "every generated plant, uncompacted");
            m_LoadFailed = true;
            return;
        }

        // Normally created at renderer init; a culler built without one (a
        // test, a tool) creates them here.
        (void)PreloadShaders();
        m_ChunkCullShader = s_CullKernels.ChunkCull;
        m_ChunkListShader = s_CullKernels.ChunkList;
        m_PlantMarkShader = s_CullKernels.PlantMark;
        m_StreamScanShader = s_CullKernels.StreamScan;
        m_PlantScatterShader = s_CullKernels.PlantScatter;

        const auto loaded = [](const Ref<ComputeShader>& kernel)
        { return kernel && kernel->IsValid(); };
        if (!loaded(m_ChunkCullShader) || !loaded(m_ChunkListShader) || !loaded(m_PlantMarkShader) ||
            !loaded(m_StreamScanShader) || !loaded(m_PlantScatterShader))
        {
            // LOUD, once, and the caller keeps drawing every instance — a
            // correct frame that costs more, never a quietly empty one.
            OLO_CORE_ERROR("FoliageGPUCuller: compute shader load failed (chunk cull={}, chunk list={}, plant mark={}, stream "
                           "scan={}, plant scatter={}) — foliage falls back to submitting every generated plant, uncompacted",
                           loaded(m_ChunkCullShader), loaded(m_ChunkListShader), loaded(m_PlantMarkShader),
                           loaded(m_StreamScanShader), loaded(m_PlantScatterShader));
            m_LoadFailed = true;
            m_ChunkCullShader.Reset();
            m_ChunkListShader.Reset();
            m_PlantMarkShader.Reset();
            m_StreamScanShader.Reset();
            m_PlantScatterShader.Reset();
            return;
        }

        // Optional (#1580): the clip-level variant only adds the dirty-page
        // test. Without it a clip level culls like any view -- every chunk in
        // its frustum -- which draws more and is still correct; said once.
        m_ChunkCullVsmShader = s_CullKernels.ChunkCullVsm;
        if (!loaded(m_ChunkCullVsmShader))
        {
            OLO_CORE_ERROR("FoliageGPUCuller: FoliageChunkCullVsm.comp did not load -- virtual-shadow-map clip levels "
                           "cull foliage without the dirty-page test and redraw every cached page they cover");
            m_ChunkCullVsmShader.Reset();
        }

        m_Initialised = true;
    }

    bool FoliageGPUCuller::AllocateTable(TableResources& out, const Ref<FFoliageTreeTable>& source)
    {
        out = {};
        if (!source || source->GetHeader().RowCount == 0)
            return false;
        const u64 bytes = source->GetGpuBytes();
        try
        {
            // The table of a large forest can exceed
            // Vulkan's whole frame arena. Upload into the persistent SSBO in
            // command order, including when a rebuild spans multiple frames.
            // GL uploads are ordered already. Keep the resident draw hint:
            // a streaming hint made every Navi 10 cull read about 5x slower.
            const auto usage = RendererAPI::GetAPI() == RendererAPI::API::Vulkan
                                   ? StorageBufferUsage::StreamCommandOrdered
                                   : StorageBufferUsage::DynamicDraw;
            out.Buffer = StorageBuffer::Create(static_cast<u32>(bytes), kTableBinding, usage);
        }
        catch (const std::exception& error)
        {
            OLO_CORE_ERROR("FoliageGPUCuller: {} byte tree table allocation failed: {}", bytes, error.what());
            out = {};
            return false;
        }
        if (!out.Buffer || !out.Buffer->GetRHIHandle().IsValid())
        {
            OLO_CORE_ERROR("FoliageGPUCuller: could not allocate the {} byte tree table", bytes);
            out = {};
            return false;
        }
        out.Source = source;
        return true;
    }

    bool FoliageGPUCuller::UploadTable(TableResources& out, const Ref<FFoliageTreeTable>& source)
    {
        OLO_PROFILE_FUNCTION();

        if (!AllocateTable(out, source))
            return false;
        u64 cursor = 0;
        if (source->Upload(out.Buffer->GetRHIHandle(), cursor, std::numeric_limits<u64>::max()))
            return true;
        OLO_CORE_ERROR("FoliageGPUCuller: the tree table upload failed at byte {} of {}", cursor, source->GetGpuBytes());
        out = {};
        return false;
    }

    Ref<VertexBuffer> FoliageGPUCuller::CreateRefStream(u32 refs, const u32* data)
    {
        const u64 bytes = static_cast<u64>(std::max(refs, 1u)) * sizeof(u32);
        if (bytes > std::numeric_limits<u32>::max())
        {
            OLO_CORE_ERROR("FoliageGPUCuller: a stream of {} plant refs does not fit a 32-bit buffer size", refs);
            return {};
        }
        auto stream = data ? VertexBuffer::Create(static_cast<const void*>(data), static_cast<u32>(bytes))
                           : VertexBuffer::Create(static_cast<u32>(bytes));
        if (!stream || !stream->GetRHIHandle().IsValid())
        {
            OLO_CORE_ERROR("FoliageGPUCuller: could not allocate a {} byte plant ref stream", bytes);
            return {};
        }
        stream->SetLayout({ { ShaderDataType::Int, "a_PlantRef" } });
        return stream;
    }

    u32 FoliageGPUCuller::EstimateRefs(const FFoliageTreeTable& table, const ViewInputs& inputs, std::span<const LayerView> layers)
    {
        OLO_PROFILE_FUNCTION();

        u64 refs = 0;
        const auto count = std::min(layers.size(), static_cast<sizet>(table.GetLayers().Num()));
        for (sizet i = 0; i < count; ++i)
        {
            const LayerView& view = layers[i];
            if (view.MaxDistance < 0.0f)
                continue;
            const f32 meshTo = std::max(view.NearTo, view.MiddleTo);
            for (const auto& cell : table.GetSizingCells(static_cast<u32>(i)))
            {
                // The chunk pass's test over a box that holds every chunk box of the cell.
                // Distance first: it is the cheaper test and, on a terrain larger
                // than the draw distance, rejects most cells.
                const BoundingBox box = FoliageTreeTable::PlantBounds(cell.RootMin, cell.RootMax, cell.MaxScale, cell.MaxHeightScale,
                                                                      table.GetLayers()[static_cast<i32>(i)]);
                const f32 distance = glm::length(glm::clamp(inputs.DistanceOrigin, box.Min, box.Max) - inputs.DistanceOrigin) * inputs.MinStretch;
                if (distance > view.MaxDistance || !inputs.ViewFrustum.IsBoundingBoxVisible(box))
                    continue;
                refs += distance <= meshTo ? 2u * static_cast<u64>(cell.Plants) : cell.Plants;
            }
        }
        return static_cast<u32>(std::min<u64>(refs, MostRefs(table.GetHeader().RowCount)));
    }

    FoliageGPUCuller::SizingView FoliageGPUCuller::MakeSizingView(const ViewInputs& inputs, std::span<const LayerView> layers)
    {
        SizingView out;
        for (u32 i = 0; i < static_cast<u32>(out.Planes.size()); ++i)
        {
            const Plane& plane = inputs.ViewFrustum.GetPlane(static_cast<Frustum::Planes>(i));
            out.Planes[i] = glm::vec4(plane.Normal, plane.Distance);
        }
        out.DistanceOrigin = inputs.DistanceOrigin;
        u64 key = 0xcbf29ce484222325ull;
        const auto mix = [&key](f32 value)
        { key = (key ^ std::bit_cast<u32>(value)) * 0x100000001b3ull; };
        for (const LayerView& layer : layers)
            for (const f32 value : { layer.MaxDistance, layer.NearTo, layer.MiddleFrom, layer.MiddleTo, layer.PictureFrom })
                mix(value);
        mix(inputs.MinStretch);
        out.LayersKey = key;
        out.Valid = true;
        return out;
    }

    bool FoliageGPUCuller::SizingViewMoved(const SizingView& then, const SizingView& now)
    {
        if (!then.Valid || !now.Valid || then.LayersKey != now.LayersKey)
            return true;
        // Every comparison below is written so that a NaN fails it: a
        // non-finite view is never trusted to match.
        if (!(glm::length(now.DistanceOrigin - then.DistanceOrigin) <= kSizingMoveMetres))
            return true;
        for (sizet i = 0; i < then.Planes.size(); ++i)
        {
            const glm::vec3 normalThen(then.Planes[i]);
            const glm::vec3 normalNow(now.Planes[i]);
            // A non-finite plane (a degenerate projection) never matches, so
            // the estimate is retaken rather than trusted.
            const f32 turn = glm::dot(normalThen, normalNow);
            const f32 slide = std::abs(then.Planes[i].w - now.Planes[i].w);
            if (!(turn >= kSizingTurnCos) || !(slide <= kSizingMoveMetres))
                return true;
        }
        return false;
    }

    u64 FoliageGPUCuller::ViewResources::GetGpuBytes() const
    {
        return static_cast<u64>(Stream ? Capacity : 0u) * sizeof(u32) + (State ? State->GetSize() : 0u) +
               (DrawArgs ? DrawArgs->GetSize() : 0u);
    }

    bool FoliageGPUCuller::EnsureViewCapacity(ViewResources& view, u32 capacity, const FFoliageTreeTable& table, u32 partCount) const
    {
        OLO_PROFILE_FUNCTION();

        bool recreated = false;
        const u32 wanted = std::max({ view.Capacity, capacity, 1u });
        if (!view.Stream || wanted != view.Capacity)
        {
            // No slack added here: the caller's capacity already carries
            // StreamCapacityFor's headroom, and a view that outgrows it
            // overflows (bounded, counted) and comes back through here with
            // what it asked for (#1581).
            view.Stream = CreateRefStream(wanted);
            view.Capacity = view.Stream ? wanted : 0u;
            recreated = true;
            if (!view.Stream)
                return true;
        }

        const u32 layers = table.GetHeader().LayerCount;
        const u32 chunks = table.GetHeader().ChunkCount;
        // A new stream gets a new State, so its demand starts over against the new capacity.
        if (!view.State || recreated || view.LayerCapacity != layers || view.ChunkCapacity != chunks)
        {
            const u64 bytes = sizeof(FoliageCullStateHeader) +
                              (static_cast<u64>(layers) * kLayerViewWords + static_cast<u64>(chunks) * kChunkWords) * sizeof(u32);
            view.State.Reset();
            if (bytes <= std::numeric_limits<u32>::max())
                view.State = StorageBuffer::Create(static_cast<u32>(bytes), kStateBinding, StorageBufferUsage::DynamicCopy);
            // Zeroed once, here, because nothing else ever seeds the demand.
            if (view.State)
                view.State->ClearData();
            view.LayerCapacity = layers;
            view.ChunkCapacity = chunks;
        }

        if (!view.DrawArgs || view.PartCapacity < partCount)
        {
            view.PartCapacity = std::max(partCount, 1u);
            view.DrawArgs = StorageBuffer::Create(view.PartCapacity * kDrawArgsStride,
                                                  ShaderBindingLayout::SSBO_INSTANCE_DRAW_INDIRECT,
                                                  StorageBufferUsage::DynamicCopy);
        }
        return recreated;
    }

    bool FoliageGPUCuller::Cull(const TableResources& table, ViewResources& view, std::span<const Part> parts,
                                std::span<const LayerView> layers, const ViewInputs& inputs, bool emitStats)
    {
        OLO_PROFILE_FUNCTION();

        if (!m_Initialised || !table.IsValid() || !view.IsValid() || parts.empty())
            return false;
        const FFoliageTreeTableHeader& header = table.Source->GetHeader();
        if (layers.size() != header.LayerCount || view.LayerCapacity != header.LayerCount ||
            view.ChunkCapacity != header.ChunkCount || view.PartCapacity < parts.size())
            return false;

        // Write-after-READ. This slot's buffers may still be the source of a
        // draw recorded earlier in the frame -- the shadow regions run one after
        // another and reuse the slots, so the atlas region's cull writes over
        // what the CSM region's draws read. GL and Vulkan both allow a dispatch
        // to overlap an earlier draw, so the ordering has to be asked for.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::VertexAttribArray |
                                     MemoryBarrierFlags::Command);

        // ── 1. Seed the commands. The index range and the run are CPU knowledge;
        // the scan publishes the instances. ──
        TArray<FoliageCullDrawArgs> args;
        args.SetNum(static_cast<i32>(parts.size()));
        for (sizet i = 0; i < parts.size(); ++i)
        {
            auto& arg = args[static_cast<i32>(i)];
            arg.Count = parts[i].IndexCount;
            arg.FirstIndex = parts[i].BaseIndex;
            arg.Layer = parts[i].Layer;
            arg.Level = static_cast<u32>(parts[i].DrawnLevel);
        }
        view.DrawArgs->SetData(args.GetData(), static_cast<u32>(args.Num()) * kDrawArgsStride, 0);
        view.PartCount = static_cast<u32>(parts.size());

        // ── 2. Seed the state: the header up to the demand, and the layers. The chunk
        // lists behind them are rewritten by the kernels before they are read. ──
        FoliageCullStateHeader state{};
        constexpr std::array kPlanes{ Frustum::Planes::Left, Frustum::Planes::Right, Frustum::Planes::Bottom,
                                      Frustum::Planes::Top, Frustum::Planes::Near, Frustum::Planes::Far };
        for (sizet i = 0; i < kPlanes.size(); ++i)
            state.Planes[i] = PlaneToVec4(inputs.ViewFrustum.GetPlane(kPlanes[i]));
        state.Eye = glm::vec4(inputs.DistanceOrigin, inputs.MinStretch);
        for (i32 row = 0; row < 3; ++row)
            state.ToWorld[row] = glm::vec4(inputs.ToWorld[0][row], inputs.ToWorld[1][row], inputs.ToWorld[2][row], 0.0f);
        state.ChunkCount = header.ChunkCount;
        state.LayerCount = header.LayerCount;
        state.ArgCount = static_cast<u32>(parts.size());
        state.StreamCapacity = m_DebugOutputCapacity != 0u ? std::min(m_DebugOutputCapacity, view.Capacity) : view.Capacity;
        state.EmitStats = emitStats ? 1u : 0u;
        state.LayerViewOffset = 0u;
        state.FlagOffset = header.LayerCount * kLayerViewWords;
        state.ListOffset = state.FlagOffset + header.ChunkCount;
        state.MarkOffset = state.ListOffset + header.ChunkCount;
        // A clip level is culled against the VSM's dirty pages as well (#1580)
        // when the variant and the pyramid are both there.
        const bool vsmLevel = inputs.VsmClipLevel >= 0 && inputs.VsmHPB.IsValid() && m_ChunkCullVsmShader;
        if (inputs.VsmClipLevel >= 0 && !vsmLevel && !m_WarnedVsmChunkCullUnavailable)
        {
            OLO_CORE_WARN("FoliageGPUCuller: clip level {} is culled without the dirty-page test (pyramid {}, variant "
                          "{}) -- its cached foliage pages are redrawn. Further levels not logged.",
                          inputs.VsmClipLevel, inputs.VsmHPB.IsValid(), m_ChunkCullVsmShader != nullptr);
            m_WarnedVsmChunkCullUnavailable = true;
        }
        if (vsmLevel)
        {
            state.VsmLocalToClip = inputs.VsmLocalToClip;
            state.VsmLevel = glm::ivec4(inputs.VsmClipLevel + 1, inputs.VsmPageOffset.x, inputs.VsmPageOffset.y, 0);
        }
        // Up to the demand, never over it -- see kFoliageCullSeededHeaderBytes.
        view.State->SetData(&state, kFoliageCullSeededHeaderBytes, 0);
        if (vsmLevel)
        {
            view.State->SetData(reinterpret_cast<const u8*>(&state) + kFoliageCullVsmHeaderOffset,
                                static_cast<u32>(sizeof(state)) - kFoliageCullVsmHeaderOffset, kFoliageCullVsmHeaderOffset);
        }
        view.State->SetData(layers.data(), static_cast<u32>(layers.size_bytes()), static_cast<u32>(sizeof(state)));

        // ── 3. Bind and dispatch ──
        RenderCommand::BindStorageBuffer(kTableBinding, table.Buffer->GetRHIHandle());
        view.State->Bind();    // 19
        view.DrawArgs->Bind(); // 17
        RenderCommand::BindStorageBuffer(ShaderBindingLayout::SSBO_INSTANCE_DATA, view.Stream->GetRHIHandle());

        if (vsmLevel)
        {
            RenderCommand::BindStorageBuffer(ShaderBindingLayout::SSBO_VSM_HPB, inputs.VsmHPB);
            m_ChunkCullVsmShader->Bind();
        }
        else
        {
            m_ChunkCullShader->Bind();
        }
        RenderCommand::DispatchCompute(DispatchGroups(header.ChunkCount, kChunkCullWorkgroupSize), 1, 1);
        // Each pass READS what the one before wrote. Without
        // the barrier it reads whatever the previous frame left there, which is
        // the plausible-but-wrong result this whole class is written to avoid.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);

        m_ChunkListShader->Bind();
        RenderCommand::DispatchCompute(1, 1, 1);
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command);

        const RHI::ResourceHandle dispatchArgs = view.State->GetRHIHandle();
        m_PlantMarkShader->Bind();
        RenderCommand::DispatchComputeIndirect(dispatchArgs, kFoliageCullDispatchOffset);
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage);

        m_StreamScanShader->Bind();
        RenderCommand::DispatchCompute(1, 1, 1);
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command);

        m_PlantScatterShader->Bind();
        RenderCommand::DispatchComputeIndirect(dispatchArgs, kFoliageCullDispatchOffset);

        // Three consumers downstream, three barrier classes: the draw reads the
        // stream as a VERTEX stream, reads the args as an INDIRECT
        // command, and a later cull into the same slot must not start
        // before this one's draw has read it.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::Command |
                                     MemoryBarrierFlags::VertexAttribArray);
        return true;
    }

    bool FoliageGPUCuller::ReadStaged(RHI::ResourceHandle source, u32 offset, u32 size, void* dest) const
    {
        if (size == 0u)
            return true;
        // Through the staging copy, never off the live buffer: a CPU read of a
        // buffer the cull writes with atomics and the draws read as a vertex
        // stream migrates it out of video memory for good. #1391 measured it:
        // one direct readback left the main view's cull 0.09 -> 1.9 ms and its
        // forward draw 3 -> 21 ms for the rest of the process. See
        // StagedBufferReadback and docs/agent-rules/gpu-readback-stats-channel.md.
        m_Readback.Stage(source, offset, size, MemoryBarrierFlags::ShaderStorage);
        return m_Readback.Read(dest, size);
    }

    const FFoliageCullRun* FoliageGPUCuller::Readback::Find(u32 layer, Level level) const
    {
        for (const FFoliageCullRun& run : Runs)
            if (run.Layer == layer && run.DrawnLevel == level)
                return &run;
        return nullptr;
    }

    u32 FoliageGPUCuller::Readback::PlantsOf(u32 layer) const
    {
        TArray<u32> refs;
        for (const FFoliageCullRun& run : Runs)
            if (run.Layer == layer)
                refs.Append(run.Refs);
        const std::span<u32> all(refs.GetData(), static_cast<sizet>(refs.Num()));
        std::ranges::sort(all);
        return static_cast<u32>(all.size() - std::ranges::unique(all).size());
    }

    bool FoliageGPUCuller::ReadbackResult(const ViewResources& view, Readback& out) const
    {
        OLO_PROFILE_FUNCTION();

        out = {};
        if (!view.IsValid() || view.PartCount == 0)
            return false;

        // The staging buffer grows to the whole stream; a census is
        // occasional, so it is handed back after every read rather than held
        // as host-visible memory the memory report does not count.
        struct ReleaseStaging
        {
            StagedBufferReadback& Staging;
            ~ReleaseStaging()
            {
                Staging.Release();
            }
        } releaseStaging{ m_Readback };

        FoliageCullStateHeader header{};
        if (!ReadStaged(view.State->GetRHIHandle(), 0, static_cast<u32>(sizeof(header)), &header))
            return false;
        out.ChunksVisible = header.VisibleChunks;
        out.PlantsVisible = header.VisiblePlants;
        out.Wanted = header.StreamWanted;
        out.Demand = header.StreamDemand;

        TArray<FoliageCullDrawArgs> args;
        args.SetNum(static_cast<i32>(view.PartCount));
        if (!ReadStaged(view.DrawArgs->GetRHIHandle(), 0, view.PartCount * kDrawArgsStride, args.GetData()))
            return false;
        for (const FoliageCullDrawArgs& arg : args)
        {
            const auto level = static_cast<Level>(arg.Level);
            if (const FFoliageCullRun* known = out.Find(arg.Layer, level))
            {
                if (static_cast<u32>(known->Refs.Num()) != arg.InstanceCount)
                {
                    OLO_CORE_ERROR("FoliageGPUCuller: two draws of layer {} level {} disagree on their instances", arg.Layer, arg.Level);
                    return false;
                }
                continue;
            }
            if (static_cast<u64>(arg.BaseInstance) + arg.InstanceCount > view.Capacity)
            {
                OLO_CORE_ERROR("FoliageGPUCuller: layer {} level {} draws past the stream ({} + {} of {})", arg.Layer, arg.Level,
                               arg.BaseInstance, arg.InstanceCount, view.Capacity);
                return false;
            }
            FFoliageCullRun run;
            run.Layer = arg.Layer;
            run.DrawnLevel = level;
            run.Refs.SetNum(static_cast<i32>(arg.InstanceCount));
            if (!ReadStaged(view.Stream->GetRHIHandle(), arg.BaseInstance * static_cast<u32>(sizeof(u32)),
                            arg.InstanceCount * static_cast<u32>(sizeof(u32)), run.Refs.GetData()))
                return false;
            out.Runs.Add(std::move(run));
        }
        return true;
    }

    // ── FoliageCullDemandReadback (#1581) ────────────────────────────────────

    FoliageCullDemandReadback::~FoliageCullDemandReadback()
    {
        Release();
    }

    void FoliageCullDemandReadback::Release()
    {
        for (auto& slot : m_Slots)
        {
            if (slot.Fence != 0)
                RenderCommand::DestroyFence(slot.Fence);
            if (slot.Buffer.IsValid())
                RenderCommand::DeleteBuffer(slot.Buffer);
            slot = {};
        }
        m_Next = 0;
    }

    void FoliageCullDemandReadback::DiscardInFlight()
    {
        for (auto& slot : m_Slots)
        {
            if (slot.Pending)
                slot.Discarded = true;
        }
    }

    u32 FoliageCullDemandReadback::GetSlotsInFlight() const
    {
        return static_cast<u32>(std::ranges::count_if(m_Slots, [](const Slot& slot)
                                                      { return slot.Pending; }));
    }

    bool FoliageCullDemandReadback::Capture(std::span<const RHI::ResourceHandle> states)
    {
        OLO_PROFILE_FUNCTION();

        if (states.empty() || std::ranges::none_of(states, [](const RHI::ResourceHandle& state)
                                                   { return state.IsValid(); }))
            return false;

        Slot& slot = m_Slots[m_Next];
        // Every slot still in flight: skip rather than wait. The demands
        // are running maxima that stay in the State buffers, so the next
        // capture still carries whatever this one would have.
        if (slot.Pending)
            return false;

        const u64 bytes = static_cast<u64>(states.size()) * sizeof(u32);
        if (!slot.Buffer.IsValid() || slot.Bytes < bytes)
        {
            if (slot.Buffer.IsValid())
                RenderCommand::DeleteBuffer(slot.Buffer);
            slot.Buffer = RenderCommand::CreateBufferHandle();
            if (!slot.Buffer.IsValid())
            {
                slot.Bytes = 0;
                return false;
            }
            RenderCommand::AllocateBufferStorage(slot.Buffer, bytes, RHI::MemoryResidency::DeviceToHost);
            slot.Bytes = bytes;
        }

        // The demands were written by the cull kernels' atomics (ShaderStorage),
        // and a buffer copy is a BufferUpdate client: both, or the copy reads a
        // value that is right most of the time.
        RenderCommand::MemoryBarrier(MemoryBarrierFlags::ShaderStorage | MemoryBarrierFlags::BufferUpdate);
        slot.Valid.SetNumZeroed(static_cast<i32>(states.size()));
        for (sizet i = 0; i < states.size(); ++i)
        {
            if (!states[i].IsValid())
                continue;
            RenderCommand::CopyBufferSubData(states[i], slot.Buffer, kFoliageCullSeededHeaderBytes,
                                             i * sizeof(u32), sizeof(u32));
            slot.Valid[static_cast<i32>(i)] = 1u;
        }

        slot.Fence = RenderCommand::CreateFence();
        if (slot.Fence == 0)
        {
            OLO_CORE_WARN("FoliageCullDemandReadback: fence creation failed; this capture is dropped (the demand "
                          "stays in the State buffers for the next one).");
            return false;
        }
        slot.Pending = true;
        slot.Discarded = false;
        m_Next = (m_Next + 1u) % kRingSlots;
        return true;
    }

    bool FoliageCullDemandReadback::Poll(TArray<u32>& out)
    {
        OLO_PROFILE_FUNCTION();

        out.Reset();
        bool retired = false;
        TArray<u32> demands;
        for (auto& slot : m_Slots)
        {
            if (!slot.Pending || !RenderCommand::IsFenceSignaled(slot.Fence))
                continue;

            RenderCommand::DestroyFence(slot.Fence);
            slot.Fence = 0;
            slot.Pending = false;
            if (slot.Discarded)
            {
                slot.Discarded = false;
                continue;
            }
            const auto entries = static_cast<i32>(slot.Valid.Num());
            demands.SetNumZeroed(entries);
            RenderCommand::ReadBufferSubData(slot.Buffer, 0, static_cast<u64>(entries) * sizeof(u32),
                                             demands.GetData());

            if (out.Num() < entries)
                out.SetNumZeroed(entries);
            for (i32 i = 0; i < entries; ++i)
            {
                if (slot.Valid[i] == 0u)
                    continue;
                out[i] = std::max(out[i], demands[i]);
            }
            retired = true;
        }
        return retired;
    }
} // namespace OloEngine
