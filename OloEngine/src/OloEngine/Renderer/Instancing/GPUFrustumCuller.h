#pragma once

#include "OloEngine/Containers/Array.h"

#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Instancing/InstanceBuffer.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <glm/glm.hpp>
#include <span>
#include <vector>

namespace OloEngine
{
    class ComputeShader;
    class StorageBuffer;

    // @brief GPU-driven per-instance frustum culling for huge instance counts.
    //
    // For dense scatter / crowd / foliage scenes the CPU cull loop in
    // `Renderer3D::DrawMeshInstanced(span<glm::mat4>)` becomes the bottleneck
    // around 10k+ instances. This class moves the test to the GPU:
    //
    //   1. CPU uploads the full `InstanceData[]` to a private input SSBO
    //      (binding SSBO_INSTANCE_CULL_INPUT = 16).
    //   2. The cull compute (`InstanceFrustumCull.comp`) reads the input,
    //      derives the 6 frustum planes from the camera UBO's ViewProjection,
    //      transforms each instance's local bounding sphere to world space,
    //      and `atomicAdd`-appends survivors into an output SSBO bound at
    //      SSBO_INSTANCE_DATA = 15.
    //   3. The same atomic increment populates `instanceCount` in a 5-uint
    //      `DrawElementsIndirectCommand` SSBO bound at
    //      SSBO_INSTANCE_DRAW_INDIRECT = 17.
    //   4. `RendererAPI::DrawBoundElementsIndirect` reads the indirect command
    //      (no CPU round trip) and draws exactly the surviving instances.
    //
    // **Multiple GPU-cull submissions per frame**: each call returns a fresh
    // (input, output, indirect) triple from an internal pool. The output
    // buffer is a `Ref<InstanceBuffer>` that the command dispatcher binds at
    // SSBO_INSTANCE_DATA in place of `Renderer3D::s_Data.ModelInstanceBuffer`
    // — without the pool, two submissions in the same frame would clobber
    // each other's culled data at slot 15.
    //
    // **Frame lifetime**: pool slots become available again at
    // `BeginFrame()`. Buffers stay allocated across frames; their sizes grow
    // monotonically with the largest submission seen so far.
    // The two routing decisions an instanced submission makes about the GPU
    // cull, as pure functions so a contract test pins them without a device
    // or a missing shader file (#1906).
    namespace GPUCullRouting
    {
        // GPU cull, or the CPU sphere loop: only with the frustum kernel
        // loaded, and only for a batch at or over the threshold.
        [[nodiscard]] constexpr bool UseGPUCull(const bool cullEnabled, const bool frustumKernelUsable,
                                                const sizet instanceCount, const u32 threshold)
        {
            return cullEnabled && frustumKernelUsable && instanceCount >= static_cast<sizet>(threshold);
        }

        // Two-phase Hi-Z occlusion (either path's), or single-phase: never
        // without the occlusion kernel, which alone writes the phase-2 draw's
        // indirect command, never with the culling camera frozen, and never for a
        // material without a depth test: it shows through what hides its bounds.
        [[nodiscard]] constexpr bool UseTwoPhaseOcclusion(const bool hzbOcclusionEnabled, const bool cullingCameraFrozen,
                                                          const bool occlusionKernelLoaded, const bool depthTested)
        {
            return hzbOcclusionEnabled && !cullingCameraFrozen && occlusionKernelLoaded && depthTested;
        }
    } // namespace GPUCullRouting

    class GPUFrustumCuller : public RefCounted
    {
      public:
        // A resolved instance link supplies render-relative motion at replay.
        // Unlinked inputs still arrive in world space. Only their translations
        // change here, never the pose history or identity of either kind.
        static void PrepareCullInput(std::span<InstanceData> instances, const glm::vec3& origin);

        // Result returned by `Cull()` — the dispatcher binds these and calls
        // `DrawBoundElementsIndirect(IndirectBufferID)`.
        struct CullResult
        {
            Ref<InstanceBuffer> OutputBuffer;  // bind at SSBO_INSTANCE_DATA = 15 before the draw
            Ref<StorageBuffer> IndirectBuffer; // pass to glDrawElementsIndirect
            // A reflected root ABI payload whose instance-data address is
            // written by the cull compute itself. On Vulkan,
            // SetNextDrawRootData() completes its other fields and hands it to
            // a compatible indirect draw; GL retains its normal bind-state path.
            Ref<StorageBuffer> RootDataBuffer;
            u32 RootDataAddressOffsetBytes = 0;
            u32 InputCount = 0; // pre-cull count, recorded for the profiler
        };

