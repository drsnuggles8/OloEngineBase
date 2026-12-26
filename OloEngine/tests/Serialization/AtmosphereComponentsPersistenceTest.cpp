// OLO_TEST_LAYER: unit
// =============================================================================
// AtmosphereComponentsPersistenceTest.cpp — the sky, the clock and the weather
// keep their authored fields on every way a scene takes (issue #2190).
//
// The ways: the copy Play mode runs, scene YAML, the .scenebin sidecar beside a
// scene file, the YAML in an asset pack, and a save game. They have a writer and
// a reader each, some generated and some by hand. They are compared with the
// components' own operator==, which is by hand too and decides whether an
// inspector edit can be undone; so every field is first shown to count in it.
// =============================================================================

#include "OloEnginePCH.h"
#include "TestTempDir.h"

#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/AssetPackFile.h"
#include "OloEngine/Serialization/FileStream.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr const char* kSkyName = "Sky_2190";
        constexpr const char* kClockName = "Clock_2190";

        // Every authored field away from its default, inside its range.
        void Author(ProceduralSkyComponent& sky)
        {
            sky.m_SunDirection = glm::vec3(0.5f, 0.25f, -0.75f);
            sky.m_Turbidity = 3.25f;
            sky.m_SunStrength = 5.75f;
            sky.m_GroundBrightness = 0.625f;
            sky.m_AltitudeMetres = 1550.0f;
            sky.m_SunIntensity = 1.5f;
            sky.m_SunDiskSize = 2.5f;
            sky.m_ShowSunDisk = false;
            sky.m_EnableSkybox = false;
            sky.m_EnableIBL = false;
            sky.m_IBLIntensity = 0.75f;
            sky.m_CubemapResolution = 128;
        }

        void Author(TimeOfDayComponent& clock)
        {
            clock.m_TimeOfDayHours = 17.25f;
            clock.m_DayOfYear = 41;
            clock.m_LatitudeDegrees = 46.5f;
            clock.m_DayLengthMinutes = 12.5f;
            clock.m_TimeScale = 2.5f;
            clock.m_Paused = true;
            clock.m_AdvanceInEditMode = true;
            clock.m_NorthOffsetDegrees = 90.5f;
            clock.m_SunIntensityMax = 6.5f;
            clock.m_MoonIntensityMax = 0.25f;
            clock.m_MoonPhase = 0.125f;
            clock.m_SkyExposureNight = 0.5f;
            clock.m_StarIntensity = 1.75f;
            clock.m_MoonDiskSize = 1.5f;
            clock.m_RebakeQuantumGameMinutes = 7.5f;
        }

        void Author(WeatherStateComponent& weather)
        {
            weather.m_CurrentState = WeatherStateId::Snow;
            weather.m_TargetState = WeatherStateId::Snow;
            weather.m_TransitionDuration = 4.5f;
            // A value of its own in each preset: one read a field too early shows.
            f32 haze = 1.25f;
            for (WeatherPreset* preset : { &weather.m_PresetClear, &weather.m_PresetOvercast, &weather.m_PresetRain, &weather.m_PresetStorm,
                                           &weather.m_PresetSnow, &weather.m_PresetFogBank })
            {
                preset->Haze = haze;
                preset->SunDimming = 0.0625f * haze;
                haze += 1.0f;
            }
        }

        [[nodiscard]] Ref<Scene> AuthoredScene()
        {
            auto scene = Scene::Create();
            // The sidecar keeps an entity as YAML text when one of its components has
            // no binary form, and the sky has none. Beside it the clock and the weather
            // would never reach their binary readers.
            Entity skyEntity = scene->CreateEntity(kSkyName);
            Author(skyEntity.AddComponent<ProceduralSkyComponent>());
            Entity clockEntity = scene->CreateEntity(kClockName);
            Author(clockEntity.AddComponent<TimeOfDayComponent>());
            Author(clockEntity.AddComponent<WeatherStateComponent>());
            return scene;
        }

        void ExpectAuthored(Scene& scene, const char* way)
        {
            SCOPED_TRACE(way);
            Entity skyEntity = scene.FindEntityByName(kSkyName);
            Entity clockEntity = scene.FindEntityByName(kClockName);
            ASSERT_TRUE(static_cast<bool>(skyEntity));
            ASSERT_TRUE(static_cast<bool>(clockEntity));
            ASSERT_TRUE(skyEntity.HasComponent<ProceduralSkyComponent>());
            ASSERT_TRUE(clockEntity.HasComponent<TimeOfDayComponent>());
            ASSERT_TRUE(clockEntity.HasComponent<WeatherStateComponent>());
            ProceduralSkyComponent sky;
            TimeOfDayComponent clock;
            WeatherStateComponent weather;
            Author(sky);
            Author(clock);
            Author(weather);
            EXPECT_TRUE(skyEntity.GetComponent<ProceduralSkyComponent>() == sky);
            EXPECT_TRUE(clockEntity.GetComponent<TimeOfDayComponent>() == clock);
            EXPECT_TRUE(clockEntity.GetComponent<WeatherStateComponent>() == weather);
        }

        template<typename T, typename Change>
        void ExpectCounts(const char* field, Change&& change)
        {
            T original;
            T edited = original;
            EXPECT_TRUE(original == edited) << "a plain copy must compare equal";
            change(edited);
            EXPECT_FALSE(original == edited) << field << " is invisible to operator==, so an edit cannot be undone";
        }
    } // namespace

    TEST(AtmosphereComponentsPersistence, EveryFieldOfTheSkyIsVisibleToUndo)
    {
        using Sky = ProceduralSkyComponent;
        ExpectCounts<Sky>("m_SunDirection", [](Sky& s)
                          { s.m_SunDirection.x += 0.25f; });
        ExpectCounts<Sky>("m_Turbidity", [](Sky& s)
                          { s.m_Turbidity += 0.25f; });
        ExpectCounts<Sky>("m_SunStrength", [](Sky& s)
                          { s.m_SunStrength += 0.25f; });
        ExpectCounts<Sky>("m_GroundBrightness", [](Sky& s)
                          { s.m_GroundBrightness += 0.25f; });
        ExpectCounts<Sky>("m_AltitudeMetres", [](Sky& s)
                          { s.m_AltitudeMetres += 100.0f; });
        ExpectCounts<Sky>("m_SunIntensity", [](Sky& s)
                          { s.m_SunIntensity += 0.25f; });
        ExpectCounts<Sky>("m_SunDiskSize", [](Sky& s)
                          { s.m_SunDiskSize += 0.25f; });
        ExpectCounts<Sky>("m_ShowSunDisk", [](Sky& s)
                          { s.m_ShowSunDisk = !s.m_ShowSunDisk; });
        ExpectCounts<Sky>("m_EnableSkybox", [](Sky& s)
                          { s.m_EnableSkybox = !s.m_EnableSkybox; });
        ExpectCounts<Sky>("m_EnableIBL", [](Sky& s)
                          { s.m_EnableIBL = !s.m_EnableIBL; });
        ExpectCounts<Sky>("m_IBLIntensity", [](Sky& s)
                          { s.m_IBLIntensity += 0.25f; });
        ExpectCounts<Sky>("m_CubemapResolution", [](Sky& s)
                          { s.m_CubemapResolution *= 2u; });

        // What a running clock writes is not an edit.
        Sky running;
        running.m_LastBakeHash = 42;
        (void)running.m_TimeOfDaySky.Get();
        EXPECT_TRUE(running == Sky{});
    }

    TEST(AtmosphereComponentsPersistence, TheClocksAndTheWeathersFieldsAreVisibleToUndo)
    {
        using Clock = TimeOfDayComponent;
        ExpectCounts<Clock>("m_TimeOfDayHours", [](Clock& c)
                            { c.m_TimeOfDayHours += 0.25f; });
        ExpectCounts<Clock>("m_DayOfYear", [](Clock& c)
                            { c.m_DayOfYear += 1; });
        ExpectCounts<Clock>("m_LatitudeDegrees", [](Clock& c)
                            { c.m_LatitudeDegrees += 0.25f; });
        ExpectCounts<Clock>("m_DayLengthMinutes", [](Clock& c)
                            { c.m_DayLengthMinutes += 0.25f; });
        ExpectCounts<Clock>("m_TimeScale", [](Clock& c)
                            { c.m_TimeScale += 0.25f; });
        ExpectCounts<Clock>("m_Paused", [](Clock& c)
                            { c.m_Paused = !c.m_Paused; });
        ExpectCounts<Clock>("m_AdvanceInEditMode", [](Clock& c)
                            { c.m_AdvanceInEditMode = !c.m_AdvanceInEditMode; });
        ExpectCounts<Clock>("m_NorthOffsetDegrees", [](Clock& c)
                            { c.m_NorthOffsetDegrees += 0.25f; });
        ExpectCounts<Clock>("m_SunIntensityMax", [](Clock& c)
                            { c.m_SunIntensityMax += 0.25f; });
        ExpectCounts<Clock>("m_MoonIntensityMax", [](Clock& c)
                            { c.m_MoonIntensityMax += 0.25f; });
        ExpectCounts<Clock>("m_MoonPhase", [](Clock& c)
                            { c.m_MoonPhase += 0.25f; });
        ExpectCounts<Clock>("m_SkyExposureNight", [](Clock& c)
                            { c.m_SkyExposureNight += 0.25f; });
        ExpectCounts<Clock>("m_StarIntensity", [](Clock& c)
                            { c.m_StarIntensity += 0.25f; });
        ExpectCounts<Clock>("m_MoonDiskSize", [](Clock& c)
                            { c.m_MoonDiskSize += 0.25f; });
        ExpectCounts<Clock>("m_RebakeQuantumGameMinutes", [](Clock& c)
                            { c.m_RebakeQuantumGameMinutes += 0.25f; });
        ExpectCounts<Clock>("m_Enabled", [](Clock& c)
                            { c.m_Enabled = !c.m_Enabled; });

        using Weather = WeatherStateComponent;
        ExpectCounts<Weather>("m_PresetClear.Haze", [](Weather& w)
                              { w.m_PresetClear.Haze += 0.25f; });
        ExpectCounts<Weather>("m_PresetFogBank.Haze", [](Weather& w)
                              { w.m_PresetFogBank.Haze += 0.25f; });
    }

    TEST(AtmosphereComponentsPersistence, TheyTakeEveryWayASceneTakesUnchanged)
    {
        Ref<Scene> authored = AuthoredScene();

        Ref<Scene> played = Scene::Copy(authored);
        ASSERT_TRUE(played);
        ExpectAuthored(*played, "the copy Play mode runs");

        const std::string yaml = SceneSerializer(authored).SerializeToYAML();
        auto parsed = Scene::Create();
        ASSERT_TRUE(SceneSerializer(parsed).DeserializeFromYAML(yaml));
        ExpectAuthored(*parsed, "scene YAML");

        // The first load reads the file and writes the sidecar. The second must read
        // the sidecar: the file holds rubbish of the same size and age by then.
        const auto path = TempDir() / "Atmosphere.olo";
        ASSERT_TRUE(SceneSerializer(authored).Serialize(path));
        auto fromFile = Scene::Create();
        ASSERT_TRUE(SceneSerializer(fromFile).Deserialize(path));
        ExpectAuthored(*fromFile, "a scene file");
        const auto sidecarPath = std::filesystem::path(path).concat(".scenebin");
        ASSERT_TRUE(std::filesystem::is_regular_file(sidecarPath));
        {
            // Only an entity kept as text has its components' names in the sidecar.
            std::ifstream in(sidecarPath, std::ios::binary);
            const std::string sidecar{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
            EXPECT_NE(sidecar.find("ProceduralSkyComponent"), std::string::npos) << "the sky has a binary form now: say so above";
            EXPECT_EQ(sidecar.find("TimeOfDayComponent"), std::string::npos) << "the clock went through YAML text, not its binary form";
            EXPECT_EQ(sidecar.find("WeatherStateComponent"), std::string::npos) << "the weather went through YAML text, not its binary form";
        }
        const auto age = std::filesystem::last_write_time(path);
        const std::string rubbish(static_cast<sizet>(std::filesystem::file_size(path)), '@');
        {
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out.write(rubbish.data(), static_cast<std::streamsize>(rubbish.size()));
        }
        std::filesystem::last_write_time(path, age);
        auto fromSidecar = Scene::Create();
        ASSERT_TRUE(SceneSerializer(fromSidecar).Deserialize(path));
        ExpectAuthored(*fromSidecar, "the .scenebin sidecar");

        SceneAssetSerializer packer;
        const auto pack = TempDir() / "Atmosphere.olopack";
        AssetPackFile::SceneInfo info{};
        info.Handle = 2190;
        {
            FileStreamWriter writer(pack);
            ASSERT_TRUE(writer.IsStreamGood());
            AssetSerializationInfo written{};
            ASSERT_TRUE(packer.SerializeToAssetPack(authored, writer, written));
            info.PackedOffset = written.Offset;
            info.PackedSize = written.Size;
        }
        FileStreamReader reader(pack);
        Ref<Scene> fromPack = packer.DeserializeSceneFromAssetPack(reader, info);
        ASSERT_TRUE(fromPack);
        ExpectAuthored(*fromPack, "an asset pack");

        auto restored = Scene::Create();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, SaveGameSerializer::CaptureSceneState(*authored)));
        ExpectAuthored(*restored, "a save game");
    }
} // namespace OloEngine::Tests
