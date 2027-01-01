#pragma once

// A new game's first resort as a player builds it on the first morning (#2169, #2293): the
// First Descent tow and its run, a second tow beside it with a run on its other side, and a
// restaurant by the bottom station. All throw what a command was refused for.

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Snow/KestrelFairWinter.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    // The random numbers of the first `count` winters the New game page offers.
    inline std::vector<u64> OfferedWinters(sizet count)
    {
        const auto content = OloEngine::GameModuleHost::GetActiveContent();
        const auto normals = content && content->Database ? Weather::ReadSliceNormals(*content->Database) : std::nullopt;
        if (!normals)
            throw std::runtime_error("no climate in the content");
        const auto need = Snow::NeedOf(content->Database.get(), "kestrel.piste_rule.eu_blue");
        std::vector<u64> winters;
        for (u64 number = 1; winters.size() < count && number < 1'000; ++number)
        {
            if (Snow::IsGoodFirstWinter(*normals, number, FirstDescent::kBaseAltitudeMetres, need))
                winters.push_back(number);
        }
        return winters;
    }

    struct OpeningResort
    {
        OloEngine::Ref<OloEngine::Scene> Valley;
        std::vector<u64> Tows; // construction records
        std::vector<u64> Runs;
        u64 Day = 44; // since the start: 15 December, when the season opens

        // `capital`: the opening money in minor units, 0 for the game's own. `running`: with physics and
        // scripts, as the game has it; whoever asks for it ends the runtime.
        explicit OpeningResort(u64 winter, u32 lifts = 1, i64 capital = 0, bool running = false)
        {
            ResetWaterSystems();
            Valley = OloEngine::Scene::Create();
            Valley->SetRenderingEnabled(false);
            if (!OloEngine::SceneSerializer(Valley).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"))
                throw std::runtime_error("the start scene did not load");
            Valley->PinGameContent();
            auto data = nlohmann::json::object();
            if (capital > 0)
                data["opening_capital_minor"] = capital;
            Valley->PrepareNewGameWorld({ .Seed = winter, .Data = data });
            if (running)
                Valley->OnRuntimeStart();
            else
                OloEngine::GameModuleHost::GetActive()->StartWorld(*Valley);
            World::OpenResort(*Valley);
            Valley->OnUpdateRuntime(OloEngine::Timestep{ 0.0f });
            AdvanceTo(FirstDescent::kNewGameMorning);

            Apply(LiftTool::kBuildCommand, FirstDescent::Tow(*Valley));
            Tows.push_back(NewestRecord());
            const auto run = FirstDescent::Run(*Valley, *LiftTool::FindBuilt(*Valley, Tows[0]));
            Apply(PisteNetwork::kBuildTrail, run);
            Runs.push_back(NewestRecord());
            if (lifts > 1)
                BuildSecondLift();
            for (const u64 lift : Tows)
                Apply(Construction::kTest, Construction::ObjectCommand{ lift });
            AdvanceTo(Clock::Now(*Valley) + Construction::Find(*Valley)->TestDurationSeconds);
            for (const auto* objects : { &Tows, &Runs })
            {
                for (const u64 object : *objects)
                    Apply(Construction::kOpen, Construction::ObjectCommand{ object });
            }
        }

        template<typename Payload>
        void Apply(std::string_view command, const Payload& payload)
        {
            auto& commands = Valley->GetGameState().Commands;
            const auto receipt = commands.Submit(*Valley, command, payload);
            if (!receipt.Accepted)
                throw std::runtime_error(std::format("{}: {}", command, receipt.Reason));
            Valley->OnUpdateRuntime(OloEngine::Timestep{ 0.0f });
            const auto outcome = commands.GetOutcome(receipt.Id);
            if (outcome.Status != OloEngine::GameCommandStatus::Applied)
                throw std::runtime_error(std::format("{}: {}", command, outcome.Reason));
        }

        void AdvanceTo(u64 second)
        {
            if (Clock::Now(*Valley) >= second)
                return;
            auto& clock = Clock::Ensure(*Valley);
            clock.StepBudgetMicroseconds = 0;
            const auto receipt = Valley->GetGameState().Commands.Submit(*Valley, Clock::kAdvanceToCommand, AdvanceToCommand{ second, 0, 0 });
            for (u32 i = 0; receipt.Accepted && i < 10'000 && Clock::Now(*Valley) < second; ++i)
                Valley->OnUpdateRuntime(OloEngine::Timestep{ 1.0f / 60.0f });
            if (Clock::Now(*Valley) != second)
                throw std::runtime_error("the clock did not get to " + std::to_string(second) + ": " + receipt.Reason);
        }
        void AdvanceToHour(u64 hour)
        {
            AdvanceTo(Day * kSecondsPerDay + hour * 3'600);
        }

        // On to the first morning of the season with snow on the first run, at 08:00.
        void AdvanceToFirstOpenDay()
        {
            AdvanceToHour(8);
            while (Snow::IsRunClosedForSnow(*Valley, Runs[0]))
            {
                if (Day >= 75)
                    throw std::runtime_error("an offered winter has no snow for the first run by the middle of January");
                ++Day;
                AdvanceToHour(8);
            }
        }

        // A run drawn again where it is, as its sketch sends it: every section between two of its
        // points cut into `pieces`, or only the one that starts at point `only`, and all of it `widerCm`
        // wider. It must be closed.
        [[nodiscard]] PisteNetwork::TrailCommand Redrawn(u64 run, u32 pieces, u32 widerCm = 0, std::optional<i32> only = {}) const
        {
            const auto& record = *std::ranges::find(Construction::Find(*Valley)->Records, run, &Construction::Record::Id);
            PisteNetwork::TrailCommand command;
            command.Edit = run;
            command.Work = OloEngine::ContentRef::FromId(record.Definition.ToView());
            command.Advertised = OloEngine::ContentRef::FromId(record.Trail.Advertised.ToView());
            command.From = record.Trail.From;
            command.To = record.Trail.To;
            command.Flags = Construction::IsSmoothTrail(record) ? PisteNetwork::kSmoothTrail : 0u;
            const auto& points = record.Shape.Points;
            const auto add = [&](glm::dvec2 metres, u32 width)
            {
                if (command.Count == command.Points.size())
                    throw std::runtime_error("a run has no room for so many points");
                const glm::dvec2 centimetres = glm::round(metres * 100.0);
                command.Points[command.Count] = { static_cast<i32>(centimetres.x), static_cast<i32>(centimetres.y) };
                command.WidthsCm[command.Count++] = width + widerCm;
            };
            for (i32 i = 0; i + 1 < points.Num(); ++i)
            {
                const u32 cuts = !only || *only == i ? pieces : 1;
                for (u32 piece = 0; piece < cuts; ++piece)
                    add(glm::mix(glm::dvec2(points[i]), glm::dvec2(points[i + 1]), static_cast<f64>(piece) / cuts), record.Trail.WidthsCm[i]);
            }
            add(glm::dvec2(points.Last()), record.Trail.WidthsCm.Last());
            std::ranges::copy(record.Trail.Name.ToView(), command.Name.begin());
            const auto preview = Construction::GetTrailPreview(*Valley, command);
            if (!preview.Verdict.Accepted)
                throw std::runtime_error("the run cannot be drawn again: " + preview.Verdict.Reason);
            command.QuotedCost = preview.Cost;
            command.TerrainSource = preview.Required.TerrainSource;
            command.ForestSource = preview.Required.ForestSource;
            return command;
        }

        // Beside the bottom station.
        void OpenRestaurant(std::string_view building = "kestrel.building.restaurant")
        {
            Apply(Construction::kPlace, FirstDescent::Restaurant(*Valley, building));
            Apply(Construction::kOpen, Construction::ObjectCommand{ NewestRecord() });
        }

        [[nodiscard]] KestrelEconomyComponent& Business()
        {
            return *Economy::Find(*Valley);
        }
        [[nodiscard]] const KestrelGuestsComponent& Visitors()
        {
            return Guests::Ensure(*Valley);
        }
        [[nodiscard]] CalendarDate Today() const
        {
            return Calendar::DateOf(Day * kSecondsPerDay, Clock::ConfigOf(*Clock::Find(*Valley)));
        }
        // 0 Sunday to 6 Saturday.
        [[nodiscard]] u32 Weekday() const
        {
            const auto date = Today();
            return static_cast<u32>((Calendar::DaysFromCivil(date.Year, date.Month, date.Day) % 7 + 11) % 7);
        }
        [[nodiscard]] Ledger::Money Cash() const
        {
            return Ledger::Balance(*Ledger::FindBook(*Ledger::Find(*Valley), Construction::kBook), Ledger::Account::Cash);
        }
        // The wait of whoever joined the longest queue now, in seconds.
        [[nodiscard]] u32 LongestWait() const
        {
            u32 longest = 0;
            for (const auto& lift : Lifts::Find(*Valley)->Operated)
                longest = std::max(longest, Lifts::WaitEstimateSeconds(*Valley, lift));
            return longest;
        }
        // The second lift of BuildSecondLift, priced now, whether or not it is there.
        [[nodiscard]] Construction::PlacementCommand SecondTow(std::string_view type = "kestrel.lift.rope_tow", f32 halfWidth = 2.0f) const
        {
            const std::array line{ glm::vec2(3'575.0f, -2'805.0f), glm::vec2(3'585.0f, -3'020.0f) };
            auto second = Construction::ShapeAt(Construction::Kind::Lift, OloEngine::ContentRef::FromId(type), 0, line, halfWidth);
            const auto quote = Construction::QuotePlacement(*Valley, second);
            second.QuotedCost = quote.Cost;
            second.Uses = quote.Required;
            return second;
        }

        // The second lift, and the first run on its other side the ground and the forest allow. Both are shut.
        void BuildSecondLift(std::string_view type = "kestrel.lift.rope_tow", f32 halfWidth = 2.0f)
        {
            PisteNetwork::TrailCommand first;
            first.Work = OloEngine::ContentRef::FromId("kestrel.work.trail");
            first.Count = 4;
            std::fill_n(first.WidthsCm.begin(), first.Count, 1'200u);
            std::ranges::copy(std::string_view("Larch Meadow"), first.Name.begin());
            Apply(LiftTool::kBuildCommand, SecondTow(type, halfWidth));
            Tows.push_back(NewestRecord());
            const auto tow = LiftTool::FindBuilt(*Valley, Tows.back());
            std::string refused = "no second tow";
            // A run leaves a station above it and reaches one from below, so the corners stand beyond both.
            for (const std::string_view rating : { "kestrel.piste_rule.eu_blue", "kestrel.piste_rule.eu_red" })
            {
                for (const i32 above : { 100, 400, 900 })
                {
                    for (const i32 below : { 100, 400, 900 })
                    {
                        for (i32 aside = 1'600; tow && aside <= 4'400; aside += 200)
                        {
                            auto trail = first;
                            trail.Advertised = OloEngine::ContentRef::FromId(rating);
                            trail.From = tow->Top;
                            trail.To = tow->Bottom;
                            trail.Points[0] = { 358'500, -302'000 };
                            trail.Points[1] = { 358'500 + aside, -302'000 - above };
                            trail.Points[2] = { 357'500 + aside, -280'500 + below };
                            trail.Points[3] = { 357'500, -280'500 };
                            const auto preview = Construction::GetTrailPreview(*Valley, trail);
                            if (!preview.Verdict.Accepted)
                            {
                                refused = preview.Verdict.Reason;
                                continue;
                            }
                            trail.QuotedCost = preview.Cost;
                            trail.TerrainSource = preview.Required.TerrainSource;
                            trail.ForestSource = preview.Required.ForestSource;
                            Apply(PisteNetwork::kBuildTrail, trail);
                            Runs.push_back(NewestRecord());
                            return;
                        }
                    }
                }
            }
            throw std::runtime_error("the second tow has no run: " + refused);
        }

      private:
        [[nodiscard]] u64 NewestRecord() const
        {
            return Construction::Find(*Valley)->Records.Last().Id;
        }
    };
} // namespace Kestrel::Tests