        // Per-frame Hi-Z occlusion inputs (#431). When `Enabled` and a valid
        // HZB is supplied via `SetOcclusion()`, `Cull()` dispatches the
        // frustum + occlusion compute (`InstanceOcclusionCull.comp`) instead of
        // the frustum-only one, additionally rejecting instances whose
        // screen-space bounds are fully behind the retained depth pyramid.
        //
        // The HZB is built from the PREVIOUS frame's scene depth (this frame's
        // depth does not exist yet at submission time), so bounds are
        // reprojected with `PrevViewProjection` — see InstanceOcclusionCull.comp.
        struct HZBOcclusionInputs
        {
            bool Enabled = false;
            RHI::ResourceHandle HZBTexture{}; // max-reduction pyramid (last frame)
            u32 MipCount = 0;
            glm::mat4 PrevViewProjection{ 1.0f }; // last frame's view-projection
            glm::vec2 HZBSize{ 0.0f };            // HZB texture size in texels (power-of-2)
            glm::vec2 HZBUVFactor{ 1.0f };        // viewport / HZB size
            f32 DepthBias = 0.0f;                 // device-Z slack before a reject fires

            [[nodiscard]] bool IsUsable() const
            {
                return Enabled && HZBTexture.IsValid() && MipCount > 0;
            }
        };

        // Result of a two-phase phase-1 cull (#431). Phase 1 (dispatched
        // at submission, against the PREVIOUS frame's HZB) writes the survivors +
        // their indirect command (drawn first) AND appends frustum-visible but
        // occluded instances to a reject buffer. `DispatchPhase2()` later re-tests
        // that reject buffer against the CURRENT frame's HZB and fills the
        // phase-2 survivor/indirect buffers (the disocclusion recovery that
        // removes one-frame popping).
        struct TwoPhaseCullResult
        {
            Ref<InstanceBuffer> Phase1Output;   // bind at SSBO_INSTANCE_DATA (15) for the phase-1 draw
            Ref<StorageBuffer> Phase1Indirect;  // phase-1 glDrawElementsIndirect args
            Ref<InstanceBuffer> Phase2Output;   // bind at 15 for the phase-2 draw
            Ref<StorageBuffer> Phase2Indirect;  // phase-2 glDrawElementsIndirect args
            Ref<StorageBuffer> RejectedBuffer;  // compacted occluded-in-phase-1 InstanceData[]
            Ref<StorageBuffer> RejectedCounter; // single-uint reject count (phase-2 dispatch bound)
            u32 InputCount = 0;                 // pre-cull count (= phase-2 worst-case dispatch size)
            u32 IndexCount = 0;
            u32 BaseIndex = 0;
            glm::vec4 LocalBoundingSphere{ 0.0f };
            f32 RadiusExpansion = 1.0f;
        };

        GPUFrustumCuller();
        ~GPUFrustumCuller();

        // Lazy-init the compute shader on first call so the engine startup
        // sequence (which initialises shaders after Renderer3D::Init) doesn't
        // depend on this object's construction order.
        void EnsureInitialised();
        // True when the frustum-cull kernel loaded. A build that ships
        // without the compute shaders (or one whose compile failed) is not,
        // and its instanced draws take the CPU cull instead of binding a
        // kernel that cannot run.
        [[nodiscard]] bool IsUsable();
        // True when the Hi-Z occlusion kernel loaded too. Without it there is
        // no phase 2 to recover phase 1's rejects, so a draw must not take the
        // two-phase route: its phase-2 indirect command would never be written.
        [[nodiscard]] bool HasOcclusionKernel();

        // Reset the pool cursor so the next `Cull()` gets slot 0. Buffers
        // remain allocated (lifetime = engine, not = frame). Also clears the
        // per-frame occlusion inputs — a frame that never calls SetOcclusion()
        // falls back to frustum-only culling automatically.
        void BeginFrame();

        // Supply this frame's Hi-Z occlusion inputs. Call once after
        // BeginFrame() and before any Cull(); subsequent Cull() calls switch to
        // the frustum + occlusion compute when `inputs.IsUsable()`. Cheap — just
        // stashes the struct.
        void SetOcclusion(const HZBOcclusionInputs& inputs)
        {
            m_Occlusion = inputs;
        }

