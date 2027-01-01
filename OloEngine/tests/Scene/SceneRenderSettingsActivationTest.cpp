#include "OloEnginePCH.h"

// OLO_TEST_LAYER: unit
// =============================================================================
// SceneRenderSettingsActivationTest — unit test (headless, no GL).
//
// Pins SceneTransition::ApplySceneRenderSettings, the one seam every host
// activates a scene's render settings through (issue #1563): the editor's
// scene open, the editor's Play-mode scene switch, and OloRuntime's initial
// load, reload and script-driven switch.
//
// The shipped runtime used to load a scene and start it without publishing any
// of the settings blocks Renderer3D draws from (eight, since skin diffusion
// joined them in issue #1689), so an authored exposure,
// upscale request or fog loaded fine and was never seen. These tests drive the
// seam the way the runtime does — a scene file through LoadSceneFile — and
// read back the renderer's effective settings:
//
//   * every block reaches Renderer3D, not only post-processing,
//   * a second activation replaces the first scene's values instead of
//     leaving any of them behind,
//   * the quality tier lands ON TOP of the authored values, as in the editor,
//   * the manifest's tier block round-trips, because the shipped game only
//     knows the project's tier through game.manifest,
//   * the authored rendering path (issue #1601) is one of those settings: it
//     survives every form a scene travels in, a file without the key means
//     Forward, and a value this build does not know fails the load.
//
// The graph half of #1601 (the path actually rebuilding the render graph, SSR
// and SSGI engaging) needs a GL context and lives in
// TemporalLongSequenceEvidenceTest.AuthoredPathSelectsTheGraphThroughSceneActivation.
// =============================================================================

#include <gtest/gtest.h>
#include "TestTempDir.h"

#include "OloEngine/Groom/GroomLod.h"
#include "OloEngine/Project/ProjectSerializer.h"
#include "OloEngine/Renderer/QualityTiering.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <yaml-cpp/yaml.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using namespace OloEngine;

namespace
{
    // A scene whose every renderer-mirrored block differs from its default.
    [[nodiscard]] Ref<Scene> AuthoredScene()
    {
        Ref<Scene> scene = Scene::Create();
        Entity camera = scene->CreateEntity("Camera");
        camera.AddComponent<CameraComponent>().Primary = true;

        auto& pp = scene->GetPostProcessSettings();
        pp.Exposure = 2.5f;
        pp.Upscale = UpscaleMode::Quality;
        pp.Technique = UpscalerTechnique::Temporal;
        pp.BloomEnabled = true;
        pp.DOFEnabled = true;

        scene->GetFogSettings().Enabled = true;
        scene->GetFogSettings().Density = 0.07f;
        scene->GetSnowSettings().Enabled = true;
        scene->GetWindSettings().Enabled = true;
        scene->GetWindSettings().Speed = 11.0f;
        scene->GetSnowAccumulationSettings().Enabled = true;
        scene->GetSnowEjectaSettings().Enabled = true;
        scene->GetSkinDiffusionSettings().Enabled = false;
        scene->GetSkinDiffusionSettings().Quality = SkinDiffusionQuality::High;
        scene->GetSkinDiffusionSettings().DepthRejectionScale = 3.5f;
        scene->GetSkinDiffusionSettings().RadiusScale = 1.75f;
        scene->GetPrecipitationSettings().Enabled = true;
        scene->GetPrecipitationSettings().Intensity = 0.9f;
        return scene;
    }

    [[nodiscard]] Ref<Scene> DefaultScene()
    {
        Ref<Scene> scene = Scene::Create();
        Entity camera = scene->CreateEntity("Camera");
        camera.AddComponent<CameraComponent>().Primary = true;
        return scene;
    }
} // namespace

class SceneRenderSettingsActivationTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        m_Saved = SceneTransition::SceneRenderSettings::CaptureRenderer();
        m_SavedShadow = Renderer3D::GetShadowMap().GetSettings();
        m_SavedRenderer = Renderer3D::GetRendererSettings();
        // Start from a renderer that has seen no scene, so a value that reaches
        // it can only have come through the seam.
        SceneTransition::SceneRenderSettings{}.PublishToRenderer();
        m_Root = OloEngine::Tests::TempDir("scene-render-settings");
    }

    void TearDown() override
    {
        m_Saved.PublishToRenderer();
        Renderer3D::GetShadowMap().SetSettings(m_SavedShadow);
        Renderer3D::GetRendererSettings() = m_SavedRenderer;
        // ApplySceneRenderSettings rebuilds the live graph when Renderer3D is up
        // (a GL suite earlier in the run); put the graph back on the restored path.
        if (Renderer3D::HasInitialized())
            Renderer3D::ApplyRendererSettings();
        std::error_code ec;
        std::filesystem::remove_all(m_Root, ec);
    }

    [[nodiscard]] std::string ReadText(const std::string& name) const
    {
        std::ifstream in(m_Root / (name + ".olo"));
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    }

    void WriteText(const std::string& name, const std::string& text) const
    {
        std::ofstream(m_Root / (name + ".olo"), std::ios::trunc) << text;
    }

    // Save `scene` and load it back the way the runtime does.
    [[nodiscard]] Ref<Scene> RoundTrip(const Ref<Scene>& scene, const std::string& name) const
    {
        const auto path = m_Root / (name + ".olo");
        EXPECT_TRUE(SceneSerializer(scene).Serialize(path));
        auto loaded = SceneTransition::LoadSceneFile(path, /*requirePrimaryCamera=*/true);
        EXPECT_TRUE(loaded) << loaded.Error.ToView();
        return loaded.LoadedScene;
    }

    SceneTransition::SceneRenderSettings m_Saved;
    ShadowSettings m_SavedShadow;
    RendererSettings m_SavedRenderer;
    std::filesystem::path m_Root;
};

TEST_F(SceneRenderSettingsActivationTest, EveryAuthoredBlockReachesTheRenderer)
{
    const Ref<Scene> scene = RoundTrip(AuthoredScene(), "Authored");
    ASSERT_TRUE(scene);

    SceneTransition::ApplySceneRenderSettings(*scene, nullptr);

    const auto& pp = Renderer3D::GetPostProcessSettings();
    EXPECT_FLOAT_EQ(pp.Exposure, 2.5f);
    EXPECT_EQ(pp.Upscale, UpscaleMode::Quality);
    EXPECT_EQ(pp.Technique, UpscalerTechnique::Temporal);
    EXPECT_TRUE(pp.DOFEnabled);
    EXPECT_TRUE(Renderer3D::GetFogSettings().Enabled);
    EXPECT_FLOAT_EQ(Renderer3D::GetFogSettings().Density, 0.07f);
    EXPECT_TRUE(Renderer3D::GetSnowSettings().Enabled);
    EXPECT_TRUE(Renderer3D::GetWindSettings().Enabled);
    EXPECT_FLOAT_EQ(Renderer3D::GetWindSettings().Speed, 11.0f);
    EXPECT_TRUE(Renderer3D::GetSnowAccumulationSettings().Enabled);
    EXPECT_TRUE(Renderer3D::GetSnowEjectaSettings().Enabled);
    const auto& skin = Renderer3D::GetSkinDiffusionSettings();
    EXPECT_FALSE(skin.Enabled);
    EXPECT_EQ(skin.Quality, SkinDiffusionQuality::High);
    EXPECT_FLOAT_EQ(skin.DepthRejectionScale, 3.5f);
    EXPECT_FLOAT_EQ(skin.RadiusScale, 1.75f);
    EXPECT_TRUE(Renderer3D::GetPrecipitationSettings().Enabled);
    EXPECT_FLOAT_EQ(Renderer3D::GetPrecipitationSettings().Intensity, 0.9f);
}

