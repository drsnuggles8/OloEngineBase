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
        u64 Edit = 0; // closed construction to replace atomically, zero for a new piste
    };
    static_assert(sizeof(TrailCommand) == 392);

    struct TrailQuote
    {
        OloEngine::GameCommandVerdict Verdict;
        Ledger::Money Cost = 0;
        Ledger::Money Credit = 0;
        i32 SteepestSection = 0;
        i32 BadPoint = -1; // Zero-based sketch index, or no point to highlight.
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
        [[nodiscard]] OloEngine::GameCommandVerdict Remove(const OloEngine::Scene& scene, const Construction::Record& record,
                                                           bool checkJunctions = true);

      private:
        [[nodiscard]] OloEngine::GameCommandVerdict LayOut(const OloEngine::Scene& scene, Construction::Record& record, TrailQuote& quote,
                                                           bool redo, const Construction::GroundHeightQuery& height, PisteEdit& piste);
    };

    [[nodiscard]] std::optional<std::string> CheckTrailCrossing(const Construction::Record& trail, const LiftLine::CrossingLine& lift,
                                                                const LiftLine::Breaks& cells, const LiftLine::BandCeiling& ceiling,
                                                                const Network* network = nullptr,
                                                                const Construction::Record* builtLift = nullptr);

    // Measures a present named trail on the ground a visitor reads (#2157): refused
    // when it is now steeper than its advertised rating or no longer clears a lift.
    // `without` is a lift on its way out, which it need not clear.
    [[nodiscard]] OloEngine::GameCommandVerdict FitPiste(const OloEngine::Scene& scene, const Construction::Record& trail, u64 without,
                                                         const Construction::GroundHeightQuery& height, const LiftLine::Breaks& cells,
                                                         const LiftLine::BandCeiling& ceiling, PisteFit& fit);

    // An edited piste can join only unowned nodes and older constructions.
    [[nodiscard]] Id SnapTrailPoint(const OloEngine::Scene& scene, glm::vec3& hit, u64 edit = 0);

    void RegisterTrailBindings(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::PisteNetwork

namespace Kestrel::Construction
{
    [[nodiscard]] PisteNetwork::TrailQuote GetTrailPreview(const OloEngine::Scene& scene, const PisteNetwork::TrailCommand& command);
}