        // Artificially shrink the output capacity the cull shaders bound-check
        // against (issue #721). 0 = off, which is the only value production ever
        // uses.
        //
        // This exists to satisfy acceptance criterion #2 HONESTLY. The criterion
        // is that an *intentionally overflowed* buffer surfaces as a flag, and a
        // "pretend the flag fired" debug switch would satisfy the letter of it
        // while proving nothing: it would test the plumbing between a bool and
        // the overlay, not the thing that actually goes wrong. With this knob the
        // buffer genuinely truncates — the draw really renders fewer instances,
        // the dropped counter really counts them, and the flag reports a
        // condition that really happened.
        void SetDebugOutputCapacity(u32 entries)
        {
            m_DebugOutputCapacity = entries;
        }
        [[nodiscard]] bool IsOcclusionActive() const
        {
            return m_Occlusion.IsUsable() && m_OcclusionCullShader;
        }

        // Dispatch one cull pass and return the result. The caller is
        // expected to attach `OutputBuffer` + `IndirectBuffer` to the
        // `DrawMeshInstancedCommand` it submits so the dispatcher can wire
        // them into the indirect draw.
        //
        // `localBoundingSphere` is the mesh's local-space sphere
        // (`mesh->GetBoundingSphere()`). `radiusExpansion` should match the
        // CPU cull path — 1.3 × 1.05 = 1.365 for static draws — so the two
        // paths produce identical survivor sets (verified by
        // GPUFrustumCullParityTest).
        //
        // `depthTested` false (a material without a depth test) culls against the
        // frustum alone, whatever SetOcclusion() supplied.
        CullResult Cull(std::span<const InstanceData> instances,
                        u32 indexCount, u32 baseIndex,
                        const glm::vec4& localBoundingSphere,
                        f32 radiusExpansion);
        CullResult Cull(std::span<const InstanceData> instances,
                        u32 indexCount, u32 baseIndex,
                        const glm::vec4& localBoundingSphere,
                        f32 radiusExpansion,
                        GpuDrivenRootDataLayout rootDataLayout,
                        bool depthTested = true);

        // Two-phase phase 1 (#431). Dispatched at submission against the
        // per-frame occlusion inputs (SetOcclusion → previous frame's HZB):
        // frustum-tests every instance, draws survivors via Phase1*, and appends
        // frustum-visible-but-occluded instances to the reject buffer for phase
        // 2. Requires IsOcclusionActive(); falls back to a plain frustum/single
        // cull semantics when no HZB is available (no rejects, all survive).
        TwoPhaseCullResult CullTwoPhasePhase1(std::span<const InstanceData> instances,
                                              u32 indexCount, u32 baseIndex,
                                              const glm::vec4& localBoundingSphere,
                                              f32 radiusExpansion);

        // Two-phase phase 2 (#431). Re-tests `result`'s reject buffer
        // against `currentHZB` (this frame's depth pyramid, no reprojection) and
        // fills Phase2Output / Phase2Indirect with the instances that turned out
        // visible. Call at execute time, after the current-frame HZB is built.
        void DispatchPhase2(const TwoPhaseCullResult& result, const HZBOcclusionInputs& currentHZB);

        // Number of pool slots currently in use this frame. Useful for the
        // RendererProfiler "Instanced Draws" tab and parity tests.
        [[nodiscard]] u32 GetFrameUsedSlotCount() const
        {
            return m_NextSlot;
        }
        [[nodiscard]] u32 GetPoolCapacity() const
        {
            return static_cast<u32>(m_Pool.Num());
        }

      private:
        struct PoolSlot
        {
            Ref<StorageBuffer> InputBuffer;    // binding 16 — CPU writes InstanceData[]
            Ref<InstanceBuffer> OutputBuffer;  // binding 15 — compute writes survivors
            Ref<StorageBuffer> IndirectBuffer; // binding 17 — DrawElementsIndirectCommand
            Ref<StorageBuffer> RootSeedBuffer; // binding 18 — output-buffer address, GPU-read (frustum path only)
            Ref<StorageBuffer> RootDataBuffer; // binding 19 — GPU-written ABI root struct (frustum path only)
            u32 Capacity = 0;                  // in instances

