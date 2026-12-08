// The world's simulation component on the real gameplay schedule (issue #1841):
// it exists from the first step, its random-number domains are authoritative state
// (copied into Play, saved, restored), and only the explicit reseed command
// changes future uncertainty, recording itself in the lineage.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Hash.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        std::vector<u32> DrawEach(Scene& scene, u32 perDomain)
        {
            std::vector<u32> out;
            for (sizet i = 0; i < kRngDomainCount; ++i)
            {
                KestrelRng& rng = Simulation::Rng(scene, static_cast<RngDomain>(i));
                for (u32 n = 0; n < perDomain; ++n)
                    out.push_back(rng.NextU32());
            }
            return out;
        }

        const GameComponentInfo& SimulationInfo()
        {
            const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelSimulationComponent");
            EXPECT_NE(info, nullptr);
            return *info;
        }
    } // namespace

    using KestrelSimulation = KestrelSceneTest;

    TEST_F(KestrelSimulation, TheFirstStepGivesTheSceneItsSimulationOnAFixedEntity)
    {
        EXPECT_EQ(Simulation::Find(*m_Scene), nullptr);
        RunFrames(1);

        const KestrelSimulationComponent* simulation = Simulation::Find(*m_Scene);
        ASSERT_NE(simulation, nullptr);
        Entity entity = m_Scene->TryGetEntityWithUUID(UUID(Simulation::kSimulationEntityId)).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(entity));
        EXPECT_EQ(&entity.GetComponent<KestrelSimulationComponent>(), simulation);
        EXPECT_TRUE(simulation->RngSeeded);
        EXPECT_EQ(simulation->WorldSeed, KestrelSimulationComponent{}.WorldSeed);
        for (sizet i = 0; i < kRngDomainCount; ++i)
        {
            const auto domain = static_cast<RngDomain>(i);
            EXPECT_EQ(simulation->Rng[domain], Simulation::SeedDomain(simulation->WorldSeed, domain)) << RngDomainName(domain);
        }

        RunFrames(5);
        EXPECT_EQ(m_Scene->GetAllEntitiesWith<KestrelSimulationComponent>().size(), 1u) << "one per scene, created once";
    }

    // A scene file chooses its world seed; the domains start from it.
    TEST_F(KestrelSimulation, AnAuthoredWorldSeedRoundTripsThroughTheSceneFileAndSeedsTheDomains)
    {
        constexpr u64 kSeed = 0x0123'4567'89AB'CDEFull;
        Entity world = m_Scene->CreateEntity("World");
        world.AddComponent<KestrelSimulationComponent>().WorldSeed = kSeed;
        const std::string yaml = SceneSerializer(m_Scene).SerializeToYAML();
        EXPECT_NE(yaml.find("KestrelSimulationComponent"), std::string::npos);

        Ref<Scene> loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(loaded).DeserializeFromYAML(yaml));
        const KestrelSimulationComponent* fromFile = Simulation::Find(*loaded);
        ASSERT_NE(fromFile, nullptr);
        EXPECT_EQ(fromFile->WorldSeed, kSeed);
        EXPECT_FALSE(fromFile->RngSeeded) << "a scene file carries the seed, not generator state";

        KestrelRng& weather = Simulation::Rng(*loaded, RngDomain::Weather);
        EXPECT_EQ(weather, Simulation::SeedDomain(kSeed, RngDomain::Weather));
        EXPECT_EQ(loaded->GetAllEntitiesWith<KestrelSimulationComponent>().size(), 1u) << "the authored one is used, none added";
    }

    // AUD-03: randomness is preserved by default. Reloading a save and taking the
    // same actions gives the same numbers: a reload neither rerolls nor penalises.
    TEST_F(KestrelSimulation, ASaveGameRestoresEveryDomainAndTheLineage)
    {
        RunFrames(3);
        (void)DrawEach(*m_Scene, 5);
        ReseedFutureUncertaintyCommand reseed;
        reseed.NewSeed = 99;
        reseed.DomainMask = RngDomainBit(RngDomain::Lifts);
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Simulation::kReseedCommand, reseed).Accepted);
        RunFrames(1);

        const KestrelSimulationComponent before = *Simulation::Find(*m_Scene);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        const std::vector<u32> afterSave = DrawEach(*m_Scene, 50);

        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));
        const KestrelSimulationComponent* restored = Simulation::Find(*m_Scene);
        ASSERT_NE(restored, nullptr);
        EXPECT_EQ(restored->WorldSeed, before.WorldSeed);
        EXPECT_EQ(restored->Rng, before.Rng);
        EXPECT_EQ(restored->Lineage, before.Lineage);
        EXPECT_EQ(DrawEach(*m_Scene, 50), afterSave) << "the restored world draws the numbers the saved one would have";
    }

    // Play runs on a copy of the edit scene; the copy carries the generators.
    TEST_F(KestrelSimulation, SceneCopyForPlayCarriesTheGenerators)
    {
        (void)Simulation::Ensure(*m_Scene);
        (void)DrawEach(*m_Scene, 3);
        Ref<Scene> playing = Scene::Copy(m_Scene);
        const KestrelSimulationComponent* copied = Simulation::Find(*playing);
        ASSERT_NE(copied, nullptr);
        EXPECT_EQ(copied->Rng, Simulation::Find(*m_Scene)->Rng);
    }

    TEST_F(KestrelSimulation, TheReseedCommandReplacesOnlyTheMaskedDomainsAndRecordsItself)
    {
        RunFrames(2);
        (void)DrawEach(*m_Scene, 4);
        const KestrelRngDomainSet before = Simulation::Find(*m_Scene)->Rng;

        ReseedFutureUncertaintyCommand reseed;
        reseed.NewSeed = 0xFEEDull;
        reseed.DomainMask = RngDomainBit(RngDomain::Weather) | RngDomainBit(RngDomain::Events);
        const GameCommandReceipt receipt = m_Scene->GetGameState().Commands.Submit(*m_Scene, Simulation::kReseedCommand, reseed);
        ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
        EXPECT_EQ(Simulation::Find(*m_Scene)->Rng, before) << "nothing changes before the command point";
        // The command point is the start of the next step, before the clock moves.
        const u64 commandSecond = Clock::Now(*m_Scene);
        RunFrames(1);

        const KestrelSimulationComponent& after = *Simulation::Find(*m_Scene);
        for (sizet i = 0; i < kRngDomainCount; ++i)
        {
            const auto domain = static_cast<RngDomain>(i);
            if ((reseed.DomainMask & RngDomainBit(domain)) != 0)
                EXPECT_EQ(after.Rng[domain], Simulation::SeedDomain(reseed.NewSeed, domain)) << RngDomainName(domain);
            else
                EXPECT_EQ(after.Rng[domain], before[domain]) << RngDomainName(domain) << " was not named and must not move";
        }
        ASSERT_EQ(after.Lineage.Reseeds.size(), 1u);
        EXPECT_EQ(after.Lineage.Reseeds[0].SimulatedSecond, commandSecond) << "simulated time, not the engine step count";
        EXPECT_EQ(after.Lineage.Reseeds[0].NewSeed, reseed.NewSeed);
        EXPECT_EQ(after.Lineage.Reseeds[0].DomainMask, reseed.DomainMask);
        EXPECT_EQ(after.WorldSeed, KestrelSimulationComponent{}.WorldSeed) << "the world seed is provenance; a reseed does not rewrite it";
    }

    // The lineage never outgrows what a load accepts: the oldest record goes and
    // is counted, so every save the game writes can be loaded again.
    TEST_F(KestrelSimulation, AFullLineageDropsItsOldestRecordAndStaysLoadable)
    {
        KestrelSimulationComponent& simulation = Simulation::Ensure(*m_Scene);
        simulation.Lineage.Reseeds.resize(Simulation::kMaxLineageRecords);
        for (u32 i = 0; i < Simulation::kMaxLineageRecords; ++i)
            simulation.Lineage.Reseeds[i] = { i, i, 1, 0 };

        ReseedFutureUncertaintyCommand reseed;
        reseed.NewSeed = 7;
        reseed.DomainMask = RngDomainBit(RngDomain::Economy);
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Simulation::kReseedCommand, reseed).Accepted);
        RunFrames(1);

        const KestrelRngLineage& lineage = Simulation::Find(*m_Scene)->Lineage;
        ASSERT_EQ(lineage.Reseeds.size(), Simulation::kMaxLineageRecords);
        EXPECT_EQ(lineage.DroppedReseeds, 1u);
        EXPECT_EQ(lineage.Reseeds.front().SimulatedSecond, 1u) << "the oldest record went";
        EXPECT_EQ(lineage.Reseeds.back().NewSeed, 7u);

        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save)) << "a full lineage must still load";
        EXPECT_EQ(Simulation::Find(*m_Scene)->Lineage.DroppedReseeds, 1u);
        EXPECT_EQ(Simulation::Find(*m_Scene)->Lineage.Reseeds.size(), Simulation::kMaxLineageRecords);
    }

    // Reseeding every domain with S gives the domains of a new world seeded with S.
    TEST_F(KestrelSimulation, ReseedingEveryDomainEqualsANewWorldWithThatSeed)
    {
        RunFrames(1);
        (void)DrawEach(*m_Scene, 7);
        ReseedFutureUncertaintyCommand reseed;
        reseed.NewSeed = 1234;
        reseed.DomainMask = kAllRngDomainsMask;
        ASSERT_TRUE(m_Scene->GetGameState().Commands.Submit(*m_Scene, Simulation::kReseedCommand, reseed).Accepted);
        RunFrames(1);

        KestrelSimulationComponent fresh;
        fresh.WorldSeed = 1234;
        for (sizet i = 0; i < kRngDomainCount; ++i)
        {
            const auto domain = static_cast<RngDomain>(i);
            EXPECT_EQ(Simulation::Find(*m_Scene)->Rng[domain], Simulation::EffectiveRng(fresh, domain));
        }
    }

    TEST_F(KestrelSimulation, AReseedThatNamesNoRealDomainIsRefusedAtSubmit)
    {
        ReseedFutureUncertaintyCommand none;
        none.NewSeed = 1;
        const auto refusedEmpty = m_Scene->GetGameState().Commands.Submit(*m_Scene, Simulation::kReseedCommand, none);
        EXPECT_FALSE(refusedEmpty.Accepted);
        EXPECT_NE(refusedEmpty.Reason.find("mask is 0"), std::string::npos) << refusedEmpty.Reason;

        ReseedFutureUncertaintyCommand unknown;
        unknown.DomainMask = 1u << 31u;
        const auto refusedUnknown = m_Scene->GetGameState().Commands.Submit(*m_Scene, Simulation::kReseedCommand, unknown);
        EXPECT_FALSE(refusedUnknown.Accepted);
        EXPECT_NE(refusedUnknown.Reason.find("does not exist"), std::string::npos) << refusedUnknown.Reason;
    }

    // Two simulation components (a duplicated entity) is an authoring mistake;
    // every reader agrees on the one with the lowest id.
    TEST_F(KestrelSimulation, WithTwoComponentsEveryReaderUsesTheLowestEntityId)
    {
        Entity high = m_Scene->CreateEntityWithUUID(UUID(900), "High");
        high.AddComponent<KestrelSimulationComponent>().WorldSeed = 2;
        Entity low = m_Scene->CreateEntityWithUUID(UUID(100), "Low");
        low.AddComponent<KestrelSimulationComponent>().WorldSeed = 1;
        RunFrames(1);
        EXPECT_EQ(Simulation::Find(*m_Scene), &low.GetComponent<KestrelSimulationComponent>());
        EXPECT_EQ(Simulation::Find(std::as_const(*m_Scene)), &low.GetComponent<KestrelSimulationComponent>());
        EXPECT_FALSE(high.GetComponent<KestrelSimulationComponent>().RngSeeded) << "the other one is not simulated";
    }

    // A save is a file from outside the process: a generator this build cannot
    // hold, or one that is not a valid PCG32 stream, fails the load.
    TEST_F(KestrelSimulation, AMalformedSimulationSaveBlockFailsInsteadOfLoadingWrongState)
    {
        const GameComponentInfo& info = SimulationInfo();
        ASSERT_TRUE(static_cast<bool>(info.SerializeSaveGame));

        const auto writeBlock = [](u32 version, u64 stream, u64 increment, u32 lineageCount, bool streamTwice = false)
        {
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            u64 seed = 5;
            u32 count = streamTwice ? 2 : 1;
            u64 state = 77;
            u64 dropped = 0;
            writer << version << seed << count << stream << state << increment;
            if (streamTwice)
                writer << stream << state << increment;
            writer << dropped << lineageCount;
            return bytes;
        };
        const auto load = [&info](const std::vector<u8>& bytes)
        {
            KestrelSimulationComponent target;
            FMemoryReader reader(bytes);
            info.SerializeSaveGame(reader, &target);
            return !reader.IsError();
        };

        const std::string_view weather = RngDomainName(RngDomain::Weather);
        const u64 weatherStream = Hash::FNV1a64(weather.data(), weather.size());
        EXPECT_TRUE(load(writeBlock(2, weatherStream, 3, 0))) << "the well-formed control must load";
        EXPECT_FALSE(load(writeBlock(1, weatherStream, 3, 0))) << "version 1 recorded engine ticks in the lineage";
        EXPECT_FALSE(load(writeBlock(3, weatherStream, 3, 0))) << "a later block version";
        EXPECT_FALSE(load(writeBlock(2, 0xDEADBEEFull, 3, 0))) << "a domain this build does not have";
        EXPECT_FALSE(load(writeBlock(2, weatherStream, 4, 0))) << "an even increment is no PCG32 stream";
        EXPECT_FALSE(load(writeBlock(2, weatherStream, 3, Simulation::kMaxLineageRecords + 1))) << "an absurd lineage count";
        EXPECT_FALSE(load(writeBlock(2, weatherStream, 3, 0, /*streamTwice=*/true))) << "one domain listed twice";
    }
} // namespace Kestrel::Tests
