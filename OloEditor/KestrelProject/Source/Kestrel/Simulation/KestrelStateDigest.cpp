#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Ledger/KestrelLedgerComponent.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <span>

namespace Kestrel::StateDigest
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::string_view kClockSection = "Kestrel.Clock";
        constexpr std::string_view kConstructionSection = "Kestrel.Construction";
        constexpr std::string_view kLedgerSection = "Kestrel.Ledger";
        constexpr std::string_view kPisteNetworkSection = "Kestrel.PisteNetwork";
        constexpr std::string_view kProbeSection = "Kestrel.Probe";
        constexpr std::string_view kSimulationSection = "Kestrel.Simulation";
        constexpr std::string_view kWeatherSection = "Kestrel.Weather";

        constexpr std::array kSectionOrder = { kClockSection, kConstructionSection, kLedgerSection, kPisteNetworkSection, kProbeSection, kSimulationSection, kWeatherSection };
        static_assert(std::ranges::is_sorted(kSectionOrder), "sections are digested in name order");

        constexpr std::array<ComponentCoverage, 8> kCoverage = { {
            { "KestrelClockComponent", kClockSection, {} },
            { "KestrelConstructionComponent", kConstructionSection, {} },
            { "KestrelGeoReferenceComponent", kWeatherSection, {} },
            { "KestrelLedgerComponent", kLedgerSection, {} },
            { "KestrelPisteNetworkComponent", kPisteNetworkSection, {} },
            { "KestrelProbeComponent", kProbeSection, {} },
            { "KestrelSimulationComponent", kSimulationSection, {} },
            { "KestrelWeatherComponent", kWeatherSection, {} },
        } };

        // Kestrel.Clock: the calendar's rules, then the clock's state. The pacing
        // (speed, simulated time owed, an advance in progress, the last stop) and the
        // rate report are left out: they decide how fast simulated time passes,
        // never what happens in it (T-04, G-17). Queued events in (Due, Sequence)
        // order, not heap order, so equal queues digest equal however they were
        // built. A scene without the clock is digested as the default clock, which
        // its first step creates (Clock::Ensure).
        void DigestClock(const Scene& scene, CanonicalHasher& hasher)
        {
            const KestrelClockComponent* found = Clock::Find(scene);
            const KestrelClockComponent defaults;
            const KestrelClockComponent& clock = found ? *found : defaults;

            hasher.WriteI32(clock.StartYear);
            hasher.WriteU32(clock.StartMonth);
            hasher.WriteU32(clock.StartDay);
            hasher.WriteU32(clock.TickSeconds);
            hasher.WriteU32(clock.SkiSeasonOpenMonth);
            hasher.WriteU32(clock.SkiSeasonOpenDay);
            hasher.WriteU32(clock.SkiSeasonCloseMonth);
            hasher.WriteU32(clock.SkiSeasonCloseDay);
            hasher.WriteU32(clock.LiftsOpenMinute);
            hasher.WriteU32(clock.LiftsCloseMinute);

            const ClockState& state = clock.State;
            hasher.WriteU64(state.Now);
            hasher.WriteU64(state.CalendarCursor);
            hasher.WriteU8(state.StartDelivered ? 1 : 0);
            hasher.WriteU64(state.DeliveredAtNow);
            hasher.WriteU64(state.NextSequence);
            hasher.WriteU64(state.Accrued.LiftsOpen);
            hasher.WriteU64(state.Accrued.Night);
            hasher.WriteU64(state.Accrued.OffSeason);
            hasher.WriteU32(static_cast<u32>(kClockEventClassCount));
            for (const u64 delivered : state.Delivered)
                hasher.WriteU64(delivered);

            thread_local TArray<ClockEvent> t_Events;
            t_Events.SetNumUninitialized(0, EAllowShrinking::No);
            for (const ClockEvent& event : state.Queue.Events())
                t_Events.Add(event);
            const std::span<ClockEvent> events(t_Events.GetData(), static_cast<sizet>(t_Events.Num()));
            std::ranges::sort(events, [](const ClockEvent& a, const ClockEvent& b)
                              { return a.Due != b.Due ? a.Due < b.Due : a.Sequence < b.Sequence; });
            hasher.WriteU64(static_cast<u64>(events.size()));
            for (const ClockEvent& event : events)
            {
                hasher.WriteU64(event.Due);
                hasher.WriteU64(event.Sequence);
                hasher.WriteU64(event.Payload);
                hasher.WriteU32(event.Kind);
                hasher.WriteU8(static_cast<u8>(event.Class));
            }
        }

        // Kestrel.Ledger: the scene's ledger (Ledger::Find), or an empty one when
        // the scene has none, because a ledger with no books is what Ensure would
        // create. Books, then month records, then fixed assets, each in the
        // ledger's own sorted order, every field at its declared width. Revision,
        // PublishedRevision and PublishedSerial are the view publisher's bookkeeping and the
        // ledger-wide posting count is the sum of the books', so none is covered.
        void DigestLedger(const Scene& scene, CanonicalHasher& hasher)
        {
            const KestrelLedgerComponent* found = Ledger::Find(scene);
            const KestrelLedgerComponent empty;
            const KestrelLedgerComponent& ledger = found ? *found : empty;

            hasher.WriteU32(static_cast<u32>(Ledger::kAccountCount));
            hasher.WriteU32(ledger.FinancialYearStartMonth);
            hasher.WriteU64(static_cast<u64>(ledger.Books.Num()));
            for (const Ledger::BookRecord& book : ledger.Books)
            {
                hasher.WriteU64(book.Key.Resort);
                hasher.WriteU64(book.Key.Owner);
                hasher.WriteU64(book.PostingCount);
                hasher.WriteI32(book.ClosedThrough);
                for (const Ledger::Money balance : book.Balances)
                    hasher.WriteI64(balance);
            }
            hasher.WriteU64(static_cast<u64>(ledger.Months.Num()));
            for (const Ledger::MonthRecord& month : ledger.Months)
            {
                hasher.WriteU64(month.Key.Resort);
                hasher.WriteU64(month.Key.Owner);
                hasher.WriteI32(month.MonthIndex);
                hasher.WriteU64(month.PostingCount);
                for (const Ledger::Money debit : month.Debits)
                    hasher.WriteI64(debit);
                for (const Ledger::Money credit : month.Credits)
                    hasher.WriteI64(credit);
            }
            hasher.WriteU64(static_cast<u64>(ledger.Assets.Num()));
            for (const Ledger::FixedAssetRecord& asset : ledger.Assets)
            {
                hasher.WriteU64(asset.Key.Resort);
                hasher.WriteU64(asset.Key.Owner);
                hasher.WriteU64(asset.AssetId);
                hasher.WriteI64(asset.Cost);
                hasher.WriteI64(asset.Accumulated);
                hasher.WriteU8(static_cast<u8>(asset.Policy.Method));
                hasher.WriteU16(asset.Policy.UsefulLifeMonths);
                hasher.WriteU16(asset.Policy.ResidualBasisPoints);
                hasher.WriteU16(asset.Policy.AnnualRateBasisPoints);
                hasher.WriteI32(asset.AcquiredMonth);
                hasher.WriteI32(asset.FirstDepreciationMonth);
                hasher.WriteI32(asset.DepreciatedThrough);
            }
        }

        // Kestrel.Probe: every probe, by entity id ascending: id, Rate, Accumulated,
        // Ticks. The id is part of the state: equal values on different entities
        // are a different world.
        void DigestProbes(const Scene& scene, CanonicalHasher& hasher)
        {
            struct Row
            {
                u64 EntityId;
                const KestrelProbeComponent* Probe;
            };
            // Kept between calls so a steady-state digest allocates nothing; one per
            // thread, because a digest may be computed off the game thread (a
            // marshaled read) while the game thread publishes.
            thread_local TArray<Row> t_Rows;
            t_Rows.SetNumUninitialized(0, EAllowShrinking::No);
            auto view = scene.GetAllEntitiesWith<IDComponent, KestrelProbeComponent>();
            for (const auto entity : view)
                t_Rows.Add({ static_cast<u64>(view.get<IDComponent>(entity).ID), &view.get<KestrelProbeComponent>(entity) });
            const std::span<Row> rows(t_Rows.GetData(), static_cast<sizet>(t_Rows.Num()));
            std::ranges::sort(rows, {}, &Row::EntityId);

            hasher.WriteU64(static_cast<u64>(rows.size()));
            for (const Row& row : rows)
            {
                hasher.WriteU64(row.EntityId);
                hasher.WriteF32(row.Probe->Rate);
                hasher.WriteF32(row.Probe->Accumulated);
                hasher.WriteU32(row.Probe->Ticks);
            }
        }

        // Kestrel.Simulation: WorldSeed, then every domain in table order as name,
        // State, Increment. A scene without the component is digested as the
        // default component, because its first simulation step gives it exactly
        // that (Simulation::Ensure). The lineage is diagnostic and not covered;
        // the generators it changed are.
        void DigestSimulation(const Scene& scene, CanonicalHasher& hasher)
        {
            const KestrelSimulationComponent* found = Simulation::Find(scene);
            const KestrelSimulationComponent defaults;
            const KestrelSimulationComponent& simulation = found ? *found : defaults;

            hasher.WriteU64(simulation.WorldSeed);
            hasher.WriteU32(static_cast<u32>(kRngDomainCount));
            for (sizet i = 0; i < kRngDomainCount; ++i)
            {
                const auto domain = static_cast<RngDomain>(i);
                const KestrelRng rng = Simulation::EffectiveRng(simulation, domain);
                hasher.WriteString(RngDomainName(domain));
                hasher.WriteU64(rng.State);
                hasher.WriteU64(rng.Increment);
            }
        }

        void DigestWeather(const Scene& scene, CanonicalHasher& hasher)
        {
            const auto geo = GeoReference::Find(scene);
            hasher.WriteU8(geo ? 1 : 0);
            if (geo)
            {
                hasher.WriteF32(geo->Reference.LatitudeDegrees);
                hasher.WriteF32(geo->Reference.LongitudeDegrees);
                hasher.WriteF32(geo->Reference.BaseElevationMetres);
                hasher.WriteF32(geo->Reference.NorthOffsetDegrees);
                hasher.WriteU8(geo->Reference.MirrorAzimuth ? 1 : 0);
                hasher.WriteF32(geo->BaseWorldY);
            }
            const KestrelWeatherComponent* weather = Weather::Find(scene);
            hasher.WriteU8(weather ? 1 : 0);
            if (!weather)
                return;
            hasher.WriteU64(weather->DayStart);
            hasher.WriteU8(weather->TriedClimateLoad ? 1 : 0);
            hasher.WriteU8(weather->Microclimate ? 1 : 0);
            if (weather->Microclimate)
                hasher.WriteU64(Weather::MicroclimateFingerprint(*weather->Microclimate));
            hasher.WriteU8(weather->Normals ? 1 : 0);
            if (weather->Normals)
            {
                for (const auto* station : { &weather->Normals->Valley, &weather->Normals->Summit })
                {
                    hasher.WriteF32(station->AltitudeMetres);
                    hasher.WriteF32(station->GustFactor);
                    for (const auto* rose : { &station->DryWind, &station->WetWind })
                    {
                        for (const u8 cutoff : *rose)
                            hasher.WriteU8(cutoff);
                    }
                    for (const auto& month : station->Months)
                    {
                        hasher.WriteF32(month.MeanTemperatureC);
                        hasher.WriteF32(month.MeanMinimumC);
                        hasher.WriteF32(month.MeanMaximumC);
                        hasher.WriteF32(month.PrecipitationMm);
                        hasher.WriteF32(month.WetDays);
                        hasher.WriteF32(month.WindMetresPerSecond);
                        hasher.WriteF32(month.RelativeHumidity);
                        hasher.WriteF32(month.DailyTemperatureAmplitudeC);
                        hasher.WriteF32(month.SeasonalTemperatureAmplitudeC);
                        hasher.WriteF32(month.SharedTemperatureWeight);
                        hasher.WriteF32(month.WetTemperatureContrastC);
                        hasher.WriteF32(month.AmountTemperatureContrastC);
                        hasher.WriteF32(month.ColdPrecipitationScale);
                        hasher.WriteF32(month.WarmPrecipitationScale);
                    }
                }
            }
            if (weather->DayStart == kNoWeatherDay)
                return;
            const auto& day = weather->Today;
            hasher.WriteF32(day.TemperatureAnomaly);
            hasher.WriteF32(day.SummitTemperatureAnomaly);
            hasher.WriteF32(day.SeasonalTemperatureAnomaly);
            hasher.WriteF32(day.SeasonalPrecipitationAnomaly);
            hasher.WriteU8(day.PrecipitationStartHour);
            hasher.WriteU8(day.PrecipitationHours);
            for (const auto* station : { &day.Station, &day.Summit })
            {
                hasher.WriteF32(station->TemperatureC);
                hasher.WriteF32(station->PrecipitationMm);
                hasher.WriteF32(station->WindMetresPerSecond);
                hasher.WriteF32(station->RelativeHumidity);
                hasher.WriteF32(station->CloudFraction);
                hasher.WriteU8(station->WindDirection);
                hasher.WriteF32(station->GustMetresPerSecond);
            }
        }
    } // namespace

    GameStateDigest Compute(const Scene& scene)
    {
        CanonicalHasher hasher(0);
        hasher.WriteString(kScheme);
        hasher.WriteU32(kVersion);

        hasher.BeginSection(kClockSection);
        DigestClock(scene, hasher);
        hasher.BeginSection(kConstructionSection);
        Construction::Digest(scene, hasher);
        hasher.BeginSection(kLedgerSection);
        DigestLedger(scene, hasher);
        hasher.BeginSection(kPisteNetworkSection);
        const PisteNetwork::Network emptyNetwork;
        const auto* network = PisteNetwork::Find(scene);
        (network ? *network : emptyNetwork).Digest(hasher);
        hasher.BeginSection(kProbeSection);
        DigestProbes(scene, hasher);
        hasher.BeginSection(kSimulationSection);
        DigestSimulation(scene, hasher);
        hasher.BeginSection(kWeatherSection);
        DigestWeather(scene, hasher);

        GameStateDigest digest;
        digest.Scheme = std::string(kScheme);
        digest.Version = kVersion;
        digest.Value = hasher.Finish();
        digest.NaNCount = hasher.GetNaNCount();
        return digest;
    }

    std::span<const ComponentCoverage> GetComponentCoverage()
    {
        return kCoverage;
    }

    std::span<const std::string_view> GetSectionOrder()
    {
        return kSectionOrder;
    }

    void RegisterStateDigest(GameModuleRegistry& registry)
    {
        registry.SetStateDigest(&Compute);
    }
} // namespace Kestrel::StateDigest
