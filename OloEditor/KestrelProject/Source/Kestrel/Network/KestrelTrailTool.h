#pragma once

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Lifts/KestrelLiftLine.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace Kestrel::PisteNetwork
{
    inline constexpr std::string_view kBuildTrail = "Kestrel.BuildTrail";

    struct TrailCommand
    {
        OloEngine::ContentRef Work;
        OloEngine::ContentRef Advertised;
        u64 From = 0;
        u64 To = 0;
        u64 TerrainSource = 0;
        u64 ForestSource = 0;
        Ledger::Money QuotedCost = 0;
        u32 Count = 0;
        std::array<Point, Construction::kMaxShapePoints> Points{};
        std::array<u32, Construction::kMaxShapePoints> WidthsCm{};
        std::array<char, kPisteNameStorage> Name{};
        u32 Reserved = 0;
    };
    static_assert(sizeof(TrailCommand) == 384);

    struct TrailQuote
    {
        OloEngine::GameCommandVerdict Verdict;
        Ledger::Money Cost = 0;
        Construction::SiteUse Required;
        std::string Assessed;
        f64 Gradient = 0.0;
    };

    // The construction transaction drops this copy on any failure, including
    // a ledger refusal after all nodes, segments and the piste were validated.
    struct TrailDraft
    {
        enum class Mode
        {
            Preview,
            Build,
            Redo
        };
        Network State;
        [[nodiscard]] OloEngine::GameCommandVerdict Add(const OloEngine::Scene& scene, Construction::Record& record,
                                                        TrailQuote& quote, Mode mode);
        [[nodiscard]] OloEngine::GameCommandVerdict Remove(const OloEngine::Scene& scene, const Construction::Record& record);

      private:
        [[nodiscard]] OloEngine::GameCommandVerdict LayOut(const OloEngine::Scene& scene, Construction::Record& record, TrailQuote& quote,
                                                           bool redo, const Construction::GroundHeightQuery& height, PisteEdit& piste);
    };

    [[nodiscard]] std::optional<std::string> CheckTrailCrossing(const Construction::Record& trail, const LiftLine::CrossingLine& lift,
                                                                const LiftLine::Breaks& cells, const LiftLine::BandCeiling& ceiling,
                                                                const Network* network = nullptr,
                                                                const Construction::Record* builtLift = nullptr);

    // Returns the nearest station or junction ID and updates the hit to match.
    [[nodiscard]] Id SnapTrailPoint(const OloEngine::Scene& scene, glm::vec3& hit);

    void RegisterTrailBindings(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::PisteNetwork

namespace Kestrel::Construction
{
    [[nodiscard]] PisteNetwork::TrailQuote GetTrailPreview(const OloEngine::Scene& scene, const PisteNetwork::TrailCommand& command);
}
