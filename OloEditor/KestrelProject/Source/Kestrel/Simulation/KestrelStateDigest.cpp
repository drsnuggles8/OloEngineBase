#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Ledger/KestrelLedgerComponent.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteHours.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelGeoReference.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Hash.h"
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
        constexpr std::string_view kEconomySection = Economy::kDigestSection;
        constexpr std::string_view kGuestsSection = "Kestrel.Guests";
        constexpr std::string_view kLedgerSection = "Kestrel.Ledger";
        constexpr std::string_view kLiftsSection = "Kestrel.Lifts";
        constexpr std::string_view kPatrolSection = Patrol::kDigestSection;
        constexpr std::string_view kPisteNetworkSection = "Kestrel.PisteNetwork";
        constexpr std::string_view kProbeSection = "Kestrel.Probe";
        constexpr std::string_view kReputationSection = Reputation::kDigestSection;
        constexpr std::string_view kResearchSection = "Kestrel.Research";
        constexpr std::string_view kSimulationSection = "Kestrel.Simulation";
        constexpr std::string_view kSkiSchoolSection = SkiSchool::kDigestSection;
        constexpr std::string_view kSnowSection = Snow::kChannel;
        constexpr std::string_view kWeatherSection = "Kestrel.Weather";

        // Field names, order and canonical widths. Arrays name their count and
        // item encoding. Change this descriptor alongside the corresponding writes.
        constexpr u64 kSchemaFingerprint = Hash::FNV1a64(
            "Scheme:string,Version:u32;"
            "Kestrel.Clock:StartYear:i32,StartMonth:u32,StartDay:u32,TickSeconds:u32,"
            "SkiSeasonOpenMonth:u32,SkiSeasonOpenDay:u32,SkiSeasonCloseMonth:u32,SkiSeasonCloseDay:u32,"
            "LiftsOpenMinute:u32,LiftsCloseMinute:u32,Now:u64,CalendarCursor:u64,StartDelivered:u8,"
            "DeliveredAtNow:u64,NextSequence:u64,LiftsOpen:u64,Night:u64,OffSeason:u64,"
            "Delivered:u32[u64],Queue:u64[Due:u64,Sequence:u64,Payload:u64,Kind:u32,Class:u8];"
            "Kestrel.Construction:Present:bool,Parcel:u64,GroundInitialized:bool,TerrainPresent:bool,TerrainFingerprint:u64,"
            "RightHolder:u64,OpeningCapital:u32,RefundBasisPoints:u32,RecoveryBasisPoints:u32,"
            "TestDurationSeconds:u32,TestCost:u32,DemolitionCost:u32,NextId:u64,"
            "Records:u32[Id:u64,Asset:u64,Kind:u8,Definition:string,Points:u32[f32[2]],HalfWidth:f32,TargetHeight:f32,"
            "Center:f32[3],Size:f32[3],Paid:i64,Parcel:u64,RightHolder:u64,Foundation:u64,Support:u64,TerrainSource:u64,ForestSource:u64,"
            "Terrain:u32[X0:u32,Z0:u32,Width:u32,Depth:u32,Offsets:u32[f32]],GroundSources:u32[u64],"
            "ForestSamples:u32[u32],ForestAreas:u32[Points:u32[f32[2]]],"
            "Piste:u64,if(Piste)[Name:string,Advertised:string,From:u64,To:u64,FromOwner:u64,ToOwner:u64,FirstNode:u64,FirstSegment:u64,WidthsCm:u32[u32]],"
            "Supports:u32[Distance:f32,Ground:f32,Height:f32],BuiltAt:u64,TestReadyAt:u64,Closures:u32,Status:u8,EverOpened:bool,Present:bool,Extended:bool,ExtensionAsset:u64,ExtensionPaid:i64,ExtendedAt:u64],Undo:u32[u64],Redo:u32[u64];"
            "Kestrel.Economy:Present:u8,DistressSetting:u32,NextLoanId:u64,ActiveSeasonPassHolders:u64,"
            "SeasonHolderParticipationCredit:u64,SeasonPassPurchaseCredit:u64,ReturningPool:u64,ReturningCandidatesToday:u64,"
            "RegionalCandidatesByTier:u64[3],ReturningCandidatesByTier:u64[3],SeasonHolderCandidatesByTier:u64[3],"
            "RegionalTierCredit:i64[3],ReturningTierCredit:i64[3],SeasonHolderTierCredit:i64[3],"
            "UnpostedSeasonRevenue:i64,UnpostedSeasonRevenueMonthIndex:i32,EvaluatedDayStart:u64,"
            "SeasonPassEvaluatedDayStart:u64,DailyNoise:i32,"
            "CandidateCredit:u64[3],VisitCredit:u64[3],ReturningCandidateCredit:u64[3],ReturningVisitCredit:u64[3],"
            "SeasonHolderCredit:u64[3],SeasonVisitCredit:u64[3],"
            "CandidatesToday:u64,VisitingToday:u64,ChoseNotToVisitToday:u64,ReturningVisitorsToday:u64,SeasonPassVisitorsToday:u64,"
            "SnowModifierPoints:i32,WeatherModifierPoints:i32,WeekdayBasisPoints:u32,SeasonBasisPoints:u32,"
            "Stage:u8,ConsecutiveDistressMonths:u32,DistressAssistanceUsed:i64,"
            "Passes:u64[ProductId:string,Price:i64,HasCustomPrice:u8,SoldToday:u64,RevenueToday:i64],"
            "Loans:u64[LoanId:u64,ProductId:string,Principal:i64,OriginalPrincipal:i64,AnnualInterestBasisPoints:u32,"
            "TermMonths:u32,MonthsElapsed:u32,OriginatedMonthIndex:i32,InterestRemainder:i64,DistressFacility:u8],"
            "MarketPercent:u32,KnownBasisPoints:u32,ToldBasisPoints:u32,KnownChange:i32,DayPassAskedToday:u64,DayPassAskedSum:i64,DayOpeningStart:u64,DayOpening:i64[7],Days:u64[DayStart:u64,Candidates:u64,Visitors:u64,SeasonPassVisitors:u64,"
            "DayPassesSold:u64,SeasonPassesSold:u64,Meals:u64,TopComplaintGuests:u64,DayPassPrice:i64,Flows:i64[7],Satisfaction:u32,TopComplaint:u32];"
            "Kestrel.Guests:DayPassPrice:i64,NextSerial:u64,UnpostedRevenue:i64,ArrivedToday:u64,DeclinedToday:u64,LeftToday:u64[8],"
            "RunsToday:u64,RidesToday:u64,DivertedToday:u64,ReroutedToday:u64,TurnedAwayToday:u64,QueueBreaksToday:u64,RevenueToday:i64,PeakToday:u32,RecoveredOvernight:u64,"
            "UnpostedFood:i64,DepartedMood:u64,Crashes:u64,Meals:u64,FoodRevenue:i64,Complaints:u64[9],"
            "Sources:u64[Node:u64,VisitorsPerDay:u32,BeginnerPercent:u32,IntermediatePercent:u32,Credit:u64],"
            "Coaches:u64[At:u64,In:u32,Out:u32,Coaches:u32],"
            "FoodPlaces:u64[Building:u64,Missed:u32,AtNoon:u32,Meals:u32],Passes:u64[Node:u64,Today:u32,Yesterday:u32],"
            "Guests:u64[Id:u64,Home:u64,Where:u64,Destination:u64,Target:u64,Since:u64,WakeAt:u64,Recent:u64[2],Budget:i64,SkiedSeconds:u32,"
            "StaminaSeconds:u32,Skill:u16,Challenge:u16,Patience:u16,Variety:u16,Mood:u16,Runs:u16,Rides:u16,Lateral:u8,Act:u8,Leaving:u8,Committed:u8,About:u8,FromVillage:u8,HoldsPass:u8,Spot:u64,"
            "QueueLift:u64,PoorRun:u64,Facility:u64,Hunger:u32,Cold:u32,Fatigue:u32,Spent:u16,Complaints:u16,Ate:u8,Injured:u8,Standing:u8,QueueBreaks:u8,SeekSeatAt:u64,Outside:u8,FullLooks:u8,SentOn:u8,MissedToday:u8];"
            "Kestrel.Ledger:AccountCount:u32,FinancialYearStartMonth:u32,NextAssetId:u64,"
            "Books:u64[Resort:u64,Owner:u64,PostingCount:u64,ClosedThrough:i32,Balances:i64[AccountCount]],"
            "Months:u64[Resort:u64,Owner:u64,MonthIndex:i32,PostingCount:u64,Debits:i64[AccountCount],Credits:i64[AccountCount]],"
            "Assets:u64[Resort:u64,Owner:u64,AssetId:u64,Cost:i64,Accumulated:i64,Method:u8,"
            "UsefulLifeMonths:u16,ResidualBasisPoints:u16,AnnualRateBasisPoints:u16,AcquiredMonth:i32,FirstDepreciationMonth:i32,DepreciatedThrough:i32];"
            "Kestrel.Lifts:Staffing:u8,LoadingDisruption:bool,NextTestRider:u64,UnpostedEnergy:i64,UnpostedMaintenance:i64,"
            "OperatorLimit:u32,WageRemainder:u64,UnpostedWages:i64,"
            "Lifts:u64[Id:u64,Type:string,ConstructionObject:u64,LengthMetres:u32,RiseMetres:u32,RegisteredAt:u64,"
            "DemandPerHour:u32,BeginnerPercent:u32,IntermediatePercent:u32,DemandCredit:u64[3],SpeedPercent:u32,CarrierPhaseMs:u32,LoadCredit:u32,FrontOfferedMs:u64,FrontOfferedSeat:u32,"
            "Queue:u64[Rider],Line:u64[Rider,Boarded:u64],EnergyRemainder:u64,MaintenanceRemainder:u64,BoardedToday:u64,DeliveredToday:u64,"
            "TurnedAwayToday:u64,SeatsOfferedToday:u64,SeatsMissedToday:u64,WaitSecondsToday:u64,CostToday:i64,"
            "RecentMinutes:u64[Minute:u64,Riders:u32]],Rider=[Id:u64,Since:u64,Level:u8];"
            "Kestrel.Patrol:Present:u8,AutomaticCrew:bool,Patrollers:u32,Sweeps:u32,Started:bool,NextTask:u64,Today:Day,Yesterday:Day,"
            "WageRemainder:u64,WagesToday:i64,UnpostedWages:i64,Crew:u64[At:u64,Since:u64,Until:u64,Subject:u64,Does:u8],"
            "Tasks:u64[Id:u64,Subject:u64,Segment:u64,Node:u64,End:u64,BeyondSeconds:u32,X:i32,Z:i32,WorkSeconds:u32,"
            "ReportedAt:u64,ReachedAt:u64,DoneAt:u64,Patroller:u32,Kind:u8,State:u8],Runs:u64[Segment:u64,At:u64,Order:u8,State:u8],"
            "Controls:u64[Sector:u64,DoneAt:u64],Day=[Reached:u64,OutsideHelp:u64,WaitedSeconds:u64,WorstSeconds:u32];"
            "Kestrel.PisteNetwork:Nodes:u64[Id:u64,X:i32,Z:i32,Kind:u8,ConstructionObject:u64],"
            "Corridors:u64[Link,Samples:u64[X:i32,Z:i32,Height:i32,Width:u32]],Lifts:u64[Link],"
            "Pistes:u64[Id:u64,Segments:u64[u64],Name:string,Assessed:string,Advertised:string,Current:string],"
            "Occupancy:u64[Id:u64,Count:u32],Hours:u64[Record:u64,Opens:u32,Closes:u32],Link=[Id:u64,From:u64,To:u64,TravelSeconds:u32,Capacity:u32,ConstructionObject:u64];"
            "Kestrel.Probe:Probes:u64[EntityId:u64,Rate:f32,Accumulated:f32,Ticks:u32,RateSince:u64,AccumulatedAtRateSince:f32,TicksAtRateSince:u32];"
            "Kestrel.Reputation:Present:u8,Runs:u64,BareRuns:u64,IcyRuns:u64,CrudRuns:u64,SoftRuns:u64,TooHardRuns:u64,CrowdedRuns:u64,"
            "Waits:u64,LongWaitSeconds:u64,MemoryGuests:u64,MemoryRuns:u64,MemoryCauses:u64[16],GuestsRated:u64,"
            "Days:u64[DayStart:u64,Guests:u64,Rating:u32,DayRating:u32,Scores:u32[6]];"
            "Kestrel.Research:Researched:u64[Node:string,ResearchedAt:u64,Paid:i64];"
            "Kestrel.Simulation:WorldSeed:u64,Domains:u32[Name:string,State:u64,Increment:u64];"
            "Kestrel.SkiSchool:HasPrice:u8,LessonPrice:i64,UnpostedIncome:i64,UnpostedWages:i64,WageRemainder:u64,WagesToday:i64,"
            "Staff:u64[Building:u64,Instructors:u32],"
            "Pupils:u64[Guest:u64,School:u64,Paid:i64,SkillBefore:u16,Gain:u16,Place:u16,State:u8];"
            "Kestrel.Snowpack:Present:u8,Splits:i32[i32],Cells[1600+15*Splits]:Fresh:i32,Old:i32,Liquid:i32,Crust:i32,"
            "FreshDensity:i32,OldDensity:i32,Temperature:i32,DryHours:i32,Wear:i32,"
            "Operations:i32[Id:u64,Asset:u64,Kind:u32,Priority:u32,Result:u32,Water:u64,Units:i32,WetTenths:i32,Cost:i64,Cover:u32,SnowMm:i32,OpensInDays:i32],"
            "Hours:u64,Drainage:u64[1600],Wind[min(Hours,72)][1600]:Incoming:u32,Outgoing:u32;"
            "Kestrel.Weather:HasGeoReference:u8,LatitudeDegrees:f32,LongitudeDegrees:f32,BaseElevationMetres:f32,"
            "NorthOffsetDegrees:f32,MirrorAzimuth:u8,HasAuthoredOrigin:u8,AuthoredOrigin:f32[3],Present:u8,DayStart:u64,TriedClimateLoad:u8,"
            "HasMicroclimate:u8,MicroclimateFingerprint:u64,HasNormals:u8,"
            "Stations[AltitudeMetres:f32,GustFactor:f32,DryWind:u8[8],WetWind:u8[8],"
            "Months[MeanTemperatureC:f32,MeanMinimumC:f32,MeanMaximumC:f32,PrecipitationMm:f32,WetDays:f32,"
            "WindMetresPerSecond:f32,RelativeHumidity:f32,DailyTemperatureAmplitudeC:f32,SeasonalTemperatureAmplitudeC:f32,"
            "SharedTemperatureWeight:f32,WetTemperatureContrastC:f32,AmountTemperatureContrastC:f32,"
            "ColdPrecipitationScale:f32,WarmPrecipitationScale:f32][12]][2],"
            "TemperatureAnomaly:f32,SummitTemperatureAnomaly:f32,SeasonalTemperatureAnomaly:f32,SeasonalPrecipitationAnomaly:f32,"
            "PrecipitationStartHour:u8,PrecipitationHours:u8,"
            "Conditions[TemperatureC:f32,PrecipitationMm:f32,WindMetresPerSecond:f32,RelativeHumidity:f32,CloudFraction:f32,"
            "WindDirection:u8,GustMetresPerSecond:f32][2];");

        constexpr std::array kSectionOrder = { kClockSection, kConstructionSection, kEconomySection, kGuestsSection, kLedgerSection, kLiftsSection, kPatrolSection, kPisteNetworkSection, kProbeSection, kReputationSection, kResearchSection, kSimulationSection, kSkiSchoolSection, kSnowSection, kWeatherSection };
        static_assert(std::ranges::is_sorted(kSectionOrder), "sections are digested in name order");

        constexpr std::array<ComponentCoverage, 19> kCoverage = { {
            { "KestrelClockComponent", kClockSection, {} },
            { "KestrelConstructionComponent", kConstructionSection, {} },
            { "KestrelEconomyComponent", kEconomySection, {} },
            { "KestrelGeoReferenceComponent", kWeatherSection, {} },
            { "KestrelGoalsComponent", {}, "presentation: how far the player is with the goals on the screen; no rule reads it (#2285)" },
            { "KestrelGuestsComponent", kGuestsSection, {} },
            { "KestrelLedgerComponent", kLedgerSection, {} },
            { "KestrelLiftsComponent", kLiftsSection, {} },
            { "KestrelNamesComponent", {}, "presentation: what the player calls a lift, a piste or a building; no rule reads it (#2286)" },
            { "KestrelPatrolComponent", kPatrolSection, {} },
            { "KestrelPisteNetworkComponent", kPisteNetworkSection, {} },
            { "KestrelProbeComponent", kProbeSection, {} },
            { "KestrelReputationComponent", kReputationSection, {} },
            { "KestrelResearchComponent", kResearchSection, {} },
            { "KestrelSignEditsComponent", {}, "presentation: where the player wants a sign; no rule reads it (#2186)" },
            { "KestrelSimulationComponent", kSimulationSection, {} },
            { "KestrelSkiSchoolComponent", kSkiSchoolSection, {} },
            { "KestrelSnowpackComponent", kSnowSection, {} },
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
            hasher.WriteU64(ledger.NextAssetId);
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
        // Ticks, then where its rate took effect (RateSince, AccumulatedAtRateSince,
        // TicksAtRateSince). The id is part of the state: equal values on different
        // entities are a different world.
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
                hasher.WriteU64(row.Probe->RateSince);
                hasher.WriteF32(row.Probe->AccumulatedAtRateSince);
                hasher.WriteU32(row.Probe->TicksAtRateSince);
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
                hasher.WriteU8(geo->Reference.AuthoredOrigin ? 1 : 0);
                if (geo->Reference.AuthoredOrigin)
                {
                    hasher.WriteF32(geo->AbsoluteOrigin.x);
                    hasher.WriteF32(geo->AbsoluteOrigin.y);
                    hasher.WriteF32(geo->AbsoluteOrigin.z);
                }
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

    namespace
    {
        void DigestPisteNetwork(const Scene& scene, CanonicalHasher& hasher)
        {
            const PisteNetwork::Network emptyNetwork;
            const auto* network = PisteNetwork::Find(scene);
            (network ? *network : emptyNetwork).Digest(hasher);
            PisteHours::Digest(scene, hasher);
        }

        struct SectionWriter
        {
            std::string_view Name;
            void (*Write)(const Scene&, CanonicalHasher&);
        };

        // The sections, in kSectionOrder.
        constexpr std::array kSectionWriters = {
            SectionWriter{ kClockSection, &DigestClock },
            SectionWriter{ kConstructionSection, &Construction::Digest },
            SectionWriter{ kEconomySection, &Economy::Digest },
            SectionWriter{ kGuestsSection, &Guests::Digest },
            SectionWriter{ kLedgerSection, &DigestLedger },
            SectionWriter{ kLiftsSection, &Lifts::Digest },
            SectionWriter{ kPatrolSection, &Patrol::Digest },
            SectionWriter{ kPisteNetworkSection, &DigestPisteNetwork },
            SectionWriter{ kProbeSection, &DigestProbes },
            SectionWriter{ kReputationSection, &Reputation::Digest },
            SectionWriter{ kResearchSection, &Research::Digest },
            SectionWriter{ kSimulationSection, &DigestSimulation },
            SectionWriter{ kSkiSchoolSection, &SkiSchool::Digest },
            SectionWriter{ kSnowSection, &Snow::Digest },
            SectionWriter{ kWeatherSection, &DigestWeather },
        };
        static_assert(kSectionWriters.size() == kSectionOrder.size());
    } // namespace

    GameStateDigest Compute(const Scene& scene)
    {
        CanonicalHasher hasher(0);
        hasher.WriteString(kScheme);
        hasher.WriteU32(kVersion);
        for (const auto& section : kSectionWriters)
        {
            hasher.BeginSection(section.Name);
            section.Write(scene, hasher);
        }

        GameStateDigest digest;
        digest.Scheme = std::string(kScheme);
        digest.Version = kVersion;
        digest.Value = hasher.Finish();
        digest.NaNCount = hasher.GetNaNCount();
        digest.SchemaFingerprint = kSchemaFingerprint;
        return digest;
    }

    std::vector<GameStateDigestPart> ComputeParts(const Scene& scene)
    {
        std::vector<GameStateDigestPart> parts;
        parts.reserve(kSectionWriters.size() + kRngDomainCount);
        for (const auto& section : kSectionWriters)
        {
            CanonicalHasher hasher(0);
            hasher.BeginSection(section.Name);
            section.Write(scene, hasher);
            parts.push_back({ std::string(section.Name), hasher.Finish() });
        }
        // Each random stream on its own, so a mismatch names the domain.
        const KestrelSimulationComponent* found = Simulation::Find(scene);
        const KestrelSimulationComponent defaults;
        const KestrelSimulationComponent& simulation = found ? *found : defaults;
        for (sizet i = 0; i < kRngDomainCount; ++i)
        {
            const auto domain = static_cast<RngDomain>(i);
            const KestrelRng rng = Simulation::EffectiveRng(simulation, domain);
            CanonicalHasher hasher(0);
            hasher.WriteU64(rng.State);
            hasher.WriteU64(rng.Increment);
            parts.push_back({ std::string("rng:") + std::string(RngDomainName(domain)), hasher.Finish() });
        }
        return parts;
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
