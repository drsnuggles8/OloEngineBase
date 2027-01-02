#include "OloEnginePCH.h"

#include "Kestrel/Presentation/WinterLook.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <tuple>

namespace Kestrel::WinterLook
{
    using namespace OloEngine;

    namespace
    {
        constexpr f32 kRebuildSeconds = 0.25f; // skiers change the field many times a second
        constexpr u64 kJumpHours = 12;         // a longer step than this is a jump, not weather to watch

        // A tile that was never split holds one column for 250 m of mountain, and its
        // neighbour another. Painted flat they meet in a straight line (#2240), so each cell
        // takes its snow from the nine tiles around it, by the weights of a quadratic
        // spline, and more from those as high and as steep as itself.
        //
        // These channels pass over from tile to tile. Groomed and Worn do not: they
        // belong to the single cells of a run.
        constexpr std::array kSpread{ &SnowSurfaceMap::Cell::Depth, &SnowSurfaceMap::Cell::Powder, &SnowSurfaceMap::Cell::Wet,
                                      &SnowSurfaceMap::Cell::Ice, &SnowSurfaceMap::Cell::Wind, &SnowSurfaceMap::Cell::Canopy };
        using Shares = std::array<f32, kSpread.size()>;       // in steps of a Cell's 255
        using Slopes = std::array<glm::vec3, kSpread.size()>; // the change of each with a Place

        constexpr f32 kPlaceMetres = 100.0f;   // height that counts as much as
        constexpr f32 kPlaceGradient = 0.5f;   // this much more slope to one side
        constexpr f32 kPlaceNoise = 0.09f;     // smaller differences between tiles explain no snow
        constexpr f32 kRunCoverMetres = 0.15f; // hides the ground under a run
        // The share of what a tile loses to its neighbours that it gets back. With none of it a
        // lone patch of snow fades out, with all of it the steps between cells grow again.
        constexpr f32 kKept = 0.5f;

        Shares Read(const SnowSurfaceMap::Cell& cell)
        {
            Shares shares;
            for (sizet c = 0; c < shares.size(); ++c)
                shares[c] = static_cast<f32>(cell.*kSpread[c]);
            return shares;
        }

        // Calls visit(tile, weight) for the nine tiles a cell takes its snow from. The weights sum to 1.
        template<typename Visit>
        void ForTilesAround(i32 x, i32 z, const Visit& visit)
        {
            const auto weights = [](i32 cell)
            {
                const f32 t = (static_cast<f32>(cell % Snowpack::Grid::kSide) + 0.5f) / static_cast<f32>(Snowpack::Grid::kSide);
                return std::array{ 0.5f * (1.0f - t) * (1.0f - t), 0.75f - (t - 0.5f) * (t - 0.5f), 0.5f * t * t };
            };
            const auto across = weights(x);
            const auto down = weights(z);
            for (i32 dz = 0; dz < 3; ++dz)
            {
                const i32 row = std::clamp(z / Snowpack::Grid::kSide + dz - 1, 0, Snow::kTiles - 1);
                for (i32 dx = 0; dx < 3; ++dx)
                {
                    const i32 column = std::clamp(x / Snowpack::Grid::kSide + dx - 1, 0, Snow::kTiles - 1);
                    visit(row * Snow::kTiles + column, across[static_cast<sizet>(dx)] * down[static_cast<sizet>(dz)]);
                }
            }
        }

        // The nine tiles around a tile, itself in the middle. Past the edge the edge goes on.
        i32 TileAround(i32 tile, i32 neighbour)
        {
            const i32 column = std::clamp(tile % Snow::kTiles + neighbour % 3 - 1, 0, Snow::kTiles - 1);
            const i32 row = std::clamp(tile / Snow::kTiles + neighbour / 3 - 1, 0, Snow::kTiles - 1);
            return row * Snow::kTiles + column;
        }

