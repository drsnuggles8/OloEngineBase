#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelWinterAudit.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Scene/Scene.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

namespace Kestrel::WinterAudit
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;

        constexpr u64 kObservedSecond = 8 * 3'600;
        // Lower edges in metres above sea level. The valley floor is near 836 m and
        // the slice's peaks reach about 2,300 m: the last band is the upper mountain.
        constexpr std::array<f32, 4> kBands{ 0.0f, 1'200.0f, 1'500.0f, 1'800.0f };
        constexpr i32 kWhiteMm = 50;

        // The First Descent run (FirstDescentLab.h) in absolute metres.
        constexpr std::array<glm::vec2, 4> kRun{ glm::vec2{ 342, -1816 }, glm::vec2{ 342, -2070 }, glm::vec2{ 381, -2070 }, glm::vec2{ 381, -1816 } };
        constexpr i32 kSamplesPerLeg = 8;

        i32 RunDepth(const Snow::Field& field, const Weather::MicroclimateGrid& terrain)
        {
            i64 sum = 0;
            i64 count = 0;
            const auto cell = [](f32 fraction)
            { return std::min(static_cast<i32>(fraction * Snow::kResolution), Snow::kResolution - 1); };
            for (sizet leg = 1; leg < kRun.size(); ++leg)
            {
                for (i32 i = 0; i < kSamplesPerLeg; ++i)
                {
                    const f32 t = static_cast<f32>(i) / static_cast<f32>(kSamplesPerLeg);
                    const auto uv = Weather::TerrainUV(terrain, glm::mix(kRun[leg - 1], kRun[leg], t));
                    if (!uv)
                        continue;
                    sum += field.Grid[field.Grid.Index(cell(uv->x), cell(uv->y))].Snow.DepthMm();
                    ++count;
                }
            }
            return count > 0 ? static_cast<i32>(sum / count) : 0;
        }
    } // namespace

    void Observe(const Scene& scene, Json& metrics)
    {
        const auto* clock = Clock::Find(scene);
        const auto* field = Snow::Find(scene);
        const auto* weather = Weather::Find(scene);
        const auto geo = GeoReference::Find(scene);
        const auto* ledger = Ledger::Find(scene);
        const auto* book = ledger ? Ledger::FindBook(*ledger, Construction::kBook) : nullptr;
        if (!clock || !field || !weather || !weather->Microclimate || !geo || !book)
            return;
        const u64 now = clock->State.Now;
        if (now % kSecondsPerDay < kObservedSecond)
            return;
        const u64 day = now / kSecondsPerDay;
        auto& winter = metrics["winter"];
        if (winter.is_null())
        {
            winter = { { "bands_from_m", kBands }, { "day", Json::array() }, { "run_mm", Json::array() }, { "bands_mm", Json::array() }, { "bands_white", Json::array() }, { "cash_minor", Json::array() }, { "runs_open", Json::array() }, { "opens_in_days", Json::array() } };
        }
        auto& days = winter.at("day");
        if (!days.empty() && days.back().get<u64>() == day)
            return;

        // Depth and area of every column, by altitude band.
        std::array<std::vector<std::pair<i32, i32>>, kBands.size()> columns;
        for (const auto& cell : field->Grid.Cells())
        {
            const glm::vec2 centre = (glm::vec2(cell.X, cell.Z) + 0.5f * static_cast<f32>(cell.Width)) / static_cast<f32>(Snow::kResolution);
            const f32 altitude = geo->AbsoluteYToAltitude(Weather::SampleTerrainUV(*weather->Microclimate, centre).GroundAbsoluteY);
            sizet band = kBands.size() - 1;
            while (band > 0 && altitude < kBands[band])
                --band;
            columns[band].emplace_back(cell.Snow.DepthMm(), cell.Width * cell.Width);
        }
        Json medians = Json::array();
        Json white = Json::array();
        for (auto& band : columns)
        {
            std::ranges::sort(band);
            i64 area = 0;
            i64 covered = 0;
            for (const auto& [depth, size] : band)
            {
                area += size;
                covered += depth >= kWhiteMm ? size : 0;
            }
            i32 median = 0;
            i64 below = 0;
            for (const auto& [depth, size] : band)
            {
                below += size;
                median = depth;
                if (below * 2 >= area)
                    break;
            }
            medians.push_back(median);
            white.push_back(area > 0 ? covered * 1'000 / area : 0);
        }

        days.push_back(day);
        winter.at("run_mm").push_back(RunDepth(*field, *weather->Microclimate));
        winter.at("bands_mm").push_back(std::move(medians));
        winter.at("bands_white").push_back(std::move(white));
        // The game's own answer: how many runs have the snow they need, and how long the
        // first closed one is told to wait.
        u32 open = 0;
        i32 wait = 0;
        for (const auto& op : field->Operations)
        {
            open += op.Cover == Snow::RunCover::Open ? 1 : 0;
            if (op.Cover == Snow::RunCover::Thin && wait == 0)
                wait = op.OpensInDays;
        }
        winter.at("runs_open").push_back(open);
        winter.at("opens_in_days").push_back(wait);
        winter.at("cash_minor").push_back(Ledger::Balance(*book, Ledger::Account::Cash));
    }

    void Inspect(const Scene& scene, Json& metrics, Json& invariants)
    {
        const auto* economy = Economy::Find(scene);
        if (!economy || !metrics.contains("winter"))
        {
            invariants["winter_observed"] = "the first winter has no economy, or no day of it was observed";
            return;
        }
        auto& winter = metrics.at("winter");
        const auto& days = winter.at("day");
        bool complete = true;
        for (sizet i = 0; i < days.size(); ++i)
            complete = complete && days[i] == i;
        invariants["winter_observed"] = complete && days.size() == static_cast<sizet>(economy->Days.Num()) ? Json(true)
                                                                                                           : Json("a day of the winter was not observed");
        Json visitors = Json::array();
        Json results = Json::array();
        for (const auto& day : economy->Days)
        {
            visitors.push_back(day.Visitors);
            results.push_back(day.Flows.Result());
        }
        winter["visitors"] = std::move(visitors);
        winter["result_minor"] = std::move(results);
    }

    bool NoRunEverOpened(const Json& metrics)
    {
        const auto winter = metrics.find("winter");
        return winter != metrics.end() && !winter->at("runs_open").empty() &&
               std::ranges::all_of(winter->at("runs_open"), [](const Json& open)
                                   { return open.get<u32>() == 0; });
    }
} // namespace Kestrel::WinterAudit