            // Two-phase additions (#431), allocated lazily by
            // EnsureTwoPhaseBuffers() only when the slot drives a two-phase cull
            // so the frustum-only / single-phase paths pay no extra VRAM.
            Ref<StorageBuffer> RejectedBuffer;  // binding 18 (write) / 16 (phase-2 read)
            Ref<StorageBuffer> RejectedCounter; // binding 19 — single uint
            Ref<InstanceBuffer> Phase2Output;   // binding 15 (phase-2) — phase-2 survivors
            Ref<StorageBuffer> Phase2Indirect;  // binding 17 (phase-2)
            u32 TwoPhaseCapacity = 0;           // in instances
        };
        friend struct TIsTriviallyRelocatable<PoolSlot>;

        PoolSlot& AcquireSlot(u32 requiredCapacity);
        void EnsureSlotCapacity(PoolSlot& slot, u32 requiredCapacity) const;
        void EnsureTwoPhaseBuffers(PoolSlot& slot, u32 requiredCapacity) const;

        // What the shader bound-checks its append against (issue #721).
        //
        // `inputCount` rather than the slot's allocated Capacity, and that is the
        // conservative choice on purpose: survivors can never exceed the input,
        // every buffer the shader appends to is grown to at least `inputCount`
        // before the dispatch, and quoting the ALLOCATION would let a slot that
        // grew for an earlier, larger batch hand the shader a bound larger than
        // the one this batch's rejects were sized against.
        [[nodiscard("this computes the bound; it does not apply it to anything")]] u32
        ResolveOutputCapacity(u32 inputCount) const;

        Ref<ComputeShader> m_CullShader;
        // Frustum + Hi-Z occlusion variant (#431). Null until EnsureInitialised
        // loads it; a load failure leaves it null and Cull() degrades to the
        // frustum-only path even when occlusion inputs are supplied.
        Ref<ComputeShader> m_OcclusionCullShader;
        HZBOcclusionInputs m_Occlusion;
        // 0 = use the real capacity. See SetDebugOutputCapacity().
        u32 m_DebugOutputCapacity = 0;

        // InstanceFrustumCull/InstanceOcclusionCull.comp's former bare uniforms
        // (issue #691), at UBO_INSTANCE_CULL — one block shared verbatim
        // by both .comp files. GLSL-for-Vulkan forbids a non-opaque uniform
        // outside a block, and ComputeShader::Set* is a deliberate no-op on that
        // route, so the whole cull read zeros there. C++ twin:
        // UBOStructures::InstanceCullUBO. Every filler starts from a fresh
        // value-initialised struct: the frustum-only path used to simply skip
        // the occlusion Set* calls, and a zeroed u_OcclusionEnabled is exactly
        // that behaviour.
        Ref<UniformBuffer> m_CullParamsUBO;

        // Lazily create m_CullParamsUBO, upload and re-bind it. Called once per
        // dispatch: on the Vulkan route every SetData mints a fresh arena
        // address, so the Bind() must follow the upload (ADR 0011 §4).
        void UploadCullParams(const UBOStructures::InstanceCullUBO& params);
        TArray64<PoolSlot> m_Pool;
        u32 m_NextSlot = 0;
        bool m_Initialised = false;
    };
    // Six Ref<> handles to separately allocated GPU resources plus scalars and a
    // glm::vec4; nothing points back into the result, so growth may relocate it.
    template<>
    struct TIsTriviallyRelocatable<GPUFrustumCuller::TwoPhaseCullResult>
    {
        using Record = GPUFrustumCuller::TwoPhaseCullResult;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Phase1Output)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Phase1Indirect)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Phase2Output)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Phase2Indirect)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RejectedBuffer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RejectedCounter)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::InputCount)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::IndexCount)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::BaseIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::LocalBoundingSphere)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RadiusExpansion)>;
    };
    // Owns only audited pointer-based containers/Refs and scalar state; no address-relative members.
    template<>
    struct TIsTriviallyRelocatable<GPUFrustumCuller::PoolSlot>
    {
        using Record = GPUFrustumCuller::PoolSlot;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::InputBuffer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::OutputBuffer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::IndirectBuffer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RootSeedBuffer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RootDataBuffer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Capacity)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RejectedBuffer)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RejectedCounter)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Phase2Output)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Phase2Indirect)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::TwoPhaseCapacity)>;
    };
} // namespace OloEngine
