#pragma once

#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelTrailTool.h"

#include <array>
#include <stdexcept>
#include <string_view>

// The playable lab and the invariance recorder quote the same two sketches
// against the scene's own pinned content and terrain. No prebuilt assets.
namespace Kestrel::FirstDescent
{
    inline Construction::PlacementCommand Tow(const OloEngine::Scene& scene)
    {
        const std::array line{ glm::vec2{ 342, -1816 }, glm::vec2{ 342, -2070 } };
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
        command.Count = 4;
        command.Points[0] = { kBase.X, -207'000 };
        command.Points[1] = { 38'100, -207'000 };
        command.Points[2] = { 38'100, kBase.Z };
        command.Points[3] = kBase;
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
    inline Construction::PlacementCommand Restaurant(const OloEngine::Scene& scene)
    {
        const auto definition = OloEngine::ContentRef::FromId("kestrel.building.restaurant");
        for (const f32 z : { 0.0f, 15.0f, -15.0f, 30.0f, -30.0f, 45.0f })
        {
            for (const f32 x : { -30.0f, -40.0f, -50.0f, -60.0f, 60.0f, 70.0f })
            {
                auto command = Construction::BuildingAt(definition, 0, static_cast<f32>(kBase.X) / 100.0f + x, static_cast<f32>(kBase.Z) / 100.0f + z);
                const auto quote = Construction::QuotePlacement(scene, command);
                if (!quote.Verdict.Accepted)
                    continue;
                command.QuotedCost = quote.Cost;
                command.Uses = quote.Required;
                return command;
            }
        }
        throw std::runtime_error("First Business: no ground near the bottom station takes a restaurant.");
    }
} // namespace Kestrel::FirstDescent