// An older scene file has no SkinDiffusionSettings node: it loads at the
// struct's defaults, and the renderer is reset to them on activation.
TEST_F(SceneRenderSettingsActivationTest, SceneWithoutSkinDiffusionNodeLoadsDefaults)
{
    EXPECT_TRUE(SceneSerializer(AuthoredScene()).Serialize(m_Root / "Skin.olo"));
    std::string text = ReadText("Skin");
    const auto at = text.find("SkinDiffusionSettings:");
    ASSERT_NE(at, std::string::npos);
    // Drop the node and its indented children, which end at the next top-level key.
    auto end = text.find('\n', at);
    while (end != std::string::npos && end + 1 < text.size() && text[end + 1] == ' ')
        end = text.find('\n', end + 1);
    ASSERT_NE(end, std::string::npos);
    text.erase(at, end + 1 - at);
    ASSERT_EQ(text.find("SkinDiffusionSettings"), std::string::npos);
    WriteText("Skin", text);

    const auto loaded = SceneTransition::LoadSceneFile(m_Root / "Skin.olo", /*requirePrimaryCamera=*/true);
    ASSERT_TRUE(loaded) << loaded.Error.ToView();
    EXPECT_EQ(loaded.LoadedScene->GetSkinDiffusionSettings(), SkinDiffusionSettings{});

    SceneTransition::ApplySceneRenderSettings(*loaded.LoadedScene, nullptr);
    EXPECT_EQ(Renderer3D::GetSkinDiffusionSettings(), SkinDiffusionSettings{});
}

// Every field survives the scene file, and a corrupt value is repaired.
TEST_F(SceneRenderSettingsActivationTest, SkinDiffusionSettingsRoundTripThroughTheSceneFile)
{
    const Ref<Scene> scene = RoundTrip(AuthoredScene(), "SkinRoundTrip");
    ASSERT_TRUE(scene);
    const auto& skin = scene->GetSkinDiffusionSettings();
    EXPECT_FALSE(skin.Enabled);
    EXPECT_EQ(skin.Quality, SkinDiffusionQuality::High);
    EXPECT_FLOAT_EQ(skin.DepthRejectionScale, 3.5f);
    EXPECT_FLOAT_EQ(skin.RadiusScale, 1.75f);

    std::string text = ReadText("SkinRoundTrip");
    const std::string quality = "Quality: 2";
    const auto at = text.find(quality, text.find("SkinDiffusionSettings"));
    ASSERT_NE(at, std::string::npos);
    text.replace(at, quality.size(), "Quality: 99");
    const std::string radius = "RadiusScale: 1.75";
    const auto rat = text.find(radius);
    ASSERT_NE(rat, std::string::npos);
    text.replace(rat, radius.size(), "RadiusScale: .nan");
    WriteText("SkinRoundTrip", text);

    const auto loaded = SceneTransition::LoadSceneFile(m_Root / "SkinRoundTrip.olo", /*requirePrimaryCamera=*/true);
    ASSERT_TRUE(loaded) << loaded.Error.ToView();
    const auto& repaired = loaded.LoadedScene->GetSkinDiffusionSettings();
    EXPECT_EQ(repaired.Quality, SkinDiffusionQuality::Medium);
    EXPECT_TRUE(std::isfinite(repaired.RadiusScale));
    EXPECT_FLOAT_EQ(repaired.RadiusScale, 1.0f);
}

TEST_F(SceneRenderSettingsActivationTest, SpatialUpscaleRequestReachesTheRenderer)
{
    Ref<Scene> authored = AuthoredScene();
    authored->GetPostProcessSettings().Upscale = UpscaleMode::Performance;
    authored->GetPostProcessSettings().Technique = UpscalerTechnique::Spatial;
    const Ref<Scene> scene = RoundTrip(authored, "Spatial");
    ASSERT_TRUE(scene);

    SceneTransition::ApplySceneRenderSettings(*scene, nullptr);

    EXPECT_EQ(Renderer3D::GetPostProcessSettings().Upscale, UpscaleMode::Performance);
    EXPECT_EQ(Renderer3D::GetPostProcessSettings().Technique, UpscalerTechnique::Spatial);
}

