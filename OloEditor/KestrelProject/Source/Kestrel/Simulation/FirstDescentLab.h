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
} // namespace Kestrel::FirstDescent
