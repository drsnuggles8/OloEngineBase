#include "OloEnginePCH.h"

// OLO_TEST_LAYER: L8
// =============================================================================
// GroomBindingVisualEvidenceTest — issue #1249, acceptance criteria 2 and 4.
//
// "Guides and rendered hairs follow bending limbs and facial morphs without
//  floating roots or gross coat collapse."
// "Editor binding preview, asset cooking and runtime attachment work on
//  short/long animal coats and human hair."
//
// Writes OloEditor/assets/tests/visual/GroomBinding[Off]_GL_<Path>[_<Angle>].png
// and, since #1427, GroomGpuDeformation[Off]_GL_<Path>_<Angle>.png: the same
// bent coat deformed by the vertex shader, and by the CPU rebuild it replaced
// ("Off", the reference).
//
// The filename carries the {backend} x {path} cell it covers, deliberately
// including the backend even though it is always GL here: a reader counting
// files then cannot mistake a complete set of OpenGL captures for a complete
// verification matrix. Every Vulkan cell is live-only — these fixtures need a
// real GL 4.6 context and skip without one — and is evidenced in the PR body.
//
// EVERY CAPTURE IS OF AN ANIMATED POSE, never a bind pose. A still bind-pose
// capture of this feature proves nothing whatsoever: an unbound groom and a
// correctly bound one are the SAME PICTURE at the bind pose, which is precisely
// why the A/B control here is not "strands off" but "binding off" — the same
// coat, the same camera, the same bent body, with the deformation switched off.
// A capture pair where the two frames match is a feature that did nothing.
//
// The contracts asserted beyond the PNGs are the ones that can be wrong while
// the picture still looks like fur:
//
//   1. A bent body MOVES the coat, on all three rendering paths. A path that
//      silently does not deform is invisible in a single-path capture.
//   2. The coat does not COLLAPSE: the deformed strand lengths are preserved,
//      measured from the CPU transforms the frame was actually built from.
//   3. The pass REPORTS the deformation (GroomRenderStats::GroomsDeformed), so
//      a frame that changed for some other reason cannot be mistaken for one
//      that deformed.
//   4. A refused binding is visible as a REFUSAL rather than as a bind-posed
//      coat with nothing said about it.
//
// THE BODY IS IN THE CAPTURES ON BOTH BACKENDS. It was missing from the GL ones
// until #1839 found why: the body is a MeshPrimitives sphere, built static
// before the fixture gives it a skeleton, and MeshSource::SetSkeleton did not
// invalidate that build, so GL drew it with no bone stream (every vertex
// collapsed) while Vulkan, which does not read those attributes, drew it posed.
// SetSkeleton now invalidates the build, BuildSkinnedBody's Build() lays the
// array out for skinning, and the fixture asserts the bone stream exists.
//
// The per-path assertion that carries weight is still
// GroomRenderStats::GroomsDeformed on each path, not a pixel difference between
// them; the files are named per path so an unrun cell is a missing file.
//
// Classification: L8 / golden image (full GL pipeline + RGBA8 readback + PNG).
// =============================================================================

#include "../../TestOptions.h"

#include "RendererAttachedTest.h"
#include "TestTempDir.h"
#include "TestRenderBackend.h"
#include "../../TestAsyncLoadHooks.h"

#include "OloEngine/Animation/AnimatedMeshComponents.h"
#include "OloEngine/Animation/MorphTargets/MorphTargetComponents.h"
#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomBinding.h"
#include "OloEngine/Groom/GroomBindingBuilder.h"
#include "OloEngine/Groom/GroomBindingCooker.h"
#include "OloEngine/Groom/GroomBuilder.h"
#include "OloEngine/Groom/GroomCoatShadow.h"
#include "OloEngine/Groom/GroomCooker.h"
#include "OloEngine/Groom/GroomDeformation.h"
#include "OloEngine/Groom/GroomFibreScattering.h"
#include "OloEngine/Groom/GroomSurfaceFrame.h"
#include "OloEngine/Groom/GroomVisibility.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Benchmark/BenchmarkCapture.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Passes/GroomRenderPass.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <glad/gl.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <gtest/gtest.h>

