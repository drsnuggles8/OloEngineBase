#pragma once

// Shared pieces of the construction tests (KestrelConstructionTest.cpp,
// KestrelConstructionRecordsTest.cpp): a flat 256 m parcel with its site, the
// placements the tests submit, and the command and ledger helpers.

#include "KestrelTestSupport.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"

#include <gtest/gtest.h>

#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace Kestrel::Tests::ConstructionFixture
{
    using namespace OloEngine;
    namespace C = Construction;

        inline constexpr u64 kTerrainId = 18501001;
        inline constexpr u64 kSiteId = 18501002;
        inline constexpr Ledger::LedgerMonth kFirstMonth{ 1950, 1 };

        inline KestrelConstructionComponent& CreateConstructionSite(Scene& scene)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
            terrain.AddComponent<TerrainComponent>();
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 10'000;
            // The authored site, then the world's start: NewWorld opens the book
            // with the site's capital, as the editor's Play and a new game do.
            scene.PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.Speed1Rate = 60;
            clock.Speed5Rate = 240;
            clock.State.Now = 0;
            clock.DriveTimeOfDay = false;
            clock.StepBudgetMicroseconds = 0;
            return site;
        }

        inline KestrelConstructionComponent& SetupConstructionSite(Scene& scene)
        {
            auto& site = CreateConstructionSite(scene);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            return site;
        }

        inline C::PlacementCommand Request(f32 x = 30.0f, std::string_view id = "kestrel.building.hut")
        {
            C::PlacementCommand command = C::BuildingAt(ContentRef::FromId(id), 0, x, 30.0f);
            const auto content = GameModuleHost::GetActiveContent();
            EXPECT_TRUE(content->Database) << content->Reason.ToStdString();
            if (content->Database)
            {
                const auto* definition = content->Database->Find(command.Definition);
                EXPECT_NE(definition, nullptr) << id;
                if (definition)
                    command.QuotedCost = definition->GetInteger("Cost").value();
            }
            return command;
        }

        // A placement of another kind, priced by the module's own quote (as a tool
        // previews it). A refused quote leaves the price at 0, which the command
        // then refuses with the quote's reason.
        inline C::PlacementCommand Shaped(const Scene& scene, C::Kind kind, std::string_view id, std::initializer_list<glm::vec2> points,
                                   f32 halfWidth = 0.0f, f32 target = 0.0f, C::SiteUse uses = {})
        {
            auto command = C::ShapeAt(kind, ContentRef::FromId(id), 0, std::span(points.begin(), points.size()), halfWidth, target);
            command.Uses = uses;
            command.QuotedCost = C::QuotePlacement(scene, command).Cost;
            return command;
        }

        // An axis-aligned square of `kind` around (x, z).
        inline C::PlacementCommand Square(const Scene& scene, C::Kind kind, std::string_view id, f32 x, f32 z, f32 half, f32 target = 0.0f,
                                   C::SiteUse uses = {})
        {
            return Shaped(scene, kind, id, { { x - half, z - half }, { x + half, z - half }, { x + half, z + half }, { x - half, z + half } }, 0.0f,
                          target, uses);
        }

        template<typename T>
        inline GameCommandReceipt Submit(Scene& scene, std::string_view command, const T& payload)
        {
            return scene.GetGameState().Commands.Submit(scene, command, payload);
        }

        template<typename T>
        inline void Apply(Scene& scene, std::string_view command, const T& payload)
        {
            const auto receipt = Submit(scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        }

        inline Ledger::Money Cash(const Scene& scene)
        {
            const auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, C::kBook) : nullptr;
            EXPECT_NE(book, nullptr);
            return book ? Ledger::Balance(*book, Ledger::Account::Cash) : -1;
        }

        inline void ExpectRefusal(Scene& scene, std::string_view command, u64 id, std::string_view reason)
        {
            const auto before = StateDigest::Compute(scene);
            const auto receipt = Submit(scene, command, C::ObjectCommand{ id });
            EXPECT_FALSE(receipt.Accepted);
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }

        inline void AdvanceTo(Scene& scene, u64 when, u32 speed = 5)
        {
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, speed });
            for (int i = 0; i < 10 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
        }
} // namespace Kestrel::Tests::ConstructionFixture