        f32 Ramp(f32 low, f32 high, f32 value)
        {
            return glm::smoothstep(low, high, value);
        }

        // The scene's map, with what it was last built from. The scene owns it, so
        // nothing about the picture outlives or leaks out of its world.
        struct Mountain final : SnowSurfaceMap
        {
            u64 Revision = 0;
            u64 Hours = 0;
            u64 RunsKey = 0;
            u64 GroundKey = 0;
            f32 SinceBuild = kRebuildSeconds;
            bool Shown = false;
            TArray<f32> Ground; // absolute height per fine cell
            // Per fine cell, how its Place (height and slope) differs from the one its tiles average to.
            TArray<glm::vec3> Apart;
            // Per tile, what the snow of each of the nine tiles around it adds to its Slopes.
            TArray<std::array<glm::vec3, 9>> Fit;
            f32 Lowest = 0.0f;
            f32 Highest = 1.0f;
            std::array<f32, 8> OutsideDepth{};
            SnowSurfaceMap::State OutsideTypical;
            TArray<SnowSurfaceMap::Cell> Cells;
        };

        void ReadGround(Mountain& map, const Weather::MicroclimateGrid& terrain)
        {
            const u64 key = Weather::MicroclimateFingerprint(terrain);
            if (map.GroundKey == key && !map.Ground.IsEmpty())
                return;
            map.GroundKey = key;
            const auto place = [](const Weather::TerrainClimate& at)
            { return glm::vec3(at.GroundAbsoluteY / kPlaceMetres, at.Local.Downslope / kPlaceGradient); };
            // A whole tile's column is simulated for the place at its middle.
            TArray<glm::vec3> tiles;
            tiles.SetNumUninitialized(Snow::kSectors);
            for (i32 tile = 0; tile < Snow::kSectors; ++tile)
            {
                const glm::vec2 uv = (glm::vec2(static_cast<f32>(tile % Snow::kTiles), static_cast<f32>(tile / Snow::kTiles)) + 0.5f) / static_cast<f32>(Snow::kTiles);
                tiles[tile] = place(Weather::SampleTerrainUV(terrain, uv));
            }
            map.Fit.SetNumUninitialized(Snow::kSectors);
            for (i32 tile = 0; tile < Snow::kSectors; ++tile)
            {
                glm::vec3 mean(0.0f);
                for (i32 n = 0; n < 9; ++n)
                    mean += tiles[TileAround(tile, n)] / 9.0f;
                // Least squares over the nine, held near zero where they are all alike.
                glm::mat3 spread(kPlaceNoise);
                for (i32 n = 0; n < 9; ++n)
                {
                    const glm::vec3 apart = tiles[TileAround(tile, n)] - mean;
                    spread += glm::outerProduct(apart, apart) / 9.0f;
                }
                const glm::mat3 solve = glm::inverse(spread);
                for (i32 n = 0; n < 9; ++n)
                    map.Fit[tile][static_cast<sizet>(n)] = solve * (tiles[TileAround(tile, n)] - mean) / 9.0f;
            }
            map.Ground.SetNumUninitialized(Snow::kResolution * Snow::kResolution);
            map.Apart.SetNumUninitialized(Snow::kResolution * Snow::kResolution);
            for (i32 z = 0; z < Snow::kResolution; ++z)
            {
                for (i32 x = 0; x < Snow::kResolution; ++x)
                {
                    const glm::vec2 uv = (glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) + 0.5f) / static_cast<f32>(Snow::kResolution);
                    const auto at = Weather::SampleTerrainUV(terrain, uv);
                    map.Ground[z * Snow::kResolution + x] = at.GroundAbsoluteY;
                    glm::vec3 smooth(0.0f);
                    ForTilesAround(x, z, [&](i32 tile, f32 weight)
                                   { smooth += weight * tiles[tile]; });
                    map.Apart[z * Snow::kResolution + x] = place(at) - smooth;
                }
            }
            const auto [low, high] = std::minmax_element(map.Ground.begin(), map.Ground.end());
            map.Lowest = *low;
            map.Highest = std::max(*high, *low + 1.0f);
        }

