// KESTREL's content definitions (issue #1843): the project's real `.olocontent`
// files against the module's real schemas, the build-mode buildings that used to
// be C# literals, and the same fingerprint loose, cooked and through the host.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"
#include "Kestrel/Weather/KestrelGeoReferenceComponent.h"

#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Asset/AssetPackBuilder.h"
#include "OloEngine/Asset/AssetRegistry.h"
#include "OloEngine/Build/GameBuildPipeline.h"
#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        namespace fs = std::filesystem;

        // The five buildings StrategyBuildMode.cs declared as C# literals before
        // #1843, in its key order: the proof that the move changed nothing a player
        // sees. Adding a building needs no change here; a deliberate balancing
        // change to one of these five updates this named fixture in the same commit.
        struct LegacyBuilding
        {
            std::string_view Id;
            std::string_view Name;
            std::array<f32, 3> Size;
            i64 Cost;
            std::array<f32, 4> Color;
        };
        constexpr std::array<LegacyBuilding, 5> kLegacyBuildModeBuildings = { {
            { "kestrel.building.ticket_office", "Ticket office", { 10, 5, 8 }, 450, { 0.44f, 0.23f, 0.11f, 1 } },
            { "kestrel.building.ski_school", "Ski school", { 15, 7, 11 }, 800, { 0.17f, 0.38f, 0.60f, 1 } },
            { "kestrel.building.restaurant", "Restaurant", { 20, 8, 16 }, 1600, { 0.60f, 0.24f, 0.12f, 1 } },
            { "kestrel.building.parking", "Parking", { 32, 0.55f, 24 }, 600, { 0.17f, 0.19f, 0.21f, 1 } },
            { "kestrel.building.hut", "Hut", { 7, 4, 7 }, 250, { 0.35f, 0.26f, 0.15f, 1 } },
        } };

        fs::path ContentDirectory()
        {
            return ProjectDirectory() / "Assets" / "Content";
        }

        // Every definition file of the project, read straight from disk, named as
        // the asset manager names it (project-relative, forward slashes).
        std::vector<ContentSource> ProjectSources()
        {
            std::vector<ContentSource> sources;
            for (const auto& entry : fs::recursive_directory_iterator(ProjectDirectory() / "Assets"))
            {
                if (!entry.is_regular_file() || entry.path().extension() != ".olocontent")
                    continue;
                std::ifstream file(entry.path(), std::ios::binary);
                std::stringstream text;
                text << file.rdbuf();
                sources.push_back({ FString(entry.path().lexically_relative(ProjectDirectory()).generic_string()), FString(text.str()) });
            }
            std::ranges::sort(sources, {}, [](const ContentSource& s)
                              { return s.Path.ToStdString(); });
            return sources;
        }

        ContentDatabase::BuildResult BuildWithModuleSchemas(const std::vector<ContentSource>& sources)
        {
            const GameModuleRegistry* module = GameModuleHost::GetActive();
            EXPECT_NE(module, nullptr);
            if (!module)
                return {};
            return ContentDatabase::Build(module->GetContentScheme(), module->GetContentTypes(), sources);
        }

        std::string Errors(const ContentDatabase::BuildResult& result)
        {
            std::string text;
            for (const ContentError& error : result.Errors)
                text += error.Format() + "\n";
            return text;
        }

        void WriteText(const fs::path& path, std::string_view text)
        {
            std::ofstream file(path, std::ios::binary);
            file << text;
        }

        struct RestoreProject
        {
            Ref<Project> Active = Project::GetActive();
            Ref<AssetManagerBase> Assets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
            ~RestoreProject()
            {
                Project::RestoreActive(Active, Assets);
            }
        };

        void ExerciseNetworkRating(std::string_view diamondId)
        {
            using namespace PisteNetwork;
            auto scene = Scene::Create();
            scene->PinGameContent();
            auto& commands = scene->GetGameState().Commands;
            const auto submit = [&](std::string_view command, const auto& edit)
            {
                const auto receipt = commands.Submit(*scene, command, edit);
                EXPECT_TRUE(receipt.Accepted) << receipt.Reason;
                EXPECT_EQ(commands.ApplyPending(*scene), 1u);
            };
            submit(kEditNode, Node{ 1, { 0, 0 }, NodeKind::Access });
            submit(kEditNode, Node{ 2, { 1000, 0 }, NodeKind::Access });
            CorridorEdit corridor;
            corridor.Edge = { 1, 1, 2, 20, 10 };
            corridor.SampleCount = 2;
            corridor.Samples[0] = { { 0, 0 }, 650, 400 };
            corridor.Samples[1] = { { 1000, 0 }, 0, 400 };
            submit(kEditCorridor, corridor);
            PisteEdit piste;
            piste.Key = 1;
            piste.SegmentCount = 1;
            piste.Segments[0] = 1;
            piste.Name[0] = 'D';
            std::ranges::copy(diamondId, piste.Assessed.begin());
            piste.Advertised = piste.Assessed;
            piste.Current = piste.Assessed;
            submit(kEditPiste, piste);
            const auto database = GameModuleHost::GetActiveContent()->Database;
            ASSERT_TRUE(database);
            const auto* network = Find(*scene);
            ASSERT_NE(network, nullptr);
            const auto width = network->ValidatePiste(1, 0, *database);
            ASSERT_EQ(width.Num(), 2);
            EXPECT_EQ(width[0].Reason, GeometryReason::BelowMinimumWidth);
            EXPECT_EQ(width[1].Reason, GeometryReason::BelowMinimumWidth);
            corridor.Samples[0].Width = corridor.Samples[1].Width = 500;
            submit(kEditCorridor, corridor);
            EXPECT_TRUE(network->ValidatePiste(1, 0, *database).IsEmpty());

            const auto save = SaveGameSerializer::CaptureSceneState(*scene);
            auto restored = Scene::Create();
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
            const auto* restoredNetwork = Find(*restored);
            ASSERT_NE(restoredNetwork, nullptr);
            const auto& restoredPiste = restoredNetwork->GetPistes().at(1);
            EXPECT_EQ(std::string_view(restoredPiste.Assessed), diamondId);
            EXPECT_EQ(std::string_view(restoredPiste.Advertised), diamondId);
            EXPECT_EQ(std::string_view(restoredPiste.Current), diamondId);
            piste.Current.fill(0);
            std::ranges::copy(std::string_view("kestrel.piste_rule.eu_blue"), piste.Current.begin());
            EXPECT_FALSE(commands.Submit(*scene, kEditPiste, piste).Accepted);
        }

    } // namespace

    TEST(KestrelContent, TheModuleDeclaresItsSchemeAndTypes)
    {
        const GameModuleRegistry* module = GameModuleHost::GetActive();
        ASSERT_NE(module, nullptr);
        EXPECT_EQ(module->GetContentScheme(), Content::kScheme);
        std::vector<std::string> types;
        for (const ContentTypeSchema& schema : module->GetContentTypes())
            types.push_back(schema.Type.ToStdString());
        std::ranges::sort(types);
        EXPECT_EQ(types, (std::vector<std::string>{ "Building", "ClimateMonth", "ClimateStation", "EconomyModel", "FunRun", "LiftType", "LoanProduct", "Pad", "PassProduct", "PisteRule", "SkiSchoolModel", "TechNode", "Work" }));
    }

    TEST(KestrelContent, EveryDefinitionTypeLoadsFromTheProjectsFiles)
    {
        const std::vector<ContentSource> sources = ProjectSources();
        ASSERT_FALSE(sources.empty()) << "no .olocontent file under " << ContentDirectory().string();
        const auto result = BuildWithModuleSchemas(sources);
        ASSERT_TRUE(result.Succeeded()) << Errors(result);

        for (const std::string_view type : { Content::kBuilding, Content::kClimateMonth, Content::kClimateStation, Content::kEconomyModel, Content::kFunRun, Content::kLiftType, Content::kLoanProduct, Content::kPassProduct, Content::kPisteRule, Content::kSkiSchoolModel, Content::kTechNode, Content::kWork })
            EXPECT_FALSE(result.Database->GetDefinitions(type).IsEmpty()) << "no " << type << " definition";
        // A lift type's dependency resolves to a tech node, across files.
        RecordProperty("content_fingerprint", std::to_string(result.Database->GetFingerprint().Value));
        const ContentDefinition* chair = result.Database->Find("kestrel.lift.single_chair");
        ASSERT_NE(chair, nullptr);
        EXPECT_EQ(chair->GetInteger("BaseCost"), 2'000'000);
        EXPECT_EQ(chair->GetInteger("CostPerMetre"), 6'000);
        ASSERT_EQ(chair->GetReferences("RequiresTech").size(), 1u);
        EXPECT_EQ(result.Database->Find(chair->GetReferences("RequiresTech")[0].ToView())->Type.ToView(), Content::kTechNode);
        const ContentDefinition* tBarTech = result.Database->Find("kestrel.tech.t_bar");
        ASSERT_NE(tBarTech, nullptr);
        EXPECT_EQ(tBarTech->GetInteger("ResearchCost"), 500'000);
    }

    TEST(KestrelContent, TheBuildModeBuildingsKeepTheValuesTheyHadAsCSharpLiterals)
    {
        const auto result = BuildWithModuleSchemas(ProjectSources());
        ASSERT_TRUE(result.Succeeded()) << Errors(result);
        ASSERT_GE(result.Database->GetDefinitions(Content::kBuilding).Num(), static_cast<i32>(kLegacyBuildModeBuildings.size()));

        for (sizet i = 0; i < kLegacyBuildModeBuildings.size(); ++i)
        {
            const LegacyBuilding& legacy = kLegacyBuildModeBuildings[i];
            SCOPED_TRACE(std::string(legacy.Id));
            const ContentDefinition* building = result.Database->Find(legacy.Id);
            ASSERT_NE(building, nullptr);
            EXPECT_EQ(building->GetString("Name"), legacy.Name);
            EXPECT_EQ(building->GetInteger("MenuOrder"), static_cast<i64>(i + 1)) << "key " << i + 1 << " selects it, as before";
            EXPECT_EQ(building->GetInteger("Cost"), legacy.Cost * 100);
            // The build mode reads them as floats (GameContent narrows doubles), so
            // the float of the file's value must be the literal's float bit for bit:
            // compared as bits, not with a tolerance, on purpose.
            const glm::dvec3 size = *building->GetVec3("Size");
            const glm::dvec4 color = *building->GetVec4("Color");
            for (int c = 0; c < 3; ++c)
                EXPECT_EQ(std::bit_cast<u32>(static_cast<f32>(size[c])), std::bit_cast<u32>(legacy.Size[c])) << "Size[" << c << "]";
            for (int c = 0; c < 4; ++c)
                EXPECT_EQ(std::bit_cast<u32>(static_cast<f32>(color[c])), std::bit_cast<u32>(legacy.Color[c])) << "Color[" << c << "]";
            // #1752: the ski school is a research node of the 1950s tree; the
            // other four are available from the start.
            const auto required = building->GetReferences("RequiresTech");
            if (legacy.Id == "kestrel.building.ski_school")
            {
                ASSERT_EQ(required.size(), 1u);
                EXPECT_EQ(required[0].ToView(), "kestrel.tech.ski_school");
            }
            else
                EXPECT_TRUE(required.empty()) << "available from the start";
        }

        // The build mode's key order (MenuOrder, then ID): a later building may not
        // sort ahead of these five, or keys 1 to 5 would select something else.
        std::vector<std::pair<i64, std::string>> order;
        for (const ContentDefinition* building : result.Database->GetDefinitions(Content::kBuilding))
            order.emplace_back(*building->GetInteger("MenuOrder"), building->Id.ToStdString());
        std::ranges::sort(order);
        for (sizet i = 0; i < kLegacyBuildModeBuildings.size(); ++i)
            EXPECT_EQ(order[i].second, kLegacyBuildModeBuildings[i].Id) << "key " << i + 1;
    }

    // Adding a definition is a data edit: a new file with a new building and the
    // tech node it needs loads with the module as built, and the fingerprint moves.
    TEST(KestrelContent, ANewDefinitionNeedsNoCodeChange)
    {
        std::vector<ContentSource> sources = ProjectSources();
        const auto before = BuildWithModuleSchemas(sources);
        ASSERT_TRUE(before.Succeeded()) << Errors(before);

        sources.push_back({ FString("Assets/Content/Mods/Chapel.olocontent"), FString(R"(Definitions:
  - Type: TechNode
    Id: kestrel.tech.alpine_architecture
    SchemaVersion: 2
    Name: Alpine architecture
    Year: 1958
    ResearchCost: 3000
  - Type: Building
    Id: kestrel.building.chapel
    SchemaVersion: 2
    Name: Chapel
    MenuOrder: 6
    Size: [6, 9, 10]
    Cost: 900
    RequiresTech: [kestrel.tech.alpine_architecture]
)") });
        const auto after = BuildWithModuleSchemas(sources);
        ASSERT_TRUE(after.Succeeded()) << Errors(after);
        EXPECT_NE(after.Database->Find("kestrel.building.chapel"), nullptr);
        EXPECT_EQ(after.Database->GetDefinitions(Content::kBuilding).Num(), before.Database->GetDefinitions(Content::kBuilding).Num() + 1);
        EXPECT_NE(after.Database->GetFingerprint().Value, before.Database->GetFingerprint().Value);
        EXPECT_DOUBLE_EQ(after.Database->Find("kestrel.building.chapel")->GetVec4("Color")->x, 0.5) << "the schema's default colour";
    }

    // The editor and OloServer read content through the host on the project's
    // loose files; a packaged OloRuntime reads the same files from the asset pack.
    // All three must give the fingerprint the files themselves give.
    TEST(KestrelContent, LooseCookedAndHostGiveTheSameFingerprint)
    {
        // A content-defined convention in the copied project's content exercises the
        // live consumer through both asset paths, without adding shipped values.
        std::string diamondId = "kestrel.piste_rule.fixture_diamond";
        diamondId.append(128 - diamondId.size(), 'x');
        const std::string diamond = "Definitions:\n  - Type: PisteRule\n    Id: " + diamondId + R"(
    SchemaVersion: 2
    Name: Fixture diamond
    Convention: FixtureRegionalDiamonds
    Rank: 1
    MaxGradientPercent: 70
    MinimumWidthCm: 450
)";
        auto sources = ProjectSources();
        sources.push_back({ FString("FixtureDiamond.olocontent"), FString(diamond) });
        const auto extended = BuildWithModuleSchemas(sources);
        ASSERT_TRUE(extended.Succeeded()) << Errors(extended);
        const auto expected = extended.Database->GetFingerprint();

        // A copy of the project's content in a project of its own, so the real
        // project's asset registry is never written.
        const fs::path dir = FreshTempDir("ContentLooseCooked");
        fs::create_directories(dir / "Assets");
        fs::copy(ContentDirectory(), dir / "Assets" / "Content", fs::copy_options::recursive);
        WriteText(dir / "Assets" / "Content" / "FixtureDiamond.olocontent", diamond);
        WriteText(dir / "Kestrel.oloproj", "Project:\n  Name: KESTREL content copy\n  StartScene: \"\"\n  AssetDirectory: Assets\n"
                                           "  ScriptModulePath: \"\"\n  GameModule: Kestrel\n");
        // Back to the real project and its asset manager (none) on every exit, an
        // assertion's included: the tests after this one expect exactly that.
        const RestoreProject restoreProject;
        ASSERT_TRUE(Project::Load(dir / "Kestrel.oloproj"));
        ASSERT_NE(GameModuleHost::GetActive(), nullptr) << "the copy names the module, so it stays active";

        auto editorAssets = Ref<EditorAssetManager>::Create();
        editorAssets->Initialize(/*startFileWatcher=*/false);
        Project::SetAssetManager(editorAssets);
        ASSERT_TRUE(editorAssets->SerializeAssetRegistry());

        std::string reason;
        const auto loose = GameModuleHost::GetActiveContentFingerprint(&reason);
        ASSERT_TRUE(loose.has_value()) << reason;
        EXPECT_EQ(*loose, expected);
        EXPECT_EQ(loose->ToString().substr(0, 19), "kestrel-content-v1:");
        ExerciseNetworkRating(diamondId);
        const auto startWeather = []
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            auto entity = scene->CreateEntityWithUUID(OloEngine::UUID(1735), "Climate");
            entity.AddComponent<KestrelWeatherComponent>();
            entity.AddComponent<KestrelGeoReferenceComponent>();
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            return scene;
        };
        const auto looseWorld = startWeather();
        ASSERT_TRUE(Weather::Sample(*looseWorld, { 0.0f, 0.0f, 0.0f }));

        // Start from the published cook registry and add only the definition
        // this fixture created. The loose scan must not hide missing shipped
        // registry rows.
        const auto diamondHandle = editorAssets->GetAssetHandleFromFilePath("Assets/Content/FixtureDiamond.olocontent");
        ASSERT_NE(static_cast<u64>(diamondHandle), 0u);
        AssetRegistry authoredRegistry;
        ASSERT_TRUE(authoredRegistry.Deserialize(ProjectDirectory() / "AssetRegistry.oar"));
        ASSERT_TRUE(authoredRegistry.AddAsset(editorAssets->GetMetadata(diamondHandle)));
        ASSERT_TRUE(authoredRegistry.Serialize(dir / "AssetRegistry.oar"));

        auto cookAssets = Ref<EditorAssetManager>::Create();
        cookAssets->InitializeReadOnly();
        Project::SetAssetManager(cookAssets);
        AssetRegistry registry;
        for (const AssetHandle handle : authoredRegistry.GetAssetHandlesOfType(AssetType::ContentDefinitions))
            ASSERT_TRUE(registry.AddAsset(authoredRegistry.GetMetadata(handle)));
        AssetPackBuilder::BuildSettings settings;
        settings.m_OutputPath = dir / "Content.olopack";
        settings.m_CompressAssets = true;
        settings.m_IncludeScriptModule = false;
        std::atomic<f32> progress = 0.0f;
        const auto built = AssetPackBuilder::BuildFromRegistry(registry, settings, progress);
        ASSERT_TRUE(built.m_Success) << built.m_ErrorMessage;

        auto runtimeAssets = Ref<RuntimeAssetManager>::Create(/*autoLoadDefaultPack=*/false);
        ASSERT_TRUE(runtimeAssets->LoadAssetPack(settings.m_OutputPath));
        Project::SetAssetManager(runtimeAssets);
        const auto cooked = GameModuleHost::GetActiveContentFingerprint(&reason);
        ASSERT_TRUE(cooked.has_value()) << reason;
        EXPECT_EQ(*cooked, expected);
        const auto cookedDatabase = GameModuleHost::GetLastActiveContent()->Database;
        ASSERT_TRUE(cookedDatabase);
        EXPECT_EQ(cookedDatabase->GetDefinitions(Content::kBuilding).Num(), extended.Database->GetDefinitions(Content::kBuilding).Num());
        for (const auto& definition : extended.Database->GetAllDefinitions())
        {
            const auto* cookedDefinition = cookedDatabase->Find(ContentRef::FromId(definition.Id.ToView()));
            ASSERT_NE(cookedDefinition, nullptr);
            EXPECT_EQ(cookedDefinition->Id, definition.Id);
        }
        const auto* model = cookedDatabase->Find("kestrel.economy.slice_1950s");
        ASSERT_NE(model, nullptr);
        EXPECT_EQ(model->GetInteger("OperatorHourlyWage"), 500);
        RecordProperty("extended_content_fingerprint", std::to_string(cooked->Value));
        const auto* ticketOffice = cookedDatabase->Find("kestrel.building.ticket_office");
        ASSERT_NE(ticketOffice, nullptr);
        EXPECT_EQ(ticketOffice->GetInteger("Cost"), 45'000);
        ExerciseNetworkRating(diamondId);
        const auto cookedWorld = startWeather();
        ASSERT_TRUE(Weather::Sample(*cookedWorld, { 0.0f, 0.0f, 0.0f }));
        EXPECT_EQ(StateDigest::Compute(*cookedWorld), StateDigest::Compute(*looseWorld));

        const auto stagedAssets = dir / "Package" / "Assets";
        sizet copiedCount = 0;
        std::string stagingError;
        ASSERT_TRUE(StageProjectRuntimeAssets(dir / "Assets", stagedAssets, copiedCount, stagingError)) << stagingError;
        std::ifstream notice(stagedAssets / "Content" / "NOTICE.txt");
        ASSERT_TRUE(notice.good());
        std::ostringstream text;
        text << notice.rdbuf();
        EXPECT_NE(text.str().find("https://doi.org/10.60669/923n-p390"), std::string::npos);
        EXPECT_NE(text.str().find("https://doi.org/10.60669/gs6w-jd70"), std::string::npos);
        EXPECT_NE(text.str().find("https://creativecommons.org/licenses/by/4.0/"), std::string::npos);

        Project::SetAssetManager(editorAssets);
        runtimeAssets.Reset();
        editorAssets.Reset();
    }

    TEST(KestrelContent, ReloadAffectsNewWorldsAndRefusesMismatchedCheckpoints)
    {
        const fs::path dir = FreshTempDir("ContentWorldPin");
        fs::create_directories(dir / "Assets");
        fs::copy(ContentDirectory(), dir / "Assets" / "Content", fs::copy_options::recursive);
        WriteText(dir / "Kestrel.oloproj", "Project:\n  Name: KESTREL content pin\n  StartScene: \"\"\n  AssetDirectory: Assets\n"
                                           "  ScriptModulePath: \"\"\n  GameModule: Kestrel\n");
        const RestoreProject restoreProject;
        ASSERT_TRUE(Project::Load(dir / "Kestrel.oloproj"));
        auto assets = Ref<EditorAssetManager>::Create();
        assets->Initialize(/*startFileWatcher=*/false);
        Project::SetAssetManager(assets);

        auto playing = Scene::Create();
        playing->SetRenderingEnabled(false);
        playing->CreateEntityWithUUID(OloEngine::UUID(1735), "Climate").AddComponent<KestrelWeatherComponent>();
        // The test process drives runtime steps directly without the editor's
        // application or script bootstrap. Pin at the same world boundary.
        playing->PinGameContent();
        const auto pinned = GameModuleHost::GetSceneContentFingerprint(*playing);
        ASSERT_TRUE(pinned);
        // Take the checkpoint before weather first resolves its normals. A lazy
        // read of project content would let the edit below change this world.
        const auto checkpoint = SaveGameSerializer::CaptureSceneState(*playing);
        ASSERT_FALSE(checkpoint.empty());
        auto control = Scene::Create();
        control->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*control, checkpoint));
        EXPECT_EQ(GameModuleHost::GetSceneContentFingerprint(*control), pinned);
        control->OnUpdateRuntime(Timestep{ 0.0f });
        const auto expected = StateDigest::Compute(*control);

        const auto climatePath = dir / "Assets" / "Content" / "Climate.olocontent";
        const auto climate = YAML::LoadFile(climatePath.string());
        bool changed = false;
        for (auto definition : climate["Definitions"])
        {
            if (definition["Id"].as<std::string>() != "kestrel.climate.slice_valley.month_01")
                continue;
            auto temperature = definition["MeanTemperatureC"];
            temperature = temperature.as<f64>() + 0.25;
            changed = true;
            break;
        }
        ASSERT_TRUE(changed);
        WriteText(climatePath, YAML::Dump(climate));
        const auto handle = assets->GetAssetHandleFromFilePath("Assets/Content/Climate.olocontent");
        ASSERT_NE(static_cast<u64>(handle), 0u);
        (void)assets->ReloadData(handle);

        const auto reloaded = GameModuleHost::GetActiveContentFingerprint();
        ASSERT_TRUE(reloaded);
        EXPECT_NE(reloaded, pinned);
        playing->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(StateDigest::Compute(*playing), expected);
        EXPECT_EQ(GameModuleHost::GetSceneContentFingerprint(*playing), pinned);

        auto next = Scene::Create();
        next->SetRenderingEnabled(false);
        next->CreateEntityWithUUID(OloEngine::UUID(1735), "Climate").AddComponent<KestrelWeatherComponent>();
        next->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(GameModuleHost::GetSceneContentFingerprint(*next), reloaded);
        const auto nextDigest = StateDigest::Compute(*next);
        EXPECT_NE(nextDigest, expected);
        EXPECT_FALSE(SaveGameSerializer::RestoreSceneState(*next, checkpoint));
        EXPECT_EQ(StateDigest::Compute(*next), nextDigest);
        EXPECT_EQ(GameModuleHost::GetSceneContentFingerprint(*next), reloaded);
    }

    TEST(KestrelContent, LiftRunningCostsMustFitTheUnpaidMonth)
    {
        auto sources = ProjectSources();
        const auto lifts = std::ranges::find_if(sources, [](const ContentSource& source)
                                                { return source.Path.ToView().ends_with("LiftTypes.olocontent"); });
        ASSERT_NE(lifts, sources.end());
        auto definitions = YAML::Load(lifts->Text.ToStdString());
        for (const char* field : { "EnergyCostPerHour", "MaintenanceCostPerHour" })
        {
            auto first = definitions["Definitions"][0];
            first[field] = 5'000'000'000LL;
            lifts->Text = FString(YAML::Dump(definitions));
            const auto upper = BuildWithModuleSchemas(sources);
            ASSERT_TRUE(upper.Succeeded()) << Errors(upper);
            first[field] = 5'000'000'001LL;
            lifts->Text = FString(YAML::Dump(definitions));
            EXPECT_FALSE(BuildWithModuleSchemas(sources).Succeeded()) << field;
            first[field] = 0;
        }
    }

    TEST(KestrelContent, PassProductDefaultPriceMustStayWithinSaveRange)
    {
        auto makePassSource = [](i64 defaultPriceWhole, i64 referencePriceWhole)
        {
            std::vector<ContentSource> sources = ProjectSources();
            sources.push_back({ FString("Assets/Content/ExtraPass.olocontent"),
                                FString(std::format(
                                    "Definitions:\n"
                                    "  - Type: PassProduct\n"
                                    "    Id: kestrel.pass.test_cap\n"
                                    "    SchemaVersion: 1\n"
                                    "    Name: Cap test pass\n"
                                    "    Kind: Season\n"
                                    "    DefaultPrice: {}\n"
                                    "    ReferencePrice: {}\n"
                                    "    ExpectedVisitsPerSeason: 10\n"
                                    "    ElasticityBasisPoints: 1600\n",
                                    defaultPriceWhole, referencePriceWhole)) });
            return sources;
        };

        // Zero and the maximum command/save price (1,000,000 whole = 100,000,000 minor) remain valid.
        EXPECT_TRUE(BuildWithModuleSchemas(makePassSource(0, 5)).Succeeded());
        EXPECT_TRUE(BuildWithModuleSchemas(makePassSource(1'000'000, 1'000'000)).Succeeded());

        // Above the save limit must be refused at content validation so saves cannot be written and rejected on load.
        const auto overLimit = BuildWithModuleSchemas(makePassSource(1'000'001, 1'000'001));
        EXPECT_FALSE(overLimit.Succeeded()) << "DefaultPrice 1,000,001 whole exceeds kMaxPassPrice and must fail content validation";
    }
} // namespace Kestrel::Tests
