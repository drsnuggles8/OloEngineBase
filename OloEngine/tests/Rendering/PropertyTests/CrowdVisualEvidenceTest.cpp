// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include "RendererAttachedTest.h"
#include "ProjectIsolation.h"
#include "TestTempDir.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshRegistry.h"
#include "VisualEvidenceGuards.h"
#include "TestRenderBackend.h"
#include "OloEngine/Renderer/AnimatedModel.h"
#include "OloEngine/Animation/MorphTargets/MorphTargetComponents.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/HeapBindingSeam.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/Crowd/CrowdLod.h"
#include "OloEngine/Renderer/Crowd/CrowdRenderer.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshOptimization.h"
#include "OloEngine/Renderer/Passes/SceneRenderPass.h"
#include "OloEngine/Renderer/Passes/GpuPathTracerPass.h"
#include "OloEngine/Renderer/Passes/RayTracedShadowPass.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RayTracing/RayTracingProbe.h"
#include "OloEngine/Renderer/RayTracing/RayTracingTypes.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "TestPaths.h"
#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanFrameArena.h"
#endif

#include <filesystem>
#include <iostream>
#include <optional>
#include <stb_image/stb_image_write.h>

namespace OloEngine::Tests
{
    namespace
    {
        struct Frame
        {
            u32 Width = 0, Height = 0;
            std::vector<u8> Pixels;
        };

        [[nodiscard]] std::string PathName(RenderingPath path)
        {
            switch (path)
            {
                case RenderingPath::Forward:
                    return "Forward";
                case RenderingPath::ForwardPlus:
                    return "ForwardPlus";
                case RenderingPath::Deferred:
                    return "Deferred";
                default:
                    return "Other";
            }
        }

        u32 ChangedPixels(const Frame& a, const Frame& b)
        {
            if (a.Width != b.Width || a.Height != b.Height || a.Pixels.size() != b.Pixels.size())
            {
                ADD_FAILURE() << "capture dimensions differ";
                return 0;
            }
            u32 changed = 0;
            for (sizet i = 0; i < a.Pixels.size(); i += 4)
                if (std::max({ std::abs(a.Pixels[i] - b.Pixels[i]), std::abs(a.Pixels[i + 1] - b.Pixels[i + 1]),
                               std::abs(a.Pixels[i + 2] - b.Pixels[i + 2]) }) > 12)
                    ++changed;
            return changed;
        }

        // The largest difference of any colour channel. For "the same picture":
        // ChangedPixels ignores steps of up to 12, so a whole frame can be ten
        // levels brighter and still count no changed pixel.
        u32 LargestDifference(const Frame& a, const Frame& b)
        {
            if (a.Pixels.empty() || a.Width != b.Width || a.Height != b.Height || a.Pixels.size() != b.Pixels.size())
            {
                ADD_FAILURE() << "captures are empty or their dimensions differ";
                return 256u;
            }
            i32 largest = 0;
            for (sizet i = 0; i < a.Pixels.size(); ++i)
                if (i % 4u != 3u)
                    largest = std::max(largest, std::abs(static_cast<i32>(a.Pixels[i]) - static_cast<i32>(b.Pixels[i])));
            return static_cast<u32>(largest);
        }

        // The mean row of the pixels ChangedPixels counts, bottom-up like the
        // frames themselves; -1 when none changed.
        f64 ChangedPixelsMeanRow(const Frame& a, const Frame& b)
        {
            if (a.Width == 0u || a.Width != b.Width || a.Height != b.Height || a.Pixels.size() != b.Pixels.size())
                return -1.0;
            f64 rows = 0.0;
            u64 changed = 0;
            for (sizet i = 0; i < a.Pixels.size(); i += 4)
            {
                if (std::max({ std::abs(a.Pixels[i] - b.Pixels[i]), std::abs(a.Pixels[i + 1] - b.Pixels[i + 1]),
                               std::abs(a.Pixels[i + 2] - b.Pixels[i + 2]) }) > 12)
                {
                    rows += static_cast<f64>(i / 4u / a.Width);
                    ++changed;
                }
            }
            return changed > 0u ? rows / static_cast<f64>(changed) : -1.0;
        }

        // Draws with another crowd path for a scope. Goes with the paths it
        // compares (CrowdDrawPath).
        class ScopedCrowdPath
        {
          public:
            explicit ScopedCrowdPath(CrowdDrawPath path)
                : m_Previous(CrowdRenderer::GetDrawPath())
            {
                CrowdRenderer::SetDrawPath(path);
            }
            ~ScopedCrowdPath()
            {
                CrowdRenderer::SetDrawPath(m_Previous);
            }
            ScopedCrowdPath(const ScopedCrowdPath&) = delete;
            ScopedCrowdPath& operator=(const ScopedCrowdPath&) = delete;

          private:
            CrowdDrawPath m_Previous;
        };

        void WriteCrowdFrame(const Frame& frame, const std::string& feature, const std::string& cell)
        {
            const std::filesystem::path dir = "assets/tests/visual";
            std::filesystem::create_directories(dir);
            auto prefix = TestRenderBackend::EvidenceName(feature);
            if (prefix.ends_with("_GL_"))
                prefix.replace(prefix.size() - 3, 2, "OpenGL");
            const auto file = dir / (prefix + cell + ".png");
            const int stride = static_cast<int>(frame.Width * 4u);
            ASSERT_GT(frame.Height, 0u);
            ASSERT_EQ(frame.Pixels.size(), static_cast<sizet>(stride) * frame.Height);
            // ReadbackComposite normalizes both RHIs to bottom-up GL order.
            const u8* topRow = frame.Pixels.data() + static_cast<sizet>(frame.Height - 1u) * stride;
            ASSERT_NE(stbi_write_png(file.string().c_str(), frame.Width, frame.Height, 4, topRow, -stride), 0);
        }
    } // namespace

    // Exercise Quick Load in the same scene, including the actual runtime tick,
    // crowd cull and draw, GPU Scene extraction and backend upload.
    class CrowdUploadEvidence : public RendererAttachedTest
    {
      protected:
        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        u64 Marker = 101;
        static constexpr u64 Owner = 202;
        static constexpr u32 Members = 20'000;

        void BuildScene() override
        {
            auto camera = GetScene().CreateEntity("Camera");
            auto& lens = camera.AddComponent<CameraComponent>();
            lens.Primary = true;
            lens.Camera.SetPerspective(glm::radians(55.0f), 0.1f, 150.0f);
            camera.GetComponent<TransformComponent>().Translation = { 0, 2, 9 };
            auto sun = GetScene().CreateEntity("Sun");
            auto& light = sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(-0.8f, -1.0f, -0.35f));
            light.m_Intensity = 3.0f;
            light.m_CastShadows = false;
            EnableRendering(384, 216);
        }

        void AddCrowd()
        {
            auto owner = GetScene().CreateEntityWithUUID(UUID(Owner), "Moving crowd");
            const auto path = (std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject/Assets/Models/Skier/LodenLOD2.gltf").string();
            const auto model = Ref<AnimatedModel>::Create(path);
            ASSERT_TRUE(model->HasSkeleton());
            ASSERT_FALSE(model->GetAnimations().empty());
            ModelImporter::PopulateAnimatedEntity(owner, model, path);
            owner.AddComponent<CrowdAnimationComponent>();
            auto& batch = owner.AddComponent<InstancedMeshComponent>();
            batch.CastShadows = false;
            for (u32 i = 0; i < Members; ++i)
            {
                InstanceData member;
                member.StableID = i + 1;
                member.Transform = glm::translate(glm::mat4(1), glm::vec3(
                                                                    (static_cast<f32>(i % 200) - 100.0f) * 3.0f, 0, -static_cast<f32>(i / 200) * 6.0f));
                batch.Instances.Add(member);
            }
        }

        GPUSceneKindStats Tick(f32 x)
        {
            auto marker = GetScene().GetEntityByUUID(UUID(Marker));
            marker.GetComponent<TransformComponent>().Translation.x = x;
            RunFrames(1);
            const auto& update = Renderer3D::GetGPUScene().GetLastFrameUpdate();
            const auto& stats = update.m_Stats.m_Instances;
            std::cout << "[ CROWD ] marker=" << Marker << " owner=" << (GetScene().TryGetEntityWithUUID(UUID(Owner)) ? Owner : 0)
                      << " live=" << stats.m_Live << " slots=" << stats.m_SlotCount << " retired=" << stats.m_RetiredSlots
                      << " bound=" << Renderer3D::GetGPUScene().GetInstanceSlotCount() << " capacity=" << stats.m_BufferCapacity
                      << " ranges=" << update.m_InstanceDirtyRanges.Num() << " bytes=" << stats.m_UploadBytes << '\n';
            return stats;
        }
    };

    TEST_F(CrowdUploadEvidence, QuickLoadRetiresTheMovingCrowd)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        // The table is crowd-sized only while something traces rays (#2167).
        const Renderer3D::ScopedRayTracingRequest traced;
        auto& scene = GetScene();
        const auto empty = SaveGameSerializer::CaptureSceneState(scene);
        ASSERT_FALSE(empty.empty());
        // Republish the same procedural mesh in both worlds. Move it every
        // frame so "no dirty ranges" cannot hide a retained crowd-sized table.
        Ref<MeshSource> mesh;
        RunInFrame([&]
                   { mesh = MeshPrimitives::CreateCube()->GetMeshSource(); });
        const auto addMarker = [&]
        {
            auto marker = scene.CreateEntityWithUUID(UUID(Marker), "Moving marker");
            marker.AddComponent<MeshComponent>(mesh);
        };
        addMarker();
        Tick(0.0f);
        const auto fresh = Tick(0.25f);
        ASSERT_EQ(fresh.m_Live, 1u);
        ASSERT_GT(fresh.m_UploadBytes, 0u);
        Frame off, on;
        ASSERT_TRUE(ReadbackComposite(off.Pixels, off.Width, off.Height));
#if OLO_WITH_VULKAN
        const u64 before = VulkanFrameArena::Get().GetOverflowCount();
#endif
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           { AddCrowd(); }));
        for (u32 frame = 0; frame < 2; ++frame)
        {
            auto owner = scene.GetEntityByUUID(UUID(Owner));
            auto& batch = owner.GetComponent<InstancedMeshComponent>();
            for (auto& member : batch.Instances)
                member.Transform[3].x += 0.25f;
            batch.InvalidateMergedCache();
            const auto moving = Tick(0.25f);
            EXPECT_GT(moving.m_Live, Members);
            EXPECT_GT(moving.m_UploadBytes, 16u * 1024u * 1024u);
            const auto counts = scene.ReadCrowdVisibilityCounts();
            EXPECT_EQ(counts.Members, Members);
            EXPECT_GT(counts.Visible[0] + counts.Visible[1] + counts.Visible[2], 0u);
        }
        ASSERT_TRUE(ReadbackComposite(on.Pixels, on.Width, on.Height));
        const u32 changed = ChangedPixels(on, off);
        std::cout << "[ CROWD ] moving members=" << Members << " changedPixels=" << changed << '\n';
        EXPECT_GT(changed, 100u);
        WriteCrowdFrame(on, "Crowd20k", "Runtime");
        WriteCrowdFrame(off, "Crowd20kOff", "Runtime");
#if OLO_WITH_VULKAN
        EXPECT_EQ(VulkanFrameArena::Get().GetOverflowCount(), before);