// Reload and script-driven switching both reactivate through the seam; the
// incoming scene's values must replace the outgoing scene's, defaults included.
TEST_F(SceneRenderSettingsActivationTest, SwitchingScenesReplacesTheOutgoingScenesSettings)
{
    const Ref<Scene> first = RoundTrip(AuthoredScene(), "First");
    const Ref<Scene> second = RoundTrip(DefaultScene(), "Second");
    ASSERT_TRUE(first && second);

    SceneTransition::ApplySceneRenderSettings(*first, nullptr);
    ASSERT_FLOAT_EQ(Renderer3D::GetPostProcessSettings().Exposure, 2.5f);

    SceneTransition::ApplySceneRenderSettings(*second, nullptr);

    const PostProcessSettings defaults;
    EXPECT_FLOAT_EQ(Renderer3D::GetPostProcessSettings().Exposure, defaults.Exposure);
    EXPECT_EQ(Renderer3D::GetPostProcessSettings().Upscale, defaults.Upscale);
    EXPECT_FALSE(Renderer3D::GetFogSettings().Enabled);
    EXPECT_FALSE(Renderer3D::GetWindSettings().Enabled);
    EXPECT_FALSE(Renderer3D::GetPrecipitationSettings().Enabled);
    EXPECT_EQ(Renderer3D::GetSkinDiffusionSettings(), SkinDiffusionSettings{});
}

// The editor has always overlaid the project's tier on a loaded scene; the
// runtime now does the same. The tier owns its fields, and only those.
TEST_F(SceneRenderSettingsActivationTest, QualityTierOverridesOnlyTheFieldsItOwns)
{
    const Ref<Scene> scene = RoundTrip(AuthoredScene(), "Tiered");
    ASSERT_TRUE(scene);

    QualityTieringSettings tier = GetPresetSettings(QualityPreset::High);
    tier.Preset = QualityPreset::Custom;
    tier.BloomEnabled = false;
    tier.DOFEnabled = false;
    tier.ShadowResolution = 1024;

    SceneTransition::ApplySceneRenderSettings(*scene, &tier);

    const auto& pp = Renderer3D::GetPostProcessSettings();
    EXPECT_FALSE(pp.BloomEnabled) << "the tier's bloom switch must win over the authored one";
    EXPECT_FALSE(pp.DOFEnabled) << "the tier's DOF switch must win over the authored one";
    EXPECT_EQ(Renderer3D::GetShadowMap().GetSettings().Resolution, 1024u);
    EXPECT_FLOAT_EQ(pp.Exposure, 2.5f) << "exposure is not a tier field";
    EXPECT_EQ(pp.Upscale, UpscaleMode::Quality) << "upscale is not a tier field";
    EXPECT_TRUE(Renderer3D::GetFogSettings().Enabled);
}