#include <optional>
#include <stb_image/stb_image_write.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <semaphore>
#include <string>
#include <thread>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kWidth = 1280;
        constexpr u32 kHeight = 720;

        // A moved-coat pixel is one that differs noticeably between the bound
        // and unbound frames of the SAME bent body. 12/255 per channel is well
        // above dithering and well below the dimmest point of the ramp — the
        // same floor GroomStrandVisualEvidenceTest uses, on purpose: two
        // neighbouring evidence tests that disagree about what "changed" means
        // are two tests nobody can compare.
        constexpr int kMovedPixelThreshold = 12;

        [[nodiscard]] u32 CountDifferingPixels(const std::vector<u8>& frame, const std::vector<u8>& baseline)
        {
            // Two frames of different sizes are not "0 pixels apart": one of the
            // captures failed or changed size, and every caller that expects a
            // small count would pass on it. Say so.
            if (frame.size() != baseline.size())
            {
                ADD_FAILURE() << "CountDifferingPixels: the frames are " << frame.size() << " and " << baseline.size()
                              << " bytes; a capture failed or changed size, and the count below means nothing";
                return 0;
            }
            u32 differing = 0;
            for (sizet i = 0; i + 3 < frame.size(); i += 4)
            {
                const int dr = std::abs(static_cast<int>(frame[i]) - static_cast<int>(baseline[i]));
                const int dg = std::abs(static_cast<int>(frame[i + 1]) - static_cast<int>(baseline[i + 1]));
                const int db = std::abs(static_cast<int>(frame[i + 2]) - static_cast<int>(baseline[i + 2]));
                if (dr > kMovedPixelThreshold || dg > kMovedPixelThreshold || db > kMovedPixelThreshold)
                {
                    ++differing;
                }
            }
            return differing;
        }

        [[nodiscard]] f64 MeanLuminance(const std::vector<u8>& frame)
        {
            if (frame.empty())
            {
                return 0.0;
            }
            f64 sum = 0.0;
            sizet count = 0;
            for (sizet i = 0; i + 3 < frame.size(); i += 4)
            {
                sum += (0.2126 * frame[i] + 0.7152 * frame[i + 1] + 0.0722 * frame[i + 2]) / 255.0;
                ++count;
            }
            return count ? sum / static_cast<f64>(count) : 0.0;
        }

        // The three coat types criterion 4 names, as authoring parameters. They
        // differ in the two things that actually change how a binding behaves —
        // how LONG a strand is (a long coat has more to swing) and how DENSE the
        // roots are (a scalp packs them into a small patch) — rather than in
        // cosmetic detail that would make three captures of the same thing.
        struct CoatKind
        {
            const char* Name;
            u32 Strands;
            u32 Points;
            f32 Length;
            f32 Width;
            f32 Coverage; ///< fraction of the sphere the roots occupy, from the top
        };

        constexpr CoatKind kShortAnimalCoat{ "ShortCoat", 3000u, 5u, 0.28f, 0.010f, 1.0f };
        constexpr CoatKind kLongAnimalCoat{ "LongCoat", 2200u, 10u, 1.30f, 0.012f, 1.0f };
        constexpr CoatKind kHumanHair{ "HumanHair", 3600u, 12u, 1.05f, 0.008f, 0.42f };
    } // namespace

    class GroomBindingVisualEvidenceTest : public RendererAttachedTest
    {
      public:
        Entity m_BodyEntity;
        Entity m_GroomEntity;
        Ref<Skeleton> m_Skeleton;
        Ref<MeshSource> m_BodySurface;
        Ref<GroomAsset> m_Groom;
        Ref<GroomBindingAsset> m_Binding;
        AssetHandle m_GroomHandle = 0;
        AssetHandle m_BindingHandle = 0;

        void BuildScene() override
        {
            if (!Project::GetActive() || !Project::HasAssetManager())
            {
                std::error_code ec;
                const fs::path projectDir = TempDir("project");
                fs::create_directories(projectDir / "Assets", ec);
                ASSERT_FALSE(ec) << "failed to create temp project dir";
                {
                    std::ofstream proj(projectDir / "Evidence.oloproj");
                    proj << "Project:\n"
                            "  Name: GroomBindingEvidence\n"
                            "  StartScene: \"\"\n"
                            "  AssetDirectory: \"Assets\"\n"
                            "  ScriptModulePath: \"\"\n";
                }
                ASSERT_TRUE(Project::Load(projectDir / "Evidence.oloproj"));
                auto assetManager = Ref<EditorAssetManager>::Create();
                assetManager->Initialize(false);
                Project::SetAssetManager(assetManager);
            }

            EnableRendering(kWidth, kHeight);
            Scene& scene = GetScene();

            auto& rendererSettings = Renderer3D::GetRendererSettings();
            // The strand pass is not a gizmo and draws regardless, but the grid
            // and the axis helper would clutter a capture whose whole subject is
            // where a silhouette moved to.
            rendererSettings.EditorDebugDrawsEnabled = true;
            rendererSettings.ShowComponentGizmos = false;
            rendererSettings.ShowGrid = false;
            rendererSettings.ShowWorldAxisHelper = false;

            {
                Entity light = scene.CreateEntity("Sun");
                auto& tc = light.GetComponent<TransformComponent>();
                tc.Translation = glm::vec3(0.0f, 6.0f, 4.0f);
                auto& dl = light.AddComponent<DirectionalLightComponent>();
                dl.m_Direction = glm::normalize(glm::vec3(-0.35f, -0.7f, -0.6f));
                dl.m_Color = glm::vec3(1.0f, 0.97f, 0.93f);
                dl.m_Intensity = 3.0f;
            }

            BuildSkinnedBody(scene);
            // HasFatalFailure, not just the null checks: an ASSERT_ inside
            // BuildSkinnedBody returns from THAT function only, so without this
            // the next line would call GetUUID() on a default-constructed
            // entity and the whole suite would die with an access violation
            // inside SetUp — which is what it did.
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            ASSERT_TRUE(m_BodySurface);
            ASSERT_TRUE(m_Skeleton);
            ASSERT_TRUE(m_BodyEntity);

            InstallCoat(kShortAnimalCoat);
        }

        // A sphere rigged as a HINGE: everything above y = 0 belongs to bone 1
        // and everything below to bone 0, with no blend band.
        //
        // A hard split rather than a smooth one, deliberately. What this test is
        // about is whether a strand goes where the triangle under it went; a
        // smooth blend would make the expected silhouette the output of the
        // blend, and a capture of that answers a question about interpolation
        // instead.
        void BuildSkinnedBody(Scene& scene)
        {
            Ref<Mesh> mesh = MeshPrimitives::CreateSphere();
            ASSERT_TRUE(mesh);
            m_BodySurface = mesh->GetMeshSource();
            ASSERT_TRUE(m_BodySurface);

            m_Skeleton = Ref<Skeleton>::Create();
            m_Skeleton->m_BoneNames = { "root", "upper" };
            m_Skeleton->m_ParentIndices = { -1, 0 };
            m_Skeleton->m_FinalBoneMatrices = { glm::mat4(1.0f), glm::mat4(1.0f) };
            m_Skeleton->m_PrevFinalBoneMatrices = { glm::mat4(1.0f), glm::mat4(1.0f) };
            m_BodySurface->SetSkeleton(m_Skeleton);

            auto& influences = m_BodySurface->GetBoneInfluences();
            const auto& vertices = m_BodySurface->GetVertices();
            // RESIZED, not asserted equal. MeshPrimitives::CreateSphere hands
            // back a source whose influence array is 512 entries for 510
            // vertices — the constructor pre-allocates to the vertex count and
            // the generator then de-duplicates without resizing it. That is a
            // wart in the PRIMITIVE path rather than in this feature, but it
            // matters here: Scene::MakeGroomSkinningView treats a partial
            // influence stream as ABSENT (the rule MeshSource::HasLightmapUVs
            // states for its own parallel stream), so an un-resized array would
            // make this fixture silently unskinned and every "the coat followed
            // the body" assertion below would be measuring nothing.
            influences.SetNum(vertices.Num());
            for (i32 i = 0; i < vertices.Num(); ++i)
            {
                BoneInfluence influence;
                influence.m_BoneIDs[0] = vertices[i].Position.y > 0.0f ? 1u : 0u;
                influence.m_Weights[0] = 1.0f;
                influences[i] = influence;
            }
            ASSERT_EQ(influences.Num(), vertices.Num());

            // Rebuilt, because MeshPrimitives::CreateSphere built this
            // source's GPU buffers static, before it had a skeleton or the
            // influences above. SetSkeleton invalidated that build, so this lays
            // the vertex array out for skinning. Before it did, the rebuild
            // returned early and GL drew the body with no bone stream at all.
            m_BodySurface->Build();
            ASSERT_TRUE(m_BodySurface->IsBuilt());
            ASSERT_TRUE(m_BodySurface->GetBoneInfluenceBuffer())
                << "the body was rebuilt without its bone stream: GL draws it collapsed";

            m_BodyEntity = scene.CreateEntity("Body");
            m_BodyEntity.GetComponent<TransformComponent>().Scale = glm::vec3(0.98f);
            auto& mc = m_BodyEntity.AddComponent<MeshComponent>();
            mc.m_MeshSource = m_BodySurface;
            auto& mat = m_BodyEntity.AddComponent<MaterialComponent>();
            mat.m_Material.SetBaseColorFactor(glm::vec4(0.10f, 0.09f, 0.09f, 1.0f));
            m_BodyEntity.AddComponent<SkeletonComponent>(m_Skeleton);
        }

        // Builds the coat, cooks a binding for it against the body's BIND POSE,
        // and installs both. Cooking rather than binding in memory is the
        // `{loose, cooked}` asset cell: every capture in this file is of a coat
        // that went to disk and came back.
        void InstallCoat(const CoatKind& kind)
        {
            Scene& scene = GetScene();
            if (m_GroomEntity)
            {
                scene.DestroyEntity(m_GroomEntity);
                m_GroomEntity = {};
            }

            m_GroomEntity = CreateCoatEntity(kind, "Groom", m_Groom, m_Binding, m_GroomHandle, m_BindingHandle);
        }

        // A coat of `kind` on the body, worn by a new entity `name`: built,
        // cooked against the bind pose, registered, and bound. InstallCoat's
        // coat is one; a test that needs a second ASSET on the body makes
        // another (#1594).
        Entity CreateCoatEntity(const CoatKind& kind, const std::string& name, Ref<GroomAsset>& outGroom,
                                Ref<GroomBindingAsset>& outBinding, AssetHandle& outGroomHandle,
                                AssetHandle& outBindingHandle)
        {
            Entity created;
            CreateCoatEntityInto(kind, name, outGroom, outBinding, outGroomHandle, outBindingHandle, created);
            return created;
        }

        void CreateCoatEntityInto(const CoatKind& kind, const std::string& name, Ref<GroomAsset>& outGroom,
                                  Ref<GroomBindingAsset>& outBinding, AssetHandle& outGroomHandle,
                                  AssetHandle& outBindingHandle, Entity& outEntity)
        {
            Scene& scene = GetScene();
            outGroom = BuildCoat(kind);
            ASSERT_TRUE(outGroom);

            std::vector<u8> bytes;
            GroomBindingBuildStats buildStats;
            std::string reason;
            Ref<GroomBindingAsset> cooked;
            ASSERT_TRUE(GroomBindingCooker::CookPair(*outGroom, BodyView(), "EvidenceBody",
                                                     GroomBindingBuildSettings{}, bytes, cooked, buildStats, reason))
                << reason;
            ASSERT_TRUE(cooked);
            std::printf("[groom-binding] %-10s  %u roots (%u exact / %u clamped / %u distant), max rest %.4f, "
                        "%zu cooked bytes\n",
                        kind.Name, buildStats.RootsBound, buildStats.RootsExact, buildStats.RootsClamped,
                        buildStats.RootsDistant, static_cast<f64>(buildStats.MaxRestDistance), bytes.size());
            EXPECT_EQ(buildStats.RootsDistant, 0u) << kind.Name << ": a coat authored on the body must bind to it";

            // Through the BYTES, so the assets under every capture below are the
            // cooked ones rather than the in-memory build.
            Ref<GroomBindingAsset> loaded;
            ASSERT_TRUE(GroomBindingSerializer::DecodeFromBytes(bytes.data(), bytes.size(), loaded, reason))
                << reason;
            outBinding = loaded;

            outGroomHandle = AssetManager::AddMemoryOnlyAsset<GroomAsset>(outGroom);
            outBindingHandle = AssetManager::AddMemoryOnlyAsset<GroomBindingAsset>(outBinding);
            ASSERT_NE(static_cast<u64>(outGroomHandle), 0u);
            ASSERT_NE(static_cast<u64>(outBindingHandle), 0u);

            outEntity = scene.CreateEntity(name);
            auto& groomComponent = outEntity.AddComponent<GroomComponent>();
            groomComponent.m_Groom = outGroomHandle;
            groomComponent.m_ShowPreview = false;
            groomComponent.m_RenderStrands = true;
            groomComponent.m_MaxRenderStrands = kind.Strands;
            groomComponent.m_WidthScale = 1.0f;
            groomComponent.m_CompositionMode = static_cast<u8>(GroomCompositionMode::OpaqueRibbon);
            groomComponent.m_StrandColor = glm::vec3(0.72f, 0.60f, 0.46f);

            auto& binding = outEntity.AddComponent<GroomBindingComponent>();
            binding.m_Binding = outBindingHandle;
            binding.m_TargetEntity = m_BodyEntity.GetUUID();
            binding.m_Enabled = true;
        }

        [[nodiscard]] GroomSurfaceView BodyView() const
        {
            GroomSurfaceView view;
            const auto& vertices = m_BodySurface->GetVertices();
            const auto& indices = m_BodySurface->GetIndices();
            view.PositionData = reinterpret_cast<const std::byte*>(vertices.GetData());
            view.PositionStride = static_cast<u32>(sizeof(Vertex));
            view.VertexCount = static_cast<u32>(vertices.Num());
            view.Indices = indices.GetData();
            view.IndexCount = static_cast<u32>(indices.Num());
            view.BoneCount = static_cast<u32>(m_Skeleton->m_FinalBoneMatrices.size());
            // The same identity Scene derives, restated here because the whole
            // point of the signature is that two places agree about it.
            u64 hash = 1469598103934665603ull;
            for (const auto& name : m_Skeleton->m_BoneNames)
            {
                for (const char c : name)
                {
                    hash ^= static_cast<u64>(static_cast<unsigned char>(c));
                    hash *= 1099511628211ull;
                }
                hash ^= 0xFFull;
                hash *= 1099511628211ull;
            }
            view.SkeletonNameHash = hash;
            return view;
        }

        // A coat on the upper hemisphere, rooted ON the sphere and sweeping out
        // and down under its own weight. `Coverage` narrows the patch for the
        // human-hair case, which is a scalp rather than a pelt.
        static Ref<GroomAsset> BuildCoat(const CoatKind& kind)
        {
            GroomBuilder builder;
            std::string reason;
            u16 group = 0;
            EXPECT_TRUE(builder.AddGroup("coat", group, reason)) << reason;

            constexpr f32 kRadius = 1.0f;
            constexpr f32 kGoldenAngle = 2.39996323f;

            for (u32 s = 0; s < kind.Strands; ++s)
            {
                const f32 t = (static_cast<f32>(s) + 0.5f) / static_cast<f32>(kind.Strands);
                // cosTheta near 1 is the pole; narrowing the range toward it is
                // what makes a scalp out of a pelt.
                const f32 cosTheta = 1.0f - (t * kind.Coverage);
                const f32 sinTheta = std::sqrt(std::max(0.0f, 1.0f - (cosTheta * cosTheta)));
                const f32 phi = kGoldenAngle * static_cast<f32>(s);
                const glm::vec3 normal(sinTheta * std::cos(phi), cosTheta, sinTheta * std::sin(phi));
                const glm::vec3 root = normal * kRadius;

                std::vector<glm::vec3> points;
                std::vector<f32> widths;
                points.reserve(kind.Points);
                widths.reserve(kind.Points);
                for (u32 p = 0; p < kind.Points; ++p)
                {
                    const f32 along = static_cast<f32>(p) / static_cast<f32>(kind.Points - 1u);
                    glm::vec3 point = root + (normal * (kind.Length * along));
                    point.y -= kind.Length * 0.75f * along * along; // droop
                    points.push_back(point);
                    widths.push_back(kind.Width * (1.0f - (0.8f * along)));
                }

                GroomCurveInput input;
                input.Points = points;
                input.Widths = widths;
                input.RootUV = { std::fmod(phi / (2.0f * 3.14159265f), 1.0f), t };
                input.GroupId = group;
                input.IsGuide = (s % 25u) == 0;
                EXPECT_TRUE(builder.AddCurve(input, reason)) << reason;
            }

            builder.SetName(kind.Name);
            Ref<GroomAsset> groom = builder.Build(reason);
            EXPECT_TRUE(groom) << reason;
            if (groom)
            {
                EXPECT_TRUE(GroomCooker::Canonicalize(*groom, reason)) << reason;
            }
            return groom;
        }

        // Drives the shared deformation output directly: this fixture has no
        // animation clip, and what the binding consumes is the PALETTE, so
        // writing it is exercising the real seam rather than a stand-in.
        void SetBodyPose(f32 degrees)
        {
            const glm::vec3 hinge{ 0.0f, 0.0f, 0.0f };
            glm::mat4 bend = glm::translate(glm::mat4(1.0f), hinge);
            bend = glm::rotate(bend, glm::radians(degrees), glm::vec3(0.0f, 0.0f, 1.0f));
            bend = glm::translate(bend, -hinge);
            m_Skeleton->m_FinalBoneMatrices = { glm::mat4(1.0f), bend };
            m_Skeleton->m_PrevFinalBoneMatrices = m_Skeleton->m_FinalBoneMatrices;
        }

        void SetBindingEnabled(bool enabled)
        {
            m_GroomEntity.GetComponent<GroomBindingComponent>().m_Enabled = enabled;
        }

        // `inFlight` captures without waiting for a coat's next tier (#1839):
        // for a test that photographs the coat while it waits.
        void Capture(const std::string& saveAs, const glm::vec3& position, f32 yaw, f32 pitch,
                     std::vector<u8>& outPixels, bool inFlight = false)
        {
            EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose(position, yaw, pitch);

            if (inFlight)
            {
                RunEditorFramesOn(GetScene(), camera, 2);
            }
            else
            {
                RunEditorFrames(camera, 2);
            }

            auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            if (!fb)
            {
                fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::ToneMapColor);
            }
            if (!fb)
            {
                fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            }
            ASSERT_TRUE(fb) << "No composited framebuffer for '" << saveAs << "'";

            ReadbackRgba8(fb->GetColorAttachmentHandle(0), kWidth, kHeight, outPixels);
            ASSERT_EQ(outPixels.size(), static_cast<sizet>(kWidth) * kHeight * 4u);

            {
                const sizet rowBytes = static_cast<sizet>(kWidth) * 4u;
                std::vector<u8> tmp(rowBytes);
                for (u32 y = 0; y < kHeight / 2u; ++y)
                {
                    u8* top = outPixels.data() + (static_cast<sizet>(y) * rowBytes);
                    u8* bot = outPixels.data() + (static_cast<sizet>(kHeight - 1u - y) * rowBytes);
                    std::memcpy(tmp.data(), top, rowBytes);
                    std::memcpy(top, bot, rowBytes);
                    std::memcpy(bot, tmp.data(), rowBytes);
                }
            }

            if (!saveAs.empty())
            {
                WriteEvidence(saveAs, outPixels);
            }
        }

        // EVIDENCE, not SSIM goldens. What is asserted is the contract below;
        // the PNGs exist so a reviewer can look at what the numbers describe.
        // Always writes, never compares.
        static void WriteEvidence(const std::string& name, const std::vector<u8>& pixels)
        {
            const fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            ASSERT_FALSE(ec) << "Failed to create evidence dir '" << dir.string() << "': " << ec.message();
            const std::string path = (dir / (name + ".png")).string();
            const int wrote = ::stbi_write_png(path.c_str(), static_cast<int>(kWidth), static_cast<int>(kHeight), 4,
                                               pixels.data(), static_cast<int>(kWidth) * 4);
            ASSERT_NE(wrote, 0) << "stbi_write_png failed to write '" << path << "'";
        }

        // The CPU half of the same frame: the deformed strand lengths, measured
        // from the transforms the renderer used. A picture cannot tell a coat
        // that followed the body from one that stretched to follow it, and this
        // can.
        [[nodiscard]] f32 WorstRelativeLengthError()
        {
            GroomDeformationInputs inputs;
            inputs.Surface = BodyView();

            GroomSkinningView skinning;
            const auto& influences = m_BodySurface->GetBoneInfluences();
            const auto* base = reinterpret_cast<const std::byte*>(influences.GetData());
            skinning.BoneIds = reinterpret_cast<const u32*>(base + offsetof(BoneInfluence, m_BoneIDs));
            skinning.Weights = reinterpret_cast<const f32*>(base + offsetof(BoneInfluence, m_Weights));
            skinning.Stride = static_cast<u32>(sizeof(BoneInfluence));
            skinning.VertexCount = static_cast<u32>(influences.Num());
            skinning.Palette = { m_Skeleton->m_FinalBoneMatrices.data(), m_Skeleton->m_FinalBoneMatrices.size() };
            skinning.PrevPalette = { m_Skeleton->m_PrevFinalBoneMatrices.data(),
                                     m_Skeleton->m_PrevFinalBoneMatrices.size() };
            skinning.HasPreviousPose = true;
            inputs.Skinning = skinning;
            inputs.HasHistory = true;

            TArray<GroomRootTransform> transforms;
            (void)EvaluateGroomRootTransforms(*m_Groom, *m_Binding, inputs, std::nullopt, transforms);

            const auto& authored = m_Groom->GetPoints();
            f32 worst = 0.0f;
            for (u32 curve = 0; curve < m_Groom->GetCurveCount(); ++curve)
            {
                const GroomRootBinding& record = m_Binding->GetRoot(curve);
                const GroomRootTransform& transform = transforms[curve];
                const u32 first = m_Groom->GetCurveFirstPoint(curve);
                const u32 count = m_Groom->GetCurvePointCount(curve);

                f32 authoredLength = 0.0f;
                f32 deformedLength = 0.0f;
                for (u32 i = 0; i + 1u < count; ++i)
                {
                    authoredLength += glm::length(authored[first + i + 1u] - authored[first + i]);
                    const glm::vec3 a =
                        ApplyGroomRootTransform(record, transform, authored[first + i], false);
                    const glm::vec3 b =
                        ApplyGroomRootTransform(record, transform, authored[first + i + 1u], false);
                    deformedLength += glm::length(b - a);
                }
                if (authoredLength > 0.0f)
                {
                    worst = std::max(worst, std::abs((deformedLength / authoredLength) - 1.0f));
                }
            }
            return worst;
        }

        [[nodiscard]] const GroomRenderStats& PassStats() const
        {
            const auto* groomPass = Renderer3D::GetGroomRenderPass();
            EXPECT_NE(groomPass, nullptr);
            static const GroomRenderStats kEmpty{};
            return groomPass != nullptr ? groomPass->GetStats() : kEmpty;
        }
    };

    // ── Criterion 2: a bent body moves the coat, on every path ─────────────

    TEST_F(GroomBindingVisualEvidenceTest, ABentBodyMovesTheCoatOnEveryRenderingPath)
    {
        struct PathCase
        {
            const char* Name;
            RenderingPath Path;
        };
        const std::array<PathCase, 3> paths = { {
            { "Forward", RenderingPath::Forward },
            { "ForwardPlus", RenderingPath::ForwardPlus },
            { "Deferred", RenderingPath::Deferred },
        } };

        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };

        for (const PathCase& pathCase : paths)
        {
            Renderer3D::GetRendererSettings().Path = pathCase.Path;
            Renderer3D::ApplyRendererSettings();

            // THE BODY IS BENT IN BOTH FRAMES. The A/B is the BINDING, not the
            // pose and not the strands: an unbound coat and a bound one are the
            // same picture at the bind pose, so a capture pair taken there
            // would pass while the feature did nothing at all.
            SetBodyPose(55.0f);

            SetBindingEnabled(false);
            std::vector<u8> unbound;
            Capture(std::string("GroomBindingOff_GL_") + pathCase.Name, eye, 0.0f, 0.10f, unbound);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            const GroomRenderStats unboundStats = PassStats();
            EXPECT_EQ(unboundStats.GroomsDeformed, 0u)
                << pathCase.Name << ": the control frame reported a deformation, so it is not a control";

            SetBindingEnabled(true);
            std::vector<u8> bound;
            Capture(std::string("GroomBinding_GL_") + pathCase.Name, eye, 0.0f, 0.10f, bound);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            const GroomRenderStats boundStats = PassStats();

            EXPECT_GT(MeanLuminance(bound), 0.02)
                << pathCase.Name << ": the frame is (near-)black, so nothing below is evidence of anything";

            const u32 differing = CountDifferingPixels(bound, unbound);
            std::printf("[groom-binding] path %-11s  %u px moved, %u grooms deformed, %u roots, %u held at rest\n",
                        pathCase.Name, differing, boundStats.GroomsDeformed, boundStats.RootsDeformed,
                        boundStats.RootsHeldAtRest);

            EXPECT_EQ(boundStats.GroomsDeformed, 1u)
                << pathCase.Name << ": the pass did not report deforming the groom, so whatever moved was not this";
            EXPECT_EQ(boundStats.GroomsBindingRefused, 0u) << pathCase.Name << ": the binding was refused";
            EXPECT_GT(boundStats.RootsDeformed, 0u) << pathCase.Name;
            EXPECT_EQ(boundStats.RootsHeldAtRest, 0u)
                << pathCase.Name << ": roots were held at rest, so part of the coat is not following the body";

            // 2000 pixels of a 921 600-pixel frame is well under a per-cent and
            // far above any tone-map wobble. A path where the deformation
            // silently did nothing scores zero here.
            EXPECT_GT(differing, 2000u)
                << pathCase.Name << ": binding the coat to a bent body changed almost nothing on screen";
        }
    }

    // ── Criterion 2: no gross coat collapse, measured not eyeballed ────────

    TEST_F(GroomBindingVisualEvidenceTest, TheCoatKeepsItsLengthThroughEveryPoseItIsCapturedIn)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBindingEnabled(true);

        const glm::vec3 front{ 0.0f, 0.9f, 4.6f };
        const glm::vec3 side{ 4.4f, 0.9f, 0.6f };

        for (const f32 degrees : { 0.0f, 30.0f, 55.0f, 85.0f })
        {
            SetBodyPose(degrees);

            const f32 worst = WorstRelativeLengthError();
            std::printf("[groom-binding] pose %5.1f deg  worst strand length error %.6f\n",
                        static_cast<f64>(degrees), static_cast<f64>(worst));
            // A rigid root transfer preserves length exactly; the tolerance is
            // float noise through a quaternion, nothing else. A collapse shows
            // up here as a number that grows with the angle.
            EXPECT_LT(worst, 1.0e-3f) << "the coat collapsed at " << degrees << " degrees";
        }

        // Two angles at the working pose, because a coat can look right head-on
        // and be sliding around the body in profile.
        SetBodyPose(55.0f);
        std::vector<u8> pixels;
        Capture("GroomBinding_GL_Forward_Front", front, 0.0f, 0.10f, pixels);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }
        Capture("GroomBinding_GL_Forward_Side", side, -1.44f, 0.10f, pixels);
    }

    // ── Criterion 4: short coat, long coat, human hair ─────────────────────

    TEST_F(GroomBindingVisualEvidenceTest, EveryCoatTypeTheCriteriaNameBindsAndDeforms)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();

        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };

        for (const CoatKind& kind : { kShortAnimalCoat, kLongAnimalCoat, kHumanHair })
        {
            InstallCoat(kind);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            SetBodyPose(55.0f);

            SetBindingEnabled(false);
            std::vector<u8> unbound;
            Capture(std::string("GroomBindingOff_GL_Forward_") + kind.Name, eye, 0.0f, 0.10f, unbound);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }

            SetBindingEnabled(true);
            std::vector<u8> bound;
            Capture(std::string("GroomBinding_GL_Forward_") + kind.Name, eye, 0.0f, 0.10f, bound);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }

            const GroomRenderStats stats = PassStats();
            const u32 differing = CountDifferingPixels(bound, unbound);
            const f32 worst = WorstRelativeLengthError();
            std::printf("[groom-binding] coat %-10s  %u px moved, %u roots deformed, worst length error %.6f\n",
                        kind.Name, differing, stats.RootsDeformed, static_cast<f64>(worst));

            EXPECT_EQ(stats.GroomsDeformed, 1u) << kind.Name;
            EXPECT_EQ(stats.GroomsBindingRefused, 0u) << kind.Name;
            EXPECT_GT(differing, 1000u) << kind.Name << ": this coat did not follow the body";
            EXPECT_LT(worst, 1.0e-3f) << kind.Name << ": this coat collapsed";
        }
    }

    // ── #1427: the GPU-deformed coat is the CPU-deformed coat ──────────────
    //
    // Since #1427 a bound coat is moved by the strand vertex shader from a
    // stream built once and a per-frame buffer; the CPU rebuild it replaced is
    // kept behind RendererSettings::GroomGpuDeformation as the reference. The
    // A/B here is that lever and nothing else: the same bent body, the same
    // coat, the same camera. The two frames must be the same picture — the
    // unit contract (GroomGpuDeformationTest) says the vertices agree exactly
    // on the CPU, and this is where the GPU is held to it.
    //
    // NEGATIVE CONTROL in every cell: the unbound coat on the same bent body,
    // which must differ from the GPU frame by thousands of pixels. Without it a
    // GPU path that drew nothing, or drew the bind pose, would "match" a CPU
    // frame that did the same.
    //
    // Writes GroomGpuDeformation[Off]_GL_<Path>_<Angle>.png: "Off" is the CPU
    // reference, so a missing file is an unrun cell.
    TEST_F(GroomBindingVisualEvidenceTest, TheGpuDeformedCoatIsTheCpuDeformedCoat)
    {
        struct PathCase
        {
            const char* Name;
            RenderingPath Path;
        };
        const std::array<PathCase, 3> paths = { {
            { "Forward", RenderingPath::Forward },
            { "ForwardPlus", RenderingPath::ForwardPlus },
            { "Deferred", RenderingPath::Deferred },
        } };
        struct Angle
        {
            const char* Name;
            glm::vec3 Eye;
            f32 Yaw;
            f32 Pitch;
        };
        // Front, a raking three-quarter view and the side the hinge lifts
        // toward: a deformation that is right from the front and wrong in depth
        // is invisible from one viewpoint.
        const std::array<Angle, 3> angles = { {
            { "Front", glm::vec3(0.0f, 0.9f, 4.6f), 0.0f, 0.10f },
            { "Oblique", glm::vec3(3.2f, 2.2f, 3.2f), -0.785f, 0.40f },
            { "Side", glm::vec3(-4.6f, 0.9f, 0.0f), 1.5708f, 0.10f },
        } };

        auto& settings = Renderer3D::GetRendererSettings();
        // Restored whatever happens below: the lever is process-wide and every
        // later test in this binary expects the shipped path.
        struct LeverGuard
        {
            RendererSettings& Settings;
            ~LeverGuard()
            {
                Settings.GroomGpuDeformation = true;
            }
        } guard{ settings };

        SetBodyPose(55.0f);
        for (const PathCase& pathCase : paths)
        {
            settings.Path = pathCase.Path;
            Renderer3D::ApplyRendererSettings();
            for (const Angle& angle : angles)
            {
                const std::string cell = std::string("_GL_") + pathCase.Name + "_" + angle.Name;

                SetBindingEnabled(false);
                std::vector<u8> unbound;
                Capture("", angle.Eye, angle.Yaw, angle.Pitch, unbound);
                SetBindingEnabled(true);

                settings.GroomGpuDeformation = false;
                std::vector<u8> cpu;
                Capture("GroomGpuDeformationOff" + cell, angle.Eye, angle.Yaw, angle.Pitch, cpu);
                if (::testing::Test::HasFatalFailure())
                {
                    return;
                }
                const GroomRenderStats cpuStats = PassStats();

                settings.GroomGpuDeformation = true;
                std::vector<u8> gpu;
                Capture("GroomGpuDeformation" + cell, angle.Eye, angle.Yaw, angle.Pitch, gpu);
                if (::testing::Test::HasFatalFailure())
                {
                    return;
                }
                const GroomRenderStats gpuStats = PassStats();

                const u32 moved = CountDifferingPixels(gpu, unbound);
                const u32 differing = CountDifferingPixels(gpu, cpu);
                std::printf("[groom-gpu-deformation] %-11s %-8s gpu-vs-cpu %u px, gpu-vs-unbound %u px, "
                            "uploaded %.2f MiB (cpu path %.2f MiB)\n",
                            pathCase.Name, angle.Name, differing, moved,
                            static_cast<f64>(gpuStats.DeformedUploadBytes) / (1024.0 * 1024.0),
                            static_cast<f64>(cpuStats.DeformedUploadBytes) / (1024.0 * 1024.0));

                // Each frame took the path it was asked for, so the comparison
                // is between the two paths and not two frames of one.
                EXPECT_EQ(cpuStats.GroomsDeformed, 1u) << cell;
                EXPECT_EQ(cpuStats.GroomsGpuDeformed, 0u) << cell << ": the reference frame was GPU-deformed";
                EXPECT_EQ(gpuStats.GroomsDeformed, 1u) << cell;
                EXPECT_EQ(gpuStats.GroomsGpuDeformed, 1u) << cell << ": the GPU frame fell back to the CPU path";
                EXPECT_LT(gpuStats.DeformedUploadBytes * 8u, cpuStats.DeformedUploadBytes)
                    << cell << ": the GPU path must send a fraction of what the CPU path re-uploads";

                EXPECT_GT(MeanLuminance(gpu), 0.02) << cell << ": the GPU frame is (near-)black";
                EXPECT_GT(moved, 1000u) << cell << ": the bent body did not move the GPU-deformed coat";
                // The same picture. Not zero, only because the two paths reach
                // a held-at-rest root by different rounding and the GPU's
                // quaternion rotate may contract differently from the CPU's; a
                // path that got a strand wrong moves a whole ribbon, hundreds of
                // pixels at this framing, and a coat that got its registration
                // wrong moves thousands.
                EXPECT_LT(differing, 64u) << cell << ": the GPU-deformed coat is not the CPU-deformed coat";
            }
        }
    }

    // #1427, criterion 4's three coat kinds on the GPU path: the long coat has
    // the most per-strand rotation to get wrong, the scalp the densest roots.
    TEST_F(GroomBindingVisualEvidenceTest, EveryCoatTypeIsTheSameCoatOnTheGpuPath)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        auto& settings = Renderer3D::GetRendererSettings();
        struct LeverGuard
        {
            RendererSettings& Settings;
            ~LeverGuard()
            {
                Settings.GroomGpuDeformation = true;
            }
        } guard{ settings };

        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };
        for (const CoatKind& kind : { kShortAnimalCoat, kLongAnimalCoat, kHumanHair })
        {
            InstallCoat(kind);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            SetBodyPose(55.0f);

            // The negative control, as in the per-path case: the unbound coat
            // on the same bent body. Two arms that both drew the bind pose
            // would otherwise "match".
            SetBindingEnabled(false);
            std::vector<u8> unbound;
            Capture("", eye, 0.0f, 0.10f, unbound);
            SetBindingEnabled(true);

            settings.GroomGpuDeformation = false;
            std::vector<u8> cpu;
            Capture(std::string("GroomGpuDeformationOff_GL_Forward_") + kind.Name, eye, 0.0f, 0.10f, cpu);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            const GroomRenderStats cpuStats = PassStats();
            settings.GroomGpuDeformation = true;
            std::vector<u8> gpu;
            Capture(std::string("GroomGpuDeformation_GL_Forward_") + kind.Name, eye, 0.0f, 0.10f, gpu);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
            const GroomRenderStats stats = PassStats();
            const u32 differing = CountDifferingPixels(gpu, cpu);
            const u32 moved = CountDifferingPixels(gpu, unbound);
            std::printf("[groom-gpu-deformation] coat %-10s gpu-vs-cpu %u px, gpu-vs-unbound %u px\n", kind.Name,
                        differing, moved);
            // Each arm took the path it was asked for.
            EXPECT_EQ(cpuStats.GroomsDeformed, 1u) << kind.Name;
            EXPECT_EQ(cpuStats.GroomsGpuDeformed, 0u) << kind.Name << ": the reference frame was GPU-deformed";
            EXPECT_EQ(stats.GroomsGpuDeformed, 1u) << kind.Name;
            EXPECT_GT(MeanLuminance(gpu), 0.02) << kind.Name;
            EXPECT_GT(moved, 1000u) << kind.Name << ": the bent body did not move the GPU-deformed coat";
            EXPECT_LT(differing, 64u) << kind.Name << ": the GPU-deformed coat is not the CPU-deformed coat";
        }
    }

    // #1427: a herd sharing one cooked coat holds ONE rest stream. Nothing in
    // the stream depends on which entity wears it — only the per-frame buffer
    // does — so a second entity with the same groom, budget, coat and binding
    // must add a frame buffer's bytes and not another copy of the stream.
    TEST_F(GroomBindingVisualEvidenceTest, EntitiesWearingOneCoatShareOneRestStream)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };

        std::vector<u8> one;
        Capture("", eye, 0.0f, 0.10f, one);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        const GroomRenderStats single = PassStats();
        const u64 singleBytes =
            single.Lod.BytesByRepresentation[static_cast<sizet>(GroomRepresentation::Strand)];
        ASSERT_EQ(single.GroomsGpuDeformed, 1u);
        ASSERT_GT(singleBytes, 0u);

        // The same coat on the same body, as a second entity.
        Entity twin = GetScene().CreateEntity("GroomTwin");
        twin.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
        twin.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());

        std::vector<u8> two;
        Capture("", eye, 0.0f, 0.10f, two);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        const GroomRenderStats pair = PassStats();
        const u64 pairBytes = pair.Lod.BytesByRepresentation[static_cast<sizet>(GroomRepresentation::Strand)];
        std::printf("[groom-gpu-deformation] one coat %.2f MiB resident, two entities wearing it %.2f MiB\n",
                    static_cast<f64>(singleBytes) / (1024.0 * 1024.0), static_cast<f64>(pairBytes) / (1024.0 * 1024.0));

        EXPECT_EQ(pair.GroomsGpuDeformed, 2u) << "both entities must be drawn on the GPU path";
        EXPECT_EQ(pair.StrandsDrawn, single.StrandsDrawn * 2u) << "both entities draw the whole coat";
        EXPECT_GT(pairBytes, singleBytes) << "the second entity's own frame buffer is resident too";
        // Unshared, the second entity would add a whole second stream and the
        // total would double; shared, it adds one frame buffer — a few percent.
        EXPECT_LT(pairBytes * 4u, singleBytes * 5u)
            << "the second entity rebuilt its own rest stream instead of sharing the first";

        GetScene().DestroyEntity(twin);
    }

    // ── #1533: what the pass holds, counted once, and nothing it need not ───
    //
    // The memory breakdown is WALKED from the cache, so it can be held to the
    // budget's aggregate row for row. These run the real pass on the bound coat:
    // a shared rest stream, per-entity frame buffers, a coat volume, the lazy
    // CPU pose -- each created, shared and released, with the totals checked
    // after every step.

    namespace
    {
        // Out of the cache with everything this scene is not drawing: the cache
        // is process-wide, so it can still hold an earlier test's coats. A
        // one-byte budget held past the retention window evicts every entry not
        // in use (the strand fixture's over-budget test does the same).
        template<typename RunFn>
        void EvictUnused(RunFn&& run)
        {
            const u64 previous = Renderer3D::SetGroomCacheBudgetBytes(1);
            run(66u);
            (void)Renderer3D::SetGroomCacheBudgetBytes(previous);
            run(2u);
        }
    } // namespace

    // #1591: an opened scene's bound coats are built a few a frame, not all in
    // its first frame -- 44 at once took the acceptance scene's load gigabytes
    // and seconds past what it holds afterwards. A coat waiting for its first
    // build is neither drawn nor cast, and is counted; a coat already on screen
    // is never held back.
    TEST_F(GroomBindingVisualEvidenceTest, ArrivingBoundCoatsAreBuiltAFewAFrameAndCounted)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        const auto run = [&](u32 frames)
        { RunEditorFrames(camera, frames); };

        EvictUnused(run);
        ASSERT_EQ(PassStats().GroomsGpuDeformed, 1u);
        ASSERT_EQ(PassStats().GroomsAwaitingBuild, 0u);

        // More wearers than one frame builds, arriving together as a scene's do.
        constexpr u32 kTwins = GroomRenderPass::kFirstBuildsPerFrame + 3u;
        std::vector<Entity> twins;
        for (u32 i = 0; i < kTwins; ++i)
        {
            Entity twin = GetScene().CreateEntity("GroomTwin" + std::to_string(i));
            twin.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
            twin.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());
            twins.push_back(twin);
        }

        run(1u);
        const GroomRenderStats first = PassStats();
        EXPECT_EQ(first.GroomsGpuDeformed, 1u + GroomRenderPass::kFirstBuildsPerFrame)
            << "the coat already drawn, plus one frame's allowance of arrivals";
        EXPECT_EQ(first.GroomsAwaitingBuild, kTwins - GroomRenderPass::kFirstBuildsPerFrame);
        EXPECT_EQ(first.GroomsAwaitingBudget, 0u) << "the default budget holds this coat";
        EXPECT_EQ(first.Memory.Entries, 1u + GroomRenderPass::kFirstBuildsPerFrame)
            << "a waiting coat must have built nothing";

        run(1u);
        const GroomRenderStats second = PassStats();
        EXPECT_EQ(second.GroomsGpuDeformed, 1u + kTwins) << "the rest arrive on the next frame";
        EXPECT_EQ(second.GroomsAwaitingBuild, 0u);
        EXPECT_EQ(second.Memory.RestStreams, 1u) << "staging must not split the shared stream";

        for (Entity twin : twins)
        {
            GetScene().DestroyEntity(twin);
        }
        twins.clear();

        // A wave no view asks for any more is not still arriving. A frame with
        // no coat requested starts no groom frame and leaves the stats as the
        // last one left them, so the editor reads GroomsAwaitingBuild only for a
        // frame that moved the tick; without that, a count left from the last
        // groom frame kept a scene-load wait waiting forever.
        for (u32 i = 0; i < kTwins; ++i)
        {
            Entity twin = GetScene().CreateEntity("GroomLateTwin" + std::to_string(i));
            twin.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
            twin.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());
            twins.push_back(twin);
        }
        run(1u);
        ASSERT_GT(PassStats().GroomsAwaitingBuild, 0u);
        m_GroomEntity.GetComponent<GroomComponent>().m_RenderStrands = false;
        for (Entity twin : twins)
        {
            twin.GetComponent<GroomComponent>().m_RenderStrands = false;
        }
        const GroomRenderPass* groomPass = Renderer3D::GetGroomRenderPass();
        ASSERT_NE(groomPass, nullptr);
        const u64 tickBefore = groomPass->GetFrameTick();
        run(1u);
        EXPECT_EQ(groomPass->GetFrameTick(), tickBefore)
            << "a frame with no coat requested moved the groom tick, so its stale awaiting count reads as current";
        m_GroomEntity.GetComponent<GroomComponent>().m_RenderStrands = true;
        for (Entity twin : twins)
        {
            GetScene().DestroyEntity(twin);
        }
    }

    // #1591: over its budget with every entry in use, the cache could only say
    // so. An arriving coat is held back instead while the cache holds an entry
    // nothing drew last frame -- that frame's eviction gives it back -- and is
    // built the frame after; with no such entry it is built at once, and the
    // budget warning, not a missing coat, reports the scene outgrowing it.
    TEST_F(GroomBindingVisualEvidenceTest, AnArrivingCoatWaitsForTheBudgetWhileEvictionCanMakeRoom)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        const auto run = [&](u32 frames)
        { RunEditorFrames(camera, frames); };
        EvictUnused(run);

        const auto addWearer = [this](const char* name)
        {
            Entity twin = GetScene().CreateEntity(name);
            twin.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
            twin.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());
            return twin;
        };
        Entity stays = addWearer("GroomStays");
        run(1u);
        ASSERT_EQ(PassStats().GroomsGpuDeformed, 2u);

        // The original wearer leaves the screen; the other keeps frames going,
        // so the original's entry is one nothing drew last frame.
        m_GroomEntity.GetComponent<GroomComponent>().m_RenderStrands = false;
        run(1u);
        ASSERT_EQ(PassStats().GroomsGpuDeformed, 1u);

        struct BudgetRestore
        {
            u64 Previous;
            ~BudgetRestore()
            {
                (void)Renderer3D::SetGroomCacheBudgetBytes(Previous);
            }
        } restore{ Renderer3D::SetGroomCacheBudgetBytes(1u) };
        Entity arrives = addWearer("GroomArrives");
        arrives.GetComponent<GroomComponent>().m_RenderStrands = true; // copied from the hidden wearer
        run(1u);
        const GroomRenderStats held = PassStats();
        EXPECT_EQ(held.GroomsGpuDeformed, 1u) << "the arriving coat was built over the budget";
        EXPECT_EQ(held.GroomsAwaitingBuild, 1u);
        EXPECT_EQ(held.GroomsAwaitingBudget, 1u);
        EXPECT_GT(held.CacheEvictions, 0u) << "the stale entry is what the frame gives back";

        run(1u);
        const GroomRenderStats built = PassStats();
        EXPECT_EQ(built.GroomsGpuDeformed, 2u) << "nothing left to evict: the coat is built, over budget";
        EXPECT_EQ(built.GroomsAwaitingBuild, 0u);
        EXPECT_GT(built.CacheOverBudgetBytes, 0u);

        m_GroomEntity.GetComponent<GroomComponent>().m_RenderStrands = true;
        GetScene().DestroyEntity(arrives);
        GetScene().DestroyEntity(stays);
    }

    TEST_F(GroomBindingVisualEvidenceTest, TheMemoryBreakdownIsTheCacheAndASharedStreamCountsOnce)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        const auto run = [&](u32 frames)
        { RunEditorFrames(camera, frames); };

        EvictUnused(run);
        const GroomRenderStats single = PassStats();
        const GroomRenderStats::MemoryBreakdown one = single.Memory;
        EXPECT_EQ(one.GpuBytes(), single.CachedBytes) << "the breakdown must be the aggregate";
        EXPECT_EQ(one.RestStreams, 1u);
        EXPECT_EQ(one.Entries, 1u);
        ASSERT_GT(one.StrandVertexBytes, 0u);
        ASSERT_GT(one.StrandIndexBytes, 0u);
        ASSERT_GT(one.DeformBufferBytes, 0u);
        EXPECT_EQ(one.CoatVolumeBytes, 0u) << "this coat asks for no self-shadow";
        EXPECT_EQ(one.CpuPoseSegmentBytes, 0u) << "nothing asked for a posed bake";

        Entity twin = GetScene().CreateEntity("GroomTwin");
        twin.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
        twin.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());
        run(2u);
        const GroomRenderStats pair = PassStats();
        const GroomRenderStats::MemoryBreakdown two = pair.Memory;
        std::printf("[groom-memory] one coat: %.2f MiB GPU (vertices %.2f, indices %.2f, casters %.2f, frame buffer "
                    "%.2f); two entities wearing it: %.2f MiB\n",
                    static_cast<f64>(one.GpuBytes()) / 1048576.0, static_cast<f64>(one.StrandVertexBytes) / 1048576.0,
                    static_cast<f64>(one.StrandIndexBytes) / 1048576.0, static_cast<f64>(one.CasterIndexBytes) / 1048576.0,
                    static_cast<f64>(one.DeformBufferBytes) / 1048576.0, static_cast<f64>(two.GpuBytes()) / 1048576.0);
        EXPECT_EQ(two.GpuBytes(), pair.CachedBytes);
        EXPECT_EQ(two.RestStreams, 1u) << "the twin draws the same rest stream";
        EXPECT_EQ(two.Entries, 2u);
        EXPECT_EQ(two.StrandVertexBytes, one.StrandVertexBytes) << "a shared stream is one allocation";
        EXPECT_EQ(two.StrandIndexBytes, one.StrandIndexBytes);
        EXPECT_EQ(two.CasterIndexBytes, one.CasterIndexBytes);
        EXPECT_EQ(two.DeformBufferBytes, one.DeformBufferBytes * 2u) << "each entity's frame buffer is its own";

        // Gone and evicted, the twin leaves nothing in the totals.
        GetScene().DestroyEntity(twin);
        EvictUnused(run);
        const GroomRenderStats after = PassStats();
        EXPECT_EQ(after.Memory.GpuBytes(), after.CachedBytes);
        EXPECT_EQ(after.Memory.Entries, 1u);
        EXPECT_EQ(after.Memory.DeformBufferBytes, one.DeformBufferBytes) << "the evicted twin's frame buffer stayed counted";
        EXPECT_EQ(after.CachedBytes, single.CachedBytes) << "an eviction did not return the aggregate exactly";
    }

    TEST_F(GroomBindingVisualEvidenceTest, ACoatVolumeIsCountedOnceAndGivenBackExactly)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        const auto run = [&](u32 frames)
        { RunEditorFrames(camera, frames); };

        EvictUnused(run);
        const GroomRenderStats before = PassStats();
        ASSERT_EQ(before.Memory.CoatVolumeBytes, 0u);

        auto& coat = m_GroomEntity.AddComponent<GroomCoatShadowComponent>();
        coat.m_Enabled = true;
        coat.m_Resolution = 32u;
        coat.m_MaxLodSteps = 0u;
        coat.m_BakeAtRest = true;
        run(3u);
        const GroomRenderStats with = PassStats();
        ASSERT_GT(with.Memory.CoatVolumeBytes, 0u) << "the coat never got a volume, so this measures nothing";
        EXPECT_EQ(with.Memory.GpuBytes(), with.CachedBytes);
        EXPECT_EQ(with.CachedBytes, before.CachedBytes + with.Memory.CoatVolumeBytes)
            << "the volume must enter the aggregate once, and nothing else with it";
        EXPECT_EQ(with.CoatShadow.ResidentBytes, with.Memory.CoatVolumeBytes)
            << "the coat-shadow stats and the breakdown must name the same bytes";

        // Stopped asking: the volume is given back, and the aggregate returns
        // to the byte. Before #1533 it stayed resident until the coat itself
        // was evicted.
        coat.m_Enabled = false;
        run(2u);
        const GroomRenderStats off = PassStats();
        EXPECT_EQ(off.Memory.CoatVolumeBytes, 0u) << "a coat that stopped asking kept its volume";
        EXPECT_EQ(off.CachedBytes, before.CachedBytes);
        EXPECT_EQ(off.Memory.GpuBytes(), off.CachedBytes);
        m_GroomEntity.RemoveComponent<GroomCoatShadowComponent>();
    }

    // The rebake policy is process-wide (Renderer3D); a case that changes it
    // puts it back however it exits.
    struct ScopedCoatRebakePolicy
    {
        GroomCoatShadow::CoatRebakePolicy Saved = Renderer3D::GetGroomCoatRebakePolicy();
        explicit ScopedCoatRebakePolicy(u32 maxRebuildsPerFrame)
        {
            GroomCoatShadow::CoatRebakePolicy policy = Saved;
            policy.MaxRebuildsPerFrame = maxRebuildsPerFrame;
            Renderer3D::SetGroomCoatRebakePolicy(policy);
        }
        ~ScopedCoatRebakePolicy()
        {
            Renderer3D::SetGroomCoatRebakePolicy(Saved);
        }
        ScopedCoatRebakePolicy(const ScopedCoatRebakePolicy&) = delete;
        ScopedCoatRebakePolicy& operator=(const ScopedCoatRebakePolicy&) = delete;
    };

    // A coat self-shadow baked at rest, at a 32^3 base. `coarser` forces one
    // coat-LOD step down: a pixel-size threshold no on-screen size reaches.
    GroomCoatShadowComponent& AddRestBakedCoatShadow(Entity entity, bool coarser = false, bool atRest = true)
    {
        auto& coat = entity.AddOrReplaceComponent<GroomCoatShadowComponent>();
        coat.m_Enabled = true;
        coat.m_Resolution = 32u;
        coat.m_MaxLodSteps = coarser ? 1u : 0u;
        coat.m_PixelSizeForLod0 = coarser ? 1.0e9f : 512.0f;
        coat.m_BakeAtRest = atRest;
        return coat;
    }

    // #1594, acceptance: coats of the same asset at the same coat-LOD step share
    // ONE rest bake, and a different asset or a different step does not. The
    // acceptance herd rebuilt ~44 coat volumes in one frame at a camera cut,
    // one per fox, all of them the same bake.
    TEST_F(GroomBindingVisualEvidenceTest, CoatsOfOneAssetAtOneStepShareOneRestBakeAndOthersDoNot)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        // No rebuild budget here: what is measured is the sharing alone.
        const ScopedCoatRebakePolicy unlimited(0u);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        struct Bakes
        {
            u32 Rebuilds = 0;
            u32 Shared = 0;
            u32 WalksReused = 0;
        };
        const auto run = [&](u32 frames)
        {
            Bakes bakes;
            for (u32 f = 0; f < frames; ++f)
            {
                RunEditorFrames(camera, 1);
                bakes.Rebuilds += PassStats().CoatShadow.Rebuilds;
                bakes.Shared += PassStats().CoatShadow.SharedBakesReused;
                bakes.WalksReused += PassStats().CoatShadow.RestWalksReused;
            }
            return bakes;
        };
        EvictUnused([&](u32 frames)
                    { (void)run(frames); });

        // One coat: the bake every herd mate below should take.
        (void)AddRestBakedCoatShadow(m_GroomEntity);
        const Bakes first = run(4u);
        const GroomRenderStats one = PassStats();
        ASSERT_EQ(first.Rebuilds, 1u) << "the first coat did not bake once";
        ASSERT_EQ(one.CoatShadow.ShadowedGrooms, 1u);
        ASSERT_GT(one.Memory.CoatVolumeBytes, 0u);
        EXPECT_EQ(one.CoatShadow.SharedVolumes, 1u) << "a rest bake was not published to share";
        const u64 oneVolume = one.Memory.CoatVolumeBytes;

        // Three more entities wearing the same coat at the same step: no bake.
        std::vector<Entity> herd;
        for (u32 i = 0; i < 3u; ++i)
        {
            Entity mate = GetScene().CreateEntity("HerdMate" + std::to_string(i));
            mate.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
            mate.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());
            (void)AddRestBakedCoatShadow(mate);
            herd.push_back(mate);
        }
        const Bakes mates = run(8u);
        const GroomRenderStats four = PassStats();
        std::printf("[coat-share] one coat: %llu volume bytes; four coats of one asset at one step: %u bake(s), %u "
                    "taken, %llu volume bytes, %u shared volume(s)\n",
                    static_cast<unsigned long long>(oneVolume), mates.Rebuilds, mates.Shared,
                    static_cast<unsigned long long>(four.Memory.CoatVolumeBytes), four.CoatShadow.SharedVolumes);
        EXPECT_EQ(mates.Rebuilds, 0u) << "a herd mate baked a volume of its own";
        EXPECT_EQ(mates.Shared, 3u) << "each herd mate takes the shared bake once";
        EXPECT_EQ(four.CoatShadow.ShadowedGrooms, 4u);
        EXPECT_EQ(four.CoatShadow.SharedVolumes, 1u);
        EXPECT_EQ(four.Memory.CoatVolumeBytes, oneVolume) << "four coats on one bake must hold one volume";
        EXPECT_EQ(four.CoatShadow.ResidentBytes, oneVolume) << "the stats must count the shared bake once";
        EXPECT_EQ(four.Memory.GpuBytes(), four.CachedBytes);

        // A different STEP: one mate a coat-LOD step coarser bakes its own,
        // and the others keep theirs. Coarsening waits out the hysteresis.
        (void)AddRestBakedCoatShadow(herd[0], true);
        const Bakes stepped = run(8u);
        const GroomRenderStats twoSteps = PassStats();
        EXPECT_EQ(stepped.Rebuilds, 1u) << "a coat at another step must bake its own volume, once";
        EXPECT_EQ(stepped.Shared, 0u) << "a coat at another step took the first step's bake";
        EXPECT_EQ(stepped.WalksReused, 1u) << "the coat at another step walked its strands again rather than "
                                              "taking the walk its first bake made";
        EXPECT_EQ(twoSteps.CoatShadow.SharedVolumes, 2u);
        EXPECT_EQ(twoSteps.CoatShadow.LodStepInForce, 1u);
        EXPECT_EQ(twoSteps.CoatShadow.ShadowedGrooms, 4u);

        // A different ASSET on the same body, at the first step: its own bake.
        Ref<GroomAsset> otherGroom;
        Ref<GroomBindingAsset> otherBinding;
        AssetHandle otherGroomHandle = 0;
        AssetHandle otherBindingHandle = 0;
        Entity other = CreateCoatEntity(kLongAnimalCoat, "OtherCoat", otherGroom, otherBinding, otherGroomHandle,
                                        otherBindingHandle);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        (void)AddRestBakedCoatShadow(other);
        const Bakes another = run(8u);
        const GroomRenderStats three = PassStats();
        EXPECT_EQ(another.Rebuilds, 1u) << "a coat of another asset must bake its own volume, once";
        EXPECT_EQ(another.Shared, 0u) << "a coat of another asset took this asset's bake";
        EXPECT_EQ(another.WalksReused, 0u) << "a coat of another asset took this asset's walk";
        EXPECT_EQ(three.CoatShadow.SharedVolumes, 3u);
        EXPECT_EQ(three.CoatShadow.ShadowedGrooms, 5u);
        EXPECT_EQ(three.Memory.GpuBytes(), three.CachedBytes);

        // Every wearer gone: every shared bake is given back, to the byte.
        for (Entity mate : herd)
            GetScene().DestroyEntity(mate);
        GetScene().DestroyEntity(other);
        m_GroomEntity.RemoveComponent<GroomCoatShadowComponent>();
        EvictUnused([&](u32 frames)
                    { (void)run(frames); });
        const GroomRenderStats after = PassStats();
        EXPECT_EQ(after.CoatShadow.SharedVolumes, 0u) << "a shared bake outlived every coat that drew it";
        EXPECT_EQ(after.Memory.CoatVolumeBytes, 0u);
        EXPECT_EQ(after.Memory.GpuBytes(), after.CachedBytes);
    }

    // #1594, acceptance: rebuilds per frame stay within the budget, every
    // deferral is counted, and every deferred coat is rebuilt. Coats of three
    // ASSETS, so no bake is shared and only the budget can bound the frame, plus
    // one coat baked from its pose. And the hazard the budget was once left out
    // for: across a step change, no coat goes unshadowed while it waits -- each
    // draws the volume it holds, counted as drawn from a deferred volume.
    TEST_F(GroomBindingVisualEvidenceTest, AMixedSceneRebuildsWithinTheBudgetAndNoWaitingCoatGoesUnshadowed)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        const ScopedCoatRebakePolicy oneAFrame(1u);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        EvictUnused([&](u32 frames)
                    { RunEditorFrames(camera, frames); });

        std::vector<Entity> coats{ m_GroomEntity };
        for (const CoatKind* kind : { &kLongAnimalCoat, &kHumanHair })
        {
            Ref<GroomAsset> groom;
            Ref<GroomBindingAsset> binding;
            AssetHandle groomHandle = 0;
            AssetHandle bindingHandle = 0;
            coats.push_back(CreateCoatEntity(*kind, std::string("Mixed") + kind->Name, groom, binding, groomHandle,
                                             bindingHandle));
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
        }
        Entity posed = GetScene().CreateEntity("PosedTwin");
        posed.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
        posed.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());
        coats.push_back(posed);
        for (Entity coat : coats)
            (void)AddRestBakedCoatShadow(coat, false, coat != posed);
        const u32 coatCount = static_cast<u32>(coats.size());

        struct Phase
        {
            u32 Frames = 0;
            u32 Rebuilds = 0;
            u32 MaxRebuildsInAFrame = 0;
            u32 Deferred = 0;
            u32 DrawnFromDeferred = 0;
            u32 FramesWithAFallback = 0;
            u32 FramesNotAllShadowed = 0;
            u32 MaxWait = 0;
        };
        const auto runUntilSettled = [&](u32 maxFrames)
        {
            Phase phase;
            for (u32 f = 0; f < maxFrames; ++f)
            {
                RunEditorFrames(camera, 1);
                const GroomCoatShadowStats& s = PassStats().CoatShadow;
                ++phase.Frames;
                phase.Rebuilds += s.Rebuilds;
                phase.MaxRebuildsInAFrame = std::max(phase.MaxRebuildsInAFrame, s.Rebuilds);
                phase.Deferred += s.RebuildsDeferred;
                phase.DrawnFromDeferred += s.DrawnFromDeferredVolume;
                phase.FramesWithAFallback += s.FallbackGrooms > 0u ? 1u : 0u;
                phase.FramesNotAllShadowed += s.ShadowedGrooms != coatCount ? 1u : 0u;
                phase.MaxWait = std::max(phase.MaxWait, s.OldestRebuildWaitFrames);
                EXPECT_EQ(s.RebuildBudget, 1u);
                if (f >= 8u && s.Rebuilds == 0u && s.RebuildsWaiting == 0u && s.ShadowedGrooms == coatCount)
                    break;
            }
            return phase;
        };

        // Arriving together: one bake a frame, the rest wait their turn.
        const Phase arrival = runUntilSettled(60u);
        std::printf("[coat-budget] %u coats arriving: %u bakes over %u frames (at most %u in a frame), %u "
                    "deferrals, oldest wait %u frames\n",
                    coatCount, arrival.Rebuilds, arrival.Frames, arrival.MaxRebuildsInAFrame, arrival.Deferred,
                    arrival.MaxWait);
        EXPECT_LE(arrival.MaxRebuildsInAFrame, 1u) << "a frame baked past the budget";
        EXPECT_GE(arrival.Rebuilds, coatCount) << "a coat was never baked";
        EXPECT_GT(arrival.Deferred, 0u) << "four coats at one bake a frame must defer some: this measures nothing";
        ASSERT_EQ(PassStats().CoatShadow.ShadowedGrooms, coatCount) << "a deferred coat was never served";
        EXPECT_EQ(PassStats().CoatShadow.RebuildsWaiting, 0u);

        // Every coat one step coarser at once -- a camera cut's worth: one bake
        // a frame, and every waiting coat keeps drawing the volume it holds.
        for (Entity coat : coats)
            (void)AddRestBakedCoatShadow(coat, true, coat != posed);
        const Phase cut = runUntilSettled(60u);
        std::printf("[coat-budget] a step change for all %u: %u bakes over %u frames (at most %u in a frame), %u "
                    "deferrals, %u draws from a deferred volume, %u frame(s) with a coat unshadowed, oldest wait %u\n",
                    coatCount, cut.Rebuilds, cut.Frames, cut.MaxRebuildsInAFrame, cut.Deferred, cut.DrawnFromDeferred,
                    cut.FramesWithAFallback, cut.MaxWait);
        EXPECT_LE(cut.MaxRebuildsInAFrame, 1u) << "a frame baked past the budget";
        EXPECT_GE(cut.Rebuilds, coatCount) << "a coat never moved to the coarser step";
        EXPECT_GT(cut.Deferred, 0u) << "the step change deferred nothing: this measures nothing";
        EXPECT_GT(cut.DrawnFromDeferred, 0u) << "a deferred coat did not draw the volume it holds";
        EXPECT_EQ(cut.FramesWithAFallback, 0u) << "a coat went unshadowed while its rebuild waited";
        // Not only no fallback counted: every coat shadowed on every frame of the
        // cut (the arrival above legitimately has coats awaiting a first bake).
        EXPECT_EQ(cut.FramesNotAllShadowed, 0u) << "a frame of the cut drew a coat without its shadow";
        EXPECT_EQ(PassStats().CoatShadow.LodStepInForce, 1u);
        EXPECT_EQ(PassStats().CoatShadow.ShadowedGrooms, coatCount);
        EXPECT_EQ(PassStats().CoatShadow.RebuildsWaiting, 0u) << "a deferred rebuild was never served";

        for (Entity coat : coats)
        {
            if (coat != m_GroomEntity)
                GetScene().DestroyEntity(coat);
        }
        m_GroomEntity.RemoveComponent<GroomCoatShadowComponent>();
    }

    TEST_F(GroomBindingVisualEvidenceTest, TheEvaluationScratchIsReportedOnceAndGivenBackWhenItIdles)
    {
        // #1533 review: a coat that casts into the scene's shadows has its
        // caster runs posed every frame, in the pass's own scratch. It is kept
        // while in use (a steady frame grows nothing), shared by every coat the
        // pass poses and counted once -- in the pass's breakdown, and in the
        // memory report's evaluation-scratch row, which reads the ledger every
        // owner publishes to -- and given back once no coat has needed it for
        // the pass's idle window. The GPU cache's accounting does not move.
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        const auto run = [&](u32 frames)
        { RunEditorFrames(camera, frames); };
        const auto scratchRow = []() -> u64
        {
            const RendererMemoryReport report = RendererMemoryTracker::GetInstance().BuildReport();
            for (const MemoryCapacityRow& candidate : report.Capacity)
            {
                if (candidate.Owner.ToView() == "GroomRenderPass" &&
                    candidate.Category.ToView().starts_with("Groom evaluation scratch"))
                {
                    return candidate.CapacityBytes.value_or(~u64{ 0 });
                }
            }
            ADD_FAILURE() << "the memory report has no evaluation-scratch row";
            return ~u64{ 0 };
        };

        EvictUnused(run);
        // The idle window (GroomRenderPass::kScratchIdleFrames, 120) and two.
        run(122u);
        const GroomRenderStats quiet = PassStats();
        EXPECT_EQ(quiet.Memory.CpuEvaluationScratchBytes, 0u) << "a coat casting no shadow left the pass holding pose scratch";
        const u64 ledgerQuiet = GroomEvaluationScratchRetainedBytes();

        auto& shadow = m_GroomEntity.AddComponent<GroomSceneShadowComponent>();
        shadow.m_CastShadows = true;
        run(3u);
        const GroomRenderStats casting = PassStats();
        ASSERT_GT(casting.CastersPosed, 0u) << "the coat's runs were never posed, so this measures nothing";
        const u64 held = casting.Memory.CpuEvaluationScratchBytes;
        ASSERT_GT(held, 0u) << "posing the runs retained no scratch";
        EXPECT_EQ(GroomEvaluationScratchRetainedBytes(), ledgerQuiet + held) << "the ledger and the pass name different bytes";
        EXPECT_EQ(scratchRow(), GroomEvaluationScratchRetainedBytes()) << "the report's row is not the ledger";
        EXPECT_EQ(casting.Memory.GpuBytes(), casting.CachedBytes);

        // Steady: the same pose for more frames grows nothing.
        run(8u);
        EXPECT_EQ(PassStats().Memory.CpuEvaluationScratchBytes, held) << "a steady frame grew the pose scratch";

        // Shared: a twin wearing the same coat is posed through the same
        // scratch, which the report counts once.
        const GroomComponent groomCopy = m_GroomEntity.GetComponent<GroomComponent>();
        const GroomBindingComponent bindingCopy = m_GroomEntity.GetComponent<GroomBindingComponent>();
        const GroomSceneShadowComponent shadowCopy = shadow;
        Entity twin = GetScene().CreateEntity("GroomTwin");
        twin.AddComponent<GroomComponent>(groomCopy);
        twin.AddComponent<GroomBindingComponent>(bindingCopy);
        twin.AddComponent<GroomSceneShadowComponent>(shadowCopy);
        run(3u);
        const GroomRenderStats pair = PassStats();
        ASSERT_GT(pair.CastersPosed, casting.CastersPosed) << "the twin's runs were not posed";
        EXPECT_EQ(pair.Memory.CpuEvaluationScratchBytes, held) << "two coats through one scratch were counted twice";
        EXPECT_EQ(GroomEvaluationScratchRetainedBytes(), ledgerQuiet + held);
        EXPECT_EQ(scratchRow(), GroomEvaluationScratchRetainedBytes());
        GetScene().DestroyEntity(twin);

        // Given back: nothing poses for the idle window.
        m_GroomEntity.GetComponent<GroomSceneShadowComponent>().m_CastShadows = false;
        run(122u);
        const GroomRenderStats after = PassStats();
        EXPECT_EQ(after.CastersPosed, 0u);
        EXPECT_EQ(after.Memory.CpuEvaluationScratchBytes, 0u) << "the pose scratch outlived its use";
        EXPECT_EQ(GroomEvaluationScratchRetainedBytes(), ledgerQuiet) << "the given-back scratch stayed in the ledger";
        EXPECT_EQ(scratchRow(), GroomEvaluationScratchRetainedBytes());
        EXPECT_EQ(after.Memory.GpuBytes(), after.CachedBytes);
        m_GroomEntity.RemoveComponent<GroomSceneShadowComponent>();
    }

    TEST_F(GroomBindingVisualEvidenceTest, TheCpuPoseIsBuiltOnlyForAPosedBakeAndOncePerStream)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        const auto builds = [&](u32 frames)
        {
            u32 total = 0;
            for (u32 f = 0; f < frames; ++f)
            {
                RunEditorFrames(camera, 1);
                total += PassStats().PoseSegmentBuilds;
            }
            return total;
        };
        const auto addCoatShadow = [](Entity entity, bool atRest)
        {
            auto& coat = entity.AddComponent<GroomCoatShadowComponent>();
            coat.m_Enabled = true;
            coat.m_Resolution = 32u;
            coat.m_MaxLodSteps = 0u;
            coat.m_BakeAtRest = atRest;
            return &coat;
        };
        EvictUnused([&](u32 frames)
                    { RunEditorFrames(camera, frames); });

        // Baked at rest: the CPU pose is never built, however long it draws.
        GroomCoatShadowComponent* coat = addCoatShadow(m_GroomEntity, true);
        EXPECT_EQ(builds(8u), 0u) << "a coat baked at rest built the CPU pose";
        EXPECT_EQ(PassStats().Memory.CpuPoseSegmentBytes, 0u);
        ASSERT_GT(PassStats().Memory.CoatVolumeBytes, 0u) << "the rest bake never ran, so this measures nothing";

        // Posed: built on the first frame that asks, and kept.
        coat->m_BakeAtRest = false;
        EXPECT_EQ(builds(8u), 1u) << "a posed bake must build the CPU pose once";
        const u64 poseBytes = PassStats().Memory.CpuPoseSegmentBytes;
        EXPECT_GT(poseBytes, 0u);

        // A twin sharing the stream, baked at rest: no second build, and the
        // posed entity keeps the stream's pose.
        Entity twin = GetScene().CreateEntity("GroomTwin");
        twin.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
        twin.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());
        (void)addCoatShadow(twin, true);
        EXPECT_EQ(builds(4u), 0u);
        EXPECT_EQ(PassStats().Memory.RestStreams, 1u);

        // THE OTHER ORDER, on a fresh stream (another strand budget is another
        // stream): both at rest first, so nothing is built -- and the first
        // entity to switch to a posed bake builds it, once, for the stream they
        // share. "The first wearer did not need it" is not a refusal.
        const u32 fewer = m_GroomEntity.GetComponent<GroomComponent>().m_MaxRenderStrands - 1u;
        m_GroomEntity.GetComponent<GroomComponent>().m_MaxRenderStrands = fewer;
        twin.GetComponent<GroomComponent>().m_MaxRenderStrands = fewer;
        coat->m_BakeAtRest = true;
        EXPECT_EQ(builds(4u), 0u) << "the new stream was built with its pose";
        // The old budget's entries -- and the stream whose pose they built -- stay
        // cached until the budget presses; evict them, and what is left is the new
        // stream, which every wearer bakes at rest.
        EvictUnused([&](u32 frames)
                    { EXPECT_EQ(builds(frames), 0u); });
        EXPECT_EQ(PassStats().Memory.CpuPoseSegmentBytes, 0u)
            << "a stream every wearer bakes at rest holds the CPU pose anyway";
        twin.GetComponent<GroomCoatShadowComponent>().m_BakeAtRest = false;
        EXPECT_EQ(builds(6u), 1u) << "the second wearer's posed bake must build the shared pose once";

        GetScene().DestroyEntity(twin);
        m_GroomEntity.RemoveComponent<GroomCoatShadowComponent>();
    }

    // ── Criterion 2: a facial morph, with the skeleton standing still ──────

    TEST_F(GroomBindingVisualEvidenceTest, AMorphedSurfaceCarriesTheCoatWithTheSkeletonStill)
    {
        // The morph half of criterion 2, and the reason it is a separate case:
        // morph deltas are written straight into the vertex array, so this path
        // reaches the coat WITHOUT the palette moving at all. A feature that
        // only handled skinning would pass every case above and fail this one.
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBindingEnabled(true);
        SetBodyPose(0.0f);
        // THE BODY SAYS IT IS MORPHED, as every morphing body does: a
        // MorphTargetComponent (no targets, so nothing but this test writes the
        // vertices), on for both captures. The vertices are rewritten by hand
        // and the surface rebuilt, which bumps its generation: the GPU root
        // kernel is sent the new surface. A morph WEIGHT, which rewrites the
        // vertices with no rebuild, is AMorphWeightMovesACoatWhoseRootsTheGpuEvaluates.
        m_BodyEntity.AddOrReplaceComponent<MorphTargetComponent>();

        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };

        // MorphNeutral, not "Off": the binding is ENABLED for both captures in
        // this case -- the A/B is neutral-expression against morphed-expression,
        // not bound against unbound. Every other `...Off...` PNG in this folder
        // is a genuinely disabled binding, so the prefix is a promise, and a
        // reader comparing this one against them would conclude the coat is
        // unaffected by the morph when the picture actually shows the opposite.
        std::vector<u8> neutral;
        Capture("GroomBinding_GL_Forward_MorphNeutral", eye, 0.0f, 0.10f, neutral);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        // "An expression": a bulge written into the live vertex array exactly as
        // MorphTargetSystem writes one. The rest positions are kept so the
        // fixture can put the body back.
        auto& vertices = m_BodySurface->GetVertices();
        std::vector<glm::vec3> rest;
        rest.reserve(static_cast<sizet>(vertices.Num()));
        for (i32 i = 0; i < vertices.Num(); ++i)
        {
            rest.push_back(vertices[i].Position);
            const glm::vec3& p = vertices[i].Position;
            const f32 falloff = std::exp(-6.0f * ((p.x * p.x) + ((p.y - 1.0f) * (p.y - 1.0f))));
            vertices[i].Position += glm::vec3(0.0f, 0.35f * falloff, 0.0f);
        }
        m_BodySurface->Build();

        std::vector<u8> expressed;
        Capture("GroomBinding_GL_Forward_Morph", eye, 0.0f, 0.10f, expressed);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        const GroomRenderStats stats = PassStats();
        const u32 differing = CountDifferingPixels(expressed, neutral);
        std::printf("[groom-binding] morph          %u px moved, %u roots deformed\n", differing,
                    stats.RootsDeformed);
        EXPECT_EQ(stats.GroomsDeformed, 1u);
        EXPECT_GT(differing, 1000u) << "the coat did not follow the expression";

        for (i32 i = 0; i < vertices.Num(); ++i)
        {
            vertices[i].Position = rest[static_cast<sizet>(i)];
        }
        m_BodySurface->Build();
        m_BodyEntity.RemoveComponent<MorphTargetComponent>();
    }

    TEST_F(GroomBindingVisualEvidenceTest, AMorphWeightMovesACoatWhoseRootsTheGpuEvaluates)
    {
        // A morphing body used to keep its coat's roots on the CPU: the GPU root
        // kernel held the rest surface it was sent, and the morph pass rewrites
        // the vertices in place with no generation bump. A Samoyed whose sculpt
        // keys every clip holds at 1.0 then skinned, packed and sent all two
        // million roots every frame. Now the pass re-sends the surface's
        // vertices when the applied weights change. Driven here the way a clip
        // drives it -- a real morph target and a WEIGHT, not a hand-written
        // vertex array -- with the roots on the GPU, and the coat must follow.
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBindingEnabled(true);
        SetBodyPose(0.0f);

        auto bulge = Ref<MorphTargetSet>::Create();
        const auto& rest = m_BodySurface->GetVertices();
        MorphTarget target("Bulge", static_cast<u32>(rest.Num()));
        for (i32 i = 0; i < rest.Num(); ++i)
        {
            const glm::vec3& p = rest[i].Position;
            const f32 falloff = std::exp(-6.0f * ((p.x * p.x) + ((p.y - 1.0f) * (p.y - 1.0f))));
            target.Vertices[static_cast<sizet>(i)].DeltaPosition = glm::vec3(0.0f, 0.35f * falloff, 0.0f);
        }
        ASSERT_TRUE(bulge->AddTarget(std::move(target)));
        m_BodySurface->SetMorphTargets(bulge);
        m_BodyEntity.AddOrReplaceComponent<MorphTargetComponent>();

        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };
        std::vector<u8> neutral;
        Capture("GroomBinding_GL_Forward_MorphWeightNeutral", eye, 0.0f, 0.10f, neutral);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }
        ASSERT_EQ(PassStats().GroomsRootsOnGpu, 1u) << "the coat's roots are not on the GPU: this measures the CPU path";

        m_BodyEntity.GetComponent<MorphTargetComponent>().SetWeight("Bulge", 1.0f);
        std::vector<u8> expressed;
        Capture("GroomBinding_GL_Forward_MorphWeight", eye, 0.0f, 0.10f, expressed);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }
        const GroomRenderStats stats = PassStats();
        const u32 differing = CountDifferingPixels(expressed, neutral);
        std::printf("[groom-binding] morph weight   %u px moved, roots on the GPU %u\n", differing,
                    stats.GroomsRootsOnGpu);
        EXPECT_EQ(stats.GroomsRootsOnGpu, 1u) << "the morph moved the coat's roots back to the CPU";
        EXPECT_GT(differing, 1000u) << "the coat did not follow the morph weight";

        m_BodyEntity.GetComponent<MorphTargetComponent>().SetWeight("Bulge", 0.0f);
        std::vector<u8> back;
        Capture("", eye, 0.0f, 0.10f, back);
        m_BodyEntity.RemoveComponent<MorphTargetComponent>();
        m_BodySurface->SetMorphTargets(nullptr);
    }

    // ── Criterion 1: a refused binding is a refusal, not a quiet bind pose ──

    TEST_F(GroomBindingVisualEvidenceTest, AGroomBoundToNothingIsReportedRatherThanDrawnAtRestInSilence)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);

        // Point the component at no binding at all. The coat still draws — a
        // groom that vanished would be indistinguishable from a broken asset —
        // but the pass must COUNT the refusal, which is the whole difference
        // between "this is at the bind pose because nothing is bound" and "this
        // is at the bind pose for no stated reason".
        m_GroomEntity.GetComponent<GroomBindingComponent>().m_Binding = 0;

        std::vector<u8> pixels;
        Capture("", { 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f, pixels);
        if (::testing::Test::HasFatalFailure())
        {
            return;
        }

        const GroomRenderStats stats = PassStats();
        EXPECT_EQ(stats.GroomsDeformed, 0u);
        EXPECT_EQ(stats.GroomsBindingRefused, 1u)
            << "a groom that asked to be bound and was not must be counted, or a bind-posed coat is silent";
        EXPECT_EQ(stats.GroomsDrawn, 1u) << "the coat must still draw; a vanished groom reads as a broken asset";

        m_GroomEntity.GetComponent<GroomBindingComponent>().m_Binding = m_BindingHandle;
    }

    // ── #1342: the memory report's groom rows ──────────────────────────────
    //
    // Two entities wearing one bound coat, each with a coat shadow, on a body
    // that keeps bending. The report must count the shared rest stream ONCE
    // (the second wearer's charge as alias savings), keep every coat-ring slot
    // as capacity and only the bound ones as demand, drop
    // demand — not capacity — when a wearer is unloaded, and not grow when the
    // budget flips back and forth. Each demand figure is checked against the
    // pass's own per-frame stats, an independent route to the same bytes.
    TEST_F(GroomBindingVisualEvidenceTest, TheMemoryReportCountsTheSharedRestStreamOnceAndEveryCoatRingSlot)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBindingEnabled(true);
        auto& coat = m_GroomEntity.AddOrReplaceComponent<GroomCoatShadowComponent>();
        coat.m_Enabled = true;
        coat.m_Mode = static_cast<u8>(GroomCoatShadow::CoatShadowMode::AnisotropicDensityVolume);
        coat.m_Resolution = 32;

        // Copied out first: emplacing into the pool the source lives in may move it.
        const GroomComponent groomCopy = m_GroomEntity.GetComponent<GroomComponent>();
        const GroomBindingComponent bindingCopy = m_GroomEntity.GetComponent<GroomBindingComponent>();
        const GroomCoatShadowComponent coatCopy = coat;
        Entity twin = GetScene().CreateEntity("GroomTwin");
        twin.AddComponent<GroomComponent>(groomCopy);
        twin.AddComponent<GroomBindingComponent>(bindingCopy);
        twin.AddComponent<GroomCoatShadowComponent>(coatCopy);

        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };
        std::vector<u8> pixels;
        const auto captureAt = [&](const f32 degrees)
        {
            SetBodyPose(degrees);
            Capture("", eye, 0.0f, 0.10f, pixels);
        };
        const auto row = [](const RendererMemoryReport& report, std::string_view prefix) -> MemoryCapacityRow
        {
            for (const MemoryCapacityRow& candidate : report.Capacity)
            {
                if (candidate.Owner.ToView() == "GroomRenderPass" && candidate.Category.ToView().starts_with(prefix))
                {
                    return candidate;
                }
            }
            ADD_FAILURE() << "no GroomRenderPass row '" << prefix << "'";
            return {};
        };
        const auto drawnBytes = [](const GroomRenderStats& stats)
        {
            u64 sum = 0;
            for (const u64 bytes : stats.Lod.BytesByRepresentation)
            {
                sum += bytes;
            }
            return sum;
        };

        // A moving body: each pose rebakes the deformed coats, so the ring turns.
        for (const f32 degrees : { 0.0f, 25.0f, 50.0f, 75.0f })
        {
            captureAt(degrees);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
        }
        const GroomRenderStats both = PassStats();
        ASSERT_EQ(both.GroomsGpuDeformed, 2u) << "both wearers must be drawn deformed, or nothing is shared";
        ASSERT_EQ(both.CoatShadow.ShadowedGrooms, 2u) << "both coats must be shadowed, or no ring exists";

        const RendererMemoryReport report = RendererMemoryTracker::GetInstance().BuildReport();
        const MemoryCapacityRow rest = row(report, "Groom shared rest streams");
        const MemoryCapacityRow entities = row(report, "Groom per-entity");
        const MemoryCapacityRow ring = row(report, "Groom coat-volume rings");
        // Rest bakes shared between coats (#1594), counted once: earlier cases
        // may have left one cached, as they leave streams and rings.
        const MemoryCapacityRow shared = row(report, "Groom shared coat rest bakes");
        const MemoryCapacityRow cpu = row(report, "Groom CPU");
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        ASSERT_TRUE(rest.CapacityBytes && rest.ActiveDemandBytes && entities.ActiveDemandBytes && ring.CapacityBytes &&
                    ring.ActiveDemandBytes);

        std::printf("[groom-memory] rest %llu (demand %llu, saved %llu) | per-entity demand %llu | ring %llu "
                    "(bound %llu, pass counts %llu) | cpu %llu\n",
                    static_cast<unsigned long long>(*rest.CapacityBytes),
                    static_cast<unsigned long long>(*rest.ActiveDemandBytes),
                    static_cast<unsigned long long>(rest.AliasSavingsBytes.value_or(0)),
                    static_cast<unsigned long long>(*entities.ActiveDemandBytes),
                    static_cast<unsigned long long>(*ring.CapacityBytes),
                    static_cast<unsigned long long>(*ring.ActiveDemandBytes),
                    static_cast<unsigned long long>(both.CoatShadow.ResidentBytes),
                    static_cast<unsigned long long>(cpu.CapacityBytes.value_or(0)));

        // The pass's own breakdown (#1533) walks the same allocations by KIND
        // where these rows split them by sharing and demand. Two walks written
        // apart: a byte one of them misses shows as a difference here.
        EXPECT_EQ(*rest.CapacityBytes + entities.CapacityBytes.value_or(0) + *ring.CapacityBytes +
                      shared.CapacityBytes.value_or(0),
                  both.Memory.GpuBytes())
            << "the report's GPU rows and the pass's breakdown count different allocations";
        EXPECT_EQ(both.Memory.GpuBytes(), both.CachedBytes) << "the breakdown misses bytes the cache budget counts";
        EXPECT_EQ(cpu.CapacityBytes.value_or(0), both.Memory.CpuBytes())
            << "the report's CPU row and the pass's breakdown count different allocations";

        // Drawn this frame, by two routes: the rows' demand and the pass's own
        // once-per-entry, once-per-stream byte count.
        EXPECT_EQ(*rest.ActiveDemandBytes + *entities.ActiveDemandBytes, drawnBytes(both))
            << "the rows' demand disagrees with the bytes the pass says it drew";
        // One coat, two wearers: the stream is counted once and the second
        // wearer's copy is the saving. Earlier cases may have left streams of
        // their own in the cache, so this is a lower bound on the savings.
        EXPECT_GT(*rest.ActiveDemandBytes, 0u);
        EXPECT_GE(rest.AliasSavingsBytes.value_or(0), *rest.ActiveDemandBytes)
            << "the second wearer of one coat was not reported as a saving: the stream is counted per entity";
        // The ring: the pass counts every slot of every drawn coat, and the row
        // holds at least those (coats cached by earlier cases add to it). Only
        // the slots bound this frame are demand; the slot a recording may still
        // read is capacity on top of that.
        EXPECT_GE(*ring.CapacityBytes, both.CoatShadow.ResidentBytes)
            << "the ring row misses slots the pass itself counts as resident";
        EXPECT_GT(*ring.ActiveDemandBytes, 0u);
        EXPECT_GT(*ring.CapacityBytes, *ring.ActiveDemandBytes)
            << "a rebaking coat kept only its bound slot, or every slot was reported as demanded";
        EXPECT_FALSE(cpu.IsGpu);
        EXPECT_GT(cpu.CapacityBytes.value_or(0), 0u) << "the CPU pose and deformation storage is missing";

        // Unload one wearer: its entry stays cached (capacity) but is no longer
        // drawn (demand). Same coat, same pose, so its share is exactly half.
        GetScene().DestroyEntity(twin);
        captureAt(75.0f);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        const GroomRenderStats one = PassStats();
        ASSERT_EQ(one.GroomsGpuDeformed, 1u);
        const RendererMemoryReport unloaded = RendererMemoryTracker::GetInstance().BuildReport();
        const MemoryCapacityRow entitiesAfter = row(unloaded, "Groom per-entity");
        const MemoryCapacityRow ringAfter = row(unloaded, "Groom coat-volume rings");
        const MemoryCapacityRow restAfter = row(unloaded, "Groom shared rest streams");
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        EXPECT_EQ(entitiesAfter.CapacityBytes, entities.CapacityBytes)
            << "unloading a wearer freed its entry at once; the cache retains it";
        EXPECT_EQ(entitiesAfter.ActiveDemandBytes.value_or(0) * 2u, *entities.ActiveDemandBytes)
            << "the unloaded wearer's geometry is still reported as demanded";
        EXPECT_EQ(ringAfter.ActiveDemandBytes.value_or(0) * 2u, *ring.ActiveDemandBytes)
            << "the unloaded wearer's coat volume is still reported as demanded";
        EXPECT_EQ(restAfter.ActiveDemandBytes, rest.ActiveDemandBytes) << "the remaining wearer still draws the stream";
        EXPECT_EQ(restAfter.ActiveDemandBytes.value_or(0) + entitiesAfter.ActiveDemandBytes.value_or(0), drawnBytes(one));

        // Rapid budget flips: a revisited budget is served from the cache, so
        // the second round adds nothing.
        auto& groom = m_GroomEntity.GetComponent<GroomComponent>();
        const u32 fullBudget = groom.m_MaxRenderStrands;
        std::array<u64, 2> capacityAfterRound{};
        for (u64& capacity : capacityAfterRound)
        {
            for (const u32 budget : { fullBudget / 2u, fullBudget })
            {
                groom.m_MaxRenderStrands = budget;
                captureAt(75.0f);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
            }
            const RendererMemoryReport flipped = RendererMemoryTracker::GetInstance().BuildReport();
            capacity = row(flipped, "Groom per-entity").CapacityBytes.value_or(0) +
                       row(flipped, "Groom shared rest streams").CapacityBytes.value_or(0);
        }
        EXPECT_EQ(capacityAfterRound[1], capacityAfterRound[0]) << "flipping between two budgets keeps adding geometry";
        groom.m_MaxRenderStrands = fullBudget;
        m_GroomEntity.RemoveComponent<GroomCoatShadowComponent>();
    }

    // ── #1839: a coat changing tier keeps its tier while a worker prepares ──
    //
    // Built inline, a bound coat's new rest stream cost the frame it crossed
    // into a finer tier 283-436 ms at the acceptance scene's horses (#1799).
    // A coat already drawn now keeps drawing the tier it drew while a task
    // worker prepares the new stream, and changes tier once it is built. The
    // worker is held behind a start gate, so "not built in the crossing frame"
    // is asserted on frames that really ran with the preparation unfinished.
    // Ported to the --olo-rhi=vulkan process: the hand-off and the buffers the
    // main thread then creates are the backend's.
    class GroomRestPreparationEvidenceTest : public GroomBindingVisualEvidenceTest
    {
      public:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        // The worker gate and the coat's budget, restored however a test exits.
        // A coat the test destroys is let go first (`Groom = nullptr`). It also
        // turns on the worker path RendererAttachedTest turns off for every
        // other suite, and turns it off again.
        struct HeldWorker
        {
            GroomRenderPass& Pass;
            GroomComponent* Groom = nullptr;
            u32 Budget = 0;
            HeldWorker(GroomRenderPass& pass, GroomComponent* groom, u32 budget)
                : Pass(pass), Groom(groom), Budget(budget)
            {
                Pass.SetRestPreparationOnWorker(true);
            }
            HeldWorker(const HeldWorker&) = delete;
            HeldWorker& operator=(const HeldWorker&) = delete;
            ~HeldWorker()
            {
                Pass.SetRestPreparationOnWorker(false);
                Pass.SetStreamingStartGate(std::nullopt);
                if (Groom != nullptr)
                {
                    Groom->m_MaxRenderStrands = Budget;
                }
            }
        };

        // A start gate signalled however the test leaves (Trigger is idempotent):
        // an assertion that returns early must not leave a task waiting on it,
        // or the queue's shutdown waits for that task and the process hangs.
        struct ScopedGate : Tasks::FTaskEvent
        {
            using Tasks::FTaskEvent::FTaskEvent;
            ScopedGate(const ScopedGate&) = delete;
            ScopedGate& operator=(const ScopedGate&) = delete;
            ~ScopedGate()
            {
                Trigger();
            }
        };

        // A fibre material, so the coat answers its self-shadow: coat shadowing
        // attenuates LIGHTING, and the neutral ramp has none to attenuate
        // (GroomCoatShadowVisualEvidenceTest's fixture). Without it the pixels
        // cannot tell a borrowed volume the shader sampled from one it never
        // read -- off and on were bit-identical.
        static void AddLitFibre(Entity entity)
        {
            auto& fibre = entity.AddOrReplaceComponent<GroomFibreComponent>();
            fibre.m_Enabled = true;
            fibre.m_PigmentMode = static_cast<u8>(GroomFibrePigmentMode::Melanin);
            fibre.m_Eumelanin = 0.1f;
            fibre.m_Pheomelanin = 0.05f;
            fibre.m_Intensity = 12.0f;
        }

        // A second angle, from the side and above. An eye at +x looks back
        // with a negative yaw, as GroomBinding_GL_Forward_Side's does.
        static constexpr f32 kSideYaw = -1.2f;
        static constexpr f32 kSidePitch = 0.25f;
        [[nodiscard]] static glm::vec3 SideEye()
        {
            return { std::sin(1.2f) * 4.6f, 1.4f, std::cos(1.2f) * 4.6f };
        }

        // Pixels whose largest channel differs by more than `threshold`.
        [[nodiscard]] static u32 DifferingPixels(const std::vector<u8>& a, const std::vector<u8>& b, u8 threshold = 8u)
        {
            u32 differing = 0;
            for (sizet i = 0; i + 3u < std::min(a.size(), b.size()); i += 4u)
            {
                u8 delta = 0;
                for (sizet c = 0; c < 3u; ++c)
                {
                    delta = std::max(delta, static_cast<u8>(std::abs(static_cast<i32>(a[i + c]) - static_cast<i32>(b[i + c]))));
                }
                differing += delta > threshold ? 1u : 0u;
            }
            return differing;
        }
    };

    TEST_F(GroomRestPreparationEvidenceTest, ACoatChangingTierKeepsItsTierUntilTheWorkerHasBuiltTheNext)
    {
        Tests::EnsureTaskSchedulerStarted();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        GroomRenderPass* pass = Renderer3D::GetGroomRenderPass();
        ASSERT_NE(pass, nullptr);
        auto& groom = m_GroomEntity.GetComponent<GroomComponent>();
        const u32 fullBudget = groom.m_MaxRenderStrands;
        const HeldWorker restore{ *pass, &groom, fullBudget };
        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };
        const glm::vec3 side = SideEye();
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose(eye, 0.0f, 0.10f);

        struct PathCase
        {
            RenderingPath Path;
            const char* Name;
        };
        // Each path crosses once, to a budget no earlier path built (a tier
        // whose stream is still built is drawn at once, which is right), so
        // every path draws a coat waiting for its next tier and the hand-over.
        constexpr std::array<PathCase, 3> kPaths{ { { RenderingPath::Forward, "Forward" },
                                                    { RenderingPath::ForwardPlus, "ForwardPlus" },
                                                    { RenderingPath::Deferred, "Deferred" } } };
        u32 budget = fullBudget;
        for (const PathCase& path : kPaths)
        {
            budget /= 2u;
            SCOPED_TRACE(path.Name);
            Renderer3D::GetRendererSettings().Path = path.Path;
            Renderer3D::ApplyRendererSettings();
            const std::string cell = path.Name;

            std::vector<u8> before;
            Capture(TestRenderBackend::EvidenceName("GroomRestPreparationBefore") + cell, eye, 0.0f, 0.10f, before);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            // The floor a match is held to: the same settled frame, captured
            // again through the same path.
            std::vector<u8> beforeAgain;
            Capture("", eye, 0.0f, 0.10f, beforeAgain);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            const u32 floor = DifferingPixels(before, beforeAgain);
            // And from the side, with its own floor.
            std::vector<u8> beforeSide;
            Capture(TestRenderBackend::EvidenceName("GroomRestPreparationBeforeSide") + cell, side, kSideYaw,
                    kSidePitch, beforeSide);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            std::vector<u8> beforeSideAgain;
            Capture("", side, kSideYaw, kSidePitch, beforeSideAgain);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            const u32 floorSide = DifferingPixels(beforeSide, beforeSideAgain);
            const GroomRenderStats settled = PassStats();
            ASSERT_EQ(settled.GroomsGpuDeformed, 1u);
            ASSERT_EQ(settled.RestPreparation.InFlight, 0u);
            ASSERT_EQ(settled.RestPreparation.CoatsOnPreviousTier, 0u);

            ScopedGate gate("GroomRestPreparationHeld");
            pass->SetStreamingStartGate(gate);
            groom.m_MaxRenderStrands = budget;

            // THE CROSSING FRAME, alone: the frame an inline build paid for.
            // In flight: RunEditorFrames would wait for the new tier.
            RunEditorFramesOn(GetScene(), camera, 1);
            const GroomRenderStats crossing = PassStats();
            EXPECT_EQ(crossing.RestPreparation.Started, 1u) << "the new tier's stream was not sent to a worker";
            EXPECT_EQ(crossing.RestPreparation.BuiltInline, 0u) << "the crossing frame walked the new stream itself";
            EXPECT_EQ(crossing.CacheBuilds, 0u) << "the crossing frame built a stream";
            EXPECT_EQ(crossing.StrandsDrawn, settled.StrandsDrawn) << "the coat changed tier before its stream existed";

            // Two more frames with the worker still held.
            std::vector<u8> pending;
            Capture(TestRenderBackend::EvidenceName("GroomRestPreparationPending") + cell, eye, 0.0f, 0.10f, pending,
                    true);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            const GroomRenderStats held = PassStats();
            EXPECT_EQ(held.RestPreparation.CoatsOnPreviousTier, 1u) << "the coat did not keep the tier it drew";
            EXPECT_EQ(held.RestPreparation.InFlight, 1u) << "the new tier's stream was not sent to a worker";
            EXPECT_EQ(held.RestPreparation.BuiltInline, 0u) << "the new tier's stream was built on the main thread";
            EXPECT_EQ(held.CacheBuilds, 0u) << "a stream was built while the worker was held";
            EXPECT_EQ(held.GroomsGpuDeformed, 1u) << "the coat vanished while its next tier was prepared";
            EXPECT_EQ(held.StrandsDrawn, settled.StrandsDrawn) << "the coat changed tier before its stream existed";
            const u32 pendingDiffers = DifferingPixels(before, pending);
            std::vector<u8> pendingSide;
            Capture(TestRenderBackend::EvidenceName("GroomRestPreparationPendingSide") + cell, side, kSideYaw,
                    kSidePitch, pendingSide, true);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            EXPECT_EQ(PassStats().StrandsDrawn, settled.StrandsDrawn) << "the coat changed tier before its stream existed";
            EXPECT_EQ(PassStats().RestPreparation.CoatsOnPreviousTier, 1u);
            const u32 pendingSideDiffers = DifferingPixels(beforeSide, pendingSide);

            gate.Trigger();
            pass->SetStreamingStartGate(std::nullopt);
            const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
            u32 waited = 0;
            while (PassStats().RestPreparation.Published == 0u && std::chrono::steady_clock::now() < deadline)
            {
                RunEditorFramesOn(GetScene(), camera, 1);
                ++waited;
            }
            const GroomRenderStats published = PassStats();
            EXPECT_EQ(published.RestPreparation.Published, 1u) << "the prepared stream was never built";
            EXPECT_EQ(published.RestPreparation.BuiltInline, 0u);
            EXPECT_EQ(published.CacheBuilds, 1u);
            EXPECT_GT(published.RestPreparation.LastPrepareMicroseconds, 0u);
            EXPECT_GT(published.RestPreparation.LastIntegrateMicroseconds, 0u);
            EXPECT_GE(published.RestPreparation.LastUploadFrames, 1u) << "its vertices were not staged before the build";
            EXPECT_NE(published.StrandsDrawn, settled.StrandsDrawn) << "the coat never reached its new tier";

            std::vector<u8> after;
            Capture(TestRenderBackend::EvidenceName("GroomRestPreparationAfter") + cell, eye, 0.0f, 0.10f, after);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            const GroomRenderStats settledAfter = PassStats();
            EXPECT_EQ(settledAfter.RestPreparation.CoatsOnPreviousTier, 0u);
            EXPECT_EQ(settledAfter.RestPreparation.InFlight, 0u);
            EXPECT_EQ(settledAfter.GroomsGpuDeformed, 1u);
            const u32 afterDiffers = DifferingPixels(before, after);
            std::vector<u8> afterSide;
            Capture(TestRenderBackend::EvidenceName("GroomRestPreparationAfterSide") + cell, side, kSideYaw, kSidePitch,
                    afterSide);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            const u32 afterSideDiffers = DifferingPixels(beforeSide, afterSide);
            std::printf("[groom-rest-preparation] %s side: pending frame differs from the settled one in %u px "
                        "(repeat floor %u), the new tier in %u px\n",
                        path.Name, pendingSideDiffers, floorSide, afterSideDiffers);
            EXPECT_LE(pendingSideDiffers, floorSide)
                << "from the side, the waiting frame is not the coat it kept, within the repeat floor";
            EXPECT_GT(afterSideDiffers, floorSide)
                << "from the side, the new tier is not visible past the repeat floor: this proves nothing";
            std::printf("[groom-rest-preparation] %s: %u -> %u strands drawn; pending frame differs from the settled "
                        "one in %u px (repeat floor %u), the new tier in %u px; built %u frame(s) after the gate "
                        "opened, worker %.1f ms, main thread %.1f ms\n",
                        path.Name, settled.StrandsDrawn, settledAfter.StrandsDrawn, pendingDiffers, floor, afterDiffers,
                        waited,
                        static_cast<f64>(published.RestPreparation.LastPrepareMicroseconds) / 1000.0,
                        static_cast<f64>(published.RestPreparation.LastIntegrateMicroseconds) / 1000.0);
            // The waiting frame is the old tier, drawn whole: no hole where the
            // coat was, nothing new.
            EXPECT_LE(pendingDiffers, floor) << "the waiting frame is not the coat it kept, within the repeat floor";
            EXPECT_GT(afterDiffers, floor) << "the new tier is not visible past the repeat floor: this proves nothing";
        }
    }

    // #1895: a coat that changes tier gets a new cache entry and so a new coat
    // volume, which was 83-152 ms of the frame its new tier first drew on the
    // acceptance scene. It now draws its previous tier's volume while a worker
    // bakes the new one -- walked, binned and packed for a coat baked at rest,
    // binned and packed from the drawn pose for a posed one (the acceptance
    // horses). The strand stream's walk and the coat's bake are held one after
    // the other, so each waiting frame is seen. Negative control: with the bake
    // left inline, the new tier's first frame counts a rebuild and starts no
    // preparation.
    TEST_F(GroomRestPreparationEvidenceTest, ACoatChangingTierDrawsItsPreviousVolumeUntilTheWorkerHasBakedItsOwn)
    {
        Tests::EnsureTaskSchedulerStarted();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        GroomRenderPass* pass = Renderer3D::GetGroomRenderPass();
        ASSERT_NE(pass, nullptr);
        auto& groom = m_GroomEntity.GetComponent<GroomComponent>();
        const u32 fullBudget = groom.m_MaxRenderStrands;
        const HeldWorker restore{ *pass, &groom, fullBudget };
        AddLitFibre(m_GroomEntity);
        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };
        const glm::vec3 side = SideEye(); // every waiting frame is seen from here too
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose(eye, 0.0f, 0.10f);
        const auto runUntil = [&](const auto& done)
        {
            const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
            u32 frames = 0;
            do
            {
                RunEditorFramesOn(GetScene(), camera, 1);
                ++frames;
            } while (!done(PassStats()) && std::chrono::steady_clock::now() < deadline);
            return frames;
        };

        struct PathCase
        {
            RenderingPath Path;
            const char* Name;
            u32 Numerator;
            u32 Denominator;
        };
        // A budget per kind and path that no other case in this process builds,
        // so each crossing is to a tier with no stream and no bake yet.
        constexpr std::array<PathCase, 3> kPaths{ { { RenderingPath::Forward, "Forward", 3u, 4u },
                                                    { RenderingPath::ForwardPlus, "ForwardPlus", 3u, 8u },
                                                    { RenderingPath::Deferred, "Deferred", 3u, 16u } } };
        for (const bool atRest : { true, false })
        {
            SCOPED_TRACE(atRest ? "baked at rest" : "baked from its pose");
            groom.m_MaxRenderStrands = fullBudget;
            AddRestBakedCoatShadow(m_GroomEntity, false, atRest);
            for (const PathCase& path : kPaths)
            {
                SCOPED_TRACE(path.Name);
                Renderer3D::GetRendererSettings().Path = path.Path;
                Renderer3D::ApplyRendererSettings();
                const std::string cell = std::string(atRest ? "Rest_" : "Pose_") + path.Name;
                const u32 denominator = atRest ? path.Denominator : path.Denominator * 5u;

                std::vector<u8> before;
                Capture(TestRenderBackend::EvidenceName("GroomCoatPreparationBefore") + cell, eye, 0.0f, 0.10f, before);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                const GroomRenderStats settled = PassStats();
                ASSERT_EQ(settled.GroomsGpuDeformed, 1u);
                ASSERT_GT(settled.CoatShadow.ResolutionInForce, 0u) << "the coat has no volume to begin with";

                // The strand stream's walk, held: the coat keeps its tier (#1839).
                ScopedGate streamGate("GroomCoatPreparationStream");
                pass->SetStreamingStartGate(streamGate);
                groom.m_MaxRenderStrands = std::max(1u, fullBudget * path.Numerator / denominator);
                RunEditorFramesOn(GetScene(), camera, 1);
                ASSERT_EQ(PassStats().RestPreparation.Started, 1u) << "the new tier's stream was not sent to a worker";

                // Released, with the coat's bake held from here: the frame the new
                // tier first draws is the frame an inline bake paid for.
                ScopedGate coatGate("GroomCoatPreparationBake");
                streamGate.Trigger();
                pass->SetStreamingStartGate(coatGate);
                (void)runUntil([](const GroomRenderStats& stats)
                               { return stats.RestPreparation.Published > 0u; });
                const GroomRenderStats newTier = PassStats();
                ASSERT_EQ(newTier.RestPreparation.Published, 1u) << "the new tier's stream was never built";
                EXPECT_EQ(newTier.CoatShadow.Rebuilds, 0u) << "the new tier's coat volume was baked on the main thread";
                EXPECT_EQ(newTier.RestPreparation.CoatVolumesStarted, 1u) << "the new tier's bake was not sent to a worker";
                EXPECT_EQ(newTier.RestPreparation.CoatsOnPreviousVolume, 1u)
                    << "the coat did not draw its previous tier's volume";
                EXPECT_GE(newTier.CoatShadow.DrawnFromDeferredVolume, 1u)
                    << "the coat went unshadowed while its volume was baked";
                EXPECT_EQ(newTier.CoatShadow.ShadowedGrooms, 1u) << "the coat fell back while its volume was baked";
                EXPECT_EQ(newTier.CoatShadow.FallbackGrooms, 0u);

                std::vector<u8> pending;
                Capture(TestRenderBackend::EvidenceName("GroomCoatPreparationPending") + cell, eye, 0.0f, 0.10f, pending,
                        true);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                const GroomRenderStats held = PassStats();
                EXPECT_EQ(held.CoatShadow.Rebuilds, 0u) << "a coat volume was baked while the worker was held";
                EXPECT_EQ(held.RestPreparation.CoatsOnPreviousVolume, 1u);
                EXPECT_EQ(held.RestPreparation.CoatVolumesInFlight, 1u);
                EXPECT_GE(held.CoatShadow.DrawnFromDeferredVolume, 1u);
                EXPECT_EQ(held.CoatShadow.ShadowedGrooms, 1u) << "the coat fell back while its volume was baked";
                EXPECT_NE(held.StrandsDrawn, settled.StrandsDrawn) << "the coat is not on its new tier yet";
                std::vector<u8> pendingSide;
                Capture(TestRenderBackend::EvidenceName("GroomCoatPreparationPendingSide") + cell, side, kSideYaw,
                        kSidePitch, pendingSide, true);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                EXPECT_EQ(PassStats().CoatShadow.Rebuilds, 0u) << "a coat volume was baked while the worker was held";
                EXPECT_EQ(PassStats().RestPreparation.CoatsOnPreviousVolume, 1u);
                EXPECT_EQ(PassStats().CoatShadow.ShadowedGrooms, 1u);

                coatGate.Trigger();
                pass->SetStreamingStartGate(std::nullopt);
                const u32 waited =
                    runUntil([](const GroomRenderStats& stats)
                             { return stats.RestPreparation.CoatVolumesPublished > 0u; });
                const GroomRenderStats installed = PassStats();
                EXPECT_EQ(installed.RestPreparation.CoatVolumesPublished, 1u) << "the worker's volume was never installed";
                EXPECT_EQ(installed.CoatShadow.Rebuilds, 1u) << "installing is the one rebuild the tier makes";
                EXPECT_GT(installed.RestPreparation.LastCoatPrepareMicroseconds, 0u);
                EXPECT_EQ(installed.RestPreparation.CoatsOnPreviousVolume, 0u);

                std::vector<u8> after;
                Capture(TestRenderBackend::EvidenceName("GroomCoatPreparationAfter") + cell, eye, 0.0f, 0.10f, after);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                std::vector<u8> afterAgain;
                Capture("", eye, 0.0f, 0.10f, afterAgain);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                const u32 floor = DifferingPixels(after, afterAgain);
                const GroomRenderStats settledAfter = PassStats();
                EXPECT_EQ(settledAfter.RestPreparation.CoatVolumesInFlight, 0u);
                EXPECT_EQ(settledAfter.RestPreparation.CoatsOnPreviousVolume, 0u);
                EXPECT_EQ(settledAfter.CoatShadow.Rebuilds, 0u) << "the installed volume is rebaked every frame";
                EXPECT_EQ(settledAfter.GroomsGpuDeformed, 1u);

                // The waiting frame is the coat on its new tier, shaded by a
                // volume a little denser or sparser than its own: near the
                // settled frame, not equal to it. The bake itself is the inline
                // bake's byte for byte (GroomPreparationDecisionTest).
                const u32 pendingDiffers = DifferingPixels(pending, after);
                const u32 tierDiffers = DifferingPixels(before, after);
                std::printf("[groom-coat-preparation] %s %s: %u -> %u strands; the waiting frame differs from the settled new "
                            "tier in %u px, the old tier in %u px; installed %u frame(s) after the gate opened, worker "
                            "%.1f ms, main thread %.1f ms"
                            "\n",
                            atRest ? "rest" : "pose", path.Name, settled.StrandsDrawn, settledAfter.StrandsDrawn,
                            pendingDiffers, tierDiffers, waited,
                            static_cast<f64>(installed.RestPreparation.LastCoatPrepareMicroseconds) / 1000.0,
                            static_cast<f64>(installed.RestPreparation.LastCoatInstallMicroseconds) / 1000.0);
                EXPECT_GT(tierDiffers, floor) << "the tier change is not visible past the repeat floor: this proves nothing";

                // THE SHADER SAMPLED THE BORROWED VOLUME: each waiting frame, from
                // both angles, is shaded -- at least half the shadow's own
                // footprint away from the same tier unshadowed. A volume bound
                // but never read leaves the waiting frame the unshadowed coat.
                // How near it comes to the settled frame is the tier gap's, not
                // the sampling's: a pose cell crossing 3000 -> 429 strands
                // borrows a volume seven times as dense, about as far from the
                // coat's own bake as from no shadow (measured on GL, Forward).
                std::vector<u8> afterSide;
                Capture(TestRenderBackend::EvidenceName("GroomCoatPreparationAfterSide") + cell, side, kSideYaw,
                        kSidePitch, afterSide);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                std::vector<u8> afterSideAgain;
                Capture("", side, kSideYaw, kSidePitch, afterSideAgain);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                const u32 floorSide = DifferingPixels(afterSide, afterSideAgain);
                auto& coat = m_GroomEntity.GetComponent<GroomCoatShadowComponent>();
                coat.m_Enabled = false;
                std::vector<u8> unshadowed;
                Capture(TestRenderBackend::EvidenceName("GroomCoatPreparationUnshadowed") + cell, eye, 0.0f, 0.10f,
                        unshadowed);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                std::vector<u8> unshadowedSide;
                Capture(TestRenderBackend::EvidenceName("GroomCoatPreparationUnshadowedSide") + cell, side, kSideYaw,
                        kSidePitch, unshadowedSide);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                coat.m_Enabled = true;
                struct View
                {
                    const char* Name;
                    const std::vector<u8>* Waiting;
                    const std::vector<u8>* Settled;
                    const std::vector<u8>* Unshadowed;
                    u32 Floor; // this view's own repeat floor
                };
                for (const View& view : { View{ "front", &pending, &after, &unshadowed, floor },
                                          View{ "side", &pendingSide, &afterSide, &unshadowedSide, floorSide } })
                {
                    const u32 shadow = DifferingPixels(*view.Settled, *view.Unshadowed);
                    const u32 fromUnshadowed = DifferingPixels(*view.Waiting, *view.Unshadowed);
                    const u32 fromSettled = DifferingPixels(*view.Waiting, *view.Settled);
                    std::printf("[groom-coat-preparation] %s %s %s: the coat shadow moves %u px; the waiting frame "
                                "differs from the unshadowed tier in %u px, from the shaded one in %u px\n",
                                atRest ? "rest" : "pose", path.Name, view.Name, shadow, fromUnshadowed, fromSettled);
                    EXPECT_GT(shadow, std::max(4u * view.Floor, 200u))
                        << view.Name << ": this coat does not answer its self-shadow here: the pixels prove nothing";
                    EXPECT_GT(fromUnshadowed, std::max(4u * view.Floor, shadow / 2u))
                        << view.Name << ": the waiting frame is (nearly) the unshadowed coat -- the borrowed volume "
                                        "did not reach the shader";
                }
            }
        }
    }

    // A pose bake made under a binding that is then replaced under the same
    // handle (a reload) is not installed: the next frame drops it and bakes
    // again under the new binding. The cache key carries the handle, not the
    // binding object, so nothing else would tell them apart. Negative control:
    // without the binding check the held preparation is kept (no restart).
    TEST_F(GroomRestPreparationEvidenceTest, APoseBakeMadeUnderAReplacedBindingIsBakedAgain)
    {
        Tests::EnsureTaskSchedulerStarted();
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        GroomRenderPass* pass = Renderer3D::GetGroomRenderPass();
        ASSERT_NE(pass, nullptr);
        auto& groom = m_GroomEntity.GetComponent<GroomComponent>();
        const u32 fullBudget = groom.m_MaxRenderStrands;
        const HeldWorker restore{ *pass, &groom, fullBudget };
        (void)AddRestBakedCoatShadow(m_GroomEntity, false, false);
        AddLitFibre(m_GroomEntity);
        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };
        const glm::vec3 side = SideEye();
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose(eye, 0.0f, 0.10f);
        const auto runUntil = [&](const auto& done)
        {
            const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
            do
            {
                RunEditorFramesOn(GetScene(), camera, 1);
            } while (!done(PassStats()) && std::chrono::steady_clock::now() < deadline);
        };
        RunEditorFrames(camera, 2);
        ASSERT_GT(PassStats().CoatShadow.ResolutionInForce, 0u) << "the coat has no volume to begin with";

        // The tier change, its stream released and its coat bake held, as in
        // ACoatChangingTierDrawsItsPreviousVolumeUntilTheWorkerHasBakedItsOwn.
        ScopedGate streamGate("GroomReloadedBindingStream");
        pass->SetStreamingStartGate(streamGate);
        groom.m_MaxRenderStrands = std::max(1u, fullBudget * 3u / 7u);
        RunEditorFramesOn(GetScene(), camera, 1);
        ASSERT_EQ(PassStats().RestPreparation.Started, 1u) << "the new tier's stream was not sent to a worker";
        ScopedGate coatGate("GroomReloadedBindingBake");
        streamGate.Trigger();
        pass->SetStreamingStartGate(coatGate);
        runUntil([](const GroomRenderStats& stats)
                 { return stats.RestPreparation.Published > 0u; });
        ASSERT_EQ(PassStats().RestPreparation.CoatVolumesStarted, 1u) << "the pose bake was not sent to a worker";

        // The binding, cooked again and put under the same handle.
        std::vector<u8> bytes;
        GroomBindingBuildStats buildStats;
        std::string reason;
        Ref<GroomBindingAsset> cooked;
        ASSERT_TRUE(GroomBindingCooker::CookPair(*m_Groom, BodyView(), "EvidenceBody", GroomBindingBuildSettings{}, bytes,
                                                 cooked, buildStats, reason))
            << reason;
        Ref<GroomBindingAsset> replacement;
        ASSERT_TRUE(GroomBindingSerializer::DecodeFromBytes(bytes.data(), bytes.size(), replacement, reason)) << reason;
        // A reload keeps the handle; only the asset managers may set one, so the
        // test reaches the protected setter through a derived class's member
        // pointer (no engine API added for it).
        struct HandleAccess : Asset
        {
            static void Set(Asset& asset, AssetHandle handle)
            {
                (asset.*(&HandleAccess::SetHandle))(handle);
            }
        };
        HandleAccess::Set(*replacement, m_BindingHandle);
        (void)AssetManager::AddMemoryOnlyAsset<GroomBindingAsset>(replacement);
        m_Binding = replacement;

        RunEditorFramesOn(GetScene(), camera, 1);
        const GroomRenderStats reloaded = PassStats();
        std::printf("[groom-coat-preparation] binding replaced: %u started, %u in flight, %u on the previous volume, "
                    "%u rebuilds\n",
                    static_cast<u32>(reloaded.RestPreparation.CoatVolumesStarted),
                    static_cast<u32>(reloaded.RestPreparation.CoatVolumesInFlight),
                    static_cast<u32>(reloaded.RestPreparation.CoatsOnPreviousVolume),
                    static_cast<u32>(reloaded.CoatShadow.Rebuilds));
        EXPECT_EQ(reloaded.RestPreparation.CoatVolumesStarted, 1u)
            << "the pose bake made under the replaced binding was kept, not baked again";
        EXPECT_EQ(reloaded.RestPreparation.CoatVolumesInFlight, 1u) << "more than the one new bake is in flight";
        EXPECT_EQ(reloaded.RestPreparation.CoatsOnPreviousVolume, 1u)
            << "the coat stopped drawing its borrowed volume when the binding was replaced";
        EXPECT_EQ(reloaded.CoatShadow.Rebuilds, 0u) << "the reload baked the coat on the main thread";
        EXPECT_EQ(reloaded.CoatShadow.ShadowedGrooms, 1u) << "the coat fell back when the binding was replaced";

        // What it draws while the new bake is held, from two angles.
        std::vector<u8> pending;
        Capture(TestRenderBackend::EvidenceName("GroomCoatReloadPending") + "Front", eye, 0.0f, 0.10f, pending, true);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        std::vector<u8> pendingSide;
        Capture(TestRenderBackend::EvidenceName("GroomCoatReloadPending") + "Side", side, kSideYaw, kSidePitch,
                pendingSide, true);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        EXPECT_EQ(PassStats().RestPreparation.CoatsOnPreviousVolume, 1u);
        EXPECT_EQ(PassStats().CoatShadow.Rebuilds, 0u) << "a coat volume was baked while the worker was held";

        coatGate.Trigger();
        pass->SetStreamingStartGate(std::nullopt);
        runUntil([](const GroomRenderStats& stats)
                 { return stats.RestPreparation.CoatVolumesPublished > 0u; });
        const GroomRenderStats installed = PassStats();
        EXPECT_EQ(installed.RestPreparation.CoatVolumesPublished, 1u) << "the new bake was never installed";
        EXPECT_EQ(installed.RestPreparation.CoatVolumesFailed, 0u);
        EXPECT_EQ(installed.CoatShadow.ShadowedGrooms, 1u);

        std::vector<u8> after;
        Capture(TestRenderBackend::EvidenceName("GroomCoatReloadAfter") + "Front", eye, 0.0f, 0.10f, after);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        std::vector<u8> afterAgain;
        Capture("", eye, 0.0f, 0.10f, afterAgain);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        const u32 floor = DifferingPixels(after, afterAgain);
        std::vector<u8> afterSide;
        Capture(TestRenderBackend::EvidenceName("GroomCoatReloadAfter") + "Side", side, kSideYaw, kSidePitch, afterSide);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        std::vector<u8> afterSideAgain;
        Capture("", side, kSideYaw, kSidePitch, afterSideAgain);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        const u32 floorSide = DifferingPixels(afterSide, afterSideAgain);
        auto& coat = m_GroomEntity.GetComponent<GroomCoatShadowComponent>();
        coat.m_Enabled = false;
        std::vector<u8> unshadowed;
        Capture(TestRenderBackend::EvidenceName("GroomCoatReloadUnshadowed") + "Front", eye, 0.0f, 0.10f, unshadowed);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        std::vector<u8> unshadowedSide;
        Capture(TestRenderBackend::EvidenceName("GroomCoatReloadUnshadowed") + "Side", side, kSideYaw, kSidePitch,
                unshadowedSide);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        coat.m_Enabled = true;
        struct View
        {
            const char* Name;
            const std::vector<u8>* Waiting;
            const std::vector<u8>* Settled;
            const std::vector<u8>* Unshadowed;
            u32 Floor; // this view's own repeat floor
        };
        for (const View& view : { View{ "front", &pending, &after, &unshadowed, floor },
                                  View{ "side", &pendingSide, &afterSide, &unshadowedSide, floorSide } })
        {
            const u32 shadow = DifferingPixels(*view.Settled, *view.Unshadowed);
            const u32 fromUnshadowed = DifferingPixels(*view.Waiting, *view.Unshadowed);
            const u32 fromSettled = DifferingPixels(*view.Waiting, *view.Settled);
            std::printf("[groom-coat-preparation] binding replaced, %s: the coat shadow moves %u px; the waiting frame "
                        "differs from the unshadowed coat in %u px, from the installed bake in %u px (floor %u)\n",
                        view.Name, shadow, fromUnshadowed, fromSettled, view.Floor);
            EXPECT_GT(shadow, std::max(4u * view.Floor, 200u))
                << view.Name << ": this coat does not answer its self-shadow here: the pixels prove nothing";
            EXPECT_GT(fromUnshadowed, std::max(4u * view.Floor, shadow / 2u))
                << view.Name << ": the coat went unshadowed while its bake was redone under the new binding";
        }
    }

    // A benchmark row carries a frame's groom work only if that frame drew
    // grooms: one that drew none leaves GetStats() describing the last that
    // did -- a warm-up bake, before the first measured frame too -- and its row
    // must report no rebuilds. Negative control: a tick the render did not
    // start from (the once-per-process static it replaced) copies the bake.
    TEST_F(GroomRestPreparationEvidenceTest, ABenchmarkRowCarriesNoGroomWorkFromAFrameThatDrewNoGrooms)
    {
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        (void)AddRestBakedCoatShadow(m_GroomEntity);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
        do
        {
            RunEditorFramesOn(GetScene(), camera, 1);
        } while (PassStats().CoatShadow.Rebuilds == 0u && std::chrono::steady_clock::now() < deadline);
        ASSERT_GT(PassStats().CoatShadow.Rebuilds, 0u) << "no warm-up frame baked the coat";

        // The measured frame draws no grooms.
        auto& groom = m_GroomEntity.GetComponent<GroomComponent>();
        groom.m_RenderStrands = false;
        const u64 before = Benchmark::GroomFrameTick();
        RunEditorFramesOn(GetScene(), camera, 1);
        groom.m_RenderStrands = true;
        ASSERT_EQ(Benchmark::GroomFrameTick(), before) << "the frame drew grooms after all: this proves nothing";
        ASSERT_GT(PassStats().CoatShadow.Rebuilds, 0u) << "the stats no longer describe the warm-up: this proves nothing";

        Benchmark::MeasuredFrame sample;
        Benchmark::SnapshotSceneStreaming(GetScene(), sample, before);
        EXPECT_EQ(sample.GroomCoatRebuilds, 0u) << "the row carries the warm-up's coat bake";
        EXPECT_EQ(sample.GroomCoatBakeMicroseconds, 0u) << "the row carries the warm-up's bake time";
    }

    TEST_F(GroomRestPreparationEvidenceTest, ACoatDestroyedWhileItsNextTierIsPreparedDropsThePreparation)
    {
        Tests::EnsureTaskSchedulerStarted();
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        GroomRenderPass* pass = Renderer3D::GetGroomRenderPass();
        ASSERT_NE(pass, nullptr);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        // In flight: RunEditorFrames would wait out the held preparation.
        const auto run = [&](u32 frames)
        { RunEditorFramesOn(GetScene(), camera, frames); };

        // The cache is process-wide: what an earlier test left goes first.
        EvictUnused(run);

        // A second wearer, on the same stream until it alone changes tier.
        Entity twin = GetScene().CreateEntity("GroomLeavesMidPreparation");
        twin.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
        twin.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());
        // On the worker path from the twin's first frame: a coat remembers the
        // tier it drew only there, and with none to keep it builds inline.
        auto& twinGroom = twin.GetComponent<GroomComponent>();
        HeldWorker restore{ *pass, &twinGroom, twinGroom.m_MaxRenderStrands };
        run(2u);
        ASSERT_EQ(PassStats().GroomsGpuDeformed, 2u);
        ASSERT_EQ(PassStats().Memory.RestStreams, 1u) << "the two wearers share one stream";

        ScopedGate gate("GroomRestPreparationDeparture");
        pass->SetStreamingStartGate(gate);
        twinGroom.m_MaxRenderStrands /= 2u;
        run(1u);
        const GroomRenderStats preparing = PassStats();
        ASSERT_EQ(preparing.RestPreparation.InFlight, 1u);
        ASSERT_EQ(preparing.RestPreparation.CoatsOnPreviousTier, 1u);
        EXPECT_GT(RepresentationStreaming::Get().GetStats().StagingCpuBytes, 0u) << "the preparation holds no staging";
        const u64 cancelledBefore = preparing.RestPreparation.Cancelled;

        // The coat leaves while its preparation waits: nothing asks for it any
        // more, so it is dropped and gives its staging back -- after one frame
        // of grace, since a view that does not draw a coat may run before the
        // one that does.
        restore.Groom = nullptr;
        GetScene().DestroyEntity(twin);
        run(1u);
        EXPECT_EQ(PassStats().RestPreparation.InFlight, 1u) << "dropped within its frame of grace";
        run(1u);
        const GroomRenderStats dropped = PassStats();
        EXPECT_EQ(dropped.RestPreparation.InFlight, 0u);
        EXPECT_EQ(dropped.RestPreparation.Cancelled, cancelledBefore + 1u);
        EXPECT_EQ(RepresentationStreaming::Get().GetStats().StagingCpuBytes, 0u) << "the dropped preparation kept its staging";
        EXPECT_EQ(dropped.GroomsGpuDeformed, 1u) << "the coat that stayed lost its draw";

        // A QUEUED cancellation: the gate held the task before it ran, so
        // opening it now runs only the task's wrapper, whose Queued -> Running
        // check fails -- it prepares nothing. Nothing is built and no staging
        // comes back late. A preparation cancelled while RUNNING is
        // ARunningPreparationWhoseCoatLeftIsReapedNotBuilt.
        gate.Trigger();
        pass->SetStreamingStartGate(std::nullopt);
        u32 published = 0;
        for (u32 frame = 0; frame < 4u; ++frame)
        {
            run(1u);
            published += PassStats().RestPreparation.Published;
            EXPECT_EQ(PassStats().CacheBuilds, 0u);
        }
        EXPECT_EQ(published, 0u) << "a preparation nobody wanted was built";
        EXPECT_EQ(PassStats().Memory.RestStreams, 1u);
        EXPECT_EQ(PassStats().RestPreparation.InFlight, 0u);
        EXPECT_EQ(RepresentationStreaming::Get().GetStats().StagingCpuBytes, 0u);
    }

    // A preparation cancelled while its worker RUNS: the worker is held inside
    // the job (SetRestPreparationRunningHook, past the Queued -> Running check),
    // the coat that asked is destroyed, and the worker is let go. Its late
    // result is reaped, not built: no stream, its staging returned only once
    // the worker is back, and nothing it holds outlives it.
    TEST_F(GroomRestPreparationEvidenceTest, ARunningPreparationWhoseCoatLeftIsReapedNotBuilt)
    {
        Tests::EnsureTaskSchedulerStarted();
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        GroomRenderPass* pass = Renderer3D::GetGroomRenderPass();
        ASSERT_NE(pass, nullptr);
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        const auto run = [&](u32 frames)
        { RunEditorFramesOn(GetScene(), camera, frames); };
        EvictUnused(run);

        Entity twin = GetScene().CreateEntity("GroomLeavesMidRun");
        twin.AddComponent<GroomComponent>(m_GroomEntity.GetComponent<GroomComponent>());
        twin.AddComponent<GroomBindingComponent>(m_GroomEntity.GetComponent<GroomBindingComponent>());
        auto& twinGroom = twin.GetComponent<GroomComponent>();
        HeldWorker restore{ *pass, &twinGroom, twinGroom.m_MaxRenderStrands };
        run(2u);
        ASSERT_EQ(PassStats().GroomsGpuDeformed, 2u);

        // The worker, held inside the job. Released however the test leaves:
        // a worker left blocked would hang the queue's shutdown.
        struct Held
        {
            std::atomic<bool> Entered{ false };
            std::binary_semaphore Release{ 0 };
        };
        const auto held = std::make_shared<Held>();
        struct ReleaseOnExit
        {
            GroomRenderPass& Pass;
            std::shared_ptr<Held> State;
            bool Released = false;
            void Release()
            {
                if (!Released)
                {
                    Released = true;
                    State->Release.release();
                }
            }
            ~ReleaseOnExit()
            {
                Pass.SetRestPreparationRunningHook({});
                Release();
            }
        } release{ *pass, held };
        pass->SetRestPreparationRunningHook(
            [held]
            {
                held->Entered.store(true);
                held->Release.acquire();
            });

        twinGroom.m_MaxRenderStrands /= 2u;
        run(1u);
        ASSERT_EQ(PassStats().RestPreparation.InFlight, 1u);
        pass->SetRestPreparationRunningHook({}); // only this preparation is held
        const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
        while (!held->Entered.load() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }
        ASSERT_TRUE(held->Entered.load()) << "the preparation never started running";
        const u64 cancelledBefore = PassStats().RestPreparation.Cancelled;

        // The coat leaves while its worker runs: dropped after its frame of
        // grace, the worker abandoned -- its staging stays reserved, since the
        // worker still holds what it was counted for.
        restore.Groom = nullptr;
        GetScene().DestroyEntity(twin);
        run(2u);
        const GroomRenderStats dropped = PassStats();
        EXPECT_EQ(dropped.RestPreparation.InFlight, 0u);
        EXPECT_EQ(dropped.RestPreparation.Cancelled, cancelledBefore + 1u);
        EXPECT_GT(RepresentationStreaming::Get().GetStats().StagingCpuBytes, 0u)
            << "the running worker's staging was given back before it returned";
        EXPECT_EQ(dropped.GroomsGpuDeformed, 1u) << "the coat that stayed lost its draw";

        // Let go: it finishes its preparation and is reaped, never built.
        release.Release();
        u32 published = 0;
        const auto reapDeadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
        do
        {
            run(1u);
            published += PassStats().RestPreparation.Published;
            EXPECT_EQ(PassStats().CacheBuilds, 0u) << "the abandoned preparation was built";
        } while (RepresentationStreaming::Get().GetStats().StagingCpuBytes != 0u &&
                 std::chrono::steady_clock::now() < reapDeadline);
        EXPECT_EQ(published, 0u) << "a preparation nobody wanted was built";
        EXPECT_EQ(RepresentationStreaming::Get().GetStats().StagingCpuBytes, 0u)
            << "the abandoned worker's staging never came back";
        EXPECT_EQ(PassStats().Memory.RestStreams, 1u);
        EXPECT_EQ(PassStats().RestPreparation.InFlight, 0u);
    }

    // A coat whose LOD step changes cross-fades from the tier it leaves (#1612).
    // Kept on that tier while the worker prepares the next one, it must not run
    // the fade's window out on the kept tier and then switch hard: the fade
    // waits, and runs once the new tier's stream exists.
    TEST_F(GroomRestPreparationEvidenceTest, AKeptCoatsCrossFadeWaitsForItsNewTier)
    {
        Tests::EnsureTaskSchedulerStarted();
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        ASSERT_GE(Renderer3D::GetRendererSettings().GroomLodCrossFadeFrames, 4u);
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        GroomRenderPass* pass = Renderer3D::GetGroomRenderPass();
        ASSERT_NE(pass, nullptr);
        auto& groom = m_GroomEntity.GetComponent<GroomComponent>();
        HeldWorker restore{ *pass, &groom, groom.m_MaxRenderStrands };
        auto& lod = m_GroomEntity.AddComponent<GroomLodComponent>();
        lod.m_Enabled = true;
        lod.m_CardPixelSize = 0.5f; // strands only: the step is the hand-over
        lod.m_MeshPixelSize = 0.5f;
        lod.m_Hysteresis = 0.0f;
        lod.m_HoldFrames = 0;
        lod.m_VisibilitySteps = 4;
        lod.m_SimulationSteps = 0;
        lod.m_ShadowSteps = 0;
        lod.m_VisibilityFullPixelSize = 1.0f; // any size is full detail
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose({ 0.0f, 0.9f, 4.6f }, 0.0f, 0.10f);
        const auto run = [&](u32 frames)
        { RunEditorFramesOn(GetScene(), camera, frames); };
        run(24u);
        const GroomRenderStats settled = PassStats();
        ASSERT_EQ(settled.Lod.CrossFading, 0u);
        ASSERT_EQ(settled.RestPreparation.InFlight, 0u);

        ScopedGate gate("GroomRestPreparationCrossFade");
        pass->SetStreamingStartGate(gate);
        lod.m_VisibilityFullPixelSize = 16384.0f; // the same size is now a coarser step
        const u32 fadeFrames = Renderer3D::GetRendererSettings().GroomLodCrossFadeFrames;
        for (u32 frame = 0; frame < fadeFrames + 4u; ++frame)
        {
            run(1u);
            const GroomRenderStats held = PassStats();
            ASSERT_EQ(held.RestPreparation.CoatsOnPreviousTier, 1u) << "frame " << frame;
            EXPECT_EQ(held.Lod.CrossFading, 0u) << "frame " << frame << ": the fade ran on the kept tier";
            EXPECT_EQ(held.StrandsDrawn, settled.StrandsDrawn) << "frame " << frame;
        }

        gate.Trigger();
        pass->SetStreamingStartGate(std::nullopt);
        const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
        while (PassStats().RestPreparation.Published == 0u && std::chrono::steady_clock::now() < deadline)
        {
            run(1u);
        }
        ASSERT_EQ(PassStats().RestPreparation.Published, 1u);
        u32 fadingFrames = PassStats().Lod.CrossFading;
        for (u32 frame = 0; frame < fadeFrames + 4u; ++frame)
        {
            run(1u);
            fadingFrames += PassStats().Lod.CrossFading;
        }
        EXPECT_GT(fadingFrames, 0u) << "the coat switched to its new tier without the fade";
        EXPECT_EQ(PassStats().Lod.CrossFading, 0u) << "the fade never finished";
        EXPECT_LT(PassStats().StrandsDrawn, settled.StrandsDrawn) << "the coat never reached its coarser step";
        m_GroomEntity.RemoveComponent<GroomLodComponent>();
    }

    // A held tier keeps the shadow step it drew with. The incoming decision's
    // step belongs to the tier it asks for: applied to the held one, it baked
    // the held volume coarser -- a rebuild, on the frame the hold exists to
    // spare (a held CARD tier takes no step at all, GroomLod's card branch;
    // this fixture's groom has no card level, so the strand case stands for
    // it: what is held is whatever step the tier drew with). Negative control:
    // without the restore, the held volume drops a resolution and rebuilds.
    TEST_F(GroomRestPreparationEvidenceTest, AHeldTierKeepsTheShadowStepItDrewWith)
    {
        Tests::EnsureTaskSchedulerStarted();
        Renderer3D::GetRendererSettings().Path = RenderingPath::Forward;
        Renderer3D::ApplyRendererSettings();
        SetBodyPose(55.0f);
        SetBindingEnabled(true);
        GroomRenderPass* pass = Renderer3D::GetGroomRenderPass();
        ASSERT_NE(pass, nullptr);
        auto& groom = m_GroomEntity.GetComponent<GroomComponent>();
        HeldWorker restore{ *pass, &groom, groom.m_MaxRenderStrands };
        auto& coat = AddRestBakedCoatShadow(m_GroomEntity);
        coat.m_MaxLodSteps = 2u;
        coat.m_PixelSizeForLod0 = 1.0f; // the coat's own LOD keeps step 0: only the shadow axis moves it
        AddLitFibre(m_GroomEntity);
        auto& lod = m_GroomEntity.AddOrReplaceComponent<GroomLodComponent>();
        lod.m_Enabled = true;
        lod.m_CardPixelSize = 0.5f; // strands only
        lod.m_MeshPixelSize = 0.5f;
        lod.m_Hysteresis = 0.0f;
        lod.m_HoldFrames = 0;
        lod.m_VisibilitySteps = 4;
        lod.m_SimulationSteps = 0;
        lod.m_ShadowSteps = 2;
        lod.m_VisibilityFullPixelSize = 1.0f; // any size is full detail
        lod.m_ShadowFullPixelSize = 1.0f;
        const glm::vec3 eye{ 0.0f, 0.9f, 4.6f };
        const glm::vec3 side = SideEye();
        EditorCamera camera(60.0f, static_cast<f32>(kWidth) / static_cast<f32>(kHeight), 0.05f, 1000.0f);
        camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
        camera.SetPose(eye, 0.0f, 0.10f);
        const auto run = [&](u32 frames)
        { RunEditorFramesOn(GetScene(), camera, frames); };
        struct PathCase
        {
            RenderingPath Path;
            const char* Name;
            u32 VisibilitySteps; // the coarser tier it crosses to: one no earlier path built
        };
        constexpr std::array<PathCase, 3> kPaths{ { { RenderingPath::Forward, "Forward", 4u },
                                                    { RenderingPath::ForwardPlus, "ForwardPlus", 3u },
                                                    { RenderingPath::Deferred, "Deferred", 2u } } };
        for (const PathCase& path : kPaths)
        {
            SCOPED_TRACE(path.Name);
            Renderer3D::GetRendererSettings().Path = path.Path;
            Renderer3D::ApplyRendererSettings();
            const std::string cell = std::string("_") + path.Name;
            // Back to full detail on the tier the first path settled.
            lod.m_VisibilitySteps = path.VisibilitySteps;
            lod.m_VisibilityFullPixelSize = 1.0f;
            lod.m_ShadowFullPixelSize = 1.0f;
            run(24u);
            const GroomRenderStats settled = PassStats();
            const u32 fullResolution = settled.CoatShadow.ResolutionInForce;
            ASSERT_GT(fullResolution, 0u) << "the coat has no volume to begin with";
            ASSERT_EQ(settled.RestPreparation.InFlight, 0u);
            ASSERT_EQ(settled.RestPreparation.CoatsOnPreviousTier, 0u);
            std::vector<u8> before;
            Capture(TestRenderBackend::EvidenceName("GroomHeldShadowStepBefore") + "Front" + cell, eye, 0.0f, 0.10f,
                    before, true);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            std::vector<u8> beforeAgain;
            Capture("", eye, 0.0f, 0.10f, beforeAgain, true);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            std::vector<u8> beforeSide;
            Capture(TestRenderBackend::EvidenceName("GroomHeldShadowStepBefore") + "Side" + cell, side, kSideYaw,
                    kSidePitch, beforeSide, true);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            std::vector<u8> beforeSideAgain;
            Capture("", side, kSideYaw, kSidePitch, beforeSideAgain, true);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            const u32 floor = DifferingPixels(before, beforeAgain);
            const u32 floorSide = DifferingPixels(beforeSide, beforeSideAgain);

            // The decision now asks for a coarser visibility tier (a new
            // stream, held on the worker) AND two shadow steps.
            ScopedGate gate("GroomHeldShadowStep");
            pass->SetStreamingStartGate(gate);
            lod.m_VisibilityFullPixelSize = 16384.0f;
            lod.m_ShadowFullPixelSize = 16384.0f;
            for (u32 frame = 0; frame < 8u; ++frame) // past the coat LOD's three-frame coarsening hold
            {
                run(1u);
                const GroomRenderStats held = PassStats();
                ASSERT_EQ(held.RestPreparation.CoatsOnPreviousTier, 1u) << "frame " << frame;
                EXPECT_EQ(held.CoatShadow.ResolutionInForce, fullResolution)
                    << "frame " << frame << ": the held tier's volume took the incoming tier's shadow step";
                EXPECT_EQ(held.CoatShadow.Rebuilds, 0u) << "frame " << frame << ": the held tier's volume was rebuilt";
            }
            std::vector<u8> held;
            Capture(TestRenderBackend::EvidenceName("GroomHeldShadowStepHeld") + "Front" + cell, eye, 0.0f, 0.10f, held,
                    true);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            std::vector<u8> heldSide;
            Capture(TestRenderBackend::EvidenceName("GroomHeldShadowStepHeld") + "Side" + cell, side, kSideYaw,
                    kSidePitch, heldSide, true);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
            EXPECT_EQ(PassStats().RestPreparation.CoatsOnPreviousTier, 1u);
            const u32 heldDiffers = DifferingPixels(before, held);
            const u32 heldSideDiffers = DifferingPixels(beforeSide, heldSide);

            // Released: the new tier draws with the step it asked for.
            gate.Trigger();
            pass->SetStreamingStartGate(std::nullopt);
            const auto deadline = std::chrono::steady_clock::now() + Tests::kLoadHookFailAfter;
            while ((PassStats().RestPreparation.CoatsOnPreviousTier != 0u ||
                    PassStats().CoatShadow.ResolutionInForce == fullResolution) &&
                   std::chrono::steady_clock::now() < deadline)
            {
                run(1u);
            }
            const u32 coarserResolution = PassStats().CoatShadow.ResolutionInForce;
            std::printf("[groom-rest-preparation] held shadow step, %s: %u voxels across held (front %u px, side %u "
                        "px from the settled frame; floors %u, %u), %u once the new tier drew\n",
                        path.Name, fullResolution, heldDiffers, heldSideDiffers, floor, floorSide, coarserResolution);
            EXPECT_LT(coarserResolution, fullResolution)
                << "the new tier never took its shadow step: the held case proves nothing";
            EXPECT_LE(heldDiffers, floor) << "the held frame is not the settled coat, within the repeat floor";
            EXPECT_LE(heldSideDiffers, floorSide) << "from the side, the held frame is not the settled coat";
        }
        m_GroomEntity.RemoveComponent<GroomLodComponent>();
    }
} // namespace OloEngine::Tests