        void BuildCells(Mountain& map, const Snow::Field& field)
        {
            const auto& grid = field.Grid;
            std::array<i64, Snow::kSectors> wind{};
            for (i32 sector = 0; sector < Snow::kSectors; ++sector)
                wind[static_cast<sizet>(sector)] = static_cast<i64>(field.RecentWind(sector, Snow::kHistoryHours).Outgoing) / Snowpack::Grid::kChildren;
            map.Cells.SetNumUninitialized(Snow::kResolution * Snow::kResolution);
            for (i32 i = 0; i < grid.Size(); ++i)
            {
                const auto& cell = grid[i];
                const i32 sector = (cell.Z / Snowpack::Grid::kSide) * Snow::kTiles + cell.X / Snowpack::Grid::kSide;
                const auto encoded = SnowSurfaceMap::Encode(Look(cell.Snow, field.Wear[i], wind[static_cast<sizet>(sector)]));
                for (i32 z = cell.Z; z < cell.Z + cell.Width; ++z)
                    std::fill_n(map.Cells.GetData() + z * Snow::kResolution + cell.X, cell.Width, encoded);
            }
        }

        // Lets the tiles of the cells BuildCells painted pass into each other.
        void SpreadTiles(Mountain& map, const Snow::Field& field)
        {
            constexpr i32 kSide = Snowpack::Grid::kSide;
            const auto cellOf = [&](i32 tile, i32 child) -> SnowSurfaceMap::Cell&
            {
                const i32 x = tile % Snow::kTiles * kSide + child % kSide;
                const i32 z = tile / Snow::kTiles * kSide + child / kSide;
                return map.Cells[z * Snow::kResolution + x];
            };
            // Skied or groomed since the last snow: says nothing about the snow around it.
            const auto worked = [](const SnowSurfaceMap::Cell& cell)
            { return cell.Groomed > 0 || cell.Worn > 0; };

            TArray<Shares> snow; // of each tile, runs left out
            snow.SetNumZeroed(Snow::kSectors);
            for (i32 tile = 0; tile < Snow::kSectors; ++tile)
            {
                if (!field.Grid.Refined(tile))
                {
                    snow[tile] = Read(cellOf(tile, 0));
                    continue;
                }
                i32 untouched = 0;
                for (i32 child = 0; child < Snowpack::Grid::kChildren; ++child)
                    untouched += worked(cellOf(tile, child)) ? 0 : 1;
                const f32 share = 1.0f / static_cast<f32>(untouched > 0 ? untouched : Snowpack::Grid::kChildren);
                for (i32 child = 0; child < Snowpack::Grid::kChildren; ++child)
                {
                    const auto& cell = cellOf(tile, child);
                    if (untouched > 0 && worked(cell))
                        continue;
                    const Shares own = Read(cell);
                    for (sizet c = 0; c < own.size(); ++c)
                        snow[tile][c] += share * own[c];
                }
            }

            // What the cells take from each tile, so that a tile's own cells hold about what it does.
            TArray<Shares> given;
            given.SetNumUninitialized(Snow::kSectors);
            constexpr std::array kOwnWeights{ 0.1640625f, 0.671875f, 0.1640625f }; // ForTilesAround, averaged over a tile
            for (i32 tile = 0; tile < Snow::kSectors; ++tile)
            {
                Shares held{};
                for (i32 n = 0; n < 9; ++n)
                    for (sizet c = 0; c < held.size(); ++c)
                        held[c] += kOwnWeights[static_cast<sizet>(n % 3)] * kOwnWeights[static_cast<sizet>(n / 3)] * snow[TileAround(tile, n)][c];
                for (sizet c = 0; c < held.size(); ++c)
                    given[tile][c] = snow[tile][c] + kKept * (snow[tile][c] - held[c]);
            }

            TArray<Slopes> slopes;
            slopes.SetNumZeroed(Snow::kSectors);
            for (i32 tile = 0; tile < Snow::kSectors; ++tile)
                for (i32 n = 0; n < 9; ++n)
                    for (sizet c = 0; c < kSpread.size(); ++c)
                        slopes[tile][c] += map.Fit[tile][static_cast<sizet>(n)] * given[TileAround(tile, n)][c];

            static const f32 s_RunCover = static_cast<f32>(SnowSurfaceMap::Encode({ .DepthMetres = kRunCoverMetres }).Depth);
            for (i32 tile = 0; tile < Snow::kSectors; ++tile)
            {
                // Summer, or snow alike everywhere here: nothing to pass over to.
                f32 differs = 0.0f;
                for (i32 n = 0; n < 9; ++n)
                    for (sizet c = 0; c < kSpread.size(); ++c)
                        differs = std::max(differs, std::abs(given[TileAround(tile, n)][c] - snow[tile][c]));
                if (differs < 0.5f)
                    continue;

                std::array<Shares, Snowpack::Grid::kChildren> passed;
                for (i32 child = 0; child < Snowpack::Grid::kChildren; ++child)
                {
                    const i32 x = tile % Snow::kTiles * kSide + child % kSide;
                    const i32 z = tile / Snow::kTiles * kSide + child / kSide;
                    Shares mean{};
                    Shares square{};
                    Slopes slope{};
                    ForTilesAround(x, z, [&](i32 from, f32 weight)
                                   {
                        for (sizet c = 0; c < kSpread.size(); ++c)
                        {
                            mean[c] += weight * given[from][c];
                            square[c] += weight * given[from][c] * given[from][c];
                            slope[c] += weight * slopes[from][c];
                        } });
                    const glm::vec3 apart = map.Apart[z * Snow::kResolution + x];
                    for (sizet c = 0; c < kSpread.size(); ++c)
                    {
                        // Height and slope decide between the tiles around. They never invent more than those hold.
                        const f32 reach = std::sqrt(std::max(square[c] - mean[c] * mean[c], 0.0f));
                        passed[static_cast<sizet>(child)][c] = mean[c] + std::clamp(glm::dot(slope[c], apart), -reach, reach);
                    }
                }

                // The cells of a split tile start as copies of it and then live on at their own
                // height and slope. What they grew themselves must not be added a second time.
                Shares missing;
                missing.fill(1.0f);
                const bool split = field.Grid.Refined(tile);
                if (split)
                {
                    Shares along{};
                    Shares length{};
                    for (i32 child = 0; child < Snowpack::Grid::kChildren; ++child)
                    {
                        if (worked(cellOf(tile, child)))
                            continue;
                        const Shares own = Read(cellOf(tile, child));
                        for (sizet c = 0; c < own.size(); ++c)
                        {
                            const f32 expected = passed[static_cast<sizet>(child)][c] - snow[tile][c];
                            along[c] += (own[c] - snow[tile][c]) * expected;
                            length[c] += expected * expected;
                        }
                    }
                    for (sizet c = 0; c < missing.size(); ++c)
                        missing[c] = 1.0f - std::clamp(along[c] / (length[c] + 1.0f), 0.0f, 1.0f);
                }
                for (i32 child = 0; child < Snowpack::Grid::kChildren; ++child)
                {
                    auto& cell = cellOf(tile, child);
                    const Shares own = Read(cell);
                    for (sizet c = 0; c < own.size(); ++c)
                    {
                        const f32 shown = own[c] + missing[c] * (passed[static_cast<sizet>(child)][c] - snow[tile][c]);
                        cell.*kSpread[c] = static_cast<u8>(std::lround(std::clamp(shown, 0.0f, 255.0f)));
                    }
                    // A run people ski on shows no grass that is not there.
                    if (split && worked(cell))
                        cell.Depth = std::max(cell.Depth, static_cast<u8>(std::min(own[0], s_RunCover)));
                }
            }
        }

