#pragma once

#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelTrailTool.h"

#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

// The playable lab and the invariance recorder quote the same two sketches
// against the scene's own pinned content and terrain. No prebuilt assets.
namespace Kestrel::FirstDescent
{
    inline Construction::PlacementCommand Tow(const OloEngine::Scene& scene)
    {
        const std::array line{ Metres(kBase), Metres(kTowTop) };
        auto command = Construction::ShapeAt(Construction::Kind::Lift, OloEngine::ContentRef::FromId("kestrel.lift.rope_tow"), 0, line, 2.0f);
        const auto quote = Construction::QuotePlacement(scene, command);
        if (!quote.Verdict.Accepted)
            throw std::runtime_error("First Descent tow: " + quote.Verdict.Reason);
        command.QuotedCost = quote.Cost;
        command.Uses = quote.Required;
        return command;
    }

    inline PisteNetwork::TrailCommand Run(const OloEngine::Scene& scene, const LiftTool::Built& built)
    {
        PisteNetwork::TrailCommand command;
        command.Work = OloEngine::ContentRef::FromId("kestrel.work.trail");
        command.Advertised = OloEngine::ContentRef::FromId("kestrel.piste_rule.eu_blue");
        command.From = built.Top;
        command.To = built.Bottom;
        command.Count = static_cast<u32>(kRun.size());
        std::ranges::copy(kRun, command.Points.begin());
        std::fill_n(command.WidthsCm.begin(), command.Count, 1'200u);
        std::ranges::copy(std::string_view("Larch Meadow"), command.Name.begin());
        const auto quote = Construction::GetTrailPreview(scene, command);
        if (!quote.Verdict.Accepted)
            throw std::runtime_error("First Descent piste: " + quote.Verdict.Reason);
        command.QuotedCost = quote.Cost;
        command.TerrainSource = quote.Required.TerrainSource;
        command.ForestSource = quote.Required.ForestSource;
        return command;
    }

    // The First Business lab's investment (#1866): a restaurant a short walk from
    // the bottom station, on the first ground around it that takes the building.
    // Or another building that serves food.
    inline Construction::PlacementCommand Restaurant(const OloEngine::Scene& scene, std::string_view building = "kestrel.building.restaurant")
    {
        const auto definition = OloEngine::ContentRef::FromId(building);
        std::string reason;
        for (const f32 z : { 0.0f, 15.0f, -15.0f, 30.0f, -30.0f, 45.0f })
        {
            for (const f32 x : { -30.0f, -40.0f, -50.0f, -60.0f, 60.0f, 70.0f })
            {
                auto command = Construction::BuildingAt(definition, 0, Metres(kBase).x + x, Metres(kBase).y + z);
                const auto quote = Construction::QuotePlacement(scene, command);
                if (!quote.Verdict.Accepted)
                {
                    reason = quote.Verdict.Reason;
                    continue;
                }
                command.QuotedCost = quote.Cost;
                command.Uses = quote.Required;
                return command;
            }
        }
        throw std::runtime_error("First Business: no ground near the bottom station takes the building, or there is no money for it. At the last place: " + reason);
    }
} // namespace Kestrel::FirstDescent