#endif
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           { ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(scene, empty)); }));
        ASSERT_FALSE(scene.TryGetEntityWithUUID(UUID(Owner)));
        // Independently created saves give the same visible object a new
        // owner. It must not be appended beyond the retiring crowd forever.
        Marker = 303;
        addMarker();
        Tick(0.0f);
        for (u32 frame = 1; frame <= GPUSceneAllocationPolicy::RetirementFrameCount + 1u; ++frame)
        {
            const auto restored = Tick(0.25f * frame);
            EXPECT_EQ(restored.m_Live, fresh.m_Live);
            EXPECT_EQ(restored.m_UploadBytes, fresh.m_UploadBytes);
            if (TestRenderBackend::IsVulkanProcess())
                EXPECT_EQ(restored.m_BufferCapacity, fresh.m_BufferCapacity);
        }
    }

    class CrowdVisualEvidence : public RendererAttachedTest
    {
      protected:
        bool RunsInVulkanProcess() const override
        {
            return true;
        }
        Entity Owner;
        TArray<InstanceData> Placements;
        Frame LastOn;

        void BuildScene() override
        {
            EnableRendering(640, 360);
            auto& scene = GetScene();
            scene.SetGridVisible(false);
            scene.SetWorldAxisHelperVisible(false);
            scene.SetLightGizmosVisible(false);
            scene.SetCameraFrustumsVisible(false);
            Entity ground = scene.CreateEntity("Shadow receiver");
            ground.GetComponent<TransformComponent>().Translation.y = -0.5f;
            ground.GetComponent<TransformComponent>().Scale = { 1500.0f, 1.0f, 1500.0f };
            RunInFrame([&]
                       { ground.AddComponent<MeshComponent>(MeshPrimitives::CreateCube()->GetMeshSource()); });
            Entity sun = scene.CreateEntity("Sun");
            auto& light = sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(-0.8f, -1.0f, -0.35f));
            light.m_Intensity = 3.0f;
            light.m_CastShadows = true;
            Owner = scene.CreateEntity("Crowd");
            ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                               {
                const auto model = Ref<AnimatedModel>::Create("assets/models/Fox/Fox.gltf");
                ASSERT_TRUE(model->HasSkeleton());
                ASSERT_GE(model->GetAnimations().size(), 2u);
                ModelImporter::PopulateAnimatedEntity(Owner, model, "assets/models/Fox/Fox.gltf"); }));
            auto& animation = Owner.GetComponent<AnimationStateComponent>();
            animation.m_CurrentClipIndex = 1;
            animation.m_CurrentClip = animation.m_AvailableClips[1];
            animation.m_IsPlaying = true;
            auto& settings = Owner.AddComponent<CrowdAnimationComponent>();
            settings.m_NearPixels = 90.0f;
            settings.m_FarPixels = 32.0f;
            Owner.AddComponent<InstancedMeshComponent>();
            for (u32 row = 0; row < 3; ++row)
                for (u32 col = 0; col < 6; ++col)
                {
                    InstanceData member;
                    const auto x = (static_cast<f32>(col) - 2.5f) * (2.8f + row * 2.0f);
                    member.Transform = glm::translate(glm::mat4(1), glm::vec3(x, 0, -static_cast<f32>(row * row) * 11.0f));
                    member.Transform = glm::rotate(member.Transform, 0.75f + col * 0.18f, glm::vec3(0, 1, 0));
                    member.Transform = glm::scale(member.Transform, glm::vec3(0.02f));
                    member.StableID = Placements.Num() + 1;
                    member.Custom = static_cast<f32>(member.StableID) / 18.0f;
                    Placements.Add(member);
                }
        }

        void Capture(const EditorCamera& camera, Frame& out)
        {
            RunEditorFrames(camera, 5);
            ASSERT_TRUE(ReadbackComposite(out.Pixels, out.Width, out.Height));
        }

        // The largest horizontal motion the last frame wrote for the member with
        // entity ID `pick`, and how many pixels it covers.
        void ReadPickedMotion(RenderingPath path, i32 pick, u32& pixels, f32& peak)
        {
            RHI::ResourceHandle ids, motion;
            if (path == RenderingPath::Deferred)
            {
                auto* pass = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
                ASSERT_TRUE(pass && pass->GetGBuffer());
                ids = pass->GetGBuffer()->GetColorAttachmentHandle(GBuffer::EntityID);
                motion = pass->GetGBuffer()->GetColorAttachmentHandle(GBuffer::Velocity);
            }
            else
            {
                const auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
                ASSERT_TRUE(fb);
                ids = fb->GetColorAttachmentHandle(1);
                motion = fb->GetColorAttachmentHandle(3);
            }
            ASSERT_TRUE(ids.IsValid() && motion.IsValid());
            std::vector<i32> picks(640u * 360u);
            std::vector<f32> velocity;
            ReadbackR32Int(ids, 640, 360, picks);
            ReadbackRgbaFloat(motion, 640, 360, velocity);
            ASSERT_EQ(velocity.size(), picks.size() * 4u);
            pixels = 0;
            peak = 0.0f;
            for (sizet i = 0; i < picks.size(); ++i)
            {
                if (picks[i] != pick)
                    continue;
                ++pixels;
                ASSERT_TRUE(std::isfinite(velocity[4u * i]));
                peak = std::max(peak, std::abs(velocity[4u * i]));
            }
        }

        // The eighteen guests, held still. Returns the ray records they need:
        // one per guest and body part.
        u32 PlaceFrozenCrowd()
        {
            Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
            auto& instances = Owner.GetComponent<InstancedMeshComponent>();
            instances.Instances = Placements;
            instances.InvalidateMergedCache();
            return static_cast<u32>(Placements.Num() * Owner.GetComponent<MeshComponent>().m_MeshSource->GetSubmeshes().Num());
        }

        // The last frame wrote every body part of every guest for the rays, and
        // its TLAS holds exactly the records a ray can hit. A total alone would
        // let the ground stand in for a missing guest.
        void ExpectWholeCrowdIsTraced(const std::string& cell)
        {
            const u32 parts = ExpectEveryGuestHasRayRecords(cell);
            EXPECT_EQ(Renderer3D::GetGPUSceneStats().m_CrowdRayRecords, static_cast<u32>(Placements.Num()) * parts) << cell;
        }

        // The same whether the guests were batched or drawn one by one. Returns
        // the body parts.
        u32 ExpectEveryGuestHasRayRecords(const std::string& cell)
        {
            const auto& gpuScene = Renderer3D::GetGPUScene();
            const auto parts = static_cast<u32>(Owner.GetComponent<MeshComponent>().m_MeshSource->GetSubmeshes().Num());
            std::vector<u32> found(static_cast<sizet>(Placements.Num()), 0u);
            u32 traceable = 0;
            for (u32 slot = 0; slot < gpuScene.GetInstanceSlotCount(); ++slot)
            {
                const auto* record = gpuScene.GetLiveInstanceRecordBySlot(slot);
                if (!record || (record->Flags & GPUSceneInstanceFlagTransformOnly) != 0u)
                    continue;
                ++traceable;
                const glm::vec3 origin = glm::vec3(DecodeGPUSceneTransform(record->CurrentTransform)[3]) + gpuScene.GetRenderOrigin();
                for (i32 guest = 0; guest < Placements.Num(); ++guest)
                    if (glm::distance(origin, glm::vec3(Placements[guest].Transform[3])) < 0.01f)
                        ++found[static_cast<sizet>(guest)];
            }
            for (sizet guest = 0; guest < found.size(); ++guest)
                EXPECT_EQ(found[guest], parts) << cell << ": guest " << guest;
            if (Renderer3D::GetRayTracingScene().IsAvailable())
                EXPECT_EQ(Renderer3D::GetRayTracingScene().GetStats().Resident.TlasInstances, traceable) << cell;
            return parts;
        }

        [[nodiscard]] static EditorCamera CrowdCamera(const glm::vec3& offset = glm::vec3(0.0f))
        {
            EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
            camera.SetViewportSize(640.0f, 360.0f);
            camera.SetPose(offset + glm::vec3(0, 4, 12), 0, std::atan2(4.0f, 20.0f));
            return camera;
        }

        void CheckCell(RenderingPath path, const std::string& cell, u32 width = 640, u32 height = 360, f32 eyeHeight = 4.0f)
        {
            auto& renderer = Renderer3D::GetRendererSettings();
            renderer.Path = path;
            Renderer3D::ApplyRendererSettings();
            ResizeRenderTarget(width, height);
            EditorCamera camera(45.0f, static_cast<f32>(width) / height, 0.05f, 1400.0f);
            camera.SetViewportSize(static_cast<f32>(width), static_cast<f32>(height));
            camera.SetPose({ 0, eyeHeight, 12 }, 0, std::atan2(eyeHeight, 20.0f));
            auto& instances = Owner.GetComponent<InstancedMeshComponent>();
            instances.Instances.Reset();
            Frame off, on;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, off));
            instances.Instances = Placements;
            instances.InvalidateMergedCache();
            ASSERT_NO_FATAL_FAILURE(Capture(camera, on));
            ASSERT_EQ(off.Pixels.size(), on.Pixels.size());
            ASSERT_EQ(on.Width, width);
            ASSERT_EQ(on.Height, height);
            ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(off, "CrowdOff", cell));
            ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(on, "Crowd", cell));
            const auto pixels = ChangedPixels(on, off);
            const auto& frame = RendererProfiler::GetInstance().GetLastCompletedFrameData();
            const auto counts = GetScene().ReadCrowdVisibilityCounts();
            std::cout << "[ CROWD ] " << cell << " changedPixels=" << pixels << " of " << width * height
                      << " tierPackets=" << frame.m_AnimatedSubmeshPackets << " visibleNearMidFar="
                      << counts.Visible[0] << "," << counts.Visible[1] << "," << counts.Visible[2] << '\n';
            EXPECT_EQ(frame.m_AnimatedSubmeshPackets, 3u);
            EXPECT_EQ(counts.Members, static_cast<u32>(Placements.Num()));
            EXPECT_GT(counts.Visible[0] + counts.Visible[1] + counts.Visible[2], 0u);
            EXPECT_GT(pixels, 8u);
            if (path == RenderingPath::Deferred)
            {
                const auto* pass = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
                ASSERT_TRUE(pass && pass->GetGBuffer());
                const auto& buffer = pass->GetGBuffer();
                std::cout << "[ CROWD ] " << cell << " internal=" << buffer->GetWidth() << 'x' << buffer->GetHeight()
                          << " gbufferSamples=" << buffer->GetSampleCount()
                          << " taa=" << Renderer3D::IsEngineTAAWanted()
                          << " fsr2=" << Renderer3D::IsTemporalUpscaleActive() << '\n';
            }
            LastOn = std::move(on);
        }

        // #2085: the guests cast from the crowd's GPU cull in every shadow
        // technique of the sun, and from nowhere else. Each arm is captured
        // against a frame without guest shadows; the PNGs are
        // Crowd_<Backend>_<Path>_<CSM|VSM>_GuestShadows.png and its
        // ..._NoGuestShadows control. The crowd is frozen: CheckCell renders
        // ten frames between the arms, and moving bodies alone change
        // thousands of pixels, enough to pass a caster that draws nothing.
        void CheckGuestShadows(RenderingPath path, const std::string& name)
        {
            Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
            auto& instances = Owner.GetComponent<InstancedMeshComponent>();
            auto& shadowMap = Renderer3D::GetShadowMap();
            const auto original = shadowMap.GetSettings();
            for (const bool vsm : { false, true })
            {
                auto settings = original;
                settings.VSM.Enabled = vsm;
                shadowMap.SetSettings(settings);
                const std::string cell = name + (vsm ? "_VSM" : "_CSM");
                instances.CastShadows = false;
                ASSERT_NO_FATAL_FAILURE(CheckCell(path, cell + "_NoGuestShadows"));
                EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 0u) << cell;
                const Frame unshadowed = LastOn;
                instances.CastShadows = true;
                ASSERT_NO_FATAL_FAILURE(CheckCell(path, cell + "_GuestShadows"));
                // One clip group, so one batch: the eighteen guests are one caster.
                EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 1u) << cell;
                EXPECT_EQ(shadowMap.IsVirtualShadowMapActive(), vsm) << cell;
                const u32 pixels = ChangedPixels(LastOn, unshadowed);
                std::cout << "[ CROWD ] " << cell << " guestShadowPixels=" << pixels << '\n';
                EXPECT_GT(pixels, kMinGuestShadowPixels) << cell;
            }
            shadowMap.SetSettings(original);
        }
        // The same through a shadowed spot light, the sun off: the local-light
        // atlas, then the Virtual Shadow Map's local layers. Under a lit sun
        // the spot's shadows change the ground by less than ChangedPixels'
        // threshold, so the spot is the only direct light.
        void CheckLocalGuestShadows(RenderingPath path, const std::string& name)
        {
            Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
            auto& scene = GetScene();
            for (auto entity : scene.GetAllEntitiesWith<DirectionalLightComponent>())
            {
                auto& sun = Entity(entity, &scene).GetComponent<DirectionalLightComponent>();
                sun.m_CastShadows = false;
                sun.m_Intensity = 0.0f;
            }
            Entity lamp = scene.CreateEntity("Crowd lamp");
            lamp.GetComponent<TransformComponent>().Translation = { 0.0f, 6.0f, 6.0f };
            auto& spot = lamp.AddComponent<SpotLightComponent>();
            spot.m_Direction = glm::normalize(glm::vec3(0.0f, -1.0f, -0.9f));
            spot.m_Intensity = 40.0f;
            spot.m_Range = 40.0f;
            spot.m_InnerCutoff = 35.0f;
            spot.m_OuterCutoff = 45.0f;
            spot.m_CastShadows = true;
            auto& instances = Owner.GetComponent<InstancedMeshComponent>();
            auto& shadowMap = Renderer3D::GetShadowMap();
            const auto original = shadowMap.GetSettings();
            for (const bool vsm : { false, true })
            {
                auto settings = original;
                settings.VSM.Enabled = vsm;
                settings.VSM.LocalLights = true;
                shadowMap.SetSettings(settings);
                const std::string cell = name + (vsm ? "_VSMLocal" : "_Atlas");
                instances.CastShadows = false;
                ASSERT_NO_FATAL_FAILURE(CheckCell(path, cell + "_NoGuestShadows"));
                const Frame unshadowed = LastOn;
                instances.CastShadows = true;
                ASSERT_NO_FATAL_FAILURE(CheckCell(path, cell + "_GuestShadows"));
                EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 1u) << cell;
                EXPECT_EQ(shadowMap.IsVirtualShadowMapActive(), vsm) << cell;
                if (!vsm)
                    EXPECT_GT(shadowMap.GetAtlasEntryCount(), 0u) << cell;
                const u32 pixels = ChangedPixels(LastOn, unshadowed);
                std::cout << "[ CROWD ] " << cell << " guestShadowPixels=" << pixels << '\n';
                EXPECT_GT(pixels, kMinGuestShadowPixels) << cell;
            }
            shadowMap.SetSettings(original);
        }
        // Measured at 640 x 360 with the eighteen foxes frozen (#2085): the
        // sun's arms change about 4,200-4,650 pixels, the spot light's about
        // 3,050, and a caster that draws nothing changes 0.
        static constexpr u32 kMinGuestShadowPixels = 200u;
    };

    TEST_F(CrowdVisualEvidence, Forward)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckCell(RenderingPath::Forward, "Forward");
    }
    TEST_F(CrowdVisualEvidence, ForwardPlus)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckCell(RenderingPath::ForwardPlus, "ForwardPlus");
    }
    TEST_F(CrowdVisualEvidence, Deferred)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckCell(RenderingPath::Deferred, "Deferred");
    }

    TEST_F(CrowdVisualEvidence, GuestShadowsForward)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckGuestShadows(RenderingPath::Forward, "Forward");
    }
    TEST_F(CrowdVisualEvidence, GuestShadowsForwardPlus)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckGuestShadows(RenderingPath::ForwardPlus, "ForwardPlus");
    }
    TEST_F(CrowdVisualEvidence, GuestShadowsDeferred)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckGuestShadows(RenderingPath::Deferred, "Deferred");
    }

    TEST_F(CrowdVisualEvidence, GuestShadowsLocalLightForward)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckLocalGuestShadows(RenderingPath::Forward, "Forward");
    }
    TEST_F(CrowdVisualEvidence, GuestShadowsLocalLightForwardPlus)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckLocalGuestShadows(RenderingPath::ForwardPlus, "ForwardPlus");
    }
    TEST_F(CrowdVisualEvidence, GuestShadowsLocalLightDeferred)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckLocalGuestShadows(RenderingPath::Deferred, "Deferred");
    }

    // A shadow-cull kernel whose source was missing is created again once the
    // source is back, and the crowd's existing caster draws with whichever
    // kernel is the shared one: the guests cast nothing while it is invalid,
    // and cast again after a retry (#2085, review of PR #2104). Before, a
    // renderer asked once, and its caster kept the kernel it was made with.
    TEST_F(CrowdVisualEvidence, AShadowCullKernelThatFailedIsRetriedAndReachesTheCaster)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
        auto& instances = Owner.GetComponent<InstancedMeshComponent>();
        auto& shadowMap = Renderer3D::GetShadowMap();
        const auto original = shadowMap.GetSettings();
        auto settings = original;
        settings.VSM.Enabled = false;
        shadowMap.SetSettings(settings);
        struct Restore
        {
            ShadowMap& Map;
            ShadowSettings Settings;
            ~Restore()
            {
                CrowdRenderer::SetShadowCullSourceForTesting({});
                (void)CrowdRenderer::PreloadShaders();
                Map.SetSettings(Settings);
            }
        } restore{ shadowMap, original };

        instances.CastShadows = false;
        ASSERT_NO_FATAL_FAILURE(CheckCell(RenderingPath::Forward, "KernelRetry_NoGuestShadows"));
        const Frame unshadowed = LastOn;
        // From here the guests stay placed, so their batch and its caster live
        // through every arm (CheckCell's empty arm would drop the batch, and a
        // rebuilt caster takes the current kernel without SetShader).
        instances.CastShadows = true;
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        Frame frame;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        const u32 before = ChangedPixels(frame, unshadowed);
        const u64 built = CrowdRenderer::GetBatchBuildCount();

        // The source goes missing and the shared kernels are dropped, as a
        // renderer shutdown does: the next submission creates them, and the
        // shadow cull fails (an error in the log is expected here).
        CrowdRenderer::SetShadowCullSourceForTesting("assets/shaders/compute/CrowdShadowCull_Missing.comp");
        CrowdRenderer::ReleaseSharedShaders();
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 1u);
        const u32 missing = ChangedPixels(frame, unshadowed);

        // The source is back: within kKernelRetryFrames the kernel is made again.
        CrowdRenderer::SetShadowCullSourceForTesting({});
        RunEditorFrames(camera, static_cast<u32>(CrowdRenderer::kKernelRetryFrames));
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        const u32 recovered = ChangedPixels(frame, unshadowed);
        ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(frame, "CrowdKernelRetry", "Recovered"));
        std::cout << "[ CROWD ] kernel retry guestShadowPixels before=" << before << " missing=" << missing
                  << " recovered=" << recovered << '\n';
        EXPECT_EQ(CrowdRenderer::GetBatchBuildCount(), built) << "the caster was rebuilt, so SetShader went untested";
        EXPECT_GT(before, kMinGuestShadowPixels);
        EXPECT_LT(missing, kMinGuestShadowPixels) << "the caster kept a kernel that is no longer the shared one";
        EXPECT_GT(recovered, kMinGuestShadowPixels) << "the invalid kernel was never created again";
    }

    TEST_F(CrowdVisualEvidence, OneMemberChangesClipWithoutMovingToAnotherOwner)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& animation = Owner.GetComponent<AnimationStateComponent>();
        animation.m_CurrentTime = 0.19f;
        animation.m_IsPlaying = false;
        auto& members = Owner.GetComponent<InstancedMeshComponent>();
        members.CastShadows = false;
        const auto camera = CrowdCamera();
        // Three packets a body part with the pose store (#1928), whatever the
        // clips; a batch per clip needs three more for the second clip.
        for (const auto& [path, packets] : { std::pair{ CrowdDrawPath::PoseStore, 3u }, std::pair{ CrowdDrawPath::ClipBatches, 6u } })
        {
            const ScopedCrowdPath drawn(path);
            SCOPED_TRACE(packets);
            members.Instances = Placements;
            members.InvalidateMergedCache();
            Frame before, after;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, before));
            const u64 identity = members.Instances[2].StableID;
            ASSERT_TRUE(members.SetInstanceAnimation(2, 2, 0.4f));
            ASSERT_NO_FATAL_FAILURE(Capture(camera, after));
            EXPECT_EQ(members.Instances[2].StableID, identity);
            EXPECT_EQ(members.Instances[3].GetCrowdClipIndex(), -1);
            EXPECT_EQ(GetScene().ReadCrowdVisibilityCounts().Members, static_cast<u32>(Placements.Num()));
            EXPECT_EQ(RendererProfiler::GetInstance().GetLastCompletedFrameData().m_AnimatedSubmeshPackets, packets);
            EXPECT_GT(ChangedPixels(before, after), 4u);
        }
    }

    // #1928: one batch per body, poses from the shared store, packed vertices in
    // the coarse tiers, near guests skinned from the bones: and the picture of
    // the batches per clip, guest shadows included. Three clips and three tiers
    // are on screen at once.
    TEST_F(CrowdVisualEvidence, ThePoseStoreDrawsThePictureOfTheClipBatches)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& animation = Owner.GetComponent<AnimationStateComponent>();
        animation.m_IsPlaying = false;
        auto& members = Owner.GetComponent<InstancedMeshComponent>();
        members.Instances = Placements;
        for (i32 i = 0; i < members.Instances.Num(); ++i)
            if (i % 3 != 0)
                ASSERT_TRUE(members.SetInstanceAnimation(static_cast<u32>(i), i % 3 == 1 ? 0 : 2, static_cast<f32>(i) / 18.0f));
        members.InvalidateMergedCache();
        members.CastShadows = true;
        const auto camera = CrowdCamera();
        for (const auto path : kRenderingPaths)
        {
            const std::string cell = PathName(path);
            SCOPED_TRACE(cell);
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            animation.m_CurrentTime = 0.19f;
            Frame batches, repeat, store, later;
            {
                const ScopedCrowdPath drawn(CrowdDrawPath::ClipBatches);
                ASSERT_NO_FATAL_FAILURE(Capture(camera, batches));
                ASSERT_NO_FATAL_FAILURE(Capture(camera, repeat));
            }
            const auto tiers = GetScene().ReadCrowdVisibilityCounts().Visible;
            {
                const ScopedCrowdPath drawn(CrowdDrawPath::PoseStore);
                ASSERT_NO_FATAL_FAILURE(Capture(camera, store));
                EXPECT_EQ(GetScene().ReadCrowdVisibilityCounts().Visible, tiers);
                animation.m_CurrentTime += 0.05f;
                ASSERT_NO_FATAL_FAILURE(Capture(camera, later));
            }
            for (const u32 visible : tiers)
                EXPECT_GT(visible, 0u) << "a tier is missing, so this compares less than it says";
            const u32 noise = ChangedPixels(batches, repeat);
            const u32 changed = ChangedPixels(repeat, store);
            const u32 threeSamplesLater = ChangedPixels(store, later);
            std::cout << "[ CROWD ] " << cell << " storeChangedPixels=" << changed << " noise=" << noise << " threeSamplesLater=" << threeSamplesLater
                      << " nearMidFar=" << tiers[0] << ',' << tiers[1] << ',' << tiers[2] << '\n';
            ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(repeat, "CrowdStoreOff", cell));
            ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(store, "CrowdStore", cell));
            // A packed position is micrometres off, so only a pixel whose centre
            // lies on an edge can change: allow two in ten thousand. The same
            // guests a twentieth of a second later are the control.
            constexpr u32 kEdgePixels = 640u * 360u * 2u / 10000u;
            EXPECT_EQ(noise, 0u) << "two idle captures differ; find what moves first";
            EXPECT_LE(changed, kEdgePixels);
            EXPECT_GT(threeSamplesLater, 4u * kEdgePixels) << "the comparison cannot see a pose that is off";
        }
    }

    // #1928: a guest that starts another clip moves on screen by the difference
    // of the two poses, and the velocity says so for that one frame. A batch per
    // clip took it for a newcomer, without motion. The clock stands, so nothing
    // else moves, before or after.
    TEST_F(CrowdVisualEvidence, AStartedClipLeavesItsMotionInTheVelocityForOneFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
        Renderer3D::GetPostProcessSettings().TAAEnabled = true;
        auto& members = Owner.GetComponent<InstancedMeshComponent>();
        members.CastShadows = false;
        constexpr i32 pick = 707;
        const auto camera = CrowdCamera();
        for (const auto path : kRenderingPaths)
            for (const auto drawPath : { CrowdDrawPath::PoseStore, CrowdDrawPath::ClipBatches })
            {
                const bool store = drawPath == CrowdDrawPath::PoseStore;
                SCOPED_TRACE(PathName(path) + (store ? " store" : " batches"));
                const ScopedCrowdPath drawn(drawPath);
                Renderer3D::GetRendererSettings().Path = path;
                Renderer3D::ApplyRendererSettings();
                members.Instances = Placements;
                members.Instances[2].EntityID = pick;
                members.InvalidateMergedCache();
                RunEditorFrames(camera, 4);
                std::array<f32, 3> peaks{};
                std::array<u32, 3> pixels{};
                ASSERT_NO_FATAL_FAILURE(ReadPickedMotion(path, pick, pixels[0], peaks[0]));
                ASSERT_TRUE(members.SetInstanceAnimation(2, 2, 0.4f));
                for (u32 frame = 1; frame < 3u; ++frame)
                {
                    RunEditorFrames(camera, 1);
                    ASSERT_NO_FATAL_FAILURE(ReadPickedMotion(path, pick, pixels[frame], peaks[frame]));
                }
                std::cout << "[ CROWD ] " << PathName(path) << (store ? " store" : " batches") << " peakX before=" << peaks[0] << " change=" << peaks[1]
                          << " after=" << peaks[2] << '\n';
                EXPECT_GT(*std::ranges::min_element(pixels), 10u);
                EXPECT_LT(peaks[0], 0.0005f);
                EXPECT_LT(peaks[2], 0.0005f);
                if (store)
                    EXPECT_GT(peaks[1], 0.002f);
                else
                    EXPECT_LT(peaks[1], 0.0005f) << "the control: this path loses the motion";
            }
    }

    // #1928: the parts of a body share one upload of its members.
    TEST_F(CrowdVisualEvidence, MembersAreUploadedOnceForAllBodyParts)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           {
            const std::string path = "SandboxProject/Assets/Models/Horse/Horse.gltf";
            const auto horse = Ref<AnimatedModel>::Create(path);
            ASSERT_TRUE(horse->HasSkeleton());
            ModelImporter::PopulateAnimatedEntity(Owner, horse, path);
            ASSERT_EQ(Owner.GetComponent<MeshComponent>().m_MeshSource->GetSubmeshes().Num(), 2); }));
        auto& batch = Owner.GetComponent<InstancedMeshComponent>();
        batch.Instances.Append(Placements.GetData(), 6);
        batch.InvalidateMergedCache();
        for (const auto& [path, uploads] : { std::pair{ CrowdDrawPath::PoseStore, 1u }, std::pair{ CrowdDrawPath::ClipBatches, 2u } })
        {
            const ScopedCrowdPath drawn(path);
            RunEditorFrames(CrowdCamera(), 4);
            const auto& frame = RendererProfiler::GetInstance().GetLastCompletedFrameData();
            EXPECT_EQ(frame.m_CrowdInputBytes, uploads * 6u * sizeof(InstanceData));
            EXPECT_EQ(frame.m_AnimatedSubmeshPackets, 6u);
            const auto visible = GetScene().ReadCrowdVisibilityCounts().Visible;
            EXPECT_EQ(visible[0] + visible[1] + visible[2], 6u);
        }
    }

    // A clip whose group empties for a while keeps its batch (#1863): the guest
    // crowd moves members between clips every frame, and a rebuilt batch bakes
    // its clip, LOD tiers and shadow proxies again and compiles culling programs.
    TEST_F(CrowdVisualEvidence, AClipGroupThatEmptiesForAWhileKeepsItsBatch)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& members = Owner.GetComponent<InstancedMeshComponent>();
        members.Instances = Placements;
        members.CastShadows = false;
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        Frame frame;
        ASSERT_TRUE(members.SetInstanceAnimation(2, 2, 0.4f));
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        const u64 built = CrowdRenderer::GetBatchBuildCount();

        // Clip 2 has no members for five frames, then has one again.
        ASSERT_TRUE(members.SetInstanceAnimation(2, -1, 0.4f));
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        ASSERT_TRUE(members.SetInstanceAnimation(2, 2, 0.4f));
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        EXPECT_EQ(CrowdRenderer::GetBatchBuildCount(), built) << "the refilled clip reuses its batch";
        EXPECT_EQ(GetScene().ReadCrowdVisibilityCounts().Members, static_cast<u32>(Placements.Num()));

        // Control: a clip the owner has not drawn yet builds one batch.
        ASSERT_TRUE(members.SetInstanceAnimation(3, 0, 0.1f));
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        EXPECT_EQ(CrowdRenderer::GetBatchBuildCount(), built + 1);
    }

    namespace
    {
        // Draws with the clip batches, the only path with posed near vertices, under a
        // budget. A crowd without members drops its batches, so a budget reaches the next ones.
        struct NearPoseBudgetScope
        {
            ScopedCrowdPath Drawn{ CrowdDrawPath::ClipBatches };
            explicit NearPoseBudgetScope(u64 bytes)
            {
                CrowdRenderer::SetNearPoseBudget(bytes);
            }
            ~NearPoseBudgetScope()
            {
                CrowdRenderer::SetNearPoseBudget(std::nullopt);
            }
            NearPoseBudgetScope(const NearPoseBudgetScope&) = delete;
            NearPoseBudgetScope& operator=(const NearPoseBudgetScope&) = delete;
        };
    } // namespace

    // The posed vertices of near guests are a cache (#1748): without room for them
    // a clip is skinned from its bones, and nobody sees a difference.
    TEST_F(CrowdVisualEvidence, NearGuestsLookTheSameWithoutTheirPosedVertices)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& animation = Owner.GetComponent<AnimationStateComponent>();
        animation.m_IsPlaying = false;
        animation.m_CurrentTime = 0.19f;
        auto& members = Owner.GetComponent<InstancedMeshComponent>();
        Owner.GetComponent<CrowdAnimationComponent>().m_NearPixels = 40.0f;
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        for (const auto& [path, name] : std::array<std::pair<RenderingPath, const char*>, 3>{
                 { { RenderingPath::Forward, "Forward" }, { RenderingPath::ForwardPlus, "ForwardPlus" }, { RenderingPath::Deferred, "Deferred" } } })
        {
            SCOPED_TRACE(name);
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            const auto draw = [&](u64 budget, Frame& out, Frame* repeat)
            {
                const NearPoseBudgetScope scope(budget);
                Frame empty;
                members.Instances.Reset();
                members.InvalidateMergedCache();
                ASSERT_NO_FATAL_FAILURE(Capture(camera, empty));
                ASSERT_EQ(CrowdRenderer::GetNearPoseBytes(), 0u) << "no guests, no copies";
                members.Instances = Placements;
                members.InvalidateMergedCache();
                ASSERT_NO_FATAL_FAILURE(Capture(camera, out));
                if (repeat)
                    ASSERT_NO_FATAL_FAILURE(Capture(camera, *repeat));
                EXPECT_EQ(CrowdRenderer::GetNearPoseBytes() > 0u, budget > 0u);
                EXPECT_LE(CrowdRenderer::GetNearPoseBytes(), budget);
                EXPECT_GT(GetScene().ReadCrowdVisibilityCounts().Visible[0], 5u) << "guests close enough to matter";
                EXPECT_GT(ChangedPixels(out, empty), 1'000u) << "control: they are drawn";
            };
            Frame fromBones, posed, repeat;
            ASSERT_NO_FATAL_FAILURE(draw(0u, fromBones, nullptr));
            ASSERT_NO_FATAL_FAILURE(draw(1024ull * 1024ull * 1024ull, posed, &repeat));
            const u32 noise = ChangedPixels(posed, repeat);
            const u32 changed = ChangedPixels(posed, fromBones);
            std::cout << "[ CROWD ] " << name << " posedAgainstBones=" << changed << " repeat=" << noise
                      << " rmse=" << VisualEvidence::Rgba8Rmse(posed.Pixels, fromBones.Pixels) << '\n';
            EXPECT_LE(changed, noise + 4u);
        }
    }

    TEST_F(CrowdVisualEvidence, AllClipsShareOneBudgetForNearGuests)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& members = Owner.GetComponent<InstancedMeshComponent>();
        members.CastShadows = false;
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        Frame frame;
        u64 oneClip = 0;
        {
            const NearPoseBudgetScope scope(1024ull * 1024ull * 1024ull);
            members.Instances = Placements;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
            oneClip = CrowdRenderer::GetNearPoseBytes();
            ASSERT_GT(oneClip, 0u);
            // Control: with room left the second clip gets its own.
            ASSERT_TRUE(members.SetInstanceAnimation(2, 2, 0.4f));
            ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
            ASSERT_GT(CrowdRenderer::GetNearPoseBytes(), oneClip);
            members.Instances.Reset();
            members.InvalidateMergedCache();
            ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
            ASSERT_EQ(CrowdRenderer::GetNearPoseBytes(), 0u);
        }
        const NearPoseBudgetScope scope(oneClip);
        members.Instances = Placements;
        members.InvalidateMergedCache();
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        EXPECT_EQ(CrowdRenderer::GetNearPoseBytes(), oneClip);
        ASSERT_TRUE(members.SetInstanceAnimation(2, 2, 0.4f));
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        EXPECT_EQ(CrowdRenderer::GetNearPoseBytes(), oneClip) << "the budget is full: the second clip goes without";
        EXPECT_EQ(GetScene().ReadCrowdVisibilityCounts().Members, static_cast<u32>(Placements.Num())) << "and is drawn all the same";
        EXPECT_EQ(RendererProfiler::GetInstance().GetLastCompletedFrameData().m_AnimatedSubmeshPackets, 6u);
    }

    // The clip an owner changes to replaces the batch of the one it leaves, and takes over its room.
    TEST_F(CrowdVisualEvidence, AReplacedClipLeavesItsNearRoomToItsSuccessor)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& members = Owner.GetComponent<InstancedMeshComponent>();
        members.CastShadows = false;
        members.Instances = Placements;
        auto& animation = Owner.GetComponent<AnimationStateComponent>();
        ASSERT_GE(animation.m_AvailableClips.size(), 3u);
        const auto play = [&](i32 clip)
        {
            animation.m_CurrentClipIndex = clip;
            animation.m_CurrentClip = animation.m_AvailableClips[static_cast<sizet>(clip)];
            animation.m_CurrentTime = 0.0f;
        };
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        Frame frame;
        const NearPoseBudgetScope open(1024ull * 1024ull * 1024ull);
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        const u64 walk = CrowdRenderer::GetNearPoseBytes();
        ASSERT_GT(walk, 0u);
        play(2); // the run, a longer clip
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        const u64 run = CrowdRenderer::GetNearPoseBytes();
        ASSERT_GT(run, walk) << "the walk's own are gone, the run's are more";
        CrowdRenderer::SetNearPoseBudget(run);
        play(1);
        ASSERT_NO_FATAL_FAILURE(Capture(camera, frame));
        EXPECT_EQ(CrowdRenderer::GetNearPoseBytes(), walk) << "the run held the whole budget and gave it back first";
    }

    TEST_F(CrowdVisualEvidence, PatchedMaterialReachesAtlasAndIndividualDraws)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (Owner.HasComponent<MaterialComponent>())
            Owner.RemoveComponent<MaterialComponent>();
        auto& placements = Owner.GetComponent<InstancedMeshComponent>();
        placements.Instances = Placements;
        placements.CastShadows = false;
        auto& animation = Owner.GetComponent<AnimationStateComponent>();
        animation.m_IsPlaying = false;
        animation.m_CurrentTime = 0.2f;
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        const auto greenPixels = [](const Frame& frame)
        {
            u32 count = 0;
            for (sizet i = 0; i < frame.Pixels.size(); i += 4)
                if (frame.Pixels[i + 1] > frame.Pixels[i] + 20 && frame.Pixels[i + 1] > frame.Pixels[i + 2] + 20)
                    ++count;
            return count;
        };
        Frame control, atlas, individual;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, control));
        const auto* imported = Owner.GetComponent<MeshComponent>().m_MeshSource->GetImportedMaterialPtrForSubmesh(0);
        ASSERT_TRUE(imported);
        MaterialOverride patch;
        patch.MaterialName = imported->GetName();
        patch.OverrideBaseColor = true;
        patch.BaseColor = { 0, 1, 0, 1 };
        Owner.AddComponent<MaterialOverridesComponent>().m_Overrides.Add(patch);
        ASSERT_NO_FATAL_FAILURE(Capture(camera, atlas));
        EXPECT_GT(greenPixels(atlas), greenPixels(control) + 8u);
        EXPECT_EQ(RendererProfiler::GetInstance().GetLastCompletedFrameData().m_AnimatedSubmeshPackets, 3u);
        animation.m_RootMotion = true;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, individual));
        EXPECT_GT(greenPixels(individual), greenPixels(control) + 8u);
        const auto& frame = RendererProfiler::GetInstance().GetLastCompletedFrameData();
        EXPECT_EQ(frame.m_AnimatedSubmeshPackets, static_cast<u32>(Placements.Num()));
        EXPECT_GT(frame.m_AnimatedSubmissionMs, 0.0);
    }

    TEST_F(CrowdVisualEvidence, IndependentlySkinnedMembersDrawTheActiveMorphSurface)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
        auto& members = Owner.GetComponent<InstancedMeshComponent>();
        members.Instances = Placements;
        members.InvalidateMergedCache();
        auto source = Owner.GetComponent<MeshComponent>().m_MeshSource;
        ASSERT_TRUE(source && source->GetVertices().Num() > 0);
        const glm::vec3 rest = source->GetVertices()[0].Position;
        const u32 vertexCount = static_cast<u32>(source->GetVertices().Num());
        MorphTarget lift("Lift", vertexCount);
        for (auto& delta : lift.Vertices)
            delta.DeltaPosition = { 0.0f, 40.0f, 0.0f };
        auto targets = Ref<MorphTargetSet>::Create();
        targets->AddTarget(lift);
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        source->SetMorphTargets(targets);
        Frame neutral, repeat, raised, restored;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, neutral));
        EXPECT_EQ(RendererProfiler::GetInstance().GetLastCompletedFrameData().m_AnimatedSubmeshPackets, static_cast<u32>(members.Instances.Num()));

        // A component can supply its own target set even when the mesh has none.
        source->SetMorphTargets(nullptr);
        auto& morph = Owner.AddComponent<MorphTargetComponent>();
        morph.MorphTargets = targets;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, repeat));
        morph.SetWeight("Lift", 1.0f);
        ASSERT_NO_FATAL_FAILURE(Capture(camera, raised));
        EXPECT_NEAR(source->GetVertices()[0].Position.y, rest.y, 1.0e-4f)
            << "the morph pass mutated the shared base MeshSource instead of the entity overlay";
        EXPECT_NEAR(morph.ResolveSurface(source)->GetVertices()[0].Position.y, rest.y + 40.0f, 1.0e-4f);
        EXPECT_EQ(RendererProfiler::GetInstance().GetLastCompletedFrameData().m_AnimatedSubmeshPackets, static_cast<u32>(members.Instances.Num()));
        const f64 floor = VisualEvidence::Rgba8Rmse(neutral.Pixels, repeat.Pixels);
        VisualEvidence::ExpectCapturesAreDistinct({ repeat.Pixels, raised.Pixels }, { "neutral", "raised" }, floor);
        const u32 changed = ChangedPixels(repeat, raised);
        EXPECT_GT(changed, 32u);
        ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(repeat, "CrowdOff", "IndividualMorph"));
        ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(raised, "Crowd", "IndividualMorph"));
        std::cout << "[ CROWD ] IndividualMorph changedPixels=" << changed << " repeatRmse=" << floor << '\n';
        morph.SetWeight("Lift", 0.0f);
        ASSERT_NO_FATAL_FAILURE(Capture(camera, restored));
        EXPECT_NEAR(source->GetVertices()[0].Position.y, rest.y, 1.0e-4f);
        EXPECT_NEAR(morph.ResolveSurface(source)->GetVertices()[0].Position.y, rest.y, 1.0e-4f);
        EXPECT_LE(VisualEvidence::Rgba8Rmse(repeat.Pixels, restored.Pixels), floor + 0.1);
    }

    TEST_F(CrowdVisualEvidence, MixedMaterialsCountEachVisibleMemberOnce)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (Owner.HasComponent<MaterialComponent>())
            Owner.RemoveComponent<MaterialComponent>();
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           {
            const std::string path = "SandboxProject/Assets/Models/Horse/Horse.gltf";
            const auto horse = Ref<AnimatedModel>::Create(path);
            ASSERT_TRUE(horse->HasSkeleton());
            ModelImporter::PopulateAnimatedEntity(Owner, horse, path);
            auto source = Owner.GetComponent<MeshComponent>().m_MeshSource;
            ASSERT_EQ(source->GetSubmeshes().Num(), 2);
            TArray<Ref<Material>> materials;
            for (const auto& original : source->GetImportedMaterials())
                materials.Add(original ? Ref<Material>::Create(*original) : nullptr);
            const auto slot = source->GetSubmeshes()[0].m_MaterialIndex;
            ASSERT_LT(slot, static_cast<u32>(materials.Num()));
            ASSERT_TRUE(materials[slot]);
            materials[slot]->SetAlphaMode(AlphaMode::Blend);
            materials[slot]->SetFlag(MaterialFlag::Blend, true);
            source->SetImportedMaterials(std::move(materials)); }));
        auto& batch = Owner.GetComponent<InstancedMeshComponent>();
        batch.Instances.Append(Placements.GetData(), 6);
        batch.InvalidateMergedCache();
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        RunEditorFrames(camera, 4);
        const auto counts = GetScene().ReadCrowdVisibilityCounts();
        EXPECT_EQ(counts.Members, 6u);
        EXPECT_EQ(counts.Visible[0] + counts.Visible[1] + counts.Visible[2], 6u);
        const auto& frame = RendererProfiler::GetInstance().GetLastCompletedFrameData();
        EXPECT_EQ(frame.m_CrowdMembersSubmitted, 6u);
        EXPECT_EQ(frame.m_AnimatedSubmeshPackets, 9u);
    }

    TEST_F(CrowdVisualEvidence, CommittedKestrelPopulation)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!Env::Get("OLO_CROWD_MATRIX"))
            GTEST_SKIP() << "Set OLO_CROWD_MATRIX=1 to exercise the full KESTREL scene";
        struct RestoreProject
        {
            Ref<Project> Previous = Project::GetActive();
            Ref<AssetManagerBase> PreviousAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            Ref<EditorAssetManager> Assets;
            ~RestoreProject()
            {
                if (Assets)
                    Assets->Shutdown();
                Project::RestoreActive(Previous, PreviousAssets);
            }
        } project;
        // Mounted, not opened: Kestrel.oloproj names the project's native game
        // module, and this binary is never linked with one, so Project::Load
        // refuses it (issue #1731). The crowd scene holds engine components
        // only; all this test needs from the project is its asset directory.
        ProjectConfig kestrelAssets;
        kestrelAssets.Name = "KESTREL crowd evidence";
        kestrelAssets.AssetDirectory = "Assets";
        ASSERT_TRUE(Project::NewInMemory(std::filesystem::absolute("KestrelProject"), kestrelAssets));
        project.Assets = Ref<EditorAssetManager>::Create();
        // Read-only: a mounted project must not rewrite its committed
        // AssetRegistry.oar, which Initialize() rescans and saves.
        project.Assets->InitializeReadOnly();
        Project::SetAssetManager(project.Assets);
        auto skiers = Scene::Create();
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           { ASSERT_TRUE(SceneSerializer(skiers).Deserialize(Project::GetAssetDirectory() / "Scenes/KestrelCrowd.olo")); }));
        skiers->SetIs3DModeEnabled(true);
        skiers->SetGridVisible(false);
        skiers->SetWorldAxisHelperVisible(false);
        skiers->SetLightGizmosVisible(false);
        skiers->SetCameraFrustumsVisible(false);
        skiers->SetRenderingEnabled(true);
        skiers->OnViewportResize(1920, 1080);
        Renderer3D::OnWindowResize(1920, 1080);
        EditorCamera camera(45, 1920.0f / 1080, 0.01f, 2000.0f);
        camera.SetViewportSize(1920, 1080);
        camera.SetPose({ 0, 65, 0 }, 0, glm::radians(32.0f));
        RunEditorFramesOn(*skiers, camera, 5);
        const auto counts = skiers->ReadCrowdVisibilityCounts();
        EXPECT_EQ(counts.Members, 5000u);
        EXPECT_EQ(counts.Visible[0] + counts.Visible[1] + counts.Visible[2], 5000u);
        EXPECT_GT(*std::min_element(counts.Visible.begin(), counts.Visible.end()), 0u);
        Frame result;
        ASSERT_TRUE(ReadbackComposite(result.Pixels, result.Width, result.Height));
        WriteCrowdFrame(result, "Crowd", "Kestrel5000");
        std::cout << "[ CROWD ] Kestrel5000 near/mid/far=" << counts.Visible[0] << ',' << counts.Visible[1] << ',' << counts.Visible[2] << '\n';
        // A near pose over the same guests (#2085): their shadows at the
        // cascades a player sees up close.
        camera.SetPose({ 0, 5, -40 }, 0, glm::radians(18.0f));
        RunEditorFramesOn(*skiers, camera, 5);
        Frame nearResult;
        ASSERT_TRUE(ReadbackComposite(nearResult.Pixels, nearResult.Width, nearResult.Height));
        WriteCrowdFrame(nearResult, "Crowd", "Kestrel5000Near");
    }

    TEST_F(CrowdVisualEvidence, AtlasAndIndividualReplayKeepMemberMotionAndPicking)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& animation = Owner.GetComponent<AnimationStateComponent>();
        animation.m_IsPlaying = false;
        auto& batch = Owner.GetComponent<InstancedMeshComponent>();
        batch.CastShadows = false;
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        for (auto path : kRenderingPaths)
        {
            const std::string name = ToToken(path);
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::GetPostProcessSettings().TAAEnabled = true;
            Renderer3D::ApplyRendererSettings();
            animation.m_RootMotion = false;
            batch.Instances = Placements;
            constexpr i32 pick = 707;
            batch.Instances[2].EntityID = pick;
            batch.InvalidateMergedCache();
            RunEditorFrames(camera, 4);

            const auto check = [&](const std::string& phase, bool moving)
            {
                SCOPED_TRACE(name + phase);
                RunEditorFrames(camera, 1);
                u32 pixels = 0;
                f32 peak = 0.0f;
                ASSERT_NO_FATAL_FAILURE(ReadPickedMotion(path, pick, pixels, peak));
                std::cout << "[ CROWD ] " << name << phase << " picked=" << pixels << " peakX=" << peak << '\n';
                EXPECT_GT(pixels, 10u);
                if (moving)
                {
                    EXPECT_GT(peak, 0.005f);
                }
                else
                {
                    EXPECT_LT(peak, 0.002f);
                }
                EXPECT_EQ(CommandDispatch::GetGPUSceneFallbackDrawCount(), 0u);
                if (animation.m_RootMotion)
                {
                    EXPECT_GE(Renderer3D::GetGPUSceneLinkedDrawCount(), static_cast<u32>(batch.Instances.Num()));
                    EXPECT_GT(CommandDispatch::GetGPUSceneConsumedDrawCount(), 0u);
                }
                Frame image;
                ASSERT_TRUE(ReadbackComposite(image.Pixels, image.Width, image.Height));
                WriteCrowdFrame(image, "CrowdHistory", name + phase);
            };
            // Change the draw route, order and position in the very same
            // frame. The newly acquired surface has no geometry history.
            std::swap(batch.Instances[2], batch.Instances[3]);
            animation.m_RootMotion = true;
            batch.Instances[3].Transform[3].x += 0.4f;
            batch.InvalidateMergedCache();
            ASSERT_NO_FATAL_FAILURE(check("IndividualMoved", true));
            ASSERT_NO_FATAL_FAILURE(check("IndividualHeld", false));
            animation.m_RootMotion = false;
            batch.Instances[3].Transform[3].x -= 0.4f;
            batch.InvalidateMergedCache();
            ASSERT_NO_FATAL_FAILURE(check("AtlasMoved", true));
            ASSERT_NO_FATAL_FAILURE(check("AtlasHeld", false));
        }
    }

    // #2167: a guest's ray records exist exactly while something traces rays,
    // the whole crowd from the consumer's first frame, and the picture does not
    // depend on them.
    TEST_F(CrowdVisualEvidence, RayRecordsExistOnlyWhileSomethingTraces)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto& rayTracing = Renderer3D::GetRayTracingScene();
        const u32 crowdRecords = PlaceFrozenCrowd();
        for (const auto path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
        {
            const std::string cell = PathName(path);
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            const auto camera = CrowdCamera();
            const auto live = []
            { return Renderer3D::GetGPUSceneStats().m_Instances.m_Live; };
            const auto expectNothingBuilt = [&]
            {
                EXPECT_FALSE(Renderer3D::GetRayTracingDemand().Any()) << cell;
                EXPECT_EQ(rayTracing.GetTlasDeviceAddress(), 0u) << cell;
                EXPECT_EQ(rayTracing.GetStats(), RayTracing::SceneStats{}) << cell;
                EXPECT_EQ(Renderer3D::GetGPUSceneStats().m_CrowdRayRecords, 0u) << cell;
            };

            // Two idle captures first. The scene stands still, so they must be the
            // same to the last level, and then so must the traced one.
            Frame idle, repeat, traced;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, idle));
            ASSERT_NO_FATAL_FAILURE(Capture(camera, repeat));
            const u32 raster = live();
            expectNothingBuilt();
            {
                const Renderer3D::ScopedRayTracingRequest request;
                RunEditorFrames(camera, 1);
                EXPECT_EQ(live(), raster + crowdRecords) << cell << ": the first traced frame is not the whole crowd";
                ExpectWholeCrowdIsTraced(cell);
                if (rayTracing.IsAvailable())
                    EXPECT_NE(rayTracing.GetTlasDeviceAddress(), 0u) << cell;
                ASSERT_NO_FATAL_FAILURE(Capture(camera, traced));
            }
            RunEditorFrames(camera, 1);
            EXPECT_EQ(live(), raster) << cell << ": the last consumer left its records behind";
            expectNothingBuilt();

            const u32 noise = LargestDifference(idle, repeat);
            const u32 difference = LargestDifference(repeat, traced);
            std::cout << "[ CROWD ] " << cell << " rasterRecords=" << raster << " rayRecords=" << crowdRecords
                      << " tlas=" << rayTracing.IsAvailable() << " largestDifference=" << difference
                      << " noise=" << noise << '\n';
            EXPECT_EQ(noise, 0u) << cell << ": two idle captures differ; find what moves before widening this";
            EXPECT_EQ(difference, 0u) << cell << ": the picture depends on the ray records";
            ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(repeat, "CrowdRayRecordsOff", cell));
            ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(traced, "CrowdRayRecords", cell));
        }
    }

    // #1928: a clip can have a pose that is no mesh for rays. Its guests are then
    // skinned one by one while something traces, as a clip batch always did for
    // them, and no guest is left out of the rays.
    TEST_F(CrowdVisualEvidence, AClipWithoutRayProxiesKeepsItsGuestsInTheRays)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const ScopedCrowdPath drawn(CrowdDrawPath::PoseStore);
        // No bone of the rig moves these vertices, as far as the proxies are
        // told. The draws have their influences on the GPU already.
        for (auto& influence : Owner.GetComponent<MeshComponent>().m_MeshSource->GetBoneInfluences())
            for (u32& bone : influence.m_BoneIDs)
                bone = 99u;
        PlaceFrozenCrowd();
        const auto camera = CrowdCamera();
        RunEditorFrames(camera, 3);
        const auto packets = []
        { return RendererProfiler::GetInstance().GetLastCompletedFrameData().m_AnimatedSubmeshPackets; };
        EXPECT_EQ(packets(), 3u) << "one batch while nothing traces";
        {
            const Renderer3D::ScopedRayTracingRequest request;
            RunEditorFrames(camera, 2);
            EXPECT_GT(packets(), 3u) << "one a guest";
            EXPECT_EQ(Renderer3D::GetGPUSceneStats().m_CrowdRayRecords, 0u);
            ExpectEveryGuestHasRayRecords("without proxies");
        }
        RunEditorFrames(camera, 2);
        EXPECT_EQ(packets(), 3u);
    }

    // #2167: olo_rt_trace_ray's probe is a consumer. On Forward, where nothing
    // else traces, its batch brings the structures into being for its own frame
    // and no longer. The answer is read some frames later, when the slot it names
    // is dead or another guest's, so it must say itself what the ray hit.
    TEST_F(CrowdVisualEvidence, TheRayProbeHitsAGuestOnForward)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto& rayTracing = Renderer3D::GetRayTracingScene();
        if (!rayTracing.IsAvailable())
            GTEST_SKIP() << "no ray-tracing device in this process";
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        auto& animation = Owner.GetComponent<AnimationStateComponent>();
        auto& probe = Renderer3D::GetRayTracingProbe();

        struct Case
        {
            const char* Name;
            bool PoseChanges; // another consumer runs, and the guest leaves its proxy
            f32 East;         // past the first render-origin cell, the TLAS is not in world space
        };
        const TArray<InstanceData> home = Placements;
        u32 batchId = 2167u;
        for (const Case& test : { Case{ "Alone", false, 0.0f }, Case{ "PoseChanges", true, 0.0f }, Case{ "FarFromTheOrigin", false, 3000.0f } })
        {
            SCOPED_TRACE(test.Name);
            const glm::vec3 offset(test.East, 0.0f, 0.0f);
            for (i32 i = 0; i < home.Num(); ++i)
                Placements[i].Transform[3] = home[i].Transform[3] + glm::vec4(offset, 0.0f);
            PlaceFrozenCrowd();
            const auto camera = CrowdCamera(offset);
            RunEditorFrames(camera, 3);
            ASSERT_EQ(rayTracing.GetTlasDeviceAddress(), 0u);
            ASSERT_EQ(glm::length(Renderer3D::GetGPUScene().GetRenderOrigin()) > 0.0f, test.East > 0.0f);
            std::optional<Renderer3D::ScopedRayTracingRequest> other;
            if (test.PoseChanges)
                other.emplace();

            const glm::vec3 guest = Placements[2].Transform[3];
            RayTracing::RayTracingProbe::Batch batch;
            batch.BatchId = batchId++;
            batch.Rays.Add({ guest + glm::vec3(0.0f, 10.0f, 0.0f), 0.0f, { 0.0f, -1.0f, 0.0f }, 20.0f });
            std::string error;
            ASSERT_TRUE(probe.SubmitBatch(batch, error)) << error;
            RunEditorFrames(camera, 1);
            ASSERT_FALSE(probe.HasPendingBatch());
            ASSERT_TRUE(probe.GetUnavailableReason().IsEmpty()) << probe.GetUnavailableReason().ToStdString();
            EXPECT_TRUE(Renderer3D::GetRayTracingDemand().Has(RayTracing::Consumer::Probe));
            ExpectWholeCrowdIsTraced(test.Name);

            // The camera is back in the first grid cell before the answer is read:
            // the hit's origin is relative to the frame that traced it.
            const auto later = CrowdCamera();
            if (test.PoseChanges)
                animation.m_CurrentTime += 0.5f * animation.m_CurrentClip->Duration;
            const auto answered = [&]
            { return probe.GetLatest().Valid && probe.GetLatest().BatchId == batch.BatchId; };
            for (u32 frame = 0; frame < 8u && !answered(); ++frame)
            {
                RunEditorFrames(later, 1);
                ASSERT_LT(glm::length(Renderer3D::GetGPUScene().GetRenderOrigin()), 1.0f);
                EXPECT_FALSE(Renderer3D::GetRayTracingDemand().Has(RayTracing::Consumer::Probe))
                    << "nothing waits to be traced, and the scene is kept for it";
                if (!test.PoseChanges)
                {
                    EXPECT_EQ(rayTracing.GetTlasDeviceAddress(), 0u);
                    EXPECT_EQ(Renderer3D::GetGPUSceneStats().m_CrowdRayRecords, 0u);
                }
            }
            ASSERT_TRUE(answered());
            const auto& hit = probe.GetLatest().Hits[0];
            ASSERT_TRUE(hit.IsHit);
            EXPECT_GT(hit.Position.y, 0.2f) << "the ray went through the guest and hit the ground";
            EXPECT_LT(glm::distance(hit.InstanceOrigin, guest), 0.01f) << "the hit is another object";
        }
    }

    // #2167: a consumer switched on in the middle of a session traces the whole
    // crowd from its first traced frame, and switching it off drops everything.
    TEST_F(CrowdVisualEvidence, AConsumerTurnedOnMidSessionTracesTheWholeCrowdFirst)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const auto& rayTracing = Renderer3D::GetRayTracingScene();
        if (!rayTracing.IsAvailable() || !HeapBinding::ShaderHeapIndexingSupported())
            GTEST_SKIP() << "no ray-tracing device in this process";
        PlaceFrozenCrowd();
        const auto camera = CrowdCamera();
        auto& map = Renderer3D::GetShadowMap();
        auto& tracer = Renderer3D::GetPostProcessSettings().GpuPathTracer;
        struct Restore
        {
            ShadowMap& Map;
            ShadowSettings Shadows;
            GpuPathTracerSettings& Tracer;
            GpuPathTracerSettings TracerSettings;
            ~Restore()
            {
                Map.SetSettings(Shadows);
                Tracer = TracerSettings;
            }
        } const restore{ map, map.GetSettings(), tracer, tracer };
        const auto rasterFrames = [&](RenderingPath path)
        {
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            map.SetSettings(restore.Shadows);
            tracer.Enabled = false;
            RunEditorFrames(camera, 3);
            ASSERT_FALSE(Renderer3D::GetRayTracingDemand().Any());
            ASSERT_EQ(rayTracing.GetTlasDeviceAddress(), 0u);
        };
        // How many frames after the switch the consumer traced first. The scene
        // it traced then must already be the complete one.
        const auto firstTraced = [&](const std::string& cell, auto&& traces)
        {
            u32 frame = 0;
            do
            {
                ASSERT_LT(frame, 10u) << cell << " never traced";
                RunEditorFrames(camera, 1);
                ++frame;
            } while (!traces());
            // This very frame, before another one can fill a gap in it. A frame the
            // consumer sat out may be partial: that is why it sat it out.
            ExpectWholeCrowdIsTraced(cell);
            Frame first;
            ASSERT_TRUE(ReadbackComposite(first.Pixels, first.Width, first.Height));
            ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(first, "CrowdFirstTraced", cell));
            std::cout << "[ CROWD ] " << cell << " traced from frame " << frame << " with "
                      << rayTracing.GetStats().Resident.TlasInstances << " instances\n";
            Frame settled;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, settled));
            ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(settled, "CrowdMidSession", cell));
        };

        ASSERT_NO_FATAL_FAILURE(rasterFrames(RenderingPath::Forward));
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();
        auto settings = restore.Shadows;
        settings.Enabled = true;
        settings.VSM.Enabled = false;
        settings.Technique = ShadowTechnique::RayTraced;
        map.SetSettings(settings);
        // The tier is armed and no light asks for it: nothing traces yet.
        RunEditorFrames(camera, 2);
        EXPECT_FALSE(Renderer3D::GetRayTracingDemand().Any());
        EXPECT_EQ(Renderer3D::GetGPUSceneStats().m_CrowdRayRecords, 0u);
        EXPECT_EQ(rayTracing.GetStats(), RayTracing::SceneStats{});
        auto& scene = GetScene();
        for (auto entity : scene.GetAllEntitiesWith<DirectionalLightComponent>())
            Entity(entity, &scene).GetComponent<DirectionalLightComponent>().m_RayTracedShadows = true;
        ASSERT_NO_FATAL_FAILURE(firstTraced("Deferred_RayTracedShadows", []
                                            { return Renderer3D::GetRayTracedShadowPass()->GetStats().RayTracedLights == 1u; }));

        for (const auto path : { RenderingPath::Forward, RenderingPath::Deferred })
        {
            ASSERT_NO_FATAL_FAILURE(rasterFrames(path));
            tracer.Enabled = true;
            ASSERT_NO_FATAL_FAILURE(firstTraced(std::string(PathName(path)) + "_PathTracer", []
                                                { return Renderer3D::GetGpuPathTracerPass()->GetStats().Active; }));
        }
        ASSERT_NO_FATAL_FAILURE(rasterFrames(RenderingPath::Forward));
        EXPECT_EQ(rayTracing.GetStats(), RayTracing::SceneStats{});
    }

    TEST_F(CrowdVisualEvidence, RigidMorphWritesReachBothCrowdRayInstances)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
        auto& source = Owner.GetComponent<MeshComponent>().m_MeshSource;
        ASSERT_NO_FATAL_FAILURE(RunInFrame([&]
                                           { source = MeshPrimitives::CreateCube()->GetMeshSource(); }));
        ASSERT_FALSE(source->HasBoneInfluences());
        auto& batch = Owner.GetComponent<InstancedMeshComponent>();
        for (u32 i = 0; i < 2; ++i)
        {
            InstanceData member;
            member.StableID = i + 1;
            member.Transform = glm::translate(glm::mat4(1), glm::vec3(i ? 2.0f : -2.0f, 0.5f, 0.0f));
            batch.Instances.Add(member);
        }
        batch.InvalidateMergedCache();
        MorphTarget lift("Lift", static_cast<u32>(source->GetVertices().Num()));
        for (auto& delta : lift.Vertices)
            delta.DeltaPosition = { 0.0f, 2.0f, 0.0f };
        auto& morph = Owner.AddComponent<MorphTargetComponent>();
        morph.MorphTargets = Ref<MorphTargetSet>::Create();
        morph.MorphTargets->AddTarget(lift);

        const bool trace = RenderCommand::SupportsRayTracing() && HeapBinding::ShaderHeapIndexingSupported();
        auto& map = Renderer3D::GetShadowMap();
        struct Restore
        {
            ShadowMap& Map;
            ShadowSettings Settings;
            ~Restore()
            {
                Map.SetSettings(Settings);
            }
        } restore{ map, map.GetSettings() };
        if (trace)
        {
            auto& scene = GetScene();
            for (auto entity : scene.GetAllEntitiesWith<DirectionalLightComponent>())
            {
                auto& sun = Entity(entity, &scene).GetComponent<DirectionalLightComponent>();
                sun.m_Direction = glm::normalize(glm::vec3(0, -1, -1));
                sun.m_RayTracedShadows = true;
            }
            auto settings = map.GetSettings();
            settings.Enabled = true;
            settings.VSM.Enabled = false;
            settings.Technique = ShadowTechnique::RayTraced;
            settings.RayTraced.LightAngularRadiusDegrees = 0.0f;
            map.SetSettings(settings);
        }
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640, 360);
        camera.SetPose({ 0, 12, 2 }, 0, std::atan2(12.0f, 3.0f));
        batch.CastShadows = true;
        morph.SetWeight("Lift", 0.25f);
        RunEditorFrames(camera, 24);

        // The two members share one CPU-written stream. Neither has a skinning
        // dispatch, and a held pose must leave the producer revision alone.
        const auto check = [&](u32& revision)
        {
            const auto surface = morph.ResolveSurface(source);
            ASSERT_NE(surface.Raw(), source.Raw());
            EXPECT_EQ(source->GetMorphWriteRevision(), 0u);
            const auto& scene = Renderer3D::GetGPUScene();
            u32 count = 0;
            u32 geometryIndex = 0;
            const u32 slots = scene.GetInstanceSlotCount();
            for (u32 slot = 0; slot < slots; ++slot)
            {
                const auto* record = scene.GetLiveInstanceRecordBySlot(slot);
                if (!record || record->DeformedContentRevision == 0u)
                    continue;
                const auto* geometry = scene.GetLiveGeometryRecordBySlot(record->GeometryIndex, record->GeometryGeneration);
                ASSERT_NE(geometry, nullptr);
                EXPECT_NE(geometry->Flags & GPUSceneGeometryFlagDeformed, 0u);
                EXPECT_EQ(record->Flags & GPUSceneInstanceFlagAnimated, 0u);
                EXPECT_EQ(record->DeformedContentRevision, surface->GetMorphWriteRevision());
                if (count++ == 0u)
                {
                    geometryIndex = record->GeometryIndex;
                    revision = record->DeformedContentRevision;
                }
                EXPECT_EQ(record->GeometryIndex, geometryIndex);
                EXPECT_EQ(record->DeformedContentRevision, revision);
            }
            EXPECT_EQ(count, 2u);
        };
        u32 low = 0, high = 0, held = 0;
        Frame before, after, lowOff, highOff;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, before));
        ASSERT_NO_FATAL_FAILURE(check(low));
        if (trace)
        {
            batch.CastShadows = false;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, lowOff));
            batch.CastShadows = true;
        }
        morph.SetWeight("Lift", 1.0f);
        RunEditorFrames(camera, 1);
        ASSERT_NO_FATAL_FAILURE(check(high));
        EXPECT_NE(high, low);
        if (trace)
        {
            EXPECT_EQ(Renderer3D::GetRayTracingStats().Frame.BlasRefits, 1u);
            const auto* pass = Renderer3D::GetRayTracedShadowPass();
            ASSERT_NE(pass, nullptr);
            EXPECT_EQ(pass->GetStats().RayTracedLights, 1u);
            EXPECT_EQ(pass->GetStats().FallbackLights, 0u);
        }
        ASSERT_NO_FATAL_FAILURE(Capture(camera, after));
        ASSERT_NO_FATAL_FAILURE(check(held));
        EXPECT_EQ(held, high);
        if (trace)
            EXPECT_EQ(Renderer3D::GetRayTracingStats().Frame.BlasRefits, 0u);
        EXPECT_GT(ChangedPixels(before, after), 100u);
        WriteCrowdFrame(before, "Crowd", "RigidMorphLow");
        WriteCrowdFrame(after, "Crowd", "RigidMorphHigh");
        if (trace)
        {
            // Subtract the same pose without casting to isolate the floor
            // shadow. A stale BLAS would leave it at the original height.
            batch.CastShadows = false;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, highOff));
            EXPECT_GT(ChangedPixels(before, lowOff), kMinGuestShadowPixels);
            EXPECT_GT(ChangedPixels(after, highOff), kMinGuestShadowPixels);
            const f64 shift = std::abs(ChangedPixelsMeanRow(before, lowOff) - ChangedPixelsMeanRow(after, highOff));
            EXPECT_GT(shift, 10.0);
            std::cout << "[ CROWD ] RigidMorph shadow shift=" << shift << " px\n";
            WriteCrowdFrame(lowOff, "CrowdOff", "RigidMorphLow");
            WriteCrowdFrame(highOff, "CrowdOff", "RigidMorphHigh");
            batch.CastShadows = true;
        }
        camera.SetPose({ 0, 5, 10 }, 0, std::atan2(4.0f, 10.0f));
        Frame front;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, front));
        WriteCrowdFrame(front, "Crowd", "RigidMorphFront");
        std::cout << "[ CROWD ] RigidMorph rayTracing=" << trace << " revisions=" << low << '/' << high << '/' << held << '\n';
    }

    TEST_F(CrowdVisualEvidence, ResetFrameSequencesDropsCrowdMotionForOneFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::GetPostProcessSettings().TAAEnabled = true;
        Renderer3D::ApplyRendererSettings();
        Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
        auto& instances = Owner.GetComponent<InstancedMeshComponent>();
        instances.Instances = Placements;
        instances.InvalidateMergedCache();
        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(640.0f, 360.0f);
        camera.SetPose({ 0, 4, 12 }, 0, std::atan2(4.0f, 20.0f));
        RunEditorFrames(camera, 3);
        auto* pass = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
        ASSERT_TRUE(pass && pass->GetGBuffer());
        const auto& buffer = pass->GetGBuffer();
        auto moveAndMeasure = [&]()
        {
            for (auto& member : instances.Instances)
                member.Transform[3].x += 0.4f;
            instances.InvalidateMergedCache();
            RunEditorFrames(camera, 1);
            std::vector<f32> velocity;
            ReadbackRgbaFloat(buffer->GetColorAttachmentHandle(GBuffer::Velocity), buffer->GetWidth(), buffer->GetHeight(), velocity);
            f32 peak = 0.0f;
            for (sizet i = 0; i < velocity.size(); i += 4)
                peak = std::max(peak, std::max(std::abs(velocity[i]), std::abs(velocity[i + 1])));
            return peak;
        };
        ASSERT_GT(moveAndMeasure(), 1.0e-3f);
        Renderer3D::ResetFrameSequences();
        EXPECT_LT(moveAndMeasure(), 1.0e-5f);
        EXPECT_GT(moveAndMeasure(), 1.0e-3f);
    }

    TEST_F(CrowdVisualEvidence, SettingsAndShadows)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!Env::Get("OLO_CROWD_MATRIX"))
            GTEST_SKIP() << "Set OLO_CROWD_MATRIX=1 to capture the extended settings matrix";
        auto& pp = Renderer3D::GetPostProcessSettings();
        pp.TAAEnabled = true;
        CheckCell(RenderingPath::Deferred, "Deferred_TAA_1080p", 1920, 1080);
        ASSERT_TRUE(Renderer3D::IsEngineTAAWanted());
        auto* pass = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
        ASSERT_TRUE(pass && pass->GetGBuffer());
        const auto& gb = pass->GetGBuffer();
        std::vector<f32> velocity;
        ReadbackRgbaFloat(gb->GetColorAttachmentHandle(GBuffer::Velocity), gb->GetWidth(), gb->GetHeight(), velocity);
        f32 peak = 0.0f;
        for (sizet i = 0; i < velocity.size(); i += 4)
            peak = std::max(peak, std::max(std::abs(velocity[i]), std::abs(velocity[i + 1])));
        std::cout << "[ CROWD ] velocity peak=" << peak << '\n';
        EXPECT_GT(peak, 1.0e-5f);

        pp.TAAEnabled = false;
        pp.Upscale = UpscaleMode::Quality;
        pp.Technique = UpscalerTechnique::Spatial;
        CheckCell(RenderingPath::Deferred, "Deferred_Spatial");
        EXPECT_EQ(Renderer3D::GetUpscaleResolution().Result.Resolved, TemporalUpscalePolicy::ResolvedUpscaler::Spatial);
        pp.Technique = UpscalerTechnique::Temporal;
        CheckCell(RenderingPath::Deferred, "Deferred_TemporalRequest");
        const auto& resolved = Renderer3D::GetUpscaleResolution();
        std::cout << "[ CROWD ] temporalUpscaleActive=" << Renderer3D::IsTemporalUpscaleActive()
                  << " deviceStatus=" << ToString(resolved.UpscalerStatus) << '\n';
        if (resolved.UpscalerStatus == TemporalUpscalerStatus::Available)
            EXPECT_TRUE(Renderer3D::IsTemporalUpscaleActive());
        else
        {
            EXPECT_TRUE(resolved.UpscalerStatus == TemporalUpscalerStatus::BackendUnsupported ||
                        resolved.UpscalerStatus == TemporalUpscalerStatus::DeviceUnsupported ||
                        resolved.UpscalerStatus == TemporalUpscalerStatus::NotCompiledIn);
            EXPECT_FALSE(Renderer3D::IsTemporalUpscaleActive());
            EXPECT_EQ(resolved.Result.Resolved, TemporalUpscalePolicy::ResolvedUpscaler::Spatial);
        }
        pp.Upscale = UpscaleMode::Off;

        auto& renderer = Renderer3D::GetRendererSettings();
        renderer.Deferred.MSAASampleCount = std::min(4u, Renderer3D::GetMaxMSAASamples());
        CheckCell(RenderingPath::Deferred, "Deferred_MSAA");
        const auto* msaaPass = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
        ASSERT_TRUE(msaaPass && msaaPass->GetGBuffer());
        EXPECT_GT(msaaPass->GetGBuffer()->GetSampleCount(), 1u);
        renderer.Deferred.MSAASampleCount = 1;

        Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
        auto& instances = Owner.GetComponent<InstancedMeshComponent>();
        const Renderer3D::ScopedRayTracingRequest traced; // the crowd's ray records need a consumer (#2167)
        const auto nonShadowRayInstances = []
        {
            const auto& gpuScene = Renderer3D::GetGPUScene();
            u32 count = 0;
            for (u32 slot = 0; slot < gpuScene.GetInstanceSlotCount(); ++slot)
            {
                const auto* record = gpuScene.GetLiveInstanceRecordBySlot(slot);
                if (record && !(RayTracing::PackInstanceMask(record->VisibilityMask) & RayTracing::kInstanceMaskShadowCaster))
                {
                    EXPECT_NE(RayTracing::PackInstanceMask(record->VisibilityMask), 0u);
                    ++count;
                }
            }
            return count;
        };
        for (const bool vsm : { false, true })
        {
            auto settings = Renderer3D::GetShadowMap().GetSettings();
            settings.VSM.Enabled = vsm;
            Renderer3D::GetShadowMap().SetSettings(settings);
            const std::string name = vsm ? "Deferred_VSM" : "Deferred_CSM";
            instances.CastShadows = false;
            ASSERT_NO_FATAL_FAILURE(CheckCell(RenderingPath::Deferred, name + "_NoCasters"));
            const auto withoutShadows = nonShadowRayInstances();
            Frame unshadowed = LastOn;
            instances.CastShadows = true;
            ASSERT_NO_FATAL_FAILURE(CheckCell(RenderingPath::Deferred, name));
            EXPECT_EQ(withoutShadows, nonShadowRayInstances() + static_cast<u32>(Placements.Num()));
            const u32 pixels = ChangedPixels(LastOn, unshadowed);
            const auto& shadowMap = Renderer3D::GetShadowMap();
            EXPECT_EQ(shadowMap.IsVirtualShadowMapActive(), vsm);
            std::cout << "[ CROWD ] " << name << " shadowPixels=" << pixels
                      << " vsmActive=" << shadowMap.IsVirtualShadowMapActive()
                      << " residentPages=" << shadowMap.GetVirtualShadowMap().GetStatistics().PagesResident << '\n';
            EXPECT_GT(pixels, 8u);
        }
    }

    TEST_F(CrowdVisualEvidence, EachTierAnimatesAtAFixedCamera)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!Env::Get("OLO_CROWD_MATRIX"))
            GTEST_SKIP() << "Set OLO_CROWD_MATRIX=1 to capture the tier phase comparisons";
        auto& batch = Owner.GetComponent<InstancedMeshComponent>();
        batch.Instances.Append(Placements.GetData(), 6);
        batch.InvalidateMergedCache();
        batch.CastShadows = false;
        auto& animation = Owner.GetComponent<AnimationStateComponent>();
        animation.m_IsPlaying = false;
        auto& lod = Owner.GetComponent<CrowdAnimationComponent>();
        ResizeRenderTarget(960, 540);
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();
        EditorCamera camera(45.0f, 960.0f / 540.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(960, 540);

        // Two tiers at each handover, photographed from exactly the same
        // camera at the same pair of clip times. Adjacent sweep frames also
        // include the camera movement and any shadow cascade change.
        struct Cell
        {
            const char* Name;
            u32 Tier;
            f32 Height;
        };
        Frame previousTier;
        for (const auto& cell : std::array<Cell, 4>{ { { "Near", 0, 65.0f }, { "Mid", 1, 65.0f }, { "MidAtFar", 1, 180.0f }, { "Far", 2, 180.0f } } })
        {
            lod.m_NearPixels = cell.Tier == 0 ? 1.0f : 4096.0f;
            lod.m_FarPixels = cell.Tier == 2 ? 4096.0f : 1.0f;
            camera.SetPose({ 0, cell.Height, 30 }, 0, std::atan2(cell.Height, 30.0f));
            Frame a, repeat, b;
            animation.m_CurrentTime = 0.06f;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, a));
            ASSERT_NO_FATAL_FAILURE(Capture(camera, repeat));
            animation.m_CurrentTime = 0.38f;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, b));
            const auto counts = GetScene().ReadCrowdVisibilityCounts();
            ASSERT_EQ(counts.Visible[cell.Tier], 6u);
            const u32 noise = ChangedPixels(a, repeat);
            const u32 motion = ChangedPixels(a, b);
            const f64 noiseFloor = VisualEvidence::Rgba8Rmse(a.Pixels, repeat.Pixels);
            VisualEvidence::ExpectCapturesAreDistinct({ a.Pixels, b.Pixels }, { "phase A", "phase B" }, noiseFloor);
            std::cout << "[ CROWD ] " << cell.Name << " motionPixels=" << motion << " repeatPixels=" << noise;
            if (std::string_view(cell.Name) == "Mid" || cell.Tier == 2)
                std::cout << " samePoseTierDifference=" << ChangedPixels(previousTier, a);
            std::cout << '\n';
            WriteCrowdFrame(a, "Crowd", std::string(cell.Name) + "PhaseA");
            WriteCrowdFrame(b, "Crowd", std::string(cell.Name) + "PhaseB");
            previousTier = std::move(a);
        }
    }

    TEST_F(CrowdVisualEvidence, StrategyDistanceSweep)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        if (!Env::Get("OLO_CROWD_MATRIX"))
            GTEST_SKIP() << "Set OLO_CROWD_MATRIX=1 to capture the strategy-camera sweep";
        auto& lod = Owner.GetComponent<CrowdAnimationComponent>();
        lod.m_NearPixels = 30.0f;
        lod.m_FarPixels = 12.0f;
        ResizeRenderTarget(960, 540);
        Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();
        auto& animation = Owner.GetComponent<AnimationStateComponent>();
        animation.m_CurrentTime = 0.27f;
        animation.m_IsPlaying = false;
        auto& members = Owner.GetComponent<InstancedMeshComponent>();
        members.Instances = Placements;
        members.InvalidateMergedCache();

        EditorCamera camera(45.0f, 960.0f / 540.0f, 0.05f, 1400.0f);
        camera.SetViewportSize(960, 540);
        // One uninterrupted camera move keeps the GPU history alive. Preserve
        // both frames of the first transition of each kind, in both directions.
        std::array<u32, 3> previousCounts{};
        Frame previous;
        i32 previousHeight = 50;
        for (int direction : { 1, -1 })
        {
            std::array<bool, 2> seen{};
            for (int step = 0; step <= 90; ++step)
            {
                const i32 height = direction > 0 ? 50 + step * 5 : 500 - step * 5;
                // Aim at the centre row of the test footprint. A row leaving
                // the frustum would otherwise mimic a LOD count change.
                camera.SetPose({ 0, static_cast<f32>(height), 12 }, 0, std::atan2(static_cast<f32>(height), 34.0f));
                RunEditorFrames(camera, 1);
                Frame frame;
                ASSERT_TRUE(ReadbackComposite(frame.Pixels, frame.Width, frame.Height));
                const auto counts = GetScene().ReadCrowdVisibilityCounts().Visible;
                ASSERT_EQ(counts[0] + counts[1] + counts[2], static_cast<u32>(Placements.Num()));
                if (step == 0 || step == 90)
                    WriteCrowdFrame(frame, "Crowd", "Strategy" + std::to_string(height));
                for (u32 edge = 0; edge < 2; ++edge)
                {
                    const u32 tier = edge == 0 ? 0 : 2;
                    const u32 otherTier = 2 - tier;
                    const bool exchangedWithMid = counts[otherTier] == previousCounts[otherTier] &&
                                                  counts[1] + counts[tier] == previousCounts[1] + previousCounts[tier];
                    if (step != 0 && !seen[edge] && exchangedWithMid && counts[tier] != previousCounts[tier])
                    {
                        const std::string label = std::string(direction > 0 ? "Away" : "Toward") + (edge == 0 ? "NearMid" : "MidFar");
                        WriteCrowdFrame(previous, "Crowd", label + "Before");
                        WriteCrowdFrame(frame, "Crowd", label + "After");
                        std::cout << "[ CROWD ] " << label << " heights=" << previousHeight << "," << height
                                  << " tierCount=" << previousCounts[tier] << "->" << counts[tier]
                                  << " changedPixels=" << ChangedPixels(previous, frame) << '\n';
                        seen[edge] = true;
                    }
                }
                previous = std::move(frame);
                previousCounts = counts;
                previousHeight = height;
            }
            EXPECT_TRUE(seen[0] && seen[1]) << "camera sweep missed a LOD crossing";
        }
    }

    TEST_F(CrowdVisualEvidence, ShadowCascadeMaskRestrictsFarCascades)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        // Tighten the CSM range so near members (z = -2) sit in cascades 0..1 and
        // far members (z = -58) sit well inside cascades 2..3 while both are visible.
        auto shadowSettings = Renderer3D::GetShadowMap().GetSettings();
        // Restored on every exit: an ASSERT below returns early.
        struct ShadowSettingsRestore
        {
            ShadowSettings Saved;
            ~ShadowSettingsRestore()
            {
                Renderer3D::GetShadowMap().SetSettings(Saved);
            }
        } const shadowRestore{ shadowSettings };
        shadowSettings.MaxShadowDistance = 120.0f;
        shadowSettings.CascadeSplitLambda = 0.5f;
        shadowSettings.VSM.Enabled = false;
        Renderer3D::GetShadowMap().SetSettings(shadowSettings);

        Owner.GetComponent<AnimationStateComponent>().m_IsPlaying = false;
        auto& crowdSettings = Owner.GetComponent<CrowdAnimationComponent>();
        auto& instances = Owner.GetComponent<InstancedMeshComponent>();
        instances.CastShadows = true;
        instances.Instances.Reset();

        // Near row (distance ~14m from camera -> cascades 0..1) and far row (distance ~70m -> cascades 2..3).
        u32 nextId = 1;
        for (i32 col = -2; col <= 2; ++col)
        {
            InstanceData nearMember;
            nearMember.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(col) * 3.0f, 0.0f, -2.0f));
            nearMember.Transform = glm::scale(nearMember.Transform, glm::vec3(0.05f));
            nearMember.StableID = nextId++;
            nearMember.Custom = 0.25f;
            instances.Instances.Add(nearMember);

            InstanceData farMember;
            farMember.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<f32>(col) * 6.0f, 0.0f, -58.0f));
            farMember.Transform = glm::scale(farMember.Transform, glm::vec3(0.08f));
            farMember.StableID = nextId++;
            farMember.Custom = 0.25f;
            instances.Instances.Add(farMember);
        }
        instances.InvalidateMergedCache();

        EditorCamera camera(45.0f, 640.0f / 360.0f, 0.1f, 300.0f);
        camera.SetViewportSize(640.0f, 360.0f);
        camera.SetPose({ 0.0f, 12.0f, 12.0f }, 0.0f, 0.34f);

        // The guests cast from the crowd's GPU cull (#2085), so no CPU record
        // counts their instances per cascade: the evidence is the crowd's one
        // caster registration and what each mask changes on screen.
        const std::array<std::pair<RenderingPath, const char*>, 3> paths{ {
            { RenderingPath::Forward, "Forward" },
            { RenderingPath::ForwardPlus, "ForwardPlus" },
            { RenderingPath::Deferred, "Deferred" },
        } };

        for (const auto& [path, label] : paths)
        {
            auto& renderer = Renderer3D::GetRendererSettings();
            renderer.Path = path;
            Renderer3D::ApplyRendererSettings();
            ResizeRenderTarget(640, 360);

            Frame frameAll, frameNear, frameOff;
            crowdSettings.m_ShadowCascadeMask = 0xFu;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, frameAll));
            EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 1u) << label;

            // Out of range, as a C# script can store it: the renderer clamps
            // it to 0xF like YAML, save-games and Lua do, so every cascade.
            Frame frameOutOfRange;
            crowdSettings.m_ShadowCascadeMask = 0x10u;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, frameOutOfRange));
            EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 1u) << label;

            crowdSettings.m_ShadowCascadeMask = 0x3u;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, frameNear));
            EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 1u) << label;

            // The far cascades only: which cascades a bit names, not just that
            // a mask changes something.
            Frame frameFar;
            crowdSettings.m_ShadowCascadeMask = 0xCu;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, frameFar));
            EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 1u) << label;

            // Zero: the crowd registers no caster at all.
            crowdSettings.m_ShadowCascadeMask = 0x0u;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, frameOff));
            EXPECT_EQ(Renderer3D::GetCrowdShadowCasterCountLastFrame(), 0u) << label;

            WriteCrowdFrame(frameAll, "CrowdCascadeMask", std::string(label) + "_All");
            WriteCrowdFrame(frameNear, "CrowdCascadeMask", std::string(label) + "_Near");
            WriteCrowdFrame(frameFar, "CrowdCascadeMask", std::string(label) + "_Far");
            WriteCrowdFrame(frameOff, "CrowdCascadeMask", std::string(label) + "_Off");

            const u32 diffAllVsOutOfRange = ChangedPixels(frameAll, frameOutOfRange);
            const u32 diffAllVsNear = ChangedPixels(frameAll, frameNear);
            const u32 diffNearVsOff = ChangedPixels(frameNear, frameOff);
            const u32 diffAllVsFar = ChangedPixels(frameAll, frameFar);
            // Bottom-up rows: the far row (z = -58) is higher on screen than
            // the near row (z = -2), and so are the shadows it casts.
            const f64 farCascadesRow = ChangedPixelsMeanRow(frameAll, frameNear);
            const f64 nearCascadesRow = ChangedPixelsMeanRow(frameAll, frameFar);
            std::cout << "[ CROWD_CSM_MASK ] " << label << " diffAllVsOutOfRange=" << diffAllVsOutOfRange
                      << " diffAllVsNear=" << diffAllVsNear << " diffNearVsOff=" << diffNearVsOff
                      << " diffAllVsFar=" << diffAllVsFar << " meanRow cascades2-3=" << farCascadesRow
                      << " cascades0-1=" << nearCascadesRow << '\n';

            // The crowd is frozen, so 0xF and the clamped 0x10 render the same
            // frame; 0x3 drops the far row's shadows (cascades 2-3) and keeps
            // the near row's, which 0 then drops too.
            EXPECT_EQ(diffAllVsOutOfRange, 0u) << label;
            EXPECT_GT(diffAllVsNear, 20u) << label;
            EXPECT_GT(diffNearVsOff, 20u) << label;
            // 0xC drops the near row's shadows, and those sit below the far
            // row's: a swapped bit order or a clip level read as a cascade
            // would put these the other way round.
            EXPECT_GT(diffAllVsFar, 20u) << label;
            EXPECT_GT(farCascadesRow, nearCascadesRow) << label;
        }

        // VSM consistency: mask 0 suppresses crowd shadows in VSM too; a
        // non-zero mask leaves VSM's clip levels as they are.
        shadowSettings.VSM.Enabled = true;
        Renderer3D::GetShadowMap().SetSettings(shadowSettings);
        auto& renderer = Renderer3D::GetRendererSettings();
        renderer.Path = RenderingPath::Deferred;
        Renderer3D::ApplyRendererSettings();
        ResizeRenderTarget(640, 360);

        Frame vsmAll, vsmNear, vsmOff;
        crowdSettings.m_ShadowCascadeMask = 0xFu;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, vsmAll));
        crowdSettings.m_ShadowCascadeMask = 0x3u;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, vsmNear));
        crowdSettings.m_ShadowCascadeMask = 0x0u;
        ASSERT_NO_FATAL_FAILURE(Capture(camera, vsmOff));
        WriteCrowdFrame(vsmNear, "CrowdCascadeMask", "Deferred_VSM_Near");
        WriteCrowdFrame(vsmOff, "CrowdCascadeMask", "Deferred_VSM_Off");
        const u32 vsmAllVsNear = ChangedPixels(vsmAll, vsmNear);
        const u32 vsmDiff = ChangedPixels(vsmNear, vsmOff);
        std::cout << "[ CROWD_CSM_MASK ] Deferred_VSM diffAllVsNear=" << vsmAllVsNear << " diffNearVsOff=" << vsmDiff << '\n';
        EXPECT_EQ(vsmAllVsNear, 0u);
        EXPECT_GT(vsmDiff, 20u);
    }

    // Issue #2126: a morphing entity's main draw and shadow map must deform by the
    // same amount, while an unmorphed sibling sharing the same base MeshSource keeps
    // its rest shape in both. Seen from straight above, each caster's height can be
    // read twice from one frame: from the perspective reach of its drawn top edge,
    // and from the length of its shadow under a 45-degree sun.
    class PerEntityMorphShadowEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        static constexpr u32 kSize = 384;
        static constexpr f32 kCameraHeight = 14.0f;
        static constexpr f32 kCameraFovDeg = 50.0f;
        static constexpr f32 kRestHeight = 1.0f;
        static constexpr f32 kMorphRaise = 4.0f;
        static constexpr f32 kCasterHalfWidth = 0.5f;
        static constexpr f32 kMorpherZ = -2.2f;
        static constexpr f32 kSiblingZ = 2.2f;
        // The shadow bias shortens each shadow by about 0.14 m, and one pixel of the
        // drawn edge is up to 0.15 m of height. The morph raises the caster by 4 m.
        static constexpr f32 kHeightTolerance = 0.4f;

        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        [[nodiscard]] static f32 PixelsPerMetre()
        {
            return static_cast<f32>(kSize) / (2.0f * kCameraHeight * std::tan(glm::radians(kCameraFovDeg) * 0.5f));
        }

        // The pixel over a ground-plane point: +X is right, -Z is up, rows are bottom-up.
        [[nodiscard]] static glm::ivec2 GroundToPixel(f32 x, f32 z)
        {
            const f32 centre = static_cast<f32>(kSize) * 0.5f;
            return { static_cast<i32>(centre + x * PixelsPerMetre()), static_cast<i32>(centre - z * PixelsPerMetre()) };
        }

        [[nodiscard]] static glm::vec3 PixelAt(const Frame& frame, i32 x, i32 y)
        {
            const sizet i = (static_cast<sizet>(y) * frame.Width + static_cast<sizet>(x)) * 4u;
            return { frame.Pixels[i], frame.Pixels[i + 1u], frame.Pixels[i + 2u] };
        }

        [[nodiscard]] static f32 LumaAt(const Frame& frame, i32 x, i32 y)
        {
            return glm::dot(PixelAt(frame, x, y), glm::vec3(0.2126f, 0.7152f, 0.0722f));
        }

        // The casters are the only red surfaces, lit or shadowed.
        [[nodiscard]] static bool IsCaster(const Frame& frame, i32 x, i32 y)
        {
            const glm::vec3 c = PixelAt(frame, x, y);
            return c.r > 1.5f * c.g && c.r > 1.5f * c.b && c.r > 10.0f;
        }

        // The main draw's height: the caster's top outer edge, |centreZ| + half width from
        // the camera axis, projects onto the ground plane at edge * eye / (eye - height).
        // Zero when no caster is drawn.
        [[nodiscard]] static f32 DrawnHeight(const Frame& frame, f32 centreZ)
        {
            const i32 centre = static_cast<i32>(kSize / 2u);
            const i32 step = centreZ < 0.0f ? -1 : 1;
            i32 y = centreZ < 0.0f ? static_cast<i32>(kSize) - 1 : 0;
            while (y != centre && !IsCaster(frame, centre, y))
                y += step;
            if (y == centre)
                return 0.0f;
            const f32 reach = std::abs(static_cast<f32>(y) + 0.5f - static_cast<f32>(centre)) / PixelsPerMetre();
            return kCameraHeight * (1.0f - (std::abs(centreZ) + kCasterHalfWidth) / reach);
        }

        // The shadow map's height: under the 45-degree sun the unbroken shadow reaches
        // height metres past the caster's -X face. Zero when there is no shadow.
        [[nodiscard]] static f32 ShadowHeight(const Frame& frame, f32 centreZ)
        {
            const glm::ivec2 lit = GroundToPixel(3.0f, 0.0f);
            const f32 threshold = 0.6f * LumaAt(frame, lit.x, lit.y);
            const glm::ivec2 start = GroundToPixel(-1.0f, centreZ);
            i32 x = start.x;
            while (x >= 0 && LumaAt(frame, x, start.y) < threshold)
                --x;
            if (x == start.x)
                return 0.0f;
            return (static_cast<f32>(kSize) * 0.5f - static_cast<f32>(x + 1)) / PixelsPerMetre() - kCasterHalfWidth;
        }

        // Pixels that differ at all in the half of the frame that holds the sibling.
        [[nodiscard]] static u32 SiblingHalfChangedPixels(const Frame& a, const Frame& b)
        {
            u32 changed = 0;
            for (i32 y = 0; y < static_cast<i32>(kSize / 2u); ++y)
                for (i32 x = 0; x < static_cast<i32>(kSize); ++x)
                {
                    const glm::vec3 delta = glm::abs(PixelAt(a, x, y) - PixelAt(b, x, y));
                    if (std::max({ delta.r, delta.g, delta.b }) > 2.0f)
                        ++changed;
                }
            return changed;
        }

        void BuildScene() override
        {
            EnableRendering(kSize, kSize);
            auto& scene = GetScene();
            scene.SetGridVisible(false);
            scene.SetWorldAxisHelperVisible(false);
            scene.SetLightGizmosVisible(false);
            scene.SetCameraFrustumsVisible(false);

            Renderer3D::GetRendererSettings().Path = GetParam();
            Renderer3D::ApplyRendererSettings();

            Entity ground = scene.CreateEntity("Ground");
            ground.GetComponent<TransformComponent>().Translation = { 0.0f, -0.5f, 0.0f };
            ground.GetComponent<TransformComponent>().Scale = { 40.0f, 1.0f, 40.0f };
            RunInFrame([&]
                       { ground.AddComponent<MeshComponent>(MeshPrimitives::CreateCube()->GetMeshSource()); });

            Entity sun = scene.CreateEntity("Sun");
            auto& light = sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(-1.0f, -1.0f, 0.0f));
            light.m_Intensity = 3.5f;
            light.m_CastShadows = true;
        }

        Entity AddCaster(const char* name, const Ref<MeshSource>& mesh, f32 z)
        {
            Entity caster = GetScene().CreateEntity(name);
            caster.GetComponent<TransformComponent>().Translation = { 0.0f, 0.5f * kRestHeight, z };
            caster.AddComponent<MeshComponent>(mesh);
            caster.AddComponent<MaterialComponent>().m_Material.SetBaseColorFactor(glm::vec4(0.9f, 0.02f, 0.02f, 1.0f));
            return caster;
        }
    };

    TEST_P(PerEntityMorphShadowEvidence, ShadowAndMainDrawAgreeForTheMorphingEntityAndItsSibling)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string path = PathName(GetParam());

        Ref<MeshSource> sharedBase;
        RunInFrame([&]
                   {
            sharedBase = MeshPrimitives::CreateCube()->GetMeshSource();
            // An imported mesh carries a welded shadow index buffer; the primitive does not.
            MeshOptimization::GenerateShadowIndices(*sharedBase);
            const u32 vertexCount = static_cast<u32>(sharedBase->GetVertices().Num());
            MorphTarget tall("Tall", vertexCount);
            for (u32 i = 0; i < vertexCount; ++i)
            {
                if (sharedBase->GetVertices()[i].Position.y > 0.0f)
                    tall.Vertices[i].DeltaPosition = { 0.0f, kMorphRaise, 0.0f };
            }
            auto targets = Ref<MorphTargetSet>::Create();
            targets->AddTarget(tall);
            sharedBase->SetMorphTargets(targets); });
        ASSERT_TRUE(sharedBase && sharedBase->HasShadowIndices());

        Entity morpher = AddCaster("MorphingCaster", sharedBase, kMorpherZ);
        AddCaster("UnmorphedSibling", sharedBase, kSiblingZ);
        auto& morph = morpher.AddComponent<MorphTargetComponent>();

        EditorCamera camera(kCameraFovDeg, 1.0f, 0.1f, 100.0f);
        camera.SetViewportSize(static_cast<f32>(kSize), static_cast<f32>(kSize));
        camera.SetPose({ 0.0f, kCameraHeight, 0.0f }, 0.0f, glm::half_pi<f32>());

        const auto capture = [&](f32 weight, const char* feature, Frame& out)
        {
            ASSERT_TRUE(morph.SetWeight("Tall", weight));
            RunEditorFrames(camera, 4);
            ASSERT_TRUE(ReadbackComposite(out.Pixels, out.Width, out.Height));
            ASSERT_EQ(out.Width, kSize);
            ASSERT_EQ(out.Height, kSize);
            ASSERT_NO_FATAL_FAILURE(WriteCrowdFrame(out, feature, path));
        };
        Frame rest, morphed;
        ASSERT_NO_FATAL_FAILURE(capture(0.0f, "PerEntityMorphShadowOff", rest));
        ASSERT_NO_FATAL_FAILURE(capture(1.0f, "PerEntityMorphShadow", morphed));

        EXPECT_FALSE(sharedBase->IsMorphWritten()) << "the morph was written into the shared base";
        const Ref<MeshSource> surface = morph.ResolveSurface(sharedBase);
        ASSERT_NE(surface.Raw(), sharedBase.Raw());
        EXPECT_FALSE(surface->HasShadowIndices()) << "the overlay kept the base's welded shadow indices";

        const auto& gpuScene = Renderer3D::GetGPUScene();
        u32 overlays = 0;
        const u32 slots = gpuScene.GetInstanceSlotCount();
        for (u32 slot = 0; slot < slots; ++slot)
        {
            const auto* instance = gpuScene.GetLiveInstanceRecordBySlot(slot);
            if (!instance || instance->DeformedContentRevision == 0u)
                continue;
            const auto* geometry = gpuScene.GetLiveGeometryRecordBySlot(instance->GeometryIndex, instance->GeometryGeneration);
            ASSERT_NE(geometry, nullptr);
            EXPECT_NE(geometry->Flags & GPUSceneGeometryFlagDeformed, 0u);
            EXPECT_EQ(instance->Flags & GPUSceneInstanceFlagAnimated, 0u);
            EXPECT_EQ(instance->DeformedContentRevision, surface->GetMorphWriteRevision());
            ++overlays;
        }
        EXPECT_EQ(overlays, 1u) << "only the morphing cube has a deformed stream";

        const auto expectHeights = [&](const Frame& frame, const char* what, f32 z, f32 height)
        {
            const f32 drawn = DrawnHeight(frame, z);
            const f32 shadow = ShadowHeight(frame, z);
            std::cout << "[ MORPH_SHADOW ] " << path << ' ' << what << " expected=" << height
                      << " drawn=" << drawn << " shadow=" << shadow << '\n';
            EXPECT_NEAR(drawn, height, kHeightTolerance) << what << ": main draw";
            EXPECT_NEAR(shadow, height, kHeightTolerance) << what << ": shadow map";
            EXPECT_NEAR(drawn, shadow, kHeightTolerance) << what << ": main draw and shadow disagree";
        };
        expectHeights(rest, "morpher at weight 0", kMorpherZ, kRestHeight);
        expectHeights(rest, "sibling at weight 0", kSiblingZ, kRestHeight);
        expectHeights(morphed, "morpher at weight 1", kMorpherZ, kRestHeight + kMorphRaise);
        expectHeights(morphed, "sibling at weight 1", kSiblingZ, kRestHeight);
        EXPECT_EQ(SiblingHalfChangedPixels(rest, morphed), 0u) << "the unmorphed sibling changed when the other entity morphed";

        if (GetParam() == RenderingPath::Deferred)
        {
            ProjectIsolation::ScopedProjectRestore project;
            ASSERT_TRUE(ProjectIsolation::ScopedProjectRestore::MountTempProject(TempDir("project"), "MorphFallback"));
            const auto handle = AssetManager::AddMemoryOnlyAsset(sharedBase);
            ASSERT_NE(static_cast<u64>(handle), 0u);
            morpher.AddComponent<VirtualMeshComponent>().m_MeshSource = handle;
            struct RestoreVirtualGeometry
            {
                bool Enabled = Renderer3D::GetRendererSettings().VirtualGeometryEnabled;
                ~RestoreVirtualGeometry()
                {
                    Renderer3D::GetRendererSettings().VirtualGeometryEnabled = Enabled;
                    Renderer3D::ApplyRendererSettings();
                }
            } restore;
            Renderer3D::GetRendererSettings().VirtualGeometryEnabled = true;
            Renderer3D::ApplyRendererSettings();
            Frame fallback;
            ASSERT_NO_FATAL_FAILURE(capture(1.0f, "PerEntityMorphShadowVirtual", fallback));
            EXPECT_EQ(VirtualMeshRegistry::Get().GetSubmissionDiagnostics().MorphFallbacks, 1u);
            expectHeights(fallback, "virtual morpher", kMorpherZ, kRestHeight + kMorphRaise);
            expectHeights(fallback, "sibling beside virtual morpher", kSiblingZ, kRestHeight);
        }
    }

    INSTANTIATE_TEST_SUITE_P(
        AllPaths,
        PerEntityMorphShadowEvidence,
        ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
        [](const ::testing::TestParamInfo<RenderingPath>& info)
        { return PathName(info.param); });
} // namespace OloEngine::Tests