        // The mountains around the parcel have no snowpack. They wear what ground
        // of their height wears here.
        void BuildOutside(Mountain& map)
        {
            auto& depth = map.OutsideDepth;
            constexpr i32 kBands = std::tuple_size_v<decltype(Mountain::OutsideDepth)>;
            depth = {};
            std::array<i32, kBands> count{};
            SnowSurfaceMap::State typical;
            i32 covered = 0;
            const f32 span = map.Highest - map.Lowest;
            for (i32 i = 0; i < map.Cells.Num(); ++i)
            {
                const auto state = SnowSurfaceMap::Decode(map.Cells[i]);
                const auto band = std::clamp(static_cast<i32>(std::lround((map.Ground[i] - map.Lowest) / span * static_cast<f32>(kBands - 1))), 0, kBands - 1);
                depth[static_cast<sizet>(band)] += state.DepthMetres;
                ++count[static_cast<sizet>(band)];
                if (state.DepthMetres > 0.0f)
                {
                    typical.Powder += state.Powder;
                    typical.Wet += state.Wet;
                    typical.Canopy += state.Canopy;
                    ++covered;
                }
            }
            for (sizet band = 0; band < depth.size(); ++band)
                depth[band] = count[band] > 0 ? depth[band] / static_cast<f32>(count[band]) : (band > 0 ? depth[band - 1] : 0.0f);
            const f32 share = covered > 0 ? 1.0f / static_cast<f32>(covered) : 0.0f;
            typical.Powder *= share;
            typical.Wet *= share;
            typical.Canopy *= share;
            map.OutsideTypical = typical;
        }

