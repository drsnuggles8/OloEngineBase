#include "OloEnginePCH.h"

#include "Kestrel/Presentation/WinterLook.h"

#include "Kestrel/Network/KestrelPisteNetwork.h"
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
            map.Ground.SetNumUninitialized(Snow::kResolution * Snow::kResolution);
            for (i32 z = 0; z < Snow::kResolution; ++z)
            {
                for (i32 x = 0; x < Snow::kResolution; ++x)
                {
                    const glm::vec2 uv = (glm::vec2(static_cast<f32>(x), static_cast<f32>(z)) + 0.5f) / static_cast<f32>(Snow::kResolution);
                    map.Ground[z * Snow::kResolution + x] = Weather::SampleTerrainUV(terrain, uv).GroundAbsoluteY;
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
            return found != field.Operations.end() && found->Kind == Snow::Service::Piste && found->Order != Snow::Priority::Natural && found->Units > 0;
        }

        void BuildRuns(Mountain& map, const Scene& scene, const Snow::Field& field)
        {
            const auto* network = PisteNetwork::Find(scene);
            CanonicalHasher hash;
            hash.WriteU64(PisteNetwork::RevisionOf(scene));
            if (network)
            {
                for (const auto& [key, corridor] : network->GetCorridors())
                    hash.WriteBool(Combed(field, corridor.Edge.ConstructionObject));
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