// The shipped game has no .oloproj; game.manifest carries the tier. The block
// must round-trip, and a non-finite value must not get through.
TEST_F(SceneRenderSettingsActivationTest, ManifestTierBlockRoundTrips)
{
    QualityTieringSettings written = GetPresetSettings(QualityPreset::Low);
    written.Preset = QualityPreset::Custom;
    written.BloomEnabled = true;
    written.SSAORadius = 1.25f;
    written.GTAOWideRadius = 0.0f;
    written.ShadowResolution = 2048;
    written.DDGIEnabled = true;
    written.DDGIBudgetScale = 0.75f;
    written.AnimalSchedulingEnabled = false;
    written.AnimalFrameBudgetUnits = 1234.0f;
    written.GroomDetailBias = 1.75f;
    written.MountainShade = MountainShadeQuality::Off;
    written.MaterialAnisotropy = 3;

    YAML::Emitter out;
    out << YAML::BeginMap << YAML::Key << "QualityTiering" << YAML::Value;
    SerializeQualityTiering(out, written);
    out << YAML::EndMap;

    QualityTieringSettings read;
    DeserializeQualityTiering(YAML::Load(out.c_str())["QualityTiering"], read);
    EXPECT_EQ(read.Preset, QualityPreset::Custom);
    EXPECT_TRUE(read.BloomEnabled);
    EXPECT_FLOAT_EQ(read.SSAORadius, 1.25f);
    EXPECT_FLOAT_EQ(read.GTAOWideRadius, 0.0f) << "the wide steps (#2359) came back on";
    EXPECT_EQ(read.ShadowResolution, 2048u);
    EXPECT_TRUE(read.DDGIEnabled) << "Low seeds DDGI off; the written Custom value must win";
    EXPECT_FLOAT_EQ(read.DDGIBudgetScale, 0.75f);
    EXPECT_FALSE(read.AnimalSchedulingEnabled);
    EXPECT_FLOAT_EQ(read.AnimalFrameBudgetUnits, 1234.0f);
    EXPECT_FLOAT_EQ(read.GroomDetailBias, 1.75f) << "the groom detail bias (#1616) did not round-trip";
    EXPECT_EQ(read.MountainShade, MountainShadeQuality::Off) << "the mountain shade (#2173) did not round-trip";
    EXPECT_EQ(read.MaterialAnisotropy, 3u) << "the material anisotropy (#2168) did not round-trip";

    // A file from before #2168 loads as its preset's degree; one out of range is clamped.
    QualityTieringSettings lowAnisotropy;
    DeserializeQualityTiering(YAML::Load("Preset: Low\n"), lowAnisotropy);
    EXPECT_EQ(lowAnisotropy.MaterialAnisotropy, GetPresetSettings(QualityPreset::Low).MaterialAnisotropy);
    QualityTieringSettings hugeAnisotropy;
    DeserializeQualityTiering(YAML::Load("Preset: Custom\nMaterialAnisotropy: 1000\n"), hugeAnisotropy);
    EXPECT_EQ(hugeAnisotropy.MaterialAnisotropy, kMaterialAnisotropyMax);

    QualityTieringSettings hostile;
    DeserializeQualityTiering(YAML::Load("Preset: Custom\nSSAORadius: .nan\nGTAOPower: .inf\n"), hostile);
    EXPECT_TRUE(std::isfinite(hostile.SSAORadius));
    EXPECT_TRUE(std::isfinite(hostile.GTAOPower));

    // The groom detail bias (#1616): a file written before it existed loads as
    // the preset's (1 on Custom and High, the authored behaviour), a non-finite
    // one keeps the preset's, and one out of range is clamped into it.
    EXPECT_FLOAT_EQ(hostile.GroomDetailBias, 1.0f) << "a missing key must load as the neutral bias";
    QualityTieringSettings lowFile;
    DeserializeQualityTiering(YAML::Load("Preset: Low\n"), lowFile);
    EXPECT_FLOAT_EQ(lowFile.GroomDetailBias, GetPresetSettings(QualityPreset::Low).GroomDetailBias);
    QualityTieringSettings nanBias;
    DeserializeQualityTiering(YAML::Load("Preset: Custom\nGroomDetailBias: .nan\n"), nanBias);
    EXPECT_FLOAT_EQ(nanBias.GroomDetailBias, 1.0f);
    QualityTieringSettings hugeBias;
    DeserializeQualityTiering(YAML::Load("Preset: Custom\nGroomDetailBias: 1000\n"), hugeBias);
    EXPECT_FLOAT_EQ(hugeBias.GroomDetailBias, kGroomDetailBiasMax);
}

// ---- the authored rendering path (issue #1601) ------------------------------

namespace
{
    // A different path than `path`, so a value that reaches the renderer can
    // only have come from the scene.
    [[nodiscard]] RenderingPath OtherThan(RenderingPath path)
    {
        return path == RenderingPath::Deferred ? RenderingPath::Forward : RenderingPath::Deferred;
    }
} // namespace

