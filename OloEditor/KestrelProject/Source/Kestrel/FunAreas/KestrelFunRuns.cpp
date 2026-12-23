#include "OloEnginePCH.h"

#include "Kestrel/FunAreas/KestrelFunRuns.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Construction/KestrelConstructionShape.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/GameplayChannels.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include <mono/metadata/appdomain.h>
#include <mono/metadata/object.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Kestrel::FunRuns
{
    using namespace OloEngine;

    namespace
    {
        // Far above any price a player can meet and far below where sums could overflow.
        constexpr Ledger::Money kMaxPrice = 1'000'000'000'000'000;
        // A piece this worn is worth the crew's way.
        constexpr u16 kWorthMending = 20;

        glm::vec2 Metres(Point point)
        {
            return { static_cast<f32>(point.X / 100.0), static_cast<f32>(point.Z / 100.0) };
        }

        f64 Apart(Point a, Point b)
        {
            const f64 x = (static_cast<f64>(a.X) - b.X) / 100.0, z = (static_cast<f64>(a.Z) - b.Z) / 100.0;
            return std::sqrt(x * x + z * z);
        }

        // Nobody walks as the crow flies: a fifth more.
        u32 WalkSeconds(f64 metres)
        {
            return static_cast<u32>(std::lround(metres * 1.2 * Tuning::kWalkMillisPerMetre / 1'000.0));
        }

        // What a kind of snow does to a sled on a prepared bed (EXP-05).
        Surface SurfaceOf(Kestrel::Snow::Quality quality)
        {
            switch (quality)
            {
                case Kestrel::Snow::Quality::Bare:
                    return { 300, 200, true };
                case Kestrel::Snow::Quality::Powder: // trodden by the crew and the sleds before
                    return { 60, 250 };
                case Kestrel::Snow::Quality::Packed:
                    return { 50, 250 };
                case Kestrel::Snow::Quality::Crud:
                    return { 60, 230 };
                case Kestrel::Snow::Quality::Ice:
                    return { 30, 130 };
                case Kestrel::Snow::Quality::Slush:
                    return { 85, 200 };
                case Kestrel::Snow::Quality::Wet:
                    return { 100, 200 };
            }
            return {};
        }

        std::span<const Step> LineOf(const Construction::RunDesign& design)
        {
            return { design.Line.GetData(), static_cast<sizet>(design.Line.Num()) };
        }

        i32 BuiltHeight(const Construction::RunDesign& design, const Piece& piece)
        {
            const auto& heights = piece.Kind == PieceKind::Curve ? design.WallsCm : design.WavesCm;
            return piece.Point < heights.Num() ? static_cast<i32>(heights[piece.Point]) : 0;
        }

    } // namespace

    std::optional<Kind> KindOf(const ContentDefinition& definition)
    {
        if (definition.Type.ToView() != Content::kFunRun)
            return std::nullopt;
        Kind kind;
        kind.Id = definition.Id;
        kind.Name = FString(definition.GetString("Name").value_or("Toboggan run"));
        const auto whole = [&](std::string_view field)
        { return definition.GetInteger(field).value_or(0); };
        kind.BaseCost = whole("BaseCost");
        kind.CostPerMetre = whole("CostPerMetre");
        kind.CostPerWall = whole("CostPerWall");
        kind.CostPerWaves = whole("CostPerWaves");
        kind.HirePrice = whole("HirePrice");
        kind.MaxWallCm = static_cast<i32>(whole("MaxWallCm"));
        kind.MaxWaveCm = static_cast<i32>(whole("MaxWaveCm"));
        kind.MaxSlopePermille = static_cast<i32>(whole("MaxSlopePermille"));
        kind.DailyGuests = whole("DailyGuests");
        for (const auto& lift : definition.GetReferences("Lifts"))
            kind.Lifts.Add(FString(lift));
        return kind;
    }

    std::optional<Kind> KindOf(const Scene& scene, const Construction::Record& run)
    {
        const auto content = Content::ForScene(scene);
        const auto* definition = content ? content->Find(run.Definition.ToView()) : nullptr;
        return definition ? KindOf(*definition) : std::nullopt;
    }

    std::optional<Ledger::Money> PriceOf(const Kind& kind, const Construction::RunDesign& design)
    {
        const auto metres = static_cast<i64>(design.Line.Num() > 1 ? design.Line.Num() - 1 : 0) * FunRuns::Tuning::kStepCm / 100;
        if (metres > 0 && kind.CostPerMetre > (kMaxPrice - kind.BaseCost) / metres)
            return std::nullopt;
        Ledger::Money cost = kind.BaseCost + kind.CostPerMetre * metres;
        for (const Piece& piece : design.Pieces)
        {
            const i64 height = BuiltHeight(design, piece);
            const Ledger::Money price = piece.Kind == PieceKind::Curve ? kind.CostPerWall / 100 * height : height > 0 ? kind.CostPerWaves
                                                                                                                      : 0;
            if (price > kMaxPrice - cost)
                return std::nullopt;
            cost += price;
        }
        return cost;
    }

    const Construction::Record* Find(const Scene& scene, u64 id)
    {
        const auto* site = id ? Construction::Find(scene) : nullptr;
        if (!site)
            return nullptr;
        const auto it = std::lower_bound(site->Records.begin(), site->Records.end(), id, [](const Construction::Record& record, u64 key)
                                         { return record.Id < key; });
        const bool found = it != site->Records.end() && it->Id == id && it->Present && it->Kind == Construction::Kind::Run && it->Run.Line.Num() > 1;
        return found ? &*it : nullptr;
    }

    const RunState* StateOf(const KestrelGuestsComponent& guests, u64 id)
    {
        const auto it = std::lower_bound(guests.FunRuns.begin(), guests.FunRuns.end(), id, [](const RunState& state, u64 key)
                                         { return state.Run < key; });
        return it != guests.FunRuns.end() && it->Run == id ? &*it : nullptr;
    }

    RunState& Touch(KestrelGuestsComponent& guests, const Construction::Record& run)
    {
        auto it = std::lower_bound(guests.FunRuns.begin(), guests.FunRuns.end(), run.Id, [](const RunState& state, u64 key)
                                   { return state.Run < key; });
        const auto index = static_cast<i32>(it - guests.FunRuns.begin());
        if (it == guests.FunRuns.end() || it->Run != run.Id)
        {
            RunState fresh;
            fresh.Run = run.Id;
            fresh.BuiltAt = run.BuiltAt;
            guests.FunRuns.Insert(fresh, index);
        }
        RunState& state = guests.FunRuns[index];
        if (state.BuiltAt != run.BuiltAt)
        {
            // Changed: its pieces are new, today's riders are not.
            state.BuiltAt = run.BuiltAt;
            state.Wear = {};
            state.NextStart = 0;
        }
        return state;
    }

    Snow SnowOn(const Scene& scene, std::span<const Step> line)
    {
        Snow out;
        out.WaterMm = 1'000;
        const auto* field = Kestrel::Snow::Find(scene);
        const auto* climate = Weather::Find(scene);
        if (!field || !climate || !climate->Microclimate || line.empty())
            return out;
        i64 friction = 0;
        i32 grip = 1'000, count = 0;
        for (sizet i = 0; i < line.size(); i += 10)
        {
            const auto uv = Weather::TerrainUV(*climate->Microclimate, Metres({ line[i].X, line[i].Z }));
            if (!uv)
                continue;
            const auto cell = [](f32 fraction)
            { return std::clamp(static_cast<i32>(fraction * Kestrel::Snow::kResolution), 0, Kestrel::Snow::kResolution - 1); };
            const i32 index = field->Grid.Index(cell(uv->x), cell(uv->y));
            const auto& column = field->Grid[index].Snow;
            const auto quality = Kestrel::Snow::Classify(column, field->Wear[index]);
            const Surface surface = SurfaceOf(quality);
            friction += surface.Friction;
            grip = std::min(grip, surface.Grip);
            out.Bed.Bare |= surface.Bare;
            out.Soft |= quality == Kestrel::Snow::Quality::Slush || quality == Kestrel::Snow::Quality::Wet;
            out.WaterMm = std::min(out.WaterMm, column.Mass() / 1'000);
            ++count;
        }
        if (count > 0)
        {
            out.Bed.Friction = static_cast<i32>(friction / count);
            out.Bed.Grip = grip;
            out.Bed.Bare |= out.WaterMm < FunRuns::Tuning::kMinSnowMm;
        }
        return out;
    }

    Course CourseOf(const Construction::RunDesign& design, const Snow& snow, const RunState* state)
    {
        const i32 most = WallFromSnow(snow.WaterMm);
        return MakeCourse(LineOf(design), { design.Pieces.GetData(), static_cast<sizet>(design.Pieces.Num()) }, [&](i32 index)
                          {
            const i32 height = std::min(BuiltHeight(design, design.Pieces[index]), most);
            const i32 left = state && index < static_cast<i32>(kMaxPieces) ? kWornOut - std::min(state->Wear[static_cast<sizet>(index)], kWornOut) : kWornOut;
            return height * left / kWornOut; });
    }

    bool IsRideable(const Construction::Record& run, const Snow& snow)
    {
        return run.Status == Construction::Lifecycle::Green && run.Closures == 0 && !snow.Bed.Bare;
    }

    Point FootOf(const Construction::Record& run)
    {
        return { run.Run.Line.Last().X, run.Run.Line.Last().Z };
    }

    Point HeadOf(const Construction::Record& run)
    {
        return { run.Run.Line[0].X, run.Run.Line[0].Z };
    }

    u32 ClimbSecondsOf(const Construction::Record& run)
    {
        const auto& line = run.Run.Line;
        return ClimbSeconds((line.Num() - 1) * FunRuns::Tuning::kStepCm, line[0].Height - line.Last().Height);
    }

    Point PlaceOn(const Construction::Record& run, u32 permille)
    {
        const auto& line = run.Run.Line;
        const auto index = static_cast<i32>(static_cast<i64>(line.Num() - 1) * std::min(permille, 1'000u) / 1'000);
        return { line[index].X, line[index].Z };
    }

    void LiftWaysOf(const Scene& scene, const Construction::Record& run, TArray<LiftWay>& out)
    {
        out.Reset();
        const auto* network = PisteNetwork::Find(scene);
        const auto* lifts = Lifts::Find(scene);
        const auto kind = KindOf(scene, run);
        if (!network || !lifts || !kind)
            return;
        const Point foot = FootOf(run), head = HeadOf(run);
        for (const auto& [id, segment] : network->GetGraph().Segments)
        {
            if (segment.Kind != PisteNetwork::SegmentKind::Lift)
                continue;
            const auto bottom = network->GetNodes().find(segment.From), top = network->GetNodes().find(segment.To);
            if (bottom == network->GetNodes().end() || top == network->GetNodes().end())
                continue;
            const f64 to = Apart(foot, bottom->second.Position), from = Apart(top->second.Position, head);
            if (to > Tuning::kLiftReachMetres || from > Tuning::kLiftReachMetres)
                continue;
            const auto* lift = Lifts::FindLift(*lifts, id);
            if (!lift || !std::ranges::any_of(kind->Lifts, [&](const FString& type)
                                              { return type.ToView() == lift->Type.ToView(); }))
                continue;
            out.Add({ id, segment.From, segment.To, std::max(WalkSeconds(to), 20u), std::max(WalkSeconds(from), 20u) });
        }
    }

    std::optional<u32> WalkFromArrival(const Scene& scene, Point foot)
    {
        if (const auto* valley = Arrival::Of(scene))
        {
            const auto walk = Arrival::WalkSeconds(*valley, Arrival::Places::kStop, foot);
            return walk && *walk <= Arrival::Tuning::kWalkLimitSeconds ? walk : std::nullopt;
        }
        const auto* network = PisteNetwork::Find(scene);
        if (!network)
            return std::nullopt;
        for (const auto& [id, node] : network->GetNodes())
        {
            if (node.Kind == PisteNetwork::NodeKind::Access && Apart(node.Position, foot) <= Tuning::kLiftReachMetres)
                return 0;
        }
        return std::nullopt;
    }

    void Wear(RunState& state, const Construction::RunDesign& design, const Snow& snow)
    {
        const u32 pieces = std::min(static_cast<u32>(design.Pieces.Num()), kMaxPieces);
        const auto worn = static_cast<u16>(snow.Soft ? Tuning::kWearSoft : Tuning::kWearHard);
        for (u32 i = 0; i < pieces; ++i)
            state.Wear[i] = static_cast<u16>(std::min<u32>(state.Wear[i] + worn, kWornOut));
    }

    u32 PiecesToMend(const RunState& state, const Construction::RunDesign& design)
    {
        const u32 pieces = std::min(static_cast<u32>(design.Pieces.Num()), kMaxPieces);
        return static_cast<u32>(std::count_if(state.Wear.begin(), state.Wear.begin() + pieces, [](u16 wear)
                                              { return wear >= kWorthMending; }));
    }

    Repair Mend(RunState& state, const Construction::RunDesign& design, u32 pieces)
    {
        Repair repair;
        repair.Pieces = PiecesToMend(state, design);
        const auto end = state.Wear.begin() + std::min(static_cast<u32>(design.Pieces.Num()), kMaxPieces);
        while (repair.Done < std::min(pieces, repair.Pieces))
        {
            // The first of the most worn: the same piece on every machine.
            *std::max_element(state.Wear.begin(), end) = 0;
            ++repair.Done;
        }
        return repair;
    }

    TArray<Offer> OffersOf(const Scene& scene, u64 at, u64 close)
    {
        TArray<Offer> offers;
        const auto* site = Construction::Find(scene);
        if (!site)
            return offers;
        const auto* guests = Guests::Find(scene);
        for (const Construction::Record& record : site->Records)
        {
            const auto* run = record.Kind == Construction::Kind::Run ? Find(scene, record.Id) : nullptr;
            if (!run)
                continue;
            const Snow snow = SnowOn(scene, LineOf(run->Run));
            const auto kind = IsRideable(*run, snow) ? KindOf(scene, *run) : std::nullopt;
            const auto walk = kind ? WalkFromArrival(scene, FootOf(*run)) : std::nullopt;
            if (!walk)
                continue;
            const Course course = CourseOf(run->Run, snow, guests ? StateOf(*guests, run->Id) : nullptr);
            const Ride ride = RideDown(course, snow.Bed, Rider{});
            // In, up once and down once, with half an hour to spare.
            const u64 needs = (Arrival::Of(scene) ? Arrival::LongestWayIn(*walk) : 0) + ClimbSecondsOf(*run) + ride.Milliseconds / 1'000 + 30 * 60;
            if (at + needs >= close)
                continue;
            offers.Add({ run->Id, ride.Fun, kind->DailyGuests, close - needs });
        }
        return offers;
    }

    // ── Save and digest ─────────────────────────────────────────────────────

    bool Serialize(FArchive& archive, TArray<RunState>& states)
    {
        constexpr u32 kMaxStates = 4'096;
        constexpr u64 kStateBytes = 5 * 8 + 2 * kMaxPieces + 8 + 5 * 4 + 8;
        u32 count = static_cast<u32>(states.Num());
        archive << count;
        if (archive.IsLoading())
        {
            if (archive.IsError() || count > kMaxStates || !CountFitsRemainingBytes(archive, count * kStateBytes))
                return false;
            states.Reset();
            states.SetNum(static_cast<i32>(count));
        }
        u64 last = 0;
        for (RunState& state : states)
        {
            archive << state.Run << state.BuiltAt << state.NextStart;
            for (u16& wear : state.Wear)
                archive << wear;
            archive << state.CandidateCredit << state.VisitCredit;
            archive << state.RidesEver << state.Rides << state.Riders << state.Again << state.Falls << state.TopSpeed << state.FunSum;
            if (!archive.IsLoading())
                continue;
            if (archive.IsError() || state.Run <= last || state.Again > state.Riders || state.Riders > state.Rides || state.Falls > state.Rides ||
                state.Rides > state.RidesEver || state.FunSum > static_cast<u64>(state.Rides) * 100 ||
                std::ranges::any_of(state.Wear, [](u16 wear)
                                    { return wear > kWornOut; }))
                return false;
            last = state.Run;
        }
        return !archive.IsError();
    }

    void Digest(const TArray<RunState>& states, CanonicalHasher& hasher)
    {
        hasher.WriteU32(static_cast<u32>(states.Num()));
        for (const RunState& state : states)
        {
            hasher.WriteU64(state.Run);
            hasher.WriteU64(state.BuiltAt);
            hasher.WriteU64(state.NextStart);
            hasher.WriteU64(state.CandidateCredit);
            hasher.WriteU64(state.VisitCredit);
            for (const u16 wear : state.Wear)
                hasher.WriteU32(wear);
            hasher.WriteU64(state.RidesEver);
            for (const u32 value : { state.Rides, state.Riders, state.Again, state.Falls, state.TopSpeed })
                hasher.WriteU32(value);
            hasher.WriteU64(state.FunSum);
        }
    }

    // ── View and script bindings ────────────────────────────────────────────

    namespace
    {
        bool LiftRuns(const Scene& scene, const Construction::Record& run, TArray<LiftWay>& ways)
        {
            LiftWaysOf(scene, run, ways);
            const auto* lifts = Lifts::Find(scene);
            return lifts && std::ranges::any_of(ways, [&](const LiftWay& way)
                                                {
                const auto* lift = Lifts::FindLift(*lifts, way.Lift);
                return lift && Lifts::ServesQueue(Lifts::StatusOf(scene, *lift).State); });
        }

        void Publish(Scene& scene, Timestep)
        {
            auto* site = const_cast<KestrelConstructionComponent*>(Construction::Find(std::as_const(scene)));
            if (!site)
                return;
            auto& views = scene.GetGameState().Views;
            const auto* guests = Guests::Find(std::as_const(scene));
            const auto* field = Kestrel::Snow::Find(std::as_const(scene));
            const auto* lifts = Lifts::Find(std::as_const(scene));
            const auto* weather = Weather::Find(std::as_const(scene));
            const auto* clock = Clock::Find(std::as_const(scene));
            const auto content = Content::ForScene(std::as_const(scene));
            const u64 simNow = Clock::Now(std::as_const(scene));
            const OperatingPhase phase = Calendar::PhaseAt(simNow, clock ? Clock::ConfigOf(*clock) : CalendarConfig{});
            CanonicalHasher key;
            key.WriteU64(site->Revision);
            key.WriteU64(guests ? guests->Revision : 0);
            key.WriteU64(field ? field->Revision : 0);
            key.WriteU64(lifts ? lifts->Revision : 0);
            key.WriteU64(PisteNetwork::RevisionOf(std::as_const(scene)));
            key.WriteU64(simNow);
            key.WriteU32(static_cast<u32>(phase));
            key.WriteU64(weather ? weather->DayStart : kNoWeatherDay);
            key.WriteU32(weather && weather->Microclimate ? 1u : 0u);
            key.WriteU64(content ? content->GetFingerprint().Value : 0);
            const u64 now = key.Finish();
            if (now == site->PublishedRuns && views.GetVersion(kView) != 0)
                return;
            TArray<const Construction::Record*> runs;
            for (const auto& record : site->Records)
            {
                if (const auto* run = record.Kind == Construction::Kind::Run ? Find(scene, record.Id) : nullptr)
                    runs.Add(run);
            }
            TArray<u32> there;
            there.SetNumZeroed(runs.Num());
            if (guests && Guests::CensusOf(*guests).AtRuns > 0)
            {
                for (const Guests::Guest& guest : guests->Present)
                {
                    if (!Guests::IsAtRun(guest.Act))
                        continue;
                    const auto run = std::ranges::find_if(runs, [&](const Construction::Record* one)
                                                          { return one->Id == guest.Trip.Run; });
                    if (run != runs.end())
                        ++there[static_cast<i32>(run - runs.begin())];
                }
            }
            auto rows = views.BeginPublish(kView, static_cast<u32>(runs.Num()));
            if (!rows.IsValid())
                return;
            const auto ids = rows.Column<u64>("Id");
            const auto riders = rows.Column<u32>("RidersToday"), rides = rows.Column<u32>("RidesToday"), again = rows.Column<u32>("AgainToday");
            const auto falls = rows.Column<u32>("FallsToday"), top = rows.Column<u32>("TopSpeed"), fun = rows.Column<u32>("Fun");
            const auto onIt = rows.Column<u32>("OnIt"), wear = rows.Column<u32>("Wear"), wall = rows.Column<u32>("WallCm");
            const auto snowy = rows.Column<u32>("Snow"), warning = rows.Column<u32>("Warning"), walk = rows.Column<u32>("WalkMinutes");
            const auto lift = rows.Column<u32>("Lift");
            const auto hire = rows.Column<i64>("HirePrice");
            TArray<LiftWay> liftWays;
            for (i32 i = site->RunRatings.Num() - 1; i >= 0; --i)
            {
                const u64 id = site->RunRatings[i].Id;
                if (std::ranges::none_of(runs, [&](const Construction::Record* one)
                                         { return one->Id == id; }))
                    site->RunRatings.RemoveAtSwap(i);
            }
            for (i32 i = 0; i < runs.Num(); ++i)
            {
                const auto& run = *runs[i];
                const RunState* state = guests ? StateOf(*guests, run.Id) : nullptr;
                const Snow snow = SnowOn(scene, LineOf(run.Run));
                const auto kind = KindOf(scene, run);
                const i32 maxSlope = kind ? kind->MaxSlopePermille : 1'000;
                CanonicalHasher ratingHash;
                ratingHash.WriteU64(run.BuiltAt);
                ratingHash.WriteI32(snow.Bed.Friction);
                ratingHash.WriteI32(snow.Bed.Grip);
                ratingHash.WriteU32(snow.Bed.Bare ? 1u : 0u);
                ratingHash.WriteI32(snow.WaterMm);
                ratingHash.WriteI32(maxSlope);
                if (state)
                {
                    const u32 pieces = std::min(static_cast<u32>(run.Run.Pieces.Num()), kMaxPieces);
                    for (u32 p = 0; p < pieces; ++p)
                        ratingHash.WriteU32(state->Wear[p]);
                }
                const u64 ratingKey = ratingHash.Finish();
                auto cached = std::ranges::find(site->RunRatings, run.Id, &Construction::RunRatingCache::Id);
                if (cached == site->RunRatings.end() || cached->Key != ratingKey)
                {
                    const Assessment ordinary = Assess(CourseOf(run.Run, snow, state), snow.Bed, maxSlope, false);
                    const Construction::RunRatingCache entry{ run.Id, ratingKey, ordinary.Worst, static_cast<u32>(ordinary.Ordinary.Fun) };
                    if (cached == site->RunRatings.end())
                    {
                        site->RunRatings.Add(entry);
                        cached = site->RunRatings.end() - 1;
                    }
                    else
                        *cached = entry;
                }
                ids[i] = run.Id;
                riders[i] = state ? state->Riders : 0;
                rides[i] = state ? state->Rides : 0;
                again[i] = state ? state->Again : 0;
                falls[i] = state ? state->Falls : 0;
                top[i] = state ? state->TopSpeed : 0;
                fun[i] = state && state->Rides > 0 ? static_cast<u32>(state->FunSum / state->Rides) : cached->Fun;
                onIt[i] = there[i];
                wear[i] = state ? *std::ranges::max_element(state->Wear) : 0;
                wall[i] = static_cast<u32>(WallFromSnow(snow.WaterMm));
                snowy[i] = snow.Bed.Bare ? 0 : 1;
                warning[i] = static_cast<u32>(cached->Worst);
                const auto way = WalkFromArrival(scene, FootOf(run));
                walk[i] = way ? *way / 60 + 1 : 0;
                lift[i] = LiftRuns(scene, run, liftWays) ? 1 : 0;
                hire[i] = kind ? kind->HirePrice : 0;
            }
            site->PublishedRuns = now;
        }

#if OLO_ENABLE_CSHARP_SCRIPTING
        // The last preview, for the tool to read its line from in one go.
        struct Preview
        {
            TArray<Step> Line;
            Assessment Rated;
        };
        Preview s_Preview;

        // `numbers` receives: cost, credit, terrain, forest, bad point, bad step, length (cm), drop (cm),
        // steepest (thousandths), curves, waves, fun, falls in ten, seconds down, top speed (cm/s), seconds
        // up on foot, the highest wall today's snow allows (cm), warning, the warning's step, 1 when families come,
        // seconds on foot from the coach stop to its finish (-1: nobody walks there), and the lift that takes sleds up (or 0).
        constexpr sizet kPreviewNumbers = 22;

        MonoString* GetPreview(MonoArray* bytes, MonoArray* numbers, MonoString** warning)
        {
            *warning = nullptr;
            s_Preview = {};
            const auto* scene = ScriptEngine::GetSceneContext();
            if (!scene || !bytes || mono_array_length(bytes) != sizeof(BuildCommand) || !numbers || mono_array_length(numbers) != kPreviewNumbers)
                return ScriptEngine::CreateString("The run preview is unavailable.");
            BuildCommand command;
            std::memcpy(&command, mono_array_addr_with_size(bytes, 1, 0), sizeof(command));
            const auto quote = Construction::GetRunPreview(*scene, command);
            std::array<i64, kPreviewNumbers> out{};
            out[0] = quote.Cost;
            out[1] = quote.Credit;
            out[2] = static_cast<i64>(quote.Required.TerrainSource);
            out[3] = static_cast<i64>(quote.Required.ForestSource);
            out[4] = quote.BadPoint;
            out[5] = quote.BadStep;
            out[18] = -1;
            out[20] = -1;
            const auto content = Content::ForScene(*scene);
            const auto* definition = content ? content->Find(command.Definition) : nullptr;
            const auto kind = definition ? KindOf(*definition) : std::nullopt;
            if (kind && quote.Laid.Line.Num() > 1)
            {
                // Rated as built on today's snow, but never on none: the player may draw in summer.
                Snow snow = SnowOn(*scene, LineOf(quote.Laid));
                out[16] = WallFromSnow(snow.WaterMm);
                if (snow.Bed.Bare)
                {
                    snow = Snow{};
                    snow.WaterMm = 1'000;
                }
                s_Preview.Rated = Assess(CourseOf(quote.Laid, snow, nullptr), snow.Bed, kind->MaxSlopePermille);
                s_Preview.Line = quote.Laid.Line;
                const Assessment& rated = s_Preview.Rated;
                out[6] = rated.LengthCm;
                out[7] = rated.DropCm;
                out[8] = rated.SteepestPermille;
                out[9] = rated.Curves;
                out[10] = rated.Waves;
                out[11] = rated.Ordinary.Fun;
                out[12] = rated.FallsInTen;
                out[13] = rated.Ordinary.Milliseconds / 1'000;
                out[14] = rated.Ordinary.TopSpeed;
                out[17] = static_cast<i64>(rated.Worst);
                out[18] = rated.WorstStep;
                out[19] = rated.ForFamilies() ? 1 : 0;
                Construction::Record drawn;
                drawn.Definition = definition->Id;
                drawn.Run = quote.Laid;
                out[15] = ClimbSecondsOf(drawn);
                if (const auto walk = WalkFromArrival(*scene, FootOf(drawn)))
                    out[20] = *walk;
                TArray<LiftWay> ways;
                LiftWaysOf(*scene, drawn, ways);
                out[21] = ways.IsEmpty() ? 0 : static_cast<i64>(ways[0].Lift);
                if (const auto text = Describe(rated.Worst); !text.empty())
                    *warning = ScriptEngine::CreateString(std::string(text).c_str());
            }
            for (sizet i = 0; i < out.size(); ++i)
                mono_array_set(numbers, i64, i, out[i]);
            return quote.Verdict.Accepted ? nullptr : ScriptEngine::CreateString(quote.Verdict.Reason.c_str());
        }

        // Every second step of the previewed line: x, y, z in absolute metres, the pace and the
        // speed in m/s, five numbers each. Returns how many steps it wrote.
        i32 ReadPreviewLine(MonoArray* values)
        {
            const auto& line = s_Preview.Line;
            const auto room = values ? static_cast<i32>(mono_array_length(values) / 5) : 0;
            i32 count = 0;
            for (i32 i = 0; i < line.Num() && count < room; i += 2, ++count)
            {
                const auto at = static_cast<uintptr_t>(count) * 5;
                mono_array_set(values, f32, at, static_cast<f32>(line[i].X / 100.0));
                mono_array_set(values, f32, at + 1, static_cast<f32>(line[i].Height / 100.0));
                mono_array_set(values, f32, at + 2, static_cast<f32>(line[i].Z / 100.0));
                mono_array_set(values, f32, at + 3, static_cast<f32>(s_Preview.Rated.Paces[i]));
                mono_array_set(values, f32, at + 4, static_cast<f32>(s_Preview.Rated.Speeds[i]) / 100.0f);
            }
            return count;
        }

        // A built run as the command that would build it again, and its points' heights.
        bool ReadSketch(u64 id, MonoArray* bytes, MonoArray* heights)
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* run = scene ? Find(*scene, id) : nullptr;
            if (!run || !bytes || mono_array_length(bytes) != sizeof(BuildCommand) || !heights ||
                mono_array_length(heights) != Construction::kMaxShapePoints)
                return false;
            BuildCommand command;
            command.Edit = id;
            command.Definition = ContentRef::FromId(run->Definition.ToView());
            command.Count = static_cast<u32>(run->Shape.Points.Num());
            const auto name = run->Run.Name.ToView();
            if (name.size() >= command.Name.size() || command.Count > command.Points.size())
                return false;
            std::ranges::copy(name, command.Name.begin());
            const auto* site = Construction::Find(*scene);
            for (u32 i = 0; i < command.Count; ++i)
            {
                const auto at = static_cast<i32>(i);
                const glm::vec2 point = run->Shape.Points[at];
                command.Points[i] = { static_cast<i32>(std::llround(static_cast<f64>(point.x) * 100.0)), static_cast<i32>(std::llround(static_cast<f64>(point.y) * 100.0)) };
                command.WallsCm[i] = run->Run.WallsCm[at];
                command.WavesCm[i] = run->Run.WavesCm[at];
                mono_array_set(heights, f32, i, Construction::ReadGroundHeight(*scene, *site, point).value_or(0.0f));
            }
            std::memcpy(mono_array_addr_with_size(bytes, 1, 0), &command, sizeof(command));
            return true;
        }

        // The run whose bed or walls the point lies on, or 0.
        u64 RunAt(const glm::vec3* hit)
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* site = scene ? Construction::Find(*scene) : nullptr;
            if (!site || !hit)
                return 0;
            f64 best = 5.0;
            u64 result = 0;
            const Point at{ static_cast<i32>(std::lround(std::clamp(hit->x, -1.0e6f, 1.0e6f) * 100.0f)), static_cast<i32>(std::lround(std::clamp(hit->z, -1.0e6f, 1.0e6f) * 100.0f)) };
            for (const auto& record : site->Records)
            {
                const auto* run = record.Kind == Construction::Kind::Run ? Find(*scene, record.Id) : nullptr;
                if (!run)
                    continue;
                for (const Step& step : run->Run.Line)
                {
                    if (const f64 distance = Apart({ step.X, step.Z }, at); distance < best)
                    {
                        best = distance;
                        result = run->Id;
                    }
                }
            }
            return result;
        }

        // One name per present construction record, null for what is no run.
        MonoArray* GetNames()
        {
            const auto* scene = ScriptEngine::GetSceneContext();
            const auto* site = scene ? Construction::Find(*scene) : nullptr;
            if (!site)
                return nullptr;
            const auto count = std::ranges::count_if(site->Records, &Construction::Record::Present);
            auto* names = ::mono_array_new(::mono_domain_get(), ::mono_get_string_class(), static_cast<uintptr_t>(count));
            uintptr_t index = 0;
            for (const auto& record : site->Records)
            {
                if (!record.Present)
                    continue;
                if (record.Kind == Construction::Kind::Run)
                    mono_array_setref(names, index, ScriptEngine::CreateString(record.Run.Name.ToStdString().c_str()));
                ++index;
            }
            return names;
        }

        MonoString* DescribeWarning(u32 warning)
        {
            return ScriptEngine::CreateString(std::string(warning <= static_cast<u32>(Warning::Curve) ? Describe(static_cast<Warning>(warning)) : "").c_str());
        }
#endif
    } // namespace

    void Register(GameModuleRegistry& registry)
    {
        using enum GameViewColumnType;
        registry.AddStateView({ std::string(kView),
                                { { "Id", U64 }, { "RidersToday", U32 }, { "RidesToday", U32 }, { "AgainToday", U32 }, { "FallsToday", U32 }, { "TopSpeed", U32 }, { "Fun", U32 }, { "OnIt", U32 }, { "Wear", U32 }, { "WallCm", U32 }, { "Snow", U32 }, { "Warning", U32 }, { "WalkMinutes", U32 }, { "Lift", U32 }, { "HirePrice", I64 } } });
        registry.AddSystem("Kestrel.FunRunsPublish", &Publish)
            .After(Guests::kPublishSystem)
            .Reads("Kestrel.ConstructionState")
            .Reads(Guests::kStateChannel)
            .Reads(Kestrel::Snow::kChannel)
            .Reads(Lifts::kStateChannel)
            .Reads(Clock::kClockChannel)
            .Reads(Weather::kChannel)
            .Writes("Kestrel.FunRunsView");
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::FunRun_GetPreview", reinterpret_cast<const void*>(&GetPreview));
        registry.AddScriptBinding("Kestrel.InternalCalls::FunRun_ReadPreviewLine", reinterpret_cast<const void*>(&ReadPreviewLine));
        registry.AddScriptBinding("Kestrel.InternalCalls::FunRun_GetSketch", reinterpret_cast<const void*>(&ReadSketch));
        registry.AddScriptBinding("Kestrel.InternalCalls::FunRun_GetAt", reinterpret_cast<const void*>(&RunAt));
        registry.AddScriptBinding("Kestrel.InternalCalls::FunRun_GetNames", reinterpret_cast<const void*>(&GetNames));
        registry.AddScriptBinding("Kestrel.InternalCalls::FunRun_DescribeWarning", reinterpret_cast<const void*>(&DescribeWarning));
#endif
    }
} // namespace Kestrel::FunRuns
