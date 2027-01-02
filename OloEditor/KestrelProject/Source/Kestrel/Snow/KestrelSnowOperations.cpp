#include "OloEnginePCH.h"

#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Snow
{
    using namespace OloEngine;

    namespace
    {
        using Construction::Record;
        using Weather::MicroclimateGrid;

        // CP4 proposals (EXP-06, EXP-14). One automatic crew plus one per
        // working depot. Equipment changes output, safe grade and running cost.
        struct Equipment
        {
            i32 CellsPerHour;
            f32 MaxGrade;
            i64 CostPerCell;
            f32 MetresPerSecond; // down a piste, at work
        };
        constexpr Equipment kBoots{ 2, 0.25f, 90, 0.5f };
        constexpr Equipment kRoller{ 8, 0.40f, 45, 1.5f };
        constexpr Equipment kMachine{ 20, 0.60f, 35, 2.8f };
        // The work of a whole night, which the crews' hour stands for: how many cells they can pack.
        constexpr i64 kNightHours = 8;
        // New snow that hides a trodden track, g/m²: 3 cm of powder.
        constexpr i32 kTrackBuried = 3'000;
        constexpr f32 kWaterReach = 500.0f;
        constexpr f32 kGunReach = 45.0f;
        constexpr u64 kMgPerLitre = 1'000'000;
        constexpr u64 kHourlyLitres = 20'000;

        Service KindOf(const Record& record)
        {
            if (!record.Present)
                return Service::None;
            if (record.Kind == Construction::Kind::Trail)
                return Service::Piste;
            const auto id = record.Definition.ToView();
            if (record.Kind == Construction::Kind::Lift)
                return id == "kestrel.lift.rope_tow" || id == "kestrel.lift.t_bar" ? Service::Track : Service::None;
            if (record.Kind != Construction::Kind::Building)
                return Service::None;
            if (id == "kestrel.building.groomer_depot")
                return Service::Depot;
            if (id == "kestrel.building.reservoir")
                return Service::Reservoir;
            if (id == "kestrel.building.snow_gun")
                return Service::Gun;
            return Service::None;
        }

        bool Open(const Record& record)
        {
            return record.Status == Construction::Lifecycle::Green && record.Closures == 0;
        }

        glm::vec2 Anchor(const Record& record)
        {
            return { record.Center.x, record.Center.z };
        }

        bool Known(const Scene& scene, std::string_view node)
        {
            const auto content = Content::ForScene(scene);
            return content && Research::StatusOf(*content, Research::Find(scene), node, Research::TechYear(scene)) == Research::NodeStatus::Unlocked;
        }

        bool Pay(Scene& scene, const CalendarDate& date, Ledger::ExpenseCategory category, i64 amount)
        {
            auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, Construction::kBook) : nullptr;
            return book && Ledger::Balance(*book, Ledger::Account::Cash) >= amount &&
                   Ledger::RecordExpense(*ledger, Construction::kBook, { date.Year, date.Month }, category, amount) == Ledger::PostingError::None;
        }

        Operation Read(const Field& field, const Record& record, Service kind)
        {
            const auto& orders = field.Operations;
            const auto it = std::lower_bound(orders.begin(), orders.end(), record.Id, [](const Operation& op, u64 id)
                                             { return op.Id < id; });
            Operation current{ .Id = record.Id, .Asset = record.Asset, .Kind = kind };
            if (it == orders.end() || it->Id != record.Id || it->Kind != kind)
                return current;
            if (it->Asset == record.Asset)
                return *it;

            // Editing a piste replaces its paid asset. Only the player's order follows the piste.
            if (kind == Service::Piste)
                current.Order = it->Order;
            return current;
        }

        // Join by stable construction identity. Never transfer water to a
        // replacement, count a demolished depot or let a view mutate the save.
        TArray<const Record*> Refresh(Field& field, const KestrelConstructionComponent& site)
        {
            TArray<const Record*> records;
            TArray<Operation> orders;
            for (const auto& record : site.Records)
            {
                const auto kind = KindOf(record);
                if (kind == Service::None)
                    continue;
                records.Add(&record);
                orders.Add(Read(field, record, kind));
            }
            field.Operations = std::move(orders);
            ++field.OperationsRevision;
            return records;
        }

        GameCommandVerdict Validate(const Scene& scene, const GroomingCommand& command)
        {
            if (command.Reserved != 0 || command.Order > Priority::First)
                return GameCommandVerdict::Refuse("Choose natural snow, normal service or first priority.");
            if (!Find(scene))
                return GameCommandVerdict::Refuse("This mountain has no snow field.");
            if (const auto* site = Construction::Find(scene))
                for (const auto& record : site->Records)
                    if (record.Id == command.Id && KindOf(record) == Service::Piste)
                        return GameCommandVerdict::Accept();
            return GameCommandVerdict::Refuse("Select a built piste to change its grooming.");
        }

        GameCommandVerdict Apply(Scene& scene, const GroomingCommand& command)
        {
            if (const auto verdict = Validate(scene, command); !verdict.Accepted)
                return verdict;
            auto& field = *Find(scene);
            Refresh(field, *Construction::Find(scene));
            for (auto& op : field.Operations)
                if (op.Id == command.Id)
                    op.Order = command.Order;
            return GameCommandVerdict::Accept();
        }

        i32 Address(glm::vec2 uv)
        {
            const auto cell = [](f32 fraction)
            { return std::clamp(static_cast<i32>(fraction * kResolution), 0, kResolution - 1); };
            return cell(uv.y) * kResolution + cell(uv.x);
        }

        i32 Tile(i32 address)
        {
            return address / kResolution / Snowpack::Grid::kSide * kTiles + address % kResolution / Snowpack::Grid::kSide;
        }

        i32 Index(const Field& field, i32 address)
        {
            return field.Grid.Index(address % kResolution, address / kResolution);
        }

        // Area of a fine address in m² times 1000, i.e. mg per g/m².
        // The determinant also works on rotated, mirrored and non-square maps.
        u64 MassUnit(const MicroclimateGrid& terrain)
        {
            const glm::dvec2 x = Weather::DirectionToUV(terrain, { 1, 0 });
            const glm::dvec2 z = Weather::DirectionToUV(terrain, { 0, 1 });
            const f64 scale = std::abs(x.x * z.y - x.y * z.x) * kResolution * kResolution;
            if (!(scale > 0.0))
                return 0;
            return static_cast<u64>(std::clamp(std::round(1000.0 / scale), 1.0, static_cast<f64>(kTankMg)));
        }

        // Visit the centre line even on a mountain where a piste is narrower
        // than a cell. On finer maps sweep across the travelled width too.
        template<typename Visit>
        void Sweep(const Record& run, const MicroclimateGrid& terrain, Visit visit)
        {
            TArray<glm::vec2> points = run.Shape.Points;
            TArray<f32> halfWidths;
            // Named pistes reserve the widest envelope for construction only.
            if (run.Trail.WidthsCm.Num() == points.Num())
            {
                points.Reset();
                for (const auto& knot : Construction::TraceTrail(run).Knots)
                {
                    points.Add(knot.Position);
                    halfWidths.Add(knot.HalfWidth);
                }
            }
            const auto halfWidth = [&](i32 index)
            { return halfWidths.IsEmpty() ? run.Shape.HalfWidth : halfWidths[index]; };
            const auto sample = [&](glm::vec2 vertex, glm::vec2 offset)
            {
                if (const auto uv = Weather::TerrainUV(terrain, vertex, offset))
                    visit(Address(*uv), *uv);
            };
            const auto steps = [&](glm::vec2 vector)
            {
                const f32 cells = glm::length(Weather::DirectionToUV(terrain, vector)) * kResolution;
                return static_cast<i32>(std::clamp(std::ceil(2.0f * cells), 1.0f, 3.0f * kResolution));
            };
            // The end sections of two segments leave a wedge open on the outside
            // of their bend. Its sector stays inside the width authored at the
            // vertex. A full disk would spill over the edge of a taper.
            const auto bend = [&](glm::vec2 vertex, f32 radius, glm::vec2 in, glm::vec2 out)
            {
                const glm::vec2 left(-in.y, in.x);
                const f32 side = glm::dot(left, out) > 0.0f ? -1.0f : 1.0f;
                const auto from = left * side;
                const auto to = glm::vec2(-out.y, out.x) * side;
                // Each half turns at most 90°, so neither chord nears the vertex.
                const auto middle = glm::normalize(glm::dot(in, out) < 0.0f ? in - out : from + to);
                const f32 reach = static_cast<f32>(steps({ radius, 0.0f }) + steps({ 0.0f, radius }));
                const auto fan = [&](glm::vec2 a, glm::vec2 b)
                {
                    const auto chord = b - a;
                    const i32 spokes = std::max(1, static_cast<i32>(std::ceil(1.5f * reach * glm::length(chord))));
                    for (i32 s = 0; s <= spokes; ++s)
                    {
                        const auto spoke = glm::normalize(a + chord * (static_cast<f32>(s) / static_cast<f32>(spokes))) * radius;
                        const i32 outward = steps(spoke);
                        for (i32 w = 0; w <= outward; ++w)
                            sample(vertex, spoke * (static_cast<f32>(w) / static_cast<f32>(outward)));
                    }
                };
                fan(from, middle);
                fan(middle, to);
            };
            glm::vec2 previous(0.0f);
            bool joined = false;
            for (i32 i = 1; i < points.Num(); ++i)
            {
                const glm::vec2 delta = points[i] - points[i - 1];
                const f32 length = glm::length(delta);
                if (!(length > 0.0f))
                    continue;
                const auto direction = delta / length;
                if (joined)
                    bend(points[i - 1], halfWidth(i - 1), previous, direction);
                previous = direction;
                joined = true;
                const auto normal = glm::vec2(-delta.y, delta.x);
                const f32 start = halfWidth(i - 1);
                const f32 end = halfWidth(i);
                const i32 along = steps(delta);
                for (i32 s = 0; s <= along; ++s)
                {
                    const f32 t = static_cast<f32>(s) / static_cast<f32>(along);
                    const auto middle = delta * t;
                    const auto half = normal * (std::lerp(start, end, t) / length);
                    const i32 across = steps(half);
                    for (i32 w = -across; w <= across; ++w)
                        sample(points[i - 1], middle + half * (static_cast<f32>(w) / static_cast<f32>(across)));
                }
            }
        }

        void Pack(Field& field, i32 address)
        {
            field.Refine(Tile(address));
            const i32 index = Index(field, address);
            auto& snow = field.Grid[index].Snow;
            // Break the crust and compress the loose layer without adding
            // water or making a dense base expand.
            snow.FreshDensity = std::max(snow.FreshDensity, kPackedDensity);
            snow.OldDensity = std::max(snow.OldDensity, kPackedDensity);
            snow.Crust = 0;
            field.Wear[index] = 0;
            ++field.Revision;
        }

        bool IsPacked(const Snowpack::Column& snow, i32 wear)
        {
            return snow.FreshDensity >= kPackedDensity && snow.OldDensity >= kPackedDensity && snow.Crust == 0 && wear == 0;
        }

        // The cells of a run from its top down, swept once: the hourly measurement and the crews only read them.
        const RunCells& CellsOf(Field& field, const Record& run, const MicroclimateGrid& terrain)
        {
            for (const auto& known : field.Runs)
                if (known.Asset == run.Asset)
                    return known;
            auto& added = field.Runs.AddDefaulted_GetRef();
            added.Asset = run.Asset;
            std::vector<bool> seen(static_cast<sizet>(kResolution) * kResolution);
            Sweep(run, terrain, [&](i32 address, glm::vec2 uv)
                  {
                if (!seen[static_cast<sizet>(address)])
                {
                    seen[static_cast<sizet>(address)] = true;
                    added.Addresses.Add(address);
                    added.Grades.Add(glm::length(Weather::SampleTerrainUV(terrain, uv).Local.Downslope));
                } });
            const auto points = Construction::TracedShape(run).Points;
            for (i32 i = 1; i < points.Num(); ++i)
                added.Metres += glm::distance(points[i - 1], points[i]);
            return added;
        }

        // What keeps the crews off a cell, or nothing.
        std::optional<Outcome> Refuses(const Field& field, i32 address, f32 grade, const Equipment& gear)
        {
            const auto& snow = field.Grid[Index(field, address)].Snow;
            if (snow.DepthMm() == 0)
                return Outcome::NoSnow;
            if (Classify(snow, 0) == Quality::Slush)
                return Outcome::Soaked;
            return grade > gear.MaxGrade ? std::optional(Outcome::Steep) : std::nullopt;
        }

        // A shared physical cell belongs to the first piste that has it, even where two cross.
        using Taken = std::array<bool, kResolution * kResolution>;

        struct Shift
        {
            Equipment Gear;
            i64 Remaining;
            Taken Reserved{};
        };

        void Plan(Scene& scene, Field& field, const MicroclimateGrid& terrain, const CalendarDate& date,
                  const Record& run, Operation& op, Shift& shift)
        {
            op.Units = 0;
            op.Cost = 0;
            if (!Open(run))
            {
                op.Result = Outcome::Closed;
                return;
            }
            const auto& cells = CellsOf(field, run, terrain);
            if (op.Order == Priority::Natural)
            {
                op.Result = Outcome::Natural;
                for (const i32 address : cells.Addresses)
                    shift.Reserved[address] = true;
                return;
            }
            if (shift.Gear.CellsPerHour == 0)
            {
                op.Result = Outcome::Locked;
                return;
            }

            TArray<i32> work;
            op.Result = Outcome::NoSnow;
            for (i32 i = 0; i < cells.Addresses.Num(); ++i)
            {
                const i32 address = cells.Addresses[i];
                if (shift.Reserved[address])
                    continue;
                const auto refused = Refuses(field, address, cells.Grades[i], shift.Gear);
                if (refused == Outcome::NoSnow)
                    continue;
                if (refused == Outcome::Soaked)
                {
                    // Of several reasons the one that more crews or another machine would change is said.
                    if (op.Result == Outcome::NoSnow)
                        op.Result = Outcome::Soaked;
                    continue;
                }
                shift.Reserved[address] = true;
                if (refused)
                    op.Result = *refused;
                else if (work.Num() >= shift.Remaining)
                    op.Result = Outcome::NoShift;
                else
                    work.Add(address);
            }
            if (work.IsEmpty())
                return;
            const i64 cost = shift.Gear.CostPerCell * work.Num();
            if (!Pay(scene, date, Ledger::ExpenseCategory::Grooming, cost))
            {
                op.Result = Outcome::NoFunds;
                for (i32 address : work)
                    shift.Reserved[address] = false;
                return;
            }
            shift.Remaining -= work.Num();
            op.Units = work.Num();
            op.Cost = cost;
            if (op.Result == Outcome::NoSnow || op.Result == Outcome::Soaked)
                op.Result = Outcome::Packed;
        }

        Equipment EquipmentOf(Gear gear)
        {
            switch (gear)
            {
                case Gear::Machine:
                    return kMachine;
                case Gear::Roller:
                    return kRoller;
                case Gear::Boots:
                    return kBoots;
                case Gear::None:
                    break;
            }
            return {};
        }

        Gear GearOf(const Scene& scene)
        {
            if (Known(scene, "kestrel.tech.machine_grooming"))
                return Gear::Machine;
            if (Known(scene, "kestrel.tech.roller_packing"))
                return Gear::Roller;
            return Known(scene, "kestrel.tech.boot_packing") ? Gear::Boots : Gear::None;
        }

        // A piste the crews go down in their hour: its order, and how long it is.
        struct Stage
        {
            const Operation* Order;
            const Record* Piste;
            // As far down as their night's work reaches, and which part of the piste that is.
            f32 Metres;
            f32 Part;
        };

        // All of them, in the order the crews work.
        TArray<Stage> StagesOf(const Field& field, const KestrelConstructionComponent& site)
        {
            TArray<Stage> stages;
            for (const auto priority : { Priority::First, Priority::Normal })
            {
                for (const auto& op : field.Operations)
                {
                    if (op.Kind != Service::Piste || op.Order != priority || !WasGroomed(op))
                        continue;
                    const auto record = std::ranges::find(site.Records, op.Id, &Record::Id);
                    if (record == site.Records.end() || !Open(*record))
                        continue;
                    const auto cells = std::ranges::find(field.Runs, record->Asset, &RunCells::Asset);
                    if (cells == field.Runs.end() || !(cells->Metres > 0.0f))
                        continue;
                    const f32 part = op.Result == Outcome::NoShift ? static_cast<f32>(op.Units) / static_cast<f32>(cells->Addresses.Num()) : 1.0f;
                    stages.Add({ &op, &*record, cells->Metres * part, part });
                }
            }
            return stages;
        }

        // Metres they have gone down the pistes together at `now`. They are done as the lifts open, and hurry when
        // their hour is too short.
        f64 Gone(const TArray<Stage>& stages, const Equipment& gear, const CalendarConfig& config, f64 now)
        {
            f64 whole = 0.0;
            for (const auto& stage : stages)
                whole += stage.Metres;
            if (!(whole > 0.0) || !(gear.MetresPerSecond > 0.0f))
                return 0.0;
            const f64 hour = static_cast<f64>(std::min<u64>(kShiftSeconds, config.LiftsOpenSecond));
            const f64 takes = std::min(whole / static_cast<f64>(gear.MetresPerSecond), hour);
            const f64 left = static_cast<f64>(config.LiftsOpenSecond) - std::fmod(now, static_cast<f64>(kSecondsPerDay));
            return whole * std::clamp(1.0 - left / std::max(takes, 1.0), 0.0, 1.0);
        }

        i64 CrewsOf(const Field& field, const KestrelConstructionComponent& site, Gear gear)
        {
            i64 crews = 1;
            for (const auto& op : field.Operations)
            {
                if (op.Kind != Service::Depot || gear < Gear::Roller)
                    continue;
                const auto record = std::ranges::find(site.Records, op.Id, &Record::Id);
                crews += record != site.Records.end() && Open(*record) ? 1 : 0;
            }
            return crews;
        }

        // Guns are placed beside the trail (buildings cannot overlap a
        // corridor). Aim at the closest point of its open centre line.
        i32 Aim(const TArray<const Record*>& records, const MicroclimateGrid& terrain, glm::vec2 gun)
        {
            f32 reach = kGunReach;
            i32 target = -1;
            for (const Record* run : records)
            {
                if (run->Kind != Construction::Kind::Trail || !Open(*run))
                    continue;
                const auto points = Construction::TracedShape(*run).Points;
                for (i32 i = 1; i < points.Num(); ++i)
                {
                    const auto delta = points[i] - points[i - 1];
                    const f32 squared = glm::dot(delta, delta);
                    if (!(squared > 0.0f))
                        continue;
                    const auto closest = points[i - 1] + delta * std::clamp(glm::dot(gun - points[i - 1], delta) / squared, 0.0f, 1.0f);
                    const f32 distance = glm::distance(closest, gun);
                    if (distance > reach || (target >= 0 && distance >= reach))
                        continue;
                    if (const auto uv = Weather::TerrainUV(terrain, closest))
                    {
                        target = Address(*uv);
                        reach = distance;
                    }
                }
            }
            return target;
        }

        void Supply(Field& field, const TArray<const Record*>& records, const MicroclimateGrid& terrain,
                    const TArray<u64>& before, u64 unit)
        {
            // Reservoirs in the same sector share the catchment in stable
            // construction order. Spill from a full tank feeds the next.
            std::array<u64, kSectors> used{};
            for (i32 i = 0; i < records.Num(); ++i)
            {
                auto& op = field.Operations[i];
                if (op.Kind != Service::Reservoir)
                    continue;
                const auto uv = Weather::TerrainUV(terrain, Anchor(*records[i]));
                op.Result = Outcome::Closed;
                if (!Open(*records[i]) || !uv)
                    continue;
                const i32 sector = Tile(Address(*uv));
                const u64 runoff = field.Drained(sector) - before[sector];
                // 10% recovery. Clamp before multiplying to keep even
                // extreme precipitation on a huge map in integer range.
                const u64 gross = std::min(runoff, std::numeric_limits<u64>::max() / unit) * unit / 10;
                const u64 fill = std::min(kTankMg - op.Water, gross - used[sector]);
                used[sector] += fill;
                op.Water += fill;
                op.Result = Outcome::Stocked;
            }
        }

        Operation* SupplyFor(Field& field, const TArray<const Record*>& records, glm::vec2 gun, u64 unit)
        {
            Operation* tank = nullptr;
            for (i32 i = 0; i < records.Num(); ++i)
            {
                auto& op = field.Operations[i];
                if (op.Kind != Service::Reservoir || op.Result != Outcome::Stocked || glm::distance(gun, Anchor(*records[i])) > kWaterReach)
                    continue;
                if (op.Water >= unit)
                    return &op;
                tank = &op;
            }
            return tank;
        }

        Outcome Fire(Scene& scene, Field& field, const TArray<const Record*>& records, const Record& gun,
                     Operation& op, const KestrelWeatherComponent& weather, const GeoReference::Frame& geo,
                     const CalendarDate& date, u32 hour, u64 unit)
        {
            if (!Open(gun))
                return Outcome::Closed;
            // Sample the pinned ground in absolute coordinates. A floating
            // origin shift must not round a gun across an output threshold.
            const auto& terrain = *weather.Microclimate;
            const auto sample = Weather::SampleMicroclimate(terrain, Anchor(gun));
            if (!sample)
                return Outcome::Waiting;
            const auto wind = geo.CompassToWorld(Climate::WindDirection(weather.Today.Station.WindDirection));
            const auto site = Weather::PrepareSiteDay(weather.Today, *weather.Normals, date.Month - 1,
                                                      geo.AbsoluteYToAltitude(sample->GroundAbsoluteY), sample->Local, wind);
            const auto sky = Climate::PrepareHour(hour, { .DayOfYear = static_cast<i32>(std::min(date.DayOfYear, 365u)),
                                                          .LatitudeDegrees = geo.Reference.LatitudeDegrees,
                                                          .NorthOffsetDegrees = geo.Reference.NorthOffsetDegrees,
                                                          .MirrorAzimuth = geo.Reference.MirrorAzimuth });
            const f32 wet = Climate::WetBulbC(Climate::SampleHour(weather.Today, sky, site).Weather, 85.0f);
            op.WetTenths = static_cast<i32>(std::lround(10.0f * wet));
            const i32 output = OutputPermille(wet);
            if (!output)
                return Outcome::Warm;
            const i32 address = Aim(records, terrain, Anchor(gun));
            if (address < 0)
                return Outcome::NoRun;
            const auto& column = field.Grid[Index(field, address)].Snow;
            if (column.DepthMm() >= 500)
                return Outcome::Deep;
            auto* tank = SupplyFor(field, records, Anchor(gun), unit);
            if (!tank)
                return Outcome::NoCoverage;

            const u64 available = std::min(tank->Water, kHourlyLitres * kMgPerLitre * static_cast<u64>(output) / 1000);
            const auto mass = static_cast<i32>(std::min<u64>({ available / unit, 20'000, static_cast<u64>(Snowpack::kMaxMass - column.Mass()) }));
            if (mass == 0)
                return Outcome::Dry;
            const u64 draw = unit * mass;
            // Pump start plus metered water and power, charged together.
            const i64 cost = 25 + static_cast<i64>(draw / (100 * kMgPerLitre));
            if (!Pay(scene, date, Ledger::ExpenseCategory::Snowmaking, cost))
                return Outcome::NoFunds;

            tank->Water -= draw;
            field.Refine(Tile(address));
            const i32 index = Index(field, address);
            auto& target = field.Grid[index].Snow;
            Snowpack::Deposit(target, mass, 0, 400);
            target.DryHours = 0;
            field.Wear[index] = std::max(0, field.Wear[index] - mass / 10);
            ++field.Revision;
            op.Cost = cost;
            op.Units = static_cast<i32>(draw / kMgPerLitre);
            return Outcome::Producing;
        }

        void Publish(Scene& scene, Timestep)
        {
            auto* field = Find(scene);
            const auto* site = Construction::Find(scene);
            if (!field || !site)
                return;
            auto& views = scene.GetGameState().Views;
            if (field->PublishedOperations == field->OperationsRevision && field->PublishedSite == site->Revision &&
                views.GetVersion(kOperationsView) != 0)
                return;
            const auto content = Content::ForScene(scene);
            TArray<Operation> report;
            TArray<i32> needs;
            for (const auto& record : site->Records)
            {
                const auto op = OperationOf(*field, record);
                if (!op)
                    continue;
                report.Add(*op);
                needs.Add(op->Kind == Service::Piste ? NeedOf(content.Raw(), record.Trail.Advertised.ToView()).OpenMm : 0);
            }
            auto rows = views.BeginPublish(kOperationsView, static_cast<u32>(report.Num()));
            if (!rows.IsValid())
                return;
            const auto ids = rows.Column<u64>("Id");
            const auto kinds = rows.Column<u32>("Kind");
            const auto orders = rows.Column<u32>("Priority");
            const auto results = rows.Column<u32>("Result");
            const auto water = rows.Column<u64>("Litres");
            const auto units = rows.Column<i32>("Units");
            const auto wet = rows.Column<i32>("WetTenths");
            const auto cost = rows.Column<i64>("Cost");
            const auto cover = rows.Column<u32>("Cover");
            const auto snow = rows.Column<i32>("SnowMm");
            const auto needed = rows.Column<i32>("OpensAtMm");
            const auto days = rows.Column<i32>("OpensInDays");
            for (i32 i = 0; i < report.Num(); ++i)
            {
                const auto& op = report[i];
                ids[i] = op.Id;
                kinds[i] = static_cast<u32>(op.Kind);
                orders[i] = static_cast<u32>(op.Order);
                results[i] = static_cast<u32>(op.Result);
                water[i] = op.Water / kMgPerLitre;
                units[i] = op.Units;
                wet[i] = op.WetTenths;
                cost[i] = op.Cost;
                cover[i] = static_cast<u32>(op.Cover);
                snow[i] = op.SnowMm;
                needed[i] = needs[i];
                days[i] = op.OpensInDays;
            }
            field->PublishedOperations = field->OperationsRevision;
            field->PublishedSite = site->Revision;
        }
    } // namespace

    std::string_view Describe(Outcome outcome)
    {
        switch (outcome)
        {
            case Outcome::Waiting:
                return "It waits for its next shift.";
            case Outcome::Packed:
                return "Groomed.";
            case Outcome::Natural:
                return "Left natural, as you ordered.";
            case Outcome::Steep:
                return "Parts of it were too steep to groom.";
            case Outcome::NoShift:
                return "The night shift ended before it was done.";
            case Outcome::NoSnow:
                return "There was no snow to groom.";
            case Outcome::NoFunds:
                return "There was no money to pay for it.";
            case Outcome::Warm:
                return "It is too warm to make snow.";
            case Outcome::NoRun:
                return "No open piste is within its reach.";
            case Outcome::NoCoverage:
                return "No open reservoir is within its reach.";
            case Outcome::Dry:
                return "The reservoir is empty.";
            case Outcome::Producing:
                return "Making snow.";
            case Outcome::Stocked:
                return "Collecting rain and melt water.";
            case Outcome::Working:
                return "Its crew works at night.";
            case Outcome::Closed:
                return Construction::Describe(Construction::Lifecycle::Red);
            case Outcome::Locked:
                return "It needs research first.";
            case Outcome::Deep:
                return "The snow is deep enough here.";
            case Outcome::Soaked:
                return "The snow was too wet to groom.";
            case Outcome::Count:
                break;
        }
        return {};
    }

    std::string DescribeCover(RunCover cover, i32 snowMm, i32 openMm)
    {
        switch (cover)
        {
            case RunCover::Unmeasured:
                return "Its snow is not measured yet.";
            case RunCover::Open:
                break;
            case RunCover::Thin:
                return std::format("It has {} of {} cm of packed snow where it is thinnest.", snowMm / 10, openMm / 10);
            case RunCover::Count:
                break;
        }
        return {};
    }

    std::string DescribeOpening(i32 days, const CalendarDate& today)
    {
        if (days <= 0)
            return "It rarely opens this season.";
        if (days <= 3)
            return "It usually opens in a few days.";
        // An estimate from average weather, so no more than a third of a month is said.
        const CalendarConfig from{ .StartYear = today.Year, .StartMonth = today.Month, .StartDay = today.Day };
        const auto date = Calendar::DateOf(static_cast<u64>(days) * kSecondsPerDay, from);
        if ((date.Month == 12 && date.Day >= 28) || (date.Month == 1 && date.Day <= 4))
            return "It usually opens around New Year.";
        if (date.Month == 12 && date.Day >= 21)
            return "It usually opens around Christmas.";
        static constexpr std::array<std::string_view, 12> kMonths{ "January", "February", "March", "April", "May", "June",
                                                                   "July", "August", "September", "October", "November", "December" };
        const std::string_view third = date.Day <= 10 ? "early " : date.Day <= 20 ? "mid-"
                                                                                  : "late ";
        return std::format("It usually opens in {}{}.", third, kMonths[date.Month - 1]);
    }

    bool HasGunResearch(const Scene& scene)
    {
        return Known(scene, "kestrel.tech.snow_guns");
    }

    std::optional<Operation> OperationOf(const Field& field, const Construction::Record& record)
    {
        const auto kind = KindOf(record);
        if (kind == Service::None)
            return std::nullopt;
        auto op = Read(field, record, kind);
        // A piste reports the last shift. Construction shows its current status.
        if (kind != Service::Piste)
        {
            if (!Open(record))
                op.Result = Outcome::Closed;
            else if (op.Result == Outcome::Closed)
                op.Result = Outcome::Waiting;
        }
        return op;
    }

    i32 OutputPermille(f32 wetBulbC)
    {
        if (!std::isfinite(wetBulbC) || wetBulbC >= -2.0f)
            return 0;
        return static_cast<i32>(std::lround(1000.0f * std::min(1.0f, (-2.0f - wetBulbC) / 6.0f)));
    }

    bool WasGroomed(const Operation& operation)
    {
        return operation.Kind == Service::Piste && operation.Order != Priority::Natural && operation.Units > 0;
    }

    bool CrewsWork(u64 at, const CalendarConfig& config)
    {
        const auto date = Calendar::DateOf(at, config);
        return Calendar::IsSkiSeasonDay(date.Month, date.Day, config);
    }

    void PlanShift(Scene& scene, Field& field, const CalendarConfig& config, u64 at, bool late)
    {
        const auto* weather = Weather::Find(scene);
        const auto* site = Construction::Find(scene);
        if (!site || !weather || !weather->Microclimate || (site->Records.IsEmpty() && field.Operations.IsEmpty()))
            return;
        const auto records = Refresh(field, *site);
        const auto date = Calendar::DateOf(at, config);
        const auto gear = GearOf(scene);
        const auto hours = static_cast<i64>(std::min<u64>(kNightHours * 3600, kSecondsPerDay - config.LiftsCloseSecond + config.LiftsOpenSecond)) / 3600;
        const i64 crews = CrewsOf(field, *site, gear);
        for (i32 i = 0; i < records.Num(); ++i)
        {
            auto& op = field.Operations[i];
            if (op.Kind != Service::Depot)
                continue;
            const bool available = Open(*records[i]) && gear >= Gear::Roller;
            op.Result = available ? Outcome::Working : Outcome::Closed;
            op.Units = available ? static_cast<i32>(hours) : 0;
        }
        const auto equipment = EquipmentOf(gear);
        Shift shift{ equipment, crews * hours * equipment.CellsPerHour };
        // What the plan of this morning left alone.
        const auto isNew = [](const Operation& op)
        { return op.Result == Outcome::Waiting || op.Result == Outcome::Closed; };
        if (late)
        {
            for (i32 i = 0; i < records.Num(); ++i)
            {
                const auto& op = field.Operations[i];
                if (op.Kind != Service::Piste || isNew(op))
                    continue;
                shift.Remaining -= op.Units;
                for (const i32 address : CellsOf(field, *records[i], *weather->Microclimate).Addresses)
                    shift.Reserved[address] = true;
            }
            shift.Remaining = std::max<i64>(shift.Remaining, 0);
        }
        // Mark deliberate exclusions first. A shared physical cell is never
        // paid for twice, even where two pistes cross.
        for (const auto priority : { Priority::Natural, Priority::First, Priority::Normal })
            for (i32 i = 0; i < records.Num(); ++i)
            {
                auto& op = field.Operations[i];
                if (op.Kind == Service::Piste && op.Order == priority && (!late || isNew(op)))
                    Plan(scene, field, *weather->Microclimate, date, *records[i], op, shift);
            }
    }

    void Groom(Scene& scene, Field& field, const CalendarConfig& config, u64 at)
    {
        PlanShift(scene, field, config, at, false);
        WorkShift(scene, field, config, at - at % kSecondsPerDay + config.LiftsOpenSecond);
    }

    bool HasShift(const Field& field)
    {
        return std::ranges::any_of(field.Operations, &WasGroomed);
    }

    void WorkShift(Scene& scene, Field& field, const CalendarConfig& config, u64 until)
    {
        const auto* weather = Weather::Find(scene);
        const auto* site = Construction::Find(scene);
        if (!site || !weather || !weather->Microclimate || !HasShift(field))
            return;
        const auto& terrain = *weather->Microclimate;
        auto taken = std::make_unique<Taken>();
        taken->fill(false);
        // After loading, and for StagesOf: every run's cells are known.
        for (const auto& record : site->Records)
        {
            if (KindOf(record) != Service::Piste)
                continue;
            const auto& cells = CellsOf(field, record, terrain);
            if (Open(record) && Read(field, record, Service::Piste).Order == Priority::Natural)
                for (const i32 address : cells.Addresses)
                    (*taken)[address] = true;
        }
        const auto gear = EquipmentOf(GearOf(scene));
        const auto stages = StagesOf(field, *site);
        // The last second of their hour belongs to it: the whole plan is done by then.
        const bool done = until % kSecondsPerDay == config.LiftsOpenSecond;
        f64 gone = Gone(stages, gear, config, static_cast<f64>(until));
        for (const auto& stage : stages)
        {
            const f64 share = done ? 1.0 : std::clamp(gone / static_cast<f64>(stage.Metres), 0.0, 1.0);
            gone -= stage.Metres;
            if (!(share > 0.0))
                break;
            auto passed = static_cast<i32>(std::ceil(share * stage.Order->Units));
            const auto& cells = CellsOf(field, *stage.Piste, terrain);
            for (i32 i = 0; i < cells.Addresses.Num() && passed > 0; ++i)
            {
                const i32 address = cells.Addresses[i];
                if ((*taken)[address])
                    continue;
                const auto refused = Refuses(field, address, cells.Grades[i], gear);
                if (refused && *refused != Outcome::Steep)
                    continue;
                (*taken)[address] = true;
                if (refused)
                    continue;
                --passed;
                const i32 index = Index(field, address);
                if (!IsPacked(field.Grid[index].Snow, field.Wear[index]))
                    Pack(field, address);
            }
        }
    }

    std::optional<Crew> CrewAt(const Scene& scene, f64 now)
    {
        const auto* field = Find(scene);
        const auto* site = Construction::Find(scene);
        const auto* clock = Clock::Find(scene);
        if (!field || !site || !clock || !(now >= 0.0))
            return std::nullopt;
        const auto config = Clock::ConfigOf(*clock);
        if (!CrewsWork(static_cast<u64>(now), config))
            return std::nullopt;
        const f64 second = std::fmod(now, static_cast<f64>(kSecondsPerDay));
        if (second >= config.LiftsOpenSecond || second + static_cast<f64>(kShiftSeconds) < config.LiftsOpenSecond || !HasShift(*field))
            return std::nullopt;
        const auto gear = GearOf(scene);
        const auto stages = StagesOf(*field, *site);
        f64 gone = Gone(stages, EquipmentOf(gear), config, now);
        if (!(gone > 0.0))
            return std::nullopt;
        for (const auto& stage : stages)
        {
            if (gone < stage.Metres)
                return Crew{ stage.Order->Id, static_cast<f32>(gone / static_cast<f64>(stage.Metres)) * stage.Part, CrewsOf(*field, *site, gear), gear };
            gone -= stage.Metres;
        }
        return std::nullopt;
    }

    void OperateHour(Scene& scene, Field& field, const KestrelWeatherComponent& weather,
                     const GeoReference::Frame& geo, const CalendarDate& date, u32 hour)
    {
        const auto* site = Construction::Find(scene);
        if (!site || !std::ranges::any_of(site->Records, [](const Record& record)
                                          {
                const auto kind = KindOf(record);
                return kind == Service::Reservoir || kind == Service::Gun; }))
        {
            Step(field, weather, geo, date, hour);
            return;
        }
        // The meter and the snowpack step are indivisible. No saved cursor
        // can drift from the clock, no tank can reclaim last hour's exports.
        const auto before = field.Drainage;
        Step(field, weather, geo, date, hour);
        const auto& terrain = *weather.Microclimate;
        const auto unit = MassUnit(terrain);
        if (!unit)
            return;
        const auto records = Refresh(field, *site);
        const bool unlocked = HasGunResearch(scene);
        if (unlocked)
            Supply(field, records, terrain, before, unit);
        for (i32 i = 0; i < records.Num(); ++i)
        {
            auto& op = field.Operations[i];
            if (op.Kind != Service::Gun)
                continue;
            op.Cost = 0;
            op.Units = 0;
            op.WetTenths = 0;
            op.Result = unlocked ? Fire(scene, field, records, *records[i], op, weather, geo, date, hour, unit) : Outcome::Locked;
        }
    }

    void TreadTracks(Field& field, const KestrelConstructionComponent& site, const MicroclimateGrid& terrain, bool running)
    {
        // One that was demolished still has its operation, which Refresh drops.
        if (!std::ranges::any_of(site.Records, [](const Record& record)
                                 { return KindOf(record) == Service::Track; }) &&
            !std::ranges::any_of(field.Operations, [](const Operation& op)
                                 { return op.Kind == Service::Track; }))
            return;
        const auto records = Refresh(field, site);
        for (i32 i = 0; i < records.Num(); ++i)
        {
            auto& op = field.Operations[i];
            if (op.Kind != Service::Track)
                continue;
            const auto& points = records[i]->Shape.Points;
            if (!Open(*records[i]) || points.Num() < 2)
            {
                op.Result = Outcome::Closed;
                op.Units = 0;
                continue;
            }
            f32 metres = 0.0f;
            i32 thinnest = std::numeric_limits<i32>::max();
            i32 fallen = 0;
            for (i32 at = 1; at < points.Num(); ++at)
            {
                const auto delta = points[at] - points[at - 1];
                metres += glm::length(delta);
                const auto steps = static_cast<i32>(std::clamp(std::ceil(2.0f * kResolution * glm::length(Weather::DirectionToUV(terrain, delta))), 1.0f, 3.0f * kResolution));
                for (i32 step = 0; step <= steps; ++step)
                {
                    const auto uv = Weather::TerrainUV(terrain, points[at - 1], delta * (static_cast<f32>(step) / static_cast<f32>(steps)));
                    if (!uv)
                        continue;
                    const auto& snow = field.Grid[Index(field, Address(*uv))].Snow;
                    thinnest = std::min(thinnest, PackedMm(snow));
                    fallen = std::max(fallen, snow.DryHours == 0 ? snow.Fresh : 0);
                }
            }
            if (thinnest < kBareRunMm)
            {
                op.Result = Outcome::NoSnow;
                op.Units = 0;
            }
            else if (running)
            {
                op.Result = Outcome::Packed;
                op.Units = static_cast<i32>(std::lround(metres));
            }
            else if (fallen >= kTrackBuried)
            {
                op.Result = Outcome::Waiting;
                op.Units = 0;
            }
        }
    }

    void SurveyRuns(const Scene& scene, Field& field, const KestrelWeatherComponent& weather, const GeoReference::Frame& geo,
                    const CalendarConfig& config, const CalendarDate& date, bool beforeOpening)
    {
        const auto* site = Construction::Find(scene);
        if (!site || !std::ranges::any_of(site->Records, [](const Record& record)
                                          { return KindOf(record) == Service::Piste; }))
        {
            field.Runs.Reset();
            return;
        }
        const auto& terrain = *weather.Microclimate;
        const auto content = Content::ForScene(scene);
        const auto records = Refresh(field, *site);
        // Forget the cells of runs that were moved or removed.
        field.Runs.RemoveAll([&](const RunCells& known)
                             { return !std::ranges::any_of(records, [&](const Record* record)
                                                           { return record->Asset == known.Asset; }); });
        for (i32 i = 0; i < records.Num(); ++i)
        {
            auto& op = field.Operations[i];
            if (op.Kind != Service::Piste)
                continue;
            const auto need = NeedOf(content.Raw(), records[i]->Trail.Advertised.ToView());
            i32 thinnest = std::numeric_limits<i32>::max();
            i32 where = -1;
            for (const i32 address : CellsOf(field, *records[i], terrain).Addresses)
            {
                const i32 depth = PackedMm(field.Grid[Index(field, address)].Snow);
                if (depth < thinnest)
                {
                    thinnest = depth;
                    where = address;
                }
            }
            const auto before = op.Cover;
            if (where < 0)
            {
                // A run outside the mountain has no snow to measure.
                op.Cover = RunCover::Open;
                continue;
            }
            op.SnowMm = thinnest;
            op.Cover = Judge(before, thinnest, need, beforeOpening);
            if (op.Cover != RunCover::Thin)
            {
                op.OpensInDays = 0;
                continue;
            }
            // Once a day is enough for an estimate in weeks.
            if (before == RunCover::Thin && date.SecondOfDay / 3600 != 0)
                continue;
            const auto uv = (glm::vec2(where % kResolution, where / kResolution) + 0.5f) / static_cast<f32>(kResolution);
            const f32 altitude = geo.AbsoluteYToAltitude(Weather::SampleTerrainUV(terrain, uv).GroundAbsoluteY);
            op.OpensInDays = UsualDaysUntil(*weather.Normals, altitude, field.Grid[Index(field, where)].Snow, need, date, config).value_or(0);
        }
    }

    void SurveyNewRuns(Scene& scene)
    {
        auto* field = Find(scene);
        const auto* clock = Clock::Find(scene);
        if (!field || !clock || !NeedsSurvey(scene, *field))
            return;
        const auto config = Clock::ConfigOf(*clock);
        SurveyRuns(scene, *field, *Weather::Find(scene), *GeoReference::Find(scene), config, Calendar::DateOf(Clock::Now(scene), config), false);
        TreadTracks(*field, *Construction::Find(scene), *Weather::Find(scene)->Microclimate, Calendar::PhaseAt(Clock::Now(scene), config) == OperatingPhase::LiftsOpen);
    }

    void TellAdvanceOfFirstRun(Scene& scene)
    {
        auto* clock = Clock::Find(scene);
        if (!clock || !clock->Pacing.Advancing || Calendar::PhaseAt(Clock::Now(scene), Clock::ConfigOf(*clock)) != OperatingPhase::LiftsOpen)
            return;
        if (const u64 run = AnyOpenRun(scene))
            (void)Clock::RaiseAlert(clock->State, kFirstRunOpenAlertCode, run);
    }

    bool NeedsSurvey(const Scene& scene, const Field& field)
    {
        const auto* site = Construction::Find(scene);
        const auto* clock = Clock::Find(scene);
        const bool running = clock && Calendar::PhaseAt(Clock::Now(scene), Clock::ConfigOf(*clock)) == OperatingPhase::LiftsOpen;
        const auto waits = [&](const Record& record)
        {
            const auto kind = KindOf(record);
            if (kind == Service::Piste)
                return Read(field, record, kind).Cover == RunCover::Unmeasured;
            if (kind != Service::Track || !running || !Open(record))
                return false;
            // Just opened, or snowed in since yesterday.
            const auto result = Read(field, record, kind).Result;
            return result == Outcome::Waiting || result == Outcome::Closed;
        };
        if (!site || !std::ranges::any_of(site->Records, waits))
            return false;
        // The survey runs only with a mountain under an open day (Tick).
        const auto* weather = Weather::Find(scene);
        return weather && weather->Microclimate && weather->Normals && weather->DayStart != kNoWeatherDay && GeoReference::Find(scene);
    }

    u64 AnyOpenRun(const Scene& scene)
    {
        const auto* field = Find(scene);
        const auto* site = Construction::Find(scene);
        if (!field || !site)
            return 0;
        for (const Record& record : site->Records)
        {
            if (KindOf(record) == Service::Piste && Open(record) && Read(*field, record, Service::Piste).Cover == RunCover::Open)
                return record.Id;
        }
        return 0;
    }

    bool IsRunClosedForSnow(const Scene& scene, u64 constructionObject)
    {
        const auto* field = Find(scene);
        const auto* site = Construction::Find(scene);
        if (!field || !site)
            return false;
        const auto record = std::ranges::find(site->Records, constructionObject, &Record::Id);
        return record != site->Records.end() && KindOf(*record) == Service::Piste &&
               Read(*field, *record, Service::Piste).Cover != RunCover::Open;
    }

    u64 RunCoverKey(const Scene& scene)
    {
        const auto* field = Find(scene);
        if (!field)
            return 0;
        u64 key = 1469598103934665603ull;
        for (const auto& op : field->Operations)
        {
            if (op.Kind != Service::Piste || op.Cover != RunCover::Open)
                continue;
            key = (key ^ op.Id) * 1099511628211ull;
            key = (key ^ op.Asset) * 1099511628211ull;
        }
        return key;
    }

    void RegisterOperations(GameModuleRegistry& registry)
    {
        registry.AddCommand<GroomingCommand>(std::string(kSetGrooming), &Validate, &Apply);
        registry.AddSystem("Kestrel.PublishSnowOperations", &Publish)
            .After(Ledger::kPublishSystem)
            .Reads(kChannel)
            .Reads("Kestrel.ConstructionState")
            .Writes("Kestrel.SnowOperationsView");
        registry.AddStateView({ std::string(kOperationsView),
                                { { "Id", GameViewColumnType::U64 },
                                  { "Kind", GameViewColumnType::U32 },
                                  { "Priority", GameViewColumnType::U32 },
                                  { "Result", GameViewColumnType::U32 },
                                  { "Litres", GameViewColumnType::U64 },
                                  { "Units", GameViewColumnType::I32 },
                                  { "WetTenths", GameViewColumnType::I32 },
                                  { "Cost", GameViewColumnType::I64 },
                                  { "Cover", GameViewColumnType::U32 },
                                  { "SnowMm", GameViewColumnType::I32 },
                                  { "OpensAtMm", GameViewColumnType::I32 },
                                  { "OpensInDays", GameViewColumnType::I32 } } });
    }
} // namespace Kestrel::Snow