        // Its bands lie at absolute heights and the map wants the scene's own.
        void PlaceOutside(Mountain& map, const Scene& scene)
        {
            map.SetOutside(scene.AbsoluteToRebased({ 0.0f, map.Lowest, 0.0f }).y, scene.AbsoluteToRebased({ 0.0f, map.Highest, 0.0f }).y,
                           map.OutsideDepth, map.OutsideTypical);
        }

        // Did a machine work this run in its last shift?
        bool Combed(const Snow::Field& field, u64 constructionObject)
        {
            const auto found = std::ranges::find(field.Operations, constructionObject, &Snow::Operation::Id);
            return found != field.Operations.end() && Snow::WasGroomed(*found);
        }

        // The tracks of the surface lifts, each under the rope going up.
        void AddTracks(TArray<SnowSurfaceMap::Run>& runs, const Scene& scene, const Snow::Field& field)
        {
            const auto* site = Construction::Find(scene);
            const auto content = Content::ForScene(scene);
            if (!site || !content)
                return;
            for (const auto& op : field.Operations)
            {
                if (op.Kind != Snow::Service::Track || op.Result != Snow::Outcome::Packed)
                    continue;
                const auto record = std::ranges::find(site->Records, op.Id, &Construction::Record::Id);
                // Demolished or undone, it has its operation until the next hour.
                const auto* type = record == site->Records.end() || !record->Present ? nullptr : content->Find(record->Definition.ToView());
                const auto machine = type ? Lifts::MachineOf(*type) : std::nullopt;
                const auto width = type ? type->GetNumber("TrackWidthMetres") : std::nullopt;
                if (!machine || !width || *width <= 0.0 || record->Shape.Points.Num() < 2)
                    continue;
                const glm::vec2 bottom = record->Shape.Points[0];
                const glm::vec2 along = record->Shape.Points.Last() - bottom;
                const f32 length = glm::length(along);
                if (length < 1.0f)
                    continue;
                const glm::vec2 aside = glm::vec2(along.y, -along.x) / length * (0.5f * LiftVisuals::GaugeOf(*machine));
                auto& run = runs.Add_GetRef({});
                run.Trodden = true;
                for (const f32 end : { 0.0f, 1.0f })
                {
                    const glm::vec2 at = bottom + along * end + aside;
                    const glm::vec3 placed = scene.AbsoluteToRebased(glm::vec3(at.x, 0.0f, at.y));
                    run.Points.Add({ placed.x, placed.z });
                    run.HalfWidths.Add(static_cast<f32>(0.5 * *width));
                }
            }
        }