TEST_F(SceneRenderSettingsActivationTest, EveryAuthoredPathRoundTripsAndReachesTheRenderer)
{
    for (const RenderingPath path : kRenderingPaths)
    {
        SCOPED_TRACE(ToToken(path));
        Ref<Scene> authored = AuthoredScene();
        authored->SetRenderingPath(path);
        const std::string name = std::string("Path") + ToToken(path);
        const Ref<Scene> scene = RoundTrip(authored, name);
        ASSERT_TRUE(scene);
        EXPECT_NE(ReadText(name).find(std::string("RenderingPath: ") + ToToken(path)), std::string::npos)
            << "the key is written by name, not as an ordinal";
        EXPECT_EQ(scene->GetRenderingPath(), path);

        Renderer3D::GetRendererSettings().Path = OtherThan(path);
        SceneTransition::ApplySceneRenderSettings(*scene, nullptr);
        EXPECT_EQ(Renderer3D::GetRendererSettings().Path, path);
    }
}

// Reload and script-driven switching, in both directions: the incoming scene's
// path replaces the outgoing one's, including back to Forward.
TEST_F(SceneRenderSettingsActivationTest, SwitchingScenesSwitchesThePathBothWays)
{
    Ref<Scene> deferredAuthored = DefaultScene();
    deferredAuthored->SetRenderingPath(RenderingPath::Deferred);
    const Ref<Scene> deferred = RoundTrip(deferredAuthored, "SwitchDeferred");
    const Ref<Scene> forward = RoundTrip(DefaultScene(), "SwitchForward");
    ASSERT_TRUE(deferred && forward);

    SceneTransition::ApplySceneRenderSettings(*forward, nullptr);
    EXPECT_EQ(Renderer3D::GetRendererSettings().Path, RenderingPath::Forward);
    SceneTransition::ApplySceneRenderSettings(*deferred, nullptr);
    EXPECT_EQ(Renderer3D::GetRendererSettings().Path, RenderingPath::Deferred);
    SceneTransition::ApplySceneRenderSettings(*forward, nullptr);
    EXPECT_EQ(Renderer3D::GetRendererSettings().Path, RenderingPath::Forward);
}

// A save that cannot open its file says so instead of returning as if the scene were written.
TEST_F(SceneRenderSettingsActivationTest, SerializeReportsAFileItCannotWrite)
{
    const Ref<Scene> scene = DefaultScene();
    EXPECT_TRUE(SceneSerializer(scene).Serialize(m_Root / "Written.olo"));
    EXPECT_TRUE(std::filesystem::is_regular_file(m_Root / "Written.olo"));

    const std::filesystem::path unreachable = m_Root / "no-such-directory" / "Lost.olo";
    EXPECT_FALSE(SceneSerializer(scene).Serialize(unreachable));
    EXPECT_FALSE(std::filesystem::exists(unreachable));

    // A target that cannot be replaced (here a directory) fails the save, and the
    // temporary file it wrote first is removed.
    const std::filesystem::path blocked = m_Root / "Blocked.olo";
    std::filesystem::create_directories(blocked / "keep");
    EXPECT_FALSE(SceneSerializer(scene).Serialize(blocked));
    EXPECT_TRUE(std::filesystem::is_directory(blocked / "keep"));
    for (const auto& entry : std::filesystem::directory_iterator(m_Root))
        EXPECT_NE(entry.path().extension(), ".tmp") << "left behind: " << entry.path().string();
}

// Every scene saved before #1601 carries no key; each must keep rendering
// Forward, whatever path the renderer happened to be on.
TEST_F(SceneRenderSettingsActivationTest, SceneWithoutTheKeyRendersForward)
{
    Ref<Scene> authored = DefaultScene();
    authored->SetRenderingPath(RenderingPath::Deferred);
    EXPECT_TRUE(SceneSerializer(authored).Serialize(m_Root / "NoKey.olo"));
    std::string text = ReadText("NoKey");
    const std::string line = "RenderingPath: Deferred\n";
    const auto at = text.find(line);
    ASSERT_NE(at, std::string::npos);
    text.erase(at, line.size());
    ASSERT_EQ(text.find("RenderingPath"), std::string::npos);
    WriteText("NoKey", text);

    const auto loaded = SceneTransition::LoadSceneFile(m_Root / "NoKey.olo", /*requirePrimaryCamera=*/true);
    ASSERT_TRUE(loaded) << loaded.Error.ToView();
    EXPECT_EQ(loaded.LoadedScene->GetRenderingPath(), RenderingPath::Forward);

    Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
    SceneTransition::ApplySceneRenderSettings(*loaded.LoadedScene, nullptr);
    EXPECT_EQ(Renderer3D::GetRendererSettings().Path, RenderingPath::Forward);
}

