// KESTREL's state digest against its written definition (issue #1841,
// OloEditor/KestrelProject/docs/validation/deterministic-core.md): what it
// covers, in which order, how
// floats are canonicalised, and what it ignores. A digest that equals for unequal
// state, or differs for equal state, breaks every replay and save test after it.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Ledger/KestrelLedgerComponent.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <format>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        struct ProbeRow
        {
            u64 Id;
            f32 Rate;
            f32 Accumulated;
            u32 Ticks;
        };

        Entity AddProbe(Scene& scene, const ProbeRow& row)
        {
            Entity entity = scene.CreateEntityWithUUID(UUID(row.Id), "Probe");
            auto& probe = entity.AddComponent<KestrelProbeComponent>();
            probe.Rate = row.Rate;
            probe.Accumulated = row.Accumulated;
            probe.Ticks = row.Ticks;
            return entity;
        }

        // The definition, written out from the document rather than calling the
        // module: version header, then the sections in name order.
        u64 DigestByDefinition(std::vector<ProbeRow> probes, u64 worldSeed, const KestrelRngDomainSet& rng,
                               const KestrelClockComponent& clock = {}, const KestrelLedgerComponent& ledger = {},
                               const KestrelWeatherComponent* weather = nullptr)
        {
            std::ranges::sort(probes, {}, &ProbeRow::Id);
            CanonicalHasher hasher(0);
            hasher.WriteString("kestrel-state");
            static_assert(StateDigest::kVersion == 37, "a new digest version: bring this definition up to it, then this line");
            hasher.WriteU32(37); // 16, 17: snowpack (#1737); 18: guest experience (#1746); 19: a lift's supports (#1741); 20: trail authoring (#1742); 21: economy (#1751); 22: operator contracts (#1750); 23: snow operations (#1738); 24: market size and business days (#1866); 25: boarding by the second (#2191); 26: patrol (#1857), reputation (#1860) and ski school (#1859); 27: level pads (#2157); 28: each run's snow (#2169); 29: the guests' coaches (#2209); 31: guests' breaks and word of mouth (#2293); 32: seats in restaurants and huts (#2318); 33: a lift's speed in wind and when its riders got on (#1864); 34: a guest's strength (#2358); 35: a hut's extension, each kitchen's meals and the stops guests came to (#2318); 37: the pistes' opening hours (#2294)
            hasher.BeginSection("Kestrel.Clock");
            hasher.WriteI32(clock.StartYear);
            for (const u32 field : { clock.StartMonth, clock.StartDay, clock.TickSeconds, clock.SkiSeasonOpenMonth, clock.SkiSeasonOpenDay,
                                     clock.SkiSeasonCloseMonth, clock.SkiSeasonCloseDay, clock.LiftsOpenMinute, clock.LiftsCloseMinute })
                hasher.WriteU32(field);
            hasher.WriteU64(clock.State.Now);
            hasher.WriteU64(clock.State.CalendarCursor);
            hasher.WriteU8(clock.State.StartDelivered ? 1 : 0);
            hasher.WriteU64(clock.State.DeliveredAtNow);
            for (const u64 field : { clock.State.NextSequence, clock.State.Accrued.LiftsOpen, clock.State.Accrued.Night, clock.State.Accrued.OffSeason })
                hasher.WriteU64(field);
            hasher.WriteU32(static_cast<u32>(kClockEventClassCount));
            for (const u64 delivered : clock.State.Delivered)
                hasher.WriteU64(delivered);
            std::vector<ClockEvent> events = clock.State.Queue.Events();
            std::ranges::sort(events, [](const ClockEvent& a, const ClockEvent& b)
                              { return a.Due != b.Due ? a.Due < b.Due : a.Sequence < b.Sequence; });
            hasher.WriteU64(events.size());
            for (const ClockEvent& event : events)
            {
                hasher.WriteU64(event.Due);
                hasher.WriteU64(event.Sequence);
                hasher.WriteU64(event.Payload);
                hasher.WriteU32(event.Kind);
                hasher.WriteU8(static_cast<u8>(event.Class));
            }
            hasher.BeginSection("Kestrel.Construction");
            hasher.WriteBool(false); // The reference scenes have no construction site.
            hasher.BeginSection("Kestrel.Economy");
            hasher.WriteU8(0); // The reference scenes have no economy component.
            // Version 15: the guests (#1745), the default record in these scenes:
            // the placeholder day-pass price, the first serial, nothing today, no
            // arrival source, no coach run (version 29), no full place (version 32), no stop they came to (version 34) and no guest.
            hasher.BeginSection("Kestrel.Guests");
            hasher.WriteI64(500);
            hasher.WriteU64(1);
            hasher.WriteI64(0);
            for (int count = 0; count < 2 + 9 + 6; ++count) // version 31: one more way to leave, and the breaks because of a queue (#2293); 37: another way to leave (#2294)
                hasher.WriteU64(0);
            hasher.WriteI64(0);
            hasher.WriteU32(0);
            hasher.WriteU64(0); // recovered overnight
            hasher.WriteI64(0); // unposted food
            hasher.WriteU64(0); // departed mood
            hasher.WriteU64(0); // crashes
            hasher.WriteU64(0); // meals
            hasher.WriteI64(0); // food revenue
            for (int reason = 0; reason < 9; ++reason)
                hasher.WriteU64(0);
            for (int list = 0; list < 5; ++list)
                hasher.WriteU64(0);
            hasher.BeginSection("Kestrel.Ledger");
            hasher.WriteU32(static_cast<u32>(Ledger::kAccountCount));
            hasher.WriteU32(ledger.FinancialYearStartMonth);
            hasher.WriteU64(ledger.NextAssetId); // version 14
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
            // Version 13: the operated lifts (#1743), the default record in these
            // scenes: staffing required, the skill disruption on, the first test
            // rider ID, nothing unposted and no lift.
            hasher.BeginSection("Kestrel.Lifts");
            hasher.WriteU8(0);
            hasher.WriteBool(true);
            hasher.WriteU64(1);
            hasher.WriteI64(0);
            hasher.WriteI64(0);
            hasher.WriteU32(4'096);
            hasher.WriteU64(0);
            hasher.WriteI64(0);
            hasher.WriteU64(0);
            // Version 26: the ski patrol (#1857), absent in these scenes.
            hasher.BeginSection("Kestrel.Patrol");
            hasher.WriteU8(0);
            hasher.BeginSection("Kestrel.PisteNetwork");
            for (int emptyRecordSet = 0; emptyRecordSet < 6; ++emptyRecordSet)
                hasher.WriteU64(0);
            hasher.BeginSection("Kestrel.Probe");
            hasher.WriteU64(probes.size());
            for (const ProbeRow& row : probes)
            {
                hasher.WriteU64(row.Id);
                hasher.WriteF32(row.Rate);
                hasher.WriteF32(row.Accumulated);
                hasher.WriteU32(row.Ticks);
                // Where the rate took effect (version 11): RateSince,
                // AccumulatedAtRateSince, TicksAtRateSince. The rows are never
                // stepped, so they are unanchored (~0).
                hasher.WriteU64(~0ull);
                hasher.WriteF32(0.0f);
                hasher.WriteU32(0);
            }
            // Version 26: the reputation (#1860), absent in these scenes.
            hasher.BeginSection("Kestrel.Reputation");
            hasher.WriteU8(0);
            // Version 12: the researched list (#1752), empty in these scenes.
            hasher.BeginSection("Kestrel.Research");
            hasher.WriteU64(0);
            hasher.BeginSection("Kestrel.Simulation");
            hasher.WriteU64(worldSeed);
            hasher.WriteU32(static_cast<u32>(kRngDomainCount));
            for (sizet i = 0; i < kRngDomainCount; ++i)
            {
                hasher.WriteString(kRngDomainNames[i]);
                hasher.WriteU64(rng.Domains[i].State);
                hasher.WriteU64(rng.Domains[i].Increment);
            }
            // Version 26: the ski school (#1859), the empty record in these scenes: no price
            // set, nothing unposted, no staffing and no pupil.
            hasher.BeginSection("Kestrel.SkiSchool");
            hasher.WriteU8(0);
            hasher.WriteI64(0);
            hasher.WriteI64(0);
            hasher.WriteI64(0);
            hasher.WriteU64(0);
            hasher.WriteI64(0);
            hasher.WriteU64(0);
            hasher.WriteU64(0);
            hasher.BeginSection("Kestrel.Snowpack");
            hasher.WriteU8(0); // No terrain in these fixtures.
            hasher.BeginSection("Kestrel.Weather");
            hasher.WriteU8(0); // the independently constructed fixtures have no geo-reference
            hasher.WriteU8(weather ? 1 : 0);
            if (weather)
            {
                hasher.WriteU64(weather->DayStart);
                hasher.WriteU8(weather->TriedClimateLoad ? 1 : 0);
                hasher.WriteU8(0); // no height field in these fixtures
                hasher.WriteU8(weather->Normals.has_value() ? 1 : 0);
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
                            for (const f32 field : { month.MeanTemperatureC, month.MeanMinimumC, month.MeanMaximumC, month.PrecipitationMm,
                                                     month.WetDays, month.WindMetresPerSecond, month.RelativeHumidity, month.DailyTemperatureAmplitudeC,
                                                     month.SeasonalTemperatureAmplitudeC, month.SharedTemperatureWeight, month.WetTemperatureContrastC,
                                                     month.AmountTemperatureContrastC, month.ColdPrecipitationScale, month.WarmPrecipitationScale })
                                hasher.WriteF32(field);
                        }
                    }
                }
                if (weather->DayStart != kNoWeatherDay)
                {
                    const auto& day = weather->Today;
                    for (const f32 field : { day.TemperatureAnomaly, day.SummitTemperatureAnomaly, day.SeasonalTemperatureAnomaly, day.SeasonalPrecipitationAnomaly })
                        hasher.WriteF32(field);
                    hasher.WriteU8(day.PrecipitationStartHour);
                    hasher.WriteU8(day.PrecipitationHours);
                    for (const auto* station : { &day.Station, &day.Summit })
                    {
                        for (const f32 field : { station->TemperatureC, station->PrecipitationMm, station->WindMetresPerSecond,
                                                 station->RelativeHumidity, station->CloudFraction })
                            hasher.WriteF32(field);
                        hasher.WriteU8(station->WindDirection);
                        hasher.WriteF32(station->GustMetresPerSecond);
                    }
                }
            }
            return hasher.Finish();
        }

        KestrelRngDomainSet SeededDomains(u64 seed)
        {
            KestrelRngDomainSet set;
            for (sizet i = 0; i < kRngDomainCount; ++i)
                set.Domains[i] = Simulation::SeedDomain(seed, static_cast<RngDomain>(i));
            return set;
        }

        const std::vector<ProbeRow> kProbes = {
            { 30, 1.5f, 10.25f, 7 },
            { 10, 0.0f, 0.0f, 0 },
            { 20, 999.0f, -3.0f, 4'000'000'000u },
        };
    } // namespace

    using KestrelStateDigest = KestrelSceneTest;

    TEST_F(KestrelStateDigest, TheDigestIsTheWrittenDefinitionOfTheState)
    {
        for (const ProbeRow& row : kProbes)
            AddProbe(*m_Scene, row);
        constexpr u64 kSeed = 0x5EEDull;
        Entity world = m_Scene->CreateEntityWithUUID(UUID(5), "World");
        world.AddComponent<KestrelSimulationComponent>().WorldSeed = kSeed;
        // Draw a little, so the digest covers moved generators, not just seeds.
        (void)Simulation::Rng(*m_Scene, RngDomain::Guests).NextU32();
        (void)Simulation::Rng(*m_Scene, RngDomain::Snow).UniformU32(10);

        const GameStateDigest digest = StateDigest::Compute(*m_Scene);
        EXPECT_EQ(digest.Scheme, "kestrel-state");
        EXPECT_EQ(digest.Version, StateDigest::kVersion);
        EXPECT_EQ(digest.NaNCount, 0u);
        EXPECT_EQ(digest.Value, DigestByDefinition(kProbes, kSeed, Simulation::Find(*m_Scene)->Rng));

        // With a clock that has run, and has events queued out of order.
        KestrelClockComponent& clock = Clock::Ensure(*m_Scene);
        clock.TickSeconds = 300;
        clock.State.Now = 86'400 * 40;
        clock.State.CalendarCursor = 86'400 * 40;
        clock.State.StartDelivered = true;
        clock.State.DeliveredAtNow = 2;
        clock.State.Accrued = { 1, 2, 3 };
        clock.State.Delivered[static_cast<sizet>(ClockEventClass::Day)] = 40;
        (void)Clock::Schedule(clock.State, 90'000'000, ClockEventClass::Scheduled, 7, 99);
        (void)Clock::Schedule(clock.State, 4'000'000, ClockEventClass::Alert, 3);
        (void)Clock::Schedule(clock.State, 4'000'000, ClockEventClass::Scheduled, 1);
        const GameStateDigest golden = StateDigest::Compute(*m_Scene);
        EXPECT_EQ(golden.Value, DigestByDefinition(kProbes, kSeed, Simulation::Find(*m_Scene)->Rng, clock));
        // The same version, schema and digest must pass in the Windows and Linux test jobs.
        EXPECT_EQ(golden.ToString(), "kestrel-state-v37@0bfbe4c7559b4ee9:052399b6948cac13");
        RecordProperty("canonical_digest", golden.ToString());
    }

    // The same digest through the engine's seam the editor (MCP
    // olo_game_state_digest) and OloServer (`digest`) call.
    TEST_F(KestrelStateDigest, TheEngineSeamComputesTheModulesDigest)
    {
        AddProbe(*m_Scene, kProbes[0]);
        std::string reason;
        const auto viaHost = GameModuleHost::ComputeActiveStateDigest(*m_Scene, &reason);
        ASSERT_TRUE(viaHost.has_value()) << reason;
        EXPECT_EQ(*viaHost, StateDigest::Compute(*m_Scene));
        EXPECT_EQ(viaHost->ToString().rfind(std::format("kestrel-state-v{}@", StateDigest::kVersion), 0), 0u) << viaHost->ToString();
    }

    TEST_F(KestrelStateDigest, EveryWeatherFieldChangesTheDigestWithoutChangingRng)
    {
        Entity entity = m_Scene->CreateEntityWithUUID(OloEngine::UUID(1735), "Weather");
        auto& weather = entity.AddComponent<KestrelWeatherComponent>();
        weather.TriedClimateLoad = true;
        auto& region = weather.Normals.emplace();
        auto& normals = region.Valley.Months;
        normals.fill({ 1.0f, -2.0f, 4.0f, 55.0f, 8.0f, 1.3f, 0.6f });
        normals.back().MeanTemperatureC = 0.0f;
        weather.DayStart = kSecondsPerDay;
        weather.Today.TemperatureAnomaly = -0.5f;
        weather.Today.SummitTemperatureAnomaly = 0.6f;
        weather.Today.Station = { 3.0f, 12.0f, 2.0f, 0.9f, 0.7f, 2 };

        const auto defaults = KestrelSimulationComponent{};
        const auto rng = SeededDomains(defaults.WorldSeed);
        const auto before = StateDigest::Compute(*m_Scene);
        EXPECT_EQ(before.Value, DigestByDefinition({}, defaults.WorldSeed, rng, {}, {}, &weather));
        const auto perturb = [&](auto& field, auto changed)
        {
            const auto prior = field;
            field = changed;
            EXPECT_NE(StateDigest::Compute(*m_Scene), before);
            field = prior;
        };
        perturb(weather.TriedClimateLoad, false);
        perturb(weather.DayStart, 2 * kSecondsPerDay);
        perturb(weather.Today.TemperatureAnomaly, 0.5f);
        perturb(weather.Today.SummitTemperatureAnomaly, 0.7f);
        perturb(weather.Today.SeasonalTemperatureAnomaly, -0.5f);
        perturb(weather.Today.SeasonalPrecipitationAnomaly, -0.5f);
        perturb(weather.Today.PrecipitationStartHour, u8{ 8 });
        perturb(weather.Today.PrecipitationHours, u8{ 8 });
        perturb(weather.Today.Station.TemperatureC, 4.0f);
        perturb(weather.Today.Station.PrecipitationMm, 13.0f);
        perturb(weather.Today.Station.WindMetresPerSecond, 3.0f);
        perturb(weather.Today.Station.RelativeHumidity, 0.8f);
        perturb(weather.Today.Station.CloudFraction, 0.9f);
        perturb(weather.Today.Station.WindDirection, u8{ 3 });
        perturb(weather.Today.Station.GustMetresPerSecond, 3.2f);
        perturb(weather.Today.Summit.TemperatureC, 4.0f);
        perturb(region.Valley.AltitudeMetres, 900.0f);
        perturb(region.Summit.GustFactor, 2.0f);
        perturb(region.Summit.WetWind.front(), u8{ 4 });
        perturb(normals.front().MeanTemperatureC, 2.0f);
        perturb(normals.front().MeanMinimumC, -3.0f);
        perturb(normals.front().MeanMaximumC, 5.0f);
        perturb(normals.front().PrecipitationMm, 56.0f);
        perturb(normals.front().WetDays, 9.0f);
        perturb(normals.front().WindMetresPerSecond, 1.4f);
        perturb(normals.front().RelativeHumidity, 0.65f);
        perturb(normals.front().DailyTemperatureAmplitudeC, 3.0f);
        perturb(normals.front().SeasonalTemperatureAmplitudeC, 3.0f);
        perturb(normals.front().SharedTemperatureWeight, 0.65f);
        perturb(normals.front().WetTemperatureContrastC, 1.2f);
        perturb(normals.front().AmountTemperatureContrastC, 1.2f);
        perturb(normals.front().ColdPrecipitationScale, 1.2f);
        perturb(normals.front().WarmPrecipitationScale, 1.2f);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
    }

    // The resort ledger (#1844) is authoritative state: its books, monthly totals
    // and fixed-asset register are in the digest, and one posting changes it.
    TEST_F(KestrelStateDigest, TheLedgerIsCoveredAndOnePostingChangesTheDigest)
    {
        constexpr Ledger::BookKey kBook{ 3, 4 };
        KestrelLedgerComponent& ledger = Ledger::Ensure(*m_Scene);
        ASSERT_EQ(Ledger::OpenBook(ledger, kBook, { 1951, 1 }, 250'000), Ledger::PostingError::None);
        ASSERT_EQ(Ledger::Capitalize(ledger, kBook, { 1951, 1 }, 9, 120'000), Ledger::PostingError::None);
        ASSERT_EQ(Ledger::DepreciateThrough(ledger, { 1951, 3 }), Ledger::PostingError::None);

        const GameStateDigest withBooks = StateDigest::Compute(*m_Scene);
        const KestrelSimulationComponent defaults;
        EXPECT_EQ(withBooks.Value, DigestByDefinition({}, defaults.WorldSeed, SeededDomains(defaults.WorldSeed), KestrelClockComponent{}, *Ledger::Find(*m_Scene)));

        ASSERT_EQ(Ledger::RecordRevenue(*Ledger::Find(*m_Scene), kBook, { 1951, 3 }, Ledger::RevenueCategory::PassSales, 1),
                  Ledger::PostingError::None);
        EXPECT_NE(StateDigest::Compute(*m_Scene).Value, withBooks.Value) << "a posting of one minor unit must change the digest";

        // #1990: the asset-id allocator is ledger state. One step of it, and
        // nothing else, changes the digest.
        const GameStateDigest posted = StateDigest::Compute(*m_Scene);
        ++Ledger::Find(*m_Scene)->NextAssetId;
        EXPECT_NE(StateDigest::Compute(*m_Scene).Value, posted.Value) << "the next fixed-asset ID must change the digest";
        --Ledger::Find(*m_Scene)->NextAssetId;
        EXPECT_EQ(StateDigest::Compute(*m_Scene).Value, posted.Value);

        // The publisher's bookkeeping is not state.
        KestrelLedgerComponent& live = *Ledger::Find(*m_Scene);
        const GameStateDigest beforeBookkeeping = StateDigest::Compute(*m_Scene);
        live.Revision += 17;
        live.PublishedRevision += 3;
        live.PublishedSerial += 5;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), beforeBookkeeping);
    }

    // A scene with no simulation component digests as the default one: its first
    // step creates exactly that, and creating it is not a change of state.
    TEST_F(KestrelStateDigest, ASceneWithoutTheSimulationDigestsAsTheDefaultOne)
    {
        const GameStateDigest before = StateDigest::Compute(*m_Scene);
        EXPECT_EQ(before.Value, DigestByDefinition({}, KestrelSimulationComponent{}.WorldSeed, SeededDomains(KestrelSimulationComponent{}.WorldSeed)));
        // What the first step creates. (The step itself then delivers the world's
        // first instant, which is a change of state.)
        (void)Simulation::Ensure(*m_Scene);
        (void)Clock::Ensure(*m_Scene);
        ASSERT_NE(Simulation::Find(*m_Scene), nullptr);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before);
    }

    TEST_F(KestrelStateDigest, EntityCreationOrderDoesNotMatterButEntityIdentityDoes)
    {
        for (const ProbeRow& row : kProbes)
            AddProbe(*m_Scene, row);
        Ref<Scene> reversed = Scene::Create();
        for (auto it = kProbes.rbegin(); it != kProbes.rend(); ++it)
            AddProbe(*reversed, *it);
        EXPECT_EQ(StateDigest::Compute(*m_Scene), StateDigest::Compute(*reversed));

        // The same values on swapped entities are another world.
        std::vector<ProbeRow> swapped = kProbes;
        std::swap(swapped[0].Id, swapped[1].Id);
        Ref<Scene> other = Scene::Create();
        for (const ProbeRow& row : swapped)
            AddProbe(*other, row);
        EXPECT_NE(StateDigest::Compute(*m_Scene), StateDigest::Compute(*other));
    }

    // The smallest change to any covered value changes the digest.
    TEST_F(KestrelStateDigest, EveryCoveredValueChangesTheDigest)
    {
        Entity probe = AddProbe(*m_Scene, kProbes[0]);
        (void)Simulation::Ensure(*m_Scene);
        const GameStateDigest base = StateDigest::Compute(*m_Scene);
        auto& component = probe.GetComponent<KestrelProbeComponent>();
        const KestrelProbeComponent saved = component;

        component.Rate = std::bit_cast<f32>(std::bit_cast<u32>(saved.Rate) + 1u);
        EXPECT_NE(StateDigest::Compute(*m_Scene), base) << "one ulp of Rate";
        component = saved;
        component.Accumulated = std::bit_cast<f32>(std::bit_cast<u32>(saved.Accumulated) + 1u);
        EXPECT_NE(StateDigest::Compute(*m_Scene), base) << "one ulp of Accumulated";
        component = saved;
        ++component.Ticks;
        EXPECT_NE(StateDigest::Compute(*m_Scene), base) << "Ticks";
        component = saved;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), base) << "restoring the values restores the digest";

        for (sizet i = 0; i < kRngDomainCount; ++i)
        {
            KestrelRng& rng = Simulation::Rng(*m_Scene, static_cast<RngDomain>(i));
            const KestrelRng before = rng;
            (void)rng.NextU32();
            EXPECT_NE(StateDigest::Compute(*m_Scene), base) << "one draw from " << kRngDomainNames[i];
            rng = before;
        }
        EXPECT_EQ(StateDigest::Compute(*m_Scene), base);

        Simulation::Find(*m_Scene)->WorldSeed ^= 1u;
        EXPECT_NE(StateDigest::Compute(*m_Scene), base) << "the world seed";
        Simulation::Find(*m_Scene)->WorldSeed ^= 1u;

        KestrelClockComponent& clock = Clock::Ensure(*m_Scene);
        const GameStateDigest withClock = StateDigest::Compute(*m_Scene);
        EXPECT_EQ(withClock, base) << "creating the default clock changes no state";
        const auto changes = [&](const char* what, auto&& change)
        {
            const KestrelClockComponent saved = clock;
            change(clock);
            EXPECT_NE(StateDigest::Compute(*m_Scene), withClock) << what;
            clock = saved;
            EXPECT_EQ(StateDigest::Compute(*m_Scene), withClock) << what << ", restored";
        };
        changes("StartYear", [](KestrelClockComponent& c)
                { ++c.StartYear; });
        changes("StartDay", [](KestrelClockComponent& c)
                { ++c.StartDay; });
        changes("TickSeconds", [](KestrelClockComponent& c)
                { c.TickSeconds = 30; });
        changes("ski season opening", [](KestrelClockComponent& c)
                { ++c.SkiSeasonOpenDay; });
        changes("ski season closing", [](KestrelClockComponent& c)
                { ++c.SkiSeasonCloseMonth; });
        changes("lifts open", [](KestrelClockComponent& c)
                { ++c.LiftsOpenMinute; });
        changes("lifts close", [](KestrelClockComponent& c)
                { ++c.LiftsCloseMinute; });
        changes("Now", [](KestrelClockComponent& c)
                { c.State.Now += 60; });
        changes("calendar cursor", [](KestrelClockComponent& c)
                { ++c.State.CalendarCursor; });
        changes("start delivered", [](KestrelClockComponent& c)
                { c.State.StartDelivered = !c.State.StartDelivered; });
        changes("deliveries at now", [](KestrelClockComponent& c)
                { ++c.State.DeliveredAtNow; });
        changes("next sequence", [](KestrelClockComponent& c)
                { ++c.State.NextSequence; });
        changes("accrued lifts-open seconds", [](KestrelClockComponent& c)
                { ++c.State.Accrued.LiftsOpen; });
        changes("accrued night seconds", [](KestrelClockComponent& c)
                { ++c.State.Accrued.Night; });
        changes("accrued off-season seconds", [](KestrelClockComponent& c)
                { ++c.State.Accrued.OffSeason; });
        changes("a delivered count", [](KestrelClockComponent& c)
                { ++c.State.Delivered[static_cast<sizet>(ClockEventClass::Alert)]; });
        changes("a queued event", [](KestrelClockComponent& c)
                { (void)Clock::Schedule(c.State, 1'000, ClockEventClass::Scheduled, 0); });
    }

    // Pacing is not state: the speed, the real time owed, an advance in progress,
    // the last stop and the rate report decide how fast simulated time passes,
    // never what happens in it (T-04, G-17).
    TEST_F(KestrelStateDigest, TheClocksPacingIsNotCovered)
    {
        KestrelClockComponent& clock = Clock::Ensure(*m_Scene);
        const GameStateDigest base = StateDigest::Compute(*m_Scene);
        clock.Pacing.Speed = 5;
        clock.Pacing.OwedMicroseconds = 12'345;
        clock.Pacing.Advancing = true;
        clock.Pacing.AdvanceSpeed = 3;
        clock.Pacing.AdvanceTarget = 999'960;
        clock.Pacing.AdvanceStopMask = kDefaultStopMask;
        clock.Pacing.LastStop.Reason = ClockStopReason::Event;
        clock.Pacing.LastStop.At = 600;
        clock.Rate.LastSimulatedSeconds = 21'600;
        clock.Rate.LastRealMicroseconds = 1'000'000;
        clock.Rate.Saturated = true;
        clock.Speed5Rate = 1;
        clock.MaxInstantsPerStep = 3;
        clock.StepBudgetMicroseconds = 0;
        clock.ElementaryTicks = true;
        clock.DriveTimeOfDay = false;
        clock.DefaultStopMask = 0;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), base);
    }

    // The lineage is diagnostic: a record alone, with the generators unchanged,
    // is the same simulation state.
    TEST_F(KestrelStateDigest, TheReseedLineageIsNotCovered)
    {
        KestrelSimulationComponent& simulation = Simulation::Ensure(*m_Scene);
        const GameStateDigest base = StateDigest::Compute(*m_Scene);
        simulation.Lineage.Reseeds.push_back({ 12, 34, 1, 0 });
        EXPECT_EQ(StateDigest::Compute(*m_Scene), base);
    }

    TEST_F(KestrelStateDigest, NegativeZeroAndNaNPayloadsAreCanonicalisedAndNaNsCounted)
    {
        Entity probe = AddProbe(*m_Scene, { 1, 1.0f, 0.0f, 0 });
        const GameStateDigest positiveZero = StateDigest::Compute(*m_Scene);
        probe.GetComponent<KestrelProbeComponent>().Accumulated = -0.0f;
        EXPECT_EQ(StateDigest::Compute(*m_Scene), positiveZero);

        probe.GetComponent<KestrelProbeComponent>().Accumulated = std::numeric_limits<f32>::quiet_NaN();
        const GameStateDigest quietNaN = StateDigest::Compute(*m_Scene);
        probe.GetComponent<KestrelProbeComponent>().Accumulated = std::bit_cast<f32>(0xFFC0BEEFu);
        const GameStateDigest payloadNaN = StateDigest::Compute(*m_Scene);
        EXPECT_EQ(quietNaN, payloadNaN);
        EXPECT_EQ(payloadNaN.NaNCount, 1u);
        EXPECT_NE(quietNaN, positiveZero);
    }

    // Every component the module registers is either covered by a section or
    // excluded with a reason, and every section is digested in name order. A new
    // component that is neither fails here instead of silently staying out.
    TEST_F(KestrelStateDigest, EveryModuleComponentIsCoveredOrExcludedWithAReason)
    {
        const auto coverage = StateDigest::GetComponentCoverage();
        const auto sections = StateDigest::GetSectionOrder();
        EXPECT_TRUE(std::ranges::is_sorted(sections));

        for (const GameComponentInfo& info : GameModuleHost::GetActiveComponents())
        {
            const auto entry = std::ranges::find(coverage, std::string_view(info.Name), &StateDigest::ComponentCoverage::Component);
            ASSERT_NE(entry, coverage.end()) << info.Name << " is neither covered by the state digest nor excluded from it";
            EXPECT_NE(entry->Section.empty(), entry->ExclusionReason.empty()) << info.Name << ": exactly one of a section or a reason";
            if (!entry->Section.empty())
                EXPECT_NE(std::ranges::find(sections, entry->Section), sections.end()) << entry->Section;
        }
        for (const StateDigest::ComponentCoverage& entry : coverage)
            EXPECT_NE(GameModuleHost::FindActiveComponent(entry.Component), nullptr) << entry.Component << " is not a registered component";
    }
} // namespace Kestrel::Tests
