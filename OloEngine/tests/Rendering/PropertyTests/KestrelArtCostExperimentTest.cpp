// =============================================================================
// KestrelArtCostExperimentTest.cpp
//
// OLO_TEST_LAYER: plumbing
//
// A timing tool, not a regression test (#1930): it runs only when OLO_KESTREL_ART_COST is set or
// the gtest filter names KestrelArtCost (how the RX 5600 XT runner's gtest_filter dispatch input
// reaches it), under a `fleet.py gpu claim --kind timing` in the night window on the dev box.
//
//   OLO_KESTREL_ART_COST=1 OloEngine-Tests --gtest_filter=KestrelArtCost.*
//   gh workflow run gpu-conformance-amd.yml --ref <branch> -f gtest_filter='KestrelArtCost.*'
//
// Three studies, each against an empty control scene that is otherwise identical (sun, snow
// ground, camera path), arms run in alternating order between repeats so a positional effect
// cannot be charged to an arm:
//
//   VirtualGeometryVsAutoLod: 50 and 200 huts, drawn as MeshComponent + auto-LOD chain or as
//     VirtualMeshComponent, on the deferred path (the only one virtual geometry draws on), at
//     #1733's five strategy poses and one close pose. The question for #654: does virtual
//     geometry beat the classic chain on GPU time, memory or close-view quality?
//   SliceSetCost: 40 resort buildings and three lift lines (towers, stations, carriers) on the
//     forward path KESTREL's presets use: the art's GPU time and memory at the strategy poses,
//     for #1757's budget table.
//   ReferenceAssetCost: the three reference assets of #2147, each alone at the count the asset
//     catalogue plans for, beside #1930's hut at the same count: what the per-kind budgets cost.
//
// Results go to assets/benchmark/captures/kestrel-art-cost/<backend>.json (git-ignored) and to
// stdout; close-pose frames to assets/tests/visual/KestrelArtCost_*.png for the quality call.
// =============================================================================
#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"
#include "TestTempDir.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Benchmark/BenchmarkCapture.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "TestPaths.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>
#include <unordered_map>
#include <string>
#include <utility>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;
        using Json = nlohmann::json;

        constexpr u32 kWidth = 1920;
        constexpr u32 kHeight = 1080;
        constexpr u32 kWarmFrames = 60;
        constexpr u32 kMeasuredFrames = 120;
        constexpr u32 kRepeats = 2;

        struct Pose
        {
            const char* Id;
            f32 Distance;
            f32 PitchDegrees;
        };
        // #1733's strategy views (Benchmarks/mountain.yaml): 70 degree field of view, the
        // distances to the station pivot, the pitches; and a close look at the nearest model.
        constexpr Pose kPoses[] = {
            { "station", 50.0f, 60.0f },
            { "slope", 250.0f, 60.0f },
            { "valley", 1000.0f, 60.0f },
            { "ridge", 4000.0f, 30.0f },
            { "massif", 8000.0f, 84.693f },
            { "close", 14.0f, 18.0f },
        };

        // Asked for by name: the environment variable, or a gtest filter whose POSITIVE patterns
        // name the suite (a whole-suite run never does, and "*-KestrelArtCost.*" excludes it).
        bool Requested()
        {
            if (std::getenv("OLO_KESTREL_ART_COST"))
                return true;
            const std::string filter = ::testing::GTEST_FLAG(filter);
            return filter.substr(0, filter.find('-')).find("KestrelArtCost") != std::string::npos;
        }

        fs::path KestrelDir()
        {
            return fs::path{ OLO_TEST_EDITOR_ROOT } / "KestrelProject";
        }

        // A resolved frame can remain current for several ticks while the
        // next query is pending. Count its frame and pass timings together,
        // exactly once, and never charge a warmup frame to the sample.
        bool AcceptFrame(const Benchmark::MeasuredFrame& frame, u64& lastFrame)
        {
            if (!frame.Gpu.IsValid() || frame.GpuFrameId <= lastFrame)
                return false;
            lastFrame = frame.GpuFrameId;
            return true;
        }

        struct Stats
        {
            f64 MedianMs = 0.0, P95Ms = 0.0;
            u32 ValidFrames = 0;
            u64 GpuResidentBytes = 0;
            u32 DrawCalls = 0;
            std::vector<std::pair<std::string, f64>> Passes; // median per top-level pass
        };

        Stats Summarise(const std::vector<Benchmark::MeasuredFrame>& frames)
        {
            Stats out;
            std::vector<f64> gpu;
            for (const auto& frame : frames)
            {
                if (frame.Gpu.IsValid())
                    gpu.push_back(frame.Gpu.GpuMs);
                out.GpuResidentBytes = std::max(out.GpuResidentBytes, frame.GpuResidentBytes);
                out.DrawCalls = frame.DrawCalls;
            }
            out.ValidFrames = static_cast<u32>(gpu.size());
            std::unordered_map<std::string, std::vector<f64>> passes;
            for (const auto& frame : frames)
                for (const auto& pass : frame.GpuPasses)
                    if (!pass.IsSubPass && pass.Sample.IsValid())
                        passes[pass.Name.ToStdString()].push_back(pass.Sample.GpuMs);
            for (auto& [name, values] : passes)
            {
                std::ranges::sort(values);
                out.Passes.emplace_back(name, values[values.size() / 2]);
            }
            std::ranges::sort(out.Passes, [](const auto& a, const auto& b)
                              { return a.second > b.second; });
            if (!gpu.empty())
            {
                std::ranges::sort(gpu);
                out.MedianMs = gpu[gpu.size() / 2];
                out.P95Ms = gpu[std::min(gpu.size() - 1, static_cast<sizet>(std::ceil(0.95 * static_cast<f64>(gpu.size()))) - 1)];
            }
            return out;
        }

        void WriteFrame(const std::string& name, std::vector<u8> rgba, u32 w, u32 h)
        {
            // ReadbackComposite returns rows bottom-up in both processes (checked by looking at
            // the GL and Vulkan PNGs; DogPlayEvidenceTest flips the same way): turn them over.
            {
                for (u32 y = 0; y < h / 2; ++y)
                    std::swap_ranges(rgba.begin() + static_cast<std::ptrdiff_t>(y) * w * 4, rgba.begin() + static_cast<std::ptrdiff_t>(y + 1) * w * 4,
                                     rgba.begin() + static_cast<std::ptrdiff_t>(h - 1 - y) * w * 4);
            }
            const fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            (void)::stbi_write_png((dir / (name + ".png")).string().c_str(), static_cast<int>(w), static_cast<int>(h), 4, rgba.data(), static_cast<int>(w) * 4);
        }
    } // namespace

    TEST(ArtCostSampling, IgnoresWarmupRepeatedAndInvalidGpuFrames)
    {
        u64 lastFrame = 60;
        Benchmark::MeasuredFrame sample{};
        sample.Gpu = GpuTimingSample::Measured(1.0);
        sample.GpuFrameId = 60;
        EXPECT_FALSE(AcceptFrame(sample, lastFrame));
        sample.GpuFrameId = 61;
        EXPECT_TRUE(AcceptFrame(sample, lastFrame));
        EXPECT_FALSE(AcceptFrame(sample, lastFrame));
        sample.GpuFrameId = 62;
        sample.Gpu = {};
        EXPECT_FALSE(AcceptFrame(sample, lastFrame));
        sample.Gpu = GpuTimingSample::Measured(2.0);
        EXPECT_TRUE(AcceptFrame(sample, lastFrame));
    }

    class KestrelArtCost : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            if (!Requested())
                return;
            m_Root = TempDir("kestrel-art-cost") / "KestrelProject";
            for (const char* sub : { "Models", "Materials" })
            {
                fs::create_directories(m_Root / "Assets" / sub);
                fs::copy(KestrelDir() / "Assets" / sub, m_Root / "Assets" / sub, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
            }
            m_PreviousProject = Project::GetActive();
            m_PreviousManager = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            ProjectConfig config;
            config.AssetDirectory = "Assets";
            ASSERT_TRUE(Project::NewInMemory(m_Root, config));
            m_Manager = Ref<EditorAssetManager>::Create();
            m_Manager->Initialize(false);
            Project::SetAssetManager(m_Manager);
            m_ProjectSet = true;

            Entity camera = GetScene().CreateEntity("Camera");
            auto& cam = camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);
            cam.Camera.SetPerspectiveVerticalFOV(glm::radians(70.0f));
            cam.Camera.SetPerspectiveNearClip(0.5f);
            cam.Camera.SetPerspectiveFarClip(60000.0f);
            m_Camera = camera;

            Entity ground = GetScene().CreateEntity("Snow");
            ground.AddComponent<MeshComponent>(MeshPrimitives::CreateCube()->GetMeshSource());
            auto& gt = ground.GetComponent<TransformComponent>();
            gt.Translation = { 0.0f, -0.5f, 0.0f };
            gt.Scale = { 30000.0f, 1.0f, 30000.0f };
            auto& snow = ground.AddComponent<MaterialComponent>().m_Material;
            snow.SetBaseColorFactor({ 0.80f, 0.83f, 0.88f, 1.0f });
            snow.SetRoughnessFactor(0.75f);
            snow.SetMetallicFactor(0.0f);

            Entity sun = GetScene().CreateEntity("WinterSun");
            auto& dl = sun.AddComponent<DirectionalLightComponent>();
            dl.m_Color = { 1.0f, 0.95f, 0.88f };
            dl.m_Intensity = 3.0f;
            dl.m_Direction = glm::normalize(glm::vec3(-0.45f, -0.6f, -0.65f));

            EnableRendering(kWidth, kHeight);
        }

        void TearDown() override
        {
            m_Placed.clear();
            RendererAttachedTest::TearDown();
            m_Models.clear();
            m_Manager.Reset();
            if (m_ProjectSet)
                Project::RestoreActive(m_PreviousProject, m_PreviousManager);
        }

        struct Model
        {
            AssetHandle Handle = 0;
            Ref<MeshSource> Source;
            LODGroupComponent Lods;
            bool HasLods = false;
        };

        Model& Load(const std::string& relative)
        {
            if (auto it = m_Models.find(relative); it != m_Models.end())
                return it->second;
            Model model;
            model.Handle = m_Manager->ImportAsset(m_Root / "Assets" / relative);
            model.Source = AssetManager::GetAsset<MeshSource>(model.Handle);
            EXPECT_TRUE(model.Source) << relative;
            // One auto-LOD chain per model, shared by every instance, as the editor's import builds it.
            Entity probe = GetScene().CreateEntity("LodProbe");
            probe.AddComponent<MeshComponent>(model.Source);
            if (ModelImporter::EnsureAutoLODGroup(probe))
            {
                // The probe keeps the chain's generated assets alive (destroying an entity
                // releases them); the copies share its levels and own nothing.
                model.Lods = probe.GetComponent<LODGroupComponent>();
                model.Lods.m_AutoGenerated = false;
                model.Lods.m_GeneratedLODHandles.Empty();
                model.HasLods = true;
            }
            probe.RemoveComponent<MeshComponent>();
            return m_Models.emplace(relative, std::move(model)).first->second;
        }

        void Place(const std::string& relative, const glm::vec3& at, f32 yawDegrees, bool virtualGeometry)
        {
            Model& model = Load(relative);
            Entity entity = GetScene().CreateEntity(relative);
            auto& tc = entity.GetComponent<TransformComponent>();
            tc.Translation = at;
            tc.SetRotation(glm::angleAxis(glm::radians(yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f)));
            if (virtualGeometry)
            {
                entity.AddComponent<VirtualMeshComponent>().m_MeshSource = model.Handle;
            }
            else
            {
                entity.AddComponent<MeshComponent>(model.Source);
                if (model.HasLods)
                    entity.AddComponent<LODGroupComponent>(model.Lods);
            }
            m_Placed.push_back(entity);
        }

        // A batch as the game draws towers and carriers (Presentation/LiftVisuals.cpp): one mesh,
        // its one material, no level of detail and no shadow.
        void PlaceInstanced(const std::string& relative, const std::vector<glm::vec3>& sites)
        {
            Model& model = Load(relative);
            ASSERT_TRUE(model.Source);
            Entity entity = GetScene().CreateEntity(relative);
            auto& batch = entity.AddComponent<InstancedMeshComponent>();
            batch.MeshSource = model.Source;
            batch.OverrideMaterial = model.Source->GetImportedMaterialForSubmesh(0);
            batch.CastShadows = false;
            for (sizet i = 0; i < sites.size(); ++i)
            {
                InstanceData instance{};
                instance.Transform = glm::translate(glm::mat4(1.0f), sites[i]);
                instance.PrevTransform = instance.Transform;
                instance.Normal = glm::mat4(1.0f);
                instance.Color = glm::vec4(1.0f);
                instance.StableID = i + 1;
                batch.Instances.Add(instance);
            }
            m_Placed.push_back(entity);
        }

        void Clear()
        {
            for (Entity& entity : m_Placed)
                GetScene().DestroyEntity(entity);
            m_Placed.clear();
        }

        void Aim(const glm::vec3& target, f32 distance, f32 pitchDegrees, f32 yawDegrees)
        {
            const f32 pitch = glm::radians(pitchDegrees), yaw = glm::radians(yawDegrees);
            const glm::vec3 offset = distance * glm::vec3(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch));
            auto& tc = m_Camera.GetComponent<TransformComponent>();
            tc.Translation = target + offset;
            tc.SetRotation(glm::quatLookAt(glm::normalize(-offset), glm::vec3(0.0f, 1.0f, 0.0f)));
        }

        Stats Measure(const Pose& pose, const glm::vec3& target, const glm::vec3& closeTarget)
        {
            const bool close = std::string_view(pose.Id) == "close";
            Aim(close ? closeTarget : target, pose.Distance, pose.PitchDegrees, close ? 35.0f : 0.0f);
            std::cout << "  warming " << pose.Id << std::endl;
            RunFrames(kWarmFrames);
            u64 lastFrame = Benchmark::SnapshotTimingValidity().CurrentFrameId;
            std::vector<Benchmark::MeasuredFrame> frames;
            frames.reserve(kMeasuredFrames);
            // A device without a working timer must fail the experiment
            // instead of spinning indefinitely or publishing a zero median.
            constexpr u32 maxAttempts = 3 * kMeasuredFrames;
            for (u32 i = 0; i < maxAttempts && frames.size() < kMeasuredFrames; ++i)
            {
                RunFrames(1);
                auto frame = Benchmark::SnapshotMeasuredFrame(pose.Id, i, 0.0);
                if (AcceptFrame(frame, lastFrame))
                    frames.push_back(std::move(frame));
            }
            return Summarise(frames);
        }

        Json Row(const std::string& arm, u32 repeat, const Pose& pose, const Stats& s)
        {
            std::cout << fmt::format("{:<22} r{} {:<7} gpu median {:7.3f} ms  p95 {:7.3f} ms  ({} valid)  resident {:8.1f} MiB  draws {}\n", arm, repeat,
                                     pose.Id, s.MedianMs, s.P95Ms, s.ValidFrames, static_cast<f64>(s.GpuResidentBytes) / (1024.0 * 1024.0), s.DrawCalls);
            std::string top;
            Json passes = Json::object();
            for (sizet i = 0; i < s.Passes.size(); ++i)
            {
                passes[s.Passes[i].first] = s.Passes[i].second;
                if (i < 4)
                    top += fmt::format("{} {:.2f}  ", s.Passes[i].first, s.Passes[i].second);
            }
            std::cout << "    passes: " << top << "\n";
            return Json{ { "passes", passes }, { "arm", arm }, { "repeat", repeat }, { "pose", pose.Id }, { "gpuMedianMs", s.MedianMs }, { "gpuP95Ms", s.P95Ms }, { "validFrames", s.ValidFrames }, { "gpuResidentBytes", s.GpuResidentBytes }, { "drawCalls", s.DrawCalls } };
        }

        void Save(const std::string& study, const Json& rows)
        {
            const fs::path dir = fs::path("assets") / "benchmark" / "captures" / "kestrel-art-cost";
            fs::create_directories(dir);
            Json out{ { "study", study }, { "backend", TestRenderBackend::EvidenceName("") }, { "rows", rows } };
            std::ofstream(dir / (study + "_" + TestRenderBackend::EvidenceName("x") + ".json")) << out.dump(1);
        }

        void SetPath(RenderingPath path)
        {
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
        }

        fs::path m_Root;
        Ref<EditorAssetManager> m_Manager;
        Ref<Project> m_PreviousProject;
        Ref<AssetManagerBase> m_PreviousManager;
        bool m_ProjectSet = false;
        Entity m_Camera;
        std::unordered_map<std::string, Model> m_Models;
        std::vector<Entity> m_Placed;
    };

    TEST_F(KestrelArtCost, VirtualGeometryVsAutoLod)
    {
        if (!Requested())
            GTEST_SKIP() << "a timing tool: set OLO_KESTREL_ART_COST=1 or name KestrelArtCost in --gtest_filter, under a timing claim";
        OLO_ENSURE_GPU_OR_SKIP();
        const RenderingPath previous = Renderer3D::GetRendererSettings().Path;
        SetPath(RenderingPath::Deferred);

        // A hamlet: up to 200 huts on a jittered 24 m grid, 10 across and 20 deep.
        std::mt19937 rng(1930);
        std::uniform_real_distribution<f32> jitter(-5.0f, 5.0f), yaw(0.0f, 360.0f);
        std::vector<std::pair<glm::vec3, f32>> sites;
        for (int row = 0; row < 20; ++row)
            for (int col = 0; col < 10; ++col)
                sites.push_back({ glm::vec3(-108.0f + 24.0f * static_cast<f32>(col) + jitter(rng), 0.0f, -228.0f + 24.0f * static_cast<f32>(row) + jitter(rng)), yaw(rng) });
        const glm::vec3 centre(0.0f, 0.0f, 0.0f);
        const glm::vec3 closeTarget = sites[95].first + glm::vec3(0.0f, 2.0f, 0.0f);

        struct Arm
        {
            std::string Name;
            u32 Huts;
            bool Virtual;
        };
        const std::vector<Arm> arms = { { "Control", 0, false }, { "AutoLod50", 50, false }, { "Virtual50", 50, true }, { "AutoLod200", 200, false }, { "Virtual200", 200, true } };
        // OLO_KESTREL_ART_COST_ARMS=Virtual50,AutoLod200 runs only those arms, in that order, once.
        std::vector<Arm> chosen = arms;
        u32 repeats = kRepeats;
        if (const char* only = std::getenv("OLO_KESTREL_ART_COST_ARMS"))
        {
            chosen.clear();
            std::string list(only);
            for (sizet start = 0; start <= list.size();)
            {
                const sizet end = std::min(list.find(',', start), list.size());
                for (const Arm& arm : arms)
                    if (arm.Name == list.substr(start, end - start))
                        chosen.push_back(arm);
                start = end + 1;
            }
            repeats = 1;
        }
        Json rows = Json::array();
        for (u32 repeat = 0; repeat < repeats; ++repeat)
        {
            for (sizet k = 0; k < chosen.size(); ++k)
            {
                const Arm& arm = chosen[repeat % 2 == 0 ? k : chosen.size() - 1 - k];
                Clear();
                // The 50-hut arms take every fourth site, so they spread over the same area.
                for (u32 i = 0; i < arm.Huts; ++i)
                {
                    const auto& [at, angle] = sites[arm.Huts == 50 ? i * 4 : i];
                    Place("Models/Buildings/Hut/Hut.gltf", at, angle, arm.Virtual);
                }
                for (const Pose& pose : kPoses)
                {
                    const Stats s = Measure(pose, centre, closeTarget);
                    ASSERT_EQ(s.ValidFrames, kMeasuredFrames) << pose.Id << " has too few distinct GPU samples";
                    rows.push_back(Row(arm.Name, repeat, pose, s));
                    if (repeat == 0 && std::string_view(pose.Id) == "close")
                    {
                        std::vector<u8> frame;
                        u32 w = 0, h = 0;
                        if (ReadbackComposite(frame, w, h))
                            WriteFrame(TestRenderBackend::EvidenceName("KestrelArtCost_" + arm.Name) + "Deferred_close", frame, w, h);
                    }
                }
            }
        }
        Clear();
        Save("VirtualGeometryVsAutoLod", rows);
        SetPath(previous);
    }

    TEST_F(KestrelArtCost, SliceSetCost)
    {
        if (!Requested())
            GTEST_SKIP() << "a timing tool: set OLO_KESTREL_ART_COST=1 or name KestrelArtCost in --gtest_filter, under a timing claim";
        OLO_ENSURE_GPU_OR_SKIP();
        const RenderingPath previous = Renderer3D::GetRendererSettings().Path;
        SetPath(RenderingPath::Forward);

        const char* buildings[] = { "Models/Buildings/Hut/Hut.gltf", "Models/Buildings/TicketOffice/TicketOffice.gltf",
                                    "Models/Buildings/SkiSchool/SkiSchool.gltf", "Models/Buildings/Restaurant/Restaurant.gltf",
                                    "Models/Buildings/FirstAidHut/FirstAidHut.gltf", "Models/Buildings/Parking/Parking.gltf" };
        struct Line
        {
            const char* Dir;
            f32 Gauge, RopeY, X;
            u32 Carriers;
        };
        const Line lines[] = { { "SingleChair", 2.4f, 8.91f, -150.0f, 80 }, { "DoubleChair", 4.2f, 10.91f, 0.0f, 80 }, { "TBar", 3.0f, 7.41f, 150.0f, 60 } };
        const auto placeSet = [&]
        {
            // A village of 40 buildings, 45 m apart, around the bottom of three 600 m lift lines.
            for (int i = 0; i < 40; ++i)
                Place(buildings[i % 6], glm::vec3(-180.0f + 45.0f * static_cast<f32>(i % 8), 0.0f, 120.0f + 45.0f * static_cast<f32>(i / 8)), static_cast<f32>((i * 37) % 360), false);
            for (const Line& line : lines)
            {
                const std::string base = std::string("Models/Lifts/") + line.Dir + "/" + line.Dir;
                Place(base + "ValleyStation.gltf", { line.X, 0.0f, 100.0f }, 180.0f, false);
                Place(base + "TopStation.gltf", { line.X, 0.0f, -500.0f }, 180.0f, false);
                for (int t = 0; t < 10; ++t)
                    Place(base + "Tower.gltf", { line.X, 0.0f, 60.0f - 55.0f * static_cast<f32>(t) }, 0.0f, false);
                for (u32 c = 0; c < line.Carriers; ++c)
                {
                    const f32 z = 90.0f - 590.0f * static_cast<f32>(c % (line.Carriers / 2)) / static_cast<f32>(line.Carriers / 2);
                    const f32 side = c < line.Carriers / 2 ? 1.0f : -1.0f;
                    Place(base + "Carrier.gltf", { line.X + side * line.Gauge * 0.5f, line.RopeY - 0.5f, z }, 0.0f, false);
                }
            }
        };
        const glm::vec3 centre(0.0f, 0.0f, -100.0f);
        const glm::vec3 closeTarget(0.0f, 3.0f, 100.0f);
        Json rows = Json::array();
        for (u32 repeat = 0; repeat < kRepeats; ++repeat)
        {
            for (int k = 0; k < 2; ++k)
            {
                const bool withSet = (k == 0) == (repeat % 2 == 1);
                Clear();
                if (withSet)
                    placeSet();
                for (const Pose& pose : kPoses)
                {
                    const Stats s = Measure(pose, centre, closeTarget);
                    ASSERT_EQ(s.ValidFrames, kMeasuredFrames) << pose.Id << " has too few distinct GPU samples";
                    rows.push_back(Row(withSet ? "SliceSet" : "Control", repeat, pose, s));
                }
            }
        }
        Clear();
        Save("SliceSetCost", rows);
        SetPath(previous);
    }

    TEST_F(KestrelArtCost, ReferenceAssetCost)
    {
        if (!Requested())
            GTEST_SKIP() << "a timing tool: set OLO_KESTREL_ART_COST=1 or name KestrelArtCost in --gtest_filter, under a timing claim";
        OLO_ENSURE_GPU_OR_SKIP();
        const RenderingPath previous = Renderer3D::GetRendererSettings().Path;
        SetPath(RenderingPath::Forward);

        // Counts: OloEditor/KestrelProject/docs/content/asset-catalogue.md.
        const auto grid = [](int count, int columns, f32 step, f32 height)
        {
            std::vector<glm::vec3> sites;
            for (int i = 0; i < count; ++i)
                sites.emplace_back((static_cast<f32>(i % columns) - 0.5f * static_cast<f32>(columns - 1)) * step, height, 60.0f - static_cast<f32>(i / columns) * step);
            return sites;
        };
        const auto placeAll = [&](const char* model, const std::vector<glm::vec3>& sites)
        {
            for (sizet i = 0; i < sites.size(); ++i)
                Place(model, sites[i], static_cast<f32>((i * 37) % 360), false);
        };
        struct Arm
        {
            const char* Name;
            std::function<void()> Fill;
        };
        const std::vector<Arm> arms = {
            { "Control", [] {} },
            { "Hut40", [&]
              { placeAll("Models/Buildings/Hut/Hut.gltf", grid(40, 8, 22.0f, 0.0f)); } },
            { "TicketOffice40", [&]
              { placeAll("Models/Buildings/TicketOffice/TicketOffice.gltf", grid(40, 8, 22.0f, 0.0f)); } },
            { "TicketOfficeSnow40", [&]
              { placeAll("Models/Buildings/TicketOffice/TicketOfficeSnow.gltf", grid(40, 8, 22.0f, 0.0f)); } },
            { "Tower190Instanced", [&]
              { PlaceInstanced("Models/Lifts/SingleChair/SingleChairTower.gltf", grid(190, 10, 55.0f, 0.0f)); } },
            { "Tower190Lod", [&]
              { placeAll("Models/Lifts/SingleChair/SingleChairTower.gltf", grid(190, 10, 55.0f, 0.0f)); } },
            // Ten lifts, two stations each. The game still draws its stations from boxes (#1744);
            // this is what the models would cost in their place.
            { "Station20", [&]
              {
                  placeAll("Models/Lifts/SingleChair/SingleChairValleyStation.gltf", grid(10, 5, 40.0f, 0.0f));
                  auto uphill = grid(10, 5, 40.0f, 0.0f);
                  for (glm::vec3& site : uphill)
                      site.z -= 80.0f;
                  placeAll("Models/Lifts/SingleChair/SingleChairTopStation.gltf", uphill);
              } },
            { "Chair800Instanced", [&]
              { PlaceInstanced("Models/Lifts/SingleChair/SingleChairCarrier.gltf", grid(800, 20, 12.0f, 9.0f)); } },
            { "Chair800Lod", [&]
              { placeAll("Models/Lifts/SingleChair/SingleChairCarrier.gltf", grid(800, 20, 12.0f, 9.0f)); } },
            { "SkiRack60", [&]
              { placeAll("Models/Props/SkiRack/SkiRack.gltf", grid(60, 10, 9.0f, 0.0f)); } },
        };
        const glm::vec3 centre(0.0f, 0.0f, 0.0f);
        const glm::vec3 closeTarget(0.0f, 2.0f, 60.0f);
        Json rows = Json::array();
        for (u32 repeat = 0; repeat < kRepeats; ++repeat)
        {
            for (sizet k = 0; k < arms.size(); ++k)
            {
                const Arm& arm = arms[repeat % 2 == 0 ? k : arms.size() - 1 - k];
                Clear();
                arm.Fill();
                for (const Pose& pose : kPoses)
                {
                    if (pose.Distance > 2000.0f)
                        continue; // at 4 and 8 km none of these is a pixel wide
                    const Stats s = Measure(pose, centre, closeTarget);
                    ASSERT_EQ(s.ValidFrames, kMeasuredFrames) << pose.Id << " has too few distinct GPU samples";
                    rows.push_back(Row(arm.Name, repeat, pose, s));
                }
            }
        }
        Clear();
        Save("ReferenceAssetCost", rows);
        SetPath(previous);
    }
} // namespace OloEngine::Tests