        void BuildRuns(Mountain& map, const Scene& scene, const Snow::Field& field)
        {
            const auto* network = PisteNetwork::Find(scene);
            const auto* site = Construction::Find(scene);
            CanonicalHasher hash;
            hash.WriteU64(PisteNetwork::RevisionOf(scene));
            if (network)
            {
                for (const auto& [key, corridor] : network->GetCorridors())
                    hash.WriteBool(Combed(field, corridor.Edge.ConstructionObject));
            }
            for (const auto& op : field.Operations)
            {
                if (op.Kind != Snow::Service::Track || op.Result != Snow::Outcome::Packed || !site)
                    continue;
                const auto record = std::ranges::find(site->Records, op.Id, &Construction::Record::Id);
                if (record != site->Records.end() && record->Present)
                    hash.WriteU64(op.Id);
            }
            const u64 key = hash.Finish();
            if (map.RunsKey == key)
                return;
            map.RunsKey = key;
            TArray<SnowSurfaceMap::Run> runs;
            if (network)
            {
                for (const auto& [id, corridor] : network->GetCorridors())
                {
                    auto& run = runs.Add_GetRef({});
                    run.Combed = Combed(field, corridor.Edge.ConstructionObject);
                    for (const auto& sample : corridor.Samples)
                    {
                        const glm::vec3 absolute(static_cast<f32>(sample.Position.X) * 0.01f, 0.0f, static_cast<f32>(sample.Position.Z) * 0.01f);
                        const glm::vec3 placed = scene.AbsoluteToRebased(absolute);
                        run.Points.Add({ placed.x, placed.z });
                        run.HalfWidths.Add(static_cast<f32>(sample.Width) * 0.005f);
                    }
                }
            }
            AddTracks(runs, scene, field);
            map.SetRuns({ runs.GetData(), static_cast<sizet>(runs.Num()) });
        }
    } // namespace

    SnowSurfaceMap::State Look(const Snowpack::Column& snow, i32 wear, i64 windLoad)
    {
        SnowSurfaceMap::State look;
        const i32 mass = snow.Mass();
        if (snow.DepthMm() <= 0 || mass <= 0)
            return look;
        look.DepthMetres = static_cast<f32>(snow.DepthMm()) * 0.001f;
        const auto fresh = static_cast<f32>(snow.Fresh); // g/m²: a hundred to a millimetre of new snow
        const auto worn = static_cast<f32>(wear);

        look.Powder = Ramp(300.0f, 3500.0f, fresh) * (1.0f - Ramp(170.0f, 300.0f, static_cast<f32>(snow.FreshDensity)));
        look.Wet = snow.Liquid > 0 ? Ramp(0.0f, 0.03f, static_cast<f32>(snow.Liquid) / static_cast<f32>(mass)) : 0.0f;
        // New snow hides a crust. A worn-out lane is scraped down to one.
        const f32 exposed = 1.0f - Ramp(1000.0f, 3500.0f, fresh);
        look.Ice = exposed * (1.0f - look.Wet) * std::max(Ramp(200.0f, 900.0f, static_cast<f32>(snow.Crust)), 0.6f * Ramp(650.0f, 950.0f, worn));
        look.Worn = Ramp(20.0f, 650.0f, worn) * (1.0f - 0.4f * look.Powder);
        // Only a machine packs the base past 320 kg/m³ and leaves no wear on it.
        look.Groomed = Ramp(295.0f, 318.0f, static_cast<f32>(snow.OldDensity)) * (1.0f - Ramp(60.0f, 420.0f, worn)) *
                       (1.0f - 0.9f * look.Powder) * (1.0f - 0.7f * look.Wet);
        look.Wind = Ramp(150.0f, 4000.0f, static_cast<f32>(windLoad)) * (1.0f - look.Wet);
        // New snow lies in the crowns while it lies loose on the ground: it settles,
        // blows out and melts away with the column's fresh layer. A thaw drops it
        // sooner. In lasting cold some stays frozen on.
        const f32 frozen = 0.16f * Ramp(0.0f, 40.0f, static_cast<f32>(-snow.Temperature)) * Ramp(0.05f, 0.3f, look.DepthMetres);
        look.Canopy = std::max((1.0f - std::exp(-fresh / 4000.0f)) * (1.0f - 0.85f * look.Wet), frozen);
        return look;
    }

    void Present(Scene& scene, f32 seconds)
    {
        const auto* field = Snow::Find(scene);
        const auto geo = GeoReference::Find(scene);
        const auto* weather = Weather::Find(scene);
        const auto terrains = scene.GetAllEntitiesWith<TerrainComponent>();
        if (!field || !geo || !weather || !weather->Microclimate || !terrains.contains(geo->Terrain))
        {
            // A new game before its first day. Never leave another world's snow up.
            if (scene.GetSnowSurface())
                scene.SetSnowSurface(nullptr);
            return;
        }
        Ref<SnowSurfaceMap> shown = scene.GetSnowSurface();
        auto* map = dynamic_cast<Mountain*>(shown.get());
        if (!map)
        {
            auto created = Ref<Mountain>::Create();
            map = created.get();
            shown = created;
            scene.SetSnowSurface(shown);
        }

        // Every frame: an origin rebase moves the ground, not the snow on it.
        const auto& surface = terrains.get<TerrainComponent>(geo->Terrain);
        const glm::mat4 frame = scene.GetWorldTransform(geo->Terrain);
        const glm::vec3 across(frame[0] * surface.m_WorldSizeX);
        const glm::vec3 down(frame[2] * surface.m_WorldSizeZ);
        if (!Math::IsFinite(frame) || !map->Configure(Snow::kResolution, Snow::kResolution, { frame[3].x, frame[3].z }, { across.x, across.z }, { down.x, down.z }))
        {
            scene.SetSnowSurface(nullptr);
            return;
        }

        seconds = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, 0.25f) : 0.0f;
        map->SinceBuild += seconds;
        const bool stepped = field->Hours != map->Hours;
        if (!map->Shown || (field->Revision != map->Revision && (stepped || map->SinceBuild >= kRebuildSeconds)))
        {
            OLO_PERF_SCOPE_AUTO("Kestrel.WinterLook");
            ReadGround(*map, *weather->Microclimate);
            BuildCells(*map, *field);
            SpreadTiles(*map, *field);
            BuildOutside(*map);
            BuildRuns(*map, scene, *field);
            const bool targeted = map->SetTarget({ map->Cells.GetData(), static_cast<sizet>(map->Cells.Num()) });
            OLO_CORE_ASSERT(targeted, "The snow map and the snowpack must share their resolution");
            const bool jumped = !map->Shown || field->Hours < map->Hours || field->Hours - map->Hours > kJumpHours;
            map->Revision = field->Revision;
            map->Hours = field->Hours;
            map->SinceBuild = 0.0f;
            map->Shown = true;
            if (jumped)
                map->Settle();
        }
        else if (map->SinceBuild >= kRebuildSeconds)
        {
            // A run can be built or removed between two snow changes.
            BuildRuns(*map, scene, *field);
            map->SinceBuild = 0.0f;
        }
        // Every frame, as the map's place above: a rebase can move the ground up or down.
        PlaceOutside(*map, scene);
        map->Advance(seconds);
    }
} // namespace Kestrel::WinterLook
