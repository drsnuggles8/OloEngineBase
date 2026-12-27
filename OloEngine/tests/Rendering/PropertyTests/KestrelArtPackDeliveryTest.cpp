// OLO_TEST_LAYER: L8
// KESTREL's generated models reference one shared material library through "../" paths (#1930).
// The shipping runtime has only the asset pack: a packed model must still carry every library map
// its glTF names, and its saved import settings. Covered: the hut, every part of the three
// reference assets (#2147), which bring the scan-based sets and the trim sheets, the other
// lifts' towers and carriers (#2150), and the vehicles, whose paints share two of their maps.
// Loose import resolves the maps inside the project's asset directory; the pack writer must
// resolve and store the same files. The glTF's material bindings and the sidecar are the
// references.
#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestTempDir.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Asset/AssetPackBuilder.h"
#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Asset/PlaceholderAsset.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "TestPaths.h"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <ostream>
#include <set>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;
        using Json = nlohmann::json;

        struct Delivery
        {
            const char* Name;
            std::vector<const char*> Models; // glTFs without their extension, relative to Assets/Models/

            // Without this gtest prints the bytes, pointers included, so the listing differs per run.
            friend void PrintTo(const Delivery& delivery, std::ostream* out)
            {
                *out << delivery.Name << ", " << delivery.Models.size() << " models";
            }
        };

        const Delivery kDeliveries[] = {
            // Together, because they share their maps: importing those is most of the time.
            { "Buildings", { "Buildings/TicketOffice/TicketOffice", "Buildings/TicketOffice/TicketOfficeSnow", "Buildings/Hut/Hut", "Buildings/Hut/HutSnow", "Buildings/Hut/HutStone", "Buildings/Hut/HutStoneSnow", "Buildings/FirstAidHut/FirstAidHut", "Buildings/FirstAidHut/FirstAidHutSnow", "Buildings/SkiSchool/SkiSchool", "Buildings/SkiSchool/SkiSchoolSnow", "Buildings/Restaurant/Restaurant", "Buildings/Restaurant/RestaurantSnow", "Buildings/GroomerDepot/GroomerDepot", "Buildings/GroomerDepot/GroomerDepotOpen", "Buildings/GroomerDepot/GroomerDepotSnow", "Buildings/PumpHouse/PumpHouse", "Buildings/PumpHouse/PumpHouseSnow", "Buildings/Parking/Parking", "Buildings/Parking/ParkingSnow", "Buildings/Kiosk/Kiosk", "Buildings/Kiosk/KioskSnow", "Buildings/HayBarn/HayBarnLog", "Buildings/HayBarn/HayBarnLogSnow", "Buildings/HayBarn/HayBarnBoards", "Buildings/HayBarn/HayBarnBoardsSnow", "Buildings/Farmhouse/FarmhouseLog", "Buildings/Farmhouse/FarmhouseLogSnow", "Buildings/Farmhouse/FarmhouseRendered", "Buildings/Farmhouse/FarmhouseRenderedSnow", "Buildings/Farmhouse/FarmhouseBarn", "Buildings/Farmhouse/FarmhouseBarnSnow", "Buildings/Church/Church", "Buildings/Church/ChurchSnow", "Buildings/Gasthof/Gasthof", "Buildings/Gasthof/GasthofSnow" } },
            { "SingleChair", { "Lifts/SingleChair/SingleChairTower", "Lifts/SingleChair/SingleChairCarrier", "Lifts/SingleChair/SingleChairValleyStation", "Lifts/SingleChair/SingleChairValleyStationSnow", "Lifts/SingleChair/SingleChairTopStation", "Lifts/SingleChair/SingleChairTopStationSnow" } },
            { "DoubleChair", { "Lifts/DoubleChair/DoubleChairCarrier", "Lifts/DoubleChair/DoubleChairTopStation", "Lifts/DoubleChair/DoubleChairTopStationSnow", "Lifts/DoubleChair/DoubleChairTower", "Lifts/DoubleChair/DoubleChairValleyStation", "Lifts/DoubleChair/DoubleChairValleyStationSnow" } },
            { "TBar", { "Lifts/TBar/TBarCarrier", "Lifts/TBar/TBarTopStation", "Lifts/TBar/TBarTopStationSnow", "Lifts/TBar/TBarTower", "Lifts/TBar/TBarValleyStation", "Lifts/TBar/TBarValleyStationSnow" } },
            { "RopeTow", { "Lifts/RopeTow/RopeTowDrive", "Lifts/RopeTow/RopeTowDriveSnow", "Lifts/RopeTow/RopeTowHandle", "Lifts/RopeTow/RopeTowPost", "Lifts/RopeTow/RopeTowPostSnow", "Lifts/RopeTow/RopeTowReturn", "Lifts/RopeTow/RopeTowReturnSnow" } },
            { "FastQuad", { "Lifts/FastQuad/FastQuadChair", "Lifts/FastQuad/FastQuadChairOpen", "Lifts/FastQuad/FastQuadChairSnow", "Lifts/FastQuad/FastQuadHoodChair", "Lifts/FastQuad/FastQuadHoodChairOpen", "Lifts/FastQuad/FastQuadTopStation", "Lifts/FastQuad/FastQuadTopStationSnow", "Lifts/FastQuad/FastQuadTower", "Lifts/FastQuad/FastQuadTowerSnow", "Lifts/FastQuad/FastQuadValleyStation", "Lifts/FastQuad/FastQuadValleyStationSnow" } },
            { "CableCar1950", { "Lifts/CableCar1950/CableCar1950Cabin", "Lifts/CableCar1950/CableCar1950CabinBody", "Lifts/CableCar1950/CableCar1950CabinSnow", "Lifts/CableCar1950/CableCar1950Carriage", "Lifts/CableCar1950/CableCar1950DoorA", "Lifts/CableCar1950/CableCar1950DoorB", "Lifts/CableCar1950/CableCar1950HaulWheel", "Lifts/CableCar1950/CableCar1950TopStation", "Lifts/CableCar1950/CableCar1950TopStationSnow", "Lifts/CableCar1950/CableCar1950Tower16", "Lifts/CableCar1950/CableCar1950Tower16Snow", "Lifts/CableCar1950/CableCar1950Tower24", "Lifts/CableCar1950/CableCar1950Tower24Snow", "Lifts/CableCar1950/CableCar1950ValleyStation", "Lifts/CableCar1950/CableCar1950ValleyStationSnow" } },
            // Without its three belts: plain rubber has no map to lose.
            { "MovingCarpet1996", { "Lifts/MovingCarpet1996/MovingCarpet1996Board", "Lifts/MovingCarpet1996/MovingCarpet1996BoardSnow", "Lifts/MovingCarpet1996/MovingCarpet1996Cabinet", "Lifts/MovingCarpet1996/MovingCarpet1996CabinetSnow", "Lifts/MovingCarpet1996/MovingCarpet1996Flap", "Lifts/MovingCarpet1996/MovingCarpet1996Lower", "Lifts/MovingCarpet1996/MovingCarpet1996LowerSnow", "Lifts/MovingCarpet1996/MovingCarpet1996Middle", "Lifts/MovingCarpet1996/MovingCarpet1996MiddleSnow", "Lifts/MovingCarpet1996/MovingCarpet1996StopPost", "Lifts/MovingCarpet1996/MovingCarpet1996StopPostSnow", "Lifts/MovingCarpet1996/MovingCarpet1996Upper", "Lifts/MovingCarpet1996/MovingCarpet1996UpperSnow" } },
            { "Gondola1954", { "Lifts/Gondola1954/Gondola1954Cabin", "Lifts/Gondola1954/Gondola1954CabinOpen", "Lifts/Gondola1954/Gondola1954CabinSnow", "Lifts/Gondola1954/Gondola1954TopStation", "Lifts/Gondola1954/Gondola1954TopStationSnow", "Lifts/Gondola1954/Gondola1954Tower", "Lifts/Gondola1954/Gondola1954TowerSnow", "Lifts/Gondola1954/Gondola1954ValleyStation", "Lifts/Gondola1954/Gondola1954ValleyStationSnow" } },
            { "Gondola1972", { "Lifts/Gondola1972/Gondola1972Cabin", "Lifts/Gondola1972/Gondola1972CabinOpen", "Lifts/Gondola1972/Gondola1972CabinSnow", "Lifts/Gondola1972/Gondola1972TopStation", "Lifts/Gondola1972/Gondola1972TopStationSnow", "Lifts/Gondola1972/Gondola1972Tower", "Lifts/Gondola1972/Gondola1972TowerSnow", "Lifts/Gondola1972/Gondola1972ValleyStation", "Lifts/Gondola1972/Gondola1972ValleyStationSnow" } },
            { "Gondola1986", { "Lifts/Gondola1986/Gondola1986Cabin", "Lifts/Gondola1986/Gondola1986CabinOpen", "Lifts/Gondola1986/Gondola1986CabinSnow", "Lifts/Gondola1986/Gondola1986TopStation", "Lifts/Gondola1986/Gondola1986TopStationSnow", "Lifts/Gondola1986/Gondola1986Tower", "Lifts/Gondola1986/Gondola1986TowerSnow", "Lifts/Gondola1986/Gondola1986ValleyStation", "Lifts/Gondola1986/Gondola1986ValleyStationSnow" } },
            { "Platter", { "Lifts/Platter/PlatterPole", "Lifts/Platter/PlatterTopStation", "Lifts/Platter/PlatterTopStationSnow", "Lifts/Platter/PlatterTower", "Lifts/Platter/PlatterTowerSnow", "Lifts/Platter/PlatterValleyStation", "Lifts/Platter/PlatterValleyStationSnow" } },
            { "Machines", { "Machines/Groomer/Groomer", "Machines/Groomer/GroomerDrag", "Machines/Groomer/GroomerDragSnow", "Machines/Groomer/GroomerSnow", "Machines/Hydrant/HoseRun", "Machines/Hydrant/HoseRunSnow", "Machines/Hydrant/Hydrant", "Machines/Hydrant/HydrantSnow", "Machines/SnowGun/SnowGun", "Machines/SnowGun/SnowGunIced", "Machines/SnowRoller/SnowRoller", "Machines/SnowRoller/SnowRollerDrum", "Machines/SnowRoller/SnowRollerFrame" } },
            { "Piste", { "Piste/ArrowBoard/ArrowBoardBlack", "Piste/ArrowBoard/ArrowBoardBlackSnow", "Piste/ArrowBoard/ArrowBoardBlue", "Piste/ArrowBoard/ArrowBoardBlueSnow", "Piste/ArrowBoard/ArrowBoardPlain", "Piste/ArrowBoard/ArrowBoardPlainSnow", "Piste/ArrowBoard/ArrowBoardRed", "Piste/ArrowBoard/ArrowBoardRedSnow", "Piste/ArrowBoard/SignpostPole", "Piste/ArrowBoard/SignpostPoleSnow", "Piste/AvalancheBoard/AvalancheBoardHigh", "Piste/AvalancheBoard/AvalancheBoardHighSnow", "Piste/AvalancheBoard/AvalancheBoardLow", "Piste/AvalancheBoard/AvalancheBoardLowSnow", "Piste/AvalancheBoard/AvalancheBoardMid", "Piste/AvalancheBoard/AvalancheBoardMidSnow", "Piste/AvalancheFlag/AvalancheFlag", "Piste/AvalancheFlag/AvalancheFlagSnow", "Piste/ClosedRope/ClosedRope", "Piste/ClosedRope/ClosedRopeSnow", "Piste/EdgePole/EdgePoleBlue", "Piste/EdgePole/EdgePoleRed", "Piste/PisteMarker/PisteMarkerBlack", "Piste/PisteMarker/PisteMarkerBlackBlank", "Piste/PisteMarker/PisteMarkerBlackBlankSnow", "Piste/PisteMarker/PisteMarkerBlackSnow", "Piste/PisteMarker/PisteMarkerBlue", "Piste/PisteMarker/PisteMarkerBlueBlank", "Piste/PisteMarker/PisteMarkerBlueBlankSnow", "Piste/PisteMarker/PisteMarkerBlueSnow", "Piste/PisteMarker/PisteMarkerRed", "Piste/PisteMarker/PisteMarkerRedBlank", "Piste/PisteMarker/PisteMarkerRedBlankSnow", "Piste/PisteMarker/PisteMarkerRedSnow", "Piste/QueueFence/QueueFence", "Piste/QueueFence/QueueFenceSnow", "Piste/QueueFence/QueueRail", "Piste/QueueFence/QueueRailSnow", "Piste/QueueFence/RopeLane", "Piste/QueueFence/RopeLaneSnow", "Piste/Signpost/Signpost", "Piste/Signpost/SignpostExit", "Piste/Signpost/SignpostExitSnow", "Piste/Signpost/SignpostLift", "Piste/Signpost/SignpostLiftSnow", "Piste/Signpost/SignpostSnow", "Piste/SnowFence/SnowFence", "Piste/SnowFence/SnowFenceSnow" } },
            { "Props", { "Props/Barrels/Barrel", "Props/Barrels/BarrelGroup", "Props/Barrels/BarrelGroupSnow", "Props/Barrels/BarrelSnow", "Props/Bench/Bench", "Props/Bench/BenchSnow", "Props/Bench/LogBench", "Props/Bench/LogBenchSnow", "Props/DeckChair/DeckChairBlue", "Props/DeckChair/DeckChairFolded", "Props/DeckChair/DeckChairGreen", "Props/DeckChair/DeckChairRed", "Props/Firewood/ChoppingBlock", "Props/Firewood/ChoppingBlockSnow", "Props/Firewood/FirewoodStack", "Props/Firewood/FirewoodStackSnow", "Props/Flagpole/Flagpole", "Props/Flagpole/FlagpoleBare", "Props/Flagpole/FlagpoleCalm", "Props/FloodlightMast/FloodlightMast", "Props/FloodlightMast/FloodlightMastSnow", "Props/LampPost/LampPost", "Props/LampPost/LampPostCast", "Props/LampPost/LampPostCastSnow", "Props/LampPost/LampPostSnow", "Props/Loudspeaker/LoudspeakerPole", "Props/Loudspeaker/LoudspeakerPoleSnow", "Props/Loudspeaker/LoudspeakerWall", "Props/MilkCans/MilkCan", "Props/MilkCans/MilkCanStand", "Props/MilkCans/MilkCanStandSnow", "Props/RescueSled/RescueSled", "Props/RescueSled/RescueSledPacked", "Props/SkisInSnow/SkisBlack", "Props/SkisInSnow/SkisBlue", "Props/SkisInSnow/SkisGroup", "Props/SkisInSnow/SkisHickory", "Props/SkisInSnow/SkisHoney", "Props/SkisInSnow/SkisRed", "Props/StationClock/ClockHourHand", "Props/StationClock/ClockMinuteHand", "Props/StationClock/StationClock", "Props/StationClock/StationClockArm", "Props/StationClock/StationClockArmSnow", "Props/StationClock/StationClockCase", "Props/TelephonePole/TelephonePole", "Props/TelephonePole/TelephonePoleSnow", "Props/TelephonePole/TelephonePoleStrut", "Props/TelephonePole/TelephonePoleStrutSnow", "Props/TelephonePole/TelephoneWires", "Props/TerraceTable/TerraceTable", "Props/TerraceTable/TerraceTableLaid", "Props/TerraceTable/TerraceTableSnow", "Props/WoodenSled/WoodenSled", "Props/WoodenSled/WoodenSledHorned" } },
            { "SkiRack", { "Props/SkiRack/SkiRack" } },
            // One model for each shape, state and paint: every paint has its own colour map and shares the other two.
            { "Vehicles", { "Vehicles/RoundSaloon/RoundSaloonDove", "Vehicles/RoundSaloon/RoundSaloonSnowWine", "Vehicles/RoundSaloon/RoundSaloonSkisReed", "Vehicles/RoundSaloon/RoundSaloonWheel", "Vehicles/BubbleCar/BubbleCarIvory", "Vehicles/FamilyCar/FamilySaloonReed", "Vehicles/FamilyCar/FamilyEstateFawn", "Vehicles/FamilyCar/FamilyEstateSnowNight", "Vehicles/PostCoach/PostCoach", "Vehicles/PostCoach/PostCoachSnow", "Vehicles/PostCoach/PostCoachLoad", "Vehicles/DeliveryLorry/DeliveryLorry", "Vehicles/DeliveryLorry/DeliveryLorrySnow", "Vehicles/DeliveryLorry/DeliveryLorryLoad", "Vehicles/FarmTractor/FarmTractor", "Vehicles/FarmTractor/FarmTractorSnow", "Vehicles/FarmTractor/FarmTractorWheelRear", "Vehicles/PostCoach/PostCoachDoor", "Vehicles/PostCoach/PostCoachWheelRear", "Vehicles/AngularSaloon/AngularSaloonMandarin", "Vehicles/AngularSaloon/AngularSaloonSnowMarine", "Vehicles/AngularSaloon/AngularSaloonSkisSilver", "Vehicles/AngularSaloon/AngularSaloonWheel", "Vehicles/WedgeEstate/WedgeEstateMarine", "Vehicles/WedgeEstate/WedgeEstateSnowSilver", "Vehicles/WedgeEstate/WedgeEstateSkisMandarin", "Vehicles/WedgeEstate/WedgeEstateWheel", "Vehicles/TallTourer/TallTourerSilver", "Vehicles/TallTourer/TallTourerSnowMandarin", "Vehicles/TallTourer/TallTourerSkisMarine", "Vehicles/TallTourer/TallTourerWheel", "Vehicles/SlantFastback/SlantFastbackMarine", "Vehicles/SlantFastback/SlantFastbackSnowSilver", "Vehicles/SlantFastback/SlantFastbackSkisMandarin", "Vehicles/SlantFastback/SlantFastbackWheel", "Vehicles/SmoothSaloon/SmoothSaloonMandarin", "Vehicles/SmoothSaloon/SmoothSaloonSnowMarine", "Vehicles/SmoothSaloon/SmoothSaloonSkisSilver", "Vehicles/SmoothSaloon/SmoothSaloonWheel", "Vehicles/SquareHatchback/SquareHatchbackSilver", "Vehicles/SquareHatchback/SquareHatchbackSnowMandarin", "Vehicles/SquareHatchback/SquareHatchbackSkisMarine", "Vehicles/SquareHatchback/SquareHatchbackWheel", "Vehicles/TouringCoach/TouringCoach", "Vehicles/TouringCoach/TouringCoachSnow", "Vehicles/TouringCoach/TouringCoachLoad", "Vehicles/TouringCoach/TouringCoachDoor", "Vehicles/TouringCoach/TouringCoachWheelRear" } },
        };

        // Every glTF material that names a colour map is on a submesh, with its three maps loaded
        // and none of them a placeholder.
        void CheckMaps(const Ref<MeshSource>& mesh, const Json& gltf)
        {
            std::set<std::string> expected, checked;
            for (const auto& entry : gltf.at("materials"))
            {
                if (entry.contains("pbrMetallicRoughness") && entry["pbrMetallicRoughness"].contains("baseColorTexture"))
                    expected.insert(entry.value("name", std::string()));
            }
            EXPECT_FALSE(expected.empty());
            for (i32 submesh = 0; submesh < mesh->GetSubmeshes().Num(); ++submesh)
            {
                const Ref<Material> material = mesh->GetImportedMaterialForSubmesh(submesh);
                EXPECT_TRUE(material);
                if (!material)
                    continue;
                const std::string name(material->GetName().ToView());
                if (!expected.contains(name))
                    continue;
                SCOPED_TRACE(name);
                const auto delivered = [](const Ref<Texture2D>& map)
                { return map && map->IsLoaded() && !PlaceholderAssetManager::IsPlaceholderAsset(map); };
                EXPECT_TRUE(delivered(material->GetAlbedoMap())) << "the library colour map is missing";
                EXPECT_TRUE(delivered(material->GetNormalMap())) << "the library normal map is missing";
                EXPECT_TRUE(delivered(material->GetMetallicRoughnessMap())) << "the library ORM map is missing";
                checked.insert(name);
            }
            EXPECT_EQ(checked, expected) << "a material of the glTF is on no submesh";
        }

        class KestrelArtPackDelivery : public RendererAttachedTest, public ::testing::WithParamInterface<Delivery>
        {
            void BuildScene() override {}
        };

        TEST_P(KestrelArtPackDelivery, KeepsItsLibraryMapsInAPack)
        {
            OLO_ENSURE_GPU_OR_SKIP();
            const fs::path kestrel = fs::path(OLO_TEST_EDITOR_ROOT) / "KestrelProject";
            const fs::path root = TempDir() / "source";
            const fs::path package = TempDir() / "shipping";
            const fs::path pack = package / "Assets/AssetPack.olopack";
            std::set<fs::path> folders{ "Materials/Library" };
            for (const char* model : GetParam().Models)
                folders.insert((fs::path("Models") / model).parent_path());
            for (const fs::path& sub : folders)
            {
                fs::create_directories(root / "Assets" / sub);
                fs::copy(kestrel / "Assets" / sub, root / "Assets" / sub, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
            }
            struct Part
            {
                fs::path File;
                Json Gltf;
                AssetHandle Handle = 0;
            };
            std::vector<Part> parts;
            for (const char* model : GetParam().Models)
            {
                const fs::path file = fs::path("Assets/Models") / (std::string(model) + ".gltf");
                parts.push_back({ file, Json::parse(std::ifstream(root / file)) });
            }

            const struct RestoreProject
            {
                fs::path WorkingDirectory = fs::current_path();
                Ref<Project> Previous = Project::GetActive();
                Ref<AssetManagerBase> Manager = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
                ~RestoreProject()
                {
                    fs::current_path(WorkingDirectory);
                    Project::RestoreActive(Previous, Manager);
                }
            } restore;
            ProjectConfig config;
            config.AssetDirectory = "Assets";
            fs::current_path(root);
            ASSERT_TRUE(Project::NewInMemory(root, config));
            AssetRegistry registry;
            {
                auto editor = Ref<EditorAssetManager>::Create();
                editor->Initialize(false);
                Project::SetAssetManager(editor);
                for (Part& part : parts)
                {
                    SCOPED_TRACE("loose " + part.File.generic_string());
                    part.Handle = editor->ImportAsset(root / part.File);
                    ASSERT_NE(static_cast<u64>(part.Handle), 0u);
                    const auto loose = AssetManager::GetAsset<MeshSource>(part.Handle);
                    ASSERT_TRUE(loose);
                    CheckMaps(loose, part.Gltf);
                    // The saved import settings (<Part>.gltf.oloimport) ride on the source.
                    EXPECT_EQ(loose->GetImportSettings().PruneIslands, std::optional<bool>(true));
                }
                ASSERT_TRUE(editor->SerializeAssetRegistry());
                ASSERT_TRUE(registry.Deserialize(root / "AssetRegistry.oar"));
                AssetPackBuilder::BuildSettings settings;
                settings.m_OutputPath = pack;
                settings.m_IncludeScriptModule = false;
                settings.m_IncludeLocalizationFiles = false;
                std::atomic<f32> progress{ 0.0f };
                const auto result = AssetPackBuilder::BuildFromRegistry(registry, settings, progress);
                ASSERT_TRUE(result.m_Success) << result.m_ErrorMessage;
                ASSERT_EQ(result.m_FailedAssetCount, 0u);
            }
            Project::Unload();
            fs::current_path(package);
            fs::remove_all(root);
            ASSERT_TRUE(Project::NewInMemory(package, config));
            auto runtime = Ref<RuntimeAssetManager>::Create(false);
            ASSERT_TRUE(runtime->LoadAssetPack(pack));
            Project::SetAssetManager(runtime);
            for (const Part& part : parts)
            {
                SCOPED_TRACE("packed " + part.File.generic_string());
                const auto packed = runtime->GetAsset(part.Handle).As<MeshSource>();
                ASSERT_TRUE(packed);
                ASSERT_FALSE(PlaceholderAssetManager::IsPlaceholderAsset(packed));
                CheckMaps(packed, part.Gltf);
                // ...and through the pack, so a packaged game builds the chain the validator measured.
                EXPECT_EQ(packed->GetImportSettings().PruneIslands, std::optional<bool>(true));
                EXPECT_FALSE(packed->GetImportSettings().AutoLODEnabled.has_value());
            }
        }

        INSTANTIATE_TEST_SUITE_P(KestrelArt, KestrelArtPackDelivery, ::testing::ValuesIn(kDeliveries),
                                 [](const ::testing::TestParamInfo<Delivery>& info)
                                 { return std::string(info.param.Name); });
    } // namespace
} // namespace OloEngine::Tests