// A value this build does not know is a load error, never a quiet Forward: the
// game would boot, draw, and silently lack what the author picked the path for.
TEST_F(SceneRenderSettingsActivationTest, UnknownPathFailsTheLoad)
{
    const Ref<Scene> authored = DefaultScene();
    EXPECT_TRUE(SceneSerializer(authored).Serialize(m_Root / "Source.olo"));
    const std::string source = ReadText("Source");
    const std::string valid = "RenderingPath: Forward";
    ASSERT_NE(source.find(valid), std::string::npos);

    // Spellings a hand edit or another tool could plausibly produce.
    for (const char* value : { "Hybrid", "deferred", "Forward+", "2", "\"\"", "[Deferred]" })
    {
        SCOPED_TRACE(value);
        std::string text = source;
        text.replace(text.find(valid), valid.size(), std::string("RenderingPath: ") + value);
        WriteText("Bad", text);

        const auto loaded = SceneTransition::LoadSceneFile(m_Root / "Bad.olo", /*requirePrimaryCamera=*/true);
        EXPECT_FALSE(loaded);
        EXPECT_FALSE(loaded.Error.IsEmpty());

        // Both readers (the file and the asset-pack form) refuse before changing
        // the settings of a scene they are applied onto: neither its path nor a
        // block ApplySceneSettings applies before the path (post-processing).
        for (const bool fromFile : { true, false })
        {
            Ref<Scene> existing = DefaultScene();
            existing->SetRenderingPath(RenderingPath::Deferred);
            existing->GetPostProcessSettings().Exposure = 3.0f;
            SceneSerializer serializer(existing);
            EXPECT_FALSE(fromFile ? serializer.Deserialize(m_Root / "Bad.olo") : serializer.DeserializeFromYAML(text));
            EXPECT_EQ(existing->GetRenderingPath(), RenderingPath::Deferred) << (fromFile ? "file" : "asset pack");
            EXPECT_FLOAT_EQ(existing->GetPostProcessSettings().Exposure, 3.0f) << (fromFile ? "file" : "asset pack");
        }
    }
}

// The path travels with the scene through every other form it takes: the
// asset-pack YAML string, the Play-mode copy, and the binary sidecar cache a
// second load of the same file is served from.
TEST_F(SceneRenderSettingsActivationTest, PathSurvivesEveryOtherSceneForm)
{
    Ref<Scene> authored = DefaultScene();
    authored->SetRenderingPath(RenderingPath::ForwardPlus);

    const Ref<Scene> fromPack = Scene::Create();
    ASSERT_TRUE(SceneSerializer(fromPack).DeserializeFromYAML(SceneSerializer(authored).SerializeToYAML()));
    EXPECT_EQ(fromPack->GetRenderingPath(), RenderingPath::ForwardPlus);

    EXPECT_EQ(Scene::Copy(authored)->GetRenderingPath(), RenderingPath::ForwardPlus);
    EXPECT_FALSE(Scene::Copy(authored)->HasClosedSkyShade());
    authored->SetClosedSkyShade(true);
    EXPECT_TRUE(Scene::Copy(authored)->HasClosedSkyShade()) << "asked for once (#2359), and lost on Play";

    const Ref<Scene> first = RoundTrip(authored, "Sidecar");
    ASSERT_TRUE(first);
    ASSERT_TRUE(std::filesystem::is_regular_file(m_Root / "Sidecar.olo.scenebin"))
        << "the first load writes the sidecar the second one is served from";
    const auto second = SceneTransition::LoadSceneFile(m_Root / "Sidecar.olo", /*requirePrimaryCamera=*/true);
    ASSERT_TRUE(second) << second.Error.ToView();
    EXPECT_EQ(second.LoadedScene->GetRenderingPath(), RenderingPath::ForwardPlus);
}
